#include "raster_fixtures.h"
#include <chrono>
#include <functional>
#include <map>
#include <optional>

// Raster handler, part 5: KTX 1.1 and KTX 2.0 textures. Every sample is written in memory by the two small writers below
// (header, key/value data, level index, data format descriptor, supercompressed levels). The block formats use blocks
// whose decoded colours follow from the specification by hand; the zstd streams were made once with the reference
// compressor and are pasted as hex.
namespace {
using namespace eve;
using namespace tests;
using namespace tests::raster;

constexpr std::string_view kId1{"\xab" "KTX 11\xbb\r\n\x1a\n", 12};
constexpr std::string_view kId2{"\xab" "KTX 20\xbb\r\n\x1a\n", 12};

constexpr uint32_t glUByte = 0x1401, glUShort = 0x1403, glFloat = 0x1406, glHalf = 0x140B, glUShort565 = 0x8363,
                   glUShort4444 = 0x8033, glUShort5551 = 0x8034;
constexpr uint32_t glR = 0x1903, glRG = 0x8227, glRgb = 0x1907, glRgba = 0x1908, glBgr = 0x80E0, glBgra = 0x80E1,
                   glLuminance = 0x1909, glLuminanceAlpha = 0x190A, glAlpha = 0x1906;
constexpr uint32_t glBc1Rgb = 0x83F0, glBc1Rgba = 0x83F1, glBc2 = 0x83F2, glBc3 = 0x83F3, glBc1Srgb = 0x8C4C,
                   glBc4 = 0x8DBB, glBc4Signed = 0x8DBC, glBc5 = 0x8DBD, glBc5Signed = 0x8DBE;
constexpr unsigned kRamp8[8]{200, 100, 185, 171, 157, 142, 128, 114};      // alpha block 200 > 100: eight steps
constexpr unsigned kRamp6[8]{0, 255, 51, 102, 153, 204, 0, 255};          // alpha block 0 <= 255: six steps, 0 and 255

// The extra codecs are an option of the core library; without them there is nothing to test (the log says so once).
bool available() {
    static const bool present = [] {
        const bool found = HandlerRegistry{}.lookup(".ktx") != nullptr && HandlerRegistry{}.lookup(".ktx2") != nullptr;
        if (!found) std::cout << "    [raster] KTX is not built (ENABLE_EXTRA_CODECS is off): the KTX tests are skipped" << std::endl;
        return found;
    }();
    return present;
}

template<class F> void within(std::string_view what, F&& body) {
    try {
        body();
    } catch (const std::exception& e) {
        throw std::runtime_error(std::format("{}: {}", what, e.what()));
    }
}

std::wstring wtext(std::string_view s) { return std::wstring(s.begin(), s.end()); }

// ---- The writers ------------------------------------------------------------------------------------------------
using Levels = std::vector<Buffer>;
using Keys = std::vector<std::pair<std::string, std::string>>;

void word(Out& o, bool big, uint32_t v) {
    if (big) o.be(v, 4);
    else o.le(v, 4);
}
void padTo(Out& o, size_t multiple) {
    while (o.b.size() % multiple) o.u8(0);
}

// Key/value data: size, key, NUL, value, NUL, padding to four bytes.
Buffer keyValues(const Keys& keys, bool big) {
    Out o;
    for (const auto& [key, value] : keys) {
        word(o, big, static_cast<uint32_t>(key.size() + value.size() + 2));
        o.str(key).u8(0).str(value).u8(0);
        padTo(o, 4);
    }
    return o.done();
}

struct Ktx1 {
    uint32_t w = 2, h = 2, type = glUByte, format = glRgba, internal = 0x8058;
    Levels levels;                                  // one per mip level, largest first; a cube map holds its six faces
    Keys keys;
    uint32_t depth = 0, arrays = 0, faces = 1;
    bool big = false;
    std::optional<Buffer> keyData;                  // replaces `keys` with raw bytes
};

Buffer ktx1Of(const Ktx1& k) {
    Out o;
    o.str(kId1);
    word(o, k.big, 0x04030201u);
    const Buffer kv = k.keyData ? *k.keyData : keyValues(k.keys, k.big);
    const bool block = k.type == 0;
    const uint32_t typeSize = block || k.type == glUByte ? 1 : k.type == glFloat ? 4 : 2;
    const uint32_t fields[]{k.type, typeSize, block ? 0u : k.format, k.internal, block ? glRgba : k.format, k.w, k.h, k.depth, k.arrays,
                            k.faces, static_cast<uint32_t>(k.levels.size()), static_cast<uint32_t>(kv.size())};
    for (const uint32_t v : fields) word(o, k.big, v);
    o.raw(kv);
    const bool cube = k.faces == 6 && k.arrays == 0;     // imageSize is the size of one face
    for (const Buffer& level : k.levels) {
        word(o, k.big, static_cast<uint32_t>(cube ? level.size() / 6 : level.size()));
        o.raw(level);
        padTo(o, 4);
    }
    return o.done();
}

struct Ktx2 {
    uint32_t w = 2, h = 2, vk = 37, scheme = 0, depth = 0, layers = 0, faces = 1;
    Levels levels;                                  // the raw data of each level, largest first
    Keys keys;
    Buffer dfd;
    std::map<size_t, Buffer> stored;                // level -> what the file holds instead (supercompressed data)
    std::optional<uint32_t> levelCount;             // the declared count, when it differs from `levels`
};

// The level index lists the largest level first; the data itself is stored smallest first, each level aligned to 8.
Buffer ktx2Of(const Ktx2& k) {
    const size_t n = k.levels.size();
    std::vector<Buffer> data(n);
    for (size_t i = 0; i < n; ++i) {
        const auto found = k.stored.find(i);
        data[i] = found != k.stored.end() ? found->second : k.scheme == 3 ? zlib(k.levels[i]) : k.levels[i];
    }
    const Buffer kv = keyValues(k.keys, false);
    const auto up = [](size_t v, size_t multiple) { return (v + multiple - 1) / multiple * multiple; };
    size_t pos = 80 + 24 * n;
    const size_t dfdAt = pos;
    pos = up(pos + k.dfd.size(), 4);
    const size_t kvAt = pos;
    pos = up(pos + kv.size(), 8);
    std::vector<size_t> at(n);
    for (size_t i = n; i-- > 0;) {
        at[i] = pos;
        pos = up(pos + data[i].size(), 8);
    }
    Out o;
    o.str(kId2);
    const uint32_t fields[]{k.vk, 1u, k.w, k.h, k.depth, k.layers, k.faces, k.levelCount.value_or(static_cast<uint32_t>(n)), k.scheme,
                            k.dfd.empty() ? 0u : static_cast<uint32_t>(dfdAt), static_cast<uint32_t>(k.dfd.size()),
                            kv.empty() ? 0u : static_cast<uint32_t>(kvAt), static_cast<uint32_t>(kv.size())};
    for (const uint32_t v : fields) o.le(v, 4);
    o.le(0, 8).le(0, 8);                            // no supercompression global data
    for (size_t i = 0; i < n; ++i) o.le(at[i], 8).le(data[i].size(), 8).le(k.levels[i].size(), 8);
    o.raw(k.dfd);
    while (o.b.size() < kvAt) o.u8(0);
    o.raw(kv);
    for (size_t i = n; i-- > 0;) {
        while (o.b.size() < at[i]) o.u8(0);
        o.raw(data[i]);
    }
    return o.done();
}

// A data format descriptor block: the colour model and one sample per channel type (Basis Universal textures use it to
// tell RGB from RGBA).
Buffer dfdOf(unsigned model, std::initializer_list<unsigned> channelTypes) {
    Out o;
    const size_t samples = channelTypes.size();
    o.le(28 + 16 * samples, 4).le(0, 4).le((24 + 16 * samples) << 16 | 2, 4);
    o.u8(model).u8(1).u8(2).u8(0);                  // colour model, primaries, transfer function, flags
    o.u8(3).u8(3).u8(0).u8(0).zeros(8);             // 4 x 4 texel block, bytes per plane
    for (const unsigned type : channelTypes) o.le(0, 2).u8(127).u8(type).zeros(4).le(0, 4).le(0xFFFFFFFFu, 4);
    return o.done();
}

Ktx1 tex1(uint32_t w, uint32_t h, uint32_t type, uint32_t format, uint32_t internal, Levels levels) {
    Ktx1 k;
    k.w = w;
    k.h = h;
    k.type = type;
    k.format = format;
    k.internal = internal;
    k.levels = std::move(levels);
    return k;
}
Ktx1 rgba1(uint32_t w, uint32_t h, Levels levels) { return tex1(w, h, glUByte, glRgba, 0x8058, std::move(levels)); }
Ktx1 block1(uint32_t w, uint32_t h, uint32_t internal, Levels levels) { return tex1(w, h, 0, 0, internal, std::move(levels)); }
Ktx2 tex2(uint32_t w, uint32_t h, uint32_t vk, Levels levels) {
    Ktx2 k;
    k.w = w;
    k.h = h;
    k.vk = vk;
    k.levels = std::move(levels);
    return k;
}

// ---- Texel data ---------------------------------------------------------------------------------------------------
// Rows of `w` texels made by `texel(x, y)`, each row padded to a multiple of `alignment` bytes.
Buffer rows(uint32_t w, uint32_t h, size_t alignment, const std::function<Buffer(uint32_t, uint32_t)>& texel) {
    Out o;
    for (uint32_t y = 0; y < h; ++y) {
        const size_t start = o.b.size();
        for (uint32_t x = 0; x < w; ++x) o.raw(texel(x, y));
        while ((o.b.size() - start) % alignment) o.u8(0);
    }
    return o.done();
}
Buffer solid(uint32_t w, uint32_t h, const Rgb& c, unsigned a = 255) {
    Buffer out(size_t(w) * h * 4);
    for (size_t i = 0; i < out.size(); i += 4) {
        out[i] = static_cast<std::byte>(c[0]);
        out[i + 1] = static_cast<std::byte>(c[1]);
        out[i + 2] = static_cast<std::byte>(c[2]);
        out[i + 3] = static_cast<std::byte>(a);
    }
    return out;
}
// `count` images of w x h pixels, the colour of image i being (20 i + 5, 100, 200).
Buffer images(uint32_t count, uint32_t w, uint32_t h) {
    Out o;
    for (uint32_t i = 0; i < count; ++i) o.raw(solid(w, h, Rgb{20 * i + 5, 100, 200}));
    return o.done();
}
Buffer halves(std::initializer_list<float> values, bool little = true) {
    Out o;
    for (const float v : values) {
        if (little) o.le(toHalf(v), 2);
        else o.be(toHalf(v), 2);
    }
    return o.done();
}
Buffer shorts(std::initializer_list<unsigned> values, bool little = true) {
    Out o;
    for (const unsigned v : values) {
        if (little) o.le(v, 2);
        else o.be(v, 2);
    }
    return o.done();
}
// Top left red, top right green, bottom left blue, bottom right yellow (RGBA8, 2 x 2).
Buffer primaries() {
    return join({octets({255, 0, 0, 255}), octets({0, 255, 0, 255}), octets({0, 0, 255, 255}), octets({255, 255, 0, 255})});
}

// Compressed blocks.
using Idx = std::array<unsigned, 16>;
Idx cycle(unsigned modulus) {
    Idx idx{};
    for (unsigned i = 0; i < 16; ++i) idx[i] = i % modulus;
    return idx;
}
// 8 bytes: two RGB565 endpoints and sixteen 2-bit indices (the first texel in the lowest bits).
Buffer colorBlock(unsigned c0, unsigned c1, const Idx& idx) {
    uint32_t bits = 0;
    for (unsigned i = 0; i < 16; ++i) bits |= (idx[i] & 3u) << (2 * i);
    Out o;
    o.le(c0, 2).le(c1, 2).le(bits, 4);
    return o.done();
}
// 8 bytes: two endpoints and sixteen 3-bit indices (the alpha block of BC3, the channel block of BC4 and BC5).
Buffer rampBlock(unsigned a0, unsigned a1, const Idx& idx) {
    uint64_t bits = 0;
    for (unsigned i = 0; i < 16; ++i) bits |= uint64_t(idx[i] & 7u) << (3 * i);
    Out o;
    o.u8(a0).u8(a1).le(bits, 6);
    return o.done();
}
Buffer alphaNibbles(const std::function<unsigned(unsigned)>& nibble) {
    Out o;
    for (unsigned i = 0; i < 16; i += 2) o.u8(nibble(i) | nibble(i + 1) << 4);
    return o.done();
}
Buffer solidBc1(unsigned color565) { return colorBlock(color565, color565, Idx{}); }

// ---- Expectations ---------------------------------------------------------------------------------------------------
struct Want {
    Rgb c;
    unsigned a = 255;
};
Want gray(unsigned v) { return Want{{v, v, v}}; }
const std::array<Want, 4> kPrimaries{Want{kRed}, Want{kGreen}, Want{kBlue}, Want{{128, 128, 0}, 128}};
const std::array<Want, 4> kRamp{gray(0), gray(85), gray(170), gray(255)};

void quadIs(const Bitmap& bm, const std::array<Want, 4>& want, std::source_location at = std::source_location::current()) {
    dims(bm, 2, 2, at);
    for (UINT i = 0; i < 4; ++i) expect(bm, i % 2, i / 2, want[i].c, want[i].a, at);
}
void uniform(const Bitmap& bm, UINT w, UINT h, const Rgb& c, unsigned a = 255, std::source_location at = std::source_location::current()) {
    dims(bm, w, h, at);
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) expect(bm, x, y, c, a, at);
}
// Four columns of colours, repeated on every row of the bitmap, starting at column `x0`.
void columnsAre(const Bitmap& bm, const std::array<Want, 4>& columns, UINT x0 = 0, std::source_location at = std::source_location::current()) {
    for (UINT y = 0; y < bm.height; ++y)
        for (UINT i = 0; i < 4; ++i) expect(bm, x0 + i, y, columns[i].c, columns[i].a, at);
}
// Scaled images may differ by a rounding step.
void nearly(const Bitmap& bm, UINT x, UINT y, const Rgb& c, unsigned tolerance = 2, std::source_location at = std::source_location::current()) {
    const auto p = pixel(bm, x, y);
    const unsigned got[3]{p[2], p[1], p[0]};
    for (int k = 0; k < 3; ++k)
        if (got[k] + tolerance < c[static_cast<size_t>(k)] || got[k] > c[static_cast<size_t>(k)] + tolerance)
            throw std::runtime_error(std::format("{}:{}: pixel ({}, {}) is r{} g{} b{}, expected about r{} g{} b{}", at.file_name(), at.line(),
                                                 x, y, got[0], got[1], got[2], c[0], c[1], c[2]));
}
// The information card of a texture the decoder cannot show: its rows say what the file is, and both renders draw it.
void cardIs(const std::string& ext, Bytes file, const std::wstring& format, const wchar_t* note, unsigned channels, UINT w = 16, UINT h = 16,
            std::source_location at = std::source_location::current()) {
    const auto info = props(ext, file);
    if (info.width != w || info.height != h || info.channels != channels)
        throw std::runtime_error(std::format("{}:{}: the card reports {} x {} and {} channels", at.file_name(), at.line(), info.width, info.height, info.channels));
    CHECK(detail(info, L"Texture format") == format);
    CHECK(detail(info, L"Note") == note);
    for (const bool preview : {false, true}) {
        const auto card = render(ext, file, 160, preview);
        validate(card, 160);
        CHECK(colors(card) > 3);
    }
}

