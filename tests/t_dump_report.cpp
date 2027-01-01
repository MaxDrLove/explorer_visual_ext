#include "t_dump_fixtures.h"
#include <chrono>
#include <thread>

// DataDumpHandler, part 3: the report of a program, a library or a font above its bytes. The reports are made by hand
// here, so these tests hold whatever the inspectors of binfo.cpp find; what they find is tested with them.
namespace {
using namespace tests;
namespace fx = tests::dumpfx;
using namespace std::literals;
using dump::RowKind;
using fx::countPixels, fx::detail, fx::expectSame, fx::hasDetail, fx::pane, fx::propertiesOf, fx::whole;

PreviewPage pageOf(const Document& doc, size_t first = 0) { return fx::render(doc, first); }
dump::draw::Colors lightColors() { return dump::draw::colorsOf(true); }

// Where the rows of a page are: the summary band, then rows of one height from the top of the page.
struct Geometry {
    dump::Layout l;
    UINT band, step, margin;
    [[nodiscard]] UINT top(size_t row) const { return band + static_cast<UINT>(row) * step; }
};
Geometry geometryOf(Viewport view, uint64_t size) {
    const auto l = fx::layoutFor(view, size);
    return {l, whole(l.bandHeight), whole(l.step), whole(l.margin)};
}
// The index, among the rows of a report, of the given row.
size_t indexOf(const std::vector<dump::ReportRow>& rows, RowKind kind, size_t block, size_t item = 0) {
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].kind == kind && rows[i].block == block && rows[i].item == item) return i;
    throw std::runtime_error("the report has no such row");
}
// Pixels of the text colour of a light page (dark, unlike the muted labels) in a region: values, not labels.
size_t solidInk(const Bitmap& image, UINT top, UINT bottom, UINT left, UINT right) {
    size_t found = 0;
    for (UINT y = top; y < std::min(bottom, image.height); ++y)
        for (UINT x = left; x < std::min(right, image.width); ++x) found += fx::brightness(fx::rgbAt(image, x, y)) < 70;
    return found;
}
size_t reportRowCount(const binfo::Report& report) { return dump::reportRows(report).size(); }
int off(UINT a, UINT b) { return std::abs(static_cast<int>(a) - static_cast<int>(b)); }
std::chrono::milliseconds timed(auto&& work) {
    const auto start = std::chrono::steady_clock::now();
    work();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
}

// ---- The rows ----------------------------------------------------------------------------------------------------
EVE_TEST(dump_report_rows_follow_the_blocks) {
    binfo::Report report;
    report.kind = L"Test";
    binfo::Block a, b, c, d, e;
    a.title = L"A";
    a.fields = {{L"x", L"1"}, {L"y", L"2"}};
    b.title = L"B";
    b.table.head = {L"h1", L"h2"};
    b.table.rows = {{L"1", L"2"}, {L"3", L"4"}};
    b.table.omitted = 5;
    d.fields = {{L"z", L"3"}};   // no title
    e.table.rows = {{L"only"}};  // no title, no header, nothing left out
    report.blocks = {a, b, c, d, e};   // c has nothing to draw
    const auto rows = dump::reportRows(report);
    std::string shape;
    for (const auto& row : rows) shape += "stfhcm"[static_cast<size_t>(row.kind)];
    CHECK(shape == "tffsthccmsfsc");
    CHECK(rows[2].block == 0 && rows[2].item == 1);
    CHECK(rows[7].block == 1 && rows[7].item == 1);
    CHECK(rows[10].block == 3 && rows[12].block == 4);

    const binfo::Report nothing;
    CHECK(dump::reportRows(nothing).empty());
    binfo::Report hollow;
    hollow.blocks.resize(4);
    CHECK(dump::reportRows(hollow).empty());
    binfo::Report leftOut;
    leftOut.blocks.resize(1);
    leftOut.blocks[0].table.omitted = 7;   // rows that are not there have no table to be left out of
    CHECK(dump::reportRows(leftOut).empty());
}

EVE_TEST(dump_report_rows_are_capped) {
    // 50,000 fields and 50,000 table rows are listed, and a "more" row says there is more
    const auto rows = dump::reportRows(fx::repeatedReport(1, 60000, 70000, 2, 3));
    CHECK(rows.size() == 1 + 50000 + 1 + 50000 + 1);
    CHECK(rows.back().kind == RowKind::more);
    // Whole blocks are left out past about 250,000 rows
    const auto many = dump::reportRows(fx::repeatedReport(1000, 0, 300, 1));
    CHECK(many.size() >= 250000 && many.size() < 250400);
}

