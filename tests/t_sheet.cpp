#include "t_sheet_fixtures.h"

// The workbook reader and the handler's contract: what is read from a package, how cells turn into text, the
// properties and the cache that scrolling relies on.
namespace {
using namespace sheettest;
using sheet::Kind;

const sheet::Row* rowAt(const sheet::Sheet& sheet, uint32_t number) {
    for (const auto& row : sheet.rows)
        if (row.number == number) return &row;
    return nullptr;
}
const sheet::Cell* cellAt(const sheet::Sheet& sheet, uint32_t row, uint32_t column) {
    if (const auto* entry = rowAt(sheet, row))
        for (const auto& cell : entry->cells)
            if (cell.column == column) return &cell;
    return nullptr;
}
std::wstring textOf(const sheet::Workbook& book, const sheet::Sheet& sheet, const sheet::Cell& cell) {
    return cell.kind == Kind::shared ? book.strings.at(cell.text) : sheet.texts.at(cell.text);
}
std::wstring detail(const Properties& properties, std::wstring_view label) {
    for (const auto& [name, value] : properties.details)
        if (name == label) return value;
    return {};
}
Language english() { return take(Language::parse("en")); }
Language french() { return take(Language::parse("fr")); }
bool within(uint32_t rgb, uint32_t expected, int tolerance) {
    for (int shift : {16, 8, 0})
        if (std::abs(int((rgb >> shift) & 255) - int((expected >> shift) & 255)) > tolerance) return false;
    return true;
}
// A stylesheet with one cellXfs entry per number format code: the code at index i has the style i + 1.
std::string numberStyles(const std::vector<std::string>& codes) {
    const auto attribute = [](std::string_view text) {
        std::string out;
        for (const char c : text) out += c == '"' ? "&quot;" : c == '&' ? "&amp;" : c == '<' ? "&lt;" : std::string(1, c);
        return out;
    };
    std::string formats, xfs = "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/>";
    for (size_t i = 0; i < codes.size(); ++i) {
        formats += std::format("<numFmt numFmtId=\"{}\" formatCode=\"{}\"/>", 170 + i, attribute(codes[i]));
        xfs += std::format("<xf numFmtId=\"{}\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/>", 170 + i);
    }
    return std::format("{}<styleSheet {}><numFmts count=\"{}\">{}</numFmts><fonts count=\"1\"><font><sz val=\"11\"/>"
                       "<name val=\"Calibri\"/></font></fonts><fills count=\"2\"><fill><patternFill patternType=\"none\"/></fill>"
                       "<fill><patternFill patternType=\"gray125\"/></fill></fills><borders count=\"1\"><border/></borders>"
                       "<cellXfs count=\"{}\">{}</cellXfs></styleSheet>",
                       xmlHead, mainNs, codes.size(), formats, codes.size() + 1, xfs);
}
}

EVE_TEST(sheet_handler_claims_excel_extensions_and_checks_content) {
    const auto& handler = spreadsheet();
    CHECK(handler.name() == "SpreadsheetHandler");
    const std::vector<std::string_view> wanted{".xlsx", ".xlsm", ".xltx", ".xltm"};
    CHECK(std::ranges::equal(handler.extensions(), wanted));
    CHECK(handler.range_read());
    const auto zip = minimal().zip();
    CHECK(handler.probe(".xlsx", zip));
    CHECK(handler.probe(".xlsx", encryptedWorkbook()));
    CHECK(!handler.probe(".xlsx", bytes("plain text, not a package")));
    CHECK(!handler.probe(".xlsx", Bytes{}));
    for (const auto extension : wanted) CHECK(open(std::string(extension), zip).handler == &handler);
    CHECK(!HandlerRegistry{}.open(".xlsx", take(IByteStream::fromMemory(bytes("plain text")))));
}

