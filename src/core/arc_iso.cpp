#include "arc_disc.h"
#include <unordered_set>

namespace eve::arc {
namespace {
constexpr uint64_t kMaxDirectory = 32 * MiB;
constexpr unsigned kMaxDepth = 32, kMaxContinuations = 4;
constexpr uint64_t kRawSector = 2352;

bool recognised(std::string_view id) noexcept {
    return id == "CD001"sv || id == "BEA01"sv || id == "NSR02"sv || id == "NSR03"sv;
}
bool neutral(std::string_view id) noexcept { return id == "TEA01"sv || id == "BOOT2"sv || id == "CDW02"sv; }

bool rawSync(View v) noexcept {
    if (v.u8(0) != 0 || v.u8(11) != 0) return false;
    for (unsigned i = 1; i <= 10; ++i)
        if (v.u8(i) != 0xff) return false;
    return v.u8(15) == 1 || v.u8(15) == 2;
}

std::wstring ucs2be(std::string_view text) {
    std::wstring out;
    out.reserve(text.size() / 2);
    for (size_t i = 0; i + 1 < text.size(); i += 2)
        out += static_cast<wchar_t>((static_cast<uint8_t>(text[i]) << 8) | static_cast<uint8_t>(text[i + 1]));
    return out;
}
void trimWide(std::wstring& text) {
    while (!text.empty() && (text.back() == L' ' || text.back() == L'\0')) text.pop_back();
}
// "NAME.EXT;1" -> "NAME.EXT"
void stripVersion(std::wstring& name) {
    const auto semicolon = name.rfind(L';');
    if (semicolon == name.npos || semicolon + 1 == name.size()) return;
    if (std::all_of(name.begin() + static_cast<ptrdiff_t>(semicolon) + 1, name.end(),
                    [](wchar_t c) { return c >= L'0' && c <= L'9'; }))
        name.erase(semicolon);
}

// The root folder where Rock Ridge parks folders that were nested too deeply ("rr_moved", ".rr_moved", "RR_MOVED").
bool isRelocationFolder(std::wstring_view name) noexcept {
    if (name.starts_with(L'.')) name.remove_prefix(1);
    constexpr std::wstring_view parking = L"rr_moved";
    return std::ranges::equal(name, parking, [](wchar_t a, wchar_t b) { return (a >= L'A' && a <= L'Z' ? a + 32 : a) == b; });
}

bool isJoliet(View descriptor) noexcept {
    return descriptor.u8(88) == '%' && descriptor.u8(89) == '/' &&
           (descriptor.u8(90) == '@' || descriptor.u8(90) == 'C' || descriptor.u8(90) == 'E');
}

struct Volume {
    std::optional<Buffer> primary, joliet;
    bool iso{}, udf{};
};

// Volume recognition: ISO 9660 descriptors and the UDF marker (BEA01, NSR02/03, TEA01) follow each other from sector 16.
Volume scan(Disc& disc) {
    Volume volume;
    for (uint64_t sector = 16; sector < 16 + 64; ++sector) {
        auto bytes = disc.sectors(sector, 1);
        if (!bytes || bytes->size() < kSector) break;
        const View v(*bytes);
        const auto id = v.text(1, 5);
        if (id == "CD001"sv) {
            volume.iso = true;
            const unsigned type = v.u8(0);
            if (type == 1 && !volume.primary) volume.primary = std::move(*bytes);
            else if (type == 2 && !volume.joliet && isJoliet(v)) volume.joliet = std::move(*bytes);
        } else if (id == "NSR02"sv || id == "NSR03"sv) {
            volume.udf = true;
        } else if (id != "BEA01"sv && !neutral(id)) {
            break;
        }
    }
    return volume;
}

// System Use entries of a directory record (Rock Ridge): alternate name, relocated-directory links, continuation areas.
struct Susp {
    std::string name;
    std::optional<uint64_t> child;
    bool relocated{};
};

class IsoWalker {
public:
    IsoWalker(Disc& disc, archive::Listing& listing, const Limits& limits, bool joliet)
        : disc_(disc), listing_(listing), limits_(limits), joliet_(joliet) {}

    Tree run(View descriptor) {
        Tree tree;
        if (descriptor.le16(128) != kSector) return tree;   // other logical block sizes are not supported
        tree.found = true;
        if (joliet_) {
            tree.label = ucs2be(descriptor.text(40, 32));
            trimWide(tree.label);
        } else {
            tree.label = archive::decodeName(trimmed(descriptor.text(40, 32)), 1252);
        }
        stack_.push_back({descriptor.le32(158), descriptor.le32(166), {}, 0, false});
        while (!stack_.empty() && !halt_) {
            if (disc_.source().spent()) {
                note(Partial::scanLimit);
                break;
            }
            auto frame = std::move(stack_.back());
            stack_.pop_back();
            visit(frame);
        }
        tree.entries = entries_;
        tree.reason = reason_;
        tree.format = joliet_ ? L"ISO 9660 + Joliet" : rockRidge_ ? L"ISO 9660 + Rock Ridge" : L"ISO 9660";
        return tree;
    }

private:
    struct Frame {
        uint64_t extent, length;
        std::wstring path;
        unsigned depth;
        bool fromLink;   // Rock Ridge child link: the length is in the relocated directory's own "." record
    };

