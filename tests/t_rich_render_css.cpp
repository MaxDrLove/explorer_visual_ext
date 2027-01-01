#include "rich_css.h"
#include "t_rich_render_support.h"

// The CSS subset of the rich document renderer: values, selectors, the cascade, custom properties and media queries.
namespace {
using namespace tests;
using namespace tests::richtest;
namespace css = eve::rich::css;

[[noreturn]] void wrong(const std::string& what, const std::string& got, const std::string& wanted) {
    throw std::runtime_error(std::format("{}: got [{}], expected [{}]", what, got, wanted));
}

std::string hex(uint32_t value) { return std::format("{:08x}", value); }

void expectColor(std::wstring_view text, uint32_t argb, bool dark = false) {
    const auto color = css::parseColor(text, dark);
    if (!color) wrong(narrow(text), "none", hex(argb));
    if (*color != argb) wrong(narrow(text), hex(*color), hex(argb));
}
void expectNoColor(std::wstring_view text) {
    if (const auto color = css::parseColor(text)) wrong(narrow(text), hex(*color), "none");
}

css::UnitContext units() {
    css::UnitContext context;
    context.fontSize = 20;
    context.rootFontSize = 10;
    context.viewportWidth = 800;
    context.viewportHeight = 600;
    return context;
}
void expectLength(std::wstring_view text, float px, float pct = 0) {
    const auto length = css::parseLength(text, units());
    if (!length.valid) wrong(narrow(text), "invalid", std::format("{}px {}%", px, pct));
    if (std::abs(length.px - px) > .01f || std::abs(length.pct - pct) > .01f)
        wrong(narrow(text), std::format("{}px {}%", length.px, length.pct), std::format("{}px {}%", px, pct));
}
void expectNoLength(std::wstring_view text) {
    if (css::parseLength(text, units()).valid) wrong(narrow(text), "valid", "invalid");
}

bool media(std::wstring_view query, float width = 800, bool dark = false) {
    css::Media environment;
    environment.width = width;
    environment.dark = dark;
    return css::mediaMatches(query, environment);
}

// A small document whose elements have ids, for selector tests.
Tree selectorTree() {
    auto tree = page(L"",
        el("div", {{"id", L"main"}, {"class", L"wide dark"}},
            el("ul", {{"id", L"list"}},
                el("li", {{"id", L"l1"}}, txt(L"one")),
                el("li", {{"id", L"l2"}, {"class", L"on"}}, txt(L"two")),
                el("li", {{"id", L"l3"}, {"data-x", L"abc-xyz"}}, txt(L"three"))),
            el("p", {{"id", L"para"}, {"lang", L"en-US"}},
                el("code", {{"id", L"c1"}}, txt(L"x")),
                el("a", {{"id", L"link"}, {"href", L"#"}, {"data-x", L"one two"}}, txt(L"a"))),
            el("pre", {{"id", L"pre"}}, el("code", {{"id", L"c2"}}, txt(L"y"))),
            el("p", {{"id", L"empty"}}),
            el("input", {{"id", L"chk"}, {"type", L"checkbox"}, {"checked", L""}}),
            el("input", {{"id", L"off"}, {"disabled", L""}})));
    return tree;
}

std::string idsMatching(const std::vector<css::ElementView>& views, std::wstring_view selector) {
    css::Sheet sheet;
    sheet.parse(std::wstring(selector) + L"{color:red}", css::Media{}, css::Origin::author);
    std::string ids;
    for (int32_t i = 0; i < static_cast<int32_t>(views.size()); ++i) {
        std::vector<css::Match> found;
        sheet.collect(i, views, found);
        if (found.empty()) continue;
        const auto* id = views[static_cast<size_t>(i)].node->attribute("id");
        if (!ids.empty()) ids += ' ';
        ids += id ? narrow(*id) : views[static_cast<size_t>(i)].node->tag;
    }
    return ids;
}

// Which of the candidate colours a `div#a.x` 60 px wide is drawn in (0 when none of them shows up as a 60 px box).
uint32_t boxColour(const std::wstring& css, std::initializer_list<uint32_t> candidates, const std::wstring& style = L"",
                   eve::Theme theme = eve::Theme::light, UINT width = 400) {
    Rig rig(page(css, el("div", {{"id", L"a"}, {"class", L"x"}, {"style", L"width:60px;height:20px;" + style}})), false, width, 300, 96, theme);
    const auto shown = rig.page();
    for (const uint32_t candidate : candidates)
        if (find(shown.bitmap, candidate).width() == 60) return candidate;
    return 0;
}
}

