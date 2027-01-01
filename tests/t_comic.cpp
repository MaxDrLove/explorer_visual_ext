#include "t_comic_fixtures.h"

// .cbz comics (and what every comic format shares): the cover, the page order, ComicInfo.xml, the translations and
// the way a hostile or damaged archive is refused. The other containers are in t_comic_archives.cpp.
namespace {
using namespace tests;
using namespace tests::packedfx;
using namespace tests::packedblobs;
using namespace tests::comicfx;

constexpr Colour yellow{240, 220, 20}, gray{90, 90, 90};

Buffer cbz(const Entries& entries, bool store = true) { return packZipBytes(entries, store); }
Properties readInfo(std::string_view xml) { return props(".cbz", cbz(withInfo(xml))); }
void expectNoInfo(const Properties& properties) {
    for (const std::wstring_view label : {L"Series", L"Number", L"Title", L"Writer", L"Publisher", L"Year", L"Genre", L"Summary"})
        CHECK(detail(properties, label) == L"<missing>");
}

// An uncompressed 24-bit BMP: large, and it deflates to almost nothing.
Buffer bmp(Colour c, UINT w, UINT h) {
    const UINT row = (w * 3 + 3) / 4 * 4;
    Sink out;
    out.u8('B').u8('M').u32(54 + row * h).u32(0).u32(54).u32(40).u32(w).u32(h).u16(1).u16(24).u32(0).u32(row * h)
        .u32(2835).u32(2835).u32(0).u32(0);
    for (UINT y = 0; y < h; ++y) {
        for (UINT x = 0; x < w; ++x) out.u8(c.b).u8(c.g).u8(c.r);
        out.zeros(row - w * 3);
    }
    return out.data;
}
// A PNG of any size: solidPng is limited to maxSide, so this one is written a band of rows at a time.
Buffer bigPng(Colour c, UINT w, UINT h) {
    wil::com_ptr<IStream> stream;
    THROW_IF_FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.put()));
    wil::com_ptr<IWICBitmapEncoder> encoder;
    THROW_IF_FAILED(imaging()->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()));
    THROW_IF_FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    wil::com_ptr<IWICBitmapFrameEncode> frame;
    THROW_IF_FAILED(encoder->CreateNewFrame(frame.put(), nullptr));
    THROW_IF_FAILED(frame->Initialize(nullptr));
    THROW_IF_FAILED(frame->SetSize(w, h));
    auto format = GUID_WICPixelFormat24bppBGR;
    THROW_IF_FAILED(frame->SetPixelFormat(&format));
    constexpr UINT band = 64;
    std::vector<BYTE> rows(size_t(w) * 3 * band);
    for (size_t i = 0; i < rows.size(); i += 3) {
        rows[i] = static_cast<BYTE>(c.b);
        rows[i + 1] = static_cast<BYTE>(c.g);
        rows[i + 2] = static_cast<BYTE>(c.r);
    }
    for (UINT y = 0; y < h; y += band) {
        const UINT count = std::min(band, h - y);
        THROW_IF_FAILED(frame->WritePixels(count, w * 3, w * 3 * count, rows.data()));
    }
    THROW_IF_FAILED(frame->Commit());
    THROW_IF_FAILED(encoder->Commit());
    auto input = take(IByteStream::fromCom(stream.get()));
    return take(input->read(0, input->size()));
}
// A PNG that claims another size; the IHDR checksum is fixed so that the size is the only thing wrong.
Buffer claiming(Buffer png, UINT w, UINT h) {
    putBE(png, 16, w);
    putBE(png, 20, h);
    putBE(png, 29, crc32(Bytes(png).subspan(12, 17)));
    return png;
}
size_t firstCentralEntry(Bytes zip) {
    const auto at = chars(zip).find(std::string_view("PK\1\2", 4));
    CHECK(at != std::string_view::npos);
    return at;
}
}

// ---- The cover ------------------------------------------------------------------------------------------------
EVE_TEST(comic_cbz_cover_is_the_first_page_in_natural_order) {
    if (!available()) return;
    const auto pages = threePages();
    const auto shown = show(".cbz", cbz(pages));
    CHECK(coverIs(shown, red));
    CHECK(shown.thumbnail.width * 3 == shown.thumbnail.height * 2);   // the 2:3 shape of the page, not a square
    const auto& p = shown.properties;
    CHECK(p.files == 3 && p.width == 40 && p.height == 60 && p.bytes == sizeOf(pages));
    CHECK(detail(p, L"Format") == L"ZIP" && detail(p, L"Pages") == L"3" && detail(p, L"Cover") == L"<missing>");
    CHECK(p.comment.starts_with(L"3 pages | "));
    CHECK(show(".cbz", cbz({{"only.png", page(blue)}})).properties.comment.starts_with(L"1 page | "));
}

