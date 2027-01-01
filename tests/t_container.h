#pragma once
#include "harness.h"
#include <functional>
#include <optional>

// Fixtures of the container tests (Blender, binary G-code, Paint.NET, Affinity, CorelDRAW, GIMP). Every file is built in
// memory; nothing here touches the disk.
namespace tests::container {
using namespace std::string_view_literals;

inline void append(Buffer& out, Bytes more) { out.insert(out.end(), more.begin(), more.end()); }
inline void append(Buffer& out, std::string_view text) { append(out, bytes(text)); }
inline void appendInt(Buffer& out, uint64_t value, size_t count, bool little = true) {
    for (size_t i = 0; i < count; ++i)
        out.push_back(static_cast<std::byte>((value >> (8 * (little ? i : count - 1 - i))) & 255));
}
inline Buffer zeros(size_t count) { return Buffer(count, std::byte{0}); }

inline std::wstring detail(const Properties& properties, std::wstring_view label) {
    for (const auto& [key, value] : properties.details)
        if (key == label) return value;
    return {};
}
inline bool hasDetail(const Properties& properties, std::wstring_view label) {
    return std::ranges::any_of(properties.details, [&](const auto& entry) { return entry.first == label; });
}

// Thumbnails whose shorter side reaches 48 px carry the type badge in their bottom-right corner.
inline bool underBadge(const Bitmap& image, UINT x, UINT y) {
    const UINT shortest = std::min(image.width, image.height);
    if (shortest < 48) return false;
    const UINT side = std::clamp<UINT>(static_cast<UINT>(static_cast<float>(shortest) * .36f), 24, 128);
    const UINT margin = std::max(1u, shortest / 48);
    return x + side + margin >= image.width && y + side + margin >= image.height;
}

// Straight RGBA expected at (x, y) of a premultiplied BGRA bitmap; the message names the pixel that differs.
inline void expectPixel(const Bitmap& image, UINT x, UINT y, std::array<int, 4> straight, int tolerance = 2) {
    if (x >= image.width || y >= image.height)
        throw std::runtime_error(std::format("pixel ({}, {}) is outside the {}x{} bitmap", x, y, image.width, image.height));
    if (underBadge(image, x, y))
        throw std::runtime_error(std::format("pixel ({}, {}) lies under the type badge of the thumbnail", x, y));
    const auto p = pixel(image, x, y);
    const int a = straight[3];
    const std::array<int, 4> expected{straight[2] * a / 255, straight[1] * a / 255, straight[0] * a / 255, a};
    for (size_t i = 0; i < 4; ++i)
        if (std::abs(static_cast<int>(p[i]) - expected[i]) > tolerance)
            throw std::runtime_error(std::format("pixel ({}, {}) is B{} G{} R{} A{}, expected B{} G{} R{} A{}", x, y, p[0], p[1],
                                                 p[2], p[3], expected[0], expected[1], expected[2], expected[3]));
}

inline Document openWith(std::string ext, std::shared_ptr<IByteStream> stream) {
    auto doc = take(HandlerRegistry{}.open(std::move(ext), std::move(stream)));
    doc.language = take(Language::parse("en"));
    return doc;
}
// The thumbnail the handler draws for `side` (pictures are never enlarged).
inline Bitmap thumbnailOf(const Document& doc, UINT side = 256) { return take(doc.handler->render_thumbnail(doc, side)); }
// The error message of a file whose content does not fit its extension; empty when it opens.
inline std::string rejection(std::string ext, Bytes content) {
    auto stream = IByteStream::fromMemory(content);
    if (!stream) return "no stream";
    auto opened = HandlerRegistry{}.open(std::move(ext), *stream);
    return opened ? std::string() : opened.error().message;
}
// Whether the handlers for this extension are part of the build (the Paint.NET/Affinity/CorelDRAW/GIMP handler is optional).
inline bool handled(std::string_view ext) { return HandlerRegistry{}.lookup(ext) != nullptr; }

// Runs the whole pipeline on `content`. Failing results are fine; an escaping exception or a hang is not.
inline bool exercise(const std::string& ext, Bytes content, UINT thumbnail = 64) {
    auto stream = IByteStream::fromMemory(content);
    if (!stream) return false;
    auto opened = HandlerRegistry{}.open(ext, *stream);
    if (!opened) return false;
    (void)opened->handler->read_properties(*opened);
    (void)opened->handler->render_thumbnail(*opened, thumbnail);
    return true;
}
// Feeds every `step`-th truncation of `sample` through exercise(); each case must finish in a few seconds.
inline void sweep(const std::string& ext, Bytes sample, size_t step) {
    for (size_t cut = 1; cut <= sample.size(); cut += step) {
        const auto start = std::chrono::steady_clock::now();
        (void)exercise(ext, sample.first(cut));
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(4));
    }
}
inline double seconds(std::chrono::steady_clock::time_point since) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
}

