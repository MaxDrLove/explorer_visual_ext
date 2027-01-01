#include "img_blocks.h"
#include "img_reader.h"
#include "tools.h"
#include <array>
#include <map>
#include <memory>
#include <zstd.h>

// KTX 1.1 and KTX 2.0 textures. The first image (layer 0, face 0, depth slice 0) of the mip level that best matches
// the requested size is decoded: uncompressed RGB/RGBA/luminance/packed/half/float texels and the block formats of
// img_blocks. KTX 2.0 levels may be zstd or zlib compressed. What cannot be shown (ASTC, PVRTC, Basis Universal...)
// is reported with the format name and a reason.
#if ENABLE_EXTRA_CODECS
namespace eve::img {
namespace {
using blocks::Codec;

constexpr std::string_view kKtx1Id{"\xab" "KTX 11\xbb\r\n\x1a\n", 12};
constexpr std::string_view kKtx2Id{"\xab" "KTX 20\xbb\r\n\x1a\n", 12};
constexpr uint32_t kMaxLevels = 32;
constexpr size_t kMaxKeyValues = 64 * 1024;
constexpr size_t kMaxFloatTexels = 4 * MiB;         // float textures are converted in two passes over the level

enum class Comp : uint8_t { U8, U16, Half, Float, P565, P4444, P5551 };
enum class Kind : uint8_t { Raw, Block, Basis, Unsupported };
using Map = std::array<int, 4>;        // source component of R, G, B, A: >= 0 an index, -1 opaque, -2 zero

constexpr Map kRgba{0, 1, 2, 3}, kRgb{0, 1, 2, -1}, kBgra{2, 1, 0, 3}, kBgr{2, 1, 0, -1}, kGray{0, 0, 0, -1},
    kGrayAlpha{0, 0, 0, 1}, kRg{0, 1, -2, -1};

struct Format {
    Kind kind{Kind::Unsupported};
    std::wstring name;
    bool srgb{};
    Comp comp{Comp::U8};
    Map map{kRgba};
    uint8_t channels{};         // samples per texel
    Codec codec{};
    std::wstring reason;        // why the texels cannot be shown

