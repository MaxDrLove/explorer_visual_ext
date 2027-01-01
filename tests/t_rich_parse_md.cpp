#include "t_rich_parse.h"

#include <random>
using namespace eve;
using namespace tests;
using namespace tests::richparse;
using namespace std::string_literals;

using eve::rich::kMaxDepth;
using eve::rich::kMaxNodes;

namespace {
std::string repeat(std::string_view piece, size_t count) {
    std::string out;
    out.reserve(piece.size() * count);
    for (size_t i = 0; i < count; ++i) out += piece;
    return out;
}

// Expected HTML is written with single quotes for attribute values, which keeps the literals readable.
void expectMd(std::string_view source, std::string_view expected) {
    std::string want(expected);
    std::ranges::replace(want, '\'', '"');
    const std::string actual = md(source);
    if (actual != want)
        throw std::runtime_error(std::format("markdown:\n{}\nexpected:\n{}\nactual:\n{}", source, want, actual));
}

std::string titleOf(std::string_view source) { return utf8(parseMarkdownTree(source).title); }

void expectBounded(std::string_view input) {
    const Tree tree = within(std::chrono::seconds(30), [&] { return parseMarkdownTree(input); });
    const Shape shape = shapeOf(tree);
    CHECK(shape.valid);
    CHECK(shape.depth <= kMaxDepth + 1);
    CHECK(shape.nodes <= kMaxNodes);
}

constexpr std::string_view sampleReadme =
    "---\ntitle: Sample Project\n---\n\n"
    "<p align=\"center\">\n  <img src=\"logo.png\" width=\"120\">\n</p>\n\n"
    "<div align=\"center\">\n\n# Sample *Project*\n\n[![Build](https://ci.example/badge.svg)](https://ci.example) "
    "[![License](https://img.example/l.svg)](LICENSE)\n\n</div>\n\n"
    "## Install\n\n```sh\nnpm install sample\n```\n\n"
    "## Features\n\n- Fast <kbd>Ctrl</kbd>+<kbd>C</kbd>\n- [x] Tables\n- [ ] Plugins\n  1. first\n  2. second\n\n"
    "| Option | Default | Meaning |\n|:-------|:-------:|--------:|\n| `a` | 1 | one \\| two |\n| `b` | 2 | ~~old~~ |\n\n"
    "<details>\n<summary>More</summary>\n\nHidden **content** with a link to www.example.com/docs.\n\n</details>\n\n"
    "> **Note**\n> Lazy\ncontinuation.\n\n"
    "## Install\n\nSee [the docs][docs] or <https://example.com>.\n\n[docs]: https://example.com/docs \"Docs\"\n";
}

