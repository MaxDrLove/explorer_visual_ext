#include "raster_fixtures.h"
#include <chrono>

// Raster handler, part 2: X bitmaps and pixmaps, ZSoft PCX.
namespace {
using namespace eve;
using namespace tests;
using namespace tests::raster;

// ---- XBM ------------------------------------------------------------------------------------------------------
constexpr auto xbm11 = R"XBM(/* drawn by hand */
#define test_width 10
#define test_height 2
#define test_x_hot 3
#define test_y_hot 1
static unsigned char test_bits[] = {
   0x01, 0x02, /* row 0 */
   0xff, 0x03 };
)XBM"sv;
constexpr auto xbm10 = R"XBM(#define t_width 10
#define t_height 2
static short t_bits[] = {
 0x0201, 0x03ff};
)XBM"sv;

EVE_TEST(raster_xbm_x11_and_x10) {
    // Bits run LSB first and a set bit is black. X10 stores 16-bit words whose low byte holds the left pixels.
    for (const auto text : {xbm11, xbm10}) {
        const auto bm = render(".xbm", buffer(text));
        dims(bm, 10, 2);
        for (UINT x = 0; x < 10; ++x) {
            const unsigned top = (x == 0 || x == 9) ? 0 : 255;
            pix(bm, x, 0, top, top, top);
            pix(bm, x, 1, 0, 0, 0);
        }
    }
    const auto info = props(".xbm", buffer(xbm11));
    CHECK(info.width == 10 && info.height == 2 && info.channels == 1);
    CHECK(info.comment == L"10 x 2 | 1 channel");
    CHECK(detail(info, L"Image format") == L"XBM (X11)");
    CHECK(detail(info, L"Hot spot position") == L"3, 1");
    const auto old = props(".xbm", buffer(xbm10));
    CHECK(detail(old, L"Image format") == L"XBM (X10)");
    CHECK(detail(old, L"Hot spot position") == L"<missing>");
    // Upper-case hex prefixes, decimal values and a signed char array are all common.
    grays(render(".xbm", buffer("#define a_width 8\n#define a_height 1\nstatic char a_bits[] = {0X0F};")),
          {0, 0, 0, 0, 255, 255, 255, 255});
    grays(render(".xbm", buffer("#define a_width 8\n#define a_height 2\nstatic char a_bits[] = {\n 128, 1\n};")),
          {255, 255, 255, 255, 255, 255, 255, 0, 0, 255, 255, 255, 255, 255, 255, 255});
    // The prefix of the #define names is arbitrary; extra defines and comments are skipped.
    grays(render(".xbm", buffer("/* c */ #define my_icon_width 2 // w\n#define my_icon_height 1\n#define my_icon_x_hot 0\n"
                                "static unsigned char my_icon_bits[] = { 0x02 /* px 1 */ };")),
          {255, 0});
}

EVE_TEST(raster_xbm_rejects_bad_input) {
    // A C file without both sizes is not an X bitmap.
    CHECK(!opens(".xbm", buffer("#define a_width 8\nstatic char a_bits[] = {0};")));
    CHECK(!opens(".xbm", buffer("int main() { return 0; }")));
    const auto noData = buffer("#define a_width 8\n#define a_height 8\nstatic char a_bits[] = { 0x00 };\n");
    CHECK(props(".xbm", noData).height == 8);
    CHECK(renderError(".xbm", noData) == "Image data is truncated");
    CHECK(renderError(".xbm", buffer("#define a_width 8\n#define a_height 3\nstatic char a_bits[] = { 0x00, 0x01 };")) ==
          "Image data is truncated");
    CHECK(renderError(".xbm", buffer("#define a_width 8\n#define a_height 2\nstatic char a_bits[] = { 0x00, foo };")) ==
          "Invalid image data");
    // Bytes beyond the bitmap are never looked at.
    grays(render(".xbm", buffer("#define a_width 8\n#define a_height 1\nstatic char a_bits[] = { 0xff, foo, bar };")),
          {0, 0, 0, 0, 0, 0, 0, 0});
    CHECK(propertiesError(".xbm", buffer("#define a_width 100000\n#define a_height 1\nstatic char a_bits[] = {0};")) ==
          "Image dimensions are out of range");
    CHECK(propertiesError(".xbm", buffer("#define a_width 0\n#define a_height 1\nstatic char a_bits[] = {0};")) ==
          "Image dimensions are out of range");
    CHECK(propertiesError(".xbm", buffer("#define a_width 8\n#define a_height 8\n")) == "Invalid image header");
}

