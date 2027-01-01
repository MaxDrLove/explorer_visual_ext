#include "t_container_xcf.h"
#include <cmath>
#include <limits>
#include <random>

// GIMP .xcf: real files built in memory are composited from their tiles and checked pixel by pixel.
namespace {
using namespace tests;
using namespace tests::container;
using namespace eve;

// ---- The textbook composite ------------------------------------------------------------------------------------
struct Straight {
    double r = 0, g = 0, b = 0, a = 0;   // colour 0..255, alpha 0..1
};

Straight sampleOf(const XcfSpec& spec, const XcfLayer& layer, uint32_t x, uint32_t y) {
    const Pixel s = layer.paint ? layer.paint(x, y) : Pixel{};
    Straight out{0, 0, 0, 1};
    switch (layer.type) {
    case 0: out = {double(s[0]), double(s[1]), double(s[2]), 1}; break;
    case 1: out = {double(s[0]), double(s[1]), double(s[2]), s[3] / 255.0}; break;
    case 2: out = {double(s[0]), double(s[0]), double(s[0]), 1}; break;
    case 3: out = {double(s[0]), double(s[0]), double(s[0]), s[1] / 255.0}; break;
    default: {
        std::array<uint8_t, 3> color{};
        if (spec.version == 0) color = {s[0], s[0], s[0]};   // XCF 0 kept no colours: a grey ramp stands in
        else if (size_t(s[0]) < spec.palette.size()) color = spec.palette[s[0]];
        out = {double(color[0]), double(color[1]), double(color[2]), layer.type == 5 ? s[1] / 255.0 : 1.0};
    }
    }
    out.a *= layer.opacity / 255.0;
    if (layer.mask && layer.applyMask) out.a *= layer.mask(x, y)[0] / 255.0;
    return out;
}

// Layers bottom to top with the normal mode, in doubles; premultiplied B, G, R and A (0..255) of every canvas pixel.
std::vector<std::array<double, 4>> reference(const XcfSpec& spec) {
    std::vector<Straight> canvas(size_t(spec.w) * spec.h);
    for (auto it = spec.layers.rbegin(); it != spec.layers.rend(); ++it) {
        const XcfLayer& layer = *it;
        if (!layer.visible || layer.group || layer.floating) continue;
        for (uint32_t cy = 0; cy < spec.h; ++cy)
            for (uint32_t cx = 0; cx < spec.w; ++cx) {
                const int64_t lx = int64_t(cx) - layer.x, ly = int64_t(cy) - layer.y;
                if (lx < 0 || ly < 0 || lx >= layer.w || ly >= layer.h) continue;
                const Straight s = sampleOf(spec, layer, static_cast<uint32_t>(lx), static_cast<uint32_t>(ly));
                Straight& d = canvas[size_t(cy) * spec.w + cx];
                const double a = s.a + d.a * (1 - s.a);
                if (a <= 0) continue;
                d = {(s.r * s.a + d.r * d.a * (1 - s.a)) / a, (s.g * s.a + d.g * d.a * (1 - s.a)) / a,
                     (s.b * s.a + d.b * d.a * (1 - s.a)) / a, a};
            }
    }
    std::vector<std::array<double, 4>> out;
    out.reserve(canvas.size());
    for (const auto& c : canvas) out.push_back({c.b * c.a, c.g * c.a, c.r * c.a, c.a * 255});
    return out;
}

// Every pixel of the thumbnail (drawn at the size of the canvas) against the reference, except under the badge.
void expectMatches(const XcfSpec& spec, const std::string& context, double tolerance = 5) {
    const auto doc = gimp(xcf(spec));
    const auto p = propertiesOf(doc);
    if (hasDetail(p, L"Note"))
        throw std::runtime_error(std::format("{}: unexpected note '{}'", context, narrow(detail(p, L"Note"))));
    const auto thumb = thumbnailOf(doc, std::max(spec.w, spec.h));
    if (thumb.width != spec.w || thumb.height != spec.h)
        throw std::runtime_error(std::format("{}: the picture is {}x{}, not {}x{}", context, thumb.width, thumb.height, spec.w, spec.h));
    const auto expected = reference(spec);
    for (UINT y = 0; y < spec.h; ++y)
        for (UINT x = 0; x < spec.w; ++x) {
            if (underBadge(thumb, x, y)) continue;
            const auto got = pixel(thumb, x, y);
            const auto& want = expected[size_t(y) * spec.w + x];
            for (size_t i = 0; i < 4; ++i)
                if (std::abs(double(got[i]) - want[i]) > tolerance)
                    throw std::runtime_error(std::format("{}: pixel ({}, {}) is B{} G{} R{} A{}, expected B{:.0f} G{:.0f} R{:.0f} A{:.0f}",
                                                         context, x, y, got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]));
        }
}

