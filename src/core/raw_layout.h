#pragma once
#include "raw_container.h"
#include "raw_jpeg.h"
#include "raw_tiff.h"

namespace eve::raw {
// Detects the format and gathers what the handler needs: metadata, and previews that are validated (largest first).
// Falls back to scanning the file for JPEG streams when the structure holds none, or only tiny ones.
Layout analyze(Source& src, Bytes prefix);

// Indexes into `layout.candidates` in the order they should be tried for a target of `side` pixels: the smallest
// preview that is large enough, then larger ones, then smaller ones; complete streams before truncated ones.
std::vector<size_t> tryOrder(const Layout& layout, UINT side);
}
