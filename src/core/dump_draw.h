#pragma once
#include "dump.h"
#include "graphics.h"
#include <mutex>

// Drawing tools shared by the hex page (dump_hex.cpp) and the rows of a binary report (dump_report.cpp).
namespace eve::dump {
// What is worked out once per report and kept with it (Profile::plan): the flat list of its rows, indexed by row
// number, and the geometry of its blocks' columns, measured when a row of the block is first drawn at a page size.
struct ReportPlan {
    struct FieldColumns {
        float label{}, value{};   // width of the label column, x of the values
    };
    struct TableColumns {
        std::vector<float> x, width;
        std::vector<bool> right;
    };
    std::vector<ReportRow> rows;
    std::mutex lock;   // guards what follows: a preview can be asked for two page sizes at once
    float pageWidth{}, pageFont{};   // the page the columns were measured for
    std::vector<std::shared_ptr<const FieldColumns>> fields;
    std::vector<std::shared_ptr<const TableColumns>> tables;
};
// The plan of `profile`, listed on first use. Only meaningful when `profile.report` holds a report.
[[nodiscard]] ReportPlan& planOf(const Profile& profile);
}

namespace eve::dump::draw {
[[nodiscard]] UINT mix(UINT from, UINT to, float amount) noexcept;

struct Colors {
    UINT page, panel, rule, text, muted, faint, accent, warning, control, zero, stripe, chip, chipLine;
    [[nodiscard]] UINT of(Ink ink) const noexcept {
        switch (ink) {
        case Ink::zero: return zero;
        case Ink::text: return text;
        case Ink::control: return control;
        case Ink::high: return accent;
        }
        return text;
    }
};
[[nodiscard]] Colors colorsOf(bool light) noexcept;

// The monospace face of the dump and its measures in em, taken from a probe so that a substitute font still lines up.
struct Fonts {
    wil::com_ptr<IDWriteFactory> factory;
    std::wstring mono;
    float ratio{consolasRatio}, lineEm{1.17f}, baselineEm{.93f};
};
[[nodiscard]] Fonts probeFonts();

// Text drawing on a Canvas: UI text in Segoe UI (regular or semibold) and rows of monospace text with a fixed line
// height, so that a block of rows is a single layout.
class Pen {
public:
    enum Face { ui, strong, mono, faceCount };
    Pen(Canvas& canvas, const Fonts& fonts, const Language& language, float font, float step);

    [[nodiscard]] float width(Face face, std::wstring_view text) const;
    // One line of text, vertically centred in a row of `height`; anything wider than `limit` ends with an ellipsis.
    void put(Face face, std::wstring_view text, float x, float y, float limit, float height, UINT rgb, bool right = false);
    // Several rows of monospace text, one per line.
    void block(std::wstring_view text, float x, float y, float width, float height, UINT rgb);

private:
    wil::com_ptr<IDWriteTextLayout> compose(Face face, std::wstring_view text, float width, float height) const;
    void draw(IDWriteTextLayout* layout, float x, float y, UINT rgb);

    Canvas& canvas_;
    wil::com_ptr<IDWriteFactory> factory_;
    wil::com_ptr<IDWriteTextFormat> formats_[faceCount];
    wil::com_ptr<IDWriteInlineObject> ellipsis_;
};

void rounded(Canvas& canvas, D2D1_RECT_F rect, float radius, UINT fill, UINT line);
[[nodiscard]] float hairline(const Layout& l) noexcept;

// A section title of the report part: the words in the accent colour, a hairline running on to the right margin.
void sectionTitle(Canvas& canvas, Pen& pen, const Colors& colors, const Layout& l, std::wstring_view text, float y);

// The rows of a binfo::Report, drawn one at a time from the report's plan. Column widths are worked out from a sample of
// a block's content the first time one of its rows is drawn, and kept in the plan for the next page of the same size.
class ReportPainter {
public:
    ReportPainter(const binfo::Report& report, ReportPlan& plan, const Language& language, Canvas& canvas, Pen& pen,
                  const Colors& colors, const Layout& layout);
    void draw(const ReportRow& row, float y);

private:
    [[nodiscard]] std::shared_ptr<const ReportPlan::FieldColumns> fieldsOf(size_t block);
    [[nodiscard]] std::shared_ptr<const ReportPlan::TableColumns> columnsOf(size_t block);
    [[nodiscard]] float measure(Pen::Face face, std::wstring_view text) const;
    void fit();   // empties the plan's column cache when it was measured for another page; the caller holds its lock

    const binfo::Report& report_;
    ReportPlan& plan_;
    const Language& language_;
    Canvas& canvas_;
    Pen& pen_;
    const Colors& colors_;
    const Layout& l_;
};
}
