#include "t_container_paint.h"

// CorelDRAW: the ZIP container of X4 and later (thumbnail, XML metadata) and the RIFF container before it (DIB).
namespace {
using namespace tests;
using namespace tests::container;
using namespace eve;

constexpr uint64_t MiBytes = 1024 * 1024;
constexpr std::wstring_view noPreview = L"No embedded preview found";
using Rgb = std::array<uint8_t, 3>;
constexpr Rgb red{255, 0, 0}, blue{0, 0, 255}, green{0, 200, 0};
using Entries = std::vector<std::pair<std::string, Buffer>>;

Buffer text(std::string_view body) { return buffer(body); }
Document cdr(const Buffer& file) { return openEnglish(".cdr", file); }
Properties propertiesOf(const Document& doc) { return take(doc.handler->read_properties(doc)); }
Properties propertiesOf(const Buffer& file) { return propertiesOf(cdr(file)); }
// The failure of a file that opens but cannot be read; empty when it reads.
std::string failureOf(const Buffer& file) {
    const auto doc = cdr(file);
    const auto result = doc.handler->read_properties(doc);
    return result ? std::string() : result.error().message;
}
Buffer zipped(const Entries& entries, bool store = false) { return packZipBytes(entries, store); }
// The same-length rename of an entry in both of its headers (miniz refuses to write a leading slash).
Buffer renamed(Buffer zip, std::string_view from, std::string_view to) {
    CHECK(from.size() == to.size());
    const auto* first = reinterpret_cast<const std::byte*>(from.data());
    for (auto at = std::search(zip.begin(), zip.end(), first, first + from.size()); at != zip.end();
         at = std::search(at + static_cast<ptrdiff_t>(from.size()), zip.end(), first, first + from.size()))
        std::ranges::transform(to, at, [](char c) { return static_cast<std::byte>(c); });
    return zip;
}
void expectDetail(const Properties& p, std::wstring_view label, std::wstring_view expected, const std::string& context = {}) {
    const auto value = detail(p, label);
    if (value != expected)
        throw std::runtime_error(std::format("{}: {} is '{}', expected '{}'", context, narrow(label), narrow(value), narrow(expected)));
}

// ---- ZIP fixtures ----------------------------------------------------------------------------------------------
std::string x5Metadata(std::string_view facts) {
    return std::format(R"(<?xml version="1.0" encoding="UTF-8"?>
<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
<rdf:Description rdf:about="" xmlns="http://namespace.corel.com/Cdr/metadata">
{}
</rdf:Description>
</rdf:RDF>)",
                       facts);
}
const std::string x5Facts = R"(<CoreVersion>1500</CoreVersion>
<ProductName>CorelDRAW X5</ProductName>
<NumPages>3</NumPages>
<NumLayers>2</NumLayers>
<PageWidth>2100000</PageWidth>
<PageHeight>2970000</PageHeight>
<PageSizeName>A4</PageSizeName>
<Author>Ada Lovelace</Author>
<Title>Poster</Title>
<LastAuthor>Charles Babbage</LastAuthor>
<CreateDate>2016-12-08T16:45:37+02:00</CreateDate>
<ModifyDate>2016-12-08T15:51:02Z</ModifyDate>
<Subject>Engines</Subject>
<Keywords>analytical, engine</Keywords>
<FontsUsed><rdf:Bag><rdf:li>Adobe Naskh Medium</rdf:li><rdf:li>Arial</rdf:li></rdf:Bag></FontsUsed>
<Notes>Made for a test</Notes>)";

// What CorelDRAW X5 writes: a BMP thumbnail and plain metadata elements.
Entries x5(const Buffer& thumbnail, std::string_view facts = x5Facts) {
    return {{"mimetype", text("application/vnd.corel-draw")},
            {"content/riffData.cdr", filler(300)},
            {"metadata/thumbnails/thumbnail.bmp", thumbnail},
            {"metadata/metadata.xml", text(x5Metadata(facts))}};
}

std::string containerXml(std::string_view thumbnail) {
    return std::format(R"(<?xml version="1.0" encoding="UTF-8"?>
<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" xmlns:crl="http://namespace.corel.com/container">
<rootfiles>
<rootfile full-path="content/root.dat" media-type="application/x-vnd.corel.zcf.draw.document+xml"/>
<rootfile crl:file-kind="thumbnail" crl:image-height="12" crl:image-width="24" full-path="{}" media-type="image/png"/>
</rootfiles>
</container>)",
                       thumbnail);
}
const std::string x7Metadata = R"(<?xml version="1.0" encoding="UTF-8"?>
<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
<rdf:Description rdf:about="" xmlns:xmp="http://ns.adobe.com/xap/1.0/" xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:cdr="http://namespace.corel.com/Cdr/metadata">
<xmp:CreateDate>2016-12-08T16:45:37+02:00</xmp:CreateDate>
<xmp:ModifyDate>2016-12-08T15:51:02+01:00</xmp:ModifyDate>
<dc:title><rdf:Alt><rdf:li xml:lang="x-default">Bergamot label</rdf:li></rdf:Alt></dc:title>
<dc:creator><rdf:Seq><rdf:li>Someone Else</rdf:li></rdf:Seq></dc:creator>
<cdr:AppVersion>2200</cdr:AppVersion>
<cdr:NumPages>2</cdr:NumPages>
<cdr:Keywords><rdf:Bag><rdf:li>label</rdf:li><rdf:li>tea</rdf:li><rdf:li>green</rdf:li></rdf:Bag></cdr:Keywords>
<cdr:Subject><rdf:Alt><rdf:li xml:lang="x-default">Tea</rdf:li></rdf:Alt></cdr:Subject>
<cdr:Notes><rdf:Alt><rdf:li xml:lang="x-default">A note from the list</rdf:li></rdf:Alt></cdr:Notes>
<cdr:FontsUsed><rdf:Seq><rdf:li>Verdana</rdf:li></rdf:Seq></cdr:FontsUsed>
</rdf:Description></rdf:RDF></x:xmpmeta>)";

