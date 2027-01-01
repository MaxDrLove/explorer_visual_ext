#pragma once
#include "sheet_draw.h"
#include "sheet_layout.h"

// The two pictures of a workbook: the scrollable preview page and the thumbnail card.
namespace eve::sheet {
// The page that starts at line `first` of the workbook (clamped to the last page); `scale` is dpi / 96.
[[nodiscard]] PreviewPage paintPage(const Document& doc, const Workbook& book, UINT width, UINT height, float scale,
                                    size_t first);
// The top-left corner of the first visible sheet in miniature, opaque and without the badge.
[[nodiscard]] Bitmap paintCard(const Document& doc, const Workbook& book, UINT side);
}
