// Hostile documents for the rich renderer: whatever the input, the result is a valid page delivered in bounded time.
#include "t_rich_render_support.h"
#include <functional>
#include <optional>
#include <random>

namespace {
using namespace tests;
using namespace tests::richtest;
using eve::rich::makeElement;

// The renderer gives up building and laying out at its own deadline (3 s in debug builds); this is the allowance for
// everything around it, and far below what an unbounded document would need.
constexpr long long kAllowedMs = 15'000;

// Renders `tree` and checks that a well-formed bitmap comes back in time.
eve::PreviewPage survive(const std::string& what, Tree tree, bool markdown = false, UINT width = 400, UINT height = 300, UINT dpi = 96,
                         eve::Theme theme = eve::Theme::light, size_t first = 0) {
    Rig rig(std::move(tree), markdown, width, height, dpi, theme);
    std::optional<eve::PreviewPage> shown;
    const auto elapsed = millis([&] {
        if (auto result = rig.tryPage(first)) shown = std::move(*result);
    });
    CHECK_MSG(shown.has_value(), what);
    CHECK_MSG(elapsed < kAllowedMs, what + " took " + std::to_string(elapsed) + " ms");
    validate(shown->bitmap, 2048);
    return std::move(*shown);
}

NodePtr chain(const std::string& tag, const Attrs& attributes, int depth, NodePtr leaf) {
    NodePtr inner = std::move(leaf);
    for (int i = 0; i < depth; ++i) {
        auto node = makeElement(tag, attributes);
        node->add(std::move(inner));
        inner = std::move(node);
    }
    return inner;
}

NodePtr repeated(const std::string& tag, const Attrs& attributes, int count, const std::wstring& text) {
    auto parent = makeElement("div");
    for (int i = 0; i < count; ++i) parent->add(el(tag, attributes, txt(text)));
    return parent;
}

std::wstring repeat(std::wstring_view unit, size_t count) {
    std::wstring out;
    out.reserve(unit.size() * count);
    for (size_t i = 0; i < count; ++i) out += unit;
    return out;
}

// One plain, readable paragraph at the top of the page: the document text must survive whatever surrounds it.
constexpr uint32_t kText = 0x24292F;
bool hasText(const eve::PreviewPage& shown) { return !ink(shown.bitmap, kWhite, 40).empty(); }

// A sheet that the page must shrug off: the paragraph under it is still shown.
void shrugOff(const std::string& name, const std::wstring& css) {
    const auto shown = survive(name, page(css, el("div", {{"class", L"a"}}, el("p", {{"id", L"b"}}, txt(L"Words in a paragraph"), el("span", {{"class", L"c d"}}, txt(L" more")))),
                                          el("ul", {}, el("li", {}, txt(L"item")))));
    CHECK_MSG(!find(shown.bitmap, kText, 24).empty(), name);
}
}  // namespace

EVE_TEST(rich_render_hostile_giant_table_is_cut) {
    auto table = makeElement("table", {{"border", L"1"}});
    for (int r = 0; r < 250; ++r) {
        auto row = makeElement("tr");
        for (int c = 0; c < 250; ++c) row->add(el("td", {}, txt(L"x")));
        table->add(std::move(row));
    }
    const auto shown = survive("table 250x250", page(L"", std::move(table)));
    CHECK(hasText(shown));
}