// What CorelDRAW X7 and later write: a PNG preview named by the container file, XMP metadata.
Entries x7(const Buffer& preview) {
    return {{"mimetype", text("application/x-vnd.corel.zcf.draw.document+zip")},
            {"META-INF/container.xml", text(containerXml("previews/thumbnail.png"))},
            {"content/root.dat", filler(400)},
            {"previews/thumbnail.png", preview},
            {"META-INF/metadata.xml", text(x7Metadata)}};
}

// ---- DIB fixtures ------------------------------------------------------------------------------------------------
// The pixel rows of a 24-bit DIB: the upper half `top`, the lower half `bottom`, stored top row first or last.
Buffer stripes(UINT w, UINT h, Rgb top, Rgb bottom, bool topFirst) {
    const size_t stride = (size_t(w) * 3 + 3) / 4 * 4;
    Buffer out;
    for (UINT row = 0; row < h; ++row) {
        const auto& color = (topFirst ? row < h / 2 : row >= h / 2) ? top : bottom;
        for (UINT x = 0; x < w; ++x)
            for (int channel = 2; channel >= 0; --channel) out.push_back(static_cast<std::byte>(color[static_cast<size_t>(channel)]));
        append(out, zeros(stride - size_t(w) * 3));
    }
    return out;
}
// The 12-byte header of OS/2 bitmaps.
Buffer dibCore(UINT w, UINT h, Rgb top, Rgb bottom) {
    Buffer out;
    appendInt(out, 12, 4);
    for (const uint64_t value : {uint64_t{w}, uint64_t{h}, uint64_t{1}, uint64_t{24}}) appendInt(out, value, 2);
    append(out, stripes(w, h, top, bottom, false));
    return out;
}
// A negative height: the first row in the file is the top one.
Buffer dibTopDown(UINT w, UINT h, Rgb top, Rgb bottom) {
    Buffer out = dib24(w, h, top, bottom);
    put(out, 8, static_cast<uint32_t>(-static_cast<int32_t>(h)), 4);
    const auto rows = stripes(w, h, top, bottom, true);
    std::copy(rows.begin(), rows.end(), out.begin() + 40);
    return out;
}
Buffer dib8(UINT w, UINT h, uint8_t topIndex, uint8_t bottomIndex, const std::vector<Rgb>& palette) {
    Buffer out;
    const size_t stride = (size_t(w) + 3) / 4 * 4;
    for (const uint64_t value : {uint64_t{40}, uint64_t{w}, uint64_t{h}}) appendInt(out, value, 4);
    appendInt(out, 1, 2);
    appendInt(out, 8, 2);
    appendInt(out, 0, 4);
    appendInt(out, stride * h, 4);
    appendInt(out, 2835, 4);
    appendInt(out, 2835, 4);
    appendInt(out, palette.size(), 4);
    appendInt(out, 0, 4);
    for (const auto& color : palette) {
        for (const int channel : {2, 1, 0}) out.push_back(static_cast<std::byte>(color[static_cast<size_t>(channel)]));
        out.push_back(std::byte{0});
    }
    for (UINT row = 0; row < h; ++row) {
        const uint8_t index = row < h / 2 ? bottomIndex : topIndex;
        out.insert(out.end(), w, static_cast<std::byte>(index));
        append(out, zeros(stride - w));
    }
    return out;
}
const Buffer stripedDib = dib24(8, 4, red, blue);

// ---- RIFF fixtures -----------------------------------------------------------------------------------------------
// The clipboard format word that precedes the DIB in the display chunk, or `skip` bytes of something else.
Buffer displayChunk(const Buffer& dib, size_t skip = 4, std::string_view id = "DISP") {
    Buffer body = zeros(skip);
    if (skip >= 4) body[0] = std::byte{8};
    append(body, dib);
    return riffChunk(id, body);
}
Buffer cdrRiff(const Buffer& chunks, std::string_view form = "CDRX") { return riffFile(form, chunks); }
Buffer dummies(size_t count) {
    Buffer out;
    for (size_t i = 0; i < count; ++i) append(out, riffChunk("JUNK", {}));
    return out;
}
Buffer nested(Buffer inner, int depth) {
    for (int i = 0; i < depth; ++i) inner = riffList("nest", inner);
    return inner;
}

// The picture of the file must be the striped one: red above blue.
void expectStripes(const Document& doc, UINT w = 8, UINT h = 4) {
    const auto thumb = thumbnailOf(doc, 64);
    CHECK(thumb.width == w && thumb.height == h);
    expectPixel(thumb, w / 2, 0, {255, 0, 0, 255});
    expectPixel(thumb, w / 2, h - 1, {0, 0, 255, 255});
}
// A file whose structure is sound but has no picture reads as a card: the note, an icon, a preview that is not blank.
void expectCard(const Buffer& file) {
    const auto doc = cdr(file);
    const auto p = propertiesOf(doc);
    CHECK(detail(p, L"Note") == noPreview);
    CHECK(!hasDetail(p, L"Preview size"));
    const auto icon = thumbnailOf(doc, 128);
    validate(icon, 128);
    CHECK(icon.width == 128 && icon.height == 128);
    const auto preview = take(doc.handler->render_preview(doc, 256));
    validate(preview, 256);
    CHECK(preview.width == 256 && preview.height == 256 && colors(preview) > 6);
}
}

EVE_TEST(container_cdr_x5_zip_reads_the_thumbnail_and_the_metadata) {
    if (!handled(".cdr")) return;
    const auto doc = cdr(zipped(x5(bmpFile(stripedDib))));
    const auto p = propertiesOf(doc);
    CHECK(detail(p, L"Application") == L"CorelDRAW X5");
    CHECK(detail(p, L"Pages") == L"3");
    CHECK(detail(p, L"Layers") == L"2");
    CHECK(detail(p, L"Page size") == L"A4 (210 x 297 mm)");
    CHECK(detail(p, L"Author") == L"Ada Lovelace");
    CHECK(detail(p, L"Title") == L"Poster");
    CHECK(detail(p, L"Last saved by") == L"Charles Babbage");
    CHECK(detail(p, L"Created") == L"2016-12-08 16:45");
    CHECK(detail(p, L"Modified") == L"2016-12-08 15:51");
    CHECK(detail(p, L"Subject") == L"Engines");
    CHECK(detail(p, L"Keywords") == L"analytical, engine");
    CHECK(detail(p, L"Fonts") == L"Adobe Naskh Medium, Arial");
    CHECK(detail(p, L"Preview size") == L"8 x 4");
    CHECK(!hasDetail(p, L"Note"));
    CHECK(p.comment == L"Made for a test");
    expectStripes(doc);
    const auto preview = take(doc.handler->render_preview(doc, 256));
    validate(preview, 256);
    CHECK(preview.width == 256 && preview.height == 256 && colors(preview) > 6);
}