EVE_TEST(sheet_reads_a_minimal_workbook) {
    const auto doc = openBook(minimal());
    const auto book = read(doc);
    CHECK(book->sheets.size() == 1);
    const auto& sheet = book->sheets[0];
    CHECK(sheet.name == L"Sheet1" && sheet.part == sheet::Part::worksheet);
    CHECK(!sheet.hidden && !sheet.failed && sheet.loaded && !sheet.truncated && sheet.gridlines);
    CHECK(sheet.rows.size() == 3);
    const auto* name = cellAt(sheet, 2, 1);
    CHECK(name && name->kind == Kind::text && textOf(*book, sheet, *name) == L"Apples");
    const auto* quantity = cellAt(sheet, 3, 2);
    CHECK(quantity && quantity->kind == Kind::number && quantity->number == 12);
    const auto* price = cellAt(sheet, 2, 3);
    CHECK(price && price->number == 1.25);
    CHECK(sheet.used.row1 == 1 && sheet.used.column1 == 1 && sheet.used.row2 == 3 && sheet.used.column2 == 3);
    CHECK(sheet::rangeText(sheet.declared) == L"A1:C3" && sheet::rangeText(sheet.used) == L"A1:C3");
    CHECK(!book->macros && !book->locked && !book->encrypted && !book->date1904);
    CHECK(book->title.empty() && book->creator.empty() && book->application.empty());
}

EVE_TEST(sheet_reads_shared_and_rich_strings) {
    const auto doc = openBook(budget());
    const auto book = read(doc);
    CHECK(book->strings.size() == 8);
    CHECK(book->strings[0] == L"Household budget 2025");
    CHECK(book->strings[6] == L"Total (EUR)");   // the runs of a rich text are joined
    CHECK(book->strings[7] == L"Note");          // and a phonetic guide is not part of the text
    const auto& sheet = book->sheets[0];
    const auto* total = cellAt(sheet, 7, 1);
    CHECK(total && total->kind == Kind::shared && textOf(*book, sheet, *total) == L"Total (EUR)");
}

EVE_TEST(sheet_reads_every_kind_of_cell) {
    Book book;
    book.styles = richStyles();
    book.pages.push_back({"Kinds", worksheet("A1:J1", row(1,
        num("A1", -1.5) +
        "<c r=\"B1\" t=\"n\"><v>2.5e3</v></c>" +
        "<c r=\"C1\" t=\"str\"><f>CONCAT(\"a\",\"bc\")</f><v>abc</v></c>" +
        "<c r=\"D1\" s=\"4\" t=\"d\"><v>2023-03-15</v></c>" +
        flag("E1", true) +
        failure("F1", "#N/A") +
        "<c r=\"G1\" t=\"inlineStr\"><is><r><t>Hel</t></r><r><t>lo</t></r></is></c>" +
        "<c r=\"H1\"/>" +
        "<c r=\"I1\" s=\"9\"/>" +
        "<c r=\"J1\" t=\"str\"><v>12</v></c>"))});
    const auto doc = openBook(book);
    const auto parsed = read(doc);
    const auto& sheet = parsed->sheets[0];
    const auto kindAt = [&](uint32_t column) { return cellAt(sheet, 1, column) ? cellAt(sheet, 1, column)->kind : Kind::blank; };
    CHECK(kindAt(1) == Kind::number && cellAt(sheet, 1, 1)->number == -1.5);
    CHECK(kindAt(2) == Kind::number && cellAt(sheet, 1, 2)->number == 2500);
    CHECK(kindAt(3) == Kind::text && textOf(*parsed, sheet, *cellAt(sheet, 1, 3)) == L"abc");
    CHECK(kindAt(4) == Kind::number && cellAt(sheet, 1, 4)->number == 45000);   // an ISO date becomes its serial number
    CHECK(kindAt(5) == Kind::boolean && cellAt(sheet, 1, 5)->number == 1);
    CHECK(kindAt(6) == Kind::error && textOf(*parsed, sheet, *cellAt(sheet, 1, 6)) == L"#N/A");
    CHECK(kindAt(7) == Kind::text && textOf(*parsed, sheet, *cellAt(sheet, 1, 7)) == L"Hello");
    CHECK(!cellAt(sheet, 1, 8));   // a blank cell without a fill or border is not kept
    CHECK(cellAt(sheet, 1, 9) && cellAt(sheet, 1, 9)->kind == Kind::blank);   // but one that shows a fill is
    CHECK(kindAt(10) == Kind::text && textOf(*parsed, sheet, *cellAt(sheet, 1, 10)) == L"12");   // numbers stored as text stay text
    CHECK(sheet.used.column2 == 10);
}