// ---- XPM ------------------------------------------------------------------------------------------------------
constexpr auto xpm3 = R"XPM(/* XPM */
static char *sample[] = {
/* columns rows colors chars-per-pixel */
"4 2 4 1 0 1",
"  c None",
". c #FF0000",
"X c blue",
"o c gray50",
"..Xo",
" .X "
};
)XPM"sv;
constexpr auto xpm2 = R"XPM(! XPM2
4 2 2 1
. c #FF0000
X c #0000FF
..XX
XX..
)XPM"sv;
constexpr auto xpmMulti = R"XPM(/* XPM */
static char *t[] = {
"3 2 3 2",
"aa c #00FF00",
"bb c #0000FF",
"cc c #f00",
"aabbcc",
"ccbbaa"
};
)XPM"sv;

EVE_TEST(raster_xpm3_transparency_and_hot_spot) {
    const auto bm = render(".xpm", buffer(xpm3));
    dims(bm, 4, 2);
    pix(bm, 0, 0, 255, 0, 0);
    pix(bm, 1, 0, 255, 0, 0);
    pix(bm, 2, 0, 0, 0, 255);
    pix(bm, 3, 0, 128, 128, 128);       // gray50
    pix(bm, 0, 1, 0, 0, 0, 0);          // None
    pix(bm, 1, 1, 255, 0, 0);
    pix(bm, 2, 1, 0, 0, 255);
    pix(bm, 3, 1, 0, 0, 0, 0);
    const auto info = props(".xpm", buffer(xpm3));
    CHECK(info.width == 4 && info.height == 2 && info.channels == 4);
    CHECK(detail(info, L"Image format") == L"XPM3");
    CHECK(detail(info, L"Palette entries") == L"4");
    CHECK(detail(info, L"Hot spot position") == L"0, 1");
    // Without a transparent entry the image has three channels.
    CHECK(props(".xpm", buffer(xpmMulti)).channels == 3);
}

EVE_TEST(raster_xpm_multi_character_pixels) {
    const auto bm = render(".xpm", buffer(xpmMulti));
    dims(bm, 3, 2);
    pix(bm, 0, 0, 0, 255, 0);
    pix(bm, 1, 0, 0, 0, 255);
    pix(bm, 2, 0, 255, 0, 0);
    pix(bm, 0, 1, 255, 0, 0);
    pix(bm, 1, 1, 0, 0, 255);
    pix(bm, 2, 1, 0, 255, 0);
    // Three characters per pixel; codes may share their first characters.
    const auto three = buffer("/* XPM */\nstatic char *t[] = {\n\"2 1 2 3\",\n\"a.b c #111111\",\n\"a.c c #222222\",\n"
                              "\"a.ba.c\"\n};\n");
    const auto deep = render(".xpm", three);
    pix(deep, 0, 0, 17, 17, 17);
    pix(deep, 1, 0, 34, 34, 34);
}

EVE_TEST(raster_xpm2_text_format) {
    const auto bm = render(".xpm", buffer(xpm2));
    dims(bm, 4, 2);
    pix(bm, 0, 0, 255, 0, 0);
    pix(bm, 2, 0, 0, 0, 255);
    pix(bm, 0, 1, 0, 0, 255);
    pix(bm, 3, 1, 255, 0, 0);
    CHECK(detail(props(".xpm", buffer(xpm2)), L"Image format") == L"XPM2");
    // A UTF-8 byte order mark and blank lines in front do not matter.
    const auto bom = join({octets({0xEF, 0xBB, 0xBF}), bytes("/* XPM */\nstatic char *t[] = {\n\"1 1 1 1\",\n\"a c red\",\n\"a\"\n};")});
    pix(render(".xpm", bom), 0, 0, 255, 0, 0);
}

