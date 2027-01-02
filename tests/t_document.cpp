#include "harness.h"

// BookDocumentHandler: EPUB, FB2, MOBI/AZW, DjVu and OpenDocument files. The embedded cover or thumbnail becomes the
// picture, the package metadata becomes the properties. Every fixture is built in memory; nothing here touches the disk.
namespace {
using namespace tests;
using namespace eve;

using Entries = std::vector<std::pair<std::string, Buffer>>;

constexpr UINT crimson = 0xc8283c, teal = 0x1e9c8f, amber = 0xe8a317, gray200 = 0xc8c8c8;
constexpr size_t KiB = 1024;

// The e-book handlers are optional at build time (ENABLE_EBOOK); without them there is nothing to test.
bool available() { return HandlerRegistry{}.lookup(".epub") != nullptr; }

// CPU time of the calling thread: unlike the wall clock it does not grow when other processes compete for the machine.
double cpuSeconds() {
    FILETIME created, exited, kernel, user;
    GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user);
    const auto ticks = [](FILETIME t) { return static_cast<double>((uint64_t{t.dwHighDateTime} << 32) | t.dwLowDateTime) / 1e7; };
    return ticks(kernel) + ticks(user);
}

std::wstring detail(const Properties& p, std::wstring_view label) {
    for (const auto& [key, value] : p.details)
        if (key == label) return value;
    return L"<missing>";
}
bool has(const Properties& p, std::wstring_view label) { return detail(p, label) != L"<missing>"; }

// The centre of a thumbnail shows the cover; the file-type badge sits in a corner.
bool centreIs(const Document& d, UINT rgb, int tolerance = 0, UINT side = 200) {
    const auto image = take(d.handler->render_thumbnail(d, side));
    const auto px = pixel(image, image.width / 2, image.height / 2);
    const auto close = [&](BYTE actual, UINT expected) { return std::abs(int(actual) - int(expected & 255)) <= tolerance; };
    return close(px[0], rgb) && close(px[1], rgb >> 8) && close(px[2], rgb >> 16) && px[3] == 255;
}
bool refused(const std::string& ext, const Buffer& file) {
    return !HandlerRegistry{}.open(ext, take(IByteStream::fromMemory(file)));
}
// Opens a file that the probe accepts but whose content is unusable: properties and both renderings must fail cleanly.
bool unusable(const std::string& ext, const Buffer& file) {
    auto stream = IByteStream::fromMemory(file);
    if (!stream) return true;
    auto d = HandlerRegistry{}.open(ext, *stream);
    if (!d) return true;
    return !d->handler->read_properties(*d) && !d->handler->render_thumbnail(*d, 96) && !d->handler->render_preview(*d, 96);
}
bool sameBitmap(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height && std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}

// A PNG whose header claims a huge size; WIC reports the size without decoding a single pixel.
Buffer fakePng(uint32_t width, uint32_t height) {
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
    const auto signature = buffer("\x89PNG\r\n\x1a\n");
    return join({signature, chunk("IHDR", header), chunk("IDAT", std::string(16, '\x55')), chunk("IEND", "")});
}

// Reports how much of the file was actually read, to prove that large archives are not slurped.
struct CountingStream final : IByteStream {
    Buffer data;
    mutable uint64_t requested = 0;
    explicit CountingStream(Buffer d) : data(std::move(d)) {}
    uint64_t size() const override { return data.size(); }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (offset > data.size()) return Buffer{};
        length = static_cast<size_t>(std::min<uint64_t>(length, data.size() - offset));
        requested += length;
        return Buffer(data.begin() + static_cast<ptrdiff_t>(offset), data.begin() + static_cast<ptrdiff_t>(offset + length));
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};

// ---- EPUB fixtures ----------------------------------------------------------------------------------------------
std::string container(std::string_view path) {
    return R"xml(<?xml version="1.0"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
 <rootfiles>
  <rootfile full-path=")xml" + std::string(path) + R"xml(" media-type="application/oebps-package+xml"/>
 </rootfiles>
</container>)xml";
}

struct Epub {
    std::string version = "3.0", path = "OEBPS/content.opf";
    std::string metadata = "<dc:identifier id=\"bookid\">urn:uuid:5c0a7e1a</dc:identifier><dc:title>Moby Dick</dc:title>"
                           "<dc:creator>Herman Melville</dc:creator><dc:language>en</dc:language>";
    std::string manifest = R"xml(<item id="ch1" href="ch1.xhtml" media-type="application/xhtml+xml"/>)xml";
    std::string spine = R"xml(<itemref idref="ch1"/>)xml";
    std::string guide;
};
std::string opf(const Epub& e) {
    return "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"" + e.version +
           "\" unique-identifier=\"bookid\">\n<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
           "xmlns:opf=\"http://www.idpf.org/2007/opf\">" + e.metadata + "</metadata>\n<manifest>" + e.manifest +
           "</manifest>\n<spine>" + e.spine + "</spine>\n" + e.guide + "\n</package>";
}
// `store` keeps every entry uncompressed, as most EPUB writers do for `mimetype`; without it all of them are deflated.
Buffer epub(const Epub& e, Entries extra = {}, bool store = false, std::string_view mime = "application/epub+zip") {
    Entries entries;
    if (!mime.empty()) entries.emplace_back("mimetype", buffer(mime));
    entries.emplace_back("META-INF/container.xml", buffer(container(e.path)));
    entries.emplace_back(e.path, buffer(opf(e)));
    for (auto& entry : extra) entries.push_back(std::move(entry));
    return packZipBytes(entries, store);
}
Document opened(const Epub& e, Entries extra = {}, bool store = false) { return openEnglish(".epub", epub(e, std::move(extra), store)); }

Buffer standardEpub() {
    Epub book;
    book.manifest = R"xml(<item id="ch1" href="ch1.xhtml" media-type="application/xhtml+xml"/>
<item id="cover" href="images/cover.png" media-type="image/png" properties="cover-image"/>)xml";
    return epub(book, {{"OEBPS/images/cover.png", solidPng(120, 180, crimson)},
                       {"OEBPS/ch1.xhtml", buffer("<html><body>text</body></html>")}});
}

std::string encryption(std::initializer_list<std::string_view> algorithms) {
    std::string xml = R"xml(<?xml version="1.0"?><encryption xmlns="urn:oasis:names:tc:opendocument:xmlns:container" xmlns:enc="http://www.w3.org/2001/04/xmlenc#">)xml";
    for (const auto algorithm : algorithms)
        xml += "<enc:EncryptedData><enc:EncryptionMethod Algorithm=\"" + std::string(algorithm) +
               "\"/><enc:CipherData><enc:CipherReference URI=\"OEBPS/fonts/a.otf\"/></enc:CipherData></enc:EncryptedData>";
    return xml + "</encryption>";
}
}

// ---- Covers and metadata --------------------------------------------------------------------------------------
EVE_TEST(document_epub3_shows_the_cover_and_lists_the_metadata) {
    if (!available()) return;
    Epub book;
    book.metadata = R"xml(
<dc:identifier id="bookid">urn:isbn:9780156030472</dc:identifier>
<dc:title>To the Lighthouse</dc:title>
<dc:creator id="a1">Virginia Woolf</dc:creator>
<meta refines="#a1" property="role" scheme="marc:relators">aut</meta>
<dc:creator id="a2">Hermione Lee</dc:creator>
<meta refines="#a2" property="role" scheme="marc:relators">aui</meta>
<dc:language>en-GB</dc:language>
<dc:publisher>Hogarth Press</dc:publisher>
<dc:date>1927-05-05T00:00:00Z</dc:date>
<dc:subject>Fiction</dc:subject>
<dc:subject>Modernism</dc:subject>
<dc:description>&lt;p&gt;A novel of &lt;em&gt;memory&lt;/em&gt; &amp;amp; loss.&lt;/p&gt;</dc:description>
<meta property="belongs-to-collection" id="c1">Hogarth Modern Classics</meta>
<meta refines="#c1" property="collection-type">series</meta>
<meta refines="#c1" property="group-position">3</meta>
<meta property="dcterms:modified">2024-01-01T00:00:00Z</meta>
)xml";
    book.manifest = R"xml(
<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
<item id="ch1" href="text/ch%201.xhtml" media-type="application/xhtml+xml"/>
<item id="ch2" href="text/ch2.xhtml" media-type="application/xhtml+xml"/>
<item id="ch3" href="text/ch3.xhtml" media-type="application/xhtml+xml"/>
<item id="fig" href="images/figure.png" media-type="image/png"/>
<item id="cover" href="images/cover%20art.png" media-type="image/png" properties="cover-image"/>
)xml";
    book.spine = R"xml(<itemref idref="ch1"/><itemref idref="ch2"/><itemref idref="ch3"/>)xml";
    const Entries extra{{"OEBPS/images/figure.png", solidPng(50, 50, teal)},
                        {"OEBPS/images/cover art.png", solidPng(400, 600, crimson)}};
    for (const bool store : {false, true}) {
        auto d = opened(book, extra, store);
        CHECK(d.handler->name() == "BookDocumentHandler");
        CHECK(centreIs(d, crimson));   // the cover-image item, not the first picture in the manifest
        const auto p = take(d.handler->read_properties(d));
        CHECK(p.comment == L"To the Lighthouse \u2014 Virginia Woolf");
        CHECK(p.details.front().first == L"Title");
        CHECK(detail(p, L"Title") == L"To the Lighthouse");
        CHECK(detail(p, L"Author") == L"Virginia Woolf");   // the illustrator (aui) is not an author
        CHECK(detail(p, L"Series") == L"Hogarth Modern Classics #3");
        CHECK(detail(p, L"Publisher") == L"Hogarth Press");
        CHECK(detail(p, L"Published") == L"1927-05-05");
        CHECK(detail(p, L"Language") == L"en-GB");
        CHECK(detail(p, L"Chapters") == L"3");
        CHECK(detail(p, L"Format") == L"EPUB 3.0");
        CHECK(detail(p, L"Identifier") == L"urn:isbn:9780156030472");
        CHECK(detail(p, L"Subjects") == L"Fiction, Modernism");
        CHECK(detail(p, L"Description") == L"A novel of memory & loss.");
        CHECK(detail(p, L"Cover") == L"400 \u00d7 600");
        CHECK(!has(p, L"Note") && !has(p, L"Layout"));
        validate(take(d.handler->render_preview(d, 256)), 256);
    }
}
EVE_TEST(document_epub2_reads_the_meta_cover_and_calibre_series) {
    if (!available()) return;
    Epub book;
    book.version = "2.0";
    book.metadata = R"xml(
<dc:title>Dune</dc:title>
<dc:creator opf:role="aut" opf:file-as="Herbert, Frank">Frank Herbert</dc:creator>
<dc:creator opf:role="edt">Jane Editor</dc:creator>
<dc:date opf:event="modification">2020-02-02</dc:date>
<dc:date opf:event="publication">1965-08-01</dc:date>
<dc:language>en</dc:language>
<dc:identifier id="bookid" opf:scheme="ISBN">9780441172719</dc:identifier>
<meta name="calibre:series" content="Dune Chronicles"/>
<meta name="calibre:series_index" content="1.0"/>
<meta name="cover" content="cover-image"/>
)xml";
    book.manifest = R"xml(
<item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>
<item id="ch1" href="ch1.xhtml" media-type="application/xhtml+xml"/>
<item id="ch2" href="ch2.xhtml" media-type="application/xhtml+xml"/>
<item id="cover-image" href="Images/cover.jpg" media-type="image/jpeg"/>
)xml";
    book.spine = R"xml(<itemref idref="ch1"/><itemref idref="ch2"/>)xml";
    auto d = opened(book, {{"OEBPS/Images/cover.jpg", solidJpeg(300, 450, 200)}});
    CHECK(centreIs(d, gray200, 4));
    const auto p = take(d.handler->read_properties(d));
    CHECK(p.comment == L"Dune \u2014 Frank Herbert");
    CHECK(detail(p, L"Author") == L"Frank Herbert");   // the editor is left out
    CHECK(detail(p, L"Series") == L"Dune Chronicles #1");
    CHECK(detail(p, L"Published") == L"1965-08-01");   // the publication date, not the modification date
    CHECK(detail(p, L"Format") == L"EPUB 2.0");
    CHECK(detail(p, L"Identifier") == L"9780441172719");
    CHECK(detail(p, L"Chapters") == L"2");
    CHECK(detail(p, L"Cover") == L"300 \u00d7 450");

    book.metadata = R"xml(<dc:title>Only editors</dc:title><dc:creator opf:role="edt">Jane Editor</dc:creator>)xml";
    auto e = opened(book);
    CHECK(detail(take(e.handler->read_properties(e)), L"Author") == L"Jane Editor");   // better than no name at all
}
EVE_TEST(document_epub_finds_covers_through_the_guide_and_cover_pages) {
    if (!available()) return;
    const auto page = [](std::string_view body) {
        return buffer(R"xml(<?xml version="1.0" encoding="utf-8"?>
<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Cover</title></head><body>)xml" + std::string(body) + "</body></html>");
    };
    Epub book;
    book.version = "2.0";
    book.manifest = R"xml(<item id="decoy" href="images/decoy.png" media-type="image/png"/>
<item id="front" href="images/front.png" media-type="image/png"/>)xml";
    const Entries images{{"OEBPS/images/decoy.png", solidPng(64, 64, teal)}, {"OEBPS/images/front.png", solidPng(64, 96, crimson)}};
    const auto with = [&](Epub b, std::string_view xhtml) {
        Entries extra = images;
        extra.emplace_back("OEBPS/text/cover.xhtml", page(xhtml));
        return opened(b, std::move(extra));
    };

    // <guide><reference type="cover"> -> XHTML page -> <img> with a relative path that climbs out of the page's folder.
    Epub guided = book;
    guided.guide = R"xml(<guide><reference type="cover" title="Cover" href="text/cover.xhtml#top"/></guide>)xml";
    auto a = with(guided, R"xml(<div><img src="../images/front.png" alt="Cover"/></div>)xml");
    CHECK(centreIs(a, crimson));   // the decoy comes first in the manifest, the guide wins
    // The same through an SVG wrapper, the usual way of scaling a cover page.
    auto b = with(guided, R"xml(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" viewBox="0 0 64 96"><image width="64" height="96" xlink:href="../images/front.png"/></svg>)xml");
    CHECK(centreIs(b, crimson));
    // <meta name="cover"> that names an XHTML item instead of a picture.
    Epub named = book;
    named.metadata += R"xml(<meta name="cover" content="cover-page"/>)xml";
    named.manifest += R"xml(<item id="cover-page" href="text/cover.xhtml" media-type="application/xhtml+xml"/>)xml";
    auto c = with(named, R"xml(<p><img src="../images/front.png"/></p>)xml");
    CHECK(centreIs(c, crimson));
    // A cover page that shows no picture, or names one that does not exist, leaves the first picture of the manifest.
    auto e = with(guided, R"xml(<h1>Moby Dick</h1>)xml");
    CHECK(centreIs(e, teal));
    auto f = with(guided, R"xml(<img src="../images/missing.png"/>)xml");
    CHECK(centreIs(f, teal));
    // <meta name="cover"> whose id is not in the manifest.
    Epub dangling = book;
    dangling.metadata += R"xml(<meta name="cover" content="nowhere"/>)xml";
    auto g = with(dangling, R"xml(<p/>)xml");
    CHECK(centreIs(g, teal));
}
EVE_TEST(document_epub_falls_back_to_a_named_or_the_first_picture) {
    if (!available()) return;
    Epub book;
    book.manifest = R"xml(
<item id="t" href="ch1.xhtml" media-type="application/xhtml+xml"/>
<item id="logo" href="images/logo.svg" media-type="image/svg+xml"/>
<item id="i1" href="images/one.png" media-type="image/png"/>
<item id="i2" href="images/two.png" media-type="image/png"/>
)xml";
    Entries extra{{"OEBPS/images/logo.svg", buffer("<svg xmlns=\"http://www.w3.org/2000/svg\"/>")},
                  {"OEBPS/images/one.png", solidPng(64, 64, teal)}, {"OEBPS/images/two.png", solidPng(64, 64, crimson)}};
    auto first = opened(book, extra);
    CHECK(centreIs(first, teal));   // SVG is skipped, then the first picture in manifest order
    book.manifest += R"xml(<item id="book-cover-art" href="images/art.png" media-type="image/png"/>)xml";
    extra.emplace_back("OEBPS/images/art.png", solidPng(64, 64, amber));
    auto named = opened(book, extra);
    CHECK(centreIs(named, amber));   // an item called "cover" is preferred over the order of the manifest
    const auto p = take(named.handler->read_properties(named));
    CHECK(detail(p, L"Cover") == L"64 \u00d7 64");
}
EVE_TEST(document_epub_resolves_paths_safely) {
    if (!available()) return;
    const auto coverOf = [](const Epub& book, Entries extra) {
        auto d = opened(book, std::move(extra));
        return centreIs(d, crimson);
    };
    const auto manifestOf = [](std::string_view href) {
        return "<item id=\"c\" href=\"" + std::string(href) + "\" media-type=\"image/png\" properties=\"cover-image\"/>";
    };
    Epub book;
    book.manifest = manifestOf("Images/COVER.PNG");   // the folder and the file are in lower case in the archive
    CHECK(coverOf(book, {{"OEBPS/images/cover.png", solidPng(64, 64, crimson)}}));
    book.manifest = manifestOf("images/caf%C3%A9.png");   // UTF-8, percent-encoded
    CHECK(coverOf(book, {{"OEBPS/images/caf\xc3\xa9.png", solidPng(64, 64, crimson)}}));
    book.manifest = manifestOf("./images/../images/a%41.png");   // the archive holds the name literally, '%' included
    CHECK(coverOf(book, {{"OEBPS/images/a%41.png", solidPng(64, 64, crimson)}}));
    book.manifest = manifestOf("images/a%41.png");   // decoding wins when both exist
    CHECK(coverOf(book, {{"OEBPS/images/aA.png", solidPng(64, 64, crimson)}, {"OEBPS/images/a%41.png", solidPng(64, 64, teal)}}));

    // Hrefs that leave the package, or point at the network, are never followed; the next picture is used instead.
    Epub hostile;
    hostile.manifest = R"xml(
<item id="a" href="../../secret.png" media-type="image/png" properties="cover-image"/>
<item id="b" href="http://example.com/cover.png" media-type="image/png" properties="cover-image"/>
<item id="c" href="file:///C:/Windows/cover.png" media-type="image/png" properties="cover-image"/>
<item id="d" href="images/ok.png" media-type="image/png"/>
)xml";
    const Entries files{{"secret.png", solidPng(64, 64, crimson)}, {"OEBPS/secret.png", solidPng(64, 64, crimson)},
                        {"cover.png", solidPng(64, 64, crimson)}, {"OEBPS/images/ok.png", solidPng(64, 64, teal)}};
    auto nested = opened(hostile, files);
    CHECK(centreIs(nested, teal));
    hostile.path = "content.opf";   // an OPF at the top of the archive has even less room to climb
    hostile.manifest = R"xml(<item id="a" href="../secret.png" media-type="image/png" properties="cover-image"/>
