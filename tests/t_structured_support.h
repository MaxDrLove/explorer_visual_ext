#pragma once
#include "harness.h"
#include "struct_common.h"
#include <cmath>
#include <functional>
#include <optional>

// Helpers shared by the structured-document tests (notebooks, HTTP archives, maps). Everything lives in tests::sdoc so
// that no name can collide with the other test files that are linked into the same executable.
namespace tests::sdoc {
using namespace eve;

inline std::string base64(Bytes data, size_t wrap = 0, std::string_view lineBreak = "\\n") {
    static constexpr char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(data.size() * 4 / 3 + 8);
    size_t column = 0;
    const auto emit = [&](char c) {
        out += c;
        if (wrap && ++column == wrap) {
            out += lineBreak;
            column = 0;
        }
    };
    for (size_t i = 0; i < data.size(); i += 3) {
        const unsigned a = std::to_integer<unsigned>(data[i]);
        const unsigned b = i + 1 < data.size() ? std::to_integer<unsigned>(data[i + 1]) : 0;
        const unsigned c = i + 2 < data.size() ? std::to_integer<unsigned>(data[i + 2]) : 0;
        emit(table[a >> 2]);
        emit(table[((a & 3) << 4) | (b >> 4)]);
        emit(i + 1 < data.size() ? table[((b & 15) << 2) | (c >> 6)] : '=');
        emit(i + 2 < data.size() ? table[c & 63] : '=');
    }
    return out;
}

// A JSON string literal for `s` (control characters escaped).
inline std::string jsonString(std::string_view s) {
    std::string out = "\"";
    for (const unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) out += std::format("\\u{:04x}", c);
            else out += static_cast<char>(c);
        }
    }
    return out + '"';
}
// A notebook-style source: one string, or an array whose elements keep their trailing newline.
inline std::string sourceOf(std::string_view text, bool array) {
    if (!array) return jsonString(text);
    std::string out = "[";
    size_t start = 0;
    bool first = true;
    while (start < text.size()) {
        auto end = text.find('\n', start);
        end = end == text.npos ? text.size() : end + 1;
        if (!first) out += ',';
        out += jsonString(text.substr(start, end - start));
        first = false;
        start = end;
    }
    return out + ']';
}

inline std::optional<std::wstring> detail(const Properties& p, std::wstring_view label) {
    for (const auto& [key, value] : p.details)
        if (key == label) return value;
    return std::nullopt;
}
inline std::wstring detailOrEmpty(const Properties& p, std::wstring_view label) { return detail(p, label).value_or(L""); }

inline Document openText(std::string ext, std::string_view text) { return open(std::move(ext), bytes(text)); }
inline Document openEnglishText(std::string ext, std::string_view text) { return openEnglish(std::move(ext), bytes(text)); }

inline PreviewPage page(const Document& doc, UINT side, size_t first = 0) {
    return take(doc.handler->render_preview_page(doc, side, first));
}
inline Bitmap thumb(const Document& doc, UINT side) { return take(doc.handler->render_thumbnail(doc, side)); }
inline Properties props(const Document& doc) { return take(doc.handler->read_properties(doc)); }