EVE_TEST(container_cdr_x7_zip_reads_the_preview_and_the_xmp_lists) {
    if (!handled(".cdr")) return;
    const auto doc = cdr(zipped(x7(solidPng(24, 12, 0x2060a0))));
    const auto p = propertiesOf(doc);
    CHECK(detail(p, L"Preview size") == L"24 x 12");
    CHECK(detail(p, L"Application") == L"CorelDRAW 2020");
    CHECK(detail(p, L"Pages") == L"2");
    CHECK(detail(p, L"Title") == L"Bergamot label");
    CHECK(detail(p, L"Author") == L"Someone Else");
    CHECK(detail(p, L"Created") == L"2016-12-08 16:45");
    CHECK(detail(p, L"Modified") == L"2016-12-08 15:51");
    CHECK(detail(p, L"Keywords") == L"label, tea, green");
    CHECK(detail(p, L"Subject") == L"Tea");
    CHECK(detail(p, L"Fonts") == L"Verdana");
    CHECK(p.comment == L"A note from the list");
    const auto thumb = thumbnailOf(doc, 256);
    CHECK(thumb.width == 24 && thumb.height == 12);
    expectPixel(thumb, 12, 6, {0x20, 0x60, 0xa0, 255});
}

EVE_TEST(container_cdr_zip_pictures_are_tried_in_order) {
    if (!handled(".cdr")) return;
    struct Candidate {
        std::string name;
        Buffer data;
        std::wstring size;
    };
    const std::vector<Candidate> ranked{
        {"previews/custom.png", solidPng(11, 7, 0xff0000), L"11 x 7"},  // the file the container lists
        {"previews/thumbnail.png", solidPng(12, 7, 0x00ff00), L"12 x 7"},
        {"metadata/thumbnails/thumbnail.bmp", bmpFile(dib24(13, 7, red, blue)), L"13 x 7"},
        {"metadata/thumbnails/thumbnail.png", solidPng(14, 7, 0x0000ff), L"14 x 7"},
        {"misc/MyThumbnail.PNG", solidPng(15, 7, 0xffff00), L"15 x 7"},  // any picture named like a thumbnail
        {"metadata/thumbnails/page1.bmp", bmpFile(dib24(16, 7, green, blue)), L"16 x 7"},   // its folder makes it one
        {"previews/page1.png", solidPng(17, 7, 0xff00ff), L"17 x 7"},   // the last resort
    };
    // The container keeps naming a file that is not there once it is removed, and a decoy is never a candidate.
    const auto listing = text(containerXml("previews/custom.png"));
    for (size_t first = 0; first <= ranked.size(); ++first) {
        Entries entries{{"mimetype", text("application/x-vnd.corel.zcf.draw.document+zip")},
                        {"META-INF/container.xml", listing},
                        {"docs/thumbnails.xml", text("<a/>")},
                        {"docs/thumbnail.txt", buffer("not a picture")}};
        for (size_t i = first; i < ranked.size(); ++i) entries.emplace_back(ranked[i].name, ranked[i].data);
        const auto p = propertiesOf(zipped(entries));
        const auto context = std::format("with {} pictures left", ranked.size() - first);
        if (first == ranked.size())
            expectDetail(p, L"Note", noPreview, context);
        else
            expectDetail(p, L"Preview size", ranked[first].size, context);
    }
}

EVE_TEST(container_cdr_zip_unusable_pictures_are_skipped) {
    if (!handled(".cdr")) return;
    const auto valid = solidPng(20, 10, 0x336699), garbage = buffer("this is not a picture at all");
    const std::string marker = "application/vnd.corel-draw";
    // Candidates in the order they are tried; all but one (`good`) are not pictures.
    const std::vector<std::string> names{"previews/thumbnail.png", "metadata/thumbnails/thumbnail.bmp",
                                         "metadata/thumbnails/thumbnail.png", "x/thumbnail_a.png", "x/thumbnail_b.png",
                                         "x/thumbnail_c.png", "x/thumbnail_d.png", "x/thumbnail_e.png"};
    const auto build = [&](size_t good, bool bigThird, bool emptyFirst) {
        Entries entries{{"mimetype", text(marker)}};
        for (size_t i = 0; i < names.size(); ++i) {
            Buffer data = i == good ? valid : garbage;
            if (i == 2 && bigThird) data = Buffer(8 * MiBytes + 1);
            if (i == 0 && emptyFirst) data.clear();
            entries.emplace_back(names[i], std::move(data));
        }
        return zipped(entries, true);
    };
    // Six pictures are tried; a seventh is not.
    for (size_t good = 0; good < 6; ++good)
        if (detail(propertiesOf(build(good, false, false)), L"Preview size") != L"20 x 10")
            throw std::runtime_error(std::format("candidate {} was not tried", good + 1));
    for (const size_t good : {6u, 7u}) CHECK(detail(propertiesOf(build(good, false, false)), L"Note") == noPreview);
    // Empty entries and entries declared bigger than 8 MiB are skipped without being counted.
    CHECK(detail(propertiesOf(build(6, true, false)), L"Preview size") == L"20 x 10");
    CHECK(detail(propertiesOf(build(7, true, false)), L"Note") == noPreview);
    CHECK(detail(propertiesOf(build(6, true, true)), L"Preview size") == L"20 x 10");
    CHECK(detail(propertiesOf(build(7, true, true)), L"Preview size") == L"20 x 10");   // now the sixth one tried
    CHECK(detail(propertiesOf(build(1, true, true)), L"Preview size") == L"20 x 10");

    // A thumbnail that would expand to 16 MiB is refused from the directory, whatever it is made of.
    Entries bomb{{"mimetype", text(marker)},
                 {"metadata/thumbnails/thumbnail.bmp", Buffer(16 * MiBytes)},
                 {"metadata/thumbnails/thumbnail.png", valid}};
    const auto start = std::chrono::steady_clock::now();
    CHECK(detail(propertiesOf(zipped(bomb)), L"Preview size") == L"20 x 10");
    CHECK(seconds(start) < 15);
}