// A stream that claims any size but only holds a few real pieces (zeros elsewhere, or a repeating pattern after
// `cycle`), and counts what the reader asked for.
class VirtualStream final : public IByteStream {
    struct Piece {
        uint64_t at;
        Buffer data;
    };
    uint64_t total_;
    std::vector<Piece> pieces_;
    uint64_t cycleFrom_ = UINT64_MAX;
    Buffer pattern_;
public:
    mutable uint64_t requested = 0, reads = 0, largest = 0;
    explicit VirtualStream(uint64_t total) : total_(total) {}
    VirtualStream& put(uint64_t at, Bytes data) {
        pieces_.push_back({at, Buffer(data.begin(), data.end())});
        return *this;
    }
    VirtualStream& cycle(uint64_t from, Bytes pattern) {
        cycleFrom_ = from;
        pattern_.assign(pattern.begin(), pattern.end());
        return *this;
    }
    uint64_t size() const override { return total_; }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (offset >= total_) return Buffer{};
        length = static_cast<size_t>(std::min<uint64_t>(length, total_ - offset));
        requested += length;
        ++reads;
        largest = std::max<uint64_t>(largest, length);
        Buffer out(length);
        if (!pattern_.empty())
            for (size_t i = 0; i < length; ++i)
                if (offset + i >= cycleFrom_) out[i] = pattern_[(offset + i - cycleFrom_) % pattern_.size()];
        for (const auto& piece : pieces_) {
            const uint64_t from = std::max(offset, piece.at), to = std::min<uint64_t>(offset + length, piece.at + piece.data.size());
            if (from < to) std::memcpy(out.data() + (from - offset), piece.data.data() + (from - piece.at), static_cast<size_t>(to - from));
        }
        return out;
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};

inline uint32_t crc32Of(Bytes data) {
    return static_cast<uint32_t>(mz_crc32(0, reinterpret_cast<const mz_uint8*>(data.data()), data.size()));
}
inline Buffer zlibPack(Bytes data) {
    mz_ulong size = mz_compressBound(static_cast<mz_ulong>(data.size()));
    Buffer out(size);
    CHECK(mz_compress(reinterpret_cast<unsigned char*>(out.data()), &size, reinterpret_cast<const unsigned char*>(data.data()),
                      static_cast<mz_ulong>(data.size())) == MZ_OK);
    out.resize(size);
    return out;
}
inline std::string base64(Bytes data) {
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < data.size(); i += 3) {
        const uint32_t a = std::to_integer<uint32_t>(data[i]);
        const uint32_t b = i + 1 < data.size() ? std::to_integer<uint32_t>(data[i + 1]) : 0;
        const uint32_t c = i + 2 < data.size() ? std::to_integer<uint32_t>(data[i + 2]) : 0;
        const uint32_t v = a << 16 | b << 8 | c;
        out += alphabet[v >> 18];
        out += alphabet[(v >> 12) & 63];
        out += i + 1 < data.size() ? alphabet[(v >> 6) & 63] : '=';
        out += i + 2 < data.size() ? alphabet[v & 63] : '=';
    }
    return out;
}

// ---- pictures ----------------------------------------------------------------------------------------------------
// Straight RGBA, top row first, every pixel different for the sizes the tests use.
inline Buffer pattern(UINT w, UINT h) {
    Buffer out;
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) {
            out.push_back(static_cast<std::byte>((20 + 50 * x + 7 * y) & 255));
            out.push_back(static_cast<std::byte>((30 + 90 * y + 3 * x) & 255));
            out.push_back(static_cast<std::byte>((200 - 11 * (x + y * w)) & 255));
            out.push_back(static_cast<std::byte>(255 - 16 * (y % 8)));
        }
    return out;
}
// The (x, y) pixel of pattern(w, h) as straight RGBA.
inline std::array<int, 4> patternPixel(UINT w, UINT x, UINT y) {
    return {static_cast<int>((20 + 50 * x + 7 * y) & 255), static_cast<int>((30 + 90 * y + 3 * x) & 255),
            static_cast<int>((200 - 11 * (x + y * w)) & 255), static_cast<int>(255 - 16 * (y % 8))};
}