    [[nodiscard]] size_t texelBytes() const noexcept {
        switch (comp) {
        case Comp::U8: return channels;
        case Comp::U16: case Comp::Half: return size_t(channels) * 2;
        case Comp::Float: return size_t(channels) * 4;
        default: return 2;
        }
    }
};

Format raw(std::wstring name, Comp comp, const Map& map, uint8_t channels, bool srgb = false) {
    Format f;
    f.kind = Kind::Raw;
    f.name = std::move(name);
    f.comp = comp;
    f.map = map;
    f.channels = channels;
    f.srgb = srgb;
    return f;
}
Format compressed(std::wstring name, Codec codec, uint8_t channels, bool srgb) {
    Format f;
    f.name = std::move(name);
    f.channels = channels;
    f.srgb = srgb;
    if (blocks::supported(codec)) {
        f.kind = Kind::Block;
        f.codec = codec;
    } else {
        f.reason = L"Compressed texture format not supported here";
    }
    return f;
}
Format unsupported(std::wstring name, std::wstring reason, uint8_t channels = 4) {
    Format f;
    f.name = std::move(name);
    f.reason = std::move(reason);
    f.channels = channels;
    return f;
}

struct BlockEntry {
    uint32_t id;
    const wchar_t* name;
    Codec codec;
    uint8_t channels;
    bool srgb;
};
constexpr BlockEntry kGlBlocks[]{
    {0x83F0, L"BC1 (DXT1) RGB", Codec::Bc1, 3, false},       {0x8C4C, L"BC1 (DXT1) RGB", Codec::Bc1, 3, true},
    {0x83F1, L"BC1 (DXT1) RGBA", Codec::Bc1a, 4, false},     {0x8C4D, L"BC1 (DXT1) RGBA", Codec::Bc1a, 4, true},
    {0x83F2, L"BC2 (DXT3)", Codec::Bc2, 4, false},           {0x8C4E, L"BC2 (DXT3)", Codec::Bc2, 4, true},
    {0x83F3, L"BC3 (DXT5)", Codec::Bc3, 4, false},           {0x8C4F, L"BC3 (DXT5)", Codec::Bc3, 4, true},
    {0x8DBB, L"BC4 (RGTC1)", Codec::Bc4, 1, false},          {0x8DBC, L"BC4 (RGTC1) signed", Codec::Bc4s, 1, false},
    {0x8DBD, L"BC5 (RGTC2)", Codec::Bc5, 2, false},          {0x8DBE, L"BC5 (RGTC2) signed", Codec::Bc5s, 2, false},
    {0x8C70, L"LATC1", Codec::Bc4, 1, false},                {0x8C71, L"LATC1 signed", Codec::Bc4s, 1, false},
    {0x8E8C, L"BC7", Codec::Bc7, 4, false},                  {0x8E8D, L"BC7", Codec::Bc7, 4, true},
    {0x8E8E, L"BC6H signed", Codec::Bc6s, 3, false},         {0x8E8F, L"BC6H", Codec::Bc6u, 3, false},
    {0x8D64, L"ETC1", Codec::Etc1, 3, false},
    {0x9274, L"ETC2 RGB8", Codec::Etc2, 3, false},           {0x9275, L"ETC2 RGB8", Codec::Etc2, 3, true},
    {0x9276, L"ETC2 RGB8A1", Codec::Etc2a1, 4, false},       {0x9277, L"ETC2 RGB8A1", Codec::Etc2a1, 4, true},
    {0x9278, L"ETC2 RGBA8", Codec::Etc2a8, 4, false},        {0x9279, L"ETC2 RGBA8", Codec::Etc2a8, 4, true},
    {0x9270, L"EAC R11", Codec::EacR, 1, false},             {0x9271, L"EAC R11 signed", Codec::EacRs, 1, false},
    {0x9272, L"EAC RG11", Codec::EacRg, 2, false},           {0x9273, L"EAC RG11 signed", Codec::EacRgs, 2, false},
};
constexpr BlockEntry kVkBlocks[]{
    {131, L"BC1 (DXT1) RGB", Codec::Bc1, 3, false},          {132, L"BC1 (DXT1) RGB", Codec::Bc1, 3, true},
    {133, L"BC1 (DXT1) RGBA", Codec::Bc1a, 4, false},        {134, L"BC1 (DXT1) RGBA", Codec::Bc1a, 4, true},
    {135, L"BC2 (DXT3)", Codec::Bc2, 4, false},              {136, L"BC2 (DXT3)", Codec::Bc2, 4, true},
    {137, L"BC3 (DXT5)", Codec::Bc3, 4, false},              {138, L"BC3 (DXT5)", Codec::Bc3, 4, true},
    {139, L"BC4", Codec::Bc4, 1, false},                     {140, L"BC4 signed", Codec::Bc4s, 1, false},
    {141, L"BC5", Codec::Bc5, 2, false},                     {142, L"BC5 signed", Codec::Bc5s, 2, false},
    {143, L"BC6H", Codec::Bc6u, 3, false},                   {144, L"BC6H signed", Codec::Bc6s, 3, false},
    {145, L"BC7", Codec::Bc7, 4, false},                     {146, L"BC7", Codec::Bc7, 4, true},
    {147, L"ETC2 RGB8", Codec::Etc2, 3, false},              {148, L"ETC2 RGB8", Codec::Etc2, 3, true},
    {149, L"ETC2 RGB8A1", Codec::Etc2a1, 4, false},          {150, L"ETC2 RGB8A1", Codec::Etc2a1, 4, true},
    {151, L"ETC2 RGBA8", Codec::Etc2a8, 4, false},           {152, L"ETC2 RGBA8", Codec::Etc2a8, 4, true},
    {153, L"EAC R11", Codec::EacR, 1, false},                {154, L"EAC R11 signed", Codec::EacRs, 1, false},
    {155, L"EAC RG11", Codec::EacRg, 2, false},              {156, L"EAC RG11 signed", Codec::EacRgs, 2, false},
};

constexpr std::pair<int, int> kAstcFootprint[]{{4, 4},   {5, 4},   {5, 5},   {6, 5},   {6, 6},   {8, 5},  {8, 6},
                                              {8, 8},   {10, 5},  {10, 6},  {10, 8},  {10, 10}, {12, 10}, {12, 12}};

Format astc(size_t index, bool hdr = false) {
    const auto [w, h] = kAstcFootprint[index];
    return unsupported(std::format(L"ASTC {}x{}{}", w, h, hdr ? L" HDR" : L""), L"Compressed texture format not supported here");
}

// ---- KTX 1: glFormat / glType / glInternalFormat ----------------------------------------------------------------
Format glBlock(uint32_t internal) {
    for (const BlockEntry& e : kGlBlocks)
        if (e.id == internal) return compressed(e.name, e.codec, e.channels, e.srgb);
    constexpr wchar_t reason[] = L"Compressed texture format not supported here";
    if (internal >= 0x93B0 && internal <= 0x93BD) return astc(internal - 0x93B0);
    if (internal >= 0x93D0 && internal <= 0x93DD) {
        Format f = astc(internal - 0x93D0);
        f.srgb = true;
        return f;
    }
    if (internal >= 0x93C0 && internal <= 0x93C9) return unsupported(L"ASTC 3D", reason);
    if (internal >= 0x93E0 && internal <= 0x93E9) return unsupported(L"ASTC 3D", reason);
    switch (internal) {
    case 0x8C00: return unsupported(L"PVRTC 4 bpp RGB", reason, 3);
    case 0x8C01: return unsupported(L"PVRTC 2 bpp RGB", reason, 3);
    case 0x8C02: return unsupported(L"PVRTC 4 bpp RGBA", reason);
    case 0x8C03: return unsupported(L"PVRTC 2 bpp RGBA", reason);
    case 0x9137: return unsupported(L"PVRTC2 2 bpp", reason);
    case 0x9138: return unsupported(L"PVRTC2 4 bpp", reason);
    case 0x8C92: return unsupported(L"ATC RGB", reason, 3);
    case 0x8C93: case 0x87EE: return unsupported(L"ATC RGBA", reason);
    default: return unsupported(std::format(L"GL format 0x{:X}", internal), reason);
    }
}

Format glRaw(uint32_t format, uint32_t type, uint32_t internal) {
    Map map;
    uint8_t n;
    std::wstring base;
    switch (format) {
    case 0x1903: map = kGray; n = 1; base = L"R"; break;
    case 0x8227: map = kRg; n = 2; base = L"RG"; break;
    case 0x1907: map = kRgb; n = 3; base = L"RGB"; break;
    case 0x1908: map = kRgba; n = 4; base = L"RGBA"; break;
    case 0x80E0: map = kBgr; n = 3; base = L"BGR"; break;
    case 0x80E1: map = kBgra; n = 4; base = L"BGRA"; break;
    case 0x1909: map = kGray; n = 1; base = L"L"; break;
    case 0x190A: map = kGrayAlpha; n = 2; base = L"LA"; break;
    case 0x1906: map = kGray; n = 1; base = L"A"; break;
    default: return unsupported(std::format(L"GL format 0x{:X}", format), L"Unsupported pixel format");
    }
    const bool srgb = internal >= 0x8C40 && internal <= 0x8C47;
    switch (type) {
    case 0x1401: return raw(base + L"8", Comp::U8, map, n, srgb);
    case 0x1403: return raw(base + L"16", Comp::U16, map, n);
    case 0x140B: case 0x8D61: return raw(base + L"16F", Comp::Half, map, n);
    case 0x1406: return raw(base + L"32F", Comp::Float, map, n);
    case 0x8363:
        if (format == 0x1907) return raw(L"RGB565", Comp::P565, kRgb, 3);
        break;
    case 0x8033:
        if (format == 0x1908) return raw(L"RGBA4", Comp::P4444, kRgba, 4);
        break;
    case 0x8034:
        if (format == 0x1908) return raw(L"RGB5A1", Comp::P5551, kRgba, 4);
        break;
    default: break;
    }
    return unsupported(std::format(L"GL format 0x{:X}, type 0x{:X}", format, type), L"Unsupported pixel format", n);
}

// ---- KTX 2: vkFormat ----------------------------------------------------------------------------------------------
Format vkFormat(uint32_t vk) {
    switch (vk) {
    case 9: case 15: return raw(L"R8", Comp::U8, kGray, 1, vk == 15);
    case 16: case 22: return raw(L"RG8", Comp::U8, kRg, 2, vk == 22);
    case 23: case 29: return raw(L"RGB8", Comp::U8, kRgb, 3, vk == 29);
    case 30: case 36: return raw(L"BGR8", Comp::U8, kBgr, 3, vk == 36);
    case 37: case 43: return raw(L"RGBA8", Comp::U8, kRgba, 4, vk == 43);
    case 44: case 50: return raw(L"BGRA8", Comp::U8, kBgra, 4, vk == 50);
    case 70: return raw(L"R16", Comp::U16, kGray, 1);
    case 77: return raw(L"RG16", Comp::U16, kRg, 2);
    case 84: return raw(L"RGB16", Comp::U16, kRgb, 3);
    case 91: return raw(L"RGBA16", Comp::U16, kRgba, 4);
    case 76: return raw(L"R16F", Comp::Half, kGray, 1);
    case 83: return raw(L"RG16F", Comp::Half, kRg, 2);
    case 90: return raw(L"RGB16F", Comp::Half, kRgb, 3);
    case 97: return raw(L"RGBA16F", Comp::Half, kRgba, 4);
    case 100: return raw(L"R32F", Comp::Float, kGray, 1);
    case 103: return raw(L"RG32F", Comp::Float, kRg, 2);
    case 106: return raw(L"RGB32F", Comp::Float, kRgb, 3);
    case 109: return raw(L"RGBA32F", Comp::Float, kRgba, 4);
    case 2: return raw(L"RGBA4", Comp::P4444, kRgba, 4);
    case 3: return raw(L"BGRA4", Comp::P4444, kBgra, 4);
    case 4: return raw(L"RGB565", Comp::P565, kRgb, 3);
    case 5: return raw(L"BGR565", Comp::P565, kBgr, 3);
    case 6: return raw(L"RGB5A1", Comp::P5551, kRgba, 4);
    case 7: return raw(L"BGR5A1", Comp::P5551, kBgra, 4);
    default: break;
    }
    for (const BlockEntry& e : kVkBlocks)
        if (e.id == vk) return compressed(e.name, e.codec, e.channels, e.srgb);
    constexpr wchar_t reason[] = L"Compressed texture format not supported here";
    if (vk >= 157 && vk <= 184) {
        Format f = astc((vk - 157) / 2);
        f.srgb = (vk - 157) % 2 != 0;
        return f;
    }
    if (vk >= 1000066000 && vk <= 1000066013) return astc(vk - 1000066000, true);
    if (vk >= 1000054000 && vk <= 1000054007) {
        const uint32_t k = vk - 1000054000;
        Format f = unsupported(std::format(L"PVRTC{} {} bpp", k % 4 >= 2 ? 2 : 1, k % 2 ? 4 : 2), reason);
        f.srgb = k >= 4;
        return f;
    }
    return unsupported(std::format(L"VkFormat {}", vk), L"Unsupported pixel format");
}

// ---- Reading ------------------------------------------------------------------------------------------------------
uint64_t le64(Bytes b, size_t i) { return uint64_t(number(b, i + 4, 4, true)) << 32 | number(b, i, 4, true); }

std::map<std::string, std::string> keyValues(Bytes kv, bool bigEndian) {
    std::map<std::string, std::string> out;
    for (size_t i = 0; i + 4 <= kv.size();) {
        const size_t n = number(kv, i, 4, !bigEndian);
        i += 4;
        if (n > kv.size() - i) break;
        const std::string_view entry = chars(kv.subspan(i, n));
        if (const size_t zero = entry.find('\0'); zero != std::string_view::npos) {
            std::string value(entry.substr(zero + 1));
            while (!value.empty() && value.back() == '\0') value.pop_back();
            out.emplace(std::string(entry.substr(0, zero)), std::move(value));
        }
        i += (n + 3) & ~size_t(3);
    }
    return out;
}

struct Orientation {
    bool flipX{}, flipY{};
    std::string text;
};
// KTX 1: "S=r,T=d" (r/d: the first texel is top left; l and u flip the image). KTX 2: "rd", "ru", "ld", "rdi".
Orientation orientation(const std::map<std::string, std::string>& kv, bool ktx2) {
    Orientation o;
    const auto it = kv.find("KTXorientation");
    if (it == kv.end()) return o;
    const std::string& v = it->second;
    o.text = v;
    if (ktx2) {
        o.flipX = !v.empty() && v[0] == 'l';
        o.flipY = v.size() > 1 && v[1] == 'u';
    } else {
        if (const size_t s = v.find("S="); s != std::string::npos && s + 2 < v.size()) o.flipX = v[s + 2] == 'l';
        if (const size_t t = v.find("T="); t != std::string::npos && t + 2 < v.size()) o.flipY = v[t + 2] == 'u';
    }
    return o;
}

// Largest level whose longest side still reaches `side` (level 0 when none does).
uint32_t pickLevel(uint32_t levels, uint32_t w, uint32_t h, UINT side) {
    uint32_t chosen = 0;
    for (uint32_t i = 1; i < levels && i < 32; ++i) {
        if (std::max(std::max(1u, w >> i), std::max(1u, h >> i)) < side) break;
        chosen = i;
    }
    return chosen;
}

Buffer zstdPrefix(Bytes in, size_t want) {
    struct Free {
        void operator()(ZSTD_DCtx* c) const noexcept { ZSTD_freeDCtx(c); }
    };
    std::unique_ptr<ZSTD_DCtx, Free> ctx(ZSTD_createDCtx());
    if (!ctx) throw std::bad_alloc();
    if (want / 32768 > in.size()) reject("Invalid image data");     // beyond the best ratio of zstd (RLE blocks)
    Buffer out(want);
    ZSTD_inBuffer src{in.data(), in.size(), 0};
    ZSTD_outBuffer dst{out.data(), out.size(), 0};
    while (dst.pos < want) {
        const size_t before = src.pos + dst.pos;
        const size_t rest = ZSTD_decompressStream(ctx.get(), &dst, &src);
        if (ZSTD_isError(rest)) reject("Invalid image data");
        if (rest == 0) break;
        if (src.pos + dst.pos == before) break;     // the input ended inside the frame
    }
    if (dst.pos < want) reject("Invalid image data");
    return out;
}

// ---- Texel conversion ---------------------------------------------------------------------------------------------
constexpr unsigned expand5(unsigned v) noexcept { return (v << 3) | (v >> 2); }
constexpr unsigned expand6(unsigned v) noexcept { return (v << 2) | (v >> 4); }

class Texels {
public:
    Texels(const Format& f, bool bigEndian) : f_(f), big_(bigEndian) {}