// ---- Uncompressed formats: the same texels in both containers ---------------------------------------------------------
struct RawCase {
    std::string name;                               // the "Texture format" row
    uint32_t type, format, internal;                // KTX 1 (type 0: the format does not exist there)
    uint32_t vk;                                    // KTX 2 (0: the format does not exist there)
    unsigned channels;
    std::array<Buffer, 4> texels;                   // top left, top right, bottom left, bottom right
    std::array<Want, 4> want;
};

const std::vector<RawCase>& rawCases() {
    static const std::vector<RawCase> cases = [] {
        std::vector<RawCase> list;
        list.push_back({"RGBA8", glUByte, glRgba, 0x8058, 37, 4,
                        {octets({255, 0, 0, 255}), octets({0, 255, 0, 255}), octets({0, 0, 255, 255}), octets({255, 255, 0, 128})}, kPrimaries});
        const std::array<Want, 4> opaque{Want{kRed}, Want{kGreen}, Want{kBlue}, Want{{10, 20, 30}}};
        list.push_back({"RGB8", glUByte, glRgb, 0x8051, 23, 3, {octets({255, 0, 0}), octets({0, 255, 0}), octets({0, 0, 255}), octets({10, 20, 30})}, opaque});
        list.push_back({"BGR8", glUByte, glBgr, 0x8051, 30, 3, {octets({0, 0, 255}), octets({0, 255, 0}), octets({255, 0, 0}), octets({30, 20, 10})}, opaque});
        list.push_back({"BGRA8", glUByte, glBgra, 0x8058, 44, 4,
                        {octets({0, 0, 255, 255}), octets({0, 255, 0, 255}), octets({255, 0, 0, 255}), octets({0, 255, 255, 128})}, kPrimaries});
        list.push_back({"R8", glUByte, glR, 0x8229, 9, 1, {octets({0}), octets({85}), octets({170}), octets({255})}, kRamp});
        list.push_back({"RG8", glUByte, glRG, 0x822B, 16, 2, {octets({255, 0}), octets({0, 255}), octets({0, 0}), octets({128, 64})},
                        {Want{kRed}, Want{kGreen}, Want{kBlack}, Want{{128, 64, 0}}}});
        list.push_back({"L8", glUByte, glLuminance, 0x8040, 0, 1, {octets({0}), octets({85}), octets({170}), octets({255})}, kRamp});
        list.push_back({"LA8", glUByte, glLuminanceAlpha, 0x8045, 0, 2, {octets({255, 255}), octets({0, 255}), octets({128, 255}), octets({200, 128})},
                        {gray(255), gray(0), gray(128), Want{{100, 100, 100}, 128}}});
        list.push_back({"A8", glUByte, glAlpha, 0x803C, 0, 1, {octets({0}), octets({64}), octets({128}), octets({255})},
                        {gray(0), gray(64), gray(128), gray(255)}});
        const std::array<Want, 4> wide565{Want{kRed}, Want{kGreen}, Want{kBlue}, Want{{132, 130, 132}}};
        list.push_back({"RGB565", glUShort565, glRgb, 0x8D62, 4, 3, {octets({0x00, 0xF8}), octets({0xE0, 0x07}), octets({0x1F, 0x00}), octets({0x10, 0x84})}, wide565});
        list.push_back({"BGR565", 0, 0, 0, 5, 3, {octets({0x1F, 0x00}), octets({0xE0, 0x07}), octets({0x00, 0xF8}), octets({0x10, 0x84})}, wide565});
        const std::array<Want, 4> faint{Want{kRed}, Want{kGreen}, Want{kBlue}, Want{{73, 73, 73}, 136}};
        list.push_back({"RGBA4", glUShort4444, glRgba, 0x8056, 2, 4, {octets({0x0F, 0xF0}), octets({0x0F, 0x0F}), octets({0xFF, 0x00}), octets({0x88, 0x88})}, faint});
        list.push_back({"BGRA4", 0, 0, 0, 3, 4, {octets({0xFF, 0x00}), octets({0x0F, 0x0F}), octets({0x0F, 0xF0}), octets({0x88, 0x88})}, faint});
        const std::array<Want, 4> oneBit{Want{kRed}, Want{kGreen}, Want{kBlue}, Want{{0, 0, 0}, 0}};
        list.push_back({"RGB5A1", glUShort5551, glRgba, 0x8057, 6, 4, {octets({0x01, 0xF8}), octets({0xC1, 0x07}), octets({0x3F, 0x00}), octets({0xFE, 0xFF})}, oneBit});
        list.push_back({"BGR5A1", 0, 0, 0, 7, 4, {octets({0x3F, 0x00}), octets({0xC1, 0x07}), octets({0x01, 0xF8}), octets({0xFE, 0xFF})}, oneBit});
        const std::array<Want, 4> halfAlpha{Want{kRed}, Want{kGreen}, Want{kBlue}, Want{{64, 32, 16}, 128}};
        list.push_back({"RGBA16", glUShort, glRgba, 0x805B, 91, 4,
                        {shorts({0xFFFF, 0, 0, 0xFFFF}), shorts({0, 0xFFFF, 0, 0xFFFF}), shorts({0, 0, 0xFFFF, 0xFFFF}), shorts({0x8000, 0x4000, 0x2000, 0x8000})},
                        halfAlpha});
        // Floating point: tone mapped (sRGB transfer, white at 1.0), alpha kept straight until the image is premultiplied.
        const std::array<Want, 4> mapped{Want{kRed}, Want{kGreen}, Want{kBlue}, Want{{94, 69, 50}, 128}};
        list.push_back({"RGBA16F", glHalf, glRgba, 0x881A, 97, 4,
                        {halves({1, 0, 0, 1}), halves({0, 1, 0, 1}), halves({0, 0, 1, 1}), halves({0.5f, 0.25f, 0.125f, 0.5f})}, mapped});
        list.push_back({"RGBA32F", glFloat, glRgba, 0x8814, 109, 4,
                        {floats({1, 0, 0, 1}), floats({0, 1, 0, 1}), floats({0, 0, 1, 1}), floats({0.5f, 0.25f, 0.125f, 0.5f})}, mapped});
        return list;
    }();
    return cases;
}

Buffer rawTexture(const RawCase& c) {
    return rows(2, 2, 4, [&](uint32_t x, uint32_t y) { return c.texels[2 * y + x]; });
}
Buffer rawTight(const RawCase& c) {
    return rows(2, 2, 1, [&](uint32_t x, uint32_t y) { return c.texels[2 * y + x]; });
}

// ---- Block formats: blocks and the colours they decode to ---------------------------------------------------------
struct BlockCase {
    std::string name;
    uint32_t internal, vk, w, h;
    unsigned channels;
    std::wstring gl, vulkan;                        // the "Texture format" row in KTX 1 and KTX 2
    Buffer data;
    std::function<void(const Bitmap&)> check;
};

