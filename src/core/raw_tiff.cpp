#include "raw_tiff.h"
#include <cmath>
#include <set>

namespace eve::raw {
namespace {
constexpr size_t typeSize[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4};   // BYTE .. IFD
constexpr size_t maxIfds = 64, maxEntries = 2048, maxNoteEntries = 512, maxDepth = 5;
constexpr uint32_t minBlob = 2048;   // unnamed byte blobs smaller than this are not worth probing for a JPEG

enum class Vendor { generic, nikon, olympus, olympusSettings, sony, pentax, panasonic, canon, minolta, fuji, sigma };
enum class Kind { image, exif, maker };

struct Ctx {
    uint64_t base{};   // offsets stored in the directory are relative to this file position
    bool little{true};
    Vendor vendor{};
};
struct Job {
    Ctx ctx;
    uint64_t at{};     // absolute position of the directory
    Kind kind{};
    bool first{};      // IFD0 of the main TIFF: camera identity and orientation live here
    size_t depth{};
};
struct Entry {
    unsigned tag{}, type{};
    uint32_t count{}, field{};
    std::array<std::byte, 4> inlined{};
    [[nodiscard]] uint64_t total() const noexcept { return uint64_t(typeSize[type]) * count; }
};
// What one image directory declared about itself.
struct Tags {
    uint32_t subfile{}, width{}, height{}, compression{}, photometric{}, samples{}, planar{1}, bits{};
    std::vector<uint64_t> strips, counts;
    uint64_t jpegStart{}, jpegLength{}, pairStart{}, pairLength{};
};

double valueAt(Bytes d, unsigned type, size_t index, bool little) noexcept {
    if (type < 1 || type > 13) return 0;
    const size_t size = typeSize[type], at = index * size;
    if (at + size > d.size()) return 0;
    const auto fraction = [&](bool sign) {
        const uint32_t n = rd32(d, at, little), m = rd32(d, at + 4, little);
        if (!m) return 0.0;
        return sign ? double(static_cast<int32_t>(n)) / static_cast<int32_t>(m) : double(n) / m;
    };
    switch (type) {
    case 3: return rd16(d, at, little);
    case 4: case 13: return rd32(d, at, little);
    case 5: return fraction(false);
    case 6: return static_cast<int8_t>(octet(d, at));
    case 8: return static_cast<int16_t>(rd16(d, at, little));
    case 9: return static_cast<int32_t>(rd32(d, at, little));
    case 10: return fraction(true);
    case 1: case 7: return octet(d, at);
    default: return 0;
    }
}

std::string asciiText(Bytes d) { return cleanText(d); }

// "2006:10:12 14:12:04" -> "2006-10-12 14:12:04"; anything else that is not plain text is dropped.
std::string exifDate(std::string s) {
    if (s.size() >= 19 && s[4] == ':' && s[7] == ':') {
        s[4] = s[7] = '-';
        s.resize(19);
    }
    const bool digits = s.size() == 19 && std::isdigit(static_cast<unsigned char>(s[0])) &&
                        std::isdigit(static_cast<unsigned char>(s[5])) && std::isdigit(static_cast<unsigned char>(s[11]));
    return digits && s.substr(0, 4) != "0000" ? s : std::string{};
}

std::string lensText(double shortest, double longest, double nearest, double farthest) {
    if (shortest <= 0 || longest < shortest) return {};
    const auto num = [](double v) { return std::format("{:g}", std::round(v * 10) / 10); };
    std::string text = shortest == longest ? num(shortest) : num(shortest) + "-" + num(longest);
    text += "mm";
    if (nearest > 0) text += " f/" + (farthest > nearest && farthest != nearest ? num(nearest) + "-" + num(farthest) : num(nearest));
    return text;
}

bool plausibleEntries(Bytes table, size_t n, bool little) {
    if (!n) return false;
    for (size_t k = 0; k < std::min<size_t>(n, 3); ++k) {
        const auto type = rd16(table, 12 * k + 2, little);
        if (type < 1 || type > 13 || !rd32(table, 12 * k + 4, little)) return false;
    }
    return true;
}

class Walker {
public:
    Walker(Source& src, uint64_t base, std::vector<Candidate>& found) : src_(src), base_(base), found_(found) {}
    Meta meta;

