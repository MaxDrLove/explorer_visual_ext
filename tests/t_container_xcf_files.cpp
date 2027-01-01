#include "t_container_xcf.h"
#include <cmath>
#include <limits>

// GIMP .xcf: the facts of the image, its limits, damaged and hostile files, and files too big to be read whole.
namespace {
using namespace tests;
using namespace tests::container;
using namespace eve;

constexpr uint64_t KiBytes = 1024, MiBytes = 1024 * KiBytes, GiBytes = 1024 * MiBytes;
using Dpi = std::pair<float, float>;

void require(bool condition, const std::string& what) {
    if (!condition) throw std::runtime_error(what);
}
std::vector<std::wstring> labelsOf(const Properties& p) {
    std::vector<std::wstring> out;
    for (const auto& entry : p.details) out.push_back(entry.first);
    return out;
}
Buffer cut(const Buffer& file, size_t size) { return Buffer(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(size)); }

XcfSpec grayImage() {
    XcfSpec spec;
    spec.w = 64;
    spec.h = 48;
    spec.base = 1;
    spec.layers = {layerOf("Glass", 20, 20, 3, {200, 128}, 4, 4), layerOf("Background", 64, 48, 2, {90})};
    return spec;
}

// Two layers of 70 x 70 (2 x 2 tiles each): a red one with a mask over a blue one.
XcfSpec damageable(Coding coding, unsigned version = 8) {
    XcfSpec spec;
    spec.version = version;
    spec.w = spec.h = 70;
    spec.coding = coding;
    auto top = rgbaLayer("Top", 70, 70, {255, 0, 0, 128});
    top.mask = [](uint32_t x, uint32_t) { return Pixel{static_cast<uint8_t>(x < 35 ? 255 : 100)}; };
    spec.layers = {top, rgbLayer("Bottom", 70, 70, blue)};
    return spec;
}
}

EVE_TEST(container_xcf_tells_the_facts_of_the_image) {
    if (!handled(".xcf")) return;
    XcfSpec spec = grayImage();
    spec.resolution = Dpi{300.0f, 300.0f};
    spec.comment = "Made with GIMP";
    auto p = propertiesOf(xcf(spec));
    const std::vector<std::wstring> all{L"Image size", L"Layers",    L"Color mode",  L"Resolution",
                                        L"Comment",    L"Precision", L"Compression", L"Version"};
    CHECK(labelsOf(p) == all);
    CHECK(detail(p, L"Image size") == L"64 x 48" && detail(p, L"Layers") == L"2");
    CHECK(detail(p, L"Color mode") == L"Grayscale" && detail(p, L"Resolution") == L"300 dpi");
    CHECK(detail(p, L"Comment") == L"Made with GIMP" && p.comment == L"Made with GIMP");
    CHECK(detail(p, L"Precision") == L"8-bit" && detail(p, L"Compression") == L"zlib" && detail(p, L"Version") == L"XCF v011");
    CHECK(p.width == 64 && p.height == 48 && p.channels == 2);

    // What the file does not say is left out.
    spec.resolution.reset();
    spec.comment.clear();
    p = propertiesOf(xcf(spec));
    const std::vector<std::wstring> basic{L"Image size", L"Layers", L"Color mode", L"Precision", L"Compression", L"Version"};
    CHECK(labelsOf(p) == basic && p.comment.empty());
}

EVE_TEST(container_xcf_nothing_to_draw_is_a_card) {
    if (!handled(".xcf")) return;
    const auto nothing = [](const char* why, auto change) {
        XcfSpec spec = grayImage();
        change(spec);
        expectCard(xcf(spec), L"No visible layers", why);
    };
    nothing("no layers", [](XcfSpec& spec) { spec.layers.clear(); });
    nothing("hidden layers", [](XcfSpec& spec) { for (auto& layer : spec.layers) layer.visible = false; });
    nothing("transparent layers", [](XcfSpec& spec) { for (auto& layer : spec.layers) layer.opacity = 0; });
    nothing("layers beyond the canvas", [](XcfSpec& spec) { for (auto& layer : spec.layers) layer.x = 1000; });
    nothing("floating selections", [](XcfSpec& spec) { for (auto& layer : spec.layers) layer.floating = true; });
    nothing("groups only", [](XcfSpec& spec) { spec.layers = {groupLayer("Empty", 1)}; });
    XcfSpec none = grayImage();
    none.layers.clear();
    CHECK(detail(propertiesOf(xcf(none)), L"Layers") == L"0");
}

EVE_TEST(container_xcf_compression_comes_from_the_image_properties) {
    if (!handled(".xcf")) return;
    // Without the property GIMP wrote the tiles as they are; an empty property says nothing either.
    XcfSpec plain = threeLayers(11, Coding::raw);
    plain.codingProperty = false;
    for (const bool empty : {false, true}) {
        if (empty) plain.extra = {{17, {}}};
        const auto file = xcf(plain);
        const auto p = propertiesOf(file);
        require(detail(p, L"Compression") == L"None" && !hasDetail(p, L"Note"), "a file without the compression property");
        expectThreeLayers(thumbnailOf(gimp(file)));
    }
    // Fractal compression was never finished and later values do not exist: the picture is not drawn.
    for (const uint32_t code : {3u, 4u, 9u, 255u})
        expectCard(xcf(threeLayers(11, static_cast<Coding>(code))), L"This compression is not supported", std::format("compression {}", code));
    CHECK(detail(propertiesOf(xcf(threeLayers(11, Coding::fractal))), L"Compression") == L"Fractal");
}

