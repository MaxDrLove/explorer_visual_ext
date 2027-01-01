#include "harness.h"
#include "asset_palette.h"
#include <bit>
#include <limits>

// Colour palettes (.gpl, .aco, .ase): parsers, colour conversion, thumbnail and scrollable preview.
namespace {
using namespace tests;
using namespace eve;

// ---- Fixture builders ------------------------------------------------------------------------------------------
// Big-endian writer for the two binary palette formats.
struct Out {
    Buffer data;
    Out& u8(unsigned v) { data.push_back(static_cast<std::byte>(v & 255)); return *this; }
    Out& u16(unsigned v) { return u8(v >> 8).u8(v); }
    Out& u32(uint32_t v) { return u16(v >> 16).u16(v & 0xffff); }
    Out& f32(float v) { return u32(std::bit_cast<uint32_t>(v)); }
    Out& text(std::string_view s) { for (const char c : s) u8(static_cast<unsigned char>(c)); return *this; }
    Out& utf16(std::u16string_view s) { for (const char16_t c : s) u16(c); return *this; }
    Out& raw(const Buffer& b) { data.insert(data.end(), b.begin(), b.end()); return *this; }
};

struct AcoColour {
    unsigned space, w, x, y, z;
    std::u16string_view name{};
};
// Photoshop swatches: the unnamed list (version 1) and/or the named one (version 2) that normally follows it.
Buffer aco(std::initializer_list<AcoColour> colours, bool v1 = true, bool v2 = true) {
    Out out;
    const auto count = static_cast<unsigned>(colours.size());
    if (v1) {
        out.u16(1).u16(count);
        for (const auto& c : colours) out.u16(c.space).u16(c.w).u16(c.x).u16(c.y).u16(c.z);
    }
    if (v2) {
        out.u16(2).u16(count);
        for (const auto& c : colours)
            out.u16(c.space).u16(c.w).u16(c.x).u16(c.y).u16(c.z).u32(static_cast<uint32_t>(c.name.size() + 1)).utf16(c.name).u16(0);
    }
    return std::move(out.data);
}

Buffer aseBlock(unsigned type, const Out& body) {
    Out out;
    out.u16(type).u32(static_cast<uint32_t>(body.data.size())).raw(body.data);
    return std::move(out.data);
}
Out nameBody(std::u16string_view name) {
    Out out;
    out.u16(static_cast<unsigned>(name.size() + 1)).utf16(name).u16(0);
    return out;
}
Buffer aseGroup(std::u16string_view name) { return aseBlock(0xc001, nameBody(name)); }
Buffer aseEnd() { return aseBlock(0xc002, Out{}); }
Buffer aseColour(std::u16string_view name, std::string_view model, std::initializer_list<float> values, unsigned type = 2) {
    auto body = nameBody(name);
    body.text(model);
    for (const float v : values) body.f32(v);
    body.u16(type);
    return aseBlock(0x0001, body);
}
// `declared` overrides the block count written in the header.
Buffer ase(const std::vector<Buffer>& blocks, long declared = -1) {
    Out out;
    out.text("ASEF").u16(1).u16(0).u32(static_cast<uint32_t>(declared < 0 ? static_cast<long>(blocks.size()) : declared));
    for (const auto& block : blocks) out.raw(block);
    return std::move(out.data);
}

Buffer gplSample() {
    return buffer("GIMP Palette\nName: Fuzz\nColumns: 3\n# c\n255 0 0 Red\n0 255 0 Green\n0 0 255 Blue\n12 34 56\n");
}
Buffer acoSample() {
    return aco({{0, 65535, 0, 0, 0, u"Red"}, {1, 43690, 65535, 65535, 0, u"Blue"}, {2, 0, 65535, 65535, 65535, u"Cyan"},
                {3, 1, 2, 3, 4, u"Pantone"}, {7, 5000, 1000, 64536, 0, u"Lab"}, {8, 5000, 0, 0, 0, u"Gray"}});
}
Buffer aseSample() {
    return ase({aseGroup(u"Brand"), aseColour(u"Red", "RGB ", {1, 0, 0}), aseGroup(u"Inner"),
                aseColour(u"Cyan", "CMYK", {1, 0, 0, 0}), aseEnd(), aseEnd(), aseColour(u"Gray", "Gray", {.5f}),
                aseColour(u"Lab", "LAB ", {.5f, 20, -30})});
}

// Distinct, saturated colours for up to 10,000 swatches.
uint32_t swatchColour(size_t i) {
    return static_cast<uint32_t>((16 + (i % 40) * 5) << 16 | (16 + (i / 40 % 50) * 4) << 8 | (16 + i / 2000 * 40));
}
Buffer bigPalette(size_t count) {
    std::string text = "GIMP Palette\nName: Big\nColumns: 5\n#\n";
    for (size_t i = 0; i < count; ++i) {
        const auto c = swatchColour(i);
        text += std::format("{} {} {} c{}\n", c >> 16, c >> 8 & 255, c & 255, i);
    }
    return buffer(text);
}

// ---- Bitmap helpers --------------------------------------------------------------------------------------------
uint32_t rgbAt(const Bitmap& image, UINT x, UINT y) {
    const auto p = pixel(image, x, y);
    CHECK(p[3] == 255);
    return uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0];
}
uint32_t packed(const BYTE* p) { return uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0]; }
size_t countColour(const Bitmap& image, uint32_t rgb) {
    size_t n = 0;
    for (size_t i = 0; i < size_t(image.width) * image.height; ++i) {
        const BYTE* p = image.bits + 4 * i;
        n += p[3] == 255 && packed(p) == rgb;
    }
    return n;
}
struct Box {
    UINT left = UINT_MAX, top = UINT_MAX, right = 0, bottom = 0;
    size_t count = 0;
};
Box boundsOf(const Bitmap& image, uint32_t rgb) {
    Box box;
    for (UINT y = 0; y < image.height; ++y)
        for (UINT x = 0; x < image.width; ++x) {
            const BYTE* p = image.bits + 4 * (size_t(y) * image.width + x);
            if (p[3] != 255 || packed(p) != rgb) continue;
            box.left = std::min(box.left, x);
            box.top = std::min(box.top, y);
            box.right = std::max(box.right, x);
            box.bottom = std::max(box.bottom, y);
            ++box.count;
        }
    return box;
}
// Pixels of the rectangle [x0,x1) x [y0,y1) that differ from `rgb`.
size_t countOther(const Bitmap& image, UINT x0, UINT y0, UINT x1, UINT y1, uint32_t rgb) {
    size_t n = 0;
    for (UINT y = y0; y < std::min(y1, image.height); ++y)
        for (UINT x = x0; x < std::min(x1, image.width); ++x) {
            const BYTE* p = image.bits + 4 * (size_t(y) * image.width + x);
            n += p[3] != 255 || packed(p) != rgb;
        }
    return n;
}
size_t distinctIn(const Bitmap& image, UINT x0, UINT y0, UINT x1, UINT y1) {
    std::vector<uint32_t> seen;
    for (UINT y = y0; y < y1; ++y)
        for (UINT x = x0; x < x1; ++x) {
            const auto v = rgbAt(image, x, y);
            if (std::ranges::find(seen, v) == seen.end()) seen.push_back(v);
        }
    return seen.size();
}
bool sameBitmap(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height && std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}
bool closeTo(uint32_t a, uint32_t b, int tolerance) {
    for (const int shift : {16, 8, 0})
        if (std::abs(int(a >> shift & 255) - int(b >> shift & 255)) > tolerance) return false;
    return true;
}
std::pair<UINT, UINT> centreOf(const asset::ThumbLayout& l, size_t index) {
    const auto column = static_cast<float>(index % l.columns), row = static_cast<float>(index / l.columns);
    return {static_cast<UINT>(l.left + (column + .5f) * l.cellWidth), static_cast<UINT>(l.top + (row + .5f) * l.cellHeight)};
}