    void push(const Job& job) {
        if (queue_.size() < 256) queue_.push_back(job);
    }
    void run() {
        for (size_t i = 0; i < queue_.size() && ifds_ < maxIfds; ++i) {
            const Job job = queue_[i];
            directory(job);
        }
        finish();
    }

private:
    Source& src_;
    uint64_t base_;
    std::vector<Candidate>& found_;
    std::vector<Job> queue_;
    std::set<uint64_t> seen_;
    size_t ifds_ = 0;
    // Facts that only become a `Meta` field once every directory is known.
    UINT exifW_{}, exifH_{}, mainW_{}, mainH_{};
    double shutterApex_{}, apertureApex_{};
    bool hasShutterApex_{}, hasApertureApex_{};
    uint32_t isoFallback_{};
    std::string dateOriginal_, dateDigitized_, dateImage_, lensSpec_, noteLens_, dngLens_, uniqueModel_;

    Buffer fetch(const Ctx& c, const Entry& e, size_t cap) {
        const uint64_t total = e.total();
        const auto want = static_cast<size_t>(std::min<uint64_t>(total, cap));
        if (!want) return {};
        if (total <= 4) return Buffer(e.inlined.begin(), e.inlined.begin() + static_cast<ptrdiff_t>(want));
        auto data = src_.read(c.base + e.field, want);
        return data ? std::move(*data) : Buffer{};
    }
    uint32_t scalar(const Ctx& c, const Entry& e) {
        const auto d = fetch(c, e, 8);
        return static_cast<uint32_t>(std::max(0.0, valueAt(d, e.type, 0, c.little)));
    }
    std::vector<uint64_t> list(const Ctx& c, const Entry& e, size_t limit) {
        std::vector<uint64_t> out;
        const auto d = fetch(c, e, limit * typeSize[e.type]);
        for (size_t i = 0; i < std::min<size_t>(e.count, limit) && (i + 1) * typeSize[e.type] <= d.size(); ++i)
            out.push_back(static_cast<uint64_t>(std::max(0.0, valueAt(d, e.type, i, c.little))));
        return out;
    }
    std::string text(const Ctx& c, const Entry& e) {
        return e.type == 2 || e.type == 1 || e.type == 7 ? asciiText(fetch(c, e, 256)) : std::string{};
    }
    double real(const Ctx& c, const Entry& e, size_t index = 0) {
        const auto d = fetch(c, e, 64);
        return valueAt(d, e.type, index, c.little);
    }

    void add(uint64_t offset, uint64_t length, UINT width = 0, UINT height = 0, uint32_t rowBytes = 0) {
        addCandidate(found_, offset, length, width, height, rowBytes);
    }
    // A byte blob that might hold a JPEG, possibly after a short private header.
    void blob(uint64_t at, uint64_t length) {
        auto head = src_.read(at, 64);
        if (!head) return;
        const auto skip = chars(*head).find("\xff\xd8\xff"sv);
        if (skip != std::string_view::npos && skip < length) add(at + skip, length - skip);
    }

    void directory(const Job& job) {
        const auto& c = job.ctx;
        if (!job.at || !seen_.insert(job.at).second) return;
        ++ifds_;
        auto head = src_.read(job.at, 2);
        if (!head || head->size() < 2) return;
        const size_t declared = rd16(*head, 0, c.little);
        if (declared > (job.kind == Kind::maker ? maxNoteEntries : maxEntries)) return;
        auto table = src_.read(job.at + 2, declared * 12 + 4);
        if (!table) return;
        const Bytes t = *table;
        const size_t n = std::min(declared, t.size() / 12);
        if (job.kind == Kind::maker && !plausibleEntries(t, n, c.little)) return;
        Tags tags;
        for (size_t k = 0; k < n; ++k) entry(job, t.subspan(12 * k, 12), tags);
        conclude(job, tags);
        if (job.kind == Kind::image && n == declared && t.size() >= declared * 12 + 4)
            if (const uint64_t next = rd32(t, declared * 12, c.little); next)
                push({c, c.base + next, Kind::image, false, job.depth});
    }