EVE_TEST(container_xcf_resolution_is_shown_in_dots_per_inch) {
    if (!handled(".xcf")) return;
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    struct Case {
        float x, y;
        std::wstring_view shown;
    };
    const Case cases[]{{300, 300, L"300 dpi"},       {72, 72, L"72 dpi"},        {300, 150, L"300 x 150 dpi"},
                       {72.5f, 72.5f, L"72.5 dpi"},  {96, 96.005f, L"96 dpi"},   {96, 96.5f, L"96 x 96.5 dpi"},
                       {1, 1, L"1 dpi"},             {99999, 99999, L"99999 dpi"}, {nan, 72, L""},
                       {72, nan, L""},               {inf, inf, L""},            {0, 72, L""},
                       {72, 0, L""},                 {-1, -1, L""},              {100000, 100000, L""},
                       {1e30f, 1e30f, L""}};
    for (const auto& c : cases) {
        XcfSpec spec = threeLayers();
        spec.resolution = Dpi{c.x, c.y};
        const auto p = propertiesOf(xcf(spec));
        const auto context = std::format("{} x {} dpi", c.x, c.y);
        expectDetail(p, L"Resolution", c.shown, context);
        require(hasDetail(p, L"Resolution") == !c.shown.empty(), context + ": the row is left out when the resolution cannot be used");
    }

    // A property too short for two floats is skipped and the ones behind it are still read.
    XcfSpec shorter = threeLayers();
    shorter.extra = {{19, xcfWords({xcfBits(300)})}, {21, xcfParasite("gimp-comment", "still read")}};
    const auto p = propertiesOf(xcf(shorter));
    CHECK(!hasDetail(p, L"Resolution") && detail(p, L"Comment") == L"still read");
}

EVE_TEST(container_xcf_comment_is_the_gimp_comment_parasite) {
    if (!handled(".xcf")) return;
    const auto commentOf = [](const XcfSpec& spec) { return detail(propertiesOf(xcf(spec)), L"Comment"); };
    XcfSpec spec = threeLayers();
    spec.comment = "   Padded   ";
    CHECK(commentOf(spec) == L"Padded");
    spec.comment = "Caf\xc3\xa9 \xe2\x80\x93 UTF-8";
    CHECK(commentOf(spec) == L"Caf\u00e9 \u2013 UTF-8");
    spec.comment = "Caf\xe9 in Latin-1";
    CHECK(commentOf(spec) == L"Caf\u00e9 in Latin-1");
    spec.comment = std::string("visible\0hidden", 14);
    CHECK(commentOf(spec) == L"visible");
    spec.comment = "Two\nlines\tof text";
    const auto lines = commentOf(spec);
    CHECK(lines.find_first_of(L"\n\t") == std::wstring::npos && lines.starts_with(L"Two") && lines.ends_with(L"of text"));

    // The row is cut at 160 characters, the comment of the properties at 400.
    spec.comment = std::string(300, 'x');
    auto p = propertiesOf(xcf(spec));
    CHECK(detail(p, L"Comment").size() == 161 && detail(p, L"Comment").back() == L'\u2026' && p.comment.size() == 300);
    spec.comment = std::string(500, 'y');
    p = propertiesOf(xcf(spec));
    CHECK(p.comment.size() == 401 && p.comment.back() == L'\u2026');

    // Up to 64 KiB (the terminating NUL included) is read, more is not trusted.
    spec.comment = std::string(65535, 'a');
    CHECK(commentOf(spec).size() == 161);
    spec.comment = std::string(65536, 'a');
    p = propertiesOf(xcf(spec));
    CHECK(!hasDetail(p, L"Comment") && p.comment.empty() && detail(p, L"Layers") == L"3");
    expectThreeLayers(thumbnailOf(gimp(xcf(spec))));

    // The comment can follow other parasites, but not more than 256 of them.
    spec = threeLayers();
    spec.parasites = {{"gimp-image-grid", "(style solid)"}, {"exif-data", std::string(500, 'e')}, {"gimp-comment", "after the others"}};
    CHECK(commentOf(spec) == L"after the others");
    spec.parasites.clear();
    for (int i = 0; i < 200; ++i) spec.parasites.emplace_back(std::format("parasite-{}", i), "data");
    spec.parasites.emplace_back("gimp-comment", "behind 200");
    CHECK(commentOf(spec) == L"behind 200");
    for (int i = 0; i < 100; ++i) spec.parasites.emplace_back(std::format("more-{}", i), "data");
    spec.parasites.emplace_back("gimp-comment", "behind 300");
    CHECK(commentOf(spec) == L"behind 200");
    spec.parasites = {{"gimp-image-grid", "(style solid)"}, {"icc-profile", std::string(5000, 'i')}};
    CHECK(commentOf(spec).empty());

    // A parasite that claims more data than the property holds ends the list.
    Buffer cutShort;
    appendInt(cutShort, 13, 4, false);
    append(cutShort, "gimp-comment");
    cutShort.push_back(std::byte{0});
    appendInt(cutShort, 1, 4, false);
    appendInt(cutShort, 1000, 4, false);
    append(cutShort, "short");
    XcfSpec lying = threeLayers();
    lying.extra = {{21, cutShort}};
    p = propertiesOf(xcf(lying));
    CHECK(!hasDetail(p, L"Comment") && !hasDetail(p, L"Note"));
    expectThreeLayers(thumbnailOf(gimp(xcf(lying))));
}

EVE_TEST(container_xcf_user_unit_property_has_a_wrong_length) {
    if (!handled(".xcf")) return;
    // GIMP declares a length that does not match what it writes: the fields themselves say where the property ends.
    for (const uint32_t length : {0u, 8u, 60u}) {
        XcfSpec spec = threeLayers();
        spec.userUnit = true;
        spec.userUnitLength = length;
        spec.resolution = Dpi{300.0f, 300.0f};
        spec.comment = "after the unit";
        spec.extra = {{999, Buffer(8, std::byte{1})}};
        const auto context = std::format("declared length {}", length);
        const auto file = xcf(spec);
        const auto p = propertiesOf(file);
        expectDetail(p, L"Comment", L"after the unit", context);
        expectDetail(p, L"Resolution", L"300 dpi", context);
        require(!hasDetail(p, L"Note"), context + ": unexpected note");
        expectThreeLayers(thumbnailOf(gimp(file)));
    }
    // A length that reaches beyond the file, or names that do, are corruption.
    XcfSpec huge = threeLayers();
    huge.userUnit = true;
    huge.userUnitLength = 0x7fffffff;
    CHECK(failureOf(xcf(huge)) == "Corrupt GIMP file");
    XcfSpec lying = threeLayers();
    lying.extra = {{24, xcfWords({xcfBits(25.4f), 2, 0x7fffffff})}};
    CHECK(failureOf(xcf(lying)) == "Corrupt GIMP file");
}