// ---- The page ----------------------------------------------------------------------------------------------------
EVE_TEST(dump_report_page_counts_the_report_and_the_bytes) {
    const auto report = fx::peReport();
    const size_t planned = reportRowCount(report);
    const auto content = fx::noise(1 << 20);
    const auto g = geometryOf(pane, content.size());
    const size_t capacity = g.l.reportCapacity, total = planned + dump::hexIntroRows + dump::rowCount(content.size(), g.l.perRow);
    CHECK(planned > 30 && capacity > 40 && total > capacity);

    const auto doc = fx::reported(content, report);
    auto page = pageOf(doc);
    CHECK(page.total == total && page.visible == capacity && page.first == 0);
    CHECK(page.bitmap.width == pane.width && page.bitmap.height == pane.height);
    validate(page.bitmap, 900);
    page = pageOf(doc, 1000);
    CHECK(page.first == 1000 && page.visible == capacity && page.total == total);
    page = pageOf(doc, SIZE_MAX);
    CHECK(page.first == total - capacity && page.visible == capacity);
    page = pageOf(doc, total - capacity + 1);
    CHECK(page.first == total - capacity);

    // A report with fewer rows to left out has fewer rows to scroll
    CHECK(reportRowCount(fx::peReport(12, 0)) + 1 == planned);

    // A small file: the report still scrolls away to show the few rows of bytes
    const auto brief = fx::reported(fx::noise(200), report);
    const size_t briefTotal = planned + dump::hexIntroRows + dump::rowCount(200, g.l.perRow);
    CHECK(briefTotal > capacity);
    page = pageOf(brief, SIZE_MAX);
    CHECK(page.total == briefTotal && page.first == briefTotal - capacity);
    // ...and in a pane tall enough for all of it there is nothing to scroll
    const Viewport tall{760, 2000, 96};
    const auto roomy = fx::reported(fx::noise(200), report, tall);
    page = pageOf(roomy, 5);
    CHECK(page.total == 0 && page.first == 0 && page.visible == briefTotal && page.bitmap.height == 2000);
}

// What a page of the report of a program looks like wherever it is drawn: the band with the chip of the format the
// report names, titles, a table with its header rule and its stripes, the rows left out, a blank row between blocks and,
// below the report, the titles of the hex dump. Only the rows the pane has room for are looked at.
void checkStructure(Viewport view, bool light) {
    setTheme(light ? Theme::light : Theme::dark);
    const auto restore = wil::scope_exit([] { setTheme(Theme::light); });
    const auto colors = dump::draw::colorsOf(light);
    const auto report = fx::peReport();
    const auto rows = dump::reportRows(report);
    const auto content = fx::noise(1 << 16, 8);
    const auto g = geometryOf(view, content.size());
    const auto page = pageOf(fx::reported(content, report, view));
    const UINT width = view.width;
    const auto shown = [&](size_t row) { return row < page.visible; };
    const auto at = [&](RowKind kind, size_t block, size_t item = 0) { return indexOf(rows, kind, block, item); };
    const auto ink = [&](size_t row) {
        return fx::inkShare(page.bitmap, colors.page, 0, g.top(row), width, g.top(row + 1));
    };
    CHECK(page.visible == g.l.reportCapacity && page.bitmap.width == width && page.bitmap.height == view.height);
    validate(page.bitmap, std::max(view.width, view.height));

    CHECK(fx::rgbAt(page.bitmap, width - 2, 2) == colors.panel);
    if (width >= 240) CHECK(countPixels(page.bitmap, colors.chip, 0, g.band) > 100);
    // A title: accent ink, then a hairline running on to the right margin
    const size_t title = at(RowKind::title, 0);
    CHECK(countPixels(page.bitmap, colors.accent, g.top(title), g.top(title + 1)) > 20);
    CHECK(countPixels(page.bitmap, dump::draw::mix(colors.page, colors.rule, .8f), g.top(title), g.top(title + 1),
                      width - g.margin - 30, width - g.margin) > 20);
    // A field: a muted label on the left (never the colour of the values), the value on its own column
    const size_t field = at(RowKind::field, 0, 8);
    if (shown(field)) {
        CHECK(fx::inkShare(page.bitmap, colors.page, 0, g.top(field), g.margin + 40, g.top(field + 1)) > 0.05);
        CHECK(countPixels(page.bitmap, colors.text, g.top(field), g.top(field + 1), 0, g.margin + 20) == 0);
        CHECK(countPixels(page.bitmap, colors.text, g.top(field), g.top(field + 1), g.margin + width * 3 / 10 + 20) > 20);
    }
    // A blank row apart the blocks
    const size_t spacer = at(RowKind::spacer, 1);
    if (shown(spacer)) CHECK(ink(spacer) == 0);
    // A table: a rule under the header, every other row striped
    const size_t head = at(RowKind::head, 1);
    if (shown(head)) CHECK(fx::rgbAt(page.bitmap, width / 2, g.top(head + 1) - 1) == colors.rule);
    for (size_t item = 0; item < 3; ++item) {
        const size_t row = at(RowKind::cells, 1, item);
        if (shown(row)) CHECK(fx::rgbAt(page.bitmap, width - 2, g.top(row) + 2) == (item % 2 ? colors.stripe : colors.page));
    }
    // The rows left out are counted in a faint row of their own
    const size_t more = at(RowKind::more, 2);
    if (shown(more)) {
        CHECK(ink(more) > 0.002);
        CHECK(countPixels(page.bitmap, colors.text, g.top(more), g.top(more + 1)) == 0);
    }
    // Then the bytes: a blank row, the "Hex dump" title, the column titles and the first row of the file
    const size_t intro = rows.size();
    if (shown(intro)) CHECK(ink(intro) == 0);
    if (shown(intro + 1)) CHECK(countPixels(page.bitmap, colors.accent, g.top(intro + 1), g.top(intro + 2)) > 20);
    if (shown(intro + 2)) CHECK(fx::inkShare(page.bitmap, colors.panel, 0, g.top(intro + 2), width, g.top(intro + 3)) > 0.01);
    if (shown(intro + 3)) CHECK(ink(intro + 3) > 0.01);
}