EVE_TEST(rich_render_css_colours_parse_every_notation) {
    expectColor(L"#f00", 0xFFFF0000);
    expectColor(L"#f008", 0x88FF0000);
    expectColor(L"#ff0000", 0xFFFF0000);
    expectColor(L"#ff000080", 0x80FF0000);
    expectColor(L"  #0F0  ", 0xFF00FF00);
    expectColor(L"rgb(255, 0, 0)", 0xFFFF0000);
    expectColor(L"rgb(255 0 0 / 50%)", 0x80FF0000);
    expectColor(L"rgba(0,0,255,.5)", 0x800000FF);
    expectColor(L"rgb(100%, 0%, 0%)", 0xFFFF0000);
    expectColor(L"rgb(300, -5, 0)", 0xFFFF0000);
    expectColor(L"hsl(120, 100%, 50%)", 0xFF00FF00);
    expectColor(L"hsl(0 0% 100%)", 0xFFFFFFFF);
    expectColor(L"hsla(240, 100%, 50%, 0.25)", 0x400000FF);
    expectColor(L"red", 0xFFFF0000);
    expectColor(L"RED", 0xFFFF0000);
    expectColor(L"RebeccaPurple", 0xFF663399);
    expectColor(L"gray", 0xFF808080);
    expectColor(L"transparent", 0);
    expectColor(L"light-dark(#ffffff, #000000)", 0xFFFFFFFF, false);
    expectColor(L"light-dark(#ffffff, #000000)", 0xFF000000, true);
    for (const wchar_t* bad : {L"currentcolor", L"#12", L"#gggggg", L"#fffffff", L"rgb(", L"rgb(1,2)", L"notacolor", L"", L"#", L"rgb()"})
        expectNoColor(bad);
}

EVE_TEST(rich_render_css_lengths_resolve_units_and_calc) {
    expectLength(L"12px", 12);
    expectLength(L"1.5em", 30);
    expectLength(L"2rem", 20);
    expectLength(L"50%", 0, 50);
    expectLength(L"10vw", 80);
    expectLength(L"10vh", 60);
    expectLength(L"100vmin", 600);
    expectLength(L"100vmax", 800);
    expectLength(L"12pt", 16);
    expectLength(L"1in", 96);
    expectLength(L"1pc", 16);
    expectLength(L".5em", 10);
    expectLength(L"+3px", 3);
    expectLength(L"-5px", -5);
    expectLength(L"1e3px", 1000);
    expectLength(L"0", 0);
    expectLength(L"calc(100% - 20px)", -20, 100);
    expectLength(L"calc(2 * (3px + 1em))", 46);
    expectLength(L"calc(100vw - 2 * 1rem)", 780);
    expectLength(L"calc(10px + 5%)", 10, 5);
    expectLength(L"calc(((((1px)))))", 1);
    expectLength(L"min(10px, 20px)", 10);
    expectLength(L"max(10px, 2em)", 40);
    expectLength(L"clamp(10px, 5vw, 100px)", 40);
    for (const wchar_t* bad : {L"12", L"abc", L"12 px", L"auto", L"NaN", L"infinity", L"calc(1px / 0)", L"calc(infinity * 1px)", L"", L"px"})
        expectNoLength(bad);
    // Absurd magnitudes are clamped to something finite instead of becoming infinity or NaN.
    const auto huge = css::parseLength(L"1e39px", units());
    CHECK(huge.valid && std::isfinite(huge.px) && huge.px > 1e30f);
    const auto tiny = css::parseLength(L"1e-3px", units());
    CHECK(tiny.valid && tiny.px > 0.0009f && tiny.px < 0.0011f);
}

