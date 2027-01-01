#include "t_rich_parse.h"
using namespace eve;
using namespace tests;
using namespace tests::richparse;
using namespace std::string_literals;

// HTML parser: tokenizer, tree repair, character references, encodings, limits and hostile input.
namespace {
using eve::rich::decodeEntities;
using eve::rich::kMaxDepth;
using eve::rich::kMaxNodes;

std::string repeat(std::string_view unit, size_t count) {
    std::string out;
    out.reserve(unit.size() * count);
    for (size_t i = 0; i < count; ++i) out += unit;
    return out;
}

std::string utf16(std::wstring_view text, bool bigEndian, bool bom) {
    std::string out;
    const auto put = [&](wchar_t unit) {
        const char high = static_cast<char>(unit >> 8);
        const char low = static_cast<char>(unit & 0xFF);
        out += bigEndian ? std::string{high, low} : std::string{low, high};
    };
    if (bom) put(0xFEFF);
    for (const wchar_t c : text) put(c);
    return out;
}

std::wstring text(std::string_view source) { return textOf(parseHtmlTree(source)); }

void expectBounded(std::string_view input) {
    const Tree tree = within(std::chrono::seconds(30), [&] { return parseHtmlTree(input); });
    const Shape shape = shapeOf(tree);
    CHECK(shape.valid);
    CHECK(shape.depth <= kMaxDepth + 1);
    CHECK(shape.nodes <= kMaxNodes);
}

constexpr std::string_view samplePage =
    "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\"><title>Sample &amp; test</title>\n"
    "<style>body { margin: 0 } p > a:hover { color: red }</style><script>var x = \"<b>\" + 1 < 2;</script></head>\n"
    "<body class=\"a b\"><h1 id=top>Title</h1><p>One <b>bold <i>both</b> italic</i> <a href=\"x?a=1&b=2\">link</a><br>\n"
    "<ul><li>a<li>b<ul><li>c</ul></ul><table border=1><caption>T</caption><tr><th>h<td>d<tr><td colspan=2>x</table>\n"
    "<pre>\n code &lt;here&gt;\n</pre><svg viewBox=\"0 0 4 4\"><g><path d=\"M0 0h4\"/></g></svg>"
    "<select><option>a<option selected>b</select>\n"
    "<textarea>t &amp; t</textarea><!-- comment --><img src=a.png alt=\"a\"><dl><dt>t<dd>d</dl></body></html>";
}

EVE_TEST(rich_parse_html_basic_structure) {
    CHECK(html("") == "");
    CHECK(html("plain text") == "plain text");
    CHECK(html("<p>Hello <b>world</b></p>") == "<p>Hello <b>world</b></p>");
    CHECK(html("<div><span>a</span> <em>b</em></div>") == "<div><span>a</span> <em>b</em></div>");
    CHECK(html("<DIV CLASS=\"A\" Id=b>X</DIV>") == "<div class=\"A\" id=\"b\">X</div>");
    CHECK(html("<p> a  b\n c </p>") == "<p> a  b\n c </p>");
    CHECK(html("<image src=a>") == "<img src=\"a\">");
}

EVE_TEST(rich_parse_html_attribute_syntax) {
    CHECK(html("<a href=x.html title='t \"q\"' data-n=1 disabled>") ==
          "<a href=\"x.html\" title=\"t &quot;q&quot;\" data-n=\"1\" disabled=\"\"></a>");
    CHECK(html("<a href=1 href=2 HREF=3>") == "<a href=\"1\"></a>");
    CHECK(html("<P CLASS=A>") == "<p class=\"A\"></p>");
    CHECK(html("<p a=1/>") == "<p a=\"1/\"></p>");
    CHECK(html("<br/><br /><hr/>") == "<br><br><hr>");
    CHECK(html("<p =x>") == "<p =x=\"\"></p>");
    CHECK(html("<a\nhref\n=\n\"x\"\n>") == "<a href=\"x\"></a>");
    CHECK(html("<a href=>") == "<a href=\"\"></a>");
    CHECK(html("<a href='x'title=\"y\">") == "<a href=\"x\" title=\"y\"></a>");
    CHECK(html("<a title=\"a&amp;b &lt; &#65;\">") == "<a title=\"a&amp;b &lt; A\"></a>");
    CHECK(html("<a title=a&amp;b>") == "<a title=\"a&amp;b\"></a>");
}