EVE_TEST(container_xcf_skips_the_properties_it_does_not_know) {
    if (!handled(".xcf")) return;
    XcfSpec spec = threeLayers();
    spec.extra = {{999, Buffer(1000, std::byte{0x55})}, {3, xcfWords({0})}, {27, Buffer(37, std::byte{9})}, {0x7ffffff0, {}}};
    for (auto& layer : spec.layers) {
        layer.extra = {{998, Buffer(33, std::byte{0x7f})}, {9, xcfWords({1})}, {10, xcfWords({1})}, {18, xcfWords({7})}};
        layer.name = std::string(10000, 'n');   // names beyond 4 KiB are skipped, not copied
    }
    const auto file = xcf(spec);
    require(!hasDetail(propertiesOf(file), L"Note"), "unknown properties");
    expectThreeLayers(thumbnailOf(gimp(file)));
}

EVE_TEST(container_xcf_property_lists_are_bounded) {
    if (!handled(".xcf")) return;
    const std::pair<uint32_t, Buffer> nothing{999, {}};
    XcfSpec spec = threeLayers();
    spec.extra.assign(4000, nothing);
    expectThreeLayers(thumbnailOf(gimp(xcf(spec))));
    spec.extra.assign(4200, nothing);
    CHECK(failureOf(xcf(spec)) == "Corrupt GIMP file");
    spec = threeLayers();
    spec.layers[1].extra.assign(4000, nothing);
    expectThreeLayers(thumbnailOf(gimp(xcf(spec))));
    spec.layers[1].extra.assign(4200, nothing);
    CHECK(failureOf(xcf(spec)) == "Corrupt GIMP file");
}

EVE_TEST(container_xcf_colour_maps_are_bounded) {
    if (!handled(".xcf")) return;
    // 300 colours are declared: the first 256 can be used.
    XcfSpec big;
    big.base = 2;
    big.w = 256;
    big.h = 4;
    for (int i = 0; i < 300; ++i) big.palette.push_back({static_cast<uint8_t>(i), static_cast<uint8_t>(255 - i % 256), 7});
    auto ramp = layerOf("Ramp", 256, 4, 4, {});
    ramp.paint = [](uint32_t x, uint32_t) { return Pixel{static_cast<uint8_t>(x)}; };
    big.layers = {ramp};
    const auto ramped = thumbnailOf(gimp(xcf(big)), 256);
    CHECK(ramped.width == 256 && ramped.height == 4);
    for (const int x : {0, 10, 128, 255}) expectPixel(ramped, static_cast<UINT>(x), 2, {x, 255 - x, 7, 255});

    // The count says 100 but the property holds 10 colours: the others stay black.
    Buffer ten = xcfWords({100});
    for (int i = 0; i < 30; ++i) ten.push_back(static_cast<std::byte>(40 + i * 3));
    XcfSpec short10;
    short10.base = 2;
    short10.w = 64;
    short10.h = 2;
    short10.extra = {{1, ten}};
    auto index = layerOf("Index", 64, 2, 4, {});
    index.paint = [](uint32_t x, uint32_t) { return Pixel{static_cast<uint8_t>(x)}; };
    short10.layers = {index};
    const auto doc = gimp(xcf(short10));
    const auto thumb = thumbnailOf(doc);
    expectPixel(thumb, 5, 0, {40 + 3 * 15, 40 + 3 * 16, 40 + 3 * 17, 255});
    expectPixel(thumb, 9, 1, {40 + 3 * 27, 40 + 3 * 28, 40 + 3 * 29, 255});
    expectPixel(thumb, 10, 0, {0, 0, 0, 255});
    expectPixel(thumb, 50, 1, {0, 0, 0, 255});

    // A colour map property too short for its count is ignored.
    short10.extra = {{1, Buffer(2, std::byte{9})}};
    expectPixel(thumbnailOf(gimp(xcf(short10))), 5, 0, {0, 0, 0, 255});
}

EVE_TEST(container_xcf_canvases_beyond_16_megapixels_get_a_card) {
    if (!handled(".xcf")) return;
    struct Size {
        uint32_t w, h;
    };
    const Size sizes[]{{4097, 4096}, {4096, 4097}, {5000, 4000}, {1, 40000}, {40000, 1}, {32769, 1}, {1, 32769}, {1u << 20, 1u << 20}};
    for (const auto& size : sizes) {
        XcfSpec spec;
        spec.w = size.w;
        spec.h = size.h;
        spec.layers = {layerOf("Corner", 128, 128, 0, {200, 40, 40, 0})};
        const auto file = xcf(spec);
        const auto context = std::format("a canvas of {} x {}", size.w, size.h);
        expectCard(file, L"The image is too large to draw", context);
        expectDetail(propertiesOf(file), L"Image size", std::format(L"{} x {}", size.w, size.h), context);
    }
    // Sides beyond 2^20 cannot be an XCF file at all.
    XcfSpec absurd;
    absurd.w = (1u << 20) + 1;
    absurd.layers = {layerOf("Corner", 8, 8, 0, {})};
    CHECK(failureOf(xcf(absurd)) == "Corrupt GIMP file");

    // 4096 x 4096 is exactly the 16 MP that can be drawn; the layer covers a corner of it.
    XcfSpec exact;
    exact.w = exact.h = 4096;
    exact.layers = {layerOf("Corner", 128, 128, 0, {200, 40, 40, 0})};
    const auto doc = gimp(xcf(exact));
    CHECK(!hasDetail(propertiesOf(doc), L"Note"));
    const auto thumb = thumbnailOf(doc);
    CHECK(thumb.width == 256 && thumb.height == 256);
    expectPixel(thumb, 3, 3, {200, 40, 40, 255}, 3);
    expectPixel(thumb, 100, 100, {0, 0, 0, 0});

    // Very thin canvases are fine as long as they have few pixels.
    for (const bool wide : {true, false}) {
        XcfSpec thin;
        thin.base = 1;
        thin.coding = Coding::rle;
        thin.w = wide ? 32768 : 1;
        thin.h = wide ? 1 : 32768;
        thin.layers = {layerOf("Strip", thin.w, thin.h, 2, {200})};
        const auto strip = gimp(xcf(thin));
        CHECK(!hasDetail(propertiesOf(strip), L"Note"));
        validate(thumbnailOf(strip), 256);
    }
}