<item id="d" href="images/ok.png" media-type="image/png"/>)xml";
    auto top = opened(hostile, {{"secret.png", solidPng(64, 64, crimson)}, {"images/ok.png", solidPng(64, 64, teal)}});
    CHECK(centreIs(top, teal));
    auto p = take(top.handler->read_properties(top));
    CHECK(detail(p, L"Title") == L"Moby Dick");
}
EVE_TEST(document_epub_without_a_cover_is_a_book_card) {
    if (!available()) return;
    Epub book;
    book.metadata = "<dc:title>Alpha</dc:title><dc:creator>A. Writer</dc:creator>";
    auto alpha = opened(book);
    const auto p = take(alpha.handler->read_properties(alpha));
    CHECK(p.comment == L"Alpha \u2014 A. Writer");
    CHECK(!has(p, L"Cover"));
    for (const UINT side : {16, 24, 32, 48, 64, 128, 256, 512}) validate(take(alpha.handler->render_thumbnail(alpha, side)), side);
    for (const UINT side : {96, 256, 512}) validate(take(alpha.handler->render_preview(alpha, side)), side);
    const auto art = take(alpha.handler->render_thumbnail(alpha, 256));
    CHECK(colors(art) > 6);   // a generated jacket, not a flat tile
    book.metadata = "<dc:title>Omega</dc:title><dc:creator>B. Writer</dc:creator>";
    auto omega = opened(book);
    CHECK(!sameBitmap(art, take(omega.handler->render_thumbnail(omega, 256))));   // the jacket carries the title

    Epub untitled;
    untitled.metadata = "<dc:language>fr</dc:language>";
    auto u = opened(untitled);
    CHECK(take(u.handler->read_properties(u)).comment == L"E-book");   // no title, no author: the kind of file
    validate(take(u.handler->render_thumbnail(u, 128)), 128);
}
EVE_TEST(document_epub_reports_fixed_layout_and_protection) {
    if (!available()) return;
    const auto noteOf = [](Entries extra) {
        auto d = opened(Epub{}, std::move(extra));
        return detail(take(d.handler->read_properties(d)), L"Note");
    };
    const std::string idpf = "http://www.idpf.org/2008/embedding", adobe = "http://ns.adobe.com/pdf/enc#RC",
                      aes = "http://www.w3.org/2001/04/xmlenc#aes128-cbc";
    CHECK(noteOf({}) == L"<missing>");
    CHECK(noteOf({{"META-INF/encryption.xml", buffer(encryption({idpf}))}}) == L"Embedded fonts are obfuscated");
    CHECK(noteOf({{"META-INF/encryption.xml", buffer(encryption({adobe, idpf}))}}) == L"Embedded fonts are obfuscated");
    CHECK(noteOf({{"META-INF/encryption.xml", buffer(encryption({idpf, aes}))}}) == L"DRM protected");   // one real cipher is enough
    CHECK(noteOf({{"META-INF/encryption.xml", buffer(encryption({}))}}) == L"DRM / font obfuscation");
    CHECK(noteOf({{"META-INF/encryption.xml", buffer("not xml at all")}}) == L"DRM / font obfuscation");
    CHECK(noteOf({{"META-INF/rights.xml", buffer("<rights/>")}}) == L"DRM protected");
    CHECK(noteOf({{"META-INF/sinf.xml", buffer("<sinf/>")}}) == L"DRM protected");

    const auto layoutOf = [](std::string_view meta) {
        Epub book;
        book.metadata += std::string(meta);
        auto d = opened(book);
        return detail(take(d.handler->read_properties(d)), L"Layout");
    };
    CHECK(layoutOf(R"xml(<meta property="rendition:layout">pre-paginated</meta>)xml") == L"Fixed");
    CHECK(layoutOf(R"xml(<meta name="fixed-layout" content="true"/>)xml") == L"Fixed");
    CHECK(layoutOf(R"xml(<meta property="rendition:layout">reflowable</meta>)xml") == L"<missing>");
    CHECK(layoutOf(R"xml(<meta name="fixed-layout" content="false"/>)xml") == L"<missing>");
}

// ---- Wrong or broken content ----------------------------------------------------------------------------------
EVE_TEST(document_epub_rejects_other_content) {
    if (!available()) return;
    for (const bool store : {false, true}) {
        // An explicit mimetype of another format is refused before anything else is read.
        CHECK(refused(".epub", packZipBytes({{"mimetype", buffer("application/vnd.oasis.opendocument.text")},
                                             {"content.xml", buffer("<x/>")}}, store)));
        CHECK(refused(".epub", packZipBytes({{"mimetype", buffer("application/x-krita")}}, store)));
    }
    CHECK(refused(".epub", buffer("plain text pretending to be a book")));
    CHECK(refused(".epub", buffer("PK\x03\x04 short")));
    // Without a mimetype the package itself has to prove that it is an e-book.
    CHECK(unusable(".epub", packZipBytes({{"readme.txt", buffer("hello")}, {"data.bin", buffer("world")}})));
    CHECK(unusable(".epub", packZipBytes({{"mimetype", buffer("application/epub+zip")}, {"notes.txt", buffer("no package")}}, true)));
    const Epub book;
    CHECK(unusable(".epub", packZipBytes({{"META-INF/container.xml", buffer(container("OEBPS/missing.opf"))}})));
    CHECK(unusable(".epub", packZipBytes({{"META-INF/container.xml", buffer(container(book.path))},
                                          {book.path, buffer("<html><body>not a package</body></html>")}})));
    CHECK(unusable(".epub", packZipBytes({{"META-INF/container.xml", buffer(container("../../escape.opf"))},
                                          {"escape.opf", buffer(opf(book))}})));

    // What real files need tolerance for: no mimetype at all, or no container.xml.
    auto noMime = openEnglish(".epub", packZipBytes({{"META-INF/container.xml", buffer(container(book.path))},
                                                     {book.path, buffer(opf(book))}}));
    CHECK(detail(take(noMime.handler->read_properties(noMime)), L"Title") == L"Moby Dick");
    auto noContainer = openEnglish(".epub", packZipBytes({{"mimetype", buffer("application/epub+zip")},
                                                          {"OEBPS/package.opf", buffer(opf(book))}}, true));
    CHECK(detail(take(noContainer.handler->read_properties(noContainer)), L"Author") == L"Herman Melville");
    auto padded = openEnglish(".epub", packZipBytes({{"mimetype", buffer("application/epub+zip\r\n")},
                                                     {"META-INF/container.xml", buffer(container(book.path))},
                                                     {book.path, buffer(opf(book))}}, true));
    CHECK(has(take(padded.handler->read_properties(padded)), L"Title"));
    // A container that cannot be parsed is not fatal when the package document is where e-books keep it.
    auto brokenContainer = openEnglish(".epub", packZipBytes({{"mimetype", buffer("application/epub+zip")},
                                                              {"META-INF/container.xml", Buffer(2 * MiB, std::byte{'<'})},
                                                              {book.path, buffer(opf(book))}}));
    CHECK(detail(take(brokenContainer.handler->read_properties(brokenContainer)), L"Title") == L"Moby Dick");
}
EVE_TEST(document_epub_limits_the_work_on_hostile_packages) {
    if (!available()) return;
    Epub book;
    book.manifest = R"xml(<item id="cover" href="images/cover.png" media-type="image/png" properties="cover-image"/>
<item id="two" href="images/ok.png" media-type="image/png"/>)xml";
    {
        // An entry that inflates to 20 MiB is never decoded; the next candidate is used.
        Entries bomb;
        bomb.emplace_back("OEBPS/images/cover.png", Buffer(20 * MiB, std::byte{0}));
        bomb.emplace_back("OEBPS/images/ok.png", solidPng(64, 64, teal));
        const auto file = epub(book, std::move(bomb));
        CHECK(file.size() < 200 * KiB);   // tiny on disk, huge once inflated
        auto d = openEnglish(".epub", file);
        CHECK(centreIs(d, teal));
    }
    {
        // Pictures that claim absurd sizes are skipped as well (16 MP is the ceiling).
        auto d = opened(book, {{"OEBPS/images/cover.png", fakePng(30000, 30000)}, {"OEBPS/images/ok.png", solidPng(64, 64, amber)}});
        CHECK(centreIs(d, amber));
        auto e = opened(book, {{"OEBPS/images/cover.png", fakePng(4097, 4096)}, {"OEBPS/images/ok.png", solidPng(64, 64, amber)}});
        CHECK(centreIs(e, amber));
    }
    {
        // Only a handful of pictures are tried, so a manifest full of broken images costs little.
        Epub many;
        many.manifest.clear();
        Entries extra;
        for (int i = 1; i <= 8; ++i) {
            many.manifest += std::format("<item id=\"i{0}\" href=\"images/{0}.png\" media-type=\"image/png\"/>", i);
            extra.emplace_back(std::format("OEBPS/images/{}.png", i), i == 8 ? solidPng(64, 64, teal) : buffer("not an image"));
        }
        auto d = opened(many, std::move(extra));
        const auto p = take(d.handler->read_properties(d));
        CHECK(!has(p, L"Cover") && detail(p, L"Title") == L"Moby Dick");
        validate(take(d.handler->render_thumbnail(d, 128)), 128);
    }
    {
        // A package document larger than the XML limit is not parsed at all.
        Epub huge;
        huge.metadata += "<!--" + std::string(9 * MiB, ' ') + "-->";
        const auto file = epub(huge);
        CHECK(file.size() < 200 * KiB);
        CHECK(unusable(".epub", file));
    }
    {
        // Fifteen thousand manifest items and spine entries are counted, not walked once per item.
        Epub big;
        big.manifest.clear();
        big.spine.clear();
        for (int i = 0; i < 15000; ++i) {
            big.manifest += std::format("<item id=\"p{0}\" href=\"p/{0}.xhtml\" media-type=\"application/xhtml+xml\"/>", i);
            big.spine += std::format("<itemref idref=\"p{}\"/>", i);
        }
        const auto start = cpuSeconds();
        auto d = opened(big);
        CHECK(detail(take(d.handler->read_properties(d)), L"Chapters") == L"15000");
        validate(take(d.handler->render_thumbnail(d, 128)), 128);
        CHECK(cpuSeconds() - start < 20.0);   // about 1.5 s here; a walk per item would take tens of seconds
    }
    {
        // Text that tries to break the layout: bidirectional overrides, control characters, enormous values.
        Epub rude;
        rude.metadata = "<dc:title>Re\xe2\x80\xae" "port\x01 &#x202e;</dc:title><dc:creator>" + std::string(5000, 'x') +
                        "</dc:creator><dc:description>" + std::string(20000, 'y') + "</dc:description>";
        auto d = opened(rude);
        const auto p = take(d.handler->read_properties(d));
        CHECK(detail(p, L"Title") == L"Report");
        CHECK(detail(p, L"Author").size() <= 161 && detail(p, L"Author").back() == L'\u2026');   // clipped, with an ellipsis
        CHECK(detail(p, L"Description").size() <= 301 && detail(p, L"Description").back() == L'\u2026');
        validate(take(d.handler->render_preview(d, 256)), 256);
    }
}
EVE_TEST(document_epub_reads_ranges_not_the_whole_file) {
    if (!available()) return;
    Epub book;
    book.manifest = R"xml(<item id="cover" href="images/cover.png" media-type="image/png" properties="cover-image"/>)xml";
    Entries extra;
    extra.emplace_back("OEBPS/images/cover.png", solidPng(128, 64, crimson));
    extra.emplace_back("OEBPS/big.bin", Buffer(24 * MiB, std::byte{7}));
    const auto stream = std::make_shared<CountingStream>(epub(book, std::move(extra), true));
    auto d = take(HandlerRegistry{}.open(".epub", stream));
    d.language = take(Language::parse("en"));
    CHECK(detail(take(d.handler->read_properties(d)), L"Title") == L"Moby Dick");
    CHECK(centreIs(d, crimson));
    CHECK(stream->requested < 2 * MiB);
    CHECK(stream->size() > 24 * MiB);
}
EVE_TEST(document_epub_survives_corrupt_archives) {
    if (!available()) return;
    const auto good = standardEpub();
    for (const size_t keep : {size_t(20), size_t(40), good.size() / 3, good.size() / 2, good.size() - 30, good.size() - 1}) {
        const Buffer cut(good.begin(), good.begin() + static_cast<ptrdiff_t>(keep));
        CHECK(refused(".epub", cut) || unusable(".epub", cut));
    }
    Buffer noDirectory = good;
    for (size_t i = noDirectory.size() - 22; i < noDirectory.size(); ++i) noDirectory[i] = std::byte{0};
    CHECK(unusable(".epub", noDirectory));
    // A central directory that points outside the file.
    Buffer lying = good;
    const std::string_view all(reinterpret_cast<const char*>(lying.data()), lying.size());
    put(lying, all.rfind("PK\x05\x06") + 16, 0x7fffff00);
    CHECK(unusable(".epub", lying));

    Epub book;
    Entries extra;
    for (int i = 0; i < 100'000; ++i) extra.emplace_back(std::format("OEBPS/f{}", i), Buffer{});
    CHECK(unusable(".epub", epub(book, std::move(extra), true)));   // more entries than any e-book has
}
EVE_TEST(document_epub_french_labels) {
    if (!available()) return;
    Epub book;
    book.metadata = R"xml(
<dc:identifier id="bookid">urn:isbn:1</dc:identifier><dc:title>Le Grand Meaulnes</dc:title>
<dc:creator>Alain-Fournier</dc:creator><dc:language>fr</dc:language><dc:publisher>Emile-Paul</dc:publisher>
<dc:date>1913-10-01</dc:date><dc:subject>Roman</dc:subject><dc:description>Un roman.</dc:description>
<meta property="belongs-to-collection" id="c1">Classiques</meta>
<meta refines="#c1" property="group-position">2</meta>)xml";
    book.manifest = R"xml(<item id="cover" href="c.png" media-type="image/png" properties="cover-image"/>)xml";
    auto d = openFrench(".epub", epub(book, {{"OEBPS/c.png", solidPng(64, 96, crimson)},
                                            {"META-INF/encryption.xml", buffer(encryption({"http://www.idpf.org/2008/embedding"}))}}));
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Titre") == L"Le Grand Meaulnes");
    CHECK(detail(p, L"Auteur") == L"Alain-Fournier");
    CHECK(detail(p, L"S\u00e9rie") == L"Classiques #2");
    CHECK(detail(p, L"\u00c9diteur") == L"Emile-Paul");
    CHECK(detail(p, L"Publication") == L"1913-10-01");
    CHECK(detail(p, L"Langue") == L"fr");
    CHECK(detail(p, L"Chapitres") == L"1");
    CHECK(detail(p, L"Identifiant") == L"urn:isbn:1");
    CHECK(detail(p, L"Sujets") == L"Roman");
    CHECK(detail(p, L"Couverture") == L"64 \u00d7 96");
    CHECK(detail(p, L"Remarque") == L"Polices int\u00e9gr\u00e9es obfusqu\u00e9es");
    CHECK(!has(p, L"Author") && !has(p, L"Publisher"));
    CHECK(centreIs(d, crimson));
    validate(take(d.handler->render_preview(d, 256)), 256);

    auto drm = openFrench(".epub", epub(Epub{}, {{"META-INF/rights.xml", buffer("<rights/>")}}));
    CHECK(detail(take(drm.handler->read_properties(drm)), L"Remarque") == L"Prot\u00e9g\u00e9 par DRM");
    auto plain = openFrench(".epub", epub(Epub{}));
    CHECK(take(plain.handler->read_properties(plain)).comment == L"Moby Dick \u2014 Herman Melville");
}
EVE_TEST(document_fuzz_epub) {
    if (!available()) return;
    fuzz(".epub", standardEpub());
    Epub book;
    book.version = "2.0";
    book.metadata += R"xml(<meta name="cover" content="cover-page"/>)xml";
    book.manifest = R"xml(<item id="cover-page" href="cover.xhtml" media-type="application/xhtml+xml"/>)xml";
    book.guide = R"xml(<guide><reference type="cover" href="cover.xhtml"/></guide>)xml";
    fuzz(".epub", epub(book, {{"OEBPS/cover.xhtml", buffer("<html><body><img src=\"c.jpg\"/></body></html>")},
                              {"OEBPS/c.jpg", solidJpeg(80, 120, 90)},
                              {"META-INF/encryption.xml", buffer(encryption({"http://www.idpf.org/2008/embedding"}))}}, true), 64, 11);
}

