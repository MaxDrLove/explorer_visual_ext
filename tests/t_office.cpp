#include "t_rich_render_support.h"
#include <source_location>
using namespace eve;
using namespace tests;

// Word and PowerPoint packages (OfficeDocumentHandler): the reading view, the thumbnail and the properties. Packages are
// built in memory from the smallest XML parts a real file has.
namespace {
using richtest::find;
using Entries = std::vector<std::pair<std::string, Buffer>>;

constexpr UINT teal = 0x1e9c8f;

constexpr std::string_view wNs =
    R"(xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" )"
    R"(xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships" )"
    R"(xmlns:wp="http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing" )"
    R"(xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" )"
    R"(xmlns:pic="http://schemas.openxmlformats.org/drawingml/2006/picture")";
constexpr std::string_view pNs =
    R"(xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" )"
    R"(xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships" )"
    R"(xmlns:p="http://schemas.openxmlformats.org/presentationml/2006/main")";
constexpr std::string_view relNs = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/";

constexpr std::string_view coreXml =
    R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?><cp:coreProperties )"
    R"(xmlns:cp="http://schemas.openxmlformats.org/package/2006/metadata/core-properties" )"
    R"(xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:dcterms="http://purl.org/dc/terms/" )"
    R"(xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance"><dc:title>Quarterly report</dc:title>)"
    R"(<dc:subject>Finance</dc:subject><dc:creator>Ada Lovelace</dc:creator><cp:keywords>q3, revenue</cp:keywords>)"
    R"(<dc:description>Internal draft</dc:description><cp:lastModifiedBy>Grace Hopper</cp:lastModifiedBy>)"
    R"(<dcterms:created xsi:type="dcterms:W3CDTF">2024-05-01T08:00:00Z</dcterms:created>)"
    R"(<dcterms:modified xsi:type="dcterms:W3CDTF">2024-05-02T10:20:30Z</dcterms:modified></cp:coreProperties>)";
constexpr std::string_view appXml =
    R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?><Properties )"
    R"(xmlns="http://schemas.openxmlformats.org/officeDocument/2006/extended-properties"><Application>Microsoft Office Word)"
    R"(</Application><Company>Analytical Engines</Company><Pages>3</Pages><Words>420</Words><Characters>2500</Characters>)"
    R"(</Properties>)";

std::string relationships(std::initializer_list<std::string> items) {
    std::string xml = R"(<?xml version="1.0" encoding="UTF-8"?><Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">)";
    for (const auto& item : items) xml += item;
    return xml + "</Relationships>";
}
std::string relation(std::string_view id, std::string_view type, std::string_view target, bool external = false) {
    return std::format(R"(<Relationship Id="{}" Type="{}{}" Target="{}"{}/>)", id, relNs, type, target,
                       external ? R"( TargetMode="External")" : "");
}