EVE_TEST(raster_xpm_named_and_numeric_colors) {
    struct Entry { const char* name; unsigned r, g, b; };
    const Entry entries[]{
        {"red", 255, 0, 0}, {"green", 0, 255, 0}, {"Blue", 0, 0, 255}, {"white", 255, 255, 255}, {"black", 0, 0, 0},
        {"gray", 190, 190, 190}, {"grey", 190, 190, 190}, {"orange", 255, 165, 0}, {"SteelBlue", 70, 130, 180},
        {"dark green", 0, 100, 0}, {"Light Sky Blue", 135, 206, 250}, {"gray0", 0, 0, 0}, {"gray100", 255, 255, 255},
        {"grey51", 130, 130, 130}, {"rgb:ff/80/00", 255, 128, 0}, {"#F00", 255, 0, 0}, {"#00FF00", 0, 255, 0},
        {"#000800FFF", 0, 128, 255}, {"#8000FFFF0000", 128, 255, 0}, {"nosuchcolour", 128, 128, 128}};
    constexpr std::string_view codes = "abcdefghijklmnopqrstuvwxyz";
    const auto n = std::size(entries);
    std::string xpm = std::format("/* XPM */\nstatic char *t[] = {{\n\"{} 1 {} 1\",\n", n, n);
    for (size_t i = 0; i < n; ++i) xpm += std::format("\"{} c {}\",\n", codes[i], entries[i].name);
    xpm += std::format("\"{}\"\n}};\n", codes.substr(0, n));
    const auto bm = render(".xpm", buffer(xpm));
    dims(bm, static_cast<UINT>(n), 1);
    for (UINT i = 0; i < n; ++i) pix(bm, i, 0, entries[i].r, entries[i].g, entries[i].b);
    // The colour key wins over the grayscale key, which wins over the monochrome one.
    const auto keys = buffer("/* XPM */\nstatic char *t[] = {\n\"3 1 3 1\",\n\"a m white c red\",\n\"b g gray20 m black\",\n"
                             "\"c m black s sym\",\n\"abc\"\n};");
    const auto chosen = render(".xpm", keys);
    pix(chosen, 0, 0, 255, 0, 0);
    pix(chosen, 1, 0, 51, 51, 51);
    pix(chosen, 2, 0, 0, 0, 0);
}

EVE_TEST(raster_xpm_rejects_bad_input) {
    CHECK(!opens(".xpm", buffer("/* not a pixmap */\nint x;")));
    CHECK(!opens(".xpm", buffer("static char *t[] = {\"1 1 1 1\",\"a c red\",\"a\"};")));
    const auto head = std::string("/* XPM */\nstatic char *t[] = {\n");
    // A pixel whose code is not in the palette, and a file that stops early.
    CHECK(renderError(".xpm", buffer(head + "\"2 1 1 1\",\n\"a c red\",\n\"ab\"\n};")) == "Invalid image data");
    CHECK(renderError(".xpm", buffer(head + "\"2 2 1 1\",\n\"a c red\",\n\"aa\"\n};")) == "Image data is truncated");
    CHECK(renderError(".xpm", buffer(head + "\"2 1 1 1\",\n\"a c red\",\n\"a\"\n};")) == "Invalid image data");
    CHECK(propertiesError(".xpm", buffer(head + "\"2 1 3 1\",\n\"a c red\",\n")) == "Image data is truncated");
    CHECK(propertiesError(".xpm", buffer(head + "\"1 1 300000 1\",\n")) == "Unsupported image variant");
    CHECK(propertiesError(".xpm", buffer(head + "\"1 1 1 9\",\n")) == "Unsupported image variant");
    CHECK(propertiesError(".xpm", buffer(head + "\"100000 1 1 1\",\n")) == "Image dimensions are out of range");
    CHECK(propertiesError(".xpm", buffer(head + "\"x y z w\",\n")) == "Invalid image header");
}