EVE_TEST(dump_report_page_draws_titles_fields_tables_and_the_hex_intro) {
    const auto report = fx::peReport();
    const auto rows = dump::reportRows(report);
    const auto content = fx::noise(1 << 16, 8);
    const auto g = geometryOf(pane, content.size());
    const auto page = pageOf(fx::reported(content, report));
    const auto plain = pageOf(fx::plain(content, pane, ".exe"));
    CHECK(page.visible > rows.size() + 4);   // the whole report and the start of the bytes are in view
    checkStructure(pane, true);

    // The band names the format after the report, the plain page after the signature
    CHECK(!fx::sameRows(page.bitmap, 0, plain.bitmap, 0, g.band));
    // Labels are muted and start at the margin, values are solid and start on one column
    const auto fieldTop = [&](size_t item) { return g.top(indexOf(rows, RowKind::field, 0, item)); };
    const UINT first = fieldTop(0), path = fieldTop(10);
    const auto labelAt = fx::inkSpan(page.bitmap, first, first + g.step, 0, 100);
    CHECK(labelAt.any && std::abs(int(labelAt.first) - int(g.margin)) <= 2);
    CHECK(solidInk(page.bitmap, first, first + g.step, 0, 100) == 0);
    CHECK(solidInk(page.bitmap, first, first + g.step, 100, pane.width) > 20);
    CHECK(solidInk(page.bitmap, path, path + g.step, 200, pane.width) > 100);   // a long value (a path) is drawn
    const auto valueColumn = [&](size_t item) {
        const UINT top = fieldTop(item);
        UINT x = 0;
        while (x < pane.width && solidInk(page.bitmap, top, top + g.step, x, x + 1) == 0) ++x;
        return static_cast<int>(x);
    };
    CHECK(valueColumn(0) > 100 && std::abs(valueColumn(0) - valueColumn(1)) < 6 && std::abs(valueColumn(3) - valueColumn(7)) < 6);
}

EVE_TEST(dump_report_scrolls_as_one_sequence_with_the_bytes) {
    const auto report = fx::peReport();
    const size_t planned = reportRowCount(report), lead = planned + dump::hexIntroRows;
    const auto content = fx::noise(1 << 20, 6);
    const auto g = geometryOf(pane, content.size());
    const UINT capacity = static_cast<UINT>(g.l.reportCapacity);
    const auto withReport = fx::reported(content, report), without = fx::plain(content, pane, ".exe");

    // One row of scrolling moves what is shown by one row, through the report, across the seam and in the bytes
    for (const size_t first : {size_t{0}, size_t{7}, planned - 3, lead - 2, lead + 100}) {
        const auto a = pageOf(withReport, first), b = pageOf(withReport, first + 1);
        CHECK(a.first == first && b.first == first + 1);
        CHECK(fx::sameRows(a.bitmap, g.band + g.step, b.bitmap, g.band, g.step * (capacity - 1)));
        CHECK(!fx::sameRows(a.bitmap, g.band, b.bitmap, g.band, g.step));
    }
    // The bytes begin where the report ends, and look as they do on a plain page
    const auto plainTop = pageOf(without, 0), seam = pageOf(withReport, lead);
    const UINT bodyTop = whole(g.l.bodyTop), rows = static_cast<UINT>(g.l.capacity);
    CHECK(fx::sameRows(seam.bitmap, g.band, plainTop.bitmap, bodyTop, rows * g.step));
    // The last row of the page is the last row of the file
    const auto end = pageOf(withReport, SIZE_MAX), plainEnd = pageOf(without, SIZE_MAX);
    CHECK(end.first == end.total - capacity);
    CHECK(fx::sameRows(end.bitmap, g.top(capacity - 5), plainEnd.bitmap, bodyTop + (rows - 5) * g.step, 5 * g.step));
}

EVE_TEST(dump_report_without_anything_to_draw_is_the_plain_page) {
    const auto content = fx::noise(5000, 3);
    const auto plain = fx::plain(content, pane, ".exe");
    binfo::Report named;   // a kind, but no block
    named.kind = L"Not shown";
    binfo::Report hollow = named;   // blocks, but nothing in them
    hollow.blocks.resize(3);
    hollow.blocks[1].table.omitted = 40;
    for (const auto& report : {named, hollow}) {
        const auto doc = fx::reported(content, report);
        const auto a = pageOf(doc), b = pageOf(plain);
        CHECK(fx::sameBitmap(a.bitmap, b.bitmap));
        CHECK(a.first == b.first && a.visible == b.visible && a.total == b.total);
        const auto p = propertiesOf(doc), q = propertiesOf(plain);
        CHECK(p.comment == q.comment && p.details == q.details);
        CHECK(fx::sameBitmap(take(doc.handler->render_thumbnail(doc, 128)), take(plain.handler->render_thumbnail(plain, 128))));
    }
    // An empty file has no report to show either
    auto empty = fx::emptyFile(".exe");
    auto profile = std::make_shared<dump::Profile>();
    profile->report = fx::peReport();
    empty.cache = profile;
    empty.view = pane;
    const auto page = pageOf(empty);
    CHECK(page.visible == 0 && page.total == 0);
    auto bare = fx::emptyFile(".exe");
    bare.view = pane;
    CHECK(fx::sameBitmap(page.bitmap, pageOf(bare).bitmap));
    expectSame(propertiesOf(empty).comment, L"Empty");
}

