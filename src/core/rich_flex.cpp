#include "rich_layout.h"
#include <algorithm>
#include <cmath>

// Flex and grid containers, approximated: flex rows and columns with grow/shrink/wrap/gap/justify/align, and grids
// made of fixed, percentage, fr and auto columns with row-major placement.
namespace eve::rich::layout {
namespace {
constexpr size_t kMaxTracks = 64;

[[nodiscard]] CrossAlign crossOf(const Style& container, const Style& item) noexcept {
    return item.alignSelf != CrossAlign::automatic ? item.alignSelf : container.alignItems;
}
[[nodiscard]] float gapOf(const Ctx& ctx, const Len& gap, float base) noexcept { return gap.set ? std::max(0.f, gap.at(base, ctx.scale)) : 0.f; }

struct Item {
    Box* box{};
    float basis{}, floor{}, grow{}, shrink{1}, size{};
    float marginLeft{}, marginRight{};
    bool autoLeft{}, autoRight{};
    [[nodiscard]] float margins() const noexcept { return marginLeft + marginRight; }
};

void finish(Box& box, float contentHeight, const Ctx& ctx) {
    box.height = vEdges(box) + usedHeight(ctx, box, contentHeight);
    box.baseline = -1;
    box.outTop = marginOf(box.margin[0]);
    box.outBottom = marginOf(box.margin[2]);
    box.through = false;
}

// Main-axis sizes of one flex line and the leftover room.
float resolveLine(std::vector<Item>& items, const std::vector<size_t>& line, float room, float gap, const Ctx& ctx) {
    float total = gap * static_cast<float>(line.size() - 1), grow = 0, shrinkWeight = 0;
    for (const size_t i : line) {
        Item& item = items[i];
        item.size = item.basis;
        total += item.basis + item.margins();
        grow += item.grow;
        shrinkWeight += item.shrink * item.basis;
    }
    float free = room - total;
    if (free > 0 && grow > 0) {
        for (const size_t i : line) items[i].size += free * items[i].grow / grow;
        free = 0;
    } else if (free < 0 && shrinkWeight > 0) {
        for (const size_t i : line) {
            Item& item = items[i];
            item.size = std::max(item.floor, item.basis + free * item.shrink * item.basis / shrinkWeight);
        }
    }
    float used = gap * static_cast<float>(line.size() - 1);
    for (const size_t i : line) {
        Item& item = items[i];
        const Style& style = styleOf(*item.box);
        const float adjust = borderSizing(*item.box) ? 0.f : hEdges(*item.box);
        if (style.maxWidth.fixed()) item.size = std::min(item.size, style.maxWidth.px * ctx.scale + adjust);
        if (style.minWidth.fixed()) item.size = std::max(item.size, style.minWidth.px * ctx.scale + adjust);
        used += item.size + item.margins();
    }
    return std::max(0.f, room - used);
}

void layoutRow(Ctx& ctx, Box& box, float contentWidth) {
    const Style& style = styleOf(box);
    const float gapX = gapOf(ctx, style.gapColumn, contentWidth), gapY = gapOf(ctx, style.gapRow, contentWidth);
    std::vector<Item> items;
    items.reserve(box.children.size());
    for (auto& child : box.children) {
        Box& b = *child;
        const Style& is = styleOf(b);
        resolveEdges(ctx, b, contentWidth);
        Item item;
        item.box = &b;
        item.autoLeft = b.style && !is.margin[3].set;
        item.autoRight = b.style && !is.margin[1].set;
        item.marginLeft = b.margin[3];
        item.marginRight = b.margin[1];
        const Widths widths = intrinsicOf(ctx, b);
        const float fixedMargins = item.margins();
        const float minContent = std::max(0.f, widths.min - fixedMargins), maxContent = std::max(0.f, widths.max - fixedMargins);
        const float adjust = borderSizing(b) ? 0.f : hEdges(b);
        if (is.flexBasis.set) item.basis = std::max(0.f, is.flexBasis.at(contentWidth, ctx.scale) + adjust);
        else if (is.width.set) item.basis = std::max(0.f, is.width.at(contentWidth, ctx.scale) + adjust);
        else item.basis = maxContent;
        item.floor = is.width.fixed() || is.flexBasis.fixed() ? std::min(minContent, 32.f * ctx.scale) : minContent;
        item.floor = std::min(item.floor, item.basis);
        item.grow = is.flexGrow;
        item.shrink = is.flexShrink;
        items.push_back(item);
    }

    std::vector<std::vector<size_t>> lines;
    {
        std::vector<size_t> current;
        float used = 0;
        for (size_t i = 0; i < items.size(); ++i) {
            const float outer = items[i].basis + items[i].margins();
            float need = current.empty() ? outer : used + gapX + outer;
            if (style.flexWrap && !current.empty() && need > contentWidth + .5f) {
                lines.push_back(std::move(current));
                current.clear();
                need = outer;
            }
            current.push_back(i);
            used = need;
        }
        if (!current.empty()) lines.push_back(std::move(current));
    }

    float y = 0;
    for (size_t l = 0; l < lines.size(); ++l) {
        const auto& line = lines[l];
        float free = resolveLine(items, line, contentWidth, gapX, ctx);
        const auto count = static_cast<float>(line.size());
        size_t autos = 0;
        for (const size_t i : line) autos += (items[i].autoLeft ? 1u : 0u) + (items[i].autoRight ? 1u : 0u);
        if (autos > 0 && free > 0) {
            const float share = free / static_cast<float>(autos);
            for (const size_t i : line) {
                if (items[i].autoLeft) items[i].marginLeft += share;
                if (items[i].autoRight) items[i].marginRight += share;
            }
            free = 0;
        }
        float offset = 0, gap = gapX;
        switch (style.justify) {
        case Justify::end: offset = free; break;
        case Justify::center: offset = free / 2; break;
        case Justify::between: if (line.size() > 1) gap += free / (count - 1); break;
        case Justify::around: gap += free / count; offset = free / (2 * count); break;
        case Justify::evenly: gap += free / (count + 1); offset = free / (count + 1); break;
        default: break;
        }

        float cross = 0, baseline = 0;
        float x = offset;
        for (const size_t i : line) {
            Item& item = items[i];
            Box& b = *item.box;
            layoutBox(ctx, b, contentWidth, item.size, false);
            b.margin[3] = item.marginLeft;
            b.margin[1] = item.marginRight;
            x += item.marginLeft;
            b.x = x;
            x += item.size + item.marginRight + gap;
            if (b.baseline >= 0) baseline = std::max(baseline, b.margin[0] + b.baseline);
        }
        std::vector<float> shift(line.size(), 0.f);
        for (size_t k = 0; k < line.size(); ++k) {
            const Box& b = *items[line[k]].box;
            if (crossOf(style, styleOf(b)) == CrossAlign::baseline && b.baseline >= 0) shift[k] = baseline - (b.margin[0] + b.baseline);
            cross = std::max(cross, shift[k] + b.height + b.margin[0] + b.margin[2]);
        }
        if (lines.size() == 1) cross = std::max(cross, usedHeight(ctx, box, cross));   // a lone line fills the container's own height
        for (size_t k = 0; k < line.size(); ++k) {
            Box& b = *items[line[k]].box;
            const Style& is = styleOf(b);
            const float outer = b.height + b.margin[0] + b.margin[2];
            float top = shift[k];
            switch (crossOf(style, is)) {
            case CrossAlign::stretch:
                if (!is.height.fixed()) b.height = std::max(b.height, cross - b.margin[0] - b.margin[2]);
                break;
            case CrossAlign::end: top = cross - outer; break;
            case CrossAlign::center: top = (cross - outer) / 2; break;
            default: break;
            }
            b.y = y + top + b.margin[0];
        }
        y += cross + (l + 1 < lines.size() ? gapY : 0.f);
    }
    finish(box, y, ctx);
}

void layoutColumn(Ctx& ctx, Box& box, float contentWidth) {
    const Style& style = styleOf(box);
    const float gap = gapOf(ctx, style.gapRow, contentWidth);
    float y = 0;
    bool first = true;
    for (auto& child : box.children) {
        Box& b = *child;
        const Style& is = styleOf(b);
        if (!first) y += gap;
        first = false;
        resolveEdges(ctx, b, contentWidth);
        const CrossAlign align = crossOf(style, is);
        const bool fill = align == CrossAlign::stretch || align == CrossAlign::automatic || is.width.set;
        if (fill) {
            layoutBox(ctx, b, contentWidth, -1.f, false);
        } else {
            const Widths widths = intrinsicOf(ctx, b);
            const float margins = b.margin[1] + b.margin[3];
            const float target = std::clamp(contentWidth - margins, std::max(0.f, widths.min - margins), std::max(0.f, widths.max - margins));
            layoutBox(ctx, b, contentWidth, target, false);
        }
        const float outerWidth = b.width + b.margin[1] + b.margin[3];
        float offset = 0;
        if (!fill) offset = align == CrossAlign::end ? contentWidth - outerWidth : align == CrossAlign::center ? (contentWidth - outerWidth) / 2 : 0.f;
        b.x = std::max(0.f, offset) + b.margin[3];
        b.y = y + b.margin[0];
        y += b.height + b.margin[0] + b.margin[2];
    }
    finish(box, y, ctx);
}

struct Track {
    enum class Kind : uint8_t { size, fraction, automatic } kind{Kind::automatic};
    float value{};   // size: device px; fraction: the fr factor
    float floor{};   // least size of a fraction or automatic track
};

[[nodiscard]] Track parseTrack(std::wstring_view token, const Ctx& ctx, const Style& style, float base) {
    token = css::trim(token);
    Track track;
    size_t used{};
    if (token.size() > 2 && css::equalsNoCase(token.substr(token.size() - 2), "fr")) {
        if (const auto number = css::scanNumber(token, used); number && used + 2 == token.size()) {
            track.kind = Track::Kind::fraction;
            track.value = std::max(0.f, *number);
            return track;
        }
    }
    if (css::startsWithNoCase(token, "minmax(") && token.back() == L')') {
        const auto parts = css::splitTop(token.substr(7, token.size() - 8), L',', 3);
        if (parts.size() == 2) {
            const Track low = parseTrack(parts[0], ctx, style, base), high = parseTrack(parts[1], ctx, style, base);
            const float floor = low.kind == Track::Kind::size ? low.value : 0.f;
            if (high.kind == Track::Kind::fraction) return {Track::Kind::fraction, high.value, floor};
            if (high.kind == Track::Kind::size) return {Track::Kind::size, std::max(floor, high.value), 0.f};
            return {Track::Kind::automatic, 0.f, floor};
        }
    }
    css::UnitContext units;
    units.fontSize = style.fontSize;
    const css::Length length = css::parseLength(token, units);
    if (length.valid) {
        track.kind = Track::Kind::size;
        track.value = std::max(0.f, length.px * ctx.scale + length.pct * .01f * base);
    }
    return track;
}

[[nodiscard]] std::vector<Track> parseTracks(const Ctx& ctx, const Style& style, float base, float gap, size_t items) {
    std::vector<Track> tracks;
    if (!style.gridColumns) return tracks;
    for (const auto token : css::splitSpace(*style.gridColumns, kMaxTracks)) {
        if (tracks.size() >= kMaxTracks) break;
        if (css::startsWithNoCase(token, "repeat(") && token.back() == L')') {
            const auto parts = css::splitTop(token.substr(7, token.size() - 8), L',', 3);
            if (parts.size() != 2) continue;
            std::vector<Track> unit;
            for (const auto part : css::splitSpace(parts[1], 16)) unit.push_back(parseTrack(part, ctx, style, base));
            if (unit.empty()) continue;
            const auto count = css::trim(parts[0]);
            size_t repeat = 1;
            if (css::equalsNoCase(count, "auto-fill") || css::equalsNoCase(count, "auto-fit")) {
                float least = gap * static_cast<float>(unit.size() - 1);
                for (const auto& t : unit) least += t.kind == Track::Kind::size ? t.value : std::max(t.floor, 1.f);
                repeat = static_cast<size_t>(std::max(1.f, std::floor((base + gap) / (least + gap))));
                if (css::equalsNoCase(count, "auto-fit")) repeat = std::min(repeat, std::max<size_t>(items, 1));
            } else if (const auto number = css::parseNumber(count)) {
                repeat = static_cast<size_t>(std::clamp(*number, 1.f, static_cast<float>(kMaxTracks)));
            }
            for (size_t k = 0; k < repeat && tracks.size() < kMaxTracks; ++k)
                for (const auto& t : unit)
                    if (tracks.size() < kMaxTracks) tracks.push_back(t);
        } else {
            tracks.push_back(parseTrack(token, ctx, style, base));
        }
    }
    return tracks;
}
}  // namespace

Widths measureFlex(Ctx& ctx, Box& box) {
    const Style& style = styleOf(box);
    Widths widths{};
    const float gap = gapOf(ctx, style.gapColumn, 0.f);
    float sumMin = 0, sumMax = 0, longest = 0;
    for (auto& child : box.children) {
        const Widths inner = intrinsicOf(ctx, *child);
        sumMin += inner.min;
        sumMax += inner.max;
        widths.min = std::max(widths.min, inner.min);
        longest = std::max(longest, inner.max);
    }
    const float gaps = box.children.empty() ? 0.f : gap * static_cast<float>(box.children.size() - 1);
    if (style.flexColumn) {
        widths.max = longest;
    } else {
        widths.max = sumMax + gaps;
        if (!style.flexWrap) widths.min = sumMin + gaps;
    }
    return widths;
}

Widths measureGrid(Ctx& ctx, Box& box) {
    const Style& style = styleOf(box);
    const float gap = gapOf(ctx, style.gapColumn, 0.f);
    const auto tracks = parseTracks(ctx, style, 0.f, gap, box.children.size());
    const size_t columns = std::max<size_t>(tracks.size(), 1);
    std::vector<Widths> column(columns);
    for (size_t i = 0; i < box.children.size(); ++i) {
        const Widths inner = intrinsicOf(ctx, *box.children[i]);
        Widths& slot = column[i % columns];
        slot.min = std::max(slot.min, inner.min);
        slot.max = std::max(slot.max, inner.max);
    }
    Widths widths{};
    for (size_t c = 0; c < columns; ++c) {
        if (c < tracks.size() && tracks[c].kind == Track::Kind::size) column[c].min = column[c].max = tracks[c].value;
        widths.min += column[c].min;
        widths.max += column[c].max;
    }
    const float gaps = gap * static_cast<float>(columns - 1);
    widths.min += gaps;
    widths.max += gaps;
    return widths;
}

void layoutFlex(Ctx& ctx, Box& box, float containing, float forced, bool centre) {
    box.width = resolveWidth(ctx, box, containing, forced, -1.f, centre);
    box.shift = 0;
    const float contentWidth = box.contentWidth();
    if (styleOf(box).flexColumn) layoutColumn(ctx, box, contentWidth);
    else layoutRow(ctx, box, contentWidth);
}

void layoutGrid(Ctx& ctx, Box& box, float containing, float forced, bool centre) {
    const Style& style = styleOf(box);
    box.width = resolveWidth(ctx, box, containing, forced, -1.f, centre);
    box.shift = 0;
    const float contentWidth = box.contentWidth();
    const float gapX = gapOf(ctx, style.gapColumn, contentWidth), gapY = gapOf(ctx, style.gapRow, contentWidth);
    auto tracks = parseTracks(ctx, style, contentWidth, gapX, box.children.size());
    if (tracks.empty()) tracks.push_back({Track::Kind::fraction, 1.f, 0.f});
    const size_t columns = tracks.size();

    std::vector<float> natural(columns, 0.f);
    for (size_t i = 0; i < box.children.size(); ++i) {
        Box& b = *box.children[i];
        resolveEdges(ctx, b, contentWidth);
        natural[i % columns] = std::max(natural[i % columns], intrinsicOf(ctx, b).max);
    }
    float fixed = gapX * static_cast<float>(columns - 1), fractions = 0;
    size_t automatics = 0;
    std::vector<float> width(columns, 0.f);
    for (size_t c = 0; c < columns; ++c) {
        switch (tracks[c].kind) {
        case Track::Kind::size: width[c] = tracks[c].value; fixed += width[c]; break;
        case Track::Kind::automatic: width[c] = std::max(natural[c], tracks[c].floor); fixed += width[c]; ++automatics; break;
        case Track::Kind::fraction: fractions += tracks[c].value; fixed += tracks[c].floor; break;
        }
    }
    const float leftover = std::max(0.f, contentWidth - fixed);
    for (size_t c = 0; c < columns; ++c) {
        if (tracks[c].kind == Track::Kind::fraction)
            width[c] = tracks[c].floor + (fractions > 0 ? leftover * tracks[c].value / fractions : 0.f);
        else if (tracks[c].kind == Track::Kind::automatic && fractions == 0 && automatics > 0)
            width[c] += leftover / static_cast<float>(automatics);
    }
    float total = gapX * static_cast<float>(columns - 1);
    for (const float w : width) total += w;
    if (total > contentWidth && total > 0) {
        const float factor = std::max(0.f, contentWidth - gapX * static_cast<float>(columns - 1)) / (total - gapX * static_cast<float>(columns - 1));
        for (auto& w : width) w = std::max(1.f, w * factor);
    }
    std::vector<float> columnX(columns, 0.f);
    float x = 0;
    for (size_t c = 0; c < columns; ++c) {
        columnX[c] = x;
        x += width[c] + gapX;
    }

    float y = 0;
    const size_t count = box.children.size();
    for (size_t row = 0; row * columns < count; ++row) {
        const size_t begin = row * columns, end = std::min(count, begin + columns);
        float rowHeight = 0;
        for (size_t i = begin; i < end; ++i) {
            Box& b = *box.children[i];
            const float margins = b.margin[1] + b.margin[3];
            layoutBox(ctx, b, width[i - begin], std::max(0.f, width[i - begin] - margins), false);
            b.x = columnX[i - begin] + b.margin[3];
            rowHeight = std::max(rowHeight, b.height + b.margin[0] + b.margin[2]);
        }
        for (size_t i = begin; i < end; ++i) {
            Box& b = *box.children[i];
            const Style& is = styleOf(b);
            const float outer = b.height + b.margin[0] + b.margin[2];
            float top = 0;
            switch (crossOf(style, is)) {
            case CrossAlign::stretch: if (!is.height.fixed()) b.height = std::max(b.height, rowHeight - b.margin[0] - b.margin[2]); break;
            case CrossAlign::end: top = rowHeight - outer; break;
            case CrossAlign::center: top = (rowHeight - outer) / 2; break;
            default: break;
            }
            b.y = y + top + b.margin[0];
        }
        y += rowHeight + (end < count ? gapY : 0.f);
    }
    finish(box, y, ctx);
}
}  // namespace eve::rich::layout
