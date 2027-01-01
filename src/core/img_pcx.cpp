#include "img_common.h"
#include <cstring>

// ZSoft PCX: versions 0-5, RLE or raw, 1/2/4/8 bits per plane, 1-4 planes, EGA header palette, VGA palette at the end.
namespace eve::img {
namespace {
using Rgb = std::array<BYTE, 3>;

constexpr std::array<Rgb, 16> kEga{{{0, 0, 0}, {0, 0, 170}, {0, 170, 0}, {0, 170, 170}, {170, 0, 0}, {170, 0, 170},
    {170, 85, 0}, {170, 170, 170}, {85, 85, 85}, {85, 85, 255}, {85, 255, 85}, {85, 255, 255}, {255, 85, 85},
    {255, 85, 255}, {255, 255, 85}, {255, 255, 255}}};

struct Header {
    unsigned version{}, encoding{}, bits{}, planes{}, stride{};
    UINT w{}, h{};
    unsigned xdpi{}, ydpi{};
};

enum class Mode { Mono, Cga, Packed, Ega, Vga, Rgb, Rgba };

unsigned le16(Bytes b, size_t i) { return number(b, i, 2, true); }

Header parse(Bytes data) {
    if (data.size() < 128 || octet(data, 0) != 0x0A) reject("Invalid image header");
    Header hd;
    hd.version = octet(data, 1);
    hd.encoding = octet(data, 2);
    hd.bits = octet(data, 3);
    hd.planes = octet(data, 65);
    if (hd.version == 1 || hd.version > 5 || hd.encoding > 1) reject("Invalid image header");
    const unsigned x0 = le16(data, 4), y0 = le16(data, 6), x1 = le16(data, 8), y1 = le16(data, 10);
    if (x1 < x0 || y1 < y0) reject("Invalid image header");
    hd.w = x1 - x0 + 1;
    hd.h = y1 - y0 + 1;
    if (!validImage(hd.w, hd.h)) reject("Image dimensions are out of range");
    hd.xdpi = le16(data, 12);
    hd.ydpi = le16(data, 14);
    hd.stride = le16(data, 66);
    if (!hd.planes || hd.planes > 4 || (hd.bits != 1 && hd.bits != 2 && hd.bits != 4 && hd.bits != 8))
        reject("Unsupported image variant");
    const size_t needed = (size_t(hd.w) * hd.bits + 7) / 8;
    if (hd.stride < needed || hd.stride > needed * 2 + 64) reject("Invalid image header");
    return hd;
}

Mode modeOf(const Header& hd) {
    if (hd.bits == 1 && hd.planes == 1) return Mode::Mono;
    if (hd.bits == 1) return Mode::Ega;
    if (hd.planes == 1 && hd.bits == 2) return Mode::Cga;
    if (hd.planes == 1 && hd.bits == 4) return Mode::Packed;
    if (hd.planes == 1 && hd.bits == 8) return Mode::Vga;
    if (hd.planes == 3 && hd.bits == 8) return Mode::Rgb;
    if (hd.planes == 4 && hd.bits == 8) return Mode::Rgba;
    reject("Unsupported image variant");
}

// The byte stream of a PCX image is one run-length coded sequence: runs may continue across scanline ends.
class Stream {
    Bytes b_;
    size_t i_, end_;
    bool rle_;
    unsigned run_{};
    BYTE value_{};
public:
    Stream(Bytes b, size_t begin, size_t end, bool rle) noexcept : b_(b), i_(begin), end_(end), rle_(rle) {}
    void read(BYTE* dst, size_t n) {
        while (n) {
            if (run_) {
                const size_t take = std::min<size_t>(run_, n);
                std::memset(dst, value_, take);
                dst += take;
                n -= take;
                run_ -= static_cast<unsigned>(take);
            } else if (!rle_) {
                if (i_ >= end_) truncated();
                const size_t take = std::min(n, end_ - i_);
                std::memcpy(dst, b_.data() + i_, take);
                i_ += take;
                dst += take;
                n -= take;
            } else {
                if (i_ >= end_) truncated();
                const unsigned c = octet(b_, i_++);
                if (c >= 0xC0) {
                    if (i_ >= end_) truncated();
                    run_ = c & 0x3F;
                    value_ = static_cast<BYTE>(octet(b_, i_++));
                } else {
                    *dst++ = static_cast<BYTE>(c);
                    --n;
                }
            }
        }
    }
};

bool uniform(const Rgb* palette, size_t count) noexcept {
    for (size_t i = 1; i < count; ++i)
        if (palette[i] != palette[0]) return false;
    return true;
}

Picture read(Bytes data, bool decode) {
    const Header hd = parse(data);
    const Mode mode = modeOf(hd);
    Picture p;
    p.w = hd.w;
    p.h = hd.h;
    p.channels = mode == Mode::Mono ? 1 : mode == Mode::Rgba ? 4 : 3;
    p.format = std::format(L"PCX v{}", hd.version);
    p.note(L"Bits per pixel", std::to_wstring(hd.bits * hd.planes));
    p.note(L"Image compression", hd.encoding ? L"RLE" : L"Uncompressed");
    if (hd.xdpi && hd.ydpi && hd.xdpi < 20000 && hd.ydpi < 20000)
        p.note(L"Resolution", std::format(L"{} x {} dpi", hd.xdpi, hd.ydpi));
    if (!decode) return p;

    std::array<Rgb, 256> palette{};
    for (size_t i = 0; i < 16; ++i)
        for (size_t c = 0; c < 3; ++c) palette[i][c] = static_cast<BYTE>(octet(data, 16 + i * 3 + c));
    size_t end = data.size();
    if (mode == Mode::Vga) {
        const bool marker = data.size() >= 128 + 769 && octet(data, data.size() - 769) == 0x0C;
        if (marker) {
            end -= 769;
            for (size_t i = 0; i < 256; ++i)
                for (size_t c = 0; c < 3; ++c) palette[i][c] = static_cast<BYTE>(octet(data, end + 1 + i * 3 + c));
        } else {
            for (size_t i = 0; i < 256; ++i) palette[i] = {static_cast<BYTE>(i), static_cast<BYTE>(i), static_cast<BYTE>(i)};
        }
    } else if (mode == Mode::Mono) {
        if (palette[0] == palette[1]) {
            palette[0] = Rgb{0, 0, 0};
            palette[1] = Rgb{255, 255, 255};
        }
    } else if (mode == Mode::Cga) {
        if (uniform(palette.data(), 4)) palette = {Rgb{0, 0, 0}, Rgb{85, 85, 85}, Rgb{170, 170, 170}, Rgb{255, 255, 255}};
    } else if (mode == Mode::Packed || mode == Mode::Ega) {
        if (hd.version == 0 || uniform(palette.data(), 16)) std::ranges::copy(kEga, palette.begin());
    }

    const size_t available = end > 128 ? end - 128 : 0;
    const size_t total = size_t(hd.h) * hd.planes * hd.stride;
    // A run expands two bytes to at most 63, so a shorter file cannot hold the image.
    if (total > (hd.encoding ? available * 32 : available)) truncated();

    p.allocate();
    Stream stream(data, 128, end, hd.encoding != 0);
    std::vector<BYTE> row(size_t(hd.planes) * hd.stride);
    bool anyAlpha = false;
    for (UINT y = 0; y < hd.h; ++y) {
        stream.read(row.data(), row.size());
        BYTE* out = &p.pixels[size_t(y) * hd.w * 4];
        for (UINT x = 0; x < hd.w; ++x, out += 4) {
            Rgb c{};
            switch (mode) {
                case Mode::Mono: c = palette[(row[x >> 3] >> (7 - (x & 7))) & 1]; break;
                case Mode::Cga: c = palette[(row[x >> 2] >> (6 - 2 * (x & 3))) & 3]; break;
                case Mode::Packed: c = palette[(row[x >> 1] >> (4 * (1 - (x & 1)))) & 15]; break;
                case Mode::Vga: c = palette[row[x]]; break;
                case Mode::Ega: {
                    unsigned index = 0;
                    for (unsigned plane = 0; plane < hd.planes; ++plane)
                        index |= ((row[plane * hd.stride + (x >> 3)] >> (7 - (x & 7))) & 1u) << plane;
                    c = palette[index];
                    break;
                }
                case Mode::Rgb:
                case Mode::Rgba:
                    c = {row[x], row[hd.stride + x], row[2 * size_t(hd.stride) + x]};
                    if (mode == Mode::Rgba) {
                        out[3] = row[3 * size_t(hd.stride) + x];
                        anyAlpha |= out[3] != 0;
                    }
                    break;
            }
            out[0] = c[0];
            out[1] = c[1];
            out[2] = c[2];
        }
    }
    // Some writers leave the fourth plane empty instead of storing opacity.
    if (mode == Mode::Rgba && !anyAlpha)
        for (size_t i = 3; i < p.pixels.size(); i += 4) p.pixels[i] = 255;
    return p;
}
}

Result<Picture> decodePcx(Bytes data, bool decode) {
    return guarded([&]() -> Result<Picture> { return read(data, decode); });
}
}