EVE_TEST(rich_parse_md_blocks) {
    expectMd("# Hello *world*", "<h1 id='hello-world'>Hello <em>world</em></h1>");
    expectMd("Setext\n======\n\nSub\n---", "<h1 id='setext'>Setext</h1><h2 id='sub'>Sub</h2>");
    expectMd("foo\n---\n\nbar\n***", "<h2 id='foo'>foo</h2><p>bar</p><hr>");
    expectMd("#hashtag\n\n####### seven\n\n\\# escaped", "<p>#hashtag</p><p>####### seven</p><p># escaped</p>");
    expectMd("Para one\ncontinues here  \nhard break\\\nbackslash break",
             "<p>Para one\ncontinues here<br>hard break<br>backslash break</p>");
    expectMd("trailing spaces  \n\nend  ", "<p>trailing spaces</p><p>end</p>");
    expectMd("***\n___\n- - -", "<hr><hr><hr>");
    expectMd("> quote\n> more\nlazy", "<blockquote><p>quote\nmore\nlazy</p></blockquote>");
    expectMd("> a\n>\n> b\n\n>c", "<blockquote><p>a</p><p>b</p></blockquote><blockquote><p>c</p></blockquote>");
    expectMd("> - l1\n> - l2", "<blockquote><ul><li>l1</li><li>l2</li></ul></blockquote>");
    expectMd("    code block\n    more", "<pre><code>code block\nmore</code></pre>");
    expectMd("    a\n\n\n    b\n\n\n", "<pre><code>a\n\n\nb</code></pre>");
    expectMd("```rust title\nfn main() {}\n```", "<pre><code class='language-rust'>fn main() {}</code></pre>");
    expectMd("~~~python extra\nprint(1)\n~~~", "<pre><code class='language-python'>print(1)</code></pre>");
    expectMd("````\n```\n````", "<pre><code>```</code></pre>");
    expectMd("```\nunclosed\n\nstill", "<pre><code>unclosed\n\nstill</code></pre>");
    expectMd("```\n```", "<pre><code></code></pre>");
    expectMd("* a\n* b\n  * nested\n* c", "<ul><li>a</li><li>b<ul><li>nested</li></ul></li><li>c</li></ul>");
    expectMd("1. one\n2. two\n\n3. three", "<ol><li><p>one</p></li><li><p>two</p></li><li><p>three</p></li></ol>");
    expectMd("- a\n  - b\n\n  - c\n- d", "<ul><li>a<ul><li><p>b</p></li><li><p>c</p></li></ul></li><li>d</li></ul>");
    expectMd("3. a\n4. b", "<ol start='3'><li>a</li><li>b</li></ol>");
    expectMd("-\ta\n-\tb", "<ul><li>a</li><li>b</li></ul>");
    expectMd("foo\n- bar", "<p>foo</p><ul><li>bar</li></ul>");
    expectMd("foo\n2. baz", "<p>foo\n2. baz</p>");
    expectMd("* a\n+ b\n- c", "<ul><li>a</li></ul><ul><li>b</li></ul><ul><li>c</li></ul>");
    expectMd("- a\n\n      code in item\n\n- b",
             "<ul><li><p>a</p><pre><code>code in item</code></pre></li><li><p>b</p></li></ul>");
    expectMd("- ```\n  in item\n  ```\n- next", "<ul><li><pre><code>in item</code></pre></li><li>next</li></ul>");
    expectMd("", "");
    expectMd("\n\n  \n", "");
}

EVE_TEST(rich_parse_md_inlines) {
    expectMd("*a*a*a* and **a**b and _a_b_ and *foo**bar*",
             "<p><em>a</em>a<em>a</em> and <strong>a</strong>b and <em>a_b</em> and <em>foo**bar</em></p>");
    expectMd("snake_case_word *a **b** c* ***a*** **a *b***",
             "<p>snake_case_word <em>a <strong>b</strong> c</em> <em><strong>a</strong></em> "
             "<strong>a <em>b</em></strong></p>");
    expectMd("`a` `` a ` b `` `x\ny` `unclosed", "<p><code>a</code> <code>a ` b</code> <code>x y</code> `unclosed</p>");
    expectMd("\\*not em\\* \\\\ \\# &#35; &#x41; &copy; &bogus; &#0;",
             "<p>*not em* \\ # # A \xC2\xA9 &amp;bogus; \xEF\xBF\xBD</p>");
    expectMd("[a](<b c>) [a](b \"t\") [a](b 't') [a](b (t)) [a]( b ) [a]() [a](<>) [a](b \"x \\\" y\")",
             "<p><a href='b c'>a</a> <a href='b' title='t'>a</a> <a href='b' title='t'>a</a> "
             "<a href='b' title='t'>a</a> <a href='b'>a</a> <a href=''>a</a> <a href=''>a</a> "
             "<a href='b' title='x &quot; y'>a</a></p>");
    expectMd("[A]: <b c> 'title'\n[a] [A] [a][] [x][a] [x][]",
             "<p><a href='b c' title='title'>a</a> <a href='b c' title='title'>A</a> <a href='b c' title='title'>a</a> "
             "<a href='b c' title='title'>x</a> [x][]</p>");
    expectMd("[a [b] c](d) [*e*](f) *[g](h)* ![i *j*](k) [![img](i)](link)",
             "<p><a href='d'>a [b] c</a> <a href='f'><em>e</em></a> <em><a href='h'>g</a></em> "
             "<img src='k' alt='i j'> <a href='link'><img src='i' alt='img'></a></p>");
    expectMd("[link](http://x.com \"title\") and ![img](a.png 'alt t') <b>raw</b> `code` **strong** _em_ ~~del~~",
             "<p><a href='http://x.com' title='title'>link</a> and <img src='a.png' alt='img' title='alt t'> "
             "<b>raw</b> <code>code</code> <strong>strong</strong> <em>em</em> <del>del</del></p>");
    expectMd("<https://x.y> <mailto:a@b.c> <a@b.c>",
             "<p><a href='https://x.y'>https://x.y</a> <a href='mailto:a@b.c'>mailto:a@b.c</a> "
             "<a href='mailto:a@b.c'>a@b.c</a></p>");
    expectMd("~~a~~ ~a~ ~~~a~~~ ~~a b~~c", "<p><del>a</del> <del>a</del> ~~~a~~~ <del>a b</del>c</p>");
    expectMd("[^1] :smile: [ ] [x]", "<p>[^1] :smile: [ ] [x]</p>");
    expectMd("line<br>break<br/>again", "<p>line<br>break<br>again</p>");
    expectMd("<kbd>Ctrl</kbd>+<kbd>C</kbd> x<sup>2</sup> <a name=\"anchor\"></a>",
             "<p><kbd>Ctrl</kbd>+<kbd>C</kbd> x<sup>2</sup> <a name='anchor'></a></p>");
}