    void entry(const Job& job, Bytes raw, Tags& tags) {
        const auto& c = job.ctx;
        Entry e;
        e.tag = rd16(raw, 0, c.little);
        e.type = rd16(raw, 2, c.little);
        e.count = rd32(raw, 4, c.little);
        e.field = rd32(raw, 8, c.little);
        if (e.type < 1 || e.type > 13 || !e.count) return;
        std::copy_n(raw.begin() + 8, 4, e.inlined.begin());
        switch (job.kind) {
        case Kind::image: imageTag(job, e, tags); break;
        case Kind::exif: exifTag(job, e); break;
        case Kind::maker: makerTag(job, e, tags); break;
        }
        unnamedBlob(job, e);
    }

    void imageTag(const Job& job, const Entry& e, Tags& t) {
        const auto& c = job.ctx;
        switch (e.tag) {
        case 0x00FE: t.subfile = scalar(c, e); break;
        case 0x0100: t.width = scalar(c, e); break;
        case 0x0101: t.height = scalar(c, e); break;
        case 0x0102: t.bits = scalar(c, e); break;
        case 0x0103: t.compression = scalar(c, e); break;
        case 0x0106: t.photometric = scalar(c, e); break;
        case 0x0111: t.strips = list(c, e, 1024); break;
        case 0x0115: t.samples = scalar(c, e); break;
        case 0x0117: t.counts = list(c, e, 1024); break;
        case 0x011C: t.planar = scalar(c, e); break;
        case 0x0201: t.jpegStart = scalar(c, e); break;
        case 0x0202: t.jpegLength = scalar(c, e); break;
        case 0x014A:
            if (job.depth < maxDepth)
                for (const auto sub : list(c, e, 16)) push({c, c.base + sub, Kind::image, false, job.depth + 1});
            break;
        case 0x8769:
            if (job.depth < maxDepth) push({c, c.base + scalar(c, e), Kind::exif, false, job.depth + 1});
            break;
        case 0xC614: uniqueModel_ = text(c, e); break;
        case 0xC630:
            if (e.type == 5 && e.count >= 4) {
                const auto d = fetch(c, e, 32);
                dngLens_ = lensText(valueAt(d, 5, 0, c.little), valueAt(d, 5, 1, c.little), valueAt(d, 5, 2, c.little),
                                    valueAt(d, 5, 3, c.little));
            }
            break;
        default: break;
        }
        if (!job.first) return;
        if (e.tag == 0x0112) {
            const auto v = scalar(c, e);
            if (v >= 1 && v <= 8) meta.orientation = static_cast<int>(v);
        } else if (e.tag == 0x010F) meta.make = text(c, e);
        else if (e.tag == 0x0110) meta.model = text(c, e);
        else if (e.tag == 0x0131) meta.software = text(c, e);
        else if (e.tag == 0x0132) dateImage_ = exifDate(text(c, e));
        else if (c.vendor == Vendor::panasonic && e.tag >= 4 && e.tag <= 7) {   // RW2 sensor borders
            border_[e.tag - 4] = scalar(c, e);
            ++borders_;
        }
    }
    std::array<uint32_t, 4> border_{};   // top, left, bottom, right
    int borders_{};