EVE_TEST(dump_report_names_the_format_in_the_band_and_flags_a_partial_one) {
    const auto colors = lightColors();
    const auto content = fx::noise(1 << 16, 2);
    const auto g = geometryOf(pane, content.size());
    const auto full = pageOf(fx::reported(content, fx::peReport(12, 9, false)));
    const auto cut = pageOf(fx::reported(content, fx::peReport(12, 9, true)));
    // A note in the band, left of the chip, and nothing else changes
    CHECK(!fx::sameRows(full.bitmap, 0, cut.bitmap, 0, g.band));
    CHECK(fx::sameRows(full.bitmap, g.band, cut.bitmap, g.band, pane.height - g.band));
    CHECK(countPixels(cut.bitmap, colors.faint, 0, g.band) > countPixels(full.bitmap, colors.faint, 0, g.band));
    CHECK(countPixels(cut.bitmap, colors.chip, 0, g.band) == countPixels(full.bitmap, colors.chip, 0, g.band));
    // The same report under another kind: another chip, the same page below
    auto renamed = fx::peReport();
    renamed.kind = L"Another kind of file";
    const auto other = pageOf(fx::reported(content, renamed));
    CHECK(!fx::sameRows(full.bitmap, 0, other.bitmap, 0, g.band));
    CHECK(fx::sameRows(full.bitmap, g.band, other.bitmap, g.band, pane.height - g.band));
    // A report without a kind leaves the chip to the signature, or to "Unknown format"
    auto unnamed = fx::peReport();
    unnamed.kind.clear();
    const auto known = pageOf(fx::reported(fx::peImage(false), unnamed)), unknown = pageOf(fx::reported(content, unnamed));
    CHECK(countPixels(known.bitmap, colors.chip, 0, g.band) > 100);
    CHECK(countPixels(unknown.bitmap, colors.chip, 0, g.band) == 0);
    CHECK(unknown.visible == full.visible && fx::sameRows(unknown.bitmap, g.band, full.bitmap, g.band, pane.height - g.band));
}

// ---- Long text and columns ---------------------------------------------------------------------------------------
EVE_TEST(dump_report_clips_long_labels_and_values) {
    binfo::Report report;
    report.kind = L"Clip test";
    binfo::Block block;
    block.title = L"Clips";
    block.fields = {{std::wstring(300, L'W'), L"value"},
                    {L"Short", std::wstring(3000, L'M')},
                    {L"Tab\tand\r\nbreaks", L"one\ntwo\tthree"}};
    report.blocks = {block};
    auto twin = report;   // the same, the control characters written as the spaces they are drawn as
    twin.blocks[0].fields[2] = {L"Tab and  breaks", L"one two three"};

    const auto content = fx::noise(4096);
    const auto g = geometryOf(pane, content.size());
    const auto page = pageOf(fx::reported(content, report)), other = pageOf(fx::reported(content, twin));
    const UINT width = pane.width, edge = width - g.margin, font = whole(g.l.font);
    const UINT labelEnd = g.margin + whole(std::round(static_cast<float>(width) * .3f));   // a label column: 30% of the page at most
    const UINT valueX = labelEnd + whole(std::round(g.l.font * 1.2f));
    const UINT longLabel = g.top(1), longValue = g.top(2), breaks = g.top(3);

    // A label too long for its column is cut short with an ellipsis, and the values keep their own column
    const auto label = fx::inkSpan(page.bitmap, longLabel, longLabel + g.step, 0, valueX - 2);
    CHECK(label.any && label.last <= labelEnd && label.last + 3 * font > labelEnd);
    const auto value = fx::inkSpan(page.bitmap, longLabel, longLabel + g.step, valueX - 6, width);
    CHECK(value.any && value.first + 3 >= valueX && value.first <= valueX + 4);
    // A value too long for the page is cut short at the right margin
    const auto tail = fx::inkSpan(page.bitmap, longValue, longValue + g.step, valueX - 6, width);
    CHECK(tail.any && tail.first + 3 >= valueX && tail.last <= edge && tail.last + 3 * font > edge);
    CHECK(fx::untouchedRight(page.bitmap, edge, longValue, longValue + g.step));
    // Control characters are drawn as spaces and a row stays on its line
    CHECK(fx::sameRows(page.bitmap, breaks, other.bitmap, breaks, g.step));
    CHECK(fx::sameRows(page.bitmap, longLabel, other.bitmap, longLabel, 2 * g.step));
}

EVE_TEST(dump_report_tables_size_their_columns_and_align_numbers) {
    binfo::Report report;
    report.kind = L"Table test";
    binfo::Block block;
    block.title = L"Files";
    block.table.head = {L"Name", L"Size", L"Note"};
    block.table.right = {false, true, false};
    block.table.rows = {{L"alpha", L"1", L"first note"},
                        {L"bravo bravo", L"1234567", L"second note"},
                        {L"charlie", L"12", L"third"}};
    report.blocks = {block};
    const auto content = fx::noise(4096);
    const auto g = geometryOf(pane, content.size());
    const auto page = pageOf(fx::reported(content, report));

    // The cells of the header and of the three rows are three runs of ink each
    std::vector<std::vector<fx::InkSpan>> cells;
    for (size_t row = 1; row <= 4; ++row) {
        cells.push_back(fx::inkRuns(page.bitmap, g.top(row), g.top(row + 1) - 2, 10));
        CHECK(cells.back().size() == 3);
    }
    // A column is as wide as what it holds, not as wide as the page
    CHECK(cells[2][2].first < 200 && cells[2][2].last < 260);
    // Numbers line up on their right edge, whatever their length, the others on their left edge
    for (size_t row = 1; row < 4; ++row) {
        CHECK(off(cells[row][1].last, cells[0][1].last) <= 2);
        CHECK(off(cells[row][0].first, cells[0][0].first) <= 2 && off(cells[row][2].first, cells[0][2].first) <= 2);
    }
    CHECK(cells[1][1].first > cells[2][1].first + 30);   // "1" against "1234567"
}