// ---- FB2 fixtures -----------------------------------------------------------------------------------------------
namespace {
void require(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}

std::string base64(const Buffer& data, size_t columns = 0) {
    static constexpr std::string_view table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < data.size(); i += 3) {
        const auto at = [&](size_t k) { return i + k < data.size() ? std::to_integer<uint32_t>(data[i + k]) : 0u; };
        const uint32_t v = at(0) << 16 | at(1) << 8 | at(2);
        out += table[v >> 18 & 63];
        out += table[v >> 12 & 63];
        out += i + 1 < data.size() ? table[v >> 6 & 63] : '=';
        out += i + 2 < data.size() ? table[v & 63] : '=';
    }
    if (!columns) return out;
    std::string wrapped;
    for (size_t i = 0; i < out.size(); i += columns) wrapped += out.substr(i, columns) + "\n";
    return wrapped;
}

// A file of `total` bytes made of `filler` with some parts placed in it; counts what is read from it.
struct SparseStream final : IByteStream {
    uint64_t total;
    char filler;
    std::vector<std::pair<uint64_t, Buffer>> parts;
    mutable uint64_t requested = 0;
    SparseStream(uint64_t size, char fill, std::vector<std::pair<uint64_t, Buffer>> placed)
        : total(size), filler(fill), parts(std::move(placed)) {}
    uint64_t size() const override { return total; }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (offset >= total) return Buffer{};
        length = static_cast<size_t>(std::min<uint64_t>(length, total - offset));
        requested += length;
        Buffer out(length, static_cast<std::byte>(filler));
        for (const auto& [at, data] : parts) {
            const uint64_t begin = std::max<uint64_t>(at, offset), end = std::min<uint64_t>(at + data.size(), offset + length);
            if (begin < end)
                std::copy_n(data.begin() + static_cast<ptrdiff_t>(begin - at), static_cast<size_t>(end - begin),
                            out.begin() + static_cast<ptrdiff_t>(begin - offset));
        }
        return out;
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};
Document openStream(const std::string& ext, std::shared_ptr<IByteStream> stream, const char* language = "en") {
    auto d = take(HandlerRegistry{}.open(ext, std::move(stream)));
    d.language = take(Language::parse(language));
    return d;
}
bool unusableStream(const std::string& ext, std::shared_ptr<IByteStream> stream) {
    auto d = HandlerRegistry{}.open(ext, std::move(stream));
    if (!d) return true;
    return !d->handler->read_properties(*d) && !d->handler->render_thumbnail(*d, 96) && !d->handler->render_preview(*d, 96);
}

struct Fb2 {
    std::string prolog = "<?xml version=\"1.0\" encoding=\"utf-8\"?>";
    std::string info = "<genre>sf</genre><author><first-name>Isaac</first-name><last-name>Asimov</last-name></author>"
                       "<book-title>Foundation</book-title><lang>en</lang>";
    std::string rest, body = "<body><section><p>Text.</p></section></body>", binaries;
};
std::string fb2Head(const Fb2& f) {
    return f.prolog + "\n<FictionBook xmlns=\"http://www.gribuser.ru/xml/fictionbook/2.0\" xmlns:l=\"http://www.w3.org/1999/xlink\">\n"
           "<description><title-info>" + f.info + "</title-info>" + f.rest + "</description>\n";
}
std::string fb2(const Fb2& f) { return fb2Head(f) + f.body + "\n" + f.binaries + "</FictionBook>\n"; }
// The binaries start exactly at `offset`, so that tests can place them on a read boundary.
std::string fb2At(const Fb2& f, size_t offset, std::string_view binaries) {
    const auto front = fb2Head(f) + "<body>";
    constexpr std::string_view back = "</body>\n";
    require(front.size() + back.size() <= offset, "offset too small");
    return front + std::string(offset - front.size() - back.size(), ' ') + std::string(back) + std::string(binaries) +
           std::string(3000, ' ') + "</FictionBook>\n";
}
std::string binary(std::string_view id, std::string_view type, const Buffer& data, size_t columns = 76) {
    return "<binary id=\"" + std::string(id) + "\" content-type=\"" + std::string(type) + "\">\n" + base64(data, columns) +
           "</binary>\n";
}
constexpr std::string_view coverpage = R"xml(<coverpage><image l:href="#cover.png"/></coverpage>)xml";
Document openedFb2(const Fb2& f) { return openEnglish(".fb2", buffer(fb2(f))); }
}

// ---- FB2 ------------------------------------------------------------------------------------------------------
EVE_TEST(document_fb2_shows_the_cover_and_lists_the_metadata) {
    if (!available()) return;
    Fb2 book;
    book.info = R"xml(
<genre>sf</genre><genre>adventure</genre>
<author><first-name>Isaac</first-name><middle-name>Yudovich</middle-name><last-name>Asimov</last-name></author>
<author><nickname>Paul French</nickname></author>
<book-title>Foundation</book-title>
<annotation><p>The fall of a <emphasis>galactic</emphasis> empire.</p><p>And the rise of a new one.</p></annotation>
<keywords>psychohistory, empire</keywords>
<date value="1951-06-01">June 1951</date>
<coverpage><image l:href="#cover.png"/></coverpage>
<lang>en</lang>
<translator><first-name>Jean</first-name><last-name>Dupont</last-name></translator>
<sequence name="Foundation" number="1"/>)xml";
    book.rest = R"xml(<document-info><author><nickname>scanner</nickname></author></document-info>
<publish-info><book-name>Foundation</book-name><publisher>Gnome Press</publisher><year>1950</year><isbn>978-0-553-29335-7</isbn></publish-info>)xml";
    book.binaries = binary("decoy.png", "image/png", solidPng(50, 50, teal)) + binary("cover.png", "image/png", solidPng(400, 600, crimson));
    auto d = openedFb2(book);
    CHECK(d.handler->name() == "BookDocumentHandler");
    CHECK(centreIs(d, crimson));   // the declared cover, not the first picture
    const auto p = take(d.handler->read_properties(d));
    CHECK(p.comment == L"Foundation \u2014 Isaac Yudovich Asimov, Paul French");
    CHECK(p.details.front().first == L"Title");
    CHECK(detail(p, L"Title") == L"Foundation");
    CHECK(detail(p, L"Author") == L"Isaac Yudovich Asimov, Paul French");   // not the scanner named in document-info
    CHECK(detail(p, L"Series") == L"Foundation #1");
    CHECK(detail(p, L"Translator") == L"Jean Dupont");
    CHECK(detail(p, L"Genre") == L"sf, adventure");
    CHECK(detail(p, L"Language") == L"en");
    CHECK(detail(p, L"Published") == L"1951-06-01");   // the exact date beats the year of the edition
    CHECK(detail(p, L"Publisher") == L"Gnome Press");
    CHECK(detail(p, L"Format") == L"FB2");
    CHECK(detail(p, L"Identifier") == L"978-0-553-29335-7");
    CHECK(detail(p, L"Keywords") == L"psychohistory, empire");
    CHECK(detail(p, L"Description") == L"The fall of a galactic empire. And the rise of a new one.");
    CHECK(detail(p, L"Cover") == L"400 \u00d7 600");
    validate(take(d.handler->render_preview(d, 256)), 256);

    book.info = "<book-title>Dated by the edition</book-title>";
    auto edition = openedFb2(book);
    CHECK(detail(take(edition.handler->read_properties(edition)), L"Published") == L"1950");
}
EVE_TEST(document_fb2_decodes_legacy_and_marked_encodings) {
    if (!available()) return;
    const auto titleOf = [](std::string_view prolog, std::string_view info, std::string_view bom = "") {
        Fb2 book;
        book.prolog = std::string(bom) + std::string(prolog);
        book.info = std::string(info);
        auto d = openedFb2(book);
        const auto p = take(d.handler->read_properties(d));
        return std::pair{detail(p, L"Title"), detail(p, L"Author")};
    };
    // "Война и мир" / "Лев Толстой" in three Cyrillic code pages.
    const auto cp1251 = titleOf("<?xml version=\"1.0\" encoding=\"windows-1251\"?>",
                                "<author><first-name>\xcb\xe5\xe2</first-name><last-name>\xd2\xee\xeb\xf1\xf2\xee\xe9</last-name></author>"
                                "<book-title>\xc2\xee\xe9\xed\xe0 \xe8 \xec\xe8\xf0</book-title>");
    CHECK(cp1251.first == L"\u0412\u043e\u0439\u043d\u0430 \u0438 \u043c\u0438\u0440");
    CHECK(cp1251.second == L"\u041b\u0435\u0432 \u0422\u043e\u043b\u0441\u0442\u043e\u0439");
    const auto koi8 = titleOf("<?xml version=\"1.0\" encoding=\"koi8-r\"?>",
                              "<book-title>\xf7\xcf\xca\xce\xc1 \xc9 \xcd\xc9\xd2</book-title>");
    CHECK(koi8.first == L"\u0412\u043e\u0439\u043d\u0430 \u0438 \u043c\u0438\u0440");
    const auto latin = titleOf("<?xml version=\"1.0\" encoding=\"iso-8859-1\"?>", "<book-title>Caf\xe9 Noir</book-title>");
    CHECK(latin.first == L"Caf\u00e9 Noir");
    // UTF-8 with a byte order mark, and without any XML declaration.
    const auto bom = titleOf("<?xml version=\"1.0\" encoding=\"utf-8\"?>", "<book-title>Caf\xc3\xa9 Noir</book-title>", "\xef\xbb\xbf");
    CHECK(bom.first == L"Caf\u00e9 Noir");
    const auto bare = titleOf("", "<book-title>Bare</book-title>");
    CHECK(bare.first == L"Bare");
    // Numeric and named references in the text.
    const auto refs = titleOf("<?xml version=\"1.0\"?>", "<book-title>Tom &amp; Jerry &#x2019;s &#1057;</book-title>");
    CHECK(refs.first == L"Tom & Jerry \u2019s \u0421");
}
EVE_TEST(document_fb2_finds_the_cover_among_many_binaries) {
    if (!available()) return;
    const auto notes = binary("notes", "application/octet-stream", Buffer(1000, std::byte{7}));
    const auto first = binary("a.jpg", "image/jpeg", solidJpeg(64, 64, 200));
    const auto cover = binary("cover.png", "image/png", solidPng(64, 96, crimson));
    const auto other = binary("z.png", "image/png", solidPng(64, 64, teal));
    Fb2 book;
    book.info += std::string(coverpage);
    book.binaries = notes + first + cover + other;
    auto found = openedFb2(book);
    CHECK(centreIs(found, crimson));
    CHECK(detail(take(found.handler->read_properties(found)), L"Cover") == L"64 \u00d7 96");

    // A cover id that names nothing falls back on the first picture; a declared cover that cannot be decoded does not.
    book.info = "<book-title>Lost cover</book-title><coverpage><image l:href=\"#nowhere\"/></coverpage>";
    auto lost = openedFb2(book);
    CHECK(centreIs(lost, gray200, 4));
    book.binaries = first + binary("cover.png", "image/png", buffer("this is not an image")) + other;
    book.info = "<book-title>Broken</book-title>" + std::string(coverpage);
    auto broken = openedFb2(book);
    CHECK(!has(take(broken.handler->read_properties(broken)), L"Cover"));
    CHECK(colors(take(broken.handler->render_thumbnail(broken, 256))) > 6);
    // Other spellings of the reference: a different namespace prefix and no leading '#'.
    book.binaries = cover;
    book.info = "<book-title>Prefix</book-title><coverpage><image xlink:href=\"#cover.png\"/></coverpage>";
    auto prefixed = openedFb2(book);
    CHECK(centreIs(prefixed, crimson));
    book.info = "<book-title>Plain</book-title><coverpage><image href=\"cover.png\"/></coverpage>";
    auto unmarked = openedFb2(book);
    CHECK(centreIs(unmarked, crimson));

    // Without <coverpage> pictures in the file are illustrations, not a cover.
    book.info = "<book-title>Illustrated</book-title>";
    book.binaries = cover + other;
    auto plain = openedFb2(book);
    const auto p = take(plain.handler->read_properties(plain));
    CHECK(!has(p, L"Cover"));
    CHECK(colors(take(plain.handler->render_thumbnail(plain, 256))) > 6);
}
EVE_TEST(document_fb2_without_a_usable_cover_is_a_book_card) {
    if (!available()) return;
    Fb2 book;
    book.info += std::string(coverpage);
    const auto check = [&](const std::string& binaries) {
        book.binaries = binaries;
        auto d = openedFb2(book);
        const auto p = take(d.handler->read_properties(d));
        require(!has(p, L"Cover") && p.comment == L"Foundation \u2014 Isaac Asimov", "properties of a card");
        for (const UINT side : {16, 48, 256}) validate(take(d.handler->render_thumbnail(d, side)), side);
        validate(take(d.handler->render_preview(d, 256)), 256);
        require(colors(take(d.handler->render_thumbnail(d, 256))) > 6, "a generated jacket");
    };
    check("");   // nothing at all
    check(binary("cover.png", "image/png", buffer("garbage")));
    check("<binary id=\"cover.png\" content-type=\"image/png\">!!!! not base64 !!!!</binary>");
    check("<binary id=\"cover.png\" content-type=\"image/png\"/>");   // an empty element
    check(binary("cover.png", "image/png", fakePng(30000, 30000)));   // over the 16 MP ceiling
    // A payload over the size limits is skipped even when it starts with a perfectly good picture.
    auto png = solidPng(64, 64, crimson);
    png.resize((png.size() + 2) / 3 * 3);   // whole base64 groups, so the 'A's that follow decode to zero bytes
    const auto padded = [&](size_t padding) {
        return "<binary id=\"cover.png\" content-type=\"image/png\">" + base64(png) + std::string(padding, 'A') + "</binary>";
    };
    book.binaries = padded(64 * KiB);
    auto withTrailer = openedFb2(book);
    CHECK(centreIs(withTrailer, crimson));   // trailing bytes alone do not spoil a picture
    check(padded(27 * MiB));
}
EVE_TEST(document_fb2_finds_binaries_across_read_boundaries) {
    if (!available()) return;
    Fb2 book;
    book.info += std::string(coverpage);
    const auto cover = binary("cover.png", "image/png", solidPng(64, 64, crimson));
    // The scan reads 4 MiB at a time; the opening tag sits before, across and after the seam.
    for (const int delta : {-1100, -1030, -300, -60, -30, -8, -1, 0, 1, 7, 100, 1030}) {
        const auto at = static_cast<size_t>(4 * static_cast<int64_t>(MiB) + delta);
        auto d = openEnglish(".fb2", buffer(fb2At(book, at, cover)));
        require(centreIs(d, crimson), "cover lost at the seam, delta " + std::to_string(delta));
    }
    // The same at the second seam, with a decoy that must not be chosen.
    const auto decoy = binary("decoy.png", "image/png", solidPng(64, 64, teal));
    for (const int delta : {-40, 0, 40}) {
        const auto at = static_cast<size_t>(8 * static_cast<int64_t>(MiB) + delta);
        auto d = openEnglish(".fb2", buffer(fb2At(book, at, decoy + cover)));
        require(centreIs(d, crimson), "cover lost at the second seam, delta " + std::to_string(delta));
    }
}
EVE_TEST(document_fb2_reads_large_files_in_ranges) {
    if (!available()) return;
    Fb2 book;
    book.info += std::string(coverpage);
    const auto head = buffer(fb2Head(book) + "<body>");
    const auto cover = buffer(binary("cover.png", "image/png", solidPng(64, 96, crimson)));
    // 40 MiB is more than can be held in memory; the cover sits 10 MiB in and nothing after it is read.
    auto stream = std::make_shared<SparseStream>(40 * MiB, ' ', std::vector<std::pair<uint64_t, Buffer>>{{0, head}, {10 * MiB, cover}});
    auto d = openStream(".fb2", stream);
    CHECK(detail(take(d.handler->read_properties(d)), L"Title") == L"Foundation");
    CHECK(centreIs(d, crimson));
    CHECK(stream->requested < 20 * MiB);

    // A cover right after the description costs one read, not the whole book.
    auto early = std::make_shared<SparseStream>(40 * MiB, ' ', std::vector<std::pair<uint64_t, Buffer>>{{0, head}, {70 * 1024, cover}});
    auto e = openStream(".fb2", early);
    CHECK(centreIs(e, crimson));
    CHECK(early->requested < 6 * MiB);

    // Above the handler's limit nothing is read beyond the prefix.
    auto huge = std::make_shared<SparseStream>(70 * MiB, ' ', std::vector<std::pair<uint64_t, Buffer>>{{0, head}, {10 * MiB, cover}});
    CHECK(unusableStream(".fb2", huge));
    CHECK(huge->requested < 2 * MiB);
}
EVE_TEST(document_fb2_limits_the_scan_of_binaries) {
    if (!available()) return;
    Fb2 book;
    book.info += std::string(coverpage);
    // Tens of thousands of tiny binaries in front of the cover: the scan gives up instead of parsing them all.
    std::string many;
    for (int i = 0; i < 30000; ++i) many += "<binary id=\"i" + std::to_string(i) + "\" content-type=\"text/plain\">AAAA</binary>";
    book.binaries = many + binary("cover.png", "image/png", solidPng(64, 64, crimson));
    auto d = openedFb2(book);
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Title") == L"Foundation");
    CHECK(!has(p, L"Cover"));   // the cover is past the last binary the scan looks at
    validate(take(d.handler->render_thumbnail(d, 128)), 128);
    // Tags that never close, or close too far away, are skipped cheaply.
    std::string tags = fb2Head(book);
    for (int i = 0; i < 200000; ++i) tags += "<binary id=\"x";
    const auto unclosed = buffer(tags);
    const auto start = cpuSeconds();
    auto u = openEnglish(".fb2", unclosed);
    CHECK(detail(take(u.handler->read_properties(u)), L"Title") == L"Foundation");
    validate(take(u.handler->render_thumbnail(u, 128)), 128);
    CHECK(cpuSeconds() - start < 10.0);   // a fraction of a second here; every tag scanning to the end of the file would take minutes
}
EVE_TEST(document_fb2_handles_long_descriptions_and_rejects_other_content) {
    if (!available()) return;
    // </description> beyond the first 64 KiB (a long revision history) is still found...
    Fb2 book;
    book.rest = "<document-info><history>" + std::string(200 * KiB, ' ') + "</history></document-info>";
    auto long_ = openedFb2(book);
    CHECK(detail(take(long_.handler->read_properties(long_)), L"Title") == L"Foundation");
    // ...but not beyond 4 MiB.
    book.rest = "<document-info><history>" + std::string(5 * MiB, ' ') + "</history></document-info>";
    CHECK(unusable(".fb2", buffer(fb2(book))));

    CHECK(refused(".fb2", buffer("Just a text file about a <FictionBook> in passing.")));
    CHECK(refused(".fb2", buffer("<?xml version=\"1.0\"?><html><body>Not a book</body></html>")));
    CHECK(refused(".fb2", packZip({{"a.txt", "hello"}})));
    // UTF-16 documents are not read.
    Buffer wide{std::byte{0xff}, std::byte{0xfe}};
    for (const wchar_t c : std::wstring(L"<?xml version=\"1.0\" encoding=\"utf-16\"?><FictionBook><description></description></FictionBook>")) {
        wide.push_back(static_cast<std::byte>(c));
        wide.push_back(std::byte{0});
    }
    CHECK(refused(".fb2", wide));
    // The right root without a description, or with an empty one, gives nothing to show.
    CHECK(unusable(".fb2", buffer("<?xml version=\"1.0\"?><FictionBook><body><p>x</p></body></FictionBook>")));
    CHECK(unusable(".fb2", buffer("<?xml version=\"1.0\"?><FictionBook><description></description></FictionBook>")));
    CHECK(unusable(".fb2", buffer("<FictionBook><description><title-info>")));

    // An untitled, anonymous book is described by its kind.
    book.rest.clear();
    book.info = "<lang>la</lang>";
    auto bare = openedFb2(book);
    CHECK(take(bare.handler->read_properties(bare)).comment == L"E-book");
    validate(take(bare.handler->render_thumbnail(bare, 128)), 128);
}
EVE_TEST(document_fb2_french_labels) {
    if (!available()) return;
    Fb2 book;
    book.info = R"xml(<genre>roman</genre><author><first-name>Alain</first-name><last-name>Fournier</last-name></author>
<book-title>Le Grand Meaulnes</book-title><annotation><p>Un roman.</p></annotation><keywords>adolescence</keywords>
<date value="1913-10-01"/><coverpage><image l:href="#cover.png"/></coverpage><lang>fr</lang>
<translator><nickname>Anonyme</nickname></translator><sequence name="Classiques" number="2"/>)xml";
    book.rest = "<publish-info><publisher>Emile-Paul</publisher><isbn>1234</isbn></publish-info>";
    book.binaries = binary("cover.png", "image/png", solidPng(64, 96, crimson));
    auto d = openFrench(".fb2", buffer(fb2(book)));
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Titre") == L"Le Grand Meaulnes");
    CHECK(detail(p, L"Auteur") == L"Alain Fournier");
    CHECK(detail(p, L"S\u00e9rie") == L"Classiques #2");
    CHECK(detail(p, L"Traducteur") == L"Anonyme");
    CHECK(detail(p, L"Langue") == L"fr");
    CHECK(detail(p, L"Publication") == L"1913-10-01");
    CHECK(detail(p, L"\u00c9diteur") == L"Emile-Paul");
    CHECK(detail(p, L"Identifiant") == L"1234");
    CHECK(detail(p, L"Mots-cl\u00e9s") == L"adolescence");
    CHECK(detail(p, L"Couverture") == L"64 \u00d7 96");
    CHECK(detail(p, L"Genre") == L"roman" && detail(p, L"Format") == L"FB2");
    CHECK(!has(p, L"Author") && !has(p, L"Publisher") && !has(p, L"Cover"));
    CHECK(centreIs(d, crimson));
    validate(take(d.handler->render_preview(d, 256)), 256);
}
EVE_TEST(document_fuzz_fb2) {
    if (!available()) return;
    Fb2 book;
    book.info += std::string(coverpage);
    book.binaries = binary("cover.png", "image/png", solidPng(48, 64, crimson));
    fuzz(".fb2", buffer(fb2(book)), 64, 5);
    book.prolog = "<?xml version=\"1.0\" encoding=\"windows-1251\"?>";
    fuzz(".fb2", buffer(fb2(book)), 48, 9);
}

