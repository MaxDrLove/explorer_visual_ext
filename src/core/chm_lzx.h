#pragma once
#include "core.h"
#include <chrono>

// LZX decoder for the compressed section of CHM files, written from the published LZXD format description
// (16-bit little-endian bit stream read most significant bit first, canonical Huffman codes, 32 KiB frames).
// Input is never trusted: every code, length and offset is validated and the output is a plain buffer.
namespace eve::chm {
inline constexpr size_t kLzxFrame = 0x8000;
inline constexpr unsigned kLzxMinWindowBits = 15, kLzxMaxWindowBits = 21;

enum class LzxStatus { ok, truncated, corrupt, timeout };

// Decodes the first `total` bytes of one LZX stream (one reset interval: the state starts empty) into `out`, which is
// cleared first. The stream is made of whole frames of kLzxFrame bytes, except that the last one may be shorter.
// `firstFrame` is the index of the stream's first frame in its section: the E8 (x86 call) translation depends on
// absolute positions. On an error `out` keeps the frames that were decoded completely.
[[nodiscard]] LzxStatus lzxDecode(Bytes input, unsigned windowBits, uint64_t firstFrame, size_t total,
                                  std::chrono::steady_clock::time_point deadline, Buffer& out);

// Undoes the E8 preprocessing of one frame in place (`position` = offset of the frame in its section, `fileSize` = the
// translation size of the stream header). Exposed for tests.
void lzxUndoE8(std::span<std::byte> frame, uint64_t position, int32_t fileSize) noexcept;
}
