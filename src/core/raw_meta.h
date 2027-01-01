#pragma once
#include "graphics.h"
#include "raw_types.h"

namespace eve::raw {
// EXIF orientation 1..8 applied to a premultiplied BGRA bitmap; 1 and anything else leave it untouched.
Bitmap orient(Bitmap bitmap, int orientation);
// Size after the orientation is applied (width and height swap for 5..8).
std::pair<UINT, UINT> orientedSize(UINT width, UINT height, int orientation);

// Labelled, human-readable camera details in display order; empty facts are left out. `width` x `height` is the
// image size to report (0 = unknown).
std::vector<std::pair<std::wstring, std::wstring>> describe(const Meta& meta, UINT width, UINT height, int orientation,
                                                            const Language& language);
// "Make Model" without repeating the make when the model starts with it.
std::wstring camera(const Meta& meta);
}
