#include "asset_palette.h"
#include "graphics.h"
#include "typesetter.h"
#include <cmath>

namespace eve::asset {
namespace {
size_t ceilDiv(size_t a, size_t b) noexcept { return b ? (a + b - 1) / b : 0; }

std::wstring formatLabel(Format format, Language language) {
    switch (format) {
    case Format::gpl: return std::wstring(language.text(L"GIMP palette"));
    case Format::aco: return std::wstring(language.text(L"Photoshop swatches"));
    default: return std::wstring(language.text(L"Adobe Swatch Exchange"));
    }
}
std::wstring formatCode(Format format) {
    switch (format) {
    case Format::gpl: return L"GPL";
    case Format::aco: return L"ACO";
    default: return L"ASE";
    }
}
std::wstring countText(const Palette& palette, Language language) {
    const size_t n = palette.swatches.size();
    return std::format(L"{}{} {}", n, palette.truncated ? L"+" : L"", language.text(n == 1 ? L"colour" : L"colours"));
}
std::wstring groupText(const Palette& palette, Language language) {
    const size_t n = palette.groups.size();
    return std::format(L"{} {}", n, language.text(n == 1 ? L"group" : L"groups"));
}
std::wstring modelText(const Palette& palette, Language language) {
    constexpr std::array<std::wstring_view, 6> names{L"RGB", L"HSB", L"CMYK", L"Lab", L"Grayscale", L"Named colours"};
    std::wstring text;
    for (size_t i = 0; i < names.size(); ++i)
        if (palette.models & (1u << i)) text += (text.empty() ? L"" : L", ") + std::wstring(language.text(names[i]));
    return text;
}
std::wstring hexText(const Swatch& swatch) {
    return swatch.resolved ? std::format(L"#{:06X}", swatch.rgb) : std::wstring(L"\u2014");
}

// A swatch whose colour is not stored (Pantone and other named systems) is drawn as hatched grey.
void paint(Canvas& canvas, const Swatch& swatch, D2D1_RECT_F box, float radius) {
    canvas.brush->SetColor(D2D1::ColorF(swatch.resolved ? swatch.rgb : 0x9aa4af));
    canvas.target->FillRoundedRectangle(D2D1::RoundedRect(box, radius, radius), canvas.brush.get());
    if (swatch.resolved) return;
    const float width = box.right - box.left, height = box.bottom - box.top, spacing = std::max(3.f, height / 5);
    const float inset = radius * .4f;
    canvas.target->PushAxisAlignedClip(D2D1::RectF(box.left + inset, box.top + inset, box.right - inset, box.bottom - inset),
                                       D2D1_ANTIALIAS_MODE_ALIASED);
    canvas.brush->SetColor(D2D1::ColorF(0x6e7883));
    for (float x = box.left - height; x < box.right; x += spacing)
        canvas.target->DrawLine({x, box.bottom}, {x + height, box.top}, canvas.brush.get(), std::max(1.f, width / 64));
    canvas.target->PopAxisAlignedClip();
}

template<class Draw>
auto guarded(const char* what, Draw&& draw) -> decltype(draw()) try {
    return draw();
} catch (const wil::ResultException& e) {
    return fail(what, e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory while drawing", E_OUTOFMEMORY);
}

struct Row {
    size_t begin{}, count{};
    uint32_t group{};
    bool title{};
};
}

ThumbLayout thumbnailLayout(size_t count, size_t columnsHint, UINT side) noexcept {
    ThumbLayout layout;
    if (!count || !side) return layout;
    const size_t limit = std::clamp<size_t>(side / 16, 2, 24);
    const size_t shown = std::min(count, limit * limit);
    size_t columns = static_cast<size_t>(std::ceil(std::sqrt(static_cast<double>(shown))));
    size_t rows = ceilDiv(shown, columns);
    // A GIMP "Columns:" hint is honoured while the grid stays roughly square.
    if (columnsHint >= 2 && columnsHint <= limit) {
        const size_t c = std::min(columnsHint, shown), r = ceilDiv(shown, c);
        if (r <= limit && std::max(c, r) <= 2 * std::min(c, r)) {
            columns = c;
            rows = r;
        }
    }
    const float edge = static_cast<float>(side), width = edge / static_cast<float>(columns),
                height = edge / static_cast<float>(rows), ratio = width / height;
    layout.columns = columns;
    layout.rows = rows;
    layout.shown = shown;
    if (ratio >= .8f && ratio <= 1.25f) {
        layout.cellWidth = width;
        layout.cellHeight = height;
    } else {
        layout.cellWidth = layout.cellHeight = std::min(width, height);
        layout.left = (edge - layout.cellWidth * static_cast<float>(columns)) / 2;
        layout.top = (edge - layout.cellHeight * static_cast<float>(rows)) / 2;
    }
    return layout;
}

size_t previewColumns(size_t count, size_t columnsHint, size_t limit) noexcept {
    if (!count || !limit) return 1;
    if (columnsHint >= 2 && columnsHint <= limit) return std::min(columnsHint, count);
    return ceilDiv(count, ceilDiv(count, limit));
}

Result<Bitmap> paletteThumbnail(const Palette& palette, const Document& doc, UINT side) {
    return guarded("Cannot draw the palette", [&]() -> Result<Bitmap> {
        Canvas canvas(side);
        const auto layout = thumbnailLayout(palette.swatches.size(), palette.columns, side);
        const auto edge = static_cast<float>(side);
        if (!layout.shown) {
            // Nothing to show: an empty frame instead of a blank tile.
            const float margin = edge * .18f;
            canvas.brush->SetColor(D2D1::ColorF(0x9aa7b8));
            canvas.target->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(margin, margin, edge - margin, edge - margin),
                                                                  edge * .06f, edge * .06f),
                                                canvas.brush.get(), std::max(1.f, edge / 40));
        }
        const float cell = std::min(layout.cellWidth, layout.cellHeight);
        const float gap = cell < 8 ? 0.f : std::max(1.f, std::round(cell * .06f)), radius = cell >= 12 ? cell * .12f : 0.f;
        const float before = std::floor(gap / 2), after = gap - before;
        for (size_t i = 0; i < layout.shown; ++i) {
            const auto column = static_cast<float>(i % layout.columns), row = static_cast<float>(i / layout.columns);
            const D2D1_RECT_F box{std::round(layout.left + column * layout.cellWidth) + before,
                                  std::round(layout.top + row * layout.cellHeight) + before,
                                  std::round(layout.left + (column + 1) * layout.cellWidth) - after,
                                  std::round(layout.top + (row + 1) * layout.cellHeight) - after};
            paint(canvas, palette.swatches[i], box, radius);
        }
        auto bitmap = canvas.finish();
        stampBadge(bitmap, doc);
        return bitmap;
    });
}