EVE_TEST(comic_cbz_preview_draws_the_cover_and_the_metadata) {
    if (!available()) return;
    const auto shown = show(".cbz", cbz(withInfo(comicInfo(standardInfo()))));
    CHECK(shown.preview.width == 400 && shown.preview.height == 400);
    CHECK(countColour(shown.preview, red) > 4000);   // the 40x60 cover, enlarged
    CHECK(countColour(shown.preview, green) < 1000 && countColour(shown.preview, blue) < 1000);
    CHECK(colors(shown.preview, 200) > 40);   // the header, the rows and their text
}

EVE_TEST(comic_cbz_ignores_finder_and_explorer_clutter) {
    if (!available()) return;
    auto pages = threePages();
    pages.emplace_back("__MACOSX/Page 0.png", page(yellow));
    pages.emplace_back("__MACOSX/._Page 1.png", page(yellow));
    pages.emplace_back("._Page 0.png", page(yellow));
    pages.emplace_back("Chapter/__macosx/0.png", page(yellow));
    pages.emplace_back("Thumbs.db", buffer("thumbnail cache"));
    pages.emplace_back(".DS_Store", buffer("finder"));
    const auto shown = show(".cbz", cbz(pages));
    CHECK(shown.properties.files == 3 && shown.properties.bytes == sizeOf(threePages()));
    CHECK(coverIs(shown, red) && countColour(shown.preview, yellow) < 1000);
}

EVE_TEST(comic_cbz_orders_pages_across_folders_and_formats) {
    if (!available()) return;
    Entries pages{{"Chapter 10/02.png", page(green)}, {"Chapter 2/10.png", page(blue)}, {"Chapter 2/", {}},
                  {"Chapter 2/9.jpg", solidJpeg(40, 60, 90)}, {"readme.txt", buffer("read me")}};
    const auto first = show(".cbz", cbz(pages));
    CHECK(first.properties.files == 3);
    CHECK(coverIs(first, gray, 8));   // 9 before 10, and chapter 2 before chapter 10
    pages.erase(pages.begin() + 3);
    const auto second = show(".cbz", cbz(pages));
    CHECK(second.properties.files == 2 && coverIs(second, blue));
    pages.erase(pages.begin() + 1);
    CHECK(coverIs(show(".cbz", cbz(pages)), green));
}

EVE_TEST(comic_cbz_handles_unicode_names) {
    if (!available()) return;
    const Entries pages{{"第10話/001.png", page(blue)}, {"第2話/002.png", page(green)}, {"第1話/001.png", page(red)},
                        {"表紙 ★.txt", buffer("cover")}};
    const auto shown = show(".cbz", cbz(pages));
    CHECK(shown.properties.files == 3 && coverIs(shown, red));
}

EVE_TEST(comic_cbz_deflated_and_stored_pages_decode) {
    if (!available()) return;
    const Entries pages{{"1.bmp", bmp(red, 64, 64)}, {"2.bmp", bmp(green, 64, 64)}};
    const auto stored = cbz(pages, true), deflated = cbz(pages, false);
    CHECK(deflated.size() * 4 < stored.size());
    for (const auto* zip : {&stored, &deflated}) {
        const auto shown = show(".cbz", *zip);
        CHECK(coverIs(shown, red) && shown.properties.files == 2 && shown.properties.width == 64);
    }
}

EVE_TEST(comic_cbz_large_covers_are_scaled_down_and_tiny_ones_still_render) {
    if (!available()) return;
    const auto large = show(".cbz", cbz({{"1.png", bigPng(red, 2100, 3000)}}));
    CHECK(large.properties.width == 2100 && large.properties.height == 3000);
    CHECK(coverIs(large, red) && large.thumbnail.height == 96 && std::abs(int(large.thumbnail.width) - 67) <= 1);
    CHECK(countColour(large.preview, red) > 4000);
    // The card enlarges a cover three times at most, so a single pixel stays a handful of pixels.
    const auto tiny = show(".cbz", cbz({{"1.png", page(green, 1, 1)}}));
    CHECK(tiny.properties.width == 1 && tiny.properties.height == 1);
    CHECK(coverIs(tiny, green) && countColour(tiny.preview, green) > 0);
}

