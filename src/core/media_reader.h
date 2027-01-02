#pragma once
#include "media.h"
#include <cstring>
#include <optional>

// Bounds-checked reading for the container parsers: a read past the end returns zero and sets `bad()`, so a truncated or
// hostile file can only end a parser early.
namespace eve::media {
class Reader {
    Bytes data_;
    size_t pos_{};
    bool bad_{};
public:
    explicit Reader(Bytes data, size_t pos = 0) noexcept : data_(data), pos_(std::min(pos, data.size())) {}
    [[nodiscard]] size_t pos() const noexcept { return pos_; }
    [[nodiscard]] size_t left() const noexcept { return data_.size() - pos_; }
    [[nodiscard]] size_t size() const noexcept { return data_.size(); }
    [[nodiscard]] bool bad() const noexcept { return bad_; }
    [[nodiscard]] Bytes all() const noexcept { return data_; }
    void seek(size_t to) noexcept {
        if (to > data_.size()) { bad_ = true; pos_ = data_.size(); }
        else pos_ = to;
    }
    void skip(uint64_t n) noexcept {
        if (n > left()) { bad_ = true; pos_ = data_.size(); }
        else pos_ += static_cast<size_t>(n);
    }
    Bytes take(uint64_t n) noexcept {
        if (n > left()) { bad_ = true; pos_ = data_.size(); return {}; }
        const auto out = data_.subspan(pos_, static_cast<size_t>(n));
        pos_ += static_cast<size_t>(n);
        return out;
    }
    uint64_t number(size_t bytes, bool little) noexcept {
        const auto b = take(bytes);
        if (b.size() != bytes) return 0;
        uint64_t n = 0;
        for (size_t i = 0; i < bytes; ++i) n = (n << 8) | std::to_integer<unsigned>(b[little ? bytes - 1 - i : i]);
        return n;
    }
    uint8_t u8() noexcept { return static_cast<uint8_t>(number(1, false)); }
    uint16_t be16() noexcept { return static_cast<uint16_t>(number(2, false)); }
    uint32_t be24() noexcept { return static_cast<uint32_t>(number(3, false)); }
    uint32_t be32() noexcept { return static_cast<uint32_t>(number(4, false)); }
    uint64_t be64() noexcept { return number(8, false); }
    uint16_t le16() noexcept { return static_cast<uint16_t>(number(2, true)); }
    uint32_t le32() noexcept { return static_cast<uint32_t>(number(4, true)); }
    uint64_t le64() noexcept { return number(8, true); }
    std::string_view text(size_t n) noexcept {
        const auto b = take(n);
        return {reinterpret_cast<const char*>(b.data()), b.size()};
    }
};

[[nodiscard]] inline std::string_view view(Bytes b) noexcept {
    return {reinterpret_cast<const char*>(b.data()), b.size()};
}
[[nodiscard]] inline Bytes bytesOf(std::string_view s) noexcept {
    return {reinterpret_cast<const std::byte*>(s.data()), s.size()};
}
[[nodiscard]] inline bool startsWith(Bytes b, std::string_view magic, size_t at = 0) noexcept {
    return b.size() >= at && b.size() - at >= magic.size() && std::memcmp(b.data() + at, magic.data(), magic.size()) == 0;
}
[[nodiscard]] inline uint32_t fourcc(std::string_view s) noexcept {
    uint32_t n = 0;
    for (size_t i = 0; i < 4 && i < s.size(); ++i) n = (n << 8) | static_cast<unsigned char>(s[i]);
    return n;
}
[[nodiscard]] inline std::string fourccText(uint32_t n) {
    std::string s(4, ' ');
    for (int i = 0; i < 4; ++i) s[static_cast<size_t>(i)] = static_cast<char>((n >> (24 - 8 * i)) & 0xFF);
    return s;
}

// Text conversions. Every result is UTF-8 with control characters dropped and the ends trimmed.
[[nodiscard]] std::string fromLatin1(std::string_view s);
[[nodiscard]] std::string fromUtf16(Bytes b, bool bigEndian);
[[nodiscard]] std::string clean(std::string_view s, size_t limit = 400);
[[nodiscard]] std::string fromBase64(std::string_view s);
// A number as text without a trailing ".0" (an audio file's year, track, ...).
[[nodiscard]] std::string digits(uint64_t n);
// "AAC", "PCM", ... for a WAVEFORMATEX format tag, and "H.264", "MPEG-4", ... for a video FourCC.
[[nodiscard]] std::string audioTagName(unsigned tag);
[[nodiscard]] std::string videoFourccName(std::string_view fourcc);

// The shared parts of the container parsers (each lives in its own file).
struct Limits {
    static constexpr size_t cover = 16 * MiB;   // the largest embedded picture kept
    static constexpr size_t head = 4 * MiB;     // how much of the start of a file the parsers read
};
void mp3(const IByteStream& stream, Facts& facts);
void flac(const IByteStream& stream, Facts& facts);
void ogg(const IByteStream& stream, Facts& facts);
void wav(const IByteStream& stream, Facts& facts);
void aiff(const IByteStream& stream, Facts& facts);
void mp4(const IByteStream& stream, Facts& facts);
void matroska(const IByteStream& stream, Facts& facts);
void asf(const IByteStream& stream, Facts& facts);
void avi(const IByteStream& stream, Facts& facts);
void flv(const IByteStream& stream, Facts& facts);
// Reads up to `limit` bytes from `offset`, fewer at the end of the file; empty on a read error.
[[nodiscard]] Buffer readAt(const IByteStream& stream, uint64_t offset, size_t limit);
}
