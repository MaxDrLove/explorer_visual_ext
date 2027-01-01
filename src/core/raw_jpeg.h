#pragma once
#include "raw_types.h"

namespace eve::raw {
struct JpegInfo {
    enum class State { invalid, needMore, ok } state = State::invalid;
    UINT width{}, height{};
    uint64_t length{};                   // through EOI, or through the last byte seen when the stream is cut
    bool terminated{};                   // EOI reached
    uint64_t exifOffset{}, exifSize{};   // TIFF header of the first APP1 "Exif" segment, relative to the JPEG
};
// Walks the marker segments. Accepts baseline/extended/progressive Huffman JPEG (8-bit, 1 or 3 components) with
// sane dimensions. `more` says bytes exist beyond `b`; `headerOnly` stops at the frame header.
JpegInfo inspectJpeg(Bytes b, bool more, bool headerOnly);

// Reads the header of a candidate and fills its dimensions and own EXIF orientation; false when it is no usable JPEG.
bool validateJpeg(Source& src, Candidate& c);
// The whole stream of a validated candidate; the length is measured (and kept) when the container did not give one.
Result<Buffer> readJpeg(Source& src, Candidate& c);
// Offsets of "FF D8 FF" inside [from, to), at most `limit` of them.
std::vector<uint64_t> findJpegStarts(Source& src, uint64_t from, uint64_t to, size_t limit);
}
