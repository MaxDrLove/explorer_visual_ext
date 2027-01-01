#include "harness.h"
#include "t_text_cpu.h"
#include "txt_doc.h"
#include "txt_page.h"
using namespace eve;
using namespace tests;

// Soft wrapping of the .txt, .ini, .reg and .bat pages: the row planner, and what a wrapped page draws and counts.
namespace {
using syntax::Kind;
using Lines = std::vector<std::wstring>;

PreviewPage pageOf(const Document& doc, size_t first, UINT side = 400) {
    return take(doc.handler->render_preview_page(doc, side, first));
}
bool same(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height &&
           std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}
Buffer utf16le(std::u16string_view text) {
    Buffer out{std::byte{0xff}, std::byte{0xfe}};
    for (const char16_t c : text) {
        out.push_back(static_cast<std::byte>(c & 255));
        out.push_back(static_cast<std::byte>(c >> 8));
    }
    return out;
}
std::shared_ptr<const txt::Model> modelOf(const Document& doc) { return take(txt::load(doc, true)); }
std::vector<syntax::Span> lexedAt(const txt::Model& model, size_t line) {
    auto lexer = model.lexerBefore(line);
    std::vector<syntax::Span> spans;
    lexer.line(model.line(line), model.line(line + 1), spans);
    return spans;
}
Kind kindAt(const std::vector<syntax::Span>& spans, size_t at) {
    for (const auto& span : spans)
        if (span.start <= at && at < span.start + span.length) return span.kind;
    return Kind::plain;
}

std::string printable(std::wstring_view text) {
    std::string out;
    for (const wchar_t c : text) out += c >= 0x20 && c < 0x7f ? static_cast<char>(c) : '?';
    return out;
}
// The rows of a plan as text; the hanging indent of a continuation row is drawn with dots.
Lines planned(std::wstring_view text, size_t width, size_t maxRows) {
    Lines out;
    for (const auto& row : txt::wrapRows(text, width, maxRows).rows)
        out.push_back(std::wstring(row.indent, L'.') + std::wstring(text.substr(row.begin, row.end - row.begin)));
    return out;
}
void expectRows(std::wstring_view text, size_t width, const Lines& expected, size_t maxRows = 50) {
    const auto actual = planned(text, width, maxRows);
    if (actual == expected) return;
    std::string message = std::format("\nwrapping [{}] to {} cells\n  expected:", printable(text), width);
    for (const auto& row : expected) message += std::format(" [{}]", printable(row));
    message += "\n  actual:  ";
    for (const auto& row : actual) message += std::format(" [{}]", printable(row));
    throw std::runtime_error(message);
}

size_t cellsIn(std::wstring_view text) {
    size_t cells = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        char32_t c = text[i];
        if ((c & 0xfc00) == 0xd800 && i + 1 < text.size()) c = 0x10000 + ((c - 0xd800) << 10) + (text[++i] - 0xdc00);
        cells += txt::cellsOf(c);
    }
    return cells;
}
std::wstring withoutBlanks(std::wstring_view text) {
    std::wstring out;
    std::ranges::copy_if(text, std::back_inserter(out), [](wchar_t c) { return c != L' '; });
    return out;
}
// What is wrong with the way `text` is broken into rows, or nothing.
std::string problemWith(const std::wstring& text, size_t width, size_t maxRows) {
    const auto plan = txt::wrapRows(text, width, maxRows);
    const auto& rows = plan.rows;
    if (rows.empty() || rows.size() > maxRows) return "the number of rows";
    if (plan.more && rows.size() != maxRows) return "more text reported below a short plan";
    std::wstring drawn;
    size_t previous = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        if (row.begin < previous || row.begin > row.end || row.end > text.size()) return "rows out of order";
        const auto part = std::wstring_view(text).substr(row.begin, row.end - row.begin);
        if (row.cells != cellsIn(part)) return "the cells of a row";
        if (i == 0 ? row.indent != 0 : row.indent != rows[1].indent || row.indent > width / 2) return "the indent";
        if (row.indent + row.cells > width && row.cells > 2) return "a row wider than the page";
        if (!part.empty() && part.back() == L' ') return "a blank ends a row";
        if (i > 0 && (part.empty() || part.front() == L' ')) return "an empty continuation row";
        drawn += part;
        previous = row.end;
    }
    const auto all = withoutBlanks(text), kept = withoutBlanks(drawn);
    if (plan.more ? !all.starts_with(kept) || all == kept : all != kept) return "characters lost or repeated";
    return {};
}