EVE_TEST(dump_report_tables_too_wide_share_the_page_fairly) {
    const std::wstring wide(100, L'W');
    binfo::Report report;
    report.kind = L"Wide table";
    binfo::Block block;
    block.table.head = {L"A", L"B", L"C", L"D"};
    block.table.rows = {{wide, wide, wide, wide}, {wide, wide, wide, wide}};
    report.blocks = {block};
    const auto content = fx::noise(4096);
    const auto g = geometryOf(pane, content.size());
    const auto page = pageOf(fx::reported(content, report));

    // Four equal columns of the same width, cut short with an ellipsis, inside the margins
    const auto runs = fx::inkRuns(page.bitmap, g.top(1), g.top(2) - 2, 5);
    CHECK(runs.size() == 4);
    for (size_t c = 1; c < runs.size(); ++c) CHECK(off(runs[c].first - runs[c - 1].first, 185) <= 2);
    CHECK(runs.front().first <= g.margin + 2 && runs.back().last < pane.width - g.margin);
    // Each column shows the same part of its text
    for (const auto& run : runs) CHECK(run.last - run.first >= 150 && run.last - run.first <= 175);
    // The header sits over the columns
    const auto heads = fx::inkRuns(page.bitmap, g.top(0), g.top(1) - 2, 5);
    CHECK(heads.size() == 4 && off(heads[1].first, runs[1].first) <= 2 && off(heads[3].first, runs[3].first) <= 2);

    // In the narrowest pane (240 px) the columns that do not fit are left out, the others share the width
    binfo::Report many = report;
    many.blocks[0].table.head = {L"A", L"B", L"C", L"D", L"E", L"F"};
    many.blocks[0].table.rows = {{wide, wide, wide, wide, wide, wide}, {wide, wide, wide, wide, wide, wide}};
    const Viewport narrow{240, 400, 96};
    const auto cramped = pageOf(fx::reported(content, many, narrow));
    const auto ng = geometryOf(narrow, content.size());
    const auto kept = fx::inkRuns(cramped.bitmap, ng.top(1), ng.top(2) - 2, 5);
    CHECK(kept.size() == 4 && kept.front().first <= ng.margin + 2 && kept.back().last < narrow.width - ng.margin);
    for (const auto& run : kept) CHECK(run.last - run.first >= 30);
}

EVE_TEST(dump_report_table_columns_stay_put_while_scrolling) {
    binfo::Report report;
    report.kind = L"Long table";
    binfo::Block block;
    block.title = L"Rows";
    block.table.head = {L"Id", L"Name", L"Note"};
    for (size_t r = 0; r < 1000; ++r)
        block.table.rows.push_back({r == 900 ? std::wstring(L"an identifier that is quite long") : std::to_wstring(r), L"name", L"note"});
    report.blocks = {block};
    const auto content = fx::noise(1 << 16);
    const auto g = geometryOf(pane, content.size());
    const auto doc = fx::reported(content, report);

    // The widest cell of a column is not on the first page, and still decides where the next column starts
    const auto top = pageOf(doc, 0), deep = pageOf(doc, 900);
    CHECK(top.first == 0 && deep.first == 900);
    const auto before = fx::inkRuns(top.bitmap, g.top(4), g.top(5) - 2, 10);
    const auto after = fx::inkRuns(deep.bitmap, g.top(4), g.top(5) - 2, 10);
    CHECK(before.size() == 3 && after.size() == 3);
    CHECK(before[1].first == after[1].first && before[2].first == after[2].first);
    CHECK(before[1].first > 150);
    // ...and the header does not move either
    const auto head = fx::inkRuns(top.bitmap, g.top(1), g.top(2) - 2, 10);
    CHECK(head.size() == 3 && off(head[1].first, before[1].first) <= 2);
}

// ---- Panes, themes and the dpi -----------------------------------------------------------------------------------
EVE_TEST(dump_report_fits_every_pane) {
    const auto content = fx::noise(1 << 16, 4);
    const auto report = fx::peReport();
    const size_t planned = reportRowCount(report);
    // A pane is never smaller than 240 x 160, however small the host asks for
    for (const Viewport asked : {Viewport{240, 400, 96}, Viewport{240, 160, 96}, Viewport{320, 240, 96}, Viewport{480, 360, 96},
                                 Viewport{1140, 1350, 144}, Viewport{800, 200, 192}, Viewport{1700, 900, 96},
                                 Viewport{100, 100, 96}, Viewport{180, 300, 384}}) {
        const Viewport view{std::max(asked.width, 240u), std::max(asked.height, 160u), asked.dpi};
        const auto doc = fx::reported(content, report, asked);
        const auto g = geometryOf(view, content.size());
        for (const size_t first : {size_t{0}, size_t{12}, planned - 2, SIZE_MAX}) {
            const auto page = pageOf(doc, first);
            if (page.bitmap.width != view.width || page.bitmap.height != view.height)
                throw std::runtime_error(std::format("{}x{} at {} dpi gave {}x{}", view.width, view.height, view.dpi,
                                                     page.bitmap.width, page.bitmap.height));
            validate(page.bitmap, 2000);
            CHECK(page.visible >= 1 && page.visible <= g.l.reportCapacity);
        }
        // Nothing of the report is drawn outside the margins
        const auto top = pageOf(doc, 0);
        const UINT rows = static_cast<UINT>(std::min(planned, top.visible));
        CHECK(fx::untouchedRight(top.bitmap, view.width - g.margin, g.band, g.top(rows)));
    }
}

