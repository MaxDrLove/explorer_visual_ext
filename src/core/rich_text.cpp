#include "rich_text.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>

namespace eve::rich::text {
namespace {
constexpr float kTall = 1.0e6f;    // layout height: never the limiting dimension
constexpr float kWide = 100000.f;  // "no wrapping" width for intrinsic measurements

IDWriteFactory* factory() {
    // One factory for the whole process, never released (see the shared D2D factory in graphics.cpp).
    static IDWriteFactory* const instance = [] {
        IDWriteFactory* created{};
        THROW_IF_FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&created)));
        return created;
    }();
    return instance;
}

IDWriteFontCollection* systemFonts() {
    static IDWriteFontCollection* const instance = [] {
        IDWriteFontCollection* collection{};
        THROW_IF_FAILED(factory()->GetSystemFontCollection(&collection, FALSE));
        return collection;
    }();
    return instance;
}

bool installed(const std::wstring& name) {
    UINT32 index{};
    BOOL exists = FALSE;
    return SUCCEEDED(systemFonts()->FindFamilyName(name.c_str(), &index, &exists)) && exists;
}

// Generic keywords and the few web font names Windows has a stand-in for.
const wchar_t* alias(std::wstring_view lowered) {
    struct Item { std::wstring_view name; const wchar_t* family; };
    static constexpr Item items[] = {
        {L"sans-serif", L"Segoe UI"}, {L"system-ui", L"Segoe UI"}, {L"ui-sans-serif", L"Segoe UI"},
        {L"-apple-system", L"Segoe UI"}, {L"blinkmacsystemfont", L"Segoe UI"}, {L"ui-rounded", L"Segoe UI"},
        {L"fantasy", L"Segoe UI"}, {L"serif", L"Times New Roman"}, {L"ui-serif", L"Times New Roman"},
        {L"monospace", L"Consolas"}, {L"ui-monospace", L"Consolas"}, {L"cursive", L"Segoe Script"},
        {L"emoji", L"Segoe UI Emoji"}, {L"math", L"Cambria Math"}, {L"helvetica", L"Arial"},
        {L"times", L"Times New Roman"}, {L"courier", L"Courier New"}};
    for (const auto& item : items)
        if (item.name == lowered) return item.family;
    return nullptr;
}

std::wstring pickFamily(std::wstring_view list) {
    for (auto item : css::splitTop(list, L',', 16)) {
        item = css::trim(item);
        if (item.size() >= 2 && (item.front() == L'"' || item.front() == L'\'') && item.back() == item.front())
            item = css::trim(item.substr(1, item.size() - 2));
        if (item.empty()) continue;
        if (const auto* mapped = alias(css::lower(item))) return mapped;
        std::wstring name(item);
        if (installed(name)) return name;
    }
    return L"Segoe UI";
}

DWRITE_FONT_WEIGHT toWeight(uint16_t weight) noexcept { return static_cast<DWRITE_FONT_WEIGHT>(std::clamp<int>(weight, 1, 999)); }
DWRITE_FONT_STYLE toStyle(bool italic) noexcept { return italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL; }
float clampSize(float size) noexcept { return std::clamp(size, 1.f, 1000.f); }