// Measures of a 400 px preview, the ones its page is drawn with, to probe where text and numbers are.
struct Look {
    txt::Geometry g = txt::geometryOf({400, 400}, true);
    float gutter, top;
    explicit Look(size_t lines) : gutter(txt::codeGutter(g, lines, true)), top(txt::codeTop(g, true)) {}
    [[nodiscard]] size_t capacity() const { return static_cast<size_t>((400 - top) / g.step); }
    [[nodiscard]] size_t cells() const {
        return static_cast<size_t>((g.edge - gutter - g.margin) / g.advance());
    }
    static bool inked(const Bitmap& page, float x0, float x1, float y0, float y1, std::array<BYTE, 4> base) {
        for (auto y = static_cast<UINT>(y0); y < static_cast<UINT>(y1); ++y)
            for (auto x = static_cast<UINT>(x0); x < static_cast<UINT>(x1); ++x) {
                const auto p = pixel(page, x, y);
                if (std::abs(p[0] - base[0]) + std::abs(p[1] - base[1]) + std::abs(p[2] - base[2]) > 60) return true;
            }
        return false;
    }
    // A line number sits in the pale gutter, left of the text.
    [[nodiscard]] bool number(const Bitmap& page, size_t row) const {
        const float y = top + static_cast<float>(row) * g.step;
        return inked(page, g.margin, gutter - g.font * 1.1f, y + 2, y + g.step - 2,
                     pixel(page, 1, static_cast<UINT>(y + 2)));
    }
    // Text between two cells of a row, counted from the left edge of the text.
    [[nodiscard]] bool text(const Bitmap& page, size_t row, float from, float to) const {
        const float y = top + static_cast<float>(row) * g.step, a = g.advance();
        return inked(page, gutter + from * a, gutter + to * a, y + 2, y + g.step - 2,
                     pixel(page, page.width - 2, static_cast<UINT>(y + 2)));
    }
};

std::string paragraphs(size_t count) {
    std::string text;
    for (size_t i = 1; i <= count; ++i)
        text += std::format("{} The quick brown fox jumps over the lazy dog, again and again, until the page is full "
                            "of it; line {} goes on with more words to need at least three rows.\n", i, i);
    return text;
}
std::string registryExport(size_t keys) {
    std::string text = "Windows Registry Editor Version 5.00\r\n\r\n";
    for (size_t i = 0; i < keys; ++i)
        text += std::format("[HKEY_LOCAL_MACHINE\\SOFTWARE\\Vendor\\Product\\Key{0}]\r\n\"Name\"=\"value {0}\"\r\n"
                            "\"Blob\"=hex:00,01,02,03,04,05,06,07,08,09,0a,0b,0c,0d,0e,0f,10,11,12,13,14,15,16,17,\\\r\n"
                            "  18,19,1a,1b,1c,1d,1e,1f,20,21,22,23,24,25,26,27,28,29,2a,2b,2c,2d,2e,2f,30,31,32,33,\\\r\n"
                            "  34,35\r\n\"Count\"=dword:{1:08x}\r\n\r\n", i, i * 7);
    return text;
}
// The dark theme for the life of the object; the tests run with the light one.
struct Night {
    Night() { setTheme(Theme::dark); }
    ~Night() { setTheme(Theme::light); }
    Night(const Night&) = delete;
    Night& operator=(const Night&) = delete;
};
}

EVE_TEST(text_wrap_counts_the_cells_of_a_character) {
    CHECK(txt::cellsOf(U'a') == 1 && txt::cellsOf(U'\u00e9') == 1 && txt::cellsOf(U'\u20ac') == 1);
    CHECK(txt::cellsOf(U'\u0301') == 0 && txt::cellsOf(U'\u200d') == 0 && txt::cellsOf(U'\ufe0f') == 0);
    CHECK(txt::cellsOf(U'\u65e5') == 2 && txt::cellsOf(U'\uac00') == 2 && txt::cellsOf(U'\uff21') == 2);
    CHECK(txt::cellsOf(U'\U0001f600') == 2);
}

