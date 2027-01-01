#include "rich_style.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace eve::rich {
namespace {
using css::equalsNoCase;
using css::trim;

constexpr std::wstring_view kDefaultFamily = L"\"Segoe UI\", sans-serif";
constexpr float kMediumFont = 13.f;
constexpr size_t kMaxInterned = 4096;
constexpr size_t kMaxVariables = 128;
constexpr size_t kMaxVariableChars = 16 * 1024;   // characters of names and values one element's custom properties may hold
constexpr size_t kMaxVariableMaps = 1024;         // elements that may define custom properties of their own

bool is(std::wstring_view text, std::string_view keyword) noexcept { return equalsNoCase(text, keyword); }
bool isBlank(std::wstring_view text) noexcept {
    return std::all_of(text.begin(), text.end(), [](wchar_t c) { return c == L' ' || c == L'\t' || c == L'\n' || c == L'\r' || c == L'\f'; });
}
float clampPx(float value) noexcept { return std::clamp(value, -100000.f, 100000.f); }

// ------------------------------------------------------------------------------------------------ user-agent sheets
struct Palette {
    const wchar_t *text, *muted, *link, *panel, *rule, *soft, *code, *mark;
};
constexpr Palette kLight{L"#24292F", L"#57606A", L"#0969DA", L"#F6F8FA", L"#D0D7DE", L"#D8DEE4", L"#AFB8C133", L"#FFF8C5"};
constexpr Palette kDark{L"#E6EDF3", L"#8B949E", L"#58A6FF", L"#161B22", L"#30363D", L"#21262D", L"#6E768166", L"#BB800940"};

constexpr std::wstring_view kBaseSheet = LR"css(
html { display: block; color: $text; font: 13px/1.5 "Segoe UI", sans-serif }
body { display: block; margin: 12px 16px }
head, script, style, title, meta, link, base, template, noscript, datalist, area, param, source, track, rp, map,
    col, colgroup, [hidden], dialog:not([open]) { display: none }
address, article, aside, blockquote, center, dd, details, dir, div, dl, dt, fieldset, figcaption, figure, footer, form,
    h1, h2, h3, h4, h5, h6, header, hgroup, hr, legend, main, menu, nav, ol, optgroup, p, pre, search, section, ul, xmp,
    listing, plaintext { display: block }
li, summary { display: list-item }
p { margin: 1em 0 }
h1 { font-size: 2em; margin: .67em 0 }
h2 { font-size: 1.5em; margin: .83em 0 }
h3 { font-size: 1.17em; margin: 1em 0 }
h4 { margin: 1.33em 0 }
h5 { font-size: .83em; margin: 1.67em 0 }
h6 { font-size: .67em; margin: 2.33em 0 }
h1, h2, h3, h4, h5, h6 { font-weight: 600; line-height: 1.3 }
ul, ol, dl, menu, dir { margin: 1em 0 }
ul, ol, menu, dir { padding-left: 2em }
ul, menu, dir { list-style-type: disc }
ol { list-style-type: decimal }
ul ul, ol ul { list-style-type: circle }
ul ul ul, ul ol ul, ol ul ul, ol ol ul { list-style-type: square }
ul ul, ul ol, ol ul, ol ol { margin: 0 }
dd { margin: 0 0 0 2.5em }
blockquote { margin: 1em 0; padding: .1em 1em; border-left: 3px solid $rule; color: $muted }
pre, xmp, listing, plaintext { margin: 1em 0; padding: 10px 12px; background: $panel; border: 1px solid $soft;
    border-radius: 6px; font: 12px/1.45 Consolas, monospace; white-space: pre; overflow: auto }
code, kbd, samp, tt { font-family: Consolas, monospace; font-size: .92em }
:not(pre) > code { background: $code; padding: .12em .35em; border-radius: 5px }
pre code, pre kbd, pre samp, pre tt { font-size: 1em }
kbd { border: 1px solid $rule; border-radius: 4px; padding: .05em .4em; background: $panel }
mark { background: $mark; color: inherit }
a[href] { color: $link; text-decoration: underline }
b, strong, th { font-weight: 600 }
i, em, cite, var, dfn { font-style: italic }
u, ins { text-decoration: underline }
s, strike, del { text-decoration: line-through }
small { font-size: .85em }
big { font-size: 1.2em }
sub { font-size: .78em; vertical-align: sub }
sup { font-size: .78em; vertical-align: super }
hr { margin: 8px 0; border: 0; border-top: 1px solid $rule; height: 0 }
img { max-width: 100% }
table { display: table; border-spacing: 2px; text-indent: 0 }
thead, tfoot, tbody { display: table-row-group; vertical-align: middle }
tr { display: table-row; vertical-align: inherit }
td, th { display: table-cell; padding: 2px 5px; vertical-align: inherit }
th { text-align: center }
caption { display: table-caption; text-align: center }
summary { list-style-type: disclosure-open; padding-left: 1.3em }
fieldset { margin: 0 2px; padding: .35em .75em .6em; border: 1px solid $rule }
legend { padding: 0 2px }
figure { margin: 1em 24px }
center { text-align: -webkit-center }
nobr { white-space: nowrap }
button { display: inline-block; padding: 2px 10px; border: 1px solid $rule; border-radius: 4px; background: $panel }
[dir=rtl] { direction: rtl }
[dir=ltr] { direction: ltr }
)css";

constexpr std::wstring_view kMarkdownSheet = LR"css(
body { margin: 0 auto; padding: 12px 16px 20px; max-width: 880px }
body > :first-child { margin-top: 0 }
p, blockquote, ul, ol, dl, table, pre, details, figure { margin: 0 0 13px }
h1, h2, h3, h4, h5, h6 { margin: 1.4em 0 .6em; line-height: 1.25 }
h1 { font-size: 1.8em; padding-bottom: .3em; border-bottom: 1px solid $soft }
h2 { font-size: 1.4em; padding-bottom: .3em; border-bottom: 1px solid $soft }
h3 { font-size: 1.15em }
h4 { font-size: 1em }
h5 { font-size: .92em }
h6 { font-size: .85em; color: $muted }
hr { margin: 20px 0; border: 0; border-top: 4px solid $rule }
a[href] { text-decoration: none }
blockquote { padding: 0 1em; border-left: 3px solid $rule; color: $muted }
blockquote > :first-child { margin-top: 0 }
blockquote > :last-child { margin-bottom: 0 }
ul, ol { padding-left: 2em }
ul ul, ul ol, ol ul, ol ol { margin: 0 }
li + li { margin-top: .25em }
li > p { margin-top: 13px }
.task-list-item { list-style-type: none }
pre { padding: 12px 14px; border: 0 }
:not(pre) > code { padding: .15em .4em }
table { border-collapse: collapse; border-spacing: 0 }
th, td { padding: 5px 12px; border: 1px solid $rule }
th { text-align: left }
tr:nth-child(2n) { background: $panel }
dt { margin-top: 13px; font-weight: 600; font-style: italic }
dd { margin: 0 0 13px; padding: 0 1em }
details > summary { font-weight: 600 }
)css";

std::wstring expand(std::wstring_view css, const Palette& palette) {
    std::wstring out;
    out.reserve(css.size() + 512);
    for (size_t i = 0; i < css.size(); ++i) {
        if (css[i] != L'$') { out.push_back(css[i]); continue; }
        size_t j = i + 1;
        while (j < css.size() && css[j] >= L'a' && css[j] <= L'z') ++j;
        const auto name = css.substr(i + 1, j - i - 1);
        const wchar_t* value = name == L"text" ? palette.text : name == L"muted" ? palette.muted : name == L"link" ? palette.link
            : name == L"panel" ? palette.panel : name == L"rule" ? palette.rule : name == L"soft" ? palette.soft
            : name == L"code" ? palette.code : name == L"mark" ? palette.mark : L"";
        out.append(value);
        i = j - 1;
    }
    return out;
}