// A deterministic noise of samples whose alpha is often fully transparent or fully opaque.
Pixel hashed(uint32_t salt, uint32_t x, uint32_t y, uint32_t type) {
    uint32_t h = salt ^ (x * 0x9e3779b1u) ^ (y * 0x85ebca6bu);
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    h *= 0x297a2d39u;
    h ^= h >> 15;
    Pixel p{static_cast<uint8_t>(h), static_cast<uint8_t>(h >> 8), static_cast<uint8_t>(h >> 16), static_cast<uint8_t>(h >> 24)};
    if (type >= 4) p[0] = static_cast<uint8_t>((h >> 5) % 8);
    if (type & 1) {
        const size_t last = xcfBytesPerPixel(type) - 1;
        p[last] = p[last] < 50 ? 0 : p[last] < 150 ? 255 : p[last];
    }
    return p;
}

XcfSpec randomSpec(uint32_t seed) {
    std::mt19937 rng(seed);
    const auto pick = [&](uint32_t low, uint32_t high) { return low + static_cast<uint32_t>(rng() % (high - low + 1)); };
    constexpr unsigned versions[]{0, 1, 2, 3, 4, 5, 7, 8, 10, 11, 12};
    XcfSpec spec;
    spec.version = versions[rng() % std::size(versions)];
    spec.coding = static_cast<Coding>(rng() % 3);
    spec.w = pick(20, 150);
    spec.h = pick(20, 110);
    spec.base = rng() % 3;
    if (spec.base == 2)
        for (int i = 0; i < 8; ++i)
            spec.palette.push_back({static_cast<uint8_t>(rng()), static_cast<uint8_t>(rng()), static_cast<uint8_t>(rng())});
    for (uint32_t i = 0, count = pick(1, 6); i < count; ++i) {
        XcfLayer layer;
        layer.name = std::format("Layer {}", i);
        layer.type = spec.base * 2 + static_cast<uint32_t>(rng() % 2);
        layer.w = pick(1, 100);
        layer.h = pick(1, 100);
        layer.x = static_cast<int32_t>(pick(0, 160)) - 50;
        layer.y = static_cast<int32_t>(pick(0, 140)) - 50;
        layer.opacity = rng() % 4 == 0 ? 255 : pick(0, 255);
        layer.visible = rng() % 6 != 0;
        if (i == 0) {   // something is always drawn: the first layer is shown, not transparent and overlaps the canvas
            layer.x = static_cast<int32_t>(pick(0, spec.w - 1)) - static_cast<int32_t>(pick(0, layer.w - 1));
            layer.y = static_cast<int32_t>(pick(0, spec.h - 1)) - static_cast<int32_t>(pick(0, layer.h - 1));
            layer.opacity = std::max(layer.opacity, 40u);
            layer.visible = true;
        }
        layer.applyMask = rng() % 5 != 0;
        const uint32_t salt = static_cast<uint32_t>(rng());
        layer.paint = [salt, type = layer.type](uint32_t x, uint32_t y) { return hashed(salt, x, y, type); };
        if (rng() % 3 == 0)
            layer.mask = [salt](uint32_t x, uint32_t y) {
                const uint8_t v = hashed(salt ^ 0x5555u, x, y, 0)[0];
                return Pixel{static_cast<uint8_t>(v < 60 ? 0 : v < 160 ? 255 : v)};
            };
        spec.layers.push_back(std::move(layer));
    }
    return spec;
}

}

