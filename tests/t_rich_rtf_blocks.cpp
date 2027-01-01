#include "rich_rtf_util.h"

// Functional tests of the RTF reader: lists, tables, fields and links, pictures, shapes.
using namespace rtftest;

namespace {
std::string hexOf(const eve::Buffer& data) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    for (const std::byte b : data) {
        const auto v = std::to_integer<unsigned>(b);
        out += digits[v >> 4];
        out += digits[v & 15];
    }
    return out;
}

size_t occurrences(std::string_view haystack, std::string_view needle) {
    size_t total = 0;
    for (size_t at = haystack.find(needle); at != std::string_view::npos; at = haystack.find(needle, at + needle.size())) ++total;
    return total;
}

// A document with list 1 made of the given \listlevel groups, then `paragraphs`.
std::string listed(std::string_view levels, std::string_view paragraphs) {
    return "{\\rtf1\\ansi\\deff0{\\fonttbl{\\f0 Arial;}}{\\*\\listtable{\\list\\listtemplateid1" + std::string(levels) +
           "\\listid1}}{\\*\\listoverridetable{\\listoverride\\listid1\\listoverridecount0\\ls1}}" + std::string(paragraphs) + "}";
}
// Three items of level 0 of list 1.
const std::string kItems =
    R"rtf(\pard\ls1\ilvl0\li720\fi-360 One\par\pard\ls1\ilvl0\li720\fi-360 Two\par\pard\ls1\ilvl0\li720\fi-360 Three\par)rtf";

std::string level(int format, std::string_view templ, int start = 1, std::string_view indent = R"(\fi-360\li720)") {
    return "{\\listlevel\\levelnfc" + std::to_string(format) + "\\levelstartat" + std::to_string(start) + "{\\leveltext" + std::string(templ) +
           ";}{\\levelnumbers\\'01;}" + std::string(indent) + "}";
}

std::string pictured(std::string_view control, const eve::Buffer& data) {
    return "{\\rtf1\\ansi{\\pict" + std::string(control) + " " + hexOf(data) + "}\\par}";
}
}