// QOI as the reference encoder writes it (runs, index, diff, luma, rgb, rgba).
inline Buffer qoi(UINT w, UINT h, const Buffer& rgba, unsigned channels = 4, bool marker = true) {
    Buffer out = buffer("qoif");
    appendInt(out, w, 4, false);
    appendInt(out, h, 4, false);
    out.push_back(static_cast<std::byte>(channels));
    out.push_back(std::byte{0});
    std::array<std::array<uint8_t, 4>, 64> index{};
    std::array<uint8_t, 4> previous{0, 0, 0, 255};
    unsigned run = 0;
    const size_t count = size_t(w) * h;
    const auto emit = [&](unsigned value) { out.push_back(static_cast<std::byte>(value)); };
    for (size_t i = 0; i < count; ++i) {
        std::array<uint8_t, 4> px{};
        for (size_t c = 0; c < 4; ++c) px[c] = std::to_integer<uint8_t>(rgba[i * 4 + c]);
        if (channels == 3) px[3] = 255;
        if (px == previous) {
            if (++run == 62 || i + 1 == count) {
                emit(0xc0 | (run - 1));
                run = 0;
            }
            continue;
        }
        if (run) {
            emit(0xc0 | (run - 1));
            run = 0;
        }
        const size_t slot = (px[0] * 3 + px[1] * 5 + px[2] * 7 + px[3] * 11) % 64;
        if (index[slot] == px) {
            emit(static_cast<unsigned>(slot));
        } else {
            index[slot] = px;
            if (px[3] == previous[3]) {
                const int dr = static_cast<int8_t>(px[0] - previous[0]), dg = static_cast<int8_t>(px[1] - previous[1]),
                          db = static_cast<int8_t>(px[2] - previous[2]);
                if (dr > -3 && dr < 2 && dg > -3 && dg < 2 && db > -3 && db < 2) {
                    emit(0x40 | static_cast<unsigned>((dr + 2) << 4 | (dg + 2) << 2 | (db + 2)));
                } else if (dr - dg > -9 && dr - dg < 8 && dg > -33 && dg < 32 && db - dg > -9 && db - dg < 8) {
                    emit(0x80 | static_cast<unsigned>(dg + 32));
                    emit(static_cast<unsigned>((dr - dg + 8) << 4 | (db - dg + 8)));
                } else {
                    emit(0xfe);
                    for (size_t c = 0; c < 3; ++c) emit(px[c]);
                }
            } else {
                emit(0xff);
                for (size_t c = 0; c < 4; ++c) emit(px[c]);
            }
        }
        previous = px;
    }
    if (marker) {
        for (int i = 0; i < 7; ++i) emit(0);
        emit(1);
    }
    return out;
}

