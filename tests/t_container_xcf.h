#pragma once
#include "t_container.h"
#include <bit>

// Real GIMP .xcf files built in memory: header, properties, layers (with masks and groups), hierarchies, levels and
// 64x64 tiles coded raw, RLE (channel by channel, the way GIMP does it) or zlib.
namespace tests::container {

using Pixel = std::array<uint8_t, 4>;                       // the samples of one pixel as stored: R G B A, V A, or index A
using Painter = std::function<Pixel(uint32_t, uint32_t)>;   // (x, y) inside the layer -> its samples
enum class Coding : uint32_t { raw, rle, zlib, fractal };

struct XcfLayer {
    std::string name = "Layer";
    uint32_t w = 8, h = 8;
    uint32_t type = 1;                  // 0 RGB, 1 RGBA, 2 gray, 3 gray+alpha, 4 indexed, 5 indexed+alpha
    int32_t x = 0, y = 0;
    uint32_t opacity = 255;             // PROP_OPACITY, 0..255
    float floatOpacity = -1;            // PROP_FLOAT_OPACITY when not negative
    bool visible = true, group = false, floating = false, applyMask = true;
    bool bare = false;                  // no opacity, visibility and offset properties at all
    uint32_t depth = 1;                 // entries of the item path (written for groups and for depths above 1)
    uint32_t mode = UINT32_MAX;         // PROP_MODE when set
    Painter paint, mask;                // an empty painter is transparent black; a mask painter uses sample 0
    std::vector<std::pair<uint32_t, Buffer>> extra;   // other properties, written as they are
};

struct XcfSpec {
    unsigned version = 11;              // 0 writes "gimp xcf file"
    uint32_t w = 40, h = 30, base = 0;  // base: 0 RGB, 1 gray, 2 indexed
    std::optional<uint32_t> precision;  // written from version 4 on; default 8-bit
    Coding coding = Coding::zlib;
    bool codingProperty = true;
    std::vector<std::array<uint8_t, 3>> palette;
    std::string comment;
    std::optional<std::pair<float, float>> resolution;
    bool userUnit = false;
    uint32_t userUnitLength = 0;        // the length GIMP declares for PROP_USER_UNIT is wrong
    std::vector<std::pair<std::string, std::string>> parasites;
    std::vector<std::pair<uint32_t, Buffer>> extra;   // other image properties
    std::vector<XcfLayer> layers;       // top to bottom
    uint64_t shift = 0;                 // added to every pointer: the structures are expected at that distance
};

// Where the parts of the last file built are; tests patch bytes there.
struct XcfMap {
    size_t pointer = 4, layerList = 0;
    std::vector<size_t> layers, hierarchies, levels, tileSlots, tiles;
};

inline Buffer xcfWords(std::initializer_list<uint32_t> values) {
    Buffer out;
    for (const auto value : values) appendInt(out, value, 4, false);
    return out;
}
inline uint32_t xcfBits(float value) { return std::bit_cast<uint32_t>(value); }
inline uint32_t xcfBytesPerPixel(uint32_t type) {
    constexpr std::array<uint32_t, 6> bytes{3, 4, 1, 2, 1, 2};
    return bytes.at(type);
}

class XcfWriter {
    size_t pointer_;
    uint64_t shift_;
public:
    Buffer data;
    XcfWriter(size_t pointer, uint64_t shift) : pointer_(pointer), shift_(shift) {}
    size_t pointerSize() const { return pointer_; }
    size_t here() const { return data.size(); }
    void u32(uint64_t value) { appendInt(data, value, 4, false); }
    void text(std::string_view value) {
        u32(value.size() + 1);
        append(data, value);
        data.push_back(std::byte{0});
    }
    void empty() { appendInt(data, 0, pointer_, false); }     // a pointer that ends a list
    void patch(size_t slot, size_t position) {
        for (size_t i = 0; i < pointer_; ++i)
            data[slot + i] = static_cast<std::byte>(((position + shift_) >> (8 * (pointer_ - 1 - i))) & 255);
    }
    void prop(uint32_t type, const Buffer& payload) {
        u32(type);
        u32(payload.size());
        append(data, payload);
    }
    void end() {
        u32(0);
        u32(0);
    }
};

// GIMP's tile coding: each channel on its own as runs. 0..126 repeats the next byte (op + 1) times, 129..255 copies
// (256 - op) literals; 127 and 128 are followed by a 16 bit length instead.
inline Buffer xcfRle(const Buffer& interleaved, uint32_t pixels, uint32_t bpp) {
    Buffer out;
    const auto put16 = [&](size_t n) {
        out.push_back(static_cast<std::byte>(n >> 8));
        out.push_back(static_cast<std::byte>(n & 255));
    };
    for (uint32_t channel = 0; channel < bpp; ++channel) {
        std::vector<uint8_t> plane(pixels);
        for (uint32_t i = 0; i < pixels; ++i) plane[i] = std::to_integer<uint8_t>(interleaved[size_t(i) * bpp + channel]);
        const auto runAt = [&](size_t at) {
            size_t n = 1;
            while (at + n < pixels && plane[at + n] == plane[at]) ++n;
            return n;
        };
        for (size_t at = 0; at < pixels;) {
            if (const size_t n = runAt(at); n >= 3) {
                if (n < 128) {
                    out.push_back(static_cast<std::byte>(n - 1));
                } else {
                    out.push_back(std::byte{127});
                    put16(n);
                }
                out.push_back(static_cast<std::byte>(plane[at]));
                at += n;
                continue;
            }
            size_t n = 1;
            while (at + n < pixels && runAt(at + n) < 3) ++n;
            if (n < 128) {
                out.push_back(static_cast<std::byte>(256 - n));
            } else {
                out.push_back(std::byte{128});
                put16(n);
            }
            for (size_t i = 0; i < n; ++i) out.push_back(static_cast<std::byte>(plane[at + i]));
            at += n;
        }
    }
    return out;
}

inline Buffer xcfTile(const Painter& paint, uint32_t bpp, uint32_t left, uint32_t top, uint32_t w, uint32_t h, Coding coding) {
    Buffer raw;
    raw.reserve(size_t(w) * h * bpp);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const Pixel sample = paint ? paint(left + x, top + y) : Pixel{};
            for (uint32_t c = 0; c < bpp; ++c) raw.push_back(static_cast<std::byte>(sample[c]));
        }
    if (coding == Coding::zlib) return zlibPack(raw);
    if (coding == Coding::rle) return xcfRle(raw, w * h, bpp);
    return raw;
}

