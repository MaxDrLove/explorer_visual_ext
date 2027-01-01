#pragma once
#include "core.h"

#include <optional>

// PostScript, EPS and Illustrator files: DSC header comments, XMP metadata with its JPEG thumbnails, and the
// hex-encoded "%%BeginPreview" bitmaps of EPS Interchange files. Everything here works on text windows that the
// caller has already bounded.
namespace eve::ps {
struct Box {
    double left{}, bottom{}, right{}, top{};
    [[nodiscard]] double width() const noexcept { return right - left; }
    [[nodiscard]] double height() const noexcept { return top - bottom; }
};

struct Dsc {
    std::string version;   // "PS-Adobe-3.0 EPSF-3.0"; empty for a bare "%!PS" program
    bool epsf = false, illustrator = false;
    std::string title, creator, author, date;   // raw bytes of the PostScript strings (%%For is the author)
    std::optional<Box> box, hiRes;
    uint32_t pages = 0;
    int languageLevel = 0;
    [[nodiscard]] const std::optional<Box>& size() const noexcept { return hiRes ? hiRes : box; }
};
// `header` starts at the "%!PS-Adobe" line. Values declared "(atend)" are taken from the comments after the last
// "%%Trailer" line of `trailer`. Lines may end with CR, LF or CRLF.
[[nodiscard]] Dsc parseDsc(std::string_view header, std::string_view trailer = {});

struct Thumbnail {
    UINT width{}, height{};   // from the JPEG frame header
    Buffer jpeg;
};
struct Xmp {
    std::string title, creator, created;   // dc:title, xmp:CreatorTool, xmp:CreateDate
    std::vector<Thumbnail> thumbnails;     // xmpGImg:image payloads (base64 JPEG), at most four
};
// Reads the XMP packets found in `text`; malformed or oversized thumbnails are skipped.
[[nodiscard]] Xmp parseXmp(std::string_view text);

// "%%BeginPreview: w h depth lines": gray levels of 1, 2, 4 or 8 bits, rows padded to whole bytes.
struct TextBitmap {
    UINT width{}, height{}, depth{};
    Buffer rows;
};
[[nodiscard]] std::optional<TextBitmap> parsePreview(std::string_view text);
// One byte per pixel, 0 = black.
[[nodiscard]] Buffer grayPixels(UINT width, UINT height, UINT depth, Bytes rows);

// Text of a DSC value as raw bytes: the first "(string)" with PostScript escapes resolved, else the trimmed value.
[[nodiscard]] std::string psString(std::string_view value);
}
