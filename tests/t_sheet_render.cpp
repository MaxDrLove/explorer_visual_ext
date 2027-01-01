#include "t_sheet_fixtures.h"
#include <filesystem>
#include <fstream>
#include <numeric>

// The page layout on hand-built workbooks, then real pixels: the scrollable preview, the thumbnail card, the themes and
// the card of a locked workbook.
namespace {
using namespace sheettest;

std::vector<uint32_t> upTo(uint32_t last) {
    std::vector<uint32_t> numbers(last);
    std::iota(numbers.begin(), numbers.end(), 1u);
    return numbers;
}
// A worksheet whose numbered rows each hold `columns` numbers.
sheet::Sheet gridOf(std::wstring name, const std::vector<uint32_t>& numbers, uint32_t columns = 3) {
    sheet::Sheet result;
    result.name = std::move(name);
    result.loaded = true;
    for (const uint32_t number : numbers) {
        sheet::Row entry;
        entry.number = number;
        for (uint32_t column = 1; column <= columns; ++column) {
            sheet::Cell cell;
            cell.column = column;
            cell.kind = sheet::Kind::number;
            cell.number = number * 10.0 + column;
            entry.cells.push_back(cell);
        }
        result.rows.push_back(std::move(entry));
    }
    if (!numbers.empty()) {
        result.used = {std::ranges::min(numbers), 1, std::ranges::max(numbers), columns};
        result.declared = result.used;
    }
    return result;
}
sheet::Workbook bookOf(sheet::Sheet first) {
    sheet::Workbook book;
    book.sheets.push_back(std::move(first));
    return book;
}
// One letter per line: title, header, row, blank, gap, note, space.
std::string shapeOf(const sheet::Layout& layout) {
    std::string shape;
    for (const sheet::Line& line : layout.lines) shape += "thrbgns"[static_cast<size_t>(line.kind)];
    return shape;
}
double luma(const Bitmap& image) {
    double total = 0;
    const size_t count = size_t{image.width} * image.height;
    for (size_t i = 0; i < count; ++i) {
        const BYTE* p = image.bits + 4 * i;
        total += .299 * p[2] + .587 * p[1] + .114 * p[0];
    }
    return total / static_cast<double>(count);
}
Book tiny(bool gridlines) {
    Book book;
    book.pages.push_back({"Tiny", worksheet("A1:B2", row(1, num("A1", 1) + num("B1", 2)) + row(2, num("A2", 3)),
        gridlines ? "" : "<sheetViews><sheetView showGridLines=\"0\"/></sheetViews>")});
    return book;
}
Document paneOf(const Book& book, UINT width = 760, UINT height = 900, UINT dpi = 96) {
    auto doc = openBook(book);
    doc.view = {width, height, dpi};
    return doc;
}
// A one-cell workbook whose text is written in `color` (a <color/> element of the font).
Book inkOn(std::string_view color) {
    Book book;
    book.styles = std::string(xmlHead) + "<styleSheet " + std::string(mainNs) + ">"
        "<fonts count=\"1\"><font><sz val=\"11\"/>" + std::string(color) + "<name val=\"Calibri\"/></font></fonts>"
        "<fills count=\"2\"><fill><patternFill patternType=\"none\"/></fill><fill><patternFill patternType=\"gray125\"/></fill></fills>"
        "<borders count=\"1\"><border/></borders>"
        "<cellXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellXfs></styleSheet>";
    book.pages.push_back({"Ink", worksheet("A1", row(1, str("A1", "Automatic text")))});
    return book;
}
}

