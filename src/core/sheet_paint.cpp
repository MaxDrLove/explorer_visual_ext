#include "sheet_paint.h"
#include <cmath>
#include <limits>
#include <numeric>

namespace eve::sheet {
namespace {
constexpr float F(int value) noexcept { return static_cast<float>(value); }
int whole(float value) noexcept { return static_cast<int>(std::lround(value)); }
float crisp(float value) noexcept { return std::floor(value + .5f); }

// The cells of one row laid out over the columns of the frame.
struct Slot {
    const Cell* cell{};
    int x0{}, x1{}, full{};   // device x of the visible part; width of the whole column
    [[nodiscard]] bool empty() const noexcept { return !cell || cell->kind == Kind::blank; }
};
// The lines of a sheet that hold rows: a contiguous range of Layout::lines.
struct GridSpan {
    size_t begin{}, end{};
};
// Where a cell's text may go: its own box, and how far it may run into empty neighbours.
struct Extent {
    float x0{}, x1{};                // the cell (the whole column when the page cuts it)
    float leftMost{}, rightMost{};   // the neighbours that are empty make these wider than the cell
    float y{}, height{};
    float visible{};                 // right edge of the page
};

class Painter {
public:
    Painter(const Document& doc, const Workbook& book, const Layout& layout, Canvas& canvas)
        : doc_(doc), book_(book), layout_(layout), m_(layout.metrics), pen_(canvas), pal_(paletteOf(lightTheme())) {
        spans_.resize(book.sheets.size());
        for (size_t i = 0; i < layout.lines.size(); ++i) {
            const Line& line = layout.lines[i];
            if (!line.inGrid()) continue;
            GridSpan& span = spans_[line.sheet];
            if (!span.end) span.begin = i;
            span.end = i + 1;
        }
        automatic_ = mix(pal_.text, pal_.page, .3);
    }
    void page(const Window& window);

private:
    [[nodiscard]] std::wstring say(std::wstring_view english) const { return std::wstring(doc_.language.text(english)); }
    [[nodiscard]] float scale() const noexcept { return m_.scale; }
    [[nodiscard]] int thin() const noexcept { return m_.scale >= 1.75f ? 2 : 1; }
    [[nodiscard]] Face ui(float design, bool bold = false, bool italic = false) const {
        Face face;
        face.px = design * m_.scale;
        face.weight = bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
        face.italic = italic;
        return face;
    }
    [[nodiscard]] int yOf(size_t line) const noexcept { return rowsTop_ + layout_.top[line] - layout_.top[window_.first]; }
    [[nodiscard]] uint32_t currentSheet() const noexcept;
    [[nodiscard]] std::optional<uint32_t> fillOf(const Format& format) const noexcept;
    [[nodiscard]] std::wstring meta(const Sheet& sheet) const;

    void nothing();
    void tabs();
    void paint(const Line& line, int y);
    void title(const Line& line, int y);
    void header(uint32_t sheet, int y);
    void note(const Line& line, int y);
    void gap(const Line& line, int y);
    void gutter(const Frame& frame, uint32_t number, int y, int h);
    void grid(const Sheet& sheet, const Frame& frame, int y, int h);
    void blank(uint32_t sheet, uint32_t number, int y, int h);
    void row(const Line& line, int y);
    void extend(int y);
    void edges(const Border& border, int x0, int x1, int y0, int y1, bool cut);
    void text(const Sheet& sheet, const Cell& cell, const Extent& extent);
    void merges(uint32_t sheet);
    [[nodiscard]] static const Cell* find(const Sheet& sheet, uint32_t row, uint32_t column) noexcept;

