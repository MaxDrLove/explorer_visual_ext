#include "img_common.h"
#include <charconv>
#include <cstring>

// Radiance RGBE/XYZE pictures (.hdr): flat, old-style and adaptive run-length coded scanlines in all eight orientations.
namespace eve::img {
namespace {
struct Header {
    bool xyz{};
    UINT w{}, h{};
    size_t lines{}, length{};   // scanlines and pixels per scanline
    bool slowY{};               // scanlines run along Y (the usual "-Y h +X w")
    bool slowPositive{}, fastPositive{};
    size_t start{};
};

std::string_view trimmed(std::string_view s) noexcept {
    while (!s.empty() && (s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

uint32_t count(std::string_view t) {
    uint32_t v{};
    const auto [end, ec] = std::from_chars(t.data(), t.data() + t.size(), v);
    if (ec != std::errc{} || end != t.data() + t.size()) reject("Invalid image header");
    return v;
}

Header parse(Bytes data) {
    size_t i = 0;
    auto line = [&]() -> std::string_view {
        if (i >= data.size()) truncated();
        const size_t begin = i;
        while (i < data.size() && octet(data, i) != '\n') ++i;
        const auto text = chars(data.subspan(begin, i - begin));
        if (i < data.size()) ++i;
        return trimmed(text);
    };
    if (!line().starts_with("#?")) reject("Invalid image header");
    Header hd;
    for (int n = 0;; ++n) {
        if (n > 256) reject("Invalid image header");
        const auto text = line();
        if (text.empty()) break;
        if (text.starts_with("FORMAT=")) {
            const auto value = text.substr(7);
            if (value == "32-bit_rle_xyze") hd.xyz = true;
            else if (value != "32-bit_rle_rgbe") reject("Unsupported image variant");
        }
    }
    const auto resolution = line();
    std::array<std::string_view, 4> t{};
    size_t found = 0;
    for (size_t p = 0; p < resolution.size() && found < 4;) {
        while (p < resolution.size() && resolution[p] == ' ') ++p;
        const size_t begin = p;
        while (p < resolution.size() && resolution[p] != ' ') ++p;
        if (p > begin) t[found++] = resolution.substr(begin, p - begin);
    }
    auto axis = [](std::string_view s) { return s.size() == 2 && (s[0] == '+' || s[0] == '-') && (s[1] == 'X' || s[1] == 'Y'); };
    if (found < 4 || !axis(t[0]) || !axis(t[2]) || t[0][1] == t[2][1]) reject("Invalid image header");
    hd.lines = count(t[1]);
    hd.length = count(t[3]);
    hd.slowY = t[0][1] == 'Y';
    hd.slowPositive = t[0][0] == '+';
    hd.fastPositive = t[2][0] == '+';
    if (hd.lines > 32768 || hd.length > 32768 || !validImage(static_cast<UINT>(hd.lines), static_cast<UINT>(hd.length)))
        reject("Image dimensions are out of range");
    hd.w = static_cast<UINT>(hd.slowY ? hd.length : hd.lines);
    hd.h = static_cast<UINT>(hd.slowY ? hd.lines : hd.length);
    hd.start = i;
    return hd;
}

class Source {
    Bytes b_;
    size_t i_;
public:
    Source(Bytes b, size_t start) noexcept : b_(b), i_(start) {}
    BYTE u8() {
        if (i_ >= b_.size()) truncated();
        return static_cast<BYTE>(octet(b_, i_++));
    }
    void pixel(BYTE* out) {
        if (i_ > b_.size() || b_.size() - i_ < 4) truncated();
        for (int k = 0; k < 4; ++k) out[k] = static_cast<BYTE>(octet(b_, i_++));
    }
};

// Adaptive run-length coding: four planes per scanline, each a series of runs and literal stretches.
void readRle(Source& in, BYTE* line, size_t length) {
    for (size_t channel = 0; channel < 4; ++channel) {
        for (size_t x = 0; x < length;) {
            unsigned n = in.u8();
            const bool run = n > 128;
            if (run) n -= 128;
            if (!n || x + n > length) reject("Invalid image data");
            const BYTE value = run ? in.u8() : 0;
            for (unsigned k = 0; k < n; ++k, ++x) line[x * 4 + channel] = run ? value : in.u8();
        }
    }
}

// Flat pixels where (1,1,1,n) repeats the previous pixel n << 8k times (the original run-length scheme).
void readFlat(Source& in, BYTE* line, size_t length, size_t done) {
    unsigned shift = 0;
    for (size_t x = done; x < length;) {
        BYTE* px = line + x * 4;
        in.pixel(px);
        if (px[0] == 1 && px[1] == 1 && px[2] == 1 && x > 0) {
            const size_t repeat = std::min<size_t>(size_t(px[3]) << shift, length - x);
            for (size_t k = 0; k < repeat; ++k) std::memcpy(line + (x + k) * 4, line + (x - 1) * 4, 4);
            x += repeat;
            shift = std::min(shift + 8, 24u);
            if (!repeat) ++x;
        } else {
            ++x;
            shift = 0;
        }
    }
}

const std::array<float, 256>& exponents() {
    static const auto table = [] {
        std::array<float, 256> t{};
        for (int e = 1; e < 256; ++e) t[e] = std::ldexp(1.f, e - 136);
        return t;
    }();
    return table;
}

std::array<float, 3> linear(const BYTE* p, bool xyz) {
    const float f = exponents()[p[3]];
    const float a = p[0] * f, b = p[1] * f, c = p[2] * f;
    if (!xyz) return {a, b, c};
    return {3.2404542f * a - 1.5371385f * b - 0.4985314f * c, -0.9692660f * a + 1.8760108f * b + 0.0415560f * c,
            0.0556434f * a - 0.2040259f * b + 1.0572252f * c};
}

Picture read(Bytes data, bool decode) {
    const Header hd = parse(data);
    Picture p;
    p.w = hd.w;
    p.h = hd.h;
    p.channels = 3;
    p.format = L"Radiance HDR";
    p.note(L"Color model", hd.xyz ? L"XYZE" : L"RGBE");
    if (!decode) return p;

    p.allocate();
    Source in(data, hd.start);
    std::vector<BYTE> line(hd.length * 4);
    const bool adaptive = hd.length >= 8 && hd.length < 32768;
    for (size_t s = 0; s < hd.lines; ++s) {
        size_t done = 0;
        bool coded = false;
        if (adaptive) {
            in.pixel(line.data());
            if (line[0] == 2 && line[1] == 2 && !(line[2] & 128)) {
                if ((size_t(line[2]) << 8 | line[3]) != hd.length) reject("Invalid image data");
                coded = true;
            } else {
                done = 1;
            }
        }
        if (coded) readRle(in, line.data(), hd.length);
        else readFlat(in, line.data(), hd.length, done);
        for (size_t f = 0; f < hd.length; ++f) {
            size_t x, y;
            if (hd.slowY) {
                y = hd.slowPositive ? hd.h - 1 - s : s;
                x = hd.fastPositive ? f : hd.w - 1 - f;
            } else {
                x = hd.slowPositive ? s : hd.w - 1 - s;
                y = hd.fastPositive ? hd.h - 1 - f : f;
            }
            std::memcpy(&p.pixels[(y * hd.w + x) * 4], &line[f * 4], 4);
        }
    }

    // The scanlines sit in the pixel buffer as RGBE until the exposure is known; then they are converted in place.
    const size_t pixels = size_t(hd.w) * hd.h;
    Exposure exposure;
    for (size_t n = 0, step = sampleStep(pixels); n < pixels; n += step) {
        const auto c = linear(&p.pixels[n * 4], hd.xyz);
        exposure.add(c[0], c[1], c[2]);
    }
    const float gain = exposure.gain(0.99);
    for (size_t n = 0; n < pixels; ++n) {
        BYTE* px = &p.pixels[n * 4];
        const auto c = linear(px, hd.xyz);
        px[0] = srgb8(c[0] * gain);
        px[1] = srgb8(c[1] * gain);
        px[2] = srgb8(c[2] * gain);
        px[3] = 255;
    }
    return p;
}
}

Result<Picture> decodeRadiance(Bytes data, bool decode) {
    return guarded([&]() -> Result<Picture> { return read(data, decode); });
}
}
