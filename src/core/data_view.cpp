#include "data_view.h"

namespace eve::data::view {
Line gap() { return {.kind = Line::Kind::gap}; }
Line heading(std::wstring text, std::wstring aside) {
    return {.kind = Line::Kind::heading, .text = std::move(text), .aside = std::move(aside)};
}
Line note(std::wstring text, Ink ink, uint8_t indent, std::wstring aside, Ink asideInk) {
    return {.kind = Line::Kind::text, .text = std::move(text), .aside = std::move(aside), .ink = ink,
            .asideInk = asideInk, .indent = indent};
}

void paragraph(std::vector<Line>& out, std::wstring_view text, size_t chars, Ink ink, uint8_t indent, size_t limit) {
    const size_t room = chars > size_t{2} * indent + 4 ? chars - size_t{2} * indent : 4;
    size_t lines = 0;
    while (!text.empty() && lines < limit) {
        size_t take = std::min(room, text.size());
        if (take < text.size()) {
            const auto space = text.substr(0, take + 1).find_last_of(L' ');
            if (space != std::wstring_view::npos && space > 0) take = space;
        }
        std::wstring line(text.substr(0, take));
        text.remove_prefix(take);
        while (!text.empty() && text.front() == L' ') text.remove_prefix(1);
        if (++lines == limit && !text.empty()) {
            if (line.size() >= room) line.resize(room - 1);
            line += L'…';
        }
        out.push_back(note(std::move(line), ink, indent));
    }
}

std::wstring grouped(uint64_t value, const Language& language) {
    const auto digits = std::to_wstring(value);
    const wchar_t separator = language.french() ? L'\u00a0' : L',';
    std::wstring out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i && (digits.size() - i) % 3 == 0) out += separator;
        out += digits[i];
    }
    return out;
}
std::wstring counted(uint64_t value, std::wstring_view singular, std::wstring_view plural, const Language& language) {
    const bool one = value == 1 || (value == 0 && language.french());
    return std::format(L"{} {}", grouped(value, language), language.text(one ? singular : plural));
}

namespace {
constexpr float advanceEm = .55f;   // Consolas advance width in em
constexpr size_t minColumn = 4, maxColumn = 28, squeezeColumn = 10, gutter = 2;

struct Palette {
    UINT background, band, rule, stripe, heading, chip, warn;
};
constexpr Palette palettes[2]{
    {0x151d29, 0x273956, 0x3b4d62, 0x19232f, 0x21324a, 0x1d5a54, 0x6b5213},
    {0xf7f9fc, 0xdceaff, 0xc5d2e1, 0xedf2f9, 0xe1eaf7, 0xcdebe6, 0xfbe4a8}};

struct Metrics {
    float edge, font, step, margin, head, band, top, bottom;
};
Metrics metrics(UINT side, bool preview, bool chips) noexcept {
    Metrics m{};
    m.edge = static_cast<float>(side);
    m.font = preview ? std::clamp(m.edge / 38, 10.f, 19.f) : std::max(5.f, m.edge / 15);
    m.step = m.font * 1.42f;
    m.margin = m.font * (preview ? .45f : .7f);
    m.head = m.step * 1.3f;
    m.band = m.head + (chips ? m.step * 1.2f : 0.f);
    m.top = m.band + m.margin;
    m.bottom = preview ? m.edge : m.edge - m.step;
    return m;
}

void disc(Canvas& canvas, float cx, float cy, float rx, float ry, UINT rgb) {
    canvas.brush->SetColor(D2D1::ColorF(rgb));
    canvas.target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rx, ry), canvas.brush.get());
}
void cylinder(Canvas& canvas, float x, float y, float w, float h) {
    constexpr UINT shades[]{0x009688, 0x00897b, 0x00796b};
    const float rx = w / 2, ry = h * .14f, top = y + ry, bottom = y + h - ry, seg = (bottom - top) / 3;
    for (int i = 2; i >= 0; --i) {
        const float a = top + seg * static_cast<float>(i), b = a + seg;
        canvas.fill({x, a, x + w, b}, shades[i]);
        disc(canvas, x + rx, b, rx, ry, shades[i]);
    }
    disc(canvas, x + rx, top, rx, ry, 0x4db6ac);
    disc(canvas, x + rx, top, rx * .62f, ry * .5f, 0x80cbc4);
}
void bars(Canvas& canvas, float x, float y, float w, float h) {
    constexpr UINT fills[]{0x2f7fc1, 0x4aa3df, 0x1a5e9c, 0x6cbdf0};
    constexpr float heights[]{.96f, .62f, .8f, .46f};
    const float gap = w * .07f, bar = (w - gap * 3) / 4;
    for (size_t i = 0; i < 4; ++i) {
        const float left = x + static_cast<float>(i) * (bar + gap);
        canvas.fill({left, y + h * (1 - heights[i]), left + bar, y + h}, fills[i]);
    }
}