Result<PreviewPage> palettePage(const Palette& palette, const Document& doc, UINT side, size_t first) {
    return guarded("Cannot draw the palette", [&]() -> Result<PreviewPage> {
        const auto language = doc.language;
        Canvas canvas(side);
        const bool light = lightTheme();
        const auto edge = static_cast<float>(side);
        const float font = std::clamp(edge / 38, 10.f, 19.f), step = font * 1.42f, margin = std::max(font * .8f, edge * .03f),
                    gap = font * .5f, contentWidth = edge - margin * 2;
        const UINT background = light ? 0xf7f9fc : 0x151d29, band = light ? 0xdceaff : 0x273956,
                   rule = light ? 0xc5d2e1 : 0x3b4d62;
        Typesetter ui(canvas, font, light, language);
        canvas.fill({0, 0, edge, edge}, background);

        const float head = step * 1.6f, chipTop = (head - step) / 2;
        canvas.fill({0, 0, edge, head}, band);
        const auto label = iconLabel(doc.extension);
        const float chip = font * (.66f * static_cast<float>(label.size()) + 1.3f);
        canvas.fill({margin, chipTop, margin + chip, chipTop + step}, iconColor(doc.handler->name(), doc.extension));
        ui.draw(label, margin + font * .65f, chipTop, chip, step, Typesetter::badge);
        std::wstring detail = countText(palette, language);
        if (!palette.groups.empty()) detail += L" | " + groupText(palette, language);
        const float titleX = margin * 2 + chip, detailWidth = std::min(contentWidth * .5f, font * .62f * static_cast<float>(detail.size()));
        ui.draw(palette.name.empty() ? formatLabel(palette.format, language) : palette.name, titleX, chipTop,
                edge - margin - titleX - detailWidth - gap, step, Typesetter::heading, {}, false, true);
        ui.draw(detail, edge - margin - detailWidth, chipTop, detailWidth, step, Typesetter::faint, {}, true, true);

        const float top = head + margin * .7f, bottom = edge - margin * .6f, available = bottom - top;
        const auto& swatches = palette.swatches;
        if (swatches.empty()) {
            ui.draw(language.text(L"Empty palette"), margin, top, contentWidth, step, Typesetter::faint);
            return PreviewPage{canvas.finish(), 0, 0, 0};
        }

        const float minimumCell = font * 6.4f;
        const auto limit = static_cast<size_t>(std::max(1.f, std::floor((contentWidth + gap) / (minimumCell + gap))));
        const size_t columns = previewColumns(swatches.size(), palette.columns, limit);
        const float cellWidth = std::min((contentWidth - static_cast<float>(columns - 1) * gap) / static_cast<float>(columns),
                                         minimumCell * 2);
        const float swatchHeight = std::clamp(cellWidth * .56f, font * 1.8f, font * 7.f);
        const bool named = std::ranges::any_of(swatches, [](const Swatch& s) { return !s.name.empty(); });
        const float textGap = font * .2f, cellHeight = swatchHeight + textGap + step * (named ? 2.f : 1.f);
        const float titleHeight = step * 1.5f;

        std::vector<Row> rows;
        uint32_t previous = 0;
        for (size_t i = 0; i < swatches.size();) {
            const uint32_t group = swatches[i].group;
            if (group && group != previous) rows.push_back({i, 0, group, true});
            previous = group;
            size_t n = 1;
            while (n < columns && i + n < swatches.size() && swatches[i + n].group == group) ++n;
            rows.push_back({i, n, group, false});
            i += n;
        }
        const auto height = [&](const Row& row) { return row.title ? titleHeight : cellHeight + gap; };
        float everything = 0;
        for (const auto& row : rows) everything += height(row);
        const bool scrolls = everything > available;
        // A scrolling page keeps its last line for the "more colours" hint.
        const float room = scrolls ? available - step : available;
        size_t lastFirst = rows.size();
        for (float used = 0; lastFirst > 0 && used + height(rows[lastFirst - 1]) <= room;) used += height(rows[--lastFirst]);
        lastFirst = std::min(lastFirst, rows.size() - 1);
        const size_t base = scrolls ? std::min(first, lastFirst) : 0;

        float y = top;
        size_t visible = 0, shownThrough = 0;
        for (size_t r = base; r < rows.size(); ++r) {
            const auto& row = rows[r];
            const float h = height(row);
            if (visible && y + h > top + room + .5f) break;
            // A group title is never left alone at the bottom of a page.
            if (row.title && visible && r + 1 < rows.size() && y + h + height(rows[r + 1]) > top + room + .5f) break;
            shownThrough = row.begin + row.count;
            if (row.title) {
                const auto index = row.group - 1;
                if (index < palette.groups.size())
                    ui.draw(palette.groups[index], margin, y, contentWidth, step, Typesetter::heading, {}, false, true);
                canvas.fill({margin, y + step * 1.2f, margin + contentWidth, y + step * 1.2f + 1}, rule);
            } else {
                for (size_t c = 0; c < row.count; ++c) {
                    const auto& swatch = swatches[row.begin + c];
                    const float x = margin + static_cast<float>(c) * (cellWidth + gap);
                    const D2D1_RECT_F box{x, y, x + cellWidth, y + swatchHeight};
                    paint(canvas, swatch, box, std::min(font * .3f, cellWidth * .08f));
                    canvas.brush->SetColor(D2D1::ColorF(rule));
                    canvas.target->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(box.left + .5f, box.top + .5f, box.right - .5f,
                                                                                      box.bottom - .5f),
                                                                          std::min(font * .3f, cellWidth * .08f),
                                                                          std::min(font * .3f, cellWidth * .08f)),
                                                        canvas.brush.get(), 1.f);
                    float textY = y + swatchHeight + textGap;
                    if (named) {
                        ui.draw(swatch.name, x, textY, cellWidth, step, Typesetter::plain, {}, false, true);
                        textY += step;
                    }
                    ui.draw(hexText(swatch), x, textY, cellWidth, step, Typesetter::faint, {}, false, true);
                }
            }
            y += h;
            ++visible;
        }
        if (const size_t hidden = swatches.size() - shownThrough; scrolls && hidden)
            ui.draw(std::format(L"\u2026 {} {}", hidden, language.text(L"more colours")), margin, y, contentWidth, step,
                    Typesetter::faint);
        return PreviewPage{canvas.finish(), base, visible, scrolls ? rows.size() : 0};
    });
}

std::wstring paletteSummary(const Palette& palette, Language language) {
    std::wstring text = palette.name;
    const auto part = [&](const std::wstring& next) { text += (text.empty() ? L"" : L" | ") + next; };
    part(countText(palette, language));
    if (!palette.groups.empty()) part(groupText(palette, language));
    part(formatCode(palette.format));
    return text;
}

Properties paletteProperties(const Palette& palette, Language language) {
    Properties properties{.comment = paletteSummary(palette, language), .columns = palette.columns};
    const auto add = [&](std::wstring_view label, std::wstring value) {
        if (!value.empty()) properties.details.emplace_back(std::wstring(language.text(label)), std::move(value));
    };
    add(L"Palette name", palette.name);
    add(L"Format", formatLabel(palette.format, language) + L" (" + formatCode(palette.format) + L")");
    add(L"Colours", std::format(L"{}{}", palette.swatches.size(), palette.truncated ? L"+" : L""));
    if (!palette.groups.empty()) add(L"Groups", std::to_wstring(palette.groups.size()));
    if (palette.columns) add(L"Columns", std::to_wstring(palette.columns));
    add(L"Colour spaces", modelText(palette, language));
    return properties;
}
}