const css::Sheet& userAgentSheet(bool dark, bool markdown) {
    static std::mutex lock;
    static std::array<std::unique_ptr<css::Sheet>, 4> cache;
    const std::scoped_lock guard(lock);
    auto& slot = cache[(dark ? 2u : 0u) + (markdown ? 1u : 0u)];
    if (!slot) {
        slot = std::make_unique<css::Sheet>();
        const auto& palette = dark ? kDark : kLight;
        const css::Media media{};
        slot->parse(expand(kBaseSheet, palette), media, css::Origin::agent);
        if (markdown) slot->parse(expand(kMarkdownSheet, palette), media, css::Origin::agent);
    }
    return *slot;
}

// ------------------------------------------------------------------------------------------------ property table
enum class K : uint8_t {
    color, family, size, weight, slant, decoration, lineHeight, letterSpacing, align, indent, transform, space, wordBreak,
    wrapWord, listStyle, visibility, direction, collapse, spacing, display, background, backgroundImage, margin, padding,
    borderWidth, borderStyle, borderColor, border, radius, width, minWidth, maxWidth, height, minHeight, maxHeight, sizing,
    floating, vertical, overflow, opacity, captionSide, flexDirection, flexWrap, flexFlow, flex, flexGrow, flexShrink,
    flexBasis, justify, alignItems, alignSelf, gap, gridColumns, font, position, offset
};
// side: 0..3 one side (top, right, bottom, left), 4 all four, 5 left + right, 6 top + bottom; gap: 0 row, 1 column, 4 both.
struct Entry {
    K kind{};
    uint8_t side{};
};

const std::unordered_map<std::string, Entry>& properties() {
    static const auto table = [] {
        std::unordered_map<std::string, Entry> m;
        const auto add = [&m](const std::string& name, K kind, uint8_t side = 0) { m.emplace(name, Entry{kind, side}); };
        add("color", K::color);
        add("font-family", K::family);
        add("font-size", K::size);
        add("font-weight", K::weight);
        add("font-style", K::slant);
        add("font", K::font);
        add("text-decoration", K::decoration);
        add("text-decoration-line", K::decoration);
        add("line-height", K::lineHeight);
        add("letter-spacing", K::letterSpacing);
        add("text-align", K::align);
        add("text-indent", K::indent);
        add("text-transform", K::transform);
        add("white-space", K::space);
        add("word-break", K::wordBreak);
        add("overflow-wrap", K::wrapWord);
        add("word-wrap", K::wrapWord);
        add("list-style", K::listStyle);
        add("list-style-type", K::listStyle);
        add("visibility", K::visibility);
        add("direction", K::direction);
        add("border-collapse", K::collapse);
        add("border-spacing", K::spacing);
        add("display", K::display);
        add("background", K::background);
        add("background-color", K::background);
        add("background-image", K::backgroundImage);
        static constexpr const char* sides[] = {"top", "right", "bottom", "left"};
        for (uint8_t i = 0; i < 4; ++i) {
            const std::string s = sides[i];
            add("margin-" + s, K::margin, i);
            add("padding-" + s, K::padding, i);
            add("border-" + s + "-width", K::borderWidth, i);
            add("border-" + s + "-style", K::borderStyle, i);
            add("border-" + s + "-color", K::borderColor, i);
            add("border-" + s, K::border, i);
        }
        for (const char* family : {"margin", "padding"}) {
            const std::string f = family;
            const K kind = f == "margin" ? K::margin : K::padding;
            add(f, kind, 4);
            add(f + "-inline", kind, 5);
            add(f + "-block", kind, 6);
            add(f + "-inline-start", kind, 3);
            add(f + "-inline-end", kind, 1);
            add(f + "-block-start", kind, 0);
            add(f + "-block-end", kind, 2);
        }
        add("border-width", K::borderWidth, 4);
        add("border-style", K::borderStyle, 4);
        add("border-color", K::borderColor, 4);
        add("border", K::border, 4);
        for (const char* name : {"border-radius", "border-top-left-radius", "border-top-right-radius",
                                 "border-bottom-left-radius", "border-bottom-right-radius"})
            add(name, K::radius);
        add("width", K::width);
        add("inline-size", K::width);
        add("min-width", K::minWidth);
        add("min-inline-size", K::minWidth);
        add("max-width", K::maxWidth);
        add("max-inline-size", K::maxWidth);
        add("height", K::height);
        add("block-size", K::height);
        add("min-height", K::minHeight);
        add("min-block-size", K::minHeight);
        add("max-height", K::maxHeight);
        add("max-block-size", K::maxHeight);
        add("box-sizing", K::sizing);
        add("float", K::floating);
        add("vertical-align", K::vertical);
        add("overflow", K::overflow);
        add("overflow-x", K::overflow);
        add("overflow-y", K::overflow);
        add("opacity", K::opacity);
        add("caption-side", K::captionSide);
        add("flex-direction", K::flexDirection);
        add("flex-wrap", K::flexWrap);
        add("flex-flow", K::flexFlow);
        add("flex", K::flex);
        add("flex-grow", K::flexGrow);
        add("flex-shrink", K::flexShrink);
        add("flex-basis", K::flexBasis);
        add("justify-content", K::justify);
        add("align-items", K::alignItems);
        add("align-self", K::alignSelf);
        add("gap", K::gap, 4);
        add("grid-gap", K::gap, 4);
        add("row-gap", K::gap, 0);
        add("grid-row-gap", K::gap, 0);
        add("column-gap", K::gap, 1);
        add("grid-column-gap", K::gap, 1);
        add("grid-template-columns", K::gridColumns);
        add("position", K::position);
        add("left", K::offset);
        add("top", K::offset);
        return m;
    }();
    return table;
}

bool inheritedKind(K kind) noexcept {
    switch (kind) {
    case K::color: case K::family: case K::size: case K::weight: case K::slant: case K::decoration: case K::lineHeight:
    case K::letterSpacing: case K::align: case K::indent: case K::transform: case K::space: case K::wordBreak:
    case K::wrapWord: case K::listStyle: case K::visibility: case K::direction: case K::collapse: case K::spacing: case K::font:
        return true;
    default:
        return false;
    }
}

template <class F>
void forSides(uint8_t side, F&& fn) {
    switch (side) {
    case 4: for (int i = 0; i < 4; ++i) fn(i); break;
    case 5: fn(1); fn(3); break;
    case 6: fn(0); fn(2); break;
    default: if (side < 4) fn(static_cast<int>(side)); break;
    }
}

// Splits a 1-4 value box list (margin: a b c d) for the sides `side` selects; false when the token count is invalid.
bool expandSides(uint8_t side, std::wstring_view value, std::array<std::wstring_view, 4>& out, std::array<bool, 4>& has) {
    const auto t = css::splitSpace(value, 8);
    has = {};
    if (t.empty()) return false;
    if (side < 4) {
        if (t.size() != 1) return false;
        out[side] = t[0];
        has[side] = true;
    } else if (side == 4) {
        if (t.size() > 4) return false;
        const auto a = t[0], b = t.size() > 1 ? t[1] : a, c = t.size() > 2 ? t[2] : a, d = t.size() > 3 ? t[3] : b;
        out = {a, b, c, d};
        has = {true, true, true, true};
    } else {
        if (t.size() > 2) return false;
        const auto second = t.size() > 1 ? t[1] : t[0];
        if (side == 5) { out[3] = t[0]; out[1] = second; has[3] = has[1] = true; }
        else { out[0] = t[0]; out[2] = second; has[0] = has[2] = true; }
    }
    return true;
}