    void exifTag(const Job& job, const Entry& e) {
        const auto& c = job.ctx;
        switch (e.tag) {
        case 0x829A: meta.exposure = real(c, e); break;
        case 0x829D: meta.aperture = real(c, e); break;
        case 0x8827: meta.iso = static_cast<uint32_t>(std::clamp(real(c, e), 0.0, 1.0e7)); break;
        case 0x8832: case 0x8833:
            if (!isoFallback_) isoFallback_ = static_cast<uint32_t>(std::clamp(real(c, e), 0.0, 1.0e7));
            break;
        case 0x9003: dateOriginal_ = exifDate(text(c, e)); break;
        case 0x9004: dateDigitized_ = exifDate(text(c, e)); break;
        case 0x9201: shutterApex_ = real(c, e); hasShutterApex_ = e.type == 10 || e.type == 5; break;
        case 0x9202: apertureApex_ = real(c, e); hasApertureApex_ = e.type == 5 || e.type == 10; break;
        case 0x920A: meta.focal = real(c, e); break;
        case 0xA002: exifW_ = scalar(c, e); break;
        case 0xA003: exifH_ = scalar(c, e); break;
        case 0xA432:
            if (e.type == 5 && e.count >= 4) {
                const auto d = fetch(c, e, 32);
                lensSpec_ = lensText(valueAt(d, 5, 0, c.little), valueAt(d, 5, 1, c.little), valueAt(d, 5, 2, c.little),
                                     valueAt(d, 5, 3, c.little));
            }
            break;
        case 0xA434: meta.lens = text(c, e); break;
        case 0x927C: note(job, e); break;
        default: break;
        }
    }

    Vendor vendorOf(const Job& job) const {
        const auto& make = meta.make;
        const auto has = [&](std::string_view word) {
            return std::ranges::search(make, word, [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == b; })
                       .begin() != make.end();
        };
        if (has("canon")) return Vendor::canon;
        if (has("minolta") || has("konica")) return Vendor::minolta;
        if (has("nikon")) return Vendor::nikon;
        return job.ctx.vendor;
    }

    void note(const Job& job, const Entry& e) {
        if (e.count < 12 || e.total() <= 4 || job.depth >= maxDepth) return;
        const auto& main = job.ctx;
        const uint64_t at = main.base + e.field;
        auto head = src_.read(at, 32);
        if (!head || head->size() < 12) return;
        const Bytes h = *head;
        const auto s = chars(h);
        Ctx c = main;
        uint64_t ifd = at;
        const auto order = [&](size_t i) { return s.substr(i, 2) == "II"; };
        if (s.starts_with("Nikon\0"sv)) {
            c.vendor = Vendor::nikon;
            if (octet(h, 6) >= 2 && h.size() >= 18 && (s.substr(10, 2) == "II" || s.substr(10, 2) == "MM")) {
                c.base = at + 10;
                c.little = order(10);
                ifd = c.base + rd32(h, 14, c.little);
            } else ifd = at + 8;
        } else if (s.starts_with("OLYMPUS\0"sv) || s.starts_with("OM SYSTEM\0"sv)) {
            const size_t header = s[0] == 'O' && s[1] == 'L' ? 8 : 12;
            c.vendor = Vendor::olympus;
            c.base = at;
            c.little = order(header);
            ifd = at + header + 4;
        } else if (s.starts_with("OLYMP\0"sv)) {
            c.vendor = Vendor::olympus;
            ifd = at + 8;
        } else if (s.starts_with("SONY "sv)) {
            c.vendor = Vendor::sony;
            ifd = at + 12;
        } else if (s.starts_with("AOC\0"sv)) {
            c.vendor = Vendor::pentax;
            c.little = order(4);
            ifd = at + 6;
        } else if (s.starts_with("PENTAX \0"sv)) {
            c.vendor = Vendor::pentax;
            c.base = at;
            c.little = order(8);
            ifd = at + 10;
        } else if (s.starts_with("Panasonic\0"sv)) {
            c.vendor = Vendor::panasonic;
            ifd = at + 12;
        } else if (s.starts_with("FUJIFILM"sv)) {
            c.vendor = Vendor::fuji;
            c.base = at;
            c.little = true;
            ifd = at + rd32(h, 8, true);
        } else if (s.starts_with("SIGMA\0"sv) || s.starts_with("FOVEON\0"sv)) {
            c.vendor = Vendor::sigma;
            ifd = at + 10;
        } else c.vendor = vendorOf(job);
        push({c, ifd, Kind::maker, false, job.depth + 1});
    }

