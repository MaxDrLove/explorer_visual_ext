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
