#include "rich_rtf_util.h"
#include "rich_rtf_words.h"

#include <chrono>

// Functional tests of the RTF reader: text, code pages, character and paragraph formatting, styles, document structure.
// Expectations are the tree written as HTML by rich_rtf_util.h.
using namespace rtftest;

namespace {
const std::string kTab = "<span style=\"display:inline-block;width:32px\">&nbsp;</span>";
const std::string kArial = "<span style=\"font-family:'Arial', sans-serif\">";

std::string para(std::string_view content) { return "<p style=\"margin-top:0px;margin-bottom:0px\">" + std::string(content) + "</p>"; }

// The HTML of the document without the wrapping <div class="rtf">.
std::string inner(std::string_view rtf) {
    const std::string html = render(rtf);
    constexpr std::string_view head = "<div class=\"rtf\">", tail = "</div>";
    CHECK(html.starts_with(head) && html.ends_with(tail));
    return html.substr(head.size(), html.size() - head.size() - tail.size());
}

// A document with an Arial body (12 pt), Courier New, Times New Roman and a four colour table, then `body`.
std::string styled(std::string_view body) {
    return "{\\rtf1\\ansi\\deff0{\\fonttbl{\\f0\\fswiss Arial;}{\\f1\\fmodern Courier New;}{\\f2\\froman Times New Roman;}}"
           "{\\colortbl;\\red255\\green0\\blue0;\\red0\\green0\\blue255;\\red255\\green255\\blue0;}\\f0\\fs24 " + std::string(body) + "}";
}
}

EVE_TEST(rich_rtf_plain_paragraphs) {
    SAME(render(R"rtf({\rtf1 Hello\par World})rtf"), "<div class=\"rtf\">" + para("Hello") + para("World") + "</div>");
    SAME(inner("{\\rtf1 Hel\r\nlo\\\r\nnext}"), para("Hello") + para("next"));   // CR and LF are ignored, \<CR> is a paragraph
    SAME(inner(R"rtf({\rtf1 no paragraph mark})rtf"), para("no paragraph mark"));
    SAME(inner(R"rtf({\rtf1 a\par\par b\par})rtf"), para("a") + para("<br>") + para("b"));
}

EVE_TEST(rich_rtf_header_and_junk) {
    CHECK(!eve::rich::parseRtf(tests::bytes("Just some text")));
    CHECK(!eve::rich::parseRtf(tests::bytes("")));
    CHECK(!eve::rich::parseRtf(tests::bytes("{\\rtfx1 Not RTF}")));
    CHECK(!eve::rich::parseRtf(tests::bytes("{\\rt Hello}")));
    SAME(inner("{\\rtf Hello}"), para("Hello"));                                        // no version number
    SAME(inner("{\\RTF1 Hello}"), para("Hello"));                                       // upper case
    CONTAINS(inner("{ \\rtf1 Hello}"), "Hello");                                        // blanks before the word are tolerated
    SAME(inner("\xEF\xBB\xBF" "From: someone\r\n\r\n{\\rtf1 Hello}"), para("Hello"));   // junk before the header
    SAME(inner("{\\rtf1 Hello"), para("Hello"));                                        // the final brace is missing
    SAME(inner("{\\rtf1 Hel}lo}"), para("Hel"));                                        // text after the last group is ignored
    std::string distant(2000, ' ');
    CHECK(!eve::rich::parseRtf(tests::bytes(distant + "{\\rtf1 Hello}")));                // the header must be in the first KiB
}

EVE_TEST(rich_rtf_special_characters) {
    SAME(inner(R"rtf({\rtf1 a\{b\}c\\d\~e\-f\_g\par})rtf"), para("a{b}c\\d&nbsp;ef&#x2011;g"));
    SAME(text(R"rtf({\rtf1 a\emdash b\endash c\bullet d\lquote e\rquote f\ldblquote g\rdblquote h\par})rtf"),
         "a&#x2014;b&#x2013;c&#x2022;d&#x2018;e&#x2019;f&#x201C;g&#x201D;h|");
    SAME(text(R"rtf({\rtf1 a\emspace b\enspace c\qmspace d\zwj e\zwnj f\ltrmark g\rtlmark h\par})rtf"),
         "a&#x2003;b&#x2002;c&#x2005;d&#x200D;e&#x200C;f&#x200E;g&#x200F;h|");
    SAME(inner(R"rtf({\rtf1 x\tab y\line z\par})rtf"), para("x" + kTab + "y<br>z"));
    SAME(inner("{\\rtf1 x\ty\\par}"), para("x" + kTab + "y"));   // a raw tab character is a tab
    SAME(inner(R"rtf({\rtf1 one  two   three\par})rtf"), para("one &nbsp;two &nbsp; three"));   // runs of blanks keep their width
    SAME(inner(R"rtf({\rtf1 <b>&amp;\par})rtf"), para("&lt;b&gt;&amp;amp;"));
}