EVE_TEST(sheet_reads_cell_formats) {
    const auto doc = openBook(budget());
    const auto book = read(doc);
    CHECK(book->formats.size() == 12 && book->fonts.size() == 4 && book->fills.size() == 4 && book->borders.size() == 2);
    CHECK(book->numFmts.at(164) == L"#,##0.00\" \u20ac\"" && book->numFmts.at(165) == L"0.0%");
    CHECK(book->format(xf::money).numFmt == 164 && book->format(xf::date).numFmt == 14 && book->format(xf::text).numFmt == 49);

    const auto& header = book->format(xf::header);
    CHECK(book->fills.at(header.fill) == std::optional<uint32_t>{0x217346});
    CHECK(book->font(header.font).bold && book->font(header.font).color == std::optional<uint32_t>{0xffffff});
    CHECK(header.horizontal == sheet::Horizontal::center && header.vertical == sheet::Vertical::center && header.visible);

    const auto& decorated = book->format(xf::decorated);
    const auto& font = book->font(decorated.font);
    CHECK(font.italic && font.underline && font.strike && !font.bold && font.size == 14 && font.name == L"Arial");
    CHECK(font.color == std::optional<uint32_t>{0xc00000});
    CHECK(decorated.wrap && decorated.indent == 2 && decorated.horizontal == sheet::Horizontal::right &&
          decorated.vertical == sheet::Vertical::top);
    const auto& border = book->borders.at(decorated.border);
    CHECK(border.left.weight == 1 && !border.left.color && border.right.weight == 1);
    CHECK(border.top.weight == 2 && border.top.color == std::optional<uint32_t>{0xff0000} && border.bottom.weight == 2);

    const auto tint = book->fills.at(book->format(xf::tinted).fill);
    CHECK(tint && within(*tint, 0xd9e1f2, 3));   // the first accent of the default theme, 80% lighter
    CHECK(book->font(0).size == 11 && book->font(0).name == L"Calibri");
    CHECK(!book->format(xf::plain).visible && !book->format(xf::red).visible);
    CHECK(book->format(xf::tinted).visible && book->format(xf::total).visible && book->format(xf::decorated).visible);
    CHECK(book->format(9999).numFmt == 0 && &book->format(9999) == &book->format(8888));   // unknown styles are plain
}

EVE_TEST(sheet_reads_the_theme_the_file_carries) {
    Book book = minimal();
    book.styles = richStyles();
    book.theme = std::string(xmlHead) +
        "<a:theme xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" name=\"Custom\"><a:themeElements>"
        "<a:clrScheme name=\"Custom\"><a:dk1><a:sysClr val=\"windowText\" lastClr=\"000000\"/></a:dk1>"
        "<a:lt1><a:sysClr val=\"window\" lastClr=\"FFFFFF\"/></a:lt1><a:dk2><a:srgbClr val=\"1F497D\"/></a:dk2>"
        "<a:lt2><a:srgbClr val=\"EEECE1\"/></a:lt2><a:accent1><a:srgbClr val=\"00B050\"/></a:accent1>"
        "<a:accent2><a:srgbClr val=\"C0504D\"/></a:accent2><a:accent3><a:srgbClr val=\"9BBB59\"/></a:accent3>"
        "<a:accent4><a:srgbClr val=\"8064A2\"/></a:accent4><a:accent5><a:srgbClr val=\"4BACC6\"/></a:accent5>"
        "<a:accent6><a:srgbClr val=\"F79646\"/></a:accent6><a:hlink><a:srgbClr val=\"0000FF\"/></a:hlink>"
        "<a:folHlink><a:srgbClr val=\"800080\"/></a:folHlink></a:clrScheme></a:themeElements></a:theme>";
    const auto doc = openBook(book);
    const auto parsed = read(doc);
    const auto tint = parsed->fills.at(parsed->format(xf::tinted).fill);
    CHECK(tint);
    EQUAL(std::format("{:06x}", *tint), "bcffdb");   // accent 1 of the file's own theme (green), 80% lighter
    const auto standard = read(openBook([] { auto b = minimal(); b.styles = richStyles(); return b; }()));
    CHECK(*standard->fills.at(standard->format(xf::tinted).fill) != *tint);
}