EVE_TEST(rich_parse_md_extended_autolinks) {
    expectMd("www.a.com https://a.com/b?c=d&e=f http://a.com). a@b.com. (https://a.com) https://a.com/(b) www.a.com/x_y_",
             "<p><a href='http://www.a.com'>www.a.com</a> <a href='https://a.com/b?c=d&amp;e=f'>https://a.com/b?c=d&amp;e=f</a> "
             "<a href='http://a.com'>http://a.com</a>). <a href='mailto:a@b.com'>a@b.com</a>. "
             "(<a href='https://a.com'>https://a.com</a>) <a href='https://a.com/(b)'>https://a.com/(b)</a> "
             "<a href='http://www.a.com/x_y'>www.a.com/x_y</a>_</p>");
}

EVE_TEST(rich_parse_md_tables) {
    const std::string simple = "<table><thead><tr><th>a</th><th>b</th></tr></thead><tbody><tr><td>1</td><td>2</td></tr>"
                               "</tbody></table>";
    expectMd("| a | b |\n|---|---|\n| 1 | 2 |", simple);
    expectMd("a | b\n--|--\n1 | 2", simple);
    expectMd("text\n| a | b |\n|---|---|\n| 1 | 2 |", "<p>text</p>" + simple);
    expectMd("> | a | b |\n> |---|---|\n> | 1 | 2 |", "<blockquote>" + simple + "</blockquote>");
    expectMd("- | a | b |\n  |---|---|\n  | 1 | 2 |", "<ul><li>" + simple + "</li></ul>");
    expectMd("| a \\| b | c |\n|---|---|\n| x \\| y | z |",
             "<table><thead><tr><th>a | b</th><th>c</th></tr></thead><tbody><tr><td>x | y</td><td>z</td></tr></tbody></table>");
    expectMd("| l | c | r |\n|:--|:-:|--:|\n| 1 | 2 | 3 | 4 |\n| 5 |",
             "<table><thead><tr><th align='left'>l</th><th align='center'>c</th><th align='right'>r</th></tr></thead>"
             "<tbody><tr><td align='left'>1</td><td align='center'>2</td><td align='right'>3</td></tr>"
             "<tr><td align='left'>5</td><td align='center'></td><td align='right'></td></tr></tbody></table>");
    expectMd("| a | b |\n|---|", "<p>| a | b |\n|---|</p>");
    expectMd("| a |\n|---|\n| 1 |\nnot a row?\n\nafter",
             "<table><thead><tr><th>a</th></tr></thead><tbody><tr><td>1</td></tr><tr><td>not a row?</td></tr></tbody></table>"
             "<p>after</p>");
    expectMd("| **bold** | [l](u) | `c` |\n|---|---|---|\n| ~~s~~ | *e* | &amp; |",
             "<table><thead><tr><th><strong>bold</strong></th><th><a href='u'>l</a></th><th><code>c</code></th></tr></thead>"
             "<tbody><tr><td><del>s</del></td><td><em>e</em></td><td>&amp;</td></tr></tbody></table>");
}

