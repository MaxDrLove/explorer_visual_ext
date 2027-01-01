#pragma once
#include "rich_css.h"
#include <memory>
#include <string>
#include <vector>

// Computed style of the rich document renderer: the cascade (user-agent sheet, presentational attributes, <style>
// elements, style="" attributes) over the flattened element table, producing one compact Style per element.
// Lengths stay in CSS px; the layout multiplies them by the DPI scale.
namespace eve::rich {
using css::Argb;

inline constexpr Argb kCurrentColor = 0x00010203;   // "currentcolor" until the element's own colour is known

struct Len {
    float px{}, pct{};
    bool set{};   // false: auto / none / not specified
    [[nodiscard]] float at(float base, float scale) const noexcept { return px * scale + pct * .01f * base; }
    [[nodiscard]] bool fixed() const noexcept { return set && pct == 0; }
};

enum class Display : uint8_t {
    none, block, inlined, inlineBlock, listItem, table, inlineTable, rowGroup, row, cell, caption, flex, inlineFlex, grid,
    contents
};
enum class TextAlign : uint8_t { start, left, right, center, justify };
enum class WhiteSpace : uint8_t { normal, nowrap, pre, preWrap, preLine };
enum class LineStyle : uint8_t { none, solid, dashed, dotted, doubled };
enum class ListType : uint8_t {
    none, disc, circle, square, decimal, decimalZero, lowerAlpha, upperAlpha, lowerRoman, upperRoman, lowerGreek, disclosure
};
enum class VerticalAlign : uint8_t { baseline, middle, top, bottom, textTop, textBottom, sub, super };
enum class Transform : uint8_t { none, upper, lower, capitalize };
enum class Float : uint8_t { none, left, right };
enum class Justify : uint8_t { start, end, center, between, around, evenly };
enum class CrossAlign : uint8_t { stretch, start, end, center, baseline, automatic };

struct Style {
    // Inherited.
    Argb color{0xFF000000};
    const std::wstring* family{};      // interned CSS font-family list
    float fontSize{13};
    uint16_t weight{400};
    bool italic{};
    bool underline{}, strike{};
    float lineHeight{-1};              // < 0: normal; a multiplier when lineHeightNumber, else CSS px
    bool lineHeightNumber{true};
    float letterSpacing{};
    TextAlign align{TextAlign::start};
    bool alignBlocks{};                // -webkit-center: block-level children (tables) are centred too
    Len indent;
    Transform transform{Transform::none};
    WhiteSpace space{WhiteSpace::normal};
    bool breakAll{}, breakWord{};
    ListType listType{ListType::disc};
    bool hidden{};                     // visibility: hidden
    bool rtl{};
    bool collapse{};                   // border-collapse: collapse
    float spacingX{2}, spacingY{2};    // border-spacing
    std::shared_ptr<const css::VarMap> vars;

    // Not inherited.
    Display display{Display::inlined};
    Argb background{};
    Len margin[4], padding[4];         // top, right, bottom, left
    float borderWidth[4]{3, 3, 3, 3};  // "medium" until the style says otherwise; zeroed for style none when the cascade ends
    LineStyle borderStyle[4]{};
    Argb borderColor[4]{kCurrentColor, kCurrentColor, kCurrentColor, kCurrentColor};
    float radius{};
    bool radiusPct{};
    Len width, minWidth, maxWidth, height, minHeight, maxHeight;
    bool borderBox{};
    Float floating{Float::none};
    VerticalAlign vertical{VerticalAlign::baseline};
    bool clip{};                       // overflow: hidden / clip / auto / scroll
    float opacity{1};
    bool captionBottom{};
    bool flexColumn{}, flexWrap{};
    float flexGrow{}, flexShrink{1};
    Len flexBasis;
    Justify justify{Justify::start};
    CrossAlign alignItems{CrossAlign::stretch}, alignSelf{CrossAlign::automatic};
    Len gapRow, gapColumn;
    const std::wstring* gridColumns{};   // interned grid-template-columns
    bool empty{};                      // set by the builder for anonymous boxes; never by the cascade
};

struct Environment {
    float viewportWidth{800}, viewportHeight{600};   // CSS px
    bool dark{};
    bool markdown{};
};

// Interned strings (font lists, grid templates): equal text gives the same pointer. Bounded; when the pool is full the
// default family list is returned.
[[nodiscard]] const std::wstring* intern(std::wstring_view text);

class StyleEngine {
public:
    // `root` is the normalised document (#document > html > head/body); it must outlive the engine.
    StyleEngine(const Node& root, const Environment& environment);
    [[nodiscard]] const std::vector<css::ElementView>& views() const noexcept { return views_; }
    [[nodiscard]] const Environment& environment() const noexcept { return environment_; }
    [[nodiscard]] Style initial() const;
    // Style of element `index` (an index into views()) given its parent's computed style.
    [[nodiscard]] Style compute(int32_t index, const Style& parent);
    // Background colour the page canvas takes from html/body (alpha 0 when neither sets one).
    [[nodiscard]] Argb canvasBackground();
    [[nodiscard]] float rootFontSize() const noexcept { return rootFont_; }
    // The document brings style sheets or picks colours inline: it was written for a light page.
    [[nodiscard]] bool authorStyled() const noexcept { return author_.rules() > 0 || coloured_; }
private:
    void presentational(const Node& node, int32_t index, std::vector<css::Declaration>& out) const;
    const Node& root_;
    Environment environment_;
    std::vector<css::ElementView> views_;
    css::Sheet author_;
    const css::Sheet* agent_{};
    float rootFont_{13};
    bool coloured_{};
    size_t variableMaps_{};   // elements that got custom properties of their own: bounds the memory hostile CSS can claim
    std::vector<css::Match> scratch_;
};

// Wraps a parsed document in html > body when the parser left the top level bare, so both formats share one shape.
void normalise(Node& root);
}
