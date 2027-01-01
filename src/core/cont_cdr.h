#pragma once
#include "cont_xml.h"

#if ENABLE_EXTRA_CODECS
// CorelDRAW .cdr. X5 and later are ZIP packages holding a thumbnail image and XMP-style metadata; older files are RIFF
// containers whose preview is a device-independent bitmap.
namespace eve::cont {
[[nodiscard]] inline bool cdrProbe(Bytes prefix) {
    if (startsWith(prefix, "PK\x03\x04")) return true;
    return prefix.size() >= 12 && startsWith(prefix, "RIFF") && chars(prefix).substr(8, 3) == "CDR";
}
[[nodiscard]] Result<Info> readCdr(const Document& doc);
}
#endif