EVE_TEST(rich_parse_md_task_lists) {
    expectMd("- [ ] a\n- [X] b\n- [ ]\n- [ ]c",
             "<ul><li class='task-list-item'><input type='checkbox' disabled=''>a</li>"
             "<li class='task-list-item'><input type='checkbox' checked='' disabled=''>b</li><li>[ ]</li><li>[ ]c</li></ul>");
    expectMd("- [ ] a\n\n- [x] b\n\n  para",
             "<ul><li class='task-list-item'><input type='checkbox' disabled=''><p>a</p></li>"
             "<li class='task-list-item'><input type='checkbox' checked='' disabled=''><p>b</p><p>para</p></li></ul>");
    expectMd("1. [x] ordered\n2. [ ] second\n   - [x] nested",
             "<ol><li class='task-list-item'><input type='checkbox' checked='' disabled=''>ordered</li>"
             "<li class='task-list-item'><input type='checkbox' disabled=''>second<ul>"
             "<li class='task-list-item'><input type='checkbox' checked='' disabled=''>nested</li></ul></li></ol>");
}

EVE_TEST(rich_parse_md_html_blocks) {
    expectMd("<details><summary>Click</summary>\n\nMarkdown *inside*\n\n</details>\n\nafter",
             "<details><summary>Click</summary><p>Markdown <em>inside</em></p></details><p>after</p>");
    expectMd("<div>\n<p>inner *not em*</p>\n</div>\n\n*em*", "<div>\n<p>inner *not em*</p>\n</div><p><em>em</em></p>");
    expectMd("<script>alert(1)</script>\n\n<style>p{color:red}</style>\n\ntext",
             "<script>alert(1)</script><style>p{color:red}</style><p>text</p>");
    expectMd("<!-- comment -->\n\ntext", "<p>text</p>");
    expectMd("<div align=\"center\">\n\n# Title\n\n</div>", "<div align='center'><h1 id='title'>Title</h1></div>");

    const Tree tree = parseMarkdownTree(sampleReadme);
    const std::string out = toHtml(tree);
    CHECK(utf8(tree.title) == "Sample Project");
    CHECK(out.find("<div align=\"center\"><h1 id=\"sample-project\">Sample <em>Project</em></h1><p><a href=\"https://ci.example\">") !=
          std::string::npos);
    CHECK(out.find("<pre><code class=\"language-sh\">npm install sample</code></pre>") != std::string::npos);
    CHECK(out.find("<li class=\"task-list-item\"><input type=\"checkbox\" checked=\"\" disabled=\"\">Tables</li>") !=
          std::string::npos);
    CHECK(out.find("<th align=\"left\">Option</th>") != std::string::npos);
    CHECK(out.find("<td align=\"right\">one | two</td>") != std::string::npos);
    CHECK(out.find("<details>\n<summary>More</summary><p>Hidden <strong>content</strong> with a link to "
                   "<a href=\"http://www.example.com/docs\">www.example.com/docs</a>.</p></details>") != std::string::npos);
    CHECK(out.find("<blockquote><p><strong>Note</strong>\nLazy\ncontinuation.</p></blockquote>") != std::string::npos);
    CHECK(out.find("<h2 id=\"install\">Install</h2>") != std::string::npos);
    CHECK(out.find("<h2 id=\"install-1\">Install</h2>") != std::string::npos);
    CHECK(out.find("<a href=\"https://example.com/docs\" title=\"Docs\">the docs</a>") != std::string::npos);
    CHECK(shapeOf(tree).valid && !tree.truncated);
}