// ---- Word ----------------------------------------------------------------------------------------------------------
std::string paragraph(std::string_view text, std::string_view properties = {}, std::string_view runProperties = {}) {
    return std::format(R"(<w:p>{}<w:r>{}<w:t xml:space="preserve">{}</w:t></w:r></w:p>)",
                       properties.empty() ? std::string() : "<w:pPr>" + std::string(properties) + "</w:pPr>",
                       runProperties.empty() ? std::string() : "<w:rPr>" + std::string(runProperties) + "</w:rPr>", text);
}
std::string listItem(std::string_view text, int numId, int level = 0) {
    return paragraph(text, std::format(R"(<w:numPr><w:ilvl w:val="{}"/><w:numId w:val="{}"/></w:numPr>)", level, numId));
}
std::string document(std::string_view body) {
    return R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?><w:document )" + std::string(wNs) + "><w:body>" +
           std::string(body) + "</w:body></w:document>";
}
constexpr std::string_view stylesXml =
    R"(<?xml version="1.0" encoding="UTF-8"?><w:styles xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">)"
    R"(<w:style w:type="paragraph" w:styleId="Heading1"><w:name w:val="heading 1"/></w:style>)"
    R"(<w:style w:type="paragraph" w:styleId="Heading2"><w:name w:val="heading 2"/></w:style>)"
    R"(<w:style w:type="paragraph" w:styleId="Chapter"><w:name w:val="Chapter"/><w:basedOn w:val="Heading1"/></w:style>)"
    R"(<w:style w:type="paragraph" w:styleId="ListBullet"><w:name w:val="List Bullet"/>)"
    R"(<w:pPr><w:numPr><w:numId w:val="1"/></w:numPr></w:pPr></w:style>)"
    R"(<w:style w:type="paragraph" w:styleId="ListBulletTwo"><w:name w:val="List Bullet 2"/><w:basedOn w:val="ListBullet"/>)"
    R"(<w:pPr><w:numPr><w:ilvl w:val="1"/></w:numPr></w:pPr></w:style>)"
    R"(<w:style w:type="paragraph" w:styleId="ListNumber"><w:name w:val="List Number"/>)"
    R"(<w:pPr><w:numPr><w:numId w:val="2"/></w:numPr></w:pPr></w:style>)"
    R"(<w:style w:type="paragraph" w:styleId="Quote"><w:name w:val="Quote"/></w:style>)"
    R"(<w:style w:type="paragraph" w:styleId="Pull"><w:name w:val="Pull"/><w:basedOn w:val="Quote"/></w:style>)"
    R"(</w:styles>)";
constexpr std::string_view numberingXml =
    R"(<?xml version="1.0" encoding="UTF-8"?><w:numbering xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">)"
    R"(<w:abstractNum w:abstractNumId="0"><w:lvl w:ilvl="0"><w:numFmt w:val="bullet"/></w:lvl>)"
    R"(<w:lvl w:ilvl="1"><w:numFmt w:val="bullet"/></w:lvl></w:abstractNum>)"
    R"(<w:abstractNum w:abstractNumId="1"><w:lvl w:ilvl="0"><w:numFmt w:val="decimal"/></w:lvl></w:abstractNum>)"
    R"(<w:num w:numId="1"><w:abstractNumId w:val="0"/></w:num><w:num w:numId="2"><w:abstractNumId w:val="1"/></w:num>)"
    R"(</w:numbering>)";

Buffer wordPackage(std::string_view body, Entries extra = {}, bool meta = true) {
    Entries entries{{"[Content_Types].xml", buffer("<Types/>")},
                    {"word/document.xml", buffer(document(body))},
                    {"word/styles.xml", buffer(stylesXml)},
                    {"word/numbering.xml", buffer(numberingXml)},
                    {"word/_rels/document.xml.rels",
                     buffer(relationships({relation("rId9", "hyperlink", "https://example.com/docs", true),
                                           relation("rId8", "hyperlink", "javascript:alert(1)", true),
                                           relation("rId7", "image", "media/image1.png")}))}};
    if (meta) {
        entries.emplace_back("docProps/core.xml", buffer(coreXml));
        entries.emplace_back("docProps/app.xml", buffer(appXml));
    }
    for (auto& entry : extra) entries.push_back(std::move(entry));
    return packZipBytes(entries);
}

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
bool refused(const std::string& ext, const Buffer& file) {
    return !HandlerRegistry{}.open(ext, take(IByteStream::fromMemory(file)));
}
bool hasLink(const PreviewPage& page, std::wstring_view target) {
    return std::ranges::any_of(page.links, [&](const PreviewLink& link) { return link.target == target; });
}
bool sameBitmap(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height && std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}

