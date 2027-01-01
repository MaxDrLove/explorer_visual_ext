#include "rich_rtf_util.h"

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
    SAME(inner("{ \\RTF1 Hello}"), para("Hello"));                                      // blanks and case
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
\f0\'cf\f1\'cf\f2\'cf\par})rtf"), "&#xCF;&#x41F;&#x3A0;|");
    // double-byte code pages: Shift-JIS, Hangul, GB2312, Big5
    SAME(text(R"rtf({\rtf1\ansi\ansicpg932 \'82\'a0\'82\'a2\par})rtf"), "&#x3042;&#x3044;|");
    SAME(text(R"rtf({\rtf1\ansi\ansicpg1252{\fonttbl{\f0\fnil\fcharset128 MS Mincho;}}\f0\'82\'a0\par})rtf"), "&#x3042;|");
    SAME(text(R"rtf({\rtf1\ansi{\fonttbl{\f0\fnil\fcharset129 Batang;}{\f1\fnil\fcharset134 SimSun;}{\f2\fnil\fcharset136 MingLiU;}}
\f0\'b0\'a1\f1\'b0\'a1\f2\'a4\'40\par})rtf"), "&#xAC00;&#x554A;&#x4E00;|");
    SAME(text(R"rtf({\rtf1\ansi\ansicpg932 \'82{\b\'a0}\par})rtf"), "&#x3042;|");   // a pair split by a group boundary
    SAME(text(R"rtf({\rtf1\ansi\ansicpg932 \'82\par})rtf"), "&#xFFFD;|");             // a lone lead byte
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
\f1\'b7 a\f2\'a7\'d8\'76\'fc\'6c\f3 o\par})rtf"), "&#x2022; a&#x25AA;&#x27A2;&#x2756;&#x2713;&#x25CF;o|");
    SAME(text(R"rtf({\rtf1{\fonttbl{\f1\fnil\fcharset2 Symbol;}}\f1 a\'61\'62\par})rtf"), "a&#x3B1;&#x3B2;|");   // Greek letters
    SAME(text(R"rtf({\rtf1{\fonttbl{\f1\fnil\fcharset2 Symbol;}}\f1\u-3913?\par})rtf"), "&#x2022;|");   // Word's \u-3913 bullet
    SAME(text(R"rtf({\rtf1\ansi\u-3913?\par})rtf"), "&#x2022;|");
}

EVE_TEST(rich_rtf_unicode) {
    SAME(text(R"rtf({\rtf1\ansi\uc1 \u8364?x\par})rtf"), "&#x20AC;x|");
    SAME(text(R"rtf({\rtf1\ansi\uc0 \u8364?x\par})rtf"), "&#x20AC;?x|");
    SAME(text(R"rtf({\rtf1\ansi\uc2 \u8364ab-\u8364\'80\'81x\par})rtf"), "&#x20AC;-&#x20AC;x|");   // the fallback characters are skipped
    SAME(text(R"rtf({\rtf1\ansi {\uc0\u8364}{\u8364?}\u8364?\par})rtf"), "&#x20AC;&#x20AC;&#x20AC;|");   // \uc is per group
    SAME(text(R"rtf({\rtf1\ansi\uc1 {\uc3 \u65 xyzw}\u66 xy\par})rtf"), "Aw&#x42;y|");                     // restored at the closing brace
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
