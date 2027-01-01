#pragma once
#include "harness.h"
#include <bit>
#include <cmath>
#include <source_location>

// Helpers shared by the t_raster*.cpp files: a byte writer for generating samples in memory, plus shortcuts that open,
// render and inspect them. Nothing here touches the disk or the network.
namespace tests::raster {
using Px = std::array<BYTE, 4>;

struct Out {
    Buffer b;
    Out& u8(uint64_t v) { b.push_back(static_cast<std::byte>(v & 255)); return *this; }
    Out& le(uint64_t v, size_t n) { for (size_t i = 0; i < n; ++i) u8(v >> (8 * i)); return *this; }
    Out& be(uint64_t v, size_t n) { for (size_t i = n; i-- > 0;) u8(v >> (8 * i)); return *this; }
    Out& raw(Bytes r) { b.insert(b.end(), r.begin(), r.end()); return *this; }
    Out& str(std::string_view s) { return raw(bytes(s)); }
    Out& zeros(size_t n) { b.resize(b.size() + n); return *this; }
    Out& f32(float f, bool little = true) {
        const auto u = std::bit_cast<uint32_t>(f);
        return little ? le(u, 4) : be(u, 4);
    }
    Buffer done() { return std::move(b); }
};

inline Buffer octets(std::initializer_list<unsigned> values) {
    Buffer b;
    for (auto v : values) b.push_back(static_cast<std::byte>(v));
    return b;
}
inline Buffer floats(std::initializer_list<float> values, bool little = true) {
    Out o;
    for (auto v : values) o.f32(v, little);
    return o.done();
}
// A zlib stream (RFC 1950) holding `raw`.
inline Buffer zlib(Bytes raw, int level = 6) {
    mz_ulong size = mz_compressBound(static_cast<mz_ulong>(raw.size()));
    Buffer out(size);
    CHECK(mz_compress2(reinterpret_cast<unsigned char*>(out.data()), &size,
                       reinterpret_cast<const unsigned char*>(raw.data()), static_cast<mz_ulong>(raw.size()), level) == MZ_OK);
    out.resize(size);
    return out;
}
// The IEEE half float nearest to `f`, for writing HALF samples.
inline uint16_t toHalf(float f) {
    if (std::isnan(f)) return 0x7e00;
    const auto sign = static_cast<uint16_t>(std::signbit(f) ? 0x8000 : 0);
    const float a = std::fabs(f);
    if (std::isinf(a)) return static_cast<uint16_t>(sign | 0x7c00);
    if (a < 6.103515625e-5f) return static_cast<uint16_t>(sign | std::lround(a * 16777216.f));      // subnormal: 2^-24 units
    int exponent = 0;
    const float fraction = std::frexp(a, &exponent);                                                  // 0.5 <= fraction < 1
    int e = exponent + 14;
    long m = std::lround((fraction * 2 - 1) * 1024);
    if (m == 1024) {
        m = 0;
        ++e;
    }
    return e >= 31 ? static_cast<uint16_t>(sign | 0x7c00) : static_cast<uint16_t>(sign | e << 10 | m);
}
inline Buffer fromHex(std::string_view hex) {
    Buffer out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) out.push_back(static_cast<std::byte>(std::stoi(std::string(hex.substr(i, 2)), nullptr, 16)));
    return out;
}
// The display value of a linear intensity (clamped to 0..1): the sRGB transfer function with white at 1.0.
inline unsigned shown(double linear) {
    const double v = std::clamp(linear, 0.0, 1.0);
    const double s = v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
    return static_cast<unsigned>(std::lround(s * 255));
}

