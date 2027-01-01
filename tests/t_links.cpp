#include "t_rich_render_support.h"

// Hyperlinks in the rich document previews: which addresses are openable at all, and where the clickable areas of those links
// lie on a page.
namespace {
using namespace tests;
using namespace tests::richtest;

std::vector<std::wstring> targets(const eve::PreviewPage& page) {
    std::vector<std::wstring> out;
    for (const auto& link : page.links) out.push_back(link.target);
    return out;
}
std::vector<std::wstring> wide(std::initializer_list<const wchar_t*> list) { return {list.begin(), list.end()}; }

eve::PreviewPage render(std::string extension, std::string_view source, UINT width = 400, UINT height = 300) {
    ThemeScope scope(eve::Theme::light);
    auto doc = openEnglish(std::move(extension), bytes(source));
    doc.view = {width, height, 96};
    return take(doc.handler->render_preview_page(doc, 512, 0));
}

Region regionOf(const RECT& area) {
    return {static_cast<UINT>(area.left), static_cast<UINT>(area.top), static_cast<UINT>(area.right), static_cast<UINT>(area.bottom)};
}
bool insideBitmap(const RECT& area, const eve::Bitmap& bitmap) {
    return area.left >= 0 && area.top >= 0 && area.right <= static_cast<LONG>(bitmap.width) && area.bottom <= static_cast<LONG>(bitmap.height) &&
           area.right > area.left && area.bottom > area.top;
}
}

EVE_TEST(links_only_web_and_mail_addresses_are_openable) {
    for (const wchar_t* url : {L"http://example.com", L"https://example.com/a?b=c#d", L"HTTPS://EXAMPLE.COM", L"mailto:a@b.co",
                               L"mailto:a@b.co?subject=Hi%20there", L"http://[::1]:8080/x", L"https://example.com:8443"})
        CHECK(eve::isOpenableLink(url));
    for (const wchar_t* url : {L"", L"javascript:alert(1)", L"data:text/html,<b>x</b>", L"file:///C:/Windows/System32/calc.exe",
                               L"\\\\server\\share\\x.exe", L"C:\\Windows\\System32\\calc.exe", L"calc.exe", L"ms-msdt:/id+PCWDiagnostic",
                               L"ftp://example.com", L"http:/example.com", L"http://", L"https:///path", L"https://user:pw@example.com",
                               L"https://user@example.com/", L"http://example.com@evil.example/", L" https://example.com",
                               L"https://example.com/a b", L"https://exa\tmple.com", L"https://example.com/\u0085", L"https://example.com\\x",
                               L"mailto:", L"mailto:a@b.co?attach=C:/secret.txt", L"mailto:a@b.co?subject=x&Attach=C:/secret",
                               L"vscode://x", L"search-ms:query=x", L"#top", L"docs/readme.md"})
        CHECK(!eve::isOpenableLink(url));
    // Long addresses are fine up to 2048 characters.
    CHECK(eve::isOpenableLink(std::wstring(L"https://example.com/") + std::wstring(2000, L'a')));
    CHECK(!eve::isOpenableLink(std::wstring(L"https://example.com/") + std::wstring(2100, L'a')));
}

EVE_TEST(links_markdown_links_are_areas_over_their_text) {
    const auto page = render(".md", "[Example](https://example.com/page) and [Mail](mailto:a@b.co) [Bad](javascript:alert(1)) "
                                    "[Relative](docs/a.md) [Anchor](#top)\n");
    CHECK(targets(page) == wide({L"https://example.com/page", L"mailto:a@b.co"}));
    for (const auto& link : page.links) {
        CHECK(insideBitmap(link.area, page.bitmap));
        CHECK(link.area.right - link.area.left > 20 && link.area.bottom - link.area.top >= 10 && link.area.bottom - link.area.top < 40);
        CHECK(ink(page.bitmap, kWhite, 0, regionOf(link.area)).count > 30);   // the blue, underlined text is there
    }
    CHECK(page.links[0].area.right <= page.links[1].area.left);                  // reading order, no overlap
    // The word between the two links is not part of either area.
    const int gap = page.links[1].area.left - page.links[0].area.right;
    CHECK(gap > 8);
    CHECK(!ink(page.bitmap, kWhite, 0, {static_cast<UINT>(page.links[0].area.right + 2), static_cast<UINT>(page.links[0].area.top),
                                        static_cast<UINT>(page.links[1].area.left - 2), static_cast<UINT>(page.links[0].area.bottom)})
               .empty());
}

EVE_TEST(links_html_addresses_are_trimmed_and_filtered) {
    const auto page = render(".html",
        R"html(<p><a href="  https://example.com/x  ">one</a> <a href="HTTPS://EXAMPLE.COM/Up">two</a>
           <a href="javascript:void(0)">three</a> <a name="anchor">four</a> <a href="#top">five</a> <a href="">six</a>
           <a href="https://user@evil.example/">seven</a> <a href="ftp://example.com/">eight</a> <a href="mailto:a@b.co">nine</a>
           <a href="https://example.com/hidden" style="visibility:hidden">ten</a> <a href="file:///C:/x.exe">eleven</a></p>)html");
    CHECK(targets(page) == wide({L"https://example.com/x", L"HTTPS://EXAMPLE.COM/Up", L"mailto:a@b.co"}));
}

