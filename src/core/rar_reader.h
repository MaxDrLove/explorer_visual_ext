#pragma once
#include "core.h"

// RAR 1.5-4.x and RAR5 readers. They walk the block headers with ranged reads, jump over every data area by its packed
// size and never decompress. The signature must be at offset 0 (self-extracting stubs are not recognised).
namespace eve::rar {
struct Entry {
    std::wstring name;                  // sanitised for display; '/' or '\\' separated as stored
    uint64_t size{}, packed{}, dataOffset{};
    uint32_t crc{};
    bool hasCrc{}, directory{}, encrypted{}, stored{}, split{};   // stored: method "store", readable straight from dataOffset
};
// Why the walk ended: the end block or end of file is the normal case, everything else leaves a partial listing.
enum class Stop : uint8_t { end, encryptedNames, damaged, truncated, limit, time };
struct Archive {
    int version{};                      // 4 (RAR 1.5-4.x) or 5
    bool volume{}, solid{}, moreVolumes{};
    Stop stop{Stop::end};
    std::vector<Entry> entries;
};
[[nodiscard]] bool looksLikeRar(Bytes prefix) noexcept;
// Fails only when the content is not RAR at all; damage, encryption and limits are reported through Archive::stop.
[[nodiscard]] Result<Archive> read(const IByteStream& stream, size_t maxEntries, unsigned budgetMs = 1500);
}
