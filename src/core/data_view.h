#pragma once
#include "typesetter.h"

// Shared renderer of the data viewers (SQLite, Parquet): a fixed header band (glyph, title, chips), a scrollable list
// of equal-height lines (headings, text, striped grids) and a compact thumbnail card. The viewers only describe what
// to show in a Report; geometry, column fitting, theme colours and scrolling live here.
namespace eve::data::view {
using Ink = Typesetter::Ink;

enum class Glyph : uint8_t { database, columns };

struct Chip {
    std::wstring text;
    bool warn{};
};
struct Cell {
    std::wstring text;
    Ink ink{Typesetter::plain};
    bool right{}, italic{};
};
struct Line {
    enum class Kind : uint8_t { gap, heading, text, head, row };
    Kind kind{Kind::text};
    std::wstring text, aside;       // text: left; aside: right-aligned
    Ink ink{Typesetter::plain}, asideInk{Typesetter::faint};
    uint8_t indent{};               // two characters per level
    std::vector<syntax::Span> spans;
    std::vector<Cell> cells;        // head and row lines: one cell per column of the grid
    uint32_t grid{};                // lines sharing a grid id share their column widths
    bool stripe{};
};
struct Report {
    Glyph glyph{Glyph::database};
    std::wstring title, brief, subtitle, empty, more;   // brief: shorter title for narrow canvases
    std::vector<Chip> chips;
    std::vector<Line> lines;        // the scrollable body
    std::vector<std::pair<std::wstring, std::wstring>> glance;  // thumbnail rows: name and right-aligned value
    std::wstring glanceMore;        // thumbnail hint when the glance list was cut
};

[[nodiscard]] Line gap();
[[nodiscard]] Line heading(std::wstring text, std::wstring aside = {});
[[nodiscard]] Line note(std::wstring text, Ink ink = Typesetter::plain, uint8_t indent = 0, std::wstring aside = {},
                        Ink asideInk = Typesetter::faint);

// Appends a word-wrapped paragraph (at most `limit` lines, the last one cut with an ellipsis).
void paragraph(std::vector<Line>& out, std::wstring_view text, size_t chars, Ink ink, uint8_t indent = 0,
               size_t limit = 6);

// Characters that fit on one body line of a canvas with this side.
[[nodiscard]] size_t charsPerLine(UINT side, bool preview) noexcept;
// 1,234 (English) or 1 234 (French, no-break space).
[[nodiscard]] std::wstring grouped(uint64_t value, const Language& language);
// "1 row" / "12 rows" through the translation table (French treats 0 as singular).
[[nodiscard]] std::wstring counted(uint64_t value, std::wstring_view singular, std::wstring_view plural,
                                   const Language& language);

[[nodiscard]] Result<Bitmap> thumbnail(const Document& doc, const Report& report, UINT side);
[[nodiscard]] Result<PreviewPage> page(const Document& doc, const Report& report, UINT side, size_t first);
}