EVE_TEST(sheet_layout_orders_the_lines_and_collapses_long_gaps) {
    auto book = bookOf(gridOf(L"Grid", {1, 2, 3, 100}));
    book.sheets[0].rows[1].hidden = true;
    const auto layout = sheet::layoutOf(book, 760, 600, 1.f);
    EQUAL(shapeOf(layout), "thrrgr");   // the hidden row has no line; 96 missing rows make one gap line
    const auto& gap = layout.lines[4];
    EQUAL(gap.row, 4u);
    EQUAL(gap.index, 96u);
    EQUAL(layout.top.size(), layout.lines.size() + 1);
    int total = 0;
    for (const auto& line : layout.lines) total += line.height;
    EQUAL(layout.top.back(), total);
    EQUAL(layout.frames[0].gutter, layout.metrics.gutterPad + 3 * layout.metrics.digit);   // room for "100"

    // Up to 50 missing rows keep their own (blank) lines, one more collapses.
    EQUAL(shapeOf(sheet::layoutOf(bookOf(gridOf(L"G", {1, 52})), 760, 600, 1.f)), "thr" + std::string(50, 'b') + "r");
    EQUAL(shapeOf(sheet::layoutOf(bookOf(gridOf(L"G", {1, 53})), 760, 600, 1.f)), "thrgr");
}

EVE_TEST(sheet_layout_fits_the_columns_to_the_page) {
    const auto book = bookOf(gridOf(L"Wide", {1, 2}, 30));
    const auto layout = sheet::layoutOf(book, 400, 600, 1.f);
    const auto& frame = layout.frames[0];
    const int room = 400 - frame.gutter, each = layout.metrics.width(9.140625f);
    int at = 0;
    for (const auto& box : frame.columns) {
        EQUAL(box.x, at);
        CHECK(!box.filler);
        at += box.width;
    }
    EQUAL(at, room);   // the last column is cut at the page edge
    const int cut = room % each;
    EQUAL(frame.columns.size(), size_t(room / each + (cut >= layout.metrics.px(12) ? 1 : 0)));
    CHECK(frame.columns.back().width <= frame.columns.back().full);
    EQUAL(frame.more, 30u - static_cast<uint32_t>(frame.columns.size()));
    EQUAL(frame.width, layout.width);

    // A narrow sheet continues with empty columns to the edge of the page.
    const auto narrow = sheet::layoutOf(bookOf(gridOf(L"Narrow", {1, 2}, 2)), 760, 600, 1.f);
    const auto& filled = narrow.frames[0];
    CHECK(filled.columns.size() > 4 && !filled.columns[1].filler && filled.columns[2].filler && filled.more == 0);
    CHECK(filled.width <= 760 && filled.width >= 760 - narrow.metrics.px(8));

    // Hidden and custom-width columns.
    auto styled = bookOf(gridOf(L"Styled", {1, 2}, 4));
    styled.sheets[0].columns = {{2, 2, 0, true}, {1, 1, 30, false}};
    const auto shaped = sheet::layoutOf(styled, 760, 600, 1.f).frames[0];
    EQUAL(shaped.columns[0].number, 1u);
    EQUAL(shaped.columns[0].full, sheet::Metrics(1.f).width(30));
    EQUAL(shaped.columns[1].number, 3u);   // column 2 is hidden
}

EVE_TEST(sheet_layout_scales_with_the_density) {
    const sheet::Metrics normal(1.f), doubled(2.f), micro(.01f);
    EQUAL(doubled.title, 2 * normal.title);
    EQUAL(doubled.width(10), 2 * normal.width(10));
    EQUAL(doubled.height(15), 2 * normal.height(15));
    EQUAL(normal.height(15), 18);   // 15 pt = 20 px at Excel's 100%, drawn at 90%
    CHECK(micro.title >= 1 && micro.width(0) >= 1 && micro.height(0) >= 2 && micro.px(0) >= 1);

    const auto book = bookOf(gridOf(L"Tall", upTo(300)));
    const auto low = sheet::windowAt(sheet::layoutOf(book, 760, 600, 1.f), 0);
    const auto high = sheet::windowAt(sheet::layoutOf(book, 760, 600, 2.f), 0);
    CHECK(high.visible < low.visible && high.visible > 0);
}