EVE_TEST(container_xcf_layer_count_is_bounded) {
    if (!handled(".xcf")) return;
    for (const size_t count : {512u, 513u, 600u}) {
        XcfSpec spec;
        spec.w = spec.h = 16;
        spec.coding = Coding::raw;
        for (size_t i = 0; i < count; ++i) spec.layers.push_back(rgbaLayer("Layer", 16, 16, {static_cast<uint8_t>(i), 0, 0, 255}));
        spec.layers[0] = rgbaLayer("Top", 16, 16, {10, 20, 30, 255});
        const auto file = xcf(spec);
        const auto context = std::format("{} layers", count);
        if (count == 512) {
            const auto p = propertiesOf(file);
            expectDetail(p, L"Layers", L"512", context);
            require(!hasDetail(p, L"Note"), context + ": unexpected note");
            expectPixel(thumbnailOf(gimp(file)), 5, 5, {10, 20, 30, 255});
        } else {
            expectCard(file, L"The image is too complex to draw", context);
            expectDetail(propertiesOf(file), L"Layers", L"512+", context);
        }
    }
}

EVE_TEST(container_xcf_tile_budget_bounds_the_work) {
    if (!handled(".xcf")) return;
    // A 1 x 32768 canvas has 512 tiles per layer: 78 layers are 39936 tiles, 79 are 40448 (the limit is 40000).
    const auto stack = [](size_t layers) {
        XcfSpec spec;
        spec.version = 8;
        spec.base = 1;
        spec.w = 1;
        spec.h = 32768;
        spec.coding = Coding::raw;
        for (size_t i = 0; i < layers; ++i) spec.layers.push_back(layerOf("Slab", 1, 32768, 2, {static_cast<uint8_t>(200 - i)}));
        return xcf(spec);
    };
    const auto start = std::chrono::steady_clock::now();
    const auto inside = stack(78), beyond = stack(79);
    const auto drawn = noteOf(inside);
    std::cout << "tile budget: 78 layers -> '" << narrow(drawn) << "' after " << seconds(start) << " s" << std::endl;
    CHECK(drawn.empty() || drawn == L"Reading took too long");
    if (drawn.empty()) expectPixel(thumbnailOf(gimp(inside)), 0, 100, {200, 200, 200, 255});
    const auto refused = noteOf(beyond);
    CHECK(refused == L"The image is too complex to draw" || refused == L"Reading took too long");
    CHECK(seconds(start) < 20);
}

EVE_TEST(container_xcf_damaged_tiles_give_a_card_with_the_facts) {
    if (!handled(".xcf")) return;
    struct Damage {
        const char* what;
        std::function<Buffer(const Buffer&, const XcfMap&)> apply;
        std::optional<Coding> only;
    };
    // Layer 0 (with its mask) and layer 1 have four tiles each: tiles 0-3 are the colours of the top layer, 4-7 its mask.
    const std::vector<Damage> damages{
        {"an RLE run longer than the tile", [](const Buffer& f, const XcfMap& m) { return patched(f, m.tiles[0], 0x7fffff, 3); }, Coding::rle},
        {"an RLE literal longer than the tile", [](const Buffer& f, const XcfMap& m) { return patched(f, m.tiles[0], 0x80ffff, 3); }, Coding::rle},
        {"a zlib stream without a header", [](const Buffer& f, const XcfMap& m) { return patched(f, m.tiles[0], 0, 2); }, Coding::zlib},
        {"a tile pointer of 0", [](const Buffer& f, const XcfMap& m) { return patched(f, m.tileSlots[0], 0); }, std::nullopt},
        {"a tile pointer beyond the file", [](const Buffer& f, const XcfMap& m) { return patched(f, m.tileSlots[1], f.size() + 5000); }, std::nullopt},
        {"a tile pointer at the end of the file", [](const Buffer& f, const XcfMap& m) { return patched(f, m.tileSlots[3], f.size()); }, std::nullopt},
        {"a hierarchy of another width", [](const Buffer& f, const XcfMap& m) { return patched(f, m.hierarchies[0], 71); }, std::nullopt},
        {"a hierarchy of another height", [](const Buffer& f, const XcfMap& m) { return patched(f, m.hierarchies[0] + 4, 69); }, std::nullopt},
        {"a hierarchy of other pixels", [](const Buffer& f, const XcfMap& m) { return patched(f, m.hierarchies[0] + 8, 3); }, std::nullopt},
        {"a hierarchy without levels", [](const Buffer& f, const XcfMap& m) { return patched(f, m.hierarchies[0] + 12, 0); }, std::nullopt},
        {"a level of another width", [](const Buffer& f, const XcfMap& m) { return patched(f, m.levels[0], 69); }, std::nullopt},
        {"a level of another height", [](const Buffer& f, const XcfMap& m) { return patched(f, m.levels[0] + 4, 71); }, std::nullopt},
        {"a mask of another width", [](const Buffer& f, const XcfMap& m) { return patched(f, m.hierarchies[1] - 41, 71); }, std::nullopt},
        {"a mask without hierarchy", [](const Buffer& f, const XcfMap& m) { return patched(f, m.hierarchies[1] - 4, 0); }, std::nullopt},
        {"a mask hierarchy of colour pixels", [](const Buffer& f, const XcfMap& m) { return patched(f, m.hierarchies[1] + 8, 3); }, std::nullopt},
        {"a mask level of another height", [](const Buffer& f, const XcfMap& m) { return patched(f, m.levels[1] + 4, 71); }, std::nullopt},
        {"a tile list cut short", [](const Buffer& f, const XcfMap& m) { return cut(f, m.levels[2] + 14); }, std::nullopt},
        {"a last tile cut short", [](const Buffer& f, const XcfMap& m) { return cut(f, m.tiles.back() + 2); }, std::nullopt},
    };
    for (const auto coding : {Coding::raw, Coding::rle, Coding::zlib}) {
        XcfMap map;
        const auto file = xcf(damageable(coding), &map);
        require(map.tiles.size() == 12 && map.hierarchies.size() == 3, "the layout of the damageable file");
        require(failureOf(file).empty() && noteOf(file).empty(), "the intact file reads");
        const auto thumb = thumbnailOf(gimp(file), 70);
        expectPixel(thumb, 10, 10, {128, 0, 127, 255});
        expectPixel(thumb, 50, 10, {50, 0, 205, 255}, 3);
        for (const auto& damage : damages) {
            if (damage.only && *damage.only != coding) continue;
            expectCard(damage.apply(file, map), corrupt, std::format("{} ({} tiles)", damage.what, int(coding)));
        }
    }
}