// ---- pixels ----------------------------------------------------------------------------------------------------
inline bool isColor(const Bitmap& image, UINT x, UINT y, UINT rgb, int tolerance = 6) {
    if (x >= image.width || y >= image.height) return false;
    const auto p = pixel(image, x, y);
    return p[3] == 255 && std::abs(int(p[2]) - int((rgb >> 16) & 255)) <= tolerance &&
           std::abs(int(p[1]) - int((rgb >> 8) & 255)) <= tolerance && std::abs(int(p[0]) - int(rgb & 255)) <= tolerance;
}
inline size_t countColor(const Bitmap& image, UINT rgb, int tolerance = 6) {
    size_t n = 0;
    for (UINT y = 0; y < image.height; ++y)
        for (UINT x = 0; x < image.width; ++x) n += isColor(image, x, y, rgb, tolerance);
    return n;
}
// Pixels of `rgb` inside the rectangle [x0,x1) x [y0,y1).
inline size_t countColorIn(const Bitmap& image, UINT rgb, UINT x0, UINT y0, UINT x1, UINT y1, int tolerance = 6) {
    size_t n = 0;
    for (UINT y = y0; y < std::min(y1, image.height); ++y)
        for (UINT x = x0; x < std::min(x1, image.width); ++x) n += isColor(image, x, y, rgb, tolerance);
    return n;
}
struct Point {
    UINT x, y;
};
// Centre of gravity of the pixels of a colour, when there are at least `minimum` of them.
inline std::optional<Point> centroid(const Bitmap& image, UINT rgb, int tolerance = 6, size_t minimum = 1) {
    double sx = 0, sy = 0;
    size_t n = 0;
    for (UINT y = 0; y < image.height; ++y)
        for (UINT x = 0; x < image.width; ++x)
            if (isColor(image, x, y, rgb, tolerance)) {
                sx += x;
                sy += y;
                ++n;
            }
    if (n < minimum || !n) return std::nullopt;
    return Point{static_cast<UINT>(std::lround(sx / static_cast<double>(n))), static_cast<UINT>(std::lround(sy / static_cast<double>(n)))};
}
inline bool identical(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height && std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}
// Fraction of the pixels that differ between two bitmaps of the same size.
inline double difference(const Bitmap& a, const Bitmap& b) {
    CHECK(a.width == b.width && a.height == b.height);
    size_t n = 0;
    for (size_t i = 0; i < size_t(a.width) * a.height; ++i) n += std::memcmp(a.bits + 4 * i, b.bits + 4 * i, 4) != 0;
    return static_cast<double>(n) / (static_cast<double>(a.width) * a.height);
}

// ---- large inputs ------------------------------------------------------------------------------------------------
// A stream that produces its bytes on demand: `head`, then `count` records of exactly `record.size()` bytes each
// (record(i) must have a constant length), then `tail`. Nothing of it is ever held in memory.
struct RecordStream final : IByteStream {
    std::string head, tail;
    uint64_t count = 0;
    size_t recordSize = 0;
    std::function<std::string(uint64_t)> record;
    mutable uint64_t requested = 0, reads = 0;
    uint64_t size() const override { return head.size() + count * recordSize + tail.size(); }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        const uint64_t total = size();
        if (offset >= total) return Buffer{};
        length = static_cast<size_t>(std::min<uint64_t>(length, total - offset));
        requested += length;
        ++reads;
        Buffer out(length);
        std::string piece;
        size_t done = 0;
        while (done < length) {
            const uint64_t at = offset + done;
            piece.clear();
            size_t skip = 0;
            if (at < head.size()) {
                piece = head;
                skip = static_cast<size_t>(at);
            } else if (at < head.size() + count * recordSize) {
                const uint64_t index = (at - head.size()) / recordSize;
                piece = record(index);
                CHECK(piece.size() == recordSize);
                skip = static_cast<size_t>((at - head.size()) % recordSize);
            } else {
                piece = tail;
                skip = static_cast<size_t>(at - head.size() - count * recordSize);
            }
            const size_t n = std::min(piece.size() - skip, length - done);
            std::memcpy(out.data() + done, piece.data() + skip, n);
            done += n;
        }
        return out;
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};
inline Result<Document> openStream(std::string ext, std::shared_ptr<IByteStream> stream) {
    return HandlerRegistry{}.open(std::move(ext), std::move(stream));
}
// A stream that only claims a size: reading any range fails the test, except the 64 KiB probe window.
struct Declared final : IByteStream {
    uint64_t total;
    std::string prefix;
    size_t chunk = 1024;   // bytes of blanks returned by a read beyond the prefix
    mutable uint64_t requested = 0;
    Declared(uint64_t n, std::string p) : total(n), prefix(std::move(p)) {}
    uint64_t size() const override { return total; }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        requested += length;
        if (offset >= prefix.size()) return Buffer(std::min<uint64_t>(length, chunk), std::byte{' '});
        const auto n = std::min<size_t>(length, prefix.size() - static_cast<size_t>(offset));
        return Buffer(bytes(prefix).begin() + static_cast<ptrdiff_t>(offset), bytes(prefix).begin() + static_cast<ptrdiff_t>(offset + n));
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};
}