std::wstring detail(const Properties& properties, std::wstring_view label) {
    for (const auto& [name, value] : properties.details)
        if (name == label) return value;
    return L"<missing>";
}
asset::Palette parse(std::string_view ext, const Buffer& data) { return take(asset::parsePalette(ext, data)); }
PreviewPage page(const Document& doc, UINT side, size_t first) { return take(doc.handler->render_preview_page(doc, side, first)); }
Properties propertiesOf(std::string ext, const Buffer& data, bool french = false) {
    const auto doc = french ? openFrench(std::move(ext), data) : openEnglish(std::move(ext), data);
    return take(doc.handler->read_properties(doc));
}

// A message that reaches the user must have a French translation, otherwise the catalog falls back to English.
void translated(std::string_view message) {
    const auto french = take(Language::parse("fr"));
    const auto key = widen(message);
    CHECK(french.text(key) != key);
}
}

// ---- GIMP palettes ---------------------------------------------------------------------------------------------
EVE_TEST(asset_gpl_parses_header_names_and_colours) {
    const auto palette = parse(".gpl", buffer("GIMP Palette\r\nName: Tango Icons\r\nColumns: 3\r\n#\r\n# Comment with 1 2 3 digits\r\n"
                                               " 239  41  41\tScarlet Red\r\n252 175  62 Orange\r\n  0   0   0\r\n"
                                               " 32  74 135   Sky  Blue   Dark \r\n"));
    CHECK(palette.format == asset::Format::gpl);
    CHECK(palette.name == L"Tango Icons" && palette.columns == 3);
    CHECK(palette.swatches.size() == 4 && palette.groups.empty() && !palette.truncated);
    CHECK(palette.swatches[0].rgb == 0xef2929 && palette.swatches[0].name == L"Scarlet Red");
    CHECK(palette.swatches[1].rgb == 0xfcaf3e && palette.swatches[1].name == L"Orange");
    CHECK(palette.swatches[2].rgb == 0x000000 && palette.swatches[2].name.empty());
    CHECK(palette.swatches[3].rgb == 0x204a87 && palette.swatches[3].name == L"Sky Blue Dark");
    CHECK(palette.models == 1u << static_cast<unsigned>(asset::Model::rgb));
    CHECK(std::ranges::all_of(palette.swatches, [](const asset::Swatch& s) { return s.resolved && s.group == 0; }));
}
EVE_TEST(asset_gpl_is_tolerant_of_bom_junk_and_line_endings) {
    // UTF-8 BOM, blank lines, lower-case signature, CR-only endings, junk lines, channels above 255.
    const std::string text = "\xef\xbb\xbf\n\n  gimp palette\rName: Mixed\rColumns: 999\rthis is not a colour\r12 13\r1 2 x name\r"
                             "-1 2 3 negative\r300 256 999 Too Big\r1 2 3\r";
    const auto palette = parse(".gpl", buffer(text));
    CHECK(palette.name == L"Mixed");
    CHECK(palette.columns == 0);   // more than 256 columns is ignored
    CHECK(palette.swatches.size() == 2);
    CHECK(palette.swatches[0].rgb == 0xffffff && palette.swatches[0].name == L"Too Big");
    CHECK(palette.swatches[1].rgb == 0x010203);
    CHECK(parse(".gpl", buffer("GIMP Palette\n1 2 3 a\n4 5 6 b")).swatches.size() == 2);   // no final newline
    CHECK(parse(".gpl", buffer("GIMP Palette")).swatches.empty());
}
EVE_TEST(asset_gpl_names_are_decoded_and_sanitised) {
    const std::string text = std::string("GIMP Palette\n1 2 3 Caf\xc3\xa9 au lait\n4 5 6 Caf\xe9 noir\n") +
                             "7 8 9 evil\xe2\x80\xae" + "txt\x01 end\n10 11 12 " + std::string(400, 'x') + "\n";
    const auto palette = parse(".gpl", buffer(text));
    CHECK(palette.swatches.size() == 4);
    CHECK(palette.swatches[0].name == L"Caf\u00e9 au lait");   // UTF-8
    CHECK(palette.swatches[1].name == L"Caf\u00e9 noir");       // Windows-1252
    CHECK(palette.swatches[2].name == L"evil?txt? end");        // bidi override and control character
    CHECK(palette.swatches[3].name.size() == 121 && palette.swatches[3].name.back() == L'\u2026');
}

