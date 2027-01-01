#pragma once
#include "harness.h"
#include <climits>
#include <functional>

// Fixture helpers shared by the toolpath/CAD tests. Everything goes through the public handler interface:
// the tool_* readers are compiled only into visual_core, so the tests see documents, properties and bitmaps.
namespace tests::tp {
using namespace eve;

inline std::string base64(Bytes data) {
    static constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < data.size(); i += 3) {
        const unsigned a = octet(data, i), b = i + 1 < data.size() ? octet(data, i + 1) : 0,
                       c = i + 2 < data.size() ? octet(data, i + 2) : 0;
        const unsigned v = a << 16 | b << 8 | c;
        out += alphabet[v >> 18 & 63];
        out += alphabet[v >> 12 & 63];
        out += i + 1 < data.size() ? alphabet[v >> 6 & 63] : '=';
        out += i + 2 < data.size() ? alphabet[v & 63] : '=';
    }
    return out;
}

// `; thumbnail begin WxH SIZE` + `; ` prefixed base64 lines + `; thumbnail end`, as the slicers write them.
inline std::string thumbnailBlock(std::string_view tag, UINT w, UINT h, const Buffer& data, std::string_view eol = "\n",
                                  char cross = 'x', size_t columns = 78) {
    const auto text = base64(data);
    std::string out;
    out += std::format("; {} begin {}{}{} {}", tag, w, cross, h, text.size());
    out += eol;
    for (size_t i = 0; i < text.size(); i += columns) {
        out += "; ";
        out += text.substr(i, columns);
        out += eol;
    }
    out += std::format("; {} end", tag);
    out += eol;
    out += ";";
    out += eol;
    return out;
}

// QOI encoder (all operations: run, index, diff, luma, rgb) for 3-channel pictures.
inline Buffer qoi(UINT w, UINT h, const std::vector<std::array<BYTE, 3>>& pixels) {
    Buffer out;
    const auto u8 = [&](unsigned v) { out.push_back(static_cast<std::byte>(v & 255)); };
    for (const char c : std::string_view("qoif")) u8(static_cast<unsigned char>(c));
    for (const UINT v : {w, h})
        for (int shift = 24; shift >= 0; shift -= 8) u8(v >> shift);
    u8(3);
    u8(0);
    std::array<std::array<BYTE, 4>, 64> index{};
    std::array<BYTE, 4> previous{0, 0, 0, 255};
    unsigned run = 0;
    const auto flush = [&] {
        if (run) u8(0xC0 | (run - 1));
        run = 0;
    };
    for (const auto& rgb : pixels) {
        const std::array<BYTE, 4> px{rgb[0], rgb[1], rgb[2], 255};
        if (px == previous) {
            if (++run == 62) flush();
            continue;
        }
        flush();
        const unsigned slot = (px[0] * 3 + px[1] * 5 + px[2] * 7 + px[3] * 11) % 64;
        if (index[slot] == px) {
            u8(slot);
        } else {
            index[slot] = px;
            const int dr = static_cast<int8_t>(static_cast<BYTE>(px[0] - previous[0])),
                      dg = static_cast<int8_t>(static_cast<BYTE>(px[1] - previous[1])),
                      db = static_cast<int8_t>(static_cast<BYTE>(px[2] - previous[2]));
            if (dr >= -2 && dr <= 1 && dg >= -2 && dg <= 1 && db >= -2 && db <= 1) {
                u8(0x40 | (dr + 2) << 4 | (dg + 2) << 2 | (db + 2));
            } else if (dg >= -32 && dg <= 31 && dr - dg >= -8 && dr - dg <= 7 && db - dg >= -8 && db - dg <= 7) {
                u8(0x80 | (dg + 32));
                u8((dr - dg + 8) << 4 | (db - dg + 8));
            } else {
                u8(0xFE);
                u8(px[0]);
                u8(px[1]);
                u8(px[2]);
            }
        }
        previous = px;
    }
    flush();
    for (int i = 0; i < 7; ++i) u8(0);
    u8(1);
    return out;
}

inline std::wstring detail(const Properties& p, std::wstring_view label) {
    for (const auto& [key, value] : p.details)
        if (key == label) return value;
    return {};
}
inline bool hasDetail(const Properties& p, std::wstring_view label) {
    return std::ranges::any_of(p.details, [&](const auto& item) { return item.first == label; });
}