EVE_TEST(comic_cbz_cover_skips_pages_that_cannot_be_decoded) {
    if (!available()) return;
    const auto png = page(blue, 64, 64), jpeg = solidJpeg(64, 64), picture = bmp(blue, 64, 64);
    const Buffer headerOnly(png.begin(), png.begin() + 33), cutJpeg(jpeg.begin(), jpeg.begin() + 100),
        cutBmp(picture.begin(), picture.begin() + 5000), garbage = buffer("this is not a picture");
    const auto skipped = show(".cbz", cbz({{"1.png", garbage}, {"2.png", headerOnly}, {"3.png", page(green)}}));
    CHECK(coverIs(skipped, green) && skipped.properties.files == 3);
    CHECK(detail(skipped.properties, L"Cover") == L"<missing>");

    // Three candidates are tried; a valid fourth page is not the cover, and the card says why.
    for (const auto* third : {&cutJpeg, &cutBmp}) {
        const auto none = show(".cbz", cbz({{"1.png", garbage}, {"2.png", headerOnly}, {"3.png", *third}, {"4.png", page(green)}}));
        CHECK(none.properties.files == 4 && none.properties.width == 0);
        CHECK(detail(none.properties, L"Cover") == L"Not available: the first page cannot be decoded");
        CHECK(countColour(none.preview, green) < 1000);
    }
}

EVE_TEST(comic_cbz_cover_skips_pages_that_declare_a_huge_size) {
    if (!available()) return;
    const auto huge = claiming(page(blue), 8000, 8000);   // 64 million pixels, far above the limit
    CHECK(!decodeImage(huge));
    const auto shown = show(".cbz", cbz({{"1.png", huge}, {"2.png", page(green)}}));
    CHECK(coverIs(shown, green) && shown.properties.files == 2 && shown.properties.width == 40);
}

EVE_TEST(comic_cbz_oversized_declared_page_is_not_extracted) {
    if (!available()) return;
    auto zip = cbz({{"1.png", page(red)}, {"2.png", page(green)}, {"3.png", page(blue)}});
    put(zip, firstCentralEntry(zip) + 24, 0x7FFFFFF0);   // the first page claims to be 2 GiB
    const auto shown = show(".cbz", zip);
    CHECK(coverIs(shown, green) && shown.properties.files == 3 && shown.properties.bytes > 0x7FFFFFF0);
}

EVE_TEST(comic_cbz_without_pages_says_so) {
    if (!available()) return;
    Buffer emptyZip(22);
    put(emptyZip, 0, 0x06054B50);
    const std::vector<Buffer> zips{cbz({{"readme.txt", buffer("no pictures here")}, {"dir/", {}}}), emptyZip};
    for (const auto& zip : zips) {
        const auto shown = show(".cbz", zip);
        CHECK(shown.properties.files == 0 && shown.properties.comment == L"0 pages | 0 B");
        CHECK(detail(shown.properties, L"Note") == L"No pages found" && detail(shown.properties, L"Cover") == L"<missing>");
        CHECK(detail(shown.properties, L"Pages") == L"0");
    }
    // The metadata is still shown when there is nothing to draw.
    const auto only = show(".cbz", cbz({{"ComicInfo.xml", buffer(comicInfo(standardInfo()))}}));
    expectStandardInfo(only.properties);
    CHECK(only.properties.files == 0 && detail(only.properties, L"Note") == L"No pages found");
}

// ---- ComicInfo.xml ----------------------------------------------------------------------------------------------
EVE_TEST(comic_info_reads_every_field) {
    if (!available()) return;
    const auto properties = readInfo(
        comicInfo(standardInfo(), "  <PageCount>99</PageCount>\n  <Web>https://example.org</Web>\n"));
    expectStandardInfo(properties);
    CHECK((labels(properties) == std::vector<std::wstring>{L"Format", L"Series", L"Number", L"Title", L"Writer",
                                                           L"Publisher", L"Year", L"Pages", L"Genre", L"Summary"}));
    CHECK(detail(properties, L"Pages") == L"3");   // the pages found, not the PageCount the file claims
    expectNoInfo(props(".cbz", cbz(threePages())));
}

