#pragma once
#include "core.h"
#include <functional>

// .xz container on the LZMA SDK: the index gives the real size without decoding, and a bounded streaming decoder
// feeds .tar.xz listings.
namespace eve::xz {
[[nodiscard]] bool looksLikeXz(Bytes prefix) noexcept;

struct Info {
    uint64_t packed{};      // file size
    uint64_t unpacked{};    // sum of the block sizes; valid when `indexed`
    uint64_t blocks{}, streams{};
    unsigned check{};       // first stream header: 0 none, 1 CRC32, 4 CRC64, 10 SHA-256, anything else is reserved
    bool indexed{};         // false when the index is damaged, truncated or too large to read
};
// Reads the stream header(s), footers and indexes only. Never fails: an unreadable index gives indexed == false.
[[nodiscard]] Info inspect(const IByteStream& stream, unsigned budgetMs = 1500);

enum class End : uint8_t { finished, stopped, limit, time, damaged, memory };
// Receives decoded bytes in order; returning false stops the decoding.
using Sink = std::function<bool(Bytes)>;
// Decodes every stream of the file (or as much as the bounds allow) in 64 KiB steps. Memory is capped, so a hostile
// dictionary size ends with End::memory instead of an allocation.
[[nodiscard]] End decode(const IByteStream& stream, uint64_t maxOutput, unsigned budgetMs, const Sink& sink);
}