EVE_TEST(sheet_reads_geometry_merges_and_visibility) {
    const auto doc = openBook(budget());
    const auto book = read(doc);
    CHECK(book->sheets.size() == 2);
    const auto& sheet = book->sheets[0];
    CHECK(sheet.name == L"Budget" && !sheet.gridlines);
    CHECK(sheet.merges.size() == 1 && sheet.merges[0].row1 == 1 && sheet.merges[0].column1 == 1 &&
          sheet.merges[0].row2 == 1 && sheet.merges[0].column2 == 3);
    CHECK(rowAt(sheet, 1) && rowAt(sheet, 1)->height == 30 && rowAt(sheet, 3)->height == 22);
    CHECK(rowAt(sheet, 6) && rowAt(sheet, 6)->hidden && !rowAt(sheet, 4)->hidden);
    CHECK(sheet.defaultColumn == 10 && sheet.defaultRow == 15);
    bool hidden = false;
    CHECK(sheet::columnChars(sheet, 1, hidden) == 24 && !hidden);
    CHECK(sheet::columnChars(sheet, 3, hidden) == 14.5f && !hidden);
    (void)sheet::columnChars(sheet, 5, hidden);
    CHECK(hidden);
    CHECK(sheet::columnChars(sheet, 9, hidden) == 10 && !hidden);   // beyond every <col>: the sheet's default
    CHECK(sheet::columnDefault(sheet) == 10);
    CHECK(book->sheets[1].name == L"Archive" && book->sheets[1].gridlines);
}

EVE_TEST(sheet_tolerates_unordered_duplicate_and_invalid_cells) {
    Book book;
    book.pages.push_back({"Mess", worksheet("A3:AA6",
        row(5, num("B5", 5) + num("A5", 4)) +
        row(3, num("A3", 1) + num("A3", 2) + num("C3", 3)) +
        row(4, "<c><v>7</v></c><c><v>8</v></c><c r=\"Z4\"><v>9</v></c><c><v>10</v></c>") +
        row(6, num("A0", 1) + num("1A", 2) + num("XFE6", 3) + num("A6", 4) + "<c r=\"\"><v>5</v></c>") +
        row(5, num("C5", 6)))});
    const auto doc = openBook(book);
    const auto parsed = read(doc);
    const auto& sheet = parsed->sheets[0];
    EQUAL(sheet.rows.size(), size_t{4});
    for (size_t i = 1; i < sheet.rows.size(); ++i) CHECK(sheet.rows[i - 1].number < sheet.rows[i].number);
    CHECK(rowAt(sheet, 3)->cells.size() == 2 && cellAt(sheet, 3, 1)->number == 2 && cellAt(sheet, 3, 3)->number == 3);   // the last duplicate wins
    const auto& skipped = *rowAt(sheet, 4);
    CHECK(skipped.cells.size() == 4 && skipped.cells[0].column == 1 && skipped.cells[1].column == 2 &&
          skipped.cells[2].column == 26 && skipped.cells[3].column == 27 && skipped.cells[3].number == 10);   // cells without a reference follow each other
    const auto& merged = *rowAt(sheet, 5);
    CHECK(merged.cells.size() == 3 && merged.cells[0].number == 4 && merged.cells[1].number == 5 && merged.cells[2].number == 6);
    EQUAL(rowAt(sheet, 6)->cells.size(), size_t{2});   // references outside the grid are skipped; an empty one just follows the previous cell
    CHECK(cellAt(sheet, 6, 1)->number == 4 && cellAt(sheet, 6, 2)->number == 5);
    CHECK(sheet.used.row1 == 3 && sheet.used.row2 == 6 && sheet.used.column2 == 27);
}