EVE_TEST(dump_report_follows_the_theme) {
    const auto content = fx::noise(1 << 16, 8);
    const auto doc = fx::reported(content, fx::peReport());
    const auto light = pageOf(doc);
    setTheme(Theme::dark);
    const auto restore = wil::scope_exit([] { setTheme(Theme::light); });
    const auto dark = pageOf(doc);
    CHECK(fx::luminance(light.bitmap) > 200 && fx::luminance(dark.bitmap) < 60);
    CHECK(light.visible == dark.visible && light.total == dark.total);
    checkStructure(pane, false);
    checkStructure(pane, true);
}

EVE_TEST(dump_report_scales_with_the_dpi) {
    const Viewport big{1140, 1350, 144}, huge{1520, 1200, 192}, crowded{760, 900, 144};
    const auto content = fx::noise(1 << 16, 8);
    const auto at96 = geometryOf(pane, content.size());
    for (const Viewport view : {big, huge, crowded}) {
        checkStructure(view, true);
        checkStructure(view, false);
        const auto g = geometryOf(view, content.size());
        CHECK(g.l.scale > 1.4f && g.step > at96.step && g.band > at96.band);
    }
    // The same pane in pixels holds fewer rows of bigger text
    const auto normal = pageOf(fx::reported(content, fx::peReport(), pane));
    const auto scaled = pageOf(fx::reported(content, fx::peReport(), crowded));
    CHECK(scaled.visible < normal.visible);
    // The rule under a header is as thick as the scale says
    const auto rows = dump::reportRows(fx::peReport());
    const auto g = geometryOf(huge, content.size());
    const auto page = pageOf(fx::reported(content, fx::peReport(), huge));
    const UINT rule = g.top(indexOf(rows, RowKind::head, 1) + 1), middle = huge.width / 2;
    const auto colors = lightColors();
    CHECK(fx::rgbAt(page.bitmap, middle, rule - 1) == colors.rule && fx::rgbAt(page.bitmap, middle, rule - 2) == colors.rule);
    CHECK(fx::rgbAt(page.bitmap, middle, rule - 3) != colors.rule);
}

// ---- Properties and thumbnails -----------------------------------------------------------------------------------
EVE_TEST(dump_report_fields_join_the_properties) {
    const auto english = fx::english();
    const auto content = fx::noise(3000, 4);
    const auto p = propertiesOf(fx::reported(content, fx::bulkReport(3, 4, 2)));
    expectSame(p.comment, L"Bulk test | " + sizeText(3000, english));
    CHECK(p.bytes == 3000 && p.details.size() == 2 + 12 + 2);
    CHECK(p.details[0].first == L"Detected type" && p.details[0].second == L"Bulk test");
    expectSame(p.details[1].second, sizeText(3000, english) + L" (3,000 bytes)");
    // Every field of every block comes as it is, block after block, between the usual details
    for (size_t b = 0; b < 3; ++b)
        for (size_t f = 0; f < 4; ++f) {
            const auto& [label, value] = p.details[2 + 4 * b + f];
            expectSame(label, std::format(L"Field {}", f));
            expectSame(value, std::format(L"Value {}.{}", b, f));
        }
    CHECK(p.details[14].first == L"Entropy" && p.details[15].first == L"Printable characters");
    CHECK(detail(p, L"Entropy").starts_with(L"7."));

    // Tables add no details, and the comment names the kind and the size but not the entropy
    const auto tables = propertiesOf(fx::reported(content, fx::bulkReport(2, 0, 5)));
    CHECK(tables.details.size() == 4 && tables.comment.find(L"Entropy") == std::wstring::npos);

    // A report that names nothing leaves the type to the signature, or to "Binary data"
    auto unnamed = fx::bulkReport(1, 2, 0);
    unnamed.kind.clear();
    const auto image = fx::peImage(false);
    const auto* kind = dump::sniff(image, image.size());
    CHECK(kind != nullptr);
    const auto named = propertiesOf(fx::reported(image, unnamed));
    expectSame(detail(named, L"Detected type"), std::wstring(kind->name));
    expectSame(named.comment, std::wstring(kind->name) + L" | " + sizeText(image.size(), english));
    const auto unknown = propertiesOf(fx::reported(content, unnamed));
    expectSame(detail(unknown, L"Detected type"), L"Binary data");
    expectSame(unknown.comment, L"Binary data | " + sizeText(3000, english));
}

EVE_TEST(dump_report_fields_join_the_properties_in_french) {
    const auto french = fx::french();
    auto doc = fx::reported(fx::noise(3000, 4), fx::bulkReport(1, 2, 0));
    doc.language = french;
    const auto p = propertiesOf(doc);
    expectSame(p.comment, L"Bulk test | " + sizeText(3000, french));
    CHECK(p.details.size() == 2 + 2 + 2);
    // What the inspectors say is translated already and stays as it is; the labels around it are translated here
    CHECK(p.details[0].first != L"Detected type" && p.details[1].first != L"Size" && p.details[4].first != L"Entropy");
    CHECK(p.details[2].first == L"Field 0" && p.details[2].second == L"Value 0.0");
    CHECK(p.details[3].first == L"Field 1" && p.details[3].second == L"Value 0.1");
    CHECK(p.details[0].second == L"Bulk test");
}