EVE_TEST(comic_info_decodes_entities_and_tidies_text) {
    if (!available()) return;
    const auto properties = readInfo(comicInfo({.series = "Caf&#233;",
                                                .title = "Ada &amp; Grace &lt;3",
                                                .writer = "<![CDATA[Tom & Jerry <3]]>",
                                                .summary = "  First   line\n\n  second\tline  "}));
    CHECK(detail(properties, L"Series") == L"Café" && detail(properties, L"Title") == L"Ada & Grace <3");
    CHECK(detail(properties, L"Writer") == L"Tom & Jerry <3");
    CHECK(detail(properties, L"Summary") == L"First line second line");
}

EVE_TEST(comic_info_limits_long_and_hostile_text) {
    if (!available()) return;
    const auto properties = readInfo(comicInfo({.title = std::string(300, 'T'),
                                                .writer = "Bob\xE2\x80\xAE" "evil\xE2\x80\x8F" "end",
                                                .publisher = "A\x7f" "B",
                                                .summary = std::string(700, 's')}));
    CHECK(detail(properties, L"Title") == std::wstring(200, L'T') + L"…");
    CHECK(detail(properties, L"Summary") == std::wstring(600, L's') + L"…");
    CHECK(detail(properties, L"Writer") == L"Bob?evil?end" && detail(properties, L"Publisher") == L"A?B");
}

EVE_TEST(comic_info_reads_only_the_children_of_the_root) {
    if (!available()) return;
    const auto properties = readInfo(
        "<ComicInfo xmlns:ci=\"urn:example\">"
        "<Pages><Page Image=\"0\"><Title>inner</Title></Page></Pages>"
        "<Other><Series>Nested</Series></Other>"
        "<Series>Top</Series><Series>Second</Series><Genre/><Genre>Real</Genre><ci:Writer>Prefixed</ci:Writer>"
        "<Year></Year><Year>2001</Year>"
        "</ComicInfo>");
    CHECK(detail(properties, L"Series") == L"Top" && detail(properties, L"Title") == L"<missing>");
    CHECK(detail(properties, L"Genre") == L"Real" && detail(properties, L"Writer") == L"Prefixed");
    CHECK(detail(properties, L"Year") == L"2001");
}

EVE_TEST(comic_info_is_found_by_name_and_depth) {
    if (!available()) return;
    const auto seriesOf = [](std::initializer_list<std::pair<const char*, const char*>> files) {
        auto pages = threePages();
        for (const auto& [name, series] : files) pages.emplace_back(name, buffer(comicInfo({.series = series})));
        return detail(props(".cbz", cbz(pages)), L"Series");
    };
    CHECK(seriesOf({{"a/b/ComicInfo.xml", "Deep"}, {"a/comicinfo.XML", "Shallow"}}) == L"Shallow");
    CHECK(seriesOf({{"a/ComicInfo.xml", "First"}, {"b/ComicInfo.xml", "Second"}}) == L"First");
    CHECK(seriesOf({{"x\\y\\COMICINFO.XML", "Backslashes"}}) == L"Backslashes");
    CHECK(seriesOf({{"MyComicInfo.xml", "No"}, {"ComicInfo.xml.bak", "No"}, {"info.xml", "No"}}) == L"<missing>");
}

EVE_TEST(comic_info_broken_xml_keeps_what_was_read) {
    if (!available()) return;
    std::string deep = "<ComicInfo><Title>Early</Title>";
    for (int i = 0; i < 100; ++i) deep += "<a>";
    std::string junk(300, '\0');
    std::mt19937 rng(5);
    for (auto& c : junk) c = static_cast<char>(rng());
    const std::string bomb =
        "<?xml version=\"1.0\"?><!DOCTYPE lolz [<!ENTITY a \"aaaaaaaaaa\"><!ENTITY b \"&a;&a;&a;&a;&a;&a;&a;&a;&a;&a;\">]>"
        "<ComicInfo><Title>&b;</Title></ComicInfo>";
    const std::string big = "<ComicInfo><Title>Big</Title>" + std::string(MiB + 1, ' ') + "</ComicInfo>";
    const std::vector<std::pair<std::string, std::wstring>> cases{
        {"<ComicInfo><Title>Kept</Title><Series>Half", L"Kept"},   // cut in the middle of an element
        {"<ComicInfo><Title>Kept</Title></Wrong>", L"Kept"},       // mismatched end tag
        {"", L"<missing>"},
        {junk, L"<missing>"},
        {bomb, L"<missing>"},   // the DTD is refused, so no entity is ever expanded
        {big, L"<missing>"},    // above the 1 MiB limit
        {deep, L"Early"}};      // deeper than the parser allows, after the Title
    for (const auto& [xml, title] : cases) {
        const auto shown = show(".cbz", cbz(withInfo(xml), false));
        CHECK(detail(shown.properties, L"Title") == title);
        CHECK(shown.properties.files == 3 && coverIs(shown, red));
    }
}

