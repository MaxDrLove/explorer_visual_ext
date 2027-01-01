#pragma once
#include "rich_box.h"

// Internal interface of the layout files: rich_layout.cpp (blocks, paragraphs, replaced elements, code, entry point),
// rich_table.cpp and rich_flex.cpp (flex and grid containers). Everything is in device px.
namespace eve::rich::layout {
inline constexpr float kUnbounded = 1e6f;   // "no limit" for the max-content measurements

struct Ctx {
    float scale{1};
    Deadline deadline;
    bool cut{};
    uint32_t ticks{};
    // True once the time budget is spent: the remaining boxes are estimated instead of measured with DirectWrite.
    [[nodiscard]] bool late() noexcept {
        if (!cut && (++ticks & 15) == 0 && deadline.expired()) cut = true;
        return cut;
    }
};

// Min-content and max-content widths of a box including its horizontal margins.
struct Widths {
    float min{}, max{};
};

[[nodiscard]] const Style& styleOf(const Box& box) noexcept;
[[nodiscard]] bool borderOn(const Style& style, int side) noexcept;
[[nodiscard]] inline float hEdges(const Box& box) noexcept { return box.border[1] + box.border[3] + box.padding[1] + box.padding[3]; }
[[nodiscard]] inline float vEdges(const Box& box) noexcept { return box.border[0] + box.border[2] + box.padding[0] + box.padding[2]; }

// Margins, borders and paddings of `box` in device px; percentages resolve against `base` (the containing width).
void resolveEdges(const Ctx& ctx, Box& box, float base);
// Border-box width of `box` in a container `containing` wide. `forced` (>= 0) overrides everything; otherwise a
// specified width wins, then `natural` (>= 0: the width of a shrink-to-fit box), then the box fills the container.
// Auto margins are resolved (centring) and stored in box.margin.
[[nodiscard]] float resolveWidth(const Ctx& ctx, Box& box, float containing, float forced, float natural, bool centre);
// Lays `box` out in a container `containing` px wide. box.x/y stay with the caller. `forced` is a border-box width.
void layoutBox(Ctx& ctx, Box& box, float containing, float forced, bool centre);
[[nodiscard]] Widths intrinsicOf(Ctx& ctx, Box& box);
// Content height of `box` given the natural height of its content: specified height, min-height and max-height applied.
[[nodiscard]] float usedHeight(const Ctx& ctx, const Box& box, float content);
void setFirstBaseline(Box& box);
// Tables size their border box with `width`, whatever box-sizing says.
[[nodiscard]] inline bool borderSizing(const Box& box) noexcept { return box.kind == BoxKind::table || (box.style && box.style->borderBox); }

void layoutTable(Ctx& ctx, Box& table, float containing, float forced, bool centre);
void layoutFlex(Ctx& ctx, Box& box, float containing, float forced, bool centre);
void layoutGrid(Ctx& ctx, Box& box, float containing, float forced, bool centre);
// Content-box min/max widths of a table, flex or grid container (no border, padding or margin of the box itself).
[[nodiscard]] Widths measureTable(Ctx& ctx, Box& table);
[[nodiscard]] Widths measureFlex(Ctx& ctx, Box& box);
[[nodiscard]] Widths measureGrid(Ctx& ctx, Box& box);
}