inline std::array<BYTE, 3> rgbAt(const Bitmap& image, UINT x, UINT y) {   // R, G, B
    const auto p = pixel(image, x, y);
    return {p[2], p[1], p[0]};
}
// True when some pixel is within `tolerance` of 0xRRGGBB on every channel.
inline bool hasColor(const Bitmap& image, UINT rgb, int tolerance = 0) {
    const int r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    for (size_t i = 0; i < size_t(image.width) * image.height; ++i) {
        const BYTE* p = image.bits + 4 * i;
        if (p[3] == 255 && std::abs(p[2] - r) <= tolerance && std::abs(p[1] - g) <= tolerance &&
            std::abs(p[0] - b) <= tolerance)
            return true;
    }
    return false;
}
// Pixels that are clearly coloured (not the grey-blue background, grid or text) inside [x0,x1) x [y0,y1).
struct Ink {
    size_t count = 0;
    int topY = INT_MAX, bottomY = -1, left = INT_MAX, right = -1;
    std::array<BYTE, 3> top{}, bottom{};    // R, G, B of a pixel on the highest and the lowest row
};
inline Ink coloured(const Bitmap& image, UINT x0, UINT y0, UINT x1, UINT y1, int spread = 70) {
    Ink ink;
    for (UINT y = y0; y < std::min(y1, image.height); ++y)
        for (UINT x = x0; x < std::min(x1, image.width); ++x) {
            const auto rgb = rgbAt(image, x, y);
            const int hi = std::max({rgb[0], rgb[1], rgb[2]}), lo = std::min({rgb[0], rgb[1], rgb[2]});
            if (hi - lo < spread || pixel(image, x, y)[3] != 255) continue;
            ++ink.count;
            ink.left = std::min(ink.left, static_cast<int>(x));
            ink.right = std::max(ink.right, static_cast<int>(x));
            if (static_cast<int>(y) < ink.topY) ink.topY = static_cast<int>(y), ink.top = rgb;
            if (static_cast<int>(y) > ink.bottomY) ink.bottomY = static_cast<int>(y), ink.bottom = rgb;
        }
    return ink;
}
// Mean R, G and B of the coloured pixels on the rows [y0, y1) (all columns left of `x1`).
inline std::array<double, 3> meanColour(const Bitmap& image, UINT x1, UINT y0, UINT y1, int spread = 70) {
    std::array<double, 3> sum{};
    size_t n = 0;
    for (UINT y = y0; y < std::min(y1, image.height); ++y)
        for (UINT x = 0; x < std::min(x1, image.width); ++x) {
            const auto rgb = rgbAt(image, x, y);
            const int hi = std::max({rgb[0], rgb[1], rgb[2]}), lo = std::min({rgb[0], rgb[1], rgb[2]});
            if (hi - lo < spread || pixel(image, x, y)[3] != 255) continue;
            for (size_t k = 0; k < 3; ++k) sum[k] += rgb[k];
            ++n;
        }
    if (n) for (auto& v : sum) v /= static_cast<double>(n);
    return sum;
}
// Counts pixels whose strongest channel beats both others by at least `margin` (0 = red, 1 = green, 2 = blue);
// the bottom-right corner is skipped because thumbnails carry a file-type badge there.
inline size_t dominant(const Bitmap& image, size_t channel, int margin = 60) {
    size_t n = 0;
    for (UINT y = 0; y < image.height; ++y)
        for (UINT x = 0; x < image.width; ++x) {
            if (x * 10 >= image.width * 6 && y * 10 >= image.height * 6) continue;
            const auto rgb = rgbAt(image, x, y);
            bool wins = true;
            for (size_t k = 0; k < 3; ++k) wins = wins && (k == channel || rgb[channel] >= rgb[k] + margin);
            n += wins && pixel(image, x, y)[3] == 255;
        }
    return n;
}

inline void expectEqual(const std::wstring& actual, std::wstring_view expected, const char* file, int line) {
    if (actual != expected)
        throw std::runtime_error(std::format("{}:{}: expected \"{}\" but found \"{}\"", file, line, narrow(expected), narrow(actual)));
}
inline void expectContains(const std::wstring& actual, std::wstring_view part, const char* file, int line) {
    if (!actual.contains(part))
        throw std::runtime_error(std::format("{}:{}: \"{}\" does not contain \"{}\"", file, line, narrow(actual), narrow(part)));
}
#define CHECK_TEXT(actual, expected) ::tests::tp::expectEqual((actual), (expected), __FILE__, __LINE__)
#define CHECK_HAS(actual, part) ::tests::tp::expectContains((actual), (part), __FILE__, __LINE__)

// A stream whose content is generated on demand, so that "huge" files cost nothing; counts the bytes asked for.
struct GeneratedStream final : IByteStream {
    uint64_t total;
    std::function<void(uint64_t offset, char* out, size_t length)> fill;
    mutable uint64_t requested = 0;
    GeneratedStream(uint64_t size, std::function<void(uint64_t, char*, size_t)> generator)
        : total(size), fill(std::move(generator)) {}
    uint64_t size() const override { return total; }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (offset >= total) return Buffer{};
        length = static_cast<size_t>(std::min<uint64_t>(length, total - offset));
        requested += length;
        Buffer out(length);
        fill(offset, reinterpret_cast<char*>(out.data()), length);
        return out;
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};
inline Document openStream(std::string ext, std::shared_ptr<IByteStream> stream, bool french = false) {
    auto doc = take(HandlerRegistry{}.open(std::move(ext), std::move(stream)));
    doc.language = take(Language::parse(french ? "fr" : "en"));
    return doc;
}
// True when the extension is served by this build (the optional 3D/CAD group can be compiled out).
inline bool available(std::string_view ext) { return HandlerRegistry{}.lookup(ext) != nullptr; }

inline Properties props(const Document& doc) { return take(doc.handler->read_properties(doc)); }
inline Bitmap thumb(const Document& doc, UINT side) {
    auto image = take(doc.handler->render_thumbnail(doc, side));
    validate(image, side);
    return image;
}
inline Bitmap preview(const Document& doc, UINT side) {
    auto image = take(doc.handler->render_preview(doc, side));
    validate(image, side);
    return image;
}
// Whether the registry opens `data` as `ext`, i.e. whether the handler's probe accepts the content.
inline bool accepted(std::string ext, Bytes data) {
    return HandlerRegistry{}.open(std::move(ext), take(IByteStream::fromMemory(data))).has_value();
}
inline bool accepted(std::string ext, std::string_view text) { return accepted(std::move(ext), bytes(text)); }
inline bool same(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height &&
           std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}
// The same text with every line ending replaced (LF -> `eol`).
inline std::string withEol(std::string_view text, std::string_view eol) {
    std::string out;
    for (const char c : text) {
        if (c == '\n') out += eol;
        else out += c;
    }
    return out;
}
}
