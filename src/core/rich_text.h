#pragma once
#include "rich_style.h"
#include <d2d1_3.h>
#include <dwrite_3.h>
#include <wil/com.h>
#include <unordered_map>
#include <vector>

// DirectWrite side of the rich document renderer: one paragraph (an inline formatting context) described as text plus
// styled runs, decorated ranges (inline code, marks) and inline objects (images, chips, spacers), turned into an
// IDWriteTextLayout on demand. Layouts are cheap (~0.1 ms) and are never cached: layout measures, paint rebuilds the
// few visible ones.
namespace eve::rich::text {
struct Font {
    float ascent{}, descent{};
    // Text decorations, in px: the underline's top lies `underlineTop` below the baseline, the strike-through's top
    // `strikeTop` above it.
    float underlineTop{}, underlineThickness{}, strikeTop{}, strikeThickness{};
    [[nodiscard]] float height() const noexcept { return ascent + descent; }
};
// Natural line metrics of a font, in px at `size`; `family` is an interned CSS font-family list.
[[nodiscard]] Font fontMetrics(const std::wstring* family, float size, uint16_t weight, bool italic);
// The concrete installed family a CSS font-family list resolves to.
[[nodiscard]] const std::wstring& resolvedFamily(const std::wstring* list);

struct Run {
    uint32_t start{}, length{};
    const std::wstring* family{};
    float size{13};
    uint16_t weight{400};
    bool italic{}, underline{}, strike{};
    float spacing{};   // letter-spacing, px
    Argb color{0xFF000000};
};
// Background and border painted behind text[start, start + length), e.g. inline code; top/bottom grow the content area.
struct Decoration {
    uint32_t start{}, length{};
    Argb background{}, border{};
    float borderWidth{}, radius{};
    float top{}, bottom{};
};
// A hyperlink over text[start, start + length); `target` has already passed isOpenableLink().
struct Link {
    uint32_t start{}, length{};
    std::wstring target;
};
struct Object {
    uint32_t position{};   // index of its U+FFFC in Ifc::text
    float width{}, height{};
    float ascent{};        // from the object's top to the text baseline; == height sits on the baseline
    bool keepBefore{}, keepAfter{};   // no line break before / after
    bool fit{};            // shrinks (keeping proportions) to the available line width
    float minWidth{-1};    // width in the min-content measurement when it may differ from `width` (>= 0)
};
struct Ifc {
    std::wstring text;
    std::vector<Run> runs;
    std::vector<Decoration> decorations;
    std::vector<Link> links;
    std::vector<Object> objects;
    TextAlign align{TextAlign::left};
    bool rtl{}, wrap{true};
    const std::wstring* family{};   // the block's own font: paragraph defaults and line metrics
    float size{13};
    uint16_t weight{400};
    bool italic{};
    float lineHeight{-1};           // px; < 0: the font's natural height
    bool uniform{};                 // every line exactly lineHeight tall (code), whatever fonts the line falls back to
    float minWidth{-1}, maxWidth{-1};   // intrinsic widths, measured on first use
};

struct Shaped {
    wil::com_ptr<IDWriteTextLayout> layout;
    float width{}, height{}, firstBaseline{};
    uint32_t lines{};
};
// Lays `ifc` out for lines of at most `width` px.
[[nodiscard]] Shaped shape(const Ifc& ifc, float width);

struct Intrinsic {
    float minWidth{}, maxWidth{};   // longest unbreakable piece / width without any wrapping
};
[[nodiscard]] Intrinsic intrinsic(Ifc& ifc);

// Solid brushes of one render target, created on first use.
class Brushes {
public:
    explicit Brushes(ID2D1RenderTarget* target) : target_(target) {}
    [[nodiscard]] ID2D1RenderTarget* target() const noexcept { return target_; }
    [[nodiscard]] ID2D1SolidColorBrush* get(Argb color);
private:
    ID2D1RenderTarget* target_;
    std::unordered_map<Argb, wil::com_ptr<ID2D1SolidColorBrush>> brushes_;
};

// Draws a shaped paragraph with its top-left corner at (x, y): decorations, then text. Returns the rectangle of every
// inline object (in Ifc::objects order) so the caller can paint it.
std::vector<D2D1_RECT_F> draw(Brushes& brushes, const Ifc& ifc, IDWriteTextLayout* layout, float x, float y);

// The boxes covering every link of a laid-out paragraph, one per line of each link, relative to the paragraph's top-left
// corner; at most `limit` in all.
struct LinkBox {
    size_t link{};   // index in Ifc::links
    D2D1_RECT_F box{};
};
[[nodiscard]] std::vector<LinkBox> linkBoxes(const Ifc& ifc, IDWriteTextLayout* layout, size_t limit);
}
