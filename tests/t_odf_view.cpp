#include "t_rich_render_support.h"
#include <source_location>
using namespace eve;
using namespace tests;

// LibreOffice's files (OpenDocument): the Preview pane shows the content of a text document, a spreadsheet or a
// presentation, and falls back to the card of the metadata for anything it cannot read. Packages are built in memory.
namespace {
using richtest::find;
using Entries = std::vector<std::pair<std::string, Buffer>>;

constexpr UINT teal = 0x1e9c8f;

constexpr std::string_view ns =
    R"(xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0" )"
    R"(xmlns:table="urn:oasis:names:tc:opendocument:xmlns:table:1.0" xmlns:draw="urn:oasis:names:tc:opendocument:xmlns:drawing:1.0" )"
    R"(xmlns:presentation="urn:oasis:names:tc:opendocument:xmlns:presentation:1.0" xmlns:style="urn:oasis:names:tc:opendocument:xmlns:style:1.0" )"
    R"(xmlns:fo="urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0" xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" )"
    R"(xmlns:xlink="http://www.w3.org/1999/xlink" xmlns:dc="http://purl.org/dc/elements/1.1/" )"
    R"(xmlns:meta="urn:oasis:names:tc:opendocument:xmlns:meta:1.0" office:version="1.3")";
constexpr std::string_view metaXml =
    R"(<?xml version="1.0" encoding="UTF-8"?><office:document-meta xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" )"
    R"(xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:meta="urn:oasis:names:tc:opendocument:xmlns:meta:1.0"><office:meta>)"
    R"(<dc:title>Meeting notes</dc:title><meta:initial-creator>Ada Lovelace</meta:initial-creator></office:meta></office:document-meta>)";
constexpr std::string_view styles =
    R"(<style:style style:name="Bold" style:family="text"><style:text-properties fo:font-weight="bold"/></style:style>)"
    R"(<text:list-style style:name="Num"><text:list-level-style-number text:level="1"/></text:list-style>)"
    R"(<text:list-style style:name="Bul"><text:list-level-style-bullet text:level="1"/></text:list-style>)"
    R"(<style:style style:name="co1" style:family="table-column"><style:table-column-properties style:column-width="3cm"/></style:style>)";

Buffer odf(std::string_view mime, std::string_view body, Entries extra = {}) {
    const std::string content = R"(<?xml version="1.0" encoding="UTF-8"?><office:document-content )" + std::string(ns) +
                                "><office:automatic-styles>" + std::string(styles) + "</office:automatic-styles><office:body>" +
                                std::string(body) + "</office:body></office:document-content>";
    Entries entries{{"mimetype", buffer(mime)}, {"content.xml", buffer(content)}, {"meta.xml", buffer(metaXml)}};
    for (auto& entry : extra) entries.push_back(std::move(entry));
    return packZipBytes(entries, true);
}

constexpr std::string_view textMime = "application/vnd.oasis.opendocument.text";
constexpr std::string_view sheetMime = "application/vnd.oasis.opendocument.spreadsheet";
constexpr std::string_view slideMime = "application/vnd.oasis.opendocument.presentation";

std::wstring detail(const Properties& p, std::wstring_view label) {
    for (const auto& [key, value] : p.details)
        if (key == label) return value;
    return L"<missing>";
}
std::wstring copied(const Document& doc) { return take(doc.handler->extract_text(doc)); }
// The copied text is long and exact: a failure shows all of it.
void mustContain(const std::wstring& text, std::wstring_view fragment, std::source_location at = std::source_location::current()) {
    if (!text.contains(fragment))
        throw std::runtime_error(std::format("{}:{}: the text has no {}\n    text: {}", at.file_name(), at.line(), show(fragment), show(text)));
}
void mustStart(const std::wstring& text, std::wstring_view prefix, std::source_location at = std::source_location::current()) {
    if (!text.starts_with(prefix))
        throw std::runtime_error(std::format("{}:{}: the text does not start with {}\n    text: {}", at.file_name(), at.line(), show(prefix), show(text)));
}
bool hasLink(const PreviewPage& page, std::wstring_view target) {
    return std::ranges::any_of(page.links, [&](const PreviewLink& link) { return link.target == target; });
}

