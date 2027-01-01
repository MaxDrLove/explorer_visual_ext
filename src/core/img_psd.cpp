#include "img_common.h"
#include "tools.h"
#include <cstring>

// Photoshop PSD/PSB: the merged ("composite") image only. Bitmap, grayscale, indexed, RGB, CMYK, Lab and multichannel
// modes at 1, 8, 16 and 32 bits per channel, stored raw, PackBits coded or zlib compressed.
namespace eve::img {
namespace {
namespace mode {
inline constexpr unsigned bitmap = 0, gray = 1, indexed = 2, rgb = 3, cmyk = 4, multichannel = 7, duotone = 8, lab = 9;
}

struct Header {
    bool large{};
    unsigned channels{}, depth{}, mode{};
    UINT w{}, h{};
    size_t palette{};       // 768 bytes of R, G, B tables (indexed colour)
    bool hasPalette{};
    size_t image{};         // offset of the compression field
    std::optional<int> layers;      // negative: the first extra channel is the transparency of the merged image
};

uint64_t wide(Bytes b, size_t i) {
    const uint64_t hi = number(b, i, 4), lo = number(b, i + 4, 4);
    return hi << 32 | lo;
}

unsigned colorChannels(unsigned m) noexcept {
    switch (m) {
        case mode::rgb: case mode::lab: return 3;
        case mode::cmyk: return 4;
        default: return 1;
    }
}

const wchar_t* modeName(unsigned m) noexcept {
    switch (m) {
        case mode::bitmap: return L"Bitmap";
        case mode::gray: return L"Grayscale";
        case mode::indexed: return L"Indexed";
        case mode::rgb: return L"RGB";
        case mode::cmyk: return L"CMYK";
        case mode::multichannel: return L"Multichannel";
        case mode::duotone: return L"Duotone";
        default: return L"Lab";
    }
}

Header parse(Bytes data) {
    if (data.size() < 26 || chars(data.first(4)) != "8BPS") reject("Invalid image header");
    Header hd;
    const unsigned version = number(data, 4, 2);
    if (version != 1 && version != 2) reject("Unsupported image variant");
    hd.large = version == 2;
    hd.channels = number(data, 12, 2);
    const uint32_t h = number(data, 14, 4), w = number(data, 18, 4);
    hd.depth = number(data, 22, 2);
    hd.mode = number(data, 24, 2);
    if (!hd.channels || hd.channels > 56 || (hd.depth != 1 && hd.depth != 8 && hd.depth != 16 && hd.depth != 32))
        reject("Invalid image header");
    if (hd.mode > mode::lab || hd.mode == 5 || hd.mode == 6) reject("Unsupported image variant");
    if (w > 32768 || h > 32768 || !validImage(w, h)) reject("Image dimensions are out of range");
    hd.w = w;
    hd.h = h;

    size_t pos = 26;
    const size_t modeData = number(data, pos, 4);
    pos += 4;
    if (modeData > data.size() - pos) truncated();
    if (hd.mode == mode::indexed && modeData >= 768) {
        hd.palette = pos;
        hd.hasPalette = true;
    }
    pos += modeData;
    const size_t resources = number(data, pos, 4);
    pos += 4;
    if (resources > data.size() - pos) truncated();
    pos += resources;
    const size_t field = hd.large ? 8 : 4;
    if (pos > data.size() || data.size() - pos < field) truncated();
    const uint64_t masks = hd.large ? wide(data, pos) : number(data, pos, 4);
    pos += field;
    if (masks > data.size() - pos) truncated();
    if (masks >= field + 2) {
        const uint64_t info = hd.large ? wide(data, pos) : number(data, pos, 4);
        if (info >= 2) hd.layers = static_cast<int16_t>(number(data, pos + field, 2));
    }
    pos += static_cast<size_t>(masks);
    if (pos > data.size() || data.size() - pos < 2) truncated();
    hd.image = pos;
    return hd;
}

// Gives access to one row of one channel whatever the compression is.
class Planes {
    Bytes data_;
    const Header& hd_;
    size_t rowBytes_;
    unsigned compression_;
    unsigned wanted_;
    std::vector<size_t> offset_, length_;
    Buffer inflated_;
public:
    Planes(Bytes data, const Header& hd, unsigned wanted) : data_(data), hd_(hd), wanted_(wanted) {
        rowBytes_ = hd.depth == 1 ? (hd.w + 7) / 8 : size_t(hd.w) * hd.depth / 8;
        compression_ = number(data, hd.image, 2);
        const size_t start = hd.image + 2;
        if (compression_ == 0) {
            if (data.size() - start < size_t(wanted) * hd.h * rowBytes_) truncated();
        } else if (compression_ == 1) {
            const size_t entry = hd.large ? 4 : 2;
            const size_t table = size_t(hd.channels) * hd.h * entry;
            if (data.size() - start < table) truncated();
            size_t at = start + table;
            offset_.resize(size_t(wanted) * hd.h);
            length_.resize(offset_.size());
            for (size_t i = 0; i < size_t(wanted) * hd.h; ++i) {
                const size_t n = number(data, start + i * entry, entry);
                offset_[i] = at;
                length_[i] = n;
                at += n;
                if (at > data.size()) truncated();
            }
        } else if (compression_ == 2 || compression_ == 3) {
            if (compression_ == 3 && hd.depth == 32) reject("Unsupported image variant");
            const size_t total = size_t(hd.channels) * hd.h * rowBytes_;
            if (total > 256 * MiB) reject("Image dimensions are out of range");
            auto out = inflateZlib(data.subspan(start), total);
            if (!out) reject("Invalid image data");
            if (out->size() < total) truncated();
            inflated_ = std::move(*out);
            if (compression_ == 3) predict();
        } else {
            reject("Unsupported image variant");
        }
    }
    [[nodiscard]] unsigned compression() const noexcept { return compression_; }
    [[nodiscard]] const BYTE* row(unsigned channel, UINT y, std::vector<BYTE>& buffer) const {
        if (channel >= wanted_) reject("Invalid image data");
        const size_t index = size_t(channel) * hd_.h + y;
        if (compression_ == 0) {
            return reinterpret_cast<const BYTE*>(data_.data()) + hd_.image + 2 + index * rowBytes_;
        }
        if (compression_ != 1) return reinterpret_cast<const BYTE*>(inflated_.data()) + index * rowBytes_;
        buffer.resize(rowBytes_);
        const BYTE* src = reinterpret_cast<const BYTE*>(data_.data()) + offset_[index];
        const size_t length = length_[index];
        size_t i = 0, o = 0;
        while (o < rowBytes_ && i < length) {
            const int n = static_cast<int8_t>(src[i++]);
            if (n >= 0) {
                const size_t count = std::min<size_t>(size_t(n) + 1, std::min(length - i, rowBytes_ - o));
                std::memcpy(&buffer[o], src + i, count);
                i += size_t(n) + 1;
                o += count;
            } else if (n != -128) {
                if (i >= length) break;
                const size_t count = std::min<size_t>(size_t(1 - n), rowBytes_ - o);
                std::memset(&buffer[o], src[i++], count);
                o += count;
            }
        }
        if (o < rowBytes_) reject("Invalid image data");
        return buffer.data();
    }
private:
    // ZIP with prediction stores each row as running differences (bytes, or big-endian words at 16 bits).
    void predict() {
        auto* p = reinterpret_cast<BYTE*>(inflated_.data());
        for (size_t r = 0; r < size_t(hd_.channels) * hd_.h; ++r, p += rowBytes_) {
            if (hd_.depth == 16) {
                for (size_t i = 2; i + 1 < rowBytes_; i += 2) {
                    const unsigned v = ((p[i] << 8 | p[i + 1]) + (p[i - 2] << 8 | p[i - 1])) & 0xffff;
                    p[i] = static_cast<BYTE>(v >> 8);
                    p[i + 1] = static_cast<BYTE>(v);
                }
            } else {
                for (size_t i = 1; i < rowBytes_; ++i) p[i] = static_cast<BYTE>(p[i] + p[i - 1]);
            }
        }
    }
};

// One sample of a row reduced to eight bits.
BYTE sample(const BYTE* row, UINT x, unsigned depth) {
    switch (depth) {
        case 8: return row[x];
        case 16: return static_cast<BYTE>(((row[2 * size_t(x)] << 8 | row[2 * size_t(x) + 1]) * 255 + 32767) / 65535);
        case 32: {
            uint32_t u;
            std::memcpy(&u, row + 4 * size_t(x), 4);
            return srgb8(std::bit_cast<float>(std::byteswap(u)));
        }
        default: return static_cast<BYTE>(((row[x >> 3] >> (7 - (x & 7))) & 1) ? 0 : 255);
    }
}

std::array<BYTE, 3> fromLab(unsigned l8, unsigned a8, unsigned b8) noexcept {
    const double fy = (l8 * 100.0 / 255 + 16) / 116, fx = fy + (static_cast<int>(a8) - 128) / 500.0,
                 fz = fy - (static_cast<int>(b8) - 128) / 200.0;
    auto inverse = [](double t) { return t * t * t > 0.008856 ? t * t * t : (t - 16.0 / 116) / 7.787; };
    const double x = 0.9642 * inverse(fx), y = inverse(fy), z = 0.8249 * inverse(fz);
    const double r = 3.1338561 * x - 1.6168667 * y - 0.4906146 * z, g = -0.9787684 * x + 1.9161415 * y + 0.0334540 * z,
                 b = 0.0719453 * x - 0.2289914 * y + 1.4052427 * z;
    return {srgb8(static_cast<float>(r)), srgb8(static_cast<float>(g)), srgb8(static_cast<float>(b))};
}

Picture read(Bytes data, bool decode) {
    const Header hd = parse(data);
    Picture p;
    p.w = hd.w;
    p.h = hd.h;
    p.channels = hd.channels;
    p.format = hd.large ? L"Photoshop PSB" : L"Photoshop PSD";
    p.note(L"Color model", modeName(hd.mode));
    p.note(L"Bits per channel", std::to_wstring(hd.depth));
    if (hd.layers) p.note(L"Layers", std::to_wstring(std::abs(*hd.layers)));
    if (hd.image + 2 <= data.size()) {
        const unsigned method = number(data, hd.image, 2);
        if (method <= 3)
            p.note(L"Image compression",
                   method == 0 ? L"Uncompressed" : method == 1 ? L"RLE" : method == 2 ? L"ZIP" : L"ZIP with prediction");
    }
    if (!decode) return p;

    const unsigned colors = colorChannels(hd.mode);
    const bool alpha = hd.layers && *hd.layers < 0 && hd.channels > colors &&
                       (hd.mode == mode::gray || hd.mode == mode::rgb || hd.mode == mode::cmyk);
    const unsigned wanted = std::min(hd.channels, colors + (alpha ? 1u : 0u));
    if (hd.mode == mode::bitmap && hd.depth != 1) reject("Unsupported image variant");
    if (hd.mode == mode::indexed && hd.depth != 8) reject("Unsupported image variant");
    if (hd.depth == 1 && hd.mode != mode::bitmap) reject("Unsupported image variant");
    if (hd.channels < colors) reject("Invalid image header");
    const Planes planes(data, hd, wanted);

    p.allocate();
    std::array<std::vector<BYTE>, 5> scratch;
    std::array<const BYTE*, 5> rows{};
    for (UINT y = 0; y < hd.h; ++y) {
        for (unsigned c = 0; c < wanted; ++c) rows[c] = planes.row(c, y, scratch[c]);
        BYTE* out = &p.pixels[size_t(y) * hd.w * 4];
        for (UINT x = 0; x < hd.w; ++x, out += 4) {
            std::array<unsigned, 5> v{};
            for (unsigned c = 0; c < wanted; ++c) v[c] = sample(rows[c], x, hd.depth);
            switch (hd.mode) {
                case mode::rgb:
                    out[0] = static_cast<BYTE>(v[0]);
                    out[1] = static_cast<BYTE>(v[1]);
                    out[2] = static_cast<BYTE>(v[2]);
                    break;
                case mode::cmyk:
                    // Photoshop stores CMYK inverted: 255 means no ink.
                    out[0] = static_cast<BYTE>(v[0] * v[3] / 255);
                    out[1] = static_cast<BYTE>(v[1] * v[3] / 255);
                    out[2] = static_cast<BYTE>(v[2] * v[3] / 255);
                    break;
                case mode::lab: {
                    const auto c = fromLab(v[0], v[1], v[2]);
                    out[0] = c[0];
                    out[1] = c[1];
                    out[2] = c[2];
                    break;
                }
                case mode::indexed:
                    if (hd.hasPalette) {
                        out[0] = static_cast<BYTE>(octet(data, hd.palette + v[0]));
                        out[1] = static_cast<BYTE>(octet(data, hd.palette + 256 + v[0]));
                        out[2] = static_cast<BYTE>(octet(data, hd.palette + 512 + v[0]));
                    } else {
                        out[0] = out[1] = out[2] = static_cast<BYTE>(v[0]);
                    }
                    break;
                default: out[0] = out[1] = out[2] = static_cast<BYTE>(v[0]); break;
            }
            if (alpha) out[3] = static_cast<BYTE>(v[colors]);
        }
    }
    return p;
}
}

Result<Picture> decodePsd(Bytes data, bool decode) {
    return guarded([&]() -> Result<Picture> { return read(data, decode); });
}
}