EVE_TEST(rich_render_css_declarations_split_on_top_level_semicolons) {
    const auto list = css::parseDeclarations(
        L"COLOR: Red; background : #fff !important; ;; bad; width:10px; --Custom-Name: A B; "
        L"background-image: url(data:image/png;base64,AAAA); content: \"a;b\"; margin: 1px 2px");
    CHECK(list.size() == 7);
    CHECK(list[0].property == "color" && list[0].value == L"Red" && !list[0].important);
    CHECK(list[1].property == "background" && list[1].value == L"#fff" && list[1].important);
    CHECK(list[2].property == "width" && list[2].value == L"10px");
    CHECK(list[3].property == "--Custom-Name" && list[3].value == L"A B");
    CHECK(list[4].property == "background-image" && list[4].value == L"url(data:image/png;base64,AAAA)");
    CHECK(list[5].property == "content" && list[5].value == L"\"a;b\"");
    CHECK(list[6].property == "margin" && list[6].value == L"1px 2px");
    CHECK(css::parseDeclarations(L"").empty());
    CHECK(css::parseDeclarations(L";;;").empty());
}

EVE_TEST(rich_render_css_media_queries_follow_the_pane) {
    CHECK(media(L"screen") && media(L"all") && media(L"") && !media(L"print"));
    CHECK(media(L"not print") && media(L"only screen and (min-width: 1px)"));
    CHECK(media(L"(min-width: 600px)") && !media(L"(max-width: 600px)"));
    CHECK(media(L"(max-width: 600px)", 500) && !media(L"(min-width: 600px)", 500));
    CHECK(media(L"(min-width: 40em)") && !media(L"(min-width: 40em)", 500));
    CHECK(media(L"screen and (min-width: 400px) and (max-width: 900px)"));
    CHECK(!media(L"screen and (min-width: 400px) and (max-width: 900px)", 1000));
    CHECK(media(L"print, (min-width: 100px)") && !media(L"print, (min-width: 1000px)"));
    CHECK(media(L"(orientation: landscape)"));
    CHECK(!media(L"(prefers-color-scheme: dark)") && media(L"(prefers-color-scheme: light)"));
    CHECK(media(L"(prefers-color-scheme: dark)", 800, true) && !media(L"(prefers-color-scheme: light)", 800, true));
    CHECK(!media(L"(prefers-reduced-motion: reduce)"));
    CHECK(!media(L"garbage (("));
}

EVE_TEST(rich_render_css_variables_substitute_with_fallbacks_and_limits) {
    const css::VarMap vars{{"--a", L"red"}, {"--b", L"var(--a)"}, {"--loop", L"var(--loop)"}, {"--x", L"var(--y)"}, {"--y", L"var(--x)"},
                           {"--w", L"4px"}};
    const auto expand = [&](std::wstring_view text) { return css::substituteVars(text, vars); };
    CHECK(expand(L"var(--a)") == L"red");
    CHECK(expand(L"var( --a )") == L"red");
    CHECK(expand(L"var(--b)") == L"red");
    CHECK(expand(L"1px solid var(--a)") == L"1px solid red");
    CHECK(expand(L"var(--w) var(--w)") == L"4px 4px");
    CHECK(expand(L"calc(var(--w) * 2)") == L"calc(4px * 2)");
    CHECK(expand(L"var(--missing, blue)") == L"blue");
    CHECK(expand(L"var(--missing, var(--a))") == L"red");
    CHECK(expand(L"var(--missing, var(--missing2, green))") == L"green");
    CHECK(expand(L"-var(--a)") == L"-red");
    CHECK(expand(L"avar(--a)") == L"avar(--a)");
    CHECK(!expand(L"var(--missing)"));
    CHECK(!expand(L"var(--a"));
    CHECK(!expand(L"var(--loop)"));
    CHECK(!expand(L"var(--x)"));
    CHECK(css::hasVar(L"1px var(--a)") && !css::hasVar(L"1px red"));

    // Chains beyond the nesting limit and exponential fan-out are refused rather than expanded.
    css::VarMap chain;
    for (int i = 0; i < 20; ++i) chain["--c" + std::to_string(i)] = L"var(--c" + std::to_wstring(i + 1) + L")";
    chain["--c20"] = L"1px";
    CHECK(!css::substituteVars(L"var(--c0)", chain));
    css::VarMap blast;
    blast["--v0"] = L"1px";
    for (int i = 1; i <= 7; ++i) blast["--v" + std::to_string(i)] = std::format(L"var(--v{0}) var(--v{0}) var(--v{0}) var(--v{0})", i - 1);
    std::optional<std::wstring> expanded;
    CHECK(millis([&] { expanded = css::substituteVars(L"var(--v7)", blast); }) < 1000);
    CHECK(!expanded || expanded->size() <= 16384);
}