    void makerTag(const Job& job, const Entry& e, Tags& t) {
        const auto& c = job.ctx;
        switch (c.vendor) {
        case Vendor::nikon:
            if (e.tag == 0x0011 && job.depth < maxDepth) push({c, c.base + scalar(c, e), Kind::image, false, job.depth + 1});
            else if (e.tag == 0x0084 && e.type == 5 && e.count >= 4) {
                const auto d = fetch(c, e, 32);
                noteLens_ = lensText(valueAt(d, 5, 0, c.little), valueAt(d, 5, 1, c.little), valueAt(d, 5, 2, c.little),
                                     valueAt(d, 5, 3, c.little));
            } else if (e.tag == 0x0002 && e.count >= 2 && !isoFallback_)
                isoFallback_ = static_cast<uint32_t>(std::clamp(real(c, e, 1), 0.0, 1.0e7));
            break;
        case Vendor::olympus:
            if (e.tag == 0x2020 && job.depth < maxDepth) {
                auto settings = c;
                settings.vendor = Vendor::olympusSettings;
                push({settings, c.base + scalar(c, e), Kind::maker, false, job.depth + 1});
            } else if (e.tag == 0x0100) blob(c.base + e.field, e.count);
            else if (e.tag == 0x0088) t.pairStart = scalar(c, e);
            else if (e.tag == 0x0089) t.pairLength = scalar(c, e);
            break;
        case Vendor::olympusSettings:
            if (e.tag == 0x0101) t.pairStart = scalar(c, e);
            else if (e.tag == 0x0102) t.pairLength = scalar(c, e);
            break;
        case Vendor::pentax:
            if (e.tag == 0x0004) t.pairStart = scalar(c, e);
            else if (e.tag == 0x0003) t.pairLength = scalar(c, e);
            break;
        case Vendor::minolta:
            if (e.tag == 0x0088) t.pairStart = scalar(c, e);
            else if (e.tag == 0x0089) t.pairLength = scalar(c, e);
            break;
        case Vendor::canon:
            if (e.tag == 0x0095) noteLens_ = text(c, e);
            break;
        default: break;
        }
    }

    // Large opaque byte arrays sometimes are JPEG previews (RW2 JpgFromRaw, Sony PreviewImage, ...).
    void unnamedBlob(const Job& job, const Entry& e) {
        if ((e.type != 7 && e.type != 1) || e.count < minBlob || e.count > maxJpegBytes) return;
        switch (e.tag) {
        case 0x927C: case 0x02BC: case 0x8773: case 0x83BB: case 0x8649: case 0x9286: case 0xC634: case 0xC68B: return;
        default: break;
        }
        if (job.kind == Kind::maker && job.ctx.vendor == Vendor::olympus && e.tag == 0x0100) return;
        blob(job.ctx.base + e.field, e.count);
    }

    // Everything an image directory told us, turned into candidates and size facts.
    void conclude(const Job& job, Tags& t) {
        const auto& c = job.ctx;
        if (job.kind == Kind::image && t.width && t.height && !(t.subfile & 1)) {
            if (uint64_t(t.width) * t.height > uint64_t(mainW_) * mainH_) {
                mainW_ = t.width;
                mainH_ = t.height;
            }
        }
        if (t.jpegStart && t.jpegLength) add(c.base + t.jpegStart, t.jpegLength);
        if (t.pairStart && t.pairLength) {
            add(c.base + t.pairStart, t.pairLength);
            if (c.base != base_) add(base_ + t.pairStart, t.pairLength);
        }
        if (t.strips.empty()) return;
        uint64_t total = t.counts.empty() ? 0 : t.counts[0];
        bool contiguous = t.counts.size() == t.strips.size();
        for (size_t i = 1; i < t.strips.size() && contiguous; ++i) {
            contiguous = t.strips[i] == t.strips[i - 1] + t.counts[i - 1];
            total += t.counts[i];
        }
        if (t.strips.size() > 1 && !contiguous) total = t.counts.empty() ? 0 : t.counts[0];
        if (t.compression == 6 || t.compression == 7) {
            add(c.base + t.strips[0], total);
        } else if (t.compression == 1 && t.photometric == 2 && t.samples == 3 && t.bits == 8 && t.planar == 1 &&
                   validImage(t.width, t.height) && uint64_t(t.width) * t.height <= 4 * MiB && contiguous) {
            const uint64_t need = uint64_t(t.width) * 3 * t.height;
            if (total >= need) add(c.base + t.strips[0], need, t.width, t.height, t.width * 3);
        }
    }