EVE_TEST(rich_parse_html_attribute_limits) {
    std::string many = "<p";
    for (int i = 0; i < 1000; ++i) many += " a" + std::to_string(i);
    const Tree tree = parseHtmlTree(many + ">");
    CHECK(tree.root->children.size() == 1);
    CHECK(tree.root->children[0]->attributes.size() == 128);
    CHECK(tree.root->children[0]->attributes[0].name == "a0");

    const Tree longValue = parseHtmlTree("<p title=\"" + std::string(100000, 'x') + "\">");
    CHECK(longValue.root->children[0]->attributes[0].value.size() == 64 * 1024);

    const Tree longName = parseHtmlTree("<" + std::string(500, 'x') + " " + std::string(500, 'y') + "=1>");
    CHECK(longName.root->children[0]->tag.size() == 64);
    CHECK(longName.root->children[0]->attributes[0].name.size() == 64);
}

EVE_TEST(rich_parse_html_implied_paragraphs_and_lists) {
    CHECK(html("<p>one<p>two<div>x</div>") == "<p>one</p><p>two</p><div>x</div>");
    CHECK(html("<p>a<ul><li>b</ul>") == "<p>a</p><ul><li>b</li></ul>");
    CHECK(html("<ul><li>a<li>b<ul><li>c</ul><li>d</ul>") ==
          "<ul><li>a</li><li>b<ul><li>c</li></ul></li><li>d</li></ul>");
    CHECK(html("<ol><li>a<p>b<li>c</ol>") == "<ol><li>a<p>b</p></li><li>c</li></ol>");
    CHECK(html("<dl><dt>a<dd>b<dt>c<dd>d</dl>") == "<dl><dt>a</dt><dd>b</dd><dt>c</dt><dd>d</dd></dl>");
    CHECK(html("<li>a<li>b") == "<li>a</li><li>b</li>");
    CHECK(html("<h1>a<h2>b</h2>") == "<h1>a</h1><h2>b</h2>");
    CHECK(html("<h1>a</h3>b") == "<h1>a</h1>b");
    CHECK(html("<a href=1>x<a href=2>y</a>") == "<a href=\"1\">x</a><a href=\"2\">y</a>");
    CHECK(html("<button>a<button>b</button>") == "<button>a</button><button>b</button>");
    CHECK(html("<select><option>a<option>b<optgroup label=g><option>c</select>") ==
          "<select><option>a</option><option>b</option><optgroup label=\"g\"><option>c</option></optgroup></select>");
    CHECK(html("<form><form><input></form></form>") == "<form><input></form>");
}

EVE_TEST(rich_parse_html_stray_and_unknown_tags) {
    CHECK(html("</div>x</p>") == "x<p></p>");
    CHECK(html("a</br>b") == "a<br>b");
    CHECK(html("<div/>a</div>") == "<div>a</div>");
    CHECK(html("<my-widget data-x=1>text</my-widget>") == "<my-widget data-x=\"1\">text</my-widget>");
    CHECK(html("<Foo:Bar>x</FOO:BAR>y") == "<foo:bar>x</foo:bar>y");
    CHECK(html("<span><b>x</span>y</b>") == "<span><b>x</b></span>y");
    CHECK(text("<b>bold <i>both</b> italic</i>") == L"bold both italic");
    CHECK(html("<div><td>x</td></div>") == "<div>x</div>");
}