// Widths (in characters) of the columns of one grid, after fitting the line and dropping what cannot fit.
struct Fit {
    std::vector<size_t> widths;
    size_t total{}, indent{};
};
std::vector<Fit> fitGrids(const std::vector<Line>& lines, size_t chars) {
    std::vector<Fit> fits;
    for (const auto& line : lines) {
        if ((line.kind != Line::Kind::head && line.kind != Line::Kind::row) || line.grid >= 256) continue;
        if (fits.size() <= line.grid) fits.resize(line.grid + 1);
        auto& fit = fits[line.grid];
        fit.indent = line.indent;
        if (fit.widths.size() < line.cells.size()) fit.widths.resize(line.cells.size(), minColumn);
        for (size_t c = 0; c < line.cells.size(); ++c)
            fit.widths[c] = std::max(fit.widths[c], std::min(maxColumn, line.cells[c].text.size()));
    }
    for (auto& fit : fits) {
        fit.total = fit.widths.size();
        const size_t room = chars > fit.indent * 2 ? chars - fit.indent * 2 : 1;
        const auto natural = fit.widths;
        std::vector<size_t> floors(natural.size());
        for (size_t c = 0; c < natural.size(); ++c) floors[c] = std::min(natural[c], squeezeColumn);
        const auto span = [](const std::vector<size_t>& w, size_t n) {
            size_t sum = 0;
            for (size_t c = 0; c < n; ++c) sum += w[c];
            return n ? sum + gutter * (n - 1) : size_t{};
        };
        // Keep as many leading columns as stay readable when squeezed; the rest is summed up as "+N".
        size_t keep = natural.size();
        while (keep > 1 && span(floors, keep) > room) --keep;
        fit.widths.assign(natural.begin(), natural.begin() + static_cast<std::ptrdiff_t>(keep));
        while (span(fit.widths, keep) > room) {
            size_t widest = keep;
            for (size_t c = 0; c < keep; ++c)
                if (fit.widths[c] > floors[c] && (widest == keep || fit.widths[c] > fit.widths[widest])) widest = c;
            if (widest == keep) break;
            --fit.widths[widest];
        }
        if (keep == 1 && !fit.widths.empty()) fit.widths[0] = std::max<size_t>(1, std::min(fit.widths[0], room));
    }
    return fits;
}

class Painter {
public:
    enum class Style { regular, bold, italic };
    Canvas canvas;
    bool light;
    const Palette& pal;
    Metrics m;
    float adv;
    Typesetter print;
    wil::com_ptr<IDWriteTextFormat> bold, italic;