EVE_TEST(container_xcf_composites_layers_in_every_version_and_coding) {
    if (!handled(".xcf")) return;
    for (const unsigned version : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u})
        for (const auto coding : {Coding::raw, Coding::rle, Coding::zlib}) {
            try {
                const auto doc = gimp(xcf(threeLayers(version, coding)));
                const auto p = propertiesOf(doc);
                CHECK(!hasDetail(p, L"Note"));
                CHECK(detail(p, L"Version") == (version ? std::format(L"XCF v{:03}", version) : std::wstring(L"XCF v0")));
                CHECK(detail(p, L"Layers") == L"3" && detail(p, L"Image size") == L"40 x 30");
                CHECK(detail(p, L"Compression") == (coding == Coding::raw ? L"None" : coding == Coding::rle ? L"RLE" : L"zlib"));
                expectThreeLayers(thumbnailOf(doc, 256));
            } catch (const std::exception& error) {
                throw std::runtime_error(std::format("XCF v{} with {} tiles: {}", version, int(coding), error.what()));
            }
        }
}

EVE_TEST(container_xcf_draws_the_preview_card_with_the_picture) {
    if (!handled(".xcf")) return;
    const auto doc = gimp(xcf(threeLayers()));
    for (const UINT side : {16u, 32u, 64u, 128u, 512u}) validate(thumbnailOf(doc, side), side);
    const auto preview = take(doc.handler->render_preview(doc, 256));
    validate(preview, 256);
    CHECK(preview.width == 256 && preview.height == 256 && colors(preview) > 6);
    // The preview shows the same facts over the picture: a card without the picture differs from it.
    XcfSpec hidden = threeLayers();
    for (auto& layer : hidden.layers) layer.visible = false;
    const auto bare = gimp(xcf(hidden));
    const auto other = take(bare.handler->render_preview(bare, 256));
    CHECK(std::memcmp(preview.bits, other.bits, size_t(256) * 256 * 4) != 0);
}

EVE_TEST(container_xcf_rle_runs_and_literals_of_every_length) {
    if (!handled(".xcf")) return;
    // Runs of 3, 127, 128, 129, 500 and 1000 equal samples and literals of 1, 2, 127, 128 and 129 distinct ones.
    struct Segment {
        size_t length;
        int repeat;   // the repeated value, or -1 for a ramp of distinct values
    };
    const Segment segments[]{{3, 10},  {1, -1},  {127, 30}, {2, -1},   {128, 50}, {127, -1},
                             {129, 70}, {128, -1}, {500, 90}, {129, -1}, {1000, 110}};
    std::vector<uint8_t> plane;
    for (const auto& segment : segments)
        for (size_t i = 0; i < segment.length; ++i)
            plane.push_back(segment.repeat >= 0 ? static_cast<uint8_t>(segment.repeat) : static_cast<uint8_t>(128 + (i * 7) % 127));
    plane.resize(64 * 64, 20);
    XcfSpec spec;
    spec.coding = Coding::rle;
    spec.base = 1;
    spec.w = spec.h = 64;
    XcfLayer layer = layerOf("Runs", 64, 64, 2, {});
    layer.paint = [&plane](uint32_t x, uint32_t y) { return Pixel{plane[size_t(y) * 64 + x]}; };
    spec.layers = {layer};
    expectMatches(spec, "one tile of runs", 1);
}

EVE_TEST(container_xcf_tiles_cover_layers_of_every_shape) {
    if (!handled(".xcf")) return;
    const std::pair<uint32_t, uint32_t> sizes[]{{1, 1}, {63, 63}, {64, 64}, {65, 65}, {128, 1}, {1, 128}, {129, 129}, {200, 70}};
    for (const auto& size : sizes)
        for (const auto coding : {Coding::raw, Coding::rle, Coding::zlib}) {
            XcfSpec spec;
            spec.coding = coding;
            spec.w = size.first + 9;
            spec.h = size.second + 5;
            auto layer = layerOf("Pattern", size.first, size.second, 1, {}, 5, 3);
            layer.paint = [](uint32_t x, uint32_t y) {
                return Pixel{static_cast<uint8_t>(x * 3), static_cast<uint8_t>(y * 5), static_cast<uint8_t>(x + y), 255};
            };
            spec.layers = {layer};
            expectMatches(spec, std::format("a {}x{} layer with {} tiles", size.first, size.second, int(coding)));
        }
}