EVE_TEST(comic_cbz_is_translated) {
    if (!available()) return;
    const auto shown = show(".cbz", cbz(withInfo(comicInfo(standardInfo()))), true);
    const auto& p = shown.properties;
    CHECK(detail(p, L"Série") == L"Space Rangers" && detail(p, L"Numéro") == L"12");
    CHECK(detail(p, L"Titre") == L"The Final Frontier" && detail(p, L"Scénariste") == L"Ada Lovelace");
    CHECK(detail(p, L"Éditeur") == L"Boom Studios" && detail(p, L"Année") == L"2016");
    CHECK(detail(p, L"Résumé") == L"Rangers meet the stars.");
    CHECK(detail(p, L"Series") == L"<missing>" && detail(p, L"Summary") == L"<missing>");
    CHECK(p.comment.starts_with(L"3 pages | "));
    CHECK(detail(props(".cbz", cbz({{"1.png", buffer("not a picture")}}), true), L"Couverture") ==
          L"Non disponible : la première page ne peut pas être décodée");
    CHECK(detail(props(".cbz", cbz({{"notes.txt", buffer("x")}}), true), L"Remarque") == L"Aucune page trouvée");
}

EVE_TEST(comic_cbz_two_thousand_pages_within_the_budget) {
    if (!available()) return;
    const Buffer first = page(red, 8, 8), other = page(green, 8, 8);
    Entries pages;
    for (int n = 2000; n >= 1; --n) pages.emplace_back(std::format("p{:04}.png", n), n == 1 ? first : other);
    const auto zip = cbz(pages);
    const Stopwatch watch;
    const auto shown = show(".cbz", zip);
    CHECK(shown.properties.files == 2000 && coverIs(shown, red));
    CHECK(watch.ms() < 3000);
}

// ---- Content checks ---------------------------------------------------------------------------------------------
EVE_TEST(comic_probe_rejects_other_content) {
    if (!available()) return;
    const std::vector<Buffer> samples{buffer("just some text\n"), page(red), Buffer(1024), buffer("PK"), buffer("Rar!"),
                                      Buffer(600, std::byte{'A'}), buffer(std::string_view("PK\3", 3))};
    for (const char* ext : {".cbz", ".cbr", ".cb7", ".cbt"})
        for (const auto& sample : samples) CHECK(refusal(ext, sample) == "Content does not match extension");
}

EVE_TEST(comic_container_is_detected_by_content) {
    if (!available()) return;
    const auto cover = asText(page(red));
    const auto zip = cbz({{"1.png", page(red)}});
    const auto tar = tarArchive({{.name = "1.png", .data = cover}});
    const auto rar5Comic = rar5({{.name = "1.png", .data = cover}}).data;
    const auto rar4Comic = rar4({{.name = "1.png", .data = cover}}).data;
    const std::vector<std::pair<Bytes, std::wstring>> containers{{zip, L"ZIP"},
                                                                   {tar, L"TAR"},
                                                                   {rar5Comic, L"RAR5"},
                                                                   {rar4Comic, L"RAR4"},
                                                                   {blob(comicSevenCopy), L"7z"},
                                                                   {blob(comicSeven), L"7z"}};
    for (const char* ext : {".cbz", ".cbr", ".cb7", ".cbt"}) {
        for (const auto& [data, format] : containers) {
            const auto p = props(ext, data);
            CHECK(detail(p, L"Format") == format);
            CHECK(p.width == 40 && p.files >= 1);   // and the cover was read through that container
        }
    }
}

EVE_TEST(comic_cbz_survives_truncation_and_fuzzing) {
    if (!available()) return;
    const auto slim = cbz(withInfo(comicInfo(standardInfo()), {{"1.png", page(red, 8, 8)}, {"2.png", page(green, 8, 8)}}));
    exerciseCuts(".cbz", slim);
    fuzz(".cbz", slim, 32);
    fuzz(".cbz", cbz(withInfo(comicInfo(standardInfo())), false), 32, 11);
    CHECK(failure(".cbz", Bytes(slim).first(slim.size() - 10)) == "Invalid ZIP archive");
}