// ---- PCX ------------------------------------------------------------------------------------------------------
Buffer pcxHeader(unsigned version, unsigned bits, unsigned planes, unsigned w, unsigned h, unsigned stride,
                 unsigned encoding = 1) {
    Out o;
    o.u8(10).u8(version).u8(encoding).u8(bits).le(0, 2).le(0, 2).le(w - 1, 2).le(h - 1, 2).le(72, 2).le(72, 2);
    o.zeros(48).u8(0).u8(planes).le(stride, 2).le(1, 2);
    o.zeros(128 - o.b.size());
    return o.done();
}
void headerColor(Buffer& header, unsigned index, unsigned r, unsigned g, unsigned b) {
    header[16 + index * 3] = static_cast<std::byte>(r);
    header[17 + index * 3] = static_cast<std::byte>(g);
    header[18 + index * 3] = static_cast<std::byte>(b);
}
// ZSoft run-length coding over the whole image: runs of 2 to 63 equal bytes, and an escape for bytes >= 0xC0.
Buffer pcxRle(const Buffer& data) {
    Out o;
    for (size_t i = 0; i < data.size();) {
        size_t n = 1;
        while (i + n < data.size() && data[i + n] == data[i] && n < 63) ++n;
        const auto v = std::to_integer<unsigned>(data[i]);
        if (n > 1 || v >= 0xC0) o.u8(0xC0 | n);
        o.u8(v);
        i += n;
    }
    return o.done();
}
Buffer vga(std::initializer_list<std::pair<unsigned, std::array<unsigned, 3>>> entries) {
    Buffer b(769);
    b[0] = std::byte{0x0C};
    for (const auto& [index, rgb] : entries)
        for (size_t c = 0; c < 3; ++c) b[1 + index * 3 + c] = static_cast<std::byte>(rgb[c]);
    return b;
}

EVE_TEST(raster_pcx_256_colors_with_trailing_palette) {
    // 3 x 2, every scanline padded to 4 bytes (the fourth byte is never shown).
    const auto palette = vga({{1, {255, 0, 0}}, {2, {0, 255, 0}}, {3, {0, 0, 255}}, {4, {255, 255, 0}}, {5, {10, 20, 30}}});
    const auto file = join({pcxHeader(5, 8, 1, 3, 2, 4), pcxRle(octets({0, 1, 2, 9, 3, 4, 5, 9})), palette});
    const auto bm = render(".pcx", file);
    dims(bm, 3, 2);
    pix(bm, 0, 0, 0, 0, 0);
    pix(bm, 1, 0, 255, 0, 0);
    pix(bm, 2, 0, 0, 255, 0);
    pix(bm, 0, 1, 0, 0, 255);
    pix(bm, 1, 1, 255, 255, 0);
    pix(bm, 2, 1, 10, 20, 30);
    const auto info = props(".pcx", file);
    CHECK(info.width == 3 && info.height == 2 && info.channels == 3);
    CHECK(info.comment == L"3 x 2 | 3 channels");
    CHECK(detail(info, L"Image format") == L"PCX v5");
    CHECK(detail(info, L"Bits per pixel") == L"8");
    CHECK(detail(info, L"Image compression") == L"RLE");
    CHECK(detail(info, L"Resolution") == L"72 x 72 dpi");
    // Uncompressed files and files without the 0x0C palette show the indices as gray levels.
    const auto ramp = join({pcxHeader(5, 8, 1, 2, 1, 2, 0), octets({7, 200})});
    grays(render(".pcx", ramp), {7, 200});
    CHECK(detail(props(".pcx", ramp), L"Image compression") == L"Uncompressed");
    // Uncompressed with a palette.
    const auto raw = join({pcxHeader(5, 8, 1, 2, 1, 2, 0), octets({2, 5}), palette});
    pix(render(".pcx", raw), 0, 0, 0, 255, 0);
    pix(render(".pcx", raw), 1, 0, 10, 20, 30);
}

