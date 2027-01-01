#pragma once
#include "core.h"

// What a decompressed payload is, judged from its first bytes only, and its first lines when it is text.
namespace eve::stream {
enum class Content {
    empty,
    ascii, utf8, latin, utf16, xml, html, json,   // text: see isText()
    png, jpeg, gif, webp, pdf, zip, gzip, bzip2, xz, zstd, sevenZip, rar, sqlite, elf, pe, pcap,
    binary
};
[[nodiscard]] Content sniffContent(Bytes head) noexcept;
[[nodiscard]] constexpr bool isText(Content kind) noexcept { return kind >= Content::ascii && kind <= Content::json; }
// English display name; it is also the key in the translation table.
[[nodiscard]] std::wstring_view contentName(Content kind) noexcept;
// At most `count` lines of a text payload, UTF-8 or the raw 8-bit bytes for Content::latin. ANSI colour sequences are
// dropped, tabs become spaces and a line is cut after `width` bytes (never inside a UTF-8 sequence). Other control
// characters are left for the caller to neutralise.
[[nodiscard]] std::vector<std::string> textLines(Bytes head, Content kind, size_t count, size_t width);
}
