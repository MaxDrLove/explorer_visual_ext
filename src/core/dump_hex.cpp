#include "dump.h"
#include "tools.h"
#include "typesetter.h"
#include <cmath>

namespace eve::dump {
// ---- Numbers as text ----------------------------------------------------------------------------------------------
std::wstring groupedNumber(uint64_t value, const Language& language) {
    const auto digits = std::to_wstring(value);
    const wchar_t separator = language.french() ? L'\u00a0' : L',';
    std::wstring out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i && (digits.size() - i) % 3 == 0) out += separator;
        out += digits[i];
    }
    return out;
}

std::wstring bytesLine(uint64_t bytes, const Language& language) {
    const bool one = bytes == 1 || (bytes == 0 && language.french());
    return std::format(L"{}{}{}", groupedNumber(bytes, language), language.french() ? L'\u00a0' : L' ',
                       language.text(one ? L"byte" : L"bytes"));
}

std::wstring decimalText(double value, int digits, const Language& language) {
    auto text = std::format(L"{:.{}f}", value, digits);
    if (language.french()) std::ranges::replace(text, L'.', L',');
    return text;
}

std::wstring percentText(double share, const Language& language) {
    return std::format(L"{}{}%", std::lround(share * 100), language.french() ? L"\u00a0" : L"");
}

// ---- Rows ---------------------------------------------------------------------------------------------------------
Ink inkOf(std::byte value) noexcept {
    const auto b = std::to_integer<unsigned>(value);
    if (b == 0) return Ink::zero;
    if (b >= 0x80) return Ink::high;
    return b < 0x20 || b == 0x7f ? Ink::control : Ink::text;
}

wchar_t glyphOf(std::byte value) noexcept {
    const auto b = std::to_integer<unsigned>(value);
    if ((b >= 0x20 && b < 0x7f) || (b >= 0xa1 && b != 0xad)) return static_cast<wchar_t>(b);   // NBSP and the soft hyphen are invisible
    return L'.';
}

unsigned offsetDigits(uint64_t size) noexcept { return size > 0xffffffffull ? 12 : 8; }

std::wstring offsetText(uint64_t offset, unsigned digits) {
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    std::wstring text(digits, L'0');
    for (unsigned i = digits; i-- > 0; offset >>= 4) text[i] = hex[offset & 15];
    return text;
}

unsigned groupSize(unsigned perRow) noexcept { return perRow >= 32 ? 8 : 4; }

std::wstring hexText(Bytes row, unsigned perRow) {
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    const unsigned group = groupSize(perRow);
    std::wstring text;
    text.reserve(row.size() * 3 + row.size() / group);
    for (size_t i = 0; i < row.size(); ++i) {
        if (i) text += i % group == 0 ? L"  " : L" ";
        const auto b = std::to_integer<unsigned>(row[i]);
        text += hex[b >> 4];
        text += hex[b & 15];
    }
    return text;
}

std::wstring glyphText(Bytes row) {
    std::wstring text;
    text.reserve(row.size());
    for (const auto b : row) text += glyphOf(b);
    return text;
}

Layout layoutOf(Viewport page, uint64_t size, float ratio) noexcept {
    Layout l{};
    l.scale = static_cast<float>(std::clamp(page.dpi, 96u, 384u)) / 96.f;
    l.width = static_cast<float>(page.width);
    l.height = static_cast<float>(page.height);
    l.digits = offsetDigits(size);
    const auto cells = [&](unsigned perRow) {
        return static_cast<float>(l.digits + 2 + (3 * perRow + perRow / groupSize(perRow) - 2) + 2 + perRow);
    };
    const auto needs = [&](unsigned perRow, float font) {
        return 2 * std::round(font * 1.25f) + cells(perRow) * font * ratio;
    };
    l.font = 12.f * l.scale;
    l.perRow = 4;
    for (const unsigned candidate : {32u, 16u, 8u, 4u}) {
        if (needs(candidate, l.font) <= l.width) {
            l.perRow = candidate;
            break;
        }
    }
    if (needs(4, l.font) > l.width) l.font = std::max(1.f, l.width / (2.5f + cells(4) * ratio));
    l.group = groupSize(l.perRow);
    l.margin = std::round(l.font * 1.25f);
    l.step = std::max(1.f, std::round(l.font * 1.4f));
    l.advance = l.font * ratio;
    l.bandHeight = 2 * std::round(l.font * .75f) + 2 * l.step + std::round(l.font * .25f);
    l.headHeight = std::round(l.step * 1.3f);
    l.bodyTop = l.bandHeight + l.headHeight;
    l.capacity = static_cast<size_t>(std::max(1.f, std::floor((l.height - l.bodyTop) / l.step)));
    return l;
}