EVE_TEST(container_xcf_damage_that_is_never_read_is_not_noticed) {
    if (!handled(".xcf")) return;
    // A hidden layer and one beyond the canvas are not drawn: whatever their tiles hold is never looked at.
    XcfSpec spec = threeLayers(8);
    spec.layers[0].visible = false;
    spec.layers[1].x = 5000;
    XcfMap map;
    auto file = xcf(spec, &map);
    putBE(file, map.tileSlots[0], 0);
    putBE(file, map.hierarchies[0], 0xffffffff);
    putBE(file, map.hierarchies[1], 7);
    putBE(file, map.levels[1] + 4, 0xffffffff);
    const auto doc = gimp(file);
    require(!hasDetail(propertiesOf(doc), L"Note"), "damage in layers that are not drawn");
    const auto thumb = thumbnailOf(doc);
    expectPixel(thumb, 25, 18, bluePixel);
    expectPixel(thumb, 10, 10, bluePixel);
}

EVE_TEST(container_xcf_hostile_headers_and_layers_are_refused) {
    if (!handled(".xcf")) return;
    XcfMap map;
    const auto file = xcf(threeLayers(8), &map);
    CHECK(failureOf(file).empty());
    const size_t layer = map.layers[1];
    struct Patch {
        const char* what;
        size_t at;
        uint64_t value;
    };
    // Offsets of XCF 8: the width is at 14, the height at 18, the colour mode at 22 and the first property at 30.
    const Patch patches[]{{"image width 0", 14, 0},
                          {"image height 0", 18, 0},
                          {"image width 2^20 + 1", 14, 0x100001},
                          {"image height 2^20 + 1", 18, 0x100001},
                          {"image width 2^32 - 1", 14, 0xffffffff},
                          {"colour mode 3", 22, 3},
                          {"colour mode 2^32 - 1", 22, 0xffffffff},
                          {"property length beyond the file", 34, 0x7fffffff},
                          {"property length of 2^32 - 1", 34, 0xffffffff},
                          {"layer width 0", layer, 0},
                          {"layer height 0", layer + 4, 0},
                          {"layer width 2^20 + 1", layer, 0x100001},
                          {"layer height 2^20 + 1", layer + 4, 0x100001},
                          {"layer type 6", layer + 8, 6},
                          {"layer type 2^32 - 1", layer + 8, 0xffffffff},
                          {"layer name longer than the file", layer + 12, 0x7fffffff}};
    for (const auto& patch : patches) {
        const auto failure = failureOf(patched(file, patch.at, patch.value));
        require(failure == "Corrupt GIMP file", std::format("{}: '{}'", patch.what, failure));
    }

    // Pointers beyond the end of the file, in both pointer sizes.
    CHECK(failureOf(patched(file, map.layerList, file.size() + 100)) == "Truncated file");
    CHECK(failureOf(patched(file, map.layerList + 4, 0xfffffff0)) == "Truncated file");
    XcfMap wide;
    const auto file64 = xcf(threeLayers(11), &wide);
    CHECK(failureOf(file64).empty());
    for (const uint64_t value : {file64.size() + 1ull, 0x100000000ull, 0x8000000000000000ull, 0xffffffffffffff00ull})
        require(failureOf(patched(file64, wide.layerList, value, 8)) == "Truncated file", std::format("layer pointer {:x}", value));
    // The same in the pointers of hierarchies and tiles: the picture is given up, the facts stay.
    expectCard(patched(file64, wide.tileSlots[2], 0xffffffffffffffffull, 8), corrupt, "tile pointer -1");
    expectCard(patched(file64, wide.tileSlots[2], 0x8000000000000000ull, 8), corrupt, "tile pointer 2^63");
    expectCard(patched(file64, wide.layers[2] + 4 + 4 + 4 + 4 + 7 + 12 + 12 + 16 + 8, 0x4000000000000000ull, 8), L"Truncated file",
               "hierarchy pointer 2^62");
}

