#pragma once
#include "rich_text.h"
#include "syntax.h"
#include <chrono>
#include <memory>
#include <unordered_map>

// Box tree of the rich document renderer. rich_build.cpp turns DOM + computed styles into boxes, rich_layout.cpp gives
// every box a size and position, rich_paint.cpp draws the part of the tree that is visible. Lengths in Style are CSS
// px; everything stored directly in a Box (sizes, positions, text metrics) is in device px.
namespace eve::rich {
struct Box;
using BoxPtr = std::unique_ptr<Box>;

struct Deadline {
    std::chrono::steady_clock::time_point end{};
    [[nodiscard]] bool expired() const noexcept { return std::chrono::steady_clock::now() >= end; }
};

// A decoded data: image, premultiplied BGRA.
struct Image {
    uint32_t width{}, height{};
    std::vector<uint8_t> pixels;
};
using ImagePtr = std::shared_ptr<const Image>;
// Decoded images by <img> node; a null entry marks an image that cannot be shown.
using ImageMap = std::unordered_map<const Node*, ImagePtr>;

enum class BoxKind : uint8_t { block, paragraph, table, flex, grid, code, replaced };
enum class Glyph : uint8_t { picture, video, audio, frame, graphic, canvas, object };

struct ReplacedInfo {
    enum class Kind : uint8_t { image, placeholder, checkbox, radio } kind{Kind::placeholder};
    ImagePtr image;
    std::wstring label;
    Glyph glyph{Glyph::picture};
    bool checked{};
    float naturalWidth{}, naturalHeight{};   // CSS px; 0 when unknown
};

// One inline object of a paragraph, parallel to text::Ifc::objects.
struct InlineItem {
    BoxPtr box;            // null for a spacer
    float spacer{};        // spacer width, px
    VerticalAlign vertical{VerticalAlign::baseline};
};
struct Paragraph {
    text::Ifc ifc;
    std::vector<InlineItem> items;
};

struct Marker {
    ListType type{ListType::none};
    std::wstring text;     // "1." for the numbered types
    bool task{}, checked{};
};

struct CodeInfo {
    std::wstring text;                  // lines separated by '\n', tabs already expanded
    std::vector<uint32_t> starts;       // offset of every line in `text`
    std::string extension;              // grammar ("" = none)
    const std::wstring* family{};
    float size{12};                     // device px
    uint16_t weight{400};
    bool italic{};
    Argb color{0xFF000000};
    float lineHeight{16};               // device px
    bool diff{};
    float charWidth{};                  // advance of one column, device px
    // Lexer states at every kCheckpointEvery-th line, filled lazily while painting.
    mutable std::vector<syntax::Lexer> checkpoints;
};

struct Cell {
    uint32_t row{}, col{}, rowSpan{1}, colSpan{1};
};

struct Margins {
    float pos{}, neg{};   // largest positive margin and largest negative one (as a magnitude) of a collapsing set
    [[nodiscard]] float value() const noexcept { return pos - neg; }
};
[[nodiscard]] inline Margins collapse(Margins a, Margins b) noexcept { return {std::max(a.pos, b.pos), std::max(a.neg, b.neg)}; }
[[nodiscard]] inline Margins marginOf(float value) noexcept { return {std::max(value, 0.f), std::max(-value, 0.f)}; }

struct Box {
    BoxKind kind{BoxKind::block};
    bool caption{};            // table caption
    bool hidden{};             // visibility: hidden
    bool bfc{};                // establishes its own block formatting context (no margin collapsing with its children)
    std::unique_ptr<Style> style;   // null for anonymous paragraphs
    std::vector<BoxPtr> children;
    std::unique_ptr<Paragraph> paragraph;
    std::unique_ptr<CodeInfo> code;
    std::unique_ptr<ReplacedInfo> replaced;
    std::unique_ptr<Marker> marker;
    Cell cell;

    // Layout results, device px. x/y: border box relative to the parent's content box.
    float x{}, y{}, width{}, height{};
    float margin[4]{}, border[4]{}, padding[4]{};   // top, right, bottom, left
    Margins outTop, outBottom;                       // margins the parent collapses with its own
    bool through{};                                  // empty: its margins collapse through it
    float baseline{-1};                              // first baseline from the border-box top, < 0 when none
    float shift{};                                   // vertical offset of the content inside the box (table cells)
    float minWidth{-1}, maxWidth{-1};                // intrinsic border-box widths, measured on first use

    [[nodiscard]] float contentLeft() const noexcept { return border[3] + padding[3]; }
    [[nodiscard]] float contentTop() const noexcept { return border[0] + padding[0] + shift; }
    [[nodiscard]] float contentWidth() const noexcept { return std::max(0.f, width - border[1] - border[3] - padding[1] - padding[3]); }
    [[nodiscard]] float contentHeight() const noexcept { return std::max(0.f, height - border[0] - border[2] - padding[0] - padding[2]); }
};

struct Page {
    BoxPtr root;
    Argb canvas{0xFFFFFFFF};
    bool dark{};
    bool authorCanvas{};     // the canvas colour comes from the document's own CSS
    bool authorStyled{};     // the document carries style sheets
    bool cut{};              // content was left out (size limits or the time budget)
    float scale{1}, width{}, height{};
};

struct BuildParams {
    float scale{1};
    float width{800}, viewportHeight{600};   // device px
    bool dark{};
    bool markdown{};
    const Language* language{};              // for the labels of placeholders
    Deadline deadline;
};

// `document` must be normalised (see normalise()) and outlive the call; decoded images are kept in `images`.
[[nodiscard]] Page buildPage(const Node& document, ImageMap& images, const BuildParams& params);
// Sizes and positions every box for a page `width` px wide; sets Page::height.
void layoutPage(Page& page, float width, const Deadline& deadline);
// Draws the part of the page between scrollY and scrollY + viewHeight onto `target`, whose origin is the page's top-left
// corner shifted by scrollY. The caller has already filled the background. With `links`, the visible hyperlinks are
// appended to it as areas of the painted bitmap.
void paintPage(const Page& page, ID2D1RenderTarget* target, float scrollY, float viewWidth, float viewHeight,
               std::vector<PreviewLink>* links = nullptr);
}
