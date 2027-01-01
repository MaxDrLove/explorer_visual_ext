#pragma once
#include "cont_common.h"
#include <cctype>

#if ENABLE_EXTRA_CODECS
// GIMP .xcf: the visible layers are composited (normal blend, opacity, offsets, groups, layer masks) from ranged reads
// of their 64x64 tiles. Only 8-bit images with raw, RLE or zlib tiles within 16 megapixels are drawn; the file's facts
// are listed for all of them.
namespace eve::cont {
[[nodiscard]] inline bool xcfProbe(Bytes prefix) {
    if (prefix.size() < 26 || !startsWith(prefix, "gimp xcf ")) return false;
    const auto tag = chars(prefix).substr(9, 5);
    if (tag == std::string_view("file\0", 5)) return true;
    return tag[0] == 'v' && tag[4] == '\0' && std::isdigit(static_cast<unsigned char>(tag[1])) &&
           std::isdigit(static_cast<unsigned char>(tag[2])) && std::isdigit(static_cast<unsigned char>(tag[3]));
}
[[nodiscard]] Result<Info> readXcf(const Document& doc);
}
#endif