const std::vector<BlockCase>& blockCases() {
    static const std::vector<BlockCase> cases = [] {
        std::vector<BlockCase> list;
        // BC1: endpoints red (0xF800) and blue (0x001F); c0 > c1 selects four colours: 2/3 red + 1/3 blue, 1/3 red + 2/3 blue.
        const auto fourColors = [](const Bitmap& bm) {
            dims(bm, 4, 4);
            columnsAre(bm, {Want{kRed}, Want{kBlue}, Want{{170, 0, 85}}, Want{{85, 0, 170}}});
        };
        list.push_back({"bc1 four colours", glBc1Rgb, 131, 4, 4, 3, L"BC1 (DXT1) RGB", L"BC1 (DXT1) RGB", colorBlock(0xF800, 0x001F, cycle(4)), fourColors});
        list.push_back({"bc1 srgb", glBc1Srgb, 132, 4, 4, 3, L"BC1 (DXT1) RGB", L"BC1 (DXT1) RGB", colorBlock(0xF800, 0x001F, cycle(4)), fourColors});
        // c0 <= c1 selects three colours: the middle one and black (transparent for the RGBA variant).
        list.push_back({"bc1 three colours", glBc1Rgb, 131, 4, 4, 3, L"BC1 (DXT1) RGB", L"BC1 (DXT1) RGB", colorBlock(0x001F, 0xF800, cycle(4)),
                        [](const Bitmap& bm) {
                            dims(bm, 4, 4);
                            columnsAre(bm, {Want{kBlue}, Want{kRed}, Want{{127, 0, 127}}, Want{kBlack}});
                        }});
        list.push_back({"bc1 punch-through alpha", glBc1Rgba, 133, 4, 4, 4, L"BC1 (DXT1) RGBA", L"BC1 (DXT1) RGBA", colorBlock(0x001F, 0xF800, cycle(4)),
                        [](const Bitmap& bm) {
                            dims(bm, 4, 4);
                            columnsAre(bm, {Want{kBlue}, Want{kRed}, Want{{127, 0, 127}}, Want{{0, 0, 0}, 0}});
                        }});
        // BC2: 4-bit alpha (low nibble first) then a BC1 block that never uses the three colour mode.
        list.push_back({"bc2", glBc2, 135, 8, 4, 4, L"BC2 (DXT3)", L"BC2 (DXT3)",
                        join({alphaNibbles([](unsigned i) { return i; }), colorBlock(0xF800, 0x001F, Idx{}), alphaNibbles([](unsigned) { return 15u; }),
                              colorBlock(0x001F, 0xF800, cycle(4))}),
                        [](const Bitmap& bm) {
                            dims(bm, 8, 4);
                            for (UINT y = 0; y < 4; ++y)
                                for (UINT x = 0; x < 4; ++x) {
                                    const unsigned a = (4 * y + x) * 17;
                                    pix(bm, x, y, a, 0, 0, a);          // red, premultiplied by its alpha
                                }
                            columnsAre(bm, {Want{kBlue}, Want{kRed}, Want{{85, 0, 170}}, Want{{170, 0, 85}}}, 4);
                        }});
        // BC3: an alpha ramp of eight steps (200 > 100) in the first block, of six steps plus 0 and 255 in the second.
        list.push_back({"bc3 alpha ramps", glBc3, 137, 8, 4, 4, L"BC3 (DXT5)", L"BC3 (DXT5)",
                        join({rampBlock(200, 100, cycle(8)), colorBlock(0xFFFF, 0xFFFF, Idx{}), rampBlock(0, 255, cycle(8)), colorBlock(0xFFFF, 0xFFFF, Idx{})}),
                        [](const Bitmap& bm) {
                            dims(bm, 8, 4);
                            for (UINT y = 0; y < 4; ++y)
                                for (UINT x = 0; x < 4; ++x) {
                                    const unsigned eight = kRamp8[(4 * y + x) % 8], six = kRamp6[(4 * y + x) % 8];
                                    pix(bm, x, y, eight, eight, eight, eight);
                                    pix(bm, x + 4, y, six, six, six, six);
                                }
                        }});
        list.push_back({"bc3 four colours", glBc3, 137, 4, 4, 4, L"BC3 (DXT5)", L"BC3 (DXT5)",
                        join({rampBlock(255, 255, Idx{}), colorBlock(0x001F, 0xF800, cycle(4))}),
                        [](const Bitmap& bm) {
                            dims(bm, 4, 4);
                            columnsAre(bm, {Want{kBlue}, Want{kRed}, Want{{85, 0, 170}}, Want{{170, 0, 85}}});
                        }});
        // BC4: one channel shown as gray.
        list.push_back({"bc4 eight steps", glBc4, 139, 4, 4, 1, L"BC4 (RGTC1)", L"BC4", rampBlock(200, 100, cycle(8)), [](const Bitmap& bm) {
                            dims(bm, 4, 4);
                            for (UINT i = 0; i < 16; ++i) pix(bm, i % 4, i / 4, kRamp8[i % 8], kRamp8[i % 8], kRamp8[i % 8]);
                        }});
        list.push_back({"bc4 six steps", glBc4, 139, 4, 4, 1, L"BC4 (RGTC1)", L"BC4", rampBlock(0, 255, cycle(8)), [](const Bitmap& bm) {
                            dims(bm, 4, 4);
                            for (UINT i = 0; i < 16; ++i) pix(bm, i % 4, i / 4, kRamp6[i % 8], kRamp6[i % 8], kRamp6[i % 8]);
                        }});
        // Signed endpoints -127..127 are shown as 0..255 (-128 counts as -127).
        list.push_back({"bc4 signed eight steps", glBc4Signed, 140, 4, 4, 1, L"BC4 (RGTC1) signed", L"BC4 signed", rampBlock(127, 0x81, cycle(8)),
                        [](const Bitmap& bm) {
                            dims(bm, 4, 4);
                            pix(bm, 0, 0, 255, 255, 255);
                            pix(bm, 1, 0, 0, 0, 0);
                            pix(bm, 0, 2, 255, 255, 255);       // the ninth texel uses index 0 again
                            pix(bm, 1, 2, 0, 0, 0);
                        }});
        list.push_back({"bc4 signed six steps", glBc4Signed, 140, 4, 4, 1, L"BC4 (RGTC1) signed", L"BC4 signed", rampBlock(0x80, 127, cycle(8)),
                        [](const Bitmap& bm) {
                            dims(bm, 4, 4);
                            pix(bm, 0, 0, 0, 0, 0);
                            pix(bm, 1, 0, 255, 255, 255);
                            pix(bm, 2, 1, 0, 0, 0);             // index 6 is -1.0, index 7 is 1.0
                            pix(bm, 3, 1, 255, 255, 255);
                        }});
        // BC5: two channels; blue is rebuilt as the z of a unit normal.
        list.push_back({"bc5 grazing normal", glBc5, 141, 4, 4, 2, L"BC5 (RGTC2)", L"BC5", join({rampBlock(255, 255, Idx{}), rampBlock(128, 128, Idx{})}),
                        [](const Bitmap& bm) {
                            dims(bm, 4, 4);
                            for (UINT i = 0; i < 16; ++i) pix(bm, i % 4, i / 4, 255, 128, 128);
                        }});
        list.push_back({"bc5 flat normal", glBc5, 141, 4, 4, 2, L"BC5 (RGTC2)", L"BC5", join({rampBlock(128, 128, Idx{}), rampBlock(128, 128, Idx{})}),
                        [](const Bitmap& bm) {
                            dims(bm, 4, 4);
                            for (UINT i = 0; i < 16; ++i) pix(bm, i % 4, i / 4, 128, 128, 255);
                        }});
        list.push_back({"bc5 signed", glBc5Signed, 142, 4, 4, 2, L"BC5 (RGTC2) signed", L"BC5 signed", join({rampBlock(127, 127, Idx{}), rampBlock(0x81, 0x81, Idx{})}),
                        [](const Bitmap& bm) {
                            dims(bm, 4, 4);
                            for (UINT i = 0; i < 16; ++i) pix(bm, i % 4, i / 4, 255, 0, 128);
                        }});
        return list;
    }();
    return cases;
}

// ---- Both containers: the same RGBA8 texture at any shape -------------------------------------------------------------
struct Shape {
    uint32_t faces = 1, layers = 0, depth = 0;
};
struct Maker {
    const char* name;
    std::string ext;
    std::function<Buffer(uint32_t w, uint32_t h, Levels levels, Shape shape)> make;
};
const std::vector<Maker>& makers() {
    static const std::vector<Maker> list{
        {"KTX 1", ".ktx",
         [](uint32_t w, uint32_t h, Levels levels, Shape s) {
             Ktx1 k = rgba1(w, h, std::move(levels));
             k.faces = s.faces;
             k.arrays = s.layers;
             k.depth = s.depth;
             return ktx1Of(k);
         }},
        {"KTX 2", ".ktx2",
         [](uint32_t w, uint32_t h, Levels levels, Shape s) {
             Ktx2 k = tex2(w, h, 37, std::move(levels));
             k.faces = s.faces;
             k.layers = s.layers;
             k.depth = s.depth;
             return ktx2Of(k);
         }},
    };
    return list;
}

const std::array<Rgb, 6> kMipColors{kRed, kGreen, kBlue, kYellow, kWhite, Rgb{128, 128, 128}};
// size x size, size/2 x size/2, ... down to 1 x 1 (six levels for 32), one colour per level.
Levels mipChain(uint32_t size) {
    Levels levels;
    for (size_t i = 0; i < 6; ++i) levels.push_back(solid(std::max(1u, size >> i), std::max(1u, size >> i), kMipColors[i]));
    return levels;
}

// ---- The tests ----------------------------------------------------------------------------------------------------------
EVE_TEST(raster_ktx1_uncompressed_formats) {
    if (!available()) return;
    for (const RawCase& c : rawCases()) {
        if (c.type == 0) continue;
        within(c.name, [&] {
            const auto file = ktx1Of(tex1(2, 2, c.type, c.format, c.internal, {rawTexture(c)}));
            quadIs(render(".ktx", file), c.want);
            quadIs(render(".ktx", file, 512, true), c.want);
            const auto info = props(".ktx", file);
            CHECK(info.width == 2 && info.height == 2 && info.channels == c.channels);
            CHECK(info.comment == std::format(L"2 x 2 | {} {}", c.channels, c.channels == 1 ? L"channel" : L"channels"));
            CHECK(detail(info, L"Image format") == L"KTX 1.1");
            CHECK(detail(info, L"Texture format") == wtext(c.name));
            CHECK(detail(info, L"Color space") == L"<missing>");
        });
    }
    // The internal format names the colour space of 8-bit data.
    Ktx1 srgb = tex1(2, 2, glUByte, glRgba, 0x8C43, {solid(2, 2, kRed)});
    const auto info = props(".ktx", ktx1Of(srgb));
    CHECK(detail(info, L"Color space") == L"sRGB");
    quadIs(render(".ktx", ktx1Of(tex1(2, 2, glUByte, glRgba, 0x8C43, {primaries()}))),
           {Want{kRed}, Want{kGreen}, Want{kBlue}, Want{kYellow}});      // shown as stored
}

EVE_TEST(raster_ktx2_uncompressed_formats) {
    if (!available()) return;
    for (const RawCase& c : rawCases()) {
        if (c.vk == 0) continue;
        within(c.name, [&] {
            const auto file = ktx2Of(tex2(2, 2, c.vk, {rawTight(c)}));
            quadIs(render(".ktx2", file), c.want);
            quadIs(render(".ktx2", file, 512, true), c.want);
            const auto info = props(".ktx2", file);
            CHECK(info.width == 2 && info.height == 2 && info.channels == c.channels);
            CHECK(detail(info, L"Image format") == L"KTX 2.0");
            CHECK(detail(info, L"Texture format") == wtext(c.name));
            CHECK(detail(info, L"Color space") == L"<missing>");
        });
    }
    // The sRGB variants show the same texels; only the properties know the colour space.
    for (const uint32_t vk : {15u, 22u, 29u, 36u, 43u, 50u}) {
        within(std::format("vkFormat {}", vk), [&] {
            const auto file = ktx2Of(tex2(1, 1, vk, {octets({255, 255, 255, 255})}));
            CHECK(detail(props(".ktx2", file), L"Color space") == L"sRGB");
        });
    }
    // Writer and orientation come from the key/value data.
    Ktx2 k = tex2(2, 2, 37, {primaries()});
    k.keys = {{"KTXwriter", "eve tests 1.0"}, {"KTXorientation", "rd"}};
    const auto info = props(".ktx2", ktx2Of(k));
    CHECK(detail(info, L"Texture writer") == L"eve tests 1.0");
    CHECK(detail(info, L"Texture orientation") == L"rd");
    CHECK(detail(info, L"Supercompression") == L"<missing>");
}