EVE_TEST(container_xcf_layers_of_any_size_cost_only_what_is_visible) {
    if (!handled(".xcf")) return;
    // A layer declared with 2^20 x 2^20 pixels would need 268 million tile pointers: refused before any is read.
    XcfMap map;
    auto file = xcf(threeLayers(8), &map);
    for (const size_t at : {map.layers[0], map.hierarchies[0], map.levels[0]}) {
        putBE(file, at, 1u << 20);
        putBE(file, at + 4, 1u << 20);
    }
    expectCard(file, L"The image is too complex to draw", "a layer of 2^20 x 2^20");

    // Strips far longer than the canvas: only the first tile is read, the pointers of the others are never looked at.
    for (const bool wide : {true, false}) {
        XcfSpec spec;
        spec.version = 8;
        spec.coding = Coding::rle;
        const uint32_t w = wide ? 70000 : 1, h = wide ? 1 : 70000;
        spec.layers = {layerOf("Strip", w, h, 0, {10, 200, 30, 0}), rgbLayer("Floor", 40, 30, blue)};
        XcfMap strips;
        auto strip = xcf(spec, &strips);
        const size_t tiles = size_t((w + 63) / 64) * size_t((h + 63) / 64);
        require(strips.tileSlots.size() == tiles + 1, "the layout of the strip");
        for (size_t i = 1; i < tiles; ++i) putBE(strip, strips.tileSlots[i], i % 2 ? 0 : 0xffffffff);
        const auto doc = gimp(strip);
        require(!hasDetail(propertiesOf(doc), L"Note"), "a strip with damaged tiles far away");
        const auto thumb = thumbnailOf(doc);
        expectPixel(thumb, 0, 0, {10, 200, 30, 255});
        expectPixel(thumb, wide ? 30 : 0, wide ? 0 : 20, {10, 200, 30, 255});
        expectPixel(thumb, wide ? 5 : 1, wide ? 1 : 5, bluePixel);
    }

    // A layer much larger than the canvas is clipped to it: a 1000 x 1000 layer shows through 100 x 30 pixels.
    XcfSpec clipped;
    clipped.w = 100;
    clipped.h = 30;
    clipped.coding = Coding::rle;
    auto big = layerOf("Big", 1000, 1000, 0, {}, -900, -950);
    big.paint = [](uint32_t x, uint32_t y) { return Pixel{static_cast<uint8_t>(x / 4), static_cast<uint8_t>(y / 4), 99, 0}; };
    clipped.layers = {big};
    XcfMap bigMap;
    auto bigFile = xcf(clipped, &bigMap);
    size_t unread = 0;
    for (size_t i = 0; i < bigMap.tileSlots.size(); ++i) {
        // Tile columns 14-15 and rows 14-15 cover x 896-1023 and y 896-1023: the only ones the canvas can show.
        const size_t column = i % 16, row = i / 16;
        if (column >= 14 && row >= 14) continue;
        putBE(bigFile, bigMap.tileSlots[i], 0);
        ++unread;
    }
    require(unread == 256 - 4, "the tiles that are never read");
    const auto doc = gimp(bigFile);
    require(!hasDetail(propertiesOf(doc), L"Note"), "a clipped layer");
    expectPixel(thumbnailOf(doc, 100), 0, 0, {225, 237, 99, 255});
    expectPixel(thumbnailOf(doc, 100), 99, 29, {249, 244, 99, 255});
}

EVE_TEST(container_xcf_group_depth_is_bounded) {
    if (!handled(".xcf")) return;
    // An item path of 5000 entries: the nesting counts for no more than 32 levels.
    auto child = rgbaLayer("Deep", 8, 8, red);
    child.depth = 5000;
    XcfSpec spec;
    spec.layers = {groupLayer("Half", 1, 128), child, rgbLayer("Floor", 40, 30, blue)};
    expectPixel(thumbnailOf(gimp(xcf(spec))), 4, 4, halfRed);

    // Two hundred nested groups and a layer at the bottom of them.
    XcfSpec nested;
    for (uint32_t depth = 1; depth <= 200; ++depth) nested.layers.push_back(groupLayer("Group", depth));
    auto inner = rgbaLayer("Inner", 8, 8, green);
    inner.depth = 201;
    nested.layers.push_back(inner);
    nested.layers.push_back(rgbLayer("Floor", 40, 30, blue));
    const auto doc = gimp(xcf(nested));
    const auto p = propertiesOf(doc);
    CHECK(detail(p, L"Groups") == L"200" && detail(p, L"Layers") == L"2" && !hasDetail(p, L"Note"));
    expectPixel(thumbnailOf(doc), 4, 4, greenPixel);
}

EVE_TEST(container_xcf_reads_only_what_it_needs_from_a_huge_file) {
    if (!handled(".xcf")) return;
    struct Case {
        unsigned version;
        uint64_t shift;
    };
    // XCF 10 points with 32 bits (below 4 GiB), XCF 11 and later with 64 bits.
    const Case cases[]{{8, GiBytes}, {10, 4 * GiBytes - 16 * MiBytes}, {11, 4 * GiBytes + 512 * MiBytes}, {12, 1ull << 40}};
    for (const auto& c : cases) {
        XcfSpec spec = threeLayers(c.version);
        spec.shift = c.shift;
        XcfMap map;
        const auto file = xcf(spec, &map);
        // Header, properties and layer list stay at the start; everything they point to lies far behind.
        const auto stream = std::make_shared<VirtualStream>(c.shift + file.size());
        stream->put(0, Bytes(file).first(map.layers[0])).put(c.shift + map.layers[0], Bytes(file).subspan(map.layers[0]));
        const auto context = std::format("XCF v{} with the layers {} bytes into the file", c.version, c.shift);
        try {
            const auto doc = openWith(".xcf", stream);
            expectThreeLayers(thumbnailOf(doc));
            require(stream->requested < 2 * MiBytes && stream->largest <= 512 * KiBytes,
                    std::format("{} bytes requested in {} reads, the largest {}", stream->requested, stream->reads, stream->largest));
        } catch (const std::exception& error) {
            throw std::runtime_error(context + ": " + error.what());
        }
    }

    // A file of zeros behind a valid header and properties: the layer list is empty.
    XcfMap headMap;
    const auto head = xcf(threeLayers(11), &headMap);
    const auto empty = std::make_shared<VirtualStream>(2 * GiBytes);
    empty->put(0, Bytes(head).first(headMap.layerList));
    const auto doc = openWith(".xcf", empty);
    const auto result = doc.handler->read_properties(doc);
    CHECK(result && detail(*result, L"Layers") == L"0" && detail(*result, L"Note") == L"No visible layers");
    CHECK(empty->requested < 2 * MiBytes);
}