inline void xcfHierarchy(XcfWriter& f, uint32_t w, uint32_t h, uint32_t bpp, const Painter& paint, Coding coding, XcfMap& map) {
    map.hierarchies.push_back(f.here());
    f.u32(w);
    f.u32(h);
    f.u32(bpp);
    const size_t levelSlot = f.here();
    f.empty();   // level 0, patched below
    f.empty();   // and no other level
    f.patch(levelSlot, f.here());
    map.levels.push_back(f.here());
    f.u32(w);
    f.u32(h);
    const uint32_t across = (w + 63) / 64, down = (h + 63) / 64;
    const size_t slots = f.here();
    for (uint64_t i = 0; i < uint64_t(across) * down; ++i) f.empty();
    f.empty();   // the end of the tiles
    for (uint32_t ty = 0; ty < down; ++ty)
        for (uint32_t tx = 0; tx < across; ++tx) {
            const size_t slot = slots + (size_t(ty) * across + tx) * f.pointerSize();
            map.tileSlots.push_back(slot);
            map.tiles.push_back(f.here());
            f.patch(slot, f.here());
            append(f.data, xcfTile(paint, bpp, tx * 64, ty * 64, std::min(64u, w - tx * 64), std::min(64u, h - ty * 64), coding));
        }
}

inline Buffer xcfParasite(std::string_view name, std::string_view value) {
    Buffer out;
    appendInt(out, name.size() + 1, 4, false);
    append(out, name);
    out.push_back(std::byte{0});
    appendInt(out, 1, 4, false);
    appendInt(out, value.size(), 4, false);
    append(out, value);
    return out;
}

