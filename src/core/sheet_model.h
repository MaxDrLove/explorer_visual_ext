#pragma once
#include "core.h"
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// Read-only model of an OOXML workbook (.xlsx .xlsm .xltx .xltm): just what the grid preview draws. Colours are
// 0xRRGGBB; rows and columns are one-based like the references in the file.
namespace eve::sheet {
// Limits against hostile files. Reaching one shortens the preview (fewer rows, a skipped part) and never fails it.
inline constexpr size_t maxSheets = 64, maxRows = 5000, maxColumns = 200, maxMerges = 10'000, maxStyles = 65'536,
                        maxStrings = 1'000'000, maxStringChars = 16 * MiB, maxCells = 1'000'000,
                        maxKeptCells = 400'000, maxCellChars = 2048, maxSmallPart = 8 * MiB, maxPart = 32 * MiB,
                        maxInflated = 256 * MiB, maxEntries = 10'000, maxColumnSpans = 2048;
inline constexpr uint32_t maxSheetRow = 1'048'576, maxSheetColumn = 16'384;

// "A", "Z", "AA", ... "XFD" for a one-based column.
[[nodiscard]] inline std::wstring columnName(uint32_t column) {
    std::wstring name;
    for (; column > 0; column = (column - 1) / 26) name.insert(name.begin(), static_cast<wchar_t>(L'A' + (column - 1) % 26));
    return name;
}

enum class Kind : uint8_t { blank, number, shared, text, boolean, error };
struct Cell {
    uint32_t column{};    // one-based
    uint32_t style{};     // index into Workbook::formats
    double number{};      // the value of a number; 0 or 1 for a boolean
    uint32_t text{};      // index into Workbook::strings (shared) or Sheet::texts (text, error)
    Kind kind{Kind::blank};
};
struct Row {
    uint32_t number{};    // one-based
    float height{};       // points; 0 = the sheet's default
    bool hidden{};
    std::vector<Cell> cells;   // ascending by column
};
struct Merge {
    uint32_t row1{}, column1{}, row2{}, column2{};
};
struct ColumnSpan {
    uint32_t first{}, last{};
    float width{};        // characters, as stored in the file
    bool hidden{};
};
enum class Part : uint8_t { worksheet, chart, dialog, macro };
// A block of cells; all four bounds are zero when it is empty.
struct Range {
    uint32_t row1{}, column1{}, row2{}, column2{};
    [[nodiscard]] bool empty() const noexcept { return !row1; }
};
// "B3:F42", or "B3" for a single cell.
[[nodiscard]] inline std::wstring rangeText(const Range& range) {
    if (range.empty()) return {};
    std::wstring text = columnName(range.column1) + std::to_wstring(range.row1);
    if (range.row2 != range.row1 || range.column2 != range.column1)
        text += L":" + columnName(range.column2) + std::to_wstring(range.row2);
    return text;
}
struct Sheet {
    std::wstring name;
    Part part = Part::worksheet;
    bool hidden{};            // state hidden or veryHidden
    bool locked{};            // <sheetProtection sheet="1">
    bool failed{};            // the part is missing or unreadable
    bool truncated{};         // more rows exist than were read
    bool loaded{};            // its cells were read (thumbnails and properties read less than the preview)
    bool gridlines = true;    // <sheetView showGridLines>
    std::vector<Row> rows;    // ascending by row number, only rows that have cells, a height or are hidden
    std::vector<ColumnSpan> columns;
    std::vector<Merge> merges;
    std::vector<std::wstring> texts;
    float defaultColumn = -1, defaultRow = 0;   // characters and points; < 0 and 0 = not stated
    // The cells read (`used`, whose column2 may exceed maxColumns for cells that were not kept) and the <dimension> the
    // file declares.
    Range used, declared;
};

struct Font {
    std::wstring name;
    float size = 11;          // points
    bool bold{}, italic{}, underline{}, strike{};
    std::optional<uint32_t> color;
};
struct Edge {
    uint8_t weight{};         // 0 none, 1 thin, 2 medium or thick
    std::optional<uint32_t> color;   // nullopt = automatic
};
struct Border {
    Edge left, right, top, bottom;
};
enum class Horizontal : uint8_t { general, left, center, right };
enum class Vertical : uint8_t { bottom, center, top };
// One cell format (a cellXfs entry) with its font, fill and border resolved by index.
struct Format {
    uint32_t numFmt{};
    uint32_t font{}, fill{}, border{};
    Horizontal horizontal{};
    Vertical vertical{};
    bool wrap{};
    uint8_t indent{};
    bool visible{};           // has a fill or a border, so a blank cell still shows
};

struct Workbook {
    std::vector<Sheet> sheets;
    std::vector<Format> formats;
    std::vector<Font> fonts;
    std::vector<std::optional<uint32_t>> fills;
    std::vector<Border> borders;
    std::unordered_map<uint32_t, std::wstring> numFmts;   // custom formats by id
    std::vector<std::wstring> strings;                    // shared strings, read up to the last one a cell uses
    bool date1904{}, macros{}, locked{}, encrypted{};
    // docProps, as written in the file (dates are ISO 8601).
    std::string title, creator, modifiedBy, created, modified, application;
    [[nodiscard]] const Format& format(uint32_t index) const noexcept {
        static const Format plain;
        return index < formats.size() ? formats[index] : plain;
    }
    [[nodiscard]] const Font& font(uint32_t index) const noexcept {
        static const Font plain;
        return index < fonts.size() ? fonts[index] : plain;
    }
};
}