std::string cell(std::string_view text, std::string_view type = "string", std::string_view value = {}) {
    return std::format(R"(<table:table-cell office:value-type="{}"{}><text:p>{}</text:p></table:table-cell>)", type,
                       value.empty() ? std::string() : std::format(R"( office:value="{}")", value), text);
}
std::string row(std::initializer_list<std::string> cells) {
    std::string xml = "<table:table-row>";
    for (const auto& c : cells) xml += c;
    return xml + "</table:table-row>";
}

constexpr std::string_view textBody =
    R"(<office:text><text:h text:outline-level="1">Meeting notes</text:h>)"
    R"(<text:p>Plain, <text:span text:style-name="Bold">bold</text:span> and a <text:a xlink:href="https://example.com/x">link</text:a>)"
    R"x( and <text:a xlink:href="javascript:alert(1)">a script</text:a>.</text:p>)x"
    R"(<text:list text:style-name="Bul"><text:list-item><text:p>Alpha</text:p></text:list-item>)"
    R"(<text:list-item><text:p>Beta</text:p></text:list-item></text:list>)"
    R"(<text:list text:style-name="Num"><text:list-item><text:p>One</text:p></text:list-item>)"
    R"(<text:list-item><text:p>Two</text:p></text:list-item></text:list>)"
    R"(<table:table table:name="T"><table:table-row><table:table-cell><text:p>a</text:p></table:table-cell>)"
    R"(<table:table-cell><text:p>b</text:p></table:table-cell></table:table-row></table:table>)"
    R"(<text:p>Closing line</text:p></office:text>)";

constexpr std::string_view slidesBody =
    R"(<office:presentation><draw:page draw:name="page1"><draw:frame presentation:class="title"><draw:text-box>)"
    R"(<text:p>Roadmap</text:p></draw:text-box></draw:frame><draw:frame presentation:class="outline"><draw:text-box>)"
    R"(<text:list><text:list-item><text:p>Plan</text:p></text:list-item><text:list-item><text:p>Build</text:p></text:list-item></text:list>)"
    R"(</draw:text-box></draw:frame><presentation:notes><draw:frame presentation:class="notes"><draw:text-box>)"
    R"(<text:p>Say hello</text:p></draw:text-box></draw:frame></presentation:notes></draw:page>)"
    R"(<draw:page draw:name="page2"><draw:frame presentation:class="title"><draw:text-box><text:p>Next</text:p></draw:text-box>)"
    R"(</draw:frame></draw:page></office:presentation>)";
}

EVE_TEST(odf_text_shows_the_content_and_keeps_the_card_for_the_properties) {
    auto d = openEnglish(".odt", odf(textMime, textBody));
    const auto text = copied(d);
    mustStart(text, L"Meeting notes\r\n\r\nPlain, bold and a link and a script.\r\n\r\n");
    mustContain(text, L"\u2022 Alpha\r\n\u2022 Beta\r\n\r\n1. One\r\n2. Two\r\n\r\na\tb\r\n\r\nClosing line");
    const auto page = take(d.handler->render_preview_page(d, 480, 0));
    validate(page.bitmap, 480);
    CHECK(hasLink(page, L"https://example.com/x"));
    CHECK(page.links.size() == 1);
    // The properties and the thumbnail stay the card's.
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Title") == L"Meeting notes" && detail(p, L"Author") == L"Ada Lovelace");
    validate(take(d.handler->render_thumbnail(d, 128)), 128);
}

EVE_TEST(odf_text_templates_and_master_documents_read_the_same_way) {
    for (const auto* ext : {".ott", ".odm"}) {
        auto d = openEnglish(ext, odf(ext == std::string_view(".ott") ? "application/vnd.oasis.opendocument.text-template" : "application/vnd.oasis.opendocument.text-master",
                                       textBody));
        mustStart(copied(d), L"Meeting notes");
    }
}