EVE_TEST(sheet_window_clamps_pins_the_header_and_ends_on_the_last_line) {
    const auto book = bookOf(gridOf(L"Tall", upTo(200)));
    const auto layout = sheet::layoutOf(book, 760, 400, 1.f);
    const size_t count = layout.lines.size();
    const auto top = sheet::windowAt(layout, 0);
    EQUAL(top.first, size_t{0});
    EQUAL(top.pinned, 0);   // the title band is the first line, the column header is drawn in the flow
    EQUAL(top.body, 400 - layout.metrics.tabs);
    CHECK(top.visible > 1 && top.visible < count);

    const auto middle = sheet::windowAt(layout, 50);
    EQUAL(middle.first, size_t{50});
    EQUAL(middle.pinned, layout.metrics.header);   // rows scroll under the column letters
    CHECK(middle.pinned + layout.extent(middle.first, middle.first + middle.visible) <= middle.body);
    CHECK(middle.pinned + layout.extent(middle.first, middle.first + middle.visible + 1) > middle.body);

    const auto end = sheet::windowAt(layout, 1'000'000);
    EQUAL(end.first + end.visible, count);
    CHECK(end.pinned + layout.extent(end.first, count) <= end.body);
    CHECK(layout.metrics.header + layout.extent(end.first - 1, count) > end.body);   // one line earlier would not fit

    const auto none = sheet::layoutOf(sheet::Workbook{}, 300, 300, 1.f);
    const auto nothing = sheet::windowAt(none, 0);
    CHECK(none.lines.empty() && nothing.first == 0 && nothing.visible == 0);
}

EVE_TEST(sheet_layout_explains_the_sheets_it_cannot_draw) {
    sheet::Sheet empty;
    empty.name = L"Empty";
    empty.loaded = true;
    sheet::Sheet chart, dialog, broken;
    chart.name = L"Chart";
    chart.part = sheet::Part::chart;
    dialog.name = L"Dialog";
    dialog.part = sheet::Part::dialog;
    broken.name = L"Broken";
    broken.failed = true;
    auto cut = gridOf(L"Cut", {1, 2});
    cut.truncated = true;
    sheet::Workbook book;
    book.sheets = {empty, chart, dialog, broken, cut};
    const auto layout = sheet::layoutOf(book, 600, 600, 1.f);
    EQUAL(shapeOf(layout), "tns" "tns" "tns" "tns" "thrrn");
    std::vector<sheet::Note> notes;
    for (const auto& line : layout.lines)
        if (line.kind == sheet::Line::Kind::note) notes.push_back(line.note);
    CHECK((notes == std::vector{sheet::Note::empty, sheet::Note::chart, sheet::Note::unsupported,
                                sheet::Note::unreadable, sheet::Note::truncated}));
    EQUAL(layout.tabs.size(), size_t{5});
    CHECK(layout.frames[0].columns.empty() && layout.frames[4].columns.size() >= 3);

    // Every sheet hidden: nothing to show, and the painter still produces a page.
    book.sheets[0].hidden = book.sheets[1].hidden = book.sheets[2].hidden = book.sheets[3].hidden = book.sheets[4].hidden = true;
    CHECK(sheet::layoutOf(book, 600, 600, 1.f).lines.empty());
    const auto doc = openBook(minimal());
    const auto page = sheet::paintPage(doc, book, 300, 200, 1.f, 0);
    validate(page.bitmap, 300);
    CHECK(page.visible == 0 && page.total == 0);
}