EVE_TEST(rich_rtf_lists_written_labels) {
    // labels written by the producer: \listtext (Word) and \pntext (older writers)
    const std::string word = R"rtf({\rtf1\ansi{\fonttbl{\f0 Arial;}{\f1\fnil\fcharset2 Symbol;}}
\pard\li720\fi-360{\listtext\f1\'b7\tab}First\par\pard\li720\fi-360{\listtext 2.\tab}Second\par})rtf";
    const Tree tree = parse(word);
    const std::string html = rtftest::html(tree);
    CONTAINS(html, "margin-left:48px");
    CONTAINS(html, "text-indent:-24px");
    CONTAINS(html, "display:inline-block");
    CONTAINS(text(tree), "&#x2022;First|");
    CONTAINS(text(tree), "2.");
    CONTAINS(text(R"rtf({\rtf1\pard\fi-360\li720{\pntext\pard\plain 1.\tab}{\*\pn\pnlvlbody\pndec}Old style\par})rtf"), "1.");
}

EVE_TEST(rich_rtf_lists_numbering) {
    SAME(text(listed(level(0, R"(\'02\'00.)"), kItems)), "1.One|2.Two|3.Three|");
    SAME(text(listed(level(0, R"(\'02\'00.)", 5), kItems)), "5.One|6.Two|7.Three|");
    SAME(text(listed(level(4, R"(\'02\'00.)"), kItems)), "a.One|b.Two|c.Three|");
    SAME(text(listed(level(3, R"(\'02\'00.)"), kItems)), "A.One|B.Two|C.Three|");
    SAME(text(listed(level(2, R"(\'02\'00.)"), kItems)), "i.One|ii.Two|iii.Three|");
    SAME(text(listed(level(1, R"(\'02\'00.)"), kItems)), "I.One|II.Two|III.Three|");
    SAME(text(listed(level(0, R"(\'03\'00\'29)"), kItems)), "1)One|2)Two|3)Three|");   // the template's own characters are kept
    SAME(text(listed(level(23, R"(\'01\uc0\u8226 )"), kItems)), "&#x2022;One|&#x2022;Two|&#x2022;Three|");
    // the label hangs: an inline block in the first-line indent of the paragraph
    const std::string html = render(listed(level(0, R"(\'02\'00.)"), kItems));
    CONTAINS(html, "margin-left:48px");
    CONTAINS(html, "text-indent:-24px");
    CONTAINS(html, "display:inline-block;width:24px");
}

EVE_TEST(rich_rtf_lists_levels_and_restarts) {
    const std::string levels = level(0, R"(\'02\'00.)") + level(0, R"(\'05\'00.\'01)", 1, R"(\fi-360\li1440)");
    SAME(text(listed(levels, R"rtf(\pard\ls1\ilvl0\li720\fi-360 One\par\pard\ls1\ilvl1\li1440\fi-360 Sub\par\pard\ls1\ilvl1\li1440\fi-360 Sub2\par
\pard\ls1\ilvl0\li720\fi-360 Two\par)rtf")),
         "1.One|1.1Sub|1.2Sub2|2.Two|");
    // a paragraph outside the list, then the list goes on
    CONTAINS(text(listed(level(0, R"(\'02\'00.)"), R"rtf(\pard\ls1\ilvl0\li720\fi-360 One\par\pard Plain\par\pard\ls1\ilvl0\li720\fi-360 Two\par)rtf")),
             "1.One|Plain|2.Two|");
    // a list that does not exist is plain text
    SAME(text(listed(level(0, R"(\'02\'00.)"), R"rtf(\pard\ls9\ilvl0 Lost\par)rtf")), "Lost|");
}

EVE_TEST(rich_rtf_lists_no_doubled_labels) {
    // Cocoa and TextEdit write the label as text as well as in the list table: it must be shown once
    const std::string rtf = listed(level(0, R"(\'02\'00.)"), R"rtf(\pard\ls1\ilvl0\li720\fi-360 2.\tab Second\par)rtf");
    const std::string shown = text(rtf);
    CONTAINS(shown, "2.");
    LACKS(shown, "1.");
    CHECK(occurrences(shown, "2.") == 1);
    // the same for a bullet written as text
    const std::string bullet = text(listed(level(23, R"(\'01\uc0\u8226 )"), R"rtf(\pard\ls1\ilvl0\li720\fi-360 \u8226 \tab Item\par)rtf"));
    CHECK(occurrences(bullet, "&#x2022;") == 1);
    // Mac Roman: 0xA5 is the bullet, not the yen sign of a Symbol font
    const std::string mac = text(R"rtf({\rtf1\mac{\fonttbl{\f0\fnil\fcharset77 Symbol;}}\f0\'a5 x\par})rtf");
    CONTAINS(mac, "&#x2022;");
    LACKS(mac, "&#xA5;");
}

EVE_TEST(rich_rtf_tables) {
    const std::string grid = R"rtf({\rtf1\ansi
\trowd\trhdr\cellx2000\cellx4000\pard\intbl H1\cell H2\cell\row
\trowd\cellx2000\cellx4000\pard\intbl a\cell b\cell\row
\trowd\cellx2000\cellx4000\pard\intbl c\cell d\cell\row
\pard After\par})rtf";
    const Tree tree = parse(grid);
    CHECK(find(tree, "table").size() == 1);
    CHECK(find(tree, "thead").size() == 1);
    CHECK(find(tree, "tbody").size() == 1);
    CHECK(find(tree, "tr").size() == 3);
    CHECK(find(tree, "th").size() == 2);
    CHECK(find(tree, "td").size() == 4);
    const std::string shown = text(tree);
    for (const char* cell : {"H1|", "H2|", "a|", "b|", "c|", "d|"}) CONTAINS(shown, cell);
    CHECK(shown.ends_with("After|"));
    const std::string html = rtftest::html(tree);
    CONTAINS(html, "border-collapse:collapse");
    CONTAINS(html, "</table><p");   // the paragraph after the table is outside it

    // a cell merged across (\clmgf \clmrg) spans the columns of the rows below it; one merged down (\clvmgf \clvmrg) spans the rows
    const Tree across = parse(R"rtf({\rtf1\trowd\clmgf\cellx2000\clmrg\cellx4000\cellx6000\pard\intbl A\cell\cell C\cell\row
\trowd\cellx2000\cellx4000\cellx6000\pard\intbl 1\cell 2\cell 3\cell\row})rtf");
    CHECK(find(across, "td").size() == 5);
    CONTAINS(rtftest::html(across), "colspan=\"2\"");
    const Tree down = parse(R"rtf({\rtf1\trowd\clvmgf\cellx2000\cellx4000\pard\intbl A\cell B\cell\row
\trowd\clvmrg\cellx2000\cellx4000\pard\intbl \cell D\cell\row})rtf");
    CHECK(find(down, "td").size() == 3);
    CONTAINS(rtftest::html(down), "rowspan=\"2\"");

    // shading, borders and alignment of a cell
    const std::string styled = render(R"rtf({\rtf1{\colortbl;\red255\green0\blue0;}\trowd\clcbpat1\clbrdrb\brdrs\brdrw10\clvertalc\cellx2000\pard\intbl X\cell\row})rtf");
    CONTAINS(styled, "background-color:#ff0000");
    CONTAINS(styled, "border-bottom:1px solid");
    CONTAINS(styled, "vertical-align:middle");
    // rows that are never closed and cells that are never ended still show their text
    CONTAINS(text(R"rtf({\rtf1\trowd\cellx2000\cellx4000\pard\intbl lost\cell kept})rtf"), "lost");
    CONTAINS(text(R"rtf({\rtf1\trowd\cellx2000\pard\intbl a\cell b\cell c\cell\row})rtf"), "a|");
}