// ---- MOBI fixtures ----------------------------------------------------------------------------------------------
namespace {
constexpr UINT gray60 = 0x3c3c3c, lime = 0x00ff00;
constexpr uint32_t noImage = 0xFFFFFFFF;

// A PalmDB file: the record list, then record 0 (PalmDOC header, MOBI header, EXTH block, full name) and the others.
struct Mobi {
    std::string name = "Moby_Dick", type = "BOOKMOBI", fullName = "Moby Dick";
    uint32_t compression = 2, textLength = 5000, textRecords = 1, encryption = 0, version = 6, encoding = 65001,
             locale = 9, firstImage = 2, headerLength = 232;
    bool mobiHeader = true;
    std::vector<std::pair<uint32_t, Buffer>> exth;
    std::vector<Buffer> records;   // after record 0: the text records, then the pictures
};

Buffer filler(size_t size = 300) { return Buffer(size, std::byte{'t'}); }
Buffer be32(uint32_t value) {
    Buffer b(4);
    putBE(b, 0, value);
    return b;
}
std::pair<uint32_t, Buffer> textRecord(uint32_t type, std::string_view text) { return {type, buffer(text)}; }
std::pair<uint32_t, Buffer> numberRecord(uint32_t type, uint32_t value) { return {type, be32(value)}; }

Buffer exthBlock(const std::vector<std::pair<uint32_t, Buffer>>& items) {
    Buffer block(12);
    std::memcpy(block.data(), "EXTH", 4);
    putBE(block, 8, items.size());
    for (const auto& [type, data] : items) {
        Buffer item(8 + data.size());
        putBE(item, 0, type);
        putBE(item, 4, item.size());
        std::copy(data.begin(), data.end(), item.begin() + 8);
        block.insert(block.end(), item.begin(), item.end());
    }
    block.resize((block.size() + 3) / 4 * 4);
    putBE(block, 4, block.size());
    return block;
}

Buffer mobiRecord0(const Mobi& m) {
    Buffer r(16);
    putBE(r, 0, m.compression, 2);
    putBE(r, 4, m.textLength);
    putBE(r, 8, m.textRecords, 2);
    putBE(r, 10, 4096, 2);
    putBE(r, 12, m.encryption, 2);
    if (!m.mobiHeader) return r;
    const size_t end = 16 + m.headerLength;
    r.resize(end);
    std::memcpy(r.data() + 16, "MOBI", 4);
    putBE(r, 20, m.headerLength);
    const auto field = [&](size_t at, uint32_t value) {
        if (at + 4 <= end) putBE(r, at, value);
    };
    field(0x1C, m.encoding);
    field(0x24, m.version);
    field(0x5C, m.locale);
    field(0x6C, m.firstImage);
    field(0x80, m.exth.empty() ? 0 : 0x40);
    if (!m.exth.empty()) {
        const auto block = exthBlock(m.exth);
        r.insert(r.end(), block.begin(), block.end());
    }
    field(0x54, static_cast<uint32_t>(r.size()));
    field(0x58, static_cast<uint32_t>(m.fullName.size()));
    const auto name = buffer(m.fullName);
    r.insert(r.end(), name.begin(), name.end());
    return r;
}

Buffer mobiFile(const Mobi& m) {
    std::vector<Buffer> all{mobiRecord0(m)};
    all.insert(all.end(), m.records.begin(), m.records.end());
    const size_t body = 78 + all.size() * 8 + 2;
    Buffer file(body);
    std::memcpy(file.data(), m.name.data(), std::min<size_t>(m.name.size(), 31));
    std::memcpy(file.data() + 60, m.type.data(), std::min<size_t>(m.type.size(), 8));
    putBE(file, 76, all.size(), 2);
    size_t at = body;
    for (size_t i = 0; i < all.size(); ++i) {
        putBE(file, 78 + i * 8, at);
        putBE(file, 82 + i * 8, i * 2);
        at += all[i].size();
    }
    for (const auto& record : all) file.insert(file.end(), record.begin(), record.end());
    return file;
}
Properties readMobi(const Mobi& m, const char* ext = ".mobi") {
    auto d = openEnglish(ext, mobiFile(m));
    return take(d.handler->read_properties(d));
}

// One red pixel.
Buffer tinyGif() {
    static constexpr unsigned char gif[]{0x47, 0x49, 0x46, 0x38, 0x39, 0x61, 0x01, 0x00, 0x01, 0x00, 0x80, 0x00, 0x00, 0xff,
                                         0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0xf9, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2c,
                                         0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x02, 0x02, 0x44, 0x01, 0x00, 0x3b};
    const auto* first = reinterpret_cast<const std::byte*>(gif);
    return Buffer(first, first + sizeof gif);
}

// A MOBI 6 half followed by a KF8 half, as Kindle stores a combined .mobi/.azw: a BOUNDARY record and a second header.
// Record 304 is a decoy picture, record 305 the cover the KF8 header points at.
Buffer combinedMobi(bool relativeImages, bool viaBoundary, bool announced = true) {
    Mobi kf8;
    kf8.version = 8;
    kf8.fullName = "Moby Dick KF8";
    kf8.firstImage = relativeImages ? 2 : 304;   // counted from the KF8 header or from the start of the file
    kf8.exth = {numberRecord(201, 1)};
    Mobi joint;
    joint.textRecords = 300;
    joint.firstImage = noImage;
    joint.exth = {textRecord(100, "Herman Melville")};
    if (announced) joint.exth.push_back(numberRecord(121, viaBoundary ? 301 : 302));
    for (int i = 0; i < 300; ++i) joint.records.push_back(filler(20));
    joint.records.push_back(buffer("BOUNDARY"));
    joint.records.push_back(mobiRecord0(kf8));
    joint.records.push_back(filler(20));
    joint.records.push_back(solidJpeg(120, 180, 60));
    joint.records.push_back(solidJpeg(120, 180, 200));
    return mobiFile(joint);
}
}