EVE_TEST(text_wrap_breaks_at_blanks_and_separators) {
    expectRows(L"hello world", 10, {L"hello", L"..world"});
    expectRows(L"hello world", 11, {L"hello world"});
    expectRows(L"abcdefghijklmnopqrstuvwxyz", 10, {L"abcdefghij", L"..klmnopqr", L"..stuvwxyz"});   // a word too long is cut
    expectRows(L"path/to/some/file.txt", 10, {L"path/to/", L"..some/", L"..file.txt"});
    expectRows(L"one,two;three-four\\five", 8, {L"one,two;", L"..three-", L"..four\\", L"..five"});
    expectRows(L"aaa          bbb", 5, {L"aaa", L"..bbb"});   // the blanks at a break are not drawn
    expectRows(L"  two", 10, {L"  two"});                      // the first row keeps the indent of the line
    expectRows(L"", 10, {L""});
    expectRows(L"     ", 4, {L""});

    const auto capped = txt::wrapRows(L"aaaa bbbb cccc dddd", 5, 2);
    CHECK(capped.rows.size() == 2 && capped.more);
    CHECK(!txt::wrapRows(L"aaaa bbbb", 6, 2).more && txt::wrapRows(L"aaaa bbbb", 6, 1).more);
}

EVE_TEST(text_wrap_continuation_rows_hang_under_the_text) {
    expectRows(L"no indent at all in this line", 12, {L"no indent at", L"..all in", L"..this line"});   // two cells at least
    expectRows(L"- alpha beta gamma delta", 12, {L"- alpha beta", L"..gamma", L"..delta"});
    expectRows(L"12. twelve is a long item", 14, {L"12. twelve is", L"....a long", L"....item"});
    expectRows(L"    indented words that wrap", 14, {L"    indented", L"....words that", L"....wrap"});
}

EVE_TEST(text_wrap_measures_wide_and_combining_characters) {
    expectRows(L"\u65e5\u672c\u8a9e\u306e\u30c6\u30b9\u30c8", 6,
               {L"\u65e5\u672c\u8a9e", L"..\u306e\u30c6", L"..\u30b9\u30c8"});
    const auto wide = txt::wrapRows(L"\u65e5\u672c\u8a9e\u306e\u30c6\u30b9\u30c8", 6, 9);
    CHECK(wide.rows[0].cells == 6 && wide.rows[2].cells == 4);
    expectRows(L"e\u0301e\u0301e\u0301", 2, {L"e\u0301e\u0301", L".e\u0301"});                    // accents take no room
    expectRows(L"\U0001f600\U0001f600\U0001f600", 4, {L"\U0001f600\U0001f600", L"..\U0001f600"});   // one pair, one character
    expectRows(L"\u65e5\u672c", 1, {L"\u65e5", L"\u672c"});   // a row takes at least one character: wrapping ends
}

EVE_TEST(text_wrap_rows_tile_any_text) {
    constexpr std::wstring_view pieces[]{L"a",      L"b",  L"word",          L" ",    L" ",  L"  ",
                                         L"-",      L"/",  L"\\",            L",",    L";",  L"\u65e5",
                                         L"e\u0301", L"\U0001f600", L"\u200b", L"1. ", L"- ", L"\u2022 "};
    std::mt19937 rng(11);
    std::string report;
    for (int round = 0; round < 4000; ++round) {
        std::wstring text;
        for (auto n = rng() % 40; n--;) text += pieces[rng() % std::size(pieces)];
        const size_t width = 1 + rng() % 24, maxRows = 1 + rng() % 6;
        if (const auto problem = problemWith(text, width, maxRows); !problem.empty())
            report += std::format("[{}] at {} cells, {} rows: {}\n", printable(text), width, maxRows, problem);
    }
    if (!report.empty()) throw std::runtime_error("\n" + report);
}