class InlineObject final : public IDWriteInlineObject {
public:
    InlineObject(float width, float height, float baseline, bool keepBefore, bool keepAfter) noexcept
        : width_(width), height_(height), baseline_(baseline), keepBefore_(keepBefore), keepAfter_(keepAfter) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IDWriteInlineObject)) {
            *out = static_cast<IDWriteInlineObject*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto remaining = --refs_;
        if (remaining == 0) delete this;
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE Draw(void*, IDWriteTextRenderer*, FLOAT, FLOAT, BOOL, BOOL, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetMetrics(DWRITE_INLINE_OBJECT_METRICS* metrics) override {
        if (!metrics) return E_POINTER;
        *metrics = {width_, height_, baseline_, FALSE};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetOverhangMetrics(DWRITE_OVERHANG_METRICS* metrics) override {
        if (!metrics) return E_POINTER;
        *metrics = {};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBreakConditions(DWRITE_BREAK_CONDITION* before, DWRITE_BREAK_CONDITION* after) override {
        if (!before || !after) return E_POINTER;
        *before = keepBefore_ ? DWRITE_BREAK_CONDITION_MAY_NOT_BREAK : DWRITE_BREAK_CONDITION_NEUTRAL;
        *after = keepAfter_ ? DWRITE_BREAK_CONDITION_MAY_NOT_BREAK : DWRITE_BREAK_CONDITION_NEUTRAL;
        return S_OK;
    }
private:
    std::atomic<ULONG> refs_{1};
    float width_, height_, baseline_;
    bool keepBefore_, keepAfter_;
};

wil::com_ptr<IDWriteTextLayout> createLayout(const Ifc& ifc, float width, bool minimumObjects) {
    wil::com_ptr<IDWriteTextFormat> format;
    THROW_IF_FAILED(factory()->CreateTextFormat(resolvedFamily(ifc.family).c_str(), nullptr, toWeight(ifc.weight), toStyle(ifc.italic),
        DWRITE_FONT_STRETCH_NORMAL, clampSize(ifc.size), L"en-us", format.put()));
    const auto length = static_cast<uint32_t>(ifc.text.size());
    wil::com_ptr<IDWriteTextLayout> layout;
    THROW_IF_FAILED(factory()->CreateTextLayout(ifc.text.c_str(), length, format.get(), std::clamp(width, 1.f, kWide * 10), kTall, layout.put()));
    THROW_IF_FAILED(layout->SetWordWrapping(ifc.wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP));
    if (ifc.rtl) THROW_IF_FAILED(layout->SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT));
    DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_LEADING;
    switch (ifc.align) {
    case TextAlign::left: alignment = ifc.rtl ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING; break;
    case TextAlign::right: alignment = ifc.rtl ? DWRITE_TEXT_ALIGNMENT_LEADING : DWRITE_TEXT_ALIGNMENT_TRAILING; break;
    case TextAlign::center: alignment = DWRITE_TEXT_ALIGNMENT_CENTER; break;
    case TextAlign::justify: alignment = DWRITE_TEXT_ALIGNMENT_JUSTIFIED; break;
    case TextAlign::start: break;
    }
    THROW_IF_FAILED(layout->SetTextAlignment(alignment));

    const auto layout1 = layout.try_query<IDWriteTextLayout1>();
    for (const Run& run : ifc.runs) {
        if (run.start >= length || run.length == 0) continue;
        const DWRITE_TEXT_RANGE range{run.start, std::min(run.length, length - run.start)};
        if (run.family != ifc.family) THROW_IF_FAILED(layout->SetFontFamilyName(resolvedFamily(run.family).c_str(), range));
        if (run.size != ifc.size) THROW_IF_FAILED(layout->SetFontSize(clampSize(run.size), range));
        if (run.weight != ifc.weight) THROW_IF_FAILED(layout->SetFontWeight(toWeight(run.weight), range));
        if (run.italic != ifc.italic) THROW_IF_FAILED(layout->SetFontStyle(toStyle(run.italic), range));
        if (run.spacing != 0.f && layout1) THROW_IF_FAILED(layout1->SetCharacterSpacing(0.f, run.spacing, 0.f, range));
    }
    for (const Object& object : ifc.objects) {
        if (object.position >= length) continue;
        float w = object.width, h = object.height, baseline = object.ascent;
        if (minimumObjects) {
            w = object.fit ? 1.f : (object.minWidth >= 0 ? object.minWidth : w);
        } else if (object.fit && w > std::max(width, 1.f)) {
            const float factor = std::max(width, 1.f) / w;
            w *= factor;
            h *= factor;
            baseline *= factor;
        }
        wil::com_ptr<IDWriteInlineObject> inlineObject;
        inlineObject.attach(new InlineObject(w, h, baseline, object.keepBefore, object.keepAfter));
        THROW_IF_FAILED(layout->SetInlineObject(inlineObject.get(), DWRITE_TEXT_RANGE{object.position, 1}));
    }
    if (ifc.lineHeight >= 0) {
        if (const auto layout3 = layout.try_query<IDWriteTextLayout3>()) {
            const Font font = fontMetrics(ifc.family, ifc.size, ifc.weight, ifc.italic);
            if (font.height() > 0) {
                DWRITE_LINE_SPACING spacing{DWRITE_LINE_SPACING_METHOD_PROPORTIONAL, ifc.lineHeight / font.height(), 1.f, 0.5f,
                                            DWRITE_FONT_LINE_GAP_USAGE_DEFAULT};
                if (ifc.uniform) {
                    spacing.method = DWRITE_LINE_SPACING_METHOD_UNIFORM;
                    spacing.height = ifc.lineHeight;
                    spacing.baseline = font.ascent + (ifc.lineHeight - font.height()) * .5f;
                    spacing.leadingBefore = 0.f;
                }
                THROW_IF_FAILED(layout3->SetLineSpacing(&spacing));
            }
        }
    }
    return layout;
}

std::vector<DWRITE_HIT_TEST_METRICS> rangeRects(IDWriteTextLayout* layout, uint32_t start, uint32_t length) {
    UINT32 count = 0;
    layout->HitTestTextRange(start, length, 0.f, 0.f, nullptr, 0, &count);   // E_NOT_SUFFICIENT_BUFFER with the count
    std::vector<DWRITE_HIT_TEST_METRICS> rects(count);
    if (count == 0) return rects;
    if (FAILED(layout->HitTestTextRange(start, length, 0.f, 0.f, rects.data(), count, &count))) rects.clear();
    rects.resize(std::min<size_t>(rects.size(), count));
    return rects;
}

D2D1_COLOR_F toColor(Argb color) noexcept {
    return D2D1::ColorF(static_cast<float>((color >> 16) & 0xFF) / 255.f, static_cast<float>((color >> 8) & 0xFF) / 255.f,
                        static_cast<float>(color & 0xFF) / 255.f, static_cast<float>(color >> 24) / 255.f);
}

// Where the lines of a laid-out paragraph start (y) and their metrics.
struct LineTable {
    std::vector<DWRITE_LINE_METRICS> lines;
    std::vector<float> tops;
    [[nodiscard]] bool load(IDWriteTextLayout* layout) {
        DWRITE_TEXT_METRICS metrics{};
        if (FAILED(layout->GetMetrics(&metrics)) || metrics.lineCount == 0) return false;
        lines.resize(metrics.lineCount);
        UINT32 lineCount = 0;
        if (FAILED(layout->GetLineMetrics(lines.data(), metrics.lineCount, &lineCount))) return false;
        lines.resize(lineCount);
        tops.assign(lineCount, 0.f);
        float top = 0;
        for (size_t i = 0; i < lines.size(); ++i) {
            tops[i] = top;
            top += lines[i].height;
        }
        return !lines.empty();
    }
};

struct Span {
    float left, right;
    size_t line;
};

// One span per line for text[start, start + length): DirectWrite reports padding spacers and text runs of a line as
// separate rects.
std::vector<Span> lineSpans(IDWriteTextLayout* layout, const LineTable& table, uint32_t start, uint32_t length) {
    std::vector<Span> spans;
    for (const auto& rect : rangeRects(layout, start, length)) {
        if (rect.width <= 0) continue;
        const auto line = static_cast<size_t>(std::max<std::ptrdiff_t>(0, std::upper_bound(table.tops.begin(), table.tops.end(), rect.top + 0.5f) - table.tops.begin() - 1));
        const float right = rect.left + rect.width;
        if (!spans.empty() && spans.back().line == line && rect.left <= spans.back().right + 0.5f && right >= spans.back().left - 0.5f) {
            spans.back().left = std::min(spans.back().left, rect.left);
            spans.back().right = std::max(spans.back().right, right);
        } else {
            spans.push_back({rect.left, right, line});
        }
    }
    return spans;
}

void drawDecorations(Brushes& brushes, const Ifc& ifc, const LineTable& table, IDWriteTextLayout* layout, float ox, float oy) {
    auto* target = brushes.target();
    for (const Decoration& d : ifc.decorations) {
        const bool hasBackground = (d.background >> 24) != 0;
        const bool hasBorder = (d.border >> 24) != 0 && d.borderWidth > 0;
        if (d.length == 0 || (!hasBackground && !hasBorder)) continue;
        Font font = fontMetrics(ifc.family, ifc.size, ifc.weight, ifc.italic);
        const auto run = std::upper_bound(ifc.runs.begin(), ifc.runs.end(), d.start, [](uint32_t position, const Run& r) { return position < r.start; });
        if (run != ifc.runs.begin()) {
            const Run& r = *(run - 1);
            font = fontMetrics(r.family, r.size, r.weight, r.italic);
        }
        for (const Span& span : lineSpans(layout, table, d.start, d.length)) {
            const float baseline = table.tops[span.line] + table.lines[span.line].baseline;
            const D2D1_RECT_F area{ox + span.left, oy + baseline - font.ascent - d.top, ox + span.right, oy + baseline + font.descent + d.bottom};
            const float radius = std::min(d.radius, std::min(area.right - area.left, area.bottom - area.top) * .5f);
            const auto rounded = D2D1::RoundedRect(area, radius, radius);
            if (hasBackground) target->FillRoundedRectangle(rounded, brushes.get(d.background));
            if (hasBorder) {
                const float half = d.borderWidth * .5f;
                const auto inset = D2D1::RoundedRect(D2D1::RectF(area.left + half, area.top + half, area.right - half, area.bottom - half),
                                                     std::max(0.f, radius - half), std::max(0.f, radius - half));
                target->DrawRoundedRectangle(inset, brushes.get(d.border), d.borderWidth);
            }
        }
    }
}

// Underlines and strike-throughs sit on whole device pixels and are at least one pixel thick, so they stay crisp.
void drawLines(Brushes& brushes, const Ifc& ifc, const LineTable& table, IDWriteTextLayout* layout, float ox, float oy) {
    auto* target = brushes.target();
    const auto length = static_cast<uint32_t>(ifc.text.size());
    for (const Run& run : ifc.runs) {
        if ((!run.underline && !run.strike) || run.start >= length || run.length == 0) continue;
        const Font font = fontMetrics(run.family, run.size, run.weight, run.italic);
        for (const Span& span : lineSpans(layout, table, run.start, std::min(run.length, length - run.start))) {
            const float baseline = oy + table.tops[span.line] + table.lines[span.line].baseline;
            const float left = std::round(ox + span.left), right = std::max(left + 1.f, std::round(ox + span.right));
            const auto stripe = [&](float top, float thickness) {
                const float y = std::round(top);
                target->FillRectangle(D2D1::RectF(left, y, right, y + std::max(1.f, std::round(thickness))), brushes.get(run.color));
            };
            if (run.underline) stripe(std::max(baseline + font.underlineTop, std::floor(baseline) + 1.f), font.underlineThickness);
            if (run.strike) stripe(baseline - font.strikeTop, font.strikeThickness);
        }
    }
}
}  // namespace

const std::wstring& resolvedFamily(const std::wstring* list) {
    static std::mutex lock;
    static auto& cache = *new std::unordered_map<const std::wstring*, std::wstring>;
    const std::scoped_lock guard(lock);
    if (const auto it = cache.find(list); it != cache.end()) return it->second;
    return cache.emplace(list, list ? pickFamily(*list) : std::wstring(L"Segoe UI")).first->second;
}

namespace {
// Underline and strike-through geometry of a 100 px font, from its own metrics (sane defaults when they are unusable).
void readDecorations(const std::wstring& name, uint16_t weight, bool italic, Font& unit) {
    unit.underlineTop = 9.f;
    unit.underlineThickness = 5.f;
    unit.strikeTop = 29.f;
    unit.strikeThickness = 5.f;
    UINT32 index{};
    BOOL exists = FALSE;
    if (FAILED(systemFonts()->FindFamilyName(name.c_str(), &index, &exists)) || !exists) return;
    wil::com_ptr<IDWriteFontFamily> family;
    wil::com_ptr<IDWriteFont> font;
    if (FAILED(systemFonts()->GetFontFamily(index, family.put())) ||
        FAILED(family->GetFirstMatchingFont(toWeight(weight), DWRITE_FONT_STRETCH_NORMAL, toStyle(italic), font.put())))
        return;
    DWRITE_FONT_METRICS metrics{};
    font->GetMetrics(&metrics);
    if (metrics.designUnitsPerEm == 0) return;
    const float scale = 100.f / static_cast<float>(metrics.designUnitsPerEm);
    const auto sane = [](float value, float low, float high, float fallback) { return value >= low && value <= high ? value : fallback; };
    unit.underlineTop = sane(-static_cast<float>(metrics.underlinePosition) * scale, 2.f, 25.f, unit.underlineTop);
    unit.underlineThickness = sane(static_cast<float>(metrics.underlineThickness) * scale, 2.f, 12.f, unit.underlineThickness);
    unit.strikeTop = sane(static_cast<float>(metrics.strikethroughPosition) * scale, 10.f, 60.f, unit.strikeTop);
    unit.strikeThickness = sane(static_cast<float>(metrics.strikethroughThickness) * scale, 2.f, 12.f, unit.strikeThickness);
}
}  // namespace

Font fontMetrics(const std::wstring* family, float size, uint16_t weight, bool italic) {
    static std::mutex lock;
    static auto& cache = *new std::unordered_map<std::wstring, Font>;   // metrics of a 100 px font, keyed by family/weight/style
    const auto& name = resolvedFamily(family);
    const std::wstring key = name + L'|' + std::to_wstring(weight) + (italic ? L'i' : L'n');
    Font unit;
    {
        const std::scoped_lock guard(lock);
        const auto it = cache.find(key);
        if (it != cache.end()) {
            unit = it->second;
        } else {
            wil::com_ptr<IDWriteTextFormat> format;
            THROW_IF_FAILED(factory()->CreateTextFormat(name.c_str(), nullptr, toWeight(weight), toStyle(italic), DWRITE_FONT_STRETCH_NORMAL,
                100.f, L"en-us", format.put()));
            wil::com_ptr<IDWriteTextLayout> layout;
            THROW_IF_FAILED(factory()->CreateTextLayout(L"Mg", 2, format.get(), 1000.f, 1000.f, layout.put()));
            DWRITE_LINE_METRICS line{};
            UINT32 count = 0;
            THROW_IF_FAILED(layout->GetLineMetrics(&line, 1, &count));
            unit.ascent = line.baseline;
            unit.descent = line.height - line.baseline;
            readDecorations(name, weight, italic, unit);
            cache.emplace(key, unit);
        }
    }
    const float factor = size / 100.f;
    Font scaled;
    scaled.ascent = unit.ascent * factor;
    scaled.descent = unit.descent * factor;
    scaled.underlineTop = unit.underlineTop * factor;
    scaled.underlineThickness = unit.underlineThickness * factor;
    scaled.strikeTop = unit.strikeTop * factor;
    scaled.strikeThickness = unit.strikeThickness * factor;
    return scaled;
}

Shaped shape(const Ifc& ifc, float width) {
    Shaped out;
    if (ifc.text.empty()) return out;
    out.layout = createLayout(ifc, width, false);
    DWRITE_TEXT_METRICS metrics{};
    THROW_IF_FAILED(out.layout->GetMetrics(&metrics));
    out.width = metrics.width;
    out.height = metrics.height;
    out.lines = metrics.lineCount;
    std::vector<DWRITE_LINE_METRICS> lines(std::max<UINT32>(metrics.lineCount, 1));
    UINT32 count = 0;
    if (SUCCEEDED(out.layout->GetLineMetrics(lines.data(), static_cast<UINT32>(lines.size()), &count)) && count > 0)
        out.firstBaseline = lines[0].baseline;
    return out;
}

Intrinsic intrinsic(Ifc& ifc) {
    if (ifc.maxWidth < 0) {
        ifc.minWidth = ifc.maxWidth = 0;
        if (!ifc.text.empty()) {
            const auto wide = createLayout(ifc, kWide, false);
            DWRITE_TEXT_METRICS metrics{};
            THROW_IF_FAILED(wide->GetMetrics(&metrics));
            ifc.maxWidth = metrics.width;
            if (!ifc.wrap) {
                ifc.minWidth = ifc.maxWidth;
            } else {
                const bool fits = std::any_of(ifc.objects.begin(), ifc.objects.end(), [](const Object& o) { return o.fit; });
                const auto narrow = fits ? createLayout(ifc, kWide, true) : wide;
                float minimum = 0;
                THROW_IF_FAILED(narrow->DetermineMinWidth(&minimum));
                ifc.minWidth = std::min(minimum, ifc.maxWidth);
            }
        }
    }
    return {ifc.minWidth, ifc.maxWidth};
}

ID2D1SolidColorBrush* Brushes::get(Argb color) {
    auto it = brushes_.find(color);
    if (it == brushes_.end()) {
        wil::com_ptr<ID2D1SolidColorBrush> brush;
        THROW_IF_FAILED(target_->CreateSolidColorBrush(toColor(color), brush.put()));
        it = brushes_.emplace(color, std::move(brush)).first;
    }
    return it->second.get();
}

std::vector<D2D1_RECT_F> draw(Brushes& brushes, const Ifc& ifc, IDWriteTextLayout* layout, float x, float y) {
    std::vector<D2D1_RECT_F> objects;
    if (!layout) return objects;
    const bool lined = std::any_of(ifc.runs.begin(), ifc.runs.end(), [](const Run& run) { return run.underline || run.strike; });
    if (lined || !ifc.decorations.empty()) {
        LineTable table;
        if (table.load(layout)) {
            drawDecorations(brushes, ifc, table, layout, x, y);
            drawLines(brushes, ifc, table, layout, x, y);
        }
    }
    const auto length = static_cast<uint32_t>(ifc.text.size());
    for (const Run& run : ifc.runs) {
        if (run.start >= length || run.length == 0) continue;
        THROW_IF_FAILED(layout->SetDrawingEffect(brushes.get(run.color), DWRITE_TEXT_RANGE{run.start, std::min(run.length, length - run.start)}));
    }
    brushes.target()->DrawTextLayout(D2D1::Point2F(x, y), layout, brushes.get(0xFF000000), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    objects.reserve(ifc.objects.size());
    for (const Object& object : ifc.objects) {
        FLOAT px = 0, py = 0;
        DWRITE_HIT_TEST_METRICS metrics{};
        if (object.position < length && SUCCEEDED(layout->HitTestTextPosition(object.position, FALSE, &px, &py, &metrics)))
            objects.push_back({x + metrics.left, y + metrics.top, x + metrics.left + metrics.width, y + metrics.top + metrics.height});
        else
            objects.push_back({});
    }
    return objects;
}

std::vector<LinkBox> linkBoxes(const Ifc& ifc, IDWriteTextLayout* layout, size_t limit) {
    std::vector<LinkBox> boxes;
    LineTable table;
    if (!layout || ifc.links.empty() || !table.load(layout)) return boxes;
    const auto length = static_cast<uint32_t>(ifc.text.size());
    for (size_t i = 0; i < ifc.links.size(); ++i) {
        const Link& link = ifc.links[i];
        if (link.length == 0 || link.start >= length) continue;
        for (const Span& span : lineSpans(layout, table, link.start, std::min(link.length, length - link.start))) {
            if (boxes.size() >= limit) return boxes;
            const float top = table.tops[span.line];
            boxes.push_back({i, {span.left, top, span.right, top + table.lines[span.line].height}});
        }
    }
    return boxes;
}
}