// ---- MOBI, PRC, AZW ---------------------------------------------------------------------------------------------
EVE_TEST(document_mobi_shows_the_cover_and_lists_the_metadata) {
    if (!available()) return;
    Mobi book;
    book.exth = {textRecord(100, "Herman Melville"), textRecord(101, "Harper & Brothers"),
                 textRecord(103, "<p>A whale of a <b>tale</b>.</p>"), textRecord(104, "9781503280786"),
                 textRecord(105, "Fiction"), textRecord(106, "1851-10-18T00:00:00+00:00"), textRecord(113, "B000FC1LJ2"),
                 textRecord(503, "Moby-Dick; or, The Whale"), textRecord(524, "en-US"), numberRecord(201, 0),
                 numberRecord(202, 1)};
    book.records = {filler(), solidJpeg(120, 180, 200), solidJpeg(60, 90, 60)};
    const auto file = mobiFile(book);
    auto d = openEnglish(".mobi", file);
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Title") == L"Moby-Dick; or, The Whale");
    CHECK(detail(p, L"Author") == L"Herman Melville");
    CHECK(detail(p, L"Publisher") == L"Harper & Brothers");
    CHECK(detail(p, L"Published") == L"1851-10-18");
    CHECK(detail(p, L"Language") == L"en-US");
    CHECK(detail(p, L"Format") == L"MOBI 6");
    CHECK(detail(p, L"Identifier") == L"B000FC1LJ2");
    CHECK(detail(p, L"Subjects") == L"Fiction");
    CHECK(detail(p, L"Description") == L"A whale of a tale.");
    CHECK(detail(p, L"Cover") == L"120 \u00d7 180");
    CHECK(!has(p, L"Note"));
    CHECK(p.comment == L"Moby-Dick; or, The Whale \u2014 Herman Melville");
    CHECK(centreIs(d, gray200, 4));   // the cover record, not the thumbnail record
    validate(take(d.handler->render_preview(d, 256)), 256);
    // The same container is shared by every extension of the family.
    for (const char* ext : {".azw", ".azw3", ".prc"}) {
        auto same = openEnglish(ext, file);
        require(detail(take(same.handler->read_properties(same)), L"Cover") == L"120 \u00d7 180" && centreIs(same, gray200, 4), ext);
    }
}
EVE_TEST(document_mobi_picks_the_title_the_encoding_and_the_identifier) {
    if (!available()) return;
    Mobi book;
    book.records = {filler()};
    // Title: the updated title (EXTH 503), else the full name, else the name of the PalmDB.
    book.fullName = "Le Petit Prince";
    CHECK(detail(readMobi(book), L"Title") == L"Le Petit Prince");
    book.exth = {textRecord(503, "Updated Title")};
    CHECK(detail(readMobi(book), L"Title") == L"Updated Title");
    book.exth.clear();
    book.fullName = "  ";
    CHECK(detail(readMobi(book), L"Title") == L"Moby_Dick");
    book.fullName.clear();
    book.name = "Caf\xe9_Noir";
    CHECK(detail(readMobi(book), L"Title") == L"Caf\u00e9_Noir");

    // Text is in the encoding the header names.
    book.name = "x";
    book.encoding = 1252;
    book.fullName = "Caf\xe9 \x93Noir\x94";
    book.exth = {textRecord(100, "Ren\xe9 Goscinny")};
    const auto latin = readMobi(book);
    CHECK(detail(latin, L"Title") == L"Caf\u00e9 \u201cNoir\u201d");
    CHECK(detail(latin, L"Author") == L"Ren\u00e9 Goscinny");
    book.encoding = 65001;
    book.fullName = "Caf\xc3\xa9 \xe2\x80\x9cNoir\xe2\x80\x9d";
    book.exth = {textRecord(100, "Ren\xc3\xa9 Goscinny")};
    const auto utf8 = readMobi(book);
    CHECK(detail(utf8, L"Title") == L"Caf\u00e9 \u201cNoir\u201d");
    CHECK(detail(utf8, L"Author") == L"Ren\u00e9 Goscinny");

    // Several authors are joined; the ASIN is the identifier, then the alternative ASIN, then the ISBN.
    book.exth = {textRecord(100, "Herman Melville"), textRecord(100, "Jules Verne")};
    CHECK(detail(readMobi(book), L"Author") == L"Herman Melville, Jules Verne");
    book.exth = {textRecord(104, "9781503280786")};
    CHECK(detail(readMobi(book), L"Identifier") == L"9781503280786");
    book.exth = {textRecord(104, "9781503280786"), textRecord(504, "ASIN-504")};
    CHECK(detail(readMobi(book), L"Identifier") == L"ASIN-504");
    book.exth = {textRecord(104, "9781503280786"), textRecord(504, "ASIN-504"), textRecord(113, "B000FC1LJ2")};
    CHECK(detail(readMobi(book), L"Identifier") == L"B000FC1LJ2");

    // Language: the tag of EXTH 524, else the locale of the header.
    book.exth.clear();
    book.locale = 12;
    CHECK(detail(readMobi(book), L"Language") == L"fr");
    book.locale = 0x0409;
    CHECK(detail(readMobi(book), L"Language") == L"en");
    book.locale = 0x7f;
    CHECK(!has(readMobi(book), L"Language"));
    book.exth = {textRecord(524, "de-AT")};
    CHECK(detail(readMobi(book), L"Language") == L"de-AT");

    book.exth = {textRecord(103, std::string(5000, 'y')), textRecord(101, std::string(5000, 'z'))};
    const auto long_ = readMobi(book);
    CHECK(detail(long_, L"Description").size() <= 301 && detail(long_, L"Description").back() == L'\u2026');
    CHECK(detail(long_, L"Publisher").size() <= 121);
}
EVE_TEST(document_mobi_finds_the_cover_in_its_usual_places) {
    if (!available()) return;
    const auto cover = solidJpeg(120, 180, 200), other = solidJpeg(60, 90, 60);
    const auto centre = [](const Mobi& m, UINT rgb, int tolerance = 4) {
        auto d = openEnglish(".mobi", mobiFile(m));
        return centreIs(d, rgb, tolerance);
    };
    Mobi book;
    // The thumbnail record (EXTH 202) is the second choice: the scan alone would have picked the first picture.
    book.exth = {numberRecord(202, 1)};
    book.records = {filler(), other, cover};
    CHECK(centre(book, gray200));
    // The cover offset (EXTH 201) wins over the thumbnail, whatever their order.
    book.exth = {numberRecord(202, 0), numberRecord(201, 1)};
    CHECK(centre(book, gray200));
    // No offsets: the first picture from the first image record on, skipping what is not a picture.
    book.exth.clear();
    book.records = {filler(), filler(40), cover, other};
    CHECK(centre(book, gray200));
    // A picture behind a small wrapper header is found by its signature.
    book.records = {filler(), join({buffer(std::string(12, '#')), cover})};
    CHECK(centre(book, gray200));
    // PNG and GIF pictures work as well.
    book.records = {filler(), solidPng(64, 96, crimson)};
    CHECK(centre(book, crimson, 0));
    book.records = {filler(), tinyGif()};
    CHECK(detail(readMobi(book), L"Cover") == L"1 \u00d7 1");

    // An offset that leads to something else than a picture, or outside of the file, moves on to the next candidate.
    book.exth = {numberRecord(201, 0), numberRecord(202, 2)};
    book.records = {filler(), filler(60), other, cover};
    CHECK(centre(book, gray200));
    book.records = {filler(), cover};
    for (const uint32_t offset : {5000u, 0x7fffffffu, 0xffffffffu}) {
        book.exth = {numberRecord(201, offset)};
        require(centre(book, gray200), "offset " + std::to_string(offset));
    }
    // Without the first-image field the scan starts after the text records.
    book.exth.clear();
    book.firstImage = noImage;
    CHECK(centre(book, gray200));
}
EVE_TEST(document_mobi_reports_protection_and_the_format_version) {
    if (!available()) return;
    Mobi book;
    book.exth = {numberRecord(201, 0)};
    book.records = {filler(), solidJpeg(120, 180, 200)};
    CHECK(!has(readMobi(book), L"Note"));
    for (const uint32_t scheme : {1u, 2u}) {
        book.encryption = scheme;
        const auto p = readMobi(book);
        require(detail(p, L"Note") == L"DRM protected", "encryption " + std::to_string(scheme));
        require(has(p, L"Cover"), "the picture records are not encrypted");
    }
    book.encryption = 0;
    const std::pair<uint32_t, std::wstring_view> versions[]{{0, L"MOBI"}, {6, L"MOBI 6"}, {7, L"MOBI 7"}, {8, L"KF8"}};
    for (const auto& [version, expected] : versions) {
        book.version = version;
        require(detail(readMobi(book), L"Format") == expected, "version " + std::to_string(version));
    }
    book.mobiHeader = false;
    CHECK(detail(readMobi(book), L"Format") == L"PalmDOC");
}
EVE_TEST(document_palmdoc_books_are_cards_without_a_cover) {
    if (!available()) return;
    Mobi book;
    book.type = "TEXtREAd";
    book.mobiHeader = false;
    book.name = "War_and_Peace";
    book.textLength = 3200000;
    book.records = {filler(), solidPng(120, 180, lime)};
    auto d = openEnglish(".prc", mobiFile(book));
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Title") == L"War_and_Peace");
    CHECK(detail(p, L"Format") == L"PalmDOC");
    CHECK(detail(p, L"Characters") == L"3200000");
    CHECK(!has(p, L"Cover") && !has(p, L"Author") && !has(p, L"Publisher") && !has(p, L"Note"));
    CHECK(p.comment == L"War_and_Peace");
    CHECK(!centreIs(d, lime));   // a picture in a PalmDOC file is not a cover
    CHECK(colors(take(d.handler->render_thumbnail(d, 128))) > 6);
    validate(take(d.handler->render_preview(d, 256)), 256);
    // A BOOKMOBI file without a MOBI header is the same thing.
    book.type = "BOOKMOBI";
    auto plain = openEnglish(".mobi", mobiFile(book));
    CHECK(detail(take(plain.handler->read_properties(plain)), L"Format") == L"PalmDOC");
    CHECK(!centreIs(plain, lime));
    // The PalmDB name is cut at the first NUL and read as Windows-1252.
    book.name = std::string("Caf\xe9\0junk", 9);
    CHECK(detail(readMobi(book, ".prc"), L"Title") == L"Caf\u00e9");
}
EVE_TEST(document_mobi_reads_the_kf8_half_of_a_combined_file) {
    if (!available()) return;
    // The pointer in EXTH 121 names the KF8 header or the BOUNDARY record before it; the picture indices count from the
    // start of the file or from the KF8 header.
    for (const bool relative : {false, true})
        for (const bool viaBoundary : {false, true}) {
            auto d = openEnglish(".azw", combinedMobi(relative, viaBoundary));
            const std::string what = std::string(relative ? "relative" : "absolute") + (viaBoundary ? " via BOUNDARY" : "");
            require(centreIs(d, gray200, 4), what);
            const auto p = take(d.handler->read_properties(d));
            require(detail(p, L"Author") == L"Herman Melville" && detail(p, L"Title") == L"Moby Dick", what);
        }
    // Without the pointer only the scan is left and it finds the first picture, the decoy.
    auto plain = openEnglish(".azw", combinedMobi(false, false, false));
    CHECK(centreIs(plain, gray60, 4));

    // A standalone KF8 file (.azw3).
    Mobi kf8;
    kf8.version = 8;
    kf8.exth = {textRecord(100, "A. Author"), numberRecord(201, 1)};
    kf8.records = {filler(), solidJpeg(60, 90, 60), solidJpeg(120, 180, 200)};
    auto d = openEnglish(".azw3", mobiFile(kf8));
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Format") == L"KF8");
    CHECK(centreIs(d, gray200, 4));
}
EVE_TEST(document_mobi_limits_the_work_on_hostile_files) {
    if (!available()) return;
    const auto cover = solidJpeg(120, 180, 200);
    const auto broken = buffer("\xff\xd8\xff\xe0 this is not a picture, only the first bytes of one");
    const auto covered = [](const Mobi& m) { return has(readMobi(m), L"Cover"); };
    Mobi book;
    book.exth = {numberRecord(201, 0)};
    // Four decoding attempts at most: a valid picture behind four broken ones is not looked for.
    book.records = {filler()};
    for (int i = 0; i < 3; ++i) book.records.push_back(broken);
    book.records.push_back(cover);
    CHECK(covered(book));
    book.records.insert(book.records.begin() + 1, broken);
    CHECK(!covered(book));
    CHECK(detail(readMobi(book), L"Title") == L"Moby Dick");   // the card is still there

    // The scan looks at 256 records from the first image on.
    Mobi scanned;
    scanned.records = {filler()};
    for (int i = 0; i < 255; ++i) scanned.records.push_back(filler(20));
    scanned.records.push_back(cover);
    CHECK(covered(scanned));
    scanned.records.insert(scanned.records.end() - 1, filler(20));
    CHECK(!covered(scanned));

    // Absurd header values lead nowhere and cost nothing.
    Mobi absurd;
    absurd.textRecords = 65535;
    absurd.firstImage = noImage;
    absurd.records = {filler(), cover};
    CHECK(!covered(absurd));
    absurd.firstImage = 0x7fffffff;
    absurd.exth = {numberRecord(201, 0x7fffffff), numberRecord(202, 0xffffffff)};
    CHECK(!covered(absurd));
    CHECK(detail(readMobi(absurd), L"Title") == L"Moby Dick");

    // A picture record above the decoder's limit is skipped without being read.
    Mobi huge;
    huge.exth = {numberRecord(201, 0)};
    const auto magic = buffer("\xff\xd8\xff\xe0 the first bytes only");
    huge.records = {filler(), magic};
    const auto head = mobiFile(huge);
    auto stream = std::make_shared<SparseStream>(head.size() - magic.size() + 17 * MiB, '\0',
                                                 std::vector<std::pair<uint64_t, Buffer>>{{0, head}});
    auto d = openStream(".mobi", stream);
    const auto p = take(d.handler->read_properties(d));
    CHECK(!has(p, L"Cover") && detail(p, L"Title") == L"Moby Dick");
    validate(take(d.handler->render_thumbnail(d, 128)), 128);
    CHECK(stream->requested < MiB);
}
EVE_TEST(document_mobi_rejects_other_content_and_broken_files) {
    if (!available()) return;
    Mobi book;
    book.exth = {numberRecord(201, 0), textRecord(100, "A. Author")};
    book.records = {filler(), solidJpeg(120, 180, 200)};
    const auto good = mobiFile(book);
    auto ok = openEnglish(".mobi", good);
    CHECK(detail(take(ok.handler->read_properties(ok)), L"Author") == L"A. Author");

    // Other Palm databases, other files and truncated headers are none of our business.
    Mobi contacts = book;
    contacts.type = "DataAddr";
    CHECK(refused(".mobi", mobiFile(contacts)));
    auto empty = good;
    putBE(empty, 76, 0, 2);
    CHECK(refused(".mobi", empty));
    CHECK(refused(".mobi", Buffer(good.begin(), good.begin() + 77)));
    CHECK(refused(".mobi", buffer("Just some text, not a book.")));
    CHECK(refused(".azw3", solidPng(8, 8, crimson)));
    CHECK(refused(".mobi", packZip({{"a.txt", "hello"}})));

    // The record list points outside of the file, or runs backwards.
    auto past = good;
    putBE(past, 78, past.size() + 1000);
    CHECK(unusable(".mobi", past));
    auto backwards = good;
    putBE(backwards, 86, 100);
    CHECK(unusable(".mobi", backwards));
    auto listed = good;
    putBE(listed, 76, 60000, 2);   // more records than the file has room for
    CHECK(unusable(".mobi", listed));

    // A download cut off inside the first record still shows what the header and the EXTH block hold.
    auto cutOff = openEnglish(".mobi", Buffer(good.begin(), good.begin() + number(good, 86, 4) - 3));
    CHECK(detail(take(cutOff.handler->read_properties(cutOff)), L"Author") == L"A. Author");

    // A record 0 bigger than the reader accepts.
    Mobi heavy = book;
    heavy.exth.push_back(textRecord(103, std::string(2 * MiB, 'x')));
    CHECK(unusable(".mobi", mobiFile(heavy)));

    // EXTH records that lie about their size or their number: what cannot be trusted is dropped, the rest is shown.
    const size_t rec0 = number(good, 78, 4), exthAt = rec0 + 16 + 232;
    auto sized = good;
    putBE(sized, exthAt + 12 + 4, 0xFFFFFFFF);
    auto d = openEnglish(".mobi", sized);
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Title") == L"Moby Dick" && !has(p, L"Author"));
    CHECK(centreIs(d, gray200, 4));   // the scan still finds the picture
    auto counted = good;
    putBE(counted, exthAt + 8, 0xFFFFFFFF);
    auto many = openEnglish(".mobi", counted);
    CHECK(detail(take(many.handler->read_properties(many)), L"Author") == L"A. Author");

    // Truncated anywhere, the file is refused, unusable or shown, never a crash.
    for (size_t cut = 1; cut < good.size(); cut += 53) {
        auto stream = IByteStream::fromMemory(Buffer(good.begin(), good.begin() + static_cast<ptrdiff_t>(cut)));
        if (!stream) continue;
        auto cropped = HandlerRegistry{}.open(".mobi", *stream);
        if (!cropped) continue;
        (void)cropped->handler->read_properties(*cropped);
        if (auto thumbnail = cropped->handler->render_thumbnail(*cropped, 96)) validate(*thumbnail, 96);
        if (auto preview = cropped->handler->render_preview(*cropped, 96)) validate(*preview, 96);
    }
}
EVE_TEST(document_mobi_reads_records_not_the_whole_file) {
    if (!available()) return;
    Mobi book;
    book.exth = {numberRecord(201, 0), textRecord(100, "A. Author")};
    book.records.push_back(Buffer(24 * MiB, std::byte{'t'}));
    book.records.push_back(solidJpeg(120, 180, 200));
    auto stream = std::make_shared<CountingStream>(mobiFile(book));
    auto d = openStream(".azw3", stream);
    CHECK(detail(take(d.handler->read_properties(d)), L"Cover") == L"120 \u00d7 180");
    CHECK(centreIs(d, gray200, 4));
    CHECK(stream->requested < 2 * MiB);
}
EVE_TEST(document_mobi_french_labels) {
    if (!available()) return;
    Mobi book;
    book.encryption = 2;
    book.fullName = "Vingt mille lieues sous les mers";
    book.exth = {textRecord(100, "Jules Verne"), textRecord(101, "Hetzel"), textRecord(103, "Un voyage."),
                 textRecord(104, "978-2"), textRecord(105, "Aventure"), textRecord(106, "1870-06-20"),
                 textRecord(524, "fr"), numberRecord(201, 0)};
    book.records = {filler(), solidJpeg(120, 180, 200)};
    auto d = openFrench(".azw3", mobiFile(book));
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Titre") == L"Vingt mille lieues sous les mers");
    CHECK(detail(p, L"Auteur") == L"Jules Verne");
    CHECK(detail(p, L"\u00c9diteur") == L"Hetzel");
    CHECK(detail(p, L"Publication") == L"1870-06-20");
    CHECK(detail(p, L"Langue") == L"fr");
    CHECK(detail(p, L"Identifiant") == L"978-2");
    CHECK(detail(p, L"Sujets") == L"Aventure");
    CHECK(detail(p, L"Couverture") == L"120 \u00d7 180");
    CHECK(detail(p, L"Remarque") == L"Prot\u00e9g\u00e9 par DRM");
    CHECK(!has(p, L"Author") && !has(p, L"Publisher") && !has(p, L"Note") && !has(p, L"Cover"));
    CHECK(p.comment == L"Vingt mille lieues sous les mers \u2014 Jules Verne");
    validate(take(d.handler->render_preview(d, 256)), 256);

    Mobi plain;
    plain.type = "TEXtREAd";
    plain.mobiHeader = false;
    plain.textLength = 1234;
    plain.records = {filler()};
    auto palmdoc = openFrench(".prc", mobiFile(plain));
    CHECK(detail(take(palmdoc.handler->read_properties(palmdoc)), L"Caract\u00e8res") == L"1234");
}
EVE_TEST(document_fuzz_mobi) {
    if (!available()) return;
    Mobi book;
    book.exth = {textRecord(100, "A. Author"), textRecord(503, "Fuzzed"), numberRecord(201, 0), numberRecord(202, 1)};
    book.records = {filler(), solidJpeg(48, 64, 200), solidJpeg(24, 32, 60)};
    fuzz(".mobi", mobiFile(book), 64, 3);
    fuzz(".azw3", combinedMobi(true, false), 48, 4);
    book.type = "TEXtREAd";
    book.mobiHeader = false;
    fuzz(".prc", mobiFile(book), 32, 5);
}

