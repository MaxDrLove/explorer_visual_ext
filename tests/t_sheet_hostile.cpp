#include "t_sheet_fixtures.h"
#include "sheet_zip.h"
#include <atomic>
#include <chrono>
#include <psapi.h>
#include <random>
#include <thread>

// Hostile workbooks: damaged or unsupported packages, zip bombs, absurd counts and sizes, garbled markup. Whatever is
// thrown at the handler it answers with a shorter preview or a clean error, in bounded time, and never throws.
namespace {
using namespace sheettest;
using Clock = std::chrono::steady_clock;

double secondsSince(Clock::time_point start) { return std::chrono::duration<double>(Clock::now() - start).count(); }
// What counts as work that never ends: far more than any of these files costs, so that a busy machine cannot fail a test.
constexpr double patience = 20;

// How far the memory the process has committed rises above its level at construction; a helper thread samples it.
class MemoryWatch {
    static size_t committed() noexcept {
        PROCESS_MEMORY_COUNTERS counters{sizeof counters};
        GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters);
        return counters.PagefileUsage;
    }
    const size_t base_ = committed();
    std::atomic<size_t> top_{base_};
    std::atomic<bool> stop_{false};
    std::thread thread_{[this] {
        while (!stop_) {
            const size_t seen = committed();
            size_t known = top_;
            while (seen > known && !top_.compare_exchange_weak(known, seen)) {}
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }};
public:
    MemoryWatch() = default;
    MemoryWatch(const MemoryWatch&) = delete;
    MemoryWatch& operator=(const MemoryWatch&) = delete;
    ~MemoryWatch() {
        stop_ = true;
        thread_.join();
    }
    [[nodiscard]] size_t megabytes() const noexcept { return (std::max(top_.load(), committed()) - base_) >> 20; }
};

// What the handler made of a file: which operations worked (every image is validated) and how long all took.
struct Seen {
    bool opened{}, properties{}, thumbnail{}, preview{};
    double seconds{};
    [[nodiscard]] bool everything() const noexcept { return opened && properties && thumbnail && preview; }
    [[nodiscard]] bool nothing() const noexcept { return !properties && !thumbnail && !preview; }
};
// `cheap` asks for the preview first: the other operations reuse what it read, so the file is read once, not three times.
Seen touch(const Buffer& file, bool cheap = false) {
    Seen seen;
    const auto start = Clock::now();
    auto doc = HandlerRegistry{}.open(".xlsx", take(IByteStream::fromMemory(file)));
    if (doc) {
        seen.opened = true;
        const auto properties = [&] { seen.properties = doc->handler->read_properties(*doc).has_value(); };
        const auto thumbnail = [&] {
            if (const auto image = doc->handler->render_thumbnail(*doc, 96)) {
                validate(*image, 96);
                seen.thumbnail = true;
            }
        };
        const auto preview = [&] {
            doc->view = {480, 320, 96};
            if (const auto page = doc->handler->render_preview_page(*doc, 512, 0)) {
                validate(page->bitmap, 512);
                seen.preview = true;
                if (page->total) {   // and the last page, where scrolling ends
                    const auto last = doc->handler->render_preview_page(*doc, 512, page->total);
                    CHECK(last.has_value());
                    validate(last->bitmap, 512);
                }
            }
        };
        if (cheap) {
            preview();
            thumbnail();
            properties();
        } else {
            properties();
            thumbnail();
            preview();
        }
    }
    seen.seconds = secondsSince(start);
    return seen;
}
Document openFile(const Buffer& file) { return openEnglish(".xlsx", file); }

// A workbook around one worksheet part. Stored, so that big parts are built quickly.
Buffer around(std::string xml, bool store = true) {
    Book book;
    book.store = store;
    book.pages.push_back({"Hostile", std::move(xml)});
    return book.zip();
}
const sheet::Sheet& first(const std::shared_ptr<const sheet::Workbook>& workbook) {
    CHECK(!workbook->sheets.empty());
    return workbook->sheets.front();
}
}

// ---- damaged packages --------------------------------------------------------------------------------------------
EVE_TEST(sheet_hostile_inputs_that_are_not_workbooks_are_refused_cleanly) {
    Buffer garbage = buffer("PK\x03\x04");
    std::mt19937 rng(5);
    for (int i = 0; i < 300; ++i) garbage.push_back(static_cast<std::byte>(rng()));
    Buffer legacy = encryptedWorkbook();
    put(legacy, 1024 + 128, u'X', 2);   // the stream is not called EncryptedPackage any more
    const std::vector<Buffer> inputs{
        garbage,
        packZip({{"notes.txt", "hello"}}),
        packZip({{"xl/workbook.xml", "this is not xml"}}),
        packZip({{"xl/workbook.xml", "<html><body/></html>"}}),
        packZip({{"[Content_Types].xml", "<Types/>"}, {"xl/workbook.xml", ""}}),
        legacy,
    };
    for (const auto& file : inputs) {
        const auto seen = touch(file);
        CHECK(seen.nothing());
        CHECK(seen.seconds < patience);
    }
}

