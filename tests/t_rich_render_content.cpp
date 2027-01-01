#include "t_rich_render_support.h"
// What the rich document renderer draws for real content, on hand-built trees: Markdown styling, code blocks, the dark
// theme policy, images, embedded objects, form controls, layout modes, scripts, thumbnails and properties.
namespace {
using namespace tests;
using namespace tests::richtest;
using eve::Theme;

constexpr uint32_t kRed = 0xFF0000, kGreen = 0x00FF00, kBlue = 0x0000FF;
constexpr uint32_t kText = 0x24292F, kMuted = 0x57606A, kLink = 0x0969DA, kPanel = 0xF6F8FA, kRule = 0xD0D7DE, kSoft = 0xD8DEE4;
constexpr uint32_t kKeyword = 0xCF222E, kType = 0x953800, kString = 0x0A3069, kNumber = 0x0550AE, kComment = 0x6E7781, kFunction = 0x8250DF;
constexpr uint32_t kDarkPanel = 0x161B22, kDarkText = 0xE6EDF3, kDarkLink = 0x58A6FF, kDarkKeyword = 0xFF7B72;

Rig markdownRig(Tree tree, Theme theme = Theme::light, UINT width = 400, UINT height = 300) {
    return Rig(std::move(tree), true, width, height, 96, theme);
}
Rig htmlRig(Tree tree, Theme theme = Theme::light, UINT width = 400, UINT height = 300, UINT dpi = 96) {
    return Rig(std::move(tree), false, width, height, dpi, theme);
}

Tree codeBlock(const std::wstring& language, const std::wstring& source) {
    Attrs attributes;
    if (!language.empty()) attributes.push_back({"class", L"language-" + language});
    return page(L"", el("pre", {}, el("code", std::move(attributes), txt(source))));
}

// ---- Markdown styling -----------------------------------------------------------------------------------------------
EVE_TEST(rich_render_markdown_blockquote_is_a_grey_bar_with_muted_text) {
    const auto sheet = markdownRig(page(L"", el("blockquote", {}, el("p", {}, txt(L"Quoted words"))))).page().bitmap;
    const auto bar = lineColumns(sheet, kRule, 12);
    CHECK(bar.size() == 3 && bar.front() == 16);
    const auto words = find(sheet, kMuted, 40, Region{.left = static_cast<UINT>(bar.back() + 1)});
    CHECK(words.count > 20);
    CHECK(words.left >= bar.back() + 12);   // the quote is indented from its bar
    CHECK(find(sheet, kText, 16).empty());   // and muted throughout
}

EVE_TEST(rich_render_markdown_headings_get_a_thin_rule_and_thematic_breaks_a_thick_one) {
    const auto sheet = markdownRig(page(L"", el("h1", {}, txt(L"Title")), el("p", {}, txt(L"Text")), el("hr", {}), el("h2", {}, txt(L"Sub")))).page().bitmap;
    const auto thin = lineRows(sheet, kSoft, 300), thick = lineRows(sheet, kRule, 300);
    CHECK(thin.size() == 2);
    CHECK(thick.size() == 4 && thick.back() - thick.front() == 3);
    CHECK(thin.front() < thick.front() && thin.back() > thick.back());
}

EVE_TEST(rich_render_fenced_code_is_a_rounded_panel_with_syntax_colours) {
    const auto sheet = markdownRig(codeBlock(L"cpp", L"// note\nint main() { return 42; }\nconst char* s = \"text\";\n")).page().bitmap;
    const auto panel = find(sheet, kPanel);
    CHECK_CLOSE(panel.left, 16, 0);
    CHECK_CLOSE(panel.width(), 354, 1);
    CHECK(rgbAt(sheet, static_cast<UINT>(panel.left), static_cast<UINT>(panel.top)) == kWhite);   // the corner is rounded away
    const Region inside{static_cast<UINT>(panel.left), static_cast<UINT>(panel.top), static_cast<UINT>(panel.right), static_cast<UINT>(panel.bottom)};
    for (const uint32_t colour : {kKeyword, kType, kString, kNumber, kComment, kFunction})
        CHECK_MSG(find(sheet, colour, 24, inside).count >= 6, std::format("colour {:06X}", colour));
    // The comment is alone on the first line (12 px of padding, then 17 px of line): no plain text colour there.
    const Region firstLine{inside.left, inside.top, inside.right, static_cast<UINT>(panel.top + 29)};
    CHECK(find(sheet, kComment, 24, firstLine).count >= 6);
    CHECK(find(sheet, kText, 24, firstLine).empty());
}

EVE_TEST(rich_render_code_without_a_language_stays_plain) {
    const auto sheet = htmlRig(codeBlock(L"", L"int main() { return 42; }\n")).page().bitmap;
    CHECK(find(sheet, kKeyword, 24).empty() && find(sheet, kNumber, 24).empty());
    CHECK(find(sheet, kText, 24).count > 20);
    CHECK(find(sheet, kPanel).width() > 300);
    CHECK(lineRows(sheet, kSoft, 300).size() == 2);   // the 1 px frame of a plain HTML <pre>
    const auto unknown = markdownRig(codeBlock(L"klingon", L"return 42;\n")).page().bitmap;
    CHECK(find(unknown, kKeyword, 24).empty());   // a language nobody knows is plain too
}

EVE_TEST(rich_render_diff_code_tints_added_and_removed_lines) {
    const auto sheet = markdownRig(codeBlock(L"diff", L"@@ -1,2 +1,2 @@\n-removed line\n+added line\n same line\n")).page().bitmap;
    const auto removed = find(sheet, 0xFFEBE9), added = find(sheet, 0xE6FFEC);
    CHECK(removed.width() >= 340 && added.width() >= 340);   // the tint spans the whole panel
    CHECK_CLOSE(removed.height(), 17, 2);
    CHECK_CLOSE(added.top - removed.bottom, 1, 0);
    CHECK(find(sheet, 0x82071E, 24, Region{.top = static_cast<UINT>(removed.top), .bottom = static_cast<UINT>(removed.bottom + 1)}).count > 10);
    CHECK(find(sheet, 0x116329, 24, Region{.top = static_cast<UINT>(added.top), .bottom = static_cast<UINT>(added.bottom + 1)}).count > 10);
}

EVE_TEST(rich_render_task_list_items_draw_checkboxes) {
    const auto item = [](bool checked, const wchar_t* text) {
        Attrs box{{"type", L"checkbox"}, {"disabled", L""}};
        if (checked) box.push_back({"checked", L""});
        return el("li", {{"class", L"task-list-item"}}, el("input", std::move(box)), txt(text));
    };
    const auto sheet = markdownRig(page(L"", el("ul", {}, item(true, L" Done"), item(false, L" Open")))).page().bitmap;
    const Region gutter{0, 0, 40, 300};
    const auto on = find(sheet, kLink, 24, gutter), off = find(sheet, kComment, 24, gutter);
    CHECK(on.count > 100);
    CHECK_CLOSE(on.width(), on.height(), 1);
    CHECK(on.width() >= 11 && on.width() <= 16);
    CHECK_CLOSE(off.width(), on.width(), 1);
    CHECK(off.top > on.bottom);
    const Region tick{static_cast<UINT>(on.left + 2), static_cast<UINT>(on.top + 2), static_cast<UINT>(on.right - 1), static_cast<UINT>(on.bottom - 1)};
    CHECK(find(sheet, kWhite, 90, tick).count > 8);   // the tick
    CHECK(find(sheet, kWhite, 90, Region{static_cast<UINT>(off.left + 2), static_cast<UINT>(off.top + 2), static_cast<UINT>(off.right - 1), static_cast<UINT>(off.bottom - 1)}).count > 40);   // an empty box is white inside
}

// ---- The dark theme policy ------------------------------------------------------------------------------------------
Tree plainPage() { return page(L"", el("p", {}, txt(L"Plain words with a "), el("a", {{"href", L"x"}}, txt(L"link")), txt(L"."))); }

EVE_TEST(rich_render_documents_without_css_follow_the_theme) {
    const auto light = htmlRig(plainPage()).page().bitmap;
    CHECK(rgbAt(light, 0, 0) == kWhite);
    CHECK(find(light, kText, 24).count > 20 && find(light, kLink, 24).count > 10);
    const auto dark = htmlRig(plainPage(), Theme::dark).page().bitmap;
    CHECK(rgbAt(dark, 0, 0) == kDarkPage && rgbAt(dark, 399, 299) == kDarkPage);
    CHECK(find(dark, kDarkText, 24).count > 20 && find(dark, kDarkLink, 24).count > 10);
    CHECK(find(dark, kLink, 8).empty());   // the light theme's link colour is gone
}

EVE_TEST(rich_render_dark_theme_keeps_pages_that_bring_their_own_paper_readable) {
    const auto canvasOf = [](const std::wstring& css) {
        return rgbAt(htmlRig(page(css, el("p", {}, txt(L"Words"))), Theme::dark).page().bitmap, 0, 0);
    };
    CHECK(canvasOf(L"body{background:#ffffff;color:#222222}") == kWhite);   // light paper stays
    CHECK(canvasOf(L"html{background:#fafafa}") == 0xFAFAFA);
    CHECK(canvasOf(L"p{color:#222222}") == kWhite);   // styled without a canvas: shown on white, where its dark text reads
    CHECK(canvasOf(L"body{background:#102030;color:#eeeeee}") == 0x102030);   // a dark canvas stays
    CHECK(canvasOf(L"") == kDarkPage);
    // Colours set inline count as styling too.
    const auto inlineStyled = htmlRig(page(L"", el("p", {{"style", L"color:#222222"}}, txt(L"Words"))), Theme::dark).page().bitmap;
    CHECK(rgbAt(inlineStyled, 0, 0) == kWhite && find(inlineStyled, 0x222222, 24).count > 10);
    const auto aligned = htmlRig(page(L"", el("p", {{"style", L"text-align:center"}}, txt(L"Words"))), Theme::dark).page().bitmap;
    CHECK(rgbAt(aligned, 0, 0) == kDarkPage);   // layout-only styling keeps the theme
}

EVE_TEST(rich_render_color_scheme_media_queries_follow_the_theme) {
    const std::wstring css = L"body{background:#ffffff;color:#000000} @media (prefers-color-scheme: dark){body{background:#123456;color:#ffffff}}";
    const auto make = [&] { return page(css, el("p", {}, txt(L"Adaptive words"))); };
    const auto light = htmlRig(make()).page().bitmap, dark = htmlRig(make(), Theme::dark).page().bitmap;
    CHECK(rgbAt(light, 0, 0) == kWhite && find(light, 0x000000, 24).count > 20);
    CHECK(rgbAt(dark, 0, 0) == 0x123456 && find(dark, kWhite, 24, Region{.left = 16, .top = 12, .right = 300, .bottom = 40}).count > 20);
}

EVE_TEST(rich_render_markdown_code_and_quotes_switch_to_the_dark_palette) {
    const auto sheet = markdownRig(codeBlock(L"cpp", L"return 1;\n"), Theme::dark).page().bitmap;
    const auto panel = find(sheet, kDarkPanel);
    CHECK(panel.width() >= 340 && panel.height() > 20);
    CHECK(find(sheet, kDarkKeyword, 24).count >= 6);
    CHECK(find(sheet, kKeyword, 24).empty());
    const auto quote = markdownRig(page(L"", el("blockquote", {}, el("p", {}, txt(L"Quoted")))), Theme::dark).page().bitmap;
    CHECK(lineColumns(quote, 0x30363D, 12).size() == 3);
}

// ---- Images -----------------------------------------------------------------------------------------------------------
Rig imageRig(const std::wstring& attributes, UINT dpi = 96) {
    const auto uri = dataUri(solidPng(20, 10, 0x00AA00));
    Attrs list{{"src", uri}};
    if (attributes.find(L"width") != std::wstring::npos) list.push_back({"width", L"40"});
    if (attributes.find(L"style") != std::wstring::npos) list.push_back({"style", L"max-width:10px"});
    return htmlRig(page(L"", el("p", {}, el("img", std::move(list)))), Theme::light, 400, 300, dpi);
}

EVE_TEST(rich_render_data_uri_images_are_drawn_sharp_at_their_natural_size) {
    const auto natural = find(imageRig(L"").page().bitmap, 0x00AA00);
    CHECK(natural.width() == 20 && natural.height() == 10 && natural.count == 200);
    const auto scaled = find(imageRig(L"width").page().bitmap, 0x00AA00);
    CHECK(scaled.width() == 40 && scaled.height() == 20);   // the height follows the aspect ratio
    const auto capped = find(imageRig(L"style").page().bitmap, 0x00AA00);
    CHECK(capped.width() == 10 && capped.height() == 5);
    const auto sharp = find(imageRig(L"", 144).page().bitmap, 0x00AA00);
    CHECK(sharp.width() == 30 && sharp.height() == 15);   // CSS pixels scale with the DPI
}

EVE_TEST(rich_render_jpeg_data_uris_decode) {
    const auto uri = dataUri(solidJpeg(24, 16, 90), L"image/jpeg");
    const auto sheet = htmlRig(page(L"", el("p", {}, el("img", {{"src", uri}})))).page().bitmap;
    const auto grey = find(sheet, 0x5A5A5A, 6);
    CHECK(grey.width() == 24 && grey.height() == 16);
}

Buffer hugePng(uint32_t width, uint32_t height) {
    const auto chunk = [](std::string_view type, std::string_view data) {
        Buffer c(12 + data.size());
        putBE(c, 0, data.size());
        std::memcpy(c.data() + 4, type.data(), 4);
        std::memcpy(c.data() + 8, data.data(), data.size());
        putBE(c, 8 + data.size(), mz_crc32(0, reinterpret_cast<const BYTE*>(c.data() + 4), static_cast<size_t>(4 + data.size())));
        return c;
    };
    std::string header(13, '\0');
    for (int i = 0; i < 4; ++i) {
        header[static_cast<size_t>(i)] = static_cast<char>(width >> (24 - 8 * i));
        header[static_cast<size_t>(4 + i)] = static_cast<char>(height >> (24 - 8 * i));
    }
    header[8] = 8;
    header[9] = 6;
    return join({buffer("\x89PNG\r\n\x1a\n"), chunk("IHDR", header), chunk("IDAT", std::string(16, '\x55')), chunk("IEND", "")});
}

EVE_TEST(rich_render_images_that_cannot_load_become_labelled_placeholders) {
    const std::vector<std::wstring> sources{L"https://example.com/logo.png", L"file:///C:/Windows/win.ini", L"logo.png", L"",
                                            L"data:image/png;base64,@@@@", L"data:text/plain;base64,AAAA", L"data:image/png;base64,AAAA",
                                            dataUri(hugePng(30000, 30000))};
    size_t index = 0;
    for (const auto& source : sources) {
        const auto sheet = htmlRig(page(L"", el("p", {}, el("img", {{"src", source}, {"alt", L"Company logo"}})))).page().bitmap;
        validate(sheet, 2048);
        const auto chip = ink(sheet, kWhite, 2);
        CHECK_MSG(chip.width() > 60 && chip.height() >= 16, std::format("source #{}", index));
        ++index;
    }
    // Without alt text the placeholder still exists.
    const auto bare = htmlRig(page(L"", el("p", {}, el("img", {{"src", L"x.png"}})))).page().bitmap;
    CHECK(!ink(bare, kWhite, 2).empty());
}

EVE_TEST(rich_render_embedded_content_is_drawn_as_labelled_boxes) {
    struct Case { const char* tag; int width, height; };
    for (const Case c : {Case{"iframe", 300, 150}, Case{"video", 300, 150}, Case{"canvas", 300, 150}, Case{"object", 300, 150},
                         Case{"embed", 300, 150}, Case{"audio", 300, 32}}) {
        const auto sheet = htmlRig(page(L"", el("div", {}, el(c.tag, {})))).page().bitmap;
        const auto box = ink(sheet, kWhite, 3);
        CHECK_MSG(box.width() == c.width && box.height() == c.height, c.tag);
        CHECK_MSG(ink(sheet, kWhite, 40, Region{static_cast<UINT>(box.left + 4), static_cast<UINT>(box.top + 4), static_cast<UINT>(box.right - 3), static_cast<UINT>(box.bottom - 3)}).count > 30, c.tag);   // glyph and label
    }
    const auto vector = htmlRig(page(L"", el("div", {}, el("svg", {{"viewbox", L"0 0 120 60"}})))).page().bitmap;
    CHECK(ink(vector, kWhite, 3).width() == 120 && ink(vector, kWhite, 3).height() == 60);
}

EVE_TEST(rich_render_form_controls_are_drawn_as_plain_boxes) {
    const auto inputWidth = [](Tree tree) { return ink(htmlRig(std::move(tree)).page().bitmap, kWhite, 3).width(); };
    // A text control is `size` columns of 7 px plus 14 px of room, framed by its padding and border.
    CHECK_CLOSE(inputWidth(page(L"", el("div", {}, el("input", {{"type", L"text"}, {"value", L"abc"}})))), 170, 2);
    CHECK_CLOSE(inputWidth(page(L"", el("div", {}, el("input", {{"type", L"text"}, {"size", L"10"}})))), 100, 2);
    CHECK_CLOSE(inputWidth(page(L"", el("div", {}, el("textarea", {{"cols", L"10"}, {"rows", L"3"}}, txt(L"notes"))))), 100, 2);
    CHECK(inputWidth(page(L"", el("div", {}, el("input", {{"type", L"hidden"}, {"value", L"secret"}})))) == 0);
    const auto button = htmlRig(page(L"", el("div", {}, el("button", {}, txt(L"Go"))))).page().bitmap;
    CHECK(find(button, kPanel).width() > 20 && !lineRows(button, kRule, 20).empty());
    const auto submit = htmlRig(page(L"", el("div", {}, el("input", {{"type", L"submit"}})))).page().bitmap;
    CHECK(ink(submit, kWhite, 3).width() > 40);
    const auto select = htmlRig(page(L"", el("div", {}, el("select", {}, el("option", {}, txt(L"First")), el("option", {{"selected", L""}}, txt(L"Second")))))).page().bitmap;
    CHECK(ink(select, kWhite, 3).width() > 40);
}

EVE_TEST(rich_render_checkboxes_and_radio_buttons_show_their_state) {
    const auto control = [](const wchar_t* type, bool checked) {
        Attrs attributes{{"type", type}};
        if (checked) attributes.push_back({"checked", L""});
        return ink(htmlRig(page(L"", el("div", {}, el("input", std::move(attributes))))).page().bitmap, kWhite, 3);
    };
    for (const wchar_t* type : {L"checkbox", L"radio"}) {
        const auto off = control(type, false), on = control(type, true);
        CHECK_MSG(off.width() >= 11 && off.width() <= 16 && off.width() == on.width() && off.height() == on.height(), std::wstring_view(type).size());
    }
    const auto sheet = htmlRig(page(L"", el("div", {}, el("input", {{"type", L"checkbox"}, {"checked", L""}})))).page().bitmap;
    CHECK(find(sheet, kLink, 24).count > 100);   // the accent fill
}

// ---- Hidden content and layout modes -----------------------------------------------------------------------------------
EVE_TEST(rich_render_hidden_content_draws_nothing_and_takes_no_room) {
    const auto hidden = [](bool ghost) {
        return htmlRig(page(L".gone{display:none} .ghost{visibility:hidden}",
            el("script", {}, txt(L"document.write('BOOM')")), el("style", {}, txt(L"p{color:red}")),
            el("div", {{"class", L"gone"}}, txt(L"Hidden by CSS")), el("div", {{"hidden", L""}}, txt(L"Hidden attribute")),
            el("template", {}, txt(L"Template")), el("noscript", {}, txt(L"Noscript")), el("div", {{"style", L"display: none"}}, txt(L"Inline")),
            ghost ? el("div", {{"class", L"ghost"}}, txt(L"Invisible text")) : el("div", {{"class", L"gone"}}, txt(L"x")),
            el("div", {}, txt(L"Shown")))).page().bitmap;
    };
    const auto without = hidden(false), with = hidden(true);
    CHECK(!ink(without, kWhite).empty());
    const auto plain = ink(without, kWhite), spaced = ink(with, kWhite);
    CHECK(plain.top < 20);
    CHECK_CLOSE(spaced.top - plain.top, 20, 1);   // invisible text still takes its line
    CHECK(plain.height() == spaced.height());     // and only "Shown" is drawn
}

EVE_TEST(rich_render_flex_rows_share_the_width_and_align_their_items) {
    const auto bar = [](const wchar_t* style) { return el("div", {{"style", std::wstring(style)}}); };
    const auto equal = htmlRig(page(L"body{margin:0}", el("div", {{"style", L"display:flex;gap:10px"}}, bar(L"flex:1;height:20px;background:#ff0000"),
                                                     bar(L"flex:1;height:20px;background:#00ff00"), bar(L"flex:1;height:20px;background:#0000ff")))).page().bitmap;
    const auto a = find(equal, kRed), b = find(equal, kGreen), c = find(equal, kBlue);
    CHECK(a.left == 0 && a.height() == 20);
    CHECK_CLOSE(a.width(), 122, 1);
    CHECK_CLOSE(b.width(), 122, 1);
    CHECK_CLOSE(c.width(), 136, 1);   // 122 plus the 14 px lane
    CHECK_CLOSE(b.left - a.right - 1, 10, 1);
    CHECK_CLOSE(c.left - b.right - 1, 10, 1);
    CHECK(c.right == 399);   // the last column of the layout is carried over the scroll-bar lane, so a full-width fill reaches the edge

    const auto spread = htmlRig(page(L"body{margin:0}", el("div", {{"style", L"display:flex;justify-content:space-between;align-items:center;height:60px"}},
                                                      bar(L"width:50px;height:20px;background:#ff0000"), bar(L"width:50px;height:40px;background:#0000ff")))).page().bitmap;
    const auto left = find(spread, kRed), right = find(spread, kBlue);
    CHECK(left.left == 0 && right.right == 399);
    CHECK_CLOSE(left.top + left.bottom, right.top + right.bottom, 1);   // centred on the same line
    CHECK(right.top == 10 && left.top == 20);

    const auto column = htmlRig(page(L"body{margin:0}", el("div", {{"style", L"display:flex;flex-direction:column"}}, bar(L"height:10px;background:#ff0000"),
                                                     bar(L"height:10px;background:#00ff00")))).page().bitmap;
    const auto top = find(column, kRed), below = find(column, kGreen);
    CHECK(top.width() == 400 && below.width() == 400 && below.top == top.bottom + 1);   // stretched across the page and stacked

    const auto wrapped = htmlRig(page(L"body{margin:0}", el("div", {{"style", L"display:flex;flex-wrap:wrap"}}, bar(L"width:150px;height:10px;background:#ff0000"),
                                                     bar(L"width:150px;height:10px;background:#00ff00"), bar(L"width:150px;height:10px;background:#0000ff")))).page().bitmap;
    const auto first = find(wrapped, kRed), third = find(wrapped, kBlue);
    CHECK(third.left == 0 && third.top > first.bottom && find(wrapped, kGreen).top == first.top);
}

EVE_TEST(rich_render_grid_columns_follow_the_template) {
    const auto cell = [](const wchar_t* colour) { return el("div", {{"style", std::wstring(L"height:20px;background:") + colour}}); };
    const auto sheet = htmlRig(page(L"body{margin:0}", el("div", {{"style", L"display:grid;grid-template-columns:100px 1fr;gap:10px"}}, cell(L"#ff0000"), cell(L"#00ff00"))))
                           .page().bitmap;
    const auto a = find(sheet, kRed), b = find(sheet, kGreen);
    CHECK(a.left == 0 && a.width() == 100);
    CHECK(b.left == 110 && b.right == 399);
    const auto thirds = htmlRig(page(L"body{margin:0}", el("div", {{"style", L"display:grid;grid-template-columns:repeat(3,1fr)"}}, cell(L"#ff0000"), cell(L"#00ff00"), cell(L"#0000ff"))))
                            .page().bitmap;
    CHECK_CLOSE(find(thirds, kRed).width(), 129, 1);
    CHECK_CLOSE(find(thirds, kGreen).width(), 128, 1);
    CHECK_CLOSE(find(thirds, kBlue).right, 399, 0);
}

EVE_TEST(rich_render_floats_push_text_aside_until_they_end) {
    std::wstring words;
    for (int i = 0; i < 2; ++i) words += L"Words flow around the floated box and then run beneath it once the box ends. ";
    const auto sheet = htmlRig(page(L"body{margin:0} p{margin:0}", el("div", {{"style", L"float:left;width:100px;height:40px;background:#ff0000"}}),
                                    el("p", {}, txt(words)), el("p", {}, txt(words))))
                           .page().bitmap;
    const auto box = find(sheet, kRed);
    CHECK(box.left == 0 && box.width() == 100 && box.height() == 40);
    const auto beside = scan(sheet, Region{0, 0, 100, 40}, [](uint32_t value) { return value != kRed && value != kWhite; });
    CHECK(beside.empty());   // no text over the float
    CHECK(!ink(sheet, kWhite, 0, Region{101, 0, 386, 40}).empty());   // the first paragraph runs beside it
    CHECK(!ink(sheet, kWhite, 0, Region{0, 96, 100, 300}).empty());   // the next paragraph starts below it and uses the full width
}

EVE_TEST(rich_render_inline_blocks_share_a_line_until_it_is_full) {
    const auto block = [](const wchar_t* colour) {
        return el("span", {{"style", std::wstring(L"display:inline-block;width:150px;height:30px;background:") + colour}});
    };
    const auto sheet = htmlRig(page(L"body{margin:0}", el("div", {}, block(L"#ff0000"), block(L"#00ff00"), block(L"#0000ff")))).page().bitmap;
    const auto a = find(sheet, kRed), b = find(sheet, kGreen), c = find(sheet, kBlue);
    CHECK(a.width() == 150 && b.width() == 150 && c.width() == 150);
    CHECK(a.top == b.top && b.left == a.right + 1);
    CHECK(c.left == 0 && c.top > a.bottom);
}

// ---- Scripts ------------------------------------------------------------------------------------------------------------
EVE_TEST(rich_render_right_to_left_cjk_and_emoji_text) {
    const auto rtl = htmlRig(page(L"", el("p", {{"dir", L"rtl"}}, txt(L"\u05E9\u05DC\u05D5\u05DD \u05E2\u05D5\u05DC\u05DD")))).page().bitmap;
    const auto hebrew = ink(rtl, kWhite);
    CHECK(hebrew.right >= 360 && hebrew.left > 250);   // against the right margin

    std::wstring japanese;
    for (int i = 0; i < 20; ++i) japanese += L"\u65E5\u672C\u8A9E\u306E\u30C6\u30AD\u30B9\u30C8";
    const auto cjk = ink(htmlRig(page(L"", el("p", {}, txt(japanese)))).page().bitmap, kWhite);
    CHECK(cjk.height() > 30 && cjk.right <= 372);   // no spaces, yet it wraps inside the margins

    const auto emoji = htmlRig(page(L"", el("p", {{"style", L"font-size:40px"}}, txt(L"\U0001F680")))).page().bitmap;
    CHECK(!scan(emoji, {}, [](uint32_t v) {
        const int hi = std::max({int(v >> 16 & 255), int(v >> 8 & 255), int(v & 255)}), lo = std::min({int(v >> 16 & 255), int(v >> 8 & 255), int(v & 255)});
        return hi - lo > 60;
    }).empty());   // a colour glyph, not a grey box
}

// ---- Thumbnails -----------------------------------------------------------------------------------------------------------
EVE_TEST(rich_render_thumbnails_are_square_sheets_showing_the_top_of_the_page) {
    Rig rig(page(L"", el("h1", {}, txt(L"Title")), el("p", {}, txt(L"First paragraph of the document."))), true);
    for (const UINT side : {16u, 64u, 128u, 256u, 512u}) {
        const auto thumbnail = rig.thumbnail(side);
        CHECK_MSG(thumbnail.width == side && thumbnail.height == side, side);
        validate(thumbnail, side);
    }
    const auto thumbnail = rig.thumbnail(256);
    CHECK(rgbAt(thumbnail, 3, 3) == kWhite);
    CHECK(!ink(thumbnail, kWhite, 40, Region{0, 0, 256, 110}).empty());   // the heading and the first paragraph
    Rig dark(page(L"", el("p", {}, txt(L"Night"))), false, 400, 300, 96, Theme::dark);
    CHECK(rgbAt(dark.thumbnail(128), 3, 3) == kDarkPage);
}

EVE_TEST(rich_render_a_thumbnail_of_a_long_document_is_a_page_not_the_whole_scroll) {
    auto body = eve::rich::makeElement("body");
    for (int i = 0; i < 400; ++i) body->add(el("p", {}, txt(L"Paragraph number " + std::to_wstring(i) + L" with a few words in it.")));
    Tree tree;
    tree.root = eve::rich::makeElement("#document");
    tree.root->add(el("html", {}, std::move(body)));
    Rig rig(std::move(tree));
    const auto millisecondsTaken = millis([&] { validate(rig.thumbnail(256), 256); });
    CHECK(millisecondsTaken < 10000);
    CHECK(rig.page().total > 100);
}

// ---- Properties -----------------------------------------------------------------------------------------------------------
Tree articleTree() {
    Tree tree;
    tree.title = L"Quarterly  report";
    tree.root = eve::rich::makeElement("#document");
    tree.root->add(el("html", {{"lang", L"en-GB"}},
        el("head", {}, el("title", {}, txt(L"Quarterly report")),
           el("meta", {{"name", L"Description"}, {"content", L"Numbers  for the\nquarter"}})),
        el("body", {}, el("h1", {}, txt(L"Overview")),
           el("p", {}, txt(L"Read the "), el("a", {{"href", L"x"}}, txt(L"full")), txt(L" report now")),
           el("h2", {}, txt(L"Details")), el("img", {{"src", L"x.png"}}), el("a", {{"name", L"anchor"}}, txt(L"not a link")),
           el("script", {}, txt(L"hidden words")))));
    return tree;
}

std::wstring detail(const eve::Properties& properties, std::wstring_view key) {
    for (const auto& [name, value] : properties.details)
        if (name == key) return value;
    return L"<missing>";
}

EVE_TEST(rich_render_properties_count_what_the_document_shows) {
    Rig rig(articleTree());
    const auto properties = rig.properties();
    CHECK(properties.comment == L"Quarterly report | 2 headings | 1 link | 1 image | 10 words");
    CHECK(detail(properties, L"Title") == L"Quarterly report");
    CHECK(detail(properties, L"Headings") == L"2" && detail(properties, L"Links") == L"1" && detail(properties, L"Images") == L"1");
    CHECK(detail(properties, L"Words") == L"10");
    CHECK(detail(properties, L"Description") == L"Numbers for the quarter");
    CHECK(detail(properties, L"Language") == L"en-GB");
    CHECK(detail(properties, L"Note") == L"<missing>");

    Rig bare(page(L"", el("p", {}, txt(L"One two"))));
    CHECK(bare.properties().comment == L"2 words");
    Rig single(page(L"", el("h1", {}, txt(L"Hi"))));
    CHECK(single.properties().comment == L"1 heading | 1 word");
}

EVE_TEST(rich_render_properties_are_translated_and_report_truncation) {
    Rig rig(articleTree());
    rig.document().language = take(eve::Language::parse("fr"));
    const auto french = rig.properties();
    CHECK(french.comment == L"Quarterly report | 2 titres | 1 lien | 1 image | 10 mots");
    CHECK(detail(french, L"Titres") == L"2" && detail(french, L"Liens") == L"1" && detail(french, L"Mots") == L"10");
    CHECK(detail(french, L"Langue") == L"en-GB");

    auto cut = articleTree();
    cut.truncated = true;
    Rig truncated(std::move(cut));
    const auto note = truncated.properties();
    CHECK(note.comment.ends_with(L" | First 2 MiB shown") && detail(note, L"Note") == L"First 2 MiB shown");
    const auto sheet = truncated.page().bitmap;
    CHECK(sheet.height == 300);   // the note is part of the page, never an error
}
}