inline Buffer xcf(const XcfSpec& spec, XcfMap* out = nullptr) {
    XcfMap local;
    XcfMap& map = out ? *out : local;
    map = {};
    XcfWriter f(spec.version >= 11 ? 8 : 4, spec.shift);
    map.pointer = f.pointerSize();
    append(f.data, spec.version ? std::format("gimp xcf v{:03}", spec.version) : std::string("gimp xcf file"));
    f.data.push_back(std::byte{0});
    f.u32(spec.w);
    f.u32(spec.h);
    f.u32(spec.base);
    if (spec.version >= 4) f.u32(spec.precision.value_or(spec.version == 4 ? 0 : 150));
    if (spec.codingProperty) f.prop(17, Buffer{static_cast<std::byte>(spec.coding)});
    if (!spec.palette.empty()) {
        Buffer payload;
        appendInt(payload, spec.palette.size(), 4, false);
        if (spec.version != 0)   // XCF 0 kept the count only
            for (const auto& color : spec.palette)
                for (const auto value : color) payload.push_back(static_cast<std::byte>(value));
        f.prop(1, payload);
    }
    if (spec.resolution) f.prop(19, xcfWords({xcfBits(spec.resolution->first), xcfBits(spec.resolution->second)}));
    if (spec.userUnit) {
        Buffer payload = xcfWords({xcfBits(25.4f), 2});
        for (const std::string_view name : {"mm", "mm", "mm", "Millimeter", "Millimeters"}) {
            appendInt(payload, name.size() + 1, 4, false);
            append(payload, name);
            payload.push_back(std::byte{0});
        }
        f.u32(24);
        f.u32(spec.userUnitLength);
        append(f.data, payload);
    }
    if (!spec.comment.empty() || !spec.parasites.empty()) {
        Buffer payload;
        if (!spec.comment.empty()) append(payload, xcfParasite("gimp-comment", spec.comment + '\0'));
        for (const auto& [name, value] : spec.parasites) append(payload, xcfParasite(name, value));
        f.prop(21, payload);
    }
    for (const auto& [type, payload] : spec.extra) f.prop(type, payload);
    f.end();

    map.layerList = f.here();
    for (size_t i = 0; i < spec.layers.size(); ++i) f.empty();
    f.empty();   // the end of the layers
    f.empty();   // no channels

    for (size_t i = 0; i < spec.layers.size(); ++i) {
        const XcfLayer& layer = spec.layers[i];
        f.patch(map.layerList + i * f.pointerSize(), f.here());
        map.layers.push_back(f.here());
        f.u32(layer.w);
        f.u32(layer.h);
        f.u32(layer.type);
        f.text(layer.name);
        if (!layer.bare) {
            f.prop(6, xcfWords({layer.opacity}));
            if (layer.floatOpacity >= 0) f.prop(33, xcfWords({xcfBits(layer.floatOpacity)}));
            f.prop(8, xcfWords({layer.visible ? 1u : 0u}));
            f.prop(15, xcfWords({static_cast<uint32_t>(layer.x), static_cast<uint32_t>(layer.y)}));
        }
        if (!layer.applyMask) f.prop(11, xcfWords({0}));
        if (layer.mode != UINT32_MAX) f.prop(7, xcfWords({layer.mode}));
        if (layer.floating) f.prop(5, Buffer(f.pointerSize(), std::byte{0}));
        if (layer.group) f.prop(29, {});
        if (layer.group || layer.depth > 1) {
            Buffer path;
            for (uint32_t d = 0; d < layer.depth; ++d) appendInt(path, d, 4, false);
            f.prop(30, path);
        }
        for (const auto& [type, payload] : layer.extra) f.prop(type, payload);
        f.end();
        const size_t slot = f.here();
        f.empty();   // hierarchy
        f.empty();   // mask
        if (layer.group) continue;
        f.patch(slot, f.here());
        xcfHierarchy(f, layer.w, layer.h, xcfBytesPerPixel(layer.type), layer.paint, spec.coding, map);
        if (!layer.mask) continue;
        f.patch(slot + f.pointerSize(), f.here());
        f.u32(layer.w);
        f.u32(layer.h);
        f.text("Mask");
        f.prop(6, xcfWords({255}));
        f.end();
        const size_t hierarchySlot = f.here();
        f.empty();
        f.patch(hierarchySlot, f.here());
        xcfHierarchy(f, layer.w, layer.h, 1, layer.mask, spec.coding, map);
    }
    return std::move(f.data);
}

// ---- Layers ----------------------------------------------------------------------------------------------------
inline Painter solidPixel(Pixel sample) {
    return [sample](uint32_t, uint32_t) { return sample; };
}
inline XcfLayer layerOf(std::string name, uint32_t w, uint32_t h, uint32_t type, Pixel sample, int32_t x = 0, int32_t y = 0) {
    XcfLayer layer;
    layer.name = std::move(name);
    layer.w = w;
    layer.h = h;
    layer.type = type;
    layer.x = x;
    layer.y = y;
    layer.paint = solidPixel(sample);
    return layer;
}
inline XcfLayer rgbaLayer(std::string name, uint32_t w, uint32_t h, Pixel color, int32_t x = 0, int32_t y = 0) {
    return layerOf(std::move(name), w, h, 1, color, x, y);
}
inline XcfLayer rgbLayer(std::string name, uint32_t w, uint32_t h, Pixel color, int32_t x = 0, int32_t y = 0) {
    return layerOf(std::move(name), w, h, 0, color, x, y);
}
inline XcfLayer groupLayer(std::string name, uint32_t depth, uint32_t opacity = 255, bool visible = true) {
    XcfLayer layer;
    layer.name = std::move(name);
    layer.w = layer.h = 1;
    layer.group = true;
    layer.depth = depth;
    layer.opacity = opacity;
    layer.visible = visible;
    return layer;
}