// ---- DjVu fixtures ----------------------------------------------------------------------------------------------
namespace {
Buffer iffChunk(std::string_view id, const Buffer& data) {
    Buffer out(8);
    std::memcpy(out.data(), id.data(), 4);
    putBE(out, 4, data.size());
    out.insert(out.end(), data.begin(), data.end());
    if (data.size() & 1) out.push_back(std::byte{0});
    return out;
}
Buffer iffForm(std::string_view type, const std::vector<Buffer>& chunks) {
    Buffer body = buffer(type);
    for (const auto& chunk : chunks) body.insert(body.end(), chunk.begin(), chunk.end());
    return iffChunk("FORM", body);
}

struct DjvuInfo {
    uint32_t width = 2480, height = 3508, dpi = 300, flags = 1, major = 0, minor = 24;
    size_t chunksBefore = 0;   // chunks in front of INFO
};
Buffer djvuPage(const DjvuInfo& page = {}) {
    Buffer info(10);
    putBE(info, 0, page.width, 2);
    putBE(info, 2, page.height, 2);
    put(info, 4, page.minor, 1);
    put(info, 5, page.major, 1);
    put(info, 6, page.dpi, 2);   // the only little-endian field
    put(info, 8, 22, 1);
    put(info, 9, page.flags, 1);
    std::vector<Buffer> chunks;
    for (size_t i = 0; i < page.chunksBefore; ++i) chunks.push_back(iffChunk("ANTa", buffer("x")));
    chunks.push_back(iffChunk("INFO", info));
    chunks.push_back(iffChunk("Sjbz", filler(100)));
    return iffForm("DJVU", chunks);
}
Buffer djvuFile(const Buffer& form) { return join({buffer("AT&T"), form}); }

// A multi-page document: DIRM holds the flags, the count and, when bundled, the absolute offset of every component.
// `declared` overrides the count the directory announces.
Buffer djvmFile(const std::vector<Buffer>& components, bool bundled = true, std::optional<size_t> declared = {}) {
    const size_t count = declared.value_or(components.size());
    Buffer dirm(3 + (bundled ? 4 * count : 0) + 16);   // the compressed names and flags that follow are not read
    put(dirm, 0, bundled ? 0x81 : 0x01, 1);
    putBE(dirm, 1, count, 2);
    size_t at = 4 + 12 + 8 + dirm.size() + (dirm.size() & 1);
    for (size_t i = 0; bundled && i < count; ++i) {
        putBE(dirm, 3 + 4 * i, at);
        if (i < components.size()) at += components[i].size();
    }
    std::vector<Buffer> chunks{iffChunk("DIRM", dirm)};
    chunks.insert(chunks.end(), components.begin(), components.end());
    return djvuFile(iffForm("DJVM", chunks));
}
constexpr size_t dirmOffsets = 4 + 12 + 8 + 3;   // where the component offsets start in a file made by djvmFile

Properties readDjvu(const Buffer& file) {
    auto d = openEnglish(".djvu", file);
    return take(d.handler->read_properties(d));
}
}

// ---- DjVu -------------------------------------------------------------------------------------------------------
EVE_TEST(document_djvu_shows_the_page_size_and_resolution) {
    if (!available()) return;
    auto d = openEnglish(".djvu", djvuFile(djvuPage()));
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Pages") == L"1");
    CHECK(detail(p, L"Page size") == L"2480 \u00d7 3508 px");
    CHECK(detail(p, L"Print size") == L"8.3 \u00d7 11.7\u2033");
    CHECK(detail(p, L"Resolution") == L"300 dpi");
    CHECK(detail(p, L"Version") == L"0.24");
    CHECK(p.comment == L"1 page \u00b7 2480 \u00d7 3508 px");
    CHECK(p.width == 2480 && p.height == 3508);
    CHECK(!has(p, L"Files") && !has(p, L"Note") && !has(p, L"Title"));

    // There is no picture to decode: the generated page is not blank and follows the proportions of the document.
    const auto portrait = take(d.handler->render_thumbnail(d, 256));
    validate(portrait, 256);
    CHECK(colors(portrait) > 6);
    validate(take(d.handler->render_preview(d, 256)), 256);
    auto landscape = openEnglish(".djvu", djvuFile(djvuPage({.width = 3508, .height = 2480})));
    CHECK(!sameBitmap(portrait, take(landscape.handler->render_thumbnail(landscape, 256))));
}
EVE_TEST(document_djv_is_an_alias_of_djvu) {
    if (!available()) return;
    const auto file = djvuFile(djvuPage());
    auto alias = openEnglish(".djv", file);
    auto full = openEnglish(".djvu", file);
    CHECK(std::string_view(alias.handler->name()) == full.handler->name());
    const auto p = take(alias.handler->read_properties(alias));
    CHECK(detail(p, L"Pages") == L"1" && p.width == 2480 && p.height == 3508);
    validate(take(alias.handler->render_thumbnail(alias, 128)), 128);   // the badge shows the extension, so it is not pixel-identical
    validate(take(alias.handler->render_preview(alias, 256)), 256);
    CHECK(refused(".epub", file));   // the bytes are still checked against the extension
    CHECK(refused(".djv", buffer("%PDF-1.7 this is not a DjVu file")));
}
EVE_TEST(document_djvu_reads_rotation_resolution_and_version) {
    if (!available()) return;
    // A quarter turn (5 or 6 in the three low flag bits) swaps the sides; the other flag bits mean nothing here.
    for (const uint32_t flags : {5u, 6u, 5u | 8u, 6u | 0x40u}) {
        const auto p = readDjvu(djvuFile(djvuPage({.flags = flags})));
        require(detail(p, L"Page size") == L"3508 \u00d7 2480 px" && p.width == 3508 && p.height == 2480 &&
                    detail(p, L"Print size") == L"11.7 \u00d7 8.3\u2033",
                "flags " + std::to_string(flags));
    }
    for (const uint32_t flags : {0u, 1u, 2u, 3u, 4u, 7u, 1u | 0x38u}) {
        const auto p = readDjvu(djvuFile(djvuPage({.flags = flags})));
        require(detail(p, L"Page size") == L"2480 \u00d7 3508 px" && p.width == 2480, "flags " + std::to_string(flags));
    }

    // The resolution is shown between 25 and 1200 dpi; outside of it the field is noise.
    for (const uint32_t dpi : {0u, 1u, 24u, 1201u, 65535u}) {
        const auto p = readDjvu(djvuFile(djvuPage({.dpi = dpi})));
        require(has(p, L"Page size") && !has(p, L"Print size") && !has(p, L"Resolution"), "dpi " + std::to_string(dpi));
    }
    const auto low = readDjvu(djvuFile(djvuPage({.dpi = 25})));
    CHECK(detail(low, L"Resolution") == L"25 dpi" && detail(low, L"Print size") == L"99.2 \u00d7 140.3\u2033");
    const auto high = readDjvu(djvuFile(djvuPage({.dpi = 1200})));
    CHECK(detail(high, L"Resolution") == L"1200 dpi" && detail(high, L"Print size") == L"2.1 \u00d7 2.9\u2033");

    // The version is the "major.minor" pair of INFO, left out when both are zero.
    CHECK(!has(readDjvu(djvuFile(djvuPage({.major = 0, .minor = 0}))), L"Version"));
    CHECK(detail(readDjvu(djvuFile(djvuPage({.major = 1, .minor = 2}))), L"Version") == L"1.2");

    // An INFO chunk of five bytes (width, height, minor version) is all some old files have.
    Buffer info(5);
    putBE(info, 0, 100, 2);
    putBE(info, 2, 200, 2);
    put(info, 4, 22, 1);
    const auto old = readDjvu(djvuFile(iffForm("DJVU", {iffChunk("INFO", info)})));
    CHECK(detail(old, L"Page size") == L"100 \u00d7 200 px" && detail(old, L"Version") == L"0.22");
    CHECK(!has(old, L"Resolution"));

    // Extreme but valid sizes still give a thumbnail, at every size.
    for (const auto& [width, height] : std::vector<std::pair<uint32_t, uint32_t>>{{65535, 65535}, {65535, 1}, {1, 65535}}) {
        auto d = openEnglish(".djvu", djvuFile(djvuPage({.width = width, .height = height})));
        for (const UINT side : {16u, 96u, 256u}) validate(take(d.handler->render_thumbnail(d, side)), side);
        validate(take(d.handler->render_preview(d, 256)), 256);
    }
}
EVE_TEST(document_djvu_counts_the_pages_of_multi_page_documents) {
    if (!available()) return;
    // Twelve pages in one file; the first decides the size shown.
    std::vector<Buffer> pages;
    for (uint32_t i = 0; i < 12; ++i) pages.push_back(djvuPage({.width = 2480 + i, .height = 3508}));
    auto d = openEnglish(".djvu", djvmFile(pages));
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Pages") == L"12");
    CHECK(detail(p, L"Page size") == L"2480 \u00d7 3508 px");
    CHECK(p.comment == L"12 pages \u00b7 2480 \u00d7 3508 px");
    CHECK(p.width == 2480 && p.height == 3508);
    validate(take(d.handler->render_thumbnail(d, 128)), 128);

    // One page in a DJVM container is still a page, and not "1 pages".
    CHECK(readDjvu(djvmFile({djvuPage()})).comment == L"1 page \u00b7 2480 \u00d7 3508 px");

    // Shared components and thumbnails are no pages; the first real page gives the size.
    const auto shared = iffForm("DJVI", {iffChunk("Djbz", filler(50))});
    const auto thumbnails = iffForm("THUM", {iffChunk("TH44", filler(50))});
    const auto mixed = readDjvu(djvmFile({shared, djvuPage({.width = 1000, .height = 1400}), djvuPage(), djvuPage(), thumbnails}));
    CHECK(detail(mixed, L"Pages") == L"3");
    CHECK(detail(mixed, L"Page size") == L"1000 \u00d7 1400 px");

    // Entries that do not lead to a page are not counted: some good ones, then none at all.
    auto partial = djvmFile({djvuPage(), djvuPage(), djvuPage()});
    putBE(partial, dirmOffsets, 5);
    const auto some = readDjvu(partial);
    CHECK(detail(some, L"Pages") == L"2" && detail(some, L"Page size") == L"2480 \u00d7 3508 px");
    auto lost = djvmFile({djvuPage(), djvuPage(), djvuPage()});
    for (size_t i = 0; i < 3; ++i) putBE(lost, dirmOffsets + 4 * i, 7 + i);
    auto l = openEnglish(".djvu", lost);
    const auto none = take(l.handler->read_properties(l));
    CHECK(detail(none, L"Pages") == L"3" && !has(none, L"Page size"));   // the declared number has to do
    CHECK(none.comment == L"3 pages" && none.width == 0 && none.height == 0);
    validate(take(l.handler->render_thumbnail(l, 128)), 128);
    const auto overstated = readDjvu(djvmFile({djvuPage(), djvuPage()}, true, 9));
    CHECK(detail(overstated, L"Pages") == L"2");

    // Only the first 4096 entries are examined: a longer directory is taken at its word, with the first page read.
    std::vector<Buffer> many(4097, djvuPage({.width = 640, .height = 480}));
    const auto long_ = readDjvu(djvmFile(many));
    CHECK(detail(long_, L"Pages") == L"4097" && detail(long_, L"Page size") == L"640 \u00d7 480 px");
    many.pop_back();
    CHECK(detail(readDjvu(djvmFile(many)), L"Pages") == L"4096");
}
EVE_TEST(document_djvu_indirect_documents_show_their_index) {
    if (!available()) return;
    // An indirect document is an index: the pages are other files that are not at hand.
    auto d = openEnglish(".djvu", djvmFile({}, false, 5));
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Files") == L"5");
    CHECK(detail(p, L"Note") == L"Index of a multi-file document");
    CHECK(!has(p, L"Pages") && !has(p, L"Page size") && !has(p, L"Resolution"));
    CHECK(p.comment == L"DjVu document" && p.width == 0);
    validate(take(d.handler->render_thumbnail(d, 128)), 128);
    validate(take(d.handler->render_preview(d, 256)), 256);
}
EVE_TEST(document_djvu_rejects_other_content_and_broken_files) {
    if (!available()) return;
    const auto page = djvuFile(djvuPage());
    // A shared component alone is no document, and none of these are DjVu.
    CHECK(refused(".djvu", djvuFile(iffForm("DJVI", {iffChunk("Djbz", filler(50))}))));
    CHECK(refused(".djvu", buffer("%PDF-1.7 this is not a DjVu file")));
    CHECK(refused(".djvu", join({buffer("FORM"), filler(40)})));
    CHECK(refused(".djvu", Buffer(page.begin(), page.begin() + 15)));
    CHECK(refused(".djvu", packZip({{"a.txt", "hello"}})));
    CHECK(refused(".djvu", solidPng(8, 8, crimson)));

    // Accepted by the probe, but with nothing to show.
    CHECK(unusable(".djvu", djvuFile(djvuPage({.width = 0}))));
    CHECK(unusable(".djvu", djvuFile(djvuPage({.height = 0}))));
    CHECK(unusable(".djvu", djvuFile(iffForm("DJVU", {iffChunk("Sjbz", filler(100))}))));   // no INFO
    CHECK(unusable(".djvu", djvuFile(iffForm("DJVU", {iffChunk("INFO", Buffer(3))}))));     // INFO cut short
    CHECK(unusable(".djvu", djvuFile(iffForm("DJVM", {iffChunk("NAVM", filler(10))}))));    // no DIRM
    CHECK(unusable(".djvu", djvmFile({}, false, 0)));                                       // an index of nothing

    // INFO is looked for among the first 64 chunks only.
    CHECK(unusable(".djvu", djvuFile(djvuPage({.chunksBefore = 70}))));
    CHECK(detail(readDjvu(djvuFile(djvuPage({.chunksBefore = 60}))), L"Page size") == L"2480 \u00d7 3508 px");

    // Lengths that lie: a huge FORM or INFO length is clipped to the file, a huge chunk in front of INFO ends the search.
    auto form = page;
    putBE(form, 8, 0xFFFFFFFF);
    CHECK(detail(readDjvu(form), L"Page size") == L"2480 \u00d7 3508 px");
    auto info = page;
    putBE(info, 20, 0xFFFFFFFF);
    CHECK(detail(readDjvu(info), L"Page size") == L"2480 \u00d7 3508 px");
    auto before = djvuFile(djvuPage({.chunksBefore = 1}));
    putBE(before, 20, 0xFFFFFFFF);
    CHECK(unusable(".djvu", before));
    auto index = djvmFile({djvuPage()});
    putBE(index, 20, 0xFFFFFFFF);
    CHECK(unusable(".djvu", index));

    // Truncated anywhere, the file is refused, unusable or shown, never a crash.
    for (const auto& sample : {page, djvmFile({djvuPage(), djvuPage()})})
        for (size_t cut = 1; cut < sample.size(); cut += 7) {
            auto stream = IByteStream::fromMemory(Buffer(sample.begin(), sample.begin() + static_cast<ptrdiff_t>(cut)));
            if (!stream) continue;
            auto cropped = HandlerRegistry{}.open(".djvu", *stream);
            if (!cropped) continue;
            (void)cropped->handler->read_properties(*cropped);
            if (auto thumbnail = cropped->handler->render_thumbnail(*cropped, 96)) validate(*thumbnail, 96);
        }
}
EVE_TEST(document_djvu_reads_only_the_start_of_large_files) {
    if (!available()) return;
    // Scanned books are hundreds of MiB; the header of the first page is all that is read.
    const auto page = djvuFile(djvuPage());
    auto stream = std::make_shared<SparseStream>(300 * MiB, 'x', std::vector<std::pair<uint64_t, Buffer>>{{0, page}});
    auto d = openStream(".djvu", stream);
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Pages") == L"1" && detail(p, L"Page size") == L"2480 \u00d7 3508 px");
    validate(take(d.handler->render_thumbnail(d, 128)), 128);
    CHECK(stream->requested < MiB);

    // A bundled book of 3000 pages: each page is looked at by its header, not read.
    const std::vector<Buffer> pages(3000, djvuPage());
    auto book = std::make_shared<SparseStream>(300 * MiB, 'x', std::vector<std::pair<uint64_t, Buffer>>{{0, djvmFile(pages)}});
    auto b = openStream(".djvu", book);
    CHECK(detail(take(b.handler->read_properties(b)), L"Pages") == L"3000");
    CHECK(book->requested < 2 * MiB);
}
EVE_TEST(document_djvu_french_labels) {
    if (!available()) return;
    auto d = openFrench(".djvu", djvuFile(djvuPage()));
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Taille de page") == L"2480 \u00d7 3508 px");
    CHECK(detail(p, L"Taille d\u2019impression") == L"8,3 \u00d7 11,7\u2033");
    CHECK(detail(p, L"R\u00e9solution") == L"300 dpi");
    CHECK(detail(p, L"Pages") == L"1" && detail(p, L"Version") == L"0.24");
    CHECK(!has(p, L"Page size") && !has(p, L"Print size") && !has(p, L"Resolution"));
    validate(take(d.handler->render_preview(d, 256)), 256);

    auto index = openFrench(".djvu", djvmFile({}, false, 5));
    const auto q = take(index.handler->read_properties(index));
    CHECK(detail(q, L"Remarque") == L"Index d\u2019un document en plusieurs fichiers");
    CHECK(q.comment == L"Document DjVu");
}
EVE_TEST(document_fuzz_djvu) {
    if (!available()) return;
    fuzz(".djvu", djvuFile(djvuPage()), 64, 3);
    fuzz(".djvu", djvmFile({djvuPage(), djvuPage({.width = 640, .height = 480}), djvuPage()}), 64, 4);
    fuzz(".djvu", djvmFile({}, false, 7), 32, 5);
}