// ---- Photoshop swatches ----------------------------------------------------------------------------------------
EVE_TEST(asset_aco_reads_names_and_every_colour_space) {
    const auto palette = parse(".aco", aco({{0, 65535, 0, 0, 0, u"Pure Red"},
                                            {0, 32768, 32768, 32768, 0, u"Half"},
                                            {1, 43690, 65535, 65535, 0, u"HSB Blue"},
                                            {2, 0, 65535, 65535, 65535, u"Cyan"},
                                            {2, 65535, 65535, 65535, 0, u"CMYK Black"},
                                            {7, 10000, 0, 0, 0, u"Lab White"},
                                            {7, 0, 0, 0, 0, u"Lab Black"},
                                            {8, 5000, 0, 0, 0, u"Mid Gray"},
                                            {9, 0, 10000, 10000, 0, u"Wide Red"},
                                            {3, 1234, 0, 0, 0, u"PANTONE 185 C"},
                                            {0, 0, 65535, 32768, 0, u"Caf\u00e9 \U0001F600"}}));
    CHECK(palette.format == asset::Format::aco && palette.swatches.size() == 11);
    const uint32_t expected[]{0xff0000, 0x808080, 0x0000ff, 0x00ffff, 0x000000, 0xffffff, 0x000000, 0x808080, 0xff0000};
    for (size_t i = 0; i < std::size(expected); ++i) CHECK(palette.swatches[i].rgb == expected[i] && palette.swatches[i].resolved);
    CHECK(palette.swatches[0].name == L"Pure Red" && palette.swatches[9].name == L"PANTONE 185 C");
    CHECK(!palette.swatches[9].resolved);
    CHECK(palette.swatches[10].rgb == 0x00ff80 && palette.swatches[10].name == L"Caf\u00e9 \U0001F600");
    CHECK(palette.swatches[2].model == asset::Model::hsb && palette.swatches[7].model == asset::Model::gray);
    CHECK(palette.models == 0b111111);
}
EVE_TEST(asset_aco_accepts_either_version_alone) {
    const std::initializer_list<AcoColour> list{{0, 65535, 0, 0, 0, u"One"}, {0, 0, 65535, 0, 0, u"Two"}};
    const auto v1 = parse(".aco", aco(list, true, false));
    CHECK(v1.swatches.size() == 2 && v1.swatches[0].rgb == 0xff0000 && v1.swatches[0].name.empty());
    const auto v2 = parse(".aco", aco(list, false, true));
    CHECK(v2.swatches.size() == 2 && v2.swatches[1].rgb == 0x00ff00 && v2.swatches[1].name == L"Two");
    const auto both = parse(".aco", aco(list));
    CHECK(both.swatches.size() == 2 && both.swatches[0].name == L"One");   // the named list wins
}
EVE_TEST(asset_aco_falls_back_to_the_plain_list_when_names_are_damaged) {
    const std::initializer_list<AcoColour> list{{0, 65535, 0, 0, 0, u"One"}, {0, 0, 65535, 0, 0, u"Two"}};
    auto data = aco(list);
    data.resize(data.size() - 5);   // cut inside the last name of the version 2 list
    const auto palette = parse(".aco", data);
    CHECK(palette.swatches.size() == 2 && palette.swatches[1].name.empty());
    // A name longer than the rest of the file ends the list instead of reading past it.
    auto lying = aco(list, false, true);
    auto secondLies = lying;
    putBE(lying, 4 + 10, 0x7fffffff);
    const auto refused = asset::parsePalette(".aco", lying);
    CHECK(!refused && refused.error().message == "The swatch list is truncated");
    putBE(secondLies, 4 + 22 + 10, 0x7fffffff);   // only the second name lies: the first colour survives
    const auto partial = parse(".aco", secondLies);
    CHECK(partial.swatches.size() == 1 && partial.swatches[0].name == L"One");
}
EVE_TEST(asset_aco_named_colour_systems_are_unresolved) {
    const auto palette = parse(".aco", aco({{3, 1, 2, 3, 4, u"PANTONE"}, {4, 0, 0, 0, 0, u"FOCOLTONE"}, {5, 0, 0, 0, 0, u"TRUMATCH"},
                                            {6, 0, 0, 0, 0, u"TOYO"}, {10, 0, 0, 0, 0, u"HKS"}, {0, 65535, 65535, 65535, 0, u"White"}}));
    CHECK(palette.swatches.size() == 6);
    for (size_t i = 0; i < 5; ++i) CHECK(!palette.swatches[i].resolved && palette.swatches[i].model == asset::Model::book);
    CHECK(palette.swatches[5].resolved && palette.swatches[5].rgb == 0xffffff);
    CHECK(palette.models == (1u << static_cast<unsigned>(asset::Model::book) | 1u << static_cast<unsigned>(asset::Model::rgb)));
}
EVE_TEST(asset_aco_declared_count_may_lie) {
    auto data = aco({{0, 65535, 0, 0, 0}, {0, 0, 65535, 0, 0}}, true, false);
    putBE(data, 2, 1000, 2);   // claims 1000 colours, holds two
    CHECK(parse(".aco", data).swatches.size() == 2);
    // A non-empty list without a single readable colour is an error rather than an empty palette.
    auto none = aco({}, true, false);
    putBE(none, 2, 5, 2);
    const auto refused = asset::parsePalette(".aco", none);
    CHECK(!refused && refused.error().message == "The swatch list is truncated");
    CHECK(parse(".aco", aco({}, true, false)).swatches.empty());
}