// ---- Blender -----------------------------------------------------------------------------------------------------
struct BlendSpec {
    bool wide = true, little = true, thumbnail = true, render = true, glob = true;
    bool modern = false;               // "BLENDER17-01v0500" header and 32-byte block headers (Blender 4.5 and 5)
    unsigned version = 293;
    UINT width = 4, height = 2;
    Buffer rgba;                       // thumbnail, top row first; pattern(width, height) when empty
    int first = 1, last = 250;
    std::string scene = "Scene";
    size_t gap = 0;                    // bytes of an unrelated block between REND and TEST
    size_t blocks = 0;                 // empty unrelated blocks between REND and TEST
};
inline void blendBlock(Buffer& out, const BlendSpec& spec, std::string_view code, Bytes data,
                       std::optional<uint64_t> length = std::nullopt) {
    append(out, code);
    if (spec.modern) {
        appendInt(out, 0, 4, spec.little);                           // SDNA index
        appendInt(out, 0x5555aaaa, 8, spec.little);                  // old pointer
        appendInt(out, length.value_or(data.size()), 8, spec.little);
        appendInt(out, 1, 8, spec.little);                           // count
    } else {
        appendInt(out, length.value_or(data.size()), 4, spec.little);
        appendInt(out, 0x5555aaaa, spec.wide ? 8 : 4, spec.little);
        appendInt(out, 0, 4, spec.little);
        appendInt(out, 1, 4, spec.little);
    }
    append(out, data);
}
inline Buffer blendHeader(const BlendSpec& spec) {
    if (spec.modern) return buffer(std::format("BLENDER17-01{}{:04}", spec.little ? 'v' : 'V', spec.version));
    return buffer(std::format("BLENDER{}{}{:03}", spec.wide ? '-' : '_', spec.little ? 'v' : 'V', spec.version));
}
inline Buffer renderBlock(const BlendSpec& spec) {
    Buffer data;
    appendInt(data, static_cast<uint32_t>(spec.first), 4, spec.little);
    appendInt(data, static_cast<uint32_t>(spec.last), 4, spec.little);
    Buffer name(64);
    std::memcpy(name.data(), spec.scene.data(), std::min<size_t>(63, spec.scene.size()));
    append(data, name);
    return data;
}
// The TEST payload: width, height and the rows bottom-up.
inline Buffer thumbnailBlock(const BlendSpec& spec) {
    const auto rgba = spec.rgba.empty() ? pattern(spec.width, spec.height) : spec.rgba;
    Buffer data;
    appendInt(data, spec.width, 4, spec.little);
    appendInt(data, spec.height, 4, spec.little);
    for (UINT row = spec.height; row-- > 0;)
        append(data, Bytes(rgba).subspan(size_t(row) * spec.width * 4, size_t(spec.width) * 4));
    return data;
}
inline Buffer blendFile(const BlendSpec& spec = {}) {
    Buffer out = blendHeader(spec);
    if (spec.render) blendBlock(out, spec, "REND", renderBlock(spec));
    for (size_t i = 0; i < spec.blocks; ++i) blendBlock(out, spec, "JUNK", {});
    if (spec.gap) blendBlock(out, spec, "JUNK", Buffer(spec.gap, std::byte{0x5a}));
    if (spec.thumbnail) blendBlock(out, spec, "TEST", thumbnailBlock(spec));
    if (spec.glob) blendBlock(out, spec, "GLOB", zeros(64));
    blendBlock(out, spec, "ENDB", {});
    return out;
}
inline std::string_view asText(const Buffer& data) { return {reinterpret_cast<const char*>(data.data()), data.size()}; }
// Blender 2.x/3.x legacy compression: the whole file as one gzip stream.
inline Buffer gzipOf(Bytes data) { return gzip({reinterpret_cast<const char*>(data.data()), data.size()}); }
// The same with the compressor's best effort, for inputs that must shrink a lot (decompression bombs).
inline Buffer gzipBest(Bytes data) {
    size_t size{};
    constexpr int flags = static_cast<int>(TDEFL_DEFAULT_MAX_PROBES) | static_cast<int>(TDEFL_GREEDY_PARSING_FLAG);
    void* packed = tdefl_compress_mem_to_heap(data.data(), data.size(), &size, flags);
    CHECK(packed);
    auto release = wil::scope_exit([&] { mz_free(packed); });
    Buffer out = buffer(std::string_view("\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\xff", 10));
    append(out, Bytes(static_cast<const std::byte*>(packed), size));
    appendInt(out, crc32Of(data), 4);
    appendInt(out, data.size(), 4);
    return out;
}

// ---- Zstandard, assembled by hand (raw and RLE blocks only) --------------------------------------------------------
class ZstdFrame {
    static constexpr size_t maxBlock = 128 * 1024;
    Buffer out_;
    void block(unsigned type, size_t size, bool last) {
        appendInt(out_, (last ? 1u : 0u) | type << 1 | static_cast<uint32_t>(size) << 3, 3);
    }
public:
    ZstdFrame() {
        appendInt(out_, 0xfd2fb528u, 4);
        out_.push_back(std::byte{0x00});   // no content size, checksum or dictionary: the window descriptor follows
        out_.push_back(std::byte{0x58});   // 2 MiB window
    }
    ZstdFrame& raw(Bytes data) {
        for (size_t at = 0; at < data.size(); at += maxBlock) {
            const size_t n = std::min(maxBlock, data.size() - at);
            block(0, n, false);
            append(out_, data.subspan(at, n));
        }
        return *this;
    }
    // `count` copies of one byte: 4 bytes of RLE block per 128 KiB.
    ZstdFrame& repeat(uint8_t value, size_t count) {
        for (size_t at = 0; at < count; at += maxBlock) {
            block(1, std::min(maxBlock, count - at), false);
            out_.push_back(static_cast<std::byte>(value));
        }
        return *this;
    }
    // Ends the frame with an empty last block. Append it to the file as is.
    Buffer finish() {
        block(0, 0, true);
        return std::move(out_);
    }
    // The bytes of the file so far without closing the frame (a frame that simply never ends).
    const Buffer& openEnded() const { return out_; }
};
inline Buffer zstdOf(Bytes content) { return ZstdFrame().raw(content).finish(); }
// Zstandard's skippable frame, where the seekable format keeps its seek table.
inline Buffer zstdSkippable(Bytes data) {
    Buffer out;
    appendInt(out, 0x184d2a5e, 4);
    appendInt(out, data.size(), 4);
    append(out, data);
    return out;
}