EVE_TEST(sheet_hostile_degenerate_workbooks_still_render) {
    const auto only = [](std::string xml) {
        Book book;
        book.pages.push_back({"Only", std::move(xml)});
        return book.zip();
    };
    std::vector<Buffer> files;
    files.push_back(Book{}.zip());                                  // no sheets at all
    files.push_back(only(""));                                      // an empty part
    files.push_back(only("<worksheet/>"));                          // no sheetData
    files.push_back(only("\x01\x02 not xml <<< &&&"));              // garbage
    files.push_back(only(worksheet("not-a-range", "")));            // unusable dimension
    files.push_back(only(worksheet("A1:C3", row(1, "<c/><c r=\"\"/><c r=\"A1\" t=\"zz\"><v/></c><c><is/></c>"))));
    Book crowded;                                                   // more sheets than are read
    for (int i = 0; i < 90; ++i) crowded.pages.push_back({std::format("Sheet {}", i + 1), worksheet("A1", row(1, num("A1", i)))});
    crowded.pages.push_back({"", worksheet("A1", "")});
    files.push_back(crowded.zip());
    Book names;                                                     // nothing but odd names
    names.pages.push_back({std::string(5000, 'n'), worksheet("A1", row(1, num("A1", 1)))});
    names.pages.push_back({"dup", worksheet("A1", row(1, num("A1", 1)))});
    names.pages.push_back({"dup", worksheet("A1", row(1, num("A1", 2)))});
    files.push_back(names.zip());
    for (const auto& file : files) {
        const auto seen = touch(file, true);
        CHECK(seen.everything());
        CHECK(seen.seconds < patience);
    }
    const auto workbook = read(openFile(crowded.zip()));
    EQUAL(workbook->sheets.size(), sheet::maxSheets);
}

EVE_TEST(sheet_hostile_damaged_parts_cost_only_their_sheet) {
    Book book;
    book.pages.push_back({"Good", worksheet("A1:B2", row(1, num("A1", 1) + num("B1", 2)) + row(2, num("A2", 3)))});
    book.pages.push_back({"Gone", worksheet("A1", row(1, num("A1", 1)))});
    book.pages.push_back({"Garbled", "<worksheet><sheetData><row r=\"1\"><c r=\"A1\"><v>1</v></c></row"});
    book.pages.push_back({"Last", worksheet("A1", row(1, num("A1", 9)))});
    const auto file = renamed(book.zip(), "xl/worksheets/sheet2.xml", "xl/worksheets/sheet9.xml");
    const auto workbook = read(openFile(file));
    EQUAL(workbook->sheets.size(), size_t{4});
    EQUAL(workbook->sheets[0].rows.size(), size_t{2});
    CHECK(workbook->sheets[1].failed && workbook->sheets[1].rows.empty());
    CHECK(!workbook->sheets[3].failed && workbook->sheets[3].rows.size() == 1);   // the damage stops at its own sheet
    const auto seen = touch(file);
    CHECK(seen.everything());
}

EVE_TEST(sheet_hostile_stored_and_deflated_packages_read_alike) {
    Book deflated = budget(), stored = budget();
    stored.store = true;
    const auto a = openFile(deflated.zip()), b = openFile(stored.zip());
    const auto x = read(a), y = read(b);
    EQUAL(x->sheets.size(), y->sheets.size());
    for (size_t i = 0; i < x->sheets.size(); ++i) {
        EQUAL(x->sheets[i].rows.size(), y->sheets[i].rows.size());
        CHECK(x->sheets[i].texts == y->sheets[i].texts);
    }
    CHECK(x->strings == y->strings);
    CHECK(same(take(a.handler->render_thumbnail(a, 128)), take(b.handler->render_thumbnail(b, 128))));
    a.view = b.view = {600, 500, 96};
    CHECK(same(take(a.handler->render_preview(a, 512)), take(b.handler->render_preview(b, 512))));
}