EVE_TEST(sheet_reads_sheet_states_and_kinds) {
    Book book;
    book.pages.push_back({"Visible", worksheet("A1", row(1, num("A1", 1)))});
    book.pages.push_back({"Hidden", worksheet("A1", row(1, num("A1", 2))), "hidden"});
    book.pages.push_back({"Secret", worksheet("A1", row(1, num("A1", 3))), "veryHidden"});
    book.pages.push_back({"Chart", std::string(xmlHead) + "<chartsheet " + std::string(mainNs) + "/>", "", "chartsheet"});
    const auto doc = openBook(book);
    const auto parsed = read(doc);
    CHECK(parsed->sheets.size() == 4);
    CHECK(!parsed->sheets[0].hidden && parsed->sheets[1].hidden && parsed->sheets[2].hidden && !parsed->sheets[3].hidden);
    CHECK(parsed->sheets[3].part == sheet::Part::chart && parsed->sheets[0].part == sheet::Part::worksheet);
    CHECK(parsed->sheets[0].loaded && !parsed->sheets[1].loaded && !parsed->sheets[2].loaded);   // hidden sheets are never drawn, so never read

    const auto layout = sheet::layoutOf(*parsed, 760, 900, 1.f);
    CHECK((layout.tabs == std::vector<uint32_t>{0, 3}));
    const auto chart = std::ranges::find_if(layout.lines, [](const sheet::Line& line) { return line.kind == sheet::Line::Kind::note; });
    CHECK(chart != layout.lines.end() && chart->note == sheet::Note::chart && chart->sheet == 3);

    const auto properties = take(doc.handler->read_properties(doc));
    EQUAL(properties.comment, L"4 sheets | 1 row");   // hidden sheets are counted but never read, so their rows are not
    CHECK(detail(properties, L"Sheets") == L"Visible, Chart" && detail(properties, L"Hidden sheets") == L"Hidden, Secret");
}

EVE_TEST(sheet_reads_protection_macros_and_the_1904_date_system) {
    Book book;
    book.styles = richStyles();
    book.workbookPr = "<workbookPr date1904=\"1\"/>";
    book.workbookTail = "<workbookProtection lockStructure=\"1\"/>";
    book.pages.push_back({"Dates", worksheet("A1:B1",
        row(1, num("A1", 0, xf::date) + "<c r=\"B1\" s=\"4\" t=\"d\"><v>1904-01-02</v></c>"), {},
        "<sheetProtection sheet=\"1\" objects=\"1\"/>")});
    book.pages.push_back({"Open", worksheet("A1", row(1, num("A1", 1)))});
    book.extra.emplace_back("xl/vbaProject.bin", buffer("not really a VBA project"));
    const auto zip = book.zip();
    const auto doc = openEnglish(".xlsm", zip);
    const auto parsed = read(doc);
    CHECK(parsed->date1904 && parsed->macros && parsed->locked);
    const auto& sheet = parsed->sheets[0];
    const auto language = english();
    EQUAL(sheet::shownOf(*parsed, sheet, *cellAt(sheet, 1, 1), language).text, L"1/1/1904");
    EQUAL(sheet::shownOf(*parsed, sheet, *cellAt(sheet, 1, 2), language).text, L"1/2/1904");
    const auto properties = take(doc.handler->read_properties(doc));
    EQUAL(detail(properties, L"Macros"), L"VBA");
    EQUAL(detail(properties, L"Protected"), L"Workbook");

    const auto plain = read(openBook(minimal()));
    CHECK(!plain->date1904 && !plain->macros && !plain->locked);
    const auto quietDoc = openBook(minimal());
    const auto quiet = take(quietDoc.handler->read_properties(quietDoc));
    CHECK(detail(quiet, L"Macros").empty() && detail(quiet, L"Protected").empty());
}

EVE_TEST(sheet_properties_describe_the_workbook) {
    const auto doc = openBook(budget());
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.comment == L"2 sheets | 11 rows | Camille Laurent");
    CHECK(properties.columns == 3);
    CHECK(detail(properties, L"Title") == L"Household budget" && detail(properties, L"Author") == L"Camille Laurent");
    CHECK(detail(properties, L"Last modified by") == L"Idris Mbeki" && detail(properties, L"Application") == L"Microsoft Excel");
    CHECK(detail(properties, L"Created").contains(L"2025") && detail(properties, L"Modified").contains(L"2025"));
    CHECK(detail(properties, L"Sheets") == L"Budget, Archive" && detail(properties, L"Used range") == L"A1:C10");
    CHECK(detail(properties, L"Rows") == L"11");
    CHECK(detail(properties, L"Hidden sheets").empty() && detail(properties, L"Macros").empty() && detail(properties, L"Protected").empty());

    const auto inFrench = openBook(budget(), true);
    const auto translated = take(inFrench.handler->read_properties(inFrench));
    CHECK(translated.comment == L"2 feuilles | 11 lignes | Camille Laurent");
    CHECK(detail(translated, inFrench.language.text(L"Title")) == L"Household budget");
    CHECK(detail(translated, inFrench.language.text(L"Used range")) == L"A1:C10");
    CHECK(translated.details.size() == properties.details.size());
}