EVE_TEST(odf_text_shows_embedded_pictures) {
    const auto body = R"(<office:text><text:p>Before</text:p><text:p><draw:frame svg:width="2.646cm" svg:height="1.323cm">)"
                      R"(<draw:image xlink:href="Pictures/image1.png"/></draw:frame></text:p><text:p>After</text:p></office:text>)";
    auto d = openEnglish(".odt", odf(textMime, body, {{"Pictures/image1.png", solidPng(40, 20, teal)}}));
    const auto page = take(d.handler->render_preview_page(d, 480, 0));
    CHECK(find(page.bitmap, teal, 4).count > 1500);
    auto missing = openEnglish(".odt", odf(textMime, body));
    CHECK(find(take(missing.handler->render_preview_page(missing, 480, 0)).bitmap, teal, 4).empty());
}

EVE_TEST(odf_spreadsheet_is_drawn_as_a_grid) {
    const auto body = "<office:spreadsheet><table:table table:name=\"Budget\">"
                      "<table:table-column table:style-name=\"co1\" table:number-columns-repeated=\"2\"/>" +
                      row({cell("Item"), cell("Cost")}) + row({cell("Laptop"), cell("900.00", "float", "900")}) +
                      "</table:table><table:table table:name=\"Second\">" + row({cell("x")}) +
                      "</table:table></office:spreadsheet>";
    auto d = openEnglish(".ods", odf(sheetMime, body));
    const auto page = take(d.handler->render_preview_page(d, 480, 0));
    validate(page.bitmap, 480);
    CHECK(page.visible > 0 && colors(page.bitmap) > 3);
    CHECK(!d.handler->extract_text(d));   // a grid has no running text to copy
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Title") == L"Meeting notes");
    // A long sheet scrolls like a workbook does.
    std::string many = "<office:spreadsheet><table:table table:name=\"Long\">";
    for (int i = 0; i < 300; ++i) many += row({cell(std::format("row {}", i)), cell(std::to_string(i), "float", std::to_string(i))});
    many += "</table:table></office:spreadsheet>";
    auto longDoc = openEnglish(".ods", odf(sheetMime, many));
    const auto first = take(longDoc.handler->render_preview_page(longDoc, 480, 0));
    CHECK(first.total > first.visible && first.visible > 0);
    const auto next = take(longDoc.handler->render_preview_page(longDoc, 480, first.visible));
    CHECK(next.first == first.visible && next.total == first.total);
    CHECK(!richtest::sameBits(first.bitmap, next.bitmap));
}

EVE_TEST(odf_spreadsheet_repeated_rows_and_cells_are_bounded) {
    const auto body = "<office:spreadsheet><table:table table:name=\"Big\">"
                      "<table:table-row table:number-rows-repeated=\"1000000\"><table:table-cell office:value-type=\"string\" "
                      "table:number-columns-repeated=\"16000\"><text:p>fill</text:p></table:table-cell></table:table-row>"
                      "</table:table></office:spreadsheet>";
    auto d = openEnglish(".ods", odf(sheetMime, body));
    const auto page = take(d.handler->render_preview_page(d, 480, 0));
    validate(page.bitmap, 480);
    CHECK(page.visible > 0);
}

EVE_TEST(odf_presentation_lists_the_slides_with_their_notes) {
    auto d = openEnglish(".odp", odf(slideMime, slidesBody));
    const auto text = copied(d);
    mustStart(text, L"Slide 1 \u2014 Roadmap\r\n\r\n\u2022 Plan\r\n\u2022 Build\r\n\r\n");
    mustContain(text, L"Notes");
    mustContain(text, L"Say hello");
    mustContain(text, L"Slide 2 \u2014 Next");
    validate(take(d.handler->render_preview_page(d, 480, 0)).bitmap, 480);
    auto fr = openFrench(".otp", odf("application/vnd.oasis.opendocument.presentation-template", slidesBody));
    mustContain(copied(fr), L"Diapositive 1 \u2014 Roadmap");
}

