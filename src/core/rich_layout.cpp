#include "rich_layout.h"
#include <algorithm>
#include <cmath>

// Block layout of the rich document renderer: box model, margin collapsing, floats, paragraphs with inline objects,
// replaced elements, code blocks and the intrinsic (min/max-content) widths the table, flex and grid layouts build on.
namespace eve::rich::layout {
namespace {
struct Size {
    float w{}, h{};
};

[[nodiscard]] float snapBorder(float width) noexcept { return width <= 0 ? 0.f : std::max(1.f, std::round(width)); }

void finishMargins(Box& box) noexcept {
    box.outTop = marginOf(box.margin[0]);
    box.outBottom = marginOf(box.margin[2]);
    box.through = false;
}

[[nodiscard]] bool compressible(const Box& box) {
    const Style& style = styleOf(box);
    return style.maxWidth.set && style.maxWidth.pct > 0 && (!style.width.set || style.width.pct > 0);
}

// Width of the chip that stands in for an image without a known size: glyph, gap and label.
[[nodiscard]] float placeholderWidth(const Ctx& ctx, const Box& box) {
    const Style& style = styleOf(box);
    text::Ifc ifc;
    ifc.text = box.replaced->label.empty() ? std::wstring(L"image") : box.replaced->label;
    ifc.family = style.family;
    ifc.size = 12.f * ctx.scale;
    ifc.wrap = false;
    ifc.runs.push_back({0, static_cast<uint32_t>(ifc.text.size()), style.family, ifc.size});
    const float label = text::intrinsic(ifc).maxWidth;
    return std::min(label + 38.f * ctx.scale, 320.f * ctx.scale);
}

// Content-box size of a replaced element (image, placeholder, checkbox) inside a container `available` px wide. The
// intrinsic measurements ignore percentage sizes, which depend on the container.
[[nodiscard]] Size replacedSize(Ctx& ctx, Box& box, float available, bool intrinsic = false) {
    const Style& style = styleOf(box);
    const ReplacedInfo& info = *box.replaced;
    const float horizontal = style.borderBox ? hEdges(box) : 0.f, vertical = style.borderBox ? vEdges(box) : 0.f;
    float naturalW = info.naturalWidth * ctx.scale, naturalH = info.naturalHeight * ctx.scale;
    if (naturalW <= 0 || naturalH <= 0) {
        naturalH = 22.f * ctx.scale;
        naturalW = placeholderWidth(ctx, box);
    }
    const float ratio = naturalH / naturalW;
    const auto usable = [&](const Len& length) { return length.set && !(intrinsic && length.pct > 0); };
    float w = -1, h = -1;
    if (usable(style.width)) w = std::max(0.f, style.width.at(available, ctx.scale) - horizontal);
    const bool heightAuto = !style.height.fixed();
    if (!heightAuto) h = std::max(0.f, style.height.px * ctx.scale - vertical);
    if (w < 0 && h < 0) { w = naturalW; h = naturalH; }
    else if (w < 0) w = h / ratio;
    else if (h < 0) h = w * ratio;
    const float maxW = usable(style.maxWidth) ? std::max(0.f, style.maxWidth.at(available, ctx.scale) - horizontal) : kUnbounded;
    const float minW = usable(style.minWidth) ? std::max(0.f, style.minWidth.at(available, ctx.scale) - horizontal) : 0.f;
    if (w > maxW) {
        if (heightAuto && w > 0) h *= maxW / w;
        w = maxW;
    }
    if (w < minW) {
        if (heightAuto && w > 0) h *= minW / w;
        w = minW;
    }
    if (style.maxHeight.fixed() && h > style.maxHeight.px * ctx.scale) {
        const float limit = std::max(0.f, style.maxHeight.px * ctx.scale - vertical);
        if (h > 0 && style.width.set == false) w *= limit / h;
        h = limit;
    }
    if (style.minHeight.fixed()) h = std::max(h, std::max(0.f, style.minHeight.px * ctx.scale - vertical));
    const float limit = 20000.f * ctx.scale;
    return {std::clamp(w, 0.f, limit), std::clamp(h, 0.f, limit)};
}

void estimateParagraph(const Ctx& ctx, Box& box, float width) {
    const auto& ifc = box.paragraph->ifc;
    const float size = ifc.size > 0 ? ifc.size : 13.f * ctx.scale;
    const float line = ifc.lineHeight > 0 ? ifc.lineHeight : size * 1.3f;
    const float lines = std::max(1.f, std::ceil(static_cast<float>(ifc.text.size()) * size * .5f / std::max(width, 1.f)));
    box.height = lines * line;
    box.baseline = line * .8f;
}

// Shrink-to-fit border-box width of an inline-level box whose margin-box min/max-content widths are `widths`.
[[nodiscard]] float shrinkToFit(const Ctx& ctx, Box& box, float available, const Widths& widths) {
    const Style& style = styleOf(box);
    const float margins = box.margin[1] + box.margin[3];
    if (style.width.set && style.width.pct > 0) {
        const float adjust = style.borderBox ? 0.f : hEdges(box);
        return std::max(0.f, style.width.at(available, ctx.scale) + adjust);
    }
    const float low = std::max(0.f, widths.min - margins), high = std::max(low, widths.max - margins);
    return std::clamp(available - margins, low, high);
}

// Sizes every inline object of `paragraph` for lines `available` px wide. In `measure` mode only the widths matter.
void resolveObjects(Ctx& ctx, Paragraph& paragraph, float available, bool measure) {
    if (paragraph.items.empty()) return;
    const text::Font font = text::fontMetrics(paragraph.ifc.family, paragraph.ifc.size, paragraph.ifc.weight, paragraph.ifc.italic);
    const float xHeight = paragraph.ifc.size * .5f;
    const size_t count = std::min(paragraph.items.size(), paragraph.ifc.objects.size());
    for (size_t i = 0; i < count; ++i) {
        auto& object = paragraph.ifc.objects[i];
        auto& item = paragraph.items[i];
        object.fit = false;
        object.minWidth = -1;
        if (!item.box) {
            object.width = item.spacer;
            object.height = 0;
            object.ascent = 0;
            continue;
        }
        Box& box = *item.box;
        float w{}, h{}, ascent{};
        if (box.kind == BoxKind::replaced) {
            resolveEdges(ctx, box, available);
            const Size size = replacedSize(ctx, box, available);
            box.width = size.w + hEdges(box);
            box.height = size.h + vEdges(box);
            box.baseline = box.height;
            box.shift = 0;
            w = box.width + box.margin[1] + box.margin[3];
            h = box.height + box.margin[0] + box.margin[2];
            ascent = h;
            object.fit = compressible(box);
        } else if (measure) {
            const Widths widths = intrinsicOf(ctx, box);
            w = widths.max;
            h = 1;
            ascent = 1;
            object.minWidth = widths.min;
        } else {
            const Widths widths = intrinsicOf(ctx, box);
            resolveEdges(ctx, box, available);
            const float target = shrinkToFit(ctx, box, available, widths);
            layoutBox(ctx, box, available, target, false);
            w = box.width + box.margin[1] + box.margin[3];
            h = box.height + box.margin[0] + box.margin[2];
            ascent = box.baseline >= 0 ? box.margin[0] + box.baseline : h;
            object.minWidth = std::min(w, widths.min);
        }
        switch (item.vertical) {
        case VerticalAlign::middle: ascent = h / 2 + xHeight / 2; break;
        case VerticalAlign::top: case VerticalAlign::textTop: ascent = font.ascent; break;
        case VerticalAlign::bottom: case VerticalAlign::textBottom: ascent = h - font.descent; break;
        default: break;
        }
        object.width = w;
        object.height = h;
        object.ascent = ascent;
    }
}

void layoutParagraph(Ctx& ctx, Box& box, float width) {
    width = std::max(width, 1.f);
    std::fill(std::begin(box.margin), std::end(box.margin), 0.f);
    std::fill(std::begin(box.border), std::end(box.border), 0.f);
    std::fill(std::begin(box.padding), std::end(box.padding), 0.f);
    box.outTop = box.outBottom = {};
    box.through = false;
    box.shift = 0;
    box.width = width;
    auto& paragraph = *box.paragraph;
    resolveObjects(ctx, paragraph, width, false);
    if (ctx.late()) {
        estimateParagraph(ctx, box, width);
        return;
    }
    const text::Shaped shaped = text::shape(paragraph.ifc, width);
    box.height = shaped.height;
    box.baseline = shaped.firstBaseline;
}

void layoutReplaced(Ctx& ctx, Box& box, float containing, bool centre) {
    resolveEdges(ctx, box, containing);
    const Size size = replacedSize(ctx, box, containing);
    box.width = resolveWidth(ctx, box, containing, -1.f, size.w + hEdges(box), centre);
    box.height = size.h + vEdges(box);
    box.baseline = box.height;
    box.shift = 0;
    finishMargins(box);
}

void layoutCode(Ctx& ctx, Box& box, float containing, float forced, bool centre) {
    box.width = resolveWidth(ctx, box, containing, forced, -1.f, centre);
    const CodeInfo& code = *box.code;
    const float content = static_cast<float>(code.starts.size()) * code.lineHeight;
    box.height = vEdges(box) + usedHeight(ctx, box, content);
    box.baseline = box.border[0] + box.padding[0] + code.lineHeight * .78f;
    box.shift = 0;
    finishMargins(box);
}

struct FloatRect {
    float top{}, bottom{}, width{};
    bool right{};
};

void layoutBlock(Ctx& ctx, Box& box, float containing, float forced, bool centre) {
    const Style& style = styleOf(box);
    const float borderBoxWidth = resolveWidth(ctx, box, containing, forced, -1.f, centre);
    box.width = borderBoxWidth;
    box.shift = 0;
    const float contentWidth = box.contentWidth();
    const bool heightSpecified = style.height.fixed();
    const bool topOpen = !box.bfc && box.border[0] == 0 && box.padding[0] == 0;
    const bool bottomOpen = !box.bfc && box.border[2] == 0 && box.padding[2] == 0 && !heightSpecified && !style.minHeight.fixed();

    float y = 0, floatBottom = 0;
    Margins pending, topMargin;
    bool first = true;
    std::vector<FloatRect> floats;
    const auto activeWidth = [&](float at, bool right) {
        float width = 0;
        for (const auto& f : floats)
            if (f.right == right && f.top <= at + .01f && f.bottom > at) width += f.width;
        return width;
    };
    (void)ctx.late();

    for (auto& owned : box.children) {
        Box& child = *owned;
        const float probe = y + pending.value();   // where the child's border box starts, its own top margin aside
        std::erase_if(floats, [probe](const FloatRect& f) { return f.bottom <= probe; });   // the cursor only moves down
        if (child.style && child.style->floating != Float::none) {
            resolveEdges(ctx, child, contentWidth);
            const Widths widths = intrinsicOf(ctx, child);
            const float margins = child.margin[1] + child.margin[3];
            const float target = std::clamp(widths.max, std::min(widths.min, contentWidth), std::max(contentWidth, 0.f)) - margins;
            layoutBox(ctx, child, contentWidth, child.kind == BoxKind::replaced ? -1.f : std::max(0.f, target), false);
            const bool right = child.style->floating == Float::right;
            const float outerWidth = child.width + margins, outerHeight = child.height + child.margin[0] + child.margin[2];
            float top = probe;
            float usedLeft = activeWidth(top, false), usedRight = activeWidth(top, true);
            if (usedLeft + usedRight + outerWidth > contentWidth + .5f && (usedLeft + usedRight) > 0) {
                for (const auto& f : floats) top = std::max(top, f.bottom);
                usedLeft = usedRight = 0;
            }
            child.y = top + child.margin[0];
            child.x = right ? contentWidth - usedRight - outerWidth + child.margin[3] : usedLeft + child.margin[3];
            floats.push_back({top, top + outerHeight, outerWidth, right});
            floatBottom = std::max(floatBottom, top + outerHeight);
            continue;
        }

        float left = activeWidth(probe, false), right = activeWidth(probe, true);
        float available = contentWidth - left - right;
        if (!floats.empty() && available < std::min(contentWidth * .4f, 160.f * ctx.scale)) {
            y = std::max(y, floatBottom);   // too narrow beside the floats: continue below them
            left = right = 0;
            available = contentWidth;
        }
        layoutBox(ctx, child, available, -1.f, style.alignBlocks);
        child.x = left + child.margin[3];
        if (child.through) {
            pending = collapse(pending, collapse(child.outTop, child.outBottom));
            child.y = y;
            continue;
        }
        const Margins between = collapse(pending, child.outTop);
        if (first && topOpen) {
            topMargin = between;
            child.y = y;
        } else {
            y += between.value();
            child.y = y;
        }
        first = false;
        y = child.y + child.height;
        pending = child.outBottom;
    }

    Margins bottomMargin = marginOf(box.margin[2]);
    if (!first && bottomOpen) bottomMargin = collapse(bottomMargin, pending);
    else y += pending.value();
    y = std::max(y, floatBottom);

    box.height = vEdges(box) + usedHeight(ctx, box, y);
    box.through = first && floats.empty() && topOpen && bottomOpen && box.height <= 0.f;
    if (box.through) {
        box.outTop = collapse(collapse(marginOf(box.margin[0]), marginOf(box.margin[2])), pending);
        box.outBottom = {};
    } else {
        box.outTop = topOpen && !first ? collapse(marginOf(box.margin[0]), topMargin) : marginOf(box.margin[0]);
        box.outBottom = bottomMargin;
    }
    setFirstBaseline(box);
}

// Longest line of a code block, in columns.
[[nodiscard]] size_t longestLine(const CodeInfo& code) {
    size_t longest = 0;
    for (size_t i = 0; i < code.starts.size(); ++i) {
        const size_t begin = code.starts[i];
        const size_t end = i + 1 < code.starts.size() ? code.starts[i + 1] - 1 : code.text.size();
        longest = std::max(longest, end > begin ? end - begin : 0);
    }
    return longest;
}

[[nodiscard]] Widths measureBlock(Ctx& ctx, Box& box) {
    Widths content{};
    for (auto& child : box.children) {
        const Widths widths = intrinsicOf(ctx, *child);
        content.min = std::max(content.min, widths.min);
        content.max = std::max(content.max, widths.max);
    }
    return content;
}

[[nodiscard]] Widths measureBox(Ctx& ctx, Box& box) {
    if (box.kind == BoxKind::paragraph) {
        auto& paragraph = *box.paragraph;
        if (ctx.late()) {
            const float size = paragraph.ifc.size > 0 ? paragraph.ifc.size : 13.f * ctx.scale;
            return {size * 6.f, static_cast<float>(paragraph.ifc.text.size()) * size * .5f};
        }
        resolveObjects(ctx, paragraph, kUnbounded, true);
        const text::Intrinsic widths = text::intrinsic(paragraph.ifc);
        return {widths.minWidth, widths.maxWidth};
    }
    const Style& style = styleOf(box);
    resolveEdges(ctx, box, 0.f);
    Widths content{};
    switch (box.kind) {
    case BoxKind::table: content = measureTable(ctx, box); break;
    case BoxKind::flex: content = measureFlex(ctx, box); break;
    case BoxKind::grid: content = measureGrid(ctx, box); break;
    case BoxKind::replaced: {
        const Size size = replacedSize(ctx, box, kUnbounded, true);
        content = {compressible(box) ? 0.f : size.w, size.w};
        break;
    }
    case BoxKind::code: {
        const CodeInfo& code = *box.code;
        content.max = static_cast<float>(longestLine(code)) * code.charWidth;
        content.min = std::min(content.max, 8.f * code.charWidth);
        break;
    }
    default: content = measureBlock(ctx, box); break;
    }
    const float edges = hEdges(box), margins = box.margin[1] + box.margin[3];
    const float adjust = borderSizing(box) ? edges : 0.f;
    if (box.kind != BoxKind::replaced) {
        if (style.width.fixed()) {
            const float specified = std::max(0.f, style.width.px * ctx.scale - adjust);
            if (style.display == Display::cell) content.max = std::max(content.min, specified);   // a hint, not a floor
            else content.min = content.max = specified;
        }
        if (style.minWidth.fixed()) {
            const float low = std::max(0.f, style.minWidth.px * ctx.scale - adjust);
            content.min = std::max(content.min, low);
            content.max = std::max(content.max, low);
        }
        if (style.maxWidth.fixed()) {
            const float high = std::max(0.f, style.maxWidth.px * ctx.scale - adjust);
            content.min = std::min(content.min, high);
            content.max = std::min(content.max, high);
        }
    }
    return {content.min + edges + margins, content.max + edges + margins};
}
}  // namespace

const Style& styleOf(const Box& box) noexcept {
    static const Style none;
    return box.style ? *box.style : none;
}

bool borderOn(const Style& style, int side) noexcept { return style.borderStyle[side] != LineStyle::none && style.borderWidth[side] > 0; }

void resolveEdges(const Ctx& ctx, Box& box, float base) {
    if (!box.style) {
        std::fill(std::begin(box.margin), std::end(box.margin), 0.f);
        std::fill(std::begin(box.border), std::end(box.border), 0.f);
        std::fill(std::begin(box.padding), std::end(box.padding), 0.f);
        return;
    }
    const Style& style = *box.style;
    const bool cell = style.display == Display::cell;
    for (int i = 0; i < 4; ++i) {
        box.border[i] = borderOn(style, i) ? snapBorder(style.borderWidth[i] * ctx.scale) : 0.f;
        box.padding[i] = std::max(0.f, style.padding[i].at(base, ctx.scale));
        box.margin[i] = cell || !style.margin[i].set ? 0.f : style.margin[i].at(base, ctx.scale);
    }
}

float resolveWidth(const Ctx& ctx, Box& box, float containing, float forced, float natural, bool centre) {
    const Style& style = styleOf(box);
    resolveEdges(ctx, box, containing);
    const float edges = hEdges(box);
    const bool cell = style.display == Display::cell;
    const auto automatic = [&](int side) {
        if (!box.style || cell) return false;
        return !style.margin[side].set || (centre && style.margin[side].px == 0 && style.margin[side].pct == 0);
    };
    const bool autoLeft = automatic(3), autoRight = automatic(1);
    float left = box.margin[3], right = box.margin[1];
    float content{};
    if (forced >= 0) {
        content = std::max(0.f, forced - edges);
    } else {
        const float adjust = borderSizing(box) ? edges : 0.f;
        const float low = style.minWidth.set ? std::max(0.f, style.minWidth.at(containing, ctx.scale) - adjust) : 0.f;
        const float high = style.maxWidth.set ? std::max(0.f, style.maxWidth.at(containing, ctx.scale) - adjust) : kUnbounded;
        if (style.width.set) content = std::max(0.f, style.width.at(containing, ctx.scale) - adjust);
        else if (natural >= 0) content = std::max(0.f, natural - edges);
        else content = std::max(0.f, containing - left - right - edges);
        content = std::max(std::min(content, high), low);
    }
    const float extra = containing - (content + edges + left + right);
    if (extra > 0) {
        if (autoLeft && autoRight) left = right = extra / 2;
        else if (autoLeft) left = extra;
        else if (autoRight) right = extra;
    }
    box.margin[3] = left;
    box.margin[1] = right;
    return content + edges;
}

float usedHeight(const Ctx& ctx, const Box& box, float content) {
    const Style& style = styleOf(box);
    const float adjust = borderSizing(box) ? vEdges(box) : 0.f;
    if (style.height.fixed()) content = std::max(0.f, style.height.px * ctx.scale - adjust);
    if (style.minHeight.fixed()) content = std::max(content, std::max(0.f, style.minHeight.px * ctx.scale - adjust));
    if (style.maxHeight.fixed()) content = std::min(content, std::max(0.f, style.maxHeight.px * ctx.scale - adjust));
    return content;
}

void setFirstBaseline(Box& box) {
    box.baseline = -1;
    for (const auto& child : box.children) {
        if (child->through || child->baseline < 0) continue;
        if (child->style && child->style->floating != Float::none) continue;
        box.baseline = box.contentTop() + child->y + child->baseline;
        return;
    }
}

void layoutBox(Ctx& ctx, Box& box, float containing, float forced, bool centre) {
    containing = std::max(containing, 0.f);
    switch (box.kind) {
    case BoxKind::paragraph: layoutParagraph(ctx, box, forced >= 0 ? forced : containing); break;
    case BoxKind::replaced: layoutReplaced(ctx, box, containing, centre); break;
    case BoxKind::code: layoutCode(ctx, box, containing, forced, centre); break;
    case BoxKind::table: layoutTable(ctx, box, containing, forced, centre); break;
    case BoxKind::flex: layoutFlex(ctx, box, containing, forced, centre); break;
    case BoxKind::grid: layoutGrid(ctx, box, containing, forced, centre); break;
    default: layoutBlock(ctx, box, containing, forced, centre); break;
    }
}

Widths intrinsicOf(Ctx& ctx, Box& box) {
    if (box.minWidth >= 0) return {box.minWidth, box.maxWidth};
    const Widths widths = measureBox(ctx, box);
    box.minWidth = widths.min;
    box.maxWidth = std::max(widths.min, widths.max);
    return {box.minWidth, box.maxWidth};
}
}  // namespace eve::rich::layout

namespace eve::rich {
void layoutPage(Page& page, float width, const Deadline& deadline) {
    if (!page.root) return;
    layout::Ctx ctx{page.scale, deadline};
    Box& root = *page.root;
    try {
        layout::layoutBox(ctx, root, width, width, false);
    } catch (...) {
        ctx.cut = true;
    }
    root.x = root.y = 0;
    page.width = width;
    page.height = std::ceil(std::max(root.height, 0.f));
    if (ctx.cut) page.cut = true;
}
}