EVE_TEST(raster_ktx_row_alignment) {
    if (!available()) return;
    // KTX 1 pads every row of an uncompressed level to a multiple of four bytes.
    within("3 x 3 RGB8", [] {
        const auto file = ktx1Of(tex1(3, 3, glUByte, glRgb, 0x8051, {rows(3, 3, 4, [](uint32_t x, uint32_t y) { return octets({10 * x + 1, 10 * y + 2, 3}); })}));
        const auto bm = render(".ktx", file);
        dims(bm, 3, 3);
        for (UINT y = 0; y < 3; ++y)
            for (UINT x = 0; x < 3; ++x) pix(bm, x, y, 10 * x + 1, 10 * y + 2, 3);
    });
    within("3 x 3 L8", [] {
        const auto file = ktx1Of(tex1(3, 3, glUByte, glLuminance, 0x8040, {rows(3, 3, 4, [](uint32_t x, uint32_t y) { return octets({10 * (3 * y + x) + 5}); })}));
        grays(render(".ktx", file), {5, 15, 25, 35, 45, 55, 65, 75, 85});
    });
    within("5 x 1 L8", [] {
        const auto file = ktx1Of(tex1(5, 1, glUByte, glLuminance, 0x8040, {rows(5, 1, 4, [](uint32_t x, uint32_t) { return octets({10 * x + 10}); })}));
        grays(render(".ktx", file), {10, 20, 30, 40, 50});
    });
    within("1 x 1 RGB8", [] {
        const auto file = ktx1Of(tex1(1, 1, glUByte, glRgb, 0x8051, {octets({7, 8, 9, 0})}));
        pix(render(".ktx", file), 0, 0, 7, 8, 9);
    });
    // A writer may leave the padding of the last row out.
    within("last row not padded", [] {
        Buffer data = rows(3, 2, 4, [](uint32_t x, uint32_t y) { return octets({10 * x + 1, 10 * y + 2, 3}); });
        data.resize(21);
        const auto bm = render(".ktx", ktx1Of(tex1(3, 2, glUByte, glRgb, 0x8051, {data})));
        dims(bm, 3, 2);
        pix(bm, 2, 1, 21, 12, 3);
    });
    // Height 0 is a one-dimensional texture.
    within("1D texture", [] {
        const auto file = ktx1Of(tex1(4, 0, glUByte, glLuminance, 0x8040, {octets({9, 19, 29, 39})}));
        grays(render(".ktx", file), {9, 19, 29, 39});
        CHECK(props(".ktx", file).height == 1);
    });
    // KTX 2 packs the rows tightly.
    within("ktx2 3 x 3 RGB8", [] {
        const auto file = ktx2Of(tex2(3, 3, 23, {rows(3, 3, 1, [](uint32_t x, uint32_t y) { return octets({10 * x + 1, 10 * y + 2, 3}); })}));
        const auto bm = render(".ktx2", file);
        dims(bm, 3, 3);
        for (UINT y = 0; y < 3; ++y)
            for (UINT x = 0; x < 3; ++x) pix(bm, x, y, 10 * x + 1, 10 * y + 2, 3);
    });
    within("ktx2 5 x 2 R8", [] {
        const auto file = ktx2Of(tex2(5, 2, 9, {rows(5, 2, 1, [](uint32_t x, uint32_t y) { return octets({10 * x + 100 * y + 1}); })}));
        grays(render(".ktx2", file), {1, 11, 21, 31, 41, 101, 111, 121, 131, 141});
    });
    within("ktx2 3 x 3 RGB565", [] {
        const auto file = ktx2Of(tex2(3, 3, 4, {rows(3, 3, 1, [](uint32_t, uint32_t) { return octets({0x00, 0xF8}); })}));
        uniform(render(".ktx2", file), 3, 3, kRed);
    });
}

EVE_TEST(raster_ktx1_big_endian_files) {
    if (!available()) return;
    struct Case {
        const char* name;
        uint32_t type, format, internal;
        std::array<Buffer, 4> texels;
        std::array<Want, 4> want;
    };
    const std::vector<Case> cases{
        {"RGBA8", glUByte, glRgba, 0x8058, {octets({255, 0, 0, 255}), octets({0, 255, 0, 255}), octets({0, 0, 255, 255}), octets({255, 255, 0, 128})}, kPrimaries},
        {"RGBA16", glUShort, glRgba, 0x805B,
         {shorts({0xFFFF, 0, 0, 0xFFFF}, false), shorts({0, 0xFFFF, 0, 0xFFFF}, false), shorts({0, 0, 0xFFFF, 0xFFFF}, false), shorts({0x8000, 0x4000, 0x2000, 0x8000}, false)},
         {Want{kRed}, Want{kGreen}, Want{kBlue}, Want{{64, 32, 16}, 128}}},
        {"RGB565", glUShort565, glRgb, 0x8D62, {shorts({0xF800}, false), shorts({0x07E0}, false), shorts({0x001F}, false), shorts({0x8410}, false)},
         {Want{kRed}, Want{kGreen}, Want{kBlue}, Want{{132, 130, 132}}}},
        {"RGBA4", glUShort4444, glRgba, 0x8056, {shorts({0xF00F}, false), shorts({0x0F0F}, false), shorts({0x00FF}, false), shorts({0x8888}, false)},
         {Want{kRed}, Want{kGreen}, Want{kBlue}, Want{{73, 73, 73}, 136}}},
        {"RGBA16F", glHalf, glRgba, 0x881A,
         {halves({1, 0, 0, 1}, false), halves({0, 1, 0, 1}, false), halves({0, 0, 1, 1}, false), halves({0.5f, 0.25f, 0.125f, 0.5f}, false)},
         {Want{kRed}, Want{kGreen}, Want{kBlue}, Want{{94, 69, 50}, 128}}},
        {"RGBA32F", glFloat, glRgba, 0x8814,
         {floats({1, 0, 0, 1}, false), floats({0, 1, 0, 1}, false), floats({0, 0, 1, 1}, false), floats({0.5f, 0.25f, 0.125f, 0.5f}, false)},
         {Want{kRed}, Want{kGreen}, Want{kBlue}, Want{{94, 69, 50}, 128}}},
    };
    for (const Case& c : cases) {
        within(c.name, [&] {
            Ktx1 k = tex1(2, 2, c.type, c.format, c.internal, {rows(2, 2, 4, [&](uint32_t x, uint32_t y) { return c.texels[2 * y + x]; })});
            k.big = true;
            k.keys = {{"KTXorientation", "S=r,T=d"}};      // the key/value data is big endian too
            const auto file = ktx1Of(k);
            quadIs(render(".ktx", file), c.want);
            const auto info = props(".ktx", file);
            CHECK(info.width == 2 && info.height == 2);
            CHECK(detail(info, L"Sample byte order") == L"big-endian");
            CHECK(detail(info, L"Texture orientation") == L"S=r,T=d");
            CHECK(detail(info, L"Texture format") == wtext(c.name));
            k.big = false;
            CHECK(detail(props(".ktx", ktx1Of(k)), L"Sample byte order") == L"<missing>");
        });
    }
}

EVE_TEST(raster_ktx_orientation_flips_the_image) {
    if (!available()) return;
    struct Case {
        const char* value;
        Rgb tl, tr, bl, br;
    };
    // Texture: red, green / blue, yellow. KTX 1 spells it "S=r,T=d" (r/l: the first texel is on the right/left of the
    // image; d/u: at the bottom/top of the picture), KTX 2 "rd". Only "l" and "u" turn the image over.
    const std::vector<Case> ktx1Cases{
        {"S=r,T=d", kRed, kGreen, kBlue, kYellow}, {"S=r,T=u", kBlue, kYellow, kRed, kGreen},
        {"S=l,T=d", kGreen, kRed, kYellow, kBlue}, {"S=l,T=u", kYellow, kBlue, kGreen, kRed},
        {"S=r", kRed, kGreen, kBlue, kYellow},     {"T=u", kBlue, kYellow, kRed, kGreen},
        {"S=r,T=d,R=i", kRed, kGreen, kBlue, kYellow},
    };
    for (const Case& c : ktx1Cases) {
        within(std::format("ktx1 {}", c.value), [&] {
            Ktx1 k = rgba1(2, 2, {primaries()});
            k.keys = {{"KTXorientation", c.value}};
            const auto file = ktx1Of(k);
            quad(render(".ktx", file), c.tl, c.tr, c.bl, c.br);
            CHECK(detail(props(".ktx", file), L"Texture orientation") == wtext(c.value));
        });
    }
    const std::vector<Case> ktx2Cases{
        {"rd", kRed, kGreen, kBlue, kYellow}, {"ru", kBlue, kYellow, kRed, kGreen}, {"ld", kGreen, kRed, kYellow, kBlue},
        {"lu", kYellow, kBlue, kGreen, kRed}, {"rdi", kRed, kGreen, kBlue, kYellow}, {"r", kRed, kGreen, kBlue, kYellow},
    };
    for (const Case& c : ktx2Cases) {
        within(std::format("ktx2 {}", c.value), [&] {
            Ktx2 k = tex2(2, 2, 37, {primaries()});
            k.keys = {{"KTXorientation", c.value}};
            const auto file = ktx2Of(k);
            quad(render(".ktx2", file), c.tl, c.tr, c.bl, c.br);
            CHECK(detail(props(".ktx2", file), L"Texture orientation") == wtext(c.value));
        });
    }
    // Both flips on an odd size keep the centre and swap the corners.
    Ktx1 odd = tex1(3, 3, glUByte, glRgb, 0x8051, {rows(3, 3, 4, [](uint32_t x, uint32_t y) { return octets({10 * x + 1, 10 * y + 2, 3}); })});
    odd.keys = {{"KTXorientation", "S=l,T=u"}};
    const auto bm = render(".ktx", ktx1Of(odd));
    pix(bm, 0, 0, 21, 22, 3);
    pix(bm, 1, 1, 11, 12, 3);
    pix(bm, 2, 2, 1, 2, 3);
    pix(bm, 2, 0, 1, 22, 3);
}