namespace {
// ---- Colours ------------------------------------------------------------------------------------------------------
UINT mix(UINT from, UINT to, float amount) noexcept {
    UINT out = 0;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        const float a = static_cast<float>((from >> shift) & 0xff), b = static_cast<float>((to >> shift) & 0xff);
        out |= static_cast<UINT>(std::lround(a + (b - a) * amount)) << shift;
    }
    return out;
}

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

// The monospace face of the dump and its measures in em, taken from a probe so that a substitute font still lines up.
struct Fonts {
    wil::com_ptr<IDWriteFactory> factory;
    std::wstring mono;
    float ratio{consolasRatio}, lineEm{1.17f}, baselineEm{.93f};
};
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

// Text drawing on a Canvas: UI text in Segoe UI (regular or semibold) and rows of monospace text with a fixed line
// height, so that a block of rows is a single layout.
class Pen {
public:
    enum Face { ui, strong, mono, faceCount };
    Pen(Canvas& canvas, const Fonts& fonts, const Language& language, float font, float step)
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

    [[nodiscard]] float width(Face face, std::wstring_view text) const {
        if (text.empty()) return 0;
        const auto layout = compose(face, text, 10000.f, 100.f);
        DWRITE_TEXT_METRICS metrics{};
        THROW_IF_FAILED(layout->GetMetrics(&metrics));
        return metrics.widthIncludingTrailingWhitespace;
    }
    // One line of text, vertically centred in a row of `height`; anything wider than `limit` ends with an ellipsis.
    void put(Face face, std::wstring_view text, float x, float y, float limit, float height, UINT rgb) {
        if (text.empty() || limit <= 0) return;
        const auto layout = compose(face, text, limit, height);
        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        THROW_IF_FAILED(layout->SetTrimming(&trimming, ellipsis_.get()));
        draw(layout.get(), x, y, rgb);
    }
    // Several rows of monospace text, one per line.
    void block(std::wstring_view text, float x, float y, float width, float height, UINT rgb) {
        if (text.empty()) return;
        draw(compose(mono, text, width, height).get(), x, y, rgb);
    }

private:
    wil::com_ptr<IDWriteTextLayout> compose(Face face, std::wstring_view text, float width, float height) const {
        wil::com_ptr<IDWriteTextLayout> layout;
        THROW_IF_FAILED(factory_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()),
                                                   formats_[face].get(), width, height, layout.put()));
        return layout;
    }
    void draw(IDWriteTextLayout* layout, float x, float y, UINT rgb) {
        canvas_.brush->SetColor(D2D1::ColorF(rgb));
        canvas_.target->DrawTextLayout({x, y}, layout, canvas_.brush.get());
    }

    Canvas& canvas_;
    wil::com_ptr<IDWriteFactory> factory_;
    wil::com_ptr<IDWriteTextFormat> formats_[faceCount];
    wil::com_ptr<IDWriteInlineObject> ellipsis_;
};

void rounded(Canvas& canvas, D2D1_RECT_F rect, float radius, UINT fill, UINT line) {
    canvas.brush->SetColor(D2D1::ColorF(fill));
    canvas.target->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), canvas.brush.get());
    if (line == fill) return;
    canvas.brush->SetColor(D2D1::ColorF(line));
    const D2D1_RECT_F inner{rect.left + .5f, rect.top + .5f, rect.right - .5f, rect.bottom - .5f};
    canvas.target->DrawRoundedRectangle(D2D1::RoundedRect(inner, radius, radius), canvas.brush.get(), 1.f);
}