EVE_TEST(rich_rtf_fields_and_links) {
    const std::string web = R"rtf({\rtf1 Go to {\field{\*\fldinst{HYPERLINK "http://example.com/a?b=1&c=2"}}{\fldrslt{\ul link text}}} now\par})rtf";
    const std::string html = render(web);
    CONTAINS(html, "<a href=\"http://example.com/a?b=1&amp;c=2\">");
    CONTAINS(html, "<u>link text</u>");
    SAME(text(web), "Go to link text now|");
    CONTAINS(render(R"rtf({\rtf1{\field{\*\fldinst HYPERLINK \\l "sec1"}{\fldrslt top}}\par})rtf"), "href=\"#sec1\"");
    CONTAINS(render(R"rtf({\rtf1{\field{\*\fldinst HYPERLINK "mailto:a@b.c"}{\fldrslt mail}}\par})rtf"), "href=\"mailto:a@b.c\"");
    // only safe schemes become links; the text stays
    const std::string script = R"rtf({\rtf1{\field{\*\fldinst HYPERLINK "javascript:alert(1)"}{\fldrslt click}}\par})rtf";
    LACKS(render(script), "javascript");
    LACKS(render(script), "href");
    SAME(text(script), "click|");
    const std::string data = R"rtf({\rtf1{\field{\*\fldinst HYPERLINK "data:text/html,x"}{\fldrslt click}}\par})rtf";
    LACKS(render(data), "href");
    // other fields show their cached result; the instruction is never shown
    SAME(text(R"rtf({\rtf1 Page {\field{\*\fldinst PAGE}{\fldrslt 7}} of {\field{\*\fldinst{NUMPAGES}}{\fldrslt 9}}\par})rtf"), "Page 7 of 9|");
    // bookmarks are anchors, Word's cursor bookmark is not
    const std::string marks = render(R"rtf({\rtf1{\*\bkmkstart sec1}Title{\*\bkmkend sec1}{\*\bkmkstart _GoBack}{\*\bkmkend _GoBack}\par})rtf");
    CONTAINS(marks, "id=\"sec1\"");
    LACKS(marks, "_GoBack");
    SAME(text(R"rtf({\rtf1{\*\bkmkstart sec1}Title{\*\bkmkend sec1}\par})rtf"), "Title|");
}