EVE_TEST(sheet_hostile_unsupported_compression_and_encryption_fail_softly) {
    const auto file = budget().zip();
    const auto sheetOne = "xl/worksheets/sheet1.xml";
    // A worksheet that cannot be inflated costs that sheet only.
    for (const auto& damaged : {patched(file, sheetOne, 10, 99, 2),    // an unknown compression method
                                patched(file, sheetOne, 8, 1, 2),      // the "encrypted" flag
                                patched(file, sheetOne, 20, 7, 4)}) {  // far too little compressed data
        const auto seen = touch(damaged);
        CHECK(seen.everything());
    }
    const auto unknown = read(openFile(patched(file, sheetOne, 10, 99, 2)));
    CHECK(first(unknown).failed && first(unknown).rows.empty());
    // Without styles or strings the cells are still there.
    for (const char* part : {"xl/styles.xml", "xl/sharedStrings.xml"}) {
        const auto seen = touch(patched(file, part, 10, 99, 2));
        CHECK(seen.everything());
    }
    const auto plain = read(openFile(patched(file, "xl/styles.xml", 10, 99, 2)));
    CHECK(plain->formats.empty() && !first(plain).rows.empty());
    const auto bare = read(openFile(patched(file, "xl/sharedStrings.xml", 10, 99, 2)));
    CHECK(bare->strings.empty() && !first(bare).rows.empty());
    // Without its main part the package is no workbook.
    CHECK(touch(patched(file, "xl/workbook.xml", 10, 99, 2)).nothing());
    CHECK(touch(patched(file, "xl/workbook.xml", 8, 1, 2)).nothing());
}

EVE_TEST(sheet_hostile_entry_counts_are_bounded) {
    Book after = minimal();
    after.junkAfter = 12'000;
    CHECK(touch(after.zip(), true).everything());    // the real parts come first and are listed
    Book before = minimal();
    before.junkBefore = 12'000;
    const auto seen = touch(before.zip(), true);     // the real parts are past the listing limit: no workbook
    CHECK(seen.nothing() && seen.seconds < patience);
    Book edge = minimal();
    edge.junkBefore = sheet::maxEntries - 20;
    CHECK(touch(edge.zip(), true).everything());
}

// ---- compression bombs -------------------------------------------------------------------------------------------
EVE_TEST(sheet_hostile_compression_bombs_are_cut_short) {
    // 40 MiB of blanks between two rows pack a thousand-fold; the preview never reads to the second row.
    const auto bomb = padded(40 * MiB).zip();
    MemoryWatch memory;
    const auto seen = touch(bomb);
    CHECK(seen.everything());
    EQUAL(first(read(openFile(bomb))).rows.size(), size_t{1});
    CHECK(seen.seconds < patience);
    // The same with a directory that lies about the sizes.
    for (const auto& lying : {patched(bomb, "xl/worksheets/sheet1.xml", 24, 100, 4),
                              patched(bomb, "xl/worksheets/sheet1.xml", 24, 0xfffffff0, 4),
                              patched(patched(bomb, "xl/worksheets/sheet1.xml", 24, 0xfffffff0, 4), "xl/worksheets/sheet1.xml", 20, 0xfffffff0, 4)}) {
        const auto lied = touch(lying);
        CHECK(lied.everything() && lied.seconds < patience);
    }
    CHECK(memory.megabytes() < 100);   // a few megabytes of the bomb are inflated, never the forty
}

EVE_TEST(sheet_hostile_giant_cell_text_is_clipped) {
    // Texts that are thousands of times longer than any cell shows.
    const std::string huge(8 * MiB, 'x');
    Book inlineText;
    inlineText.store = true;
    inlineText.pages.push_back({"Text", worksheet("A1:C1", row(1, str("A1", huge) + num("B1", 5) + str("C1", "after")))});
    const auto file = inlineText.zip();
    {
        MemoryWatch memory;   // xmllite copies a whole text node at 60 bytes a character unless it is read in pieces
        CHECK(touch(file, true).everything());
        const auto workbook = read(openFile(file));
        const auto& cells = first(workbook).rows.at(0).cells;
        EQUAL(cells.size(), size_t{3});
        EQUAL(first(workbook).texts.at(cells[0].text).size(), sheet::maxCellChars);
        EQUAL(first(workbook).texts.at(cells[2].text), std::wstring(L"after"));
        CHECK(memory.megabytes() < 150);
    }

    // A shared string and a number that never end.
    Book shared;
    shared.store = true;
    shared.sharedStrings = std::format("{}<sst {}><si><t>{}</t></si></sst>", xmlHead, mainNs, huge);
    shared.pages.push_back({"Text", worksheet("A1:B1", row(1, sheettest::shared("A1", 0) +
                                                           std::format("<c r=\"B1\"><v>{}</v></c>", huge)))});
    const auto second = shared.zip();
    MemoryWatch memory;
    CHECK(touch(second, true).everything());
    const auto strings = read(openFile(second));
    EQUAL(strings->strings.at(0).size(), sheet::maxCellChars);
    CHECK(memory.megabytes() < 150);
}