EVE_TEST(container_cdr_zip_needs_a_corelmarker) {
    if (!handled(".cdr")) return;
    const std::string corrupt = "Corrupt CorelDRAW file";
    const Entries others[]{
        {{"mimetype", text("application/epub+zip")}, {"OEBPS/content.opf", text("<package/>")}, {"OEBPS/ch1.xhtml", text("<html/>")}},
        {{"a.txt", text("text")}},
        {{"mimetype", filler(300)}},
        // a mimetype entry bigger than 256 bytes is not read
        {{"mimetype", text(std::string(300, 'x') + "corel")}},
        {{"previews/thumbnail.png", solidPng(8, 8, 0xff0000)}},
    };
    for (const auto& entries : others) CHECK(failureOf(zipped(entries)) == corrupt);

    // Any one of the marks is enough.
    const Entries marked[]{
        {{"mimetype", text("application/x-vnd.corel.zcf.draw.document+zip")}},
        {{"mimetype", text("APPLICATION/X-VND.COREL.ZCF.DRAW.DOCUMENT+ZIP")}},
        {{"content/riffData.cdr", filler(64)}},
        {{"content/root.dat", filler(64)}},
        {{"META-INF/container.xml", text("<container/>")}},
        {{"metadata/metadata.xml", text("<a/>")}},
    };
    for (const auto& entries : marked) expectCard(zipped(entries));

    // Something that is not even a ZIP after its signature.
    Buffer broken = zipped(x5(bmpFile(stripedDib)));
    broken.resize(broken.size() - 30);
    CHECK(!failureOf(broken).empty());
    Buffer signature = buffer("PK\x03\x04");
    append(signature, filler(100));
    CHECK(!failureOf(signature).empty());
}

EVE_TEST(container_cdr_metadata_facts_are_validated) {
    if (!handled(".cdr")) return;
    struct Fact {
        std::string xml;
        std::wstring label, expected;   // expected empty: no such row
    };
    const std::wstring longName(200, L'A');
    const Fact facts[]{
        // page size: tenths of a micrometre, both sides present and non-zero
        {"<PageWidth>2100000</PageWidth><PageHeight>2970000</PageHeight>", L"Page size", L"210 x 297 mm"},
        {"<PageWidth>2970000</PageWidth><PageHeight>2100000</PageHeight><PageSizeName>A4</PageSizeName>", L"Page size", L"A4 (297 x 210 mm)"},
        {"<PageWidth>2105000</PageWidth><PageHeight>2974999</PageHeight>", L"Page size", L"210.5 x 297.5 mm"},
        {"<PageWidth>50799999</PageWidth><PageHeight>50799999</PageHeight>", L"Page size", L"5080 x 5080 mm"},
        {"<PageWidth>4294967295</PageWidth><PageHeight>10000</PageHeight>", L"Page size", L"429496.7 x 1 mm"},
        {"<PageWidth>0</PageWidth><PageHeight>2970000</PageHeight>", L"Page size", L""},
        {"<PageWidth>abc</PageWidth><PageHeight>2970000</PageHeight>", L"Page size", L""},
        {"<PageWidth>-5</PageWidth><PageHeight>2970000</PageHeight>", L"Page size", L""},
        {"<PageWidth>4294967296</PageWidth><PageHeight>10000</PageHeight>", L"Page size", L""},
        {"<PageWidth>2100000</PageWidth>", L"Page size", L""},
        {"<PageWidth>2100000</PageWidth><PageHeight>2970000</PageHeight><PageSizeName>A very long paper size name</PageSizeName>",
         L"Page size", L"A very long paper si\u2026 (210 x 297 mm)"},
        // counts
        {"<NumPages>3</NumPages>", L"Pages", L"3"},
        {"<NumPages> 7 </NumPages>", L"Pages", L"7"},
        {"<NumPages>0</NumPages>", L"Pages", L"0"},
        {"<NumPages>100000</NumPages>", L"Pages", L"100000"},
        {"<NumPages>100001</NumPages>", L"Pages", L""},
        {"<NumPages>-1</NumPages>", L"Pages", L""},
        {"<NumPages>3.5</NumPages>", L"Pages", L""},
        {"<NumPages>three</NumPages>", L"Pages", L""},
        {"<NumLayers>12</NumLayers>", L"Layers", L"12"},
        {"<NumLayers>99999999999999999999</NumLayers>", L"Layers", L""},
        // the application: a name, or a version number in hundredths
        {"<ProductName>CorelDRAW Home &amp; Student</ProductName>", L"Application", L"CorelDRAW Home & Student"},
        {"<ProductName>CorelDRAW X5</ProductName><CoreVersion>1400</CoreVersion>", L"Application", L"CorelDRAW X5"},
        {"<ProductName></ProductName><CoreVersion>1500</CoreVersion>", L"Application", L"CorelDRAW X5"},
        {"<CoreVersion>1400</CoreVersion>", L"Application", L"CorelDRAW X4"},
        {"<CoreVersion>1250</CoreVersion>", L"Application", L"CorelDRAW 12"},
        {"<CoreVersion>1300</CoreVersion>", L"Application", L"CorelDRAW X3"},
        {"<CoreVersion>1800</CoreVersion>", L"Application", L"CorelDRAW X8"},
        {"<CoreVersion>1900</CoreVersion>", L"Application", L"CorelDRAW 2017"},
        {"<CoreVersion>abc</CoreVersion><AppVersion>2200</AppVersion>", L"Application", L"CorelDRAW 2020"},
        {"<CoreVersion>99</CoreVersion>", L"Application", L"CorelDRAW"},
        {"<CoreVersion>4100</CoreVersion>", L"Application", L"CorelDRAW"},
        {"<CoreVersion>abc</CoreVersion>", L"Application", L""},
        // dates: the minute is shown when there is one
        {"<CreateDate>2016-12-08T16:45:37+02:00</CreateDate>", L"Created", L"2016-12-08 16:45"},
        {"<CreateDate>2016-12-08T16:45</CreateDate>", L"Created", L"2016-12-08 16:45"},
        {"<ModifyDate>2016-12-08</ModifyDate>", L"Modified", L"2016-12-08"},
        {"<ModifyDate>2016-12-08X16:45:37Z</ModifyDate>", L"Modified", L"2016-12-08X16:45:37Z"},
        {"<ModifyDate>20161208T164537</ModifyDate>", L"Modified", L"20161208T164537"},
        // free text is cleaned and cut
        {"<Author>" + std::string(200, 'A') + "</Author>", L"Author", longName.substr(0, 80) + L"\u2026"},
        {"<Author>  Padded \t name \n </Author>", L"Author", L"Padded ? name"},
        {"<Author>Ada\xe2\x80\xae" "Lovelace</Author>", L"Author", L"Ada?Lovelace"},
        {"<Title>Caf\xc3\xa9 \xe2\x82\xac</Title>", L"Title", L"Caf\u00e9 \u20ac"},
        {"<Author></Author><Title> </Title>", L"Author", L""},
        {"<Author></Author><Title> </Title>", L"Title", L""},
    };
    for (const auto& fact : facts) {
        const auto value = detail(propertiesOf(zipped(x5(bmpFile(stripedDib), fact.xml))), fact.label);
        if (value != fact.expected)
            throw std::runtime_error(std::format("{} gives '{}', expected '{}'", fact.xml, narrow(value), narrow(fact.expected)));
    }

    // Fonts: eight at most; keywords: twelve.
    std::string fonts = "<FontsUsed><rdf:Bag>", keywords = "<Keywords><rdf:Seq>";
    for (int i = 1; i <= 15; ++i) {
        fonts += std::format("<rdf:li>Font {}</rdf:li>", i);
        keywords += std::format("<rdf:li>k{}</rdf:li>", i);
    }
    fonts += "</rdf:Bag></FontsUsed>";
    keywords += "</rdf:Seq></Keywords>";
    const auto many = propertiesOf(zipped(x5(bmpFile(stripedDib), fonts + keywords)));
    CHECK(detail(many, L"Fonts") == L"Font 1, Font 2, Font 3, Font 4, Font 5, Font 6, Font 7, Font 8");
    CHECK(detail(many, L"Keywords") == L"k1, k2, k3, k4, k5, k6, k7, k8, k9, k10, k11, k12");
    // A plain element wins over a list of the same name.
    const auto both = propertiesOf(zipped(x5(bmpFile(stripedDib), "<Keywords>plain</Keywords><Keywords><rdf:Bag><rdf:li>listed</rdf:li></rdf:Bag></Keywords>")));
    CHECK(detail(both, L"Keywords") == L"plain");
    // The comment is the notes.
    CHECK(propertiesOf(zipped(x5(bmpFile(stripedDib), "<Notes>one two</Notes>"))).comment == L"one two");
    CHECK(propertiesOf(zipped(x5(bmpFile(stripedDib), "<Author>nobody</Author>"))).comment.empty());
}