// ---- Adobe Swatch Exchange -------------------------------------------------------------------------------------
EVE_TEST(asset_ase_groups_models_and_names) {
    const auto palette = parse(".ase", ase({aseGroup(u"Brand"),
                                            aseColour(u"Tomato", "RGB ", {1.0f, 0.388f, 0.278f}),
                                            aseGroup(u"Inner"),
                                            aseColour(u"Magenta", "CMYK", {0, 1, 0, 0}),
                                            aseEnd(),
                                            aseColour(u"Grey", "Gray", {0.5f}, 0),
                                            aseEnd(),
                                            aseColour(u"Lab Green", "LAB ", {0.88f, -79.f, 81.f}, 1),
                                            aseColour(u"Blue \U0001F600", "RGB ", {0, 0, 1})}));
    CHECK(palette.format == asset::Format::ase && palette.swatches.size() == 5);
    CHECK((palette.groups == std::vector<std::wstring>{L"Brand", L"Brand / Inner"}));
    CHECK(palette.name.empty());   // only a lone group names the palette
    const auto& s = palette.swatches;
    CHECK(s[0].rgb == 0xff6347 && s[0].name == L"Tomato" && s[0].group == 1);
    CHECK(s[1].rgb == 0xff00ff && s[1].name == L"Magenta" && s[1].group == 2 && s[1].model == asset::Model::cmyk);
    CHECK(s[2].rgb == 0x808080 && s[2].group == 1 && s[2].model == asset::Model::gray);
    CHECK(closeTo(s[3].rgb, 0x0dff02, 3) && s[3].group == 0 && s[3].model == asset::Model::lab);
    CHECK(s[4].rgb == 0x0000ff && s[4].name == L"Blue \U0001F600" && s[4].group == 0);
    CHECK(palette.models == 0b11101);
}
EVE_TEST(asset_ase_single_group_names_the_palette) {
    const auto palette = parse(".ase", ase({aseGroup(u"Autumn"), aseColour(u"Rust", "RGB ", {.7f, .3f, .1f}), aseEnd()}));
    CHECK(palette.name == L"Autumn" && palette.groups.size() == 1 && palette.swatches[0].group == 1);
}
EVE_TEST(asset_ase_tolerates_damaged_blocks) {
    const auto good = aseColour(u"Good", "RGB ", {1, 0, 0});
    // An unknown block type is skipped, not fatal.
    CHECK(parse(".ase", ase({aseBlock(0x4242, Out{}.u32(1)), good})).swatches.size() == 1);
    // The header count bounds the scan; a larger count stops at the end of the data.
    CHECK(parse(".ase", ase({good, good, good}, 2)).swatches.size() == 2);
    CHECK(parse(".ase", ase({good}, 50000)).swatches.size() == 1);
    CHECK(parse(".ase", ase({good, good}, 0)).swatches.empty());
    // A block announcing more bytes than the file has is ignored.
    auto cut = ase({good, good});
    cut.resize(cut.size() - 3);
    CHECK(parse(".ase", cut).swatches.size() == 1);
    // Non-finite and out-of-range channels become 0 and are clamped.
    constexpr float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    CHECK(parse(".ase", ase({aseColour(u"Odd", "RGB ", {nan, inf, 1})})).swatches[0].rgb == 0x0000ff);
    CHECK(parse(".ase", ase({aseColour(u"Range", "RGB ", {2.f, -1.f, .5f})})).swatches[0].rgb == 0xff0080);
    // A colour body too short for its model is skipped rather than half read.
    Out shortBody = nameBody(u"Short");
    shortBody.text("RGB ").f32(1).f32(1);
    CHECK(parse(".ase", ase({aseBlock(1, shortBody), good})).swatches.size() == 1);
    // A colour model that is not stored as numbers is kept as an unresolved swatch.
    const auto book = parse(".ase", ase({aseColour(u"Spot", "PANT", {})}));
    CHECK(book.swatches.size() == 1 && !book.swatches[0].resolved);
}
EVE_TEST(asset_ase_limits_group_depth_and_count) {
    // Nesting beyond 32 levels stops the scan; what was read before is kept.
    std::vector<Buffer> blocks;
    for (int i = 0; i < 40; ++i) {
        blocks.push_back(aseGroup(u"G"));
        if (i == 3) blocks.push_back(aseColour(u"Early", "RGB ", {1, 0, 0}));
    }
    blocks.push_back(aseColour(u"Late", "RGB ", {0, 1, 0}));
    const auto deep = parse(".ase", ase(blocks));
    CHECK(deep.truncated && deep.groups.size() == 32 && deep.swatches.size() == 1);
    CHECK(deep.groups.back().size() <= 121);   // the nested title is cut, not grown without bound

    std::vector<Buffer> many;
    for (int i = 0; i < 20001; ++i) {
        many.push_back(aseGroup(u"g"));
        many.push_back(aseEnd());
    }
    const auto groups = parse(".ase", ase(many));
    CHECK(groups.truncated && groups.groups.size() == asset::maxPaletteGroups);
}

// ---- Colour conversion -----------------------------------------------------------------------------------------
EVE_TEST(asset_colour_conversions) {
    CHECK(asset::rgbFromCmyk(0, 0, 0, 0) == 0xffffff);
    CHECK(asset::rgbFromCmyk(1, 0, 0, 0) == 0x00ffff);
    CHECK(asset::rgbFromCmyk(0, 0, 0, 1) == 0x000000);
    CHECK(asset::rgbFromCmyk(.5, .5, .5, .5) == 0x404040);
    CHECK(asset::rgbFromCmyk(2, -1, 0, 0) == 0x00ffff);   // inks are clamped to 0..1
    CHECK(asset::rgbFromHsb(0, 1, 1) == 0xff0000);
    CHECK(asset::rgbFromHsb(60, 1, 1) == 0xffff00);
    CHECK(asset::rgbFromHsb(120, 1, 1) == 0x00ff00);
    CHECK(asset::rgbFromHsb(-120, 1, 1) == 0x0000ff);      // the hue wraps
    CHECK(asset::rgbFromHsb(720, 0, .5) == 0x808080);
    CHECK(asset::rgbFromHsb(std::numeric_limits<double>::quiet_NaN(), 1, 1) == 0xff0000);
    CHECK(asset::rgbFromLab(100, 0, 0) == 0xffffff);
    CHECK(asset::rgbFromLab(0, 0, 0) == 0x000000);
    CHECK(closeTo(asset::rgbFromLab(54.29, 80.80, 69.89), 0xff0000, 4));   // D50 red
    CHECK(closeTo(asset::rgbFromLab(50, 0, 0), 0x777777, 2));
    CHECK(asset::rgbFromLab(500, 0, 0) == 0xffffff && asset::rgbFromLab(-5, 0, 0) == 0x000000);   // L is clamped to 0..100
    CHECK(asset::rgbFromLab(std::numeric_limits<double>::quiet_NaN(), 0, 0) == 0);
}