EVE_TEST(container_xcf_rejects_other_content) {
    if (!handled(".xcf")) return;
    const std::string expected = "Content does not match extension";
    const Buffer contents[]{buffer("hello world, plain text that is long enough"), solidPng(8, 8, 0), packZip({{"a.txt", "text"}}),
                            buffer("gimp xcf"), buffer("gimp xcf file"), buffer("GIMP XCF V011 and then some more bytes"),
                            Buffer(200, std::byte{0})};
    for (const auto& content : contents) CHECK(rejection(".xcf", content) == expected);
    CHECK(!rejection(".xcf", Buffer{}).empty());
    for (const unsigned version : {0u, 1u, 8u, 11u, 13u}) {
        const auto file = xcf(threeLayers(version));
        const auto context = std::format("XCF v{}", version);
        require(rejection(".xcf", file).empty(), context + ": the file itself");
        require(rejection(".xcf", cut(file, 26)).empty(), context + ": the shortest file that is recognised");
        require(rejection(".xcf", cut(file, 25)) == expected, context + ": one byte less");
        // Every byte of the tag matters: "gimp xcf " then "file" or "v" and three digits, then a NUL.
        for (const size_t at : {0u, 4u, 5u, 8u, 9u, 13u, 10u, 11u, 12u}) {
            if (at >= 10 && at <= 12 && version == 0) continue;
            auto mutated = file;
            mutated[at] = static_cast<std::byte>('#');
            require(rejection(".xcf", mutated) == expected, std::format("{}: byte {} changed", context, at));
        }
    }
}

EVE_TEST(container_xcf_french_labels) {
    if (!handled(".xcf")) return;
    const auto fr = take(Language::parse("fr"));
    XcfSpec spec = grayImage();
    spec.coding = Coding::raw;
    spec.comment = "Made with GIMP";
    const auto p = propertiesOf(openFrench(".xcf", xcf(spec)));
    // "Grayscale" and "8-bit" are translated by the assets and documents modules, not by containers.inc.
    CHECK(detail(p, L"Color mode") == fr.text(L"Grayscale"));
    CHECK(detail(p, L"Precision") == fr.text(L"8-bit") && detail(p, L"Compression") == L"Aucune");
    XcfSpec indexed;
    indexed.base = 2;
    indexed.palette = {{1, 2, 3}};
    indexed.layers = {layerOf("Index", 8, 8, 4, {0})};
    CHECK(detail(propertiesOf(openFrench(".xcf", xcf(indexed))), L"Color mode") == fr.text(L"Indexed"));

    // Every note is translated, and the card differs from the English one.
    const auto card = [](Document doc) { return take(doc.handler->render_preview(doc, 256)); };
    struct Note {
        Buffer file;
        std::wstring_view english;
    };
    XcfSpec sixteen = threeLayers(11);
    sixteen.precision = 300;
    XcfSpec nothing = grayImage();
    nothing.layers.clear();
    XcfSpec huge;
    huge.w = 5000;
    huge.h = 5000;
    huge.layers = {layerOf("Corner", 8, 8, 0, {})};
    XcfSpec many;
    many.w = many.h = 8;
    many.coding = Coding::raw;
    many.layers.assign(513, rgbLayer("Layer", 8, 8, blue));
    const Note notes[]{{xcf(sixteen), L"Only 8-bit images can be drawn"},
                       {xcf(threeLayers(11, Coding::fractal)), L"This compression is not supported"},
                       {xcf(nothing), L"No visible layers"},
                       {xcf(huge), L"The image is too large to draw"},
                       {xcf(many), L"The image is too complex to draw"}};
    for (const auto& note : notes) {
        const auto french = propertiesOf(openFrench(".xcf", note.file));
        const auto context = narrow(note.english);
        require(detail(french, L"Note") == fr.text(note.english) && fr.text(note.english) != note.english, context + ": the note");
        const auto inFrench = card(openFrench(".xcf", note.file)), inEnglish = card(gimp(note.file));
        require(std::memcmp(inFrench.bits, inEnglish.bits, size_t(256) * 256 * 4) != 0, context + ": the card");
    }
    CHECK(detail(propertiesOf(openFrench(".xcf", notes[0].file)), L"Precision") == L"16 bits ou plus");
    CHECK(detail(propertiesOf(openFrench(".xcf", notes[0].file)), L"Note") == L"Seules les images 8 bits peuvent \u00eatre dessin\u00e9es");

    // Failures keep their English message (the shell server translates them); the translation exists.
    const auto broken = openFrench(".xcf", patched(xcf(threeLayers(8)), 14, 0));
    const auto failure = broken.handler->read_properties(broken);
    CHECK(!failure && failure.error().message == "Corrupt GIMP file");
    for (const auto text : {L"Corrupt GIMP file", L"Truncated file", L"Reading took too long", L"Read limit exceeded"})
        CHECK(fr.text(text) != text);
}

