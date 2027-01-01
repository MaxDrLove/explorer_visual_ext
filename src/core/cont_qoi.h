#pragma once
#include "core.h"

// QOI image decoder (https://qoiformat.org) for the bgcode thumbnails. Always built: .bgcode is not an optional format.
namespace eve::cont {
struct Raster {
    UINT width{}, height{};
    std::vector<BYTE> rgba;     // straight alpha, top row first
};
// 3 or 4 channel QOI of at most maxPixels; the end marker is optional.
[[nodiscard]] Result<Raster> decodeQoi(Bytes data);
}