EVE_TEST(text_show_cuts_a_line_at_the_limit_it_is_given) {
    txt::Shown shown;
    const std::wstring line(900, L'x');
    std::vector<syntax::Span> spans{{0, 500, Kind::comment}};
    txt::show(line, spans, shown, 100);
    CHECK(shown.view.size() == 100);
    txt::show(line, spans, shown);
    CHECK(shown.view.size() == txt::columnLimit);
}

EVE_TEST(text_wrapped_rows_carry_the_number_of_their_line_only_once) {
    std::string paragraph;
    for (char c = 'a'; c <= 'f'; ++c) paragraph += (c > 'a' ? " " : "") + std::string(30, c);
    const auto source = paragraph + "\ntail\n";
    const auto doc = openEnglish(".txt", bytes(source));
    const auto page = pageOf(doc, 0);
    CHECK(page.first == 0 && page.visible == 2 && page.total == 0);   // two lines, however many rows they take
    const Look look(2);
    const auto& image = page.bitmap;
    CHECK(look.number(image, 0) && look.text(image, 0, 0, 30));
    for (size_t row = 1; row < 6; ++row)   // indented by two cells
        CHECK(!look.number(image, row) && !look.text(image, row, 0, 1.9f) && look.text(image, row, 2.1f, 32));
    CHECK(look.number(image, 6) && look.text(image, 6, 0, 4) && !look.text(image, 6, 5, 40));
    CHECK(!look.number(image, 7) && !look.text(image, 7, 0, 40));
}

EVE_TEST(text_wrapped_rows_hang_under_their_bullet_and_their_indent) {
    const std::string words = std::string(25, 'a') + ' ' + std::string(25, 'b') + ' ' + std::string(25, 'c') + ' ' +
                              std::string(25, 'd') + ' ' + std::string(25, 'e');
    const auto source = "- " + words + "\n    " + words + "\n";
    const auto doc = openEnglish(".txt", bytes(source));
    const auto page = pageOf(doc, 0);
    CHECK(page.visible == 2 && page.total == 0);
    const Look look(2);
    const auto& image = page.bitmap;
    // "- aaa bbb", "ccc ddd", "eee": the continuation rows start under the text that follows the bullet.
    CHECK(look.text(image, 0, 0, 1.5f) && look.text(image, 0, 2, 27));
    for (const size_t row : {size_t{1}, size_t{2}}) CHECK(!look.text(image, row, 0, 1.9f) && look.text(image, row, 2.1f, 8));
    // "    aaa bbb", "ccc ddd", "eee": they keep the four blanks of the line.
    CHECK(!look.text(image, 3, 0, 3.9f) && look.text(image, 3, 4.1f, 8));
    for (const size_t row : {size_t{4}, size_t{5}}) CHECK(!look.text(image, row, 0, 3.9f) && look.text(image, row, 4.1f, 8));
    CHECK(look.number(image, 3) && !look.number(image, 1) && !look.number(image, 4));
}

EVE_TEST(text_wrapped_pages_count_lines_and_end_on_a_full_page) {
    const auto source = paragraphs(200);
    const auto doc = openEnglish(".txt", bytes(source));
    const auto capacity = pageOf(openEnglish(".c", bytes(source)), 0).visible;   // not wrapped: a row per line
    const auto top = pageOf(doc, 0);
    CHECK(top.first == 0 && top.total == 200 && top.visible >= 2 && top.visible * 3 <= capacity);
    for (const size_t first : {size_t{1}, size_t{37}, size_t{120}}) {
        const auto page = pageOf(doc, first);
        CHECK(page.first == first && page.total == 200 && page.visible >= 2 && page.visible * 3 <= capacity);
        CHECK(same(pageOf(doc, page.first).bitmap, page.bitmap));
    }
    const auto tail = pageOf(doc, 1'000'000);
    CHECK(tail.first + tail.visible == 200 && tail.total == 200 && tail.first > 0);
    CHECK(same(pageOf(doc, tail.first).bitmap, tail.bitmap));
    const auto above = pageOf(doc, tail.first - 1);   // one line earlier no longer reaches the end: the tail is full
    CHECK(above.first == tail.first - 1 && above.first + above.visible < 200);

    const auto fitting = pageOf(openEnglish(".txt", bytes(paragraphs(2))), 1);
    CHECK(fitting.first == 0 && fitting.visible == 2 && fitting.total == 0);
}

