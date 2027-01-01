#include "txt_page.h"

namespace eve::txt {
Sheet::Sheet(UINT side, bool preview, Language lang)
    : canvas(side), light(lightTheme()), edge(static_cast<float>(side)),
      font(preview ? std::clamp(edge / 38, 10.f, 19.f) : std::max(5.f, edge / 15)),
      step(font * 1.42f), margin(font * .45f), head(step * 1.3f), language(lang),
      print(canvas, font, light, lang) {
    canvas.fill({0, 0, edge, edge}, background());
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
    Sheet sheet(side, preview, doc.language);
    const float edge = sheet.edge, step = sheet.step, margin = sheet.margin, font = sheet.font;
    float top = margin;
    if (preview && model.truncated) top = sheet.banner(doc.language.text(L"First 2 MiB shown")) + margin * .6f;
    const float bottom = preview ? edge : edge - step;
    const size_t total = model.lines.size(), capacity = sheet.rows(top, bottom, preview);
    first = preview ? std::min(first, total > capacity ? total - capacity : 0) : 0;
    const size_t count = std::min(capacity, total - first);
    const float gutter = preview ? font * std::max(2.8f, .85f + .55f * static_cast<float>(digitsOf(total))) : font * 1.9f;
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
            sheet.print.draw(std::to_wstring(index + 1), margin, y, gutter - margin - font * .5f, step,
                             Typesetter::faint, {}, true);
        else
            sheet.print.draw(std::to_wstring(index + 1), margin, y, gutter - margin, step, Typesetter::faint);
        sheet.print.draw(shown.view, gutter, y, edge - gutter - margin, step, Typesetter::plain, spans);
    }
    if (!preview) sheet.print.extension_badge(doc.extension, edge, bottom, font, step, margin);
    return PreviewPage{sheet.canvas.finish(), first, count, total > count ? total : 0};
}

Result<PreviewPage> tablePage(const Document& doc, const Model& model, UINT side, size_t first, bool preview) {
    Sheet sheet(side, preview, doc.language);
    const float edge = sheet.edge, step = sheet.step, margin = sheet.margin, font = sheet.font;
    float top = margin;
    if (preview && model.truncated) top = sheet.banner(doc.language.text(L"First 2 MiB shown")) + margin * .6f;
    const float bottom = preview ? edge : edge - step;
    const size_t total = model.lines.size(), rows = sheet.rows(top, bottom, preview);
    const bool scrolls = preview && total > rows && rows > 1;
    const size_t capacity = scrolls ? rows - 1 : std::min(rows, total);
    first = scrolls ? std::min(first, total - capacity) : 0;
    const size_t start = scrolls ? std::max<size_t>(first, 1) : 0;
    const size_t columns = std::max<size_t>(1, std::min<size_t>(model.table.columns, preview ? 4 : 3));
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
            sheet.print.draw(value, x + margin, y, width - margin, step,
                             index == 0 ? Typesetter::keyword : Typesetter::plain);
        }
    }
    if (!preview) sheet.print.extension_badge(doc.extension, edge, bottom, font, step, margin);
    return PreviewPage{sheet.canvas.finish(), first, capacity, scrolls ? total : 0};
}
}