    const Document& doc_;
    const Workbook& book_;
    const Layout& layout_;
    const Metrics& m_;
    Pen pen_;
    Palette pal_;
    uint32_t automatic_{};
    Window window_;
    int rowsTop_{};
    std::vector<GridSpan> spans_;
};

uint32_t Painter::currentSheet() const noexcept {
    size_t at = window_.first;
    if (layout_.lines[at].kind == Line::Kind::space && at + 1 < layout_.lines.size()) ++at;
    return layout_.lines[at].sheet;
}
std::optional<uint32_t> Painter::fillOf(const Format& format) const noexcept {
    if (format.fill >= book_.fills.size()) return std::nullopt;
    const auto& fill = book_.fills[format.fill];
    if (fill && !pal_.light && *fill == 0xffffff) return std::nullopt;   // "white" is the page itself
    return fill;
}
const Cell* Painter::find(const Sheet& sheet, uint32_t row, uint32_t column) noexcept {
    const auto at = std::lower_bound(sheet.rows.begin(), sheet.rows.end(), row,
                                     [](const Row& r, uint32_t n) { return r.number < n; });
    if (at == sheet.rows.end() || at->number != row) return nullptr;
    const auto cell = std::lower_bound(at->cells.begin(), at->cells.end(), column,
                                       [](const Cell& c, uint32_t n) { return c.column < n; });
    return cell != at->cells.end() && cell->column == column ? &*cell : nullptr;
}
std::wstring Painter::meta(const Sheet& sheet) const {
    if (sheet.part != Part::worksheet || sheet.failed) return {};
    const bool declared = sheet.truncated && !sheet.declared.empty();
    const Range range = declared ? sheet.declared : sheet.used;
    if (range.empty()) return {};
    const uint64_t rows = uint64_t{range.row2} - range.row1 + 1, columns = uint64_t{range.column2} - range.column1 + 1;
    const bool more = sheet.truncated && !declared;
    return std::format(L"{}  \u00b7  {}{} {} \u00d7 {} {}", rangeText(range), grouped(rows, doc_.language),
                       more ? L"+" : L"", say(rows == 1 ? L"row" : L"rows"), grouped(columns, doc_.language),
                       say(columns == 1 ? L"column" : L"columns"));
}

void Painter::page(const Window& window) {
    window_ = window;
    const float width = F(layout_.width), height = F(layout_.height);
    pen_.rect(0, 0, width, height, pal_.page);
    if (layout_.lines.empty()) return nothing();
    rowsTop_ = m_.tabs + window.pinned;
    const size_t count = layout_.lines.size();
    pen_.clip(0, F(rowsTop_), width, height);
    int y = rowsTop_;
    size_t at = window.first;
    for (; at < count && y < layout_.height; ++at) {
        paint(layout_.lines[at], y);
        y += layout_.lines[at].height;
    }
    if (at == count && y < layout_.height) extend(y);
    uint32_t previous = std::numeric_limits<uint32_t>::max();
    for (size_t i = window.first; i < at; ++i) {
        const Line& line = layout_.lines[i];
        if (line.inGrid() && line.sheet != previous) merges(previous = line.sheet);
    }
    pen_.unclip();
    if (window.pinned > 0) header(layout_.lines[window.first].sheet, m_.tabs);
    tabs();
}

void Painter::nothing() {
    const float width = F(layout_.width), height = F(layout_.height);
    pen_.label(say(L"No visible sheets"), D2D1::RectF(0, 0, width, height), ui(14), pal_.muted, Align::center);
}

void Painter::tabs() {
    const int width = layout_.width, h = m_.tabs;
    const float s = scale();
    pen_.rect(0, 0, F(width), F(h), pal_.panel);
    pen_.rect(0, F(h - 1), F(width), F(h), pal_.rule);
    if (layout_.tabs.empty()) return;
    const Face plain = ui(12), bold = ui(12, true);
    const float pad = 14 * s, chip = 48 * s;
    std::vector<float> widths;
    widths.reserve(layout_.tabs.size());
    for (const uint32_t index : layout_.tabs)
        widths.push_back(std::clamp(pen_.measure(book_.sheets[index].name, bold) + 2 * pad, 52 * s, 200 * s));
    const uint32_t current = currentSheet();
    const size_t count = widths.size();
    size_t at = 0;
    while (at + 1 < count && layout_.tabs[at] != current) ++at;
    size_t begin = 0, end = count;
    if (std::accumulate(widths.begin(), widths.end(), 0.f) > F(width)) {
        // More tabs than room: a window of them around the current one, and a chip that counts the others.
        const float room = F(width) - chip;
        float used = std::accumulate(widths.begin(), widths.begin() + static_cast<std::ptrdiff_t>(at + 1), 0.f);
        while (begin < at && used > room) used -= widths[begin++];
        end = at + 1;
        while (end < count && used + widths[end] <= room) used += widths[end++];
    }
    float x = 0;
    const float right = F(width);
    for (size_t i = begin; i < end; ++i) {
        const float w = std::min(widths[i], right - x);
        const bool active = layout_.tabs[i] == current;
        if (active) {
            pen_.rect(x, 0, x + w, F(h - 1), pal_.page);
            pen_.rect(x, 0, x + 1, F(h - 1), pal_.rule);
            pen_.rect(x + w - 1, 0, x + w, F(h - 1), pal_.rule);
            pen_.rect(x, F(h) - std::max(2.f, crisp(2 * s)), x + w, F(h), pal_.green);
        }
        pen_.label(book_.sheets[layout_.tabs[i]].name, D2D1::RectF(x + pad, 0, x + w - pad, F(h - 1)),
                   active ? bold : plain, active ? pal_.green : pal_.muted);
        x += w;
    }
    if (const size_t hidden = count - (end - begin); hidden > 0) {
        const std::wstring text = L"+" + std::to_wstring(hidden);
        const Face tiny = ui(11, true);
        const float w = pen_.measure(text, tiny) + 14 * s;
        const float left = right - w - 8 * s;
        if (left > x) {
            pen_.rounded(left, 6 * s, left + w, F(h) - 7 * s, 4 * s, pal_.rule);
            pen_.label(text, D2D1::RectF(left, 6 * s, left + w, F(h) - 7 * s), tiny, pal_.muted, Align::center);
        }
    }
}

void Painter::paint(const Line& line, int y) {
    switch (line.kind) {
    case Line::Kind::title: title(line, y); break;
    case Line::Kind::header: header(line.sheet, y); break;
    case Line::Kind::row: row(line, y); break;
    case Line::Kind::blank: blank(line.sheet, line.row, y, line.height); break;
    case Line::Kind::gap: gap(line, y); break;
    case Line::Kind::note: note(line, y); break;
    case Line::Kind::space: break;
    }
}

void Painter::title(const Line& line, int y) {
    const Sheet& sheet = book_.sheets[line.sheet];
    const float s = scale(), width = F(layout_.width), pad = 16 * s, top = F(y), bottom = F(y + line.height);
    if (y > rowsTop_) pen_.rect(0, top, width, top + 1, pal_.rule);
    const std::wstring info = meta(sheet);
    const Face fine = ui(12);
    float infoWidth = 0;
    if (!info.empty()) infoWidth = std::min(pen_.measure(info, fine), std::max(0.f, width - 2 * pad - 96 * s));
    const float nameRight = width - pad - (infoWidth > 0 ? infoWidth + 16 * s : 0);
    pen_.label(sheet.name, D2D1::RectF(pad, top, nameRight, bottom), ui(15, true), pal_.text);
    if (infoWidth > 0)
        pen_.label(info, D2D1::RectF(width - pad - infoWidth, top, width - pad, bottom), fine, pal_.muted, Align::right);
}

void Painter::header(uint32_t sheet, int y) {
    const Frame& frame = layout_.frames[sheet];
    const int h = m_.header;
    const float s = scale(), top = F(y), bottom = F(y + h), width = F(layout_.width);
    pen_.rect(0, top, width, bottom, pal_.panel);
    pen_.rect(0, bottom - 1, width, bottom, pal_.rule);
    pen_.rect(F(frame.gutter - 1), top, F(frame.gutter), bottom, pal_.rule);
    const Face face = ui(11.5f), tiny = ui(10.5f);
    // A faint chip at the right end counts the columns that are not on the page at all; the letters never run under it.
    std::wstring chip;
    float chipLeft = width;
    if (frame.more > 0) {
        chip = std::format(L"+{} {}", grouped(frame.more, doc_.language), say(frame.more == 1 ? L"column" : L"columns"));
        if (const float left = width - pen_.measure(chip, tiny) - 18 * s; left > F(frame.gutter) + 48 * s) chipLeft = left;
        else chip.clear();
    }
    for (const ColumnBox& box : frame.columns) {
        const int x0 = frame.gutter + box.x, x1 = x0 + box.width;
        if (box.width == box.full) pen_.rect(F(x1 - 1), top, F(x1), bottom - 1, pal_.rule);
        if (2 * box.width < box.full) continue;   // the centre of the letter is off the page
        const std::wstring name = columnName(box.number);
        if (!chip.empty() && F(x0) + F(box.full) / 2 + pen_.measure(name, face) / 2 + 4 * s > chipLeft) continue;
        pen_.clip(F(x0), top, F(x1), bottom);
        pen_.label(name, D2D1::RectF(F(x0), top, F(x0 + box.full), bottom - 1), face, pal_.muted, Align::center);
        pen_.unclip();
    }
    if (!chip.empty()) {
        const float right = width - 6 * s;
        pen_.rounded(chipLeft, top + 3 * s, right, bottom - 1 - 3 * s, 3 * s, mix(pal_.panel, pal_.rule, .35));
        pen_.label(chip, D2D1::RectF(chipLeft, top, right, bottom - 1), tiny, pal_.muted, Align::center);
    }
}

void Painter::note(const Line& line, int y) {
    std::wstring text;
    switch (line.note) {
    case Note::empty: text = say(L"Empty sheet"); break;
    case Note::chart: text = say(L"Chart sheet"); break;
    case Note::unsupported: text = say(L"Unsupported sheet"); break;
    case Note::unreadable: text = say(L"Sheet could not be read"); break;
    case Note::truncated: text = say(L"Only the first rows are shown"); break;
    }
    const float s = scale(), width = F(layout_.width), top = F(y), bottom = F(y + line.height);
    if (line.note == Note::truncated) {
        pen_.rect(0, top, width, bottom, pal_.panel);
        pen_.rect(0, top, width, top + 1, pal_.rule);
    }
    pen_.label(text, D2D1::RectF(16 * s, top, width - 16 * s, bottom), ui(12, false, true), pal_.muted);
}

void Painter::gap(const Line& line, int y) {
    const Frame& frame = layout_.frames[line.sheet];
    const float width = F(layout_.width), top = F(y), bottom = F(y + line.height);
    pen_.rect(0, top, width, bottom, pal_.panel);
    pen_.rect(0, bottom - 1, width, bottom, pal_.rule);
    pen_.rect(F(frame.gutter - 1), top, F(frame.gutter), bottom, pal_.rule);
    const std::wstring text = std::format(L"\u2026 {} {} \u2026", grouped(line.index, doc_.language), say(L"empty rows"));
    pen_.label(text, D2D1::RectF(F(frame.gutter), top, width, bottom - 1), ui(12, false, true), pal_.muted,
               Align::center);
}

void Painter::gutter(const Frame& frame, uint32_t number, int y, int h) {
    const float s = scale(), top = F(y), bottom = F(y + h), right = F(frame.gutter);
    pen_.rect(0, top, right, bottom, pal_.panel);
    pen_.rect(right - 1, top, right, bottom, pal_.rule);
    pen_.rect(0, bottom - 1, right, bottom, pal_.rule);
    pen_.clip(0, top, right - 1, bottom - 1);
    pen_.label(std::to_wstring(number), D2D1::RectF(0, top, right - 8 * s, bottom - 1), ui(11.5f), pal_.muted,
               Align::right);
    pen_.unclip();
}

void Painter::grid(const Sheet& sheet, const Frame& frame, int y, int h) {
    if (!sheet.gridlines) return;
    pen_.rect(F(frame.gutter), F(y + h - 1), F(frame.width), F(y + h), pal_.grid);
    for (const ColumnBox& box : frame.columns) {
        if (box.width != box.full) continue;
        const float x1 = F(frame.gutter + box.x + box.width);
        pen_.rect(x1 - 1, F(y), x1, F(y + h), pal_.grid);
    }
}

void Painter::blank(uint32_t sheet, uint32_t number, int y, int h) {
    const Frame& frame = layout_.frames[sheet];
    gutter(frame, number, y, h);
    grid(book_.sheets[sheet], frame, y, h);
}

// Borders sit on the grid line between two cells and reach into the cell on the left or above it, so that both
// neighbours that name the same edge draw the same pixels.
void Painter::edges(const Border& border, int x0, int x1, int y0, int y1, bool cut) {
    const int t = thin();
    const auto span = [&](const Edge& edge) { return edge.weight >= 2 ? 2 * t : t; };
    const auto ink = [&](const Edge& edge) { return edge.color ? readable(*edge.color, pal_.page) : automatic_; };
    if (border.top.weight) pen_.rect(F(x0 - t), F(y0 - span(border.top)), F(x1), F(y0), ink(border.top));
    if (border.bottom.weight) pen_.rect(F(x0 - t), F(y1 - span(border.bottom)), F(x1), F(y1), ink(border.bottom));
    if (border.left.weight) pen_.rect(F(x0 - span(border.left)), F(y0 - t), F(x0), F(y1), ink(border.left));
    if (border.right.weight && !cut) pen_.rect(F(x1 - span(border.right)), F(y0 - t), F(x1), F(y1), ink(border.right));
}

void Painter::row(const Line& line, int y) {
    const Sheet& sheet = book_.sheets[line.sheet];
    const Frame& frame = layout_.frames[line.sheet];
    const Row& data = sheet.rows[line.index];
    const int h = line.height;
    gutter(frame, data.number, y, h);
    grid(sheet, frame, y, h);

    std::vector<Slot> slots(frame.columns.size());
    for (size_t i = 0, next = 0; i < slots.size(); ++i) {
        const ColumnBox& box = frame.columns[i];
        slots[i].x0 = frame.gutter + box.x;
        slots[i].x1 = slots[i].x0 + box.width;
        slots[i].full = box.full;
        if (box.filler) continue;
        while (next < data.cells.size() && data.cells[next].column < box.number) ++next;
        if (next < data.cells.size() && data.cells[next].column == box.number) slots[i].cell = &data.cells[next];
    }
    for (const Slot& slot : slots) {
        if (!slot.cell) continue;
        if (const auto color = fillOf(book_.format(slot.cell->style)))
            pen_.rect(F(slot.x0), F(y), F(slot.x1), F(y + h), *color);
    }
    for (const Slot& slot : slots) {
        if (!slot.cell) continue;
        const Format& format = book_.format(slot.cell->style);
        if (format.border < book_.borders.size())
            edges(book_.borders[format.border], slot.x0, slot.x0 + slot.full, y, y + h, slot.x1 < slot.x0 + slot.full);
    }
    for (size_t i = 0; i < slots.size(); ++i) {
        const Slot& slot = slots[i];
        if (slot.empty()) continue;
        Extent extent;
        extent.x0 = F(slot.x0);
        extent.x1 = F(slot.x0 + slot.full);
        extent.leftMost = extent.x0;
        extent.rightMost = extent.x1;
        for (size_t j = i; j-- > 0 && slots[j].empty();) extent.leftMost = F(slots[j].x0);
        for (size_t j = i + 1; j < slots.size() && slots[j].empty(); ++j) extent.rightMost = F(slots[j].x0 + slots[j].full);
        extent.y = F(y);
        extent.height = F(h);
        extent.visible = F(frame.width);
        text(sheet, *slot.cell, extent);
    }
}

// Continues the grid of the last sheet to the bottom of the page, the way an empty worksheet goes on.
void Painter::extend(int y) {
    const Line& last = layout_.lines.back();
    if (!last.inGrid()) return;
    const Sheet& sheet = book_.sheets[last.sheet];
    const int h = m_.height(sheet.defaultRow > 0 ? sheet.defaultRow : 15.f);
    for (uint32_t number = last.row + 1; y < layout_.height && number <= maxSheetRow; ++number, y += h)
        blank(last.sheet, number, y, h);
}

void Painter::text(const Sheet& sheet, const Cell& cell, const Extent& e) {
    const Format& format = book_.format(cell.style);
    Shown shown = shownOf(book_, sheet, cell, doc_.language);
    if (shown.text.empty()) return;
    const Font& font = book_.font(format.font);
    const bool textual = !shown.number && cell.kind != Kind::boolean && cell.kind != Kind::error;
    const bool wrap = format.wrap && textual;
    std::wstring value = cleaned(std::move(shown.text), wrap);
    if (value.empty()) return;

    const auto fill = fillOf(format);
    uint32_t wanted = shown.color ? *shown.color : font.color ? *font.color : pal_.text;
    // Most files write "automatic" as black: on a dark page that is the page's own text colour.
    if (!fill && !pal_.light && luminance(wanted) < .02) wanted = pal_.text;
    const uint32_t ink = readable(wanted, fill ? *fill : pal_.page);
    Face face;
    face.family = font.name;
    face.px = std::clamp((font.size > 0 ? font.size : 11.f) * 4.f / 3.f * zoom * scale(), 4.f, 400.f);
    face.weight = font.bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
    face.italic = font.italic;
    face.wrap = wrap;

    Align align = shown.align;
    switch (format.horizontal) {
    case Horizontal::left: align = Align::left; break;
    case Horizontal::center: align = Align::center; break;
    case Horizontal::right: align = Align::right; break;
    case Horizontal::general: break;
    }
    const Place place = format.vertical == Vertical::top      ? Place::top
                        : format.vertical == Vertical::center ? Place::middle
                                                              : Place::bottom;
    const float s = scale(), pad = 3 * s, padY = std::max(1.f, crisp(s)), indent = F(format.indent) * 9 * s;
    const auto decorate = [&](IDWriteTextLayout& laid, size_t length) {
        const DWRITE_TEXT_RANGE range{0, static_cast<UINT32>(length)};
        if (font.underline) laid.SetUnderline(TRUE, range);
        if (font.strike) laid.SetStrikethrough(TRUE, range);
    };

    if (wrap) {
        auto laid = pen_.layout(value, face, e.x1 - e.x0 - 2 * pad - indent, e.height - 2 * padY, align, place);
        decorate(*laid, value.size());
        const float left = e.x0 + pad + (align == Align::left ? indent : 0);
        pen_.clip(e.x0, e.y, std::min(e.x1, e.visible), e.y + e.height);
        pen_.draw(*laid, left, e.y + padY, ink);
        pen_.unclip();
        return;
    }

    struct Laid {
        wil::com_ptr<IDWriteTextLayout> layout;
        float width{}, height{};
    };
    const auto lay = [&](const std::wstring& content) {
        Laid laid{pen_.layout(content, face, 16384.f, e.height)};
        decorate(*laid.layout, content.size());
        DWRITE_TEXT_METRICS metrics{};
        THROW_IF_FAILED(laid.layout->GetMetrics(&metrics));
        laid.width = metrics.widthIncludingTrailingWhitespace;
        laid.height = metrics.height;
        return laid;
    };
    Laid laid = lay(value);
    const float room = e.x1 - e.x0 - 2 * pad - indent;
    if (shown.number && laid.width > room) {
        bool fitted = false;
        if (isGeneral(book_, cell) && value.size() > 1) {
            const float per = laid.width / static_cast<float>(value.size());
            size_t chars = static_cast<size_t>(std::max(1.f, room / std::max(per, 1.f)));
            for (int attempt = 0; attempt < 6 && chars >= 1 && !fitted; ++attempt, --chars) {
                const std::wstring candidate = squeezed(book_, cell, chars, doc_.language);
                if (candidate.empty()) continue;
                Laid retry = lay(candidate);
                if (retry.width > room) continue;
                laid = std::move(retry);
                fitted = true;
            }
        }
        if (!fitted) {
            const float hash = std::max(1.f, pen_.measure(L"#", face));
            value.assign(static_cast<size_t>(std::max(1.f, std::floor(room / hash))), L'#');
            laid = lay(value);
        }
    }

    float x = e.x0 + pad + indent;
    if (align == Align::right) x = e.x1 - pad - indent - laid.width;
    else if (align == Align::center) x = (e.x0 + e.x1 - laid.width) / 2;
    float y = e.y + padY;
    if (place == Place::bottom) y = e.y + e.height - padY - laid.height;
    else if (place == Place::middle) y = e.y + (e.height - laid.height) / 2;
    const bool spills = textual && laid.width > room;
    const float left = spills && align != Align::left ? e.leftMost : e.x0;
    const float right = spills && align != Align::right ? e.rightMost : e.x1;
    pen_.clip(left, e.y, std::min(right, e.visible), e.y + e.height);
    pen_.draw(*laid.layout, crisp(x), crisp(y), ink);
    pen_.unclip();
}

// Merged areas are painted over the cells they cover, after all the rows of their sheet.
void Painter::merges(uint32_t sheetIndex) {
    const Sheet& sheet = book_.sheets[sheetIndex];
    const GridSpan span = spans_[sheetIndex];
    if (sheet.merges.empty() || !span.end) return;
    const Frame& frame = layout_.frames[sheetIndex];
    const auto lines = layout_.lines.begin();
    const auto lastRow = [](const Line& line) { return line.kind == Line::Kind::gap ? line.row + line.index - 1 : line.row; };
    const auto before = [&](const Line& line, uint32_t row) { return lastRow(line) < row; };
    const size_t shown = window_.first + window_.visible + 1;
    const Format none{};
    for (const Merge& merge : sheet.merges) {
        if (merge.row2 < merge.row1 || merge.column2 < merge.column1 || merge.row2 >= maxSheetRow) continue;
        const auto first = std::lower_bound(lines + static_cast<std::ptrdiff_t>(span.begin),
                                            lines + static_cast<std::ptrdiff_t>(span.end), merge.row1, before);
        if (first == lines + static_cast<std::ptrdiff_t>(span.end) || first->kind == Line::Kind::gap ||
            first->row != merge.row1)
            continue;
        const auto after = std::lower_bound(first, lines + static_cast<std::ptrdiff_t>(span.end), merge.row2 + 1, before);
        const size_t from = static_cast<size_t>(first - lines), to = static_cast<size_t>(after - lines);
        if (to <= window_.first || from >= shown) continue;

        const auto left = std::lower_bound(frame.columns.begin(), frame.columns.end(), merge.column1,
                                           [](const ColumnBox& box, uint32_t column) { return box.number < column; });
        if (left == frame.columns.end() || left->number > merge.column2) continue;
        auto right = std::upper_bound(left, frame.columns.end(), merge.column2,
                                      [](uint32_t column, const ColumnBox& box) { return column < box.number; });
        --right;
        const int x0 = frame.gutter + left->x, x1 = frame.gutter + right->x + right->full;
        const int visible = frame.gutter + right->x + right->width;
        const int y0 = yOf(from), y1 = yOf(to);

        const Cell* corner = find(sheet, merge.row1, merge.column1);
        const Cell* end = find(sheet, merge.row2, merge.column2);
        const Format& format = corner ? book_.format(corner->style) : none;
        const auto fill = fillOf(format);
        pen_.rect(F(x0), F(y0), F(visible), F(y1), fill ? *fill : pal_.page);
        if (!fill && sheet.gridlines) {
            pen_.rect(F(x0), F(y1 - 1), F(visible), F(y1), pal_.grid);
            if (visible == x1) pen_.rect(F(x1 - 1), F(y0), F(x1), F(y1), pal_.grid);
        }
        const Border* own = format.border < book_.borders.size() ? &book_.borders[format.border] : nullptr;
        const Format& lastFormat = end ? book_.format(end->style) : format;
        const Border* opposite = lastFormat.border < book_.borders.size() ? &book_.borders[lastFormat.border] : own;
        Border outline;
        if (own) outline.left = own->left, outline.top = own->top;
        if (opposite) outline.right = opposite->right, outline.bottom = opposite->bottom;
        edges(outline, x0, x1, y0, y1, visible < x1);
        if (corner && corner->kind != Kind::blank) {
            Extent extent;
            extent.x0 = extent.leftMost = F(x0);
            extent.x1 = extent.rightMost = F(x1);
            extent.y = F(y0);
            extent.height = F(y1 - y0);
            extent.visible = F(visible);
            text(sheet, *corner, extent);
        }
    }
}
}

PreviewPage paintPage(const Document& doc, const Workbook& book, UINT width, UINT height, float scale, size_t first) {
    const Layout layout = layoutOf(book, static_cast<int>(width), static_cast<int>(height), scale);
    const Window window = windowAt(layout, first);
    Canvas canvas(width, height);
    Painter(doc, book, layout, canvas).page(window);
    const size_t total = layout.lines.size();
    return PreviewPage{canvas.finish(), window.first, window.visible, total > window.visible ? total : 0};
}

Bitmap paintCard(const Document& doc, const Workbook& book, UINT side) {
    Canvas canvas(side);
    Pen pen(canvas);
    const Palette pal = paletteOf(lightTheme());
    const float edge = static_cast<float>(side);
    pen.rect(0, 0, edge, edge, pal.page);

    const Sheet* sheet = nullptr;
    for (const Sheet& candidate : book.sheets)
        if (!candidate.hidden && candidate.part == Part::worksheet && !candidate.failed && !candidate.used.empty()) {
            sheet = &candidate;
            break;
        }

    // The real proportions of the sheet, shrunk so that a handful of columns and a dozen rows are visible: the frame
    // (headers and row numbers) at `f`, the cells smaller at `z`, so that more of the sheet shows.
    const float f = std::max(edge / 256.f * .85f, .2f), z = std::max(f * .75f, .15f);
    const int gutterWidth = std::max(4, whole(26 * f)), headerHeight = std::max(3, whole(15 * f));
    const int limit = static_cast<int>(side);
    const bool showLabels = headerHeight >= 12;

    struct Column {
        uint32_t number;
        int x0, x1;
    };
    std::vector<Column> columns;
    if (sheet) {
        int x = gutterWidth;
        for (uint32_t c = sheet->used.column1; c <= std::min(sheet->used.column2, maxSheetColumn) && x < limit && columns.size() < 64; ++c) {
            bool hidden = false;
            const float chars = columnChars(*sheet, c, hidden);
            if (hidden) continue;
            const int width = std::max(8, whole(chars * 7 * z));
            columns.push_back({c, x, x + width});
            x += width;
        }
    }

    // Rows, top to bottom; long runs of missing rows shrink to two blank ones.
    struct Strip {
        uint32_t number;
        const Row* data;
        int y0, y1;
    };
    std::vector<Strip> lines;
    if (sheet) {
        int y = headerHeight;
        uint32_t next = sheet->used.row1;
        const auto height = [&](float points) {
            return std::max(4, whole((points > 0 ? points : sheet->defaultRow > 0 ? sheet->defaultRow : 15.f) * 4.f / 3.f * z));
        };
        const auto add = [&](uint32_t number, const Row* data) {
            const int h = height(data ? data->height : 0);
            lines.push_back({number, data, y, y + h});
            y += h;
        };
        for (const Row& data : sheet->rows) {
            if (y >= limit || lines.size() >= 64) break;
            if (data.number < next || data.hidden) continue;
            for (uint32_t blanks = 0; next < data.number && blanks < 2 && y < limit; ++next, ++blanks) add(next, nullptr);
            next = data.number;
            add(data.number, &data);
            ++next;
        }
    }
    const int fillerHeight = std::max(4, whole(20 * z));
    for (int y = lines.empty() ? headerHeight : lines.back().y1; y < limit; y += fillerHeight)
        lines.push_back({0, nullptr, y, y + fillerHeight});

    // Grid, then fills, then the bars that stand for text.
    const uint32_t rule = pal.rule;
    pen.rect(0, 0, edge, F(headerHeight), pal.panel);
    pen.rect(0, 0, F(gutterWidth), edge, pal.panel);
    for (const Strip& line : lines) pen.rect(0, F(line.y1 - 1), edge, F(line.y1), pal.grid);
    for (const Column& column : columns) pen.rect(F(column.x1 - 1), 0, F(column.x1), edge, pal.grid);
    if (columns.empty()) {
        const int step = std::max(8, whole(64 * z));
        for (int x = gutterWidth + step; x < limit; x += step) pen.rect(F(x - 1), 0, F(x), edge, pal.grid);
    }
    pen.rect(0, F(headerHeight - 1), edge, F(headerHeight), rule);
    pen.rect(F(gutterWidth - 1), 0, F(gutterWidth), edge, rule);

    if (sheet && !lines.empty() && lines.front().data) {
        // A first row of bold cells without fills is a table header; tint it the way a table style would.
        size_t bold = 0, cells = 0;
        bool filled = false;
        for (const Cell& cell : lines.front().data->cells) {
            const Format& format = book.format(cell.style);
            if (cell.kind != Kind::blank) ++cells, bold += book.font(format.font).bold ? 1 : 0;
            if (format.fill < book.fills.size() && book.fills[format.fill]) filled = true;
        }
        if (!filled && cells >= 2 && bold * 2 >= cells) {
            const Strip& line = lines.front();
            pen.rect(F(gutterWidth), F(line.y0), edge, F(line.y1 - 1), pal.tint);
            pen.rect(F(gutterWidth), F(line.y1 - 1), edge, F(line.y1), mix(pal.green, pal.page, .55));
        }
    }

    const float pad = std::max(2.f, 4 * z), charWidth = std::max(2.f, 5.2f * z);
    for (const Strip& line : lines) {
        if (!line.data) continue;
        for (const Column& column : columns) {
            const auto at = std::lower_bound(line.data->cells.begin(), line.data->cells.end(), column.number,
                                             [](const Cell& cell, uint32_t number) { return cell.column < number; });
            if (at == line.data->cells.end() || at->column != column.number) continue;
            const Format& format = book.format(at->style);
            std::optional<uint32_t> fill;
            if (format.fill < book.fills.size()) fill = book.fills[format.fill];
            if (fill && !pal.light && *fill == 0xffffff) fill.reset();
            if (fill) pen.rect(F(column.x0), F(line.y0), F(column.x1), F(line.y1), *fill);
            if (at->kind == Kind::blank) continue;
            const Shown shown = shownOf(book, *sheet, *at, doc.language);
            const size_t length = std::min<size_t>(shown.text.size(), 40);
            if (!length) continue;
            const Font& font = book.font(format.font);
            const uint32_t background = fill ? *fill : pal.page;
            const uint32_t ink = readable(shown.color ? *shown.color : font.color ? *font.color : pal.text, background);
            const uint32_t bar = mix(ink, background, font.bold ? .2 : .45);
            // The thickness follows the font, not the row, so that a tall row does not get a fat bar.
            const float barHeight = std::clamp(font.size * 4.f / 3.f * z * .41f, 2.f, std::max(2.f, F(line.y1 - line.y0) - 3.f));
            const float room = F(column.x1 - column.x0) - 2 * pad;
            if (room < 2) continue;
            const float width = std::clamp(static_cast<float>(length) * charWidth * std::clamp(font.size / 11.f, .5f, 3.f), 3.f, room);
            const bool right = format.horizontal == Horizontal::right ||
                               (format.horizontal == Horizontal::general && shown.align == Align::right);
            const bool centre = format.horizontal == Horizontal::center ||
                                (format.horizontal == Horizontal::general && shown.align == Align::center);
            const float x = right ? F(column.x1) - pad - width
                                  : centre ? (F(column.x0) + F(column.x1) - width) / 2 : F(column.x0) + pad;
            const float y = (F(line.y0) + F(line.y1) - 1 - barHeight) / 2;
            pen.rounded(x, y, x + width, y + barHeight, barHeight / 2, bar);
        }
    }
    if (showLabels) {
        Face face;
        face.px = F(headerHeight) * .62f;
        for (const Column& column : columns)
            pen.label(columnName(column.number), D2D1::RectF(F(column.x0), 0, F(column.x1), F(headerHeight - 1)), face,
                      pal.muted, Align::center);
        for (const Strip& line : lines)
            if (line.number)
                pen.label(std::to_wstring(line.number),
                          D2D1::RectF(0, F(line.y0), F(gutterWidth) - 3 * f, F(line.y1 - 1)), face, pal.muted, Align::right);
    }

    // A hairline frame so that the card reads as a sheet of paper on any background.
    pen.rect(0, 0, edge, 1, rule);
    pen.rect(0, edge - 1, edge, edge, rule);
    pen.rect(0, 0, 1, edge, rule);
    pen.rect(edge - 1, 0, edge, edge, rule);
    return canvas.finish();
}
}
