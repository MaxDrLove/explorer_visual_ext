#include "img_common.h"
#include <charconv>
#include <cstring>

// Netpbm family: PBM/PGM/PPM (P1-P6, 1 to 16 bits), PAM (P7) and PFM (Pf/PF floating point).
namespace eve::img {
namespace {
constexpr bool blank(unsigned c) noexcept { return c == ' ' || (c >= 9 && c <= 13); }

// Tokens of the PNM header and of ASCII rasters; '#' starts a comment that runs to the end of the line.
class Scanner {
    Bytes b_;
    size_t i_;
public:
    Scanner(Bytes bytes, size_t start) noexcept : b_(bytes), i_(start) {}
    [[nodiscard]] size_t position() const noexcept { return i_; }
    void skip() noexcept {
        while (i_ < b_.size()) {
            const unsigned c = octet(b_, i_);
            if (c == '#') {
                while (i_ < b_.size() && octet(b_, i_) != '\n' && octet(b_, i_) != '\r') ++i_;
            } else if (blank(c)) {
                ++i_;
            } else {
                return;
            }
        }
    }
    std::string_view token() noexcept {
        skip();
        const size_t start = i_;
        while (i_ < b_.size() && !blank(octet(b_, i_)) && octet(b_, i_) != '#') ++i_;
        return chars(b_.subspan(start, i_ - start));
    }
    // Decimal value, saturating at 2^32 - 1; callers check the range they need.
    uint32_t integer() {
        skip();
        if (i_ >= b_.size()) truncated();
        uint64_t v = 0;
        size_t digits = 0;
        while (i_ < b_.size() && octet(b_, i_) >= '0' && octet(b_, i_) <= '9') {
            v = std::min<uint64_t>(v * 10 + (octet(b_, i_) - '0'), UINT32_MAX);
            ++i_;
            ++digits;
        }
        if (!digits) reject("Invalid image data");
        return static_cast<uint32_t>(v);
    }
    // One character of an ASCII bitmap, where the digits need no separator.
    unsigned character() {
        skip();
        if (i_ >= b_.size()) truncated();
        return octet(b_, i_++);
    }
    // Binary rasters start after a single whitespace byte; a CRLF pair counts as one when the data allows it.
    size_t rasterStart(size_t needed) noexcept {
        if (i_ < b_.size() && octet(b_, i_) == '#') {
            while (i_ < b_.size() && octet(b_, i_) != '\n') ++i_;
        }
        if (i_ < b_.size()) {
            const bool cr = octet(b_, i_) == '\r';
            ++i_;
            if (cr && i_ < b_.size() && octet(b_, i_) == '\n' && b_.size() - i_ > needed) ++i_;
        }
        return i_;
    }
};

struct Header {
    char kind{};            // '1'..'7'; 'f' = grayscale PFM, 'F' = colour PFM
    UINT w{}, h{};
    uint32_t maxval{1};
    UINT depth{1};          // samples per pixel
    std::string tuple{};    // PAM TUPLTYPE
    bool little{};          // PFM byte order
    size_t start{};         // first raster byte (ASCII kinds: where token scanning continues)
};

uint32_t decimal(std::string_view text) {
    uint32_t v{};
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
    if (ec != std::errc{} || end != text.data() + text.size()) reject("Invalid image header");
    return v;
}

std::string_view trimmed(std::string_view s) noexcept {
    while (!s.empty() && blank(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && blank(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

Header parsePam(Bytes data) {
    Header hd;
    hd.kind = '7';
    size_t i = 2;
    bool done = false;
    uint32_t w = 0, h = 0, depth = 0, maxval = 0;
    for (int lines = 0; lines < 512 && i < data.size() && !done; ++lines) {
        const size_t begin = i;
        while (i < data.size() && octet(data, i) != '\n') ++i;
        std::string_view line = trimmed(chars(data.subspan(begin, i - begin)));
        if (i < data.size()) ++i;
        if (line.empty() || line.front() == '#') continue;
        const size_t split = line.find_first_of(" \t");
        const std::string_view key = line.substr(0, split);
        const std::string_view value = split == std::string_view::npos ? std::string_view{} : trimmed(line.substr(split));
        if (key == "ENDHDR") done = true;
        else if (key == "WIDTH") w = decimal(value);
        else if (key == "HEIGHT") h = decimal(value);
        else if (key == "DEPTH") depth = decimal(value);
        else if (key == "MAXVAL") maxval = decimal(value);
        else if (key == "TUPLTYPE") hd.tuple += (hd.tuple.empty() ? "" : " ") + std::string(value);
    }
    if (!done || !w || !h || !depth || !maxval) reject("Invalid image header");
    if (maxval > 65535 || depth > 16) reject("Unsupported image variant");
    hd.w = w;
    hd.h = h;
    hd.depth = depth;
    hd.maxval = maxval;
    hd.start = i;
    return hd;
}

Header parseHeader(Bytes data) {
    if (data.size() < 3 || octet(data, 0) != 'P') reject("Invalid image header");
    const unsigned t = octet(data, 1);
    if (t == '7') return parsePam(data);
    if (!((t >= '1' && t <= '6') || t == 'f' || t == 'F')) reject("Invalid image header");
    if (!blank(octet(data, 2)) && octet(data, 2) != '#') reject("Invalid image header");
    Header hd;
    hd.kind = static_cast<char>(t);
    Scanner s(data, 2);
    const uint32_t w = s.integer(), h = s.integer();
    if (w > 32768 || h > 32768 || !validImage(w, h)) reject("Image dimensions are out of range");
    hd.w = w;
    hd.h = h;
    if (t == 'f' || t == 'F') {
        const auto token = s.token();
        double scale{};
        const auto [end, ec] = std::from_chars(token.data(), token.data() + token.size(), scale);
        if (ec != std::errc{} || end != token.data() + token.size() || scale == 0) reject("Invalid image header");
        hd.little = scale < 0;
        hd.depth = t == 'F' ? 3 : 1;
        hd.maxval = 0;
    } else if (t == '1' || t == '4') {
        hd.maxval = 1;
    } else {
        hd.maxval = s.integer();
        if (!hd.maxval || hd.maxval > 65535) reject("Unsupported image variant");
        hd.depth = (t == '3' || t == '6') ? 3 : 1;
    }
    hd.start = s.position();
    return hd;
}

size_t rasterBytes(const Header& hd) noexcept {
    const size_t pixels = size_t(hd.w) * hd.h;
    switch (hd.kind) {
        case '4': return size_t((hd.w + 7) / 8) * hd.h;
        case 'f': case 'F': return pixels * hd.depth * 4;
        default: return pixels * hd.depth * (hd.maxval > 255 ? 2 : 1);
    }
}

std::vector<BYTE> levels(uint32_t maxval) {
    std::vector<BYTE> table(size_t(maxval) + 1);
    for (uint32_t v = 0; v <= maxval; ++v) table[v] = static_cast<BYTE>((uint64_t(v) * 255 + maxval / 2) / maxval);
    return table;
}

float loadFloat(const std::byte* p, bool little) noexcept {
    uint32_t u{};
    std::memcpy(&u, p, sizeof u);
    if (little != (std::endian::native == std::endian::little)) u = std::byteswap(u);
    return std::bit_cast<float>(u);
}

void putPixel(BYTE* out, unsigned r, unsigned g, unsigned b, unsigned a = 255) noexcept {
    out[0] = static_cast<BYTE>(r);
    out[1] = static_cast<BYTE>(g);
    out[2] = static_cast<BYTE>(b);
    out[3] = static_cast<BYTE>(a);
}

enum class Model { Gray, Rgb, Cmyk };
struct PamLayout {
    Model model{Model::Gray};
    bool alpha{};
    UINT samples{1};        // colour samples before the optional alpha sample
};

PamLayout pamLayout(const Header& hd) {
    std::string tuple = hd.tuple;
    for (auto& c : tuple) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    PamLayout layout;
    if (tuple.ends_with("_ALPHA")) {
        layout.alpha = true;
        tuple.resize(tuple.size() - 6);
    }
    // BLACKANDWHITE needs no special case: its maxval is 1 and 1 means white, which is what the scaling gives.
    if (tuple == "BLACKANDWHITE" || tuple == "GRAYSCALE") {
    } else if (tuple == "RGB") {
        layout.model = Model::Rgb;
        layout.samples = 3;
    } else if (tuple == "CMYK") {
        layout.model = Model::Cmyk;
        layout.samples = 4;
    } else {
        // Unknown or missing TUPLTYPE: guess from the depth, the way other viewers do.
        layout.alpha = hd.depth == 2 || hd.depth == 4;
        layout.model = hd.depth >= 3 ? Model::Rgb : Model::Gray;
        layout.samples = hd.depth >= 3 ? 3 : 1;
    }
    if (layout.samples + (layout.alpha ? 1u : 0u) > hd.depth) reject("Invalid image header");
    return layout;
}

void readBits(Bytes data, const Header& hd, Picture& p) {
    BYTE* out = p.pixels.data();
    if (hd.kind == '1') {
        Scanner s(data, hd.start);
        for (size_t n = 0, count = size_t(hd.w) * hd.h; n < count; ++n) {
            const unsigned c = s.character();
            if (c != '0' && c != '1') reject("Invalid image data");
            const unsigned v = c == '0' ? 255 : 0;
            putPixel(out + n * 4, v, v, v);
        }
        return;
    }
    const size_t stride = (hd.w + 7) / 8;
    for (UINT y = 0; y < hd.h; ++y) {
        const size_t row = hd.start + y * stride;
        for (UINT x = 0; x < hd.w; ++x) {
            const unsigned v = ((octet(data, row + (x >> 3)) >> (7 - (x & 7))) & 1u) ? 0u : 255u;
            putPixel(out + (size_t(y) * hd.w + x) * 4, v, v, v);
        }
    }
}

void readIntegers(Bytes data, const Header& hd, Picture& p) {
    const std::vector<BYTE> lut = levels(hd.maxval);
    const bool ascii = hd.kind == '2' || hd.kind == '3';
    const bool wide = hd.maxval > 255;
    const size_t count = size_t(hd.w) * hd.h;
    PamLayout pam;
    if (hd.kind == '7') pam = pamLayout(hd);
    else if (hd.depth == 3) { pam.model = Model::Rgb; pam.samples = 3; }
    Scanner s(data, hd.start);
    size_t offset = hd.start;
    BYTE* out = p.pixels.data();
    std::array<unsigned, 16> v{};
    for (size_t n = 0; n < count; ++n, out += 4) {
        for (UINT c = 0; c < hd.depth; ++c) {
            unsigned raw;
            if (ascii) {
                raw = s.integer();
            } else if (wide) {
                raw = octet(data, offset) << 8 | octet(data, offset + 1);
                offset += 2;
            } else {
                raw = octet(data, offset++);
            }
            v[c] = lut[std::min<unsigned>(raw, hd.maxval)];
        }
        unsigned a = pam.alpha ? v[pam.samples] : 255;
        switch (pam.model) {
            case Model::Gray: putPixel(out, v[0], v[0], v[0], a); break;
            case Model::Rgb: putPixel(out, v[0], v[1], v[2], a); break;
            case Model::Cmyk:
                putPixel(out, (255 - v[0]) * (255 - v[3]) / 255, (255 - v[1]) * (255 - v[3]) / 255,
                         (255 - v[2]) * (255 - v[3]) / 255, a);
                break;
        }
    }
}

// Floating-point rasters are read through this view; `hd.start` must already point at the first float.
struct FloatRaster {
    const std::byte* base;
    bool color, little;
    size_t count;
    std::array<float, 3> at(size_t pixel) const noexcept {
        const std::byte* q = base + pixel * (color ? 12 : 4);
        const float r = loadFloat(q, little);
        return color ? std::array{r, loadFloat(q + 4, little), loadFloat(q + 8, little)} : std::array{r, r, r};
    }
    // Rule shared by all HDR inputs: white is 1.0, and content whose 99th-percentile luminance exceeds 4 is divided by it.
    float gain() const {
        Exposure exposure;
        const size_t step = sampleStep(count);
        for (size_t n = 0; n < count; n += step) {
            const auto c = at(n);
            exposure.add(c[0], c[1], c[2]);
        }
        return exposure.gain(0.99);
    }
};

FloatRaster floatRaster(Bytes data, const Header& hd) noexcept {
    return {data.data() + hd.start, hd.kind == 'F', hd.little, size_t(hd.w) * hd.h};
}

void readFloats(Bytes data, const Header& hd, Picture& p, float gain) {
    const FloatRaster raster = floatRaster(data, hd);
    BYTE* out = p.pixels.data();
    // Rows are stored bottom to top.
    for (UINT y = 0; y < hd.h; ++y) {
        const size_t source = size_t(hd.h - 1 - y) * hd.w;
        for (UINT x = 0; x < hd.w; ++x, out += 4) {
            const auto c = raster.at(source + x);
            putPixel(out, srgb8(c[0] * gain), srgb8(c[1] * gain), srgb8(c[2] * gain));
        }
    }
}

Picture read(Bytes data, bool decode) {
    const Header hd = parseHeader(data);
    Picture p;
    p.w = hd.w;
    p.h = hd.h;
    switch (hd.kind) {
        case '1': case '2': case '4': case '5': case 'f': p.channels = 1; break;
        case '3': case '6': case 'F': p.channels = 3; break;
        default: p.channels = hd.depth; break;
    }
    const bool pfm = hd.kind == 'f' || hd.kind == 'F';
    const bool ascii = hd.kind <= '3';
    const wchar_t* family = hd.kind == '1' || hd.kind == '4' ? L"PBM" : hd.kind == '2' || hd.kind == '5' ? L"PGM"
        : hd.kind == '3' || hd.kind == '6' ? L"PPM" : hd.kind == '7' ? L"PAM" : L"PFM";
    p.format = pfm ? std::format(L"{} ({})", family, hd.kind == 'F' ? L"RGB" : L"grayscale")
        : hd.kind == '7' ? std::wstring(family) : std::format(L"{} (P{})", family, hd.kind);
    if (hd.kind == '7' && !hd.tuple.empty()) p.note(L"Tuple type", std::wstring(hd.tuple.begin(), hd.tuple.end()));
    if (!pfm) {
        p.note(L"Bits per channel", hd.maxval == 1 && hd.kind != '7' ? L"1" : hd.maxval > 255 ? L"16" : L"8");
        if (hd.maxval != 1 && hd.maxval != 255 && hd.maxval != 65535)
            p.note(L"Maximum sample value", std::to_wstring(hd.maxval));
    } else {
        p.note(L"Bits per channel", L"32");
        p.note(L"Sample byte order", hd.little ? L"little-endian" : L"big-endian");
    }
    if (!decode && !pfm) return p;

    Header bound = hd;
    if (!ascii) {
        const size_t needed = rasterBytes(hd);
        Scanner s(data, hd.start);
        if (hd.kind != '7') bound.start = s.rasterStart(needed);
        if (data.size() < bound.start || data.size() - bound.start < needed) {
            if (decode) truncated();
            return p;
        }
    }
    float gain = 1.f;
    if (pfm) {
        gain = floatRaster(data, bound).gain();
        if (gain != 1.f) p.note(L"Display exposure", exposureText(gain));
    }
    if (!decode) return p;
    p.allocate();
    if (pfm) readFloats(data, bound, p, gain);
    else if (hd.kind == '1' || hd.kind == '4') readBits(data, bound, p);
    else readIntegers(data, bound, p);
    return p;
}
}

Result<Picture> decodePnm(Bytes data, bool decode) {
    return guarded([&]() -> Result<Picture> { return read(data, decode); });
}
}
