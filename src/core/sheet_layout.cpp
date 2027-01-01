#include "sheet_layout.h"
#include <cmath>

namespace eve::sheet {
namespace {
constexpr uint32_t gapRows = 50;          // a longer run of empty rows collapses into a single line
constexpr uint32_t fillerLimit = 512;     // empty columns that continue a narrow grid to the edge of the page
constexpr uint32_t columnSteps = 2048;    // columns examined per sheet

int digitsOf(uint32_t number) noexcept {
    int digits = 1;
    for (; number >= 10; number /= 10) ++digits;
    return digits;
}
float rowPoints(const Sheet& sheet) noexcept { return sheet.defaultRow > 0 ? sheet.defaultRow : 15.f; }

// Columns of [first, last] that are hidden, counted from the column spans (spans never overlap in a valid file).
uint32_t hiddenIn(const Sheet& sheet, uint32_t first, uint32_t last) noexcept {
    uint64_t hidden = 0;
    for (const ColumnSpan& span : sheet.columns) {
        if (!(span.hidden || (span.width >= 0 && span.width < .5f))) continue;
        const uint32_t from = std::max(span.first, first), to = std::min(span.last, last);
        if (from <= to) hidden += to - from + 1;
    }
    return static_cast<uint32_t>(std::min<uint64_t>(hidden, last - first + 1));
}

Frame frameOf(const Sheet& sheet, const Metrics& m, int pageWidth) {
    Frame frame;
    frame.gutter = m.gutterPad + m.digit * digitsOf(std::max(sheet.used.row2, 99u));
    const int room = std::max(1, pageWidth - frame.gutter);
    const uint32_t last = std::min(sheet.used.column2, maxSheetColumn);
    int x = 0;
    uint32_t column = sheet.used.column1, steps = 0;
    for (; column <= last && steps < columnSteps; ++column, ++steps) {
        bool hidden = false;
        const int width = m.width(columnChars(sheet, column, hidden));
        if (hidden) continue;
        if (x + width > room) {
            // The column that runs off the page is drawn cut at the edge, like a scrolled window of a spreadsheet.
            if (frame.columns.empty() || room - x >= m.px(12)) {
                frame.columns.push_back({column, x, room - x, width});
                x = room;
                ++column;
            }
            break;
        }
        frame.columns.push_back({column, x, width, width});
        x += width;
    }
    if (column <= last) {
        const uint32_t rest = last - column + 1;
        frame.more = rest - hiddenIn(sheet, column, last);
    } else {
        const int filler = m.width(columnDefault(sheet));
        for (uint32_t n = 0; x < room && column <= maxSheetColumn && n < fillerLimit; ++column, ++n) {
            const int width = std::min(filler, room - x);
            if (width < m.px(8)) break;
            frame.columns.push_back({column, x, width, filler, true});
            x += width;
        }
    }
    frame.width = frame.gutter + x;
    return frame;
}

void addSheet(Layout& layout, const Workbook& book, uint32_t index, bool last) {
    const Sheet& sheet = book.sheets[index];
    const Metrics& m = layout.metrics;
    const auto push = [&](Line::Kind kind, int height, Note note = Note::empty, uint32_t row = 0, uint32_t at = 0) {
        Line line;
        line.kind = kind;
        line.note = note;
        line.sheet = index;
        line.row = row;
        line.index = at;
        line.height = height;
        layout.lines.push_back(line);
    };
    push(Line::Kind::title, m.title);
    if (sheet.part != Part::worksheet) {
        push(Line::Kind::note, m.note, sheet.part == Part::chart ? Note::chart : Note::unsupported);
    } else if (sheet.failed) {
        push(Line::Kind::note, m.note, Note::unreadable);
    } else if (sheet.used.empty()) {
        push(Line::Kind::note, m.note, Note::empty);
    } else {
        layout.frames[index] = frameOf(sheet, m, layout.width);
        push(Line::Kind::header, m.header);
        const int blank = m.height(rowPoints(sheet));
        uint32_t previous = sheet.used.row1 - 1;
        for (uint32_t i = 0; i < sheet.rows.size(); ++i) {
            const Row& row = sheet.rows[i];
            if (row.number < sheet.used.row1) continue;
            if (row.number > sheet.used.row2) break;
            if (const uint32_t gap = row.number - previous - 1; gap > gapRows)
                push(Line::Kind::gap, m.gap, Note::empty, previous + 1, gap);
            else
                for (uint32_t r = previous + 1; r < row.number; ++r) push(Line::Kind::blank, blank, Note::empty, r);
            if (!row.hidden) push(Line::Kind::row, row.height > 0 ? m.height(row.height) : blank, Note::empty, row.number, i);
            previous = row.number;
        }
        if (sheet.truncated) push(Line::Kind::note, m.note, Note::truncated);
    }
    if (!last) push(Line::Kind::space, m.space);
}
}

Metrics::Metrics(float dpiScale) noexcept : scale(dpiScale) {
    tabs = px(30);
    title = px(34);
    header = px(22);
    note = px(26);
    gap = px(22);
    space = px(14);
    gutterPad = px(16);
    digit = px(6.5f);
}
int Metrics::px(float design) const noexcept { return std::max(1, static_cast<int>(std::lround(design * scale))); }
int Metrics::width(float chars) const noexcept {
    return std::max(1, static_cast<int>(std::lround(chars * 7 * zoom * scale)));
}
int Metrics::height(float points) const noexcept {
    return std::max(2, static_cast<int>(std::lround(points * 4 / 3 * zoom * scale)));
}

float columnDefault(const Sheet& sheet) noexcept { return sheet.defaultColumn >= 0 ? sheet.defaultColumn : 9.140625f; }
float columnChars(const Sheet& sheet, uint32_t column, bool& hidden) noexcept {
    float width = columnDefault(sheet);
    hidden = false;
    for (const ColumnSpan& span : sheet.columns) {
        if (column < span.first || column > span.last) continue;
        hidden = span.hidden;
        width = span.width >= 0 ? span.width : columnDefault(sheet);
        if (span.width >= 0 && span.width < .5f) hidden = true;
    }
    return width;
}

Layout layoutOf(const Workbook& book, int width, int height, float scale) {
    Layout layout(scale);
    layout.width = width;
    layout.height = height;
    layout.frames.resize(book.sheets.size());
    for (uint32_t i = 0; i < book.sheets.size(); ++i)
        if (!book.sheets[i].hidden) layout.tabs.push_back(i);
    for (size_t t = 0; t < layout.tabs.size(); ++t) addSheet(layout, book, layout.tabs[t], t + 1 == layout.tabs.size());
    layout.top.assign(layout.lines.size() + 1, 0);
    for (size_t i = 0; i < layout.lines.size(); ++i) layout.top[i + 1] = layout.top[i] + layout.lines[i].height;
    return layout;
}

Window windowAt(const Layout& layout, size_t first) {
    Window window;
    window.body = std::max(1, layout.height - layout.metrics.tabs);
    const size_t count = layout.lines.size();
    if (count == 0) return window;
    const auto extra = [&](size_t at) { return layout.lines[at].inGrid() ? layout.metrics.header : 0; };
    const auto fits = [&](size_t at) { return extra(at) + layout.extent(at, count) <= window.body; };
    size_t limit = count - 1;
    while (limit > 0 && fits(limit - 1)) --limit;
    window.first = std::min(first, limit);
    window.pinned = extra(window.first);
    int y = window.pinned;
    while (window.first + window.visible < count) {
        const int next = layout.lines[window.first + window.visible].height;
        if (y + next > window.body) break;
        y += next;
        ++window.visible;
    }
    window.visible = std::max<size_t>(window.visible, 1);
    return window;
}
}