// ---- Prusa / Bambu binary G-code -----------------------------------------------------------------------------------
inline Buffer bgHeader(unsigned version = 1, unsigned checksum = 1) {
    Buffer out = buffer("GCDE");
    appendInt(out, version, 4);
    appendInt(out, checksum, 2);
    return out;
}
// type 0 file metadata, 1 G-code, 2 slicer metadata, 3 printer metadata, 4 print metadata, 5 thumbnail.
inline Buffer bgBlock(unsigned type, unsigned compression, Bytes params, Bytes data, size_t uncompressed, bool checksum,
                      bool damage = false) {
    Buffer out;
    appendInt(out, type, 2);
    appendInt(out, compression, 2);
    appendInt(out, uncompressed, 4);
    if (compression) appendInt(out, data.size(), 4);
    append(out, params);
    append(out, data);
    if (checksum) appendInt(out, crc32Of(out) ^ (damage ? 1u : 0u), 4);
    return out;
}
inline Buffer bgMetadata(unsigned type, std::string_view ini, bool checksum, unsigned compression = 0, Bytes packed = {}) {
    Buffer params;
    appendInt(params, 0, 2);   // INI encoding
    if (compression == 0) return bgBlock(type, 0, params, bytes(ini), ini.size(), checksum);
    if (compression == 1) {
        const auto deflated = zlibPack(bytes(ini));
        return bgBlock(type, 1, params, deflated, ini.size(), checksum);
    }
    return bgBlock(type, compression, params, packed, ini.size(), checksum);
}
inline Buffer bgThumbnail(unsigned format, UINT w, UINT h, Bytes image, bool checksum, bool damage = false) {
    Buffer params;
    appendInt(params, format, 2);
    appendInt(params, w, 2);
    appendInt(params, h, 2);
    return bgBlock(5, 0, params, image, image.size(), checksum, damage);
}
// A G-code block full of garbage: the reader must stop before it.
inline Buffer bgGcode(bool checksum) {
    Buffer params;
    appendInt(params, 0, 2);
    const auto junk = Buffer(300, std::byte{0x99});
    return bgBlock(1, 3, params, junk, 5000, checksum);
}

inline constexpr std::string_view printerMetadata =
    "printer_model=MK4\nfilament_type=PLA\nnozzle_diameter=0.4\nlayer_height=0.2\nmax_layer_z=24.2\n"
    "estimated printing time (normal mode)=1h 27m 7s\nfilament used [mm]=6823.40\nfilament used [g]=20.35\n";

// The same kind of text with the slicer name, and what the reference Heatshrink encoder (python heatshrink2) makes of it
// with window 11 (bgcode compression 2) and window 12 (compression 3), both with a look-ahead of 4.
inline constexpr std::string_view slicerMetadata =
    "Producer=PrusaSlicer 2.7.1\nprinter_model=MK4\nfilament_type=PLA\nnozzle_diameter=0.4\nlayer_height=0.2\n"
    "max_layer_z=24.2\nestimated printing time (normal mode)=1h 27m 7s\nfilament used [mm]=6823.40\n"
    "filament used [g]=20.35\n";
inline Buffer slicerMetadata11() {
    return take(base64Decode(
        "qFyt9kutjstyntQuV1udhqdstIBZSCZS6by6Ywq4XK0266WW5V+22+yWW2T2m0uaQqzWm2WG22W3XSv3S83Cyz2oUygwq3W+9Xq2WWv2S0gLkB"
        "WU9mEumkKtlhvIGpWiy2mz2i6AIFMoVbbDeK+Aot6nsymgCBWW53S022w3Sy2SQAxpabdZ5AAgVlkEot1vuVtsNskAOJymezG0SCZTe2yCb3MH"
        "eJBdbmBmVbtttrs9m04mUzl00mADX2euz2ZTCXTOawo=", 4096));
}
inline Buffer slicerMetadata12() {
    return take(base64Decode(
        "qFyt9kutjstyntQuV1udhqdstIAspBMpdN5dMYVcLlabddLLcq/bbfZLLbJ7TaXNIVZrTbLDbbLbrpX7pebhZZ7UKZQYVbrfer1bLLX7JaQC5AKynsw"
        "l00hVssN5AalaLLabPaLoAQKZQq22G8V8Aot6nsymgBArLc7pabbYbpZbJIAMaWm3WeQAECssglFut9ytthtkgA4nKZ7MbRIJlN7bIJvcwO8SC63MBm"
        "Vbtttrs9m04mUzl00mABr7PXZ7MphLpnNYUA==", 4096));
}
}