std::optional<Argb> colorOf(std::wstring_view value, bool dark) {
    if (is(value, "currentcolor")) return kCurrentColor;
    return css::parseColor(value, dark);
}

std::optional<LineStyle> lineStyleOf(std::wstring_view v) {
    if (is(v, "none") || is(v, "hidden")) return LineStyle::none;
    if (is(v, "solid") || is(v, "groove") || is(v, "ridge") || is(v, "inset") || is(v, "outset")) return LineStyle::solid;
    if (is(v, "dashed")) return LineStyle::dashed;
    if (is(v, "dotted")) return LineStyle::dotted;
    if (is(v, "double")) return LineStyle::doubled;
    return std::nullopt;
}

std::optional<ListType> listTypeOf(std::wstring_view v) {
    struct Item { const char* name; ListType type; };
    static constexpr Item items[] = {
        {"none", ListType::none}, {"disc", ListType::disc}, {"circle", ListType::circle}, {"square", ListType::square},
        {"decimal", ListType::decimal}, {"decimal-leading-zero", ListType::decimalZero},
        {"lower-alpha", ListType::lowerAlpha}, {"lower-latin", ListType::lowerAlpha},
        {"upper-alpha", ListType::upperAlpha}, {"upper-latin", ListType::upperAlpha},
        {"lower-roman", ListType::lowerRoman}, {"upper-roman", ListType::upperRoman}, {"lower-greek", ListType::lowerGreek},
        {"disclosure-open", ListType::disclosure}, {"disclosure-closed", ListType::disclosure}};
    for (const auto& item : items)
        if (is(v, item.name)) return item.type;
    return std::nullopt;
}

std::optional<Display> displayOf(std::wstring_view v) {
    const auto parts = css::splitSpace(v, 4);
    if (parts.empty() || parts.size() > 2) return std::nullopt;
    if (parts.size() == 2) {
        const bool outerInline = is(parts[0], "inline") || is(parts[1], "inline");
        const auto inner = is(parts[0], "inline") || is(parts[0], "block") ? parts[1] : parts[0];
        if (is(inner, "flow-root")) return outerInline ? Display::inlineBlock : Display::block;
        if (is(inner, "flex")) return outerInline ? Display::inlineFlex : Display::flex;
        if (is(inner, "grid")) return outerInline ? Display::inlineBlock : Display::grid;
        if (is(inner, "table")) return outerInline ? Display::inlineTable : Display::table;
        if (is(inner, "flow")) return outerInline ? Display::inlined : Display::block;
        if (is(inner, "list-item")) return Display::listItem;
        return std::nullopt;
    }
    struct Item { const char* name; Display display; };
    static constexpr Item items[] = {
        {"none", Display::none}, {"block", Display::block}, {"inline", Display::inlined}, {"inline-block", Display::inlineBlock},
        {"list-item", Display::listItem}, {"table", Display::table}, {"inline-table", Display::inlineTable},
        {"table-row-group", Display::rowGroup}, {"table-header-group", Display::rowGroup},
        {"table-footer-group", Display::rowGroup}, {"table-row", Display::row}, {"table-cell", Display::cell},
        {"table-caption", Display::caption}, {"table-column", Display::none}, {"table-column-group", Display::none},
        {"flex", Display::flex}, {"-webkit-flex", Display::flex}, {"-webkit-box", Display::flex},
        {"inline-flex", Display::inlineFlex}, {"-webkit-inline-flex", Display::inlineFlex},
        {"-webkit-inline-box", Display::inlineFlex}, {"grid", Display::grid}, {"inline-grid", Display::inlineBlock},
        {"contents", Display::contents}, {"flow-root", Display::block}, {"run-in", Display::block},
        {"ruby", Display::inlined}, {"ruby-text", Display::inlined}, {"ruby-base", Display::inlined}};
    for (const auto& item : items)
        if (is(parts[0], item.name)) return item.display;
    return std::nullopt;
}

// First colour stop of a gradient: the closest flat colour a static renderer can use.
std::optional<Argb> gradientColor(std::wstring_view value, bool dark) {
    const auto open = value.find(L'(');
    const auto close = value.rfind(L')');
    if (open == value.npos || close == value.npos || close <= open || value.find(L"gradient") == value.npos) return std::nullopt;
    for (const auto arg : css::splitTop(value.substr(open + 1, close - open - 1), L',', 16)) {
        const auto parts = css::splitSpace(trim(arg), 4);
        if (parts.empty()) continue;
        if (const auto c = colorOf(parts[0], dark); c && *c != kCurrentColor) return c;
    }
    return std::nullopt;
}

class Applier {
public:
    Applier(Style& style, const Style& parent, const Style& initial, const Environment& environment, float rootFont, size_t& variableMaps)
        : style_(style), parent_(parent), initial_(initial), env_(environment), root_(rootFont), em_(parent.fontSize), maps_(variableMaps) {}

    void useOwnFontSize() noexcept { em_ = style_.fontSize; }

    // `early` selects the first cascade pass: custom properties, colour and font size. Everything else follows once the
    // element's own font size is known, so em units resolve against it.
    void apply(const css::Declaration& d, bool early) {
        const std::string& name = d.property;
        const bool custom = name.size() > 2 && name[0] == '-' && name[1] == '-';
        const bool first = custom || name == "color" || name == "font-size" || name == "font";
        if (early) {
            if (!first) return;
        } else if (first && name != "font") {
            return;
        }
        if (custom) { defineVariable(name, d.value); return; }
        const auto& table = properties();
        const auto it = table.find(name);
        if (it == table.end()) return;
        const Entry entry = it->second;
        std::wstring resolved;
        std::wstring_view value = trim(d.value);
        if (css::hasVar(value)) {
            auto substituted = css::substituteVars(value, variables());
            if (!substituted) return;
            resolved = std::move(*substituted);
            value = trim(resolved);
        }
        if (value.empty()) return;
        if (is(value, "inherit")) { copy(entry, parent_); return; }
        if (is(value, "initial")) { copy(entry, initial_); return; }
        if (is(value, "unset") || is(value, "revert") || is(value, "revert-layer")) {
            copy(entry, inheritedKind(entry.kind) ? parent_ : initial_);
            return;
        }
        set(entry, value, early);
    }

    void finish() {
        Style& s = style_;
        for (int i = 0; i < 4; ++i) {
            if (s.borderStyle[i] == LineStyle::none) s.borderWidth[i] = 0;
            if (s.borderColor[i] == kCurrentColor) s.borderColor[i] = s.color;
        }
        if (s.background == kCurrentColor) s.background = s.color;
        if (s.opacity < 1.f) {
            s.color = fade(s.color, s.opacity);
            s.background = fade(s.background, s.opacity);
            for (auto& c : s.borderColor) c = fade(c, s.opacity);
            if (s.opacity <= 0.f) s.hidden = true;
        }
        if (s.floating != Float::none && (s.display == Display::inlined || s.display == Display::inlineBlock || s.display == Display::listItem))
            s.display = Display::block;
        if (positioned_ && offscreen_) s.display = Display::none;
        if (own_) s.vars = std::make_shared<const css::VarMap>(std::move(*own_));
    }

private:
    static Argb fade(Argb color, float opacity) noexcept {
        const auto alpha = static_cast<uint32_t>(std::lround(static_cast<float>(color >> 24) * std::clamp(opacity, 0.f, 1.f)));
        return (color & 0x00FFFFFFu) | (alpha << 24);
    }