EVE_TEST(container_xcf_downscales_the_composite) {
    if (!handled(".xcf")) return;
    XcfSpec spec;
    spec.w = 400;
    spec.h = 300;
    spec.coding = Coding::rle;
    spec.layers = {rgbLayer("Red", 200, 150, red, 0, 0), rgbLayer("Green", 200, 150, green, 200, 0), rgbLayer("Blue", 200, 150, blue, 0, 150),
                   rgbLayer("Yellow", 200, 150, yellow, 200, 150)};
    const auto doc = gimp(xcf(spec));
    const auto thumb = thumbnailOf(doc, 100);
    CHECK(thumb.width == 100 && thumb.height == 75);
    expectPixel(thumb, 25, 19, redPixel);
    expectPixel(thumb, 75, 19, greenPixel);
    expectPixel(thumb, 25, 56, bluePixel);
    expectPixel(thumb, 60, 40, yellowPixel);
    // Near the seams the colours mix, in the middle they stay pure.
    expectPixel(thumb, 5, 5, redPixel);
    expectPixel(thumb, 94, 5, greenPixel);
    const auto large = thumbnailOf(doc, 1024);
    CHECK(large.width == 400 && large.height == 300);
    expectPixel(large, 100, 75, redPixel);
    expectPixel(large, 300, 75, greenPixel);
}

EVE_TEST(container_xcf_a_large_image_is_drawn_in_time) {
    if (!handled(".xcf")) return;
    XcfSpec spec;
    spec.version = 10;
    spec.w = 768;
    spec.h = 512;
    spec.coding = Coding::rle;
    const auto wave = [](uint32_t salt, uint32_t alpha) {
        return [salt, alpha](uint32_t x, uint32_t y) {
            return Pixel{static_cast<uint8_t>(x / 3 + salt), static_cast<uint8_t>(y / 2 ^ salt), static_cast<uint8_t>((x + y) / 5),
                         static_cast<uint8_t>(alpha)};
        };
    };
    auto top = layerOf("Top", 600, 400, 1, {}, 100, 80);
    top.paint = wave(7, 160);
    auto middle = layerOf("Middle", 768, 512, 1, {});
    middle.paint = wave(90, 200);
    middle.opacity = 180;
    auto floor = layerOf("Floor", 768, 512, 0, {});
    floor.paint = wave(200, 255);
    spec.layers = {top, middle, floor};
    const auto start = std::chrono::steady_clock::now();
    const auto doc = gimp(xcf(spec));
    CHECK(!hasDetail(propertiesOf(doc), L"Note"));
    const auto thumb = thumbnailOf(doc, 768);
    CHECK(thumb.width == 768 && thumb.height == 512 && colors(thumb, 1000) > 100);
    CHECK(seconds(start) < 30);
}

EVE_TEST(container_xcf_survives_fuzzing_and_truncation) {
    if (!handled(".xcf")) return;
    XcfSpec indexed;
    indexed.version = 0;
    indexed.base = 2;
    indexed.coding = Coding::rle;
    indexed.palette.assign(8, {10, 20, 30});
    auto patch = layerOf("Patch", 70, 40, 5, {});
    patch.paint = [](uint32_t x, uint32_t y) { return Pixel{static_cast<uint8_t>((x / 9) % 8), static_cast<uint8_t>(y < 30 ? 255 : 90)}; };
    patch.mask = [](uint32_t x, uint32_t) { return Pixel{static_cast<uint8_t>(x * 3)}; };
    indexed.layers = {patch, layerOf("Floor", 80, 60, 4, {3})};
    indexed.w = 80;
    indexed.h = 60;
    XcfSpec tiled = damageable(Coding::raw);
    tiled.w = 130;
    tiled.h = 70;
    tiled.layers[0].w = 130;
    tiled.layers[1].w = 130;
    tiled.layers[0].paint = [](uint32_t x, uint32_t y) { return Pixel{static_cast<uint8_t>(x), static_cast<uint8_t>(y * 3), 40, 200}; };
    tiled.layers[1].paint = [](uint32_t x, uint32_t y) { return Pixel{static_cast<uint8_t>(y), 100, static_cast<uint8_t>(x * 2)}; };
    const Buffer samples[]{xcf(threeLayers(11)), xcf(indexed), xcf(tiled)};
    for (const auto& sample : samples) {
        fuzz(".xcf", sample, 64);
        sweep(".xcf", sample, std::max<size_t>(1, sample.size() / 150));
    }
}

EVE_TEST(container_xcf_survives_hostile_structure_words) {
    if (!handled(".xcf")) return;
    // Every structure word (sizes, pointers, counts) gets the values that break parsers; reading must end quickly either way.
    constexpr uint32_t hostile[]{0, 1, 2, 63, 64, 65, 0x7fff, 0xffff, 0x10000, 0x100000, 0x7fffffff, 0x80000000, 0xffffffff};
    size_t runs = 0, read = 0;
    for (const unsigned version : {8u, 11u}) {
        XcfMap map;
        const auto file = xcf(damageable(Coding::zlib, version), &map);
        std::vector<size_t> spots;
        for (size_t i = 0; i < 12; ++i) spots.push_back(14 + 4 * i);
        for (size_t i = 0; i < 8; ++i) spots.push_back(map.layerList + 4 * i);
        for (const auto at : map.layers)
            for (size_t i = 0; i < 24; ++i) spots.push_back(at + 4 * i);
        for (const auto at : map.hierarchies)
            for (size_t i = 0; i < 6; ++i) spots.push_back(at + 4 * i);
        for (const auto at : map.levels)
            for (size_t i = 0; i < 4; ++i) spots.push_back(at + 4 * i);
        for (const auto at : map.tileSlots) spots.push_back(at);
        for (const auto at : spots) {
            for (const auto value : hostile) {
                if (at + 4 > file.size()) continue;
                const auto mutated = patched(file, at, value);
                const auto start = std::chrono::steady_clock::now();
                auto stream = IByteStream::fromMemory(mutated);
                auto doc = HandlerRegistry{}.open(".xcf", *stream);
                if (doc) {
                    ++read;
                    (void)doc->handler->read_properties(*doc);
                    if (++runs % 16 == 0) (void)doc->handler->render_thumbnail(*doc, 48);
                }
                require(seconds(start) < 3, std::format("word at {} set to {:#x} (XCF v{}) took {} s", at, value, version, seconds(start)));
            }
        }
    }
    CHECK(read > 1000);
}