EVE_TEST(links_an_image_inside_a_link_is_clickable) {
    const auto uri = dataUri(solidPng(40, 20, 0x3366CC));
    std::string address(uri.size(), '\0');   // a base64 data address is ASCII
    std::ranges::transform(uri, address.begin(), [](wchar_t c) { return static_cast<char>(c); });
    const std::string html = "<p><a href=\"https://example.com/badge\"><img src=\"" + address + "\" width=\"40\" height=\"20\"></a></p>";
    const auto page = render(".html", html);
    CHECK(targets(page) == wide({L"https://example.com/badge"}));
    const RECT& area = page.links[0].area;
    CHECK(insideBitmap(area, page.bitmap));
    const auto image = find(page.bitmap, 0x3366CC, 2);
    CHECK(image.width() == 40 && image.height() == 20);
    CHECK(area.left <= image.left && area.right > image.right && area.top <= image.top && area.bottom > image.bottom);
}

EVE_TEST(links_a_wrapped_link_has_an_area_per_line) {
    std::string words;
    for (int i = 0; i < 40; ++i) words += "alpha" + std::to_string(i) + " ";
    const auto page = render(".html", "<p><a href=\"https://example.com/long\">" + words + "</a></p>", 300, 400);
    CHECK(page.links.size() >= 3);
    int previousTop = -1;
    for (const auto& link : page.links) {
        CHECK(link.target == L"https://example.com/long");
        CHECK(insideBitmap(link.area, page.bitmap));
        CHECK(link.area.top > previousTop);   // one per line, top to bottom
        previousTop = link.area.top;
    }
}

EVE_TEST(links_move_with_the_scroll_position) {
    std::string markdown;
    for (int i = 0; i < 60; ++i) markdown += "Paragraph number " + std::to_string(i) + " is just filler text.\n\n";
    markdown += "[Middle](https://example.com/middle)\n\n";
    for (int i = 0; i < 60; ++i) markdown += "Paragraph after the link number " + std::to_string(i) + " is filler too.\n\n";
    ThemeScope scope(eve::Theme::light);
    auto doc = openEnglish(".md", bytes(markdown));
    doc.view = {400, 300, 96};
    const auto at = [&](size_t first) { return take(doc.handler->render_preview_page(doc, 512, first)); };
    CHECK(at(0).links.empty());   // the link is far below the first screen
    size_t first = 0;
    while (first < 1000 && at(first).links.empty()) first += 4;   // scroll until it comes into view
    const auto seen = at(first), moved = at(first + 1);
    CHECK(targets(seen) == wide({L"https://example.com/middle"}) && targets(moved) == targets(seen));
    CHECK(insideBitmap(moved.links[0].area, moved.bitmap));
    // One scroll row (20 px at 96 dpi) further down the page, the link is 20 px higher.
    CHECK(seen.links[0].area.top - moved.links[0].area.top == 20);
    CHECK(ink(moved.bitmap, kWhite, 0, regionOf(moved.links[0].area)).count > 30);
    CHECK(at(100000).links.empty());   // the end of the page
}

EVE_TEST(links_rtf_hyperlinks_open_and_unsafe_ones_stay_plain) {
    const auto page = render(".rtf",
        R"rtf({\rtf1 Go to {\field{\*\fldinst{HYPERLINK "http://example.com/a?b=1&c=2"}}{\fldrslt{\ul link text}}} now\par
               {\field{\*\fldinst HYPERLINK "javascript:alert(1)"}{\fldrslt click}}\par})rtf");
    CHECK(targets(page) == wide({L"http://example.com/a?b=1&c=2"}));
    CHECK(insideBitmap(page.links[0].area, page.bitmap));
}

EVE_TEST(links_a_page_keeps_a_bounded_number_of_areas) {
    std::string html = "<p style=\"font-size:3px\">";
    for (int i = 0; i < 6000; ++i) html += "<a href=\"https://example.com/" + std::to_string(i) + "\">.</a>";
    html += "</p>";
    const auto page = render(".html", html);
    CHECK(page.links.size() == 4096);   // the limit, and the rest of the links stay inert
    for (const auto& link : page.links) CHECK(eve::isOpenableLink(link.target));
}

EVE_TEST(links_other_previews_have_none) {
    ThemeScope scope(eve::Theme::light);
    auto doc = openEnglish(".json", bytes(R"({"url": "https://example.com"})"));
    doc.view = {400, 300, 96};
    CHECK(take(doc.handler->render_preview_page(doc, 512, 0)).links.empty());
}