// ---- Layouts and thumbnails ------------------------------------------------------------------------------------
EVE_TEST(asset_thumbnail_layout_fills_the_square) {
    const auto one = asset::thumbnailLayout(1, 0, 64);
    CHECK(one.columns == 1 && one.rows == 1 && one.shown == 1 && one.cellWidth == 64 && one.cellHeight == 64);
    const auto two = asset::thumbnailLayout(2, 0, 32);   // 2 x 1 would stretch the cells: square cells, centred
    CHECK(two.columns == 2 && two.rows == 1 && two.cellWidth == 16 && two.cellHeight == 16 && two.left == 0 && two.top == 8);
    const auto three = asset::thumbnailLayout(3, 0, 32);
    CHECK(three.columns == 2 && three.rows == 2 && three.cellWidth == 16 && three.cellHeight == 16);
    const auto big = asset::thumbnailLayout(10000, 0, 96);
    CHECK(big.shown == 36 && big.columns == 6 && big.rows == 6);
    const auto huge = asset::thumbnailLayout(10000, 0, 512);
    CHECK(huge.shown == 576 && huge.columns == 24 && huge.rows == 24);
    // A "Columns:" hint is honoured while the grid stays roughly square.
    const auto hinted = asset::thumbnailLayout(12, 3, 64);
    CHECK(hinted.columns == 3 && hinted.rows == 4 && hinted.cellWidth == 16 && hinted.cellHeight == 16);
    CHECK(hinted.left == 8 && hinted.top == 0);
    CHECK(asset::thumbnailLayout(16, 8, 128).columns == 4);
    CHECK(asset::thumbnailLayout(0, 0, 64).shown == 0 && asset::thumbnailLayout(5, 0, 0).shown == 0);
    for (const size_t count : {1u, 2u, 3u, 5u, 7u, 10u, 17u, 100u, 5000u})
        for (const UINT side : {1u, 2u, 3u, 16u, 32u, 48u, 96u, 256u, 512u}) {
            const auto l = asset::thumbnailLayout(count, 0, side);
            CHECK(l.shown >= 1 && l.shown <= count && l.columns * l.rows >= l.shown);
            CHECK(l.left + l.cellWidth * static_cast<float>(l.columns) <= static_cast<float>(side) + .01f);
            CHECK(l.top + l.cellHeight * static_cast<float>(l.rows) <= static_cast<float>(side) + .01f);
        }
    CHECK(asset::previewColumns(1, 0, 5) == 1 && asset::previewColumns(6, 0, 5) == 3 && asset::previewColumns(10, 0, 5) == 5);
    CHECK(asset::previewColumns(11, 0, 5) == 4 && asset::previewColumns(7, 3, 5) == 3 && asset::previewColumns(7, 9, 5) == 4);
    CHECK(asset::previewColumns(7, 1, 5) == 4 && asset::previewColumns(0, 0, 5) == 1 && asset::previewColumns(3, 3, 0) == 1);
}
EVE_TEST(asset_thumbnail_paints_exact_swatch_colours) {
    const auto d = openEnglish(".gpl", buffer("GIMP Palette\nName: Four\n255 0 0 Red\n0 255 0 Green\n0 0 255 Blue\n255 255 0 Yellow\n"));
    const auto image = take(d.handler->render_thumbnail(d, 32));
    validate(image, 32);
    const auto layout = asset::thumbnailLayout(4, 0, 32);
    const uint32_t expected[]{0xff0000, 0x00ff00, 0x0000ff, 0xffff00};
    for (size_t i = 0; i < 4; ++i) {
        const auto [x, y] = centreOf(layout, i);
        for (int dy = -5; dy <= 5; ++dy)
            for (int dx = -5; dx <= 5; ++dx) CHECK(rgbAt(image, x + dx, y + dy) == expected[i]);
    }
    CHECK(pixel(image, 0, 0)[3] < 255);    // rounded corner
    CHECK(pixel(image, 15, 8)[3] == 0);    // the gap between cells stays transparent
    CHECK(pixel(image, 8, 15)[3] == 0);
    // The first colours are shown in reading order, so swapping two swatches swaps their cells.
    const auto swapped = openEnglish(".gpl", buffer("GIMP Palette\n0 255 0 Green\n255 0 0 Red\n0 0 255 Blue\n255 255 0 Yellow\n"));
    const auto other = take(swapped.handler->render_thumbnail(swapped, 32));
    CHECK(rgbAt(other, 8, 8) == 0x00ff00 && rgbAt(other, 24, 8) == 0xff0000);
}
EVE_TEST(asset_thumbnail_hatches_colours_without_values) {
    const auto book = openEnglish(".aco", aco({{3, 1, 2, 3, 4, u"PANTONE 185 C"}}));
    const auto hatched = take(book.handler->render_thumbnail(book, 32));
    validate(hatched, 32);
    CHECK(countColour(hatched, 0x9aa4af) > 150);        // the light grey base
    CHECK(distinctIn(hatched, 6, 6, 26, 26) > 2);       // with hatch lines over it
    const auto plain = openEnglish(".aco", aco({{0, 65535, 0, 0, 0, u"Red"}}));
    const auto solid = take(plain.handler->render_thumbnail(plain, 32));
    CHECK(distinctIn(solid, 6, 6, 26, 26) == 1 && rgbAt(solid, 16, 16) == 0xff0000);
}
EVE_TEST(asset_thumbnails_and_previews_survive_extreme_sizes) {
    const Buffer samples[]{gplSample(), acoSample(), aseSample(), bigPalette(300), aco({}, true, false)};
    const char* const extensions[]{".gpl", ".aco", ".ase", ".gpl", ".aco"};
    for (size_t i = 0; i < std::size(samples); ++i) {
        const auto d = openEnglish(extensions[i], samples[i]);
        for (const UINT side : {1u, 2u, 3u, 8u, 16u, 47u, 48u, 49u, 200u, 1024u}) {
            validate(take(d.handler->render_thumbnail(d, side)), side);
            validate(take(d.handler->render_preview(d, side)), side);
        }
    }
}

