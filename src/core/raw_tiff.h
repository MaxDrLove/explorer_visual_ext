#pragma once
#include "raw_types.h"

namespace eve::raw {
// Where the first IFD of a TIFF-structured block lives: a regular TIFF (IFD0 is the main image directory),
// an EXIF block whose first directory is the EXIF IFD, or a Canon maker note stored as its own block.
enum class Start { tiff, exif, canon };

struct TiffHeader {
    bool ok{}, little{};
    uint32_t magic{};   // 42, or the vendor variant: 0x4F52 / 0x5352 Olympus, 0x55 Panasonic
    uint32_t ifd0{};
};
// II*\0, MM\0*, and the RAW variants of the magic (IIRO/IIRS/MMOR Olympus, IIU\0 Panasonic).
TiffHeader tiffHeader(Bytes b);
// II+\0 / MM\0+ (BigTIFF): recognised, but only the last-resort scanner finds previews in it.
bool bigTiffHeader(Bytes b);

// Walks IFD0, SubIFDs, the EXIF IFD, the IFD chain and the maker notes of the block at `base`, adding what it
// learns to `meta` (only fields that are still empty) and previews to `found` (not validated yet).
void walkTiff(Source& src, uint64_t base, Start start, Meta& meta, std::vector<Candidate>& found);

// Orientation (1..8) in IFD0 of a TIFF block held in memory; 0 when absent or malformed.
int exifOrientation(Bytes tiff);
}