    [[nodiscard]] unsigned u16(const uint8_t* q) const noexcept { return big_ ? q[0] << 8 | q[1] : q[0] | q[1] << 8; }
    [[nodiscard]] uint32_t u32(const uint8_t* q) const noexcept {
        return big_ ? uint32_t(q[0]) << 24 | q[1] << 16 | q[2] << 8 | q[3] : uint32_t(q[3]) << 24 | q[2] << 16 | q[1] << 8 | q[0];
    }

    // Integer formats: straight RGBA8.
    void rgba8(const uint8_t* q, BYTE* out) const noexcept {
        unsigned c[4]{};
        switch (f_.comp) {
        case Comp::U8:
            for (size_t i = 0; i < f_.channels; ++i) c[i] = q[i];
            break;
        case Comp::U16:
            for (size_t i = 0; i < f_.channels; ++i) c[i] = u16(q + 2 * i) >> 8;
            break;
        case Comp::P565: {
            const unsigned v = u16(q);
            c[0] = expand5(v >> 11);
            c[1] = expand6((v >> 5) & 63);
            c[2] = expand5(v & 31);
            break;
        }
        case Comp::P4444: {
            const unsigned v = u16(q);
            c[0] = (v >> 12) * 17;
            c[1] = ((v >> 8) & 15) * 17;
            c[2] = ((v >> 4) & 15) * 17;
            c[3] = (v & 15) * 17;
            break;
        }
        case Comp::P5551: {
            const unsigned v = u16(q);
            c[0] = expand5(v >> 11);
            c[1] = expand5((v >> 6) & 31);
            c[2] = expand5((v >> 1) & 31);
            c[3] = (v & 1) * 255;
            break;
        }
        default: break;
        }
        for (size_t k = 0; k < 4; ++k) out[k] = static_cast<BYTE>(f_.map[k] >= 0 ? c[static_cast<size_t>(f_.map[k])] : f_.map[k] == -1 ? 255 : 0);
    }