// ---- Preview ---------------------------------------------------------------------------------------------------
EVE_TEST(asset_preview_draws_swatches_names_and_hex_codes) {
    const auto named = openEnglish(".gpl", buffer("GIMP Palette\nName: Labels\n200 30 30 Crimson Tide\n"));
    const auto shown = page(named, 512, 0);
    const auto& image = shown.bitmap;
    validate(image, 512);
    CHECK(shown.first == 0 && shown.total == 0 && shown.visible == 1);
    const auto box = boundsOf(image, 0xc81e1e);
    CHECK(box.count > 5000);
    // Below the swatch: the name on the first line, its #RRGGBB code on the second, then only background.
    const auto background = rgbAt(image, 2, 509);
    CHECK(countOther(image, box.left, box.bottom + 6, box.right, box.bottom + 24, background) > 30);
    CHECK(countOther(image, box.left, box.bottom + 25, box.right, box.bottom + 44, background) > 30);
    CHECK(countOther(image, 0, box.bottom + 60, 512, 500, background) == 0);
    // Without a name only the hex code remains, on the first line.
    const auto plain = openEnglish(".gpl", buffer("GIMP Palette\n200 30 30\n"));
    const auto bare = page(plain, 512, 0);
    const auto bareBox = boundsOf(bare.bitmap, 0xc81e1e);
    CHECK(countOther(bare.bitmap, bareBox.left, bareBox.bottom + 6, bareBox.right, bareBox.bottom + 24, background) > 30);
    CHECK(countOther(bare.bitmap, bareBox.left, bareBox.bottom + 30, bareBox.right, bareBox.bottom + 60, background) == 0);
    // Different colours give a different page.
    const auto blue = openEnglish(".gpl", buffer("GIMP Palette\n30 30 200\n"));
    CHECK(!sameBitmap(bare.bitmap, page(blue, 512, 0).bitmap));
}
EVE_TEST(asset_preview_honours_the_columns_hint) {
    const std::string colours = "1 1 1\n2 2 2\n3 3 3\n4 4 4\n5 5 5\n6 6 6\n7 7 7\n";
    const auto hinted = openEnglish(".gpl", buffer("GIMP Palette\nColumns: 3\n" + colours));
    CHECK(page(hinted, 512, 0).visible == 3);     // 3 + 3 + 1
    const auto balanced = openEnglish(".gpl", buffer("GIMP Palette\n" + colours));
    CHECK(page(balanced, 512, 0).visible == 2);   // 4 + 3
}
EVE_TEST(asset_preview_gives_each_group_a_title_row) {
    const auto d = openEnglish(".ase", ase({aseGroup(u"Warm"), aseColour(u"A", "RGB ", {1, 0, 0}), aseColour(u"B", "RGB ", {1, .5f, 0}),
                                            aseEnd(), aseGroup(u"Cool"), aseColour(u"C", "RGB ", {0, 0, 1}),
                                            aseColour(u"D", "RGB ", {0, 1, 1}), aseEnd()}));
    const auto shown = page(d, 512, 0);
    validate(shown.bitmap, 512);
    CHECK(shown.visible == 4 && shown.total == 0 && shown.first == 0);   // two titles and two rows, all fit
    for (const uint32_t colour : {0xff0000u, 0xff8000u, 0x0000ffu, 0x00ffffu}) CHECK(countColour(shown.bitmap, colour) > 1000);
    const auto flat = openEnglish(".ase", ase({aseColour(u"A", "RGB ", {1, 0, 0}), aseColour(u"B", "RGB ", {1, .5f, 0}),
                                               aseColour(u"C", "RGB ", {0, 0, 1}), aseColour(u"D", "RGB ", {0, 1, 1})}));
    CHECK(page(flat, 512, 0).visible == 1);
}
EVE_TEST(asset_preview_scrolls_large_palettes) {
    const auto data = bigPalette(10000);
    const auto d = openEnglish(".gpl", data);
    const auto top = page(d, 512, 0);
    validate(top.bitmap, 512);
    CHECK(top.first == 0 && top.total == 2000 && top.visible > 3 && top.visible < 40);
    CHECK(countColour(top.bitmap, swatchColour(0)) > 1000);
    CHECK(countColour(top.bitmap, swatchColour(5 * (top.visible - 1))) > 1000);   // the last visible row
    CHECK(countColour(top.bitmap, swatchColour(5 * top.visible)) < 10);           // the first hidden row

    const auto middle = page(d, 512, 1234);
    CHECK(middle.first == 1234 && middle.total == 2000 && middle.visible == top.visible);
    CHECK(countColour(middle.bitmap, swatchColour(5 * 1234)) > 1000);
    CHECK(countColour(middle.bitmap, swatchColour(5 * 1233)) < 10);               // the row above has scrolled out
    CHECK(countColour(middle.bitmap, swatchColour(0)) < 10);
    CHECK(!sameBitmap(top.bitmap, middle.bitmap));
    CHECK(sameBitmap(middle.bitmap, page(d, 512, 1234).bitmap));            // rendering is deterministic
    CHECK(!sameBitmap(top.bitmap, page(d, 512, 1).bitmap));

    // `first` is clamped so the final page is full; a later request shows the same page.
    const auto last = page(d, 512, std::numeric_limits<size_t>::max());
    CHECK(last.total == 2000 && last.first + last.visible == last.total);
    CHECK(countColour(last.bitmap, swatchColour(9999)) > 1000 && countColour(last.bitmap, swatchColour(5 * (last.first - 1))) < 10);
    CHECK(page(d, 512, 1999).first == last.first && page(d, 512, last.first).first == last.first);
    CHECK(sameBitmap(last.bitmap, page(d, 512, 1999).bitmap));
    const auto before = page(d, 512, last.first - 1);
    CHECK(before.first + before.visible < before.total);                    // one row earlier, the end is cut off

    // A small palette never scrolls, whatever `first` says.
    const auto tiny = openEnglish(".gpl", bigPalette(10));
    const auto fits = page(tiny, 512, 5);
    CHECK(fits.first == 0 && fits.total == 0);
    CHECK(sameBitmap(fits.bitmap, page(tiny, 512, 0).bitmap));
}
EVE_TEST(asset_empty_palettes_still_render) {
    const std::pair<const char*, Buffer> empties[]{{".gpl", buffer("GIMP Palette\nName: Nothing\n")},
                                                   {".aco", aco({}, true, false)},
                                                   {".ase", ase({})}};
    for (const auto& [ext, data] : empties) {
        check(ext, data);
        CHECK(propertiesOf(ext, data).comment.contains(L"0 colours"));
        const auto d = openEnglish(ext, data);
        const auto shown = page(d, 256, 7);
        CHECK(shown.first == 0 && shown.visible == 0 && shown.total == 0);
        validate(shown.bitmap, 256);
        CHECK(colors(take(d.handler->render_thumbnail(d, 96))) > 1);   // an empty frame, not a blank tile
    }
}