EVE_TEST(rich_rtf_code_pages) {
    SAME(text(R"rtf({\rtf1\ansi\ansicpg1252 caf\'e9 \'93q\'94 \'80\par})rtf"), "caf&#xE9; &#x201C;q&#x201D; &#x20AC;|");
    SAME(text(R"rtf({\rtf1\ansi\ansicpg1251 \'cf\'f0\'e8\'e2\'e5\'f2\par})rtf"), "&#x41F;&#x440;&#x438;&#x432;&#x435;&#x442;|");
    SAME(text(R"rtf({\rtf1\ansi caf\'e9\par})rtf"), "caf&#xE9;|");
    SAME(text("{\\rtf1\\ansi\\ansicpg1252 caf\xE9\\par}"), "caf&#xE9;|");   // a raw byte is read like \'hh
    // the charset of the font wins over \ansicpg
    SAME(text(R"rtf({\rtf1\ansi\ansicpg1252{\fonttbl{\f0\fnil\fcharset0 Arial;}{\f1\fnil\fcharset204 Arial;}{\f2\fnil\fcharset161 Arial;}}
\f0\'cf\f1\'cf\f2\'cf\par})rtf"), "&#xCF;&#x41F;&#x39F;|");
    // double-byte code pages: Shift-JIS, Hangul, GB2312, Big5
    SAME(text(R"rtf({\rtf1\ansi\ansicpg932 \'82\'a0\'82\'a2\par})rtf"), "&#x3042;&#x3044;|");
    SAME(text(R"rtf({\rtf1\ansi\ansicpg1252{\fonttbl{\f0\fnil\fcharset128 MS Mincho;}}\f0\'82\'a0\par})rtf"), "&#x3042;|");
    SAME(text(R"rtf({\rtf1\ansi{\fonttbl{\f0\fnil\fcharset129 Batang;}{\f1\fnil\fcharset134 SimSun;}{\f2\fnil\fcharset136 MingLiU;}}
\f0\'b0\'a1\f1\'b0\'a1\f2\'a4\'40\par})rtf"), "&#xAC00;&#x554A;&#x4E00;|");
    SAME(text(R"rtf({\rtf1\ansi\ansicpg932 \'82{\b\'a0}\par})rtf"), "&#x3042;|");   // a pair split by a group boundary
    SAME(text(R"rtf({\rtf1\ansi\ansicpg932 \'82\par})rtf"), "|");                       // a lead byte without its trail byte is dropped
    // an ANSI font in a Japanese document is Latin-1 text (Mac TextEdit files say \ansicpg932 and use \fcharset0 fonts)
    SAME(text(R"rtf({\rtf1\ansi\ansicpg932{\fonttbl{\f0\fnil\fcharset0 Tahoma;}}\f0 \'93as is,\'94 caf\'e9\par})rtf"),
         "&#x201C;as is,&#x201D; caf&#xE9;|");
    SAME(text(R"rtf({\rtf1\ansi\ansicpg932{\fonttbl{\f0\fnil Mincho;}}\f0 \'82\'a0\par})rtf"), "&#x3042;|");   // no charset: the document's
    SAME(text(R"rtf({\rtf1\mac \'8e\par})rtf"), "&#xE9;|");
    SAME(text(R"rtf({\rtf1\pc \'9b\par})rtf"), "&#xA2;|");
    SAME(text(R"rtf({\rtf1\pca \'9b\par})rtf"), "&#xF8;|");
    SAME(text(R"rtf({\rtf1\ansi\ansicpg65001 \'e2\'82\'ac\par})rtf"), "&#x20AC;|");   // UTF-8 written as \'hh
    SAME(text(R"rtf({\rtf1\ansi\ansicpg999999 caf\'e9\par})rtf"), "caf&#xE9;|");        // an unknown code page is 1252
}

EVE_TEST(rich_rtf_symbol_fonts) {
    SAME(text(R"rtf({\rtf1{\fonttbl{\f1\fnil\fcharset2 Symbol;}{\f2\fnil\fcharset2 Wingdings;}{\f3\fmodern Courier New;}}
\f1\'b7\f3 a\f2\'a7\'d8\'76\'fc\'6c\f3 o\par})rtf"), "&#x2022;a&#x25AA;&#x27A2;&#x2756;&#x2713;&#x25CF;o|");
    SAME(text(R"rtf({\rtf1{\fonttbl{\f1\fnil\fcharset2 Symbol;}}\f1\'61\'62\par})rtf"), "&#x3B1;&#x3B2;|");   // Greek letters
    SAME(text(R"rtf({\rtf1{\fonttbl{\f1\fnil\fcharset2 Symbol;}}\f1 ab\par})rtf"), "&#x3B1;&#x3B2;|");      // and so are the letters of the font
    SAME(text(R"rtf({\rtf1{\fonttbl{\f1\fnil\fcharset2 Symbol;}}\f1\u-3913?\par})rtf"), "&#x2022;|");   // Word's \u-3913 bullet
    SAME(text(R"rtf({\rtf1\ansi\u-3913?\par})rtf"), "&#x2022;|");
}

EVE_TEST(rich_rtf_unicode) {
    SAME(text(R"rtf({\rtf1\ansi\uc1 \u8364?x\par})rtf"), "&#x20AC;x|");
    SAME(text(R"rtf({\rtf1\ansi\uc0 \u8364?x\par})rtf"), "&#x20AC;?x|");
    SAME(text(R"rtf({\rtf1\ansi\uc2 \u8364ab-\u8364\'80\'81x\par})rtf"), "&#x20AC;-&#x20AC;x|");   // the fallback characters are skipped
    SAME(text(R"rtf({\rtf1\ansi {\uc0\u8364}{\u8364?}\u8364?\par})rtf"), "&#x20AC;&#x20AC;&#x20AC;|");   // \uc is per group
    SAME(text(R"rtf({\rtf1\ansi\uc1 {\uc3 \u65 xyzw}\u66 xy\par})rtf"), "AwBy|");                     // restored at the closing brace
    SAME(text(R"rtf({\rtf1\ansi\u-10179?\u-8704?\par})rtf"), "&#x1F600;|");                                 // a surrogate pair
    SAME(text(R"rtf({\rtf1\ansi\u-30?\u20000?\par})rtf"), "&#xFFE2;&#x4E20;|");                           // negative: plus 65536
    SAME(text(R"rtf({\rtf1\ansi\u-10179?x\par})rtf"), "&#xFFFD;x|");                                        // a lone surrogate
    SAME(text(R"rtf({\rtf1\ansi\u8364 \u8364\par})rtf"), "&#x20AC;&#x20AC;|");   // the space after a number is a delimiter...
    SAME(text(R"rtf({\rtf1\ansi caf\u233 \'e9 x\par})rtf"), "caf&#xE9; x|");      // ...and the fallback is the next character
}

EVE_TEST(rich_rtf_character_formatting) {
    const std::string a = kArial;
    SAME(inner(styled(R"rtf(plain {\b bold}{\i italic}{\ul under}{\strike gone}\par)rtf")),
         para(a + "plain </span>" + a + "<b>bold</b></span>" + a + "<i>italic</i></span>" + a + "<u>under</u></span>" + a + "<s>gone</s></span>"));
    SAME(inner(styled(R"rtf(H{\sub 2}O x{\super 2}{\dn6 lo}{\up6 hi}\par)rtf")),
         para(a + "H</span>" + a + "<sub>2</sub></span>" + a + "O x</span>" + a + "<sup>2</sup></span>" + a + "<sub>lo</sub></span>" + a +
              "<sup>hi</sup></span>"));
    CONTAINS(inner(styled(R"rtf(\uldb x\ulnone y\ulw z\par)rtf")), "<u>x</u>");
    LACKS(inner(styled(R"rtf(\ulnone x\par)rtf")), "<u>");
    CONTAINS(inner(styled(R"rtf(\b\i\ul\strike x\par)rtf")), "<b><i><u><s>x</s></u></i></b>");
    CONTAINS(inner(styled(R"rtf(\b x\b0 y\b1 z\par)rtf")), "<b>x</b>");
    LACKS(inner(styled(R"rtf(\b x\b0 y\par)rtf")), "<b>y");
    CONTAINS(inner(styled(R"rtf({\cf1 red}\par)rtf")), "font-family:'Arial', sans-serif;color:#ff0000\">red");
    CONTAINS(inner(styled(R"rtf({\cf2\cf0 auto}\par)rtf")), "<span style=\"font-family:'Arial', sans-serif\">auto");
    CONTAINS(inner(styled(R"rtf({\highlight3 marked}\par)rtf")), "background-color:#ffff00\">marked");
    CONTAINS(inner(styled(R"rtf({\chcbpat2 shaded}\par)rtf")), "background-color:#0000ff\">shaded");
    CONTAINS(inner(styled(R"rtf({\f1 mono}{\f2 serif}\par)rtf")), "font-family:'Courier New', monospace\">mono");
    CONTAINS(inner(styled(R"rtf({\f1 mono}{\f2 serif}\par)rtf")), "font-family:'Times New Roman', serif\">serif");
    CONTAINS(inner(styled(R"rtf({\caps up}{\scaps small}\par)rtf")), "text-transform:uppercase\">up");
    CONTAINS(inner(styled(R"rtf({\caps up}{\scaps small}\par)rtf")), "font-variant:small-caps\">small");
    CONTAINS(inner(styled(R"rtf({\expndtw30 wide}\par)rtf")), "letter-spacing:2px\">wide");
    LACKS(text(styled(R"rtf(seen{\v hidden}\par)rtf")), "hidden");
    LACKS(text(styled(R"rtf(seen{\v hidden\v0 shown}\par)rtf")), "hidden");
    CONTAINS(text(styled(R"rtf(seen{\v hidden\v0 shown}\par)rtf")), "seenshown");
}

EVE_TEST(rich_rtf_font_sizes) {
    // sizes are relative to the text that fills most of the document, so that the renderer's own body size applies
    const std::string body = "The body text has the size of the document, and it is long enough to be most of it. ";
    const std::string html = inner(styled(body + R"rtf({\fs48 Big}{\fs18 small}{\fs24 same}\par)rtf"));
    CONTAINS(html, "font-size:2em\">Big");
    CONTAINS(html, "font-size:0.75em\">small");
    CONTAINS(html, "<span style=\"font-family:'Arial', sans-serif\">same");
    LACKS(html, "font-size:1em");
    // another body size: the same words are relative to it
    const std::string tiny = inner("{\\rtf1\\deff0{\\fonttbl{\\f0 Arial;}}\\fs20 " + body + "{\\fs40 Big}\\par}");
    CONTAINS(tiny, "font-size:2em\">Big");
    LACKS(tiny, "\\fs");
    // out of range values are clamped
    CONTAINS(inner(styled(body + R"rtf({\fs99999999999 huge}\par)rtf")), "font-size:");
    CONTAINS(inner(styled(body + R"rtf({\fs0 zero}\par)rtf")), "zero");
    CONTAINS(inner(styled(body + R"rtf({\fs-5 negative}\par)rtf")), "negative");
}

EVE_TEST(rich_rtf_reset_and_groups) {
    const std::string a = kArial;
    SAME(inner(styled(R"rtf({\b bold {\i both} bold} after\par)rtf")),
         para(a + "<b>bold </b></span>" + a + "<b><i>both</i></b></span>" + a + "<b> bold</b></span>" + a + " after</span>"));
    const std::string html = inner(styled(R"rtf(\b\i\f1\fs48\cf1 x\plain y\par)rtf"));
    CONTAINS(html, "<b><i>x</i></b></span>");
    CONTAINS(html, "y</span>");
    LACKS(html, "<b>y");
    LACKS(html, "<i>y");
    LACKS(html, "color:#ff0000\">y");
}

EVE_TEST(rich_rtf_paragraph_format) {
    CONTAINS(inner(R"rtf({\rtf1\pard\qc centred\par})rtf"), "text-align:center");
    CONTAINS(inner(R"rtf({\rtf1\pard\qr right\par})rtf"), "text-align:right");
    CONTAINS(inner(R"rtf({\rtf1\pard\qj justified\par})rtf"), "text-align:justify");
    LACKS(inner(R"rtf({\rtf1\pard\ql left\par})rtf"), "text-align");
    const std::string indented = inner(R"rtf({\rtf1\pard\li720\ri360\fi-240\sb120\sa240 x\par})rtf");   // twips / 15 = px
    CONTAINS(indented, "margin-top:8px;margin-bottom:16px");
    CONTAINS(indented, "margin-left:48px");
    CONTAINS(indented, "margin-right:24px");
    CONTAINS(indented, "text-indent:-16px");
    CONTAINS(inner(R"rtf({\rtf1\pard\rtlpar x\par})rtf"), "dir=\"rtl\"");
    CONTAINS(inner(R"rtf({\rtf1\pard\sl480\slmult1 x\par})rtf"), "line-height:");
    LACKS(inner(R"rtf({\rtf1\pard\sl276\slmult1 x\par})rtf"), "line-height");   // Word's 1.15 is the renderer's own spacing
    CONTAINS(inner(R"rtf({\rtf1\pard\sl-300 x\par})rtf"), "line-height:");
    const std::string boxed = inner(R"rtf({\rtf1{\colortbl;\red0\green128\blue0;}\pard\box\brdrs\brdrw10\cbpat1 x\par})rtf");
    CONTAINS(boxed, "border-top:1px solid");
    CONTAINS(boxed, "background-color:#008000");
    // \pard resets the paragraph format
    const std::string reset = inner(R"rtf({\rtf1\pard\qc a\par\pard b\par})rtf");
    CONTAINS(reset.substr(0, reset.find("</p>")), "text-align:center");
    LACKS(reset.substr(reset.find("</p>")), "text-align");
}

EVE_TEST(rich_rtf_breaks_and_hidden) {
    CONTAINS(inner(R"rtf({\rtf1 a\par\page b\par})rtf"), "<hr");
    CONTAINS(inner(R"rtf({\rtf1 a\par\sect b\par})rtf"), "<hr");
    CONTAINS(inner(R"rtf({\rtf1 a\par\pard\pagebb b\par})rtf"), "<hr");
    LACKS(inner(R"rtf({\rtf1\page a\par})rtf"), "<hr");         // a break at either end of the document is dropped
    LACKS(inner(R"rtf({\rtf1 a\par\page})rtf"), "<hr");
    SAME(text(R"rtf({\rtf1 a{\v hidden}b\par})rtf"), "ab|");
}

EVE_TEST(rich_rtf_styles) {
    const std::string rtf = R"rtf({\rtf1\ansi{\fonttbl{\f0 Arial;}}{\colortbl;\red255\green0\blue0;}
{\stylesheet{\s1\sbasedon0\b\cf1 Heading;}{\s2\sbasedon1\i Sub;}{\*\cs3\ul Emph;}}
\pard\s1 Head\par\pard\s2 Subhead\par\pard\plain x{\cs3 emph}\par})rtf";
    const std::string html = inner(rtf);
    CONTAINS(html, "<b>Head</b>");
    CONTAINS(html, "color:#ff0000");
    CONTAINS(html, "<b><i>Subhead</i></b>");
    CONTAINS(html, "<u>emph</u>");
    // a style that is based on itself must not loop
    CONTAINS(inner(R"rtf({\rtf1{\stylesheet{\s1\sbasedon1\b A;}{\s2\sbasedon3\b B;}{\s3\sbasedon2\i C;}}\pard\s2 x\par})rtf"), "x");
}

EVE_TEST(rich_rtf_document_info) {
    CHECK(parse(R"rtf({\rtf1{\info{\title My Title}{\author Someone}}Body\par})rtf").title == L"My Title");
    SAME(text(R"rtf({\rtf1{\info{\title My Title}{\author Someone}}Body\par})rtf"), "Body|");
    CHECK(parse(R"rtf({\rtf1 Body\par})rtf").title.empty());
}

EVE_TEST(rich_rtf_skipped_content) {
    SAME(text(R"rtf({\rtf1 a{\*\unknown hidden\par}b{\header Head\par}{\footer Foot\par}{\footnote Note\par}{\annotation c}\par})rtf"), "ab|");
    SAME(text(R"rtf({\rtf1 a\foobar123 b\xyzzy c\par})rtf"), "abc|");
    SAME(text(R"rtf({\rtf1 a{\*\generator Someone 1.0;}b{\*\xmlopen\xmlname x}c\par})rtf"), "abc|");
    SAME(text(R"rtf({\rtf1{\fonttbl{\f0 Arial;}}{\colortbl;}{\stylesheet{\s1 Hidden;}}Body\par})rtf"), "Body|");
    // an embedded object shows its cached result
    SAME(text(R"rtf({\rtf1 {\object\objemb{\*\objclass Word.Document}{\*\objdata 01050000}{\result shown}}\par})rtf"), "shown|");
    // the text of headers is not part of the document
    const Tree header = parse(R"rtf({\rtf1\ansi{\header Only a header\par}})rtf");
    CHECK(plain(header).find(L"Only") == std::wstring::npos);
    // a large hidden blob is skipped quickly
    std::string blob = "{\\rtf1 a{\\*\\datastore ";
    blob.append(300 * 1024, 'f');
    blob += "}b\\par}";
    const auto started = std::chrono::steady_clock::now();
    SAME(text(blob), "ab|");
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::milliseconds(2000));
}

EVE_TEST(rich_rtf_word_table) {
    const auto& words = eve::rich::rtf::allWords();
    CHECK(words.size() > 100);
    for (size_t i = 1; i < words.size(); ++i) CHECK(words[i - 1].name < words[i].name);   // sorted, and no word twice
    CHECK(eve::rich::rtf::findWord("par") != nullptr);
    CHECK(eve::rich::rtf::findWord("definitelynotaword") == nullptr);
}