    void note(Partial reason) noexcept {
        if (!reason_ || (*reason_ == Partial::damaged && reason != Partial::damaged)) reason_ = reason;
    }

    void visit(Frame& frame) {
        if (!seen_.insert(frame.extent).second) return;   // loops and folders linked twice
        if (frame.extent >= disc_.sectorCount()) {   // the image ends before this folder
            note(Partial::damaged);
            return;
        }
        if (frame.fromLink) {
            auto first = disc_.sectors(frame.extent, 1);
            if (!first || first->size() < kSector || View(*first).u8(0) < 34) {
                note(disc_.source().spent() ? Partial::scanLimit : Partial::damaged);
                return;
            }
            frame.length = View(*first).le32(10);
        }
        if (frame.length == 0) return;
        if (frame.length > kMaxDirectory) note(Partial::damaged);
        const uint64_t length = std::min(frame.length, kMaxDirectory);
        auto bytes = disc_.sectors(frame.extent, (length + kSector - 1) / kSector);
        if (!bytes) {
            note(disc_.source().spent() ? Partial::scanLimit : Partial::damaged);
            return;
        }
        if (bytes->size() < length) note(Partial::damaged);   // image cut short
        bytes->resize(static_cast<size_t>(std::min<uint64_t>(bytes->size(), length)));
        records(*bytes, frame);
    }

    Susp susp(View record, uint64_t start) {
        Susp out;
        Buffer continuation;
        View area = record.sub(start);
        for (unsigned hop = 0;; ++hop) {
            bool more = false;
            uint64_t block = 0, offset = 0, length = 0;
            for (uint64_t p = 0; p + 4 <= area.size();) {
                const auto signature = area.text(p, 2);
                const uint64_t size = area.u8(p + 2);
                if (size < 4 || p + size > area.size()) break;
                if (signature == "NM"sv) {
                    if (!(area.u8(p + 4) & 0x06) && size > 5) out.name.append(area.text(p + 5, size - 5));
                } else if (signature == "CL"sv) {
                    out.child = area.le32(p + 4);
                } else if (signature == "RE"sv) {
                    out.relocated = true;
                } else if (signature == "CE"sv && size >= 28) {
                    more = true;
                    block = area.le32(p + 4);
                    offset = area.le32(p + 12);
                    length = area.le32(p + 20);
                } else if (signature == "ST"sv) {
                    break;
                }
                p += size;
            }
            if (!more || hop >= kMaxContinuations || offset >= kSector) break;
            auto sector = disc_.sectors(block, 1);
            if (!sector) break;
            continuation = std::move(*sector);
            area = View(continuation).sub(offset, std::min<uint64_t>(length, kSector - offset));
        }
        return out;
    }

    void records(const Buffer& bytes, const Frame& frame) {
        const View v(bytes);
        uint64_t pending = 0;
        for (uint64_t at = 0; at < v.size() && !halt_;) {
            const uint64_t length = v.u8(at);
            if (length == 0) {   // records never cross a sector: zero padding up to the next one
                at = (at / kSector + 1) * kSector;
                continue;
            }
            if (length < 34 || at + length > v.size() || at % kSector + length > kSector) {
                note(Partial::damaged);
                return;
            }
            const View record = v.sub(at, length);
            at += length;
            const uint64_t idLength = record.u8(32);
            if (33 + idLength > length) {
                note(Partial::damaged);
                return;
            }
            const auto id = record.text(33, idLength);
            if (idLength == 1 && (id[0] == '\0' || id[0] == '\1')) continue;   // "." and ".."
            const unsigned flags = record.u8(25);
            uint64_t size = record.le32(10);
            if (flags & 0x80) {   // multi-extent file: the parts share a name, the last one has the flag clear
                pending += size;
                continue;
            }
            Susp extra;
            if (!joliet_) extra = susp(record, 33 + idLength + (idLength % 2 == 0 ? 1 : 0));
            if (extra.relocated) continue;
            std::wstring name;
            if (joliet_) {
                name = tidyName(ucs2be(id));
                stripVersion(name);
            } else if (!extra.name.empty()) {
                name = archive::decodeName(extra.name, 1252);
                rockRidge_ = true;
            } else {
                name = archive::decodeName(id, 1252);
                stripVersion(name);
                if (name.size() > 1 && name.back() == L'.') name.pop_back();
            }
            bool directory = flags & 2;
            uint64_t extent = record.le32(2);
            if (extra.child) {
                directory = true;
                extent = *extra.child;
            }
            if (!directory) size += pending;
            pending = 0;
            if (name.empty()) continue;
            std::wstring path = frame.path.empty() ? name : frame.path + L'/' + name;
            // The folders parked in the relocation folder are listed where their links are, so it only appears when
            // something else is stored in it (add() then creates it).
            const bool parking = directory && frame.path.empty() && !extra.name.empty() && isRelocationFolder(name);
            if (!parking) {
                if (entries_ >= limits_.entries || listing_.nodes >= archive::maxNodes) {
                    note(Partial::tooMany);
                    halt_ = true;
                    return;
                }
                if (!archive::add(listing_, path, directory, directory ? 0 : size)) {
                    note(Partial::tooMany);
                    halt_ = true;
                    return;
                }
                ++entries_;
            }
            if (!directory) continue;
            if (frame.depth + 1 >= kMaxDepth) note(Partial::damaged);
            else stack_.push_back({extent, extra.child ? 0 : size, std::move(path), frame.depth + 1, extra.child.has_value()});
        }
    }