EVE_TEST(raster_ktx_key_value_data_is_tolerated) {
    if (!available()) return;
    const auto entry = [](uint32_t size, std::string_view body) {
        Out o;
        o.le(size, 4).str(body);
        padTo(o, 4);
        return o.done();
    };
    const auto withKeyData = [](Buffer keyData) {
        Ktx1 k = rgba1(2, 2, {primaries()});
        k.keyData = std::move(keyData);
        return ktx1Of(k);
    };
    const Buffer flipped = keyValues({{"KTXorientation", "S=r,T=u"}}, false);
    const std::array<Rgb, 4> turned{kBlue, kYellow, kRed, kGreen};
    within("entry without a terminator, then a good one", [&] {
        const auto file = withKeyData(join({entry(6, "NoZero"), flipped}));
        quad(render(".ktx", file), turned[0], turned[1], turned[2], turned[3]);
    });
    within("size beyond the data", [&] {
        const auto file = withKeyData(entry(1000, "KTXorientation"));
        quad(render(".ktx", file), kRed, kGreen, kBlue, kYellow);
        CHECK(detail(props(".ktx", file), L"Texture orientation") == L"<missing>");
    });
    within("fewer than four bytes", [&] { quad(render(".ktx", withKeyData(octets({1, 2, 3}))), kRed, kGreen, kBlue, kYellow); });
    within("the first of two equal keys wins", [&] {
        const auto file = withKeyData(keyValues({{"KTXorientation", "S=r,T=u"}, {"KTXorientation", "S=r,T=d"}}, false));
        quad(render(".ktx", file), turned[0], turned[1], turned[2], turned[3]);
    });
    within("a value without its terminator", [&] {
        const auto file = withKeyData(entry(22, std::string_view("KTXorientation\0S=l,T=u", 22)));
        quad(render(".ktx", file), kYellow, kBlue, kGreen, kRed);
    });
    within("writer of a KTX 1 file, long and not UTF-8", [&] {
        const auto file = withKeyData(keyValues({{"KTXwriter", std::string(1000, 'A')}, {"other", "\xff\xfe"}}, false));
        quad(render(".ktx", file), kRed, kGreen, kBlue, kYellow);
        CHECK(detail(props(".ktx", file), L"Texture writer") == std::wstring(200, L'A'));
    });
    // Only the first 64 KiB of key/value data are read; the texture still starts after all of it.
    within("key/value data beyond the limit", [&] {
        Out o;
        o.raw(keyValues({{"KTXwriter", "early"}}, false)).zeros(70 * 1024).raw(flipped);
        const auto file = withKeyData(o.done());
        quad(render(".ktx", file), kRed, kGreen, kBlue, kYellow);
        const auto info = props(".ktx", file);
        CHECK(detail(info, L"Texture writer") == L"early");
        CHECK(detail(info, L"Texture orientation") == L"<missing>");
    });
    // KTX 2 key/value data: a writer without a value is not shown.
    within("ktx2 empty writer", [&] {
        Ktx2 k = tex2(2, 2, 37, {primaries()});
        k.keys = {{"KTXwriter", ""}};
        CHECK(detail(props(".ktx2", ktx2Of(k)), L"Texture writer") == L"<missing>");
    });
}

EVE_TEST(raster_ktx1_block_compressed_formats) {
    if (!available()) return;
    for (const BlockCase& c : blockCases()) {
        within(c.name, [&] {
            const auto file = ktx1Of(block1(c.w, c.h, c.internal, {c.data}));
            c.check(render(".ktx", file));
            c.check(render(".ktx", file, 512, true));
            const auto info = props(".ktx", file);
            CHECK(info.width == c.w && info.height == c.h && info.channels == c.channels);
            CHECK(detail(info, L"Texture format") == c.gl);
        });
    }
    CHECK(detail(props(".ktx", ktx1Of(block1(4, 4, glBc1Srgb, {solidBc1(0xF800)}))), L"Color space") == L"sRGB");
    CHECK(detail(props(".ktx", ktx1Of(block1(4, 4, glBc1Rgb, {solidBc1(0xF800)}))), L"Color space") == L"<missing>");
}

EVE_TEST(raster_ktx2_block_compressed_formats) {
    if (!available()) return;
    for (const BlockCase& c : blockCases()) {
        within(c.name, [&] {
            const auto file = ktx2Of(tex2(c.w, c.h, c.vk, {c.data}));
            c.check(render(".ktx2", file));
            c.check(render(".ktx2", file, 512, true));
            const auto info = props(".ktx2", file);
            CHECK(info.width == c.w && info.height == c.h && info.channels == c.channels);
            CHECK(detail(info, L"Texture format") == c.vulkan);
        });
    }
    CHECK(detail(props(".ktx2", ktx2Of(tex2(4, 4, 132, {solidBc1(0xF800)}))), L"Color space") == L"sRGB");
}

EVE_TEST(raster_ktx_block_edges_and_sizes) {
    if (!available()) return;
    // Blocks are laid out row by row; the parts of the last blocks outside the texture are dropped.
    const auto fiveByThree = [](const Bitmap& bm) {
        dims(bm, 5, 3);
        for (UINT y = 0; y < 3; ++y) {
            for (UINT x = 0; x < 4; ++x) expect(bm, x, y, kRed);
            expect(bm, 4, y, kBlue);
        }
    };
    const Buffer twoBlocks = join({solidBc1(0xF800), solidBc1(0x001F)});
    fiveByThree(render(".ktx", ktx1Of(block1(5, 3, glBc1Rgb, {twoBlocks}))));
    fiveByThree(render(".ktx2", ktx2Of(tex2(5, 3, 131, {twoBlocks}))));
    uniform(render(".ktx", ktx1Of(block1(1, 1, glBc1Rgb, {solidBc1(0x07E0)}))), 1, 1, kGreen);
    // 2 x 2 blocks: red, green / blue, white.
    const Buffer grid = join({solidBc1(0xF800), solidBc1(0x07E0), solidBc1(0x001F), solidBc1(0xFFFF)});
    const std::pair<const char*, Buffer> grids[]{{".ktx", ktx1Of(block1(8, 8, glBc1Rgb, {grid}))}, {".ktx2", ktx2Of(tex2(8, 8, 131, {grid}))}};
    for (const auto& [ext, file] : grids) {
        within(ext, [&] {
            const auto bm = render(ext, file);
            dims(bm, 8, 8);
            expect(bm, 1, 1, kRed);
            expect(bm, 3, 3, kRed);
            expect(bm, 5, 1, kGreen);
            expect(bm, 1, 5, kBlue);
            expect(bm, 4, 4, kWhite);
            expect(bm, 7, 7, kWhite);
        });
    }
    // Eight blocks of BC3 in a 16 x 8 texture, the second row made of transparent blocks.
    const Buffer opaque = join({rampBlock(255, 255, Idx{}), solidBc1(0xFFFF)}), clear = join({rampBlock(0, 0, Idx{}), solidBc1(0xFFFF)});
    const Buffer bc3 = join({opaque, opaque, opaque, opaque, clear, clear, clear, clear});
    const auto bm = render(".ktx2", ktx2Of(tex2(16, 8, 137, {bc3})));
    dims(bm, 16, 8);
    pix(bm, 15, 3, 255, 255, 255, 255);
    pix(bm, 0, 4, 0, 0, 0, 0);
    pix(bm, 15, 7, 0, 0, 0, 0);
}

EVE_TEST(raster_ktx_mip_levels_choose_the_level_for_the_size) {
    if (!available()) return;
    for (const Maker& m : makers()) {
        within(m.name, [&] {
            const auto file = m.make(32, 32, mipChain(32), {});
            // The largest level whose longest side still reaches the requested size (at least 16 pixels).
            uniform(render(m.ext, file, 512), 32, 32, kRed);
            uniform(render(m.ext, file, 32), 32, 32, kRed);
            uniform(render(m.ext, file, 16), 16, 16, kGreen);
            uniform(render(m.ext, file, 16, true), 16, 16, kGreen);
            const auto reduced = render(m.ext, file, 8);
            dims(reduced, 8, 8);
            nearly(reduced, 0, 0, kGreen);
            nearly(reduced, 7, 7, kGreen);
            // A thumbnail smaller than the image is scaled from the chosen level.
            const auto scaled = render(m.ext, file, 31);
            dims(scaled, 31, 31);
            nearly(scaled, 15, 15, kRed);
            // The properties describe the whole texture.
            const auto info = props(m.ext, file);
            CHECK(info.width == 32 && info.height == 32);
            CHECK(detail(info, L"Mip levels") == L"6");
        });
    }
    // Levels of an image that is not square: 40 x 10, 20 x 5, 10 x 2, 5 x 1.
    Levels wide;
    for (size_t i = 0; i < 4; ++i) wide.push_back(solid(static_cast<uint32_t>(40 >> i), std::max(1u, 10u >> i), kMipColors[i]));
    for (const Maker& m : makers()) {
        within(m.name, [&] {
            const auto file = m.make(40, 10, wide, {});
            uniform(render(m.ext, file, 512), 40, 10, kRed);
            uniform(render(m.ext, file, 20), 20, 5, kGreen);
            // A level must reach 16 pixels: the 10 x 2 level is never chosen, the 20 x 5 level is scaled down instead.
            const auto reduced = render(m.ext, file, 10);
            dims(reduced, 10, 3);
            nearly(reduced, 5, 1, kGreen);
        });
    }
}

EVE_TEST(raster_ktx_reads_levels_beyond_the_first_window) {
    if (!available()) return;
    // The registry hands over only the first 64 KiB of a range-read file; the levels after that come from the stream.
    Ktx1 k1 = rgba1(256, 256, {solid(256, 256, kRed), solid(128, 128, kBlue)});
    const auto first = ktx1Of(k1);
    CHECK(first.size() > 300000);
    uniform(render(".ktx", first, 128), 128, 128, kBlue);
    uniform(render(".ktx", first, 256), 256, 256, kRed);
    Ktx2 k2 = tex2(256, 256, 37, {solid(256, 256, kGreen), solid(128, 128, kYellow)});
    const auto second = ktx2Of(k2);
    uniform(render(".ktx2", second, 256), 256, 256, kGreen);
    uniform(render(".ktx2", second, 128), 128, 128, kYellow);
    // A cube map: the second level begins after the six faces of the first.
    Ktx1 cube = rgba1(32, 32, {});
    for (uint32_t level = 0; level < 2; ++level) {
        Out faces;
        for (uint32_t f = 0; f < 6; ++f) faces.raw(solid(32 >> level, 32 >> level, Rgb{10 * f, level ? 0u : 200u, level ? 200u : 0u}));
        cube.levels.push_back(faces.done());
    }
    cube.faces = 6;
    const auto file = ktx1Of(cube);
    uniform(render(".ktx", file, 512), 32, 32, Rgb{0, 200, 0});
    uniform(render(".ktx", file, 16), 16, 16, Rgb{0, 0, 200});
}

EVE_TEST(raster_ktx_cube_array_and_volume_textures) {
    if (!available()) return;
    // The first image of the level is shown: layer 0, face 0, slice 0.
    const Rgb first{5, 100, 200};
    for (const Maker& m : makers()) {
        within(m.name, [&] {
            const auto cube = m.make(2, 2, {images(6, 2, 2)}, Shape{6, 0, 0});
            uniform(render(m.ext, cube), 2, 2, first);
            CHECK(detail(props(m.ext, cube), L"Cube faces") == L"6");
            CHECK(detail(props(m.ext, cube), L"Array layers") == L"<missing>");
            const auto array = m.make(2, 2, {images(3, 2, 2)}, Shape{1, 3, 0});
            uniform(render(m.ext, array), 2, 2, first);
            CHECK(detail(props(m.ext, array), L"Array layers") == L"3");
            const auto volume = m.make(2, 2, {images(2, 2, 2)}, Shape{1, 0, 2});
            uniform(render(m.ext, volume), 2, 2, first);
            CHECK(detail(props(m.ext, volume), L"Depth slices") == L"2");
            const auto cubes = m.make(2, 2, {images(12, 2, 2)}, Shape{6, 2, 0});
            uniform(render(m.ext, cubes), 2, 2, first);
            const auto info = props(m.ext, cubes);
            CHECK(detail(info, L"Cube faces") == L"6" && detail(info, L"Array layers") == L"2");
            CHECK(detail(props(m.ext, m.make(2, 2, {images(1, 2, 2)}, {})), L"Cube faces") == L"<missing>");
        });
    }
}

