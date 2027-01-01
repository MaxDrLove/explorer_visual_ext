#include "t_rich_render_support.h"
#include <atomic>
#include <thread>
// The rich document renderer on hand-built DOM trees: page geometry, boxes, text, links, tables, lists, wrapping and the
// scroll model. The parsers are tested elsewhere; here the tree is whatever the test builds.
namespace {
using namespace tests;
using namespace tests::richtest;

constexpr uint32_t kRed = 0xFF0000, kGreen = 0x00FF00, kBlue = 0x0000FF;
constexpr UINT kLane = 14;   // the right-hand strip a 96 dpi pane keeps free for the shell's scroll bar

// One styled block in an otherwise empty page.
Rig blockRig(const std::wstring& style, UINT width = 400, UINT height = 300, UINT dpi = 96) {
    return Rig(page(L"", el("div", {{"style", style}})), false, width, height, dpi);
}
Rig textRig(const std::wstring& style, const std::wstring& text = L"Hxg Hxg", std::string tag = "p", UINT width = 400) {
    return Rig(page(L"", el(std::move(tag), {{"style", style}}, txt(text))), false, width, 300);
}

Box blockBox(const std::wstring& style, uint32_t rgb = kRed, UINT width = 400, UINT dpi = 96) {
    return find(blockRig(style, width, 300, dpi).page().bitmap, rgb);
}

// Ink of one line of text: the rectangle of every pixel that is not the page colour.
Box textInk(const std::wstring& style, const std::wstring& text = L"Hxg Hxg", std::string tag = "p", UINT width = 400) {
    return ink(textRig(style, text, std::move(tag), width).page().bitmap, kWhite);
}

EVE_TEST(rich_render_handler_claims_markup_documents) {
    for (const char* extension : {".md", ".markdown", ".html", ".htm"}) {
        const auto doc = openEnglish(extension, bytes("plain words"));
        CHECK(doc.handler && doc.handler->name() == "RichDocumentHandler");
        CHECK(eve::HandlerRegistry{}.lookup(extension) == &eve::richDocument());
    }
    CHECK(eve::richDocument().probe(".html", bytes("<p>text</p>")));
    CHECK(!eve::richDocument().probe(".html", bytes(std::string(64, '\0'))));   // binary data is not a document
}

EVE_TEST(rich_render_page_is_a_white_sheet_the_size_of_the_pane) {
    Rig rig(page(L"", el("p", {}, txt(L"Hello"))), false, 520, 340);
    const auto sheet = rig.page();
    CHECK(sheet.bitmap.width == 520 && sheet.bitmap.height == 340);
    validate(sheet.bitmap, 2048);
    CHECK(rgbAt(sheet.bitmap, 0, 0) == kWhite && rgbAt(sheet.bitmap, 519, 339) == kWhite && rgbAt(sheet.bitmap, 519, 0) == kWhite);
    CHECK(pixel(sheet.bitmap, 5, 5)[3] == 255);   // an opaque page
    CHECK(!ink(sheet.bitmap, kWhite).empty());
    CHECK(sheet.total == 0 && sheet.first == 0);   // one short paragraph does not scroll

    rig.pane(100, 100);   // panes are clamped: never smaller than 240 x 160
    CHECK(rig.page().bitmap.width == 240 && rig.page().bitmap.height == 160);
    rig.pane(3000, 3000);
    CHECK(rig.page().bitmap.width == 2048 && rig.page().bitmap.height == 2048);
}

EVE_TEST(rich_render_blank_document_still_draws_a_page) {
    Rig rig(page(L""));
    const auto sheet = rig.page();
    CHECK(sheet.bitmap.width == 400 && sheet.bitmap.height == 300);
    CHECK(rgbAt(sheet.bitmap, 200, 150) == kWhite && ink(sheet.bitmap, kWhite).empty());
    Rig bare(page(L"", txt(L"   \n  ")));
    CHECK(ink(bare.page().bitmap, kWhite).empty());
}

EVE_TEST(rich_render_boxes_keep_their_css_size_and_scale_with_the_dpi) {
    struct Case { UINT dpi; int x, y, w, h; };
    for (const Case c : {Case{96, 16, 12, 100, 40}, Case{144, 24, 18, 150, 60}, Case{192, 32, 24, 200, 80}}) {
        const auto box = blockBox(L"width:100px;height:40px;background:#ff0000", kRed, 400, c.dpi);
        CHECK(box.left == c.x && box.top == c.y && box.width() == c.w && box.height() == c.h);
    }
}

EVE_TEST(rich_render_a_block_without_margins_reaches_both_edges_of_the_pane) {
    Rig rig(page(L"body{margin:0}", el("div", {{"style", L"height:10px;background:#ff0000"}})));
    const auto bar = find(rig.page().bitmap, kRed);
    CHECK(bar.left == 0 && bar.right == 399 && bar.top == 0 && bar.height() == 10);   // the shell's strip is painted too
    rig.pane(600, 300);
    CHECK(find(rig.page().bitmap, kRed).width() == 600);
}

EVE_TEST(rich_render_vertical_margins_collapse_between_siblings) {
    Rig rig(page(L"body{margin:0}", el("div", {{"style", L"height:20px;margin:10px 0;background:#ff0000"}}),
                 el("div", {{"style", L"height:20px;margin:10px 0;background:#0000ff"}}),
                 el("div", {{"style", L"height:20px;margin:0 0 30px;background:#00ff00"}})));
    const auto bmp = rig.page().bitmap;
    const auto a = find(bmp, kRed), b = find(bmp, kBlue), c = find(bmp, kGreen);
    CHECK(a.top == 10 && a.height() == 20);
    CHECK(b.top - a.bottom - 1 == 10);   // 10 + 10 collapses to 10
    CHECK(c.top - b.bottom - 1 == 10);
}

EVE_TEST(rich_render_padding_border_and_background_paint_exactly) {
    auto frame = blockBox(L"width:50px;height:30px;border:2px solid #0000ff;background:#ff0000", kBlue);
    CHECK(frame.width() == 54 && frame.height() == 34);
    auto fill = blockBox(L"width:50px;height:30px;border:2px solid #0000ff;background:#ff0000");
    CHECK(fill.width() == 50 && fill.height() == 30 && fill.left == frame.left + 2);

    const auto padded = blockBox(L"width:40px;height:20px;padding:5px 10px;background:#ff0000");   // the background covers the padding
    CHECK(padded.width() == 60 && padded.height() == 30);

    const auto sized = blockBox(L"box-sizing:border-box;width:50px;height:30px;padding:4px;border:1px solid #0000ff", kBlue);
    CHECK(sized.width() == 50 && sized.height() == 30);

    const auto rounded = blockRig(L"width:50px;height:30px;border-radius:12px;background:#ff0000").page().bitmap;
    const auto shape = find(rounded, kRed);
    CHECK(rgbAt(rounded, UINT(shape.left), UINT(shape.top)) == kWhite);                                 // the corner is cut away
    CHECK(rgbAt(rounded, UINT(shape.left + 25), UINT(shape.top)) == kRed);                              // the top edge is straight
    CHECK(rgbAt(rounded, UINT(shape.left), UINT(shape.top + 15)) == kRed);
}

EVE_TEST(rich_render_border_styles_dash_the_line) {
    const auto topRow = [](const std::wstring& style) {
        const auto bmp = blockRig(L"width:80px;height:10px;border:2px " + style + L" #0000ff").page().bitmap;
        const auto box = find(bmp, kBlue, 40);
        size_t blue = 0;
        for (int x = box.left; x <= box.right; ++x) blue += within(rgbAt(bmp, UINT(x), UINT(box.top)), kBlue, 40) ? 1 : 0;
        return std::pair{blue, size_t(box.width())};
    };
    const auto solid = topRow(L"solid"), dashed = topRow(L"dashed"), dotted = topRow(L"dotted");
    CHECK(solid.first == solid.second);
    CHECK(dashed.first > 20 && dashed.first < dashed.second * 9 / 10);
    CHECK(dotted.first > 10 && dotted.first < dotted.second * 7 / 10);
    CHECK(blockBox(L"width:80px;height:10px;border:2px none #0000ff", kBlue).empty());
    CHECK(blockBox(L"width:80px;height:10px;border:0 solid #0000ff", kBlue).empty());
}

EVE_TEST(rich_render_headings_are_larger_than_body_text) {
    const auto body = textInk(L"").height(), h1 = textInk(L"", L"Hxg Hxg", "h1").height(), h2 = textInk(L"", L"Hxg Hxg", "h2").height(),
               h3 = textInk(L"", L"Hxg Hxg", "h3").height();
    CHECK(h1 > h2 && h2 > h3 && h3 > body && body >= 9);
    CHECK(textInk(L"", L"Hxg Hxg", "h1").top > 12);   // margins push a heading down
}

EVE_TEST(rich_render_text_follows_colour_size_weight_and_decoration) {
    CHECK(find(textRig(L"color:#ff0000").page().bitmap, kRed).count > 40);
    CHECK(find(textRig(L"").page().bitmap, 0x24292F).count > 40);   // the light page's text
    CHECK(find(textRig(L"color:#f00").page().bitmap, kRed).count > 40);
    CHECK(find(textRig(L"color:rgb(0,0,255)").page().bitmap, kBlue).count > 40);

    const auto normal = textInk(L"font-size:13px").height(), large = textInk(L"font-size:26px").height();
    CHECK(large > normal * 17 / 10 && large < normal * 23 / 10);
    CHECK(textInk(L"font-size:2em").height() == large);

    const auto thin = find(textRig(L"color:#ff0000;font-weight:400").page().bitmap, kRed, 120).count,
               heavy = find(textRig(L"color:#ff0000;font-weight:700").page().bitmap, kRed, 120).count;
    CHECK(heavy > thin * 11 / 10);

    CHECK(lineRows(textRig(L"color:#ff0000").page().bitmap, kRed, 20).empty());   // no underline by default
    CHECK(lineRows(textRig(L"color:#ff0000;text-decoration:underline").page().bitmap, kRed, 20).size() == 1);   // one crisp line
    CHECK(lineRows(textRig(L"color:#ff0000;text-decoration:line-through").page().bitmap, kRed, 20).size() == 1);
    const auto under = lineRows(textRig(L"color:#ff0000;text-decoration:underline").page().bitmap, kRed, 20),
               through = lineRows(textRig(L"color:#ff0000;text-decoration:line-through").page().bitmap, kRed, 20);
    CHECK(!under.empty() && !through.empty() && under[0] > through[0] + 3);   // the underline lies below the strike-through

    CHECK(textInk(L"text-transform:uppercase", L"iiii").width() == textInk(L"", L"IIII").width());
    CHECK(textInk(L"letter-spacing:10px", L"abcd").width() > textInk(L"", L"abcd").width() + 25);
    CHECK(textInk(L"text-transform:lowercase", L"IIII").width() == textInk(L"", L"iiii").width());
}

EVE_TEST(rich_render_text_aligns_within_its_block) {
    const auto left = textInk(L"text-align:left", L"Hxg"), right = textInk(L"text-align:right", L"Hxg"),
               centre = textInk(L"text-align:center", L"Hxg");
    CHECK(left.left < 25);
    CHECK(right.right > 400 - int(kLane) - 25 && right.right <= 400 - int(kLane) - 16);
    CHECK(std::abs((centre.left + centre.right) / 2 - 200 + int(kLane) / 2) < 6);   // the layout column is 386 px wide, inside 16 px margins
}

EVE_TEST(rich_render_inline_elements_keep_a_single_line) {
    Rig rig(page(L"", el("p", {}, txt(L"plain "), el("b", {}, txt(L"bold ")), el("i", {}, txt(L"italic ")),
                         el("code", {}, txt(L"code ")), el("span", {{"style", L"color:#ff0000"}}, txt(L"red")))));
    const auto bmp = rig.page().bitmap;
    const auto row = ink(bmp, kWhite);
    CHECK(row.height() < 24);                        // all on one line
    CHECK(find(bmp, kRed).count > 20);
    CHECK(find(bmp, 0xEFF1F3, 8).count > 30);        // the inline code chip has a tinted background
}

EVE_TEST(rich_render_line_breaks_and_preformatted_text_keep_their_lines) {
    Rig breaks(page(L"", el("p", {}, txt(L"a"), el("br", {}), txt(L"b"), el("br", {}), txt(L"c"))));
    CHECK(ink(breaks.page().bitmap, kWhite).height() > 35);   // three lines, one pitch of 20 px apart

    const auto panelOf = [](const std::wstring& text) {
        Rig rig(page(L"", el("pre", {}, txt(text))));
        const auto bmp = rig.page().bitmap;
        const auto panel = find(bmp, 0xF6F8FA);
        const Region inside{UINT(panel.left) + 6, UINT(panel.top) + 6, UINT(panel.right) - 5, UINT(panel.bottom) - 5};
        return std::pair{panel, ink(bmp, 0xF6F8FA, 0, inside)};
    };
    CHECK(panelOf(L"a\nb\nc").first.height() - panelOf(L"a").first.height() >= 30);
    CHECK(panelOf(L"        x").second.left > panelOf(L"x").second.left + 40);   // spaces are kept

    const std::wstring sentence = L"alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu nu xi omicron";
    const auto one = textInk(L"", L"alpha beta").height();
    CHECK(textInk(L"white-space:nowrap", sentence).height() <= one + 1);   // never wraps; the pane clips it
    CHECK(textInk(L"", sentence).height() > 2 * one);
}

EVE_TEST(rich_render_a_narrow_pane_wraps_text_and_keeps_the_lane_free) {
    std::wstring words;
    for (int i = 0; i < 30; ++i) words += L"word" + std::to_wstring(i) + L" ";
    Rig wide(page(L"", el("p", {}, txt(words))), false, 800, 600);
    Rig narrow(page(L"", el("p", {}, txt(words))), false, 240, 600);
    const auto wideInk = ink(wide.page().bitmap, kWhite), narrowInk = ink(narrow.page().bitmap, kWhite);
    CHECK(narrowInk.height() > wideInk.height() * 25 / 10);
    CHECK(narrowInk.right < 240 - int(kLane));                       // nothing reaches the scroll bar strip
    CHECK(ink(narrow.page().bitmap, kWhite, 0, {240 - kLane, 0, 240, 600}).empty());
}

EVE_TEST(rich_render_a_word_wider_than_the_pane_breaks_instead_of_overflowing) {
    Rig rig(page(L"", el("p", {}, txt(std::wstring(400, L'W')))), false, 240, 400);
    const auto bmp = rig.page().bitmap;
    const auto all = ink(bmp, kWhite);
    CHECK(all.height() > 40 && all.right < 240 - int(kLane));
    const auto clipped = textInk(L"overflow-wrap:normal;word-break:normal", std::wstring(60, L'W'), "p", 240);
    CHECK(clipped.right < 240);   // never paints outside the bitmap, whatever the wrapping mode
}

EVE_TEST(rich_render_links_are_blue_and_underlined_and_plain_anchors_are_not) {
    Rig rig(page(L"", el("p", {}, txt(L"Plain "), el("a", {{"href", L"https://example.com/"}}, txt(L"linked text")))));
    const auto bmp = rig.page().bitmap;
    CHECK(find(bmp, 0x0969DA).count > 30);      // the link colour
    CHECK(find(bmp, 0x24292F).count > 20);      // and the body text
    CHECK(!lineRows(bmp, 0x0969DA, 25).empty());   // the underline
    Rig bare(page(L"", el("p", {}, el("a", {{"name", L"top"}}, txt(L"anchor without href")))));
    CHECK(find(bare.page().bitmap, 0x0969DA).empty());
    Rig styled(page(L"a{color:#ff0000;text-decoration:none}", el("p", {}, el("a", {{"href", L"#x"}}, txt(L"styled link")))));
    CHECK(find(styled.page().bitmap, kRed).count > 30 && lineRows(styled.page().bitmap, kRed, 25).empty());
}

EVE_TEST(rich_render_lists_draw_markers_and_numbers) {
    const auto list = [](const std::wstring& style, const std::string& tag = "ul", Attrs attributes = {}, size_t items = 3) {
        attributes.push_back({"style", style});
        auto container = eve::rich::makeElement(tag, std::move(attributes));
        for (size_t i = 0; i < items; ++i) container->add(el("li", {}, txt(L"list item")));
        return Rig(page(L"", std::move(container)));
    };
    const auto none = ink(list(L"list-style:none").page().bitmap, kWhite);
    const auto disc = ink(list(L"").page().bitmap, kWhite);
    CHECK(none.left > 30 && disc.left < none.left - 6);   // the bullet sits left of the text
    CHECK(disc.height() == none.height());                  // and adds no height
    const auto numbered = ink(list(L"", "ol").page().bitmap, kWhite);
    CHECK(numbered.left < none.left - 6);

    const auto bmp = list(L"", "ol", {{"start", L"9"}}, 2).page().bitmap;
    const auto markers = ink(bmp, kWhite, 0, {0, 0, UINT(none.left) - 3, 300});
    const UINT middle = UINT((markers.top + markers.bottom) / 2);
    const auto nine = ink(bmp, kWhite, 0, {0, 0, UINT(none.left) - 3, middle}), ten = ink(bmp, kWhite, 0, {0, middle + 1, UINT(none.left) - 3, 300});
    CHECK(!nine.empty() && !ten.empty() && ten.left < nine.left - 3);   // "10." is wider than "9.", both end at the text

    const auto nested = Rig(page(L"", el("ul", {}, el("li", {}, txt(L"outer"), el("ul", {}, el("li", {}, txt(L"inner")))))));
    const auto both = nested.page().bitmap;
    const auto all = ink(both, kWhite);
    const UINT half = UINT((all.top + all.bottom) / 2);
    const auto outer = ink(both, kWhite, 0, {0, 0, UINT_MAX, half}), inner = ink(both, kWhite, 0, {0, half, UINT_MAX, UINT_MAX});
    CHECK(all.height() > 28 && inner.left > outer.left + 10);   // the inner list is indented and sits below its parent item
}

EVE_TEST(rich_render_tables_draw_collapsed_borders_on_a_grid) {
    const auto cell = [](const wchar_t* text) { return el("td", {{"style", L"border:1px solid #ff0000;height:20px"}}, txt(text)); };
    Rig rig(page(L"", el("table", {{"style", L"border-collapse:collapse;width:200px"}},
                         el("tr", {}, cell(L"a"), cell(L"b")), el("tr", {}, cell(L"c"), cell(L"d")))));
    const auto bmp = rig.page().bitmap;
    CHECK(lineRows(bmp, kRed, 190).size() == 3);      // top, shared middle and bottom borders
    CHECK(lineColumns(bmp, kRed, 40).size() == 3);
    CHECK(find(bmp, kRed).width() == 200);

    Rig apart(page(L"", el("table", {{"style", L"border-collapse:separate;border-spacing:6px;width:200px"}},
                          el("tr", {}, cell(L"a"), cell(L"b")), el("tr", {}, cell(L"c"), cell(L"d")))));
    CHECK(lineRows(apart.page().bitmap, kRed, 80).size() == 4);   // every cell keeps its own frame
    CHECK(lineColumns(apart.page().bitmap, kRed, 15).size() == 4);
}

EVE_TEST(rich_render_tables_size_columns_from_widths_and_content) {
    const auto table = [](const std::wstring& tableStyle, const std::wstring& first, const std::wstring& second) {
        return Rig(page(L"td{padding:0}", el("table", {{"style", L"border-spacing:0;" + tableStyle}},
                                     el("tr", {}, el("td", {{"style", first}}, txt(L"x")), el("td", {{"style", second}}, txt(L"y"))))));
    };
    auto bmp = table(L"width:300px", L"width:100px;background:#ff0000", L"background:#0000ff").page().bitmap;
    CHECK(find(bmp, kRed).width() == 100 && find(bmp, kBlue).width() == 200);
    bmp = table(L"width:300px", L"width:25%;background:#ff0000", L"background:#0000ff").page().bitmap;
    CHECK(find(bmp, kRed).width() == 75 && find(bmp, kBlue).width() == 225);
    bmp = table(L"", L"background:#ff0000", L"background:#0000ff").page().bitmap;   // shrink-to-fit: the text decides
    CHECK(find(bmp, kRed).width() < 20 && find(bmp, kBlue).width() < 20 && find(bmp, kRed).height() >= 13);
}

EVE_TEST(rich_render_table_rows_and_sections_follow_the_cascade) {
    const auto row = [](const wchar_t* a, const wchar_t* b) { return el("tr", {}, el("td", {}, txt(a)), el("td", {}, txt(b))); };
    Rig rig(page(L"table{border-spacing:0;width:200px} td{padding:0;height:20px} tr:nth-child(even) td{background:#ff0000} thead td{background:#0000ff}",
                 el("table", {}, el("thead", {}, row(L"h", L"h")), el("tbody", {}, row(L"a", L"b"), row(L"c", L"d"), row(L"e", L"f")))));
    const auto bmp = rig.page().bitmap;
    const auto header = find(bmp, kBlue), even = find(bmp, kRed);
    CHECK(header.width() == 200 && header.height() == 20);
    CHECK(even.width() == 200 && even.height() == 20);                                                   // only tbody row 2 of 3 is even
    CHECK(even.top == header.bottom + 1 + 20);
}

EVE_TEST(rich_render_table_captions_and_spans_lay_out) {
    Rig rig(page(L"td{padding:0;height:20px;border-spacing:0} table{border-spacing:0;width:200px}",
                 el("table", {}, el("caption", {}, txt(L"Caption text")),
                   el("tr", {}, el("td", {{"colspan", L"2"}, {"style", L"background:#ff0000"}}, txt(L"wide"))),
                   el("tr", {}, el("td", {{"style", L"background:#00ff00"}}, txt(L"a")), el("td", {{"style", L"background:#0000ff"}}, txt(L"b"))))));
    const auto bmp = rig.page().bitmap;
    const auto top = find(bmp, kRed), left = find(bmp, kGreen), right = find(bmp, kBlue);
    CHECK(top.width() == 200 && left.width() + right.width() == 200 && left.top > top.bottom);
    CHECK(top.top > 12 + 10);   // the caption sits above the first row

    Rig rowspan(page(L"table{border-spacing:0;width:200px} td{padding:0;height:20px}",
                     el("table", {}, el("tr", {}, el("td", {{"rowspan", L"2"}, {"style", L"background:#ff0000"}}, txt(L"tall")),
                                        el("td", {{"style", L"background:#00ff00"}}, txt(L"a"))),
                       el("tr", {}, el("td", {{"style", L"background:#0000ff"}}, txt(L"b"))))));
    const auto spanned = find(rowspan.page().bitmap, kRed), first = find(rowspan.page().bitmap, kGreen), second = find(rowspan.page().bitmap, kBlue);
    CHECK(spanned.height() == first.height() + second.height() && spanned.right < first.left);
}

EVE_TEST(rich_render_scrolling_reports_rows_and_keeps_the_position_inside_the_document) {
    Tree tree = page(L"");
    auto& body = *tree.root->children[0]->children[1];
    for (int i = 0; i < 60; ++i) body.add(el("p", {}, txt(L"Paragraph number " + std::to_wstring(i))));
    Rig rig(std::move(tree));
    const auto top = rig.page(0);
    CHECK(top.first == 0 && top.visible == 15 && top.total > top.visible + 20);
    const auto middle = rig.page(10);
    CHECK(middle.first == 10 && middle.visible == top.visible && middle.total == top.total);
    const auto last = rig.page(100000);
    CHECK(last.first == top.total - top.visible);   // clamped: the last screenful is the last rows
    CHECK(rig.page(top.total - top.visible).first == last.first);

    // A screenful further down shows the same pixels, moved up by the rows it skipped.
    const size_t rows = 3;
    const auto shifted = rig.page(rows);
    const UINT rowHeight = 20;
    CHECK(!sameBits(top.bitmap, shifted.bitmap));
    bool same = true;
    for (UINT y = 0; y + rows * rowHeight < 300 && same; ++y)
        for (UINT x = 0; x < 400 - kLane && same; ++x)
            same = rgbAt(shifted.bitmap, x, y) == rgbAt(top.bitmap, x, y + UINT(rows) * rowHeight);
    CHECK(same);
}

EVE_TEST(rich_render_scroll_rows_scale_with_the_dpi) {
    Tree tree = page(L"");
    auto& body = *tree.root->children[0]->children[1];
    for (int i = 0; i < 80; ++i) body.add(el("p", {}, txt(L"Row " + std::to_wstring(i))));
    Rig rig(std::move(tree), false, 400, 300, 144);
    const auto sheet = rig.page();
    CHECK(sheet.visible == 10);   // 30 px rows at 144 dpi
    CHECK(sheet.total > 40);
    rig.pane(400, 300, 192);
    CHECK(rig.page().visible == 7);
}

EVE_TEST(rich_render_short_documents_do_not_scroll_and_clamp_any_request) {
    Rig rig(page(L"", el("p", {}, txt(L"short"))));
    for (size_t first : {size_t(0), size_t(1), size_t(50), ~size_t(0)}) {
        const auto sheet = rig.page(first);
        CHECK(sheet.first == 0 && sheet.total == 0);
    }
}

EVE_TEST(rich_render_repeated_renders_agree_and_a_theme_switch_lays_out_again) {
    Rig rig(page(L"", el("h1", {}, txt(L"Title")), el("p", {}, txt(L"Some body text with a "), el("a", {{"href", L"#"}}, txt(L"link")))));
    const auto one = rig.page().bitmap, two = rig.page().bitmap;
    CHECK(sameBits(one, two));
    rig.theme(eve::Theme::dark);
    const auto dark = rig.page().bitmap;
    CHECK(!sameBits(one, dark));
    rig.theme(eve::Theme::light);
    CHECK(sameBits(one, rig.page().bitmap));
    rig.pane(640, 400);
    CHECK(rig.page().bitmap.width == 640);
    rig.pane(400, 300);
    CHECK(sameBits(one, rig.page().bitmap));
}

EVE_TEST(rich_render_the_same_document_renders_from_the_shell_thread_pool) {
    Rig rig(page(L"", el("p", {}, txt(L"threads"))));
    const auto expected = rig.page().bitmap;
    std::atomic<int> failures{0};
    std::vector<std::thread> workers;
    for (int i = 0; i < 3; ++i)
        workers.emplace_back([&] {
            try {
                Rig copy(page(L"", el("p", {}, txt(L"threads"))));
                if (!sameBits(copy.page().bitmap, expected)) ++failures;
            } catch (...) {
                ++failures;
            }
        });
    for (auto& worker : workers) worker.join();
    CHECK(failures == 0);
}
}  // namespace
