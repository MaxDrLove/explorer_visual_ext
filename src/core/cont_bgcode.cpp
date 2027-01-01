#include "cont_bgcode.h"
#include "cont_heatshrink.h"
#include "cont_qoi.h"
#include "tools.h"
#include <miniz.h>

namespace eve::cont {
namespace {
constexpr int maxBlocks = 64, maxThumbnails = 16;
constexpr size_t maxMetadata = 4 * MiB, maxPackedMetadata = 2 * MiB, maxThumbnailBytes = 16 * MiB, maxEntries = 4096,
                 maxKey = 96, maxValue = 240;
constexpr UINT maxThumbSide = 4096;
constexpr uint64_t fetchBudget = 40 * MiB;

enum Type : unsigned { fileMetadata, gcode, slicerMetadata, printerMetadata, printMetadata, thumbnailBlock };

std::string_view trim(std::string_view text) {
    constexpr std::string_view blank = " \t\r\n";
    const auto first = text.find_first_not_of(blank);
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(blank) - first + 1);
}

void parseIni(std::string_view text, std::vector<std::pair<std::string, std::string>>& out) {
    while (!text.empty() && out.size() < maxEntries) {
        const auto end = text.find('\n');
        const auto line = text.substr(0, end);
        text = end == text.npos ? std::string_view() : text.substr(end + 1);
        const auto eq = line.find('=');
        if (eq == line.npos) continue;
        auto key = trim(line.substr(0, eq));
        while (key.starts_with(';')) key = trim(key.substr(1));
        if (key.empty() || key.size() > maxKey) continue;
        out.emplace_back(std::string(key), std::string(trim(line.substr(eq + 1)).substr(0, maxValue)));
    }
}

bool crcMatches(Bytes block) {
    return block.size() > 4 &&
           mz_crc32(0, reinterpret_cast<const mz_uint8*>(block.data()), block.size() - 4) == number(block, block.size() - 4, 4, true);
}

// The INI text of a metadata block (`block` = header, parameters, data), or nothing when it cannot be decoded.
std::optional<std::string> metadataText(Bytes block, size_t headerSize, unsigned compression, uint64_t usize,
                                        uint64_t csize) {
    if (number(block, headerSize, 2, true) != 0) return std::nullopt;   // only INI encoding exists
    const auto data = block.subspan(headerSize + 2, static_cast<size_t>(csize));
    Buffer text;
    switch (compression) {
    case 0: text.assign(data.begin(), data.end()); break;
    case 1: {
        auto inflated = inflateZlib(data, static_cast<size_t>(usize));
        if (!inflated) return std::nullopt;
        text = std::move(*inflated);
        break;
    }
    default: {
        auto decoded = heatshrinkDecode(data, static_cast<size_t>(usize), compression == 2 ? 11 : 12, 4);
        if (!decoded) return std::nullopt;
        text = std::move(*decoded);
    }
    }
    return std::string(chars(text));
}
}

std::string_view BgcodeFile::find(std::string_view key) const noexcept {
    for (const auto& [name, value] : metadata)
        if (name == key) return value;
    return {};
}

Result<BgcodeFile> readBgcode(const Document& doc) {
    return guarded([&]() -> Result<BgcodeFile> {
        Ranged ranged(doc, fetchBudget);
        const Deadline deadline;
        const auto head = ranged.read(0, 10);
        if (!startsWith(head, "GCDE")) raise("Corrupt binary G-code file");
        BgcodeFile file;
        file.version = number(head, 4, 4, true);
        file.checksum = number(head, 8, 2, true);
        file.supported = file.version == 1 && file.checksum <= 1;
        if (!file.supported) return file;
        const size_t crcBytes = file.checksum == 1 ? 4 : 0;
        uint64_t at = 10;
        for (int count = 0; count < maxBlocks && at < ranged.size(); ++count) {
            deadline.check();
            const auto top = ranged.readUpTo(at, 12);
            if (top.size() < 8) {
                file.truncated = true;
                break;
            }
            const unsigned type = number(top, 0, 2, true), compression = number(top, 2, 2, true);
            const uint64_t usize = number(top, 4, 4, true);
            if (type > thumbnailBlock || compression > 3 || (compression && top.size() < 12)) break;
            if (type == gcode) break;
            const size_t headerSize = compression ? 12 : 8, paramBytes = type == thumbnailBlock ? 6 : 2;
            const uint64_t csize = compression ? number(top, 8, 4, true) : usize;
            const uint64_t total = headerSize + paramBytes + csize + crcBytes;
            if (total > ranged.size() - at) {
                file.truncated = true;
                break;
            }
            if (type == thumbnailBlock) {
                const auto params = ranged.read(at + headerSize, paramBytes);
                BgcodeThumbnail thumbnail{.format = static_cast<BgcodeThumbnail::Format>(number(params, 0, 2, true)),
                                          .width = number(params, 2, 2, true), .height = number(params, 4, 2, true),
                                          .block = at, .blockSize = static_cast<size_t>(total),
                                          .headerSize = headerSize, .size = static_cast<size_t>(csize)};
                if (!compression && static_cast<unsigned>(thumbnail.format) <= 2 && thumbnail.width && thumbnail.height &&
                    thumbnail.width <= maxThumbSide && thumbnail.height <= maxThumbSide && csize &&
                    csize <= maxThumbnailBytes && file.thumbnails.size() < maxThumbnails)
                    file.thumbnails.push_back(thumbnail);
            } else if (usize <= maxMetadata && csize <= (compression ? maxPackedMetadata : maxMetadata)) {
                const auto block = ranged.read(at, static_cast<size_t>(total));
                if (!crcBytes || crcMatches(block))
                    if (const auto text = metadataText(block, headerSize, compression, usize, csize))
                        parseIni(*text, file.metadata);
            }
            at += total;
        }
        return file;
    });
}

const BgcodeThumbnail* pickThumbnail(const BgcodeFile& file, UINT side) noexcept {
    const BgcodeThumbnail* best = nullptr;
    for (const auto& candidate : file.thumbnails) {
        const UINT longest = std::max(candidate.width, candidate.height);
        if (!best) {
            best = &candidate;
            continue;
        }
        const UINT have = std::max(best->width, best->height);
        if (have < side ? longest > have : (longest >= side && longest < have)) best = &candidate;
    }
    return best;
}

Result<wil::com_ptr<IWICBitmapSource>> loadBgcodeThumbnail(const Document& doc, const BgcodeFile& file,
                                                           const BgcodeThumbnail& thumbnail) {
    return guarded([&]() -> Result<wil::com_ptr<IWICBitmapSource>> {
        Ranged ranged(doc, fetchBudget);
        const auto block = ranged.read(thumbnail.block, thumbnail.blockSize);
        if (file.checksum == 1 && !crcMatches(block)) raise("Corrupt binary G-code file");
        const Bytes image = Bytes(block).subspan(thumbnail.headerSize + 6, thumbnail.size);
        if (thumbnail.format != BgcodeThumbnail::Format::qoi) return decodeImage(image);
        auto raster = decodeQoi(image);
        if (!raster) return std::unexpected(raster.error());
        return rgbaBitmap(raster->rgba, raster->width, raster->height);
    });
}
}