// ---- PowerPoint ----------------------------------------------------------------------------------------------------
std::string shape(std::string_view placeholder, std::string_view paragraphs) {
    return std::format(R"(<p:sp><p:nvSpPr><p:cNvPr id="2" name="s"/><p:cNvSpPr/><p:nvPr>{}</p:nvPr></p:nvSpPr><p:spPr/>)"
                       R"(<p:txBody><a:bodyPr/>{}</p:txBody></p:sp>)",
                       placeholder, paragraphs);
}
std::string line(std::string_view text, std::string_view properties = {}, std::string_view runProperties = {}) {
    return std::format(R"(<a:p>{}<a:r>{}<a:t>{}</a:t></a:r></a:p>)",
                       properties.empty() ? std::string() : std::string(properties),
                       runProperties.empty() ? std::string() : std::string(runProperties), text);
}
std::string slideXml(std::string_view shapes) {
    return R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?><p:sld )" + std::string(pNs) +
           R"(><p:cSld><p:spTree><p:nvGrpSpPr><p:cNvPr id="1" name=""/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr>)" +
           std::string(shapes) + "</p:spTree></p:cSld></p:sld>";
}
std::string presentationXml(std::initializer_list<const char*> relationIds) {
    std::string xml = R"(<?xml version="1.0" encoding="UTF-8"?><p:presentation )" + std::string(pNs) + "><p:sldIdLst>";
    int id = 256;
    for (const auto* rid : relationIds) xml += std::format(R"(<p:sldId id="{}" r:id="{}"/>)", id++, rid);
    return xml + "</p:sldIdLst></p:presentation>";
}
constexpr std::string_view titleHolder = R"(<p:ph type="title"/>)";
constexpr std::string_view contentHolder = R"(<p:ph idx="1"/>)";