EVE_TEST(sheet_properties_without_document_properties) {
    const auto doc = openBook(minimal());
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.comment == L"1 sheet | 3 rows");
    CHECK(detail(properties, L"Title").empty() && detail(properties, L"Author").empty());
    CHECK(detail(properties, L"Sheets") == L"Sheet1" && detail(properties, L"Used range") == L"A1:C3");
    CHECK(properties.columns == 3);

    Book empty;
    empty.pages.push_back({"Blank", worksheet("", {})});
    const auto blank = openBook(empty);
    const auto none = take(blank.handler->read_properties(blank));
    CHECK(none.comment == L"1 sheet" && none.columns == 0);
}

EVE_TEST(sheet_properties_trust_the_declared_dimension_of_huge_sheets) {
    Book book;
    book.pages.push_back({"Sparse", worksheet("A1:XFD1048576",
        row(1, num("A1", 1)) + row(1048576, num("XFD1048576", 2)))});
    const auto doc = openBook(book);
    const auto start = std::chrono::steady_clock::now();
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.comment == L"1 sheet | 1,048,576 rows");
    CHECK(detail(properties, L"Used range") == L"A1:XFD1048576" && properties.columns == 16384);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
}

EVE_TEST(sheet_reads_only_what_the_depth_needs) {
    const auto doc = openBook(ledger(300, 20));
    const auto properties = read(doc, sheet::Depth::properties);
    CHECK(properties->formats.empty() && properties->strings.empty());
    CHECK(sheet::rangeText(properties->sheets[0].declared) == L"A1:T300");
    CHECK(properties->sheets[0].rows.empty());

    const auto thumbnail = read(doc, sheet::Depth::thumbnail);
    CHECK(thumbnail->sheets[0].rows.size() == 40);
    CHECK(rowAt(thumbnail->sheets[0], 40) && !rowAt(thumbnail->sheets[0], 41));
    for (const auto& row : thumbnail->sheets[0].rows) CHECK(row.cells.size() == 12);
    CHECK(thumbnail->sheets[0].truncated && !thumbnail->formats.empty());

    const auto preview = read(doc, sheet::Depth::preview);
    CHECK(preview->sheets[0].rows.size() == 300 && !preview->sheets[0].truncated);
    CHECK(preview->sheets[0].rows[0].cells.size() == 20);

    Book two = budget();
    const auto twoDoc = openBook(two);
    const auto shallow = read(twoDoc, sheet::Depth::thumbnail);
    CHECK(shallow->sheets[0].loaded && !shallow->sheets[1].loaded);   // a thumbnail only needs the first sheet
}