// ---- Text helpers -------------------------------------------------------------------------------------------------
std::wstring labelled(const Language& language, std::wstring_view label, std::wstring_view value) {
    return std::format(L"{}{} {}", language.text(label), language.french() ? L"\u00a0:" : L":", value);
}

// The slice of the file shown: the registry's prefix covers most of what a first look needs, the stream the rest.
Result<Buffer> fetch(const Document& doc, uint64_t size, uint64_t offset, size_t length) {
    if (offset >= size || !length) return Buffer{};
    length = static_cast<size_t>(std::min<uint64_t>(length, size - offset));
    if (offset + length <= doc.data.size())
        return Buffer(doc.data.begin() + static_cast<ptrdiff_t>(offset),
                      doc.data.begin() + static_cast<ptrdiff_t>(offset + length));
    if (!doc.stream) return fail("The file content is not available", E_FAIL);
    return doc.stream->read(offset, length);
}

// ---- Byte rows ----------------------------------------------------------------------------------------------------
constexpr wchar_t hexDigits[] = L"0123456789ABCDEF";
// Rows of bytes as five strings each (one per colour class, the other bytes blanked), ready to be drawn on top of each
// other: no per-character colour runs, so a page stays a handful of draw calls.
struct Layers {
    std::wstring hex[4], glyphs[4], offsets[2];
    bool usedHex[4]{}, usedGlyphs[4]{};
};
Layers layersOf(Bytes bytes, size_t rows, unsigned perRow, const Layout& l, uint64_t firstOffset, bool withOffsets) {
    Layers layers;
    const unsigned group = l.group;
    const size_t cells = l.hexCells();
    for (size_t r = 0; r < rows; ++r) {
        const size_t first = std::min(bytes.size(), r * perRow);
        const auto row = bytes.subspan(first, std::min<size_t>(perRow, bytes.size() - first));
        std::wstring hex[4], glyphs[4];
        for (auto& s : hex) s.assign(cells, L' ');
        for (auto& s : glyphs) s.assign(perRow, L' ');
        for (size_t i = 0; i < row.size(); ++i) {
            const auto ink = static_cast<size_t>(inkOf(row[i]));
            const size_t column = i * 3 + i / group;
            const auto b = std::to_integer<unsigned>(row[i]);
            hex[ink][column] = hexDigits[b >> 4];
            hex[ink][column + 1] = hexDigits[b & 15];
            glyphs[ink][i] = glyphOf(row[i]);
            layers.usedHex[ink] = layers.usedGlyphs[ink] = true;
        }
        for (size_t ink = 0; ink < 4; ++ink) {
            layers.hex[ink] += hex[ink];
            layers.glyphs[ink] += glyphs[ink];
            if (r + 1 < rows) {
                layers.hex[ink] += L'\n';
                layers.glyphs[ink] += L'\n';
            }
        }
        if (!withOffsets) continue;
        const auto digits = offsetText(firstOffset + r * perRow, l.digits);
        size_t zeros = 0;
        while (zeros + 1 < digits.size() && digits[zeros] == L'0') ++zeros;
        layers.offsets[0] += digits.substr(0, zeros) + std::wstring(digits.size() - zeros, L' ');
        layers.offsets[1] += std::wstring(zeros, L' ') + digits.substr(zeros);
        if (r + 1 < rows) {
            layers.offsets[0] += L'\n';
            layers.offsets[1] += L'\n';
        }
    }
    return layers;
}

float hairline(const Layout& l) noexcept { return std::max(1.f, std::floor(l.scale)); }
}

// ---- The page -----------------------------------------------------------------------------------------------------
namespace {
struct Band {
    const Layout& l;
    const Colors& c;
    Canvas& canvas;
    Pen& pen;
    const Document& doc;
    const Profile& profile;