    [[nodiscard]] css::UnitContext unit(float percentBase = 0) const noexcept {
        return {em_, root_, env_.viewportWidth, env_.viewportHeight, percentBase};
    }
    [[nodiscard]] const css::VarMap& variables() const {
        static const css::VarMap none;
        if (own_) return *own_;
        return parent_.vars ? *parent_.vars : none;
    }
    void defineVariable(const std::string& name, const std::wstring& value) {
        if (value.size() > 4096) return;
        if (!own_) {
            if (maps_ >= kMaxVariableMaps) return;
            ++maps_;
            own_ = parent_.vars ? *parent_.vars : css::VarMap{};
        }
        if (own_->size() >= kMaxVariables && !own_->contains(name)) return;
        size_t chars = name.size() + value.size();
        for (const auto& [key, text] : *own_)
            if (key != name) chars += key.size() + text.size();
        if (chars > kMaxVariableChars) return;
        (*own_)[name] = value;
    }

    [[nodiscard]] std::optional<Len> lengthOf(std::wstring_view v, bool allowAuto) const {
        if (is(v, "auto") || is(v, "none") || is(v, "normal")) return allowAuto ? std::optional<Len>{Len{}} : std::nullopt;
        // min()/max()/clamp() compare against the page width: exact for top-level boxes, a fair guess for nested ones.
        const auto l = css::parseLength(v, unit(env_.viewportWidth));
        if (!l.valid) return std::nullopt;
        return Len{clampPx(l.px), std::clamp(l.pct, -10000.f, 10000.f), true};
    }
    [[nodiscard]] std::optional<float> pixelsOf(std::wstring_view v) const {
        const auto l = css::parseLength(v, unit());
        if (!l.valid || l.pct != 0) return std::nullopt;
        return clampPx(l.px);
    }

    [[nodiscard]] std::optional<float> fontSizeOf(std::wstring_view v) const {
        struct Keyword { const char* name; float factor; };
        static constexpr Keyword keywords[] = {{"xx-small", 9.f / 16}, {"x-small", 10.f / 16}, {"small", 13.f / 16}, {"medium", 1.f},
                                               {"large", 18.f / 16}, {"x-large", 1.5f}, {"xx-large", 2.f}, {"xxx-large", 3.f}};
        for (const auto& k : keywords)
            if (is(v, k.name)) return kMediumFont * k.factor;
        if (is(v, "smaller")) return parent_.fontSize / 1.2f;
        if (is(v, "larger")) return parent_.fontSize * 1.2f;
        const auto l = css::parseLength(v, unit(parent_.fontSize));
        if (!l.valid) return std::nullopt;
        const float px = l.px + l.pct * .01f * parent_.fontSize;
        if (!(px >= 0)) return std::nullopt;
        return std::min(px, 1000.f);
    }

    [[nodiscard]] std::optional<uint16_t> weightOf(std::wstring_view v) const {
        if (is(v, "normal")) return uint16_t{400};
        if (is(v, "bold")) return uint16_t{700};
        if (is(v, "bolder")) return static_cast<uint16_t>(parent_.weight < 400 ? 400 : parent_.weight < 600 ? 700 : 900);
        if (is(v, "lighter")) return static_cast<uint16_t>(parent_.weight > 700 ? 700 : parent_.weight > 500 ? 400 : 100);
        const auto n = css::parseNumber(v);
        if (!n || *n < 1 || *n > 1000) return std::nullopt;
        return static_cast<uint16_t>(*n);
    }

    // Resolves a line-height value: normal, a multiplier, a length or a percentage of the element's own font size.
    bool setLineHeight(std::wstring_view v) {
        if (is(v, "normal")) { style_.lineHeight = -1; style_.lineHeightNumber = true; return true; }
        if (const auto n = css::parseNumber(v)) {
            if (*n < 0) return false;
            style_.lineHeight = std::min(*n, 100.f);
            style_.lineHeightNumber = true;
            return true;
        }
        const auto l = css::parseLength(v, unit(style_.fontSize));
        if (!l.valid) return false;
        const float px = l.px + l.pct * .01f * style_.fontSize;
        if (!(px >= 0)) return false;
        style_.lineHeight = std::min(px, 10000.f);
        style_.lineHeightNumber = false;
        return true;
    }

    void copy(const Entry& e, const Style& f) {
        Style& s = style_;
        switch (e.kind) {
        case K::color: s.color = f.color; break;
        case K::family: s.family = f.family; break;
        case K::size: s.fontSize = f.fontSize; break;
        case K::weight: s.weight = f.weight; break;
        case K::slant: s.italic = f.italic; break;
        case K::decoration: s.underline = f.underline; s.strike = f.strike; break;
        case K::lineHeight: s.lineHeight = f.lineHeight; s.lineHeightNumber = f.lineHeightNumber; break;
        case K::letterSpacing: s.letterSpacing = f.letterSpacing; break;
        case K::align: s.align = f.align; s.alignBlocks = f.alignBlocks; break;
        case K::indent: s.indent = f.indent; break;
        case K::transform: s.transform = f.transform; break;
        case K::space: s.space = f.space; break;
        case K::wordBreak: s.breakAll = f.breakAll; break;
        case K::wrapWord: s.breakWord = f.breakWord; break;
        case K::listStyle: s.listType = f.listType; break;
        case K::visibility: s.hidden = f.hidden; break;
        case K::direction: s.rtl = f.rtl; break;
        case K::collapse: s.collapse = f.collapse; break;
        case K::spacing: s.spacingX = f.spacingX; s.spacingY = f.spacingY; break;
        case K::font:
            s.family = f.family; s.fontSize = f.fontSize; s.weight = f.weight; s.italic = f.italic;
            s.lineHeight = f.lineHeight; s.lineHeightNumber = f.lineHeightNumber;
            break;
        case K::display: s.display = f.display; break;
        case K::background: case K::backgroundImage: s.background = f.background; break;
        case K::margin: forSides(e.side, [&](int i) { s.margin[i] = f.margin[i]; }); break;
        case K::padding: forSides(e.side, [&](int i) { s.padding[i] = f.padding[i]; }); break;
        case K::borderWidth: forSides(e.side, [&](int i) { s.borderWidth[i] = f.borderWidth[i]; }); break;
        case K::borderStyle: forSides(e.side, [&](int i) { s.borderStyle[i] = f.borderStyle[i]; }); break;
        case K::borderColor: forSides(e.side, [&](int i) { s.borderColor[i] = f.borderColor[i]; }); break;
        case K::border:
            forSides(e.side, [&](int i) { s.borderWidth[i] = f.borderWidth[i]; s.borderStyle[i] = f.borderStyle[i]; s.borderColor[i] = f.borderColor[i]; });
            break;
        case K::radius: s.radius = f.radius; s.radiusPct = f.radiusPct; break;
        case K::width: s.width = f.width; break;
        case K::minWidth: s.minWidth = f.minWidth; break;
        case K::maxWidth: s.maxWidth = f.maxWidth; break;
        case K::height: s.height = f.height; break;
        case K::minHeight: s.minHeight = f.minHeight; break;
        case K::maxHeight: s.maxHeight = f.maxHeight; break;
        case K::sizing: s.borderBox = f.borderBox; break;
        case K::floating: s.floating = f.floating; break;
        case K::vertical: s.vertical = f.vertical; break;
        case K::overflow: s.clip = f.clip; break;
        case K::opacity: s.opacity = f.opacity; break;
        case K::captionSide: s.captionBottom = f.captionBottom; break;
        case K::flexDirection: s.flexColumn = f.flexColumn; break;
        case K::flexWrap: s.flexWrap = f.flexWrap; break;
        case K::flexFlow: s.flexColumn = f.flexColumn; s.flexWrap = f.flexWrap; break;
        case K::flex: s.flexGrow = f.flexGrow; s.flexShrink = f.flexShrink; s.flexBasis = f.flexBasis; break;
        case K::flexGrow: s.flexGrow = f.flexGrow; break;
        case K::flexShrink: s.flexShrink = f.flexShrink; break;
        case K::flexBasis: s.flexBasis = f.flexBasis; break;
        case K::justify: s.justify = f.justify; break;
        case K::alignItems: s.alignItems = f.alignItems; break;
        case K::alignSelf: s.alignSelf = f.alignSelf; break;
        case K::gap:
            if (e.side != 1) s.gapRow = f.gapRow;
            if (e.side != 0) s.gapColumn = f.gapColumn;
            break;
        case K::gridColumns: s.gridColumns = f.gridColumns; break;
        case K::position: case K::offset: break;
        }
    }