// ---- Reading them back -----------------------------------------------------------------------------------------
inline constexpr Pixel red{255, 0, 0, 255}, green{0, 200, 0, 255}, blue{0, 0, 255, 255}, yellow{255, 255, 0, 255};
inline constexpr std::array<int, 4> redPixel{255, 0, 0, 255}, greenPixel{0, 200, 0, 255}, bluePixel{0, 0, 255, 255},
    yellowPixel{255, 255, 0, 255}, halfRed{128, 0, 127, 255};
inline constexpr std::wstring_view corrupt = L"Corrupt GIMP file";

inline Document gimp(const Buffer& file) { return openEnglish(".xcf", file); }
inline Properties propertiesOf(const Document& doc) { return take(doc.handler->read_properties(doc)); }
inline Properties propertiesOf(const Buffer& file) { return propertiesOf(gimp(file)); }
inline std::wstring noteOf(const Buffer& file) { return detail(propertiesOf(file), L"Note"); }
// The error of a file that is refused or cannot be read; empty when it reads.
inline std::string failureOf(const Buffer& file) {
    auto stream = IByteStream::fromMemory(file);
    if (!stream) return "no stream";
    auto opened = HandlerRegistry{}.open(".xcf", *stream);
    if (!opened) return opened.error().message;
    const auto result = opened->handler->read_properties(*opened);
    return result ? std::string() : result.error().message;
}
inline void expectDetail(const Properties& p, std::wstring_view label, std::wstring_view expected, const std::string& context = {}) {
    const auto value = detail(p, label);
    if (value != expected)
        throw std::runtime_error(std::format("{}: {} is '{}', expected '{}'", context, narrow(label), narrow(value), narrow(expected)));
}
inline Buffer patched(Buffer file, size_t at, uint64_t value, size_t size = 4) {
    putBE(file, at, value, size);
    return file;
}

// A file that reads fine but cannot be drawn: its facts and the note stay, the thumbnail is the type icon.
inline void expectCard(const Buffer& file, std::wstring_view note, const std::string& context = {}) {
    const auto doc = gimp(file);
    const auto p = propertiesOf(doc);
    expectDetail(p, L"Note", note, context);
    if (!hasDetail(p, L"Image size") || !hasDetail(p, L"Version")) throw std::runtime_error(context + ": the facts are missing");
    const auto icon = thumbnailOf(doc, 128);
    validate(icon, 128);
    const auto preview = take(doc.handler->render_preview(doc, 256));
    validate(preview, 256);
    if (icon.width != 128 || icon.height != 128 || preview.width != 256 || preview.height != 256 || colors(preview) <= 6)
        throw std::runtime_error(context + ": the card is not the type icon");
}

// ---- The three layers of the basic checks ----------------------------------------------------------------------
inline XcfSpec threeLayers(unsigned version = 11, Coding coding = Coding::zlib) {
    XcfSpec spec;
    spec.version = version;
    spec.coding = coding;
    auto middle = rgbaLayer("Middle", 24, 16, red, 8, 6);
    middle.opacity = 128;
    spec.layers = {rgbaLayer("Top", 12, 8, yellow, 20, 16), middle, rgbLayer("Bottom", 40, 30, blue)};
    return spec;
}
// The middle layer covers x 8..31 and y 6..21 at half opacity, the top one x 20..31 and y 16..23.
inline void expectThreeLayers(const Bitmap& thumb) {
    CHECK(thumb.width == 40 && thumb.height == 30);
    struct Spot {
        UINT x, y;
        std::array<int, 4> color;
    };
    const Spot spots[]{{2, 2, bluePixel},    {7, 6, bluePixel},     {8, 5, bluePixel},      {32, 10, bluePixel},
                       {10, 22, bluePixel},  {35, 25, bluePixel},   {8, 6, halfRed},        {10, 8, halfRed},
                       {31, 6, halfRed},     {8, 21, halfRed},      {19, 21, halfRed},      {19, 16, halfRed},
                       {20, 15, halfRed},    {20, 16, yellowPixel}, {31, 23, yellowPixel},  {25, 18, yellowPixel},
                       {25, 22, yellowPixel}, {31, 21, yellowPixel}};
    for (const auto& spot : spots) expectPixel(thumb, spot.x, spot.y, spot.color);
}
}