EVE_TEST(rich_parse_md_front_matter_titles_and_ids) {
    expectMd("---\ntitle: \"Quoted Title\"\ntags: [a]\n---\ntext",
             "<pre><code class='language-yaml'>title: \"Quoted Title\"\ntags: [a]</code></pre><p>text</p>");
    CHECK(titleOf("---\ntitle: \"Quoted Title\"\ntags: [a]\n---\n# Heading") == "Quoted Title");
    CHECK(titleOf("---\r\ntitle: CRLF\r\n...\r\n# H") == "CRLF");
    CHECK(titleOf("---\ntitle: |\n  multi\n---\n# Head") == "Head");
    expectMd("---\n---\ntext", "<hr><hr><p>text</p>");
    expectMd("---\nfoo\n---\ntext", "<hr><h2 id='foo'>foo</h2><p>text</p>");
    expectMd("---\ntitle: T\nno close", "<hr><p>title: T\nno close</p>");
    expectMd("x\n---\ntitle: T\n---", "<h2 id='x'>x</h2><h2 id='title-t'>title: T</h2>");

    expectMd("\xEF\xBB\xBF"
             "# BOM heading",
             "<h1 id='bom-heading'>BOM heading</h1>");
    CHECK(titleOf("\xEF\xBB\xBF"
                  "# BOM heading") == "BOM heading");

    CHECK(titleOf("## Only h2\n\ntext\n\n# Later h1") == "Later h1");
    CHECK(titleOf("## Only h2\n\ntext") == "Only h2");
    CHECK(titleOf("# ![img](a.png)\n\n## Real Title") == "Real Title");
    CHECK(titleOf("#\n# 1. Intro") == "1. Intro");
    CHECK(titleOf("just text") == "");
    CHECK(titleOf("<h1>From HTML</h1>\n\ntext") == "From HTML");

    expectMd("# A\n# A\n# A\n## A-1",
             "<h1 id='a'>A</h1><h1 id='a-1'>A</h1><h1 id='a-2'>A</h1><h2 id='a-1-1'>A-1</h2>");
    expectMd("# Hello, World!\n## \xC2\xBFQu\xC3\xA9 tal?\n### \xC3\x9Cn\xC3\xAF" "code \xC3\x91" "ame\n#### Emoji \xF0\x9F\x98\x80 here\n"
             "##### a_b *c* `d`\n###### [link](url) text",
             "<h1 id='hello-world'>Hello, World!</h1><h2 id='qu\xC3\xA9-tal'>\xC2\xBFQu\xC3\xA9 tal?</h2>"
             "<h3 id='\xC3\xBCn\xC3\xAF" "code-\xC3\xB1" "ame'>\xC3\x9Cn\xC3\xAF" "code \xC3\x91" "ame</h3>"
             "<h4 id='emoji--here'>Emoji \xF0\x9F\x98\x80 here</h4>"
             "<h5 id='a_b-c-d'>a_b <em>c</em> <code>d</code></h5><h6 id='link-text'><a href='url'>link</a> text</h6>");
    expectMd("#\n# 1. Intro\n#   spaced   out   \n# trailing ###",
             "<h1></h1><h1 id='1-intro'>1. Intro</h1><h1 id='spaced---out'>spaced   out</h1><h1 id='trailing'>trailing</h1>");
}

EVE_TEST(rich_parse_md_limit_input_size) {
    CHECK(!parseMarkdownTree(std::string(1024, 'a')).truncated);
    const Tree huge = parseMarkdownTree(std::string(3 * 1024 * 1024, 'a'));
    CHECK(huge.truncated);
    CHECK(shapeOf(huge).valid);
    CHECK(textOf(huge).size() <= 2 * 1024 * 1024);
}

EVE_TEST(rich_parse_md_limit_nodes_blocks_and_depth) {
    const Tree headings = parseMarkdownTree(repeat("# a\n", 260000));
    CHECK(headings.truncated);
    const Shape headingShape = shapeOf(headings);
    CHECK(headingShape.valid && headingShape.nodes <= kMaxNodes);

    const Tree emphasis = parseMarkdownTree(repeat("*a", 300000));
    const Shape emphasisShape = shapeOf(emphasis);
    CHECK(emphasisShape.valid && emphasisShape.nodes <= kMaxNodes);

    // Nesting beyond the limits stays literal text instead of growing the tree.
    const Tree quotes = parseMarkdownTree(repeat("> ", 500) + "deep");
    const Shape quoteShape = shapeOf(quotes);
    CHECK(quoteShape.valid && quoteShape.depth <= 70);
    CHECK(textOf(quotes).find(L"deep") != std::wstring::npos);
    const Tree lists = parseMarkdownTree(repeat("- ", 500) + "deep");
    const Shape listShape = shapeOf(lists);
    CHECK(listShape.valid && listShape.depth <= 70);
    CHECK(textOf(lists).find(L"deep") != std::wstring::npos);

    // Unclosed raw HTML cannot push the tree past the depth limit.
    const Shape divs = shapeOf(parseMarkdownTree(repeat("<div>\n", 5000)));
    CHECK(divs.valid && divs.depth <= kMaxDepth + 1);
    const Shape inlineTags = shapeOf(parseMarkdownTree(repeat("<b>a", 5000)));
    CHECK(inlineTags.valid && inlineTags.depth <= kMaxDepth + 1);
}