EVE_TEST(rich_render_css_selectors_match_the_right_elements) {
    const auto tree = selectorTree();
    const auto views = css::flatten(*tree.root, 1000);
    struct Case {
        const wchar_t* selector;
        const char* ids;
    };
    const Case cases[] = {
        {L"li", "l1 l2 l3"},
        {L"LI", "l1 l2 l3"},
        {L".wide", "main"},
        {L".wide.dark", "main"},
        {L".wide.light", ""},
        {L"#main", "main"},
        {L"div#main.wide > ul#list > li.on", "l2"},
        {L"body  >  div", "main"},
        {L"div > ul", "list"},
        {L"div ul > li", "l1 l2 l3"},
        {L"body > li", ""},
        {L"li + li", "l2 l3"},
        {L"li ~ li", "l2 l3"},
        {L"li:first-child", "l1"},
        {L"li:last-child", "l3"},
        {L"li:only-child", ""},
        {L"li:nth-child(2)", "l2"},
        {L"li:nth-child(odd)", "l1 l3"},
        {L"li:nth-child(even)", "l2"},
        {L"li:nth-child(2n)", "l2"},
        {L"li:nth-child(2n+1)", "l1 l3"},
        {L"li:nth-child(-n+2)", "l1 l2"},
        {L"li:nth-child(n+2)", "l2 l3"},
        {L"li:nth-last-child(1)", "l3"},
        {L"li:first-of-type", "l1"},
        {L"li:last-of-type", "l3"},
        {L"li:nth-of-type(2)", "l2"},
        {L"ul:only-of-type", "list"},
        {L"p:only-of-type", ""},
        {L"li:not(.on)", "l1 l3"},
        {L"li:not(:first-child)", "l2 l3"},
        {L"p:not(.x):not(.y)", "para empty"},
        {L":not(pre) > code", "c1"},
        {L":not(p) > code", "c2"},
        {L"pre > code", "c2"},
        {L"p code", "c1"},
        {L":is(ul, ol) > li", "l1 l2 l3"},
        {L":is(p, pre) > code", "c1 c2"},
        {L"[data-x]", "l3 link"},
        {L"[data-x=\"abc-xyz\"]", "l3"},
        {L"[data-x=abc-xyz]", "l3"},
        {L"[data-x^=\"abc\"]", "l3"},
        {L"[data-x$=\"xyz\"]", "l3"},
        {L"[data-x*=\"c-x\"]", "l3"},
        {L"[data-x~=\"two\"]", "link"},
        {L"[lang|=\"en\"]", "para"},
        {L"[data-x=\"ABC-XYZ\" i]", "l3"},
        {L"[data-x=\"ABC-XYZ\"]", ""},
        {L"a:link", "link"},
        {L":any-link", "link"},
        {L":root", "html"},
        {L"p:empty", "empty"},
        {L"input:checked", "chk"},
        {L"input:disabled", "off"},
        {L"input:enabled", "chk"},
        {L"div > *", "list para pre empty chk off"},
        {L"h1, ul", "list"},
        {L"h1,ul,pre", "list pre"},
        {L"li:hover", ""},
        {L"li::before", ""},
        {L"li:nonsense", ""},
    };
    for (const auto& [selector, ids] : cases)
        if (const auto got = idsMatching(views, selector); got != ids) wrong(narrow(selector), got, ids);
    // Malformed selectors never match and never throw.
    for (const wchar_t* broken : {L"li[", L"::", L"li:nth-child(", L":not(", L"[=x]", L"#", L".", L">", L"li >", L"li,", L",li", L":is()", L"a b c d e f"})
        (void)idsMatching(views, broken);
}

