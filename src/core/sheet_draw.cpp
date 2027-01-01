#include "sheet_draw.h"
#include <cmath>

namespace eve::sheet {
namespace {
constexpr wchar_t interfaceFont[] = L"Segoe UI";

double linear(uint32_t channel) noexcept {
    const double v = channel / 255.0;
    return v <= .03928 ? v / 12.92 : std::pow((v + .055) / 1.055, 2.4);
}
const std::wstring& codeOf(const Workbook& book, uint32_t id, const Locale& locale, std::wstring& scratch) {
    if (const auto found = book.numFmts.find(id); found != book.numFmts.end()) return found->second;
    scratch = builtinFormat(id, locale);
    return scratch;
}
}

Palette paletteOf(bool light) noexcept {
    Palette p;
    p.light = light;
    if (light) {
        p.page = 0xffffff;
        p.panel = 0xf6f8fa;
        p.rule = 0xd0d7de;
        p.grid = 0xe1e4e8;
        p.text = 0x24292f;
        p.muted = 0x57606a;
        p.faint = 0x8c959f;
        p.green = 0x1a7f37;
        p.tint = 0xe6f2ea;
        p.danger = 0xcf222e;
    } else {
        p.page = 0x0d1117;
        p.panel = 0x161b22;
        p.rule = 0x30363d;
        p.grid = 0x21262d;
        p.text = 0xe6edf3;
        p.muted = 0x8b949e;
        p.faint = 0x6e7681;
        p.green = 0x3fb950;
        p.tint = 0x12261a;
        p.danger = 0xff7b72;
    }
    return p;
}

double luminance(uint32_t rgb) noexcept {
    return .2126 * linear((rgb >> 16) & 255) + .7152 * linear((rgb >> 8) & 255) + .0722 * linear(rgb & 255);
}
uint32_t readable(uint32_t ink, uint32_t background) noexcept {
    const double back = luminance(background);
    const auto enough = [&](uint32_t color) {
        const double a = luminance(color);
        return (std::max(a, back) + .05) / (std::min(a, back) + .05) >= 3.0;
    };
    if (enough(ink)) return ink;
    // Keep the hue when a little lightening or darkening is enough.
    const uint32_t extreme = back > .179 ? 0x000000 : 0xffffff;
    for (int step = 1; step <= 4; ++step)
        if (const uint32_t candidate = mix(ink, extreme, step * .25); enough(candidate)) return candidate;
    return extreme;
}
uint32_t mix(uint32_t from, uint32_t to, double amount) noexcept {
    uint32_t out = 0;
    for (const int shift : {16, 8, 0}) {
        const double a = (from >> shift) & 255, b = (to >> shift) & 255;
        out |= static_cast<uint32_t>(std::lround(std::clamp(a + (b - a) * amount, 0.0, 255.0))) << shift;
    }
    return out;
}

Pen::Pen(Canvas& c) : canvas(c) {
    THROW_IF_FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                        reinterpret_cast<IUnknown**>(factory_.put())));
    THROW_IF_FAILED(factory_->GetSystemFontCollection(fonts_.put(), FALSE));
    canvas.target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
}
void Pen::rect(float left, float top, float right, float bottom, uint32_t rgb, float alpha) const {
    if (right <= left || bottom <= top) return;
    canvas.brush->SetColor(D2D1::ColorF(rgb, alpha));
    canvas.target->FillRectangle(D2D1::RectF(left, top, right, bottom), canvas.brush.get());
}
void Pen::rounded(float left, float top, float right, float bottom, float radius, uint32_t rgb, float alpha) const {
    if (right <= left || bottom <= top) return;
    canvas.brush->SetColor(D2D1::ColorF(rgb, alpha));
    canvas.target->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(left, top, right, bottom), radius, radius),
                                        canvas.brush.get());
}
void Pen::clip(float left, float top, float right, float bottom) const {
    canvas.target->PushAxisAlignedClip(D2D1::RectF(left, top, std::max(left, right), std::max(top, bottom)),
                                       D2D1_ANTIALIAS_MODE_ALIASED);
}
void Pen::unclip() const { canvas.target->PopAxisAlignedClip(); }