EVE_TEST(rich_parse_html_tables_are_repaired) {
    CHECK(html("<table><tr><td>a<td>b<tr><td>c</table>") ==
          "<table><tbody><tr><td>a</td><td>b</td></tr><tr><td>c</td></tr></tbody></table>");
    CHECK(html("<table><caption>C</caption><colgroup><col><col></colgroup><thead><tr><th>h</th></tr></thead>"
               "<tbody><tr><td>1</td></tr></tbody><tfoot><tr><td>f</td></tr></tfoot></table>") ==
          "<table><caption>C</caption><colgroup><col><col></colgroup><thead><tr><th>h</th></tr></thead>"
          "<tbody><tr><td>1</td></tr></tbody><tfoot><tr><td>f</td></tr></tfoot></table>");
    CHECK(html("<table>\n <tr>\n  <td>x</td>\n </tr>\n</table>") ==
          "<table><tbody><tr><td>x</td></tr></tbody></table>");
    CHECK(html("<table><tr><td>a</td></tr><tbody><tr><td>b</td></tr></table>") ==
          "<table><tbody><tr><td>a</td></tr></tbody><tbody><tr><td>b</td></tr></tbody></table>");
    CHECK(html("<table><tr><td><table><tr><td>in</table></table>") ==
          "<table><tbody><tr><td><table><tbody><tr><td>in</td></tr></tbody></table></td></tr></tbody></table>");
    CHECK(html("<table><td>a<th>b</table>") == "<table><tbody><tr><td>a</td><th>b</th></tr></tbody></table>");
    CHECK(html("<table><tr><td>a<table><tr><td>b</table>c</table>") ==
          "<table><tbody><tr><td>a<table><tbody><tr><td>b</td></tr></tbody></table>c</td></tr></tbody></table>");
}

EVE_TEST(rich_parse_html_table_foster_parenting) {
    CHECK(html("<table>text<tr><td>x</td></tr></table>") ==
          "text<table><tbody><tr><td>x</td></tr></tbody></table>");
    CHECK(html("<table><div>x</div><tr><td>y</td></tr></table>") ==
          "<div>x</div><table><tbody><tr><td>y</td></tr></tbody></table>");
    CHECK(html("<table><tr>between<td>y</td></tr></table>") ==
          "between<table><tbody><tr><td>y</td></tr></tbody></table>");
    CHECK(html("<table><tr><td>y</td></tr><script>var a;</script></table>") ==
          "<table><tbody><tr><td>y</td></tr><script>var a;</script></tbody></table>");
}

EVE_TEST(rich_parse_html_raw_text_is_one_text_child) {
    const Tree tree = parseHtmlTree("<script>if (a < b && c > d) { write(\"</div>\"); }</script><p>x</p>");
    CHECK(tree.root->children.size() == 2);
    const Node& script = *tree.root->children[0];
    CHECK(script.tag == "script" && script.children.size() == 1);
    CHECK(script.children[0]->text == L"if (a < b && c > d) { write(\"</div>\"); }");
    CHECK(html("<style>p > a { }</style>") == "<style>p &gt; a { }</style>");
    CHECK(text("<SCRIPT>x</SCRIPT >y") == L"xy");
    CHECK(text("<script>a</scriptx>b</script>") == L"a</scriptx>b");
    CHECK(text("<script>a &amp; b</script>") == L"a &amp; b");
    CHECK(text("<script>unterminated <b>") == L"unterminated <b>");
    CHECK(html("<script></script>") == "<script></script>");
    CHECK(html("<head><script>var a;</script></head>") == "<head><script>var a;</script></head>");
    CHECK(html("<xmp><b>x</b></xmp>") == "<xmp>&lt;b&gt;x&lt;/b&gt;</xmp>");
    CHECK(html("<plaintext><b>x</b>") == "<plaintext>&lt;b&gt;x&lt;/b&gt;</plaintext>");
}

