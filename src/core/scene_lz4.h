#pragma once
#include "scene_model.h"

#include <optional>

// LZ4 blocks and the two USD codecs built on them. Every function is bounded by the output span it is given.
#if ENABLE_EXTRA_3D
namespace eve::scene {
// Decodes one LZ4 block; the decoded size, or nothing when the input is malformed or the output does not fit.
[[nodiscard]] std::optional<size_t> lz4Block(Bytes in, std::span<std::byte> out);
// USD "fast compression": a chunk count byte (0: one LZ4 block, else that many blocks, each after an int32 size).
[[nodiscard]] std::optional<size_t> fastDecompress(Bytes in, std::span<std::byte> out);
// fastDecompress into a new buffer that must come out at exactly `size` bytes.
[[nodiscard]] std::optional<Buffer> fastDecompressed(Bytes in, size_t size);
// USD integer coding (common value, 2-bit classes, 8/16/32/64-bit deltas) of `count` integers.
[[nodiscard]] std::optional<std::vector<uint32_t>> decodeInts32(Bytes in, size_t count);
[[nodiscard]] std::optional<std::vector<uint64_t>> decodeInts64(Bytes in, size_t count);
}
#endif