    void draw() {
        const auto& language = doc.language;
        const float pad = std::round(l.font * .75f), gap = std::round(l.font * .25f);
        const float row1 = pad, row2 = pad + l.step + gap;
        canvas.fill({0, 0, l.width, l.bandHeight}, c.panel);
        canvas.fill({0, l.bandHeight - hairline(l), l.width, l.bandHeight}, c.rule);
        const float left = l.margin, right = std::max(left, l.xEnd() - l.margin), room = right - left;
        firstRow(language, left, right, room, row1);
        if (profile.size) secondRow(language, left, right, room, row2);
    }

private:
    void firstRow(const Language& language, float left, float right, float room, float y) {
        const uint64_t size = profile.size;
        const auto headline = size < 1024 ? bytesLine(size, language) : sizeText(size, language);
        const auto aside = size < 1024 ? std::wstring() : std::format(L"({})", bytesLine(size, language));
        const std::wstring name(profile.kind ? language.text(profile.kind->name) : language.text(L"Unknown format"));
        const std::wstring full = profile.kind ? labelled(language, L"Detected", name) : name;
        const float gap = l.font, chipPad = std::round(l.font * .75f);
        const float headW = pen.width(Pen::strong, headline);
        const float asideW = aside.empty() ? 0 : pen.width(Pen::ui, aside) + l.font * .6f;
        const float fullW = pen.width(Pen::ui, full) + 2 * chipPad, shortW = pen.width(Pen::ui, name) + 2 * chipPad;
        bool withAside = true;
        std::wstring_view chipText = full;
        float chipW = fullW;
        if (headW + asideW + gap + chipW > room) withAside = false;
        if (headW + gap + chipW > room) {
            chipText = name;
            chipW = shortW;
        }
        chipW = std::max(0.f, std::min(chipW, room - headW - gap));
        pen.put(Pen::strong, headline, left, y, room, l.step, c.text);
        if (withAside && !aside.empty())
            pen.put(Pen::ui, aside, left + headW + l.font * .6f, y, room - headW, l.step, c.muted);
        if (chipW < l.font * 3) return;
        const float top = y + 1, height = l.step - 2;
        const float x = right - chipW;
        if (profile.kind) {
            rounded(canvas, {x, top, x + chipW, top + height}, height / 2, c.chip, c.chipLine);
            pen.put(Pen::ui, chipText, x + chipPad, top, chipW - 2 * chipPad, height, c.accent);
        } else {
            rounded(canvas, {x, top, x + chipW, top + height}, height / 2, c.panel, c.rule);
            pen.put(Pen::ui, chipText, x + chipPad, top, chipW - 2 * chipPad, height, c.muted);
        }
    }

    void secondRow(const Language& language, float left, float right, float room, float y) {
        const auto& stats = profile.stats;
        const bool sampled = profile.size > sampleSize;
        const auto label = std::wstring(language.text(sampled ? L"Entropy (first 64 KiB)" : L"Entropy"));
        const auto value = decimalText(stats.entropy, 2, language);
        const auto unit = std::wstring(language.text(L"bits/byte"));
        const bool hot = stats.entropy > 7.5;
        std::wstring hint;
        if (hot) hint = language.text(L"Looks compressed or encrypted");
        else if (stats.entropy < 1.0) hint = language.text(L"Mostly empty or repetitive");
        const auto printable = labelled(language, L"Printable", percentText(stats.printable, language));
        const float gap = l.font, space = l.font * .35f;
        const float labelW = pen.width(Pen::ui, label), valueW = pen.width(Pen::strong, value), unitW = pen.width(Pen::ui, unit);
        const float numbers = labelW + space + valueW + space + unitW;
        const float barW = std::round(l.font * 7), barH = std::max(4.f, std::round(l.font * .45f));
        const float hintW = hint.empty() ? 0 : pen.width(Pen::ui, hint), printW = pen.width(Pen::ui, printable);
        const bool withBar = numbers + gap + barW <= room;
        const bool withPrintable = withBar && numbers + gap + barW + gap + printW <= room;
        const bool withHint = withPrintable && !hint.empty() && numbers + gap + barW + gap + hintW + gap + printW <= room;
        float x = left;
        pen.put(Pen::ui, label, x, y, room, l.step, c.muted);
        x += labelW + space;
        pen.put(Pen::strong, value, x, y, room, l.step, c.text);
        x += valueW + space;
        pen.put(Pen::ui, unit, x, y, room, l.step, c.muted);
        x += unitW + gap;
        if (withBar) {
            const float top = y + (l.step - barH) / 2, radius = barH / 2;
            rounded(canvas, {x, top, x + barW, top + barH}, radius, c.rule, c.rule);
            const float filled = std::max(barH, barW * static_cast<float>(std::min(stats.entropy, 8.0) / 8.0));
            const UINT fill = hot ? c.warning : c.accent;
            if (stats.entropy > 0) rounded(canvas, {x, top, x + filled, top + barH}, radius, fill, fill);
            x += barW + gap;
        }
        if (withHint) pen.put(Pen::ui, hint, x, y, right - x - gap - printW, l.step, hot ? c.warning : c.muted);
        if (withPrintable) pen.put(Pen::ui, printable, right - printW, y, printW + 1, l.step, c.faint);
    }
};
}

