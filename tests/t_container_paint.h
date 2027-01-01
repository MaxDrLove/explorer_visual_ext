#pragma once
#include "t_container.h"

// Paint.NET, Affinity and CorelDRAW fixtures. Every picture is a real PNG or DIB, so the handlers decode them with WIC.
namespace tests::container {
// ---- PNG pieces ----------------------------------------------------------------------------------------------------
inline Buffer pngChunk(std::string_view type, Bytes data) {
    Buffer body = buffer(type);
    append(body, data);
    Buffer out;
    appendInt(out, data.size(), 4, false);
    append(out, body);
    appendInt(out, crc32Of(body), 4, false);
    return out;
}
// Header, one data chunk and the end marker: sound in structure (every CRC right) whatever `idat` holds.
inline Buffer pngOf(uint32_t w, uint32_t h, Bytes idat, unsigned depth = 8, unsigned colorType = 2) {
    Buffer out = buffer("\x89PNG\r\n\x1a\n"sv);
    Buffer header;
    appendInt(header, w, 4, false);
    appendInt(header, h, 4, false);
    for (const unsigned value : {depth, colorType, 0u, 0u, 0u}) header.push_back(static_cast<std::byte>(value));
    append(out, pngChunk("IHDR", header));
    if (!idat.empty()) append(out, pngChunk("IDAT", idat));
    append(out, pngChunk("IEND", {}));
    return out;
}
// The same PNG with another size in its header (the CRC of the header is kept right).
inline Buffer pngWithSize(Buffer png, uint32_t w, uint32_t h) {
    for (size_t i = 0; i < 4; ++i) {
        png[16 + i] = static_cast<std::byte>(w >> (24 - 8 * i));
        png[20 + i] = static_cast<std::byte>(h >> (24 - 8 * i));
    }
    const uint32_t crc = crc32Of(Bytes(png).subspan(12, 17));
    for (size_t i = 0; i < 4; ++i) png[29 + i] = static_cast<std::byte>(crc >> (24 - 8 * i));
    return png;
}
// The chunks of a PNG: type, offset of the length field and length of the data.
struct PngChunk {
    std::string type;
    size_t at, length;
};
inline std::vector<PngChunk> pngChunks(const Buffer& png) {
    std::vector<PngChunk> out;
    for (size_t at = 8; at + 12 <= png.size();) {
        const size_t length = number(png, at, 4);
        out.push_back({std::string(chars(Bytes(png).subspan(at + 4, 4))), at, length});
        at += 12 + length;
    }
    return out;
}
inline PngChunk firstChunk(const Buffer& png, std::string_view type) {
    for (const auto& chunk : pngChunks(png))
        if (chunk.type == type) return chunk;
    throw std::runtime_error("the PNG has no such chunk");
}
// A byte of the first data chunk flipped: the CRC of that chunk no longer matches.
inline Buffer pngDamaged(Buffer png) {
    png.at(firstChunk(png, "IDAT").at + 8) ^= std::byte{0xff};
    return png;
}
// The first data chunk declares `length` bytes.
inline Buffer pngDeclaring(Buffer png, uint32_t length) {
    putBE(png, firstChunk(png, "IDAT").at, length, 4);
    return png;
}
// `count` empty ancillary chunks placed right after the header.
inline Buffer pngPadded(const Buffer& png, size_t count) {
    Buffer out(png.begin(), png.begin() + 33);
    for (size_t i = 0; i < count; ++i) append(out, pngChunk("teXt", {}));
    out.insert(out.end(), png.begin() + 33, png.end());
    return out;
}
// Bytes below 0x80 cannot contain the PNG signature, whatever the seed.
inline Buffer filler(size_t count, unsigned seed = 1) {
    Buffer out(count);
    uint32_t state = seed * 2654435761u + 1;
    for (auto& value : out) {
        state = state * 1664525u + 1013904223u;
        value = static_cast<std::byte>((state >> 24) & 0x7f);
    }
    return out;
}
inline Buffer operator+(Buffer first, const Buffer& second) {
    first.insert(first.end(), second.begin(), second.end());
    return first;
}
// A real PNG of any size with one colour (solidPng stops at the largest side the handlers draw).
inline Buffer plainPng(uint32_t w, uint32_t h, std::array<uint8_t, 3> rgb) {
    Buffer raw;
    raw.reserve((size_t(w) * 3 + 1) * h);
    for (uint32_t y = 0; y < h; ++y) {
        raw.push_back(std::byte{0});
        for (uint32_t x = 0; x < w; ++x)
            for (const uint8_t channel : rgb) raw.push_back(static_cast<std::byte>(channel));
    }
    return pngOf(w, h, zlibPack(raw));
}

// ---- Paint.NET -----------------------------------------------------------------------------------------------------
inline std::string pdnXml(unsigned w, unsigned h, unsigned layers, std::string_view saved, std::string_view thumb) {
    return std::format(R"(<pdnImage width="{}" height="{}" layers="{}" savedWithVersion="{}"><custom><thumb png="{}" /></custom></pdnImage>)",
                       w, h, layers, saved, thumb);
}
inline Buffer pdnFile(std::string_view xml) {
    Buffer out = buffer("PDN3");
    appendInt(out, xml.size(), 3);
    append(out, xml);
    append(out, gzip("the layers follow as gzip data that nothing reads"));
    return out;
}
inline Buffer pdnFile(unsigned w, unsigned h, unsigned layers, std::string_view saved, const Buffer& thumb) {
    return pdnFile(pdnXml(w, h, layers, saved, base64(thumb)));
}

// ---- Affinity ------------------------------------------------------------------------------------------------------
// 00 FF 4B 41, then the offset of the "Thmb" chunk in the eight bytes at 0x18.
inline Buffer affinityHeader(uint64_t pointer = 0) {
    Buffer out{std::byte{0}, std::byte{0xff}, std::byte{'K'}, std::byte{'A'}};
    append(out, zeros(0x14));
    appendInt(out, pointer, 8);
    return out;
}
// FF FF FF FF "Thmb", 21 bytes of sizes and flags, then the PNG.
inline Buffer thumbChunk(const Buffer& png) {
    Buffer out;
    appendInt(out, 0xffffffffu, 4);
    append(out, "Thmb"sv);
    append(out, zeros(21));
    append(out, png);
    return out;
}

// ---- CorelDRAW -----------------------------------------------------------------------------------------------------
// A DIB of w x h 24-bit pixels, the upper half `top` and the lower half `bottom` (r, g, b); rows are stored bottom-up.
inline Buffer dib24(UINT w, UINT h, std::array<uint8_t, 3> top, std::array<uint8_t, 3> bottom) {
    Buffer out;
    const size_t stride = (size_t(w) * 3 + 3) / 4 * 4;
    for (const uint64_t value : {uint64_t{40}, uint64_t{w}, uint64_t{h}}) appendInt(out, value, 4);
    appendInt(out, 1, 2);
    appendInt(out, 24, 2);
    appendInt(out, 0, 4);
    appendInt(out, stride * h, 4);
    appendInt(out, 2835, 4);
    appendInt(out, 2835, 4);
    appendInt(out, 0, 4);
    appendInt(out, 0, 4);
    for (UINT row = 0; row < h; ++row) {
        const auto& color = row < h / 2 ? bottom : top;
        for (UINT x = 0; x < w; ++x)
            for (int channel = 2; channel >= 0; --channel) out.push_back(static_cast<std::byte>(color[static_cast<size_t>(channel)]));
        append(out, zeros(stride - size_t(w) * 3));
    }
    return out;
}
inline Buffer bmpFile(const Buffer& dib) {
    Buffer out = buffer("BM");
    appendInt(out, 14 + dib.size(), 4);
    appendInt(out, 0, 4);
    appendInt(out, 14 + 40, 4);
    append(out, dib);
    return out;
}
// A RIFF chunk, padded to an even length.
inline Buffer riffChunk(std::string_view id, Bytes body) {
    Buffer out = buffer(id);
    appendInt(out, body.size(), 4);
    append(out, body);
    if (body.size() & 1) out.push_back(std::byte{0});
    return out;
}
inline Buffer riffList(std::string_view kind, Bytes children) {
    Buffer body = buffer(kind);
    append(body, children);
    return riffChunk("LIST", body);
}
inline Buffer riffFile(std::string_view form, Bytes chunks) {
    Buffer out = buffer("RIFF");
    appendInt(out, 4 + chunks.size(), 4);
    append(out, form);
    append(out, chunks);
    return out;
}
inline Buffer versionChunk(unsigned version) {
    Buffer body;
    appendInt(body, version, 2);
    return riffChunk("vrsn", body);
}
}