    void set(const Entry& e, std::wstring_view v, bool early) {
        Style& s = style_;
        switch (e.kind) {
        case K::color:
            if (is(v, "currentcolor")) s.color = parent_.color;
            else if (const auto c = css::parseColor(v, env_.dark)) s.color = *c;
            break;
        case K::family:
            if (v.size() <= 1024) s.family = intern(v);
            break;
        case K::size:
            if (const auto size = fontSizeOf(v)) s.fontSize = *size;
            break;
        case K::weight:
            if (const auto w = weightOf(v)) s.weight = *w;
            break;
        case K::slant:
            if (is(v, "normal")) s.italic = false;
            else if (is(v, "italic") || css::startsWithNoCase(v, "oblique")) s.italic = true;
            break;
        case K::decoration: {
            bool under = false, strike = false;
            for (const auto token : css::splitSpace(v, 8)) {
                if (is(token, "underline")) under = true;
                else if (is(token, "line-through")) strike = true;
            }
            s.underline = under;
            s.strike = strike;
            break;
        }
        case K::lineHeight: setLineHeight(v); break;
        case K::letterSpacing:
            if (is(v, "normal")) s.letterSpacing = 0;
            else if (const auto px = pixelsOf(v)) s.letterSpacing = std::clamp(*px, -20.f, 100.f);
            break;
        case K::align:
            if (is(v, "left") || is(v, "start") || is(v, "match-parent")) { s.align = TextAlign::left; s.alignBlocks = false; }
            else if (is(v, "right") || is(v, "end")) { s.align = TextAlign::right; s.alignBlocks = false; }
            else if (is(v, "center")) { s.align = TextAlign::center; s.alignBlocks = false; }
            else if (is(v, "-webkit-center") || is(v, "-moz-center")) { s.align = TextAlign::center; s.alignBlocks = true; }
            else if (is(v, "justify")) { s.align = TextAlign::justify; s.alignBlocks = false; }
            break;
        case K::indent:
            if (const auto l = lengthOf(v, false)) s.indent = *l;
            break;
        case K::transform:
            if (is(v, "uppercase")) s.transform = Transform::upper;
            else if (is(v, "lowercase")) s.transform = Transform::lower;
            else if (is(v, "capitalize")) s.transform = Transform::capitalize;
            else if (is(v, "none")) s.transform = Transform::none;
            break;
        case K::space:
            if (is(v, "normal")) s.space = WhiteSpace::normal;
            else if (is(v, "nowrap")) s.space = WhiteSpace::nowrap;
            else if (is(v, "pre")) s.space = WhiteSpace::pre;
            else if (is(v, "pre-wrap") || is(v, "break-spaces")) s.space = WhiteSpace::preWrap;
            else if (is(v, "pre-line")) s.space = WhiteSpace::preLine;
            break;
        case K::wordBreak:
            s.breakAll = is(v, "break-all");
            if (is(v, "break-word")) s.breakWord = true;
            break;
        case K::wrapWord:
            s.breakWord = is(v, "break-word") || is(v, "anywhere");
            break;
        case K::listStyle:
            for (const auto token : css::splitSpace(v, 8))
                if (const auto type = listTypeOf(token)) { s.listType = *type; break; }
            break;
        case K::visibility:
            s.hidden = is(v, "hidden") || is(v, "collapse");
            break;
        case K::direction:
            s.rtl = is(v, "rtl");
            break;
        case K::collapse:
            s.collapse = is(v, "collapse");
            break;
        case K::spacing: {
            const auto t = css::splitSpace(v, 4);
            if (t.empty() || t.size() > 2) break;
            const auto x = pixelsOf(t[0]);
            const auto y = pixelsOf(t.size() > 1 ? t[1] : t[0]);
            if (x && y && *x >= 0 && *y >= 0) { s.spacingX = std::min(*x, 100.f); s.spacingY = std::min(*y, 100.f); }
            break;
        }
        case K::display:
            if (const auto d = displayOf(v)) s.display = *d;
            break;
        case K::background: {
            Argb color = 0;
            bool invalid = false;   // a token that is written like a colour but is not one voids the whole declaration
            for (const auto token : css::splitSpace(v, 16)) {
                if (const auto c = colorOf(token, env_.dark)) { color = *c; break; }
                if (const auto g = gradientColor(token, env_.dark)) { color = *g; break; }
                invalid = invalid || (!token.empty() && (token.front() == L'#' || css::startsWithNoCase(token, "rgb") || css::startsWithNoCase(token, "hsl")));
            }
            if (!invalid) s.background = color;
            break;
        }
        case K::backgroundImage:
            if (s.background >> 24 == 0)
                if (const auto g = gradientColor(v, env_.dark)) s.background = *g;
            break;
        case K::margin: case K::padding: {
            std::array<std::wstring_view, 4> values{};
            std::array<bool, 4> has{};
            if (!expandSides(e.side, v, values, has)) break;
            std::array<Len, 4> parsed{};
            bool ok = true;
            for (size_t i = 0; i < 4 && ok; ++i) {
                if (!has[i]) continue;
                const auto l = lengthOf(values[i], e.kind == K::margin);
                if (!l || (e.kind == K::padding && ((l->px < 0) || (l->pct < 0)))) ok = false;
                else parsed[i] = *l;
            }
            if (!ok) break;
            for (int i = 0; i < 4; ++i) {
                if (!has[static_cast<size_t>(i)]) continue;
                (e.kind == K::margin ? s.margin[i] : s.padding[i]) = parsed[static_cast<size_t>(i)];
            }
            break;
        }
        case K::borderWidth: case K::borderStyle: case K::borderColor: {
            std::array<std::wstring_view, 4> values{};
            std::array<bool, 4> has{};
            if (!expandSides(e.side, v, values, has)) break;
            for (int i = 0; i < 4; ++i) {
                const auto index = static_cast<size_t>(i);
                if (!has[index]) continue;
                if (e.kind == K::borderWidth) { if (const auto w = borderWidthOf(values[index])) s.borderWidth[i] = *w; }
                else if (e.kind == K::borderStyle) { if (const auto l = lineStyleOf(values[index])) s.borderStyle[i] = *l; }
                else if (const auto c = colorOf(values[index], env_.dark)) s.borderColor[i] = *c;
            }
            break;
        }
        case K::border: {
            float width = 3;
            LineStyle line = LineStyle::none;
            Argb color = kCurrentColor;
            for (const auto token : css::splitSpace(v, 8)) {
                if (const auto l = lineStyleOf(token)) line = *l;
                else if (const auto w = borderWidthOf(token)) width = *w;
                else if (const auto c = colorOf(token, env_.dark)) color = *c;
                else return;
            }
            forSides(e.side, [&](int i) { s.borderWidth[i] = width; s.borderStyle[i] = line; s.borderColor[i] = color; });
            break;
        }
        case K::radius: {
            const auto slash = v.find(L'/');
            float best = 0;
            bool percent = false;
            for (const auto token : css::splitSpace(v.substr(0, slash), 4)) {
                const auto l = css::parseLength(token, unit());
                if (!l.valid) { best = -1; break; }
                if (l.pct > 0) { percent = true; best = std::max(best, l.pct); }
                else best = std::max(best, l.px);
            }
            if (best < 0) break;
            s.radius = std::min(best, percent ? 50.f : 1000.f);
            s.radiusPct = percent;
            break;
        }
        case K::width: case K::minWidth: case K::maxWidth: case K::height: case K::minHeight: case K::maxHeight: {
            Len* target = e.kind == K::width ? &s.width : e.kind == K::minWidth ? &s.minWidth : e.kind == K::maxWidth ? &s.maxWidth
                : e.kind == K::height ? &s.height : e.kind == K::minHeight ? &s.minHeight : &s.maxHeight;
            if (is(v, "fit-content") || is(v, "max-content") || is(v, "min-content") || is(v, "-webkit-fill-available")
                || is(v, "stretch") || css::startsWithNoCase(v, "fit-content(")) { *target = Len{}; break; }
            if (const auto l = lengthOf(v, true)) {
                // calc() may legitimately mix a negative px part with a percentage; only a plainly negative size is invalid.
                if (l->set && ((l->px < 0 && l->pct <= 0) || (l->pct < 0 && l->px <= 0))) break;
                *target = *l;
            }
            break;
        }
        case K::sizing:
            s.borderBox = is(v, "border-box");
            break;
        case K::floating:
            s.floating = is(v, "left") || is(v, "inline-start") ? Float::left : is(v, "right") || is(v, "inline-end") ? Float::right : Float::none;
            break;
        case K::vertical: {
            struct Item { const char* name; VerticalAlign value; };
            static constexpr Item items[] = {{"baseline", VerticalAlign::baseline}, {"middle", VerticalAlign::middle},
                {"top", VerticalAlign::top}, {"bottom", VerticalAlign::bottom}, {"text-top", VerticalAlign::textTop},
                {"text-bottom", VerticalAlign::textBottom}, {"sub", VerticalAlign::sub}, {"super", VerticalAlign::super}};
            s.vertical = VerticalAlign::baseline;
            for (const auto& item : items)
                if (is(v, item.name)) { s.vertical = item.value; break; }
            break;
        }
        case K::overflow:
            s.clip = !(is(v, "visible") || is(v, "initial"));
            break;
        case K::opacity: {
            size_t used{};
            if (const auto n = css::scanNumber(v, used)) {
                const auto rest = trim(v.substr(used));
                const float value = rest == L"%" ? *n / 100.f : rest.empty() ? *n : -1.f;
                if (value >= 0) s.opacity = std::min(value, 1.f);
            }
            break;
        }
        case K::captionSide:
            s.captionBottom = is(v, "bottom") || is(v, "bottom-outside");
            break;
        case K::flexDirection:
            s.flexColumn = css::startsWithNoCase(v, "column");
            break;
        case K::flexWrap:
            s.flexWrap = css::startsWithNoCase(v, "wrap");
            break;
        case K::flexFlow:
            for (const auto token : css::splitSpace(v, 4)) {
                if (css::startsWithNoCase(token, "column")) s.flexColumn = true;
                else if (css::startsWithNoCase(token, "row")) s.flexColumn = false;
                else if (css::startsWithNoCase(token, "wrap")) s.flexWrap = true;
                else if (is(token, "nowrap")) s.flexWrap = false;
            }
            break;
        case K::flex: {
            float grow = 0, shrink = 1;
            Len basis;
            bool basisGiven = false;
            if (is(v, "none")) { grow = 0; shrink = 0; basisGiven = true; }
            else if (is(v, "auto")) { grow = 1; basisGiven = true; }
            else {
                int numbers = 0;
                for (const auto token : css::splitSpace(v, 4)) {
                    if (const auto n = css::parseNumber(token)) {
                        if (*n < 0) return;
                        (numbers++ == 0 ? grow : shrink) = std::min(*n, 1000.f);
                    } else if (is(token, "auto") || is(token, "content")) {
                        basisGiven = true;
                    } else if (const auto l = lengthOf(token, false)) {
                        basis = *l;
                        basisGiven = true;
                    } else {
                        return;
                    }
                }
                if (!basisGiven) basis = Len{0, 0, true};
            }
            s.flexGrow = grow;
            s.flexShrink = shrink;
            s.flexBasis = basis;
            break;
        }
        case K::flexGrow:
            if (const auto n = css::parseNumber(v); n && *n >= 0) s.flexGrow = std::min(*n, 1000.f);
            break;
        case K::flexShrink:
            if (const auto n = css::parseNumber(v); n && *n >= 0) s.flexShrink = std::min(*n, 1000.f);
            break;
        case K::flexBasis:
            if (const auto l = lengthOf(v, true)) s.flexBasis = *l;
            break;
        case K::justify: {
            if (is(v, "center")) s.justify = Justify::center;
            else if (is(v, "flex-end") || is(v, "end") || is(v, "right")) s.justify = Justify::end;
            else if (is(v, "space-between")) s.justify = Justify::between;
            else if (is(v, "space-around")) s.justify = Justify::around;
            else if (is(v, "space-evenly")) s.justify = Justify::evenly;
            else if (is(v, "flex-start") || is(v, "start") || is(v, "left") || is(v, "normal") || is(v, "stretch")) s.justify = Justify::start;
            break;
        }
        case K::alignItems: case K::alignSelf: {
            CrossAlign& target = e.kind == K::alignItems ? s.alignItems : s.alignSelf;
            if (is(v, "center")) target = CrossAlign::center;
            else if (is(v, "flex-end") || is(v, "end") || is(v, "self-end")) target = CrossAlign::end;
            else if (is(v, "flex-start") || is(v, "start") || is(v, "self-start")) target = CrossAlign::start;
            else if (css::startsWithNoCase(v, "baseline") || is(v, "first baseline")) target = CrossAlign::baseline;
            else if (is(v, "stretch") || is(v, "normal")) target = CrossAlign::stretch;
            else if (is(v, "auto") && e.kind == K::alignSelf) target = CrossAlign::automatic;
            break;
        }
        case K::gap: {
            const auto t = css::splitSpace(v, 4);
            if (t.empty() || t.size() > 2) break;
            const auto first = lengthOf(t[0], false);
            const auto second = lengthOf(t.size() > 1 ? t[1] : t[0], false);
            if (!first || !second || first->px < 0 || second->px < 0) break;
            if (e.side != 1) s.gapRow = *first;
            if (e.side == 1) s.gapColumn = *first;
            else if (e.side == 4) s.gapColumn = *second;
            break;
        }
        case K::gridColumns:
            s.gridColumns = is(v, "none") ? nullptr : intern(v);
            break;
        case K::position:
            positioned_ = is(v, "absolute") || is(v, "fixed");
            break;
        case K::offset:
            if (const auto px = pixelsOf(v); px && *px <= -500.f) offscreen_ = true;
            break;
        case K::font:
            fontShorthand(v, early);
            break;
        }
    }