// Two slides; the presentation lists slide2.xml first, so the order of the deck is not the order of the file names.
Buffer deck(Entries extra = {}) {
    Entries entries{
        {"ppt/presentation.xml", buffer(presentationXml({"rId2", "rId3"}))},
        {"ppt/_rels/presentation.xml.rels",
         buffer(relationships({relation("rId2", "slide", "slides/slide2.xml"), relation("rId3", "slide", "slides/slide1.xml")}))},
        {"ppt/slides/slide1.xml",
         buffer(slideXml(shape(titleHolder, line("Budget 2025")) +
                         shape(contentHolder, line("Hiring", R"(<a:pPr lvl="0"/>)") +
                                                  line("Two engineers", R"(<a:pPr lvl="1"/>)") +
                                                  line("Ship it", R"(<a:pPr lvl="0"><a:buAutoNum type="arabicPeriod"/></a:pPr>)")) +
                         shape("", line("A plain note", R"(<a:pPr><a:buNone/></a:pPr>)"))))},
        {"ppt/slides/_rels/slide1.xml.rels",
         buffer(relationships({relation("rId1", "notesSlide", "../notesSlides/notesSlide1.xml")}))},
        {"ppt/notesSlides/notesSlide1.xml",
         buffer(slideXml(shape(R"(<p:ph type="body" idx="1"/>)", line("Pause after the numbers.")) +
                         shape(R"(<p:ph type="sldNum"/>)", line("7"))))},
        {"ppt/slides/slide2.xml",
         buffer(slideXml(shape(titleHolder, line("Agenda")) +
                         shape(contentHolder, line("Welcome", {}, R"(<a:rPr b="1"/>)") + line("Questions"))))},
        {"docProps/core.xml", buffer(coreXml)},
        {"docProps/app.xml", buffer(R"(<Properties xmlns="http://schemas.openxmlformats.org/officeDocument/2006/extended-properties"><Application>Microsoft Office PowerPoint</Application><Slides>2</Slides></Properties>)")},
    };
    for (auto& entry : extra) entries.push_back(std::move(entry));
    return packZipBytes(entries);
}
}

// ---- Word ----------------------------------------------------------------------------------------------------------
EVE_TEST(office_word_reads_headings_text_lists_tables_and_links) {
    const auto body =
        paragraph("Quarterly report", R"(<w:pStyle w:val="Heading1"/>)") +
        "<w:p><w:r><w:t xml:space=\"preserve\">Revenue grew by </w:t></w:r><w:r><w:rPr><w:b/></w:rPr><w:t>12 %</w:t></w:r>"
        "<w:r><w:t xml:space=\"preserve\"> this quarter.</w:t></w:r></w:p>" +
        paragraph("A chapter", R"(<w:pStyle w:val="Chapter"/>)") + listItem("Apples", 1) + listItem("Pears", 1) +
        listItem("Green pears", 1, 1) + listItem("First", 2) + listItem("Second", 2) +
        "<w:tbl><w:tr><w:tc><w:p><w:r><w:t>Region</w:t></w:r></w:p></w:tc><w:tc><w:p><w:r><w:t>Sales</w:t></w:r></w:p></w:tc></w:tr>"
        "<w:tr><w:tc><w:p><w:r><w:t>North</w:t></w:r></w:p></w:tc><w:tc><w:p><w:r><w:t>40</w:t></w:r></w:p></w:tc></w:tr></w:tbl>"
        "<w:p><w:r><w:t xml:space=\"preserve\">See </w:t></w:r><w:hyperlink r:id=\"rId9\"><w:r><w:t>the site</w:t></w:r></w:hyperlink>"
        "<w:r><w:t>.</w:t></w:r><w:hyperlink r:id=\"rId8\"><w:r><w:t> [script]</w:t></w:r></w:hyperlink></w:p>";
    auto d = openEnglish(".docx", wordPackage(body));
    CHECK(d.handler->name() == "OfficeDocumentHandler");
    const auto text = copied(d);
    mustStart(text, L"Quarterly report\r\n\r\nRevenue grew by 12 % this quarter.\r\n\r\nA chapter\r\n\r\n");
    mustContain(text, L"\u2022 Apples\r\n\u2022 Pears\r\n  \u2022 Green pears\r\n\r\n1. First\r\n2. Second\r\n\r\n");
    mustContain(text, L"Region\tSales\r\nNorth\t40\r\n\r\nSee the site. [script]");
    const auto page = take(d.handler->render_preview_page(d, 480, 0));
    validate(page.bitmap, 480);
    CHECK(hasLink(page, L"https://example.com/docs"));
    CHECK(page.links.size() == 1);   // the script address is shown as text, never offered as a link
}

EVE_TEST(office_word_lists_and_quotes_can_come_from_the_paragraph_style) {
    // "List Bullet", "List Number" and "Quote" carry their behaviour in the style; the paragraphs name only the style.
    const auto body = paragraph("Tea", R"(<w:pStyle w:val="ListBullet"/>)") +
                      paragraph("Green tea", R"(<w:pStyle w:val="ListBulletTwo"/>)") +
                      paragraph("Boil", R"(<w:pStyle w:val="ListNumber"/>)") + paragraph("Pour", R"(<w:pStyle w:val="ListNumber"/>)") +
                      paragraph("Plain again", R"(<w:pStyle w:val="ListNumber"/><w:numPr><w:numId w:val="0"/></w:numPr>)") +
                      paragraph("Said someone", R"(<w:pStyle w:val="Pull"/>)");
    auto d = openEnglish(".docx", wordPackage(body));
    mustContain(copied(d), L"\u2022 Tea\r\n  \u2022 Green tea\r\n\r\n1. Boil\r\n2. Pour\r\n\r\nPlain again\r\n\r\nSaid someone");
    // The quoted paragraph is drawn as a quotation (a style based on "Quote" counts), not as body text.
    auto quoted = openEnglish(".docx", wordPackage(paragraph("Said someone", R"(<w:pStyle w:val="Pull"/>)")));
    auto plain = openEnglish(".docx", wordPackage(paragraph("Said someone")));
    CHECK(!sameBitmap(take(quoted.handler->render_preview_page(quoted, 480, 0)).bitmap,
                      take(plain.handler->render_preview_page(plain, 480, 0)).bitmap));
}

EVE_TEST(office_word_lists_the_properties_of_the_package) {
    auto d = openEnglish(".docx", wordPackage(paragraph("Hello")));
    const auto p = take(d.handler->read_properties(d));
    CHECK(p.comment == L"Quarterly report \u2014 Ada Lovelace");
    CHECK(detail(p, L"Title") == L"Quarterly report");
    CHECK(detail(p, L"Author") == L"Ada Lovelace");
    CHECK(detail(p, L"Subject") == L"Finance");
    CHECK(detail(p, L"Keywords") == L"q3, revenue");
    CHECK(detail(p, L"Description") == L"Internal draft");
    CHECK(detail(p, L"Pages") == L"3" && detail(p, L"Words") == L"420" && detail(p, L"Characters") == L"2500");
    CHECK(detail(p, L"Created") == L"2024-05-01 08:00" && detail(p, L"Modified") == L"2024-05-02 10:20");
    CHECK(detail(p, L"Last modified by") == L"Grace Hopper");
    CHECK(detail(p, L"Application") == L"Microsoft Office Word" && detail(p, L"Company") == L"Analytical Engines");
    CHECK(detail(p, L"Note") == L"<missing>");   // a macro-free type
    // Without docProps the heading of the text names the document.
    auto bare = openEnglish(".docx", wordPackage(paragraph("Only chapter", R"(<w:pStyle w:val="Heading1"/>)"), {}, false));
    const auto bp = take(bare.handler->read_properties(bare));
    CHECK(bp.comment == L"Word document" && detail(bp, L"Title") == L"<missing>");
}

EVE_TEST(office_word_kinds_and_macro_notes) {
    struct Case {
        const char* extension;
        const wchar_t* heading;
        bool macros;
    };
    for (const auto& c : std::initializer_list<Case>{{".docx", L"Word document", false}, {".docm", L"Word document", true},
                                                     {".dotx", L"Word template", false}, {".dotm", L"Word template", true}}) {
        auto d = openEnglish(c.extension, wordPackage(paragraph("Hello"), {}, false));
        const auto p = take(d.handler->read_properties(d));
        CHECK(p.comment == c.heading);
        CHECK(detail(p, L"Note") == (c.macros ? L"Contains macros" : L"<missing>"));
    }
    auto fr = openFrench(".dotm", wordPackage(paragraph("Bonjour"), {}, false));
    const auto p = take(fr.handler->read_properties(fr));
    CHECK(p.comment == L"Mod\u00e8le Word" && detail(p, L"Remarque") == L"Contient des macros");
}

EVE_TEST(office_word_thumbnail_is_the_saved_picture_or_the_reading_view) {
    auto saved = openEnglish(".docx", wordPackage(paragraph("Hello"), {{"docProps/thumbnail.jpeg", solidJpeg(96, 128, 60)}}));
    const auto image = take(saved.handler->render_thumbnail(saved, 200));
    validate(image, 200);
    const auto px = pixel(image, image.width / 2, image.height / 2);
    for (size_t c = 0; c < 3; ++c) CHECK(px[c] >= 50 && px[c] <= 70);
    // Without one, the top of the document is drawn (text on white), not a blank square.
    auto drawn = openEnglish(".docx", wordPackage(paragraph("Quarterly report", R"(<w:pStyle w:val="Heading1"/>)") +
                                                  paragraph("Some body text for the page.")));
    const auto thumb = take(drawn.handler->render_thumbnail(drawn, 200));
    validate(thumb, 200);
    CHECK(colors(thumb) > 3);
}

EVE_TEST(office_word_shows_embedded_pictures_at_their_size) {
    const auto drawing =
        R"(<w:p><w:r><w:drawing><wp:inline><wp:extent cx="952500" cy="476250"/><a:graphic><a:graphicData><pic:pic><pic:blipFill>)"
        R"(<a:blip r:embed="rId7"/></pic:blipFill></pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>)";
    auto d = openEnglish(".docx", wordPackage(std::string(drawing) + paragraph("after the picture"),
                                               {{"word/media/image1.png", solidPng(40, 20, teal)}}));
    const auto page = take(d.handler->render_preview_page(d, 480, 0));
    const auto box = find(page.bitmap, teal, 4);
    CHECK(box.count > 1500);
    CHECK(detail(take(d.handler->read_properties(d)), L"Images") == L"1");
    // A picture the package does not hold, or one in a format the viewer cannot decode, leaves only the text.
    auto missing = openEnglish(".docx", wordPackage(std::string(drawing) + paragraph("text only")));
    CHECK(find(take(missing.handler->render_preview_page(missing, 480, 0)).bitmap, teal, 4).empty());
    CHECK(detail(take(missing.handler->read_properties(missing)), L"Images") == L"<missing>");
}

EVE_TEST(office_word_table_cells_are_compact_and_nested_lists_close) {
    std::string rows;
    for (int r = 0; r < 3; ++r) {
        rows += "<w:tr>";
        for (int c = 0; c < 2; ++c)
            rows += "<w:tc>" + paragraph(std::format("r{}c{}a", r, c)) + paragraph(std::format("r{}c{}b", r, c)) + "</w:tc>";
        rows += "</w:tr>";
    }
    auto d = openEnglish(".docx", wordPackage("<w:tbl>" + rows + "</w:tbl>" + listItem("Item", 1) + paragraph("Closing")));
    const auto text = copied(d);
    mustContain(text, L"r0c0a r0c0b\tr0c1a r0c1b\r\nr1c0a r1c0b\tr1c1a r1c1b\r\nr2c0a r2c0b\tr2c1a r2c1b\r\n\r\n\u2022 Item");
    mustContain(text, L"\u2022 Item\r\n\r\nClosing");
    validate(take(d.handler->render_preview_page(d, 480, 0)).bitmap, 480);
}

EVE_TEST(office_refuses_other_zip_files_and_wrong_extensions) {
    CHECK(refused(".docx", buffer("plain text pretending to be a document")));
    CHECK(refused(".pptx", Buffer(512, std::byte{0x41})));
    auto notOffice = openEnglish(".docx", packZipBytes({{"readme.txt", buffer("hello")}}));
    CHECK(!notOffice.handler->read_properties(notOffice));
    CHECK(!notOffice.handler->render_thumbnail(notOffice, 96));
    CHECK(!notOffice.handler->render_preview_page(notOffice, 200, 0));
    // A deck is not a Word document, whatever its extension says.
    auto swapped = openEnglish(".docx", deck());
    CHECK(!swapped.handler->read_properties(swapped));
    auto other = openEnglish(".pptx", wordPackage(paragraph("Hello")));
    CHECK(!other.handler->read_properties(other));
    // A package without a body, or with an absurd one, fails cleanly.
    auto bodiless = openEnglish(".docx", packZipBytes({{"word/document.xml", buffer("<w:document/>")}}));
    CHECK(!bodiless.handler->read_properties(bodiless));
}

// ---- PowerPoint ----------------------------------------------------------------------------------------------------
EVE_TEST(office_slides_follow_the_presentation_order_with_titles_lists_and_notes) {
    auto d = openEnglish(".pptx", deck());
    CHECK(d.handler->name() == "OfficeDocumentHandler");
    const auto text = copied(d);
    const auto first = text.find(L"Slide 1 \u2014 Agenda"), second = text.find(L"Slide 2 \u2014 Budget 2025");
    CHECK(first != std::wstring::npos && second != std::wstring::npos && first < second);
    mustContain(text, L"\u2022 Welcome\r\n\u2022 Questions");
    mustContain(text, L"\u2022 Hiring\r\n  \u2022 Two engineers\r\n\r\n1. Ship it");
    mustContain(text, L"A plain note");
    mustContain(text, L"Notes");
    mustContain(text, L"Pause after the numbers.");
    CHECK(!text.contains(L"\r\n7"));   // the slide number placeholder of the notes page is not text
    validate(take(d.handler->render_preview_page(d, 480, 0)).bitmap, 480);
}

EVE_TEST(office_slides_count_and_describe_the_deck) {
    auto d = openEnglish(".pptx", deck());
    const auto p = take(d.handler->read_properties(d));
    CHECK(p.comment == L"Quarterly report \u2014 Ada Lovelace");
    CHECK(detail(p, L"Slides") == L"2");
    CHECK(detail(p, L"Pages") == L"<missing>" && detail(p, L"Words") == L"<missing>");
    CHECK(detail(p, L"Application") == L"Microsoft Office PowerPoint");
    // Without docProps/app.xml the slides are counted; with no usable slide list they are found by their numbers.
    const auto emptyList = buffer(presentationXml({}));
    auto counted = openEnglish(".pptx", packZipBytes({{"ppt/presentation.xml", emptyList},
                                                       {"ppt/slides/slide1.xml", buffer(slideXml(shape(titleHolder, line("One"))))},
                                                       {"ppt/slides/slide2.xml", buffer(slideXml(shape(titleHolder, line("Two"))))},
                                                       {"ppt/slides/slide10.xml", buffer(slideXml(shape(titleHolder, line("Ten"))))}}));
    const auto cp = take(counted.handler->read_properties(counted));
    CHECK(detail(cp, L"Slides") == L"3" && cp.comment == L"PowerPoint presentation");
    const auto text = copied(counted);
    CHECK(text.find(L"Slide 2 \u2014 Two") < text.find(L"Slide 3 \u2014 Ten"));   // numeric, not alphabetical, order
    auto fr = openFrench(".pptx", deck());
    const auto french = copied(fr);
    mustContain(french, L"Diapositive 1 \u2014 Agenda");
    CHECK(take(fr.handler->read_properties(fr)).comment == L"Quarterly report \u2014 Ada Lovelace");
}

EVE_TEST(office_slides_kinds_and_thumbnails) {
    for (const auto* ext : {".pptx", ".pptm", ".ppsx", ".ppsm", ".potx", ".potm"}) {
        auto d = openEnglish(ext, deck());
        const auto p = take(d.handler->read_properties(d));
        CHECK(detail(p, L"Note") == (std::string_view(ext).back() == 'm' ? L"Contains macros" : L"<missing>"));
        validate(take(d.handler->render_thumbnail(d, 128)), 128);
        validate(take(d.handler->render_preview(d, 256)), 256);
    }
    auto saved = openEnglish(".pptx", deck({{"docProps/thumbnail.jpeg", solidJpeg(128, 96, 200)}}));
    const auto image = take(saved.handler->render_thumbnail(saved, 200));
    const auto px = pixel(image, image.width / 2, image.height / 2);
    for (size_t c = 0; c < 3; ++c) CHECK(px[c] >= 190 && px[c] <= 210);
    // The saved picture also heads the outline of the preview.
    validate(take(saved.handler->render_preview_page(saved, 480, 0)).bitmap, 480);
    // Without one, a deck is drawn as a labelled card.
    auto plain = openEnglish(".pptx", deck());
    const auto card = take(plain.handler->render_thumbnail(plain, 160));
    CHECK(colors(card) > 3);
}

EVE_TEST(office_slides_pictures_tables_and_hyperlinks) {
    const auto picture =
        R"(<p:pic><p:nvPicPr><p:cNvPr id="4" name="Picture"/></p:nvPicPr><p:blipFill><a:blip r:embed="rId5"/></p:blipFill>)"
        R"(<p:spPr><a:xfrm><a:off x="0" y="0"/><a:ext cx="1905000" cy="952500"/></a:xfrm></p:spPr></p:pic>)";
    const auto table =
        R"(<p:graphicFrame><a:graphic><a:graphicData><a:tbl><a:tblPr firstRow="1"/><a:tr><a:tc><a:txBody><a:p><a:r><a:t>Item</a:t></a:r></a:p></a:txBody></a:tc>)"
        R"(<a:tc><a:txBody><a:p><a:r><a:t>Cost</a:t></a:r></a:p></a:txBody></a:tc></a:tr><a:tr><a:tc><a:txBody><a:p><a:r><a:t>Laptop</a:t></a:r></a:p></a:txBody></a:tc>)"
        R"(<a:tc><a:txBody><a:p><a:r><a:t>900</a:t></a:r></a:p></a:txBody></a:tc></a:tr></a:tbl></a:graphicData></a:graphic></p:graphicFrame>)";
    const auto linked = line("Read the docs", {}, R"(<a:rPr><a:hlinkClick r:id="rId6"/></a:rPr>)");
    auto d = openEnglish(".pptx",
        packZipBytes({{"ppt/presentation.xml", buffer(presentationXml({}))},
                      {"ppt/slides/slide1.xml", buffer(slideXml(shape(titleHolder, line("Costs")) + shape(contentHolder, linked) +
                                                                picture + table))},
                      {"ppt/slides/_rels/slide1.xml.rels",
                       buffer(relationships({relation("rId5", "image", "../media/image1.png"),
                                             relation("rId6", "hyperlink", "https://example.com/plan", true)}))},
                      {"ppt/media/image1.png", solidPng(40, 20, teal)}}));
    const auto text = copied(d);
    mustContain(text, L"Item\tCost\r\nLaptop\t900");
    const auto page = take(d.handler->render_preview_page(d, 640, 0));
    CHECK(find(page.bitmap, teal, 4).count > 2000);
    CHECK(hasLink(page, L"https://example.com/plan"));
    CHECK(detail(take(d.handler->read_properties(d)), L"Images") == L"1");
}

EVE_TEST(office_survives_hostile_packages) {
    // Dangling relationships, a deck without slides, traversal paths and broken XML are all handled without a throw.
    auto noSlides = openEnglish(".pptx", packZipBytes({{"ppt/presentation.xml", buffer(presentationXml({"rId1"}))}}));
    CHECK(!noSlides.handler->read_properties(noSlides));
    auto dangling = openEnglish(".pptx", packZipBytes({{"ppt/presentation.xml", buffer(presentationXml({"rId1", "rId2"}))},
                                                        {"ppt/_rels/presentation.xml.rels",
                                                         buffer(relationships({relation("rId1", "slide", "../../etc/passwd"),
                                                                               relation("rId2", "slide", "slides/none.xml")}))},
                                                        {"ppt/slides/slide1.xml", buffer(slideXml(shape(titleHolder, line("Fallback"))))}}));
    mustContain(copied(dangling), L"Fallback");   // nothing listed exists, so the slide files are found by their numbers
    auto broken = openEnglish(".docx", wordPackage("<w:p><w:r><w:t>unclosed"));
    (void)broken.handler->read_properties(broken);
    (void)broken.handler->render_preview_page(broken, 200, 0);
    // Deeply nested content is cut off rather than recursed into.
    std::string nested;
    for (int i = 0; i < 400; ++i) nested += "<w:sdt><w:sdtContent>";
    nested += paragraph("deep");
    for (int i = 0; i < 400; ++i) nested += "</w:sdtContent></w:sdt>";
    auto deep = openEnglish(".docx", wordPackage(nested, {}, false));
    (void)deep.handler->read_properties(deep);
    (void)deep.handler->render_preview_page(deep, 300, 0);
    (void)deep.handler->render_thumbnail(deep, 96);
}

EVE_TEST(office_fuzz_packages) {
    fuzz(".docx", wordPackage(paragraph("Quarterly report", R"(<w:pStyle w:val="Heading1"/>)") + listItem("Apples", 1),
                              {{"docProps/thumbnail.jpeg", solidJpeg(32, 32)}}),
         32);
    fuzz(".pptx", deck(), 32, 3);
}
