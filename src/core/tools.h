#pragma once
#include "core.h"

// Shared building blocks for the format handlers: bounded decompression, text helpers, WIC image decoding and a
// range-reading ZIP reader. Everything returns Result<> and stays within the limits the caller passes in.
namespace eve {
struct GzipInfo {
    std::string name;       // original file name (FNAME); empty when absent
    uint32_t modified{};    // MTIME, seconds since 1970
    uint32_t size{};        // ISIZE from the trailer (modulo 2^32); 0 when the trailer was not available
    bool truncated{};       // the input ended, or `limit` was reached, before the end of the deflate stream
};
[[nodiscard]] Result<Buffer> inflateRaw(Bytes deflated, size_t limit);
[[nodiscard]] Result<Buffer> inflateZlib(Bytes zlib, size_t limit);
// With `prefix`, a truncated stream or reaching `limit` returns the bytes decoded so far instead of an error.
[[nodiscard]] Result<Buffer> gunzip(Bytes gzip, size_t limit, bool prefix = false, GzipInfo* info = nullptr);
// Standard and URL-safe alphabets; whitespace and missing padding are tolerated.
[[nodiscard]] Result<Buffer> base64Decode(std::string_view text, size_t limit);

[[nodiscard]] std::wstring widen(std::string_view utf8);   // invalid sequences become U+FFFD
[[nodiscard]] std::string narrow(std::wstring_view text);  // UTF-8
// Case-insensitive; digit runs compare as numbers, so "page2" sorts before "page10".
[[nodiscard]] bool naturalLess(std::wstring_view a, std::wstring_view b);
// "1.5 KiB" (English) or "1,5 Kio" (French).
[[nodiscard]] std::wstring sizeText(uint64_t bytes, Language language);
// True for names ending in an image extension that WIC or stb can usually decode (png, jpg, gif, bmp, webp, ...).
[[nodiscard]] bool isImageName(std::string_view name);

// Decodes the first frame of any image WIC has a codec for; rejects oversized dimensions.
[[nodiscard]] Result<wil::com_ptr<IWICBitmapSource>> decodeImage(Bytes encoded);

class ZipArchive {
public:
    struct Entry {
        std::string name;               // raw bytes, '/' or '\\' separated; see archive::decodeName for display
        uint64_t size{}, packed{};
        uint32_t method{}, crc{};
        bool directory{}, encrypted{}, utf8{};
        size_t index{};
    };
    // Reads only the central directory (bounded by maxEntries and a 32 MiB index) through ranged reads.
    [[nodiscard]] static Result<ZipArchive> open(std::shared_ptr<IByteStream> stream, size_t maxEntries = 200000);
    ZipArchive(ZipArchive&&) noexcept;
    ZipArchive& operator=(ZipArchive&&) noexcept;
    ~ZipArchive();
    [[nodiscard]] std::span<const Entry> entries() const noexcept;
    // Exact match after turning '\\' into '/'; ASCII case-insensitive when requested.
    [[nodiscard]] const Entry* find(std::string_view name, bool ignoreCase = false) const noexcept;
    // CRC-checked; fails for encrypted entries and for entries larger than `limit`.
    [[nodiscard]] Result<Buffer> extract(const Entry& entry, size_t limit) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    explicit ZipArchive(std::unique_ptr<Impl> impl) noexcept;
};
}
