#pragma once
#include "core.h"

// The two text formats inside a CHM that describe the book: "#SYSTEM" (title, start page, compiler, language) and the
// sitemap of the table of contents and the index (.hhc / .hhk, a loosely written HTML dialect). Both are parsed as
// plain bytes with hard limits: nothing is executed, fetched or resolved.
namespace eve::chm {
inline constexpr size_t kMaxNodes = 20'000;   // lines of one sitemap
inline constexpr size_t kMaxSitemap = 8 * MiB;
inline constexpr unsigned kMaxDepth = 32;

struct System {
    bool found{};                    // at least one record was valid
    uint32_t version{}, lcid{};
    std::string contents, index, topic, window, compiled;   // names of files of the book: UTF-8, '/' separators, no leading slash
    std::string title, compiler;     // bytes in the code page of the book
    bool fullText{};
    int64_t built{};                 // seconds since 1970-01-01 UTC; 0 when unknown
};
[[nodiscard]] System parseSystem(Bytes data);

struct Node {
    std::wstring title;
    std::string target;   // file inside the book as written (UTF-8, '/' separators, may carry #anchor); may be empty
    uint16_t depth{};
    bool folder{};        // the next line is one level deeper
};
struct Sitemap {
    std::vector<Node> nodes;
    bool truncated{};     // the node limit was reached
};
// `codePage` is the book's ANSI code page, used when the file declares no charset of its own.
[[nodiscard]] Sitemap parseSitemap(Bytes data, unsigned codePage, size_t maxNodes = kMaxNodes);

// ---- text helpers ----------------------------------------------------------------------------------------------
// ANSI code page of a Windows locale id; 0 when unknown.
[[nodiscard]] unsigned codePageOf(uint32_t lcid) noexcept;
// Name of a locale id ("English (United States)"); in the language of Windows when `localized`. Empty when unknown.
[[nodiscard]] std::wstring languageName(uint32_t lcid, bool localized);
// Bytes of the given code page (65001 = UTF-8) as tidy UTF-16 without HTML entities; at most `maxChars` characters.
// Bytes that are valid UTF-8 with multi-byte sequences are taken as UTF-8 whatever the code page.
[[nodiscard]] std::wstring decodeText(std::string_view bytes, unsigned codePage, size_t maxChars = 256);
// Date as yyyy-MM-dd, empty for 0.
[[nodiscard]] std::wstring dateText(int64_t seconds);
// A file name written by the help compiler ("..\a\b.htm#top", "/a/b.htm") as an entry name of the directory:
// "/a/b.htm" without the anchor or query; empty when it is not a path inside the book (ms-its:, http:, ...).
[[nodiscard]] std::string entryName(std::string_view written);
}