EVE_TEST(container_cdr_metadata_limits) {
    if (!handled(".cdr")) return;
    const auto thumb = bmpFile(stripedDib);
    // The file is read up to 1 MiB and ignored beyond.
    const auto padded = [&](size_t size) {
        std::string xml = x5Metadata(x5Facts);
        xml += "<!--" + std::string(size - xml.size() - 7, 'x') + "-->";
        Entries entries = x5(thumb);
        entries.back() = {"metadata/metadata.xml", text(xml)};
        return zipped(entries);
    };
    CHECK(detail(propertiesOf(padded(MiBytes)), L"Application") == L"CorelDRAW X5");
    CHECK(!hasDetail(propertiesOf(padded(MiBytes + 1)), L"Application"));
    CHECK(detail(propertiesOf(padded(MiBytes + 1)), L"Preview size") == L"8 x 4");

    // META-INF/metadata.xml comes first; the other one is the fallback, also when the first is too big.
    Entries both = x5(thumb);
    both.emplace_back("META-INF/metadata.xml", text(x5Metadata("<ProductName>From META-INF</ProductName>")));
    CHECK(detail(propertiesOf(zipped(both)), L"Application") == L"From META-INF");
    Entries big = x5(thumb);
    big.emplace_back("META-INF/metadata.xml", Buffer(MiBytes + 1));
    CHECK(detail(propertiesOf(zipped(big)), L"Application") == L"CorelDRAW X5");

    // Damaged XML keeps the facts read before the damage.
    const auto cut = [&](std::string_view facts) { return propertiesOf(zipped(x5(thumb, facts))); };
    const auto early = cut("<CoreVersion>1500</CoreVersion><NumPages>3</NumPages><Author>Ada");
    CHECK(detail(early, L"Application") == L"CorelDRAW X5" && detail(early, L"Pages") == L"3");
    const auto mismatched = cut("<CoreVersion>1500</CoreVersion><a><b></a><NumPages>3</NumPages>");
    CHECK(detail(mismatched, L"Application") == L"CorelDRAW X5");
    CHECK(!hasDetail(mismatched, L"Pages"));

    // A DTD is refused before anything is read (no entity expansion); the picture does not depend on the metadata.
    Entries dtd = x5(thumb);
    dtd.back() = {"metadata/metadata.xml",
                  text(R"(<?xml version="1.0"?><!DOCTYPE x [<!ENTITY a "aaaaaaaaaa"><!ENTITY b "&a;&a;&a;&a;&a;&a;&a;&a;&a;&a;">]><x><ProductName>&b;</ProductName></x>)")};
    const auto refused = propertiesOf(zipped(dtd));
    CHECK(!hasDetail(refused, L"Application") && detail(refused, L"Preview size") == L"8 x 4");
    // Element floods are cut at 4096 elements.
    std::string flood = "<CoreVersion>1500</CoreVersion>";
    for (int i = 0; i < 5000; ++i) flood += "<a/>";
    flood += "<NumPages>3</NumPages>";
    const auto floodProperties = cut(flood);
    CHECK(detail(floodProperties, L"Application") == L"CorelDRAW X5");
    CHECK(!hasDetail(floodProperties, L"Pages"));
    // Nothing but noise in the metadata: the picture is still drawn.
    const auto noise = propertiesOf(zipped(x5(thumb, "\x01\x02\x03 not xml at all")));
    CHECK(detail(noise, L"Preview size") == L"8 x 4");
}