EVE_TEST(container_xcf_offsets_place_and_clip_the_layers) {
    if (!handled(".xcf")) return;
    // Partly outside the canvas on every side; the tiles of the layer are not aligned with the ones of the canvas.
    XcfSpec spec;
    spec.w = spec.h = 70;
    auto layer = layerOf("Big", 100, 100, 1, {}, -30, -20);
    layer.paint = [](uint32_t x, uint32_t y) { return Pixel{static_cast<uint8_t>(x * 2), static_cast<uint8_t>(y * 2), static_cast<uint8_t>(x ^ y), 255}; };
    auto corner = layerOf("Corner", 30, 30, 1, {255, 0, 255, 200}, 55, 60);
    spec.layers = {corner, layer};
    expectMatches(spec, "a layer reaching out of the canvas");

    // Layers that lie entirely outside, or far beyond what 32 bits can count, leave the rest as it is.
    XcfSpec outside;
    outside.layers = {rgbaLayer("Left", 8, 8, red, INT32_MIN, 0), rgbaLayer("Below", 8, 8, red, 0, INT32_MAX),
                      rgbaLayer("Next to it", 8, 8, red, 40, 0), rgbaLayer("Edge", 8, 8, green, -7, -7), rgbLayer("Floor", 40, 30, blue)};
    const auto doc = gimp(xcf(outside));
    CHECK(!hasDetail(propertiesOf(doc), L"Note"));
    const auto thumb = thumbnailOf(doc, 256);
    expectPixel(thumb, 0, 0, greenPixel);
    expectPixel(thumb, 1, 1, bluePixel);
    expectPixel(thumb, 20, 10, bluePixel);
    expectPixel(thumb, 39, 0, bluePixel);
}

EVE_TEST(container_xcf_blends_random_stacks_like_the_textbook) {
    if (!handled(".xcf")) return;
    for (uint32_t seed = 1; seed <= 24; ++seed) {
        const auto spec = randomSpec(seed * 7919);
        expectMatches(spec, std::format("random stack {} (v{}, {} layers, coding {})", seed, spec.version, spec.layers.size(), int(spec.coding)));
    }
}

EVE_TEST(container_xcf_every_layer_type_reaches_the_canvas) {
    if (!handled(".xcf")) return;
    // RGB and RGBA over an opaque floor.
    XcfSpec rgb;
    rgb.layers = {layerOf("Glass", 10, 10, 1, {200, 100, 50, 128}, 2, 2), rgbLayer("Floor", 40, 30, {10, 20, 30, 0})};
    auto doc = gimp(xcf(rgb));
    auto p = propertiesOf(doc);
    CHECK(detail(p, L"Color mode") == L"RGB" && p.channels == 4);
    expectPixel(thumbnailOf(doc), 5, 5, {105, 60, 40, 255});
    expectPixel(thumbnailOf(doc), 20, 20, {10, 20, 30, 255});
    expectMatches(rgb, "rgb");

    // Gray and gray with alpha.
    XcfSpec gray;
    gray.base = 1;
    gray.layers = {layerOf("Glass", 10, 10, 3, {200, 128}, 2, 2), layerOf("Floor", 40, 30, 2, {90})};
    doc = gimp(xcf(gray));
    p = propertiesOf(doc);
    CHECK(detail(p, L"Color mode") == L"Grayscale" && p.channels == 2);
    expectPixel(thumbnailOf(doc), 5, 5, {145, 145, 145, 255});
    expectPixel(thumbnailOf(doc), 20, 20, {90, 90, 90, 255});
    expectMatches(gray, "gray");
    gray.layers.erase(gray.layers.begin());
    CHECK(propertiesOf(xcf(gray)).channels == 1);

    // Indexed and indexed with alpha: the colour map gives the colours.
    XcfSpec indexed;
    indexed.base = 2;
    indexed.palette = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0}};
    auto patch = layerOf("Patch", 10, 10, 5, {}, 2, 2);
    patch.paint = [](uint32_t x, uint32_t) { return Pixel{1, static_cast<uint8_t>(x < 5 ? 255 : 0)}; };
    indexed.layers = {patch, layerOf("Floor", 40, 30, 4, {2})};
    doc = gimp(xcf(indexed));
    p = propertiesOf(doc);
    CHECK(detail(p, L"Color mode") == L"Indexed" && p.channels == 2);
    expectPixel(thumbnailOf(doc), 3, 3, {0, 255, 0, 255});
    expectPixel(thumbnailOf(doc), 8, 3, bluePixel);
    expectPixel(thumbnailOf(doc), 30, 20, bluePixel);
    expectMatches(indexed, "indexed");
    indexed.layers.erase(indexed.layers.begin());
    CHECK(propertiesOf(xcf(indexed)).channels == 1);
    // A colour map of one entry leaves the other indices black.
    indexed.palette = {{9, 99, 199}};
    indexed.layers = {layerOf("Zero", 10, 10, 4, {0}), layerOf("One", 10, 10, 4, {1}, 10, 0)};
    doc = gimp(xcf(indexed));
    expectPixel(thumbnailOf(doc), 3, 3, {9, 99, 199, 255});
    expectPixel(thumbnailOf(doc), 13, 3, {0, 0, 0, 255});
}

