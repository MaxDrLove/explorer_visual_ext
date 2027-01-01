#pragma once
#include "graphics.h"

// Generic "document card" used by handlers that find a picture and/or metadata inside a container file:
//   thumbnail: the picture scaled to `side` with the file-type badge, or the labeled type icon when there is none;
//   preview:   a header with the type chip and title, the picture, and the label/value rows below.
namespace eve {
struct CardRow {
    std::wstring label, value;
};
struct CardSpec {
    std::wstring title;                     // headline in the preview header (usually the document title or the type name)
    std::vector<CardRow> rows;              // metadata lines, most important first
    wil::com_ptr<IWICBitmapSource> image;   // optional embedded picture (cover, thumbnail, composite)
    bool badge = true;                      // stamp the file-type badge on the thumbnail
};
[[nodiscard]] Result<Bitmap> drawCard(const Document& doc, UINT side, bool preview, const CardSpec& card);
}
