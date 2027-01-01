#include "dump_draw.h"
#include <cmath>

namespace eve::dump::draw {
UINT mix(UINT from, UINT to, float amount) noexcept {
    UINT out = 0;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        const float a = static_cast<float>((from >> shift) & 0xff), b = static_cast<float>((to >> shift) & 0xff);
        out |= static_cast<UINT>(std::lround(a + (b - a) * amount)) << shift;
    }
    return out;
}

Colors colorsOf(bool light) noexcept {
    Colors c{};
    if (light) {
        c = {.page = 0xffffff, .panel = 0xf6f8fa, .rule = 0xd0d7de, .text = 0x24292f, .muted = 0x57606a,
             .faint = 0x8c959f, .accent = 0x0969da, .warning = 0x9a6700, .control = 0xbc4c00};
    } else {
        c = {.page = 0x0d1117, .panel = 0x161b22, .rule = 0x30363d, .text = 0xe6edf3, .muted = 0x8b949e,
             .faint = 0x6e7681, .accent = 0x58a6ff, .warning = 0xd29922, .control = 0xdb6d28};
    }
    c.zero = mix(c.faint, c.page, .4f);
    c.stripe = mix(c.page, c.panel, .6f);
    c.chip = mix(c.panel, c.accent, .12f);
    c.chipLine = mix(c.panel, c.accent, .4f);
    return c;
}

// ---- DirectWrite --------------------------------------------------------------------------------------------------
namespace {
std::wstring monoFamily(IDWriteFactory& factory) {
    wil::com_ptr<IDWriteFontCollection> fonts;
    if (SUCCEEDED(factory.GetSystemFontCollection(fonts.put(), FALSE))) {
        for (const auto* name : {L"Consolas", L"Cascadia Mono", L"Lucida Console"}) {
            UINT32 index{};
            BOOL exists{};
            if (SUCCEEDED(fonts->FindFamilyName(name, &index, &exists)) && exists) return name;
        }
    }
    return L"Courier New";
}
}

Fonts probeFonts() {
    Fonts fonts;
    THROW_IF_FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                        reinterpret_cast<IUnknown**>(fonts.factory.put())));
    fonts.mono = monoFamily(*fonts.factory);
    constexpr float size = 100.f;
    constexpr std::wstring_view sample = L"0000000000000000";
    wil::com_ptr<IDWriteTextFormat> format;
    THROW_IF_FAILED(fonts.factory->CreateTextFormat(fonts.mono.c_str(), nullptr, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", format.put()));
    wil::com_ptr<IDWriteTextLayout> layout;
    THROW_IF_FAILED(fonts.factory->CreateTextLayout(sample.data(), static_cast<UINT32>(sample.size()), format.get(),
                                                    10000.f, 1000.f, layout.put()));
    DWRITE_TEXT_METRICS metrics{};
    THROW_IF_FAILED(layout->GetMetrics(&metrics));
    DWRITE_LINE_METRICS line{};
    UINT32 lines = 0;
    THROW_IF_FAILED(layout->GetLineMetrics(&line, 1, &lines));
    if (metrics.widthIncludingTrailingWhitespace > 0)
        fonts.ratio = metrics.widthIncludingTrailingWhitespace / static_cast<float>(sample.size()) / size;
    if (line.height > 0 && line.baseline > 0) {
        fonts.lineEm = line.height / size;
        fonts.baselineEm = line.baseline / size;
    }
    return fonts;
}

Pen::Pen(Canvas& canvas, const Fonts& fonts, const Language& language, float font, float step)
    : canvas_(canvas), factory_(fonts.factory) {
    const auto locale = language.locale();
    const auto make = [&](Face face, const wchar_t* family, DWRITE_FONT_WEIGHT weight) {
        THROW_IF_FAILED(factory_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, font, locale.c_str(), formats_[face].put()));
        THROW_IF_FAILED(formats_[face]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
    };
    make(ui, L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL);
    make(strong, L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD);
    make(mono, fonts.mono.c_str(), DWRITE_FONT_WEIGHT_NORMAL);
    for (const auto face : {ui, strong})
        THROW_IF_FAILED(formats_[face]->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
    const float baseline = fonts.baselineEm * font + (step - fonts.lineEm * font) / 2;
    THROW_IF_FAILED(formats_[mono]->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, step, baseline));
    THROW_IF_FAILED(factory_->CreateEllipsisTrimmingSign(formats_[ui].get(), ellipsis_.put()));
    canvas_.target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
}

float Pen::width(Face face, std::wstring_view text) const {
    if (text.empty()) return 0;
    const auto layout = compose(face, text, 10000.f, 100.f);
    DWRITE_TEXT_METRICS metrics{};
    THROW_IF_FAILED(layout->GetMetrics(&metrics));
    return metrics.widthIncludingTrailingWhitespace;
}

void Pen::put(Face face, std::wstring_view text, float x, float y, float limit, float height, UINT rgb, bool right) {
    if (text.empty() || limit <= 0) return;
    const auto layout = compose(face, text, limit, height);
    const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    THROW_IF_FAILED(layout->SetTrimming(&trimming, ellipsis_.get()));
    if (right) THROW_IF_FAILED(layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING));
    draw(layout.get(), x, y, rgb);
}

void Pen::block(std::wstring_view text, float x, float y, float width, float height, UINT rgb) {
    if (text.empty()) return;
    draw(compose(mono, text, width, height).get(), x, y, rgb);
}

wil::com_ptr<IDWriteTextLayout> Pen::compose(Face face, std::wstring_view text, float width, float height) const {
    wil::com_ptr<IDWriteTextLayout> layout;
    THROW_IF_FAILED(factory_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), formats_[face].get(),
                                               width, height, layout.put()));
    return layout;
}

void Pen::draw(IDWriteTextLayout* layout, float x, float y, UINT rgb) {
    canvas_.brush->SetColor(D2D1::ColorF(rgb));
    canvas_.target->DrawTextLayout({x, y}, layout, canvas_.brush.get());
}

void rounded(Canvas& canvas, D2D1_RECT_F rect, float radius, UINT fill, UINT line) {
    canvas.brush->SetColor(D2D1::ColorF(fill));
    canvas.target->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), canvas.brush.get());
    if (line == fill) return;
    canvas.brush->SetColor(D2D1::ColorF(line));
    const D2D1_RECT_F inner{rect.left + .5f, rect.top + .5f, rect.right - .5f, rect.bottom - .5f};
    canvas.target->DrawRoundedRectangle(D2D1::RoundedRect(inner, radius, radius), canvas.brush.get(), 1.f);
}

float hairline(const Layout& l) noexcept { return std::max(1.f, std::floor(l.scale)); }

void sectionTitle(Canvas& canvas, Pen& pen, const Colors& colors, const Layout& l, std::wstring_view text, float y) {
    const float room = std::max(0.f, l.width - 2 * l.margin);
    const float used = std::min(room, pen.width(Pen::strong, text));
    pen.put(Pen::strong, text, l.margin, y, room, l.step, colors.accent);
    const float from = std::ceil(l.margin + used + l.font * .6f), to = l.width - l.margin;
    const float line = std::round(y + l.step / 2);
    if (from + l.font < to) canvas.fill({from, line, to, line + hairline(l)}, mix(colors.page, colors.rule, .8f));
}
}