    [[nodiscard]] std::optional<float> borderWidthOf(std::wstring_view v) const {
        if (is(v, "thin")) return 1.f;
        if (is(v, "medium")) return 3.f;
        if (is(v, "thick")) return 5.f;
        const auto px = pixelsOf(v);
        if (!px || *px < 0) return std::nullopt;
        return std::min(*px, 100.f);
    }

    // font: [style] [variant] [weight] [stretch] size[/line-height] family
    void fontShorthand(std::wstring_view v, bool sizeOnly) {
        const auto tokens = css::splitSpace(v, 24);
        bool italic = false;
        uint16_t weight = 400;
        for (const auto token : tokens) {
            if (is(token, "normal") || is(token, "small-caps") || is(token, "condensed") || is(token, "expanded")) continue;
            if (is(token, "italic") || css::startsWithNoCase(token, "oblique")) { italic = true; continue; }
            if (is(token, "bold") || is(token, "bolder") || is(token, "lighter")) { weight = *weightOf(token); continue; }
            if (const auto n = css::parseNumber(token); n && *n >= 1 && *n <= 1000) { weight = static_cast<uint16_t>(*n); continue; }
            const auto slash = token.find(L'/');
            const auto size = fontSizeOf(token.substr(0, slash));
            const auto rest = trim(v.substr(static_cast<size_t>(token.data() - v.data()) + token.size()));
            if (!size || rest.empty()) return;
            if (sizeOnly) { style_.fontSize = *size; return; }
            style_.italic = italic;
            style_.weight = weight;
            if (rest.size() <= 1024) style_.family = intern(rest);
            if (slash != token.npos) setLineHeight(trim(token.substr(slash + 1)));
            else style_.lineHeight = -1, style_.lineHeightNumber = true;
            return;
        }
    }