EVE_TEST(raster_ktx2_supercompression) {
    if (!available()) return;
    // A 16 x 16 level compressed by zstd: pixel (x, y) = (16 x, 16 y, 128, 255).
    const Buffer blob = fromHex(
        "28b52ffd600003950e000a40340712d0670c942e97eb725d0e1593eb72b92e57646d006f0069002bda0ab662ad502bd20ab4e2ac7085595156901563855811568015b7a16d601bd606b5216d401bce0637980d6503d93036880d6103d8700bda02b6602d500bd202b4e02c7081595016900563815810168005b7d7f6d8deda537b690fed9d3df7cc5ed9237b634fec853db077016bda1ab666ad516bd21ab4e6ac718d5953d69035638d5813d68035b7a56d615bd616b5256d415bce16b7982d650bd932b6882d610bd8724bda12b6642d514bd212b4e42c7189595296902563895812968025b7a3ed603bd60eb523ed403bce0e77981d6507d93176881d6107d871019bda26b6696d529bd226b4e96c7293d95436914d6393d81436814db7a82d628bd622b5282d428bce2217994565115934168945611158747bda1eb667ed517bd21eb4e7ec718fd953f6903d638fd813f6803db7b695ad6b556b5ad17a5657b39695ac63156b58c17a01dbda36b66d6d53dbd236b4ed6c739bd956b6916d639bd816b6816db7ac2d63cbd632b52c2d43cbce329799656519593696896561195876bbda2eb66bed52bbd22eb4ebec7297d95576915d6397d81576815db7aaad62abd62ab52aad42abce2a57995565155935568955611558750100");
    CHECK(blob.size() == 476);
    const Buffer gradient = rows(16, 16, 1, [](uint32_t x, uint32_t y) { return octets({x * 16, y * 16, 128, 255}); });

    within("zstd", [&] {
        Ktx2 k = tex2(16, 16, 37, {gradient});
        k.scheme = 2;
        k.stored[0] = blob;
        const auto file = ktx2Of(k);
        const auto bm = render(".ktx2", file);
        dims(bm, 16, 16);
        for (UINT y = 0; y < 16; ++y)
            for (UINT x = 0; x < 16; ++x) pix(bm, x, y, x * 16, y * 16, 128);
        CHECK(detail(props(".ktx2", file), L"Supercompression") == L"Zstandard");
    });
    // Six 8 x 8 faces in one zstd frame: only the first face is decoded (a prefix of the frame).
    within("zstd cube", [&] {
        const Buffer cubeBlob = fromHex(
            "28b52ffd600005fd16000a60680b0ff0399b9ffa14a6f2f889ffc7e7ae14a900b100b500d7ed757a5d5e87d7dd75761d5d2797ed657a595e8697dd6576195d2617ed457a515e8417dd4576115d2497ec257a495e8297dc2576095d22cfeeb3fa6c3e8bcfdeb3f62c3d2b8feea3fa683e8a8fdea3f6283d2a4fee93fa643e894fde93f6243d290fee83fa603e880fde83f6203d28cfed73fa5c3e87cfdd73f61c3d278fed63fa583e868fdd63f6183d260fed43fa503e840fdd43f6103d248fec23fa483e828fdc23f6083d220183ddc1ea6073b038d81bac0d96062b03dd81ea4073a038d01ba80d94062a83dc41ea20739038c81ba40d92062903dc01ea00738038c01ba00d90062883dbc1e9e0727038b81b9c0d8e062703db81e9c0726038b01b980d8c062603da01e980724038a01b900d88062403d981e840722038901b880d840622d7eeb57a6d5e8bd7deb5762d5d2b97eea57a695e8a97dea576295d2a57ee957a655e8957de9576255d2917ee857a615e8817de8576215d28018bdbc5e9e27271b8b85b9c2d8e16270bdb85e9c27261b8b05b982d8c16260bda05e9827241b8a05b902d8816240bd985e8427221b8905b882d84162287ddc3ea61f3b078d83bac1d960e2b07dd83ea41f3a078d03ba81d940e2a87dc43ea21f39078c83ba41d920e2907dc03ea01f38078c03ba01d900e2887dbc3e9e1f27078b83b9c1d8e0e2707db83e9c1f26078b03b981d8c0e2607da03e981f24078a03b901d880e2407d983e841f22078903b881d840e22018fddc7ea63f3b1f8d87bac3d961e2b0fdd87ea43f3a1f8d07ba83d941e2a8fdc47ea23f391f8c87ba43d921e290fdc07ea03f381f8c07ba03d901e288fdbc7e9e3f271f8b87b9c3d8e1e270fdb87e9c3f261f8b07b983d8c1e260fda07e983f241f8a07b903d881e240fd987e843f221f8907b883d841e228bddc5ea6273b1b8d85bac2d96162b0bdd85ea4273a1b8d05ba82d94162a8bdc45ea227391b8c85ba42d9216290bdc05ea027381b8c05ba02d9016280100");
        CHECK(cubeBlob.size() == 745);
        Out raw;
        for (uint32_t f = 0; f < 6; ++f)
            raw.raw(rows(8, 8, 1, [f](uint32_t x, uint32_t y) { return octets({x * 32, y * 32, 10 + 40 * f, 255}); }));
        Ktx2 k = tex2(8, 8, 37, {raw.done()});
        k.faces = 6;
        k.scheme = 2;
        k.stored[0] = cubeBlob;
        const auto file = ktx2Of(k);
        const auto bm = render(".ktx2", file);
        dims(bm, 8, 8);
        pix(bm, 3, 5, 96, 160, 10);
        pix(bm, 7, 7, 224, 224, 10);
        CHECK(detail(props(".ktx2", file), L"Cube faces") == L"6");
    });
    within("zlib", [&] {
        Ktx2 k = tex2(16, 16, 37, {gradient});
        k.scheme = 3;
        const auto file = ktx2Of(k);
        const auto bm = render(".ktx2", file);
        dims(bm, 16, 16);
        for (UINT y = 0; y < 16; ++y)
            for (UINT x = 0; x < 16; ++x) pix(bm, x, y, x * 16, y * 16, 128);
        CHECK(detail(props(".ktx2", file), L"Supercompression") == L"ZLIB");
    });
    within("zlib levels", [&] {
        Ktx2 k = tex2(32, 32, 37, {solid(32, 32, kRed), solid(16, 16, kGreen)});
        k.scheme = 3;
        const auto file = ktx2Of(k);
        uniform(render(".ktx2", file, 512), 32, 32, kRed);
        uniform(render(".ktx2", file, 16), 16, 16, kGreen);
    });
    // Streams that are not what the level index promises.
    const auto broken = [&](uint32_t scheme, Buffer stored) {
        Ktx2 k = tex2(16, 16, 37, {gradient});
        k.scheme = scheme;
        k.stored[0] = std::move(stored);
        return ktx2Of(k);
    };
    within("zstd stream cut short", [&] { CHECK(renderError(".ktx2", broken(2, Buffer(blob.begin(), blob.begin() + 100))) == "Invalid image data"); });
    within("zstd stream with a wrong magic", [&] {
        Buffer bad = blob;
        bad[0] = std::byte{0x27};
        CHECK(renderError(".ktx2", broken(2, bad)) == "Invalid image data");
        CHECK(renderError(".ktx2", broken(2, Buffer(40, std::byte{0xAA}))) == "Invalid image data");
    });
    within("zlib garbage", [&] {
        CHECK(renderError(".ktx2", broken(3, Buffer(40, std::byte{0xAA}))) == "Invalid image data");
        const Buffer shortStream = zlib(octets({1, 2, 3, 4}));
        CHECK(renderError(".ktx2", broken(3, shortStream)) == "Invalid image data");      // inflates to less than the level needs
    });
    // A handful of bytes that claim to expand to 64 MiB are refused without allocating that much.
    within("expansion bombs", [&] {
        for (const uint32_t scheme : {2u, 3u}) {
            Ktx2 k = tex2(4096, 4096, 37, {Buffer(16)});
            k.scheme = scheme;
            k.stored[0] = scheme == 2 ? octets({0x28, 0xB5, 0x2F, 0xFD}) : zlib(octets({1, 2, 3, 4}));
            auto file = ktx2Of(k);
            put(file, 96, 64u << 20, 8);                // the uncompressed length in the level index
            const auto start = std::chrono::steady_clock::now();
            CHECK(renderError(".ktx2", file) == "Invalid image data");
            CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
        }
    });
    // Uncompressed data shorter than the level needs.
    within("stored level shorter than its uncompressed length", [&] {
        Ktx2 k = tex2(2, 2, 37, {solid(2, 2, kRed)});
        k.stored[0] = Buffer(8);
        CHECK(renderError(".ktx2", ktx2Of(k)) == "Image data is truncated");
    });
    // Schemes other than none, zstd, zlib and BasisLZ: the file is described and gets a card.
    within("unknown scheme", [&] {
        Ktx2 k = tex2(16, 16, 37, {gradient});
        k.scheme = 7;
        const auto file = ktx2Of(k);
        CHECK(detail(props(".ktx2", file), L"Supercompression") == L"Scheme 7");
        const auto card = render(".ktx2", file, 160);
        validate(card, 160);
        CHECK(colors(card) > 3);
    });
}

EVE_TEST(raster_ktx2_basis_universal_becomes_a_card) {
    if (!available()) return;
    struct Case {
        const char* name;
        uint32_t scheme;
        Buffer dfd;
        std::wstring format;
        unsigned channels;
    };
    // Basis Universal stores vkFormat 0; the colour model of the descriptor (163 ETC1S, 166 UASTC) and the sample
    // channel types say what the texture holds.
    std::vector<Case> cases;
    cases.push_back({"etc1s rgb", 1, dfdOf(163, {0}), L"ETC1S (Basis Universal)", 3});
    cases.push_back({"etc1s rgba", 1, dfdOf(163, {0, 15}), L"ETC1S (Basis Universal)", 4});
    cases.push_back({"etc1s red", 1, dfdOf(163, {4}), L"ETC1S (Basis Universal)", 1});
    cases.push_back({"etc1s without descriptor", 1, {}, L"ETC1S (Basis Universal)", 3});
    cases.push_back({"uastc rgba", 0, dfdOf(166, {3}), L"UASTC (Basis Universal)", 4});
    cases.push_back({"uastc rgb", 0, dfdOf(166, {0}), L"UASTC (Basis Universal)", 3});
    cases.push_back({"uastc red", 0, dfdOf(166, {4}), L"UASTC (Basis Universal)", 1});
    cases.push_back({"uastc red and green", 0, dfdOf(166, {5}), L"UASTC (Basis Universal)", 2});
    cases.push_back({"uastc with zstd", 2, dfdOf(166, {3}), L"UASTC (Basis Universal)", 4});
    cases.push_back({"undefined format", 0, {}, L"Basis Universal", 3});
    for (const Case& c : cases) {
        within(c.name, [&] {
            Ktx2 k = tex2(16, 8, 0, {Buffer(16)});
            k.scheme = c.scheme;
            k.dfd = c.dfd;
            k.keys = {{"KTXwriter", "basisu 1.16"}};
            const auto file = ktx2Of(k);
            cardIs(".ktx2", file, c.format, L"Basis Universal: not decodable here", c.channels, 16, 8);
            const auto info = props(".ktx2", file);
            CHECK(detail(info, L"Texture writer") == L"basisu 1.16");
            const std::wstring supercompression = detail(info, L"Supercompression");
            CHECK(supercompression == (c.scheme == 1 ? L"BasisLZ" : c.scheme == 2 ? L"Zstandard" : L"<missing>"));
        });
    }
    // The same texture in French.
    Ktx2 k = tex2(16, 8, 0, {Buffer(16)});
    k.scheme = 1;
    const auto info = propsFrench(".ktx2", ktx2Of(k));
    CHECK(detail(info, L"Remarque") == L"Basis Universal : d\u00e9codage impossible ici");
    CHECK(detail(info, L"Format d\u2019image") == L"KTX 2.0");
}