EVE_TEST(rich_parse_md_hostile_inline_input_is_bounded) {
    expectBounded(repeat("[", 100000));
    expectBounded(repeat("]", 100000));
    expectBounded(repeat("[a", 100000));
    expectBounded(repeat("a]", 100000));
    expectBounded(repeat("`", 100000));
    expectBounded(repeat("`a", 60000));
    expectBounded(repeat("`a`` ", 40000));
    {
        std::string runs;
        for (int i = 1; i < 400; ++i) runs += std::string(static_cast<size_t>(i), '`') + " ";
        expectBounded(runs);
    }
    expectBounded(repeat("*a", 100000));
    expectBounded(repeat("_a ", 60000));
    expectBounded(repeat("a_ ", 60000));
    expectBounded(repeat("*a_ ", 50000));
    expectBounded(repeat("**a", 70000));
    expectBounded(repeat("*a **a ", 20000) + "b" + repeat(" a** a*", 20000));
    expectBounded("a**b" + repeat("c* ", 50000));
    expectBounded(repeat("[ a_", 50000));
    expectBounded(repeat("[ (](", 40000));
    expectBounded(repeat("[", 50000) + "a" + repeat("]", 50000));
    expectBounded(repeat("[a](<b", 50000));
    expectBounded(repeat("[a](b", 50000));
    expectBounded(repeat("[a](b \"", 40000));
    expectBounded(repeat("![a](", 40000));
    expectBounded(repeat("[a]: u\n", 50000) + repeat("[a] ", 50000));
    expectBounded(repeat("[a]: <", 50000));
    expectBounded(repeat("[a][b][c] ", 40000));
    for (const char* piece : {"<", "<a ", "<a b=", "<!--", "<?", "<![CDATA[", "</", "<a b=\"", "&", "&#", "&a", "&#x", "\\", "\\*a"})
        expectBounded(repeat(piece, 100000));
    expectBounded(repeat("*[a](b)*", 40000));
    expectBounded(repeat("[a](b)", 40000));
    expectBounded(repeat("&amp;&lt;&#65;&copy;", 30000));
}

EVE_TEST(rich_parse_md_hostile_autolinks_are_linear) {
    expectBounded(repeat("https://a.b/(", 30000));
    expectBounded(repeat("https://a_b.", 30000));
    expectBounded(repeat("www.a_", 40000));
    expectBounded(repeat("www.", 100000));
    expectBounded(repeat("www.a.b/(", 30000));
    expectBounded(repeat("a@b", 100000));
    expectBounded(repeat("x@x.x.", 50000));
    expectBounded(repeat("a.", 50000) + "@b.c");
    expectBounded(repeat("a@", 100000) + "b.c");
}

EVE_TEST(rich_parse_md_hostile_block_input_is_bounded) {
    expectBounded(repeat("> ", 100000) + "a");
    expectBounded(repeat("* ", 100000) + "a");
    {
        std::string indented;
        for (int i = 0; i < 400; ++i) indented += std::string(static_cast<size_t>(2 * i), ' ') + "* a\n";
        expectBounded(indented);
    }
    expectBounded(repeat("> - a\n> > 1. b\n", 30000));
    expectBounded(repeat("\n", 200000));
    expectBounded(repeat("    \n", 100000));
    expectBounded(repeat("    a\n", 60000));
    expectBounded(repeat("```\n", 60000));
    expectBounded(repeat("~~~\n", 60000));
    expectBounded(repeat("# a\n", 100000));
    expectBounded(repeat("a\n===\n", 60000));
    expectBounded(repeat("---\n", 100000));
    expectBounded(repeat("- a\n", 100000));
    expectBounded(repeat("1. a\n", 100000));
    expectBounded(repeat("- [ ] a\n", 60000));
    expectBounded(repeat("> a\n", 100000));
    expectBounded(repeat("a\n", 100000));
    expectBounded(repeat("a  \n", 60000));
    expectBounded(repeat("`a`\n\n", 40000));
    expectBounded(repeat("<div>\n", 60000));
    expectBounded(repeat("<pre>\n", 60000));
    expectBounded(repeat("<!--\n", 60000));
    expectBounded(repeat("<div>a</div>\n\n", 20000));
    expectBounded(repeat("<b>a", 100000));
    expectBounded(repeat("</b>a", 100000));
    expectBounded("---\ntitle: x\n" + repeat("k: v\n", 100000) + "---\n");
    expectBounded(repeat("---\ntitle: t\n---\n", 20000));
}