EVE_TEST(rich_parse_html_title_and_textarea) {
    const Tree tree = parseHtmlTree("<title> A &amp;\n B </title><title>second</title>");
    CHECK(tree.title == L"A & B");
    CHECK(tree.root->children[0]->children[0]->text == L" A &\n B ");
    CHECK(parseHtmlTree("<p>x</p>").title.empty());
    CHECK(text("<textarea>\n<b>x</b>&lt;</textarea>") == L"<b>x</b><");
    CHECK(html("<textarea>a<p>b</textarea>c") == "<textarea>a&lt;p&gt;b</textarea>c");
    CHECK(text("<pre>\nfoo</pre>") == L"foo");
    CHECK(text("<pre>\n\nfoo</pre>") == L"\nfoo");
    CHECK(text("<pre>foo\n</pre>") == L"foo\n");
}

EVE_TEST(rich_parse_html_comments_doctype_and_bogus_markup) {
    CHECK(html("<!DOCTYPE html><!-- c --><p>a<!-- x -->b<!--->c<!---->d<!-- --!>e</p>") == "<p>abcde</p>");
    CHECK(html("<p>a<!-- never closed") == "<p>a</p>");
    CHECK(html("<p>a<!-- x --y --> z</p>") == "<p>a z</p>");
    CHECK(html("<?xml version=\"1.0\"?><p>x</p>") == "<p>x</p>");
    CHECK(html("a<![CDATA[x]]>b") == "ab");
    CHECK(html("a</3>b</>c") == "abc");
    CHECK(html("<!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.0//EN\" \"x.dtd\"><p>x</p>") == "<p>x</p>");
    CHECK(html("<p>a</p><!>b") == "<p>a</p>b");
}

EVE_TEST(rich_parse_html_stray_less_than) {
    CHECK(html("a < b <3 c") == "a &lt; b &lt;3 c");
    CHECK(html("x<") == "x&lt;");
    CHECK(html("x</") == "x&lt;/");
    CHECK(html("<p>a</p><div") == "<p>a</p>");
    CHECK(html("<p>a</p><div class=\"x") == "<p>a</p>");
    CHECK(html("<p>a</p><div class=x") == "<p>a</p>");
    CHECK(html("1 <- 2 <= 3 <<4") == "1 &lt;- 2 &lt;= 3 &lt;&lt;4");
    CHECK(html("<table><tr><td>a</td></tr> < </table>") == " &lt; <table><tbody><tr><td>a</td></tr></tbody></table>");
}

EVE_TEST(rich_parse_html_character_references_in_text) {
    CHECK(text("&amp; &lt; &gt; &quot; &apos; &nbsp;|&copy; &eacute; &euro; &hellip; &mdash; &rarr; &trade;") ==
          L"& < > \" ' \u00a0|\u00a9 \u00e9 \u20ac \u2026 \u2014 \u2192 \u2122");
    CHECK(text("&#169;&#xA9;&#XA9;&#x1F600;&#128512;") == L"\u00a9\u00a9\u00a9\U0001F600\U0001F600");
    CHECK(text("&#0;&#x110000;&#xD800;&#xDFFF;") == L"\uFFFD\uFFFD\uFFFD\uFFFD");
    CHECK(text("&#150;&#x80;&#x9f;") == L"\u2013\u20ac\u0178");
    CHECK(text("&copy 2020") == L"\u00a9 2020");
    CHECK(text("&ampfoo") == L"&foo");
    CHECK(text("&notit; &notin;") == L"\u00acit; \u2209");
    CHECK(text("&foo; &#; &#x; & &&amp; AT&T") == L"&foo; &#; &#x; & && AT&T");
    CHECK(text("x&amp") == L"x&");
    CHECK(text("&lt;p&gt;") == L"<p>");
}