EVE_TEST(raster_pcx_runs_cross_scanline_ends) {
    const auto palette = vga({{1, {255, 0, 0}}, {2, {0, 255, 0}}, {5, {10, 20, 30}}, {193, {1, 2, 3}}});
    // 2 x 3 stream 1 1 | 1 2 | 2 2: the runs of three bytes start in one scanline and end in the next.
    const auto stream = pcxRle(octets({1, 1, 1, 2, 2, 2}));
    CHECK(stream == octets({0xC3, 1, 0xC3, 2}));
    const auto bm = render(".pcx", join({pcxHeader(5, 8, 1, 2, 3, 2), stream, palette}));
    dims(bm, 2, 3);
    pix(bm, 0, 0, 255, 0, 0);
    pix(bm, 1, 0, 255, 0, 0);
    pix(bm, 0, 1, 255, 0, 0);
    pix(bm, 1, 1, 0, 255, 0);
    pix(bm, 0, 2, 0, 255, 0);
    pix(bm, 1, 2, 0, 255, 0);
    // One run that covers the whole image.
    const auto all = render(".pcx", join({pcxHeader(5, 8, 1, 2, 3, 2), octets({0xC6, 5}), palette}));
    for (UINT y = 0; y < 3; ++y)
        for (UINT x = 0; x < 2; ++x) pix(all, x, y, 10, 20, 30);
    // A literal byte >= 0xC0 is stored as a run of length one.
    const auto escaped = pcxRle(octets({0xC1, 1}));
    CHECK(escaped == octets({0xC1, 0xC1, 1}));
    const auto lit = render(".pcx", join({pcxHeader(5, 8, 1, 2, 1, 2), escaped, palette}));
    pix(lit, 0, 0, 1, 2, 3);
    pix(lit, 1, 0, 255, 0, 0);
}

EVE_TEST(raster_pcx_true_color_planes) {
    // 2 x 2, three 8-bit planes per scanline: all R values, then all G, then all B.
    const auto rgb = join({pcxHeader(5, 8, 3, 2, 2, 2), pcxRle(octets({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}))});
    const auto bm = render(".pcx", rgb);
    pix(bm, 0, 0, 1, 3, 5);
    pix(bm, 1, 0, 2, 4, 6);
    pix(bm, 0, 1, 7, 9, 11);
    pix(bm, 1, 1, 8, 10, 12);
    const auto info = props(".pcx", rgb);
    CHECK(info.channels == 3);
    CHECK(detail(info, L"Bits per pixel") == L"24");
    // 32-bit: a fourth plane holds the opacity.
    const auto rgba = join({pcxHeader(5, 8, 4, 1, 1, 2), pcxRle(octets({10, 0, 20, 0, 30, 0, 128, 0}))});
    pix(render(".pcx", rgba), 0, 0, 5, 10, 15, 128);
    CHECK(props(".pcx", rgba).channels == 4);
    CHECK(detail(props(".pcx", rgba), L"Bits per pixel") == L"32");
    // An all-zero fourth plane means that the writer did not store opacity.
    const auto flat = join({pcxHeader(5, 8, 4, 1, 1, 2), pcxRle(octets({10, 0, 20, 0, 30, 0, 0, 0}))});
    pix(render(".pcx", flat), 0, 0, 10, 20, 30, 255);
}