EVE_TEST(container_cdr_zip_survives_hostile_archives) {
    if (!handled(".cdr")) return;
    // More entries than the reader takes: a clean result, not a hang.
    Entries many{{"mimetype", text("application/vnd.corel-draw")}};
    for (int i = 0; i < 5000; ++i) many.emplace_back(std::format("f/{}", i), Buffer{});
    const auto flood = zipped(many, true);
    const auto start = std::chrono::steady_clock::now();
    const auto doc = cdr(flood);
    const auto result = doc.handler->read_properties(doc);
    CHECK(seconds(start) < 15);
    CHECK(result || !result.error().message.empty());

    // Names that only resemble the ones of interest are other files; backslashes separate folders.
    const auto tricky = renamed(zipped({{"mimetype", text("application/vnd.corel-draw")},
                                        {"../../metadata/thumbnails/thumbnail.bmp", bmpFile(stripedDib)},
                                        {"Xmetadata/thumbnails/thumbnail.bmp", bmpFile(stripedDib)},
                                        {"metadata/thumbnails/thumbnail.png", solidPng(9, 5, 0x884400)}}),
                                "Xmetadata/", "/metadata/");
    CHECK(detail(propertiesOf(tricky), L"Preview size") == L"9 x 5");
    const Entries windows{{"mimetype", text("application/vnd.corel-draw")},
                          {"Metadata\\Thumbnails\\Thumbnail.BMP", bmpFile(stripedDib)}};
    CHECK(detail(propertiesOf(zipped(windows)), L"Preview size") == L"8 x 4");
}

EVE_TEST(container_cdr_riff_reads_the_version_and_the_preview) {
    if (!handled(".cdr")) return;
    const auto picture = riffList("disp", displayChunk(stripedDib));
    for (const std::string_view form : {"CDRX", "CDR4", "CDR5", "CDR6", "CDRA", "CDRF"}) {
        const auto doc = cdr(cdrRiff(versionChunk(1400) + picture, form));
        const auto p = propertiesOf(doc);
        CHECK(detail(p, L"Application") == L"CorelDRAW X4");
        CHECK(detail(p, L"Preview size") == L"8 x 4");
        CHECK(!hasDetail(p, L"Note"));
        expectStripes(doc);
    }
    const auto doc = cdr(cdrRiff(versionChunk(1500) + picture));
    const auto preview = take(doc.handler->render_preview(doc, 256));
    validate(preview, 256);
    CHECK(preview.width == 256 && preview.height == 256 && colors(preview) > 6);

    // The chunk of the picture may sit anywhere, under any of four names, with or without the format word before the DIB.
    for (const std::string_view id : {"DISP", "bmp ", "icon", "thmb"}) {
        expectStripes(cdr(cdrRiff(versionChunk(1400) + displayChunk(stripedDib, 4, id))));
        expectStripes(cdr(cdrRiff(versionChunk(1400) + riffList("xyzw", riffList("abcd", displayChunk(stripedDib, 0, id))))));
    }
    for (const size_t skip : {0u, 4u, 8u, 12u, 16u}) expectStripes(cdr(cdrRiff(displayChunk(stripedDib, skip))));
    expectCard(cdrRiff(displayChunk(stripedDib, 20)));
    expectCard(cdrRiff(displayChunk(stripedDib, 4, "disp")));
    expectCard(cdrRiff(displayChunk(stripedDib, 4, "DISQ")));

    // Odd-sized chunks are padded to an even length; short lists and the wrong sizes are stepped over.
    expectStripes(cdr(cdrRiff(riffChunk("JUNK", filler(5)) + riffChunk("LIST", filler(2)) + riffChunk("vrsn", filler(1)) + picture)));
    // The version is read where it stands, also inside a list; the walk ends with the first picture.
    CHECK(detail(propertiesOf(cdrRiff(riffList("info", versionChunk(1600)) + picture)), L"Application") == L"CorelDRAW X6");
    CHECK(!hasDetail(propertiesOf(cdrRiff(picture + versionChunk(1600))), L"Application"));
    CHECK(!hasDetail(propertiesOf(cdrRiff(versionChunk(0) + picture)), L"Application"));
}

EVE_TEST(container_cdr_riff_versions_are_named) {
    if (!handled(".cdr")) return;
    const std::pair<unsigned, const wchar_t*> names[]{
        {100, L"CorelDRAW 1"},    {600, L"CorelDRAW 6"},    {700, L"CorelDRAW 7"},    {1000, L"CorelDRAW 10"},
        {1200, L"CorelDRAW 12"},  {1299, L"CorelDRAW 12"},  {1300, L"CorelDRAW X3"},  {1400, L"CorelDRAW X4"},
        {1500, L"CorelDRAW X5"},  {1600, L"CorelDRAW X6"},  {1700, L"CorelDRAW X7"},  {1800, L"CorelDRAW X8"},
        {1900, L"CorelDRAW 2017"}, {2000, L"CorelDRAW 2018"}, {2100, L"CorelDRAW 2019"}, {2200, L"CorelDRAW 2020"},
        {2300, L"CorelDRAW 2021"}, {4000, L"CorelDRAW 2038"}, {4099, L"CorelDRAW 2038"}, {4100, L"CorelDRAW"},
        {99, L"CorelDRAW"},       {5000, L"CorelDRAW"},     {65535, L"CorelDRAW"},
    };
    for (const auto& [stored, name] : names) {
        const auto p = propertiesOf(cdrRiff(versionChunk(stored)));
        if (detail(p, L"Application") != name) throw std::runtime_error(std::format("version {} is not named {}", stored, narrow(name)));
    }
    CHECK(!hasDetail(propertiesOf(cdrRiff(versionChunk(0))), L"Application"));
    CHECK(detail(propertiesOf(cdrRiff(versionChunk(1400))), L"Note") == noPreview);
}