    Painter(const Document& doc, UINT side, bool preview, bool chips) :
        canvas(side), light(lightTheme()), pal(palettes[light ? 1 : 0]), m(metrics(side, preview, chips)),
        adv(m.font * advanceEm), print(canvas, m.font, light, doc.language) {
        const auto locale = doc.language.locale();
        const auto make = [&](DWRITE_FONT_WEIGHT weight, DWRITE_FONT_STYLE style,
                              wil::com_ptr<IDWriteTextFormat>& out) {
            THROW_IF_FAILED(print.factory->CreateTextFormat(L"Consolas", nullptr, weight, style,
                DWRITE_FONT_STRETCH_NORMAL, m.font, locale.c_str(), out.put()));
            THROW_IF_FAILED(out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
        };
        make(DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, bold);
        make(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_ITALIC, italic);
    }

    void text(std::wstring_view s, float x, float y, float w, Ink ink = Typesetter::plain,
              Style style = Style::regular, bool right = false, std::span<const syntax::Span> spans = {}) {
        if (style == Style::regular) {
            print.draw(s, x, y, w, m.step, ink, spans, right, true);
            return;
        }
        auto& face = style == Style::bold ? bold : italic;
        std::swap(print.format, face);
        print.draw(s, x, y, w, m.step, ink, spans, right, true);
        std::swap(print.format, face);
    }
    void glyph(Glyph kind, float x, float y, float w, float h) {
        if (kind == Glyph::database) cylinder(canvas, x, y, w, h);
        else bars(canvas, x, y, w, h);
    }
    void band(const Report& r) {
        canvas.fill({0, 0, m.edge, m.edge}, pal.background);
        canvas.fill({0, 0, m.edge, m.band}, pal.band);
        const float g = m.head * .74f;
        glyph(r.glyph, m.margin, (m.head - g) / 2, g * (r.glyph == Glyph::database ? .86f : 1.f), g);
        const float tx = m.margin * 2 + g, room = m.edge - tx - m.margin;
        const bool fits = static_cast<float>(r.title.size()) * adv <= room;
        text(fits || r.brief.empty() ? r.title : r.brief, tx, (m.head - m.step) / 2, room, Typesetter::heading,
             Style::bold);
        float x = m.margin;
        const float chipH = m.step * .92f, y = m.head + (m.band - m.head - chipH) / 2, radius = chipH * .3f;
        for (const auto& chip : r.chips) {
            const float w = (static_cast<float>(chip.text.size()) + 2) * adv;
            if (m.band <= m.head || x + w > m.edge - m.margin) break;
            canvas.brush->SetColor(D2D1::ColorF(chip.warn ? pal.warn : pal.chip));
            canvas.target->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + chipH), radius, radius),
                                                canvas.brush.get());
            text(chip.text, x + adv, y + (chipH - m.step) / 2, w - adv);
            x += w + adv;
        }
    }
    void line(const Line& l, float y, const std::vector<Fit>& fits) {
        using Kind = Line::Kind;
        if (l.kind == Kind::gap) return;
        const float x0 = m.margin + static_cast<float>(l.indent) * 2 * adv, right = m.edge - m.margin;
        if (l.kind == Kind::heading) canvas.fill({m.margin / 2, y, m.edge - m.margin / 2, y + m.step}, pal.heading);
        if (l.kind == Kind::heading || l.kind == Kind::text) {
            float aside = 0;
            if (!l.aside.empty()) {
                aside = std::min(static_cast<float>(l.aside.size()) * adv, (right - x0) * .55f);
                text(l.aside, right - aside, y, aside, l.asideInk, Style::regular, true);
                aside += adv;
            }
            text(l.text, x0, y, right - x0 - aside, l.ink, l.kind == Kind::heading ? Style::bold : Style::regular,
                 false, l.spans);
            return;
        }
        const Fit* fit = l.grid < fits.size() ? &fits[l.grid] : nullptr;
        if (!fit) return;
        if (l.kind == Kind::row && l.stripe)
            canvas.fill({m.margin / 2, y, m.edge - m.margin / 2, y + m.step}, pal.stripe);
        float x = x0;
        for (size_t c = 0; c < fit->widths.size(); ++c) {
            const float w = static_cast<float>(fit->widths[c]) * adv;
            if (c < l.cells.size()) {
                const auto& cell = l.cells[c];
                text(cell.text, x, y, w, cell.ink, cell.italic ? Style::italic : Style::regular, cell.right);
            }
            x += w + adv * static_cast<float>(gutter);
            if (c + 1 < fit->widths.size()) canvas.fill({x - adv, y, x - adv + 1, y + m.step}, pal.rule);
        }
        if (l.kind == Kind::head) {
            canvas.fill({x0, y + m.step - 1, right, y + m.step}, pal.rule);
            if (fit->widths.size() < fit->total)
                text(std::format(L"+{}", fit->total - fit->widths.size()), right - adv * 6, y, adv * 6,
                     Typesetter::faint, Style::regular, true);
        }
    }
};

}

