#pragma once
#include "cont_common.h"

// Prusa/Bambu binary G-code (.bgcode, libbgcode format version 1): file, printer, print and slicer metadata blocks
// (INI text, optionally Deflate or Heatshrink packed) and PNG/JPG/QOI thumbnails, all before the first G-code block.
// The G-code blocks are never touched.
namespace eve::cont {
struct BgcodeThumbnail {
    enum class Format : unsigned { png = 0, jpg = 1, qoi = 2 } format{};
    UINT width{}, height{};
    uint64_t block{};          // offset of the block header
    size_t blockSize{};        // header, parameters, image and checksum
    size_t headerSize{};       // block header only (8 bytes; thumbnails are never packed)
    size_t size{};             // image bytes
};
struct BgcodeFile {
    unsigned version{}, checksum{};      // checksum: 0 none, 1 CRC32
    bool supported = true;               // false: a version or checksum type this reader does not know
    bool truncated{};
    std::vector<std::pair<std::string, std::string>> metadata;   // INI keys and values of every metadata block
    std::vector<BgcodeThumbnail> thumbnails;
    // First value of a metadata key; empty when absent.
    [[nodiscard]] std::string_view find(std::string_view key) const noexcept;
};
[[nodiscard]] Result<BgcodeFile> readBgcode(const Document& doc);
// The smallest thumbnail whose longest side reaches `side`, else the largest one; null without thumbnails.
[[nodiscard]] const BgcodeThumbnail* pickThumbnail(const BgcodeFile& file, UINT side) noexcept;
// Reads, checks and decodes one thumbnail.
[[nodiscard]] Result<wil::com_ptr<IWICBitmapSource>> loadBgcodeThumbnail(const Document& doc, const BgcodeFile& file,
                                                                         const BgcodeThumbnail& thumbnail);
}