    Disc& disc_;
    archive::Listing& listing_;
    const Limits& limits_;
    bool joliet_, halt_{}, rockRidge_{};
    size_t entries_{};
    std::optional<Partial> reason_;
    std::unordered_set<uint64_t> seen_;
    std::vector<Frame> stack_;
};
}

Disc::Disc(Source& src) : src_(src) {
    auto head = src.readUpTo(0, 16);
    if (head && head->size() == 16 && rawSync(View(*head))) {
        raw_ = true;
        prefix_ = View(*head).u8(15) == 1 ? 16 : 24;
    }
}

Result<Buffer> Disc::sectors(uint64_t first, uint64_t count) {
    const uint64_t available = sectorCount();
    if (count == 0 || first >= available) return Buffer{};
    count = std::min(count, available - first);
    if (!raw_) return src_.readUpTo(first * kSector, static_cast<size_t>(count * kSector));
    Buffer out;
    for (uint64_t i = 0; i < count; ++i) {
        auto piece = src_.readUpTo((first + i) * kRawSector + prefix_, kSector);
        if (!piece) return piece;
        out.insert(out.end(), piece->begin(), piece->end());
        if (piece->size() < kSector) break;
    }
    return out;
}

std::wstring decodeCs0(View text) {
    if (text.size() == 0) return {};
    std::wstring out;
    switch (text.u8(0)) {
    case 8:
        for (size_t i = 1; i < text.size(); ++i) out += static_cast<wchar_t>(text.u8(i));
        break;
    case 16:
        for (size_t i = 1; i + 1 < text.size(); i += 2) out += static_cast<wchar_t>(text.be16(i));
        break;
    case 254:   // UTF-8, written by a few tools
        return archive::decodeName(text.text(1), 1252);
    default: return archive::decodeName(text.text(0), 1252);
    }
    return tidyName(std::move(out));
}

std::wstring decodeDString(View field, size_t size) {
    if (size == 0 || field.size() < size) return {};
    const size_t used = std::min<size_t>(field.u8(size - 1), size - 1);
    return decodeCs0(field.sub(0, used));
}

bool looksLikeDisc(Bytes prefix) noexcept {
    const View v(prefix);
    uint64_t base = 0, step = kSector;
    if (rawSync(v)) {
        base = v.u8(15) == 1 ? 16 : 24;
        step = kRawSector;
    }
    for (uint64_t sector = 16; sector < 16 + 16; ++sector) {
        const auto at = sector * step + base + 1;
        if (!v.has(at, 5)) return false;
        const auto id = v.text(at, 5);
        if (recognised(id)) return true;
        if (!neutral(id)) return false;
    }
    return false;
}

Result<void> listDisc(archive::Listing& listing, const IByteStream& stream, Language language,
                      const Limits& limits) try {
    Source src(stream, limits);
    Disc disc(src);
    const Volume volume = scan(disc);
    if (!volume.iso && !volume.udf) return fail("Invalid or unsupported disc image");

    Tree tree;
    if (volume.udf) {
        tree = readUdf(disc, listing, limits);
        if (tree.entries > 0 && volume.iso) tree.format += L" + ISO 9660";
    }
    if (tree.entries == 0) {
        const auto& descriptor = volume.joliet ? volume.joliet : volume.primary;
        if (!descriptor) return fail("Invalid or unsupported disc image");
        tree = IsoWalker(disc, listing, limits, volume.joliet.has_value()).run(View(*descriptor));
        if (!tree.found) return fail("Invalid or unsupported disc image");
    }
    if (tree.entries == 0) return fail(tree.reason ? "Invalid or unsupported disc image" : "Empty archive");
    listing.format = tree.format;
    if (!tree.label.empty()) appendNote(listing, std::format(L"{}: {}", language.text(L"Disc volume label"), tree.label));
    if (tree.reason) notePartial(listing, language, *tree.reason);
    return {};
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported disc image", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
} catch (const std::exception&) {
    return fail("Invalid or unsupported disc image");
}
}