EVE_TEST(sheet_preview_pages_follow_the_pane_and_scroll) {
    const auto doc = paneOf(ledger(300));
    const auto first = take(doc.handler->render_preview_page(doc, 512, 0));
    EQUAL(first.bitmap.width, 760u);
    EQUAL(first.bitmap.height, 900u);
    validate(first.bitmap, 900);
    EQUAL(first.first, size_t{0});
    CHECK(first.visible > 10 && first.total > first.visible);
    CHECK(colors(first.bitmap) > 6);   // text, fills and rules, not a blank page

    const auto next = take(doc.handler->render_preview_page(doc, 512, first.visible));
    EQUAL(next.first, first.visible);
    CHECK(!same(first.bitmap, next.bitmap) && next.total == first.total);
    const auto again = take(doc.handler->render_preview_page(doc, 512, 0));
    CHECK(same(first.bitmap, again.bitmap));   // rendering is deterministic
    CHECK(same(take(doc.handler->render_preview(doc, 512)), first.bitmap));   // the single picture is page 0

    const auto last = take(doc.handler->render_preview_page(doc, 512, 1'000'000));
    CHECK(last.first < first.total && last.first + last.visible == first.total);
    const auto lastAgain = take(doc.handler->render_preview_page(doc, 512, last.first));
    CHECK(same(last.bitmap, lastAgain.bitmap));
    CHECK(!same(last.bitmap, first.bitmap));

    // Everything fits: one page and no scroll range.
    const auto compact = paneOf(minimal());
    const auto whole = take(compact.handler->render_preview_page(compact, 512, 0));
    CHECK(whole.total == 0 && whole.first == 0 && whole.visible > 0);
}

EVE_TEST(sheet_preview_scrolls_from_the_first_to_the_last_line) {
    const auto doc = paneOf(ledger(60), 600, 300);
    const auto start = take(doc.handler->render_preview_page(doc, 512, 0));
    const size_t lines = start.total;
    CHECK(lines > start.visible);
    size_t previous = 0;
    for (size_t at = 0; at <= lines + 2; ++at) {
        const auto page = take(doc.handler->render_preview_page(doc, 512, at));
        CHECK(page.bitmap.width == 600 && page.bitmap.height == 300);
        CHECK(page.first >= previous && page.first <= at && page.visible >= 1 && page.first + page.visible <= lines);
        CHECK(page.total == lines);
        previous = page.first;
    }
    EQUAL(previous + take(doc.handler->render_preview_page(doc, 512, previous)).visible, lines);
}

EVE_TEST(sheet_preview_page_size_comes_from_the_pane_within_limits) {
    const auto square = openBook(budget());
    const auto plain = take(square.handler->render_preview(square, 300));
    CHECK(plain.width == 300 && plain.height == 300);   // no pane: a square page

    const auto cramped = paneOf(budget(), 100, 100);
    const auto clamped = take(cramped.handler->render_preview(cramped, 300));
    CHECK(clamped.width == 240 && clamped.height == 160);
    const auto huge = paneOf(budget(), 5000, 300);
    const auto wide = take(huge.handler->render_preview(huge, 300));
    CHECK(wide.width == 2048 && wide.height == 300);
    validate(wide, 2048);
}

EVE_TEST(sheet_preview_density_and_language_change_the_picture) {
    const auto normal = paneOf(ledger(200), 760, 600, 96);
    const auto sharp = paneOf(ledger(200), 760, 600, 192);
    const auto low = take(normal.handler->render_preview_page(normal, 512, 0));
    const auto high = take(sharp.handler->render_preview_page(sharp, 512, 0));
    CHECK(high.visible < low.visible && high.bitmap.width == 760 && high.bitmap.height == 600);

    // The density is clamped to 96..384 dpi.
    const auto tooLow = paneOf(ledger(200), 760, 600, 10);
    const auto tooHigh = paneOf(ledger(200), 760, 600, 9999);
    const auto maximum = paneOf(ledger(200), 760, 600, 384);
    CHECK(same(take(tooLow.handler->render_preview_page(tooLow, 512, 0)).bitmap, low.bitmap));
    CHECK(same(take(tooHigh.handler->render_preview_page(tooHigh, 512, 0)).bitmap,
               take(maximum.handler->render_preview_page(maximum, 512, 0)).bitmap));

    const auto english = openBook(budget());
    const auto french = openBook(budget(), true);
    CHECK(!same(take(english.handler->render_preview(english, 400)), take(french.handler->render_preview(french, 400))));
}

