#pragma once
#include "cont_common.h"

#if ENABLE_EXTRA_CODECS
// Serif Affinity .afphoto/.afdesign/.afpub: a proprietary container (magic 00 FF 4B 41) that keeps a PNG preview. The
// header points at it; when that fails the first and last 8 MiB are scanned for valid PNG streams instead.
namespace eve::cont {
[[nodiscard]] inline bool affinityProbe(Bytes prefix) {
    return prefix.size() >= 16 && octet(prefix, 0) == 0 && octet(prefix, 1) == 0xff && octet(prefix, 2) == 'K' &&
           octet(prefix, 3) == 'A';
}
[[nodiscard]] Result<Info> readAffinity(const Document& doc);
}
#endif