EVE_TEST(odf_unreadable_content_keeps_the_card) {
    // A drawing has no reading view: the card of its metadata is the page, and there is no text to copy.
    auto drawing = openEnglish(".odg", odf("application/vnd.oasis.opendocument.graphics", "<office:drawing/>"));
    validate(take(drawing.handler->render_preview_page(drawing, 300, 0)).bitmap, 300);
    CHECK(!drawing.handler->extract_text(drawing));
    // Broken XML, a spreadsheet body in a text file and a presentation without pages all fall back to the card too.
    Entries broken{{"mimetype", buffer(textMime)}, {"content.xml", buffer("<office:document-content><office:body><office:text>")},
                   {"meta.xml", buffer(metaXml)}};
    auto cut = openEnglish(".odt", packZipBytes(broken, true));
    validate(take(cut.handler->render_preview_page(cut, 300, 0)).bitmap, 300);
    CHECK(!cut.handler->extract_text(cut));
    auto wrongBody = openEnglish(".odt", odf(textMime, "<office:spreadsheet><table:table table:name=\"x\"/></office:spreadsheet>"));
    validate(take(wrongBody.handler->render_preview_page(wrongBody, 300, 0)).bitmap, 300);
    auto noPages = openEnglish(".odp", odf(slideMime, "<office:presentation/>"));
    validate(take(noPages.handler->render_preview_page(noPages, 300, 0)).bitmap, 300);
    auto noSheets = openEnglish(".ods", odf(sheetMime, "<office:spreadsheet/>"));
    validate(take(noSheets.handler->render_preview_page(noSheets, 300, 0)).bitmap, 300);
}

EVE_TEST(odf_encrypted_content_is_not_read) {
    const auto manifest = R"(<manifest:manifest xmlns:manifest="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0">)"
                          R"(<manifest:file-entry manifest:full-path="content.xml"><manifest:encryption-data/></manifest:file-entry></manifest:manifest>)";
    Entries entries{{"mimetype", buffer(textMime)},
                    {"content.xml", Buffer(400, std::byte{0x9c})},
                    {"meta.xml", buffer(metaXml)},
                    {"META-INF/manifest.xml", buffer(manifest)}};
    auto d = openEnglish(".odt", packZipBytes(entries, true));
    validate(take(d.handler->render_preview_page(d, 300, 0)).bitmap, 300);
    CHECK(!d.handler->extract_text(d));
}

EVE_TEST(odf_hostile_content_is_bounded) {
    // Deep lists and tables stop at a fixed depth instead of recursing, and huge repeat counts do not allocate.
    std::string nested = "<office:text>";
    for (int i = 0; i < 300; ++i) nested += "<text:list><text:list-item>";
    nested += "<text:p>deep</text:p>";
    for (int i = 0; i < 300; ++i) nested += "</text:list-item></text:list>";
    nested += "</office:text>";
    auto deep = openEnglish(".odt", odf(textMime, nested));
    (void)deep.handler->render_preview_page(deep, 300, 0);
    (void)deep.handler->extract_text(deep);
    std::string tables = "<office:text><table:table>";
    for (int r = 0; r < 200; ++r) tables += "<table:table-row><table:table-cell table:number-columns-repeated=\"4000000000\"><text:p>x</text:p></table:table-cell></table:table-row>";
    tables += "</table:table></office:text>";
    auto wide = openEnglish(".odt", odf(textMime, tables));
    (void)wide.handler->render_preview_page(wide, 300, 0);
}

EVE_TEST(odf_fuzz_content) {
    fuzz(".odt", odf(textMime, textBody, {{"Pictures/image1.png", solidPng(16, 16, teal)}}), 32);
    fuzz(".ods", odf(sheetMime, "<office:spreadsheet><table:table table:name=\"A\">" + row({cell("x"), cell("1", "float", "1")}) +
                                "</table:table></office:spreadsheet>"),
         32, 3);
    fuzz(".odp", odf(slideMime, slidesBody), 32, 5);
}