// ---- ODF fixtures -----------------------------------------------------------------------------------------------
namespace {
constexpr std::string_view textMime = "application/vnd.oasis.opendocument.text",
                           sheetMime = "application/vnd.oasis.opendocument.spreadsheet",
                           slidesMime = "application/vnd.oasis.opendocument.presentation",
                           drawingMime = "application/vnd.oasis.opendocument.graphics";

constexpr std::string_view plainManifest = R"xml(<?xml version="1.0" encoding="UTF-8"?>
<manifest:manifest xmlns:manifest="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0" manifest:version="1.3">
 <manifest:file-entry manifest:full-path="/" manifest:version="1.3" manifest:media-type="application/vnd.oasis.opendocument.text"/>
 <manifest:file-entry manifest:full-path="content.xml" manifest:media-type="text/xml"/>
 <manifest:file-entry manifest:full-path="meta.xml" manifest:media-type="text/xml"/>
</manifest:manifest>)xml";
constexpr std::string_view protectedManifest = R"xml(<?xml version="1.0" encoding="UTF-8"?>
<manifest:manifest xmlns:manifest="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0" manifest:version="1.3">
 <manifest:file-entry manifest:full-path="/" manifest:version="1.3" manifest:media-type="application/vnd.oasis.opendocument.text"/>
 <manifest:file-entry manifest:full-path="content.xml" manifest:media-type="text/xml" manifest:size="2000">
  <manifest:encryption-data manifest:checksum-type="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0#sha256-1k" manifest:checksum="Zm9v">
   <manifest:algorithm manifest:algorithm-name="http://www.w3.org/2001/04/xmlenc#aes256-cbc" manifest:initialisation-vector="YmFy"/>
   <manifest:key-derivation manifest:key-derivation-name="PBKDF2" manifest:key-size="32" manifest:iteration-count="100000" manifest:salt="YmF6"/>
  </manifest:encryption-data>
 </manifest:file-entry>
</manifest:manifest>)xml";

// What LibreOffice writes into meta.xml.
constexpr std::string_view writerMeta = R"xml(
<meta:initial-creator>Ada Lovelace</meta:initial-creator>
<meta:creation-date>2024-03-08T14:30:12.123456789</meta:creation-date>
<dc:title>Quarterly Report</dc:title>
<dc:subject>Finance</dc:subject>
<dc:description>Figures for the first quarter.</dc:description>
<meta:keyword>budget</meta:keyword>
<meta:keyword>2024</meta:keyword>
<dc:creator>Charles Babbage</dc:creator>
<dc:date>2024-03-09T09:05:00.000000000</dc:date>
<dc:language>en-US</dc:language>
<meta:editing-cycles>7</meta:editing-cycles>
<meta:generator>LibreOffice/7.6.4.1$Windows_X86_64 LibreOffice_project/e19e193f88cd6c0525a17fb7a176ed8e6a3e2aa1</meta:generator>
<meta:document-statistic meta:table-count="2" meta:image-count="3" meta:object-count="1" meta:page-count="12" meta:paragraph-count="240" meta:word-count="4120" meta:character-count="25100" meta:non-whitespace-character-count="21000"/>
)xml";
constexpr std::string_view statistics = R"xml(<meta:document-statistic meta:table-count="3" meta:cell-count="1200" meta:object-count="1" meta:image-count="2" meta:page-count="20" meta:paragraph-count="50" meta:word-count="300" meta:character-count="2000"/>)xml";

std::string odfMeta(std::string_view inner, std::string_view version = "1.3") {
    return R"xml(<?xml version="1.0" encoding="UTF-8"?>
<office:document-meta xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" xmlns:xlink="http://www.w3.org/1999/xlink" xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:meta="urn:oasis:names:tc:opendocument:xmlns:meta:1.0" xmlns:ooo="http://openoffice.org/2004/office" office:version=")xml" +
           std::string(version) + R"xml("><office:meta>)xml" + std::string(inner) + "</office:meta></office:document-meta>";
}
// An empty `mime` leaves the `mimetype` entry out, as flat packages do.
Buffer odf(std::string_view mime, std::string_view meta, Entries extra = {}, bool store = false,
           std::string_view manifest = plainManifest) {
    Entries entries;
    if (!mime.empty()) entries.emplace_back("mimetype", buffer(mime));
    entries.emplace_back("META-INF/manifest.xml", buffer(manifest));
    entries.emplace_back("content.xml", buffer("<office:document-content/>"));
    entries.emplace_back("meta.xml", buffer(meta));
    for (auto& entry : extra) entries.push_back(std::move(entry));
    return packZipBytes(entries, store);
}
Buffer reportWithThumbnail(bool store = false) {
    return odf(textMime, odfMeta(writerMeta), {{"Thumbnails/thumbnail.png", solidPng(160, 226, crimson)}}, store);
}
Properties readOdf(const char* ext, const Buffer& file) {
    auto d = openEnglish(ext, file);
    return take(d.handler->read_properties(d));
}
}