EVE_TEST(text_wrapped_long_lines_are_cut_with_an_ellipsis) {
    const std::string line(1'000'000, 'x');
    const auto doc = openEnglish(".txt", bytes(line));
    const CpuClock cold;
    const auto page = pageOf(doc, 0);
    const double coldMs = cold.millis();
    const CpuClock again;
    pageOf(doc, 0);
    const double repeatMs = again.millis();
    CHECK(coldMs < 3000 && repeatMs < 1500);
    CHECK(page.first == 0 && page.visible == 1 && page.total == 0 && modelOf(doc)->lines.size() == 1);

    const Look look(1);
    const auto& image = page.bitmap;
    const size_t last = look.capacity() - 1;
    const auto edge = static_cast<float>(look.cells());
    CHECK(look.number(image, 0) && !look.number(image, 1));
    CHECK(look.text(image, last, 0, 40));   // the line fills the page down to its last row...
    CHECK(look.text(image, last, edge - .8f, edge - .1f) && !look.text(image, last - 1, edge - .8f, edge - .1f));   // ...which ends with an ellipsis
}

EVE_TEST(text_wrapped_formats_render_pages_and_thumbnails) {
    struct Sample {
        std::string_view ext, text;
    };
    const Sample samples[]{
        {".txt", "Release notes\n=============\n\n- Fixed a crash when a file name contains a very long run of words that "
                 "cannot possibly fit on a single line of the preview pane\n* See https://example.com/docs for details, "
                 "or write to me@example.com\nNOTE: \"quoted\" text, 42 items\n"},
        {".ini", "; settings\n[General]\nname = My Application with a very long description that goes on and on past the "
                 "right edge of the page\npath = C:\\Program Files\\App\\bin;C:\\Windows\\System32;C:\\Windows\n"
                 "enabled = true\n"},
        {".reg", "Windows Registry Editor Version 5.00\r\n\r\n[HKEY_CURRENT_USER\\Software\\Vendor\\Product\\Settings]\r\n"
                 "\"Name\"=\"value\"\r\n\"Blob\"=hex:01,02,03,04,05,06,07,08,09,0a,0b,0c,0d,0e,0f,10,11,12,13,14,15,16,"
                 "17,18,19,1a,1b,1c,1d,1e,1f,20,21,22,23,24,25,26,27,28,29,2a,2b,2c,2d\r\n@=dword:0000002a\r\n"},
        {".bat", "@echo off\r\nrem Build script\r\nset TARGET=%~dp0out\r\nif not exist \"%TARGET%\" mkdir \"%TARGET%\"\r\n"
                 "for %%f in (*.c) do cl /nologo /W4 %%f /Fo\"%TARGET%\\%%~nf.obj\"\r\n:done\r\n"},
        {".cmd", "@echo off\nsetlocal enabledelayedexpansion\ngoto :eof\n"},
    };
    for (const auto& [ext, text] : samples) {
        const auto doc = openEnglish(std::string(ext), bytes(text));
        const auto page = pageOf(doc, 0);
        validate(page.bitmap, 400);
        CHECK(page.visible >= 3 && page.total == 0 && colors(page.bitmap, 8) > 3);
        CHECK(same(pageOf(doc, 0).bitmap, page.bitmap));
        const auto thumbnail = take(doc.handler->render_thumbnail(doc, 256));
        validate(thumbnail, 256);
        CHECK(thumbnail.width == thumbnail.height && colors(thumbnail, 8) > 3);
    }

    const Night night;
    for (const auto& [ext, text] : samples) {
        const auto doc = openEnglish(std::string(ext), bytes(text));
        const auto page = pageOf(doc, 0);
        validate(page.bitmap, 400);
        const auto corner = pixel(page.bitmap, page.bitmap.width - 2, 2);
        CHECK(corner[0] + corner[1] + corner[2] < 3 * 96 && colors(page.bitmap, 8) > 3);   // a dark page, still coloured
    }
}

