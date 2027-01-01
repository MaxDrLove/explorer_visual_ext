#include "graphics.h"
#include <charconv>
#include <cstdlib>

#define STBI_ONLY_TGA
#define STBI_ONLY_HDR
#define STBI_ONLY_PSD
#define STBI_ONLY_PNM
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
struct Image {
    UINT w{}, h{}, channels{};
    std::vector<BYTE> pixels{};
    std::unique_ptr<BYTE, decltype(&stbi_image_free)> decoded{nullptr, stbi_image_free};
    void allocate() { pixels.resize(size_t(w) * h * 4, 255); }
    std::span<const BYTE> data() const {
        if (decoded) return {decoded.get(), size_t(w) * h * 4};
        return pixels;
    }
};
Result<Image> qoi(Bytes b, bool decode) {
    if (b.size() < 22 || !chars(b).ends_with("\0\0\0\0\0\0\0\1"sv)) return fail("Truncated QOI");
    Image image{number(b, 4, 4), number(b, 8, 4), octet(b, 12)};
    if (!validImage(image.w, image.h) || (image.channels != 3 && image.channels != 4) || octet(b, 13) > 1)
        return fail("Invalid QOI header");
    if (!decode) return image;
    image.allocate();
    using Pixel = std::array<BYTE, 4>;
    std::array<Pixel, 64> index{};
    Pixel px{0, 0, 0, 255};
    size_t pos = 14;
    const auto end = b.size() - 8;
    const size_t count = image.w * image.h;
    for (size_t i = 0; i < count;) {
        if (pos >= end) return fail("Missing QOI opcode");
        unsigned run = 1;
        const int op = static_cast<int>(octet(b, pos++));
        if (op >= 254) {
            const size_t n = op == 254 ? 3 : 4;
            if (pos + n > end) return fail("Short QOI pixel");
            memcpy(px.data(), b.data() + pos, n);
            pos += n;
        } else if (op < 64) {
            px = index[op];
        } else if (op < 128) {
            for (int j = 0; j < 3; ++j)
                px[j] = static_cast<BYTE>(px[j] + ((op >> (4 - j * 2)) & 3) - 2);
        } else if (op < 192) {
            if (pos >= end) return fail("Short QOI luma");
            const int dg = (op & 63) - 32;
            const int extra = static_cast<int>(octet(b, pos++));
            px[0] = static_cast<BYTE>(px[0] + dg + (extra >> 4) - 8);
            px[1] = static_cast<BYTE>(px[1] + dg);
            px[2] = static_cast<BYTE>(px[2] + dg + (extra & 15) - 8);
        } else run += op & 63;
        if (run > count - i) return fail("QOI run exceeds image");
        index[(px[0]*3 + px[1]*5 + px[2]*7 + px[3]*11) % 64] = px;
        while (run--) memcpy(&image.pixels[4 * i++], px.data(), 4);
    }
    if (pos != end) return fail("Unexpected QOI payload");
    return image;
}
Result<Image> pbm(Bytes b, bool decode) {
    auto s = chars(b).substr(2);
    auto skip = [&] {
        while (!s.empty()) {
            if (s.front() == '#') s.remove_prefix(std::min(s.size(), s.find('\n')));
            else if (isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
            else break;
        }
    };
    auto dimension = [&] {
        skip();
        UINT value{};
        auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
        if (ec != std::errc{}) return 0u;
        s.remove_prefix(p - s.data());
        return value;
    };
    Image image{dimension(), dimension(), 1};
    if (!validImage(image.w, image.h) || s.empty() || !isspace(static_cast<unsigned char>(s[0])))
        return fail("Invalid PBM header");
    if (!decode) return image;
    image.allocate();
    s.remove_prefix(s.starts_with("\r\n") ? 2 : 1);
    const auto stride = (image.w + 7) / 8;
    const bool binary = chars(b)[1] == '4';
    if (binary && s.size() < stride * image.h) return fail("Short PBM payload");
    for (UINT y = 0; y < image.h; ++y) for (UINT x = 0; x < image.w; ++x) {
        bool black{};
        if (binary) black = (s[y * stride + x / 8] & (128 >> (x % 8))) != 0;
        else {
            skip();
            if (s.empty() || (s[0] != '0' && s[0] != '1')) return fail("Invalid PBM pixel");
            black = s[0] == '1';
            s.remove_prefix(1);
        }
        if (black) memset(&image.pixels[4 * (y * image.w + x)], 0, 3);
    }
    return image;
}
// PSB uses 64-bit layer lengths and 32-bit PackBits row lengths, unlike PSD.
Result<Image> psb(Bytes b, bool decode) {
    if (b.size() < 42) return fail("Short PSB header");
    Image image{number(b, 18, 4), number(b, 14, 4), number(b, 12, 2)};
    if (!validImage(image.w, image.h) || image.channels < 3 || image.channels > 56 ||
        number(b, 22, 2) != 8 || number(b, 24, 2) != 3) return fail("Expected 8-bit RGB PSB");
    if (!decode) return image;
    size_t pos = 26;
    for (int i = 0; i < 2; ++i) {
        if (pos + 4 > b.size()) return fail("Invalid PSB section");
        pos += 4ull + number(b, pos, 4);
    }
    if (pos + 8 > b.size() || number(b, pos, 4)) return fail("Invalid PSB layer size");
    pos += 8ull + number(b, pos + 4, 4);
    if (pos + 2 > b.size()) return fail("Missing PSB composite");
    const auto compression = number(b, pos, 2);
    if (compression > 1) return fail("Unsupported PSB compression");
    const size_t table = pos += 2;
    if (compression) pos += image.h * image.channels * 4;
    image.allocate();
    for (UINT c = 0; c < std::min(image.channels, 4u); ++c) for (UINT y = 0; y < image.h; ++y) {
        if (pos > b.size()) return fail("Short PSB row table");
        const auto length = compression ? number(b, table + (c * image.h + y) * 4, 4) : image.w;
        if (length > b.size() - pos) return fail("Truncated PSB row");
        const auto end = pos + length;
        UINT x = 0;
        while (pos < end) {
            const auto op = compression ? octet(b, pos++) : 0;
            if (op == 128) continue;
            const auto count = op < 128 ? op + 1 : 257 - op;
            if (count > image.w - x || (op < 128 ? count : 1) > end - pos) return fail("Bad PSB run");
            for (UINT i = 0; i < count; ++i)
                image.pixels[4 * (y * image.w + x++) + c] = static_cast<BYTE>(octet(b, pos + (op < 128 ? i : 0)));
            pos += op < 128 ? count : 1;
        }
        if (x != image.w) return fail("Incomplete PSB row");
    }
    return image;
}
// Softimage PIC was removed from stb. Decode the bounded 8-bit channel packets here.
Result<Image> pic(Bytes b, bool decode) {
    if (b.size() < 108 || chars(b).substr(88, 4) != "PICT") return fail("Invalid PIC header");
    Image image{number(b, 92, 2), number(b, 94, 2), 3};
    if (!validImage(image.w, image.h)) return fail("Invalid PIC dimensions");
    struct Packet { unsigned type, mask; };
    std::vector<Packet> packets;
    size_t pos = 104;
    do {
        if (pos + 4 > b.size() || packets.size() >= 8 || octet(b, pos + 1) != 8 ||
            octet(b, pos + 2) > 2 || !(octet(b, pos + 3) & 0xf0)) return fail("Bad PIC packet");
        packets.push_back({octet(b, pos + 2), octet(b, pos + 3)});
        if (packets.back().mask & 16) image.channels = 4;
        pos += 4;
    } while (octet(b, pos - 4));
    if (!decode) return image;
    image.allocate();
    for (UINT y = 0; y < image.h; ++y) for (auto [type, mask] : packets) {
        for (UINT x = 0; x < image.w;) {
            if (pos >= b.size()) return fail("Short PIC stream");
            unsigned n = type ? octet(b, pos++) : 1;
            const bool repeat = type == 1 || (type == 2 && n >= 128);
            if (type == 2) {
                if (n == 128) {
                    if (pos + 2 > b.size()) return fail("Short PIC run");
                    n = number(b, pos, 2);
                    pos += 2;
                } else n = repeat ? n - 127 : n + 1;
            }
            if (!n || n > image.w - x) return fail("Invalid PIC run");
            BYTE sample[4]{};
            for (UINT i = 0; i < n; ++i, ++x) for (UINT c = 0; c < 4; ++c) {
                if (!(mask & (128 >> c))) continue;
                if (!repeat || !i) {
                    if (pos >= b.size()) return fail("Truncated PIC sample");
                    sample[c] = static_cast<BYTE>(octet(b, pos++));
                }
                image.pixels[4 * (y * image.w + x) + c] = sample[c];
            }
        }
    }
    return image;
}
Result<Image> load(const Document& d, bool decode) {
    if (d.extension == ".qoi") return qoi(d.data, decode);
    if (d.extension == ".pbm") return pbm(d.data, decode);
    if (d.extension == ".psb") return psb(d.data, decode);
    if (d.extension == ".pic") return pic(d.data, decode);
    const auto* src = reinterpret_cast<const BYTE*>(d.data.data());
    const auto n = static_cast<int>(d.data.size());
    int w{}, h{}, channels{};
    if (!stbi_info_from_memory(src, n, &w, &h, &channels) || !validImage(w, h))
        return fail("Unsupported raster header or dimensions");
    Image image{static_cast<UINT>(w), static_cast<UINT>(h), static_cast<UINT>(channels)};
    if (d.extension == ".psd") image.channels = number(d.data, 12, 2);
    if (decode) {
        image.decoded.reset(stbi_load_from_memory(src, n, &w, &h, &channels, 4));
        if (!image.decoded || !validImage(w, h) || static_cast<UINT>(w) != image.w || static_cast<UINT>(h) != image.h)
            return fail("Raster decode failed");
    }
    return image;
}
class RasterExtHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "RasterExtHandler"; }
    std::span<const std::string_view> extensions() const noexcept override {
        static constexpr std::string_view list[]{".psd",".psb",".tga",".hdr",".qoi",".ppm",".pgm",".pbm",".pic"};
        return list;
    }
    bool probe(std::string_view ext, Bytes b) const override {
        const auto s = chars(b);
        if (ext == ".qoi") return s.starts_with("qoif");
        if (ext == ".psd" || ext == ".psb")
            return b.size() >= 26 && s.starts_with("8BPS") && number(b, 4, 2) == (ext == ".psd" ? 1u : 2u);
        if (ext == ".hdr") return s.starts_with("#?RADIANCE") || s.starts_with("#?RGBE");
        if (ext == ".pic") return s.starts_with("\x53\x80\xf6\x34");
        if (ext == ".ppm") return s.starts_with("P6") || s.starts_with("P3");
        if (ext == ".pgm") return s.starts_with("P5") || s.starts_with("P2");
        if (ext == ".pbm") return s.starts_with("P4") || s.starts_with("P1");
        return b.size() >= 18 && octet(b, 1) <= 1 && (octet(b, 2) & ~8u) >= 1 &&
            (octet(b, 2) & ~8u) <= 3 && validImage(number(b, 12, 2, true), number(b, 14, 2, true));
    }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        auto image = load(doc, true);
        if (!image) return std::unexpected(image.error());
        return rgba(image->data(), image->w, image->h, side);
    }
    Result<Properties> read_properties(const Document& doc) const override {
        auto i = load(doc, false);
        if (!i) return std::unexpected(i.error());
        return Properties{.comment = std::format(L"{} x {} | {} {}", i->w, i->h, i->channels,
                              doc.language.text(i->channels == 1 ? L"channel" : L"channels")),
                          .width = i->w, .height = i->h, .channels = i->channels};
    }
};
}
const IFormatHandler& rasterExt() { static RasterExtHandler h; return h; }
}