EVE_TEST(rich_render_css_cascade_orders_by_origin_specificity_and_importance) {
    constexpr uint32_t red = 0xFF0000, green = 0x00FF00, blue = 0x0000FF;
    const auto both = {red, green, blue};
    CHECK(boxColour(L"div{background:#ff0000}", both) == red);
    CHECK(boxColour(L"#a{background:#00ff00} div{background:#ff0000}", both) == green);         // id beats tag
    CHECK(boxColour(L".x{background:#00ff00} div{background:#ff0000}", both) == green);         // class beats tag
    CHECK(boxColour(L"#a{background:#00ff00} .x{background:#ff0000}", both) == green);
    CHECK(boxColour(L".x{background:#ff0000} .x{background:#0000ff}", both) == blue);           // later wins a tie
    CHECK(boxColour(L"div.x{background:#ff0000} .x{background:#0000ff}", both) == red);         // but not over specificity
    CHECK(boxColour(L"div{background:#00ff00 !important} #a{background:#ff0000}", both) == green);
    CHECK(boxColour(L"#a{background:#ff0000}", both, L"background:#0000ff") == blue);          // style attribute
    CHECK(boxColour(L"#a{background:#ff0000 !important}", both, L"background:#0000ff") == red);
    CHECK(boxColour(L"#a{background:#ff0000 !important}", both, L"background:#0000ff !important") == blue);
    CHECK(boxColour(L"div{background:#00ff00; background:#zzz}", both) == green);               // invalid value is dropped
    CHECK(boxColour(L"div{background:#00ff00; background:}", both) == green);
    CHECK(boxColour(L"div{background:#00ff00}\n/* comment */ div{/* x */background:#0000ff}", both) == blue);
    CHECK(boxColour(L"div{background:#00ff00", both) == green);                                 // unterminated rule still applies
    CHECK(boxColour(L"}} div{background:#00ff00}", both) == green);                             // stray closing braces
    CHECK(boxColour(L"p{background:#ff0000} div{background:#0000ff}", both) == blue);
    CHECK(boxColour(L"body div{background:#ff0000} html > body > div.x{background:#0000ff}", both) == blue);
}

EVE_TEST(rich_render_css_media_rules_apply_only_when_they_match) {
    constexpr uint32_t red = 0xFF0000, green = 0x00FF00, blue = 0x0000FF;
    const auto both = {red, green, blue};
    const std::wstring base = L"div{background:#ff0000} ";
    CHECK(boxColour(base + L"@media (min-width: 300px){ div{background:#00ff00} }", both) == green);
    CHECK(boxColour(base + L"@media (max-width: 100px){ div{background:#00ff00} }", both) == red);
    CHECK(boxColour(base + L"@media print{ div{background:#00ff00} }", both) == red);
    CHECK(boxColour(base + L"@media screen and (min-width: 300px) and (max-width: 500px){ div{background:#00ff00} }", both) == green);
    CHECK(boxColour(base + L"@media (min-width: 300px){ @media (max-width: 100px){ div{background:#00ff00} } }", both) == red);
    CHECK(boxColour(base + L"@supports (display:grid){ div{background:#00ff00} }", both) != 0);
    CHECK(boxColour(base + L"@keyframes k{from{background:#0000ff} to{background:#00ff00}} @font-face{font-family:x;src:url(http://localhost:9/x.woff)}", both) == red);
    CHECK(boxColour(L"@import url(\"http://localhost:9/x.css\"); @charset \"utf-8\"; div{background:#0000ff}", both) == blue);

    // A page that adapts to the colour scheme sees the matching branch.
    const auto adaptive = [](eve::Theme theme) {
        return Rig(page(L"div{background:#ff0000} body{background:#ffffff} @media (prefers-color-scheme: dark){ body{background:#101010} div{background:#00ff00} }",
                        el("div", {{"style", L"width:60px;height:20px"}})), false, 400, 300, 96, theme).page().bitmap;
    };
    const auto dark = adaptive(eve::Theme::dark), light = adaptive(eve::Theme::light);
    CHECK(rgbAt(dark, 2, 2) == 0x101010 && find(dark, 0x00FF00).width() == 60);
    CHECK(rgbAt(light, 2, 2) == kWhite && find(light, 0xFF0000).width() == 60);
}