EVE_TEST(raster_pcx_packed_and_planar_low_depths) {
    // 1 bit: the default palette is black and white, a palette in the header is honoured.
    const auto rows = pcxRle(octets({0xAA, 0xC0, 0x00, 0x00}));
    const auto mono = join({pcxHeader(2, 1, 1, 10, 2, 2), rows});
    const auto bm = render(".pcx", mono);
    dims(bm, 10, 2);
    for (UINT x = 0; x < 10; ++x) {
        const unsigned top = (x % 2 == 0 || x >= 8) ? 255 : 0;
        pix(bm, x, 0, top, top, top);
        pix(bm, x, 1, 0, 0, 0);
    }
    CHECK(props(".pcx", mono).channels == 1);
    auto header = pcxHeader(2, 1, 1, 10, 2, 2);
    headerColor(header, 0, 255, 255, 255);
    headerColor(header, 1, 0, 0, 0);
    const auto inverted = render(".pcx", join({header, rows}));
    pix(inverted, 0, 0, 0, 0, 0);
    pix(inverted, 1, 0, 255, 255, 255);
    pix(inverted, 5, 1, 255, 255, 255);

    // 2 bits (CGA): four pixels per byte, the most significant pair first.
    const auto cga = join({pcxHeader(3, 2, 1, 4, 1, 2), octets({0x1B, 0})});
    grays(render(".pcx", cga), {0, 85, 170, 255});
    auto cgaHeader = pcxHeader(3, 2, 1, 4, 1, 2);
    headerColor(cgaHeader, 0, 255, 0, 0);
    headerColor(cgaHeader, 1, 0, 255, 0);
    headerColor(cgaHeader, 2, 0, 0, 255);
    headerColor(cgaHeader, 3, 255, 255, 255);
    const auto colorCga = render(".pcx", join({cgaHeader, octets({0x1B, 0})}));
    pix(colorCga, 0, 0, 255, 0, 0);
    pix(colorCga, 1, 0, 0, 255, 0);
    pix(colorCga, 2, 0, 0, 0, 255);
    pix(colorCga, 3, 0, 255, 255, 255);

    // 4 bits packed: the high nibble is the left pixel.
    auto packed = pcxHeader(5, 4, 1, 3, 1, 2);
    headerColor(packed, 1, 255, 0, 0);
    headerColor(packed, 2, 0, 255, 0);
    headerColor(packed, 3, 0, 0, 255);
    const auto nibbles = render(".pcx", join({packed, octets({0x12, 0x30})}));
    pix(nibbles, 0, 0, 255, 0, 0);
    pix(nibbles, 1, 0, 0, 255, 0);
    pix(nibbles, 2, 0, 0, 0, 255);
    // Version 0 files have no palette: the standard EGA colours apply.
    const auto ega16 = render(".pcx", join({pcxHeader(0, 4, 1, 2, 1, 2), octets({0x4F, 0})}));
    pix(ega16, 0, 0, 170, 0, 0);
    pix(ega16, 1, 0, 255, 255, 255);

    // Four 1-bit planes (EGA): plane p contributes bit p of the palette index.
    const auto planar = join({pcxHeader(3, 1, 4, 8, 1, 2), octets({0x81, 0, 0x41, 0, 0x21, 0, 0x11, 0})});
    const auto ega = render(".pcx", planar);
    dims(ega, 8, 1);
    pix(ega, 0, 0, 0, 0, 170);          // index 1
    pix(ega, 1, 0, 0, 170, 0);          // index 2
    pix(ega, 2, 0, 170, 0, 0);          // index 4
    pix(ega, 3, 0, 85, 85, 85);         // index 8
    pix(ega, 5, 0, 0, 0, 0);
    pix(ega, 7, 0, 255, 255, 255);      // index 15
    CHECK(detail(props(".pcx", planar), L"Bits per pixel") == L"4");
}