EVE_TEST(rich_parse_html_character_references_in_attributes) {
    const Tree tree = parseHtmlTree("<a href=\"?a=1&copy=2&amp;b=3&notit;\" title=\"&copy;\" alt=\"&copy\" id=\"&copy2\">");
    const Node& a = *tree.root->children[0];
    CHECK(*a.attribute("href") == L"?a=1&copy=2&b=3&notit;");
    CHECK(*a.attribute("title") == L"\u00a9");
    CHECK(*a.attribute("alt") == L"\u00a9");
    CHECK(*a.attribute("id") == L"&copy2");
}

EVE_TEST(rich_parse_html_decode_entities_api) {
    CHECK(decodeEntities(L"a &amp; b &lt;c&gt; &#65;&#x42; &bogus; &") == L"a & b <c> AB &bogus; &");
    CHECK(decodeEntities(L"").empty());
    CHECK(decodeEntities(L"no references") == L"no references");
    CHECK(decodeEntities(L"&#x1F600;") == L"\U0001F600");
    CHECK(decodeEntities(std::wstring(100000, L'&')) == std::wstring(100000, L'&'));
}

EVE_TEST(rich_parse_html_svg_and_foreign_content) {
    CHECK(html("<svg viewBox=\"0 0 10 10\"><path d=\"M0 0L5 5\"/><circle r=1></circle><g><rect width=2 /></g></svg><p>after</p>") ==
          "<svg viewbox=\"0 0 10 10\"><path d=\"M0 0L5 5\"></path><circle r=\"1\"></circle><g><rect width=\"2\"></rect></g></svg>"
          "<p>after</p>");
    CHECK(html("<svg><p>x</p></svg>") == "<svg></svg><p>x</p>");
    CHECK(html("<svg><title>T</title></svg>") == "<svg><title>T</title></svg>");
    CHECK(parseHtmlTree("<svg><title>T</title></svg>").title.empty());
    CHECK(html("<svg><style><![CDATA[a{}]]></style></svg>") == "<svg><style>a{}</style></svg>");
    CHECK(html("<svg><foreignObject><p>x<p>y</foreignObject></svg>") ==
          "<svg><foreignobject><p>x</p><p>y</p></foreignobject></svg>");
    CHECK(html("<math><mi>x</mi><mo>+</mo></math>") == "<math><mi>x</mi><mo>+</mo></math>");
}

EVE_TEST(rich_parse_html_document_skeleton) {
    const Tree tree = parseHtmlTree(
        "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n  <meta charset=\"utf-8\">\n  <title>Doc</title>\n</head>\n"
        "<body>\n  <h1>Hi</h1>\n</body>\n</html>\n");
    CHECK(tree.title == L"Doc");
    CHECK(toHtml(tree) == "<html lang=\"en\"><head><meta charset=\"utf-8\"><title>Doc</title></head>"
                          "<body>\n  <h1>Hi</h1>\n\n\n</body></html>");
    CHECK(html("<html><head><title>T</title><link rel=stylesheet href=a.css><style>p{}</style></head>"
               "<body class=x>Hi</body></html>") ==
          "<html><head><title>T</title><link rel=\"stylesheet\" href=\"a.css\"><style>p{}</style></head>"
          "<body class=\"x\">Hi</body></html>");
    CHECK(html("<head><title>T</title><p>x</p>") == "<head><title>T</title></head><p>x</p>");
    CHECK(html("<html><head></head>text") == "<html><head></head>text</html>");
    CHECK(html("<html><body a=1><body b=2>x</body></html>") == "<html><body a=\"1\">x</body></html>");
}

EVE_TEST(rich_parse_html_utf8_and_utf16_input) {
    CHECK(utf8(text("\xEF\xBB\xBF<p>caf\xC3\xA9</p>")) == "caf\xC3\xA9");
    CHECK(utf8(text("<p>caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80</p>")) == "caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80");
    const std::wstring page = L"<p>caf\u00e9 \u20ac \U0001F600</p>";
    for (const bool bigEndian : {false, true}) {
        for (const bool bom : {false, true}) {
            const Tree tree = parseHtmlTree(utf16(page, bigEndian, bom));
            CHECK(textOf(tree) == L"caf\u00e9 \u20ac \U0001F600");
            CHECK(toHtml(tree).starts_with("<p>"));
        }
    }
    CHECK(text("\xFF\xFE<\0p\0>\0x\0"s) == L"x");
}

