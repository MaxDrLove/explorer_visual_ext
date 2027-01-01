#include "cont_affinity.h"
#include "tools.h"
#include <miniz.h>

#if ENABLE_EXTRA_CODECS
namespace eve::cont {
namespace {
constexpr uint64_t scanSpan = 8 * MiB, fetchBudget = 96 * MiB, maxPng = 24 * MiB;
constexpr size_t windowBytes = MiB, slice = 64 * KiB;
constexpr UINT maxSide = 4096, tinySide = 32;
constexpr int maxChunks = 100000, maxCandidates = 24, maxDecodes = 4;
constexpr std::string_view signature("\x89PNG\r\n\x1a\n", 8);

struct Png {
    uint64_t offset{};
    size_t length{};
    UINT width{}, height{};
    [[nodiscard]] uint64_t area() const noexcept { return uint64_t(width) * height; }
    [[nodiscard]] bool tiny() const noexcept { return std::max(width, height) < tinySide; }
};

uint32_t crc(uint32_t seed, Bytes data) {
    return static_cast<uint32_t>(mz_crc32(seed, reinterpret_cast<const mz_uint8*>(data.data()), data.size()));
}

// A complete PNG at `offset`: IHDR first, sane dimensions, every chunk CRC right, IEND last.
std::optional<Png> validPng(Ranged& ranged, uint64_t offset, const Deadline& deadline) {
    const auto head = ranged.readUpTo(offset, 33);
    if (head.size() < 33 || !startsWith(head, signature) || number(head, 8, 4) != 13 ||
        chars(head).substr(12, 4) != "IHDR")
        return std::nullopt;
    Png png{.offset = offset, .width = number(head, 16, 4), .height = number(head, 20, 4)};
    if (!png.width || !png.height || png.width > maxSide || png.height > maxSide ||
        crc(0, Bytes(head).subspan(12, 17)) != number(head, 29, 4))
        return std::nullopt;
    uint64_t at = offset + 33;
    for (int chunks = 0; chunks < maxChunks; ++chunks) {
        deadline.check();
        const auto top = ranged.readUpTo(at, 8);
        if (top.size() < 8) return std::nullopt;
        const uint64_t length = number(top, 0, 4);
        if (length > 0x7fffffff || at - offset + 12 + length > maxPng) return std::nullopt;
        uint32_t sum = crc(0, Bytes(top).subspan(4, 4));
        for (uint64_t done = 0; done < length;) {
            const auto part = ranged.readUpTo(at + 8 + done, static_cast<size_t>(std::min<uint64_t>(slice, length - done)));
            if (part.empty()) return std::nullopt;
            sum = crc(sum, part);
            done += part.size();
        }
        const auto tail = ranged.readUpTo(at + 8 + length, 4);
        if (tail.size() < 4 || number(tail, 0, 4) != sum) return std::nullopt;
        at += 12 + length;
        if (chars(top).substr(4, 4) == "IEND") {
            if (length) return std::nullopt;
            png.length = static_cast<size_t>(at - offset);
            return png;
        }
    }
    return std::nullopt;
}

void scan(Ranged& ranged, uint64_t from, uint64_t to, const Deadline& deadline, std::vector<Png>& found) {
    for (uint64_t at = from; at < to && found.size() < maxCandidates;) {
        const auto block = ranged.readUpTo(at, static_cast<size_t>(std::min<uint64_t>(windowBytes, to - at)));
        if (block.size() < signature.size()) break;
        const auto text = chars(block);
        for (size_t pos = text.find(signature); pos != text.npos && found.size() < maxCandidates;) {
            deadline.check();
            const auto png = validPng(ranged, at + pos, deadline);
            if (png) found.push_back(*png);
            pos = text.find(signature, png ? std::min<size_t>(pos + png->length, text.size()) : pos + 1);
        }
        if (at + block.size() >= to) break;
        at += block.size() - (signature.size() - 1);
    }
}
}

Result<Info> readAffinity(const Document& doc) {
    return guarded([&]() -> Result<Info> {
        if (!affinityProbe(doc.data)) raise("Corrupt Affinity file");
        Ranged ranged(doc, fetchBudget);
        const Deadline deadline;
        std::vector<Png> found;
        // Bytes 0x18..0x1F hold the offset of the "Thmb" chunk: FF FF FF FF "Thmb", 25 bytes of sizes, then the PNG.
        if (doc.data.size() >= 0x20) {
            const uint64_t chunk = integer(doc.data, 0x18, 8, true);
            if (chunk >= 0x20 && chunk < ranged.size()) {
                const auto mark = ranged.readUpTo(chunk, 29);
                if (mark.size() == 29 && number(mark, 0, 4) == 0xffffffff && chars(mark).substr(4, 4) == "Thmb")
                    if (const auto png = validPng(ranged, chunk + 29, deadline)) found.push_back(*png);
            }
        }
        if (found.empty()) {
            const uint64_t size = ranged.size(), headEnd = std::min(size, scanSpan);
            scan(ranged, 0, headEnd, deadline, found);
            // The tail starts 7 bytes early when it continues the head, so a signature straddling the join is seen.
            if (size > scanSpan) {
                const uint64_t tail = size - scanSpan;
                scan(ranged, tail > headEnd ? tail : headEnd - (signature.size() - 1), size, deadline, found);
            }
        }
        std::stable_sort(found.begin(), found.end(), [](const Png& a, const Png& b) {
            return a.tiny() != b.tiny() ? b.tiny() : a.area() > b.area();
        });

        Info info;
        const std::wstring kind = doc.extension == ".afphoto" ? L"Photo" : doc.extension == ".afdesign" ? L"Designer" : L"Publisher";
        info.title = L"Affinity " + kind;
        info.add(L"Document type", kind);
        for (size_t i = 0; i < found.size() && i < maxDecodes; ++i) {
            auto image = decodeImage(ranged.read(found[i].offset, found[i].length));
            if (!image) continue;
            info.image = std::move(*image);
            info.add(L"Preview size", dimensions(found[i].width, found[i].height));
            break;
        }
        if (!info.image) info.add(L"Note", std::wstring(doc.language.text(L"No embedded preview found")));
        return info;
    });
}
}
#endif