EVE_TEST(raster_ktx_unsupported_formats_become_cards) {
    if (!available()) return;
    constexpr const wchar_t* kBlocks = L"Compressed texture format not supported here";
    constexpr const wchar_t* kFormat = L"Unsupported pixel format";
    const auto gl = [](uint32_t internal) { return ktx1Of(block1(16, 16, internal, {})); };
    const auto vk = [](uint32_t format) { return ktx2Of(tex2(16, 16, format, {})); };
    // KTX 1: ASTC, PVRTC, ATC and formats nobody knows. Nothing beyond the header is read.
    within("gl astc 4x4", [&] { cardIs(".ktx", gl(0x93B0), L"ASTC 4x4", kBlocks, 4); });
    within("gl astc 12x12 srgb", [&] {
        cardIs(".ktx", gl(0x93DD), L"ASTC 12x12", kBlocks, 4);
        CHECK(detail(props(".ktx", gl(0x93DD)), L"Color space") == L"sRGB");
    });
    within("gl astc 3d", [&] { cardIs(".ktx", gl(0x93C0), L"ASTC 3D", kBlocks, 4); });
    within("gl pvrtc", [&] {
        cardIs(".ktx", gl(0x8C01), L"PVRTC 2 bpp RGB", kBlocks, 3);
        cardIs(".ktx", gl(0x8C02), L"PVRTC 4 bpp RGBA", kBlocks, 4);
    });
    within("gl atc", [&] {
        cardIs(".ktx", gl(0x8C92), L"ATC RGB", kBlocks, 3);
        cardIs(".ktx", gl(0x8C93), L"ATC RGBA", kBlocks, 4);
    });
    within("gl unknown", [&] { cardIs(".ktx", gl(0x1234), L"GL format 0x1234", kBlocks, 4); });
    within("gl raw combinations that do not exist", [&] {
        cardIs(".ktx", ktx1Of(tex1(16, 16, glUByte, 0x1234, 0x8058, {})), L"GL format 0x1234", kFormat, 4);
        cardIs(".ktx", ktx1Of(tex1(16, 16, glUShort565, glRgba, 0x8058, {})), L"GL format 0x1908, type 0x8363", kFormat, 4);
        cardIs(".ktx", ktx1Of(tex1(16, 16, 0x1405, glRgb, 0x8051, {})), L"GL format 0x1907, type 0x1405", kFormat, 3);
    });
    // KTX 2.
    within("vk astc", [&] {
        cardIs(".ktx2", vk(157), L"ASTC 4x4", kBlocks, 4);
        cardIs(".ktx2", vk(184), L"ASTC 12x12", kBlocks, 4);
        CHECK(detail(props(".ktx2", vk(184)), L"Color space") == L"sRGB");
        CHECK(detail(props(".ktx2", vk(157)), L"Color space") == L"<missing>");
        cardIs(".ktx2", vk(1000066000), L"ASTC 4x4 HDR", kBlocks, 4);
    });
    within("vk pvrtc", [&] {
        cardIs(".ktx2", vk(1000054000), L"PVRTC1 2 bpp", kBlocks, 4);
        cardIs(".ktx2", vk(1000054001), L"PVRTC1 4 bpp", kBlocks, 4);
        cardIs(".ktx2", vk(1000054002), L"PVRTC2 2 bpp", kBlocks, 4);
        cardIs(".ktx2", vk(1000054007), L"PVRTC2 4 bpp", kBlocks, 4);
    });
    within("vk unknown", [&] {
        cardIs(".ktx2", vk(1234), L"VkFormat 1234", kFormat, 4);
        cardIs(".ktx2", vk(0x7FFFFFFF), L"VkFormat 2147483647", kFormat, 4);
    });
    // The cards show what the header says even when the texture is huge or has many levels.
    within("dimensions on the card", [&] {
        Ktx2 k = tex2(1024, 512, 157, {});
        k.levelCount = 11;
        const auto info = props(".ktx2", ktx2Of(k));
        CHECK(info.width == 1024 && info.height == 512);
        CHECK(detail(info, L"Mip levels") == L"11");
    });
}