EVE_TEST(container_xcf_xcf0_images_use_a_grey_ramp_as_colour_map) {
    if (!handled(".xcf")) return;
    XcfSpec spec;
    spec.version = 0;
    spec.base = 2;
    spec.palette.assign(16, {200, 0, 0});   // never stored by XCF 0
    spec.layers = {layerOf("Five", 8, 8, 4, {5}), layerOf("Floor", 40, 30, 4, {12})};
    const auto doc = gimp(xcf(spec));
    expectPixel(thumbnailOf(doc), 3, 3, {5, 5, 5, 255});
    expectPixel(thumbnailOf(doc), 20, 20, {12, 12, 12, 255});
    spec.version = 1;   // later versions list the real colours
    const auto later = gimp(xcf(spec));
    expectPixel(thumbnailOf(later), 3, 3, {200, 0, 0, 255});
}

EVE_TEST(container_xcf_hidden_transparent_and_floating_layers_are_not_drawn) {
    if (!handled(".xcf")) return;
    XcfSpec spec;
    auto hidden = rgbaLayer("Hidden", 40, 30, green);
    hidden.visible = false;
    auto clear = rgbaLayer("Clear", 40, 30, green);
    clear.opacity = 0;
    auto floating = rgbaLayer("Floating selection", 40, 30, green);
    floating.floating = true;
    auto multiply = rgbaLayer("Multiply", 20, 30, red);
    multiply.mode = 3;   // every mode draws like the normal one
    auto bare = rgbaLayer("Bare", 40, 30, yellow, 30, 0);
    bare.bare = true;    // no opacity, visibility or offset at all: opaque, visible, at the origin
    spec.layers = {hidden, clear, floating, multiply, bare, rgbLayer("Floor", 40, 30, blue)};
    const auto doc = gimp(xcf(spec));
    const auto p = propertiesOf(doc);
    CHECK(detail(p, L"Layers") == L"5" && !hasDetail(p, L"Note") && !hasDetail(p, L"Groups"));
    const auto thumb = thumbnailOf(doc);
    expectPixel(thumb, 10, 10, redPixel);
    expectPixel(thumb, 30, 10, yellowPixel);   // "Bare" covers the canvas from its origin, over the red one
    expectPixel(thumb, 5, 25, redPixel);
}

EVE_TEST(container_xcf_groups_scale_and_hide_their_children) {
    if (!handled(".xcf")) return;
    const auto child = [](std::string name, Pixel color, uint32_t depth, int32_t x) {
        auto layer = rgbaLayer(std::move(name), 8, 8, color, x, 0);
        layer.depth = depth;
        return layer;
    };
    XcfSpec spec;
    spec.layers = {groupLayer("Half", 1, 128),
                   child("Red in the half group", red, 2, 0),
                   groupLayer("Hidden", 1, 255, false),
                   child("Green in the hidden group", green, 2, 10),
                   groupLayer("Outer half", 1, 128),
                   groupLayer("Inner half", 2, 128),
                   child("Red twice halved", red, 3, 20),
                   child("Yellow outside", yellow, 1, 30),
                   rgbLayer("Floor", 40, 30, blue)};
    const auto doc = gimp(xcf(spec));
    const auto p = propertiesOf(doc);
    CHECK(detail(p, L"Layers") == L"5" && detail(p, L"Groups") == L"4" && !hasDetail(p, L"Note"));
    const auto thumb = thumbnailOf(doc);
    expectPixel(thumb, 4, 4, halfRed);
    expectPixel(thumb, 14, 4, bluePixel);                // the group is hidden, so is what it holds
    expectPixel(thumb, 24, 4, {64, 0, 191, 255});        // 1/2 of 1/2
    expectPixel(thumb, 34, 4, yellowPixel);              // a layer after a group is not part of it
    expectPixel(thumb, 20, 20, bluePixel);

    // The opacity of a group can also be a float, and a group that is invisible on its own hides everything in it.
    XcfSpec quarter;
    auto quarterGroup = groupLayer("Quarter", 1);
    quarterGroup.floatOpacity = 0.25f;
    quarter.layers = {quarterGroup, child("Red", red, 2, 0), groupLayer("Clear", 1, 0), child("Green", green, 2, 10),
                      rgbLayer("Floor", 40, 30, blue)};
    const auto quarterDoc = gimp(xcf(quarter));
    expectPixel(thumbnailOf(quarterDoc), 4, 4, {64, 0, 191, 255});
    expectPixel(thumbnailOf(quarterDoc), 14, 4, bluePixel);
}

