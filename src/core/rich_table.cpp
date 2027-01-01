#include "rich_layout.h"
#include <algorithm>
#include <cmath>
#include <numeric>

// Automatic table layout: column widths from the cells' min/max-content widths and width hints, row heights with
// row spans, vertical alignment inside the cells, captions, separate and collapsed borders.
namespace eve::rich::layout {
namespace {
struct Grid {
    uint32_t rows{}, cols{};
    std::vector<float> min, max, pct;      // per column: content-based widths and a percentage hint
    std::vector<uint8_t> fixed;            // the column has a specified px width
    float spacingX{}, spacingY{};
    std::vector<Box*> cells, captions;
};

// Adds `extra` to the columns [first, first + span), in proportion to their `weight` (evenly when all are zero).
void spread(std::vector<float>& target, const std::vector<float>& weight, uint32_t first, uint32_t span, float extra) {
    float total = 0;
    for (uint32_t c = first; c < first + span; ++c) total += weight[c];
    for (uint32_t c = first; c < first + span; ++c)
        target[c] += total > 0 ? extra * weight[c] / total : extra / static_cast<float>(span);
}

Grid analyse(Ctx& ctx, Box& table) {
    Grid grid;
    const Style& style = styleOf(table);
    grid.rows = table.cell.row;
    grid.cols = table.cell.col;
    grid.spacingX = style.collapse ? 0.f : std::round(style.spacingX * ctx.scale);
    grid.spacingY = style.collapse ? 0.f : std::round(style.spacingY * ctx.scale);
    grid.min.assign(grid.cols, 0.f);
    grid.max.assign(grid.cols, 0.f);
    grid.pct.assign(grid.cols, 0.f);
    grid.fixed.assign(grid.cols, 0);
    for (auto& child : table.children) (child->caption ? grid.captions : grid.cells).push_back(child.get());

    const auto span = [&](const Box& cell) {
        return std::min<uint32_t>(cell.cell.colSpan, grid.cols > cell.cell.col ? grid.cols - cell.cell.col : 0);
    };
    for (Box* cell : grid.cells) {
        const uint32_t first = cell->cell.col, columns = span(*cell);
        if (columns != 1) continue;
        const Style& cs = styleOf(*cell);
        const Widths widths = intrinsicOf(ctx, *cell);
        grid.min[first] = std::max(grid.min[first], widths.min);
        grid.max[first] = std::max(grid.max[first], widths.max);
        if (cs.width.fixed()) grid.fixed[first] = 1;
        else if (cs.width.set && cs.width.pct > 0) grid.pct[first] = std::max(grid.pct[first], std::min(cs.width.pct, 100.f));
    }
    for (Box* cell : grid.cells) {
        const uint32_t first = cell->cell.col, columns = span(*cell);
        if (columns < 2) continue;
        const Widths widths = intrinsicOf(ctx, *cell);
        const float gaps = grid.spacingX * static_cast<float>(columns - 1);
        float haveMin = gaps, haveMax = gaps;
        for (uint32_t c = first; c < first + columns; ++c) { haveMin += grid.min[c]; haveMax += grid.max[c]; }
        if (widths.min > haveMin) spread(grid.min, grid.max, first, columns, widths.min - haveMin);
        if (widths.max > haveMax) spread(grid.max, grid.max, first, columns, widths.max - haveMax);
    }
    for (uint32_t c = 0; c < grid.cols; ++c) {
        // Whole pixels, so rounding the columns never leaves one narrower than its content.
        grid.min[c] = std::ceil(grid.min[c] - .001f);
        grid.max[c] = std::max(std::ceil(grid.max[c] - .001f), grid.min[c]);
    }
    return grid;
}

// Widths of the columns when `available` px are left for them once the spacing is taken out.
std::vector<float> columnWidths(const Grid& grid, float available) {
    const size_t count = grid.cols;
    std::vector<float> width(count, 0.f);
    if (count == 0) return width;
    available = std::max(available, 0.f);
    std::vector<uint8_t> share(count, 0);   // columns whose width a percentage decided
    float taken = 0, percents = 0;
    for (size_t c = 0; c < count; ++c) percents += grid.pct[c];
    if (percents > 0) {
        const float factor = percents > 100.f ? 100.f / percents : 1.f;
        for (size_t c = 0; c < count; ++c) {
            if (grid.pct[c] <= 0) continue;
            width[c] = std::max(grid.min[c], available * grid.pct[c] * factor * .01f);
            share[c] = 1;
            taken += width[c];
        }
    }
    float lows = 0, highs = 0, flexible = 0;
    for (size_t c = 0; c < count; ++c) {
        if (share[c]) continue;
        lows += grid.min[c];
        highs += grid.max[c];
        if (!grid.fixed[c]) flexible += grid.max[c];
    }
    const float rest = available - taken;
    if (rest >= highs) {
        const float extra = rest - highs;
        const bool byFlexible = flexible > 0;
        float weightSum = 0;
        for (size_t c = 0; c < count; ++c)
            if (!share[c] && (!byFlexible || !grid.fixed[c])) weightSum += grid.max[c];
        size_t members = 0;
        for (size_t c = 0; c < count; ++c)
            if (!share[c] && (!byFlexible || !grid.fixed[c])) ++members;
        for (size_t c = 0; c < count; ++c) {
            if (share[c]) continue;
            width[c] = grid.max[c];
            if (byFlexible && grid.fixed[c]) continue;
            if (weightSum > 0) width[c] += extra * grid.max[c] / weightSum;
            else if (members > 0) width[c] += extra / static_cast<float>(members);
        }
    } else if (rest >= lows && highs > lows) {
        const float t = (rest - lows) / (highs - lows);
        for (size_t c = 0; c < count; ++c)
            if (!share[c]) width[c] = grid.min[c] + (grid.max[c] - grid.min[c]) * t;
    } else {
        // Even the narrowest layout does not fit: the widest columns give way first, so short words stay whole.
        std::vector<size_t> order;
        for (size_t c = 0; c < count; ++c)
            if (!share[c]) order.push_back(c);
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return grid.min[a] < grid.min[b]; });
        float left = std::max(rest, 0.f);
        for (size_t i = 0; i < order.size(); ++i) {
            const size_t c = order[i];
            width[c] = std::max(1.f, std::min(grid.min[c], left / static_cast<float>(order.size() - i)));
            left = std::max(0.f, left - width[c]);
        }
    }
    float total = 0;
    for (const float w : width) total += w;
    if (total > available && total > 0) {
        const float factor = available / total;
        for (auto& w : width) w = std::max(1.f, w * factor);
    }
    return width;
}

