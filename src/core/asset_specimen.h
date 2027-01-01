#pragma once
#include "asset_font.h"
#include "graphics.h"

// Type specimens drawn with DirectWrite from an in-memory sfnt image (the font never touches the disk or the
// system font collection). A failure means DirectWrite cannot use the font; the caller then shows an info card.
namespace eve::asset {
[[nodiscard]] Result<Bitmap> specimenThumbnail(const WebFont& font, const Document& doc, UINT side);
[[nodiscard]] Result<Bitmap> specimenPreview(const WebFont& font, const Document& doc, UINT side);

// Display family/style as DirectWrite sees the first face of the image, and the code points it maps (ascending,
// printable only, at most `limit`). Exposed for the unit tests.
struct FaceProbe {
    std::wstring family;
    std::vector<char32_t> mapped;
    bool latin{};  // maps both 'A' and 'a'
};
[[nodiscard]] Result<FaceProbe> probeFace(const WebFont& font, size_t limit);
}
