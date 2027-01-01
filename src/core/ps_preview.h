#pragma once
#include "ps_dsc.h"
#include "raw_types.h"

// What a PostScript-family file offers as a picture: the TIFF and WMF previews of a DOS EPS, the hex bitmap of an
// "%%BeginPreview" section and the JPEG thumbnails of the XMP packet. Discovery reads bounded windows of the file only.
namespace eve::ps {
enum class Kind { tiff, text, xmp, wmf };

struct Preview {
    Kind kind{};
    uint64_t offset{}, length{};       // tiff and wmf: where the data lies in the file
    Buffer data;                       // xmp: the JPEG; text: the packed bitmap rows
    UINT width{}, height{}, depth{};   // 0 = not known before decoding; depth = bits per pixel of a text bitmap
    [[nodiscard]] UINT longest() const noexcept { return std::max(width, height); }
};

struct Layout {
    Dsc dsc;
    Xmp xmp;                  // descriptive fields; the thumbnails live in `previews`
    bool dos = false;         // DOS EPS binary header
    bool pdf = false;         // Illustrator's PDF-compatible container
    std::vector<Preview> previews;
    [[nodiscard]] std::string title() const { return dsc.title.empty() ? xmp.title : dsc.title; }
    [[nodiscard]] std::string creator() const { return dsc.creator.empty() ? xmp.creator : dsc.creator; }
    [[nodiscard]] std::string created() const { return dsc.date.empty() ? xmp.created : dsc.date; }
};

// `prefix` is the part of the file already in memory.
[[nodiscard]] Layout analyze(raw::Source& src, Bytes prefix);
// Offset of the "%!" that opens a PostScript program (a few leading control characters or a BOM are tolerated).
[[nodiscard]] size_t programStart(std::string_view text) noexcept;
// Indices of the raster previews best first for a picture of `side`, then the metafile.
[[nodiscard]] std::vector<size_t> tryOrder(const Layout& layout, UINT side);
// Decodes one preview and shrinks it to `side`; fails (without throwing) when the data is damaged.
[[nodiscard]] Result<Bitmap> load(raw::Source& src, const Preview& preview, UINT side);
// Renders a placeable Windows metafile on white, at most `side` pixels wide or high.
[[nodiscard]] Result<Bitmap> renderMetafile(Bytes wmf, UINT side);
}