const std::wstring& Pen::resolve(const std::wstring& family) {
    static const std::wstring fallback = interfaceFont;
    if (family.empty()) return fallback;
    const auto [slot, added] = installed_.try_emplace(family, false);
    if (added) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        slot->second = SUCCEEDED(fonts_->FindFamilyName(family.c_str(), &index, &exists)) && exists;
    }
    return slot->second ? family : fallback;
}
IDWriteTextFormat& Pen::format(const Face& face) {
    const std::wstring& family = resolve(face.family);
    const auto key = std::make_tuple(family, static_cast<int>(std::lround(face.px * 8)),
                                     static_cast<int>(face.weight) * 2 + (face.italic ? 1 : 0), face.wrap ? 1 : 0);
    auto& slot = formats_[key];
    if (!slot) {
        THROW_IF_FAILED(factory_->CreateTextFormat(family.c_str(), nullptr, face.weight,
                                                   face.italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
                                                   DWRITE_FONT_STRETCH_NORMAL, face.px, L"en-us", slot.put()));
        THROW_IF_FAILED(slot->SetWordWrapping(face.wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP));
    }
    return *slot;
}
wil::com_ptr<IDWriteTextLayout> Pen::layout(std::wstring_view text, const Face& face, float width, float height,
                                            Align align, Place place) {
    wil::com_ptr<IDWriteTextLayout> out;
    THROW_IF_FAILED(factory_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), &format(face),
                                               std::max(width, 1.f), std::max(height, 1.f), out.put()));
    if (align != Align::left)
        THROW_IF_FAILED(out->SetTextAlignment(align == Align::center ? DWRITE_TEXT_ALIGNMENT_CENTER
                                                                     : DWRITE_TEXT_ALIGNMENT_TRAILING));
    if (place != Place::top)
        THROW_IF_FAILED(out->SetParagraphAlignment(place == Place::middle ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER
                                                                          : DWRITE_PARAGRAPH_ALIGNMENT_FAR));
    return out;
}
void Pen::draw(IDWriteTextLayout& text, float x, float y, uint32_t rgb) const {
    canvas.brush->SetColor(D2D1::ColorF(rgb));
    canvas.target->DrawTextLayout(D2D1::Point2F(x, y), &text, canvas.brush.get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
}
float Pen::label(std::wstring_view text, D2D1_RECT_F box, const Face& face, uint32_t rgb, Align align) {
    const float width = box.right - box.left, height = box.bottom - box.top;
    if (text.empty() || width < 2 || height < 2) return 0;
    auto laid = layout(text, face, width, height, align, Place::middle);
    wil::com_ptr<IDWriteInlineObject> sign;
    THROW_IF_FAILED(factory_->CreateEllipsisTrimmingSign(&format(face), sign.put()));
    const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    THROW_IF_FAILED(laid->SetTrimming(&trimming, sign.get()));
    DWRITE_TEXT_METRICS metrics{};
    THROW_IF_FAILED(laid->GetMetrics(&metrics));
    draw(*laid, box.left, box.top, rgb);
    return std::min(metrics.width, width);
}
float Pen::measure(std::wstring_view text, const Face& face) {
    if (text.empty()) return 0;
    auto laid = layout(text, face, 16384.f, 1024.f);
    DWRITE_TEXT_METRICS metrics{};
    THROW_IF_FAILED(laid->GetMetrics(&metrics));
    return metrics.widthIncludingTrailingWhitespace;
}

Shown shownOf(const Workbook& book, const Sheet& sheet, const Cell& cell, const Language& language) {
    Shown shown;
    const Locale locale = Locale::of(language);
    const Format& format = book.format(cell.style);
    std::wstring scratch;
    const auto textual = [&](const std::wstring& text) {
        shown.text = text;
        if (format.numFmt != 0 && format.numFmt != 49) {
            auto formatted = formatText(text, codeOf(book, format.numFmt, locale, scratch));
            shown.text = std::move(formatted.text);
            shown.color = formatted.color;
        }
    };
    switch (cell.kind) {
    case Kind::number: {
        auto formatted = formatNumber(cell.number, codeOf(book, format.numFmt, locale, scratch), locale, book.date1904);
        shown.text = std::move(formatted.text);
        shown.color = formatted.color;
        shown.align = Align::right;
        shown.number = true;
        break;
    }
    case Kind::shared:
        if (cell.text < book.strings.size()) textual(book.strings[cell.text]);
        break;
    case Kind::text:
        if (cell.text < sheet.texts.size()) textual(sheet.texts[cell.text]);
        break;
    case Kind::boolean:
        shown.text = std::wstring(language.text(cell.number != 0 ? L"TRUE" : L"FALSE"));
        shown.align = Align::center;
        break;
    case Kind::error:
        if (cell.text < sheet.texts.size()) shown.text = sheet.texts[cell.text];
        shown.align = Align::center;
        break;
    case Kind::blank: break;
    }
    return shown;
}
std::wstring squeezed(const Workbook&, const Cell& cell, size_t chars, const Language& language) {
    return generalNumber(cell.number, chars, Locale::of(language));
}
bool isGeneral(const Workbook& book, const Cell& cell) {
    std::wstring scratch;
    const std::wstring& code = codeOf(book, book.format(cell.style).numFmt, {}, scratch);
    return code.empty() || code == L"General";
}

std::wstring cleaned(std::wstring text, bool wrap) {
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t c = text[i];
        if (c == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') continue;
        if (c == L'\r' || c == L'\n' || c == 0x2028 || c == 0x2029) out += wrap ? L'\n' : L' ';
        else if (c < 0x20 || (c >= 0x7f && c < 0xa0)) out += L' ';
        else if (c == 0x200e || c == 0x200f || (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069)) continue;
        else out += c;
    }
    return out;
}

std::wstring grouped(uint64_t value, const Language& language) {
    const std::wstring digits = std::to_wstring(value);
    std::wstring out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (digits.size() - i) % 3 == 0) out += language.french() ? L'\u00a0' : L',';
        out += digits[i];
    }
    return out;
}

void stampGreenBadge(Bitmap& base, const Document& doc) {
    const UINT shortest = std::min(base.width, base.height);
    if (shortest < 48 || doc.extension.size() < 2) return;
    const UINT side = std::clamp<UINT>(static_cast<UINT>(static_cast<float>(shortest) * .36f), 24, 128);
    const UINT margin = std::max(1u, shortest / 48);
    if (base.width < side + margin || base.height < side + margin) return;
    const auto badge = typeIcon(iconLabel(doc.extension), excelGreen, side);
    const UINT x0 = base.width - side - margin, y0 = base.height - side - margin;
    for (UINT y = 0; y < side; ++y) {
        for (UINT x = 0; x < side; ++x) {
            const BYTE* src = badge.bits + 4 * (size_t{y} * side + x);
            BYTE* dst = base.bits + 4 * (size_t{y0 + y} * base.width + x0 + x);
            const unsigned keep = 255u - src[3];
            for (int c = 0; c < 4; ++c) dst[c] = static_cast<BYTE>(std::min(255u, src[c] + (dst[c] * keep + 127) / 255));
        }
    }
}
}