EVE_TEST(rich_parse_md_hostile_table_input_is_bounded) {
    expectBounded(repeat("|", 100000) + "\n" + repeat("|", 90000));
    expectBounded("| a |\n|---|\n" + repeat("| x |\n", 50000));
    expectBounded("|" + repeat("a|", 50000) + "\n|" + repeat("-|", 50000) + "\n" + repeat("b|", 40000));
    {
        std::string wide = "|" + repeat("a|", 3000) + "\n|" + repeat("-|", 3000) + "\n";
        for (int i = 0; i < 60; ++i) wide += "|" + repeat("x|", 3000) + "\n";
        expectBounded(wide);
    }
    expectBounded("| a |\n|---|\n" + repeat("| *a_ *a_ *a_ |\n", 30000));
    expectBounded(repeat("a | b\n--|--\n", 30000));
    expectBounded(repeat("| a |\n", 60000));
}

EVE_TEST(rich_parse_md_fuzz_mutated_documents) {
    static constexpr std::string_view pieces[] = {
        "*", "**", "_", "__", "`", "``", "~", "~~", "[", "]", "(", ")", "![", "](", "<", ">", "</", "/>", "|", "-", "---", "=",
        "#", "##", "> ", "- ", "* ", "1. ", "- [ ] ", "- [x] ", "```", "~~~", "    ", "\t", "\n", "\n\n", " ", "  \n", "\\",
        "&", "&amp;", "&#", ";", "\"", "'", ":", "@", "www.", "https://", "a", "b", "text ", "\xC3\xA9", "\xF0\x9F\x98\x80",
        "<div>", "</div>", "<p>", "<b>", "</b>", "<!--", "-->", "<details>", "<summary>", "<table>", "<td>", "<br>", "---\n",
        "title: ", "[ref]: ", "[ref]", "|---|", "|:-:|", "| a | b |\n"};
    std::mt19937 rng(20240611);
    for (int round = 0; round < 1500; ++round) {
        std::string input;
        if (round % 5 == 0) input = std::string(sampleReadme);
        const size_t count = 1 + rng() % 120;
        for (size_t i = 0; i < count; ++i) {
            const std::string_view piece = pieces[rng() % std::size(pieces)];
            const size_t at = input.empty() || rng() % 3 == 0 ? input.size() : rng() % (input.size() + 1);
            input.insert(at, piece);
        }
        if (round % 7 == 0 && input.size() > 10) input.resize(rng() % input.size());
        const Tree tree = parseMarkdownTree(input);
        const Shape shape = shapeOf(tree);
        CHECK(shape.valid && shape.depth <= kMaxDepth + 1 && shape.nodes <= kMaxNodes);
    }
}

EVE_TEST(rich_parse_md_fuzz_random_bytes) {
    std::mt19937 rng(11);
    static constexpr std::string_view prefixes[] = {"", "\xEF\xBB\xBF", "\xFF\xFE", "\xFE\xFF", "---\n", "| a |\n|---|\n",
                                                     "- [ ] ", "<div>\n\n"};
    for (int round = 0; round < 600; ++round) {
        std::string input(prefixes[round % std::size(prefixes)]);
        if (round % 9 == 8) input.append("a\0b\0", 4);
        const size_t length = rng() % 3000;
        for (size_t i = 0; i < length; ++i) input += static_cast<char>(rng());
        CHECK(shapeOf(parseMarkdownTree(input)).valid);
    }
}