    void finish() {
        if (!meta.iso) meta.iso = isoFallback_;
        if (!meta.exposure && hasShutterApex_) meta.exposure = std::exp2(-shutterApex_);
        if (!meta.aperture && hasApertureApex_) meta.aperture = std::exp2(apertureApex_ / 2);
        if (meta.date.empty()) meta.date = !dateOriginal_.empty() ? dateOriginal_ : !dateDigitized_.empty() ? dateDigitized_ : dateImage_;
        if (meta.lens.empty()) meta.lens = !lensSpec_.empty() ? lensSpec_ : !noteLens_.empty() ? noteLens_ : dngLens_;
        if (meta.model.empty()) meta.model = uniqueModel_;
        if (borders_ == 4 && border_[3] > border_[1] && border_[2] > border_[0] &&
            plausibleSize(border_[3] - border_[1], border_[2] - border_[0])) {
            meta.width = border_[3] - border_[1];
            meta.height = border_[2] - border_[0];
        } else if (plausibleSize(exifW_, exifH_)) {
            meta.width = exifW_;
            meta.height = exifH_;
        } else if (plausibleSize(mainW_, mainH_)) {
            meta.width = mainW_;
            meta.height = mainH_;
        }
    }
};
}

TiffHeader tiffHeader(Bytes b) {
    TiffHeader h;
    if (b.size() < 8) return h;
    const auto s = chars(b);
    if (!s.starts_with("II") && !s.starts_with("MM")) return h;
    const bool little = s[0] == 'I';
    const auto magic = rd16(b, 2, little);
    if (magic != 42 && magic != 0x4F52 && magic != 0x5352 && magic != 0x55) return h;
    h.ok = true;
    h.little = little;
    h.magic = magic;
    h.ifd0 = rd32(b, 4, little);
    return h;
}

bool bigTiffHeader(Bytes b) {
    const auto s = chars(b);
    if (b.size() < 16 || (!s.starts_with("II") && !s.starts_with("MM"))) return false;
    const bool little = s[0] == 'I';
    return rd16(b, 2, little) == 43 && rd16(b, 4, little) == 8;
}

void walkTiff(Source& src, uint64_t base, Start start, Meta& meta, std::vector<Candidate>& found) {
    auto head = src.read(base, 16);
    if (!head) return;
    const auto h = tiffHeader(*head);
    if (!h.ok || h.ifd0 < 8) return;
    Walker walker(src, base, found);
    Ctx ctx{base, h.little, start == Start::canon ? Vendor::canon : h.magic == 0x55 ? Vendor::panasonic : Vendor::generic};
    const Kind kind = start == Start::tiff ? Kind::image : start == Start::exif ? Kind::exif : Kind::maker;
    walker.meta.make = meta.make;
    walker.push({ctx, base + h.ifd0, kind, start == Start::tiff, 0});
    walker.run();
    meta.fill(walker.meta);
}

int exifOrientation(Bytes t) {
    const auto h = tiffHeader(t);
    if (!h.ok) return 0;
    const auto n = std::min<uint32_t>(rd16(t, h.ifd0, h.little), maxEntries);
    for (uint32_t k = 0; k < n; ++k) {
        const uint64_t at = uint64_t(h.ifd0) + 2 + 12ull * k;
        if (rd16(t, at, h.little) != 0x0112) continue;
        const auto v = rd16(t, at + 8, h.little);
        return v >= 1 && v <= 8 ? static_cast<int>(v) : 0;
    }
    return 0;
}
}