EVE_TEST(text_wrapped_page_starts_with_the_lexer_state_of_its_first_line) {
    std::string reg = "Windows Registry Editor Version 5.00\r\n\r\n[HKEY_CURRENT_USER\\Software\\Demo]\r\n\"Blob\"=hex:00,\\\r\n";
    for (int i = 0; i < 2000; ++i) reg += std::format("  {:02x},{:02x},{:02x},\\\r\n", i & 255, (i + 1) & 255, (i + 2) & 255);
    reg += "  ff\r\n@=dword:0000002a\r\n";
    auto broken = reg;
    constexpr std::string_view joined = "00,\\\r\n";
    broken.replace(broken.find(joined), joined.size(), "00,\r\n");   // the data stops: the lines below are not data
    const auto open = pageOf(openEnglish(".reg", bytes(reg)), 1500);
    const auto plain = pageOf(openEnglish(".reg", bytes(broken)), 1500);
    CHECK(open.first == 1500 && plain.first == 1500 && open.total == 2006 && plain.total == 2006);
    CHECK(open.visible > 10 && open.visible == plain.visible);
    CHECK(!same(open.bitmap, plain.bitmap));
}

EVE_TEST(text_regedit_export_in_utf16_is_decoded_and_coloured) {
    const auto data = utf16le(u"Windows Registry Editor Version 5.00\r\n\r\n[HKEY_CURRENT_USER\\Software\\Demo]\r\n"
                              u"\"Name\"=\"caf\u00e9\"\r\n\"Data\"=hex:01,02,\\\r\n  03\r\n@=dword:0000002a\r\n");
    const auto doc = openEnglish(".reg", data);
    const auto model = modelOf(doc);
    CHECK(model->encoding == L"UTF-16LE" && model->lines.size() == 7);
    CHECK(model->line(3) == L"\"Name\"=\"caf\u00e9\"");
    CHECK(kindAt(lexedAt(*model, 0), 0) == Kind::keyword);
    CHECK(kindAt(lexedAt(*model, 2), 1) == Kind::type);       // the hive
    CHECK(kindAt(lexedAt(*model, 3), 0) == Kind::property);   // the value name
    CHECK(kindAt(lexedAt(*model, 4), 7) == Kind::type);       // hex:
    CHECK(kindAt(lexedAt(*model, 5), 2) == Kind::number);     // the bytes that continue it
    CHECK(kindAt(lexedAt(*model, 6), 0) == Kind::property);   // the default value
    const auto page = pageOf(doc, 0);
    CHECK(page.visible == 7 && page.total == 0 && colors(page.bitmap, 8) > 3);
    validate(take(doc.handler->render_thumbnail(doc, 200)), 200);
}

EVE_TEST(text_wrapped_pages_of_huge_files_stay_fast) {
    const auto timed = [](auto&& body) {
        const CpuClock start;
        body();
        return start.millis();
    };
    std::string tiny;
    for (int i = 0; i < 100'000; ++i) tiny += "a\n";
    auto doc = openEnglish(".txt", bytes(tiny));
    PreviewPage middle{}, tail{};
    const double tinyMs = timed([&] {
        middle = pageOf(doc, 50'000);
        tail = pageOf(doc, 1'000'000);
    });
    CHECK(middle.first == 50'000 && middle.total == 100'000 && tail.first + tail.visible == 100'000);

    const std::string blank(2 * MiB, '\n');
    doc = openEnglish(".ini", bytes(blank));
    PreviewPage blanks{};
    const double blankMs = timed([&] { blanks = pageOf(doc, 1'000'000); });
    CHECK(blanks.first == 1'000'000 && blanks.total == 2 * MiB);

    const auto registry = registryExport(8000);
    CHECK(registry.size() > 2 * MiB);
    doc = openEnglish(".reg", bytes(registry));
    PreviewPage end{}, start{};
    const double registryMs = timed([&] {
        end = pageOf(doc, 1'000'000);
        start = pageOf(doc, 0);
    });
    CHECK(end.total > 40'000 && end.first + end.visible == end.total && start.first == 0 && start.visible >= 5);
    std::cout << std::format("  wrapped pages: 100k lines {:.1f} ms, 2M blank lines {:.1f} ms, 2 MiB registry export "
                             "{:.1f} ms\n", tinyMs, blankMs, registryMs) << std::flush;
    CHECK(tinyMs < 3000 && blankMs < 6000 && registryMs < 3000);
}