EVE_TEST(rich_parse_html_declared_encodings) {
    CHECK(text("<meta charset=windows-1252><p>caf\xE9 \x80 \x93q\x94</p>") == L"caf\u00e9 \u20ac \u201cq\u201d");
    CHECK(text("<meta http-equiv=\"Content-Type\" content=\"text/html; charset=ISO-8859-1\"><p>\xE9</p>") == L"\u00e9");
    CHECK(text("<META CHARSET=\"Latin1\"><p>\xE9</p>") == L"\u00e9");
    CHECK(text("<meta charset=koi8-r><p>\xC1\xC2</p>") == L"\u0430\u0431");
    CHECK(text("<meta charset=shift_jis><p>\x82\xA0</p>") == L"\u3042");
    CHECK(text("<meta charset=gbk><p>\xC4\xE3</p>") == L"\u4F60");
    CHECK(text("<meta charset=iso-8859-2><p>\xB1</p>") == L"\u0105");
    CHECK(text("<meta charset=utf-8><p>a\xE9" "b</p>") == L"a\uFFFD" L"b");
    CHECK(text("<meta charset=\"utf-16\"><p>\xC3\xA9</p>") == L"\u00e9");
    CHECK(text("<meta charset=foo><p>\xC3\xA9</p>") == L"\u00e9");
    CHECK(text("<!-- <meta charset=windows-1252> --><p>\xC3\xA9</p>") == L"\u00e9");
    CHECK(text("<p>caf\xE9</p>") == L"caf\u00e9");
    CHECK(text("<p>caf\xE9 \x93x\x94</p>") == L"caf\u00e9 \u201cx\u201d");
}

EVE_TEST(rich_parse_html_input_is_normalized) {
    CHECK(text("<pre>a\r\nb\rc\n</pre>") == L"a\nb\nc\n");
    CHECK(text("<p>a\0b</p>"s) == L"a\uFFFD" L"b");
    for (const char* source : {"<meta charset=utf-8><p>\xED\xA0\x80</p>", "<p>\xED\xA0\x80 \xF4\x90\x80\x80</p>",
                               "<p>\xF0\x9F</p>", "<meta charset=utf-8><p>\xF0\x9F\x98</p>"}) {
        const Tree tree = parseHtmlTree(source);
        CHECK(shapeOf(tree).valid);
    }
}

EVE_TEST(rich_parse_html_limit_input_size) {
    CHECK(!parseHtmlTree(std::string(1024, 'a')).truncated);
    const Tree huge = parseHtmlTree(std::string(3 * 1024 * 1024, 'a'));
    CHECK(huge.truncated);
    CHECK(textOf(huge).size() == 2 * 1024 * 1024);

    // Multi-byte text cut by the input limit must not leave a broken character behind.
    std::string cut(2 * 1024 * 1024 - 1, 'a');
    cut += "\xC3\xA9 tail";
    const Tree cutTree = parseHtmlTree(cut);
    CHECK(cutTree.truncated && shapeOf(cutTree).valid);
    CHECK(textOf(cutTree).size() == 2 * 1024 * 1024 - 1);
}

