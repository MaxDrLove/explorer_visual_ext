#include "t_rich_render_support.h"

// Ctrl+C in a Preview pane puts the document's text on the clipboard: IFormatHandler::extract_text. Markdown, HTML and RTF
// read like the page does with the styling removed, code and data files keep their lines, and a preview that shows only
// part of a document or no text at all refuses instead of copying something else.
namespace {
using namespace tests;

std::wstring copied(std::string extension, std::string_view source) {
    auto doc = openEnglish(std::move(extension), bytes(source));
    return take(doc.handler->extract_text(doc));
}
eve::ExtError refused(std::string extension, std::string_view source) {
    auto doc = openEnglish(std::move(extension), bytes(source));
    auto result = doc.handler->extract_text(doc);
    CHECK(!result);
    return result.error();
}
}

EVE_TEST(copy_text_markdown_reads_like_the_page) {
    CHECK_EQ(copied(".md",
        "# Title\n\nA **bold** move with `code` and a [link](https://example.com).\n\n"
        "- one\n- two\n  - nested\n\n1. first\n2. second\n\n> quoted\n\n"
        "| a | b |\n|---|---|\n| 1 | 2 |\n\n```\nfn main() {\n    println!(\"hi\");\n}\n```\n\n"
        "![logo](x.png)\n\n- [x] done\n- [ ] todo\n"),
        L"Title\r\n\r\nA bold move with code and a link.\r\n\r\n\u2022 one\r\n\u2022 two\r\n  \u2022 nested\r\n\r\n1. first\r\n2. second\r\n\r\n"
        L"quoted\r\n\r\na\tb\r\n1\t2\r\n\r\nfn main() {\r\n    println!(\"hi\");\r\n}\r\n\r\nlogo\r\n\r\n\u2022 [x] done\r\n\u2022 [ ] todo");
}

EVE_TEST(copy_text_loose_lists_keep_their_bullets_on_the_text_line) {
    // The bullet stays on its text's line, and the paragraphs of a loose list stay apart like on the page.
    CHECK_EQ(copied(".md", "- one\n\n- two\n\n  second paragraph\n\n- three\n"),
             L"\u2022 one\r\n\r\n\u2022 two\r\n\r\nsecond paragraph\r\n\r\n\u2022 three");
}

EVE_TEST(copy_text_html_skips_what_is_not_shown) {
    CHECK_EQ(copied(".html",
        "<html><head><title>Ignored</title><style>p{color:red}</style></head><body><h1>Head</h1>"
        "<p>Some   <b>bold</b>\n text<br>after break</p><script>var x=1;</script><div>block</div>"
        "<ul><li>a</li><li>b</li></ul><ol start=\"3\"><li>c</li><li>d</li></ol><pre>  keep\n    this</pre>"
        "<p hidden>secret</p><img alt=\"pic\" src=\"x\"><table><tr><td>1</td><td>2</td></tr></table></body></html>"),
        L"Head\r\n\r\nSome bold text\r\nafter break\r\n\r\nblock\r\n\r\n\u2022 a\r\n\u2022 b\r\n\r\n3. c\r\n4. d\r\n\r\n  keep\r\n    this\r\n\r\npic\r\n\r\n1\t2");
}

EVE_TEST(copy_text_table_cells_stay_on_their_row) {
    // Paragraphs, lists and line breaks inside a cell follow each other with a space: a pasted table keeps a row per line.
    CHECK_EQ(copied(".html",
        "<table><tr><td><p>one</p><p>two</p></td><td>x<br>y</td></tr>"
        "<tr><td><ul><li>a</li><li>b</li></ul></td><td><p>z</p></td></tr></table><p>after</p>"),
        L"one two\tx y\r\n\u2022 a \u2022 b\tz\r\n\r\nafter");
}

EVE_TEST(copy_text_rtf_keeps_paragraphs) {
    CHECK_EQ(copied(".rtf", R"rtf({\rtf1\ansi First paragraph\par Second one\line with a break\par})rtf"),
             L"First paragraph\r\n\r\nSecond one\r\nwith a break");
}

EVE_TEST(copy_text_code_and_data_files_keep_their_lines) {
    CHECK_EQ(copied(".json", "{\n  \"a\": 1,\n  \"b\": [1, 2]\n}\n"), L"{\r\n  \"a\": 1,\r\n  \"b\": [1, 2]\r\n}");
    CHECK_EQ(copied(".csv", "name,qty\r\nnut,4\nbolt,7\r\n"), L"name,qty\r\nnut,4\r\nbolt,7");
    CHECK_EQ(copied(".py", "def f():\n\treturn 1\n"), L"def f():\r\n\treturn 1");
    // Text the format cannot hold is dropped rather than cutting the paste short. A UTF-8 file with a NUL is binary and is
    // not opened at all, but UTF-16 can carry a stray one.
    std::wstring utf16 = L"plain text on the first line\nthis second line holds a NUL: X and goes on a little\nthird line";
    utf16[utf16.find(L'X')] = L'\0';
    std::string bytes = "\xff\xfe";
    bytes.append(reinterpret_cast<const char*>(utf16.data()), utf16.size() * sizeof(wchar_t));
    CHECK_EQ(copied(".cfg", bytes), L"plain text on the first line\r\nthis second line holds a NUL:  and goes on a little\r\nthird line");
}

EVE_TEST(copy_text_is_refused_for_cut_documents_and_formats_without_text) {
    const std::string big(2 * eve::MiB + 4096, 'x');
    CHECK(refused(".json", "\"" + big + "\"").hr == HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE));
    CHECK(refused(".md", big).hr == HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE));
    CHECK(refused(".svg", R"(<svg xmlns="http://www.w3.org/2000/svg" width="8" height="8"/>)").hr == E_NOTIMPL);
}