EVE_TEST(sheet_preview_draws_fills_and_gridlines_as_the_file_says) {
    const auto doc = paneOf(budget());
    const auto page = take(doc.handler->render_preview_page(doc, 512, 0));
    MORE(countNear(page.bitmap, sheet::excelGreen), 3000u);        // the green header row of the budget
    MORE(countNear(page.bitmap, 0xd9e1f2), 1500u);                 // the tinted total row (accent 1, 80% lighter)

    const auto with = paneOf(tiny(true));
    const auto without = paneOf(tiny(false));
    const auto lines = countNear(take(with.handler->render_preview(with, 512)), 0xe1e4e8);
    const auto none = countNear(take(without.handler->render_preview(without, 512)), 0xe1e4e8);
    MORE(lines, 1000u);
    MORE(lines, none * 10);
}

EVE_TEST(sheet_header_counts_the_columns_that_do_not_fit) {
    const auto doc = openBook(minimal());
    const auto palette = sheet::paletteOf(true);
    const UINT chip = sheet::mix(palette.panel, palette.rule, .35);
    const auto cut = sheet::paintPage(doc, bookOf(gridOf(L"Wide", {1, 2}, 30)), 400, 200, 1.f, 0).bitmap;
    const auto whole = sheet::paintPage(doc, bookOf(gridOf(L"Narrow", {1, 2}, 3)), 400, 200, 1.f, 0).bitmap;
    const size_t with = countNear(cut, chip), without = countNear(whole, chip);
    MORE(with, 600u);   // a rounded chip of about 80 x 16 pixels at the right end of the header
    CHECK(without < 200);   // only a few anti-aliased pixels of text come near that colour

    // With no room left next to the row numbers the chip is left out.
    const auto squeezed = sheet::paintPage(doc, bookOf(gridOf(L"Wide", {1, 2}, 30)), 120, 200, 1.f, 0).bitmap;
    validate(squeezed, 200);
    CHECK(countNear(squeezed, chip) < 200);
}

EVE_TEST(sheet_preview_follows_the_theme) {
    const auto doc = openBook(budget());
    const auto light = take(doc.handler->render_preview(doc, 300));
    setTheme(Theme::dark);
    const auto restore = wil::scope_exit([] { setTheme(Theme::light); });
    const auto dark = take(doc.handler->render_preview(doc, 300));
    validate(light, 300);
    validate(dark, 300);
    CHECK(luma(light) > 200 && luma(dark) < 70);
    CHECK(colors(dark) > 6);

    // Black is how files write "automatic": on the dark page it is drawn in the page's own text colour, not in dim grey.
    const auto drawn = [](std::string_view color) {
        const auto pane = paneOf(inkOn(color), 400, 200);
        return take(pane.handler->render_preview_page(pane, 512, 0)).bitmap;
    };
    CHECK(same(drawn("<color theme=\"1\"/>"), drawn("<color rgb=\"FFE6EDF3\"/>")));
    CHECK(same(drawn("<color rgb=\"FF000000\"/>"), drawn("<color rgb=\"FFE6EDF3\"/>")));
    CHECK(!same(drawn("<color theme=\"1\"/>"), drawn("<color rgb=\"FF808080\"/>")));
}

EVE_TEST(sheet_preview_of_a_sparse_million_row_sheet_collapses_the_gap) {
    Book book;
    book.pages.push_back({"Sparse", worksheet("A1:XFD1048576",
        row(1, num("A1", 1) + num("XFD1", 9)) + row(3, num("B3", 2)) + row(1048576, num("B1048576", 3)))});
    const auto doc = paneOf(book, 760, 600);
    const auto started = std::chrono::steady_clock::now();
    const auto page = take(doc.handler->render_preview_page(doc, 512, 1'000'000));
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(3));
    validate(page.bitmap, 760);
    const auto parsed = read(doc);
    const auto layout = sheet::layoutOf(*parsed, 760, 600, 1.f);
    EQUAL(shapeOf(layout), "thrbrgr");
    EQUAL(layout.lines[5].index, 1'048'572u);
    EQUAL(layout.lines[5].row, 4u);
    EQUAL(layout.frames[0].gutter, layout.metrics.gutterPad + 7 * layout.metrics.digit);
    CHECK(layout.frames[0].more > 16'000);   // the used range reaches column XFD
    EQUAL(page.first + page.visible, layout.lines.size());
}