EVE_TEST(rich_render_css_custom_properties_inherit_and_fall_back) {
    constexpr uint32_t red = 0xFF0000, green = 0x00FF00, blue = 0x0000FF;
    const auto all = {red, green, blue};
    CHECK(boxColour(L":root{--c:#00ff00} div{background:var(--c)}", all) == green);
    CHECK(boxColour(L"div{background:var(--missing,#0000ff)}", all) == blue);
    CHECK(boxColour(L":root{--c:#ff0000} body{--c:#00ff00} div{background:var(--c)}", all) == green);   // nearest definition wins
    CHECK(boxColour(L":root{--c:#ff0000} .x{--c:#0000ff} div{background:var(--c)}", all) == blue);
    CHECK(boxColour(L":root{--a:var(--b); --b:#00ff00} div{background:var(--a)}", all) == green);
    CHECK(boxColour(L"div{--c:#00ff00;background:#ff0000;background:var(--c)}", all) == green);
    CHECK(boxColour(L":root{--c:#00ff00} div{background:var(--c)}", all, L"background:var(--c)") == green);
    CHECK(boxColour(L"div{--a:var(--a);background:var(--a,#0000ff)}", all) != red);   // a self-referencing variable never resolves
}

EVE_TEST(rich_render_css_length_units_size_boxes) {
    const auto width = [](const std::wstring& declarations, UINT viewWidth = 400) {
        Rig rig(page(L"body{margin:0}", el("div", {{"style", L"background:#ff0000;height:10px;" + declarations}})), false, viewWidth);
        return find(rig.page().bitmap, 0xFF0000).width();
    };
    CHECK(width(L"width:80px") == 80);
    CHECK(width(L"width:5em") == 65);                                      // the page's text is 13 px
    CHECK(width(L"width:50%") == 193);                                     // half of the 386 px page
    CHECK(width(L"width:calc(50% - 10px)") == 183);
    CHECK(width(L"width:calc(10px + 2 * 20px)") == 50);
    CHECK(width(L"width:min(100px, 50%)") == 100);
    CHECK(width(L"width:max(100px, 10%)") == 100);
    CHECK(width(L"width:clamp(20px, 50%, 30px)") == 30);
    CHECK(width(L"width:min(600px, 100%)") == 400);                        // the percentage wins inside a narrow pane
    CHECK(width(L"width:min(600px, 100%)", 800) == 600);
    CHECK(width(L"width:max(50%, 300px)", 400) == 300);
    CHECK(width(L"width:calc(50% - 1000px)") == 0);                        // a negative result collapses to nothing
    CHECK(width(L"width:1in") == 96);
    CHECK(width(L"width:12pt") == 16);
    CHECK(width(L"width:100px;max-width:40px") == 40);
    CHECK(width(L"width:10px;min-width:70px") == 70);
    CHECK(width(L"width:-50px") == 400);                                   // negative widths are invalid: the box stays auto
}