    // Half and float formats: linear RGBA.
    void rgbaf(const uint8_t* q, float (&out)[4]) const noexcept {
        float c[4]{};
        for (size_t i = 0; i < f_.channels; ++i)
            c[i] = f_.comp == Comp::Half ? halfToFloat(static_cast<uint16_t>(u16(q + 2 * i))) : std::bit_cast<float>(u32(q + 4 * i));
        for (size_t k = 0; k < 4; ++k) out[k] = f_.map[k] >= 0 ? c[static_cast<size_t>(f_.map[k])] : f_.map[k] == -1 ? 1.f : 0.f;
    }

private:
    const Format& f_;
    bool big_;
};

// Linear float texels to straight RGBA8; the exposure rule is the one of the other HDR decoders.
template<class Fetch> void toneMap(size_t count, Fetch&& fetch, Picture& p) {
    Exposure exposure;
    float v[4];
    const size_t every = sampleStep(count);
    for (size_t i = 0; i < count; i += every) {
        fetch(i, v);
        exposure.add(v[0], v[1], v[2]);
    }
    const float gain = exposure.gain(0.995);
    for (size_t i = 0; i < count; ++i) {
        fetch(i, v);
        BYTE* d = &p.pixels[i * 4];
        d[0] = srgb8(v[0] * gain);
        d[1] = srgb8(v[1] * gain);
        d[2] = srgb8(v[2] * gain);
        d[3] = static_cast<BYTE>(std::lround(std::clamp(v[3], 0.f, 1.f) * 255.f));
    }
}

void flip(Picture& p, bool horizontally, bool vertically) {
    const size_t stride = size_t(p.w) * 4;
    if (vertically)
        for (size_t y = 0; y < p.h / 2; ++y)
            std::swap_ranges(p.pixels.begin() + static_cast<ptrdiff_t>(y * stride), p.pixels.begin() + static_cast<ptrdiff_t>((y + 1) * stride),
                             p.pixels.begin() + static_cast<ptrdiff_t>((p.h - 1 - y) * stride));
    if (horizontally)
        for (size_t y = 0; y < p.h; ++y)
            for (size_t x = 0; x < p.w / 2; ++x)
                for (size_t k = 0; k < 4; ++k) std::swap(p.pixels[y * stride + x * 4 + k], p.pixels[y * stride + (p.w - 1 - x) * 4 + k]);
}

// Texels of one image -> p.pixels (p.w x p.h already set).
void convert(const Format& f, Bytes image, size_t rowBytes, bool bigEndian, Picture& p) {
    p.allocate();
    const auto* data = reinterpret_cast<const uint8_t*>(image.data());
    const size_t count = size_t(p.w) * p.h;
    if (f.kind == Kind::Block) {
        if (blocks::isHdr(f.codec)) {
            std::vector<uint16_t> half(count * 3);
            blocks::decodeHalfImage(f.codec, image, p.w, p.h, half.data());
            toneMap(count, [&](size_t i, float (&v)[4]) {
                v[0] = halfToFloat(half[i * 3]);
                v[1] = halfToFloat(half[i * 3 + 1]);
                v[2] = halfToFloat(half[i * 3 + 2]);
                v[3] = 1.f;
            }, p);
        } else {
            blocks::decodeImage(f.codec, image, p.w, p.h, p.pixels.data());
        }
        return;
    }
    const Texels texels(f, bigEndian);
    const size_t step = f.texelBytes();
    if (f.comp == Comp::Half || f.comp == Comp::Float) {
        toneMap(count, [&](size_t i, float (&v)[4]) {
            texels.rgbaf(data + (i / p.w) * rowBytes + (i % p.w) * step, v);
        }, p);
        return;
    }
    for (size_t y = 0; y < p.h; ++y)
        for (size_t x = 0; x < p.w; ++x) texels.rgba8(data + y * rowBytes + x * step, &p.pixels[(y * p.w + x) * 4]);
}

// What both container parsers work out before the pixels are read.
struct Texture {
    Format format;
    uint32_t w{}, h{}, depth{}, layers{}, faces{}, levels{};
    Orientation orient;
    bool bigEndian{};
};

void describe(Picture& p, const Texture& t, std::wstring_view title) {
    p.format = title;
    p.w = t.w;
    p.h = t.h;
    p.channels = t.format.channels;
    p.note(L"Texture format", t.format.name);
    if (t.format.srgb) p.note(L"Color space", L"sRGB");
    if (t.levels > 1) p.note(L"Mip levels", std::to_wstring(t.levels));
    if (t.layers > 1) p.note(L"Array layers", std::to_wstring(t.layers));
    if (t.faces > 1) p.note(L"Cube faces", std::to_wstring(t.faces));
    if (t.depth > 1) p.note(L"Depth slices", std::to_wstring(t.depth));
    if (t.bigEndian) p.note(L"Sample byte order", L"big-endian");
}

// Decodes what the caller found at `image`: `image` holds (at least) the first image of the level.
void finish(Picture& p, const Texture& t, uint32_t level, Bytes image, size_t rowBytes) {
    p.w = std::max(1u, t.w >> level);
    p.h = std::max(1u, t.h >> level);
    if (level != 0) {
        p.sourceW = t.w;
        p.sourceH = t.h;
    }
    convert(t.format, image, rowBytes, t.bigEndian, p);
    flip(p, t.orient.flipX, t.orient.flipY);
}

std::wstring clipped(std::string_view text) {
    if (text.size() > 200) {
        size_t n = 200;
        while (n > 0 && (static_cast<uint8_t>(text[n]) & 0xC0) == 0x80) --n;       // do not cut a UTF-8 sequence
        text = text.substr(0, n);
    }
    return widen(text);
}

// The orientation and the writer of the texture, when the key/value data names them.
void keyNotes(Picture& p, const Texture& t, const std::map<std::string, std::string>& kv) {
    if (!t.orient.text.empty()) p.note(L"Texture orientation", clipped(t.orient.text));
    if (const auto writer = kv.find("KTXwriter"); writer != kv.end() && !writer->second.empty())
        p.note(L"Texture writer", clipped(writer->second));
}

// Does the level fit the limits of the decoder? (Otherwise the picture becomes an information card.)
bool displayable(const Format& f, uint32_t lw, uint32_t lh) {
    if (!validImage(lw, lh)) return false;
    const bool floating = f.comp == Comp::Half || f.comp == Comp::Float || (f.kind == Kind::Block && blocks::isHdr(f.codec));
    return !floating || size_t(lw) * lh <= kMaxFloatTexels;
}

size_t neededBytes(const Format& f, uint32_t lw, uint32_t lh, size_t rowBytes) {
    if (f.kind == Kind::Block) return blocks::byteCount(f.codec, lw, lh);
    return rowBytes * (lh - 1) + size_t(lw) * f.texelBytes();
}

// ---- KTX 1.1 --------------------------------------------------------------------------------------------------------
Picture ktx1(Reader& rd, bool decode, UINT side) {
    const Bytes hd = rd.at(0, 64);
    const uint32_t endianness = number(hd, 12, 4, true);
    if (endianness != 0x04030201u && endianness != 0x01020304u) reject("Invalid image header");
    const bool big = endianness == 0x01020304u;
    const auto field = [&](size_t offset) { return static_cast<uint32_t>(number(hd, offset, 4, !big)); };
    const uint32_t glType = field(16), glFormat = field(24), glInternal = field(28);
    Texture t;
    t.bigEndian = big;
    t.w = field(36);
    t.h = std::max(1u, field(40));
    t.depth = std::max(1u, field(44));
    const uint32_t arrays = field(48);
    t.layers = std::max(1u, arrays);
    t.faces = std::max(1u, field(52));
    const uint32_t levels = std::max(1u, field(56));
    const uint32_t kvBytes = field(60);
    if (t.w == 0 || (t.faces != 1 && t.faces != 6) || levels > kMaxLevels) reject("Invalid image header");
    t.levels = levels;
    if (kvBytes > rd.size() - 64) truncated();
    t.format = glType == 0 ? glBlock(glInternal) : glRaw(glFormat, glType, glInternal);
    const auto kv = keyValues(rd.at(64, std::min<size_t>(kvBytes, kMaxKeyValues)), big);
    t.orient = orientation(kv, false);

    Picture p;
    describe(p, t, L"KTX 1.1");
    keyNotes(p, t, kv);
    if (t.format.kind == Kind::Unsupported) {
        p.undecoded = t.format.reason;
        return p;
    }
    if (!decode) return p;

    const uint32_t level = pickLevel(t.levels, t.w, t.h, side);
    const uint32_t lw = std::max(1u, t.w >> level), lh = std::max(1u, t.h >> level);
    if (!displayable(t.format, lw, lh)) {
        p.undecoded = L"Too large to preview quickly";
        return p;
    }
    const bool cubeNotArray = t.faces == 6 && arrays == 0;
    uint64_t offset = 64 + uint64_t(kvBytes);
    for (uint32_t i = 0; i < level; ++i) {
        const uint64_t size = number(rd.at(offset, 4), 0, 4, !big);
        const uint64_t padded = (size + 3) & ~uint64_t(3);
        offset += 4 + (cubeNotArray ? padded * 6 : padded);
    }
    const uint32_t imageSize = number(rd.at(offset, 4), 0, 4, !big);
    const size_t rowBytes = (size_t(lw) * t.format.texelBytes() + 3) & ~size_t(3);      // rows are 4-byte aligned
    const size_t needed = neededBytes(t.format, lw, lh, rowBytes);
    if (needed > imageSize) reject("Invalid image data");
    finish(p, t, level, rd.at(offset + 4, needed), rowBytes);
    return p;
}

// ---- KTX 2.0 ----------------------------------------------------------------------------------------------------------
constexpr uint32_t kColorModelEtc1s = 163, kColorModelUastc = 166;

// Channels of a Basis Universal texture, from the first samples of its data format descriptor.
uint8_t basisChannels(Bytes dfd, uint32_t model) {
    if (dfd.size() < 28 + 16) return 3;
    const unsigned type = number(dfd, 28, 4, true) >> 24 & 15;
    const bool second = dfd.size() >= 28 + 32 && (number(dfd, 44, 4, true) >> 24 & 15) == 15;
    if (model == kColorModelUastc) return type == 3 ? 4 : type == 4 ? 1 : type == 5 ? 2 : 3;
    return second ? 4 : type == 3 || type == 4 ? 1 : 3;
}

Picture ktx2(Reader& rd, bool decode, UINT side) {
    const Bytes hd = rd.at(0, 80);
    const auto field = [&](size_t offset) { return static_cast<uint32_t>(number(hd, offset, 4, true)); };
    const uint32_t vk = field(12);
    const uint32_t scheme = field(44);
    Texture t;
    t.w = field(20);
    t.h = std::max(1u, field(24));
    t.depth = std::max(1u, field(28));
    t.layers = std::max(1u, field(32));
    t.faces = std::max(1u, field(36));
    t.levels = std::max(1u, field(40));
    if (t.w == 0 || (t.faces != 1 && t.faces != 6) || t.levels > kMaxLevels) reject("Invalid image header");
    const uint64_t dfdOffset = field(48), dfdLength = field(52), kvdOffset = field(56), kvdLength = field(60);

    Buffer dfd;
    if (dfdLength >= 4 && dfdLength <= 4096 && dfdOffset + dfdLength <= rd.size()) {
        const Bytes d = rd.at(dfdOffset, static_cast<size_t>(dfdLength));
        dfd.assign(d.begin(), d.end());
    }
    const uint32_t model = dfd.size() >= 16 ? number(dfd, 12, 1) : 0;
    if (vk == 0 || scheme == 1) {
        const bool etc = scheme == 1 || model == kColorModelEtc1s;
        t.format = unsupported(model == kColorModelUastc ? L"UASTC (Basis Universal)"
                               : etc                      ? L"ETC1S (Basis Universal)"
                                                          : L"Basis Universal",
                               L"Basis Universal: not decodable here", basisChannels(dfd, model));
        t.format.kind = Kind::Basis;
    } else {
        t.format = vkFormat(vk);
    }
    std::map<std::string, std::string> kv;
    if (kvdLength >= 4 && kvdLength <= kMaxKeyValues && kvdOffset + kvdLength <= rd.size())
        kv = keyValues(rd.at(kvdOffset, static_cast<size_t>(kvdLength)), false);
    t.orient = orientation(kv, true);

    Picture p;
    describe(p, t, L"KTX 2.0");
    if (scheme != 0) p.note(L"Supercompression", scheme == 1 ? L"BasisLZ" : scheme == 2 ? L"Zstandard" : scheme == 3 ? L"ZLIB" : std::format(L"Scheme {}", scheme));
    keyNotes(p, t, kv);
    if (t.format.kind == Kind::Basis || t.format.kind == Kind::Unsupported) {
        p.undecoded = t.format.reason;
        return p;
    }
    if (!decode) return p;
    if (scheme > 3) {
        p.undecoded = L"Unsupported image variant";
        return p;
    }

    const uint32_t level = pickLevel(t.levels, t.w, t.h, side);
    const uint32_t lw = std::max(1u, t.w >> level), lh = std::max(1u, t.h >> level);
    if (!displayable(t.format, lw, lh)) {
        p.undecoded = L"Too large to preview quickly";
        return p;
    }
    const Bytes entry = rd.at(80 + uint64_t(level) * 24, 24);
    const uint64_t offset = le64(entry, 0), length = le64(entry, 8), rawLength = le64(entry, 16);
    const size_t rowBytes = size_t(lw) * t.format.texelBytes();
    const size_t needed = neededBytes(t.format, lw, lh, rowBytes);
    if (rawLength < needed || length > Reader::kLimit || offset > rd.size() || length > rd.size() - offset) truncated();
    const Bytes stored = rd.at(offset, static_cast<size_t>(length));
    if (scheme == 0) {
        if (length < needed) truncated();
        finish(p, t, level, stored, rowBytes);
    } else if (scheme == 2) {
        const Buffer image = zstdPrefix(stored, needed);
        finish(p, t, level, image, rowBytes);
    } else {
        auto image = inflateZlib(stored, static_cast<size_t>(std::min<uint64_t>(rawLength, Reader::kLimit)));
        if (!image || image->size() < needed) reject("Invalid image data");
        finish(p, t, level, *image, rowBytes);
    }
    return p;
}
}

Result<Picture> decodeKtx(const Document& doc, bool decode, UINT side) {
    return guarded([&]() -> Result<Picture> {
        Reader reader(doc);
        if (reader.size() < 64) truncated();
        const std::string_view id = chars(reader.at(0, 12));
        side = std::max<UINT>(side, 16);
        if (id == kKtx1Id) return ktx1(reader, decode, side);
        if (id == kKtx2Id) return ktx2(reader, decode, side);
        reject("Invalid image header");
    });
}
}
#endif
