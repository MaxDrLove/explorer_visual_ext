#include "dump_draw.h"
#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>

namespace eve::dump {
namespace {
constexpr size_t maxListed = 50000;      // rows or fields listed per table or block; a hostile report may hold millions
constexpr size_t maxPlanRows = 250000;   // rows listed for a whole report; blocks past it are left out
constexpr size_t maxColumns = 32;
constexpr size_t leadingRows = 16;       // rows whose cells are always measured to size the columns...
constexpr size_t longestCells = 8;       // ...plus, per column, this many of the longest ones

bool drawable(const binfo::Block& block) noexcept {
    const auto& table = block.table;
    return !block.title.empty() || !block.fields.empty() || !table.head.empty() || !table.rows.empty();
}

bool hasTable(const binfo::Table& table) noexcept { return !table.head.empty() || !table.rows.empty(); }

// Rows of a table that are not drawn: those the inspector left out and those past the cap of this page.
uint64_t hiddenRows(const binfo::Table& table) noexcept {
    const uint64_t excess = table.rows.size() > maxListed ? table.rows.size() - maxListed : 0;
    return table.omitted > UINT64_MAX - excess ? UINT64_MAX : table.omitted + excess;
}

// One line of text safe to draw: control characters become spaces and the length is bounded.
std::wstring flat(std::wstring_view text) {
    constexpr size_t cap = 1024;
    std::wstring out(text.substr(0, cap));
    if (text.size() > cap && !out.empty() && (out.back() & 0xfc00) == 0xd800) out.pop_back();   // half a surrogate pair
    for (auto& c : out)
        if (c < 0x20 || c == 0x7f) c = L' ';
    return out;
}

// `natural` widths squeezed into `room`: kept as they are when they fit, otherwise the narrow columns keep theirs and
// the wide ones share what is left equally.
std::vector<float> squeezed(const std::vector<float>& natural, float room) {
    std::vector<size_t> order(natural.size());
    std::iota(order.begin(), order.end(), size_t{});
    std::ranges::sort(order, {}, [&](size_t i) { return natural[i]; });
    auto width = natural;
    float left = room;
    for (size_t k = 0; k < order.size(); ++k) {
        const float fair = std::floor(left / static_cast<float>(order.size() - k));
        if (natural[order[k]] <= fair) {
            left -= natural[order[k]];
            continue;
        }
        for (size_t j = k; j < order.size(); ++j) width[order[j]] = fair;
        break;
    }
    return width;
}
}

const binfo::Report* reportOf(const Profile& profile) {
    if (!profile.size || !profile.report) return nullptr;
    return planOf(profile).rows.empty() ? nullptr : &*profile.report;
}

ReportPlan& planOf(const Profile& profile) {
    static std::mutex planning;
    std::scoped_lock lock(planning);
    if (!profile.plan) {
        auto plan = std::make_shared<ReportPlan>();
        if (profile.size && profile.report) plan->rows = reportRows(*profile.report);
        profile.plan = std::move(plan);
    }
    return *profile.plan;
}

std::vector<ReportRow> reportRows(const binfo::Report& report) {
    std::vector<ReportRow> rows;
    const auto add = [&](RowKind kind, size_t block, size_t item) {
        rows.push_back({kind, static_cast<uint32_t>(std::min<size_t>(block, UINT32_MAX)),
                        static_cast<uint32_t>(std::min<size_t>(item, UINT32_MAX))});
    };
    for (size_t b = 0; b < report.blocks.size() && rows.size() < maxPlanRows; ++b) {
        const auto& block = report.blocks[b];
        if (!drawable(block)) continue;
        if (!rows.empty()) add(RowKind::spacer, b, 0);
        if (!block.title.empty()) add(RowKind::title, b, 0);
        for (size_t i = 0; i < std::min(block.fields.size(), maxListed); ++i) add(RowKind::field, b, i);
        const auto& table = block.table;
        if (!hasTable(table)) continue;
        if (!table.head.empty()) add(RowKind::head, b, 0);
        for (size_t i = 0; i < std::min(table.rows.size(), maxListed); ++i) add(RowKind::cells, b, i);
        if (hiddenRows(table)) add(RowKind::more, b, 0);
    }
    return rows;
}

namespace draw {
ReportPainter::ReportPainter(const binfo::Report& report, ReportPlan& plan, const Language& language, Canvas& canvas,
                             Pen& pen, const Colors& colors, const Layout& layout)
    : report_(report), plan_(plan), language_(language), canvas_(canvas), pen_(pen), colors_(colors), l_(layout) {}

float ReportPainter::measure(Pen::Face face, std::wstring_view text) const { return pen_.width(face, flat(text)); }

void ReportPainter::fit() {
    if (plan_.pageWidth == l_.width && plan_.pageFont == l_.font && plan_.fields.size() == report_.blocks.size()) return;
    plan_.pageWidth = l_.width;
    plan_.pageFont = l_.font;
    plan_.fields.assign(report_.blocks.size(), nullptr);
    plan_.tables.assign(report_.blocks.size(), nullptr);
}

// The label column is as wide as the longest label, within 30% of the page and leaving the values a few characters.
std::shared_ptr<const ReportPlan::FieldColumns> ReportPainter::fieldsOf(size_t block) {
    std::scoped_lock lock(plan_.lock);
    fit();
    auto& slot = plan_.fields[block];
    if (slot) return slot;
    const auto& fields = report_.blocks[block].fields;
    float widest = 0;
    for (size_t i = 0; i < std::min<size_t>(fields.size(), 512); ++i)
        widest = std::max(widest, measure(Pen::ui, fields[i].label));
    const float gap = std::round(l_.font * 1.2f);
    const float room = std::max(0.f, l_.width - 2 * l_.margin - gap - l_.font * 4);
    const float label = std::ceil(std::min({widest, std::round(l_.width * .3f), room}));
    slot = std::make_shared<const ReportPlan::FieldColumns>(label, l_.margin + label + gap);
    return slot;
}

// Columns take the width of their content (measured on the first rows and on the longest cells: a table can have
// tens of thousands of rows); when they do not fit the wide ones shrink fairly, and in a very narrow pane the last ones
// are left out. The widths stay the same while the table scrolls, and are worked out once per page size.
std::shared_ptr<const ReportPlan::TableColumns> ReportPainter::columnsOf(size_t block) {
    std::scoped_lock lock(plan_.lock);
    fit();
    auto& slot = plan_.tables[block];
    if (slot) return slot;
    auto columns = std::make_shared<ReportPlan::TableColumns>();
    slot = columns;
    const auto& table = report_.blocks[block].table;
    const size_t listed = std::min(table.rows.size(), maxListed);
    size_t count = table.head.size();
    for (size_t r = 0; r < listed; ++r) count = std::max(count, table.rows[r].size());
    count = std::min(count, maxColumns);
    if (!count) return slot;

    std::vector<float> natural(count, 0.f);
    for (size_t c = 0; c < std::min(count, table.head.size()); ++c) natural[c] = measure(Pen::strong, table.head[c]);
    struct Candidate {
        size_t length, row;
    };
    std::vector<std::vector<Candidate>> longest(count);   // per column, ascending by length
    for (size_t r = 0; r < listed; ++r) {
        const auto& cells = table.rows[r];
        for (size_t c = 0; c < std::min(count, cells.size()); ++c) {
            auto& top = longest[c];
            const size_t length = cells[c].size();
            if (top.size() == longestCells) {
                if (length <= top.front().length) continue;
                top.erase(top.begin());
            }
            top.insert(std::ranges::upper_bound(top, length, {}, &Candidate::length), Candidate{length, r});
        }
    }
    for (size_t r = 0; r < std::min(listed, leadingRows); ++r)
        for (size_t c = 0; c < std::min(count, table.rows[r].size()); ++c)
            natural[c] = std::max(natural[c], measure(Pen::ui, table.rows[r][c]));
    for (size_t c = 0; c < count; ++c)
        for (const auto& candidate : longest[c])
            natural[c] = std::max(natural[c], measure(Pen::ui, table.rows[candidate.row][c]));
    for (auto& w : natural) w = std::ceil(w) + 1;

    const float room = std::max(0.f, l_.width - 2 * l_.margin);
    const float minimum = std::round(l_.font * 3.2f);
    const auto needed = [&](size_t n, float gap) { return static_cast<float>(n) * minimum + static_cast<float>(n - 1) * gap; };
    const float wanted = std::accumulate(natural.begin(), natural.end(), 0.f);
    float gap = std::round(l_.font * 1.5f);
    if (wanted + static_cast<float>(count - 1) * gap > room) gap = std::round(l_.font);
    if (needed(count, gap) > room) gap = std::round(l_.font * .75f);
    size_t shown = count;
    while (shown > 1 && needed(shown, gap) > room) --shown;
    natural.resize(shown);

    const float available = std::max(0.f, room - static_cast<float>(shown - 1) * gap);
    const float total = std::accumulate(natural.begin(), natural.end(), 0.f);
    columns->width = total > available ? squeezed(natural, available) : natural;
    float x = l_.margin;
    for (size_t c = 0; c < shown; ++c) {
        columns->x.push_back(x);
        columns->right.push_back(c < table.right.size() && table.right[c]);
        x += columns->width[c] + gap;
    }
    return slot;
}

void ReportPainter::draw(const ReportRow& row, float y) {
    if (row.block >= report_.blocks.size()) return;
    const auto& block = report_.blocks[row.block];
    const float step = l_.step, margin = l_.margin, hair = hairline(l_);
    switch (row.kind) {
    case RowKind::spacer: return;
    case RowKind::title: sectionTitle(canvas_, pen_, colors_, l_, flat(block.title), y); return;
    case RowKind::field: {
        if (row.item >= block.fields.size()) return;
        const auto columns = fieldsOf(row.block);
        const auto& field = block.fields[row.item];
        pen_.put(Pen::ui, flat(field.label), margin, y, columns->label, step, colors_.muted);
        pen_.put(Pen::ui, flat(field.value), columns->value, y, l_.width - margin - columns->value, step, colors_.text);
        return;
    }
    case RowKind::head: {
        const auto columns = columnsOf(row.block);
        const auto& head = block.table.head;
        for (size_t c = 0; c < std::min(columns->x.size(), head.size()); ++c)
            pen_.put(Pen::strong, flat(head[c]), columns->x[c], y, columns->width[c], step - hair, colors_.text,
                     columns->right[c]);
        canvas_.fill({margin, y + step - hair, l_.width - margin, y + step}, colors_.rule);
        return;
    }
    case RowKind::cells: {
        if (row.item >= block.table.rows.size()) return;
        const auto columns = columnsOf(row.block);
        const auto& cells = block.table.rows[row.item];
        if (row.item % 2 == 1) canvas_.fill({0, y, l_.width, y + step}, colors_.stripe);
        for (size_t c = 0; c < std::min(columns->x.size(), cells.size()); ++c)
            pen_.put(Pen::ui, flat(cells[c]), columns->x[c], y, columns->width[c], step, colors_.text, columns->right[c]);
        return;
    }
    case RowKind::more: {
        const auto text = std::format(L"\u2026 {} {}", groupedNumber(hiddenRows(block.table), language_),
                                      language_.text(L"more rows"));
        pen_.put(Pen::ui, text, margin, y, std::max(0.f, l_.width - 2 * margin), step, colors_.faint);
        return;
    }
    }
}
}
}