EVE_TEST(rich_parse_html_limit_text_node_size) {
    // Text is split at 1 MiB, never inside a surrogate pair; script and style stay in one node.
    const Tree plain = parseHtmlTree(std::string(3 * 1024 * 1024 / 2, 'a'));
    CHECK(plain.root->children.size() == 2);
    CHECK(plain.root->children[0]->text.size() == 1024 * 1024);
    CHECK(plain.root->children[1]->text.size() == 512 * 1024);
    const Tree pair = parseHtmlTree(std::string(1024 * 1024 - 1, 'a') + "\xF0\x9F\x98\x80" "b");
    CHECK(pair.root->children.size() == 2);
    CHECK(pair.root->children[0]->text.size() == 1024 * 1024 - 1);
    CHECK(pair.root->children[1]->text == (std::wstring{wchar_t(0xD83D), wchar_t(0xDE00), L'b'}));
    const Tree script = parseHtmlTree("<script>" + std::string(1536 * 1024, 'x') + "</script><p>y</p>");
    CHECK(script.root->children.size() == 2 && script.root->children[0]->children.size() == 1);
    CHECK(script.root->children[0]->children[0]->text.size() == 1536 * 1024);
}

EVE_TEST(rich_parse_html_limit_depth) {
    const Tree deep = within(std::chrono::seconds(30), [] { return parseHtmlTree(repeat("<div>", 20000)); });
    const Shape shape = shapeOf(deep);
    CHECK(shape.valid && shape.depth <= kMaxDepth + 1);
    CHECK(shape.nodes == 20000);
    CHECK(!deep.truncated);
}

EVE_TEST(rich_parse_html_limit_nodes) {
    const Tree many = within(std::chrono::seconds(30), [] { return parseHtmlTree(repeat("<br>", kMaxNodes + 10000)); });
    const Shape shape = shapeOf(many);
    CHECK(many.truncated && shape.nodes == kMaxNodes);
    CHECK(shape.valid);
}

EVE_TEST(rich_parse_html_hostile_input_is_bounded) {
    expectBounded(repeat("<div>", 20000));
    expectBounded(repeat("<b>", 20000));
    expectBounded(repeat("<p>", 20000));
    expectBounded(repeat("<table>", 10000));
    expectBounded(repeat("<table><tr><td>", 6000));
    expectBounded(repeat("<tr>", 10000));
    expectBounded(repeat("<td>", 10000));
    expectBounded(repeat("<li>", 10000));
    expectBounded(repeat("<ul><li>", 8000));
    expectBounded(repeat("<svg>", 10000));
    expectBounded(repeat("<select><option>", 6000));
    expectBounded(repeat("<a b='", 100000));
    expectBounded(repeat("<!--", 200000));
    expectBounded(repeat("<script>", 100000));
    expectBounded(repeat("<![CDATA[", 100000));
    expectBounded(repeat("&#", 500000));
    expectBounded(repeat("&", 1000000));
    expectBounded(repeat("&amp", 200000));
    expectBounded(repeat("&#128512;", 100000));
    expectBounded(repeat("<", 1000000));
    expectBounded(repeat("</", 500000));
    expectBounded(repeat("<a", 400000));
    expectBounded(repeat("a<!---->", 200000));
    expectBounded(repeat("<p><b><i>", 8000));
    expectBounded("<a " + repeat("x ", 500000) + ">");
    expectBounded("<textarea>" + repeat("</textare", 200000));
    expectBounded("<script>" + repeat("</scrip", 200000));
    expectBounded("<p title=\"" + std::string(1500000, 'x') + "\">");
    expectBounded(repeat("<form>", 10000));
    expectBounded(repeat("<option>", 10000));
    expectBounded(repeat("<h1>", 10000));
    expectBounded(repeat("<button>", 10000));
    expectBounded(repeat("<ruby><rt>", 6000));
    expectBounded(repeat("<table><caption><table><colgroup><col></colgroup>", 3000));
}

