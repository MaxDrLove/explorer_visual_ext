#include "raw_dds.h"

#include <bit>

namespace eve::dds {
namespace {
constexpr uint32_t headerSize = 124, formatSize = 32, withExtension = 148, dx10Code = 0x30315844;   // "DX10"
constexpr uint32_t flagMipCount = 0x20000, flagDepth = 0x800000;
constexpr uint32_t formatAlphaPixels = 0x1, formatAlpha = 0x2, formatFourCC = 0x4, formatRgb = 0x40, formatYuv = 0x200,
                   formatLuminance = 0x20000;
constexpr uint32_t capsCubemap = 0x200, capsVolume = 0x200000;
constexpr uint32_t dimensionVolume = 4, miscCubemap = 4;
constexpr uint32_t largest = 65536;

constexpr std::array<std::string_view, 116> dxgi{
    "UNKNOWN", "R32G32B32A32_TYPELESS", "R32G32B32A32_FLOAT", "R32G32B32A32_UINT", "R32G32B32A32_SINT",
    "R32G32B32_TYPELESS", "R32G32B32_FLOAT", "R32G32B32_UINT", "R32G32B32_SINT", "R16G16B16A16_TYPELESS",
    "R16G16B16A16_FLOAT", "R16G16B16A16_UNORM", "R16G16B16A16_UINT", "R16G16B16A16_SNORM", "R16G16B16A16_SINT",
    "R32G32_TYPELESS", "R32G32_FLOAT", "R32G32_UINT", "R32G32_SINT", "R32G8X24_TYPELESS", "D32_FLOAT_S8X24_UINT",
    "R32_FLOAT_X8X24_TYPELESS", "X32_TYPELESS_G8X24_UINT", "R10G10B10A2_TYPELESS", "R10G10B10A2_UNORM",
    "R10G10B10A2_UINT", "R11G11B10_FLOAT", "R8G8B8A8_TYPELESS", "R8G8B8A8_UNORM", "R8G8B8A8_UNORM_SRGB",
    "R8G8B8A8_UINT", "R8G8B8A8_SNORM", "R8G8B8A8_SINT", "R16G16_TYPELESS", "R16G16_FLOAT", "R16G16_UNORM",
    "R16G16_UINT", "R16G16_SNORM", "R16G16_SINT", "R32_TYPELESS", "D32_FLOAT", "R32_FLOAT", "R32_UINT", "R32_SINT",
    "R24G8_TYPELESS", "D24_UNORM_S8_UINT", "R24_UNORM_X8_TYPELESS", "X24_TYPELESS_G8_UINT", "R8G8_TYPELESS",
    "R8G8_UNORM", "R8G8_UINT", "R8G8_SNORM", "R8G8_SINT", "R16_TYPELESS", "R16_FLOAT", "D16_UNORM", "R16_UNORM",
    "R16_UINT", "R16_SNORM", "R16_SINT", "R8_TYPELESS", "R8_UNORM", "R8_UINT", "R8_SNORM", "R8_SINT", "A8_UNORM",
    "R1_UNORM", "R9G9B9E5_SHAREDEXP", "R8G8_B8G8_UNORM", "G8R8_G8B8_UNORM", "BC1_TYPELESS", "BC1_UNORM",
    "BC1_UNORM_SRGB", "BC2_TYPELESS", "BC2_UNORM", "BC2_UNORM_SRGB", "BC3_TYPELESS", "BC3_UNORM", "BC3_UNORM_SRGB",
    "BC4_TYPELESS", "BC4_UNORM", "BC4_SNORM", "BC5_TYPELESS", "BC5_UNORM", "BC5_SNORM", "B5G6R5_UNORM",
    "B5G5R5A1_UNORM", "B8G8R8A8_UNORM", "B8G8R8X8_UNORM", "R10G10B10_XR_BIAS_A2_UNORM", "B8G8R8A8_TYPELESS",
    "B8G8R8A8_UNORM_SRGB", "B8G8R8X8_TYPELESS", "B8G8R8X8_UNORM_SRGB", "BC6H_TYPELESS", "BC6H_UF16", "BC6H_SF16",
    "BC7_TYPELESS", "BC7_UNORM", "BC7_UNORM_SRGB", "AYUV", "Y410", "Y416", "NV12", "P010", "P016", "420_OPAQUE",
    "YUY2", "Y210", "Y216", "NV11", "AI44", "IA44", "P8", "A8P8", "B4G4R4A4_UNORM"};

uint32_t word(Bytes b, size_t at) {   // callers have checked that the header is complete
    return octet(b, at) | octet(b, at + 1) << 8 | octet(b, at + 2) << 16 | octet(b, at + 3) << 24;
}

std::string fourCC(uint32_t code) {
    switch (code) {   // Direct3D 9 format numbers stored in place of a code
        case 36: return "A16B16G16R16";
        case 110: return "Q16W16V16U16";
        case 111: return "R16F";
        case 112: return "G16R16F";
        case 113: return "A16B16G16R16F";
        case 114: return "R32F";
        case 115: return "G32R32F";
        case 116: return "A32B32G32R32F";
    }
    std::string name;
    for (int i = 0; i < 4; ++i) {
        const auto c = static_cast<char>(code >> (8 * i));
        if (c < ' ' || c > '~') return std::format("0x{:08X}", code);
        name += c;
    }
    while (name.ends_with(' ')) name.pop_back();
    return name;
}

// Channel layout of an uncompressed format, most significant field first: "A8R8G8B8", "R5G6B5", "X8R8G8B8".
std::string channels(uint32_t bits, std::initializer_list<std::pair<char, uint32_t>> masks) {
    if (!bits || bits > 128) return {};
    std::vector<std::pair<uint32_t, char>> fields;
    for (const auto& [letter, mask] : masks)
        if (mask) fields.emplace_back(mask, letter);
    std::ranges::sort(fields, std::greater{});
    std::string name;
    int next = static_cast<int>(bits);
    for (const auto& [mask, letter] : fields) {
        const int top = 32 - std::countl_zero(mask), low = std::countr_zero(mask);
        if (top < next) name += std::format("X{}", next - top);
        name += std::format("{}{}", letter, top - low);
        next = low;
    }
    if (next > 0 && !fields.empty()) name += std::format("X{}", next);
    return name;
}
}

std::optional<Header> parse(Bytes b) {
    if (b.size() < 128 || chars(b).substr(0, 4) != "DDS " || word(b, 4) != headerSize || word(b, 76) != formatSize)
        return std::nullopt;
    const uint32_t flags = word(b, 8), height = word(b, 12), width = word(b, 16), depth = word(b, 24), mips = word(b, 28);
    const uint32_t pixel = word(b, 80), code = word(b, 84), bits = word(b, 88), caps2 = word(b, 112);
    if (!width || !height || width > largest || height > largest) return std::nullopt;
    const bool extended = (pixel & formatFourCC) && code == dx10Code;
    if (extended && b.size() < withExtension) return std::nullopt;
    const uint32_t format = extended ? word(b, 128) : 0, dimension = extended ? word(b, 132) : 0,
                   misc = extended ? word(b, 136) : 0, array = extended ? word(b, 140) : 1;

    Header h{.width = width, .height = height};
    if ((caps2 & capsVolume) || dimension == dimensionVolume) h.kind = Kind::volume;
    else if ((caps2 & capsCubemap) || (misc & miscCubemap)) h.kind = Kind::cubemap;
    if (h.kind == Kind::volume && (flags & flagDepth) && depth && depth <= largest) h.depth = depth;
    if (array && array <= largest) h.arraySize = array;
    const auto most = static_cast<uint32_t>(std::bit_width(std::max({width, height, h.depth})));
    if (flags & flagMipCount) h.mips = std::clamp<uint32_t>(mips, 1, most);

    const uint32_t alpha = (pixel & formatAlphaPixels) ? word(b, 104) : 0;
    if (extended) h.format = format < dxgi.size() ? std::string(dxgi[format]) : std::format("DXGI {}", format);
    else if (pixel & formatFourCC) h.format = fourCC(code);
    else if (pixel & formatRgb) h.format = channels(bits, {{'R', word(b, 92)}, {'G', word(b, 96)}, {'B', word(b, 100)}, {'A', alpha}});
    else if (pixel & formatLuminance) h.format = channels(bits, {{'L', word(b, 92)}, {'A', alpha}});
    else if (pixel & formatAlpha) h.format = channels(bits, {{'A', word(b, 104)}});
    else if (pixel & formatYuv) h.format = std::format("YUV {}-bit", bits);
    return h;
}
}