EVE_TEST(dump_report_thumbnails_stay_the_hex_card_of_the_bytes) {
    const auto content = fx::noise(1 << 16, 3);
    const auto with = fx::reported(content, fx::peReport()), without = fx::plain(content, pane, ".exe");
    for (const UINT side : {32u, 96u, 256u}) {
        const auto a = take(with.handler->render_thumbnail(with, side));
        const auto b = take(without.handler->render_thumbnail(without, side));
        validate(a, side);
        CHECK(a.width == side && a.height == side && b.width == side && b.height == side);
        // The bytes are the same whatever the report says, and the label under them names the format
        const UINT card = side * 3 / 4;
        CHECK(fx::sameRows(a, 0, b, 0, card));
        if (side >= 64) {
            CHECK(!fx::sameRows(a, card, b, card, side - card));
        } else {
            CHECK(fx::sameBitmap(a, b));   // too small for a label
        }
    }
}

// ---- Size ---------------------------------------------------------------------------------------------------------
EVE_TEST(dump_report_of_tens_of_thousands_of_rows_scrolls_cheaply) {
    // What a library can hold: thousands of exports and imports, over many blocks
    auto report = fx::repeatedReport(100, 2, 500);
    report.blocks.push_back(fx::repeatedReport(1, 0, 20000, 4).blocks[0]);
    const size_t planned = reportRowCount(report);
    CHECK(planned > 60000);
    const auto content = fx::noise(1 << 18);
    const auto g = geometryOf(pane, content.size());
    const size_t total = planned + dump::hexIntroRows + dump::rowCount(content.size(), g.l.perRow);
    const auto tableReport = fx::repeatedReport(1, 3, 2000, 6), littleReport = fx::repeatedReport(3, 2, 20);
    const auto huge = fx::reported(content, report);
    const auto table = fx::reported(content, tableReport);
    const auto little = fx::reported(content, littleReport);
    for (const auto* doc : {&huge, &table, &little}) (void)pageOf(*doc);   // starts the text engine, lists the rows

    // A page costs what it draws, not what the report holds: the rows are listed once and only those in view are drawn.
    // Measured against a small report, so that a busy machine does not matter.
    const auto scrolling = [&](const Document& doc, size_t rows) {
        return timed([&] {
            for (size_t i = 0; i < 16; ++i) CHECK(pageOf(doc, i * rows / 16).visible >= 1);
        });
    };
    const auto base = scrolling(little, reportRowCount(littleReport));
    CHECK(scrolling(huge, planned) < 12 * base + 3s);
    CHECK(scrolling(table, reportRowCount(tableReport)) < 12 * base + 3s);

    auto page = pageOf(huge, total / 2);
    CHECK(page.total == total && page.visible == g.l.reportCapacity && page.first == total / 2);
    page = pageOf(huge, SIZE_MAX);
    CHECK(page.first == total - g.l.reportCapacity);
    CHECK(propertiesOf(huge).details.size() == 2 + 200 + 2);
    validate(take(huge.handler->render_thumbnail(huge, 256)), 256);
}

// ---- Reports that should never be ---------------------------------------------------------------------------------
const std::vector<binfo::Report>& hostileReports() {
    static const std::vector<binfo::Report> reports = [] {
        const std::wstring wild{L'a', L'\0', L'b', L'\x01', L'\x7f', L'\r', L'\n', L'\t', L'c', wchar_t(0xd800), L'd'};
        const std::wstring lone{wchar_t(0xdc00)};
        const std::wstring endless(5000, L'x');
        std::vector<binfo::Report> list;

        binfo::Report controls;   // control characters, half a surrogate pair, nothing at all and far too much, as texts
        controls.kind = wild;
        controls.blocks.resize(2);
        controls.blocks[0].title = wild;
        controls.blocks[0].fields = {{wild, wild}, {L"", L""}, {lone, lone}, {endless, endless}};
        controls.blocks[1].table.head = {wild, L"", endless};
        controls.blocks[1].table.rows = {{wild, L"", endless}, {}, {lone}, {L"1", L"2", L"3", L"4", L"5"}};
        controls.blocks[1].table.right = {true, true, true, true, true, true, true};
        list.push_back(controls);

        binfo::Report ragged;   // rows of every length under a header of three columns, and flags that do not match it
        ragged.blocks.resize(1);
        ragged.blocks[0].table.head = {L"A", L"B", L"C"};
        ragged.blocks[0].table.rows = {{}, {L"1"}, {L"1", L"2", L"3"}, {L"1", L"2", L"3", L"4", L"5", L"6"}};
        ragged.blocks[0].table.right = {true};
        list.push_back(ragged);
        ragged.blocks[0].table.right = {true, false, true, false, true, false, true, false};
        list.push_back(ragged);

        binfo::Report headless;   // a table with neither title nor header
        headless.blocks.resize(1);
        headless.blocks[0].table.rows = {{L"a", L"b"}, {L"c", L"d"}};
        headless.blocks[0].table.omitted = 3;
        list.push_back(headless);

        list.push_back(fx::repeatedReport(1, 1, 50, 200));               // two hundred columns
        list.push_back(fx::repeatedReport(1, 0, 60000, 2, SIZE_MAX));    // more rows than are listed, and an absurd count left out
        list.push_back(fx::repeatedReport(5000, 1, 0));                  // thousands of blocks
        list.push_back(fx::repeatedReport(1, 100000, 0));                // a hundred thousand fields
        auto booked = fx::peReport();
        booked.kind = std::wstring(2000, L'K');
        list.push_back(std::move(booked));
        return list;
    }();
    return reports;
}