EVE_TEST(container_xcf_layer_masks_shape_the_layers) {
    if (!handled(".xcf")) return;
    for (const auto coding : {Coding::raw, Coding::rle, Coding::zlib}) {
        XcfSpec spec;
        spec.coding = coding;
        spec.w = 80;
        spec.h = 20;
        auto masked = rgbaLayer("Masked", 80, 20, red);
        masked.mask = [](uint32_t x, uint32_t) { return Pixel{static_cast<uint8_t>(x < 20 ? 255 : x < 40 ? 128 : 0)}; };
        spec.layers = {masked, rgbLayer("Floor", 80, 20, blue)};
        const auto doc = gimp(xcf(spec));
        CHECK(!hasDetail(propertiesOf(doc), L"Note"));
        const auto thumb = thumbnailOf(doc);
        expectPixel(thumb, 5, 5, redPixel);
        expectPixel(thumb, 25, 5, halfRed);
        expectPixel(thumb, 60, 5, bluePixel);
        expectMatches(spec, std::format("masked layer with {} tiles", int(coding)));
        // A mask that is switched off leaves the layer as it is.
        spec.layers[0].applyMask = false;
        expectPixel(thumbnailOf(gimp(xcf(spec))), 60, 5, redPixel);
    }

    // The mask multiplies the alpha of the layer; its tiles are the ones of the layer.
    XcfSpec both;
    both.w = both.h = 70;
    auto glass = rgbaLayer("Glass", 70, 70, {255, 0, 0, 128});
    glass.mask = [](uint32_t x, uint32_t) { return Pixel{static_cast<uint8_t>(x < 64 ? 128 : 0)}; };
    both.layers = {glass, rgbLayer("Floor", 70, 70, blue)};
    const auto doc = gimp(xcf(both));
    const auto thumb = thumbnailOf(doc);
    expectPixel(thumb, 10, 10, {64, 0, 191, 255});
    expectPixel(thumb, 63, 10, {64, 0, 191, 255});
    expectPixel(thumb, 64, 10, bluePixel);
    expectPixel(thumb, 69, 10, bluePixel);
}

