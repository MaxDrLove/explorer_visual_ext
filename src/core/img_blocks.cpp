#include "img_blocks.h"
#include <algorithm>
#include <cmath>
#include <cstring>

#if ENABLE_EXTRA_CODECS
namespace eve::img::blocks {
namespace {
struct Texel {
    uint8_t r, g, b, a;
};

constexpr uint8_t expand5(unsigned v) noexcept { return static_cast<uint8_t>((v << 3) | (v >> 2)); }
constexpr uint8_t expand6(unsigned v) noexcept { return static_cast<uint8_t>((v << 2) | (v >> 4)); }
constexpr Texel rgb565(unsigned c) noexcept { return {expand5(c >> 11), expand6((c >> 5) & 63), expand5(c & 31), 255}; }
constexpr unsigned le16(const uint8_t* p) noexcept { return p[0] | p[1] << 8; }
constexpr uint32_t le32(const uint8_t* p) noexcept { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }

void put(BYTE (&out)[64], size_t i, Texel t) noexcept {
    out[i * 4] = t.r;
    out[i * 4 + 1] = t.g;
    out[i * 4 + 2] = t.b;
    out[i * 4 + 3] = t.a;
}

// BC1 colours; `fourColors` forces the 4-colour mode (BC2 and BC3 never use the 3-colour one).
void colorBlock(const uint8_t* b, bool fourColors, bool punch, BYTE (&out)[64]) noexcept {
    const unsigned c0 = le16(b), c1 = le16(b + 2);
    Texel p[4]{rgb565(c0), rgb565(c1)};
    if (c0 > c1 || fourColors) {
        p[2] = {static_cast<uint8_t>((2 * p[0].r + p[1].r) / 3), static_cast<uint8_t>((2 * p[0].g + p[1].g) / 3),
                static_cast<uint8_t>((2 * p[0].b + p[1].b) / 3), 255};
        p[3] = {static_cast<uint8_t>((p[0].r + 2 * p[1].r) / 3), static_cast<uint8_t>((p[0].g + 2 * p[1].g) / 3),
                static_cast<uint8_t>((p[0].b + 2 * p[1].b) / 3), 255};
    } else {
        p[2] = {static_cast<uint8_t>((p[0].r + p[1].r) / 2), static_cast<uint8_t>((p[0].g + p[1].g) / 2),
                static_cast<uint8_t>((p[0].b + p[1].b) / 2), 255};
        p[3] = {0, 0, 0, static_cast<uint8_t>(punch ? 0 : 255)};
    }
    uint32_t bits = le32(b + 4);
    for (size_t i = 0; i < 16; ++i, bits >>= 2) put(out, i, p[bits & 3]);
}

// Eight interpolated values: the alpha block of BC3 and the channel block of BC4 and BC5.
void rampBlock(const uint8_t* b, bool isSigned, int (&v)[16]) noexcept {
    int e[8];
    if (isSigned) {
        const int a0 = std::max<int>(-127, static_cast<int8_t>(b[0])), a1 = std::max<int>(-127, static_cast<int8_t>(b[1]));
        const auto mix = [&](int k, int n) {
            const int sum = (n - k) * a0 + k * a1;
            return (sum + (sum < 0 ? -n / 2 : n / 2)) / n;
        };
        e[0] = a0;
        e[1] = a1;
        if (a0 > a1) {
            for (int k = 1; k <= 6; ++k) e[k + 1] = mix(k, 7);
        } else {
            for (int k = 1; k <= 4; ++k) e[k + 1] = mix(k, 5);
            e[6] = -127;
            e[7] = 127;
        }
        for (int& x : e) x = (x + 127) * 255 / 254;      // -127..127 shown as 0..255
    } else {
        const int a0 = b[0], a1 = b[1];
        e[0] = a0;
        e[1] = a1;
        if (a0 > a1) {
            for (int k = 1; k <= 6; ++k) e[k + 1] = ((7 - k) * a0 + k * a1) / 7;
        } else {
            for (int k = 1; k <= 4; ++k) e[k + 1] = ((5 - k) * a0 + k * a1) / 5;
            e[6] = 0;
            e[7] = 255;
        }
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) bits |= static_cast<uint64_t>(b[2 + i]) << (8 * i);
    for (size_t i = 0; i < 16; ++i, bits >>= 3) v[i] = e[bits & 7];
}

void normalBlue(BYTE (&out)[64]) noexcept {
    for (size_t i = 0; i < 16; ++i) {
        const float x = out[i * 4] / 127.5f - 1.f, y = out[i * 4 + 1] / 127.5f - 1.f;
        const float z = std::sqrt(std::max(0.f, 1.f - x * x - y * y));
        out[i * 4 + 2] = static_cast<BYTE>(std::lround((z * 0.5f + 0.5f) * 255.f));
        out[i * 4 + 3] = 255;
    }
}
}

void decodeBlock(Codec c, const uint8_t* block, BYTE (&out)[64]) noexcept {
    std::memset(out, 0, sizeof out);
    switch (c) {
    case Codec::Bc1:
    case Codec::Bc1a:
        colorBlock(block, false, c == Codec::Bc1a, out);
        break;
    case Codec::Bc2:
        colorBlock(block + 8, true, false, out);
        for (size_t i = 0; i < 16; ++i) {
            const unsigned nibble = (block[i / 2] >> (i % 2 * 4)) & 15;
            out[i * 4 + 3] = static_cast<BYTE>(nibble * 17);
        }
        break;
    case Codec::Bc3: {
        colorBlock(block + 8, true, false, out);
        int a[16];
        rampBlock(block, false, a);
        for (size_t i = 0; i < 16; ++i) out[i * 4 + 3] = static_cast<BYTE>(a[i]);
        break;
    }
    case Codec::Bc4:
    case Codec::Bc4s: {
        int v[16];
        rampBlock(block, c == Codec::Bc4s, v);
        for (size_t i = 0; i < 16; ++i) put(out, i, {static_cast<uint8_t>(v[i]), static_cast<uint8_t>(v[i]), static_cast<uint8_t>(v[i]), 255});
        break;
    }
    case Codec::Bc5:
    case Codec::Bc5s: {
        int r[16], g[16];
        rampBlock(block, c == Codec::Bc5s, r);
        rampBlock(block + 8, c == Codec::Bc5s, g);
        for (size_t i = 0; i < 16; ++i) {
            out[i * 4] = static_cast<BYTE>(r[i]);
            out[i * 4 + 1] = static_cast<BYTE>(g[i]);
        }
        normalBlue(out);
        break;
    }
    default:
        break;
    }
}

void decodeImage(Codec c, Bytes blocks, UINT w, UINT h, BYTE* rgba) {
    if (!supported(c) || isHdr(c)) reject("Unsupported image variant");
    if (blocks.size() < byteCount(c, w, h)) truncated();
    const size_t stride = size_t(w) * 4;
    const auto* in = reinterpret_cast<const uint8_t*>(blocks.data());
    BYTE texels[64];
    for (UINT by = 0; by < h; by += 4)
        for (UINT bx = 0; bx < w; bx += 4, in += blockSize(c)) {
            decodeBlock(c, in, texels);
            const size_t width = std::min<size_t>(4, w - bx), height = std::min<size_t>(4, h - by);
            for (size_t y = 0; y < height; ++y)
                std::memcpy(rgba + (by + y) * stride + size_t(bx) * 4, texels + y * 16, width * 4);
        }
}

void decodeHdrBlock(bool, const uint8_t*, uint16_t (&rgb)[48]) noexcept { std::memset(rgb, 0, sizeof rgb); }

void decodeHalfImage(Codec, Bytes, UINT, UINT, uint16_t*) { reject("Unsupported image variant"); }
}
#endif