EVE_TEST(sheet_painting_survives_every_page_size) {
    const auto doc = openBook(budget());
    const auto parsed = read(doc);
    for (const auto [width, height] : {std::pair{1u, 1u}, {1u, 2048u}, {2048u, 1u}, {3u, 3u}, {240u, 160u}, {2048u, 2048u}})
        for (const float density : {.5f, 1.f, 4.f}) {
            const auto page = sheet::paintPage(doc, *parsed, width, height, density, static_cast<size_t>(-1));
            EQUAL(page.bitmap.width, width);
            EQUAL(page.bitmap.height, height);
            validate(page.bitmap, std::max(width, height));
        }
}

EVE_TEST(sheet_thumbnails_are_valid_at_every_size) {
    Book chartOnly;
    chartOnly.pages.push_back({"Chart", std::string(xmlHead) + "<chartsheet " + std::string(mainNs) + "/>", "", "chartsheet"});
    Book emptySheet;
    emptySheet.pages.push_back({"Empty", worksheet("", "")});
    for (const Book& book : {budget(), minimal(), ledger(200, 40), chartOnly, emptySheet}) {
        const auto doc = openBook(book);
        for (const UINT side : {1u, 2u, 3u, 8u, 16u, 32u, 64u, 96u, 256u, 512u, 1024u})
            validate(take(doc.handler->render_thumbnail(doc, side)), side);
        const auto full = take(doc.handler->render_thumbnail(doc, 256));
        CHECK(full.width == 256 && full.height == 256);
    }
}

EVE_TEST(sheet_thumbnail_is_a_grid_card_with_the_excel_badge) {
    const auto doc = openBook(minimal());
    const auto card = sheet::paintCard(doc, *read(doc, sheet::Depth::thumbnail), 256);
    validate(card, 256);
    CHECK(countNear(card, sheet::excelGreen) == 0);   // the card itself has no badge
    const auto thumbnail = take(doc.handler->render_thumbnail(doc, 256));
    MORE(countNear(thumbnail, sheet::excelGreen), 400u);
    CHECK(colors(thumbnail) > 6 && luma(thumbnail) > 150);

    // Formatting shows: the budget's green header row and tinted totals are in the card.
    const auto rich = openBook(budget());
    const auto picture = take(rich.handler->render_thumbnail(rich, 256));
    MORE(countNear(picture, 0xd9e1f2), 100u);
    CHECK(!same(picture, thumbnail));
}