EVE_TEST(container_xcf_linear_light_images_are_shown_in_srgb) {
    if (!handled(".xcf")) return;
    const auto srgb = [](int value) {
        const double linear = value / 255.0;
        return static_cast<int>(std::lround(255 * (linear <= 0.0031308 ? 12.92 * linear : 1.055 * std::pow(linear, 1 / 2.4) - 0.055)));
    };
    const std::array<uint8_t, 4> values{0, 64, 128, 255};
    // 8-bit linear light (precision 100) is converted to the sRGB curve, the perceptual 8-bit precisions are shown as stored.
    for (const uint32_t precision : {100u, 150u, 175u}) {
        const auto encoded = [&](int value) { return precision == 100 ? srgb(value) : value; };
        XcfSpec spec;
        spec.version = 8;
        spec.precision = precision;
        spec.base = 1;
        spec.w = 40;
        spec.h = 10;
        XcfLayer bands = layerOf("Bands", 40, 10, 2, {});
        bands.paint = [&values](uint32_t x, uint32_t) { return Pixel{values[x / 10]}; };
        spec.layers = {layerOf("Glass", 10, 10, 3, {128, 200}), bands};   // grey with alpha over the first band
        const auto doc = gimp(xcf(spec));
        CHECK(!hasDetail(propertiesOf(doc), L"Note"));
        const auto thumb = thumbnailOf(doc);
        for (int band = 1; band < 4; ++band) {
            const int v = encoded(values[band]);
            expectPixel(thumb, band * 10 + 5, 5, {v, v, v, 255}, 1);
        }
        const int glass = encoded(128) * 200 / 255;
        expectPixel(thumb, 5, 5, {glass, glass, glass, 255}, 2);
        if (precision == 100) CHECK(srgb(128) == 188 && std::abs(pixel(thumb, 25, 5)[2] - 188) <= 1);
    }

    // Colour channels are converted, alpha is not; indexed images are not converted at all.
    XcfSpec rgb;
    rgb.version = 9;
    rgb.precision = 100;
    rgb.layers = {layerOf("Glass", 20, 10, 1, {20, 128, 250, 128}, 20, 0), rgbLayer("Floor", 20, 10, {20, 128, 250, 0})};
    const auto doc = gimp(xcf(rgb));
    const auto thumb = thumbnailOf(doc);
    expectPixel(thumb, 5, 5, {srgb(20), srgb(128), srgb(250), 255}, 1);
    expectPixel(thumb, 25, 5, {srgb(20), srgb(128), srgb(250), 128}, 2);
    XcfSpec indexed;
    indexed.version = 9;
    indexed.precision = 100;
    indexed.base = 2;
    indexed.palette = {{128, 128, 128}};
    indexed.layers = {layerOf("Index", 10, 10, 4, {0})};
    expectPixel(thumbnailOf(gimp(xcf(indexed))), 5, 5, {128, 128, 128, 255}, 1);
    // Versions before XCF 5 know no precision: their values are never converted.
    XcfSpec old;
    old.version = 3;
    old.base = 1;
    old.layers = {layerOf("Mid", 10, 10, 2, {128})};
    expectPixel(thumbnailOf(gimp(xcf(old))), 5, 5, {128, 128, 128, 255}, 1);
}

EVE_TEST(container_xcf_only_8_bit_images_are_drawn) {
    if (!handled(".xcf")) return;
    struct Case {
        unsigned version;
        uint32_t precision;
        bool drawn;
    };
    // XCF 4 numbers the precisions 0..4 (8 and 16-bit integer, 32-bit integer, half and single float in linear light);
    // 5 and 6 use 100 + 50 n, later versions the enumeration of GIMP 3 (175 is 8-bit perceptual).
    const Case cases[]{{4, 0, true},    {4, 1, false},   {4, 2, false},   {4, 3, false},   {4, 4, false},   {5, 100, true},
                       {5, 150, true},  {5, 0, false},   {5, 200, false}, {5, 250, false}, {5, 300, false}, {5, 350, false},
                       {5, 400, false}, {5, 450, false}, {5, 500, false}, {5, 550, false}, {6, 100, true},   {6, 150, true},
                       {6, 300, false}, {7, 100, true},  {7, 150, true},  {7, 175, true},  {7, 200, false}, {7, 275, false},
                       {7, 600, false}, {7, 650, false}, {7, 675, false}, {7, 700, false}, {10, 150, true},  {10, 250, false},
                       {11, 175, true}, {11, 300, false}, {11, 100000, false}, {13, 150, true}, {13, UINT32_MAX, false}};
    for (const auto& c : cases) {
        const std::string context = std::format("XCF v{} with precision {}", c.version, c.precision);
        try {
            XcfSpec spec = threeLayers(c.version);
            spec.precision = c.precision;
            const auto file = xcf(spec);
            const auto p = propertiesOf(file);
            expectDetail(p, L"Precision", c.drawn ? L"8-bit" : L"16-bit or higher", context);
            expectDetail(p, L"Layers", L"3", context);
            if (c.drawn) {
                CHECK(!hasDetail(p, L"Note"));
                expectThreeLayers(thumbnailOf(gimp(file)));
            } else {
                expectCard(file, L"Only 8-bit images can be drawn", context);
            }
        } catch (const std::exception& error) {
            throw std::runtime_error(context + ": " + error.what());
        }
    }
}
