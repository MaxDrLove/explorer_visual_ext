#pragma once
#include "binfo_io.h"

// The Embedded OpenType inspector: the header of an .eot file (names, weight, permissions, flags) and, when the font
// data is not compressed, its sfnt table directory and name strings. Nothing is decoded, nothing is loaded.
namespace eve::binfo::detail {
// The report of an EOT file; nullopt when `stream` holds none (magic number 0x504C at offset 34, a known version,
// a total size that fits in the file). `budget` is the milliseconds it may wait on the stream.
[[nodiscard]] std::optional<Report> inspectEot(const IByteStream& stream, uint64_t size, Bytes head, const Language& language, ULONGLONG budget = timeBudget);
}