    Style& style_;
    const Style& parent_;
    const Style& initial_;
    const Environment& env_;
    float root_;
    float em_;
    std::optional<css::VarMap> own_;
    size_t& maps_;
    bool positioned_{}, offscreen_{};
};

// ------------------------------------------------------------------------------------------------ presentational hints
std::wstring dimension(std::wstring_view value) {
    value = trim(value);
    size_t used{};
    const auto n = css::scanNumber(value, used);
    if (!n || *n < 0) return {};
    const auto unit = value.substr(used);
    if (unit.empty()) return std::wstring(value) + L"px";
    if (unit == L"%" || equalsNoCase(unit, "px")) return std::wstring(value);
    return {};
}

std::wstring colorHint(std::wstring_view value) {
    value = trim(value);
    const bool hex = (value.size() == 6 || value.size() == 3) && std::all_of(value.begin(), value.end(), [](wchar_t c) {
        return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
    });
    return hex ? L"#" + std::wstring(value) : std::wstring(value);
}

// The element picks colours itself, inline or through the old colour attributes.
bool setsColours(const Node& node) {
    for (const auto& attribute : node.attributes) {
        const auto& name = attribute.name;
        if (name == "bgcolor" || name == "color" || name == "text" || name == "link") return true;
        if (name != "style" || attribute.value.size() > 32768) continue;
        const auto value = css::lower(attribute.value);
        if (value.find(L"color") != value.npos || value.find(L"background") != value.npos) return true;
    }
    return false;
}
}  // namespace

const std::wstring* intern(std::wstring_view text) {
    struct Pool {
        std::mutex lock;
        std::unordered_map<std::wstring, std::unique_ptr<const std::wstring>> strings;
    };
    static Pool& pool = *new Pool;   // never destroyed: cached documents may outlive static destruction
    std::wstring key(trim(text));
    if (key.empty() || key.size() > 1024) key.assign(kDefaultFamily);
    const std::scoped_lock guard(pool.lock);
    auto it = pool.strings.find(key);
    if (it == pool.strings.end()) {
        if (pool.strings.size() >= kMaxInterned) {
            key.assign(kDefaultFamily);
            it = pool.strings.find(key);
        }
        if (it == pool.strings.end()) it = pool.strings.emplace(key, std::make_unique<const std::wstring>(key)).first;
    }
    return it->second.get();
}

StyleEngine::StyleEngine(const Node& root, const Environment& environment) : root_(root), environment_(environment) {
    views_ = css::flatten(root, kMaxNodes + 2);
    agent_ = &userAgentSheet(environment.dark, environment.markdown);
    const css::Media media{environment.viewportWidth, environment.viewportHeight, environment.dark};
    size_t budget = css::kMaxSheetChars;
    for (const auto& view : views_) {
        if (!view.node) continue;
        coloured_ = coloured_ || setsColours(*view.node);
        if (view.node->tag != "style" || budget == 0) continue;
        if (const auto* type = view.node->attribute("type"); type && !trim(*type).empty() && !equalsNoCase(trim(*type), "text/css")) continue;
        if (const auto* mediaQuery = view.node->attribute("media"); mediaQuery && !css::mediaMatches(*mediaQuery, media)) continue;
        std::wstring text;
        for (const auto& child : view.node->children)
            if (child && child->isText()) text += child->text;
        if (text.size() > budget) text.resize(budget);
        budget -= text.size();
        author_.parse(text, media, css::Origin::author);
    }
}

Style StyleEngine::initial() const {
    Style s;
    s.family = intern(kDefaultFamily);
    s.color = environment_.dark ? 0xFFE6EDF3 : 0xFF24292F;
    for (auto& m : s.margin) m = Len{0, 0, true};
    for (auto& p : s.padding) p = Len{0, 0, true};
    return s;
}

Style StyleEngine::compute(int32_t index, const Style& parent) {
    Style style = initial();
    style.color = parent.color;
    style.family = parent.family ? parent.family : style.family;
    style.fontSize = parent.fontSize;
    style.weight = parent.weight;
    style.italic = parent.italic;
    style.underline = parent.underline;
    style.strike = parent.strike;
    style.lineHeight = parent.lineHeight;
    style.lineHeightNumber = parent.lineHeightNumber;
    style.letterSpacing = parent.letterSpacing;
    style.align = parent.align;
    style.alignBlocks = parent.alignBlocks;
    style.indent = parent.indent;
    style.transform = parent.transform;
    style.space = parent.space;
    style.breakAll = parent.breakAll;
    style.breakWord = parent.breakWord;
    style.listType = parent.listType;
    style.hidden = parent.hidden;
    style.rtl = parent.rtl;
    style.collapse = parent.collapse;
    style.spacingX = parent.spacingX;
    style.spacingY = parent.spacingY;
    style.vars = parent.vars;

    const Node& node = *views_[static_cast<size_t>(index)].node;
    std::vector<css::Declaration> hints, inlineStyle;
    presentational(node, index, hints);
    if (const auto* attribute = node.attribute("style"); attribute && attribute->size() <= 32768) inlineStyle = css::parseDeclarations(*attribute);

    scratch_.clear();
    agent_->collect(index, views_, scratch_);
    author_.collect(index, views_, scratch_, scratch_.size() + css::kMaxMatches);
    for (size_t i = 0; i < hints.size(); ++i) scratch_.push_back({&hints[i], (uint64_t(css::Origin::hint) << 56) | i});
    for (size_t i = 0; i < inlineStyle.size(); ++i)
        scratch_.push_back({&inlineStyle[i], (uint64_t(css::Origin::inlineStyle) << 56) | i | (inlineStyle[i].important ? uint64_t(1) << 62 : 0)});
    std::stable_sort(scratch_.begin(), scratch_.end(), [](const css::Match& a, const css::Match& b) { return a.key < b.key; });

    const Style base = initial();
    Applier applier(style, parent, base, environment_, rootFont_, variableMaps_);
    for (const auto& match : scratch_) applier.apply(*match.declaration, true);
    applier.useOwnFontSize();
    for (const auto& match : scratch_) applier.apply(*match.declaration, false);
    applier.finish();
    if (node.tag == "html" && views_[static_cast<size_t>(index)].parent == 0) rootFont_ = style.fontSize;
    return style;
}