// ---- Limits, properties and text -------------------------------------------------------------------------------
EVE_TEST(asset_palette_caps_and_size_limit) {
    std::string text = "GIMP Palette\nName: Huge\n";
    for (int i = 0; i < 100005; ++i) text += "10 20 30\n";
    const auto d = openEnglish(".gpl", buffer(text));
    CHECK(take(d.handler->read_properties(d)).comment == L"Huge | 100000+ colours | GPL");
    const auto huge = take(asset::parsePalette(".gpl", d.data));
    CHECK(huge.truncated && huge.swatches.size() == asset::maxSwatches);
    validate(take(d.handler->render_thumbnail(d, 96)), 96);
    validate(page(d, 512, 99999).bitmap, 512);

    std::string tooBig = "GIMP Palette\n";
    tooBig.resize(16 * MiB + 1, '#');
    const auto refused = HandlerRegistry{}.open(".gpl", take(IByteStream::fromMemory(bytes(tooBig))));
    CHECK(!refused && refused.error().hr == E_INVALIDARG);
    tooBig.resize(16 * MiB);
    CHECK(HandlerRegistry{}.open(".gpl", take(IByteStream::fromMemory(bytes(tooBig)))).has_value());
}
EVE_TEST(asset_properties_in_english_and_french) {
    const auto data = ase({aseGroup(u"Brand"), aseColour(u"Red", "RGB ", {1, 0, 0}), aseColour(u"Cyan", "CMYK", {1, 0, 0, 0}), aseEnd(),
                           aseGroup(u"Neutral"), aseColour(u"Gray", "Gray", {.5f}), aseEnd(), aseColour(u"Lab", "LAB ", {.5f, 20, -30})});
    const auto english = propertiesOf(".ase", data);
    CHECK(english.comment == L"4 colours | 2 groups | ASE");
    CHECK(detail(english, L"Colours") == L"4" && detail(english, L"Groups") == L"2");
    CHECK(detail(english, L"Colour spaces") == L"RGB, CMYK, Lab, Grayscale");
    CHECK(detail(english, L"Format") == L"Adobe Swatch Exchange (ASE)");

    const auto french = propertiesOf(".ase", data, true);
    CHECK(french.comment == L"4 couleurs | 2 groupes | ASE");
    CHECK(detail(french, L"Couleurs") == L"4" && detail(french, L"Groupes") == L"2");
    CHECK(detail(french, L"Espaces colorim\u00e9triques") == L"RVB, CMJN, Lab, Niveaux de gris");
    const auto fr = openFrench(".ase", data);
    validate(take(fr.handler->render_preview(fr, 384)), 384);

    const auto solo = buffer("GIMP Palette\nName: Solo\nColumns: 4\n1 2 3 only\n");
    const auto oneEnglish = propertiesOf(".gpl", solo);
    CHECK(oneEnglish.comment == L"Solo | 1 colour | GPL" && oneEnglish.columns == 4);
    CHECK(detail(oneEnglish, L"Palette name") == L"Solo" && detail(oneEnglish, L"Format") == L"GIMP palette (GPL)");
    const auto oneFrench = propertiesOf(".gpl", solo, true);
    CHECK(oneFrench.comment == L"Solo | 1 couleur | GPL");
    CHECK(detail(oneFrench, L"Nom de la palette") == L"Solo" && detail(oneFrench, L"Format") == L"Palette GIMP (GPL)");
    const auto swatches = propertiesOf(".aco", acoSample(), true);
    CHECK(detail(swatches, L"Format") == L"Nuancier Photoshop (ACO)");
    CHECK(detail(swatches, L"Espaces colorim\u00e9triques") == L"RVB, HSB, CMJN, Lab, Niveaux de gris, Couleurs nomm\u00e9es");
}
EVE_TEST(asset_french_covers_every_palette_message) {
    const auto reject = [](std::string_view ext, const Buffer& data, std::string_view message) {
        const auto result = asset::parsePalette(ext, data);
        CHECK(!result && result.error().message == message);
        translated(result.error().message);
    };
    reject(".gpl", buffer("hello"), "Not a GIMP palette");
    reject(".aco", Out{}.u16(5).u16(0).data, "Not a Photoshop swatch file");
    reject(".ase", buffer("XXXXXXXXXXXX"), "Not an Adobe Swatch Exchange file");
    reject(".ase", buffer("ASEF"), "The swatch file is truncated");
    reject(".xyz", buffer("GIMP Palette"), "Not a palette file");
    auto none = aco({}, true, false);
    putBE(none, 2, 5, 2);
    reject(".aco", none, "The swatch list is truncated");
    for (const std::string_view message : {"Cannot draw the palette", "Out of memory while reading the palette"}) translated(message);

    // Labels and words drawn by the palette code.
    const auto french = take(Language::parse("fr"));
    for (const std::wstring_view word : {L"Palette name", L"Colours", L"Groups", L"Colour spaces", L"colour", L"colours", L"group", L"groups",
                                         L"Grayscale", L"Named colours", L"GIMP palette", L"Photoshop swatches", L"Empty palette",
                                         L"more colours"})
        CHECK(french.text(word) != word);
    const auto english = take(Language::parse("en"));
    CHECK(english.text(L"Empty palette") == L"Empty palette");
}
EVE_TEST(asset_names_are_sanitised_in_binary_palettes) {
    const auto palette = parse(".ase", ase({aseColour(u"A\u202eB\u0001C", "RGB ", {1, 0, 0}),
                                            aseColour(u"Lone \xd83d end", "RGB ", {0, 1, 0}),
                                            aseColour(u"Smile \xd83d\xde00", "RGB ", {0, 0, 1}),
                                            aseColour(std::u16string(5000, u'z'), "RGB ", {1, 1, 1})}));
    CHECK(palette.swatches.size() == 4);
    CHECK(palette.swatches[0].name == L"A?B?C");
    CHECK(palette.swatches[1].name == L"Lone \ufffd end");
    CHECK(palette.swatches[2].name == L"Smile \U0001F600");
    CHECK(palette.swatches[3].name.size() == 121 && palette.swatches[3].name.back() == L'\u2026');
}