EVE_TEST(sheet_hostile_kept_text_is_bounded) {
    // More inline text than the reader keeps in all: the sheet ends where the allowance does.
    const std::string text(sheet::maxCellChars, 'x');
    const auto reference = [](uint32_t column, int r) {
        std::string ref;
        for (const wchar_t letter : sheet::columnName(column)) ref += static_cast<char>(letter);
        return ref + std::to_string(r);
    };
    std::string rows;
    for (int r = 1; r <= 50; ++r) {
        std::string cells;
        for (uint32_t c = 1; c <= 100; ++c) cells += str(reference(c, r), text);
        rows += row(r, cells);
    }
    const auto file = around(worksheet("A1:CV50", rows));
    MemoryWatch memory;
    const auto workbook = read(openFile(file));
    size_t chars = 0;
    for (const auto& kept : first(workbook).texts) chars += kept.size();
    CHECK(first(workbook).truncated);
    CHECK(chars >= sheet::maxKeptChars && chars <= sheet::maxKeptChars + sheet::maxCellChars);
    CHECK(memory.megabytes() < 150);
    CHECK(touch(file, true).everything());
}

EVE_TEST(sheet_hostile_oversized_markup_is_clipped) {
    // Thousands of attributes and namespace declarations, an attribute value of megabytes and a text of a hundred
    // thousand entity references, all on cells that are still read.
    std::string attributes, namespaces, entities;
    for (int i = 0; i < 20'000; ++i) attributes += std::format(" p{}=\"{}\"", i, i);
    for (int i = 0; i < 20'000; ++i) namespaces += std::format(" xmlns:n{}=\"urn:{}\"", i, i);
    for (int i = 0; i < 50'000; ++i) entities += "&amp;";
    const std::string note(MiB, 'n');
    const auto cells = "<c r=\"A1\"" + attributes + "><v>1</v></c><c r=\"B1\" note=\"" + note + "\"><v>2</v></c>" +
                       "<c r=\"C1\" t=\"inlineStr\"" + namespaces + "><is><t>" + entities + "</t></is></c>" + num("D1", 4);
    const auto file = around(worksheet("A1:D1", row(1, cells)));
    MemoryWatch memory;
    const auto workbook = read(openFile(file));
    const auto& line = first(workbook).rows.at(0).cells;
    EQUAL(line.size(), size_t{4});
    EQUAL(line[0].number, 1.0);
    EQUAL(line[1].number, 2.0);
    EQUAL(first(workbook).texts.at(line[2].text), std::wstring(sheet::maxCellChars, L'&'));
    EQUAL(line[3].number, 4.0);
    CHECK(memory.megabytes() < 150);
    const auto seen = touch(file, true);
    CHECK(seen.everything() && seen.seconds < patience);
}

EVE_TEST(sheet_hostile_a_part_cut_short_keeps_only_whole_cells) {
    const auto head = std::format("{}<worksheet {}><dimension ref=\"A1:B2\"/><sheetData>", xmlHead, mainNs) + row(1, num("A1", 1));
    // The data ends in the middle of a value, of an inline string and of a tag.
    const auto cut = [&](const std::string& tail) { return read(openFile(around(head + tail))); };
    const auto none = cut("<row r=\"2\"><c r=\"A2\"><v>12");
    EQUAL(first(none).rows.size(), size_t{1});
    const auto text = cut("<row r=\"2\"><c r=\"A2\" t=\"inlineStr\"><is><t>partial");
    EQUAL(first(text).rows.size(), size_t{1});
    const auto one = cut("<row r=\"2\"><c r=\"A2\"><v>12</v></c><c r=\"B2\"><v");
    EQUAL(first(one).rows.size(), size_t{2});
    EQUAL(first(one).rows.back().cells.size(), size_t{1});
    EQUAL(first(one).rows.back().cells.front().number, 12.0);
}

// ---- absurd counts and sizes -------------------------------------------------------------------------------------
EVE_TEST(sheet_hostile_rows_and_columns_are_capped) {
    // One cell a row keeps the work small: the row allowance must end the sheet long before any time limit does.
    const auto tallFile = ledger(6000, 1).zip();
    const auto tall = read(openFile(tallFile));
    EQUAL(first(tall).rows.size(), sheet::maxRows);
    CHECK(first(tall).truncated);
    // The properties trust the dimension the file declares instead of reading the rows.
    const auto doc = openFile(tallFile);
    const auto properties = take(doc.handler->read_properties(doc));
    bool counted = false;
    for (const auto& [label, value] : properties.details) counted |= label == L"Rows" && value == L"6,000";
    CHECK(counted);
    const auto wideFile = ledger(2, 300).zip();
    const auto wide = read(openFile(wideFile));
    EQUAL(first(wide).rows.front().cells.size(), sheet::maxColumns);
    EQUAL(first(wide).rows.front().cells.back().column, uint32_t{sheet::maxColumns});
    EQUAL(first(wide).used.column2, uint32_t{300});
    CHECK(touch(tallFile, true).everything());
    CHECK(touch(wideFile, true).everything());
}

EVE_TEST(sheet_hostile_more_cells_than_allowed_in_one_row) {
    // Just over the cells a sheet may keep: filled blanks, all in column Z, so that each one counts.
    std::string cells;
    const auto fill = std::format("<c r=\"Z1\" s=\"{}\"/>", xf::tinted);
    for (size_t i = 0; i < sheet::maxKeptCells + 10'000; ++i) cells += fill;
    Book book;
    book.styles = richStyles();
    book.store = true;
    book.pages.push_back({"Crowd", worksheet("Z1", row(1, cells))});
    const auto file = book.zip();
    MemoryWatch memory;
    const auto start = Clock::now();
    const auto workbook = read(openFile(file));
    CHECK(secondsSince(start) < patience);
    CHECK(first(workbook).truncated);
    EQUAL(first(workbook).rows.at(0).cells.size(), size_t{1});   // the repeated cell is one cell
    CHECK(memory.megabytes() < 100);
}

EVE_TEST(sheet_hostile_empty_rows_do_not_use_up_the_row_allowance) {
    const int last = 2 * static_cast<int>(sheet::maxRows);   // twice the rows a sheet keeps, all empty but the last
    std::string rows;
    for (int r = 1; r < last; ++r) rows += std::format("<row r=\"{}\"/>", r);
    rows += row(last, num(std::format("A{}", last), 7));
    const auto file = around(worksheet(std::format("A1:A{}", last), rows));
    const auto seen = touch(file, true);
    CHECK(seen.everything());
    CHECK(seen.seconds < patience);
    const auto workbook = read(openFile(file));
    EQUAL(first(workbook).rows.size(), size_t{1});
    EQUAL(first(workbook).rows.front().number, static_cast<uint32_t>(last));
}

EVE_TEST(sheet_hostile_style_merge_and_column_tables_are_capped) {
    // One entry past each cap: the tables stop growing and nothing else changes.
    std::string xfs;
    for (size_t i = 0; i < sheet::maxStyles + 10; ++i) xfs += "<xf/>";
    Book styled;
    styled.store = true;
    styled.styles = std::format("{}<styleSheet {}><cellXfs>{}</cellXfs></styleSheet>", xmlHead, mainNs, xfs);
    styled.pages.push_back({"Styles", worksheet("A1", row(1, num("A1", 1, 65'535) + num("B1", 2, 65'536)))});
    EQUAL(read(openFile(styled.zip()))->formats.size(), sheet::maxStyles);

    std::string cols, merges;
    for (size_t i = 1; i <= sheet::maxColumnSpans + 10; ++i) cols += std::format("<col min=\"{}\" max=\"{}\" width=\"3\"/>", i, i);
    for (size_t i = 1; i <= sheet::maxMerges + 10; ++i) merges += std::format("<mergeCell ref=\"A{}:B{}\"/>", i, i);
    Book laid;
    laid.store = true;
    laid.pages.push_back({"Layout", worksheet("A1:B2", row(1, num("A1", 1, 99'999) + num("B1", 2)), "<cols>" + cols + "</cols>",
                                              "<mergeCells>" + merges + "</mergeCells>")});
    const auto file = laid.zip();
    const auto workbook = read(openFile(file));
    EQUAL(first(workbook).columns.size(), sheet::maxColumnSpans);
    EQUAL(first(workbook).merges.size(), sheet::maxMerges);
    const auto seen = touch(file, true);
    CHECK(seen.everything());
    CHECK(seen.seconds < patience);
}

EVE_TEST(sheet_hostile_absurd_numbers_are_clamped) {
    std::string rows;
    rows += row(0, num("A1", 1));                                        // rows and references out of range
    rows += row(1048577, num("A1", 1));
    rows += "<row r=\"4294967295\">" + num("A1", 1) + "</row>";
    rows += row(2, num("XFE2", 1) + num("A0", 1) + num("AAAA3", 1) + "<c r=\"2\"><v>1</v></c>" + num("B2", 1e300) +
                   num("C2", -1e-300) + "<c r=\"D2\"><v>nan</v></c><c r=\"E2\"><v>inf</v></c>");
    rows += row(3, num("A3", 3), "ht=\"1e38\" customHeight=\"1\"");
    rows += row(4, num("A4", 4), "ht=\"-5\"");
    rows += row(5, num("A5", 5), "ht=\"nan\"");
    const std::string head = "<sheetFormatPr defaultColWidth=\"1e30\" defaultRowHeight=\"-1\"/>"
                             "<cols><col min=\"1\" max=\"99999999999\" width=\"1e30\"/><col min=\"0\" max=\"5\" width=\"2\"/>"
                             "<col min=\"7\" max=\"3\" width=\"9\" hidden=\"1\"/><col min=\"x\" max=\"y\"/></cols>";
    const std::string tail = "<mergeCells><mergeCell ref=\"A1:XFD1048576\"/><mergeCell ref=\"Z9:A1\"/><mergeCell ref=\"junk\"/></mergeCells>";
    const auto file = around(worksheet("A1:XFD1048576", rows, head, tail));
    const auto workbook = read(openFile(file));
    for (const auto& entry : first(workbook).rows) {
        CHECK(entry.number >= 1 && entry.number <= sheet::maxSheetRow);
        CHECK(entry.height >= 0 && entry.height <= 1000);
    }
    for (const auto& span : first(workbook).columns) CHECK(span.width <= 255 && span.first >= 1 && span.last >= span.first);
    const auto seen = touch(file);
    CHECK(seen.everything());
    CHECK(seen.seconds < patience);
    // The cells that survived show as numbers, even the absurd ones.
    const auto doc = openFile(file);
    doc.view = {500, 400, 96};
    validate(take(doc.handler->render_preview(doc, 512)), 512);
}

EVE_TEST(sheet_hostile_markup_tricks_are_harmless) {
    // A DTD with entity expansion, a deeply nested cell, a comment bomb and markup the format never uses.
    std::string nest;
    for (int i = 0; i < 100'000; ++i) nest += "<a>";
    const std::string dtd = "<!DOCTYPE lolz [<!ENTITY lol \"lol\"><!ENTITY lol2 \"&lol;&lol;&lol;&lol;&lol;&lol;&lol;&lol;\">"
                            "<!ENTITY lol3 \"&lol2;&lol2;&lol2;&lol2;&lol2;&lol2;&lol2;&lol2;\">]>";
    const std::vector<std::string> sheets{
        std::string(xmlHead) + dtd + "<worksheet " + std::string(mainNs) + "><sheetData>" + row(1, str("A1", "&lol3;")) + "</sheetData></worksheet>",
        worksheet("A1", row(1, "<c r=\"A1\"><v>1</v>" + nest + "</c>" + num("B1", 2))),
        worksheet("A1", row(1, num("A1", 1)) + std::string(1'000'000, ' ') + "<!-- " + std::string(1'000'000, '-') + " -->"),
        worksheet("A1", "<row r=\"1\"><c r=\"A1\"><f>" + std::string(200'000, '(') + "</f><v>1</v></c></row>"),
        worksheet("A1", row(1, "<c r=\"A1\" t=\"inlineStr\"><is><r><rPr><b/></rPr><t>a</t></r><rPh><t>b</t></rPh><r/><t/></is></c>")),
    };
    for (const auto& xml : sheets) {
        const auto seen = touch(around(xml, false));
        CHECK(seen.everything());
        CHECK(seen.seconds < patience);
    }
    Book book = minimal();
    book.workbookPr = dtd;   // DOM parts: the entity declarations are never expanded
    CHECK(touch(book.zip()).seconds < patience);
    book.workbookPr.clear();
    book.styles = std::string(xmlHead) + dtd + "<styleSheet " + std::string(mainNs) + "><cellXfs><xf numFmtId=\"&lol3;\"/></cellXfs></styleSheet>";
    const auto seen = touch(book.zip());
    CHECK(seen.everything() && seen.seconds < patience);
}

// ---- mutations ---------------------------------------------------------------------------------------------------
namespace {
std::byte octetOf(std::mt19937& rng) { return static_cast<std::byte>(rng()); }

// Damaged copies of a package: whatever the handler makes of them, it answers quickly and never throws.
void hammer(const Buffer& sample, int rounds, uint32_t seed) {
    std::mt19937 rng(seed);
    for (int round = 0; round < rounds; ++round) {
        Buffer copy = sample;
        const size_t size = copy.size();
        switch (round % 6) {
        case 0: copy.resize(1 + rng() % size); break;
        case 1: for (auto k = 1 + rng() % 12; k--;) copy[rng() % size] = octetOf(rng); break;
        case 2:   // the end record and the directory, which the reader trusts most
            for (auto k = 1 + rng() % 6; k--;) copy[size - 1 - rng() % std::min<size_t>(size, 400)] = octetOf(rng);
            break;
        case 3:   // sizes, counts and offsets turn absurd
            for (auto k = 1 + rng() % 4; k--;) {
                const size_t at = rng() % size;
                for (size_t i = 0; i < 4 && at + i < size; ++i) copy[at + i] = (rng() & 1) ? std::byte{0xff} : std::byte{0};
            }
            break;
        case 4: {
            const size_t at = rng() % size, count = std::min<size_t>(size - at, 1 + rng() % 64);
            copy.erase(copy.begin() + static_cast<std::ptrdiff_t>(at), copy.begin() + static_cast<std::ptrdiff_t>(at + count));
            break;
        }
        default: {
            const size_t at = rng() % size, count = std::min<size_t>(size - at, 1 + rng() % 64);
            const Buffer chunk(copy.begin() + static_cast<std::ptrdiff_t>(at), copy.begin() + static_cast<std::ptrdiff_t>(at + count));
            copy.insert(copy.begin() + static_cast<std::ptrdiff_t>(at), chunk.begin(), chunk.end());
        }
        }
        try {
            const auto seen = touch(copy, round % 3 != 0);   // every third copy is read once for each operation
            CHECK(seen.seconds < patience);
        } catch (const std::exception& e) {
            throw std::runtime_error(std::format("round {} (seed {}): {}", round, seed, e.what()));
        }
    }
}

// Mutates markup: drops, repeats and overwrites slices or cuts the text short.
void scramble(std::string& text, std::mt19937& rng) {
    if (text.size() < 8) return;
    const size_t at = rng() % text.size(), count = std::min<size_t>(text.size() - at, 1 + rng() % 40);
    switch (rng() % 5) {
    case 0: text.erase(at, count); break;
    case 1: text.insert(at, text.substr(at, count)); break;
    case 2: for (size_t i = 0; i < count; ++i) text[at + i] = static_cast<char>(rng() % 96 + 32); break;
    case 3: text.resize(at + 1); break;
    default: text.insert(at, rng() % 2 ? "<" : rng() % 2 ? "&" : "\"");
    }
}
}

EVE_TEST(sheet_hostile_damaged_packages_never_crash) {
    Book rich = budget();
    rich.theme = "<a:theme xmlns:a=\"x\"><a:themeElements><a:clrScheme name=\"t\"><a:accent1><a:srgbClr val=\"00B050\"/></a:accent1></a:clrScheme></a:themeElements></a:theme>";
    hammer(rich.zip(), 60, 11);
    rich.store = true;                                   // stored parts: the bytes are markup
    hammer(rich.zip(), 60, 12);
    hammer(ledger(40, 6).zip(), 36, 13);
    hammer(encryptedWorkbook(), 24, 14);
}

EVE_TEST(sheet_hostile_garbled_markup_never_crashes) {
    std::mt19937 rng(21);
    for (int round = 0; round < 60; ++round) {
        Book book = budget();
        book.store = round % 2 == 0;
        book.core = coreXml("Budget", "Someone");
        book.app = appXml();
        book.workbookTail = "<workbookProtection lockStructure=\"1\"/>";
        book.theme = "<a:theme xmlns:a=\"x\"><a:clrScheme><a:accent1><a:srgbClr val=\"00B050\"/></a:accent1></a:clrScheme></a:theme>";
        for (auto k = 1 + rng() % 5; k--;) {
            switch (rng() % 6) {
            case 0: scramble(book.pages[rng() % book.pages.size()].xml, rng); break;
            case 1: scramble(book.styles, rng); break;
            case 2: scramble(book.sharedStrings, rng); break;
            case 3: scramble(book.core, rng); break;
            case 4: scramble(book.workbookTail, rng); break;
            default: scramble(book.theme, rng);
            }
        }
        try {
            const auto seen = touch(book.zip(), round % 3 != 0);
            CHECK(seen.seconds < patience);
        } catch (const std::exception& e) {
            throw std::runtime_error(std::format("round {}: {}", round, e.what()));
        }
    }
}

// ---- the ZIP reader on its own -----------------------------------------------------------------------------------
namespace {
sheet::Zip zipOf(const Buffer& file) { return take(sheet::Zip::open(take(IByteStream::fromMemory(file)))); }
std::string drain(ISequentialStream& stream, size_t cap = 1 << 22) {
    std::string out;
    char chunk[1000];
    for (;;) {
        ULONG done = 0;
        stream.Read(chunk, sizeof chunk, &done);
        if (!done || out.size() > cap) return out;
        out.append(chunk, done);
    }
}
}

EVE_TEST(sheet_zip_finds_members_leniently) {
    const auto zip = zipOf(packZipBytes({{"xl/Workbook.xml", buffer("<a/>")}, {"dir/", {}}, {"Same.txt", buffer("first")},
                                         {"same.TXT", buffer("second")}, {"docProps/core.xml", buffer("<b/>")}}));
    for (const char* name : {"xl/workbook.xml", "XL/WORKBOOK.XML", "/xl/workbook.xml", "./xl/workbook.xml", "xl\\workbook.xml"}) {
        const auto* found = zip.find(name);
        CHECK(found && found->name == "xl/Workbook.xml");
    }
    CHECK(!zip.find("xl/workbook.xml.bak") && !zip.find("") && !zip.find("dir") && !zip.find("dir/"));
    sheet::Budget budget;
    EQUAL(std::string(reinterpret_cast<const char*>(take(zip.read(*zip.find("same.txt"), 100, budget)).data()), 5), std::string("first"));   // the first duplicate wins
    EQUAL(zip.members().size(), size_t{4});                                                                   // directories are not members
}

EVE_TEST(sheet_zip_reads_parts_up_to_their_limits) {
    const std::string text(100'000, 'q');
    for (const bool store : {false, true}) {
        const auto zip = zipOf(packZipBytes({{"big.txt", buffer(text)}, {"empty.txt", {}}}, store));
        const auto* big = zip.find("big.txt");
        CHECK(big && big->size == text.size() && big->method == (store ? 0 : 8));
        sheet::Budget budget;
        EQUAL(take(zip.read(*big, text.size(), budget)).size(), text.size());
        EQUAL(take(zip.read(*zip.find("empty.txt"), 10, budget)).size(), size_t{0});
        const auto tooSmall = zip.read(*big, text.size() - 1, budget);
        CHECK(!tooSmall && !tooSmall.error().message.empty());
        // A stream just stops at its limit: no error, no more data.
        sheet::Budget fresh;
        const auto stream = take(zip.stream(*big, 1234, fresh));
        EQUAL(drain(*stream).size(), size_t{1234});
        // A spent budget or a passed deadline stops the data too.
        sheet::Budget tiny;
        tiny.limit = 10;
        const auto stopped = take(zip.read(*big, 1 << 20, tiny));
        CHECK(stopped.size() < text.size());
        sheet::Budget late;
        late.deadline = GetTickCount64() - 1;
        EQUAL(take(zip.read(*big, 1 << 20, late)).size(), size_t{0});
    }
}

EVE_TEST(sheet_zip_refuses_unreadable_members_and_directories) {
    const auto file = packZipBytes({{"a.txt", buffer("hello hello hello")}, {"b.txt", buffer("second")}});
    const auto zip = zipOf(file);
    sheet::Budget budget;
    const auto unknown = zipOf(patched(file, "a.txt", 10, 12, 2));
    CHECK(!unknown.read(*unknown.find("a.txt"), 100, budget));
    const auto locked = zipOf(patched(file, "a.txt", 8, 1, 2));
    CHECK(!locked.read(*locked.find("a.txt"), 100, budget));
    EQUAL(take(locked.read(*locked.find("b.txt"), 100, budget)).size(), size_t{6});   // the other member is fine
    // A header offset that leads nowhere.
    const auto lost = zipOf(patched(file, "a.txt", 42, 0x7fffff00, 4));
    CHECK(!lost.read(*lost.find("a.txt"), 100, budget));
    // Directories that are not what the end record says.
    const auto broken = [&](size_t field, uint64_t value, size_t bytes) {
        Buffer copy = file;
        put(copy, copy.size() - 22 + field, value, bytes);
        return sheet::Zip::open(take(IByteStream::fromMemory(copy)));
    };
    CHECK(!broken(12, 0, 4));             // an empty directory
    CHECK(!broken(12, 0xfffffff0, 4));    // bigger than the file
    CHECK(!broken(16, 0xfffffff0, 4));    // starts after the end
    CHECK(!sheet::Zip::open(take(IByteStream::fromMemory(buffer("PK\x05\x06 not really")))));
    CHECK(!sheet::Zip::open(nullptr));
}