EVE_TEST(raster_ktx_header_validation) {
    if (!available()) return;
    const Buffer good1 = ktx1Of(rgba1(2, 2, {primaries()}));
    const Buffer good2 = ktx2Of(tex2(2, 2, 37, {primaries()}));
    // The identifier, not the extension, says which container it is; anything else is not a texture.
    CHECK(opens(".ktx", good1) && opens(".ktx", good2) && opens(".ktx2", good1) && opens(".ktx2", good2));
    quad(render(".ktx2", good1), kRed, kGreen, kBlue, kYellow);
    quad(render(".ktx", good2), kRed, kGreen, kBlue, kYellow);
    for (const std::string ext : {".ktx", ".ktx2"}) {
        for (const size_t at : {0u, 1u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u}) {
            Buffer bad = good1;
            bad[at] ^= std::byte{0x55};
            CHECK(!opens(ext, bad));
        }
        CHECK(!opens(ext, octets({0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'})));
        CHECK(!opens(ext, Buffer(200)));
        CHECK(!opens(ext, Buffer{}));
        CHECK(!opens(ext, Buffer(good1.begin(), good1.begin() + 11)));
    }
    // A file cut anywhere says that its data is truncated; the header alone is enough for the properties.
    for (const Buffer* file : {&good1, &good2}) {
        const size_t header = file == &good1 ? 64 : 80;
        for (size_t n = 12; n < file->size(); ++n) {
            within(std::format("cut at {}", n), [&] {
                const Buffer cut(file->begin(), file->begin() + static_cast<ptrdiff_t>(n));
                CHECK(renderError(".ktx", cut) == "Image data is truncated");
                if (n >= header) CHECK(props(".ktx", cut).width == 2);
                else CHECK(propertiesError(".ktx", cut) == "Image data is truncated");
            });
        }
    }
    // Header fields that no texture can have: the decoder refuses the file before it reads anything else.
    struct Patch {
        size_t at;
        uint64_t value;
    };
    const Patch ktx1Bad[]{{12, 0x12345678}, {12, 0}, {36, 0}, {52, 2}, {52, 7}, {56, 33}};
    for (const Patch& p : ktx1Bad) {
        within(std::format("ktx1 patch {} = {}", p.at, p.value), [&] {
            Buffer file = good1;
            put(file, p.at, p.value);
            CHECK(propertiesError(".ktx", file) == "Invalid image header");
            CHECK(renderError(".ktx", file) == "Invalid image header");
        });
    }
    const Patch ktx2Bad[]{{20, 0}, {36, 2}, {36, 3}, {40, 33}, {40, 0x7FFFFFFF}};
    for (const Patch& p : ktx2Bad) {
        within(std::format("ktx2 patch {} = {}", p.at, p.value), [&] {
            Buffer file = good2;
            put(file, p.at, p.value);
            CHECK(propertiesError(".ktx2", file) == "Invalid image header");
            CHECK(renderError(".ktx2", file) == "Invalid image header");
        });
    }
    // Sizes that do not fit the file.
    within("key/value data larger than the file", [&] {
        Buffer file = good1;
        put(file, 60, 0xFFFFFF00u);
        CHECK(propertiesError(".ktx", file) == "Image data is truncated");
    });
    within("level smaller than the image", [&] {
        Buffer file = good1;
        put(file, 64, 4);                               // imageSize of level 0
        CHECK(renderError(".ktx", file) == "Invalid image data");
        CHECK(props(".ktx", file).width == 2);
    });
    within("ktx2 level index that does not fit the file", [&] {
        // Entry 0 of the level index is at 80: byteOffset, byteLength, uncompressedByteLength. The data starts at 104.
        const auto patched = [&](size_t at, uint64_t value) {
            Buffer file = good2;
            put(file, at, value, 8);
            return file;
        };
        CHECK(renderError(".ktx2", patched(80, 0x7FFFFFFF)) == "Image data is truncated");        // beyond the end
        CHECK(renderError(".ktx2", patched(88, 0x7FFFFFFF)) == "Image data is truncated");        // longer than the file
        CHECK(renderError(".ktx2", patched(88, 1u << 30)) == "Image data is truncated");          // longer than any read
        CHECK(renderError(".ktx2", patched(88, 8)) == "Image data is truncated");                 // shorter than the level
        CHECK(renderError(".ktx2", patched(96, 4)) == "Image data is truncated");                 // expands to less than the level
        CHECK(props(".ktx2", patched(96, 4)).width == 2);
    });
    // Descriptors that point outside the file are ignored.
    within("ktx2 descriptors outside the file", [&] {
        Ktx2 k = tex2(2, 2, 37, {primaries()});
        k.dfd = dfdOf(166, {3});
        k.keys = {{"KTXorientation", "ru"}};
        auto file = ktx2Of(k);
        put(file, 48, 0xFFFFFFF0u);
        put(file, 56, 0xFFFFFFF0u);
        quad(render(".ktx2", file), kRed, kGreen, kBlue, kYellow);
        CHECK(detail(props(".ktx2", file), L"Texture orientation") == L"<missing>");
    });
    // The level count 0 of a file that expects mip maps to be generated means one level.
    within("ktx2 level count 0", [&] {
        Ktx2 k = tex2(2, 2, 37, {primaries()});
        k.levelCount = 0;
        quad(render(".ktx2", ktx2Of(k)), kRed, kGreen, kBlue, kYellow);
        Ktx1 one = rgba1(2, 2, {primaries()});
        Buffer file = ktx1Of(one);
        put(file, 56, 0);
        quad(render(".ktx", file), kRed, kGreen, kBlue, kYellow);
    });
}

EVE_TEST(raster_ktx_limits) {
    if (!available()) return;
    const auto quick = [](auto&& body) {
        const auto start = std::chrono::steady_clock::now();
        body();
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
    };
    // Levels beyond 16 megapixels (or 4 mega texels of floating point data) are not decoded: a card, after a header read.
    within("huge block compressed", [&] {
        quick([&] {
            const auto file1 = ktx1Of(block1(100000, 100000, glBc1Rgb, {}));
            const auto file2 = ktx2Of(tex2(100000, 100000, 131, {}));
            const std::pair<const char*, const Buffer*> files[]{{".ktx", &file1}, {".ktx2", &file2}};
            for (const auto& [ext, file] : files) {
                const auto info = props(ext, *file);
                CHECK(info.width == 100000 && info.height == 100000 && info.channels == 3);
                const auto card = render(ext, *file, 128);
                validate(card, 128);
                CHECK(colors(card) > 3);
            }
        });
    });
    within("a few pixels over the limit", [&] {
        const auto card = render(".ktx", ktx1Of(rgba1(4097, 4096, {})), 128);
        validate(card, 128);
        CHECK(colors(card) > 3);
        validate(render(".ktx2", ktx2Of(tex2(5000, 5000, 37, {})), 128, true), 128);
    });
    within("floating point beyond 4 Mi texels", [&] {
        const auto file = ktx2Of(tex2(3000, 3000, 109, {}));
        validate(render(".ktx2", file, 128), 128);
        CHECK(props(".ktx2", file).width == 3000);
    });
    within("dimensions that do not fit 32 bits", [&] {
        Buffer file = ktx1Of(rgba1(2, 2, {}));
        put(file, 36, 0xFFFFFFFFu);
        put(file, 40, 0xFFFFFFFFu);
        CHECK(props(".ktx", file).width == 0xFFFFFFFFu);
        validate(render(".ktx", file, 128), 128);
    });
    // A level that fits the limits but is not in the file.
    within("missing data", [&] {
        quick([&] {
            Buffer file = ktx1Of(block1(4096, 4096, glBc1Rgb, {Buffer(16)}));
            put(file, 64, 8u << 20);                    // imageSize: all the blocks of a 4096 x 4096 texture
            CHECK(renderError(".ktx", file) == "Image data is truncated");
            CHECK(renderError(".ktx", ktx1Of(block1(4096, 4096, glBc1Rgb, {}))) == "Image data is truncated");
            CHECK(renderError(".ktx2", ktx2Of(tex2(4096, 4096, 131, {}))) == "Image data is truncated");
            CHECK(props(".ktx", file).height == 4096);
        });
    });
    // Mip chains longer than any image can have are refused; so is a level count that cannot be right.
    within("levels", [&] {
        Ktx1 k = rgba1(2, 2, {});
        Buffer file = ktx1Of(k);
        put(file, 56, 32);
        CHECK(renderError(".ktx", file) == "Image data is truncated");       // 32 levels are plausible: the first is missing
        put(file, 56, 33);
        CHECK(renderError(".ktx", file) == "Invalid image header");
    });
    // A gigantic key/value block is read only up to a limit.
    within("large key/value data", [&] {
        Ktx1 k = rgba1(2, 2, {primaries()});
        k.keyData = Buffer(200 * 1024);
        quad(render(".ktx", ktx1Of(k)), kRed, kGreen, kBlue, kYellow);
    });
}

EVE_TEST(raster_ktx_hdr_textures_are_tone_mapped) {
    if (!available()) return;
    // Floating point texels are shown with the sRGB transfer function and white at 1.0. When the 99.5th percentile of the
    // luminance exceeds 4 the whole image is scaled down by it (the other HDR formats use the same rule).
    struct Format {
        const char* name;
        std::function<Buffer(const std::function<float(uint32_t)>&)> pack;
        std::function<Buffer(const Buffer&)> file;
    };
    const auto halfFile = [](const Buffer& data) { return ktx2Of(tex2(16, 16, 97, {data})); };
    const auto floatFile = [](const Buffer& data) { return ktx1Of(tex1(16, 16, glFloat, glRgba, 0x8814, {data})); };
    const auto pack16 = [](const std::function<float(uint32_t)>& value) {
        Out o;
        for (uint32_t i = 0; i < 256; ++i) {
            const float v = value(i);
            o.le(toHalf(v), 2).le(toHalf(v), 2).le(toHalf(v), 2).le(toHalf(1.f), 2);
        }
        return o.done();
    };
    const auto pack32 = [](const std::function<float(uint32_t)>& value) {
        Out o;
        for (uint32_t i = 0; i < 256; ++i) {
            const float v = value(i);
            o.f32(v).f32(v).f32(v).f32(1.f);
        }
        return o.done();
    };
    const std::vector<Format> formats{{"half", pack16, halfFile}, {"float", pack32, floatFile}};
    const std::string ext16 = ".ktx2", ext32 = ".ktx";
    for (const Format& f : formats) {
        within(f.name, [&] {
            const std::string ext = std::string_view(f.name) == "half" ? ext16 : ext32;
            // Four texels of 8.0 among 252 of 0.5: the percentile is 8, so 0.5 is shown as 0.0625 and 8.0 as white.
            const auto bright = render(ext, f.file(f.pack([](uint32_t i) { return i < 4 ? 8.f : 0.5f; })));
            dims(bright, 16, 16);
            pix(bright, 0, 0, 255, 255, 255);
            pix(bright, 3, 0, 255, 255, 255);
            const unsigned dim = shown(0.0625);
            pix(bright, 4, 0, dim, dim, dim);
            pix(bright, 15, 15, dim, dim, dim);
            // Up to 4 nothing is scaled: 2.0 is white, 0.5 keeps its own level, 0 is black.
            const auto plain = render(ext, f.file(f.pack([](uint32_t i) { return i < 128 ? 2.f : i < 192 ? 0.5f : 0.f; })));
            pix(plain, 0, 0, 255, 255, 255);
            pix(plain, 0, 9, shown(0.5), shown(0.5), shown(0.5));
            pix(plain, 0, 15, 0, 0, 0);
            // A few hot texels do not matter (less than half a percent).
            const auto spike = render(ext, f.file(f.pack([](uint32_t i) { return i == 0 ? 1000.f : 0.25f; })));
            pix(spike, 1, 0, shown(0.25), shown(0.25), shown(0.25));
            pix(spike, 0, 0, 255, 255, 255);
        });
    }
    // Negative, not a number and infinite values are clamped, and do not take part in the exposure.
    within("special values", [&] {
        const Buffer texels = join({floats({-1.f, 0.5f, std::numeric_limits<float>::quiet_NaN(), 1.f}), floats({std::numeric_limits<float>::infinity(), 0.f, 0.f, 1.f}),
                                    floats({0.f, 0.f, 0.f, 1.f}), floats({1.f, 1.f, 1.f, 1.f})});
        const auto bm = render(".ktx", ktx1Of(tex1(2, 2, glFloat, glRgba, 0x8814, {texels})));
        dims(bm, 2, 2);
        pix(bm, 0, 0, 0, shown(0.5), 0);
        pix(bm, 1, 0, 255, 0, 0);
        pix(bm, 0, 1, 0, 0, 0);
        pix(bm, 1, 1, 255, 255, 255);
    });
}

EVE_TEST(raster_ktx_french_labels) {
    if (!available()) return;
    Ktx2 k = tex2(32, 32, 43, mipChain(32));
    k.faces = 6;
    k.layers = 2;
    k.depth = 3;
    k.keys = {{"KTXwriter", "eve tests"}, {"KTXorientation", "ru"}};
    const auto info = propsFrench(".ktx2", ktx2Of(k));
    CHECK(detail(info, L"Format d\u2019image") == L"KTX 2.0");
    CHECK(detail(info, L"Format de texture") == L"RGBA8");
    CHECK(detail(info, L"Espace colorim\u00e9trique") == L"sRGB");
    CHECK(detail(info, L"Niveaux de mipmap") == L"6");
    CHECK(detail(info, L"Couches du tableau") == L"2");
    CHECK(detail(info, L"Faces du cube") == L"6");
    CHECK(detail(info, L"Tranches de profondeur") == L"3");
    CHECK(detail(info, L"Orientation de la texture") == L"ru");
    CHECK(detail(info, L"Outil d\u2019\u00e9criture de la texture") == L"eve tests");
    CHECK(info.width == 32 && info.height == 32);
    Ktx1 big = rgba1(2, 2, {primaries()});
    big.big = true;
    CHECK(detail(propsFrench(".ktx", ktx1Of(big)), L"Ordre des octets des \u00e9chantillons") == L"gros-boutiste");
    // The notes of the cards.
    Ktx2 basis = tex2(16, 16, 0, {Buffer(16)});
    basis.scheme = 1;
    CHECK(detail(propsFrench(".ktx2", ktx2Of(basis)), L"Remarque") == L"Basis Universal : d\u00e9codage impossible ici");
    CHECK(detail(propsFrench(".ktx2", ktx2Of(tex2(16, 16, 157, {}))), L"Remarque") == L"Format de texture compress\u00e9e non pris en charge ici");
    CHECK(detail(propsFrench(".ktx2", ktx2Of(tex2(16, 16, 1234, {}))), L"Remarque") == L"Format de pixel non pris en charge");
    // The cards are drawn in French without failing.
    const std::pair<const char*, Buffer> cards[]{
        {".ktx2", ktx2Of(basis)}, {".ktx2", ktx2Of(tex2(16, 16, 157, {}))}, {".ktx", ktx1Of(block1(16, 16, 0x93B0, {}))}};
    for (const auto& [ext, file] : cards) {
        auto doc = openFrench(ext, file);
        validate(take(doc.handler->render_thumbnail(doc, 200)), 200);
        validate(take(doc.handler->render_preview(doc, 400)), 400);
    }
    // The messages of failures are keys of the translation table.
    const auto doc = openFrench(".ktx", ktx1Of(rgba1(2, 2, {primaries()})));
    CHECK(doc.language.text(L"Image data is truncated") == L"Donn\u00e9es d\u2019image tronqu\u00e9es");
    CHECK(doc.language.text(L"Invalid image header") == L"En-t\u00eate d\u2019image non valide");
    CHECK(doc.language.text(L"Invalid image data") == L"Donn\u00e9es d\u2019image non valides");
}

EVE_TEST(raster_ktx_fuzz) {
    if (!available()) return;
    // Every kind of sample, mutated and truncated: the handler answers (or refuses) quickly and never crashes.
    Ktx1 k1 = rgba1(8, 8, {solid(8, 8, kRed), solid(4, 4, kGreen)});
    k1.keys = {{"KTXorientation", "S=r,T=u"}, {"KTXwriter", "fuzz"}};
    Ktx1 big = tex1(2, 2, glHalf, glRgba, 0x881A, {rows(2, 2, 4, [](uint32_t, uint32_t) { return halves({0.5f, 0.5f, 0.5f, 1.f}, false); })});
    big.big = true;
    Ktx1 cube = rgba1(4, 4, {images(6, 4, 4)});
    cube.faces = 6;
    within("ktx1", [&] {
        fuzz(".ktx", ktx1Of(k1), 64);
        fuzz(".ktx", ktx1Of(big), 64);
        fuzz(".ktx", ktx1Of(cube), 64);
        for (const BlockCase& c : blockCases()) fuzz(".ktx", ktx1Of(block1(c.w, c.h, c.internal, {c.data})), 24);
    });
    Ktx2 k2 = tex2(8, 8, 37, {solid(8, 8, kRed), solid(4, 4, kGreen)});
    k2.keys = {{"KTXorientation", "ru"}, {"KTXwriter", "fuzz"}};
    Ktx2 zipped = tex2(16, 16, 37, {rows(16, 16, 1, [](uint32_t x, uint32_t y) { return octets({x * 16, y * 16, 128, 255}); })});
    zipped.scheme = 3;
    Ktx2 basis = tex2(16, 16, 0, {Buffer(64)});
    basis.scheme = 1;
    basis.dfd = dfdOf(163, {0, 15});
    Ktx2 floating = tex2(4, 4, 97, {rows(4, 4, 1, [](uint32_t, uint32_t) { return halves({2.f, 1.f, 0.5f, 1.f}); })});
    within("ktx2", [&] {
        fuzz(".ktx2", ktx2Of(k2), 64);
        fuzz(".ktx2", ktx2Of(zipped), 64);
        fuzz(".ktx2", ktx2Of(basis), 64);
        fuzz(".ktx2", ktx2Of(floating), 64);
        for (const BlockCase& c : blockCases()) fuzz(".ktx2", ktx2Of(tex2(c.w, c.h, c.vk, {c.data})), 24);
    });
}
}