Result<PreviewPage> hexPage(const Document& doc, const Profile& profile, Viewport page, size_t first) {
    Canvas canvas(page.width, page.height);
    const bool light = lightTheme();
    const auto colors = colorsOf(light);
    const auto fonts = probeFonts();
    const auto l = layoutOf(page, profile.size, fonts.ratio);
    canvas.fill({0, 0, l.width, l.height}, colors.page);
    const size_t rows = rowCount(profile.size, l.perRow);
    size_t visible = std::min(l.capacity, rows);
    if (rows > l.capacity) first = std::min(first, rows - l.capacity);
    else first = 0;
    if (l.font < 3.f) return PreviewPage{canvas.finish(), first, 0, 0};
    Pen pen(canvas, fonts, doc.language, l.font, l.step);
    Band{l, colors, canvas, pen, doc, profile}.draw();

    const float hair = hairline(l);
    const float headTop = l.bandHeight, bodyTop = l.bodyTop;
    canvas.fill({0, headTop, l.width, bodyTop}, colors.panel);
    canvas.fill({0, bodyTop - hair, l.width, bodyTop}, colors.rule);
    const float gutterRight = std::round(l.xHex() - l.advance), glyphRule = std::round(l.xGlyph() - l.advance);
    if (profile.size == 0) {
        const auto note = std::wstring(doc.language.text(L"This file is empty"));
        pen.put(Pen::ui, note, l.margin, bodyTop + l.step, std::max(0.f, l.width - 2 * l.margin), l.step, colors.muted);
        return PreviewPage{canvas.finish(), 0, 0, 0};
    }
    const auto bytes = fetch(doc, profile.size, static_cast<uint64_t>(first) * l.perRow, visible * l.perRow);
    if (!bytes) return std::unexpected(bytes.error());
    visible = std::min(visible, rowCount(bytes->size(), l.perRow));
    const float bodyHeight = static_cast<float>(visible) * l.step;

    // The column titles.
    const float titleY = headTop, titleH = l.headHeight - hair;
    pen.put(Pen::ui, doc.language.text(L"Offset"), l.xOffset(), titleY, gutterRight - l.xOffset(), titleH, colors.muted);
    Buffer numbers(l.perRow);
    for (unsigned i = 0; i < l.perRow; ++i) numbers[i] = static_cast<std::byte>(i);
    pen.block(hexText(numbers, l.perRow), l.xHex(), titleY + (titleH - l.step) / 2, l.xGlyph() - l.xHex(), l.step, colors.muted);
    const auto decoded = std::wstring(doc.language.text(L"Decoded text"));
    if (pen.width(Pen::ui, decoded) <= l.xEnd() - l.xGlyph())
        pen.put(Pen::ui, decoded, l.xGlyph(), titleY, l.width - l.xGlyph(), titleH, colors.muted);

    // Zebra rows, the tinted offset gutter and the rules between the three columns.
    const float bottom = std::max(l.height, bodyTop + bodyHeight);
    for (size_t r = 0; r < visible; ++r) {
        if ((first + r) % 4 != 3) continue;
        const float y = bodyTop + static_cast<float>(r) * l.step;
        canvas.fill({0, y, l.width, y + l.step}, colors.stripe);
    }
    canvas.fill({0, bodyTop, gutterRight, bottom}, colors.panel);
    canvas.fill({gutterRight, bodyTop, gutterRight + hair, bottom}, colors.rule);
    canvas.fill({glyphRule, bodyTop, glyphRule + hair, bottom}, colors.rule);
    const UINT divider = mix(colors.page, colors.rule, .55f);
    for (unsigned g = 1; g < l.perRow / l.group; ++g) {
        const float x = std::round(l.xHex() + static_cast<float>(g * (3 * l.group + 1) - 1) * l.advance);
        canvas.fill({x, bodyTop, x + hair, bodyTop + bodyHeight}, divider);
    }

    // The bytes.
    const auto layers = layersOf(*bytes, visible, l.perRow, l, static_cast<uint64_t>(first) * l.perRow, true);
    const float blockHeight = static_cast<float>(visible) * l.step;
    pen.block(layers.offsets[0], l.xOffset(), bodyTop, gutterRight - l.xOffset(), blockHeight, colors.faint);
    pen.block(layers.offsets[1], l.xOffset(), bodyTop, gutterRight - l.xOffset(), blockHeight, colors.muted);
    for (size_t ink = 0; ink < 4; ++ink) {
        const UINT rgb = colors.of(static_cast<Ink>(ink));
        if (layers.usedHex[ink]) pen.block(layers.hex[ink], l.xHex(), bodyTop, l.xGlyph() - l.xHex(), blockHeight, rgb);
        if (layers.usedGlyphs[ink]) pen.block(layers.glyphs[ink], l.xGlyph(), bodyTop, l.xEnd() - l.xGlyph(), blockHeight, rgb);
    }
    return PreviewPage{canvas.finish(), first, visible, rows > l.capacity ? rows : 0};
}