// ---- ODF --------------------------------------------------------------------------------------------------------
EVE_TEST(document_odt_shows_the_thumbnail_and_lists_the_metadata) {
    if (!available()) return;
    for (const bool store : {false, true}) {
        auto d = openEnglish(".odt", reportWithThumbnail(store));
        CHECK(d.handler->name() == "BookDocumentHandler");
        CHECK(centreIs(d, crimson));
        const auto p = take(d.handler->read_properties(d));
        CHECK(p.comment == L"Quarterly Report \u2014 Ada Lovelace");
        CHECK(p.details.front().first == L"Title");
        CHECK(detail(p, L"Title") == L"Quarterly Report");
        CHECK(detail(p, L"Author") == L"Ada Lovelace");   // the creator of the first version, not the last editor
        CHECK(detail(p, L"Last modified by") == L"Charles Babbage");
        CHECK(detail(p, L"Subject") == L"Finance");
        CHECK(detail(p, L"Keywords") == L"budget, 2024");
        CHECK(detail(p, L"Description") == L"Figures for the first quarter.");
        CHECK(detail(p, L"Pages") == L"12");
        CHECK(detail(p, L"Words") == L"4120");
        CHECK(detail(p, L"Characters") == L"25100");   // with spaces; the count without them is not shown
        CHECK(detail(p, L"Paragraphs") == L"240");
        CHECK(detail(p, L"Tables") == L"2");
        CHECK(detail(p, L"Images") == L"3");
        CHECK(detail(p, L"Objects") == L"1");
        CHECK(detail(p, L"Created") == L"2024-03-08 14:30");
        CHECK(detail(p, L"Modified") == L"2024-03-09 09:05");
        CHECK(detail(p, L"Language") == L"en-US");
        CHECK(detail(p, L"Format") == L"OpenDocument Text 1.3");
        CHECK(detail(p, L"Generator") == L"LibreOffice/7.6.4.1");   // the platform and build after `$` are noise
        CHECK(!has(p, L"Note") && !has(p, L"Cover"));
        validate(take(d.handler->render_preview(d, 256)), 256);
    }

    // A JPEG thumbnail, as some writers store; and the unnamed pictures of the folder are tried when the usual one is missing.
    auto jpeg = openEnglish(".odt", odf(textMime, odfMeta(writerMeta), {{"Thumbnails/thumbnail.jpg", solidJpeg(100, 140, 90)}}));
    CHECK(centreIs(jpeg, 0x5a5a5a, 4));
    auto other = openEnglish(".odt", odf(textMime, odfMeta(writerMeta), {{"Thumbnails/preview.png", solidPng(100, 140, teal)}}));
    CHECK(centreIs(other, teal));

    // A title alone, an author alone, and the creator as the only person.
    CHECK(readOdf(".odt", odf(textMime, odfMeta("<dc:title>Only a title</dc:title>"))).comment == L"Only a title");
    const auto solo = readOdf(".odt", odf(textMime, odfMeta("<dc:creator>Grace Hopper</dc:creator>")));
    CHECK(detail(solo, L"Author") == L"Grace Hopper" && !has(solo, L"Last modified by"));
    CHECK(solo.comment == L"Grace Hopper");
    const auto same = readOdf(".odt", odf(textMime, odfMeta("<meta:initial-creator>Ada</meta:initial-creator><dc:creator>Ada</dc:creator>")));
    CHECK(detail(same, L"Author") == L"Ada" && !has(same, L"Last modified by"));
    const auto bare = readOdf(".odt", odf(textMime, odfMeta("")));
    CHECK(!has(bare, L"Title") && !has(bare, L"Author") && detail(bare, L"Format") == L"OpenDocument Text 1.3");
    CHECK(bare.comment == L"OpenDocument Text");
    const auto generator = readOdf(".odt", odf(textMime, odfMeta("<meta:generator>MicrosoftOffice/15.0 MSWORD</meta:generator>")));
    CHECK(detail(generator, L"Generator") == L"MicrosoftOffice/15.0 MSWORD");
}
EVE_TEST(document_ods_odp_and_odg_use_their_own_wording) {
    if (!available()) return;
    const auto meta = odfMeta(statistics);
    const std::vector<std::wstring> all{L"Pages", L"Slides", L"Sheets", L"Cells", L"Words", L"Characters", L"Paragraphs", L"Tables"};
    const auto only = [&](const Properties& p, std::initializer_list<std::wstring> shown) {
        for (const auto& label : all)
            if (has(p, label) != (std::ranges::find(shown, label) != shown.end())) return false;
        return true;
    };

    auto sheet = openEnglish(".ods", odf(sheetMime, meta, {{"Thumbnails/thumbnail.png", solidPng(200, 150, teal)}}));
    const auto s = take(sheet.handler->read_properties(sheet));
    CHECK(detail(s, L"Sheets") == L"3" && detail(s, L"Cells") == L"1200" && detail(s, L"Objects") == L"1" && detail(s, L"Images") == L"2");
    CHECK(only(s, {L"Sheets", L"Cells"}));
    CHECK(detail(s, L"Format") == L"OpenDocument Spreadsheet 1.3");
    CHECK(s.comment == L"OpenDocument Spreadsheet");   // no title and no author to show instead
    CHECK(centreIs(sheet, teal));

    auto slides = openEnglish(".odp", odf(slidesMime, meta, {{"Thumbnails/thumbnail.png", solidPng(200, 150, amber)}}));
    const auto p = take(slides.handler->read_properties(slides));
    CHECK(detail(p, L"Slides") == L"20" && detail(p, L"Images") == L"2" && detail(p, L"Objects") == L"1");
    CHECK(only(p, {L"Slides"}));
    CHECK(detail(p, L"Format") == L"OpenDocument Presentation 1.3" && p.comment == L"OpenDocument Presentation");
    CHECK(centreIs(slides, amber));

    auto drawing = openEnglish(".odg", odf(drawingMime, meta, {{"Thumbnails/thumbnail.png", solidPng(200, 150, crimson)}}));
    const auto g = take(drawing.handler->read_properties(drawing));
    CHECK(detail(g, L"Pages") == L"20" && detail(g, L"Objects") == L"1" && detail(g, L"Images") == L"2");
    CHECK(only(g, {L"Pages"}));
    CHECK(detail(g, L"Format") == L"OpenDocument Drawing 1.3" && g.comment == L"OpenDocument Drawing");
    CHECK(centreIs(drawing, crimson));

    // Text documents count words, characters and paragraphs; none of the others claims them or the wording of an .odt.
    const auto t = readOdf(".odt", odf(textMime, meta));
    CHECK(detail(t, L"Words") == L"300" && detail(t, L"Characters") == L"2000" && detail(t, L"Paragraphs") == L"50");
    CHECK(only(t, {L"Pages", L"Words", L"Characters", L"Paragraphs", L"Tables"}));
    for (const auto* properties : {&s, &p, &g}) CHECK(detail(*properties, L"Format").find(L"Text") == std::wstring::npos);

    // Flat packages have no mimetype: the extension names the kind.
    CHECK(detail(readOdf(".ods", odf("", meta)), L"Format") == L"OpenDocument Spreadsheet 1.3");
    CHECK(detail(readOdf(".odp", odf("", meta)), L"Format") == L"OpenDocument Presentation 1.3");
    CHECK(detail(readOdf(".odg", odf("", meta)), L"Format") == L"OpenDocument Drawing 1.3");
    CHECK(detail(readOdf(".odt", odf("", meta)), L"Format") == L"OpenDocument Text 1.3");
}
EVE_TEST(document_odf_without_a_thumbnail_draws_the_kind_of_document) {
    if (!available()) return;
    std::vector<Bitmap> drawn, previews;
    for (const auto& [ext, mime] : std::vector<std::pair<const char*, std::string_view>>{
             {".odt", textMime}, {".ods", sheetMime}, {".odp", slidesMime}, {".odg", drawingMime}}) {
        auto d = openEnglish(ext, odf(mime, odfMeta(writerMeta)));
        drawn.push_back(take(d.handler->render_thumbnail(d, 256)));
        previews.push_back(take(d.handler->render_preview(d, 256)));
        validate(drawn.back(), 256);
        validate(previews.back(), 256);
        require(colors(drawn.back()) > 6 && colors(previews.back()) > 6, ext);
    }
    for (size_t i = 0; i < drawn.size(); ++i)
        for (size_t j = i + 1; j < drawn.size(); ++j)
            require(!sameBitmap(drawn[i], drawn[j]) && !sameBitmap(previews[i], previews[j]), "kinds " + std::to_string(i) + "/" + std::to_string(j));

    // The title decides what is written on the page.
    auto titled = openEnglish(".odt", odf(textMime, odfMeta("<dc:title>Minutes</dc:title>")));
    auto other = openEnglish(".odt", odf(textMime, odfMeta("<dc:title>Agenda</dc:title>")));
    CHECK(!sameBitmap(take(titled.handler->render_thumbnail(titled, 256)), take(other.handler->render_thumbnail(other, 256))));
}
EVE_TEST(document_odf_thumbnail_problems_fall_back_to_the_artwork) {
    if (!available()) return;
    auto plain = openEnglish(".odt", odf(textMime, odfMeta(writerMeta)));
    const auto artwork = take(plain.handler->render_thumbnail(plain, 200));
    const auto drawnLike = [&](Entries extra) {
        auto d = openEnglish(".odt", odf(textMime, odfMeta(writerMeta), std::move(extra)));
        return sameBitmap(artwork, take(d.handler->render_thumbnail(d, 200)));
    };
    CHECK(drawnLike({{"Thumbnails/thumbnail.png", buffer("this is not a picture")}}));
    CHECK(drawnLike({{"Thumbnails/thumbnail.png", Buffer{}}}));
    CHECK(drawnLike({{"Thumbnails/thumbnail.png", fakePng(30000, 30000)}}));   // over the 16 MP ceiling
    CHECK(drawnLike({{"Thumbnails/thumbnail.png", Buffer(20 * MiB, std::byte{0})}}));   // inflates to more than is ever read
    CHECK(drawnLike({{"Pictures/thumbnail.png", solidPng(64, 64, teal)}}));   // only the Thumbnails folder counts
    CHECK(!drawnLike({{"Thumbnails/thumbnail.png", solidPng(64, 64, teal)}}));

    // A broken thumbnail is skipped in favour of the next picture of the folder.
    auto next = openEnglish(".odt", odf(textMime, odfMeta(writerMeta), {{"Thumbnails/thumbnail.png", buffer("broken")},
                                                                       {"Thumbnails/other.png", solidPng(64, 64, teal)}}));
    CHECK(centreIs(next, teal));

    // A bomb costs little on disk; make sure the test itself proves that.
    CHECK(odf(textMime, odfMeta(writerMeta), {{"Thumbnails/thumbnail.png", Buffer(20 * MiB, std::byte{0})}}).size() < 200 * KiB);
}
EVE_TEST(document_odf_mimetype_decides_the_kind_and_the_acceptance) {
    if (!available()) return;
    const auto meta = odfMeta(writerMeta);
    // The mimetype is the truth; the extension is only a hint. Templates are documents of their kind.
    CHECK(detail(readOdf(".odt", odf(sheetMime, meta)), L"Format") == L"OpenDocument Spreadsheet 1.3");
    CHECK(detail(readOdf(".ods", odf(textMime, meta)), L"Format") == L"OpenDocument Text 1.3");
    CHECK(detail(readOdf(".odp", odf("application/vnd.oasis.opendocument.text-template", meta)), L"Format") == L"OpenDocument Text 1.3");
    CHECK(detail(readOdf(".odg", odf("application/vnd.oasis.opendocument.presentation-template", meta)), L"Format") == L"OpenDocument Presentation 1.3");
    CHECK(detail(readOdf(".odt", odf("application/vnd.oasis.opendocument.text\r\n", meta)), L"Title") == L"Quarterly Report");
    // A type that is OpenDocument but not one of the four drawn here still gets the extension's wording.
    CHECK(detail(readOdf(".odp", odf("application/vnd.oasis.opendocument.formula", meta)), L"Format") == L"OpenDocument Presentation 1.3");

    // `mimetype` may come after the other entries in packages that were not written by an office suite.
    const auto late = packZipBytes({{"meta.xml", buffer(meta)}, {"content.xml", buffer("<a/>")}, {"mimetype", buffer(sheetMime)}});
    CHECK(detail(readOdf(".odt", late), L"Format") == L"OpenDocument Spreadsheet 1.3");
    // ...or may be missing from a package with the documents' parts.
    CHECK(detail(readOdf(".odt", packZipBytes({{"content.xml", buffer("<a/>")}})), L"Format") == L"OpenDocument Text");
    CHECK(detail(readOdf(".odt", packZipBytes({{"meta.xml", buffer(meta)}})), L"Title") == L"Quarterly Report");

    // Other packages and other files are not OpenDocument.
    CHECK(refused(".odt", odf("application/epub+zip", meta)));
    CHECK(refused(".odt", odf("application/vnd.openxmlformats-officedocument.wordprocessingml.document", meta)));
    CHECK(refused(".ods", packZipBytes({{"mimetype", buffer("application/x-krita")}}, true)));
    CHECK(refused(".odt", buffer("%PDF-1.7 not a document")));
    CHECK(refused(".odt", Buffer(40, std::byte{0})));
    CHECK(refused(".odt", solidPng(8, 8, crimson)));
    // A ZIP that starts with anything else is accepted by the probe; with none of the parts of a document it is rejected when read.
    CHECK(unusable(".odt", packZipBytes({{"[Content_Types].xml", buffer("<Types/>")}, {"word/document.xml", buffer("<w:document/>")}})));
    CHECK(unusable(".odt", packZipBytes({{"mimetype", buffer("")}, {"notes.txt", buffer("hello")}})));
}
EVE_TEST(document_odf_reports_password_protection) {
    if (!available()) return;
    const auto meta = odfMeta(writerMeta);
    for (const bool store : {false, true}) {
        auto d = openEnglish(".odt", odf(textMime, meta, {{"Thumbnails/thumbnail.png", solidPng(64, 64, crimson)}}, store, protectedManifest));
        const auto p = take(d.handler->read_properties(d));
        CHECK(detail(p, L"Note") == L"Password protected");
        CHECK(detail(p, L"Title") == L"Quarterly Report");   // meta.xml and the thumbnail stay readable
        CHECK(centreIs(d, crimson));
    }
    CHECK(!has(readOdf(".odt", odf(textMime, meta)), L"Note"));
    // A manifest that cannot be read is no proof of anything.
    CHECK(!has(readOdf(".odt", odf(textMime, meta, {}, false, "<not even xml")), L"Note"));
}
EVE_TEST(document_odf_limits_the_work_on_hostile_metadata) {
    if (!available()) return;
    {
        // Counts that are not plain decimal numbers are left out; blanks around a number are forgiven.
        const auto p = readOdf(".odt", odf(textMime, odfMeta(
            R"xml(<dc:title>T</dc:title><meta:document-statistic meta:page-count="abc" meta:word-count="-5" meta:character-count="0" meta:paragraph-count="99999999999999999999" meta:table-count=" 7 " meta:image-count="1e3" meta:object-count="0012"/>)xml")));
        CHECK(!has(p, L"Pages") && !has(p, L"Words") && !has(p, L"Characters") && !has(p, L"Paragraphs") && !has(p, L"Images"));
        CHECK(detail(p, L"Tables") == L"7" && detail(p, L"Objects") == L"12");
    }
    {
        // Bidirectional overrides and control characters are removed; enormous values are clipped with an ellipsis.
        std::string rude = "<dc:title>Re\xe2\x80\xae" "port\t&#x202e;</dc:title><meta:initial-creator>" + std::string(5000, 'x') +
                           "</meta:initial-creator><dc:description>" + std::string(20000, 'y') + "</dc:description>";
        for (int i = 0; i < 40; ++i) rude += std::format("<meta:keyword>k{}</meta:keyword>", i);
        auto d = openEnglish(".odt", odf(textMime, odfMeta(rude)));
        const auto p = take(d.handler->read_properties(d));
        CHECK(detail(p, L"Title") == L"Report");
        CHECK(detail(p, L"Author").size() == 121 && detail(p, L"Author").back() == L'\u2026');
        CHECK(detail(p, L"Description").size() == 301 && detail(p, L"Description").back() == L'\u2026');
        CHECK(detail(p, L"Keywords").starts_with(L"k0, k1, k2") && detail(p, L"Keywords").ends_with(L"k15"));   // the first sixteen
        CHECK(p.comment.size() < 300);
        validate(take(d.handler->render_preview(d, 256)), 256);
        validate(take(d.handler->render_thumbnail(d, 64)), 64);

        const std::string longTitle = "<dc:title>" + std::string(1000, 'T') + "</dc:title>";
        const auto clipped = readOdf(".odt", odf(textMime, odfMeta(longTitle)));
        CHECK(detail(clipped, L"Title").size() == 161 && detail(clipped, L"Title").back() == L'\u2026');
    }
    {
        // Two hundred thousand nested elements are capped, not recursed into.
        std::string deep;
        for (int i = 0; i < 200'000; ++i) deep += "<a>";
        const auto start = cpuSeconds();
        auto d = openEnglish(".odt", odf(textMime, odfMeta(deep), {{"Thumbnails/thumbnail.png", solidPng(64, 64, crimson)}}));
        const auto p = take(d.handler->read_properties(d));
        CHECK(!has(p, L"Title") && centreIs(d, crimson));
        validate(take(d.handler->render_preview(d, 256)), 256);
        CHECK(cpuSeconds() - start < 10.0);
    }
    {
        // Entities that are declared in a DOCTYPE are never expanded.
        std::string laughs = "<?xml version=\"1.0\"?>\n<!DOCTYPE lolz [<!ENTITY lol \"lol\">";
        for (int i = 1; i < 10; ++i) {
            laughs += std::format("<!ENTITY lol{} \"", i);
            for (int k = 0; k < 10; ++k) laughs += std::format("&lol{};", i - 1);
            laughs += "\">";
        }
        laughs += "]>\n<office:document-meta xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" "
                  "xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><office:meta><dc:title>&lol9;</dc:title></office:meta></office:document-meta>";
        const auto start = cpuSeconds();
        const auto p = readOdf(".odt", odf(textMime, laughs));
        CHECK(detail(p, L"Title").size() < 100);
        CHECK(cpuSeconds() - start < 10.0);
    }
    {
        // A meta.xml over the XML limit is not parsed: the document is shown without its metadata.
        const auto huge = odfMeta("<dc:title>Lost</dc:title><!--" + std::string(9 * MiB, ' ') + "-->");
        const auto file = odf(textMime, huge, {{"Thumbnails/thumbnail.png", solidPng(64, 64, teal)}});
        CHECK(file.size() < 200 * KiB);
        auto d = openEnglish(".odt", file);
        const auto p = take(d.handler->read_properties(d));
        CHECK(!has(p, L"Title") && detail(p, L"Format") == L"OpenDocument Text" && centreIs(d, teal));
    }
    {
        // Thousands of elements in the metadata are scanned a bounded number of times, not once per element.
        std::string many;
        for (int i = 0; i < 15'000; ++i) many += "<meta:user-defined meta:name=\"n\">v</meta:user-defined>";
        const auto start = cpuSeconds();
        const auto p = readOdf(".odt", odf(textMime, odfMeta("<dc:title>Kept</dc:title>" + many + std::string(writerMeta))));
        CHECK(detail(p, L"Pages") == L"12" && detail(p, L"Title") == L"Kept");
        CHECK(cpuSeconds() - start < 10.0);   // about half a second here; a scan per element would take over twenty
    }
}
EVE_TEST(document_odf_reads_ranges_not_the_whole_file) {
    if (!available()) return;
    Entries extra{{"Thumbnails/thumbnail.png", solidPng(128, 64, crimson)}, {"Pictures/big.bin", Buffer(24 * MiB, std::byte{7})}};
    const auto stream = std::make_shared<CountingStream>(odf(textMime, odfMeta(writerMeta), std::move(extra), true));
    auto d = take(HandlerRegistry{}.open(".odt", stream));
    d.language = take(Language::parse("en"));
    CHECK(detail(take(d.handler->read_properties(d)), L"Title") == L"Quarterly Report");
    CHECK(centreIs(d, crimson));
    CHECK(stream->requested < 2 * MiB);
    CHECK(stream->size() > 24 * MiB);
}
EVE_TEST(document_odf_survives_corrupt_archives) {
    if (!available()) return;
    const auto good = reportWithThumbnail(true);
    for (const size_t keep : {size_t(20), size_t(40), good.size() / 3, good.size() / 2, good.size() - 30, good.size() - 1}) {
        const Buffer cut(good.begin(), good.begin() + static_cast<ptrdiff_t>(keep));
        CHECK(refused(".odt", cut) || unusable(".odt", cut));
    }
    Buffer noDirectory = good;
    for (size_t i = noDirectory.size() - 22; i < noDirectory.size(); ++i) noDirectory[i] = std::byte{0};
    CHECK(unusable(".odt", noDirectory));
    Buffer lying = good;
    const std::string_view all(reinterpret_cast<const char*>(lying.data()), lying.size());
    put(lying, all.rfind("PK\x05\x06") + 16, 0x7fffff00);   // a central directory outside the file
    CHECK(unusable(".odt", lying));

    // More entries than any document has.
    Entries extra;
    for (int i = 0; i < 100'000; ++i) extra.emplace_back(std::format("Pictures/{}", i), Buffer{});
    CHECK(unusable(".odt", odf(textMime, odfMeta(writerMeta), std::move(extra), true)));

    // A thumbnail whose stored data is damaged is skipped without losing the metadata.
    Buffer damaged = good;
    const std::string_view text(reinterpret_cast<const char*>(damaged.data()), damaged.size());
    const auto png = text.find("\x89PNG");
    CHECK(png != text.npos);
    for (size_t i = png + 8; i < png + 40; ++i) damaged[i] = std::byte{0xa5};
    auto d = openEnglish(".odt", damaged);
    CHECK(detail(take(d.handler->read_properties(d)), L"Title") == L"Quarterly Report");
    validate(take(d.handler->render_thumbnail(d, 128)), 128);
}
EVE_TEST(document_odf_french_labels) {
    if (!available()) return;
    auto d = openFrench(".odt", odf(textMime, odfMeta(writerMeta), {{"Thumbnails/thumbnail.png", solidPng(64, 64, crimson)}}, false, protectedManifest));
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Titre") == L"Quarterly Report");
    CHECK(detail(p, L"Auteur") == L"Ada Lovelace");
    CHECK(detail(p, L"Sujet") == L"Finance");
    CHECK(detail(p, L"Mots-cl\u00e9s") == L"budget, 2024");
    CHECK(detail(p, L"Mots") == L"4120");
    CHECK(detail(p, L"Caract\u00e8res") == L"25100");
    CHECK(detail(p, L"Paragraphes") == L"240");
    CHECK(detail(p, L"Tableaux") == L"2");
    CHECK(detail(p, L"Objets") == L"1");
    CHECK(detail(p, L"Cr\u00e9ation") == L"2024-03-08 14:30");
    CHECK(detail(p, L"Modification") == L"2024-03-09 09:05");
    CHECK(detail(p, L"Derni\u00e8re modification par") == L"Charles Babbage");
    CHECK(detail(p, L"Langue") == L"en-US");
    CHECK(detail(p, L"Format") == L"Document texte OpenDocument 1.3");
    CHECK(detail(p, L"G\u00e9n\u00e9rateur") == L"LibreOffice/7.6.4.1");
    CHECK(detail(p, L"Remarque") == L"Prot\u00e9g\u00e9 par mot de passe");
    CHECK(detail(p, L"Pages") == L"12" && detail(p, L"Images") == L"3");
    CHECK(!has(p, L"Title") && !has(p, L"Author") && !has(p, L"Words") && !has(p, L"Note") && !has(p, L"Created"));
    CHECK(p.comment == L"Quarterly Report \u2014 Ada Lovelace");
    CHECK(centreIs(d, crimson));

    const auto meta = odfMeta(statistics);
    auto french = openFrench(".ods", odf(sheetMime, meta));
    const auto fs = take(french.handler->read_properties(french));
    CHECK(detail(fs, L"Feuilles") == L"3" && detail(fs, L"Cellules") == L"1200");
    CHECK(detail(fs, L"Format") == L"Feuille de calcul OpenDocument 1.3" && fs.comment == L"Feuille de calcul OpenDocument");
    auto slides = openFrench(".odp", odf(slidesMime, meta));
    const auto ps = take(slides.handler->read_properties(slides));
    CHECK(detail(ps, L"Diapositives") == L"20" && ps.comment == L"Pr\u00e9sentation OpenDocument");
    auto drawing = openFrench(".odg", odf(drawingMime, meta));
    CHECK(take(drawing.handler->read_properties(drawing)).comment == L"Dessin OpenDocument");
    validate(take(drawing.handler->render_preview(drawing, 256)), 256);
}
EVE_TEST(document_fuzz_odf) {
    if (!available()) return;
    fuzz(".odt", reportWithThumbnail(true), 64, 3);
    fuzz(".odt", reportWithThumbnail(), 64, 4);
    fuzz(".ods", odf(sheetMime, odfMeta(statistics), {{"Thumbnails/thumbnail.png", solidPng(40, 30, teal)}}, true, protectedManifest), 64, 5);
    fuzz(".odp", odf("", odfMeta(statistics)), 32, 6);
}

// ---- All the document families together ---------------------------------------------------------------------------
EVE_TEST(document_every_extension_reaches_the_book_handler) {
    if (!available()) return;
    for (const char* ext : {".epub", ".fb2", ".mobi", ".prc", ".azw", ".azw3", ".djvu", ".odt", ".ods", ".odp", ".odg"}) {
        const auto* handler = HandlerRegistry{}.lookup(ext);
        require(handler && handler->name() == "BookDocumentHandler", ext);
    }
}
EVE_TEST(document_renderings_fit_every_requested_size) {
    if (!available()) return;
    Fb2 withCover;
    withCover.info += std::string(coverpage);
    withCover.binaries = binary("cover.png", "image/png", solidPng(300, 450, crimson));
    Mobi mobi;
    mobi.exth = {numberRecord(201, 0)};
    mobi.records = {filler(), solidJpeg(120, 180, 200)};
    Mobi coverless;
    coverless.records = {filler()};
    struct Sample {
        const char* ext;
        Buffer file;
        bool picture;   // a solid-colour cover is a single colour at small sizes, a card is not
    };
    const std::vector<Sample> samples{
        {".epub", standardEpub(), true},
        {".epub", epub(Epub{}), false},
        {".fb2", buffer(fb2(withCover)), true},
        {".fb2", buffer(fb2(Fb2{})), false},
        {".mobi", mobiFile(mobi), true},
        {".prc", mobiFile(coverless), false},
        {".djvu", djvuFile(djvuPage()), false},
        {".djvu", djvmFile({djvuPage({.width = 5000, .height = 200}), djvuPage()}), false},
        {".odt", reportWithThumbnail(), true},
        {".odt", odf(textMime, odfMeta(writerMeta)), false},
        {".ods", odf(sheetMime, odfMeta(statistics)), false},
    };
    const auto shown = [](const Result<Bitmap>& result, UINT side, const std::string& label) {
        require(result.has_value(), label + ": no bitmap");
        require(result->width && result->height && result->width <= side && result->height <= side, label + ": wrong size");
        try {
            validate(*result, side);
        } catch (const std::exception& e) {
            throw std::runtime_error(label + ": " + e.what());
        }
    };
    for (const auto& [ext, file, picture] : samples) {
        auto d = openEnglish(ext, file);
        for (const UINT side : {16u, 24u, 32u, 48u, 96u, 256u, 1024u}) {
            const auto label = std::string(ext) + " at " + std::to_string(side);
            const auto thumbnail = d.handler->render_thumbnail(d, side);
            shown(thumbnail, side, label);
            const auto preview = d.handler->render_preview(d, side);
            shown(preview, side, label + " (preview)");
            require(picture || side < 32 || colors(*thumbnail) > 1, label + ": blank thumbnail");
        }
    }
}
EVE_TEST(document_large_pictures_are_scaled_down) {
    if (!available()) return;
    // The largest picture the fixtures can make, four million pixels, is well inside the decoder's ceiling.
    Epub book;
    book.manifest = R"xml(<item id="cover" href="c.png" media-type="image/png" properties="cover-image"/>)xml";
    auto d = opened(book, {{"OEBPS/c.png", solidPng(2048, 2048, crimson)}});
    const auto thumbnail = take(d.handler->render_thumbnail(d, 200));
    validate(thumbnail, 200);
    CHECK(thumbnail.width <= 200 && thumbnail.height <= 200 && thumbnail.width >= 150);
    CHECK(centreIs(d, crimson));
    CHECK(detail(take(d.handler->read_properties(d)), L"Cover") == L"2048 \u00d7 2048");
    validate(take(d.handler->render_preview(d, 400)), 400);

    auto odt = openEnglish(".odt", odf(textMime, odfMeta(writerMeta), {{"Thumbnails/thumbnail.png", solidPng(2048, 1024, teal)}}));
    CHECK(centreIs(odt, teal));
    const auto wide = take(odt.handler->render_thumbnail(odt, 200));
    CHECK(wide.width <= 200 && wide.height < wide.width);   // the aspect ratio survives
}