EVE_TEST(rich_rtf_pictures) {
    // \picwgoal and \pichgoal are in twips: 300 x 450 is 20 x 30 pixels
    const std::string png = render(pictured(R"(\pngblip\picw8\pich8\picwgoal300\pichgoal450)", tests::solidPng(8, 8, 0xFF0000)));
    CONTAINS(png, "src=\"data:image/png;base64,iVBORw0KGgo");
    CONTAINS(png, "width=\"20\"");
    CONTAINS(png, "height=\"30\"");
    CONTAINS(png, "max-width:100%");
    // scaling is in percent
    const std::string scaled = render(pictured(R"(\pngblip\picwgoal300\pichgoal450\picscalex50\picscaley200)", tests::solidPng(8, 8, 0x00FF00)));
    CONTAINS(scaled, "width=\"10\"");
    CONTAINS(scaled, "height=\"60\"");
    // without a goal the picture has its own size
    CONTAINS(render(pictured(R"(\pngblip)", tests::solidPng(8, 6, 0x0000FF))), "width=\"8\"");
    const std::string jpeg = render(pictured(R"(\jpegblip\picwgoal300\pichgoal300)", tests::solidJpeg(16, 16)));
    CONTAINS(jpeg, "src=\"data:image/jpeg;base64,/9j/");

    // a 2x2 24-bit DIB becomes a BMP file
    const std::string dib =
        "28000000" "02000000" "02000000" "0100" "1800" "00000000" "10000000" "00000000" "00000000" "00000000" "00000000"
        "ff000000ff000000" "0000ffffffff0000";
    const std::string bmp = render("{\\rtf1{\\pict\\dibitmap0\\picw2\\pich2\\picwgoal30\\pichgoal30 " + dib + "}\\par}");
    CONTAINS(bmp, "src=\"data:image/bmp;base64,Qk");
    CONTAINS(bmp, "width=\"2\"");

    // formats the renderer cannot draw, and broken data, are a placeholder: never a broken image
    const std::string wmf = render(R"rtf({\rtf1{\pict\wmetafile8\picwgoal1500\pichgoal1500 010009000003}\par})rtf");
    CONTAINS(wmf, "[image]");
    LACKS(wmf, "<img");
    CONTAINS(render(R"rtf({\rtf1{\pict\emfblip 0102030405060708}\par})rtf"), "[image]");
    CONTAINS(render(R"rtf({\rtf1{\pict\pngblip 0g0102}\par})rtf"), "[image]");            // not hex
    CONTAINS(render(R"rtf({\rtf1{\pict\pngblip 89504e470d0a1a0}\par})rtf"), "[image]");   // an odd number of digits
    CONTAINS(render(R"rtf({\rtf1{\pict\pngblip}\par})rtf"), "[image]");                  // no data
    CONTAINS(render(R"rtf({\rtf1{\pict\pngblip 0102030405}\par})rtf"), "[image]");       // not a PNG
    // the text around a picture is kept
    CONTAINS(text(pictured(R"(\pngblip)", tests::solidPng(4, 4, 0xFFFFFF))), "|");
    // the same picture in a \shppict group is shown once
    const std::string twice = "{\\rtf1{\\*\\shppict{\\pict\\pngblip " + hexOf(tests::solidPng(4, 4, 0)) + "}}{\\nonshppict{\\pict\\pngblip " +
                              hexOf(tests::solidPng(4, 4, 0)) + "}}\\par}";
    CHECK(occurrences(render(twice), "<img") == 1);
}

EVE_TEST(rich_rtf_shapes_and_boxes) {
    const std::string box = render(R"rtf({\rtf1 a{\shp{\*\shpinst{\shptxt Boxed text\par}}}b\par})rtf");
    CONTAINS(box, "border:1px solid #8c959f;padding:4px");
    CONTAINS(text(R"rtf({\rtf1 a{\shp{\*\shpinst{\shptxt Boxed text\par}}}b\par})rtf"), "Boxed text");
    // a picture in a shape
    const std::string shaped = "{\\rtf1{\\shp{\\*\\shpinst{\\sp{\\sn pib}{\\sv {\\pict\\pngblip\\picwgoal300\\pichgoal300 " +
                               hexOf(tests::solidPng(4, 4, 0x808080)) + "}}}}}\\par}";
    CONTAINS(render(shaped), "src=\"data:image/png;base64,");
    // shapes with neither text nor a picture add nothing
    LACKS(render(R"rtf({\rtf1 a{\shp{\*\shpinst{\sp{\sn shapeType}{\sv 1}}}}b\par})rtf"), "border:1px");
}