float spacingTotal(const Grid& grid) noexcept { return grid.cols == 0 ? 0.f : grid.spacingX * static_cast<float>(grid.cols + 1); }

// Preferred width of the columns plus spacing; percentage columns ask for enough room for their share.
float preferredGrid(const Grid& grid) noexcept {
    float sum = 0, percentNeed = 0;
    for (size_t c = 0; c < grid.cols; ++c) {
        sum += grid.max[c];
        if (grid.pct[c] > 0) percentNeed = std::max(percentNeed, grid.max[c] * 100.f / grid.pct[c]);
    }
    return std::max(sum, percentNeed) + spacingTotal(grid);
}
}  // namespace

Widths measureTable(Ctx& ctx, Box& table) {
    const Grid grid = analyse(ctx, table);
    Widths widths;
    for (size_t c = 0; c < grid.cols; ++c) widths.min += grid.min[c];
    widths.min += spacingTotal(grid);
    widths.max = std::max(preferredGrid(grid), widths.min);
    for (Box* caption : grid.captions) {
        const Widths inner = intrinsicOf(ctx, *caption);
        widths.min = std::max(widths.min, inner.min);
        widths.max = std::max(widths.max, inner.max);
    }
    return widths;
}

void layoutTable(Ctx& ctx, Box& table, float containing, float forced, bool centre) {
    const Style& style = styleOf(table);
    const Grid grid = analyse(ctx, table);
    resolveEdges(ctx, table, containing);
    const float edges = hEdges(table);
    const float room = std::max(0.f, containing - table.margin[1] - table.margin[3]);

    float minimum = spacingTotal(grid);
    for (size_t c = 0; c < grid.cols; ++c) minimum += grid.min[c];
    float natural{};
    if (forced >= 0) {
        natural = forced;
    } else {
        if (style.width.set) natural = std::max(style.width.at(containing, ctx.scale), minimum + edges);
        else natural = preferredGrid(grid) + edges;
        natural = std::max(std::min(natural, room), std::min(minimum + edges, room));
        if (style.minWidth.set) natural = std::max(natural, style.minWidth.at(containing, ctx.scale));
        if (style.maxWidth.set) natural = std::min(natural, std::max(style.maxWidth.at(containing, ctx.scale), edges));
    }
    table.width = resolveWidth(ctx, table, containing, natural, -1.f, centre);
    table.shift = 0;
    const float inner = std::max(0.f, table.width - edges);
    auto widths = columnWidths(grid, inner - spacingTotal(grid));
    // Whole-pixel columns keep every cell edge crisp: the boundaries, not the widths, are rounded, so nothing drifts.
    for (float boundary = 0, rounded = 0; auto& w : widths) {
        boundary += w;
        const float edge = std::round(boundary);
        w = edge - rounded;
        rounded = edge;
    }

    std::vector<float> columnX(grid.cols, 0.f);
    float x = grid.spacingX;
    for (uint32_t c = 0; c < grid.cols; ++c) {
        columnX[c] = x;
        x += widths[c] + grid.spacingX;
    }
    const auto widthOf = [&](uint32_t first, uint32_t columns) {
        float w = grid.spacingX * static_cast<float>(columns - 1);
        for (uint32_t c = first; c < first + columns; ++c) w += widths[c];
        return w;
    };

    std::vector<float> rowHeight(grid.rows, 0.f);
    std::vector<float> natural2(grid.cells.size(), 0.f);
    for (size_t i = 0; i < grid.cells.size(); ++i) {
        Box& cell = *grid.cells[i];
        if (cell.cell.col >= grid.cols || cell.cell.row >= grid.rows) continue;
        const uint32_t columns = std::min<uint32_t>(cell.cell.colSpan, grid.cols - cell.cell.col);
        const float w = widthOf(cell.cell.col, columns);
        layoutBox(ctx, cell, w, w, false);
        cell.x = columnX[cell.cell.col];
        natural2[i] = cell.height;
        if (cell.cell.rowSpan <= 1) rowHeight[cell.cell.row] = std::max(rowHeight[cell.cell.row], cell.height);
    }
    for (size_t i = 0; i < grid.cells.size(); ++i) {
        const Box& cell = *grid.cells[i];
        if (cell.cell.rowSpan <= 1 || cell.cell.row >= grid.rows) continue;
        const uint32_t rows = std::min<uint32_t>(cell.cell.rowSpan, grid.rows - cell.cell.row);
        float have = grid.spacingY * static_cast<float>(rows - 1);
        for (uint32_t r = cell.cell.row; r < cell.cell.row + rows; ++r) have += rowHeight[r];
        if (natural2[i] > have) {
            const float add = (natural2[i] - have) / static_cast<float>(rows);
            for (uint32_t r = cell.cell.row; r < cell.cell.row + rows; ++r) rowHeight[r] += add;
        }
    }

    for (auto& h : rowHeight) h = std::max(0.f, std::ceil(h - .02f));   // whole-pixel rows, like the columns

    float captionTop = 0, captionBottom = 0;
    for (Box* caption : grid.captions) {
        layoutBox(ctx, *caption, inner, inner, false);
        caption->x = 0;
        if (caption->style && caption->style->captionBottom) {
            caption->y = -1;   // placed below the grid once its height is known
            captionBottom += caption->height + caption->margin[0] + caption->margin[2];
        } else {
            caption->y = captionTop + caption->margin[0];
            captionTop += caption->height + caption->margin[0] + caption->margin[2];
        }
    }

    std::vector<float> rowY(grid.rows, 0.f);
    float y = grid.rows == 0 ? 0.f : grid.spacingY;
    for (uint32_t r = 0; r < grid.rows; ++r) {
        rowY[r] = y;
        y += rowHeight[r] + grid.spacingY;
    }
    for (size_t i = 0; i < grid.cells.size(); ++i) {
        Box& cell = *grid.cells[i];
        if (cell.cell.col >= grid.cols || cell.cell.row >= grid.rows) continue;
        const uint32_t rows = std::min<uint32_t>(cell.cell.rowSpan, grid.rows - cell.cell.row);
        float full = grid.spacingY * static_cast<float>(rows - 1);
        for (uint32_t r = cell.cell.row; r < cell.cell.row + rows; ++r) full += rowHeight[r];
        const float slack = std::max(0.f, full - natural2[i]);
        const VerticalAlign align = styleOf(cell).vertical;
        cell.shift = align == VerticalAlign::top || align == VerticalAlign::textTop ? 0.f
            : align == VerticalAlign::bottom || align == VerticalAlign::textBottom ? slack : slack / 2;
        cell.height = std::max(full, natural2[i]);
        cell.y = captionTop + rowY[cell.cell.row];
    }
    float belowY = captionTop + y;
    for (Box* caption : grid.captions) {
        if (caption->y >= 0) continue;
        caption->y = belowY + caption->margin[0];
        belowY += caption->height + caption->margin[0] + caption->margin[2];
    }

    table.height = vEdges(table) + usedHeight(ctx, table, captionTop + y + captionBottom);
    table.baseline = -1;
    table.outTop = marginOf(table.margin[0]);
    table.outBottom = marginOf(table.margin[2]);
    table.through = false;
}
}  // namespace eve::rich::layout
