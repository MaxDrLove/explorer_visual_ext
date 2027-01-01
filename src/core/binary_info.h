#pragma once
#include "core.h"
#include <optional>

// What a binary file says about itself. The inspectors (PE executables and libraries, Embedded OpenType fonts) turn the
// headers they read into this plain description; the hex view (DataDumpHandler) draws it above the bytes. Nothing in
// here draws, and every string is already translated (labels through Language::text) and formatted for the language.
namespace eve::binfo {
// One "Label  value" line.
struct Field {
    std::wstring label, value;
};
// A table under the fields of a block. `right[i]` right-aligns column i (numbers and sizes); missing entries mean left.
struct Table {
    std::vector<std::wstring> head;
    std::vector<std::vector<std::wstring>> rows;
    std::vector<bool> right;
    size_t omitted{};   // rows that exist but were not listed because the inspector caps long lists
};
// A titled group: its fields first, then its table (either may be empty).
struct Block {
    std::wstring title;
    std::vector<Field> fields;
    Table table;
};
struct Report {
    std::wstring kind;       // the format in one line for the summary band, e.g. "PE32+ DLL, x64"
    std::vector<Block> blocks;
    bool partial{};          // a limit (bytes read, entries listed, time) cut something short
};
// Describes `stream` (`size` bytes long; `head` holds its first bytes, at most 64 KiB), or returns nullopt when the
// content is not a format this knows. Never throws and reads only the ranges it needs, so files of any size are fine.
[[nodiscard]] std::optional<Report> inspect(const IByteStream& stream, uint64_t size, Bytes head,
                                            const Language& language) noexcept;
}
