#include "cont_xcf.h"
#include "tools.h"
#include <bit>
#include <cmath>

#if ENABLE_EXTRA_CODECS
namespace eve::cont {
namespace {
constexpr size_t maxLayers = 512, maxProperties = 4096, maxParasites = 256;
constexpr uint32_t maxSide = 1u << 20, tileSide = 64;
constexpr uint64_t maxTiles = 40000, maxLevelTiles = 1u << 20;

enum Property : uint32_t {
    propEnd = 0, propColormap = 1, propFloating = 5, propOpacity = 6, propVisible = 8, propApplyMask = 11,
    propOffsets = 15, propCompression = 17, propResolution = 19, propParasites = 21, propUserUnit = 24,
    propGroupItem = 29, propItemPath = 30, propFloatOpacity = 33,
};

// Sequential big-endian reader; a position past the end of the file throws.
class Cursor {
    Ranged& ranged_;
    uint64_t at_;
    size_t pointer_;
public:
    Cursor(Ranged& ranged, uint64_t at, size_t pointer) : ranged_(ranged), at_(at), pointer_(pointer) {}
    uint64_t position() const noexcept { return at_; }
    void seek(uint64_t at) noexcept { at_ = at; }
    Buffer take(size_t count) {
        auto bytes = ranged_.read(at_, count);
        at_ += count;
        return bytes;
    }
    uint32_t u32() { return static_cast<uint32_t>(number(take(4), 0, 4)); }
    int32_t i32() { return static_cast<int32_t>(u32()); }
    float f32() { return std::bit_cast<float>(u32()); }
    // 4 bytes up to XCF 10, 8 bytes from XCF 11 on.
    uint64_t pointer() { return integer(take(pointer_), 0, pointer_, false); }
    // Length-prefixed text (the length counts the terminating NUL); what is longer than `limit` is skipped.
    std::string text(size_t limit) {
        const uint32_t length = u32();
        if (!length) return {};
        if (length > limit) {
            if (length > ranged_.size() - std::min(ranged_.size(), at_)) raise("Corrupt GIMP file");
            at_ += length;
            return {};
        }
        const auto bytes = take(length);
        return std::string(chars(bytes).substr(0, chars(bytes).find('\0')));
    }
};

struct Palette {
    std::vector<std::array<uint8_t, 3>> colors;
};

struct Image {
    uint32_t version = 0, width = 0, height = 0, base = 0, precision = 0, compression = 0;
    size_t pointer = 4;
    Palette palette;
    bool resolution = false;
    float xdpi = 0, ydpi = 0;
    std::string comment;
};

struct Layer {
    uint32_t width = 0, height = 0, type = 0;
    int32_t x = 0, y = 0;
    uint32_t opacity = 255;
    float floatOpacity = -1;
    bool visible = true, group = false, floating = false, applyMask = true;
    size_t depth = 1;
    uint64_t hierarchy = 0, mask = 0;
    bool shown = true;     // visible itself and inside visible groups only
    unsigned alpha = 255;  // own opacity times the opacities of the groups around it
};

template<class Visit> void eachProperty(Cursor& cursor, uint64_t fileSize, Visit&& visit) {
    for (size_t n = 0; n < maxProperties; ++n) {
        const uint32_t type = cursor.u32(), length = cursor.u32();
        if (type == propEnd) return;
        const uint64_t start = cursor.position();
        if (length > fileSize - start) raise("Corrupt GIMP file");
        uint64_t end = start + length;
        if (type == propUserUnit) {
            // GIMP has always stored a wrong length here; the fields themselves tell where the property ends.
            cursor.u32();
            cursor.u32();
            for (int i = 0; i < 5; ++i) (void)cursor.text(1024);
            end = std::max(end, cursor.position());
        } else {
            visit(type, length);
        }
        cursor.seek(end);
    }
    raise("Corrupt GIMP file");
}

void readColormap(Cursor& cursor, uint32_t length, uint32_t version, Palette& palette) {
    if (length < 4) return;
    uint32_t count = std::min<uint32_t>(cursor.u32(), 256);
    if (version != 0) count = std::min<uint32_t>(count, (length - 4) / 3);
    palette.colors.clear();
    const auto bytes = version == 0 ? Buffer() : cursor.take(size_t(count) * 3);
    for (uint32_t i = 0; i < count; ++i) {
        // XCF 0 never stored the colours; GIMP itself substitutes a grey ramp.
        const auto at = [&](uint32_t channel) {
            return version == 0 ? static_cast<uint8_t>(i) : std::to_integer<uint8_t>(bytes[size_t(i) * 3 + channel]);
        };
        palette.colors.push_back({at(0), at(1), at(2)});
    }
}

void readParasites(Cursor& cursor, uint32_t length, std::string& comment) {
    const uint64_t end = cursor.position() + length;
    for (size_t i = 0; i < maxParasites && cursor.position() + 12 <= end; ++i) {
        const auto name = cursor.text(256);
        cursor.u32();
        const uint32_t size = cursor.u32();
        if (size > end - std::min(end, cursor.position())) break;
        if (name == "gimp-comment" && size <= 64 * KiB) {
            const auto bytes = cursor.take(size);
            comment.assign(chars(bytes).substr(0, chars(bytes).find('\0')));
        } else {
            cursor.seek(cursor.position() + size);
        }
    }
}

Image readHeader(Ranged& ranged, std::vector<uint64_t>& layers, bool& tooMany) {
    Image image;
    const auto tag = ranged.read(9, 5);
    const auto text = chars(tag);
    if (text[0] == 'v') image.version = unsigned(text[1] - '0') * 100 + unsigned(text[2] - '0') * 10 + unsigned(text[3] - '0');
    image.pointer = image.version >= 11 ? 8 : 4;
    Cursor cursor(ranged, 14, image.pointer);
    image.width = cursor.u32();
    image.height = cursor.u32();
    image.base = cursor.u32();
    if (image.base > 2 || !image.width || !image.height || image.width > maxSide || image.height > maxSide)
        raise("Corrupt GIMP file");
    if (image.version >= 4) image.precision = cursor.u32();
    eachProperty(cursor, ranged.size(), [&](uint32_t type, uint32_t length) {
        switch (type) {
        case propColormap: readColormap(cursor, length, image.version, image.palette); break;
        case propCompression:
            if (length >= 1) image.compression = static_cast<uint32_t>(number(cursor.take(1), 0, 1));
            break;
        case propResolution:
            if (length >= 8) {
                image.xdpi = cursor.f32();
                image.ydpi = cursor.f32();
                image.resolution = true;
            }
            break;
        case propParasites: readParasites(cursor, length, image.comment); break;
        default: break;
        }
    });
    for (;;) {
        const uint64_t layer = cursor.pointer();
        if (!layer) break;
        if (layers.size() == maxLayers) {
            tooMany = true;
            break;
        }
        layers.push_back(layer);
    }
    return image;
}

Layer readLayer(Ranged& ranged, uint64_t at, size_t pointer) {
    Cursor cursor(ranged, at, pointer);
    Layer layer;
    layer.width = cursor.u32();
    layer.height = cursor.u32();
    layer.type = cursor.u32();
    if (layer.type > 5 || !layer.width || !layer.height || layer.width > maxSide || layer.height > maxSide)
        raise("Corrupt GIMP file");
    (void)cursor.text(4096);
    eachProperty(cursor, ranged.size(), [&](uint32_t type, uint32_t length) {
        switch (type) {
        case propOpacity:
            if (length >= 4) layer.opacity = std::min<uint32_t>(cursor.u32(), 255);
            break;
        case propFloatOpacity:
            if (length >= 4) layer.floatOpacity = cursor.f32();
            break;
        case propVisible:
            if (length >= 4) layer.visible = cursor.u32() != 0;
            break;
        case propOffsets:
            if (length >= 8) {
                layer.x = cursor.i32();
                layer.y = cursor.i32();
            }
            break;
        case propApplyMask:
            if (length >= 4) layer.applyMask = cursor.u32() != 0;
            break;
        case propFloating: layer.floating = true; break;
        case propGroupItem: layer.group = true; break;
        case propItemPath: layer.depth = std::max<size_t>(1, length / 4); break;
        default: break;
        }
    });
    layer.hierarchy = cursor.pointer();
    layer.mask = cursor.pointer();
    return layer;
}

// Layers are listed top to bottom with every group directly before its children and the nesting depth in the item
// path. A group is not drawn itself but hides its children and scales their opacity.
void resolveGroups(std::vector<Layer>& layers) {
    struct Scope {
        bool shown;
        double opacity;
    };
    std::vector<Scope> stack;
    for (auto& layer : layers) {
        const size_t depth = std::min<size_t>(layer.depth, 32);
        if (stack.size() > depth - 1) stack.resize(depth - 1);
        const Scope parent = stack.empty() ? Scope{true, 1.0} : stack.back();
        const double own = layer.floatOpacity >= 0 ? std::clamp<double>(layer.floatOpacity, 0, 1) : layer.opacity / 255.0;
        const double combined = parent.opacity * own;
        layer.shown = parent.shown && layer.visible;
        layer.alpha = static_cast<unsigned>(std::lround(combined * 255));
        if (layer.group) stack.push_back({layer.shown, combined});
    }
}

uint32_t bytesPerPixel(uint32_t type) {
    constexpr std::array<uint32_t, 6> bytes{3, 4, 1, 2, 1, 2};
    return bytes[type];
}

unsigned div255(unsigned value) { return (value + 127) / 255; }

std::array<uint8_t, 256> linearToSrgb() {
    std::array<uint8_t, 256> table{};
    for (size_t i = 0; i < table.size(); ++i) {
        const double linear = double(i) / 255;
        const double encoded = linear <= 0.0031308 ? linear * 12.92 : 1.055 * std::pow(linear, 1 / 2.4) - 0.055;
        table[i] = static_cast<uint8_t>(std::lround(std::clamp(encoded, 0.0, 1.0) * 255));
    }
    return table;
}

// Where the tile pointers of one layer (or layer mask) start.
struct Level {
    uint32_t bpp = 0;
    uint64_t tiles = 0, across = 0, down = 0;
};

void rleTile(Bytes data, uint32_t pixels, uint32_t bpp, uint8_t* out) {
    size_t at = 0;
    const auto next = [&]() -> unsigned {
        if (at >= data.size()) raise("Corrupt GIMP file");
        return std::to_integer<unsigned>(data[at++]);
    };
    // Each channel is stored on its own as runs: 0..127 repeat one byte, 128..255 copy literals; the value 127 and
    // 128 announce a 16-bit run length.
    for (uint32_t channel = 0; channel < bpp; ++channel) {
        uint32_t done = 0;
        while (done < pixels) {
            const unsigned op = next();
            const bool literal = op >= 128;
            size_t run = literal ? 256 - op : op + 1;
            if (run == 128) {
                const unsigned high = next(), low = next();
                run = high << 8 | low;
            }
            if (run > pixels - done) raise("Corrupt GIMP file");
            if (literal) {
                if (run > data.size() - at) raise("Corrupt GIMP file");
                for (size_t i = 0; i < run; ++i) out[(done + i) * bpp + channel] = std::to_integer<uint8_t>(data[at + i]);
                at += run;
            } else {
                const auto value = static_cast<uint8_t>(next());
                for (size_t i = 0; i < run; ++i) out[(done + i) * bpp + channel] = value;
            }
            done += static_cast<uint32_t>(run);
        }
    }
}

class Composer {
    Ranged& ranged_;
    const Deadline& deadline_;
    const Image& image_;
    std::vector<uint8_t> canvas_;
    std::array<uint8_t, 256> linear_ = linearToSrgb();
    std::array<std::array<uint8_t, 3>, 256> palette_{};
    bool useLinear_;
    uint64_t tiles_ = 0;
    bool drawn_ = false;

