#include "txt_page.h"

namespace eve::txt {
namespace {
float scaleOf(const Viewport& page) noexcept { return std::clamp(page.dpi, 96u, 384u) / 96.f; }
}
// A preview uses small type (about 12 px, scaled with the DPI) on a white page; a thumbnail stays large enough to read.
Geometry geometryOf(Viewport page, bool preview) noexcept {
    const float edge = static_cast<float>(page.width), scale = scaleOf(page);
    const float font = preview ? std::clamp(edge / scale / 60, 11.f, 13.5f) * scale : std::max(5.f, edge / 15);
    const float step = font * (preview ? 1.5f : 1.42f);
    return {edge, static_cast<float>(page.height), font, step, font * (preview ? .8f : .45f), step * 1.3f};
}
float codeGutter(const Geometry& g, size_t lines, bool preview) noexcept {
    // Line numbers right-aligned in a pale gutter on a preview; a thumbnail keeps them inline and tight.
    if (!preview) return g.font * 1.9f;
    return g.margin + static_cast<float>(std::max<size_t>(digitsOf(lines), 3)) * g.advance() + g.font * 1.1f;
}
float codeTop(const Geometry& g, bool preview) noexcept { return preview ? g.margin * .8f : g.margin; }

Sheet::Sheet(Viewport page, bool preview, Language lang) : Sheet(page, geometryOf(page, preview), lang) {}
Sheet::Sheet(Viewport page, const Geometry& g, Language lang)
    : canvas(page.width, page.height), light(lightTheme()), edge(g.edge), height(g.height), font(g.font), step(g.step),
      margin(g.margin), head(g.head), language(lang), print(canvas, font, light, lang) {
    canvas.fill({0, 0, edge, height}, background());
}

void Sheet::strong(View text, float x, float y, float width, Typesetter::Ink ink, bool trim) {
    if (text.empty() || width <= 0) return;
    if (!bold) {
        THROW_IF_FAILED(print.factory->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_BOLD,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, font, language.locale().c_str(), bold.put()));
        THROW_IF_FAILED(bold->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
    }
    text = text.substr(0, columnLimit);
    wil::com_ptr<IDWriteTextLayout> layout;
    THROW_IF_FAILED(print.factory->CreateTextLayout(text.data(), static_cast<UINT>(text.size()), bold.get(), width,
                                                    step, layout.put()));
    if (trim) {
        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        THROW_IF_FAILED(layout->SetTrimming(&trimming, print.ellipsis.get()));
    }
    canvas.target->DrawTextLayout({x, y}, layout.get(), print.inks[ink].get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

size_t Sheet::rows(float top, float bottom, bool preview) const noexcept {
    const float fit = (bottom - top) / step;
    return static_cast<size_t>(std::max(1.f, preview ? std::floor(fit) : std::ceil(fit)));
}

float Sheet::banner(View text) {
    strip(0, head, header());
    print.draw(text, margin, (head - step) / 2, edge - margin * 2, step, Typesetter::plain, {}, false, true);
    return head;
}

size_t digitsOf(size_t value) noexcept {
    size_t digits = 1;
    while (value >= 10) { value /= 10; ++digits; }
    return digits;
}

size_t spanAllowance(size_t rows) noexcept {
    constexpr size_t perPage = 256;
    return std::clamp<size_t>(perPage / std::max<size_t>(rows, 1), 8, 64);
}

size_t cellsOf(char32_t c) noexcept {
    if (c < 0x300) return 1;
    struct Range {
        char32_t first, last;
    };
    static constexpr Range none[]{{0x300, 0x36f},     {0x483, 0x489},     {0x591, 0x5bd},   {0x610, 0x61a},
                                  {0x64b, 0x65f},     {0x1ab0, 0x1aff},   {0x1dc0, 0x1dff}, {0x200b, 0x200f},
                                  {0x2060, 0x2064},   {0x20d0, 0x20ff},   {0xfe00, 0xfe0f}, {0xfe20, 0xfe2f},
                                  {0xfeff, 0xfeff},   {0x1f3fb, 0x1f3ff}, {0xe0100, 0xe01ef}};
    static constexpr Range wide[]{{0x1100, 0x115f},   {0x2e80, 0x303e},   {0x3041, 0x33ff},   {0x3400, 0x4dbf},
                                  {0x4e00, 0x9fff},   {0xa000, 0xa4cf},   {0xac00, 0xd7a3},   {0xf900, 0xfaff},
                                  {0xfe30, 0xfe6f},   {0xff00, 0xff60},   {0xffe0, 0xffe6},   {0x1f300, 0x1f64f},
                                  {0x1f680, 0x1f6ff}, {0x1f900, 0x1faff}, {0x20000, 0x3fffd}};
    const auto within = [c](const Range& r) { return c >= r.first && c <= r.last; };
    if (std::ranges::any_of(none, within)) return 0;
    return std::ranges::any_of(wide, within) ? 2 : 1;
}

namespace {
// The indent continuation rows keep: the indent of the line, and the width of the list marker that opens it.
size_t hangOf(View text) {
    const auto n = text.size();
    size_t indent = 0;
    while (indent < n && text[indent] == L' ') ++indent;
    size_t marker = indent;
    if (indent + 1 < n && text[indent + 1] == L' ' && View(L"-*+\u2022").contains(text[indent])) {
        marker = indent + 2;
    } else {
        size_t k = indent;
        while (k < n && k - indent < 3 && text[k] >= L'0' && text[k] <= L'9') ++k;
        if (k > indent && k + 1 < n && (text[k] == L'.' || text[k] == L')') && text[k + 1] == L' ') marker = k + 2;
    }
    while (marker > indent && marker < n && text[marker] == L' ') ++marker;
    return marker;
}
// The code point at `at` and the UTF-16 units it takes.
std::pair<char32_t, size_t> pointAt(View text, size_t at) noexcept {
    const wchar_t c = text[at];
    if ((c & 0xfc00) == 0xd800 && at + 1 < text.size() && (text[at + 1] & 0xfc00) == 0xdc00) {
        const auto high = static_cast<char32_t>(c - 0xd800), low = static_cast<char32_t>(text[at + 1] - 0xdc00);
        return {0x10000 + (high << 10) + low, 2};
    }
    return {c, 1};
}
}

Wrapped wrapRows(View text, size_t width, size_t maxRows) {
    constexpr View separators = L"-/\\,;";
    Wrapped out;
    width = std::max<size_t>(width, 1);
    maxRows = std::max<size_t>(maxRows, 1);
    const size_t n = text.size(), hang = std::min(std::max<size_t>(hangOf(text), 2), width / 2);
    size_t pos = 0;
    for (;;) {
        const size_t room = out.rows.empty() ? width : width - hang;
        size_t cells = 0, at = pos, soft = 0;   // soft: where the row may end, 0 while there is no such place
        while (at < n) {
            if (text[at] == L' ' && at > pos) soft = at;
            const auto [point, units] = pointAt(text, at);
            const size_t w = cellsOf(point);
            if (cells + w > room && at > pos) break;
            cells += w;
            const bool separator = separators.contains(text[at]);
            at += units;
            if (separator && at < n) soft = at;
        }
        const size_t end = at >= n ? n : soft > pos ? soft : at;
        size_t stop = end;
        while (stop > pos && text[stop - 1] == L' ') --stop;
        size_t used = 0;
        for (size_t k = pos; k < stop;) {
            const auto [point, units] = pointAt(text, k);
            used += cellsOf(point);
            k += units;
        }
        out.rows.push_back({static_cast<uint32_t>(pos), static_cast<uint32_t>(stop),
                            static_cast<uint32_t>(out.rows.empty() ? 0 : hang), static_cast<uint32_t>(used)});
        pos = end;
        while (pos < n && text[pos] == L' ') ++pos;
        if (pos >= n) break;
        if (out.rows.size() == maxRows) {
            out.more = true;
            break;
        }
    }
    return out;
}

namespace {
// One line of the file laid out in rows of a wrapped page.
struct Laid {
    Shown shown;
    Wrapped plan;
    bool cut{};   // the line goes on beyond its last row, which then ends with an ellipsis
};
void lay(View raw, std::vector<syntax::Span>& spans, Laid& out, size_t width, size_t maxRows, size_t limit) {
    show(raw, spans, out.shown, limit);
    out.plan = wrapRows(out.shown.view, width, maxRows);
    out.cut = out.plan.more || raw.size() > limit;
    if (out.cut) out.plan = wrapRows(out.shown.view, std::max<size_t>(width, 2) - 1, maxRows);   // room for the ellipsis
}
struct Wrap {
    size_t first, visible;   // the first line of the page, and how many lines it shows completely
};
// The page of a format that wraps: a line takes several rows, and only the first one carries its number. `first`
// and the result count lines of the file, like the scroll bar does.
Wrap drawWrapped(const Model& model, Sheet& sheet, const Geometry& g, size_t first, float top, float gutter,
                 float numbers, size_t capacity, bool preview) {
    const size_t total = model.lines.size();
    if (total == 0) return {0, 0};
    const float advance = g.advance();
    const auto cells = static_cast<size_t>(std::max(0.f, (g.edge - gutter - g.margin) / advance));
    const size_t width = std::clamp<size_t>(cells, 1, columnLimit);
    const size_t maxRows = std::min<size_t>(capacity, 50);   // a line always fits on a page
    const size_t limit = std::min<size_t>(4096, maxRows * width);
    std::vector<syntax::Span> spans;
    Laid laid;
    const auto rowsOf = [&](size_t index) {
        spans.clear();
        lay(model.line(index), spans, laid, width, maxRows, limit);
        return laid.plan.rows.size();
    };
    first = preview ? std::min(first, total - 1) : 0;
    if (preview) {   // the last page reaches down to the bottom of the pane
        size_t used = 0;
        for (size_t at = first; at < total && used <= capacity; ++at) used += rowsOf(at);
        if (used <= capacity)
            while (first > 0) {
                const size_t rows = rowsOf(first - 1);
                if (used + rows > capacity) break;
                used += rows;
                --first;
            }
    }
    auto lexer = model.lexerBefore(first);
    const size_t allowance = spanAllowance(capacity);
    std::vector<syntax::Span> shownSpans;
    size_t used = 0, visible = 0;
    for (size_t index = first; index < total && used < capacity; ++index) {
        const View raw = model.line(index);
        spans.clear();
        lexer.line(raw, model.line(index + 1), spans);
        lay(raw, spans, laid, width, maxRows, limit);
        const float y = top + static_cast<float>(used) * g.step;
        const auto label = std::to_wstring(index + 1);
        if (preview) sheet.print.draw(label, g.margin, y, numbers, g.step, Typesetter::faint, {}, true);
        else sheet.print.draw(label, g.margin, y, gutter - g.margin, g.step, Typesetter::faint);
        const auto& rows = laid.plan.rows;
        for (size_t r = 0; r < rows.size() && used + r < capacity; ++r) {
            const Row& row = rows[r];
            const float x = gutter + static_cast<float>(row.indent) * advance, rowY = y + static_cast<float>(r) * g.step;
            shownSpans.clear();
            for (const auto& span : spans) {
                const uint32_t from = std::max(span.start, row.begin), to = std::min(span.start + span.length, row.end);
                if (from < to) shownSpans.push_back({from - row.begin, to - from, span.kind});
                if (shownSpans.size() == allowance) break;
            }
            sheet.print.draw(laid.shown.view.substr(row.begin, row.end - row.begin), x, rowY, g.edge - x - g.margin,
                             g.step, Typesetter::plain, shownSpans);
            if (laid.cut && r + 1 == rows.size())
                sheet.print.draw(L"\u2026", x + static_cast<float>(row.cells) * advance, rowY, advance * 2, g.step,
                                 Typesetter::faint);
        }
        used += rows.size();
        visible += used <= capacity;
    }
    return {first, visible};
}
}

Result<PreviewPage> codePage(const Document& doc, const Model& model, UINT side, size_t first, bool preview) {
    Sheet sheet(pageOf(doc, side, preview), preview, doc.language);
    const float edge = sheet.edge, step = sheet.step, margin = sheet.margin, font = sheet.font;
    const Geometry measures{edge, sheet.height, font, step, margin, sheet.head};
    const size_t total = model.lines.size();
    const float gutter = codeGutter(measures, total, preview);
    const float numbers = gutter - margin - font * 1.1f;
    if (preview) {
        sheet.canvas.fill({0, 0, gutter - font * .5f, sheet.height}, sheet.header());
        sheet.canvas.fill({gutter - font * .5f, 0, gutter - font * .5f + 1, sheet.height}, sheet.rule());
    }
    float top = codeTop(measures, preview);
    if (preview && model.truncated) top = sheet.banner(doc.language.text(L"First 2 MiB shown")) + margin * .6f;
    const float bottom = preview ? sheet.height : sheet.height - step;
    const size_t capacity = sheet.rows(top, bottom, preview);
    if (syntax::wraps(*model.grammar)) {
        const auto laid = drawWrapped(model, sheet, measures, first, top, gutter, numbers, capacity, preview);
        if (!preview) sheet.print.extension_badge(doc.extension, edge, bottom, font, step, margin);
        return PreviewPage{sheet.canvas.finish(), laid.first, laid.visible, total > laid.visible ? total : 0};
    }
    first = preview ? std::min(first, total > capacity ? total - capacity : 0) : 0;
    const size_t count = std::min(capacity, total - first);
    auto lexer = model.lexerBefore(first);
    const size_t allowance = spanAllowance(count);
    std::vector<syntax::Span> spans;
    Shown shown;
    for (size_t i = 0; i < count; ++i) {
        const float y = top + static_cast<float>(i) * step;
        const size_t index = first + i;
        const View raw = model.line(index);
        spans.clear();
        lexer.line(raw, model.line(index + 1), spans);
        if (spans.size() > allowance) spans.resize(allowance);
        show(raw, spans, shown);
        if (preview)
            sheet.print.draw(std::to_wstring(index + 1), margin, y, numbers, step, Typesetter::faint, {}, true);
        else
            sheet.print.draw(std::to_wstring(index + 1), margin, y, gutter - margin, step, Typesetter::faint);
        sheet.print.draw(shown.view, gutter, y, edge - gutter - margin, step, Typesetter::plain, spans);
    }
    if (!preview) sheet.print.extension_badge(doc.extension, edge, bottom, font, step, margin);
    return PreviewPage{sheet.canvas.finish(), first, count, total > count ? total : 0};
}

Result<PreviewPage> tablePage(const Document& doc, const Model& model, UINT side, size_t first, bool preview) {
    Sheet sheet(pageOf(doc, side, preview), preview, doc.language);
    const float edge = sheet.edge, step = sheet.step, margin = sheet.margin, font = sheet.font;
    float top = codeTop({edge, sheet.height, font, step, margin, sheet.head}, preview);
    if (preview && model.truncated) top = sheet.banner(doc.language.text(L"First 2 MiB shown")) + margin * .6f;
    const float bottom = preview ? sheet.height : sheet.height - step;
    const size_t total = model.lines.size(), rows = sheet.rows(top, bottom, preview);
    const bool scrolls = preview && total > rows && rows > 1;
    const size_t capacity = scrolls ? rows - 1 : std::min(rows, total);
    first = scrolls ? std::min(first, total - capacity) : 0;
    const size_t start = scrolls ? std::max<size_t>(first, 1) : 0;
    // A wide pane shows more columns: each one keeps about twelve characters of room.
    const size_t fit = preview ? std::clamp<size_t>(static_cast<size_t>(edge / (font * 12)), 2, 8) : 3;
    const size_t columns = std::max<size_t>(1, std::min<size_t>(model.table.columns, fit));
    const float width = edge / static_cast<float>(columns);
    const UINT rule = sheet.rule();
    for (size_t row = 0; row < capacity + scrolls; ++row) {
        const size_t index = scrolls && row == 0 ? 0 : scrolls ? start + row - 1 : row;
        const float y = top + static_cast<float>(row) * step;
        if (index == 0) sheet.strip(y, step, sheet.header());
        sheet.strip(y + step - 1, 1, rule);
        View line = model.line(index);
        for (size_t c = 0; c < columns; ++c) {
            const float x = static_cast<float>(c) * width;
            sheet.canvas.fill({x, y, x + 1, y + step}, rule);
            const auto value = cell(line, model.table.delimiter);
            if (index == 0)
                sheet.strong(value, x + margin, y, width - margin, Typesetter::plain, true);
            else
                sheet.print.draw(value, x + margin, y, width - margin, step, Typesetter::plain);
        }
    }
    if (!preview) sheet.print.extension_badge(doc.extension, edge, bottom, font, step, margin);
    return PreviewPage{sheet.canvas.finish(), first, capacity, scrolls ? total : 0};
}
}
