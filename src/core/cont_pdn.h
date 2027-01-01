#pragma once
#include "cont_xml.h"

#if ENABLE_EXTRA_CODECS
// Paint.NET .pdn: "PDN3", a 3-byte little-endian length and an XML header that carries a base64 PNG thumbnail,
// followed by gzip-compressed layer data that is never read.
namespace eve::cont {
[[nodiscard]] inline bool pdnProbe(Bytes prefix) { return prefix.size() >= 8 && startsWith(prefix, "PDN3"); }
[[nodiscard]] Result<Info> readPdn(const Document& doc);
}
#endif
