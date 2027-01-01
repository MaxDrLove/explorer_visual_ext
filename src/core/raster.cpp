#include "img_common.h"
#include <cstdlib>

#define STBI_ONLY_TGA
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 32768
#define STBI_MALLOC(n) ((n) <= 64ull * 1024 * 1024 ? std::malloc(n) : nullptr)
#define STBI_REALLOC(p,n) ((n) <= 64ull * 1024 * 1024 ? std::realloc(p,n) : nullptr)
#define STBI_FREE(p) std::free(p)
#define STB_IMAGE_IMPLEMENTATION
#pragma warning(push, 0)
#include <stb_image.h>
#pragma warning(pop)

namespace eve {
namespace {
using img::Picture;
using img::reject;
using img::truncated;

Picture qoi(Bytes b, bool decode) {
    if (b.size() < 15) truncated();
    Picture p{number(b, 4, 4), number(b, 8, 4), octet(b, 12)};
    if (!validImage(p.w, p.h)) reject("Image dimensions are out of range");
    if ((p.channels != 3 && p.channels != 4) || octet(b, 13) > 1) reject("Invalid image header");
    p.format = L"QOI";
    p.note(L"Color space", octet(b, 13) ? L"Linear" : L"sRGB");
    if (!decode) return p;
    p.allocate();
    using Pixel = std::array<BYTE, 4>;
    std::array<Pixel, 64> index{};
    Pixel px{0, 0, 0, 255};
    // The 8-byte end marker is optional for decoding: the pixel count alone ends the stream.
    const bool marker = b.size() >= 22 && chars(b).ends_with("\0\0\0\0\0\0\0\1"sv);
    const size_t end = marker ? b.size() - 8 : b.size();
    size_t pos = 14;
    const size_t count = size_t(p.w) * p.h;
    for (size_t i = 0; i < count;) {
        if (pos >= end) truncated();
        unsigned run = 1;
        const int op = static_cast<int>(octet(b, pos++));
        if (op >= 254) {
            const size_t n = op == 254 ? 3 : 4;
            if (pos + n > end) truncated();
            memcpy(px.data(), b.data() + pos, n);
            pos += n;
        } else if (op < 64) {
            px = index[op];
        } else if (op < 128) {
            for (int j = 0; j < 3; ++j)
                px[j] = static_cast<BYTE>(px[j] + ((op >> (4 - j * 2)) & 3) - 2);
        } else if (op < 192) {
            if (pos >= end) truncated();
            const int dg = (op & 63) - 32;
            const int extra = static_cast<int>(octet(b, pos++));
            px[0] = static_cast<BYTE>(px[0] + dg + (extra >> 4) - 8);
            px[1] = static_cast<BYTE>(px[1] + dg);
            px[2] = static_cast<BYTE>(px[2] + dg + (extra & 15) - 8);
        } else run += op & 63;
        if (run > count - i) reject("Invalid image data");
        index[(px[0] * 3 + px[1] * 5 + px[2] * 7 + px[3] * 11) % 64] = px;
        while (run--) memcpy(&p.pixels[4 * i++], px.data(), 4);
    }
    return p;
}

// Softimage PIC was removed from stb. Decode the bounded 8-bit channel packets here.
Picture pic(Bytes b, bool decode) {
    if (b.size() < 108 || chars(b).substr(88, 4) != "PICT") reject("Invalid image header");
    Picture p{number(b, 92, 2), number(b, 94, 2), 3};
    if (!validImage(p.w, p.h)) reject("Image dimensions are out of range");
    struct Packet { unsigned type, mask; };
    std::vector<Packet> packets;
    size_t pos = 104;
    do {
        if (pos + 4 > b.size()) truncated();
        if (packets.size() >= 8 || octet(b, pos + 1) != 8 || octet(b, pos + 2) > 2 || !(octet(b, pos + 3) & 0xf0))
            reject("Unsupported image variant");
        packets.push_back({octet(b, pos + 2), octet(b, pos + 3)});
        if (packets.back().mask & 16) p.channels = 4;
        pos += 4;
    } while (octet(b, pos - 4));
    p.format = L"Softimage PIC";
    if (!decode) return p;
    p.allocate();
    for (UINT y = 0; y < p.h; ++y) for (auto [type, mask] : packets) {
        for (UINT x = 0; x < p.w;) {
            if (pos >= b.size()) truncated();
            unsigned n = type ? octet(b, pos++) : 1;
            bool repeat = type == 1;
            if (type == 1) n = std::min<unsigned>(n, p.w - x);
            if (type == 2) {
                repeat = n >= 128;
                if (n == 128) {
                    if (pos + 2 > b.size()) truncated();
                    n = number(b, pos, 2);
                    pos += 2;
                } else n = repeat ? n - 127 : n + 1;
            }
            if (!n || n > p.w - x) reject("Invalid image data");
            BYTE sample[4]{};
            for (UINT i = 0; i < n; ++i, ++x) for (UINT c = 0; c < 4; ++c) {
                if (!(mask & (128 >> c))) continue;
                if (!repeat || !i) {
                    if (pos >= b.size()) truncated();
                    sample[c] = static_cast<BYTE>(octet(b, pos++));
                }
                p.pixels[4 * (size_t(y) * p.w + x) + c] = sample[c];
            }
        }
    }
    return p;
}

Picture farbfeld(Bytes b, bool decode) {
    if (b.size() < 16) truncated();
    Picture p{number(b, 8, 4), number(b, 12, 4), 4};
    if (!validImage(p.w, p.h)) reject("Image dimensions are out of range");
    p.format = L"Farbfeld";
    p.note(L"Bits per channel", L"16");
    if (!decode) return p;
    const size_t samples = size_t(p.w) * p.h * 4;
    if (b.size() - 16 < samples * 2) truncated();
    p.allocate();
    for (size_t i = 0; i < samples; ++i)
        p.pixels[i] = static_cast<BYTE>((number(b, 16 + i * 2, 2) + 128) / 257);
    return p;
}

// Alpha of a TGA is unreliable: plenty of 32-bit files carry an unused, all-zero alpha channel. The extension area's
// "attributes type" (when the file has one) is authoritative, otherwise the descriptor's alpha bit count is.
void settleTgaAlpha(Bytes b, Picture& p, int components) {
    if (components != 2 && components != 4) return;
    const BYTE first = p.pixels[3];
    bool constant = true;
    for (size_t i = 3; i < p.pixels.size() && constant; i += 4) constant = p.pixels[i] == first;
    int attribute = -1;
    if (b.size() >= 18 + 26 && chars(b).substr(b.size() - 18) == "TRUEVISION-XFILE.\0"sv) {
        const auto offset = number(b, b.size() - 26, 4, true);
        if (offset >= 18 && size_t(offset) + 495 <= b.size()) attribute = static_cast<int>(octet(b, size_t(offset) + 494));
    }
    const bool declared = attribute >= 0 ? attribute >= 2 : (octet(b, 17) & 15) != 0;
    if ((constant && first == 0) || (!declared && constant) || attribute == 0 || attribute == 1) {
        for (size_t i = 3; i < p.pixels.size(); i += 4) p.pixels[i] = 255;
        p.channels = components == 4 ? 3 : 1;
    } else if (attribute == 4) {
        for (size_t i = 0; i < p.pixels.size(); i += 4) {
            const unsigned a = p.pixels[i + 3];
            if (!a) continue;
            for (size_t c = 0; c < 3; ++c) p.pixels[i + c] = static_cast<BYTE>(std::min(255u, p.pixels[i + c] * 255u / a));
        }
    }
}

// stb pads a stream that ends early with zeros; count the pixels the data really holds and report the damage instead.
void checkTgaData(Bytes b, size_t start, size_t pixelBytes, size_t total, bool rle) {
    if (!rle) {
        if (b.size() < start || b.size() - start < total * pixelBytes) truncated();
        return;
    }
    size_t pos = start;
    for (size_t pixels = 0; pixels < total;) {
        if (pos >= b.size()) truncated();
        const unsigned header = octet(b, pos++);
        const size_t count = (header & 127) + 1;
        pos += (header & 128 ? 1 : count) * pixelBytes;
        if (pos > b.size()) truncated();
        pixels += count;
    }
}

Picture tga(Bytes b, bool decode) {
    const auto* source = reinterpret_cast<const BYTE*>(b.data());
    const auto size = static_cast<int>(b.size());
    int w{}, h{}, components{};
    if (b.size() < 18 || !stbi_info_from_memory(source, size, &w, &h, &components)) reject("Invalid image header");
    if (!validImage(static_cast<UINT>(w), static_cast<UINT>(h))) reject("Image dimensions are out of range");
    Picture p{static_cast<UINT>(w), static_cast<UINT>(h), static_cast<UINT>(components)};
    const unsigned type = octet(b, 2), bits = octet(b, 16);
    p.format = L"TGA";
    p.note(L"Bits per pixel", std::to_wstring(bits));
    p.note(L"Image compression", type >= 8 ? L"RLE" : L"Uncompressed");
    if (!decode) return p;
    const size_t palette = octet(b, 1) ? size_t(number(b, 5, 2, true)) * ((octet(b, 7) + 7) / 8) : 0;
    checkTgaData(b, 18 + octet(b, 0) + palette, (bits + 7) / 8, size_t(p.w) * p.h, type >= 8);
    struct Release { void operator()(BYTE* data) const { stbi_image_free(data); } };
    const std::unique_ptr<BYTE, Release> decoded{stbi_load_from_memory(source, size, &w, &h, &components, 4)};
    if (!decoded || static_cast<UINT>(w) != p.w || static_cast<UINT>(h) != p.h) reject("Invalid image data");
    p.pixels.assign(decoded.get(), decoded.get() + size_t(p.w) * p.h * 4);
    settleTgaAlpha(b, p, components);
    return p;
}

Result<Picture> load(const Document& d, bool decode) {
    const auto& ext = d.extension;
    if (ext == ".psd" || ext == ".psb") return img::decodePsd(d.data, decode);
    if (ext == ".hdr") return img::decodeRadiance(d.data, decode);
    if (ext == ".xbm") return img::decodeXbm(d.data, decode);
    if (ext == ".xpm") return img::decodeXpm(d.data, decode);
    if (ext == ".pcx") return img::decodePcx(d.data, decode);
    if (ext == ".pnm" || ext == ".ppm" || ext == ".pgm" || ext == ".pbm" || ext == ".pam" || ext == ".pfm")
        return img::decodePnm(d.data, decode);
    return img::guarded([&]() -> Result<Picture> {
        if (ext == ".qoi") return qoi(d.data, decode);
        if (ext == ".ff") return farbfeld(d.data, decode);
        if (ext == ".pic") return pic(d.data, decode);
        return tga(d.data, decode);
    });
}

bool portableMap(std::string_view s) {
    if (s.size() < 3 || s[0] != 'P') return false;
    const bool family = (s[1] >= '1' && s[1] <= '7') || s[1] == 'f' || s[1] == 'F';
    return family && (std::isspace(static_cast<unsigned char>(s[2])) || s[2] == '#');
}

bool bitmapSource(std::string_view s) {
    s = s.substr(0, 16 * 1024);
    return s.contains("#define") && s.contains("_width") && s.contains("_height");
}

bool pixmapSource(std::string_view s) {
    if (s.starts_with("\xef\xbb\xbf")) s.remove_prefix(3);
    const auto skip = [&] { while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1); };
    skip();
    if (s.starts_with("! XPM2")) return true;
    if (!s.starts_with("/*")) return false;
    s.remove_prefix(2);
    skip();
    return s.starts_with("XPM");
}

bool zsoftPcx(Bytes b) {
    if (b.size() < 128 || octet(b, 0) != 10 || octet(b, 2) > 1) return false;
    const unsigned version = octet(b, 1), bits = octet(b, 3);
    const auto width = number(b, 8, 2, true) - number(b, 4, 2, true) + 1ull;
    const auto height = number(b, 10, 2, true) - number(b, 6, 2, true) + 1ull;
    return (version <= 5 && version != 1) && (bits == 1 || bits == 2 || bits == 4 || bits == 8) &&
        number(b, 8, 2, true) >= number(b, 4, 2, true) && number(b, 10, 2, true) >= number(b, 6, 2, true) &&
        validImage(static_cast<UINT>(width), static_cast<UINT>(height));
}

bool targa(Bytes b) {
    if (b.size() < 18) return false;
    const unsigned map = octet(b, 1), type = octet(b, 2), bits = octet(b, 16), kind = type & ~8u;
    return map <= 1 && type <= 11 && kind >= 1 && kind <= 3 && (kind != 1 || map == 1) &&
        (bits == 8 || bits == 15 || bits == 16 || bits == 24 || bits == 32) &&
        validImage(number(b, 12, 2, true), number(b, 14, 2, true));
}

class RasterExtHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "RasterExtHandler"; }
    std::span<const std::string_view> extensions() const noexcept override {
        static constexpr std::string_view list[]{".psd", ".psb", ".tga", ".hdr", ".qoi", ".ppm", ".pgm", ".pbm", ".pic",
                                                  ".pnm", ".ff", ".pam", ".pfm", ".xbm", ".xpm", ".pcx"};
        return list;
    }
    bool probe(std::string_view ext, Bytes b) const override {
        const auto s = chars(b);
        if (ext == ".qoi") return s.starts_with("qoif");
        if (ext == ".ff") return s.starts_with("farbfeld");
        if (ext == ".psd" || ext == ".psb")
            return b.size() >= 26 && s.starts_with("8BPS") && (number(b, 4, 2) == 1 || number(b, 4, 2) == 2);
        if (ext == ".hdr") return s.starts_with("#?");
        if (ext == ".pic") return s.starts_with("\x53\x80\xf6\x34");
        if (ext == ".xbm") return bitmapSource(s);
        if (ext == ".xpm") return pixmapSource(s);
        if (ext == ".pcx") return zsoftPcx(b);
        if (ext == ".tga") return targa(b);
        return portableMap(s);
    }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        return img::guarded([&]() -> Result<Bitmap> {
            auto picture = load(doc, true);
            if (!picture) return std::unexpected(picture.error());
            return img::present(*picture, side);
        });
    }
    Result<Properties> read_properties(const Document& doc) const override {
        return img::guarded([&]() -> Result<Properties> {
            auto picture = load(doc, false);
            if (!picture) return std::unexpected(picture.error());
            return img::properties(doc, *picture);
        });
    }
};
}
const IFormatHandler& rasterExt() { static RasterExtHandler h; return h; }
}