// ---- The thumbnail ------------------------------------------------------------------------------------------------
Result<Bitmap> hexCard(const Document& doc, const Profile& profile, UINT side) {
    Canvas canvas(side);
    const auto colors = colorsOf(lightTheme());
    const float edge = static_cast<float>(side);
    canvas.fill({0, 0, edge, edge}, colors.page);
    const auto fonts = probeFonts();
    constexpr unsigned perRow = 8;
    const float pad = std::max(2.f, std::round(edge * .05f));
    const float cells = static_cast<float>(3 * perRow + perRow / 4 - 2);
    const float font = std::max(3.f, (edge - 2 * pad) / (cells * fonts.ratio));
    const float step = std::max(1.f, std::round(font * 1.4f));
    const float top = pad, footer = step, bottom = edge - footer;
    Pen pen(canvas, fonts, doc.language, font, step);
    const size_t rows = static_cast<size_t>(std::max(1.f, std::floor((bottom - top - pad / 2) / step)));
    const auto bytes = fetch(doc, profile.size, 0, rows * perRow);
    if (!bytes) return std::unexpected(bytes.error());
    Layout shape{};
    shape.group = 4;
    shape.perRow = perRow;
    shape.digits = 8;
    const auto layers = layersOf(*bytes, rowCount(bytes->size(), perRow), perRow, shape, 0, false);
    const float blockHeight = static_cast<float>(rowCount(bytes->size(), perRow)) * step;
    for (size_t ink = 0; ink < 4; ++ink)
        if (layers.usedHex[ink]) pen.block(layers.hex[ink], pad, top, edge - pad, blockHeight, colors.of(static_cast<Ink>(ink)));

    // The footer: what the file is on the left, its extension badge (as on the code thumbnails) on the right.
    const std::wstring label(!profile.size  ? doc.language.text(L"Empty")
                             : profile.kind ? doc.language.text(profile.kind->name)
                                            : doc.language.text(L"Binary data"));
    const size_t letters = doc.extension.size() > 1 ? doc.extension.size() - 1 : 0;
    const float badgeX = letters ? std::max(0.f, edge - font * (.62f * static_cast<float>(letters) + 1)) : edge;
    if (side >= 64) pen.put(Pen::ui, label, pad, bottom, std::max(0.f, badgeX - 2 * pad), footer, colors.muted);
    if (letters) {
        Typesetter badge(canvas, font, lightTheme(), doc.language);
        badge.extension_badge(doc.extension, edge, bottom, font, step, font * .45f);
    }
    return canvas.finish();
}
}
