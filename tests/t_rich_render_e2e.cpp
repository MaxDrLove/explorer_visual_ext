// End to end: real Markdown and HTML bytes through the parsers, the handler, the layout and the painter.
#include "t_rich_render_support.h"

namespace {
using namespace tests;
using namespace tests::richtest;

constexpr std::string_view kReadme = R"md(# Project Title

[![Build](https://img.shields.io/badge/build-passing-green.svg)](https://example.com/ci) [![License](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

A **bold** claim, some *emphasis*, `inline code` and a [link](https://example.com).

## Features

- [x] Fast rendering
- [ ] World peace
  - nested item one
  - nested item two

1. First
2. Second

> A quoted remark
> over two lines.

| Name  | Value |
|-------|------:|
| alpha |     1 |
| beta  |    22 |

```cpp
int main() { return 0; } // done
```

---

Final paragraph.
)md";

constexpr std::string_view kReport = R"html(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><title>Quarterly report</title>
<meta name="description" content="Figures for the quarter">
<style>
 body { background: #fffbe6; color: #102a43; font-family: Georgia, serif; margin: 16px }
 h1 { color: #c0392b; border-bottom: 2px solid #c0392b }
 table { border-collapse: collapse; width: 100% }
 td, th { border: 1px solid #334e68; padding: 4px 8px }
 th { background: #d9e2ec }
 .note { background: #e3f9e5; padding: 8px; border-left: 4px solid #2f8132 }
</style></head>
<body>
<h1>Quarterly report</h1>
<p class="note" style="color: #2f8132">All figures are <b>preliminary</b>.</p>
<table><tr><th>Region</th><th>Revenue</th></tr><tr><td>North</td><td>12</td></tr><tr><td>South</td><td>7</td></tr></table>
<script>document.body.style.background = 'black'</script>
<img src="https://example.com/chart.png" width="120" height="60" alt="chart">
</body></html>
)html";

constexpr std::string_view kLetter = R"rtf({\rtf1\ansi\ansicpg1252\deff0{\fonttbl{\f0\fswiss Arial;}{\f1\fmodern Courier New;}}
{\colortbl;\red192\green57\blue43;\red9\green105\blue218;}
{\info{\title Quarterly notes}}
\pard\sa120\f0\fs40\b\cf1 Heading\b0\cf0\fs22\par
\pard A \b bold\b0  and \i italic\i0  word, with a {\field{\*\fldinst{HYPERLINK "https://example.com"}}{\fldrslt{\cf2\ul link}}}.\par
\trowd\trgaph108\cellx2000\cellx4000
\intbl Alpha\cell 1\cell\row
\intbl Beta\cell 22\cell\row
\pard\par
})rtf";

eve::PreviewPage render(std::string_view ext, std::string_view text, UINT width, UINT height, size_t first = 0, eve::Theme theme = eve::Theme::light) {
    ThemeScope scope(theme);
    auto doc = openEnglish(std::string(ext), bytes(text));
    doc.view = {width, height, 96};
    return take(doc.handler->render_preview_page(doc, 512, first));
}

bool hasDetail(const eve::Properties& properties, std::wstring_view key, std::wstring_view value) {
    for (const auto& [name, shown] : properties.details)
        if (name == key && (value.empty() ? shown != L"0" : shown == value)) return true;
    return false;
}
}

EVE_TEST(rich_e2e_readme_markdown) {
    const auto shown = render(".md", kReadme, 520, 1400);
    validate(shown.bitmap, 2048);
    CHECK(!ink(shown.bitmap, kWhite, 40, {0, 0, 520, 70}).empty());                  // the title
    CHECK(find(shown.bitmap, 0xF6F8FA).count > 400);                                 // the code panel
    CHECK(find(shown.bitmap, 0x0969DA, 40).count > 8);                               // links
    CHECK(!lineRows(shown.bitmap, 0xD0D7DE, 100, {}, 2).empty());                    // table borders and the rule
    CHECK(find(shown.bitmap, 0x24292F, 40).count > 300);                             // body text
    CHECK(shown.total == 0);                                                         // it all fits
}

EVE_TEST(rich_e2e_readme_scrolls) {
    const auto top = render(".md", kReadme, 520, 340);
    CHECK(top.total > top.visible);
    const auto later = render(".md", kReadme, 520, 340, top.total);
    CHECK(later.first + later.visible <= later.total);
    CHECK(!sameBits(top.bitmap, later.bitmap));
    validate(later.bitmap, 1024);
}

EVE_TEST(rich_e2e_readme_properties) {
    auto doc = openEnglish(".md", bytes(kReadme));
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.comment.find(L"2 headings") != std::wstring::npos);
    CHECK(properties.comment.find(L"words") != std::wstring::npos);
    CHECK(hasDetail(properties, L"Headings", L"2"));
}

EVE_TEST(rich_e2e_html_page_with_styles) {
    const auto shown = render(".html", kReport, 480, 400);
    validate(shown.bitmap, 1024);
    CHECK(within(rgbAt(shown.bitmap, 3, shown.bitmap.height - 3), 0xFFFBE6, 2));     // the author's canvas, not the script's black
    CHECK(find(shown.bitmap, 0xC0392B, 30).count > 200);                             // the title and its rule
    CHECK(find(shown.bitmap, 0xD9E2EC).count > 300);                                 // the header cells
    CHECK(find(shown.bitmap, 0xE3F9E5).count > 300);                                 // the note box
    CHECK(find(shown.bitmap, 0x2F8132, 30).count > 100);                             // its border and inline colour
    CHECK(find(shown.bitmap, 0x000000, 0).empty());                                  // nothing ran
}

EVE_TEST(rich_e2e_html_properties) {
    auto doc = openEnglish(".htm", bytes(kReport));
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.comment.starts_with(L"Quarterly report"));
    CHECK(hasDetail(properties, L"Title", L"Quarterly report"));
    CHECK(hasDetail(properties, L"Description", L"Figures for the quarter"));
    CHECK(hasDetail(properties, L"Language", L"en"));
}

EVE_TEST(rich_e2e_rtf_document) {
    const auto shown = render(".rtf", kLetter, 480, 400);
    validate(shown.bitmap, 1024);
    CHECK(within(rgbAt(shown.bitmap, 2, 2), kWhite, 2));                             // white paper
    CHECK(find(shown.bitmap, 0xC0392B, 40).count > 60);                              // the red heading
    CHECK(find(shown.bitmap, 0x0969DA, 40).count > 20);                              // the link
    CHECK(find(shown.bitmap, 0x24292F, 40).count > 100);                             // body text
    auto doc = openEnglish(".rtf", bytes(kLetter));
    CHECK(doc.handler->name() == "RichDocumentHandler");
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(hasDetail(properties, L"Title", L"Quarterly notes"));
    CHECK(hasDetail(properties, L"Links", L"1"));
    const auto thumbnail = take(doc.handler->render_thumbnail(doc, 200));
    validate(thumbnail, 200);
    CHECK(colors(thumbnail) > 3);
}

EVE_TEST(rich_e2e_themes) {
    for (const auto theme : {eve::Theme::light, eve::Theme::dark}) {
        const auto shown = render(".md", kReadme, 480, 700, 0, theme);
        validate(shown.bitmap, 1024);
        CHECK(within(rgbAt(shown.bitmap, 2, 2), theme == eve::Theme::dark ? kDarkPage : kWhite, 2));
    }
}

EVE_TEST(rich_e2e_every_extension_and_thumbnail) {
    for (const char* ext : {".md", ".markdown", ".html", ".htm"}) {
        auto doc = openEnglish(ext, bytes(ext[1] == 'm' ? "# Hello\n\nA *short* note." : "<h1>Hello</h1><p>A <i>short</i> note.</p>"));
        CHECK(doc.handler->name() == "RichDocumentHandler");
        const auto thumbnail = take(doc.handler->render_thumbnail(doc, 200));
        validate(thumbnail, 200);
        CHECK(thumbnail.width == thumbnail.height);
        CHECK(colors(thumbnail) > 3);
    }
}

EVE_TEST(rich_e2e_encodings) {
    constexpr std::wstring_view text = L"<p>h\u00E9llo w\u00F6rld \u20AC \u65E5\u672C\u8A9E</p>";
    Buffer utf16{std::byte{0xFF}, std::byte{0xFE}};
    for (const wchar_t c : text) {
        utf16.push_back(static_cast<std::byte>(c & 255));
        utf16.push_back(static_cast<std::byte>(c >> 8));
    }
    auto doc = openEnglish(".html", utf16);
    doc.view = {320, 120, 96};
    const auto shown = take(doc.handler->render_preview_page(doc, 512, 0));
    validate(shown.bitmap, 1024);
    CHECK(find(shown.bitmap, 0x24292F, 40).count > 100);
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(hasDetail(properties, L"Words", L""));

    auto bom = openEnglish(".md", bytes("\xEF\xBB\xBF# Caf\xC3\xA9\n\nna\xC3\xAFve"));
    bom.view = {320, 120, 96};
    CHECK(!ink(take(bom.handler->render_preview_page(bom, 512, 0)).bitmap, kWhite, 40).empty());
}

EVE_TEST(rich_e2e_mutated_documents) {
    fuzz(".md", bytes(kReadme), 32);
    fuzz(".html", bytes(kReport), 32);
    fuzz(".rtf", bytes(kLetter), 32);
    fuzz(".htm", bytes("<table><tr><td>a<td>b<tr><td>c</table><p style='color:red'>x"), 24, 11);
}
