#pragma once
#include "core.h"
#include <chrono>
#include <optional>

// Building blocks of the RAW handler: bounded random access, the metadata/preview model and the JPEG, TIFF and
// container walkers that fill it. Every read is clamped to the file and charged to a budget, every loop has a cap.
namespace eve::raw {
inline constexpr size_t maxJpegBytes = 16 * MiB;   // largest embedded JPEG that is read and decoded
inline constexpr uint64_t scanBytes = 16 * MiB;    // window of the last-resort JPEG scanner (head, and tail when needed)
inline constexpr size_t maxCandidates = 32;        // previews examined per file
inline constexpr UINT minPreviewSide = 8;          // smaller "JPEGs" are noise

// Reported sensor/image sizes are display facts only (nothing is allocated from them), so they may exceed what is decoded.
inline bool plausibleSize(uint64_t width, uint64_t height) noexcept {
    return width && height && width <= 100000 && height <= 100000 && width * height <= (1ull << 30);
}

// Integer at `i` (n = 1..4 bytes); 0 when the range is outside `b`, so walkers never throw on damaged input.
inline uint32_t rd(Bytes b, uint64_t i, size_t n, bool little) noexcept {
    if (i > b.size() || n > b.size() - i || n > 4) return 0;
    uint32_t v = 0;
    for (size_t k = 0; k < n; ++k)
        v |= static_cast<uint32_t>(octet(b, static_cast<size_t>(i) + k)) << (8 * (little ? k : n - 1 - k));
    return v;
}
inline uint32_t rd16(Bytes b, uint64_t i, bool little) noexcept { return rd(b, i, 2, little); }
inline uint32_t rd32(Bytes b, uint64_t i, bool little) noexcept { return rd(b, i, 4, little); }

// Random access over the document: the prefix already in memory first, then ranged stream reads. The memory form
// lets the TIFF walker read an EXIF block that was cut out of a JPEG.
class Source {
    const Document* doc_{};
    Bytes memory_{};
    uint64_t budget_ = 192 * MiB;
public:
    explicit Source(const Document& doc) : doc_(&doc) {}
    explicit Source(Bytes memory) : memory_(memory) {}
    [[nodiscard]] uint64_t size() const noexcept { return doc_ ? doc_->stream->size() : memory_.size(); }
    // Bytes [offset, offset + length), clamped to the end of the file (so the result can be shorter).
    [[nodiscard]] Result<Buffer> read(uint64_t offset, size_t length) {
        const auto total = size();
        if (offset > total) return fail("Offset beyond the end of the file");
        length = static_cast<size_t>(std::min<uint64_t>(length, total - offset));
        if (length > budget_) return fail("Read budget exhausted", E_FAIL);
        budget_ -= length;
        const Bytes have = doc_ ? Bytes(doc_->data) : memory_;
        if (offset + length <= have.size())
            return Buffer(have.begin() + static_cast<ptrdiff_t>(offset),
                          have.begin() + static_cast<ptrdiff_t>(offset + length));
        return doc_->stream->read(offset, length);
    }
};

struct Meta {
    std::string make, model, lens, software, date;   // ASCII/UTF-8; `date` is "YYYY-MM-DD HH:MM:SS" when well formed
    double exposure{}, aperture{}, focal{};          // seconds, f-number, millimetres; 0 = unknown
    uint32_t iso{};
    UINT width{}, height{};                          // full image in sensor orientation; 0 = unknown
    int orientation{};                               // EXIF 1..8; 0 = unknown
    // Takes over what `other` knows and this record lacks.
    void fill(const Meta& other) {
        const auto text = [](std::string& mine, const std::string& theirs) { if (mine.empty()) mine = theirs; };
        text(make, other.make); text(model, other.model); text(lens, other.lens);
        text(software, other.software); text(date, other.date);
        if (!exposure) exposure = other.exposure;
        if (!aperture) aperture = other.aperture;
        if (!focal) focal = other.focal;
        if (!iso) iso = other.iso;
        if (!width || !height) { width = other.width; height = other.height; }
        if (!orientation) orientation = other.orientation;
    }
    [[nodiscard]] bool any() const {
        return !make.empty() || !model.empty() || !lens.empty() || !date.empty() || exposure || aperture || focal ||
               iso || width || orientation;
    }
};

// A place in the file that may hold a preview: a JPEG stream, or uncompressed 8-bit RGB rows (`rowBytes` != 0).
struct Candidate {
    uint64_t offset{};
    uint64_t length{};       // 0 = unknown, measured when the JPEG is read
    UINT width{}, height{};  // known once validated (containers may preset them for RGB rows)
    uint32_t rowBytes{};
    int orientation{};       // EXIF orientation found inside the JPEG itself; 0 = none
    uint32_t exifAt{}, exifSize{};   // the JPEG's own EXIF (TIFF block), relative to `offset`; 0 = none
    bool truncated{};        // the declared or real end lies beyond the end of the file
    [[nodiscard]] uint64_t area() const noexcept { return uint64_t(width) * height; }
    [[nodiscard]] UINT longest() const noexcept { return std::max(width, height); }
};

enum class Format { none, tiff, bigTiff, raf, cr3, crw, mrw, x3f };

struct Layout {
    Format format{};
    Meta meta;                           // container + EXIF data, completed from the best previews' own EXIF
    std::vector<Candidate> candidates;   // validated, offsets unique, largest first
};

// Registers a preview unless the place is known already or the list is full.
inline void addCandidate(std::vector<Candidate>& list, uint64_t offset, uint64_t length, UINT width = 0, UINT height = 0,
                         uint32_t rowBytes = 0) {
    if (list.size() >= maxCandidates || !offset) return;
    for (const auto& known : list)
        if (known.offset == offset && known.rowBytes == rowBytes) return;
    Candidate c;
    c.offset = offset;
    c.length = length;
    c.width = width;
    c.height = height;
    c.rowBytes = rowBytes;
    list.push_back(c);
}

// Printable text of a fixed-size, NUL-padded field (control characters become spaces, ends trimmed).
inline std::string cleanText(Bytes d) {
    std::string out;
    for (const auto byte : d) {
        const auto c = std::to_integer<unsigned char>(byte);
        if (!c) break;
        out.push_back(c < 0x20 ? ' ' : static_cast<char>(c));
    }
    const auto first = out.find_first_not_of(' ');
    if (first == out.npos) return {};
    out.erase(0, first);
    out.erase(out.find_last_not_of(' ') + 1);
    return out;
}

// "YYYY-MM-DD HH:MM:SS" (UTC) of a Unix time; empty when it is zero or absurd.
inline std::string unixDate(uint64_t seconds) {
    if (!seconds || seconds > 4102444800ull) return {};
    return std::format("{:%Y-%m-%d %H:%M:%S}", std::chrono::sys_seconds{std::chrono::seconds{static_cast<int64_t>(seconds)}});
}
}
