#pragma once
#include "binary_info.h"

// DataDumpHandler (.dat, .bin, programs, libraries, drivers and Embedded OpenType fonts): data of unknown shape. Text
// is shown by the code viewer, anything else as a tidy hex dump with the format detected from its magic numbers and
// the entropy of its first bytes; when binfo::inspect knows the content, its report is shown above the bytes. Everything
// here works on a bounded head sample (the registry's 64 KiB prefix) plus the few rows on screen, so files of any size
// are fine.
namespace eve::dump {
inline constexpr size_t sampleSize = 64 * 1024;

// ---- Signatures -------------------------------------------------------------------------------------------------
struct Kind {
    std::wstring_view name;       // English display name; it is also the key in the translation table
    std::string_view extension;   // conventional file extension (".png"), empty when the format has none of its own
    bool image;                   // WIC may be able to decode it, so the thumbnail can show the picture
};
// The format `head` (the first bytes of the file) starts with, or nullptr. `size` is the length of the whole file and
// `tail` its last bytes, which the few formats that keep a signature at their end need; a file no longer than `head`
// is its own tail.
[[nodiscard]] const Kind* sniff(Bytes head, uint64_t size, Bytes tail = {}) noexcept;
[[nodiscard]] std::span<const Kind> kinds() noexcept;

// ---- Text -------------------------------------------------------------------------------------------------------
enum class Coding { binary, ascii, utf8, latin1, utf16le, utf16be };
// What the text is: plain, a structured format the code viewer can colour, or a table with one of four separators.
enum class Flavor { plain, json, xml, html, comma, semicolon, tab, pipe };
struct TextInfo {
    Coding coding{Coding::binary};
    bool bom{};           // a byte order mark starts the file
    Flavor flavor{Flavor::plain};
    [[nodiscard]] bool text() const noexcept { return coding != Coding::binary; }
    [[nodiscard]] bool utf16() const noexcept { return coding == Coding::utf16le || coding == Coding::utf16be; }
    [[nodiscard]] bool table() const noexcept { return flavor >= Flavor::comma; }
};
// Decides whether `sample` is text: valid UTF-8 (with or without a BOM), UTF-16 (BOM, or text that is clearly
// Latin script in 16-bit units), or 8-bit text with no NUL and fewer than 3% control characters. `whole` says that
// the sample is the entire file, so a sequence cut at its end is damage rather than a truncated read.
[[nodiscard]] TextInfo classifyText(Bytes sample, bool whole) noexcept;
// English display name of a text flavor ("Plain text", "JSON data", "Comma-separated values", ...).
[[nodiscard]] std::wstring_view flavorName(Flavor flavor) noexcept;
// Column separator of a table flavor, 0 for the others.
[[nodiscard]] wchar_t separatorOf(Flavor flavor) noexcept;
// Every English name the dump can show as a detected type, for the translation tests.
[[nodiscard]] std::vector<std::wstring_view> kindNames();

// ---- Statistics -------------------------------------------------------------------------------------------------
struct Stats {
    double entropy{};     // Shannon entropy in bits per byte, 0 (one value) to 8 (uniformly random)
    double printable{};   // share of the bytes that are printable ASCII or TAB/LF/CR, 0 to 1
};
[[nodiscard]] Stats measure(Bytes sample) noexcept;

// ---- Numbers as text --------------------------------------------------------------------------------------------
[[nodiscard]] std::wstring groupedNumber(uint64_t value, const Language& language);    // 1,234,567 or 1 234 567
[[nodiscard]] std::wstring bytesLine(uint64_t bytes, const Language& language);        // "1,234,567 bytes", "1 byte"
[[nodiscard]] std::wstring decimalText(double value, int digits, const Language& language);   // decimal comma in French
[[nodiscard]] std::wstring percentText(double share, const Language& language);        // 0.12 -> "12%" or "12 %"

// ---- Hex rows ---------------------------------------------------------------------------------------------------
enum class Ink { zero, text, control, high };   // colour class of a byte
[[nodiscard]] Ink inkOf(std::byte value) noexcept;
// The character shown for a byte in the decoded-text column: printable ASCII and Latin-1 as they are, '.' otherwise.
[[nodiscard]] wchar_t glyphOf(std::byte value) noexcept;
[[nodiscard]] unsigned offsetDigits(uint64_t size) noexcept;   // 8 hexadecimal digits, 12 above 4 GiB
[[nodiscard]] std::wstring offsetText(uint64_t offset, unsigned digits);
[[nodiscard]] unsigned groupSize(unsigned perRow) noexcept;    // bytes between two faint dividers: 4 (8 at 32 per row)
// "4D 5A 90 00  03 00 ...": two digits per byte, one space between bytes and two between groups.
[[nodiscard]] std::wstring hexText(Bytes row, unsigned perRow);
[[nodiscard]] std::wstring glyphText(Bytes row);
[[nodiscard]] constexpr size_t rowCount(uint64_t size, unsigned perRow) noexcept {
    return static_cast<size_t>(size / perRow + (size % perRow != 0));
}

// The geometry of a hex page, in pixels; the drawing and the tests share it.
struct Layout {
    float scale, font, step, margin, advance;   // advance = width of one monospace cell
    unsigned perRow, group, digits;
    float width, height;
    float bandHeight, headHeight, bodyTop;      // summary band, column header row, first body row
    size_t capacity;                            // rows that fit below the header
    size_t reportCapacity;                      // rows that fit below the band when a report is shown (no fixed header)
    [[nodiscard]] size_t hexCells() const noexcept { return 3 * perRow + perRow / group - 2; }
    [[nodiscard]] float xOffset() const noexcept { return margin; }
    [[nodiscard]] float xHex() const noexcept { return margin + static_cast<float>(digits + 2) * advance; }
    [[nodiscard]] float xGlyph() const noexcept { return xHex() + static_cast<float>(hexCells() + 2) * advance; }
    [[nodiscard]] float xEnd() const noexcept { return xGlyph() + static_cast<float>(perRow) * advance + margin; }
};
// Consolas is 1126/2048 em wide per character; `ratio` overrides it for a fallback face.
inline constexpr float consolasRatio = 1126.f / 2048.f;
[[nodiscard]] Layout layoutOf(Viewport page, uint64_t size, float ratio = consolasRatio) noexcept;

// ---- What the handler knows about one file ----------------------------------------------------------------------
struct ReportPlan;   // the rows of a report and the column widths of its tables, see dump_draw.h
struct Profile {
    uint64_t size{};
    const Kind* kind{};                   // signature found in the first bytes
    TextInfo text;
    Stats stats;
    std::shared_ptr<Document> viewer;     // text: what the code viewer is given (table flavors get a .csv/.tsv name)
    std::shared_ptr<Document> card;       // text: the same content under the original name, for thumbnails
    std::optional<binfo::Report> report;  // what the inspectors found in a binary file (programs, Embedded OpenType)
    // Listed from `report` the first time it is needed and kept with it, so that scrolling a report of tens of
    // thousands of rows costs no more than drawing the rows on screen.
    mutable std::shared_ptr<ReportPlan> plan;
};

// ---- A report above the bytes -----------------------------------------------------------------------------------
// The report and the hex dump are one scrolling sequence of rows of the same height: the report's rows, a blank row,
// the "Hex dump" title, the column titles, then the bytes. A report that has nothing to draw is ignored.
enum class RowKind : uint8_t { spacer, title, field, head, cells, more };
struct ReportRow {
    RowKind kind;
    uint32_t block, item;   // the block the row belongs to and, for fields and table rows, the index within it
};
inline constexpr size_t hexIntroRows = 3;   // blank row, "Hex dump" title, column titles
// The report of `profile` when it has something to draw, else nullptr.
[[nodiscard]] const binfo::Report* reportOf(const Profile& profile);
// The rows of the report itself (titles, fields, table header and rows, "more" rows, blanks between blocks). A block
// lists at most 50,000 fields and 50,000 table rows, a report 250,000 rows or so; what is left out is counted in its
// "more" row.
[[nodiscard]] std::vector<ReportRow> reportRows(const binfo::Report& report);
// Drawing. `first` is a row index; the returned page carries the clamped `first` and the visible/total row counts.
[[nodiscard]] Result<PreviewPage> hexPage(const Document& doc, const Profile& profile, Viewport page, size_t first);
[[nodiscard]] Result<Bitmap> hexCard(const Document& doc, const Profile& profile, UINT side);
}