EVE_TEST(sheet_shown_text_follows_number_formats_and_language) {
    const auto doc = openBook(budget());
    const auto book = read(doc);
    const auto& sheet = book->sheets[0];
    const auto en = english(), fr = french();
    const auto shown = [&](uint32_t row, uint32_t column, const Language& language) {
        const auto* cell = cellAt(sheet, row, column);
        CHECK(cell);
        return sheet::shownOf(*book, sheet, *cell, language);
    };
    CHECK(shown(4, 2, en).text == L"1,150.00 \u20ac");
    CHECK(shown(4, 2, fr).text == L"1\u00a0150,00 \u20ac");
    CHECK(shown(9, 1, en).text == L"3/15/2023" && shown(9, 1, fr).text == L"15/03/2023");
    CHECK(shown(9, 2, en).text == L"3/15/2023 18:00");
    CHECK(shown(9, 3, en).text == L"00123" && !shown(9, 3, en).number);
    CHECK(shown(10, 1, en).text == L"TRUE" && shown(10, 2, en).text == L"FALSE");
    CHECK(shown(10, 1, fr).text == L"VRAI" && shown(10, 2, fr).text == L"FAUX");
    CHECK(shown(10, 3, en).text == L"#DIV/0!");
    CHECK(shown(6, 3, en).text == L"7.0%" && shown(6, 3, fr).text == L"7,0%");
    CHECK(shown(1, 1, en).text == L"Household budget 2025" && shown(7, 1, en).text == L"Total (EUR)");
    CHECK(shown(7, 2, en).text == L"1,532.50 \u20ac" && shown(7, 2, en).number);
    CHECK(shown(4, 2, en).align == sheet::Align::right && shown(1, 1, en).align == sheet::Align::left);
    CHECK(sheet::isGeneral(*book, *cellAt(sheet, 1, 1)) && !sheet::isGeneral(*book, *cellAt(sheet, 4, 2)));
    CHECK(sheet::squeezed(*book, *cellAt(sheet, 4, 2), 8, en) == L"1150");
}

EVE_TEST(sheet_shown_text_uses_the_custom_formats_of_the_file) {
    Book book;
    book.styles = numberStyles({"0.00;[Red]-0.00", "yyyy-mm-dd", "[h]:mm", "\"Qty \"0", "@", "0.0%", "[$$-409]#,##0.00"});
    book.pages.push_back({"F", worksheet("A1:G2",
        row(1, num("A1", -4, 1) + num("B1", 45000, 2) + num("C1", 1.5, 3) + num("D1", 12, 4) + str("E1", "abc", 5) +
               num("F1", 0.256, 6) + num("G1", 1234.5, 7)) +
        row(2, num("A2", 4, 1)))});
    const auto doc = openBook(book);
    const auto parsed = read(doc);
    const auto& only = parsed->sheets[0];
    const auto en = english();
    const auto shown = [&](uint32_t row, uint32_t column) { return sheet::shownOf(*parsed, only, *cellAt(only, row, column), en); };
    CHECK(shown(1, 1).text == L"-4.00" && shown(1, 1).color == std::optional<uint32_t>{0xcf222e});
    CHECK(shown(2, 1).text == L"4.00" && !shown(2, 1).color);
    CHECK(shown(1, 2).text == L"2023-03-15" && shown(1, 3).text == L"36:00" && shown(1, 4).text == L"Qty 12");
    CHECK(shown(1, 5).text == L"abc" && shown(1, 6).text == L"25.6%" && shown(1, 7).text == L"$1,234.50");
    CHECK(shown(1, 2).align == sheet::Align::right);   // dates are numbers
}

EVE_TEST(sheet_cleans_text_and_groups_digits) {
    CHECK(sheet::cleaned(L"a\u0001b\nc\u202Ed", false) == L"a b cd");
    CHECK(sheet::cleaned(L"a\u0001b\nc\u202Ed", true) == L"a b\ncd");
    CHECK(sheet::cleaned(L"tab\there\r\n", false).find_first_of(L"\t\r\n") == std::wstring::npos);
    CHECK(sheet::grouped(0, english()) == L"0" && sheet::grouped(999, english()) == L"999");
    CHECK(sheet::grouped(1234567, english()) == L"1,234,567");
    CHECK(sheet::grouped(1234567, french()) == L"1\u00a0234\u00a0567");
    CHECK(sheet::grouped(1048576, english()) == L"1,048,576");
}

EVE_TEST(sheet_keeps_the_parsed_workbook_between_renders) {
    auto doc = openBook(ledger(200));
    CHECK(!doc.cache);
    (void)take(doc.handler->read_properties(doc));
    const auto shallow = doc.cache;
    CHECK(shallow);
    doc.view = {760, 900, 96};
    (void)take(doc.handler->render_preview_page(doc, 512, 0));
    const auto deep = doc.cache;
    CHECK(deep && deep != shallow);   // the preview reads more than the properties did
    (void)take(doc.handler->render_preview_page(doc, 512, 30));
    (void)take(doc.handler->render_thumbnail(doc, 256));
    (void)take(doc.handler->read_properties(doc));
    CHECK(doc.cache == deep);         // scrolling and the other renders reuse it
}
