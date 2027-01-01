#pragma once
#include "sheet_model.h"

// Where everything of a workbook page goes. The preview is a stack of sheets, each a title band, a column-letter header,
// its rows and notes. The shell scrolls it line by line, so the page is a list of lines with heights; no drawing here.
namespace eve::sheet {
// The grid is drawn at 90% of Excel's 100% zoom, which leaves room for more columns in a narrow preview pane.
inline constexpr float zoom = .9f;

// Heights of the lines that are not rows, in device pixels (`scale` = dpi / 96).
struct Metrics {
    float scale = 1;
    int tabs, title, header, note, gap, space, gutterPad, digit;
    explicit Metrics(float dpiScale) noexcept;
    [[nodiscard]] int px(float design) const noexcept;        // a size at 96 dpi in device pixels, at least 1
    [[nodiscard]] int width(float chars) const noexcept;      // a column width as stored in the file, in pixels
    [[nodiscard]] int height(float points) const noexcept;    // a row height in points, in pixels
};

enum class Note : uint8_t { empty, chart, unsupported, unreadable, truncated };
struct Line {
    enum class Kind : uint8_t { title, header, row, blank, gap, note, space };
    Kind kind{};
    Note note{};         // note lines
    uint32_t sheet{};    // index into Workbook::sheets
    uint32_t row{};      // row and blank lines: the row number; gap: the first row that is skipped
    uint32_t index{};    // row: index into Sheet::rows; gap: how many rows are skipped
    int height{};
    [[nodiscard]] bool inGrid() const noexcept { return kind == Kind::row || kind == Kind::blank || kind == Kind::gap; }
};
struct ColumnBox {
    uint32_t number{};   // one-based column
    int x{}, width{};    // relative to the gutter's right edge; `width` is what fits on the page
    int full{};          // the width of the column itself (more than `width` for the column cut by the page edge)
    bool filler{};       // an empty column that only continues the grid to the edge of the page
};
// The columns of one sheet that fit the page.
struct Frame {
    std::vector<ColumnBox> columns;
    int gutter{};        // width of the row-number column
    int width{};         // gutter and columns
    uint32_t more{};     // columns of the used range that do not fit
};
struct Layout {
    Metrics metrics;
    int width{}, height{};
    std::vector<Line> lines;
    std::vector<int> top;              // lines.size() + 1 running heights, from the first line
    std::vector<uint32_t> tabs;        // the sheets that are shown, in order
    std::vector<Frame> frames;         // one per workbook sheet; empty for sheets without a grid
    explicit Layout(float scale) noexcept : metrics(scale) {}
    [[nodiscard]] int extent(size_t first, size_t last) const noexcept { return top[last] - top[first]; }
};
// What fits on the page when it starts at some line.
struct Window {
    size_t first{}, visible{};
    int pinned{};        // height of the column header that stays on top while rows scroll under it
    int body{};          // height below the tab strip
};

[[nodiscard]] Layout layoutOf(const Workbook& book, int width, int height, float scale);
// Clamps `first` so that the last line ends at the bottom of the page and counts the lines that fit entirely.
[[nodiscard]] Window windowAt(const Layout& layout, size_t first);
// The width in characters of a column as stored in the file and whether it is hidden.
[[nodiscard]] float columnChars(const Sheet& sheet, uint32_t column, bool& hidden) noexcept;
[[nodiscard]] float columnDefault(const Sheet& sheet) noexcept;
}