    Level open(uint64_t hierarchy, uint32_t width, uint32_t height, uint32_t bpp) {
        Cursor top(ranged_, hierarchy, image_.pointer);
        if (top.u32() != width || top.u32() != height || top.u32() != bpp) raise("Corrupt GIMP file");
        const uint64_t level = top.pointer();
        if (!level) raise("Corrupt GIMP file");
        Cursor first(ranged_, level, image_.pointer);
        if (first.u32() != width || first.u32() != height) raise("Corrupt GIMP file");
        Level out{bpp, first.position(), (uint64_t(width) + tileSide - 1) / tileSide, (uint64_t(height) + tileSide - 1) / tileSide};
        if (out.across * out.down > maxLevelTiles) raise("The image is too complex to draw");
        return out;
    }
    Level openMask(const Layer& layer) {
        Cursor cursor(ranged_, layer.mask, image_.pointer);
        if (cursor.u32() != layer.width || cursor.u32() != layer.height) raise("Corrupt GIMP file");
        (void)cursor.text(4096);
        eachProperty(cursor, ranged_.size(), [](uint32_t, uint32_t) {});
        const uint64_t hierarchy = cursor.pointer();
        if (!hierarchy) raise("Corrupt GIMP file");
        return open(hierarchy, layer.width, layer.height, 1);
    }
    // Pointers of the tiles firstX..lastX in tile row `row` plus the one after them, which tells where the last one
    // ends (0 when the list stops there).
    std::vector<uint64_t> pointers(const Level& level, uint64_t row, uint64_t firstX, uint64_t lastX) {
        const size_t size = image_.pointer, wanted = static_cast<size_t>(lastX - firstX + 1);
        const auto bytes = ranged_.readUpTo(level.tiles + (row * level.across + firstX) * size, (wanted + 1) * size);
        if (bytes.size() < wanted * size) raise("Corrupt GIMP file");
        std::vector<uint64_t> out;
        for (size_t at = 0; at + size <= bytes.size(); at += size) out.push_back(integer(bytes, at, size, false));
        out.resize(wanted + 1, 0);
        return out;
    }
    // Interleaved samples of one tile.
    std::vector<uint8_t> load(const Level& level, uint64_t pointer, uint64_t next, uint32_t pixels) {
        if (!pointer || pointer >= ranged_.size()) raise("Corrupt GIMP file");
        const uint64_t raw = uint64_t(pixels) * level.bpp;
        const uint64_t bound = image_.compression == 0 ? raw : raw + raw / 2 + 64;
        const uint64_t length = std::min(next > pointer && next - pointer <= bound ? next - pointer : bound,
                                         ranged_.size() - pointer);
        const auto data = ranged_.read(pointer, static_cast<size_t>(length));
        std::vector<uint8_t> out(static_cast<size_t>(raw));
        if (image_.compression == 0) {
            if (data.size() < raw) raise("Corrupt GIMP file");
            std::memcpy(out.data(), data.data(), out.size());
        } else if (image_.compression == 1) {
            rleTile(data, pixels, level.bpp, out.data());
        } else {
            const auto inflated = inflateZlib(data, out.size());
            if (!inflated || inflated->size() != out.size()) raise("Corrupt GIMP file");
            std::memcpy(out.data(), inflated->data(), out.size());
        }
        return out;
    }
    void toRgba(uint32_t type, const std::vector<uint8_t>& raw, uint32_t pixels, uint8_t* out) const {
        const uint8_t* in = raw.data();
        uint8_t* const start = out;
        switch (type) {
        case 0:
            for (uint32_t i = 0; i < pixels; ++i, in += 3, out += 4) {
                out[0] = in[0]; out[1] = in[1]; out[2] = in[2]; out[3] = 255;
            }
            break;
        case 1: std::memcpy(out, in, size_t(pixels) * 4); break;
        case 2:
            for (uint32_t i = 0; i < pixels; ++i, ++in, out += 4) {
                out[0] = out[1] = out[2] = in[0]; out[3] = 255;
            }
            break;
        case 3:
            for (uint32_t i = 0; i < pixels; ++i, in += 2, out += 4) {
                out[0] = out[1] = out[2] = in[0]; out[3] = in[1];
            }
            break;
        default:
            for (uint32_t i = 0; i < pixels; ++i, in += bytesPerPixel(type), out += 4) {
                const auto& rgb = palette_[in[0]];
                out[0] = rgb[0]; out[1] = rgb[1]; out[2] = rgb[2]; out[3] = type == 4 ? 255 : in[1];
            }
            break;
        }
        if (useLinear_ && type <= 3)
            for (size_t i = 0; i < size_t(pixels) * 4; i += 4)
                for (size_t c = 0; c < 3; ++c) start[i + c] = linear_[start[i + c]];
    }
    // Normal blend of a straight-alpha RGBA tile (whatever the layer mode says) at canvas position (left, top).
    void blend(int64_t left, int64_t top, uint32_t width, uint32_t height, const std::vector<uint8_t>& rgba, unsigned opacity) {
        const int64_t from = std::max<int64_t>(0, -left), to = std::min<int64_t>(width, int64_t(image_.width) - left);
        for (uint32_t y = 0; y < height; ++y) {
            const int64_t cy = top + y;
            if (cy < 0 || cy >= image_.height) continue;
            for (int64_t x = from; x < to; ++x) {
                const uint8_t* s = &rgba[(size_t(y) * width + size_t(x)) * 4];
                const unsigned sa = div255(s[3] * opacity);
                if (!sa) continue;
                uint8_t* d = &canvas_[(size_t(cy) * image_.width + size_t(left + x)) * 4];
                if (sa == 255 || d[3] == 0) {
                    d[0] = s[0]; d[1] = s[1]; d[2] = s[2];
                    d[3] = static_cast<uint8_t>(sa);
                    continue;
                }
                const unsigned back = div255(d[3] * (255 - sa)), out = sa + back;
                for (int c = 0; c < 3; ++c) d[c] = static_cast<uint8_t>((s[c] * sa + d[c] * back + out / 2) / out);
                d[3] = static_cast<uint8_t>(out);
            }
        }
    }
public:
    Composer(Ranged& ranged, const Deadline& deadline, const Image& image)
        : ranged_(ranged), deadline_(deadline), image_(image),
          canvas_(size_t(image.width) * image.height * 4), useLinear_(image.version >= 5 && image.precision == 100) {
        std::copy_n(image.palette.colors.begin(), std::min<size_t>(image.palette.colors.size(), palette_.size()), palette_.begin());
    }
    [[nodiscard]] bool drawn() const noexcept { return drawn_; }
    [[nodiscard]] std::span<const BYTE> pixels() const noexcept { return canvas_; }