// ---- Rejection and robustness ----------------------------------------------------------------------------------
EVE_TEST(asset_palette_probe_rejects_foreign_content) {
    const auto* handler = HandlerRegistry{}.lookup(".gpl");
    CHECK(handler && handler->name() == "PaletteHandler");
    const auto png = solidPng(4, 4, 0xff0000);
    const auto gplData = gplSample(), acoData = acoSample(), aseData = aseSample();
    for (const std::string_view ext : {".gpl", ".aco", ".ase"}) {
        CHECK(!handler->probe(ext, png) && !handler->probe(ext, Bytes{}));
        CHECK(!handler->probe(ext, bytes("just some text that is nothing like a palette")));
        const auto refused = HandlerRegistry{}.open(std::string(ext), take(IByteStream::fromMemory(png)));
        CHECK(!refused && refused.error().hr == WINCODEC_ERR_UNKNOWNIMAGEFORMAT);
    }
    CHECK(handler->probe(".gpl", gplData) && handler->probe(".aco", acoData) && handler->probe(".ase", aseData));
    // Each format is only accepted under its own extension.
    CHECK(!handler->probe(".gpl", aseData) && !handler->probe(".gpl", acoData));
    CHECK(!handler->probe(".aco", gplData) && !handler->probe(".aco", aseData));
    CHECK(!handler->probe(".ase", gplData) && !handler->probe(".ase", acoData));
    // Signature details: the GIMP header must start the file; ACO needs version 1 or 2 and a known colour space.
    CHECK(!handler->probe(".gpl", bytes("x GIMP Palette\n1 2 3\n")) && handler->probe(".gpl", bytes("\n\nGIMP Palette\n")));
    CHECK(!handler->probe(".aco", Out{}.u16(3).u16(0).data) && handler->probe(".aco", Out{}.u16(1).u16(0).data));
    CHECK(!handler->probe(".aco", Out{}.u16(1).u16(1).u16(0x00ff).u16(0).u16(0).u16(0).u16(0).data));
    CHECK(!handler->probe(".aco", Out{}.u16(1).u16(1).u16(0).data));
    CHECK(!handler->probe(".ase", Out{}.text("ASEF").u16(1).data));
}
EVE_TEST(asset_truncated_palettes_never_crash) {
    const std::pair<const char*, Buffer> samples[]{{".gpl", gplSample()}, {".aco", acoSample()}, {".ase", aseSample()}};
    for (const auto& [ext, full] : samples) {
        for (size_t n = 0; n <= full.size(); ++n) {
            const Buffer cut(full.begin(), full.begin() + static_cast<ptrdiff_t>(n));
            (void)asset::parsePalette(ext, cut);
            (void)asset::looksLikePalette(ext, cut);
            if (n == 0 || n % 5 != 0) continue;
            auto doc = HandlerRegistry{}.open(ext, take(IByteStream::fromMemory(cut)));
            if (!doc) continue;
            (void)doc->handler->read_properties(*doc);
            (void)doc->handler->render_thumbnail(*doc, 48);
            (void)doc->handler->render_preview_page(*doc, 128, n);
        }
    }
}
EVE_TEST(asset_fuzzed_palettes_never_crash) {
    fuzz(".gpl", gplSample(), 96);
    fuzz(".aco", acoSample(), 96);
    fuzz(".ase", aseSample(), 96);
    // Random scroll positions and sizes on valid and damaged palettes.
    std::mt19937 rng(11);
    const std::pair<const char*, Buffer> samples[]{{".gpl", bigPalette(800)}, {".aco", acoSample()}, {".ase", aseSample()}};
    for (const auto& [ext, data] : samples) {
        const auto d = openEnglish(ext, data);
        for (int i = 0; i < 24; ++i) {
            const UINT side = 1 + rng() % 700;
            const size_t first = i % 3 == 0 ? std::numeric_limits<size_t>::max() - rng() % 3 : rng() % 400;
            const auto shown = page(d, side, first);
            validate(shown.bitmap, side);
            CHECK(shown.total == 0 || shown.first + shown.visible <= shown.total);
        }
    }
}
EVE_TEST(asset_palette_handler_is_registered_and_caches_the_parse) {
    const auto* handler = HandlerRegistry{}.lookup(".gpl");
    CHECK(handler && handler->name() == "PaletteHandler");
    for (const std::string_view ext : {".gpl", ".aco", ".ase"}) {
        CHECK(HandlerRegistry{}.lookup(ext) == handler);
        CHECK(std::ranges::contains(handler->extensions(), ext));
    }
    CHECK(HandlerRegistry{}.lookup(".ASE") == handler);
    const auto d = openEnglish(".gpl", gplSample());
    CHECK(!d.cache);
    take(d.handler->read_properties(d));
    const auto cached = d.cache;
    CHECK(cached);
    validate(take(d.handler->render_thumbnail(d, 64)), 64);
    validate(page(d, 128, 3).bitmap, 128);
    CHECK(d.cache == cached);   // one parse serves every render of the document
}
