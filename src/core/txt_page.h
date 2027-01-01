#pragma once
#include "txt_doc.h"
#include "typesetter.h"

// Drawing shared by the views of CodeTextHandler: a page layout plus the scrollable code and table views.
namespace eve::txt {
// The page of a preview fills the pane, a thumbnail is a square.
[[nodiscard]] inline Viewport pageOf(const Document& doc, UINT side, bool preview) noexcept {
    return preview ? pageSize(doc, side) : Viewport{side, side};
}

// The measures of a page in pixels. The tests probe rendered pixels with them, so this is the single source.
struct Geometry {
    float edge, height, font, step, margin, head;
    [[nodiscard]] float advance() const noexcept { return font * .55f; }   // one Consolas cell
};
[[nodiscard]] Geometry geometryOf(Viewport page, bool preview) noexcept;
// The code view: the left edge of the text (the line numbers sit in the gutter before it) and the top of the first row
// when there is no banner above it.
[[nodiscard]] float codeGutter(const Geometry& g, size_t lines, bool preview) noexcept;
[[nodiscard]] float codeTop(const Geometry& g, bool preview) noexcept;

struct Sheet {
    Canvas canvas;
    bool light;
    // `edge` is the page width; `height` equals it on the square thumbnails.
    float edge, height, font, step, margin, head;
    Language language;
    Typesetter print;
    wil::com_ptr<IDWriteTextFormat> bold;

    Sheet(Viewport page, bool preview, Language language);
    Sheet(Viewport page, const Geometry& measures, Language language);
    Sheet(const Sheet&) = delete;
    Sheet& operator=(const Sheet&) = delete;

    // White, GitHub-like page colours; the dark set only applies when the theme asks for it.
    [[nodiscard]] UINT background() const noexcept { return light ? 0xffffff : 0x151d29; }
    [[nodiscard]] UINT header() const noexcept { return light ? 0xf6f8fa : 0x273956; }
    [[nodiscard]] UINT rule() const noexcept { return light ? 0xd0d7de : 0x3b4d62; }
    void strip(float y, float h, UINT rgb) { canvas.fill({0, y, edge, y + h}, rgb); }
    // Bold text, which Typesetter cannot draw.
    void strong(View text, float x, float y, float width, Typesetter::Ink ink, bool trim = false);
    // Rows of `step` height between `top` and `bottom`; a preview keeps only the rows that fit completely.
    [[nodiscard]] size_t rows(float top, float bottom, bool preview) const noexcept;
    // Header strip with one line of text (used for the truncation note and the summaries); returns its height.
    float banner(View text);
};

[[nodiscard]] size_t digitsOf(size_t value) noexcept;
// Every coloured run is a Direct2D draw call, so on a page of very dense lines only the first runs of a line stay
// coloured; this is how many runs a line may keep when `rows` lines are drawn.
[[nodiscard]] size_t spanAllowance(size_t rows) noexcept;

// Soft wrapping, for the formats whose long lines are prose or settings (`syntax::wraps`). A character takes `cellsOf`
// cells of a monospaced row: none for combining marks and joiners, two for wide East Asian forms and emoji.
[[nodiscard]] size_t cellsOf(char32_t c) noexcept;
struct Row {
    uint32_t begin, end;   // [begin, end) of the line, trailing blanks excluded
    uint32_t indent;       // cells left blank before the row: a hanging indent on continuation rows
    uint32_t cells;        // cells the text of the row takes
};
struct Wrapped {
    std::vector<Row> rows;   // never empty
    bool more{};             // text remains after the last row
};
// Breaks `text` (tabs already expanded) into rows of at most `width` cells: at a blank, after `- / \ , ;`, or inside a
// word too long for a row. A continuation row is indented by two cells at least, more to keep the indent of the line
// and to hang under its list marker. At most `maxRows` rows are planned.
[[nodiscard]] Wrapped wrapRows(View text, size_t width, size_t maxRows);
// Code with line numbers and syntax colours; `first` is the first visible line. A thumbnail shows the first screenful.
[[nodiscard]] Result<PreviewPage> codePage(const Document& doc, const Model& model, UINT side, size_t first,
                                           bool preview);
// CSV/TSV grid; the header line stays on top while the data rows scroll.
[[nodiscard]] Result<PreviewPage> tablePage(const Document& doc, const Model& model, UINT side, size_t first,
                                            bool preview);
}