EVE_TEST(container_cdr_riff_reads_every_kind_of_dib) {
    if (!handled(".cdr")) return;
    const auto wrap = [](const Buffer& dib) { return cdr(cdrRiff(versionChunk(1300) + riffList("disp", displayChunk(dib)))); };
    expectStripes(wrap(dibCore(8, 4, red, blue)));
    expectStripes(wrap(dibTopDown(8, 4, red, blue)));
    expectStripes(wrap(dib8(8, 4, 1, 0, {blue, red})));
    // Bigger than a thumbnail: scaled down, the halves keep their places.
    const auto wide = wrap(dib24(300, 200, green, blue));
    const auto thumb = thumbnailOf(wide, 100);
    CHECK(thumb.width == 100 && (thumb.height == 66 || thumb.height == 67));
    expectPixel(thumb, 50, 5, {0, 200, 0, 255});
    expectPixel(thumb, 50, 40, {0, 0, 255, 255});
    CHECK(detail(propertiesOf(wide), L"Preview size") == L"300 x 200");
}

EVE_TEST(container_cdr_riff_refuses_implausible_bitmaps) {
    if (!handled(".cdr")) return;
    const auto patched = [](size_t at, uint64_t value, size_t count) {
        auto dib = stripedDib;
        put(dib, at, value, count);
        return dib;
    };
    const Buffer bad[]{
        patched(12, 2, 2),                       // two planes
        patched(14, 7, 2),                       // seven bits per pixel
        patched(14, 0, 2),
        patched(14, 64, 2),
        patched(16, 9, 4),                       // a compression that does not exist
        patched(4, 0, 4),                        // no width
        patched(4, 0xfffffff8, 4),               // a negative width
        patched(8, 0, 4),                        // no height
        patched(4, 65535, 4),                    // more pixels than anything can hold
        patched(8, 1000, 4),                     // pixels that are not in the file
        patched(4, 100000, 4),
        patched(0, 41, 4),                       // a header of a size nobody writes
        patched(0, 0, 4),
        patched(0, 0xffffffff, 4),
        Buffer(stripedDib.begin(), stripedDib.begin() + 30),  // cut inside the header
        Buffer(stripedDib.begin(), stripedDib.begin() + 60),  // cut inside the pixels
        Buffer(stripedDib.begin(), stripedDib.begin() + 15),
    };
    for (const auto& dib : bad) {
        const auto file = cdrRiff(versionChunk(1400) + riffList("disp", displayChunk(dib)));
        expectCard(file);
        CHECK(detail(propertiesOf(file), L"Application") == L"CorelDRAW X4");
    }
    // A palette of more than 256 entries, or an RLE picture with no data.
    auto palette = stripedDib;
    put(palette, 14, 8, 2);
    put(palette, 32, 1000, 4);
    expectCard(cdrRiff(riffList("disp", displayChunk(palette))));
    auto rle = stripedDib;
    put(rle, 14, 8, 2);
    put(rle, 16, 1, 4);
    put(rle, 32, 2, 4);
    expectCard(cdrRiff(riffList("disp", displayChunk(Buffer(rle.begin(), rle.begin() + 48)))));
}

EVE_TEST(container_cdr_riff_structure_limits) {
    if (!handled(".cdr")) return;
    const auto picture = displayChunk(stripedDib);

    // Lists are entered eight deep; the ninth is not.
    expectStripes(cdr(cdrRiff(nested(picture, 1))));
    expectStripes(cdr(cdrRiff(nested(picture, 8))));
    expectCard(cdrRiff(nested(picture, 9)));
    expectCard(cdrRiff(nested(picture, 40)));

    // 4096 chunks are looked at, the picture is the last of them or it is not found.
    expectStripes(cdr(cdrRiff(dummies(4095) + picture)));
    expectCard(cdrRiff(dummies(4096) + picture));
    expectCard(cdrRiff(dummies(20000) + picture));

    // A chunk that claims more than the file holds ends the walk; what was read before it stays.
    Buffer lying = versionChunk(1500);
    append(lying, buffer("JUNK"));
    appendInt(lying, 0x7fffffff, 4);
    append(lying, picture);
    const auto lyingFile = cdrRiff(lying);
    expectCard(lyingFile);
    CHECK(detail(propertiesOf(lyingFile), L"Application") == L"CorelDRAW X5");

    // The size in the header: a value that does not fit in the file is replaced by the size of the file, and a smaller
    // one hides the chunks behind it.
    const auto file = cdrRiff(versionChunk(1500) + picture);
    for (const uint64_t declared : {0u, 3u, 0xffffffffu, 0x7fffffffu, unsigned(file.size()), unsigned(file.size()) + 1}) {
        auto grown = file;
        put(grown, 4, declared, 4);
        expectStripes(cdr(grown));
    }
    for (const uint64_t declared : {4u, 14u, unsigned(file.size()) - 16}) {
        auto shrunk = file;
        put(shrunk, 4, declared, 4);
        expectCard(shrunk);
        if (declared > 4) CHECK(detail(propertiesOf(shrunk), L"Application") == L"CorelDRAW X5");
    }
    // Twelve bytes are the smallest file; nothing in it.
    expectCard(riffFile("CDRX", {}));
    // Lists without their type, lists that end too early.
    expectCard(cdrRiff(riffChunk("LIST", filler(3)) + riffChunk("RIFF", filler(2))));
    Buffer shortList = riffList("nest", picture);
    put(shortList, 4, 6, 4);
    expectCard(cdrRiff(shortList));
}

