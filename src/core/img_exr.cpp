#include "img_reader.h"
#include "tools.h"
#include <chrono>
#include <cstring>
#include <map>

// OpenEXR 2.x/3.x: scanline and tiled images (single part, or the first image part of a multipart file) compressed
// with NONE, RLE, ZIPS, ZIP, PIZ, PXR24, B44 and B44A. The picture is decoded at a reduced size: the image is sampled
// on a lattice and averaged per cell, and only the chunks that contain lattice points are read and decompressed.
#if ENABLE_EXTRA_CODECS
namespace eve::img {
namespace {
using Clock = std::chrono::steady_clock;

constexpr uint32_t kMagic = 0x01312f76u;                    // 76 2F 31 01
constexpr int64_t kMaxSide = 1 << 20;                       // larger data windows are refused outright
constexpr size_t kBlockLimit = 128 * MiB;                   // raw bytes of one chunk
constexpr size_t kBudget = 96 * MiB;                        // raw bytes decompressed for one preview (inflate speed)
constexpr size_t kPizBudget = 32 * MiB;                     // ... for PIZ, whose Huffman and wavelet passes are slower
constexpr size_t kMaxCells = 4 * MiB;                       // pixels of the reduced picture
constexpr size_t kMaxTableEntries = 2 * MiB;                // offset table entries read at once
constexpr auto kDeadline = std::chrono::milliseconds(2000);
constexpr size_t kHeaderPrefix[]{0, 1 * MiB, 8 * MiB};      // bytes tried for the header (0: what the registry gave us)

enum Sample : uint32_t { kUint = 0, kHalf = 1, kFloat = 2 };

struct NeedMore {};     // the header continues past the bytes read so far
struct TooLarge {};     // the image would take too long to decode: show a card

struct Channel {
    std::string name;
    uint32_t type{};
    int32_t xs{1}, ys{1};
    bool linear{};
};

struct Part {
    std::string kind, name;
    std::vector<Channel> channels;
    uint32_t compression{}, lineOrder{};
    int32_t data[4]{}, display[4]{};                        // xMin yMin xMax yMax
    float aspect{1.f};
    bool tiled{}, deep{};
    uint32_t tileW{}, tileH{}, levelMode{}, rounding{};
    int64_t chunkCount{-1};
    float chroma[8]{};
    bool hasChroma{};
    std::string comments;
    [[nodiscard]] int64_t width() const noexcept { return int64_t(data[2]) - data[0] + 1; }
    [[nodiscard]] int64_t height() const noexcept { return int64_t(data[3]) - data[1] + 1; }
};

struct File {
    uint32_t version{};
    bool multipart{};
    std::vector<Part> parts;
    uint64_t tablesAt{};                                    // first byte after the headers
};

// ---- Small helpers --------------------------------------------------------------------------------------------
int64_t floorDiv(int64_t a, int64_t b) noexcept {
    const int64_t q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}
int64_t ceilDiv(int64_t a, int64_t b) noexcept { return floorDiv(a + b - 1, b); }
bool sampledLine(int64_t y, int32_t ys) noexcept { return floorDiv(y, ys) * ys == y; }
// Samples of a channel with sampling `xs` in the pixel columns [x0, x0 + n).
int64_t sampleCount(int64_t x0, int64_t n, int32_t xs) noexcept { return floorDiv(x0 + n - 1, xs) - floorDiv(x0 - 1, xs); }
size_t typeSize(uint32_t type) noexcept { return type == kHalf ? 2 : 4; }
const uint8_t* bytesOf(Bytes b) noexcept { return reinterpret_cast<const uint8_t*>(b.data()); }
uint16_t le16(const uint8_t* p) noexcept { return static_cast<uint16_t>(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t* p) noexcept { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }

int linesPerBlock(uint32_t compression) noexcept {
    switch (compression) {
        case 0: case 1: case 2: return 1;
        case 3: case 5: return 16;
        case 4: case 6: case 7: case 8: return 32;
        case 9: case 10: case 12: return 256;
        case 11: return 32;
        default: return 1;
    }
}
bool decodable(uint32_t compression) noexcept { return compression <= 7; }
const wchar_t* compressionName(uint32_t compression) noexcept {
    static constexpr const wchar_t* names[]{L"Uncompressed", L"RLE", L"ZIPS", L"ZIP", L"PIZ", L"PXR24", L"B44", L"B44A",
                                            L"DWAA", L"DWAB", L"HTJ2K (256 lines)", L"HTJ2K (32 lines)",
                                            L"HTJ2K (lossy)", L"ZSTD"};
    return compression < std::size(names) ? names[compression] : L"Unknown";
}

// ---- Header ---------------------------------------------------------------------------------------------------
class Cursor {
public:
    Cursor(Bytes bytes, bool whole) : bytes_(bytes), whole_(whole) {}
    [[nodiscard]] size_t pos() const noexcept { return at_; }
    void need(size_t n) const {
        if (n <= bytes_.size() - at_) return;
        if (whole_) truncated();
        throw NeedMore{};
    }
    Bytes take(size_t n) {
        need(n);
        const auto view = bytes_.subspan(at_, n);
        at_ += n;
        return view;
    }
    uint8_t u8() { return static_cast<uint8_t>(take(1)[0]); }
    uint8_t peek() const {
        need(1);
        return static_cast<uint8_t>(bytes_[at_]);
    }
    uint32_t u32() { return le32(bytesOf(take(4))); }
    int32_t i32() { return static_cast<int32_t>(u32()); }
    float f32() { return std::bit_cast<float>(u32()); }
    std::string text(size_t limit) {
        std::string s;
        for (;;) {
            const char c = static_cast<char>(u8());
            if (!c) return s;
            if (s.size() >= limit) reject("Invalid image header");
            s += c;
        }
    }

private:
    Bytes bytes_;
    bool whole_;
    size_t at_{};
};

void parseChannels(Cursor v, Part& p) {
    while (v.peek() != 0) {
        Channel c;
        c.name = v.text(255);
        c.type = v.u32();
        c.linear = v.u8() != 0;
        v.take(3);
        c.xs = v.i32();
        c.ys = v.i32();
        if (c.type > kFloat) reject("Unsupported image variant");
        if (c.xs < 1 || c.ys < 1 || p.channels.size() >= 1024) reject("Invalid image header");
        p.channels.push_back(std::move(c));
    }
}

void parsePart(Cursor& c, Part& p) {
    bool hasChannels = false, hasCompression = false, hasWindow = false;
    for (int count = 0;; ++count) {
        const std::string name = c.text(255);
        if (name.empty()) break;
        if (count >= 4096) reject("Invalid image header");
        const std::string type = c.text(255);
        const int32_t size = c.i32();
        if (size < 0) reject("Invalid image header");
        const Bytes value = c.take(static_cast<size_t>(size));
        Cursor v(value, true);
        const auto text = [&] { return std::string(chars(value).substr(0, 1024)); };
        if (name == "channels" && type == "chlist") {
            parseChannels(v, p);
            hasChannels = true;
        } else if (name == "compression") {
            p.compression = v.u8();
            hasCompression = true;
        } else if (name == "dataWindow") {
            for (auto& n : p.data) n = v.i32();
            hasWindow = true;
        } else if (name == "displayWindow") {
            for (auto& n : p.display) n = v.i32();
        } else if (name == "lineOrder") {
            p.lineOrder = v.u8();
        } else if (name == "pixelAspectRatio") {
            p.aspect = v.f32();
        } else if (name == "tiles") {
            p.tileW = v.u32();
            p.tileH = v.u32();
            const unsigned mode = v.u8();
            p.levelMode = mode & 0xf;
            p.rounding = mode >> 4;
            if (!p.tileW || !p.tileH || p.levelMode > 2 || p.rounding > 1 || p.tileW > (1u << 16) ||
                p.tileH > (1u << 16) || uint64_t(p.tileW) * p.tileH > (1u << 22))
                reject("Unsupported image variant");
        } else if (name == "chromaticities" && size >= 32) {
            for (auto& f : p.chroma) f = v.f32();
            p.hasChroma = true;
        } else if (name == "comments") {
            p.comments = text();
        } else if (name == "type") {
            p.kind = text();
        } else if (name == "name") {
            p.name = text();
        } else if (name == "chunkCount" && size == 4) {
            p.chunkCount = v.i32();
        }
    }
    if (!hasChannels || !hasCompression || !hasWindow || p.channels.empty()) reject("Invalid image header");
    if (p.width() < 1 || p.height() < 1 || p.width() > kMaxSide || p.height() > kMaxSide)
        reject("Image dimensions are out of range");
}

File parseFile(Bytes bytes, bool whole) {
    Cursor c(bytes, whole);
    if (c.u32() != kMagic) reject("Invalid image header");
    File f;
    f.version = c.u32();
    if ((f.version & 0xffu) != 2) reject("Unsupported image variant");
    f.multipart = (f.version & 0x1000u) != 0;
    do {
        Part p;
        parsePart(c, p);
        if (f.multipart || !p.kind.empty()) {
            if (p.kind.empty() || (f.multipart && p.chunkCount < 0)) reject("Invalid image header");
            p.tiled = p.kind == "tiledimage" || p.kind == "deeptile";
            p.deep = p.kind.starts_with("deep");
        } else {
            p.tiled = (f.version & 0x200u) != 0;
            p.deep = (f.version & 0x800u) != 0;
        }
        if (p.tiled && !p.tileW) reject("Invalid image header");
        if (p.display[2] < p.display[0] || p.display[3] < p.display[1]) std::memcpy(p.display, p.data, sizeof p.display);
        f.parts.push_back(std::move(p));
        if (f.parts.size() > 256) reject("Invalid image header");
    } while (f.multipart && c.peek() != 0);
    if (f.multipart) c.u8();
    f.tablesAt = c.pos();
    return f;
}

File readHeaders(Reader& reader, const Document& doc) {
    for (const size_t want : kHeaderPrefix) {
        const Bytes prefix = want ? reader.at(0, static_cast<size_t>(std::min<uint64_t>(want, reader.size()))) : Bytes(doc.data);
        try {
            return parseFile(prefix, prefix.size() >= reader.size());
        } catch (const NeedMore&) {
        }
    }
    reject("Invalid image header");
}

// ---- Channels shown -------------------------------------------------------------------------------------------
struct Selection {
    int r{-1}, g{-1}, b{-1}, a{-1}, y{-1};      // indices into Part::channels
    std::string layer;
    [[nodiscard]] bool gray() const noexcept { return r < 0; }
    [[nodiscard]] bool usable() const noexcept { return r >= 0 || y >= 0; }
    [[nodiscard]] UINT count() const noexcept { return (gray() ? 1u : 3u) + (a >= 0 ? 1u : 0u); }
};

// The base layer wins; otherwise the first layer (by name) that has R, G, B or Y. Only channels that are not
// subsampled can be shown. Luminance-chroma files (Y, RY, BY) are shown as their luminance.
Selection pickChannels(const Part& p) {
    std::map<std::string, Selection> layers;
    for (size_t i = 0; i < p.channels.size(); ++i) {
        const Channel& c = p.channels[i];
        if (c.xs != 1 || c.ys != 1) continue;
        const auto dot = c.name.rfind('.');
        std::string base = dot == std::string::npos ? c.name : c.name.substr(dot + 1);
        for (auto& ch : base) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        Selection& s = layers[dot == std::string::npos ? std::string() : c.name.substr(0, dot)];
        const int at = static_cast<int>(i);
        if (base == "r") s.r = at;
        else if (base == "g") s.g = at;
        else if (base == "b") s.b = at;
        else if (base == "a") s.a = at;
        else if (base == "y") s.y = at;
    }
    for (auto& [name, s] : layers) {
        s.layer = name;
        if (s.r >= 0 && s.g >= 0 && s.b >= 0) {
            s.y = -1;
            return s;
        }
        if (s.y >= 0) {
            s.r = s.g = s.b = -1;
            return s;
        }
        if (const int single = s.r >= 0 ? s.r : s.g >= 0 ? s.g : s.b; single >= 0) {
            s.y = single;
            s.r = s.g = s.b = -1;
            return s;
        }
    }
    // No colour channel at all (depth, ids...): show the first plain channel as gray.
    Selection any;
    for (size_t i = 0; i < p.channels.size(); ++i) {
        if (p.channels[i].xs != 1 || p.channels[i].ys != 1) continue;
        any.y = static_cast<int>(i);
        if (p.channels[i].name != "A" && p.channels[i].name != "a") break;
    }
    return any;
}

// ---- Raw chunk layout: for each line, for each channel (in file order), its samples ----------------------------
struct Geometry {
    int64_t x0, y0, w, h;       // pixel rectangle of a chunk
};

size_t rawSize(const std::vector<Channel>& channels, const Geometry& g) {
    size_t total = 0;
    for (int64_t y = g.y0; y < g.y0 + g.h; ++y)
        for (const Channel& c : channels)
            if (sampledLine(y, c.ys)) total += static_cast<size_t>(sampleCount(g.x0, g.w, c.xs)) * typeSize(c.type);
    return total;
}

// Channel planes of the wavelet and B44 compressors: every channel's rows follow each other.
struct Plane {
    size_t nx, ny, words, start;     // columns, rows, 16-bit words per sample, offset in 16-bit words
};
std::vector<Plane> planesOf(const std::vector<Channel>& channels, const Geometry& g) {
    std::vector<Plane> planes;
    size_t start = 0;
    for (const Channel& c : channels) {
        Plane p{static_cast<size_t>(sampleCount(g.x0, g.w, c.xs)), static_cast<size_t>(sampleCount(g.y0, g.h, c.ys)),
                typeSize(c.type) / 2, start};
        start += p.nx * p.ny * p.words;
        planes.push_back(p);
    }
    return planes;
}

void planesToLines(const std::vector<uint16_t>& tmp, const std::vector<Plane>& planes, const std::vector<Channel>& channels,
                   const Geometry& g, std::vector<uint8_t>& out) {
    std::vector<size_t> cursor(planes.size());
    for (size_t i = 0; i < planes.size(); ++i) cursor[i] = planes[i].start;
    size_t at = 0;
    for (int64_t y = g.y0; y < g.y0 + g.h; ++y)
        for (size_t i = 0; i < planes.size(); ++i) {
            if (!sampledLine(y, channels[i].ys)) continue;
            const size_t n = planes[i].nx * planes[i].words;
            if (at + n * 2 > out.size() || cursor[i] + n > tmp.size()) reject("Invalid image data");
            std::memcpy(out.data() + at, tmp.data() + cursor[i], n * 2);
            at += n * 2;
            cursor[i] += n;
        }
}

// ---- ZIP, ZIPS, RLE ---------------------------------------------------------------------------------------------
// Undo the byte predictor and the byte interleaving shared by the ZIP and RLE compressors.
void reconstruct(uint8_t* t, size_t n, std::vector<uint8_t>& out) {
    for (size_t i = 1; i < n; ++i) t[i] = static_cast<uint8_t>(t[i - 1] + t[i] - 128);
    const uint8_t* a = t;
    const uint8_t* b = t + (n + 1) / 2;
    for (size_t i = 0; i < n;) {
        out[i++] = *a++;
        if (i < n) out[i++] = *b++;
    }
}

void unpackZip(Bytes data, size_t expected, std::vector<uint8_t>& out) {
    auto inflated = inflateZlib(data, expected);
    if (!inflated || inflated->size() != expected) reject("Invalid image data");
    reconstruct(reinterpret_cast<uint8_t*>(inflated->data()), expected, out);
}

void unpackRle(Bytes data, size_t expected, std::vector<uint8_t>& out) {
    std::vector<uint8_t> tmp(expected);
    const uint8_t* in = bytesOf(data);
    size_t i = 0, o = 0;
    while (i < data.size() && o < expected) {
        const int n = static_cast<int8_t>(in[i++]);
        if (n < 0) {
            const size_t run = static_cast<size_t>(-n);
            if (run > data.size() - i || run > expected - o) reject("Invalid image data");
            std::memcpy(tmp.data() + o, in + i, run);
            i += run;
            o += run;
        } else {
            const size_t run = static_cast<size_t>(n) + 1;
            if (i >= data.size() || run > expected - o) reject("Invalid image data");
            std::memset(tmp.data() + o, in[i++], run);
            o += run;
        }
    }
    if (o != expected) reject("Invalid image data");
    reconstruct(tmp.data(), expected, out);
}

// ---- PXR24 ------------------------------------------------------------------------------------------------------
void unpackPxr24(Bytes data, const std::vector<Channel>& channels, const Geometry& g, size_t expected,
                 std::vector<uint8_t>& out) {
    size_t packed = 0;
    for (int64_t y = g.y0; y < g.y0 + g.h; ++y)
        for (const Channel& c : channels)
            if (sampledLine(y, c.ys))
                packed += static_cast<size_t>(sampleCount(g.x0, g.w, c.xs)) * (c.type == kHalf ? 2 : c.type == kFloat ? 3 : 4);
    auto inflated = inflateZlib(data, packed);
    if (!inflated || inflated->size() != packed) reject("Invalid image data");
    const uint8_t* in = bytesOf(*inflated);
    uint8_t* o = out.data();
    size_t total = 0;
    for (int64_t y = g.y0; y < g.y0 + g.h; ++y)
        for (const Channel& c : channels) {
            if (!sampledLine(y, c.ys)) continue;
            const auto n = static_cast<size_t>(sampleCount(g.x0, g.w, c.xs));
            uint32_t pixel = 0;
            if (total + n * typeSize(c.type) > expected) reject("Invalid image data");
            for (size_t j = 0; j < n; ++j) {
                if (c.type == kHalf) {
                    pixel += static_cast<uint32_t>(in[j] << 8 | in[n + j]);
                    const uint16_t v = static_cast<uint16_t>(pixel);
                    std::memcpy(o, &v, 2);
                    o += 2;
                } else if (c.type == kFloat) {
                    pixel += static_cast<uint32_t>(in[j]) << 24 | static_cast<uint32_t>(in[n + j]) << 16 |
                             static_cast<uint32_t>(in[2 * n + j]) << 8;
                    std::memcpy(o, &pixel, 4);
                    o += 4;
                } else {
                    pixel += static_cast<uint32_t>(in[j]) << 24 | static_cast<uint32_t>(in[n + j]) << 16 |
                             static_cast<uint32_t>(in[2 * n + j]) << 8 | in[3 * n + j];
                    std::memcpy(o, &pixel, 4);
                    o += 4;
                }
            }
            in += n * (c.type == kHalf ? 2 : c.type == kFloat ? 3 : 4);
            total += n * typeSize(c.type);
        }
}

// ---- PIZ: Huffman, wavelet and a sparse-value lookup table ------------------------------------------------------
// Bits are read most significant first.
class BitsMsb {
public:
    BitsMsb(const uint8_t* p, size_t bytes) : p_(p), bytes_(bytes) {}
    // At least 57 bits starting at `bit`, left aligned.
    [[nodiscard]] uint64_t peek(size_t bit) const noexcept {
        const size_t i = bit >> 3;
        uint64_t v = 0;
        if (i + 8 <= bytes_) {
            std::memcpy(&v, p_ + i, 8);
            v = std::byteswap(v);
        } else {
            for (size_t k = 0; k < 8; ++k) v = (v << 8) | (i + k < bytes_ ? p_[i + k] : 0u);
        }
        return v << (bit & 7);
    }

private:
    const uint8_t* p_;
    size_t bytes_;
};

// OpenEXR's canonical Huffman code over 16-bit symbols: a table of 6-bit code lengths (with zero runs) followed by
// the bit stream. The largest symbol is the run-length symbol: the next 8 bits repeat the previous value.
void hufDecode(const uint8_t* in, size_t size, uint16_t* out, size_t count) {
    if (size < 20) reject("Invalid image data");
    const uint32_t im = le32(in), iM = le32(in + 4), nBits = le32(in + 12);
    if (im >= 65537u || iM >= 65537u || im > iM) reject("Invalid image data");
    std::vector<uint8_t> length(65538);
    const BitsMsb table(in + 20, size - 20);
    const size_t tableBits = (size - 20) * 8;
    size_t pos = 0;
    const auto take = [&](unsigned n) {
        if (pos + n > tableBits) reject("Invalid image data");
        const auto v = static_cast<uint32_t>(table.peek(pos) >> (64 - n));
        pos += n;
        return v;
    };
    for (uint32_t s = im; s <= iM; ++s) {
        const uint32_t l = take(6);
        if (l >= 59) {
            const uint32_t run = l == 63 ? take(8) + 6 : l - 59 + 2;
            if (s + run > iM + 1) reject("Invalid image data");
            s += run - 1;
        } else {
            length[s] = static_cast<uint8_t>(l);
        }
    }
    const size_t dataAt = 20 + (pos + 7) / 8;
    if (dataAt > size || nBits > (size - dataAt) * 8) reject("Invalid image data");

    std::array<uint64_t, 59> n{}, first{};
    std::array<uint32_t, 59> start{};
    for (uint32_t s = im; s <= iM; ++s) ++n[length[s]];
    uint64_t c = 0;
    for (int l = 58; l > 0; --l) {
        const uint64_t next = (c + n[l]) >> 1;
        first[l] = c;
        c = next;
    }
    uint32_t total = 0;
    for (int l = 1; l <= 58; ++l) {
        start[l] = total;
        total += static_cast<uint32_t>(n[l]);
        if (n[l] && (l > 57 || first[l] + n[l] > (uint64_t(1) << l))) reject("Invalid image data");
    }
    std::vector<uint32_t> sorted(total);
    {
        auto next = start;
        for (uint32_t s = im; s <= iM; ++s)
            if (length[s]) sorted[next[length[s]]++] = s;
    }
    std::vector<uint32_t> lut(1u << 14, 0);
    for (unsigned l = 1; l <= 14; ++l)
        for (uint64_t k = 0; k < n[l]; ++k) {
            const uint64_t code = first[l] + k;
            const uint32_t entry = (l << 17) | sorted[start[l] + k];
            for (uint64_t j = code << (14 - l); j < (code + 1) << (14 - l); ++j) lut[j] = entry;
        }

    const BitsMsb bits(in + dataAt, size - dataAt);
    size_t bit = 0, produced = 0;
    while (produced < count) {
        if (bit >= nBits) reject("Invalid image data");
        const uint64_t w = bits.peek(bit);
        unsigned l = 0;
        uint32_t symbol = 0;
        if (const uint32_t e = lut[w >> 50]) {
            l = e >> 17;
            symbol = e & 0x1ffff;
        } else {
            for (unsigned k = 15; k <= 57 && !l; ++k) {
                if (!n[k]) continue;
                const uint64_t code = w >> (64 - k);
                if (code >= first[k] && code - first[k] < n[k]) {
                    l = k;
                    symbol = sorted[start[k] + (code - first[k])];
                }
            }
            if (!l) reject("Invalid image data");
        }
        bit += l;
        if (bit > nBits) reject("Invalid image data");
        if (symbol == iM) {
            if (bit + 8 > nBits || !produced) reject("Invalid image data");
            const auto run = static_cast<size_t>(bits.peek(bit) >> 56);
            bit += 8;
            if (produced + run > count) reject("Invalid image data");
            std::fill_n(out + produced, run, out[produced - 1]);
            produced += run;
        } else {
            out[produced++] = static_cast<uint16_t>(symbol);
        }
    }
}

void wdec14(uint16_t l, uint16_t h, uint16_t& a, uint16_t& b) noexcept {
    const int ls = static_cast<int16_t>(l), hi = static_cast<int16_t>(h);
    const int ai = ls + (hi & 1) + (hi >> 1);
    a = static_cast<uint16_t>(ai);
    b = static_cast<uint16_t>(ai - hi);
}
void wdec16(uint16_t l, uint16_t h, uint16_t& a, uint16_t& b) noexcept {
    const int m = l, d = h;
    const int bb = (m - (d >> 1)) & 0xffff;
    const int aa = (d + bb - 32768) & 0xffff;
    b = static_cast<uint16_t>(bb);
    a = static_cast<uint16_t>(aa);
}

// Inverse 2D Haar-like wavelet of the PIZ compressor over an nx x ny plane (x stride ox, y stride oy).
void wavDecode(uint16_t* in, size_t nx, size_t ox, size_t ny, size_t oy, uint16_t maxValue) noexcept {
    const auto dec = maxValue < (1u << 14) ? wdec14 : wdec16;
    const size_t n = std::min(nx, ny);
    size_t p = 1;
    while (p <= n) p <<= 1;
    p >>= 1;
    size_t p2 = p;
    p >>= 1;
    while (p >= 1) {
        const size_t oy1 = oy * p, oy2 = oy * p2, ox1 = ox * p, ox2 = ox * p2;
        const size_t ey = oy * (ny - p2);
        size_t py = 0;
        for (; py <= ey; py += oy2) {
            size_t px = py;
            const size_t ex = py + ox * (nx - p2);
            for (; px <= ex; px += ox2) {
                const size_t p01 = px + ox1, p10 = px + oy1, p11 = p10 + ox1;
                uint16_t i00, i01, i10, i11;
                dec(in[px], in[p10], i00, i10);
                dec(in[p01], in[p11], i01, i11);
                dec(i00, i01, in[px], in[p01]);
                dec(i10, i11, in[p10], in[p11]);
            }
            if (nx & p) {
                const size_t p10 = px + oy1;
                uint16_t i00;
                dec(in[px], in[p10], i00, in[p10]);
                in[px] = i00;
            }
        }
        if (ny & p) {
            size_t px = py;
            const size_t ex = py + ox * (nx - p2);
            for (; px <= ex; px += ox2) {
                const size_t p01 = px + ox1;
                uint16_t i00;
                dec(in[px], in[p01], i00, in[p01]);
                in[px] = i00;
            }
        }
        p2 = p;
        p >>= 1;
    }
}

void unpackPiz(Bytes data, const std::vector<Channel>& channels, const Geometry& g, size_t expected,
               std::vector<uint8_t>& out) {
    const uint8_t* in = bytesOf(data);
    size_t at = 0;
    const auto need = [&](size_t n) {
        if (n > data.size() - at) reject("Invalid image data");
    };
    if (expected % 2) reject("Invalid image data");
    need(4);
    const unsigned lo = le16(in), hi = le16(in + 2);
    at = 4;
    if (hi >= 8192) reject("Invalid image data");
    std::array<uint8_t, 8192> bitmap{};
    if (lo <= hi) {
        const size_t n = hi - lo + 1;
        need(n);
        std::memcpy(bitmap.data() + lo, in + at, n);
        at += n;
    }
    std::vector<uint16_t> lut(65536, 0);
    size_t k = 0;
    for (unsigned i = 0; i < 65536; ++i)
        if (i == 0 || (bitmap[i >> 3] & (1u << (i & 7)))) lut[k++] = static_cast<uint16_t>(i);
    const auto maxValue = static_cast<uint16_t>(k - 1);
    need(4);
    const uint32_t hufLength = le32(in + at);
    at += 4;
    need(hufLength);
    std::vector<uint16_t> tmp(expected / 2);
    const auto planes = planesOf(channels, g);
    size_t words = 0;
    for (const Plane& p : planes) words += p.nx * p.ny * p.words;
    if (words != tmp.size()) reject("Invalid image data");
    hufDecode(in + at, hufLength, tmp.data(), tmp.size());
    for (const Plane& p : planes)
        for (size_t j = 0; j < p.words; ++j)
            if (p.nx && p.ny) wavDecode(tmp.data() + p.start + j, p.nx, p.words, p.ny, p.nx * p.words, maxValue);
    for (uint16_t& v : tmp) v = lut[v];
    planesToLines(tmp, planes, channels, g, out);
}

// ---- B44 / B44A -------------------------------------------------------------------------------------------------
uint16_t floatToHalf(float f) noexcept {
    if (!(f > 0.f)) return 0;
    if (f >= 65504.f) return 0x7bff;
    const uint32_t bits = std::bit_cast<uint32_t>(f);
    const int exponent = static_cast<int>((bits >> 23) & 0xff) - 127;
    if (exponent < -24) return 0;
    if (exponent < -14) return static_cast<uint16_t>(std::lround(std::ldexp(f, 24)));
    const uint32_t mantissa = (bits & 0x7fffffu) + 0x1000u;    // round to nearest
    return static_cast<uint16_t>(((exponent + 15) << 10) + (mantissa >> 13));
}
// Channels flagged "linear" are stored as 8 * ln(x) so that the quantisation error stays perceptually even.
uint16_t fromLog(uint16_t h) noexcept {
    const float v = halfToFloat(h);
    return std::isfinite(v) ? floatToHalf(std::exp(v / 8.f)) : uint16_t{0};
}
uint16_t signMap(uint16_t s) noexcept { return (s & 0x8000) ? static_cast<uint16_t>(s & 0x7fff) : static_cast<uint16_t>(~s); }

void unpackFlat(const uint8_t* b, uint16_t (&s)[16]) noexcept {
    const uint16_t v = signMap(static_cast<uint16_t>(b[0] << 8 | b[1]));
    std::fill(std::begin(s), std::end(s), v);
}
void unpackBlock14(const uint8_t* b, uint16_t (&s)[16]) noexcept {
    const auto sh = static_cast<unsigned>(b[2] >> 2);
    const int bias = 0x20 << sh;
    const auto add = [&](uint16_t base, unsigned delta) { return static_cast<uint16_t>(base + (delta << sh) - bias); };
    s[0] = static_cast<uint16_t>(b[0] << 8 | b[1]);
    s[4] = add(s[0], ((b[2] << 4) | (b[3] >> 4)) & 0x3f);
    s[8] = add(s[4], ((b[3] << 2) | (b[4] >> 6)) & 0x3f);
    s[12] = add(s[8], b[4] & 0x3f);
    s[1] = add(s[0], b[5] >> 2);
    s[5] = add(s[4], ((b[5] << 4) | (b[6] >> 4)) & 0x3f);
    s[9] = add(s[8], ((b[6] << 2) | (b[7] >> 6)) & 0x3f);
    s[13] = add(s[12], b[7] & 0x3f);
    s[2] = add(s[1], b[8] >> 2);
    s[6] = add(s[5], ((b[8] << 4) | (b[9] >> 4)) & 0x3f);
    s[10] = add(s[9], ((b[9] << 2) | (b[10] >> 6)) & 0x3f);
    s[14] = add(s[13], b[10] & 0x3f);
    s[3] = add(s[2], b[11] >> 2);
    s[7] = add(s[6], ((b[11] << 4) | (b[12] >> 4)) & 0x3f);
    s[11] = add(s[10], ((b[12] << 2) | (b[13] >> 6)) & 0x3f);
    s[15] = add(s[14], b[13] & 0x3f);
    for (uint16_t& v : s) v = signMap(v);
}

void unpackB44(Bytes data, const std::vector<Channel>& channels, const Geometry& g, size_t expected,
               std::vector<uint8_t>& out) {
    if (expected % 2) reject("Invalid image data");
    const auto planes = planesOf(channels, g);
    std::vector<uint16_t> tmp(expected / 2);
    const uint8_t* in = bytesOf(data);
    size_t at = 0;
    for (size_t i = 0; i < planes.size(); ++i) {
        const Plane& pl = planes[i];
        uint16_t* dst = tmp.data() + pl.start;
        if (pl.start + pl.nx * pl.ny * pl.words > tmp.size()) reject("Invalid image data");
        if (channels[i].type != kHalf) {
            const size_t bytes = pl.nx * pl.ny * pl.words * 2;
            if (bytes > data.size() - at) reject("Invalid image data");
            std::memcpy(dst, in + at, bytes);
            at += bytes;
            continue;
        }
        for (size_t y = 0; y < pl.ny; y += 4)
            for (size_t x = 0; x < pl.nx; x += 4) {
                uint16_t s[16];
                if (data.size() - at < 3) reject("Invalid image data");
                if (in[at + 2] >= (13 << 2)) {
                    unpackFlat(in + at, s);
                    at += 3;
                } else {
                    if (data.size() - at < 14) reject("Invalid image data");
                    unpackBlock14(in + at, s);
                    at += 14;
                }
                if (channels[i].linear)
                    for (uint16_t& v : s) v = fromLog(v);
                const size_t w = std::min<size_t>(4, pl.nx - x), h = std::min<size_t>(4, pl.ny - y);
                for (size_t r = 0; r < h; ++r)
                    for (size_t cidx = 0; cidx < w; ++cidx) dst[(y + r) * pl.nx + x + cidx] = s[r * 4 + cidx];
            }
    }
    planesToLines(tmp, planes, channels, g, out);
}

// Decompresses one chunk into the raw layout. A chunk that is as large as its raw size is stored as is.
void unpack(const Part& part, const Geometry& g, Bytes data, std::vector<uint8_t>& out) {
    const size_t expected = rawSize(part.channels, g);
    if (!expected || expected > kBlockLimit) reject("Image dimensions are out of range");
    out.resize(expected);
    if (data.size() == expected) {
        std::memcpy(out.data(), data.data(), expected);
        return;
    }
    switch (part.compression) {
        case 1: return unpackRle(data, expected, out);
        case 2: case 3: return unpackZip(data, expected, out);
        case 4: return unpackPiz(data, part.channels, g, expected, out);
        case 5: return unpackPxr24(data, part.channels, g, expected, out);
        case 6: case 7: return unpackB44(data, part.channels, g, expected, out);
        default: reject("Invalid image data");
    }
}

// ---- Reduced decoding ---------------------------------------------------------------------------------------------
// The picture is a grid of cells of `step` x `step` pixels; every cell averages the lattice points (one every `stride`
// pixels) that fall inside it. The colours are premultiplied, as in the file, so that averaging is exact.
struct Canvas {
    int64_t width, height;          // size of the image level being sampled
    int64_t step, stride;           // powers of two
    int shift;                      // log2(step)
    size_t cw, ch;
    std::vector<float> sum;         // premultiplied RGBA per cell

    Canvas(int64_t w, int64_t h, int64_t s, int64_t st)
        : width(w), height(h), step(s), stride(st), shift(std::countr_zero(static_cast<uint64_t>(s))),
          cw(static_cast<size_t>(ceilDiv(w, s))), ch(static_cast<size_t>(ceilDiv(h, s))), sum(cw * ch * 4) {}
    // Lattice points inside cell `index` along an axis of `length` pixels.
    [[nodiscard]] int64_t points(size_t index, int64_t length) const noexcept {
        return ceilDiv(std::min(step, length - static_cast<int64_t>(index) * step), stride);
    }
};

float sample(const uint8_t* p, uint32_t type, const float* half) noexcept {
    if (type == kHalf) {
        uint16_t h;
        std::memcpy(&h, p, 2);
        return half[h];
    }
    uint32_t v;
    std::memcpy(&v, p, 4);
    return type == kFloat ? std::bit_cast<float>(v) : static_cast<float>(v);
}
float sane(float v) noexcept { return std::isnan(v) ? 0.f : std::clamp(v, -1e20f, 1e20f); }

struct Level {
    int64_t w, h;
    int64_t tilesX, tilesY;
    uint64_t firstEntry;            // index of the level's first tile in the offset table
};

int64_t log2Of(int64_t n, uint32_t rounding) noexcept {
    int64_t l = 0;
    while ((int64_t(1) << (l + 1)) <= n) ++l;
    return (rounding == 1 && (int64_t(1) << l) < n) ? l + 1 : l;
}
int64_t levelSize(int64_t full, int64_t level, uint32_t rounding) noexcept {
    const int64_t unit = int64_t(1) << level;
    return std::max<int64_t>(1, rounding == 1 ? (full + unit - 1) / unit : full / unit);
}

// Levels (l, l) of a tiled image in table order, plus the total number of tiles of the file.
struct Pyramid {
    std::vector<Level> levels;      // the diagonal levels, finest first
    int64_t total{};
};
Pyramid pyramidOf(const Part& p) {
    Pyramid out;
    const int64_t W = p.width(), H = p.height();
    const int64_t nx = p.levelMode == 0 ? 1 : log2Of(W, p.rounding) + 1, ny = p.levelMode == 0 ? 1 : log2Of(H, p.rounding) + 1;
    const int64_t diagonal = p.levelMode == 1 ? std::max(nx, ny) : std::min(nx, ny);
    const auto tiles = [&](int64_t lx, int64_t ly) {
        return ceilDiv(levelSize(W, lx, p.rounding), p.tileW) * ceilDiv(levelSize(H, ly, p.rounding), p.tileH);
    };
    int64_t entry = 0;
    if (p.levelMode == 2) {
        // Rip maps: rows of levels, x fastest.
        for (int64_t ly = 0; ly < ny; ++ly)
            for (int64_t lx = 0; lx < nx; ++lx) {
                if (lx == ly && lx < diagonal)
                    out.levels.push_back({levelSize(W, lx, p.rounding), levelSize(H, ly, p.rounding),
                                          ceilDiv(levelSize(W, lx, p.rounding), p.tileW),
                                          ceilDiv(levelSize(H, ly, p.rounding), p.tileH), static_cast<uint64_t>(entry)});
                entry += tiles(lx, ly);
            }
    } else {
        for (int64_t l = 0; l < diagonal; ++l) {
            out.levels.push_back({levelSize(W, l, p.rounding), levelSize(H, l, p.rounding),
                                  ceilDiv(levelSize(W, l, p.rounding), p.tileW), ceilDiv(levelSize(H, l, p.rounding), p.tileH),
                                  static_cast<uint64_t>(entry)});
            entry += tiles(l, l);
        }
    }
    out.total = entry;
    return out;
}

size_t bytesPerPixel(const Part& p) {
    size_t n = 0;
    for (const Channel& c : p.channels)
        n += std::max<size_t>(1, typeSize(c.type) / (static_cast<size_t>(c.xs) * static_cast<size_t>(c.ys)));
    return n;
}

struct Plan {
    size_t level{};                 // index in Pyramid::levels (0 for scanline images)
    int64_t step{1}, stride{1};
    uint64_t bytes{};
};

int64_t startStep(int64_t w, int64_t h, UINT side) noexcept {
    int64_t s = 1;
    while (std::max(w, h) / (s * 2) >= static_cast<int64_t>(side)) s *= 2;
    return s;
}

class Decoder {
public:
    Decoder(Reader& reader, const File& file, size_t index, const Selection& sel)
        : rd_(reader), file_(file), index_(index), part_(file.parts[index]), sel_(sel),
          deadline_(Clock::now() + kDeadline) {}

    // Fills `p` with the reduced picture.
    void run(Picture& p, UINT side) {
        const Plan plan = part_.tiled ? planTiles(side) : planScanlines(side);
        const Level level = part_.tiled ? pyramid_.levels[plan.level] : Level{part_.width(), part_.height(), 0, 0, 0};
        Canvas canvas(level.w, level.h, plan.step, plan.stride);
        if (part_.tiled) readTiles(canvas, level, plan.level); else readScanlines(canvas);
        finish(canvas, p);
        p.sourceW = static_cast<UINT>(part_.width());
        p.sourceH = static_cast<UINT>(part_.height());
    }

private:
    Reader& rd_;
    const File& file_;
    size_t index_;
    const Part& part_;
    Selection sel_;
    Clock::time_point deadline_;
    Pyramid pyramid_;
    std::vector<uint8_t> raw_;
    bool mirrored_{};

    void tick() const {
        if (Clock::now() > deadline_) throw TooLarge{};
    }

    // Candidate (cell size, lattice distance) pairs from fine to coarse: the first one whose chunks fit the budget wins,
    // so the picture keeps its resolution as long as possible and gets sparser sampling only when it must.
    template<class Cost> bool choose(int64_t w, int64_t h, UINT side, Plan& plan, Cost&& cost) const {
        const size_t budget = part_.compression == 4 ? kPizBudget : kBudget;
        const int64_t top = std::max(w, h);
        for (int64_t step = startStep(w, h, side);; step *= 2) {
            if (static_cast<size_t>(ceilDiv(w, step)) * static_cast<size_t>(ceilDiv(h, step)) <= kMaxCells) {
                for (int64_t stride = std::max<int64_t>(1, step / 4); stride <= step; stride *= 2) {
                    Plan candidate = plan;
                    candidate.step = step;
                    candidate.stride = stride;
                    candidate.bytes = cost(step, stride);
                    if (candidate.bytes <= budget) {
                        plan = candidate;
                        return true;
                    }
                }
            }
            if (step >= top) break;
        }
        return false;
    }

    [[nodiscard]] Plan planScanlines(UINT side) const {
        const int64_t W = part_.width(), H = part_.height(), lpc = linesPerBlock(part_.compression);
        const uint64_t bpp = bytesPerPixel(part_);
        Plan plan;
        const bool ok = choose(W, H, side, plan, [&](int64_t, int64_t stride) {
            const int64_t blocks = stride >= lpc ? ceilDiv(H, stride) : ceilDiv(H, lpc);
            return static_cast<uint64_t>(blocks) * static_cast<uint64_t>(lpc) * static_cast<uint64_t>(W) * bpp;
        });
        if (!ok) throw TooLarge{};
        return plan;
    }

    [[nodiscard]] Plan planTiles(UINT side) {
        pyramid_ = pyramidOf(part_);
        if (pyramid_.levels.empty()) reject("Invalid image header");
        // The smallest level that is still at least `side` pixels wide or high; coarser levels only when the budget asks.
        size_t first = 0;
        for (size_t i = 0; i < pyramid_.levels.size(); ++i)
            if (std::max(pyramid_.levels[i].w, pyramid_.levels[i].h) >= static_cast<int64_t>(side)) first = i;
        const uint64_t bpp = bytesPerPixel(part_);
        for (size_t i = first; i < pyramid_.levels.size(); ++i) {
            const Level& lv = pyramid_.levels[i];
            Plan plan;
            plan.level = i;
            const bool ok = choose(lv.w, lv.h, side, plan, [&](int64_t, int64_t stride) {
                const int64_t tx = stride >= part_.tileW ? std::min(lv.tilesX, ceilDiv(lv.w, stride)) : lv.tilesX;
                const int64_t ty = stride >= part_.tileH ? std::min(lv.tilesY, ceilDiv(lv.h, stride)) : lv.tilesY;
                return static_cast<uint64_t>(tx) * static_cast<uint64_t>(ty) * part_.tileW * part_.tileH * bpp;
            });
            if (ok) return plan;
        }
        throw TooLarge{};
    }

    [[nodiscard]] uint64_t tableStart() const {
        uint64_t at = file_.tablesAt;
        for (size_t i = 0; i < index_; ++i) at += 8 * static_cast<uint64_t>(file_.parts[i].chunkCount);
        return at;
    }

    // Offsets of the table entries [first, first + count).
    [[nodiscard]] std::vector<uint64_t> table(uint64_t first, uint64_t count) {
        if (!count || count > kMaxTableEntries) throw TooLarge{};
        if (file_.multipart && first + count > static_cast<uint64_t>(part_.chunkCount)) reject("Invalid image data");
        const Bytes b = rd_.at(tableStart() + 8 * first, static_cast<size_t>(count) * 8);
        std::vector<uint64_t> offsets(static_cast<size_t>(count));
        std::memcpy(offsets.data(), b.data(), b.size());
        return offsets;
    }

    // Reads the chunk at `offset`: the integers of its header go to `fields`, the payload is returned.
    Bytes chunk(uint64_t offset, size_t ints, int32_t* fields) {
        if (!offset) truncated();
        const size_t head = (file_.multipart ? 4 : 0) + ints * 4 + 4;
        const Bytes b = rd_.at(offset, head);
        size_t at = 0;
        if (file_.multipart) {
            if (le32(bytesOf(b)) != index_) reject("Invalid image data");
            at = 4;
        }
        for (size_t i = 0; i < ints; ++i) fields[i] = static_cast<int32_t>(le32(bytesOf(b) + at + 4 * i));
        const uint32_t size = le32(bytesOf(b) + at + 4 * ints);
        if (size > kBlockLimit) reject("Image dimensions are out of range");
        return rd_.at(offset + head, size);
    }

    void readScanlines(Canvas& cv) {
        const int64_t W = part_.width(), H = part_.height(), lpc = linesPerBlock(part_.compression);
        const int64_t blocks = ceilDiv(H, lpc);
        const auto offsets = table(0, static_cast<uint64_t>(blocks));
        for (int64_t blk = 0; blk < blocks; ++blk) {
            const int64_t top = blk * lpc, lines = std::min(lpc, H - top);
            if (ceilDiv(top, cv.stride) * cv.stride >= top + lines) continue;
            tick();
            // The table is indexed by block from the top of the image; the first block of the file is the bottom one
            // when the lines are stored in decreasing order. Every chunk names its own first line, which settles it.
            const auto entry = [&](bool mirror) { return offsets[static_cast<size_t>(mirror ? blocks - 1 - blk : blk)]; };
            int32_t y = 0;
            Bytes payload = chunk(entry(mirrored_), 1, &y);
            if (y != part_.data[1] + top && part_.lineOrder == 1) {
                mirrored_ = !mirrored_;
                payload = chunk(entry(mirrored_), 1, &y);
            }
            if (y != part_.data[1] + top) reject("Invalid image data");
            const Geometry g{part_.data[0], part_.data[1] + top, W, lines};
            unpack(part_, g, payload, raw_);
            accumulate(cv, g, 0, top);
        }
    }

    void readTiles(Canvas& cv, const Level& lv, size_t levelIndex) {
        const int64_t tw = part_.tileW, th = part_.tileH;
        const auto offsets = table(lv.firstEntry, static_cast<uint64_t>(lv.tilesX * lv.tilesY));
        for (int64_t ty = 0; ty < lv.tilesY; ++ty) {
            if (ceilDiv(ty * th, cv.stride) * cv.stride >= std::min(lv.h, (ty + 1) * th)) continue;
            for (int64_t tx = 0; tx < lv.tilesX; ++tx) {
                if (ceilDiv(tx * tw, cv.stride) * cv.stride >= std::min(lv.w, (tx + 1) * tw)) continue;
                tick();
                int32_t f[4]{};
                const Bytes payload = chunk(offsets[static_cast<size_t>(ty * lv.tilesX + tx)], 4, f);
                const auto l = static_cast<int32_t>(levelIndex);
                if (f[0] != tx || f[1] != ty || f[2] != (part_.levelMode == 0 ? 0 : l) || f[3] != (part_.levelMode == 0 ? 0 : l))
                    reject("Invalid image data");
                const Geometry g{part_.data[0] + tx * tw, part_.data[1] + ty * th, std::min(tw, lv.w - tx * tw),
                                 std::min(th, lv.h - ty * th)};
                unpack(part_, g, payload, raw_);
                accumulate(cv, g, tx * tw, ty * th);
            }
        }
    }

    // Adds the lattice points of one decompressed chunk to the canvas. (left, top) is the chunk's position in the
    // level; the lines of a chunk are always stored from the top down.
    void accumulate(Canvas& cv, const Geometry& g, int64_t left, int64_t top) {
        const auto& channels = part_.channels;
        std::vector<size_t> offset(channels.size());
        const int index[5]{sel_.r, sel_.g, sel_.b, sel_.a, sel_.y};
        const Channel* ch[5]{};
        size_t width[5]{};
        for (int k = 0; k < 5; ++k)
            if (index[k] >= 0) {
                ch[k] = &channels[static_cast<size_t>(index[k])];
                width[k] = typeSize(ch[k]->type);
            }
        const float* half = halfTable();
        const bool gray = sel_.gray();
        const int64_t column0 = ceilDiv(left, cv.stride) * cv.stride - left;
        size_t lineStart = 0;
        for (int64_t i = 0; i < g.h; ++i) {
            size_t line = 0;
            for (size_t c = 0; c < channels.size(); ++c) {
                offset[c] = line;
                if (sampledLine(g.y0 + i, channels[c].ys))
                    line += static_cast<size_t>(sampleCount(g.x0, g.w, channels[c].xs)) * typeSize(channels[c].type);
            }
            const uint8_t* row = raw_.data() + lineStart;
            lineStart += line;
            const int64_t y = top + i;
            if (y & (cv.stride - 1)) continue;
            const uint8_t* base[5]{};
            for (int k = 0; k < 5; ++k)
                if (ch[k]) base[k] = row + offset[static_cast<size_t>(index[k])];
            float* cells = &cv.sum[static_cast<size_t>(y >> cv.shift) * cv.cw * 4];
            for (int64_t x = column0; x < g.w; x += cv.stride) {
                float v[5]{0.f, 0.f, 0.f, 1.f, 0.f};
                for (int k = 0; k < 5; ++k)
                    if (ch[k]) v[k] = sane(sample(base[k] + static_cast<size_t>(x) * width[k], ch[k]->type, half));
                if (gray) v[0] = v[1] = v[2] = v[4];
                float* c = cells + static_cast<size_t>((left + x) >> cv.shift) * 4;
                c[0] += v[0];
                c[1] += v[1];
                c[2] += v[2];
                c[3] += std::clamp(v[3], 0.f, 1.f);
            }
        }
    }

    // Averages the cells, applies the display exposure and converts to straight RGBA8. An alpha channel that is 0
    // everywhere while the colours are not (renderers that declare A and never fill it) is ignored: the picture is
    // shown opaque instead of vanishing.
    void finish(const Canvas& cv, Picture& p) {
        const size_t cells = cv.cw * cv.ch;
        std::vector<float> avg(cells * 4);
        Exposure exposure;
        const size_t every = sampleStep(cells);
        bool visible = false, colored = false;
        for (size_t cy = 0; cy < cv.ch; ++cy) {
            const int64_t ny = cv.points(cy, cv.height);
            for (size_t cx = 0; cx < cv.cw; ++cx) {
                const size_t i = cy * cv.cw + cx;
                const float inv = 1.f / static_cast<float>(ny * cv.points(cx, cv.width));
                for (size_t k = 0; k < 4; ++k) avg[i * 4 + k] = cv.sum[i * 4 + k] * inv;
                visible = visible || avg[i * 4 + 3] > 0.f;
                colored = colored || avg[i * 4] != 0.f || avg[i * 4 + 1] != 0.f || avg[i * 4 + 2] != 0.f;
                if (i % every == 0) exposure.add(avg[i * 4], avg[i * 4 + 1], avg[i * 4 + 2]);
            }
        }
        const bool ignoreAlpha = !visible && colored;
        const float gain = exposure.gain(0.995);
        p.w = static_cast<UINT>(cv.cw);
        p.h = static_cast<UINT>(cv.ch);
        p.pixels.resize(cells * 4);
        for (size_t i = 0; i < cells; ++i) {
            const float a = ignoreAlpha ? 1.f : avg[i * 4 + 3];
            const float k = a > 1e-6f ? gain / a : 0.f;      // the colours of the file are premultiplied
            BYTE* d = &p.pixels[i * 4];
            d[0] = srgb8(avg[i * 4] * k);
            d[1] = srgb8(avg[i * 4 + 1] * k);
            d[2] = srgb8(avg[i * 4 + 2] * k);
            d[3] = static_cast<BYTE>(std::lround(a * 255.f));
        }
    }
};

// ---- Description ------------------------------------------------------------------------------------------------
std::wstring box(const int32_t (&b)[4]) { return std::format(L"{}, {} - {}, {}", b[0], b[1], b[2], b[3]); }

void describe(Picture& p, const File& f, const Part& part, const Selection& sel) {
    p.format = L"OpenEXR";
    p.note(L"Image compression", compressionName(part.compression));
    p.note(L"Data window", box(part.data));
    p.note(L"Display window", box(part.display));
    p.note(L"Line order", part.lineOrder == 0 ? L"Increasing Y" : part.lineOrder == 1 ? L"Decreasing Y" : L"Random Y");
    if (part.aspect != 1.f && std::isfinite(part.aspect)) p.note(L"Pixel aspect ratio", std::format(L"{:.4g}", part.aspect));
    std::wstring types;
    for (const uint32_t t : {kHalf, kFloat, kUint})
        if (std::ranges::any_of(part.channels, [&](const Channel& c) { return c.type == t; }))
            types += (types.empty() ? L"" : L", ") + std::wstring(t == kHalf ? L"HALF" : t == kFloat ? L"FLOAT" : L"UINT");
    p.note(L"Pixel types", types);
    std::wstring names;
    for (size_t i = 0; i < part.channels.size() && i < 16; ++i) names += (i ? L", " : L"") + widen(part.channels[i].name);
    if (part.channels.size() > 16) names += L", ...";
    p.note(L"Channel list", names);
    if (part.tiled) {
        p.note(L"Tile size", std::format(L"{} x {}", part.tileW, part.tileH));
        if (part.levelMode != 0) {
            const int64_t nx = log2Of(part.width(), part.rounding) + 1, ny = log2Of(part.height(), part.rounding) + 1;
            p.note(L"Mip levels", std::to_wstring(part.levelMode == 1 ? std::max(nx, ny) : nx * ny));
        }
    }
    if (f.parts.size() > 1) p.note(L"Image parts", std::to_wstring(f.parts.size()));
    if (!sel.layer.empty()) p.note(L"Displayed layer", widen(sel.layer));
    if (part.hasChroma)
        p.note(L"Chromaticities", std::format(L"R {:.4g}, {:.4g}; G {:.4g}, {:.4g}; B {:.4g}, {:.4g}; W {:.4g}, {:.4g}",
                                              part.chroma[0], part.chroma[1], part.chroma[2], part.chroma[3],
                                              part.chroma[4], part.chroma[5], part.chroma[6], part.chroma[7]));
    if (!part.comments.empty()) p.note(L"Image comments", widen(part.comments));
}
}

Result<Picture> decodeExr(const Document& doc, bool decode, UINT side) {
    return guarded([&]() -> Result<Picture> {
        Reader reader(doc);
        const File file = readHeaders(reader, doc);
        size_t index = 0;
        for (size_t i = 0; i < file.parts.size(); ++i)
            if (!file.parts[i].deep) {
                index = i;
                break;
            }
        const Part& part = file.parts[index];
        const Selection sel = pickChannels(part);
        Picture p;
        p.w = static_cast<UINT>(part.width());
        p.h = static_cast<UINT>(part.height());
        p.channels = sel.usable() ? sel.count() : static_cast<UINT>(part.channels.size());
        describe(p, file, part, sel);
        if (part.deep) {
            p.undecoded = L"Deep images are not supported";
        } else if (!decodable(part.compression)) {
            p.undecoded = L"Compression not supported here";
        } else if (!sel.usable()) {
            p.undecoded = L"No displayable channels";
        } else if (decode) {
            try {
                Decoder(reader, file, index, sel).run(p, std::max<UINT>(side, 16));
            } catch (const TooLarge&) {
                p.pixels.clear();
                p.undecoded = L"Too large to preview quickly";
            }
        }
        return p;
    });
}
}
#endif
