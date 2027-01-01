#pragma once
#include "txt_doc.h"
#include "typesetter.h"

// Drawing shared by the views of CodeTextHandler: a page layout plus the scrollable code and table views.
namespace eve::txt {
struct Sheet {
    Canvas canvas;
    bool light;
    float edge, font, step, margin, head;
    Language language;
    Typesetter print;
    wil::com_ptr<IDWriteTextFormat> bold;

    Sheet(UINT side, bool preview, Language language);
    Sheet(const Sheet&) = delete;
    Sheet& operator=(const Sheet&) = delete;

    [[nodiscard]] UINT background() const noexcept { return light ? 0xf7f9fc : 0x151d29; }
    [[nodiscard]] UINT header() const noexcept { return light ? 0xdceaff : 0x273956; }
    [[nodiscard]] UINT rule() const noexcept { return light ? 0xc5d2e1 : 0x3b4d62; }
    void strip(float y, float height, UINT rgb) { canvas.fill({0, y, edge, y + height}, rgb); }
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
// Code with line numbers and syntax colours; `first` is the first visible line. A thumbnail shows the first screenful.
[[nodiscard]] Result<PreviewPage> codePage(const Document& doc, const Model& model, UINT side, size_t first,
                                           bool preview);
// CSV/TSV grid; the header line stays on top while the data rows scroll.
[[nodiscard]] Result<PreviewPage> tablePage(const Document& doc, const Model& model, UINT side, size_t first,
                                            bool preview);
}