EVE_TEST(dump_report_survives_hostile_reports) {
    const auto content = fx::noise(5000, 7);
    std::vector<Document> docs;   // one per report: the panes below share its rows
    for (const auto& report : hostileReports()) docs.push_back(fx::reported(content, report));
    size_t which = 0;
    for (const auto& original : docs) {
        ++which;
        for (const Viewport view : {pane, Viewport{240, 160, 96}, Viewport{600, 400, 144}}) {
            auto doc = original;
            doc.view = view;
            for (const size_t first : {size_t{0}, size_t{3}, size_t{1000}, SIZE_MAX}) {
                const auto page = doc.handler->render_preview_page(doc, 256, first);
                if (!page) throw std::runtime_error(std::format("hostile report {} gave no page at row {}", which, first));
                validate(page->bitmap, 2000);
                CHECK(page->visible >= 1 && page->bitmap.width == std::max(view.width, 240u));
            }
        }
        const auto p = propertiesOf(original);
        CHECK(p.details.size() >= 4 && p.bytes == content.size());
        validate(take(original.handler->render_thumbnail(original, 128)), 128);
    }
    // ...and in the dark
    setTheme(Theme::dark);
    const auto restore = wil::scope_exit([] { setTheme(Theme::light); });
    for (const auto& doc : docs) {
        const auto page = pageOf(doc, 2);
        validate(page.bitmap, 2000);
        CHECK(fx::luminance(page.bitmap) < 100);
    }
}

// ---- Two panes at once --------------------------------------------------------------------------------------------
EVE_TEST(dump_report_two_panes_can_draw_one_document_at_once) {
    const auto content = fx::noise(1 << 18, 9);
    const Viewport tall{800, 600, 144}, brief{480, 360, 96};
    const std::vector<size_t> starts{0, 5, 33, 150};
    // What each pane should see, from a document of their own
    const auto lone = fx::reported(content, fx::peReport(200, 0));
    std::vector<PreviewPage> expectedTall, expectedBrief;
    for (const size_t first : starts) {
        auto a = lone, b = lone;
        a.view = tall;
        b.view = brief;
        expectedTall.push_back(pageOf(a, first));
        expectedBrief.push_back(pageOf(b, first));
    }

    // Copies of a document share what it knows (its report, its rows, the columns of its tables): two panes of different
    // sizes draw from it at once, from the first page on
    const auto shared = fx::reported(content, fx::peReport(200, 0));
    auto a = shared, b = shared;
    a.view = tall;
    b.view = brief;
    std::atomic<int> wrong{0};
    const auto draw = [&](const Document& copy, const std::vector<PreviewPage>& expected) {
        try {
            for (int round = 0; round < 6; ++round)
                for (size_t i = 0; i < starts.size(); ++i) {
                    const auto page = copy.handler->render_preview_page(copy, 256, starts[i]);
                    if (!page || !fx::sameBitmap(page->bitmap, expected[i].bitmap)) ++wrong;
                }
        } catch (...) {
            ++wrong;
        }
    };
    std::thread one(draw, std::cref(a), std::cref(expectedTall)), two(draw, std::cref(b), std::cref(expectedBrief));
    one.join();
    two.join();
    CHECK(wrong == 0);
}

// ---- Programs and fonts, through the registry ---------------------------------------------------------------------
EVE_TEST(dump_programs_and_fonts_open_as_hex_dumps) {
    struct Sample {
        const char* extension;
        Buffer content;
    };
    const Sample samples[]{{".exe", fx::peImage(false)},        {".dll", fx::peImage(true)},     {".sys", fx::peImage(false, 70000)},
                           {".bin", fx::peImage(true)},         {".dat", fx::peImage(false)},    {".eot", fx::eotFont()},
                           {".eot_", fx::eotFont(4000)},        {".ocx", fx::peImage(true, 300)}};
    for (const auto& sample : samples) {
        auto doc = openEnglish(sample.extension, sample.content);
        doc.view = pane;
        CHECK(doc.handler->name() == "DataDumpHandler");
        const auto page = pageOf(doc);
        validate(page.bitmap, 900);
        CHECK(page.visible >= 1 && page.bitmap.width == pane.width);
        const auto p = propertiesOf(doc);
        CHECK(hasDetail(p, L"Detected type") && hasDetail(p, L"Size") && p.bytes == sample.content.size());
        validate(take(doc.handler->render_thumbnail(doc, 128)), 128);
        // One profile per document, whatever is asked of it
        const auto* known = doc.cache.get();
        CHECK(known != nullptr);
        (void)pageOf(doc, 1);
        (void)propertiesOf(doc);
        CHECK(doc.cache.get() == known);
    }
    // What a file is does not depend on its name
    auto exe = openEnglish(".exe", fx::peImage(false)), dat = openEnglish(".dat", fx::peImage(false));
    exe.view = dat.view = pane;
    CHECK(fx::sameBitmap(pageOf(exe).bitmap, pageOf(dat).bitmap));
    CHECK(propertiesOf(exe).details == propertiesOf(dat).details);
}
}