EVE_TEST(raster_pcx_rejects_bad_input) {
    // The probe checks version, bit depth and the window.
    const auto good = join({pcxHeader(5, 8, 1, 2, 1, 2, 0), octets({1, 2})});
    CHECK(opens(".pcx", good));
    for (const unsigned version : {1u, 6u, 9u}) CHECK(!opens(".pcx", join({pcxHeader(version, 8, 1, 2, 1, 2, 0), octets({1, 2})})));
    CHECK(!opens(".pcx", join({pcxHeader(5, 3, 1, 2, 1, 2, 0), octets({1, 2})})));
    CHECK(!opens(".pcx", join({pcxHeader(5, 8, 1, 2, 1, 2, 2), octets({1, 2})})));
    CHECK(!opens(".pcx", join({pcxHeader(5, 8, 1, 40000, 1, 2, 0), octets({1, 2})})));
    CHECK(!opens(".pcx", buffer("not a pcx file at all")));
    auto inverted = pcxHeader(5, 8, 1, 2, 1, 2, 0);
    put(inverted, 8, 0, 2);     // xmax < xmin after setting xmin
    put(inverted, 4, 5, 2);
    CHECK(!opens(".pcx", inverted));
    // Header-only checks that need the decoder.
    CHECK(propertiesError(".pcx", join({pcxHeader(5, 8, 0, 2, 1, 2, 0), octets({1, 2})})) == "Unsupported image variant");
    CHECK(propertiesError(".pcx", join({pcxHeader(5, 8, 2, 2, 1, 2, 0), octets({1, 2})})) == "Unsupported image variant");
    CHECK(propertiesError(".pcx", join({pcxHeader(5, 8, 1, 8, 1, 2, 0), octets({1, 2})})) == "Invalid image header");
    // Truncated data: the header is fine, the pixels are not. An impossible 16 MP claim fails before allocating.
    const auto cut = join({pcxHeader(5, 8, 1, 4, 4, 4), octets({1, 2, 3})});
    CHECK(props(".pcx", cut).height == 4);
    CHECK(renderError(".pcx", cut) == "Image data is truncated");
    const auto bomb = join({pcxHeader(5, 8, 1, 4096, 4096, 4096), octets({1, 2, 3, 4, 5, 6, 7, 8, 9, 10})});
    CHECK(props(".pcx", bomb).width == 4096);
    const auto start = std::chrono::steady_clock::now();
    CHECK(renderError(".pcx", bomb) == "Image data is truncated");
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
}

EVE_TEST(raster_pcx_french_labels) {
    const auto file = join({pcxHeader(5, 8, 3, 2, 1, 2), pcxRle(octets({1, 2, 3, 4, 5, 6}))});
    const auto info = propsFrench(".pcx", file);
    CHECK(info.comment == L"2 x 1 | 3 canaux");
    CHECK(detail(info, L"Format d\u2019image") == L"PCX v5");
    CHECK(detail(info, L"Bits par pixel") == L"24");
    CHECK(detail(info, L"Compression de l\u2019image") == L"RLE");
    CHECK(detail(info, L"R\u00e9solution") == L"72 x 72 dpi");
    const auto raw = join({pcxHeader(5, 8, 3, 2, 1, 2, 0), octets({1, 2, 3, 4, 5, 6})});
    CHECK(detail(propsFrench(".pcx", raw), L"Compression de l\u2019image") == L"Non compress\u00e9e");
    const auto xbm = propsFrench(".xbm", buffer(xbm11));
    CHECK(detail(xbm, L"Position du point chaud") == L"3, 1");
    CHECK(detail(propsFrench(".xpm", buffer(xpm3)), L"Entr\u00e9es de palette") == L"4");
}

EVE_TEST(raster_pixmap_formats_fuzz) {
    const auto palette = vga({{1, {255, 0, 0}}, {2, {0, 255, 0}}});
    fuzz(".xbm", buffer(xbm11));
    fuzz(".xbm", buffer(xbm10));
    fuzz(".xpm", buffer(xpm3));
    fuzz(".xpm", buffer(xpm2));
    fuzz(".xpm", buffer(xpmMulti));
    const Buffer samples[]{
        join({pcxHeader(5, 8, 1, 3, 2, 4), pcxRle(octets({0, 1, 2, 9, 3, 4, 5, 9})), palette}),
        join({pcxHeader(5, 8, 3, 2, 2, 2), pcxRle(octets({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}))}),
        join({pcxHeader(5, 8, 4, 1, 1, 2), pcxRle(octets({10, 0, 20, 0, 30, 0, 128, 0}))}),
        join({pcxHeader(2, 1, 1, 10, 2, 2), pcxRle(octets({0xAA, 0xC0, 0x00, 0x00}))}),
        join({pcxHeader(3, 1, 4, 8, 1, 2), octets({0x81, 0, 0x41, 0, 0x21, 0, 0x11, 0})}),
        join({pcxHeader(5, 4, 1, 3, 1, 2, 0), octets({0x12, 0x30})}),
    };
    for (const auto& sample : samples) {
        CHECK(opens(".pcx", sample));
        fuzz(".pcx", sample);
    }
}
}