EVE_TEST(rich_parse_html_fuzz_tag_soup) {
    static constexpr std::string_view pieces[] = {
        "<", ">", "</", "/>", "<!--", "-->", "--!>", "<![CDATA[", "]]>", "&", "&amp;", "&#", "&#x", ";", "\"", "'", "=",
        " ", "\n", "div", "p", "table", "tr", "td", "th", "li", "ul", "ol", "dl", "dt", "dd", "a", "b", "i", "em", "svg",
        "math", "script", "style", "title", "textarea", "pre", "select", "option", "optgroup", "form", "h1", "h3", "br",
        "img", "head", "body", "html", "tbody", "thead", "caption", "colgroup", "col", "template", "plaintext", "xmp",
        "button", "nobr", "ruby", "rt", "foreignObject", "desc", "font", "!", "?", "x", "href", "class", "text ", "\xC3\xA9"};
    std::mt19937 rng(20240607);
    for (int round = 0; round < 1500; ++round) {
        std::string input;
        for (size_t i = 1 + rng() % 150; i > 0; --i) input += pieces[rng() % std::size(pieces)];
        const Tree tree = parseHtmlTree(input);
        const Shape shape = shapeOf(tree);
        CHECK(shape.valid && shape.depth <= kMaxDepth + 1);
    }
}

EVE_TEST(rich_parse_html_fuzz_random_bytes) {
    std::mt19937 rng(7);
    static constexpr std::string_view prefixes[] = {"", "\xEF\xBB\xBF", "\xFF\xFE", "\xFE\xFF", "<meta charset=shift_jis>",
                                                    "<meta charset=gb18030>", "<meta charset=iso-2022-jp>",
                                                    "<meta charset=hz-gb-2312>"};
    for (int round = 0; round < 600; ++round) {
        std::string input(prefixes[round % std::size(prefixes)]);
        if (round % 9 == 8) input.assign("<\0p\0>\0", 6);
        const size_t length = rng() % 3000;
        for (size_t i = 0; i < length; ++i) input += static_cast<char>(rng());
        const Tree tree = parseHtmlTree(input);
        CHECK(shapeOf(tree).valid);
    }
}

EVE_TEST(rich_parse_html_fuzz_mutated_documents) {
    const std::string utf16Page = utf16(std::wstring(samplePage.begin(), samplePage.end()), false, true);
    const std::string samples[] = {std::string(samplePage), utf16Page};
    std::mt19937 rng(99);
    for (const std::string& sample : samples) {
        for (int round = 0; round < 400; ++round) {
            std::string input = sample;
            switch (round % 4) {
            case 0: input.resize(rng() % input.size() + 1); break;
            case 1: for (auto k = 1 + rng() % 8; k--;) input[rng() % input.size()] = static_cast<char>(rng()); break;
            case 2: {
                const size_t from = rng() % input.size();
                input.insert(rng() % input.size(), input.substr(from, rng() % 200));
                break;
            }
            default: input.erase(rng() % input.size(), rng() % 40); break;
            }
            const Tree tree = parseHtmlTree(input);
            const Shape shape = shapeOf(tree);
            CHECK(shape.valid && shape.depth <= kMaxDepth + 1);
        }
    }
}

EVE_TEST(rich_parse_html_sample_page) {
    const Tree tree = parseHtmlTree(samplePage);
    CHECK(tree.title == L"Sample & test");
    CHECK(!tree.truncated);
    const std::string out = toHtml(tree);
    CHECK(out.find("<h1 id=\"top\">Title</h1>") != std::string::npos);
    CHECK(out.find("<ul><li>a</li><li>b<ul><li>c</li></ul></li></ul>") != std::string::npos);
    CHECK(out.find("<table border=\"1\"><caption>T</caption><tbody><tr><th>h</th><td>d</td></tr><tr><td colspan=\"2\">x</td></tr></tbody></table>") != std::string::npos);
    CHECK(out.find("<pre> code &lt;here&gt;\n</pre>") != std::string::npos);
    CHECK(out.find("<a href=\"x?a=1&amp;b=2\">link</a>") != std::string::npos);
    CHECK(out.find("<select><option>a</option><option selected=\"\">b</option></select>") != std::string::npos);
    CHECK(out.find("<dl><dt>t</dt><dd>d</dd></dl>") != std::string::npos);
}