EVE_TEST(sheet_thumbnail_prefers_the_embedded_picture_only_when_it_is_large_enough) {
    Book embedded = minimal();
    embedded.extra.emplace_back("docProps/thumbnail.jpeg", solidJpeg(256, 256, 200));
    const auto doc = openBook(embedded);
    const auto thumbnail = take(doc.handler->render_thumbnail(doc, 256));
    validate(thumbnail, 256);
    const auto centre = pixel(thumbnail, 100, 100);
    CHECK(std::abs(int{centre[0]} - 200) <= 4 && std::abs(int{centre[1]} - 200) <= 4 && std::abs(int{centre[2]} - 200) <= 4);
    MORE(countNear(thumbnail, sheet::excelGreen), 400u);   // Excel's picture still gets the badge

    // A 16 px picture is too small for a 256 px thumbnail: the grid card is drawn instead.
    Book undersized = minimal();
    undersized.extra.emplace_back("docProps/thumbnail.jpeg", solidJpeg(16, 16, 200));
    const auto little = openBook(undersized);
    const auto plain = openBook(minimal());
    CHECK(same(take(little.handler->render_thumbnail(little, 256)), take(plain.handler->render_thumbnail(plain, 256))));
    validate(take(little.handler->render_thumbnail(little, 16)), 16);   // ... but it is plenty for a 16 px one

    // The package relationship names the picture; a damaged picture is ignored.
    Book related = minimal();
    related.packageRels = "<Relationship Id=\"rId7\" Type=\"http://schemas.openxmlformats.org/package/2006/relationships/"
                          "metadata/thumbnail\" Target=\"media/preview.png\"/>";
    related.extra.emplace_back("media/preview.png", solidPng(256, 256, 0x3366cc));
    const auto linked = openBook(related);
    const auto seen = pixel(take(linked.handler->render_thumbnail(linked, 256)), 100, 100);
    CHECK(std::abs(int{seen[2]} - 0x33) <= 2 && std::abs(int{seen[1]} - 0x66) <= 2 && std::abs(int{seen[0]} - 0xcc) <= 2);
    Book damaged = minimal();
    damaged.extra.emplace_back("docProps/thumbnail.jpeg", buffer("this is not a picture at all"));
    const auto broken = openBook(damaged);
    CHECK(same(take(broken.handler->render_thumbnail(broken, 256)), take(plain.handler->render_thumbnail(plain, 256))));
}

EVE_TEST(sheet_encrypted_workbook_is_announced_on_a_card) {
    auto doc = openEnglish(".xlsx", encryptedWorkbook());
    CHECK(doc.handler == &spreadsheet());
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.comment == L"Password protected" && properties.details.empty());
    for (const UINT side : {16u, 64u, 256u}) validate(take(doc.handler->render_thumbnail(doc, side)), side);
    doc.view = {500, 400, 96};
    const auto page = take(doc.handler->render_preview_page(doc, 512, 0));
    validate(page.bitmap, 512);
    CHECK(page.total == 0 && page.visible == 0);
    const auto french = openFrench(".xlsx", encryptedWorkbook());
    CHECK(take(french.handler->read_properties(french)).comment == french.language.text(L"Password protected"));
    CHECK(!same(take(doc.handler->render_preview(doc, 300)), take(french.handler->render_preview(french, 300))));
}

// `EVE_SHEET_SAMPLES=<directory> visual_core_tests sheet_samples` writes the budget workbook and what the handler draws of
// it, to look at. Without the variable the test does nothing.
EVE_TEST(sheet_samples_are_written_on_request) {
    wchar_t directory[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(L"EVE_SHEET_SAMPLES", directory, ARRAYSIZE(directory));
    if (!length || length >= ARRAYSIZE(directory)) return;
    const std::filesystem::path base = directory;
    {
        const auto zip = budget().zip();
        std::ofstream file(base / L"budget.xlsx", std::ios::binary);
        file.write(reinterpret_cast<const char*>(zip.data()), static_cast<std::streamsize>(zip.size()));
        CHECK(file.good());
    }
    const auto preview = [&](const wchar_t* name, bool french, UINT dpi) {
        auto doc = openBook(budget(), french);
        doc.view = {760, 900, dpi};
        writePng(take(doc.handler->render_preview_page(doc, 512, 0)).bitmap, (base / name).c_str());
    };
    preview(L"budget-preview.png", false, 96);
    preview(L"budget-preview-fr.png", true, 96);
    preview(L"budget-preview-144dpi.png", false, 144);
    const auto doc = openBook(budget());
    writePng(take(doc.handler->render_thumbnail(doc, 256)), (base / L"budget-thumbnail.png").c_str());
    setTheme(Theme::dark);
    const auto restore = wil::scope_exit([] { setTheme(Theme::light); });
    preview(L"budget-preview-dark.png", false, 96);
}