EVE_TEST(rich_render_hostile_cut_pages_end_with_a_note) {
    const auto words = repeat(L"lorem ipsum dolor sit amet ", 12'000);   // well past the paragraph cap
    Rig cut(page(L"", el("p", {}, txt(words))));
    const auto top = cut.page(0);
    CHECK(top.total > top.visible && top.visible > 0);
    const auto end = cut.page(top.total);
    const UINT band = 36;
    CHECK(!find(end.bitmap, 0x6E7781, 48, {0, end.bitmap.height - band, end.bitmap.width - 14, end.bitmap.height}).empty());   // the faint "Content cut" line

    Rig whole(page(L"", el("p", {}, txt(L"A short document that is shown completely."))));
    const auto shown = whole.page(0);
    CHECK(shown.total == 0);
    CHECK(find(shown.bitmap, 0x6E7781, 48, {0, shown.bitmap.height - band, shown.bitmap.width, shown.bitmap.height}).empty());
}

EVE_TEST(rich_render_hostile_one_enormous_word_or_text) {
    for (const auto& [name, text] : std::vector<std::pair<std::string, std::wstring>>{
             {"one word of 1M letters", std::wstring(1'000'000, L'W')},
             {"1M characters of prose", repeat(L"lorem ipsum dolor sit amet ", 40'000)}}) {
        Rig rig(page(L"", el("p", {}, txt(text))));
        std::optional<eve::PreviewPage> shown;
        const auto elapsed = millis([&] { shown = rig.page(0); });
        CHECK_MSG(elapsed < kAllowedMs, name);
        validate(shown->bitmap, 2048);
        CHECK_MSG(hasText(*shown), name);
        CHECK_MSG(shown->total > shown->visible, name);
        validate(rig.thumbnail(128), 2048);
        CHECK_MSG(!rig.properties().comment.empty(), name);
    }
}

EVE_TEST(rich_render_hostile_deep_nesting_is_capped) {
    const std::vector<std::pair<std::string, Attrs>> kinds{
        {"div", {}}, {"span", {}}, {"blockquote", {}}, {"ul", {}}, {"em", {}}, {"section", {}}, {"details", {}},
        {"div", {{"style", L"display:flex"}}}, {"div", {{"style", L"float:left;width:50%"}}}, {"div", {{"style", L"display:inline-block"}}},
        {"div", {{"style", L"display:grid;grid-template-columns:1fr 1fr"}}}, {"div", {{"style", L"display:table-cell"}}}};
    for (const auto& [tag, attributes] : kinds) {
        for (const int depth : {300, 1500}) {
            const std::string name = std::format("{} nested {} deep", tag, depth);
            const auto shown = survive(name, page(L"", chain(tag, attributes, depth, txt(L"deep"))));
            CHECK_MSG(shown.bitmap.width == 400, name);
        }
    }
    const auto shown = survive("tables in tables", page(L"", chain("table", {}, 1500, el("tr", {}, el("td", {}, txt(L"deep"))))));
    CHECK(shown.bitmap.height == 300);
    Rig rig(page(L"", chain("blockquote", {}, 1500, el("h1", {}, txt(L"Title")))));
    CHECK(!rig.properties().comment.empty());
}

EVE_TEST(rich_render_hostile_floods_of_boxes) {
    {
        auto body = makeElement("div");
        for (int i = 0; i < 4000; ++i) {
            body->add(el("img", {{"style", L"float:right;width:20px;height:20px"}, {"alt", L"a"}}));
            body->add(el("p", {}, txt(L"paragraph text beside the floats")));
        }
        (void)survive("floats and paragraphs", page(L"", std::move(body)));
    }
    (void)survive("6000 floats", page(L"", repeated("div", {{"style", L"float:left;width:30px;height:20px;background:#ccc"}}, 6000, L"f")));
    (void)survive("flex wrap 5000", page(L"", el("div", {{"style", L"display:flex;flex-wrap:wrap"}}, repeated("div", {{"style", L"flex:1 1 50px"}}, 5000, L"cell"))));
    (void)survive("grid 5000", page(L"", el("div", {{"style", L"display:grid;grid-template-columns:repeat(64,1fr)"}}, repeated("div", {}, 5000, L"cell"))));
    (void)survive("inline-blocks 5000", page(L"", repeated("span", {{"style", L"display:inline-block;width:30px;height:12px;border:1px solid red"}}, 5000, L"")));
    {
        auto list = makeElement("ul");
        for (int i = 0; i < 4000; ++i) list->add(el("li", {}, txt(L"item"), el("ul", {}, el("li", {}, txt(L"sub")))));
        (void)survive("nested list items", page(L"", std::move(list)));
    }
    {
        auto row = makeElement("tr");
        for (int i = 0; i < 20'000; ++i) row->add(el("td", {}, txt(L"c")));
        (void)survive("one row of 20000 cells", page(L"", el("table", {}, std::move(row))));
    }
    {
        auto table = makeElement("table");
        for (int r = 0; r < 30; ++r) {
            auto row = makeElement("tr");
            for (int c = 0; c < 30; ++c) row->add(el("td", {{"colspan", L"99999999"}, {"rowspan", L"99999999"}}, txt(L"x")));
            table->add(std::move(row));
        }
        (void)survive("colspan and rowspan of 99999999", page(L"", std::move(table)));
    }
    {
        auto breaks = makeElement("p");
        for (int i = 0; i < 150'000; ++i) breaks->add(el("br", {}));
        (void)survive("150000 line breaks", page(L"", std::move(breaks)));
    }
    {
        auto select = makeElement("select");
        for (int i = 0; i < 100'000; ++i) select->add(el("option", {}, txt(L"opt")));
        (void)survive("select with 100000 options", page(L"", std::move(select)));
    }
}

EVE_TEST(rich_render_hostile_css_values_never_break_layout) {
    const std::vector<std::pair<std::string, std::wstring>> declarations{
        {"width 1e38px", L"width:1e38px"},
        {"width 1e400px", L"width:1e400px"},
        {"margin -1e9px", L"margin:-1e9px"},
        {"margin 1e9px", L"margin:1e9px"},
        {"padding 1e9px", L"padding:1e9px"},
        {"font-size 1e9px", L"font-size:1e9px"},
        {"font-size 1e38px", L"font-size:1e38px"},
        {"height 1e9px", L"height:1e9px;background:red"},
        {"height 1e38px", L"height:1e38px;background:red"},
        {"min-height 1e20px", L"min-height:1e20px"},
        {"line-height 1e9", L"line-height:1e9"},
        {"line-height 1e9px", L"line-height:1e9px"},
        {"letter-spacing 1e9px", L"letter-spacing:1e9px"},
        {"word-spacing 1e9px", L"word-spacing:1e9px"},
        {"border-width 1e9px", L"border:1e9px solid red"},
        {"border-radius 1e9px", L"border-radius:1e9px;background:red;height:20px"},
        {"text-indent 1e9px", L"text-indent:1e9px"},
        {"text-indent -1e9px", L"text-indent:-1e9px"},
        {"gap 1e9px", L"display:flex;gap:1e9px"},
        {"flex-basis 1e9px", L"display:flex;flex-basis:1e9px"},
        {"grid repeat 99999999", L"display:grid;grid-template-columns:repeat(99999999,1fr)"},
        {"grid 1e9px tracks", L"display:grid;grid-template-columns:1e9px 1e9px"},
        {"calc divide by zero", L"width:calc(0px/0)"},
        {"calc overflow", L"width:calc(1e308px*1e308)"},
        {"1000 parentheses", L"width:" + std::wstring(1000, L'(') + L"1px" + std::wstring(1000, L')')},
        {"500 nested calc()", [] { std::wstring s = L"width:"; for (int i = 0; i < 500; ++i) s += L"calc("; s += L"1px"; s += std::wstring(500, L')'); return s; }()},
        {"percent 1e9", L"width:1e9%"},
        {"negative size", L"width:-50px;height:-50px"},
        {"negative max-width", L"max-width:-5px"},
        {"em huge", L"width:1e9em"},
        {"rem huge", L"font-size:1e9rem"},
        {"viewport units", L"width:100000vw;height:100000vh"},
        {"transform", L"transform:scale(1e9)"},
        {"columns", L"column-count:99999999;columns:1e9px"},
        {"tab-size", L"tab-size:99999999"},
        {"zoom", L"zoom:1e9"},
        {"font-family of 100k", L"font-family:" + std::wstring(100'000, L'a')},
        {"content of 100k", L"content:\"" + std::wstring(100'000, L'a') + L"\""},
    };
    for (const auto& [name, declaration] : declarations) {
        (void)survive("inline " + name, page(L"", el("div", {{"style", declaration}}, txt(L"Some words in the block. "), el("p", {}, txt(L"Paragraph")))));
        (void)survive("sheet " + name, page(L"div,p,body,td,li{" + declaration + L"}", el("div", {}, txt(L"Some words."), el("table", {}, el("tr", {}, el("td", {}, txt(L"cell"))))),
                                           el("ul", {}, el("li", {}, txt(L"item")))));
    }
}

EVE_TEST(rich_render_hostile_variable_references_stay_bounded) {
    shrugOff("var refers to itself", L"p{--a:var(--a);color:var(--a)}");
    shrugOff("var cycle", L"p{--a:var(--b);--b:var(--a);color:var(--a)}");
    {
        std::wstring css = L"p{--v0:1px;";
        for (int i = 1; i < 40; ++i) css += std::format(L"--v{}:var(--v{}) var(--v{});", i, i - 1, i - 1);
        css += L"margin:var(--v39)}";
        shrugOff("2^40 expansion", css);
    }
    {
        std::wstring css = L":root{";
        for (int i = 0; i < 20'000; ++i) css += std::format(L"--p{}:{}px;", i, i);
        css += L"} p{margin:var(--p19999)}";
        shrugOff("20000 custom properties", css);
    }
    {
        std::wstring css;
        for (int i = 0; i < 20'000; ++i) css += std::format(L"p{{--p{}:{}px}}", i, i);
        css += L"p{margin:var(--p19999)}";
        shrugOff("20000 rules defining one property each", css);
    }
}

EVE_TEST(rich_render_hostile_malformed_sheets_are_shrugged_off) {
    shrugOff("unbalanced opening braces", L"p{{{{{{{{{{{{{ color:red");
    shrugOff("unbalanced closing braces", L"}}}}}}}}}}} p{color:red}}}}}");
    shrugOff("unbalanced parentheses", L"p{width:calc((((((((( 1px}");
    shrugOff("unterminated string", L"p{content:\"abc");
    shrugOff("unterminated comment", L"span{color:red} /* never closed");
    shrugOff("unterminated url", L"p{background:url(http://evil.example/x.png");
    shrugOff("200k braces", std::wstring(200'000, L'{'));
    shrugOff("200k parentheses", L"p{width:" + std::wstring(200'000, L'(') + L"}");
    shrugOff("100k attribute name", L"p[" + std::wstring(100'000, L'a') + L"]{color:red}");
    shrugOff("1000 nested media blocks", [] { std::wstring s; for (int i = 0; i < 1000; ++i) s += L"@media screen{"; s += L"p{color:red}"; s += std::wstring(1000, L'}'); return s; }());
    shrugOff("1000 nested :not()", [] { std::wstring s = L"p"; for (int i = 0; i < 1000; ++i) s += L":not("; s += L"x"; s += std::wstring(1000, L')'); s += L"{color:red}"; return s; }());
    shrugOff("1000 nested :is()", [] { std::wstring s = L"p"; for (int i = 0; i < 1000; ++i) s += L":is("; s += L"x"; s += std::wstring(1000, L')'); s += L"{color:red}"; return s; }());
    shrugOff("nth-child with huge numbers", L"li:nth-child(99999999999n+1){color:red} li:nth-child(-99999999999n+99999999999){color:blue} li:nth-last-child(2147483648n+2147483647){color:green}");
    shrugOff("nested :has()", L"div:has(p:has(span:has(x))){color:red}");
    shrugOff("important storm", repeat(L"p{color:red!important;margin:1px!important}", 5000));
    shrugOff("every property on *", L"*{margin:0!important;padding:0!important;display:block!important;float:left!important;width:50%!important}");
    shrugOff("twenty universal selectors", L"* * * * * * * * * * * * * * * * * * * * {color:red}");
    shrugOff("attribute selector soup", L"[class][id][a][b][c][d][e][f]{color:red} [class*='']{color:blue} [class~=c]{color:green}");
    {
        std::wstring css;
        for (int i = 0; i < 40'000; ++i) css += std::format(L".c{}{{color:red}}", i);
        shrugOff("40000 selectors", css);
    }
    shrugOff("2000 descendant rules", repeat(L"div div div div div div div div span{color:red} ", 2000));
    {
        std::wstring list;
        for (int i = 0; i < 20'000; ++i) list += (i ? L",.s" : L".s") + std::to_wstring(i);
        shrugOff("one rule with a 20000 selector list", list + L"{color:red}");
    }
}

EVE_TEST(rich_render_hostile_remote_and_local_references_are_never_followed) {
    // An attempted fetch would stall far longer than this; every reference must simply be ignored.
    const auto shown = survive("remote references", page(
        L"@import url(http://evil.example/a.css); @import 'file:///C:/Windows/win.ini';"
        L"@font-face{font-family:X;src:url(http://evil.example/x.woff)} p{font-family:X;background:url(http://evil.example/x.png);"
        L"background-image:url(file:///C:/Windows/win.ini);list-style-image:url(//evil.example/bullet.png)}",
        el("p", {}, txt(L"Words in a paragraph"),
           el("img", {{"src", L"http://evil.example/a.png"}, {"alt", L"Remote picture"}}),
           el("img", {{"src", L"file:///C:/Windows/win.ini"}, {"alt", L"Local picture"}}),
           el("img", {{"src", L"//evil.example/b.png"}, {"srcset", L"http://evil.example/c.png 2x"}})),
        el("iframe", {{"src", L"http://evil.example/"}}), el("video", {{"src", L"http://evil.example/v.mp4"}, {"poster", L"http://evil.example/p.png"}}),
        el("object", {{"data", L"http://evil.example/o.swf"}}), el("embed", {{"src", L"http://evil.example/e.swf"}}),
        el("script", {{"src", L"http://evil.example/s.js"}}, txt(L"document.body.innerHTML='pwned';")),
        el("link", {{"rel", L"stylesheet"}, {"href", L"http://evil.example/l.css"}}),
        el("a", {{"href", L"javascript:alert(1)"}}, txt(L"a link"))));
    CHECK(!find(shown.bitmap, kText, 24).empty());
}

EVE_TEST(rich_render_hostile_selector_floods_end_at_the_deadline) {
    const auto many = [](int count) {
        auto div = makeElement("div");
        for (int i = 0; i < count; ++i) div->add(el("i", {}, txt(L"x")));
        return div;
    };
    const auto cutNote = [](const eve::PreviewPage& shown) { return !find(shown.bitmap, 0x6E7781, 48).empty(); };
    {
        // 20000 rules match every one of 40000 elements: unbounded, that is 800 million declarations.
        const auto shown = survive("20000 star rules on 40000 elements", page(repeat(L"*{color:red;margin:1px}", 20'000), many(40'000)));
        CHECK(cutNote(shown));
    }
    {
        std::wstring css;
        for (int i = 0; i < 60; ++i) {
            css += L"*{";
            for (int j = 0; j < 2048; ++j) css += L"a:b;";
            css += L"}";
        }
        (void)survive("60 star rules of 2048 declarations", page(css, many(40'000)));
    }
    {
        // Descendant selectors that fail late, many times over, on a very deep tree, and :not() lists of them.
        std::wstring nots;
        for (int i = 0; i < 40; ++i) {
            nots += L"div:not(";
            for (int j = 0; j < 400; ++j) nots += L"div div div div div x" + std::to_wstring(j) + L",";
            nots += L"div div div div div zz){color:red}";
        }
        (void)survive(":not() lists on 1500 nested divs", page(nots, chain("div", {}, 1500, el("span", {}, txt(L"leaf")))));
        (void)survive("20000 descendant rules on 1500 nested divs", page(repeat(L"div div div div div div div div div div{color:red}", 20'000),
                                                                      chain("div", {}, 1500, el("span", {}, txt(L"leaf")))));
    }
}

EVE_TEST(rich_render_hostile_images_are_capped) {
    {
        auto body = makeElement("div");
        for (int i = 0; i < 2000; ++i)
            body->add(el("img", {{"src", dataUri(solidPng(1 + static_cast<UINT>(i % 40), 1 + static_cast<UINT>(i / 50), static_cast<uint32_t>(i) * 2654435761u & 0xFFFFFF))}}));
        (void)survive("2000 distinct images", page(L"", std::move(body)));
    }
    {
        const auto uri = dataUri(solidPng(200, 200, 0x336699));
        (void)survive("2000 copies of one image", page(L"", repeated("img", {{"src", uri}}, 2000, L"")));
    }
    (void)survive("10 MB data URI", page(L"", el("img", {{"src", L"data:image/png;base64," + std::wstring(10'000'000, L'A')}})));
    (void)survive("data URI that is not base64", page(L"", el("img", {{"src", L"data:image/png;base64,%%%%not base64!!"}, {"alt", L"broken"}})));
    (void)survive("SVG data URI", page(L"", el("img", {{"src", L"data:image/svg+xml;utf8,<svg xmlns='http://www.w3.org/2000/svg' width='99999' height='99999'/>"}})));
}

EVE_TEST(rich_render_hostile_text_oddities) {
    const auto paragraph = [](const std::string& name, const std::wstring& text, long long limit = kAllowedMs) {
        Rig rig(page(L"", el("p", {}, txt(text))));
        const auto elapsed = millis([&] { validate(rig.page(0).bitmap, 2048); });
        CHECK_MSG(elapsed < limit, name + " took " + std::to_string(elapsed) + " ms");
    };
    paragraph("warm-up", L"hello");
    // Unbounded clusters of combining marks made the text shaper run away; a few marks per letter are all that is kept.
    paragraph("50000 combining marks on one letter", L"a" + repeat(L"\u0301", 50'000), 5000);
    paragraph("50000 Arabic vowel marks", L"\u0628" + repeat(L"\u064E", 50'000), 5000);
    paragraph("100000 characters of emoji", repeat(L"\U0001F600\U0001F601", 25'000), 6000);
    paragraph("skin tone modifier chain", L"\U0001F44D" + repeat(L"\U0001F3FB", 20'000), 6000);
    paragraph("family emoji sequences", repeat(L"\U0001F468\u200D\U0001F469\u200D\U0001F467\u200D\U0001F466", 10'000), 6000);
    paragraph("100000 characters of Devanagari", repeat(L"\u0915\u094D\u0937\u0924\u094D\u0930 ", 16'000), 6000);
    paragraph("bidirectional overrides", repeat(L"\u202E\u2067a", 2000) + L" tail");
    paragraph("lone surrogates and control characters", repeat(std::wstring_view(L"\xD800x\xDC00\xFFFE\xFFFF\u0000\u0007", 7), 1000));
    paragraph("zero-width joiner chain", L"a" + repeat(L"\u200Da", 25'000));
    paragraph("unpaired variation selectors", repeat(L"\uFE0F", 50'000));
}

EVE_TEST(rich_render_hostile_bulky_attributes_and_elements) {
    (void)survive("textarea of 1 MB", page(L"", el("textarea", {}, txt(std::wstring(1'000'000, L'x')))));
    (void)survive("class attribute of 1 MB", page(L"[class*=zz]{color:red} .a{color:blue}", el("p", {{"class", std::wstring(1'000'000, L'a')}}, txt(L"x"))));
    (void)survive("style attribute of 1 MB", page(L"", el("p", {{"style", L"color:red;" + std::wstring(1'000'000, L';')}}, txt(L"x"))));
    (void)survive("style element of 5 MB", page(std::wstring(5'000'000, L'a'), el("p", {}, txt(L"x"))));
    (void)survive("placeholder of 1 MB", page(L"", el("input", {{"placeholder", std::wstring(1'000'000, L'p')}, {"value", std::wstring(1'000'000, L'v')}})));
    (void)survive("alt text of 1 MB", page(L"", el("img", {{"src", L"x.png"}, {"alt", std::wstring(1'000'000, L'a')}})));
}

EVE_TEST(rich_render_hostile_code_blocks) {
    const auto code = [](const std::string& name, const std::wstring& language, const std::wstring& text) {
        const auto shown = survive(name, page(L"", el("pre", {}, el("code", {{"class", L"language-" + language}}, txt(text)))));
        CHECK_MSG(!find(shown.bitmap, 0xF6F8FA, 2).empty(), name);   // the code panel
    };
    code("500k characters on one line", L"cpp", std::wstring(500'000, L'x'));
    {
        std::wstring lines;
        for (int i = 0; i < 100'000; ++i) lines += L"int x" + std::to_wstring(i) + L" = " + std::to_wstring(i) + L"; // c\n";
        code("100k lines of C++", L"cpp", lines);
    }
    code("60k lines of diff", L"diff", repeat(L"+ added line\n- removed line\n", 30'000));
    code("300k quotes of JSON", L"json", std::wstring(300'000, L'"'));
    code("unterminated comment", L"c", L"/*" + std::wstring(1'000'000, L'*'));
    {
        std::wstring lines;
        for (int i = 0; i < 400; ++i) lines += L"a" + repeat(L"\u0301", 1900) + L"\n";
        code("zalgo lines", L"c", lines);
        lines.clear();
        for (int i = 0; i < 400; ++i) lines += repeat(L"\U0001F600", 1000) + L"\n";
        code("emoji lines", L"c", lines);
    }
    (void)survive("pre of 100k lines", page(L"", el("pre", {}, txt(repeat(L"line\n", 100'000)))));
}

EVE_TEST(rich_render_hostile_panes_scales_and_scroll_positions) {
    const auto tree = [] {
        auto body = makeElement("div");
        for (int i = 0; i < 40; ++i) body->add(el("p", {}, txt(L"A paragraph with a few words in it, repeated to make the page long enough to scroll.")));
        return page(L"", el("h1", {}, txt(L"Title")), std::move(body), el("table", {{"border", L"1"}}, el("tr", {}, el("td", {}, txt(L"cell")), el("td", {}, txt(L"cell")))));
    };
    for (const auto& [width, height, dpi] : std::vector<std::tuple<UINT, UINT, UINT>>{
             {1, 1, 96}, {16, 16, 96}, {40, 2000, 96}, {96, 40, 96}, {200, 200, 24}, {200, 200, 9999}, {2000, 100, 96}, {800, 600, 384}}) {
        const auto name = std::format("{}x{} at {} dpi", width, height, dpi);
        (void)survive(name, tree(), false, width, height, dpi);
    }
    Rig rig(tree());
    const auto top = rig.page(0);
    CHECK(top.total > top.visible);
    for (const size_t position : {top.total, top.total + 1, size_t{1} << 40, static_cast<size_t>(-1)}) {
        const auto shown = rig.page(position);
        validate(shown.bitmap, 2048);
        CHECK(shown.first + shown.visible <= shown.total);   // clamped to the last full page
    }
}

// Deterministic random documents: random tags, attributes, inline styles, attribute values and style sheets.
EVE_TEST(rich_render_hostile_random_documents_and_styles) {
    std::mt19937 random(12345);
    const auto pick = [&](const auto& list) -> const auto& { return list[random() % list.size()]; };
    const std::vector<std::string> tags{"div", "span", "p", "table", "tr", "td", "th", "thead", "tbody", "caption", "colgroup", "col", "ul", "ol", "li", "a", "img", "svg",
                                        "input", "textarea", "select", "option", "button", "pre", "code", "blockquote", "h1", "h2", "hr", "br", "em", "strong", "iframe",
                                        "video", "details", "summary", "fieldset", "legend", "form", "label", "dl", "dt", "dd", "center", "font", "sub", "sup", "body", "html", "style", "script"};
    const std::vector<std::wstring> props{L"display", L"float", L"width", L"height", L"margin", L"padding", L"border", L"position", L"flex", L"flex-direction", L"flex-wrap",
                                          L"grid-template-columns", L"gap", L"font-size", L"line-height", L"text-align", L"white-space", L"overflow", L"vertical-align",
                                          L"max-width", L"min-width", L"background", L"color", L"border-radius", L"text-indent", L"letter-spacing", L"list-style", L"clear",
                                          L"table-layout", L"border-collapse", L"content", L"transform", L"justify-content", L"align-items", L"flex-basis", L"order"};
    const std::vector<std::wstring> values{L"none", L"block", L"inline", L"inline-block", L"table", L"table-cell", L"table-row", L"flex", L"inline-flex", L"grid", L"list-item",
                                           L"left", L"right", L"0", L"-1px", L"50%", L"120%", L"1e9px", L"-1e9px", L"auto", L"100vw", L"calc(100% - 20px)", L"calc(1px + 1em)",
                                           L"10px", L"0.5em", L"999px", L"2147483647px", L"red", L"#fff", L"rgb(1,2,3)", L"transparent", L"var(--x)", L"inherit", L"initial", L"1fr 2fr",
                                           L"repeat(3, 1fr)", L"center", L"space-between", L"pre", L"nowrap", L"hidden", L"absolute", L"fixed", L"1px solid red", L"none none",
                                           L"12px/1.5 serif", L"bold", L"italic", L"normal", L"both", L"collapse", L"fixed", L"rotate(45deg)"};
    long long slowest = 0;
    for (int round = 0; round < 40; ++round) {
        std::function<NodePtr(int)> make = [&](int depth) -> NodePtr {
            const std::string& tag = pick(tags);
            Attrs attributes;
            if (random() % 2) {
                std::wstring style;
                for (int i = 0, n = static_cast<int>(random() % 4); i < n; ++i) style += pick(props) + L":" + pick(values) + L";";
                attributes.push_back({"style", style});
            }
            if (random() % 6 == 0) attributes.push_back({"colspan", std::to_wstring(random() % 100000)});
            if (random() % 6 == 0) attributes.push_back({"rowspan", std::to_wstring(random() % 100000)});
            if (random() % 8 == 0) attributes.push_back({"width", pick(values)});
            if (random() % 8 == 0) attributes.push_back({"height", pick(values)});
            if (random() % 8 == 0) attributes.push_back({"size", std::to_wstring(random() % 100000)});
            if (random() % 8 == 0) attributes.push_back({"cols", std::to_wstring(random() % 100000)});
            if (random() % 8 == 0) attributes.push_back({"class", L"a b"});
            if (random() % 8 == 0) attributes.push_back({"src", L"data:image/png;base64,AAAA"});
            if (random() % 8 == 0) attributes.push_back({"viewbox", L"0 0 " + std::to_wstring(random() % 100000) + L" " + std::to_wstring(random() % 100000)});
            auto node = makeElement(tag, std::move(attributes));
            if (depth < 7) {
                const int kids = static_cast<int>(random() % 5);
                for (int i = 0; i < kids; ++i) node->add(random() % 3 == 0 ? txt(L"Some words to wrap around " + std::to_wstring(random())) : make(depth + 1));
            }
            return node;
        };
        std::wstring css;
        for (int i = 0, n = static_cast<int>(random() % 12); i < n; ++i) {
            const std::string& selector = pick(tags);
            css += std::wstring(selector.begin(), selector.end()) + (random() % 3 == 0 ? L":nth-child(2n+1)" : L"") + L"{";
            for (int j = 0, m = static_cast<int>(random() % 4); j < m; ++j) css += pick(props) + L":" + pick(values) + L";";
            css += L"}";
        }
        auto root = makeElement("div");
        for (int i = 0; i < 6; ++i) root->add(make(0));
        const bool markdown = random() % 4 == 0;
        const UINT width = random() % 2 ? 240u : 800u, height = random() % 2 ? 160u : 600u, dpi = random() % 3 == 0 ? 144u : 96u;
        const auto theme = random() % 3 == 0 ? eve::Theme::dark : eve::Theme::light;
        const auto started = std::chrono::steady_clock::now();
        (void)survive(std::format("random document {}", round), page(css, std::move(root)), markdown, width, height, dpi, theme);
        slowest = std::max(slowest, static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count()));
    }
    CHECK_MSG(slowest < 5000, "slowest random document took " + std::to_string(slowest) + " ms");
}