    void draw(const Layer& layer, unsigned opacity) {
        const int64_t left = std::max<int64_t>(0, -int64_t(layer.x)), top = std::max<int64_t>(0, -int64_t(layer.y));
        const int64_t right = std::min<int64_t>(layer.width, int64_t(image_.width) - layer.x);
        const int64_t bottom = std::min<int64_t>(layer.height, int64_t(image_.height) - layer.y);
        if (right <= left || bottom <= top) return;
        const Level color = open(layer.hierarchy, layer.width, layer.height, bytesPerPixel(layer.type));
        std::optional<Level> mask;
        if (layer.mask && layer.applyMask) mask = openMask(layer);
        const uint64_t firstX = uint64_t(left) / tileSide, lastX = uint64_t(right - 1) / tileSide;
        const uint64_t firstY = uint64_t(top) / tileSide, lastY = uint64_t(bottom - 1) / tileSide;
        drawn_ = true;
        std::vector<uint8_t> rgba;
        for (uint64_t ty = firstY; ty <= lastY; ++ty) {
            const auto colorTiles = pointers(color, ty, firstX, lastX);
            const auto maskTiles = mask ? pointers(*mask, ty, firstX, lastX) : std::vector<uint64_t>();
            for (uint64_t tx = firstX; tx <= lastX; ++tx) {
                deadline_.check();
                if (++tiles_ > maxTiles) raise("The image is too complex to draw");
                const auto slot = static_cast<size_t>(tx - firstX);
                const auto width = static_cast<uint32_t>(std::min<uint64_t>(tileSide, layer.width - tx * tileSide));
                const auto height = static_cast<uint32_t>(std::min<uint64_t>(tileSide, layer.height - ty * tileSide));
                const uint32_t pixels = width * height;
                rgba.resize(size_t(pixels) * 4);
                toRgba(layer.type, load(color, colorTiles[slot], colorTiles[slot + 1], pixels), pixels, rgba.data());
                if (mask) {
                    const auto alpha = load(*mask, maskTiles[slot], maskTiles[slot + 1], pixels);
                    for (uint32_t i = 0; i < pixels; ++i) rgba[i * 4 + 3] = static_cast<uint8_t>(div255(rgba[i * 4 + 3] * alpha[i]));
                }
                blend(int64_t(layer.x) + int64_t(tx * tileSide), int64_t(layer.y) + int64_t(ty * tileSide), width, height, rgba, opacity);
            }
        }
    }
};

bool eightBit(const Image& image) {
    if (image.version < 4) return true;
    if (image.version == 4) return image.precision == 0;
    return image.precision == 100 || image.precision == 150 || image.precision == 175;
}

std::wstring dpi(float x, float y) {
    const auto valid = [](float v) { return std::isfinite(v) && v > 0 && v < 100000; };
    if (!valid(x) || !valid(y)) return {};
    return std::abs(x - y) < 0.01f ? decimal(x, 1) + L" dpi" : decimal(x, 1) + L" x " + decimal(y, 1) + L" dpi";
}
}

Result<Info> readXcf(const Document& doc) {
    return guarded([&]() -> Result<Info> {
        if (!xcfProbe(doc.data)) raise("Corrupt GIMP file");
        Ranged ranged(doc, 192 * MiB, 64 * KiB);
        const Deadline deadline;
        std::vector<uint64_t> pointers;
        bool tooMany = false;
        const Image image = readHeader(ranged, pointers, tooMany);
        std::vector<Layer> layers;
        if (!tooMany)
            for (const auto pointer : pointers) layers.push_back(readLayer(ranged, pointer, image.pointer));
        resolveGroups(layers);

        size_t drawable = 0, groups = 0;
        bool alpha = false;
        for (const auto& layer : layers) {
            if (layer.group) {
                ++groups;
            } else if (!layer.floating) {
                ++drawable;
                alpha = alpha || (layer.type & 1) != 0;
            }
        }
        const auto text = [&](std::wstring_view english) { return std::wstring(doc.language.text(english)); };

        Info info;
        info.title = L"GIMP";
        info.width = image.width;
        info.height = image.height;
        info.channels = (image.base == 0 ? 3 : 1) + (alpha ? 1 : 0);
        info.add(L"Image size", dimensions(image.width, image.height));
        info.add(L"Layers", tooMany ? std::to_wstring(maxLayers) + L"+" : std::to_wstring(drawable));
        info.add(L"Color mode", image.base == 0 ? L"RGB" : text(image.base == 1 ? L"Grayscale" : L"Indexed"));
        if (image.resolution) info.add(L"Resolution", dpi(image.xdpi, image.ydpi));
        info.add(L"Comment", clean(image.comment, 160));
        info.comment = clean(image.comment, 400);
        const bool simple = eightBit(image);
        info.addMore(L"Precision", text(simple ? L"8-bit" : L"16-bit or higher"));
        info.addMore(L"Compression", image.compression == 0 ? text(L"None") : image.compression == 1 ? L"RLE"
                                     : image.compression == 2 ? L"zlib" : L"Fractal");
        info.addMore(L"Version", image.version ? std::format(L"XCF v{:03}", image.version) : L"XCF v0");
        if (groups) info.addMore(L"Groups", std::to_wstring(groups));

        std::string note;
        if (tooMany) note = "The image is too complex to draw";
        else if (!simple) note = "Only 8-bit images can be drawn";
        else if (image.compression > 2) note = "This compression is not supported";
        else if (!validImage(image.width, image.height)) note = "The image is too large to draw";
        else
            try {
                Composer composer(ranged, deadline, image);
                for (auto it = layers.rbegin(); it != layers.rend(); ++it)
                    if (!it->group && !it->floating && it->shown && it->alpha) composer.draw(*it, it->alpha);
                if (composer.drawn()) info.image = rgbaBitmap(composer.pixels(), image.width, image.height);
                else note = "No visible layers";
            } catch (const Failure& failure) {
                note = failure.message;
            } catch (const wil::ResultException&) {
                note = "Corrupt GIMP file";
            } catch (const std::bad_alloc&) {
                note = "The image is too large to draw";
            }
        if (!note.empty()) {
            const auto english = widen(note);
            info.add(L"Note", text(english));
        }
        return info;
    });
}
}
#endif
