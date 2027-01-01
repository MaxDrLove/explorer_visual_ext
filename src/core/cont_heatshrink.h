#pragma once
#include "core.h"

// Heatshrink LZSS decoder (https://github.com/atomicobject/heatshrink) for compressed bgcode metadata blocks.
namespace eve::cont {
// Decodes a stream made with window 2^windowBits and lookahead 2^lookaheadBits into exactly `size` bytes.
[[nodiscard]] Result<Buffer> heatshrinkDecode(Bytes packed, size_t size, unsigned windowBits, unsigned lookaheadBits);
}