Argb StyleEngine::canvasBackground() {
    if (views_.empty()) return 0;
    const int32_t html = views_[0].firstChild;
    if (html < 0 || views_[static_cast<size_t>(html)].node->tag != "html") return 0;
    const Style root = compute(html, initial());
    if ((root.background >> 24) != 0) return root.background;
    for (int32_t child = views_[static_cast<size_t>(html)].firstChild; child >= 0; child = views_[static_cast<size_t>(child)].next)
        if (views_[static_cast<size_t>(child)].node->tag == "body") return compute(child, root).background;
    return 0;
}

void StyleEngine::presentational(const Node& node, int32_t index, std::vector<css::Declaration>& out) const {
    const std::string& tag = node.tag;
    const bool cell = tag == "td" || tag == "th";
    if (node.attributes.empty() && !cell) return;
    const auto put = [&out](const char* property, std::wstring value) { out.push_back({property, std::move(value), false}); };
    const auto attr = [&node](std::string_view name) { return node.attribute(name); };

    if (const auto* align = attr("align")) {
        const auto v = css::lower(trim(*align));
        if (tag == "table" || tag == "hr") {
            if (v == L"center") { put("margin-left", L"auto"); put("margin-right", L"auto"); }
            else if (v == L"right") { put("margin-left", L"auto"); put("margin-right", L"0"); }
        } else if (tag == "img" || tag == "input" || tag == "object" || tag == "embed" || tag == "iframe") {
            if (v == L"left" || v == L"right") put("float", v);
            else if (v == L"top" || v == L"middle") put("vertical-align", v);
        } else if (v == L"left" || v == L"right" || v == L"center" || v == L"justify") {
            put("text-align", (tag == "div" || tag == "section" || tag == "article" || tag == "header" || tag == "footer") && v == L"center" ? L"-webkit-center" : v);
        }
    }
    if (const auto* valign = attr("valign")) {
        const auto v = css::lower(trim(*valign));
        if (v == L"top" || v == L"middle" || v == L"bottom" || v == L"baseline") put("vertical-align", v);
    }
    if (const auto* bg = attr("bgcolor")) put("background-color", colorHint(*bg));
    if (tag == "body")
        if (const auto* text = attr("text")) put("color", colorHint(*text));
    if (tag == "font") {
        if (const auto* color = attr("color")) put("color", colorHint(*color));
        if (const auto* face = attr("face")) put("font-family", *face);
        if (const auto* size = attr("size")) {
            static constexpr const wchar_t* sizes[] = {L"xx-small", L"x-small", L"small", L"medium", L"large", L"x-large", L"xx-large", L"xxx-large"};
            const auto v = trim(*size);
            size_t used{};
            if (const auto n = css::scanNumber(v, used)) {
                const int base = (v.starts_with(L'+') || v.starts_with(L'-')) ? 3 + static_cast<int>(*n) : static_cast<int>(*n);
                put("font-size", sizes[std::clamp(base, 1, 7)]);
            }
        }
    }
    if (tag == "img" || tag == "table" || cell || tag == "hr" || tag == "canvas" || tag == "video" || tag == "iframe"
        || tag == "embed" || tag == "object" || tag == "svg" || tag == "col") {
        if (const auto* w = attr("width"))
            if (auto d = dimension(*w); !d.empty()) put("width", std::move(d));
        if (const auto* h = attr("height"))
            if (auto d = dimension(*h); !d.empty()) put("height", std::move(d));
    }
    if (tag == "table") {
        if (const auto* border = attr("border")) {
            size_t used{};
            const auto n = css::scanNumber(trim(*border), used);
            const float width = n ? *n : 1.f;
            if (width > 0) put("border", L"" + std::to_wstring(static_cast<int>(std::min(width, 20.f))) + L"px solid #808080");
        }
        if (const auto* spacing = attr("cellspacing"))
            if (auto d = dimension(*spacing); !d.empty() && d.back() != L'%') put("border-spacing", std::move(d));
    }
    if (cell) {
        // td/th consult their table: border="1" draws cell borders, cellpadding sets their padding.
        int32_t at = views_[static_cast<size_t>(index)].parent;
        for (int hops = 0; at > 0 && hops < 4; ++hops, at = views_[static_cast<size_t>(at)].parent) {
            const Node& ancestor = *views_[static_cast<size_t>(at)].node;
            if (ancestor.tag != "table") continue;
            if (const auto* border = ancestor.attribute("border")) {
                size_t used{};
                const auto n = css::scanNumber(trim(*border), used);
                if (!n || *n > 0) put("border", L"1px solid #808080");
            }
            if (const auto* padding = ancestor.attribute("cellpadding"))
                if (auto d = dimension(*padding); !d.empty() && d.back() != L'%') put("padding", std::move(d));
            break;
        }
        if (attr("nowrap")) put("white-space", L"nowrap");
    }
    if (tag == "ol" || tag == "ul" || tag == "li") {
        if (const auto* type = attr("type")) {
            const auto v = trim(*type);
            const wchar_t* style = v == L"1" ? L"decimal" : v == L"a" ? L"lower-alpha" : v == L"A" ? L"upper-alpha" : v == L"i" ? L"lower-roman"
                : v == L"I" ? L"upper-roman" : nullptr;
            if (style) put("list-style-type", style);
            else if (equalsNoCase(v, "disc") || equalsNoCase(v, "circle") || equalsNoCase(v, "square")) put("list-style-type", css::lower(v));
        }
    }
}

void normalise(Node& root) {
    std::vector<NodePtr> top = std::move(root.children);
    root.children.clear();
    NodePtr html, head, body;
    std::vector<NodePtr> strays;
    const auto sort = [&](NodePtr node) {
        if (!node) return;
        if (!node->isText() && node->tag == "head" && !head) head = std::move(node);
        else if (!node->isText() && (node->tag == "body" || node->tag == "frameset") && !body) body = std::move(node);
        else strays.push_back(std::move(node));
    };
    for (auto& node : top) {
        if (node && !node->isText() && node->tag == "html" && !html) html = std::move(node);
        else sort(std::move(node));
    }
    if (html) {
        auto children = std::move(html->children);
        html->children.clear();
        for (auto& child : children) sort(std::move(child));
    } else {
        html = makeElement("html");
    }
    if (!body) body = makeElement("body");
    for (auto& stray : strays) {
        if (stray->isText() && isBlank(stray->text)) continue;
        body->children.push_back(std::move(stray));
    }
    if (head) html->children.push_back(std::move(head));
    html->children.push_back(std::move(body));
    root.children.push_back(std::move(html));
}
}  // namespace eve::rich