size_t charsPerLine(UINT side, bool preview) noexcept {
    const auto m = metrics(side, preview, false);
    return static_cast<size_t>(std::max(20.f, std::floor((m.edge - 2 * m.margin) / (m.font * advanceEm))));
}

Result<Bitmap> thumbnail(const Document& doc, const Report& r, UINT side) try {
    Painter p(doc, side, false, false);
    const auto& m = p.m;
    if (side < 112) {
        p.canvas.fill({0, 0, m.edge, m.edge}, p.pal.background);
        const float h = (m.bottom - m.margin) * .92f, w = h * (r.glyph == Glyph::database ? .8f : .9f);
        p.glyph(r.glyph, (m.edge - w) / 2, m.margin, w, h);
        p.print.extension_badge(doc.extension, m.edge, m.bottom, m.font, m.step, m.margin);
        return p.canvas.finish();
    }
    p.band(r);
    float y = m.top;
    const float width = m.edge - 2 * m.margin;
    if (!r.subtitle.empty()) {
        p.text(r.subtitle, m.margin, y, width, Typesetter::faint);
        y += m.step * 1.2f;
    }
    const auto rows = static_cast<size_t>(std::max(0.f, std::floor((m.bottom - y) / m.step)));
    const size_t shown = std::min(rows, r.glance.size());
    size_t valueChars = 0;
    for (size_t i = 0; i < shown; ++i) valueChars = std::max(valueChars, r.glance[i].second.size());
    const float valueWidth = std::min(static_cast<float>(valueChars) * p.adv, width * .4f);
    for (size_t i = 0; i < shown; ++i) {
        p.text(r.glance[i].first, m.margin, y, width - valueWidth - p.adv);
        p.text(r.glance[i].second, m.edge - m.margin - valueWidth, y, valueWidth, Typesetter::number,
               Painter::Style::regular, true);
        y += m.step;
    }
    if (r.glance.empty() && !r.empty.empty()) p.text(r.empty, m.margin, y, width, Typesetter::faint);
    else if (!r.glanceMore.empty() && shown < rows) p.text(r.glanceMore, m.margin, y, width, Typesetter::faint);
    p.print.extension_badge(doc.extension, m.edge, m.bottom, m.font, m.step, m.margin);
    return p.canvas.finish();
} catch (const wil::ResultException& e) {
    return fail("Cannot draw the data preview", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Cannot draw the data preview", E_OUTOFMEMORY);
}

Result<PreviewPage> page(const Document& doc, const Report& r, UINT side, size_t first) try {
    Painter p(doc, side, true, !r.chips.empty());
    const auto& m = p.m;
    p.band(r);
    const size_t total = r.lines.size();
    const auto lines = static_cast<size_t>(std::max(1.f, std::floor((m.bottom - m.top) / m.step)));
    // When not everything fits, the last line is kept for the "more" hint.
    const size_t capacity = total > lines && lines > 1 ? lines - 1 : lines;
    const size_t base = std::min(first, total > capacity ? total - capacity : 0);
    const size_t count = std::min(capacity, total - base);
    const size_t hidden = total - base - count;
    const auto fits = fitGrids(r.lines, charsPerLine(side, true));
    float y = m.top;
    for (size_t i = 0; i < count; ++i, y += m.step) p.line(r.lines[base + i], y, fits);
    const float width = m.edge - 2 * m.margin;
    if (total == 0) p.text(r.empty, m.margin, y, width, Typesetter::faint);
    else if (hidden) p.text(std::format(L"… {} {}", hidden, r.more), m.margin, y, width, Typesetter::faint);
    return PreviewPage{p.canvas.finish(), base, count, total > count ? total : 0};
} catch (const wil::ResultException& e) {
    return fail("Cannot draw the data preview", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Cannot draw the data preview", E_OUTOFMEMORY);
}
}