EVE_TEST(container_cdr_riff_reads_are_bounded) {
    if (!handled(".cdr")) return;
    // A 2 GiB file whose first chunk is 1.5 GiB of something: the chunk is stepped over by its header.
    constexpr uint64_t total = 1ull << 31, junk = 0x60000000;
    Buffer head = buffer("RIFF");
    appendInt(head, total - 8, 4);
    append(head, "CDRX"sv);
    append(head, versionChunk(1500));
    Buffer junkHeader = buffer("JUNK");
    appendInt(junkHeader, junk, 4);
    const auto picture = displayChunk(stripedDib);
    const uint64_t pictureAt = head.size() + junkHeader.size() + junk;
    auto stream = std::make_shared<VirtualStream>(total);
    stream->put(0, head).put(head.size(), junkHeader).put(pictureAt, picture);
    const auto doc = openWith(".cdr", stream);
    const auto p = propertiesOf(doc);
    CHECK(detail(p, L"Application") == L"CorelDRAW X5");
    CHECK(detail(p, L"Preview size") == L"8 x 4");
    CHECK(stream->requested < 2 * MiBytes);
    expectStripes(doc);

    // The same file with a chunk that runs past the end: a card, and still nothing big is read.
    auto runaway = std::make_shared<VirtualStream>(total);
    Buffer bigHeader = buffer("JUNK");
    appendInt(bigHeader, 0x7fffffff, 4);
    runaway->put(0, head).put(head.size(), bigHeader);
    const auto runawayDoc = openWith(".cdr", runaway);
    CHECK(detail(propertiesOf(runawayDoc), L"Note") == noPreview);
    CHECK(runaway->requested < 2 * MiBytes);

    // Thousands of chunks spread over the file: the budget ends the walk, a card comes out, and the time is bounded.
    auto spread = std::make_shared<VirtualStream>(1ull << 30);
    Buffer chain = buffer("RIFF");
    appendInt(chain, (1ull << 30) - 8, 4);
    append(chain, "CDRX"sv);
    spread->put(0, chain);
    for (uint64_t at = 12, step = 1 << 20; at < (1ull << 30) - step; at += step) {
        Buffer link = buffer("JUNK");
        appendInt(link, step - 8, 4);
        spread->put(at, link);
    }
    const auto start = std::chrono::steady_clock::now();
    const auto spreadDoc = openWith(".cdr", spread);
    CHECK(detail(propertiesOf(spreadDoc), L"Note") == noPreview);
    CHECK(seconds(start) < 15);
    CHECK(spread->requested < 40 * MiBytes);
}

EVE_TEST(container_cdr_rejects_other_content) {
    if (!handled(".cdr")) return;
    const std::string expected = "Content does not match extension";
    const auto elevenBytes = [] {
        auto file = riffFile("CDRX", {});
        file.pop_back();
        return file;
    }();
    const Buffer contents[]{
        buffer("hello world, plain text that goes on"),
        buffer("<html><body>a page that says it is a CorelDRAW file</body></html>"),
        buffer("{\\rtf1\\ansi a rich text file}"),
        solidPng(8, 8, 0),
        filler(200),
        riffFile("WAVE", zeros(40)),
        riffFile("AVI ", zeros(40)),
        elevenBytes,
        buffer("PK\x05\x06" + std::string(18, '\0')),   // an empty ZIP has no local header
        buffer("PK"),
    };
    for (const auto& content : contents) CHECK(rejection(".cdr", content) == expected);
    CHECK(!rejection(".cdr", Buffer{}).empty());

    // The twelve bytes that make a RIFF CorelDRAW file open; so does any file that starts like a ZIP.
    CHECK(rejection(".cdr", riffFile("CDRX", {})).empty());
    CHECK(rejection(".cdr", packZip({{"a.txt", "text"}})).empty());
    CHECK(failureOf(packZip({{"a.txt", "text"}})) == "Corrupt CorelDRAW file");
}

EVE_TEST(container_cdr_french_labels) {
    if (!handled(".cdr")) return;
    const auto fr = take(Language::parse("fr"));
    const auto bare = zipped({{"mimetype", text("application/vnd.corel-draw")},
                              {"metadata/metadata.xml", text(x5Metadata(x5Facts))}});
    const auto inFrench = openFrench(".cdr", bare);
    const auto p = propertiesOf(inFrench);
    CHECK(detail(p, L"Note") == fr.text(L"No embedded preview found"));
    CHECK(detail(p, L"Note") != noPreview);
    CHECK(detail(p, L"Application") == L"CorelDRAW X5");
    CHECK(detail(p, L"Page size") == L"A4 (210 x 297 mm)");
    const auto card = [](Document doc) { return take(doc.handler->render_preview(doc, 256)); };
    const auto french = card(inFrench), english = card(cdr(bare));
    CHECK(std::memcmp(french.bits, english.bits, size_t(256) * 256 * 4) != 0);

    const auto riffInFrench = propertiesOf(openFrench(".cdr", cdrRiff(versionChunk(1400))));
    CHECK(detail(riffInFrench, L"Note") == fr.text(L"No embedded preview found"));
    const auto withPicture = propertiesOf(openFrench(".cdr", zipped(x5(bmpFile(stripedDib)))));
    CHECK(detail(withPicture, L"Preview size") == L"8 x 4" && !hasDetail(withPicture, L"Note"));
    // The messages of failures are translated too.
    const auto other = openFrench(".cdr", packZip({{"a.txt", "text"}}));
    const auto failure = other.handler->read_properties(other);
    CHECK(!failure && failure.error().message == "Corrupt CorelDRAW file");
    CHECK(fr.text(L"Corrupt CorelDRAW file") != L"Corrupt CorelDRAW file");
}

EVE_TEST(container_cdr_survives_fuzzing) {
    if (!handled(".cdr")) return;
    const auto zip = zipped(x5(bmpFile(stripedDib)));
    const auto x7zip = zipped(x7(solidPng(24, 12, 0x2060a0)));
    const auto riff = cdrRiff(versionChunk(1400) + riffList("disp", displayChunk(stripedDib)));
    for (const auto& sample : {zip, x7zip, riff}) {
        fuzz(".cdr", sample, 64);
        fuzz(".cdr", sample, 16, 5);
        sweep(".cdr", sample, 23);
    }
}