// Decodes `data` as `ext`; thumbnails are never upscaled, so a large `side` returns the image at its native size.
inline Bitmap render(std::string ext, Bytes data, UINT side = 512, bool preview = false) {
    auto d = openEnglish(std::move(ext), data);
    return take(preview ? d.handler->render_preview(d, side) : d.handler->render_thumbnail(d, side));
}
inline Properties props(std::string ext, Bytes data) {
    auto d = openEnglish(std::move(ext), data);
    return take(d.handler->read_properties(d));
}
inline Properties propsFrench(std::string ext, Bytes data) {
    auto d = openFrench(std::move(ext), data);
    return take(d.handler->read_properties(d));
}
inline std::wstring detail(const Properties& p, std::wstring_view label) {
    for (const auto& [name, value] : p.details)
        if (name == label) return value;
    return L"<missing>";
}
inline bool opens(std::string ext, Bytes data) {
    auto stream = IByteStream::fromMemory(data);     // empty input has no stream at all
    return stream && HandlerRegistry{}.open(std::move(ext), std::move(*stream)).has_value();
}
// The sample must open; these return the message of the failed step (and fail the test when the step succeeds).
inline std::string renderError(std::string ext, Bytes data) {
    auto d = openEnglish(std::move(ext), data);
    auto result = d.handler->render_thumbnail(d, 64);
    CHECK(!result);
    return result.error().message;
}
inline std::string propertiesError(std::string ext, Bytes data) {
    auto d = openEnglish(std::move(ext), data);
    auto result = d.handler->read_properties(d);
    CHECK(!result);
    return result.error().message;
}

inline void pix(const Bitmap& image, UINT x, UINT y, unsigned r, unsigned g, unsigned b, unsigned a = 255,
                std::source_location at = std::source_location::current()) {
    if (x >= image.width || y >= image.height)
        throw std::runtime_error(std::format("{}:{}: pixel ({}, {}) is outside the {} x {} image", at.file_name(),
                                             at.line(), x, y, image.width, image.height));
    const auto p = pixel(image, x, y);
    const Px want{static_cast<BYTE>(b), static_cast<BYTE>(g), static_cast<BYTE>(r), static_cast<BYTE>(a)};
    if (p != want)
        throw std::runtime_error(std::format("{}:{}: pixel ({}, {}) is r{} g{} b{} a{}, expected r{} g{} b{} a{}",
                                             at.file_name(), at.line(), x, y, p[2], p[1], p[0], p[3], r, g, b, a));
}
inline void dims(const Bitmap& image, UINT w, UINT h, std::source_location at = std::source_location::current()) {
    if (image.width != w || image.height != h)
        throw std::runtime_error(std::format("{}:{}: image is {} x {}, expected {} x {}", at.file_name(), at.line(),
                                             image.width, image.height, w, h));
}
// A gray level of every pixel in row-major order (alpha 255).
inline void grays(const Bitmap& image, std::initializer_list<unsigned> levels,
                  std::source_location at = std::source_location::current()) {
    UINT i = 0;
    for (auto v : levels) {
        pix(image, i % image.width, i / image.width, v, v, v, 255, at);
        ++i;
    }
}

using Rgb = std::array<unsigned, 3>;
inline constexpr Rgb kRed{255, 0, 0}, kGreen{0, 255, 0}, kBlue{0, 0, 255}, kYellow{255, 255, 0}, kWhite{255, 255, 255},
    kBlack{0, 0, 0};
inline void expect(const Bitmap& image, UINT x, UINT y, const Rgb& c, unsigned a = 255,
                   std::source_location at = std::source_location::current()) {
    pix(image, x, y, c[0], c[1], c[2], a, at);
}
// The four pixels of a 2 x 2 image: top left, top right, bottom left, bottom right.
inline void quad(const Bitmap& image, const Rgb& tl, const Rgb& tr, const Rgb& bl, const Rgb& br,
                 std::source_location at = std::source_location::current()) {
    dims(image, 2, 2, at);
    expect(image, 0, 0, tl, 255, at);
    expect(image, 1, 0, tr, 255, at);
    expect(image, 0, 1, bl, 255, at);
    expect(image, 1, 1, br, 255, at);
}
}
