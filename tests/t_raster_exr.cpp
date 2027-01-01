#include "raster_fixtures.h"
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <optional>

// Raster handler, part 4: OpenEXR images. Every sample is written in memory by the small EXR writer below, which follows
// the layouts of the specification (scanline and tiled chunks, mip levels, multipart files, subsampled channels) and
// implements the lossless compressors NONE, RLE, ZIPS and ZIP. PIZ, PXR24 and B44 payloads made by the OpenEXR library
// are pasted as hex: their chunks are framed by the same writer.
namespace {
using namespace eve;
using namespace tests;
using namespace tests::raster;

constexpr uint32_t kUint = 0, kHalf = 1, kFloat = 2;
enum Packing { pNone, pRle, pZips, pZip, pPiz, pPxr24, pB44, pB44a };

// The extra codecs are an option of the core library; without them there is nothing to test (the log says so once).
bool available() {
    static const bool present = [] {
        const bool found = HandlerRegistry{}.lookup(".exr") != nullptr;
        if (!found) std::cout << "    [raster] OpenEXR is not built (ENABLE_EXTRA_CODECS is off): the EXR tests are skipped" << std::endl;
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

// ---- The writer -------------------------------------------------------------------------------------------------
struct Chan {
    std::string name;
    uint32_t type = kHalf;
    int xs = 1, ys = 1;
};
// A sample: (channel, x, y, level), with x and y counted from the top left pixel of the level.
using Fill = std::function<float(const std::string&, int, int, int)>;

struct Exr {
    int x0 = 0, y0 = 0, w = 8, h = 8;              // data window: x0 .. x0 + w - 1
    std::vector<Chan> channels{{"B"}, {"G"}, {"R"}};
    int compression = pNone;
    int lineOrder = 0;                              // 0 increasing Y, 1 decreasing Y, 2 random Y
    bool tiled = false, deep = false;
    int tileW = 8, tileH = 8;
    int levels = 0;                                 // 0 one level, 1 mip maps
    int rounding = 0;                               // 1: mip levels are rounded up
    float aspect = 1.f;
    std::optional<std::array<int, 4>> display;      // default: the data window
    Buffer extra;                                   // more header attributes, already serialised
    std::string name;                               // multipart files
    Fill value = [](const std::string&, int, int, int) { return 0.f; };
    bool tableInFileOrder = false;                  // decreasing Y: list the chunks in file order, not top to bottom
    std::map<size_t, Buffer> payloads;              // block number -> ready-made payload
    bool headerOnly = false;                        // no offset table and no chunks: for windows too large to write
};

struct Written {
    int stored = 0, packed = 0;                     // chunks stored as is / made smaller by the compressor
} written;

uint32_t u(int v) noexcept { return static_cast<uint32_t>(v); }
float fl(int v) noexcept { return static_cast<float>(v); }
bool offGrid(int v, int step) noexcept { return ((v % step) + step) % step != 0; }

void sample(Out& o, uint32_t type, float v) {
    if (type == kHalf) o.le(toHalf(v), 2);
    else if (type == kFloat) o.f32(v);
    else o.le(static_cast<uint32_t>(v), 4);
}

// One chunk in the layout of the specification: for each line, for each channel, its samples.
Buffer rawBlock(const Exr& im, int level, int left, int top, int width, int lines) {
    Out o;
    for (int j = top; j < top + lines; ++j)
        for (const Chan& c : im.channels) {
            if (offGrid(im.y0 + j, c.ys)) continue;
            for (int i = left; i < left + width; ++i)
                if (!offGrid(im.x0 + i, c.xs)) sample(o, c.type, im.value(c.name, i, j, level));
        }
    return o.done();
}

// ZIP and RLE first deinterleave the bytes (even ones, then odd ones) and store the differences of neighbours.
Buffer interleave(Bytes raw) {
    const size_t n = raw.size(), half = (n + 1) / 2;
    Buffer t(n);
    for (size_t i = 0; i < n; ++i) t[i % 2 ? half + i / 2 : i / 2] = raw[i];
    Buffer d = t;
    for (size_t i = 1; i < n; ++i)
        d[i] = static_cast<std::byte>((static_cast<unsigned>(t[i]) - static_cast<unsigned>(t[i - 1]) + 128) & 255);
    return d;
}

Buffer rle(Bytes in) {
    Out o;
    const auto* p = reinterpret_cast<const unsigned char*>(in.data());
    for (size_t i = 0; i < in.size();) {
        size_t run = 1;
        while (i + run < in.size() && p[i + run] == p[i] && run < 127) ++run;
        if (run >= 3) {
            o.u8(run - 1).u8(p[i]);
            i += run;
            continue;
        }
        size_t n = 0;       // literals up to the next run of three
        while (i + n < in.size() && n < 127) {
            size_t same = 1;
            while (i + n + same < in.size() && p[i + n + same] == p[i + n] && same < 3) ++same;
            if (same >= 3) break;
            ++n;
        }
        o.u8(256 - n).raw(in.subspan(i, n));
        i += n;
    }
    return o.done();
}

Buffer packChunk(const Exr& im, size_t block, Bytes raw) {
    if (const auto it = im.payloads.find(block); it != im.payloads.end()) return it->second;
    Buffer packed;
    switch (im.compression) {
    case pRle: packed = rle(interleave(raw)); break;
    case pZips: case pZip: packed = zlib(interleave(raw)); break;
    default: return Buffer(raw.begin(), raw.end());       // NONE, and the codecs this writer does not implement
    }
    if (packed.size() < raw.size()) {
        ++written.packed;
        return packed;
    }
    ++written.stored;       // like the OpenEXR library, store what the compressor did not make smaller
    return Buffer(raw.begin(), raw.end());
}

int linesPerBlock(int compression) noexcept {
    return compression == pZip || compression == pPxr24 ? 16 : compression == pPiz || compression == pB44 || compression == pB44a ? 32 : 1;
}
int levelSize(int full, int level, int rounding) noexcept {
    const int unit = 1 << level;
    return std::max(1, rounding ? (full + unit - 1) / unit : full / unit);
}
int levelCount(const Exr& im) noexcept {
    if (!im.levels) return 1;
    const int longest = std::max(im.w, im.h);
    int l = 0;
    while ((1 << (l + 1)) <= longest) ++l;
    if (im.rounding && (1 << l) < longest) ++l;
    return l + 1;
}

struct Chunks {
    std::vector<Buffer> file;       // in file order
    std::vector<size_t> table;      // offset table entry -> index in `file`
};

Chunks chunksOf(const Exr& im, size_t part, bool multipart) {
    Chunks c;
    const auto open = [&] {
        Out o;
        if (multipart) o.le(part, 4);
        return o;
    };
    if (im.headerOnly) {
        return c;
    } else if (im.deep) {
        // Deep chunks are never read; this one only has to exist.
        c.file.push_back(open().le(u(im.y0), 4).zeros(24).done());
        c.table.push_back(0);
    } else if (im.tiled) {
        size_t block = 0;
        for (int l = 0; l < levelCount(im); ++l) {
            const int lw = levelSize(im.w, l, im.rounding), lh = levelSize(im.h, l, im.rounding);
            for (int ty = 0; ty * im.tileH < lh; ++ty)
                for (int tx = 0; tx * im.tileW < lw; ++tx) {
                    const int w = std::min(im.tileW, lw - tx * im.tileW), h = std::min(im.tileH, lh - ty * im.tileH);
                    const Buffer payload = packChunk(im, block++, rawBlock(im, l, tx * im.tileW, ty * im.tileH, w, h));
                    c.file.push_back(open().le(u(tx), 4).le(u(ty), 4).le(u(l), 4).le(u(l), 4).le(payload.size(), 4).raw(payload).done());
                    c.table.push_back(c.file.size() - 1);
                }
        }
    } else {
        const int lpc = linesPerBlock(im.compression), blocks = (im.h + lpc - 1) / lpc;
        std::vector<Buffer> byBlock;
        for (int b = 0; b < blocks; ++b) {
            const int top = b * lpc;
            const Buffer payload = packChunk(im, static_cast<size_t>(b), rawBlock(im, 0, 0, top, im.w, std::min(lpc, im.h - top)));
            byBlock.push_back(open().le(u(im.y0 + top), 4).le(payload.size(), 4).raw(payload).done());
        }
        for (int b = 0; b < blocks; ++b) {
            // Decreasing Y: the file starts with the bottom block; the table still runs from the top (unless asked not to).
            c.file.push_back(byBlock[static_cast<size_t>(im.lineOrder == 1 ? blocks - 1 - b : b)]);
            c.table.push_back(static_cast<size_t>(im.lineOrder == 1 && !im.tableInFileOrder ? blocks - 1 - b : b));
        }
    }
    return c;
}

Buffer attributeBytes(std::string_view name, std::string_view type, Bytes payload) {
    Out o;
    o.str(name).u8(0).str(type).u8(0).le(payload.size(), 4).raw(payload);
    return o.done();
}
Buffer textAttribute(std::string_view name, std::string_view text) { return attributeBytes(name, "string", bytes(text)); }

Buffer headerOf(const Exr& im, bool multipart, size_t chunkCount) {
    Out o;
    Out list;
    for (const Chan& c : im.channels) list.str(c.name).u8(0).le(c.type, 4).u8(0).zeros(3).le(u(c.xs), 4).le(u(c.ys), 4);
    list.u8(0);
    const auto box = [](const std::array<int, 4>& b) {
        Out p;
        for (const int v : b) p.le(u(v), 4);
        return p.done();
    };
    const std::array<int, 4> data{im.x0, im.y0, im.x0 + im.w - 1, im.y0 + im.h - 1};
    o.raw(attributeBytes("channels", "chlist", list.b));
    o.raw(attributeBytes("compression", "compression", Out().u8(static_cast<uint64_t>(im.compression)).b));
    o.raw(attributeBytes("dataWindow", "box2i", box(data)));
    o.raw(attributeBytes("displayWindow", "box2i", box(im.display.value_or(data))));
    o.raw(attributeBytes("lineOrder", "lineOrder", Out().u8(static_cast<uint64_t>(im.lineOrder)).b));
    o.raw(attributeBytes("pixelAspectRatio", "float", Out().f32(im.aspect).b));
    o.raw(attributeBytes("screenWindowCenter", "v2f", Out().f32(0).f32(0).b));
    o.raw(attributeBytes("screenWindowWidth", "float", Out().f32(1).b));
    if (im.tiled)
        o.raw(attributeBytes("tiles", "tiledesc", Out().le(u(im.tileW), 4).le(u(im.tileH), 4).u8(static_cast<uint64_t>(im.levels | im.rounding << 4)).b));
    if (multipart) {
        o.raw(textAttribute("name", im.name));
        o.raw(textAttribute("type", im.deep ? (im.tiled ? "deeptile" : "deepscanline") : im.tiled ? "tiledimage" : "scanlineimage"));
        o.raw(attributeBytes("chunkCount", "int", Out().le(chunkCount, 4).b));
    }
    o.raw(im.extra).u8(0);
    return o.done();
}

// `tableAt` receives the offset of the first offset table.
Buffer exrParts(const std::vector<Exr>& parts, bool multipart = false, size_t* tableAt = nullptr) {
    Out o;
    const bool tiled = !multipart && parts[0].tiled, deep = !multipart && parts[0].deep;
    o.le(0x01312f76u, 4).le(static_cast<uint64_t>(2 | (tiled ? 0x200 : 0) | (deep ? 0x800 : 0) | (multipart ? 0x1000 : 0)), 4);
    std::vector<Chunks> chunks;
    size_t entries = 0;
    for (size_t i = 0; i < parts.size(); ++i) {
        chunks.push_back(chunksOf(parts[i], i, multipart));
        entries += chunks.back().table.size();
        o.raw(headerOf(parts[i], multipart, chunks.back().table.size()));
    }
    if (multipart) o.u8(0);
    if (tableAt) *tableAt = o.b.size();
    uint64_t at = o.b.size() + entries * 8;
    for (const Chunks& c : chunks) {
        std::vector<uint64_t> offsets;
        for (const Buffer& b : c.file) {
            offsets.push_back(at);
            at += b.size();
        }
        for (const size_t t : c.table) o.le(offsets[t], 8);
    }
    for (const Chunks& c : chunks)
        for (const Buffer& b : c.file) o.raw(b);
    return o.done();
}
Buffer exrOf(const Exr& image, size_t* tableAt = nullptr) { return exrParts({image}, false, tableAt); }

// ---- Expected pictures ------------------------------------------------------------------------------------------
// R rises with x, G with y, B is constant; every value is a multiple of 1/32, so the display values are exact.
float gradient(const std::string& c, int x, int y, int) {
    return c == "R" ? fl(x) / 8.f : c == "G" ? fl(y) / 32.f : c == "B" ? .5f : 1.f;
}
void gradientIs(const Bitmap& bm, int w, int h) {
    dims(bm, static_cast<UINT>(w), static_cast<UINT>(h));
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) pix(bm, static_cast<UINT>(x), static_cast<UINT>(y), shown(x / 8.0), shown(y / 32.0), shown(.5));
}

// Samples given pixel by pixel as {r, g, b, a}; Y reads the first value.
Fill pixelsOf(std::vector<std::array<float, 4>> pixels, int width) {
    return [pixels = std::move(pixels), width](const std::string& c, int x, int y, int) {
        const auto& p = pixels[static_cast<size_t>(y * width + x)];
        return p[c == "R" || c == "Y" || c == "Z" ? 0 : c == "G" ? 1 : c == "B" ? 2 : 3];
    };
}
Buffer grayImage(std::vector<float> values, uint32_t type = kHalf) {
    std::vector<std::array<float, 4>> pixels;
    for (const float v : values) pixels.push_back({v, v, v, 1.f});
    return exrOf({.w = static_cast<int>(values.size()), .h = 1, .channels = {{"Y", type}}, .value = pixelsOf(std::move(pixels), static_cast<int>(values.size()))});
}

void closeTo(const Bitmap& bm, UINT x, UINT y, const Rgb& want, unsigned tolerance, std::source_location at = std::source_location::current()) {
    const auto p = pixel(bm, x, y);
    const unsigned got[3]{p[2], p[1], p[0]};
    for (int k = 0; k < 3; ++k)
        if (got[k] + tolerance < want[static_cast<size_t>(k)] || got[k] > want[static_cast<size_t>(k)] + tolerance)
            throw std::runtime_error(std::format("{}:{}: pixel ({}, {}) is r{} g{} b{}, expected r{} g{} b{} (+-{})", at.file_name(), at.line(), x, y,
                                                 got[0], got[1], got[2], want[0], want[1], want[2], tolerance));
}

// ---- Pasted payloads: single chunks written by the OpenEXR library (3.5) ----------------------------------------
// 16 x 16 HALF, PIZ: R = x / 16, G = y / 16, B = 0.25 or 0.75 in a checkerboard of 4 x 4 squares.
constexpr std::string_view kPiz16 =
    "800570070100000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000000000000000010000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
    "000000000100000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000001000000000000000000000000000000000000000000000000000000"
    "000000000100000000000000000000000000000000000000000000000000000000000000010000000000000000000000"
    "000000000000000000000000000000000000000001000000000000000000000000000000000000000000000000000000"
    "000000000100000000000000000000000000000001000000000000000000000000000000010000000000000000000000"
    "000000000100000000000000000000000000000001000000000000000000000000000000010000000000000000000000"
    "000000000100000000000000000000000000000001410200000000000000000100c3010000490300000000000007f001"
    "87ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffc6fc046f0400308701028417f0a05d82fe1409903fffdb6db6cf3cf3db6db6c7f8ff6db6db3cf3cf"
    "6db6db0ffffb6db6d9e79e7b6db6d8ff1fedb6db679e79edb6db60a514a1a514bffff6db6dbffff4b4b4b4bffff6db6d"
    "bffff4a2969452ffffdb6db6ffffd2d2d2d2ffffdb6db6ffff80";
// 12 x 8 FLOAT, PXR24: R = x / 16, G = y / 8 + 0.25, B = 0.75.
constexpr std::string_view kPxr24 =
    "785eb592310dc0300c0403c1104ca48da1148a211452a175ecfd102943ffa693f5d22d9ee3a3e0e484375c38e0dd5599"
    "991181eb98f09dd603177e6a71b3c4d04ab86068ad368ed605170c2df71f7273c3858dd60b57ce1c67";
// 12 x 8 HALF, B44 and B44A: flat 4 x 4 blocks, R = 0, 0.5, 1 by block column, G = 0, 0.5 by block row, B = 0.25.
constexpr std::string_view kB44Flat =
    "b400020820820820820820820820b400020820820820820820820820b400020820820820820820820820b40002082082"
    "0820820820820820b400020820820820820820820820b400020820820820820820820820800002082082082082082082"
    "082080000208208208208208208208208000020820820820820820820820b800020820820820820820820820b8000208"
    "20820820820820820820b8000208208208208208208208208000020820820820820820820820b8000208208208208208"
    "20820820bc000208208208208208208208208000020820820820820820820820b800020820820820820820820820bc00"
    "020820820820820820820820";
constexpr std::string_view kB44aFlat =
    "b400fcb400fcb400fcb400fcb400fcb400fc8000fc8000fc8000fcb800fcb800fcb800fc8000fcb800fcbc00fc8000fc"
    "b800fcbc00fc";
// 12 x 8 HALF, B44: R = x / 11, G = y / 7, B = 0.5 (lossy; the decoded values are those the library reads back).
constexpr std::string_view kB44Ramp =
    "b800020820820820820820820820b800020820820820820820820820b800020820820820820820820820b80002082082"
    "0820820820820820b800020820820820820820820820b80002082082082082082082082080db2788a182082082082082"
    "082080db2788a182082082082082082080db2788a1820820820820820820b890132cf2820820820820820820b890132c"
    "f2820820820820820820b890132cf2820820820820820820805d260820df7df78a28a2861861b5d7120820df7df7c71c"
    "71b2cb2cb9d00e0820e38e38df7df7df7df7805d260820df7df78a28a2861861b5d7120820df7df7c71c71b2cb2cb9d0"
    "0e0820e38e38df7df7df7df7";

// ---- Tests --------------------------------------------------------------------------------------------------------
EVE_TEST(raster_exr_scanline_compressions) {
    if (!available()) return;
    struct Case {
        Packing packing;
        const wchar_t* name;
    };
    for (const Case c : {Case{pNone, L"Uncompressed"}, Case{pRle, L"RLE"}, Case{pZips, L"ZIPS"}, Case{pZip, L"ZIP"}}) {
        within(std::format("compression {}", static_cast<int>(c.packing)), [&] {
            written = {};
            const auto file = exrOf({.w = 9, .h = 20, .compression = c.packing, .value = gradient});
            if (c.packing != pNone) CHECK(written.packed > 0);        // the compressed path is the one being read
            gradientIs(render(".exr", file), 9, 20);
            gradientIs(render(".exr", file, 64, true), 9, 20);
            const auto info = props(".exr", file);
            CHECK(info.width == 9 && info.height == 20 && info.channels == 3);
            CHECK(detail(info, L"Image format") == L"OpenEXR");
            CHECK(detail(info, L"Image compression") == c.name);
            CHECK(detail(info, L"Data window") == L"0, 0 - 8, 19");
            CHECK(detail(info, L"Display window") == L"0, 0 - 8, 19");
            CHECK(detail(info, L"Line order") == L"Increasing Y");
            CHECK(detail(info, L"Pixel types") == L"HALF");
            CHECK(detail(info, L"Channel list") == L"B, G, R");
            for (const wchar_t* absent : {L"Tile size", L"Mip levels", L"Pixel aspect ratio", L"Displayed layer", L"Image parts", L"Note"})
                CHECK(detail(info, absent) == L"<missing>");
        });
    }
}

EVE_TEST(raster_exr_chunks_that_compression_did_not_shrink_are_stored) {
    if (!available()) return;
    // A one pixel chunk is smaller raw than in any compressed form, so the writer (like OpenEXR) stores it as is.
    for (const Packing p : {pRle, pZips, pZip}) {
        within(std::format("compression {}", static_cast<int>(p)), [&] {
            written = {};
            const auto file = exrOf({.w = 1, .h = 1, .compression = p, .value = gradient});
            CHECK(written.stored == 1 && written.packed == 0);
            expect(render(".exr", file), 0, 0, Rgb{0, 0, shown(.5)});
        });
    }
    // PIZ, PXR24, B44 and B44A chunks are stored too (this writer has no such compressors): the header alone says how
    // to read them, and a chunk as large as its raw size is never compressed.
    for (const Packing p : {pPiz, pPxr24, pB44, pB44a}) {
        within(std::format("compression {}", static_cast<int>(p)), [&] {
            gradientIs(render(".exr", exrOf({.w = 9, .h = 20, .compression = p, .value = gradient})), 9, 20);
        });
    }
}

EVE_TEST(raster_exr_rle_runs_longer_than_one_count) {
    if (!available()) return;
    // 200 equal samples make runs of 400 bytes, more than the 127 that one RLE count can express.
    const Fill wide = [](const std::string&, int x, int, int) { return x < 200 ? .25f : fl((x - 200) % 9) / 8.f; };
    for (const Packing p : {pRle, pZips}) {
        within(std::format("compression {}", static_cast<int>(p)), [&] {
            written = {};
            const auto bm = render(".exr", exrOf({.w = 300, .h = 2, .compression = p, .value = wide}));
            CHECK(written.packed == 2);
            dims(bm, 300, 2);
            for (UINT y = 0; y < 2; ++y)
                for (UINT x = 0; x < 300; ++x) {
                    const unsigned v = shown(x < 200 ? .25 : ((x - 200) % 9) / 8.0);
                    pix(bm, x, y, v, v, v);
                }
        });
    }
}

EVE_TEST(raster_exr_pixel_types) {
    if (!available()) return;
    // UINT, HALF and FLOAT channels in one file: B counts 0 and 1, G is HALF, R is FLOAT.
    const Fill mixed = [](const std::string& c, int x, int y, int) { return c == "R" ? fl(x) / 4.f : c == "G" ? fl(y + 1) / 4.f : fl(x % 2); };
    for (const Packing p : {pNone, pRle, pZip}) {
        within(std::format("compression {}", static_cast<int>(p)), [&] {
            const auto file = exrOf({.w = 4, .h = 2, .channels = {{"B", kUint}, {"G", kHalf}, {"R", kFloat}}, .compression = p, .value = mixed});
            const auto bm = render(".exr", file);
            dims(bm, 4, 2);
            for (UINT y = 0; y < 2; ++y)
                for (UINT x = 0; x < 4; ++x) pix(bm, x, y, shown(x / 4.0), shown((y + 1) / 4.0), x % 2 ? 255 : 0);
            const auto info = props(".exr", file);
            CHECK(detail(info, L"Pixel types") == L"HALF, FLOAT, UINT");
            CHECK(detail(info, L"Channel list") == L"B, G, R");
            CHECK(info.channels == 3);
        });
    }
}

EVE_TEST(raster_exr_piz_payload_written_by_openexr) {
    if (!available()) return;
    const auto file = exrOf({.w = 16, .h = 16, .compression = pPiz, .payloads = {{0, fromHex(kPiz16)}}});
    const auto bm = render(".exr", file);
    dims(bm, 16, 16);
    for (UINT y = 0; y < 16; ++y)
        for (UINT x = 0; x < 16; ++x) pix(bm, x, y, shown(x / 16.0), shown(y / 16.0), shown((x / 4 + y / 4) % 2 == 0 ? .25 : .75));
    CHECK(detail(props(".exr", file), L"Image compression") == L"PIZ");
    // Damaged Huffman data and wavelet headers are reported, never decoded into garbage or looped over.
    for (const size_t at : {size_t{0}, size_t{2}, size_t{5}, size_t{560}, size_t{1070}}) {
        within(std::format("byte {}", at), [&] {
            auto damaged = Exr{.w = 16, .h = 16, .compression = pPiz, .payloads = {{0, fromHex(kPiz16)}}};
            damaged.payloads[0][at] = static_cast<std::byte>(0x5a);
            auto d = openEnglish(".exr", exrOf(damaged));
            (void)d.handler->render_thumbnail(d, 64);      // an error or a different picture, but no crash
        });
    }
}

EVE_TEST(raster_exr_pxr24_payload_written_by_openexr) {
    if (!available()) return;
    const auto file = exrOf({.w = 12, .h = 8, .channels = {{"B", kFloat}, {"G", kFloat}, {"R", kFloat}}, .compression = pPxr24, .payloads = {{0, fromHex(kPxr24)}}});
    const auto bm = render(".exr", file);
    dims(bm, 12, 8);
    for (UINT y = 0; y < 8; ++y)
        for (UINT x = 0; x < 12; ++x) pix(bm, x, y, shown(x / 16.0), shown(y / 8.0 + .25), shown(.75));
    const auto info = props(".exr", file);
    CHECK(detail(info, L"Image compression") == L"PXR24" && detail(info, L"Pixel types") == L"FLOAT");
}

EVE_TEST(raster_exr_b44_payloads_written_by_openexr) {
    if (!available()) return;
    const auto three = [](const Buffer& payload, Packing p) {
        return exrOf({.w = 12, .h = 8, .compression = p, .payloads = {{0, payload}}});
    };
    // Flat blocks (the 3 byte form of B44) are exact, in B44 and in B44A.
    for (const auto& [payload, packing, name] : {std::tuple{fromHex(kB44Flat), pB44, L"B44"}, std::tuple{fromHex(kB44aFlat), pB44a, L"B44A"}}) {
        within(std::format("{}", static_cast<int>(packing)), [&] {
            const auto file = three(payload, packing);
            const auto bm = render(".exr", file);
            dims(bm, 12, 8);
            const double r[]{0, .5, 1}, g[]{0, .5};
            for (UINT y = 0; y < 8; ++y)
                for (UINT x = 0; x < 12; ++x) pix(bm, x, y, shown(r[x / 4]), shown(g[y / 4]), shown(.25));
            CHECK(detail(props(".exr", file), L"Image compression") == name);
        });
    }
    // Lossy blocks: the 14 byte form. The corners and two inner pixels match what the library itself reads back.
    const auto bm = render(".exr", three(fromHex(kB44Ramp), pB44));
    struct Probe {
        UINT x, y;
        double r, g, b;
    };
    for (const Probe& p : {Probe{0, 0, 5.54323196e-06, 1.30534172e-05, .5}, Probe{11, 0, 1, 1.30534172e-05, .5}, Probe{0, 7, 5.54323196e-06, 1, .5},
                           Probe{11, 7, 1, 1, .5}, Probe{5, 3, 0.454833984, 0.428466797, .5}, Probe{6, 4, 0.542480469, 0.5703125, .5}})
        closeTo(bm, p.x, p.y, Rgb{shown(p.r), shown(p.g), shown(p.b)}, 1);
}

EVE_TEST(raster_exr_tone_mapping_rules) {
    if (!available()) return;
    // Up to a 99.5th percentile of 4 white is 1.0: negative values are black and highlights clip.
    grays(render(".exr", grayImage({-1.f, 0.f, .5f, 2.f})), {0, 0, 188, 255});
    // Above it everything is divided by the percentile (8 here: the third of four values).
    grays(render(".exr", grayImage({0.f, 2.f, 8.f, 32.f})), {0, 137, 255, 255});
    grays(render(".exr", grayImage({16.f, 16.f, 16.f, 16.f})), {255, 255, 255, 255});
    // The threshold itself: with a percentile of exactly 4 the values stay as they are, with 4.5 they are divided by it.
    grays(render(".exr", grayImage({1.f, 1.f, 4.f, 4.f})), {255, 255, 255, 255});
    const auto scaled = render(".exr", grayImage({1.f, 1.f, 4.5f, 4.5f}));
    closeTo(scaled, 0, 0, Rgb{shown(1 / 4.5), shown(1 / 4.5), shown(1 / 4.5)}, 1);
    closeTo(scaled, 1, 0, Rgb{shown(1 / 4.5), shown(1 / 4.5), shown(1 / 4.5)}, 1);
    pix(scaled, 2, 0, 255, 255, 255);
    // The same rule applies to UINT samples, which are linear values as well.
    grays(render(".exr", grayImage({0.f, 4.f, 8.f, 16.f}, kUint)), {0, 188, 255, 255});
    // NaN is black, infinities saturate and do not take the exposure along.
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    grays(render(".exr", grayImage({nan, inf, -inf, .5f})), {0, 255, 0, 188});
    // A gray level of 0.5 is what the tests above rely on: it is the same in HALF and FLOAT.
    for (const uint32_t type : {kHalf, kFloat}) grays(render(".exr", grayImage({.5f, .5f}, type)), {188, 188});
    // The percentile ignores a lone hot pixel among 200 (1 in 200 is the 99.5th percentile)...
    std::vector<float> spark(200, .5f);
    spark[77] = 1000.f;
    const auto lone = render(".exr", grayImage(spark));
    dims(lone, 200, 1);
    pix(lone, 0, 0, 188, 188, 188);
    pix(lone, 77, 0, 255, 255, 255);
    // ... but two of them make the picture scale down to keep them in range.
    spark[150] = 1000.f;
    const auto pair = render(".exr", grayImage(spark));
    closeTo(pair, 0, 0, Rgb{shown(.0005), shown(.0005), shown(.0005)}, 1);
    pix(pair, 77, 0, 255, 255, 255);
}

EVE_TEST(raster_exr_alpha_is_premultiplied_in_the_file) {
    if (!available()) return;
    // {r, g, b, a} in the file: colours are already multiplied by the alpha.
    const auto file = exrOf({.w = 4, .h = 1, .channels = {{"A"}, {"B"}, {"G"}, {"R"}},
                             .value = pixelsOf({{.5f, 0.f, 0.f, .5f}, {.7f, .7f, .7f, 0.f}, {.25f, .5f, 1.f, 1.f}, {.125f, .125f, .125f, .25f}}, 4)});
    const auto bm = render(".exr", file);
    pix(bm, 0, 0, 128, 0, 0, 128);          // a half transparent full red
    pix(bm, 1, 0, 0, 0, 0, 0);              // nothing shows through alpha 0
    pix(bm, 2, 0, 137, 188, 255, 255);
    pix(bm, 3, 0, 47, 47, 47, 64);          // gray 0.5 at a quarter opacity
    const auto info = props(".exr", file);
    CHECK(info.channels == 4 && detail(info, L"Channel list") == L"A, B, G, R");
    // Luminance with alpha: the second pixel is 0.25 at half opacity in the file, so 0.5 at half opacity on screen.
    const auto grayAlpha = exrOf({.w = 2, .h = 1, .channels = {{"A"}, {"Y"}}, .value = pixelsOf({{.5f, 0.f, 0.f, 1.f}, {.25f, 0.f, 0.f, .5f}}, 2)});
    const auto ga = render(".exr", grayAlpha);
    pix(ga, 0, 0, 188, 188, 188, 255);
    pix(ga, 1, 0, 94, 94, 94, 128);
    CHECK(props(".exr", grayAlpha).channels == 2);
}

EVE_TEST(raster_exr_an_alpha_channel_that_is_zero_everywhere_is_ignored) {
    if (!available()) return;
    // Renderers that declare A and never fill it: the picture is shown opaque instead of vanishing.
    const std::vector<Chan> channels{{"A"}, {"B"}, {"G"}, {"R"}};
    const auto empty = exrOf({.w = 2, .h = 1, .channels = channels, .value = pixelsOf({{.5f, 0.f, 0.f, 0.f}, {.25f, .5f, 1.f, 0.f}}, 2)});
    const auto bm = render(".exr", empty);
    pix(bm, 0, 0, 188, 0, 0, 255);
    pix(bm, 1, 0, 137, 188, 255, 255);
    // Nothing at all is still nothing.
    pix(render(".exr", exrOf({.w = 2, .h = 1, .channels = channels, .value = pixelsOf({{0.f, 0.f, 0.f, 0.f}, {0.f, 0.f, 0.f, 0.f}}, 2)})), 1, 0, 0, 0, 0, 0);
    // As soon as one pixel has an alpha the channel counts: the others are transparent.
    const auto partly = render(".exr", exrOf({.w = 2, .h = 1, .channels = channels, .value = pixelsOf({{.5f, .5f, .5f, 0.f}, {.5f, .5f, .5f, .5f}}, 2)}));
    pix(partly, 0, 0, 0, 0, 0, 0);
    pix(partly, 1, 0, 128, 128, 128, 128);
    // Also when the picture is decoded at a reduced size.
    const auto large = exrOf({.w = 64, .h = 64, .channels = channels, .value = pixelsOf(std::vector<std::array<float, 4>>(64 * 64, {.5f, .5f, .5f, 0.f}), 64)});
    pix(render(".exr", large, 16), 3, 3, 188, 188, 188, 255);
}

EVE_TEST(raster_exr_channel_selection) {
    if (!available()) return;
    const auto row = pixelsOf({{.5f, .25f, 0.f, 1.f}, {.25f, .5f, 0.f, 1.f}}, 2);
    // Y alone, or R alone, is a gray picture of one channel.
    for (const char* name : {"Y", "R"}) {
        const auto file = exrOf({.w = 2, .h = 1, .channels = {{name}}, .value = row});
        within(name, [&] {
            grays(render(".exr", file), {188, 137});
            CHECK(props(".exr", file).channels == 1);
        });
    }
    // R and G without B: the first colour channel is shown.
    grays(render(".exr", exrOf({.w = 2, .h = 1, .channels = {{"G"}, {"R"}}, .value = row})), {188, 137});
    // Luminance/chroma files keep their luminance; the chroma channels are subsampled 2 x 2 (5 x 4 pixels: 3 x 2 samples).
    const Fill luminance = [](const std::string& c, int x, int, int) { return c == "Y" ? fl(x) / 8.f : .1f; };
    const auto yc = exrOf({.w = 5, .h = 4, .channels = {{"BY", kHalf, 2, 2}, {"RY", kHalf, 2, 2}, {"Y"}}, .value = luminance});
    const auto ybm = render(".exr", yc);
    dims(ybm, 5, 4);
    for (UINT y = 0; y < 4; ++y)
        for (UINT x = 0; x < 5; ++x) {
            const unsigned v = shown(x / 8.0);
            pix(ybm, x, y, v, v, v);
        }
    const auto yinfo = props(".exr", yc);
    CHECK(yinfo.channels == 1 && detail(yinfo, L"Channel list") == L"BY, RY, Y");
    // Depth and other non colour channels are shown as gray, skipping the alpha.
    grays(render(".exr", exrOf({.w = 2, .h = 1, .channels = {{"Z", kFloat}}, .value = row})), {188, 137});
    grays(render(".exr", exrOf({.w = 2, .h = 1, .channels = {{"A"}, {"Z", kFloat}}, .value = pixelsOf({{.5f, 0.f, 0.f, .25f}, {.25f, 0.f, 0.f, .25f}}, 2)})), {188, 137});
    // Nothing that is not subsampled: an information card, not an error.
    const auto chroma = exrOf({.w = 4, .h = 2, .channels = {{"BY", kHalf, 2, 2}, {"RY", kHalf, 2, 2}}});
    validate(render(".exr", chroma, 128), 128);
    const auto cinfo = props(".exr", chroma);
    CHECK(detail(cinfo, L"Note") == L"No displayable channels" && cinfo.width == 4 && cinfo.height == 2);
}

EVE_TEST(raster_exr_layers) {
    if (!available()) return;
    const Fill named = [](const std::string& c, int, int, int) { return c.starts_with("beauty") ? .5f : c.starts_with("diffuse") ? .25f : .125f; };
    // Without a base layer the first layer by name is shown, and the row says which.
    const auto layers = exrOf({.channels = {{"beauty.B"}, {"beauty.G"}, {"beauty.R"}, {"diffuse.B"}, {"diffuse.G"}, {"diffuse.R"}}, .value = named});
    expect(render(".exr", layers), 0, 0, Rgb{188, 188, 188});
    const auto info = props(".exr", layers);
    CHECK(detail(info, L"Displayed layer") == L"beauty" && info.channels == 3);
    // A plain R, G, B beats every layer, and the alpha of the chosen layer is used.
    const auto base = exrOf({.channels = {{"B"}, {"G"}, {"R"}, {"beauty.B"}, {"beauty.G"}, {"beauty.R"}}, .value = named});
    expect(render(".exr", base), 0, 0, Rgb{99, 99, 99});
    CHECK(detail(props(".exr", base), L"Displayed layer") == L"<missing>");
    const auto withAlpha = exrOf({.channels = {{"left.A"}, {"left.B"}, {"left.G"}, {"left.R"}}, .value = named});
    const auto alpha = props(".exr", withAlpha);
    CHECK(alpha.channels == 4 && detail(alpha, L"Displayed layer") == L"left");
    // Channel names are not case sensitive.
    expect(render(".exr", exrOf({.channels = {{"b"}, {"g"}, {"r"}}, .value = named})), 0, 0, Rgb{99, 99, 99});
}

EVE_TEST(raster_exr_windows) {
    if (!available()) return;
    // The data window may start anywhere: only its size matters for the picture.
    const auto shifted = exrOf({.x0 = -3, .y0 = 5, .w = 6, .h = 4, .compression = pZip, .display = std::array<int, 4>{0, 0, 15, 15}, .value = gradient});
    gradientIs(render(".exr", shifted), 6, 4);
    const auto info = props(".exr", shifted);
    CHECK(info.width == 6 && info.height == 4);
    CHECK(detail(info, L"Data window") == L"-3, 5 - 2, 8");
    CHECK(detail(info, L"Display window") == L"0, 0 - 15, 15");
    // An inverted display window falls back on the data window.
    const auto inverted = props(".exr", exrOf({.x0 = 2, .y0 = 2, .w = 3, .h = 3, .display = std::array<int, 4>{5, 5, 0, 0}, .value = gradient}));
    CHECK(detail(inverted, L"Display window") == L"2, 2 - 4, 4");
    // Subsampled channels are sampled where the absolute coordinate is a multiple of the step.
    const Fill luminance = [](const std::string& c, int x, int, int) { return c == "Y" ? fl(x) / 8.f : .3f; };
    const auto odd = exrOf({.x0 = 1, .y0 = 1, .w = 4, .h = 3, .channels = {{"BY", kHalf, 2, 2}, {"RY", kHalf, 2, 2}, {"Y"}}, .compression = pZip, .value = luminance});
    const auto bm = render(".exr", odd);
    dims(bm, 4, 3);
    for (UINT x = 0; x < 4; ++x) expect(bm, x, 2, Rgb{shown(x / 8.0), shown(x / 8.0), shown(x / 8.0)});
}

EVE_TEST(raster_exr_decreasing_line_order) {
    if (!available()) return;
    for (const Packing p : {pNone, pZip}) {
        for (const bool fileOrder : {false, true}) {
            within(std::format("compression {}, table in file order {}", static_cast<int>(p), fileOrder), [&] {
                const auto file = exrOf({.w = 9, .h = 20, .compression = p, .lineOrder = 1, .value = gradient, .tableInFileOrder = fileOrder});
                gradientIs(render(".exr", file), 9, 20);
                CHECK(detail(props(".exr", file), L"Line order") == L"Decreasing Y");
            });
        }
    }
    CHECK(detail(props(".exr", exrOf({.lineOrder = 2, .value = gradient})), L"Line order") == L"Random Y");
}

EVE_TEST(raster_exr_tiles) {
    if (!available()) return;
    struct Case {
        Packing packing;
        int tileW, tileH;
    };
    // 10 x 7 pixels: 4 x 4 tiles leave partial tiles at the right (2 wide) and the bottom (3 high).
    for (const Case c : {Case{pNone, 4, 4}, Case{pRle, 4, 4}, Case{pZips, 3, 5}, Case{pZip, 16, 16}, Case{pZip, 1, 1}}) {
        within(std::format("compression {}, tiles {} x {}", static_cast<int>(c.packing), c.tileW, c.tileH), [&] {
            const auto file = exrOf({.w = 10, .h = 7, .compression = c.packing, .tiled = true, .tileW = c.tileW, .tileH = c.tileH, .value = gradient});
            gradientIs(render(".exr", file), 10, 7);
            const auto info = props(".exr", file);
            CHECK(detail(info, L"Tile size") == std::format(L"{} x {}", c.tileW, c.tileH));
            CHECK(detail(info, L"Mip levels") == L"<missing>");
            CHECK(info.width == 10 && info.height == 7);
        });
    }
}

EVE_TEST(raster_exr_mip_levels_are_chosen_by_size) {
    if (!available()) return;
    // Level l is filled with 0.5^(l + 1): 188, 137, 99, 71...
    const Fill byLevel = [](const std::string&, int, int, int level) { return std::ldexp(1.f, -(level + 1)); };
    const auto file = exrOf({.w = 32, .h = 32, .compression = pZip, .tiled = true, .tileW = 16, .tileH = 16, .levels = 1, .value = byLevel});
    dims(render(".exr", file, 512), 32, 32);
    expect(render(".exr", file, 512), 31, 31, Rgb{188, 188, 188});      // the full size while it fits
    expect(render(".exr", file, 32), 0, 0, Rgb{188, 188, 188});
    const auto tiny = render(".exr", file, 16);                           // the 16 x 16 level is enough for 16 pixels
    dims(tiny, 16, 16);
    expect(tiny, 0, 0, Rgb{137, 137, 137});
    expect(tiny, 15, 15, Rgb{137, 137, 137});
    expect(render(".exr", file, 16, true), 8, 8, Rgb{137, 137, 137});
    const auto info = props(".exr", file);
    CHECK(info.width == 32 && info.height == 32);                         // the properties describe the file, not the level
    CHECK(detail(info, L"Mip levels") == L"6" && detail(info, L"Tile size") == L"16 x 16");
    // Not square: 40 x 8 has levels 40x8, 20x4, 10x2, 5x1, 2x1, 1x1.
    const auto wide = exrOf({.w = 40, .h = 8, .tiled = true, .tileW = 16, .tileH = 16, .levels = 1, .value = byLevel});
    const auto level1 = render(".exr", wide, 20);
    dims(level1, 20, 4);
    expect(level1, 19, 3, Rgb{137, 137, 137});
    CHECK(detail(props(".exr", wide), L"Mip levels") == L"6");
    expect(render(".exr", wide, 512), 39, 7, Rgb{188, 188, 188});
}

EVE_TEST(raster_exr_mip_levels_rounded_up) {
    if (!available()) return;
    const Fill byLevel = [](const std::string&, int, int, int level) { return std::ldexp(1.f, -(level + 1)); };
    // 33 x 33: rounding down gives 33, 16, 8...; rounding up gives 33, 17, 9... and one more level.
    const auto down = exrOf({.w = 33, .h = 33, .tiled = true, .tileW = 16, .tileH = 16, .levels = 1, .rounding = 0, .value = byLevel});
    const auto up = exrOf({.w = 33, .h = 33, .tiled = true, .tileW = 16, .tileH = 16, .levels = 1, .rounding = 1, .value = byLevel});
    CHECK(detail(props(".exr", down), L"Mip levels") == L"6" && detail(props(".exr", up), L"Mip levels") == L"7");
    const auto fromDown = render(".exr", down, 17), fromUp = render(".exr", up, 17);
    dims(fromDown, 17, 17);
    dims(fromUp, 17, 17);
    expect(fromDown, 5, 5, Rgb{188, 188, 188});          // level 1 is 16 wide: too small for 17 pixels, level 0 is shown
    expect(fromUp, 5, 5, Rgb{137, 137, 137});            // level 1 is 17 wide: exactly enough
}

EVE_TEST(raster_exr_multipart_files) {
    if (!available()) return;
    const Exr deep{.w = 4, .h = 4, .deep = true, .name = "deep"};
    const Exr scan{.w = 9, .h = 20, .compression = pZip, .name = "beauty", .value = gradient};
    const Exr tiles{.w = 10, .h = 7, .compression = pZips, .tiled = true, .tileW = 4, .tileH = 4, .name = "tiles", .value = gradient};
    // The first part that is not deep is shown, wherever it sits; its chunks are found after those of the earlier parts.
    const auto third = exrParts({deep, scan, tiles}, true);
    gradientIs(render(".exr", third), 9, 20);
    const auto info = props(".exr", third);
    CHECK(info.width == 9 && info.height == 20 && detail(info, L"Image parts") == L"3");
    gradientIs(render(".exr", exrParts({tiles, scan}, true)), 10, 7);
    gradientIs(render(".exr", exrParts({scan}, true)), 9, 20);
    const auto second = exrParts({tiles, deep}, true);
    CHECK(detail(props(".exr", second), L"Tile size") == L"4 x 4");
    // Only deep parts: a card.
    const auto onlyDeep = exrParts({deep, deep}, true);
    validate(render(".exr", onlyDeep, 128), 128);
    CHECK(detail(props(".exr", onlyDeep), L"Note") == L"Deep images are not supported");
    // Every chunk starts with the number of its part: a wrong one is damage.
    size_t tableAt = 0;
    auto damaged = exrParts({scan}, true, &tableAt);
    uint64_t first = 0;
    for (size_t i = 8; i-- > 0;) first = first << 8 | static_cast<uint8_t>(damaged[tableAt + i]);
    put(damaged, static_cast<size_t>(first), 7);
    CHECK(renderError(".exr", damaged) == "Invalid image data");
    // Parts need a type: without one the header is not valid.
    auto untyped = exrParts({scan}, true);
    const std::string_view text(reinterpret_cast<const char*>(untyped.data()), untyped.size());
    const size_t type = text.find(std::string_view("type\0string", 11));
    CHECK(type != std::string_view::npos);
    untyped[type + 2] = static_cast<std::byte>('x');
    CHECK(propertiesError(".exr", untyped) == "Invalid image header");
}

EVE_TEST(raster_exr_deep_images_become_cards) {
    if (!available()) return;
    // Deep by the version field of a single part file, and deep by the part type.
    const auto byVersion = exrOf({.w = 16, .h = 8, .compression = pZips, .deep = true});
    const auto byType = exrOf({.w = 16, .h = 8, .extra = textAttribute("type", "deepscanline")});
    for (const Buffer* file : {&byVersion, &byType}) {
        const auto card = render(".exr", *file, 200);
        validate(card, 200);
        validate(render(".exr", *file, 400, true), 400);
        const auto info = props(".exr", *file);
        CHECK(info.width == 16 && info.height == 8);
        CHECK(detail(info, L"Note") == L"Deep images are not supported");
        CHECK(detail(info, L"Data window") == L"0, 0 - 15, 7");
    }
}

EVE_TEST(raster_exr_unsupported_compressions_become_cards) {
    if (!available()) return;
    struct Case {
        int id;
        const wchar_t* name;
    };
    for (const Case c : {Case{8, L"DWAA"}, Case{9, L"DWAB"}, Case{10, L"HTJ2K (256 lines)"}, Case{11, L"HTJ2K (32 lines)"}, Case{12, L"HTJ2K (lossy)"},
                         Case{13, L"ZSTD"}, Case{200, L"Unknown"}}) {
        within(std::format("compression {}", c.id), [&] {
            const auto file = exrOf({.w = 8, .h = 8, .compression = c.id});
            validate(render(".exr", file, 128), 128);
            const auto info = props(".exr", file);
            CHECK(detail(info, L"Image compression") == c.name);
            CHECK(detail(info, L"Note") == L"Compression not supported here");
            CHECK(info.width == 8 && info.height == 8 && info.channels == 3);
        });
    }
}

EVE_TEST(raster_exr_limits) {
    if (!available()) return;
    // A data window beyond 2^20 pixels, or an empty one, is refused before anything is allocated or read.
    for (const Exr& bomb : {Exr{.w = (1 << 20) + 1, .h = 2, .headerOnly = true}, Exr{.w = 2, .h = (1 << 20) + 1, .headerOnly = true},
                            Exr{.w = 0, .h = 4, .headerOnly = true}}) {
        const auto file = exrOf(bomb);
        CHECK(propertiesError(".exr", file) == "Image dimensions are out of range");
        CHECK(renderError(".exr", file) == "Image dimensions are out of range");
    }
    // A plausible but huge picture whose chunks are not in the file: the reduced decoder looks for a few of them and
    // reports the truncation; it neither allocates 400 megapixels nor loops over them.
    const auto huge = exrOf({.w = 20000, .h = 20000, .compression = pZip, .headerOnly = true});
    const auto start = std::chrono::steady_clock::now();
    CHECK(renderError(".exr", huge) == "Image data is truncated");
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
    const auto info = props(".exr", huge);
    CHECK(info.width == 20000 && info.height == 20000);
    // A million by a million pixels in tiles of one pixel would need a terabyte of offsets: the file gets a card.
    const auto tiny = exrOf({.w = 1000000, .h = 1000000, .tiled = true, .tileW = 1, .tileH = 1, .headerOnly = true});
    CHECK(props(".exr", tiny).width == 1000000);
    auto d = openEnglish(".exr", tiny);
    const auto cardStart = std::chrono::steady_clock::now();
    validate(take(d.handler->render_thumbnail(d, 128)), 128);
    CHECK(std::chrono::steady_clock::now() - cardStart < std::chrono::seconds(3));
    // A chunk that claims more data than any block can hold.
    size_t tableAt = 0;
    auto claims = exrOf({.w = 9, .h = 20, .compression = pZip, .value = gradient}, &tableAt);
    uint64_t first = 0;
    for (size_t i = 8; i-- > 0;) first = first << 8 | static_cast<uint8_t>(claims[tableAt + i]);
    put(claims, static_cast<size_t>(first) + 4, 0x7fffffffu);
    CHECK(renderError(".exr", claims) == "Image dimensions are out of range");
}

EVE_TEST(raster_exr_hostile_headers) {
    if (!available()) return;
    // Each header is in order up to one absurd field, and is answered with a message.
    const auto refused = [](Exr image, const char* message) {
        image.headerOnly = true;
        within(message, [&] {
            const auto file = exrOf(image);
            CHECK(propertiesError(".exr", file) == message);
            CHECK(renderError(".exr", file) == message);
        });
    };
    const auto attribute = [](std::string name, uint64_t size) { return Out().str(name).u8(0).str("int").u8(0).le(size, 4).done(); };
    Out junk;
    for (int i = 0; i < 5000; ++i) junk.raw(attributeBytes(std::format("a{}", i), "int", Out().le(0, 4).b));
    refused({.extra = junk.done()}, "Invalid image header");                              // more attributes than any file has
    refused({.extra = attribute(std::string(300, 'n'), 4)}, "Invalid image header");      // a name without end
    refused({.extra = attribute("size", 0xffffffffu)}, "Invalid image header");           // a negative size
    refused({.extra = attribute("size", 0x7fffffffu)}, "Image data is truncated");        // a size beyond the file
    std::vector<Chan> many;
    for (int i = 0; i < 1100; ++i) many.push_back({std::format("C{:04}", i)});
    refused({.channels = many}, "Invalid image header");
    refused({.channels = {{"B", 3}}}, "Unsupported image variant");                       // a fourth pixel type
    refused({.channels = {{"Y", kHalf, 0, 1}}}, "Invalid image header");                  // a sampling of zero
    refused({.tiled = true, .tileW = 0}, "Unsupported image variant");
    refused({.tiled = true, .tileW = 70000}, "Unsupported image variant");
    refused({.tiled = true, .tileW = 4096, .tileH = 4096}, "Unsupported image variant");  // 16 Mi pixels per tile
    refused({.tiled = true, .levels = 3}, "Unsupported image variant");
}

EVE_TEST(raster_exr_truncated_files) {
    if (!available()) return;
    size_t tableAt = 0;
    const auto whole = exrOf({.w = 9, .h = 20, .compression = pZip, .value = gradient}, &tableAt);
    const auto cut = [&](size_t n) { return Buffer(whole.begin(), whole.begin() + static_cast<ptrdiff_t>(n)); };
    // In the middle of the header nothing is known.
    for (const size_t n : {size_t{12}, size_t{40}, tableAt - 1}) {
        const auto file = cut(n);
        within(std::format("{} bytes", n), [&] {
            CHECK(propertiesError(".exr", file) == "Image data is truncated");
            CHECK(renderError(".exr", file) == "Image data is truncated");
        });
    }
    // After the header the properties are there, the pixels are not.
    for (const size_t n : {tableAt, tableAt + 8, tableAt + 16, whole.size() - 1}) {
        const auto file = cut(n);
        within(std::format("{} bytes", n), [&] {
            CHECK(props(".exr", file).width == 9);
            CHECK(renderError(".exr", file) == "Image data is truncated");
        });
    }
    CHECK(opens(".exr", whole));
}

EVE_TEST(raster_exr_content_is_checked) {
    if (!available()) return;
    const auto good = exrOf({.w = 4, .h = 4, .value = gradient});
    CHECK(opens(".exr", good));
    auto version = good;
    for (const uint64_t v : {1u, 3u, 0u}) {
        put(version, 4, v);
        CHECK(!opens(".exr", version));
    }
    put(version, 4, 2 | 0x400);                  // long names, a flag like any other
    CHECK(opens(".exr", version));
    auto magic = good;
    magic[0] = static_cast<std::byte>('X');
    CHECK(!opens(".exr", magic));
    CHECK(!opens(".exr", octets({0x76, 0x2f, 0x31, 0x01})));
    CHECK(!opens(".exr", solidPng(4, 4, 0x336699)));
    CHECK(!opens(".exr", buffer("v/1\x01 not an exr")));
    CHECK(!opens(".exr", octets({0xab, 'K', 'T', 'X', ' ', '2', '0', 0xbb, '\r', '\n', 0x1a, '\n', 0, 0, 0, 0})));
    // The header must name the essentials: channels, compression and the data window.
    for (const char* missing : {"channels", "compression", "dataWindow"}) {
        auto broken = good;
        const std::string_view text(reinterpret_cast<const char*>(broken.data()), broken.size());
        const size_t at = text.find(missing);
        CHECK(at != std::string_view::npos);
        broken[at] = static_cast<std::byte>('#');
        within(missing, [&] { CHECK(propertiesError(".exr", broken) == "Invalid image header"); });
    }
}

EVE_TEST(raster_exr_french_labels) {
    if (!available()) return;
    const auto file = exrOf({.w = 9, .h = 20, .compression = pNone, .lineOrder = 1, .extra = textAttribute("comments", "bonjour"), .value = gradient});
    const auto info = propsFrench(".exr", file);
    CHECK(detail(info, L"Format d\u2019image") == L"OpenEXR");
    CHECK(detail(info, L"Compression de l\u2019image") == L"Non compress\u00e9e");
    CHECK(detail(info, L"Fen\u00eatre de donn\u00e9es") == L"0, 0 - 8, 19");
    CHECK(detail(info, L"Fen\u00eatre d\u2019affichage") == L"0, 0 - 8, 19");
    CHECK(detail(info, L"Ordre des lignes") == L"Y d\u00e9croissant");
    CHECK(detail(info, L"Types de pixel") == L"HALF");
    CHECK(detail(info, L"Liste des canaux") == L"B, G, R");
    CHECK(detail(info, L"Commentaires de l\u2019image") == L"bonjour");
    const auto tiled = propsFrench(".exr", exrOf({.w = 32, .h = 32, .tiled = true, .tileW = 16, .tileH = 16, .levels = 1, .value = gradient}));
    CHECK(detail(tiled, L"Taille des tuiles") == L"16 x 16" && detail(tiled, L"Niveaux de mipmap") == L"6");
    const auto deep = propsFrench(".exr", exrOf({.w = 4, .h = 4, .deep = true}));
    CHECK(detail(deep, L"Remarque") == L"Les images profondes (deep) ne sont pas prises en charge");
    const auto layered = propsFrench(".exr", exrOf({.channels = {{"beauty.B"}, {"beauty.G"}, {"beauty.R"}}}));
    CHECK(detail(layered, L"Calque affich\u00e9") == L"beauty");
    const auto parts = propsFrench(".exr", exrParts({{.name = "a"}, {.name = "b"}}, true));
    CHECK(detail(parts, L"Parties de l\u2019image") == L"2");
    const auto unsupported = propsFrench(".exr", exrOf({.w = 8, .h = 8, .compression = 8}));
    CHECK(detail(unsupported, L"Remarque") == L"Compression non prise en charge ici");
    const auto none = propsFrench(".exr", exrOf({.w = 4, .h = 2, .channels = {{"BY", kHalf, 2, 2}}}));
    CHECK(detail(none, L"Remarque") == L"Aucun canal affichable");
    // The card itself is drawn in French without failing.
    auto d = openFrench(".exr", exrOf({.w = 4, .h = 4, .deep = true}));
    validate(take(d.handler->render_thumbnail(d, 200)), 200);
}

EVE_TEST(raster_exr_header_rows) {
    if (!available()) return;
    const auto extra = join({textAttribute("comments", "Rendered by a test"),
                             attributeBytes("chromaticities", "chromaticities", floats({.64f, .33f, .3f, .6f, .15f, .06f, .3127f, .329f}))});
    const auto info = props(".exr", exrOf({.aspect = 2.f, .extra = extra, .value = gradient}));
    CHECK(detail(info, L"Pixel aspect ratio") == L"2");
    CHECK(detail(info, L"Image comments") == L"Rendered by a test");
    CHECK(detail(info, L"Chromaticities") == L"R 0.64, 0.33; G 0.3, 0.6; B 0.15, 0.06; W 0.3127, 0.329");
    CHECK(detail(props(".exr", exrOf({.aspect = .5f})), L"Pixel aspect ratio") == L"0.5");
    CHECK(detail(props(".exr", exrOf({})), L"Pixel aspect ratio") == L"<missing>");
    // Channel lists are cut after 16 names.
    std::vector<Chan> many;
    std::wstring expected;
    for (int i = 0; i < 20; ++i) {
        many.push_back({std::format("C{:02}", i)});
        if (i < 16) expected += (i ? L", " : L"") + std::format(L"C{:02}", i);
    }
    const auto listing = props(".exr", exrOf({.w = 2, .h = 2, .channels = many}));
    CHECK(detail(listing, L"Channel list") == expected + L", ...");
    // A comment longer than the registry's 64 KiB prefix: the header is read on from the stream.
    const auto big = exrOf({.w = 4, .h = 4, .extra = textAttribute("comments", std::string(100000, 'x')), .value = gradient});
    CHECK(big.size() > 100000);
    const auto bigInfo = props(".exr", big);
    CHECK(bigInfo.width == 4 && detail(bigInfo, L"Image comments") == std::wstring(1024, L'x'));
    gradientIs(render(".exr", big), 4, 4);
}

EVE_TEST(raster_exr_pixels_beyond_the_first_64_kib) {
    if (!available()) return;
    // 160 x 100 x 6 bytes: the chunks are read from the stream, not from the prefix the registry hands over.
    const Fill pattern = [](const std::string& c, int x, int y, int) {
        return c == "R" ? fl(x % 16) / 16.f : c == "G" ? fl(y % 16) / 16.f : ((x / 16 + y / 16) % 2 ? .75f : .25f);
    };
    for (const Packing p : {pNone, pZip}) {
        within(std::format("compression {}", static_cast<int>(p)), [&] {
            const auto file = exrOf({.w = 160, .h = 100, .compression = p, .value = pattern});
            if (p == pNone) CHECK(file.size() > 96000);
            const auto bm = render(".exr", file);
            dims(bm, 160, 100);
            for (UINT y = 0; y < 100; ++y)
                for (UINT x = 0; x < 160; ++x) pix(bm, x, y, shown((x % 16) / 16.0), shown((y % 16) / 16.0), shown(((x / 16 + y / 16) % 2) ? .75 : .25));
        });
    }
}

EVE_TEST(raster_exr_reduced_decoding) {
    if (!available()) return;
    // The left half is 0.25, the right half 1.0: a 64 pixel thumbnail of a 512 x 128 picture is built from a lattice of samples.
    const Fill halves = [](const std::string&, int x, int, int) { return x < 256 ? .25f : 1.f; };
    const auto file = exrOf({.w = 512, .h = 128, .compression = pZip, .value = halves});
    const auto reduced = render(".exr", file, 64);
    dims(reduced, 64, 16);
    for (UINT y = 0; y < 16; ++y)
        for (UINT x = 0; x < 64; ++x) expect(reduced, x, y, x < 32 ? Rgb{137, 137, 137} : kWhite);
    // A thumbnail needs only the lines of its lattice: the table entries of the others may be garbage.
    size_t tableAt = 0;
    auto sparse = exrOf({.w = 512, .h = 128, .value = halves}, &tableAt);
    for (size_t y = 0; y < 128; ++y)
        if (y % 4 != 0) put(sparse, tableAt + y * 8, 1, 8);
    const auto thumb = render(".exr", sparse, 32);
    dims(thumb, 32, 8);
    expect(thumb, 0, 0, Rgb{137, 137, 137});
    expect(thumb, 31, 7, kWhite);
    // The full size needs them all.
    auto d = openEnglish(".exr", sparse);
    CHECK(!d.handler->render_thumbnail(d, 512));
    // The properties always describe the file.
    const auto info = props(".exr", file);
    CHECK(info.width == 512 && info.height == 128);
}

EVE_TEST(raster_exr_fuzz) {
    if (!available()) return;
    const Fill byLevel = [](const std::string&, int, int, int level) { return std::ldexp(1.f, -(level + 1)); };
    const std::pair<const char*, Buffer> samples[]{
        {"none", exrOf({.w = 9, .h = 20, .value = gradient})},
        {"rle", exrOf({.w = 9, .h = 20, .compression = pRle, .value = gradient})},
        {"zips", exrOf({.w = 9, .h = 20, .compression = pZips, .value = gradient})},
        {"zip", exrOf({.w = 9, .h = 20, .compression = pZip, .value = gradient})},
        {"decreasing", exrOf({.w = 9, .h = 20, .compression = pZip, .lineOrder = 1, .value = gradient})},
        {"tiles", exrOf({.w = 10, .h = 7, .compression = pZip, .tiled = true, .tileW = 4, .tileH = 4, .value = gradient})},
        {"mips", exrOf({.w = 32, .h = 32, .compression = pZip, .tiled = true, .tileW = 16, .tileH = 16, .levels = 1, .value = byLevel})},
        {"subsampled", exrOf({.w = 5, .h = 4, .channels = {{"BY", kHalf, 2, 2}, {"RY", kHalf, 2, 2}, {"Y"}}, .compression = pZip, .value = gradient})},
        {"multipart", exrParts({Exr{.w = 4, .h = 4, .deep = true, .name = "d"}, Exr{.w = 9, .h = 20, .compression = pZip, .name = "s", .value = gradient}}, true)},
        {"deep", exrOf({.w = 4, .h = 4, .deep = true})},
        {"piz", exrOf({.w = 16, .h = 16, .compression = pPiz, .payloads = {{0, fromHex(kPiz16)}}})},
        {"pxr24", exrOf({.w = 12, .h = 8, .channels = {{"B", kFloat}, {"G", kFloat}, {"R", kFloat}}, .compression = pPxr24, .payloads = {{0, fromHex(kPxr24)}}})},
        {"b44", exrOf({.w = 12, .h = 8, .compression = pB44, .payloads = {{0, fromHex(kB44Ramp)}}})},
        {"b44a", exrOf({.w = 12, .h = 8, .compression = pB44a, .payloads = {{0, fromHex(kB44aFlat)}}})},
        {"hdr", grayImage({0.f, 2.f, 8.f, 32.f})},
    };
    for (const auto& [name, sample] : samples) within(name, [&] { fuzz(".exr", sample, 64); });
}
}
