#include "harness.h"

// Krita, OpenRaster and Figma files (ZipImageHandler): the embedded picture becomes the thumbnail, the XML / JSON
// inside becomes the properties. Fixtures are built in memory; nothing here touches the disk.
namespace {
using namespace tests;
using namespace eve;

using Entries = std::vector<std::pair<std::string, Buffer>>;

constexpr UINT crimson = 0xc8283c, teal = 0x1e9c8f, amber = 0xe8a317;

std::wstring detail(const Properties& p, std::wstring_view label) {
    for (const auto& [key, value] : p.details)
        if (key == label) return value;
    return L"<missing>";
}
bool has(const Properties& p, std::wstring_view label) { return detail(p, label) != L"<missing>"; }

// CPU time of the calling thread: unlike the wall clock it does not grow while other processes compete for the machine.
double cpuSeconds() {
    FILETIME created, exited, kernel, user;
    GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user);
    const auto ticks = [](FILETIME t) { return static_cast<double>((uint64_t{t.dwHighDateTime} << 32) | t.dwLowDateTime) / 1e7; };
    return ticks(kernel) + ticks(user);
}

// The centre of a thumbnail shows the embedded picture; the file-type badge sits in a corner.
bool centreIs(const Document& d, UINT rgb, UINT side = 200) {
    const auto image = take(d.handler->render_thumbnail(d, side));
    const auto px = pixel(image, image.width / 2, image.height / 2);
    return px[0] == (rgb & 255) && px[1] == ((rgb >> 8) & 255) && px[2] == ((rgb >> 16) & 255) && px[3] == 255;
}
bool refused(const std::string& ext, const Buffer& file) {
    return !HandlerRegistry{}.open(ext, take(IByteStream::fromMemory(file)));
}
// Opens a file that the probe accepts but whose content is unusable: both properties and thumbnails must fail cleanly.
bool unusable(const std::string& ext, const Buffer& file) {
    auto stream = IByteStream::fromMemory(file);
    if (!stream) return true;
    auto d = HandlerRegistry{}.open(ext, *stream);
    if (!d) return true;
    return !d->handler->read_properties(*d) && !d->handler->render_thumbnail(*d, 96) && !d->handler->render_preview(*d, 96);
}

struct KritaImage {
    std::string space = "RGBA", width = "2480", height = "3508", name = "Unnamed";
    int layers = 2;
};
std::string kritaMain(const KritaImage& image) {
    std::string xml = R"xml(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE DOC PUBLIC '-//KDE//DTD krita 2.0//EN' 'http://www.calligra.org/DTD/krita-2.0.dtd'>
<DOC xmlns="http://www.calligra.org/DTD/krita" kritaVersion="5.2.2" editor="Krita" syntaxVersion="2.0">
 <IMAGE mime="application/x-kra" name=")xml";
    xml += image.name + "\" width=\"" + image.width + "\" height=\"" + image.height + "\" colorspacename=\"" +
           image.space + "\" x-res=\"300\" y-res=\"300\">\n  <layers>\n";
    for (int i = 1; i <= image.layers; ++i) xml += std::format("   <layer name=\"Layer {}\" nodetype=\"paintlayer\"/>\n", i);
    return xml + "  </layers>\n </IMAGE>\n</DOC>";
}
constexpr std::string_view kritaInfo = R"xml(<?xml version="1.0" encoding="UTF-8"?>
<document-info xmlns="http://www.calligra.org/DTD/document-info">
 <about>
  <title>Sunset</title>
  <description>Evening study</description>
  <initial-creator>Unknown</initial-creator>
  <date>2024-05-02T10:20:30</date>
  <creation-date>2024-05-01T08:00:00</creation-date>
 </about>
 <author>
  <full-name>Ada Lovelace</full-name>
 </author>
</document-info>)xml";

Buffer krita(Entries extra = {}, const KritaImage& image = {}, bool store = false, std::string_view info = kritaInfo) {
    Entries entries{{"mimetype", buffer("application/x-krita")}, {"maindoc.xml", buffer(kritaMain(image))},
                    {"documentinfo.xml", buffer(info)}};
    for (auto& entry : extra) entries.push_back(std::move(entry));
    return packZipBytes(entries, store);
}

constexpr std::string_view oraStack = R"xml(<?xml version="1.0" encoding="UTF-8"?>
<image w="1200" h="800" xres="72" yres="72" version="0.0.3">
 <stack>
  <layer name="Ink" src="data/ink.png"/>
  <stack name="Colours"><layer name="Flats" src="data/flats.png"/></stack>
  <layer name="Sketch" src="data/sketch.png"/>
 </stack>
</image>)xml";
Buffer openRaster(Entries extra, std::string_view stack = oraStack, std::string_view mime = "image/openraster") {
    Entries entries{{"mimetype", buffer(mime)}, {"stack.xml", buffer(stack)}};
    for (auto& entry : extra) entries.push_back(std::move(entry));
    return packZipBytes(entries, true);
}

constexpr std::string_view figmaMeta = R"json({"client_meta":{"background_color":{"r":1,"g":1,"b":1,"a":1},"thumbnail_size":{"width":400,"height":225}},"file_name":"Landing page","developer_related_links":[],"exported_at":"2024-03-01T12:00:00.000Z"})json";
Buffer figma(Entries extra, std::string_view meta = figmaMeta) {
    Entries entries{{"canvas.fig", buffer("fig-kiwi")}, {"meta.json", buffer(meta)}};
    for (auto& entry : extra) entries.push_back(std::move(entry));
    return packZipBytes(entries);
}
Buffer kiwi(std::string_view magic = "fig-kiwi", uint32_t version = 20) {
    Buffer file = buffer(magic);
    file.resize(8 + 4 + 64);
    put(file, 8, version);
    return file;
}
std::string matlabHeader(std::string_view text) {
    std::string header(text);
    header.resize(116, ' ');
    return header + std::string(12, '\0');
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

// Shrinks the size an entry declares in the central directory, as a damaged or forged archive would.
Buffer shrinkEntry(Buffer zip, std::string_view name, uint32_t size) {
    const std::string_view all(reinterpret_cast<const char*>(zip.data()), zip.size());
    for (size_t at = all.find("PK\x01\x02"); at != all.npos; at = all.find("PK\x01\x02", at + 4)) {
        if (all.substr(at + 46, number(zip, at + 28, 2, true)) != name) continue;
        put(zip, at + 20, size);
        put(zip, at + 24, size);
        return zip;
    }
    throw std::runtime_error("entry not found");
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
}

// ---- Krita ----------------------------------------------------------------------------------------------------
EVE_TEST(zipimage_krita_shows_the_preview_and_lists_the_metadata) {
    const auto file = krita({{"preview.png", solidPng(256, 128, crimson)}, {"mergedimage.png", solidPng(512, 256, teal)}});
    auto d = openEnglish(".kra", file);
    CHECK(d.handler->name() == "ZipImageHandler");
    CHECK(centreIs(d, crimson));   // preview.png is preferred: it is the small one
    const auto p = take(d.handler->read_properties(d));
    CHECK(p.width == 2480 && p.height == 3508 && p.channels == 4);
    CHECK(p.comment == L"Sunset \u2014 Ada Lovelace");
    CHECK(detail(p, L"Title") == L"Sunset");
    CHECK(detail(p, L"Author") == L"Ada Lovelace");
    CHECK(detail(p, L"Description") == L"Evening study");
    CHECK(detail(p, L"Dimensions") == L"2480 \u00d7 3508");
    CHECK(detail(p, L"Layers") == L"2");
    CHECK(detail(p, L"Colour space") == L"RGB \u00b7 8-bit");
    CHECK(detail(p, L"Resolution") == L"300 dpi");
    CHECK(detail(p, L"Created") == L"2024-05-01 08:00");
    CHECK(detail(p, L"Modified") == L"2024-05-02 10:20");
    CHECK(detail(p, L"Application") == L"Krita 5.2.2");
    CHECK(p.details.front().first == L"Title");
    validate(take(d.handler->render_preview(d, 256)), 256);
}
EVE_TEST(zipimage_krita_uses_the_merged_image_without_a_preview) {
    const auto file = krita({{"mergedimage.png", solidPng(300, 200, teal)}});
    auto d = openEnglish(".kra", file);
    CHECK(centreIs(d, teal));
    const auto stored = krita({{"mergedimage.png", solidPng(300, 200, amber)}}, {}, true);
    auto s = openEnglish(".kra", stored);   // a stored (uncompressed) mimetype is the usual case
    CHECK(centreIs(s, amber));
}
EVE_TEST(zipimage_krita_colour_spaces) {
    // The ids are Krita's own (its 8-bit CMYK is plain "CMYK", its plain "LABA" is 16-bit); "CMYKA" and "YCBCRA" are tolerated.
    struct Case { const char* name; UINT channels; const wchar_t* shown; };
    for (const auto& c : std::initializer_list<Case>{
             {"RGBA", 4, L"RGB \u00b7 8-bit"}, {"RGBA16", 4, L"RGB \u00b7 16-bit"},
             {"RGBAF16", 4, L"RGB \u00b7 16-bit float"}, {"RGBAF32", 4, L"RGB \u00b7 32-bit float"},
             {"GRAYA", 2, L"Grayscale \u00b7 8-bit"}, {"GRAYAF32", 2, L"Grayscale \u00b7 32-bit float"},
             {"CMYK", 5, L"CMYK \u00b7 8-bit"}, {"CMYKAU16", 5, L"CMYK \u00b7 16-bit"},
             {"CMYKAF32", 5, L"CMYK \u00b7 32-bit float"}, {"CMYKA", 5, L"CMYK \u00b7 8-bit"},
             {"LABA", 4, L"Lab \u00b7 16-bit"}, {"LABAU8", 4, L"Lab \u00b7 8-bit"},
             {"XYZA8", 4, L"XYZ \u00b7 8-bit"}, {"XYZAF32", 4, L"XYZ \u00b7 32-bit float"},
             {"YCBCRA8", 4, L"YCbCr \u00b7 8-bit"}, {"YCBCRAU16", 4, L"YCbCr \u00b7 16-bit"},
             {"YCBCRA", 4, L"YCbCr \u00b7 8-bit"}, {"SOMETHINGELSE", 0, L"SOMETHINGELSE"},
             {"LABYRINTH", 0, L"LABYRINTH"}}) {
        const auto file = krita({}, {.space = c.name});
        auto d = openEnglish(".kra", file);
        const auto p = take(d.handler->read_properties(d));
        CHECK(p.channels == c.channels);
        CHECK(detail(p, L"Colour space") == c.shown);
    }
}
EVE_TEST(zipimage_krita_french_labels) {
    const auto file = krita({{"preview.png", solidPng(64, 64, crimson)}}, {.space = "RGBAF16"});
    auto d = openFrench(".kra", file);
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Titre") == L"Sunset");
    CHECK(detail(p, L"Auteur") == L"Ada Lovelace");
    CHECK(detail(p, L"Calques") == L"2");
    CHECK(detail(p, L"Espace colorim\u00e9trique") == L"RVB \u00b7 16 bits flottants");
    CHECK(detail(p, L"R\u00e9solution") == L"300 dpi");
    CHECK(detail(p, L"Cr\u00e9ation") == L"2024-05-01 08:00");
    CHECK(detail(p, L"Modification") == L"2024-05-02 10:20");
    CHECK(!has(p, L"Layers") && !has(p, L"Author") && !has(p, L"Colour space"));
    const auto gray = krita({}, {.space = "GRAYA"});
    auto g = openFrench(".kra", gray);
    CHECK(detail(take(g.handler->read_properties(g)), L"Espace colorim\u00e9trique") == L"Niveaux de gris \u00b7 8 bits");
}
EVE_TEST(zipimage_krita_ignores_placeholder_metadata) {
    const auto info = R"xml(<document-info><about><title></title><initial-creator>Grace Hopper</initial-creator></about>
<author><full-name>Unknown</full-name></author></document-info>)xml";
    const auto file = krita({}, {.name = "Unnamed"}, false, info);
    auto d = openEnglish(".kra", file);
    const auto p = take(d.handler->read_properties(d));
    CHECK(!has(p, L"Title"));
    CHECK(detail(p, L"Author") == L"Grace Hopper");
    CHECK(p.comment == L"Grace Hopper");
    const auto named = krita({}, {.name = "Poster 3"}, false, "<document-info/>");
    auto n = openEnglish(".kra", named);
    const auto np = take(n.handler->read_properties(n));
    CHECK(detail(np, L"Title") == L"Poster 3");
    CHECK(!has(np, L"Author"));
    const auto bare = packZipBytes({{"mimetype", buffer("application/x-krita")}, {"maindoc.xml", buffer("<DOC><IMAGE/></DOC>")}});
    auto b = openEnglish(".kra", bare);
    const auto bp = take(b.handler->read_properties(b));
    CHECK(bp.comment == L"Krita document" && bp.width == 0 && !has(bp, L"Dimensions"));
}
EVE_TEST(zipimage_krita_rejects_absurd_dimensions) {
    for (const auto& [w, h] : std::initializer_list<std::pair<const char*, const char*>>{
             {"0", "100"}, {"100", "0"}, {"1000001", "10"}, {"99999999999999999999", "10"}, {"-5", "10"}, {"ten", "10"}, {"", ""}}) {
        const auto file = krita({}, {.width = w, .height = h});
        auto d = openEnglish(".kra", file);
        const auto p = take(d.handler->read_properties(d));
        CHECK(p.width == 0 && p.height == 0 && !has(p, L"Dimensions"));
        CHECK(has(p, L"Layers"));   // the rest of the file is still described
    }
    const auto three = krita({}, {.layers = 3});
    auto d = openEnglish(".kra", three);
    CHECK(detail(take(d.handler->read_properties(d)), L"Layers") == L"3");
}
EVE_TEST(zipimage_krita_without_a_usable_picture_is_a_card) {
    const auto none = krita();
    auto d = openEnglish(".kra", none);
    const auto p = take(d.handler->read_properties(d));
    CHECK(p.comment == L"Sunset \u2014 Ada Lovelace");
    const auto thumb = take(d.handler->render_thumbnail(d, 128));
    validate(thumb, 128);
    CHECK(colors(thumb) > 2);   // the labelled type icon, not a blank square
    validate(take(d.handler->render_preview(d, 300)), 300);

    const auto broken = krita({{"preview.png", buffer("this is not a PNG at all, just text padded out")},
                               {"mergedimage.png", Buffer(64, std::byte{0})}});
    auto b = openEnglish(".kra", broken);
    CHECK(take(b.handler->read_properties(b)).comment == L"Sunset \u2014 Ada Lovelace");
    validate(take(b.handler->render_thumbnail(b, 128)), 128);
    validate(take(b.handler->render_preview(b, 256)), 256);

    const auto wide = krita({{"preview.png", fakePng(30000, 30000)}, {"mergedimage.png", fakePng(5000, 4000)},
                             {"layers/x.png", solidPng(8, 8, teal)}});
    auto w = openEnglish(".kra", wide);
    const auto wp = take(w.handler->read_properties(w));   // absurd pictures are skipped, never scaled or allocated
    CHECK(wp.width == 2480);
    validate(take(w.handler->render_thumbnail(w, 128)), 128);
    validate(take(w.handler->render_preview(w, 256)), 256);
    const auto next = krita({{"preview.png", fakePng(4097, 4096)}, {"mergedimage.png", solidPng(64, 64, amber)}});
    auto n = openEnglish(".kra", next);
    CHECK(centreIs(n, amber));   // an implausible preview is skipped in favour of the next candidate
}
EVE_TEST(zipimage_krita_rejects_other_content) {
    CHECK(refused(".kra", packZip({{"mimetype", "application/epub+zip"}, {"maindoc.xml", "<DOC><IMAGE/></DOC>"}}, true)));
    CHECK(refused(".kra", buffer("PK\x03\x04 but not really a zip, just text")));
    CHECK(refused(".kra", buffer("plain text pretending to be a painting")));
    // A ZIP without a mimetype entry is only judged once its content is read.
    CHECK(unusable(".kra", packZip({{"readme.txt", "hello"}, {"data.bin", "world"}})));
    CHECK(unusable(".ora", packZip({{"readme.txt", "hello"}})));
    CHECK(unusable(".fig", packZip({{"readme.txt", "hello"}})));
    // Krita identifies itself either by its mimetype or by a maindoc.xml that holds an IMAGE element.
    const auto plain = packZip({{"maindoc.xml", "<DOC><IMAGE name=\"x\" width=\"10\" height=\"20\" colorspacename=\"RGBA\"/></DOC>"}});
    auto d = openEnglish(".kra", plain);
    CHECK(take(d.handler->read_properties(d)).width == 10);
}
EVE_TEST(zipimage_generic_zip_mimetype_is_judged_by_the_content) {
    // Krita's own DSLR and texture templates declare "application/zip" as their mimetype.
    const auto stock = packZipBytes({{"mimetype", buffer("application/zip")}, {"maindoc.xml", buffer(kritaMain({}))},
                                     {"preview.png", solidPng(64, 32, teal)}}, true);
    auto d = openEnglish(".kra", stock);
    CHECK(centreIs(d, teal));
    CHECK(take(d.handler->read_properties(d)).width == 2480);
    const auto raster = packZipBytes({{"mimetype", buffer("application/zip")}, {"stack.xml", buffer(oraStack)},
                                      {"mergedimage.png", solidPng(40, 20, amber)}}, true);
    auto o = openEnglish(".ora", raster);
    CHECK(centreIs(o, amber));
    // Without the format's own markers the reader turns the same mimetype down.
    CHECK(unusable(".kra", packZip({{"mimetype", "application/zip"}, {"readme.txt", "hello"}}, true)));
    CHECK(unusable(".ora", packZip({{"mimetype", "application/zip"}, {"readme.txt", "hello"}}, true)));
}
EVE_TEST(zipimage_krita_reads_ranges_not_the_whole_file) {
    Entries extra;
    extra.emplace_back("preview.png", solidPng(128, 64, crimson));
    extra.emplace_back("layers/layer0", Buffer(24 * MiB, std::byte{7}));
    const auto stream = std::make_shared<CountingStream>(krita(std::move(extra), {}, true));
    auto d = take(HandlerRegistry{}.open(".kra", stream));
    d.language = take(Language::parse("en"));
    CHECK(detail(take(d.handler->read_properties(d)), L"Layers") == L"2");
    CHECK(centreIs(d, crimson));
    CHECK(stream->requested < 2 * MiB);
    CHECK(stream->size() > 24 * MiB);
}
EVE_TEST(zipimage_krita_ignores_oversized_and_forged_entries) {
    // Entries that inflate to 20 MiB: far more than an XML file or a preview may take.
    Entries bombs;
    bombs.emplace_back("preview.png", Buffer(20 * MiB, std::byte{0}));
    bombs.emplace_back("mergedimage.png", solidPng(64, 64, teal));
    const auto bomb = krita(std::move(bombs));
    Entries hostile;
    hostile.emplace_back("mimetype", buffer("application/x-krita"));
    hostile.emplace_back("maindoc.xml", Buffer(20 * MiB, std::byte{' '}));
    hostile.emplace_back("preview.png", Buffer(20 * MiB, std::byte{0}));
    hostile.emplace_back("mergedimage.png", solidPng(64, 64, amber));
    const auto plain = packZipBytes(hostile);
    CHECK(plain.size() < 200 * 1024);   // tiny on disk, huge once inflated
    auto d = openEnglish(".kra", bomb);
    CHECK(centreIs(d, teal));
    auto b = openEnglish(".kra", plain);
    const auto p = take(b.handler->read_properties(b));
    CHECK(p.width == 0 && !has(p, L"Dimensions") && !has(p, L"Layers"));   // the oversized XML is skipped
    CHECK(centreIs(b, amber));

    const auto forged = shrinkEntry(krita({{"preview.png", solidPng(64, 64, crimson)}, {"mergedimage.png", solidPng(64, 64, teal)}},
                                          {}, true), "preview.png", 5);
    auto f = openEnglish(".kra", forged);
    CHECK(centreIs(f, teal));   // the forged preview fails its CRC check, so the merged image takes over
}
EVE_TEST(zipimage_krita_survives_corrupt_archives) {
    const auto good = krita({{"preview.png", solidPng(64, 64, crimson)}});
    for (const size_t keep : {size_t(20), good.size() / 3, good.size() / 2, good.size() - 30, good.size() - 1}) {
        const Buffer cut(good.begin(), good.begin() + static_cast<ptrdiff_t>(keep));
        CHECK(refused(".kra", cut) || unusable(".kra", cut));
    }
    Buffer noDirectory = good;
    for (size_t i = noDirectory.size() - 22; i < noDirectory.size(); ++i) noDirectory[i] = std::byte{0};
    CHECK(unusable(".kra", noDirectory));
    CHECK(unusable(".kra", Buffer(good.begin(), good.begin() + 40)));

    Entries entries{{"mimetype", buffer("application/x-krita")}};
    for (int i = 0; i < 100'000; ++i) entries.emplace_back(std::format("layers/l{}", i), Buffer{});
    CHECK(unusable(".kra", packZipBytes(entries, true)));   // more entries than any real file has
}
EVE_TEST(zipimage_fuzz_krita_and_openraster) {
    const auto k = krita({{"preview.png", solidPng(64, 32, crimson)}, {"mergedimage.png", solidPng(64, 32, teal)}});
    fuzz(".kra", k, 40);
    fuzz(".kra", krita(), 24, 11);
    fuzz(".kra", krita({{"preview.png", solidPng(64, 32, crimson)}}, {}, true), 24, 23);
    fuzz(".ora", openRaster({{"Thumbnails/thumbnail.png", solidPng(64, 32, crimson)}}), 40);
}

// ---- OpenRaster -----------------------------------------------------------------------------------------------
EVE_TEST(zipimage_openraster_reads_the_stack_and_prefers_the_thumbnail) {
    const auto file = openRaster({{"mergedimage.png", solidPng(400, 300, teal)},
                                  {"Thumbnails/thumbnail.png", solidPng(256, 171, crimson)}});
    auto d = openEnglish(".ora", file);
    CHECK(centreIs(d, crimson));
    const auto p = take(d.handler->read_properties(d));
    CHECK(p.width == 1200 && p.height == 800 && p.channels == 4);
    CHECK(detail(p, L"Dimensions") == L"1200 \u00d7 800");
    CHECK(detail(p, L"Layers") == L"3");
    CHECK(detail(p, L"Layer names") == L"Ink, Flats, Sketch");
    CHECK(detail(p, L"Resolution") == L"72 dpi");
    CHECK(p.comment == L"OpenRaster image");
    CHECK(!has(p, L"Title"));
    auto f = openFrench(".ora", file);
    const auto fp = take(f.handler->read_properties(f));
    CHECK(detail(fp, L"Calques") == L"3" && detail(fp, L"Noms des calques") == L"Ink, Flats, Sketch");
    CHECK(fp.comment == L"Image OpenRaster");
}
EVE_TEST(zipimage_openraster_merged_image_and_long_layer_lists) {
    std::string stack = "<image w=\"64\" h=\"48\"><stack>";
    for (int i = 1; i <= 9; ++i) stack += std::format("<layer name=\"L{}\" src=\"data/{}.png\"/>", i, i);
    stack += "</stack></image>";
    const auto file = openRaster({{"mergedimage.png", solidPng(64, 48, amber)}}, stack);
    auto d = openEnglish(".ora", file);
    CHECK(centreIs(d, amber));
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Layers") == L"9");
    CHECK(detail(p, L"Layer names") == L"L1, L2, L3, L4, L5, L6, \u2026");
    CHECK(!has(p, L"Resolution"));
}
EVE_TEST(zipimage_openraster_checks_the_mimetype) {
    CHECK(refused(".ora", openRaster({}, oraStack, "application/x-krita")));
    CHECK(refused(".ora", openRaster({}, oraStack, "application/vnd.oasis.opendocument.text")));
    const auto noStack = packZip({{"mimetype", "image/openraster"}, {"mergedimage.png", "not needed"}}, true);
    auto d = openEnglish(".ora", noStack);
    const auto p = take(d.handler->read_properties(d));   // a bare OpenRaster container is still one
    CHECK(p.comment == L"OpenRaster image" && p.width == 0);
    const auto stackOnly = packZip({{"stack.xml", "<image w=\"10\" h=\"5\"><stack/></image>"}});
    auto s = openEnglish(".ora", stackOnly);
    CHECK(take(s.handler->read_properties(s)).height == 5);
}

// ---- Figma ----------------------------------------------------------------------------------------------------
EVE_TEST(zipimage_figma_shows_the_thumbnail_and_the_file_name) {
    const auto file = figma({{"thumbnail.png", solidPng(400, 225, crimson)}, {"images/a1b2c3", buffer("img")},
                             {"images/d4e5f6", buffer("img")}});
    auto d = openEnglish(".fig", file);
    CHECK(centreIs(d, crimson));
    const auto p = take(d.handler->read_properties(d));
    CHECK(p.comment == L"Landing page");
    CHECK(detail(p, L"Title") == L"Landing page");
    CHECK(detail(p, L"Images") == L"2");
    CHECK(detail(p, L"Exported") == L"2024-03-01 12:00");
    auto f = openFrench(".fig", file);
    const auto fp = take(f.handler->read_properties(f));
    CHECK(detail(fp, L"Titre") == L"Landing page" && detail(fp, L"Exportation") == L"2024-03-01 12:00");
}
EVE_TEST(zipimage_figma_tolerates_missing_or_hostile_metadata) {
    const auto withoutMeta = packZipBytes({{"canvas.fig", buffer("fig-kiwi")}, {"thumbnail.png", solidPng(64, 64, teal)}});
    auto d = openEnglish(".fig", withoutMeta);
    CHECK(centreIs(d, teal));
    CHECK(take(d.handler->read_properties(d)).comment == L"Figma document");
    auto f = openFrench(".fig", withoutMeta);
    CHECK(take(f.handler->read_properties(f)).comment == L"Document Figma");

    for (const std::string_view meta : {std::string_view("{not json"), std::string_view("[1,2,3]"), std::string_view("\"text\""),
                                       std::string_view(R"({"file_name":42,"exported_at":["x"]})"), std::string_view("")}) {
        const auto file = figma({{"thumbnail.png", solidPng(32, 32, amber)}}, meta);
        auto m = openEnglish(".fig", file);
        const auto p = take(m.handler->read_properties(m));
        CHECK(p.comment == L"Figma document" && !has(p, L"Title") && !has(p, L"Exported"));
        CHECK(centreIs(m, amber));
    }
    // Nesting is the classic way to exhaust a JSON parser: a document nested deeper than anything Figma writes is not
    // parsed at all, and neither is one too big to be real metadata.
    const auto read = [](const std::string& json) {
        auto m = openEnglish(".fig", figma({}, json));
        return take(m.handler->read_properties(m));
    };
    const auto nest = [](size_t levels) { return std::string(levels, '[') + std::string(levels, ']'); };
    const auto between = [&](size_t levels) {
        return read(R"({"file_name":"Kit","x":)" + nest(levels) + R"(,"exported_at":"2024-03-01T12:00:00Z"})");
    };
    const auto start = cpuSeconds();
    const auto within = between(15), beyond = between(16), bomb = between(30'000);   // the object itself is the first level
    CHECK(detail(within, L"Title") == L"Kit" && detail(within, L"Exported") == L"2024-03-01 12:00");
    CHECK(beyond.comment == L"Figma document" && !has(beyond, L"Title") && !has(beyond, L"Exported"));
    CHECK(bomb.comment == L"Figma document" && !has(bomb, L"Title"));
    CHECK(read(nest(400'000)).comment == L"Figma document");   // 800 KB
    CHECK(read(R"({"file_name":"Kit","pad":")" + std::string(70 * 1024, 'p') + R"("})").comment == L"Figma document");
    // Brackets inside strings are text, not nesting.
    CHECK(detail(read(R"({"file_name":"[[[[[[[[[[[[[[[[[[[[ \" {{{{{{{{{{{{{{{{{{{{","exported_at":"2024-03-01T12:00:00Z"})"),
                 L"Title").starts_with(L"[[[["));
    CHECK(cpuSeconds() - start < 4.0);   // a few milliseconds here; parsing a 400000-level document took eight seconds
    auto n = openEnglish(".fig", figma({}, nest(400'000)));
    validate(take(n.handler->render_thumbnail(n, 96)), 96);
    const auto longName = figma({}, R"({"file_name":")" + std::string(5000, 'n') + R"("})");
    auto l = openEnglish(".fig", longName);
    CHECK(take(l.handler->read_properties(l)).comment.size() < 300);
}
EVE_TEST(zipimage_figma_ignores_placeholder_export_dates) {
    // Tools that write deterministic archives stamp the DOS epoch; that is no export date worth showing.
    for (const std::string_view stamp : {"1980-01-01T00:00:00.000Z", "1970-01-01T00:00:00Z", "0001-01-01 00:00:00"}) {
        const auto file = figma({{"thumbnail.png", solidPng(32, 32, amber)}},
                                R"({"file_name":"Kit","exported_at":")" + std::string(stamp) + R"("})");
        auto d = openEnglish(".fig", file);
        const auto p = take(d.handler->read_properties(d));
        CHECK(detail(p, L"Title") == L"Kit" && !has(p, L"Exported"));
    }
    const auto real = figma({{"thumbnail.png", solidPng(32, 32, amber)}},
                            R"({"file_name":"Kit","exported_at":"1980-01-01T08:30:00.000Z"})");
    auto r = openEnglish(".fig", real);
    CHECK(detail(take(r.handler->read_properties(r)), L"Exported") == L"1980-01-01 08:30");
}
EVE_TEST(zipimage_figma_binary_files_and_matlab_figures_get_a_card) {
    const auto raw = kiwi();
    auto d = openEnglish(".fig", raw);
    const auto p = take(d.handler->read_properties(d));
    CHECK(p.comment == L"Figma document");
    CHECK(detail(p, L"Version") == L"20");
    CHECK(detail(p, L"Format") == L"Figma binary file");
    CHECK(has(p, L"Note"));
    validate(take(d.handler->render_thumbnail(d, 128)), 128);
    validate(take(d.handler->render_preview(d, 256)), 256);
    auto f = openFrench(".fig", raw);
    const auto fp = take(f.handler->read_properties(f));
    CHECK(fp.comment == L"Document Figma" && detail(fp, L"Format") == L"Fichier binaire Figma");
    CHECK(detail(fp, L"Remarque") == L"Ce fichier ne contient aucun aper\u00e7u");

    const auto jam = kiwi("fig-jam.", 7);
    auto j = openEnglish(".fig", jam);
    const auto jp = take(j.handler->read_properties(j));
    CHECK(jp.comment == L"FigJam document" && detail(jp, L"Format") == L"FigJam binary file" && detail(jp, L"Version") == L"7");

    const auto mat = buffer(matlabHeader("MATLAB 5.0 MAT-file, Platform: PCWIN64, Created on: Tue Jan 02 10:11:12 2024"));
    auto m = openEnglish(".fig", mat);
    const auto mp = take(m.handler->read_properties(m));
    CHECK(mp.comment == L"MATLAB figure");
    CHECK(detail(mp, L"Format") == L"MATLAB 5.0");
    CHECK(detail(mp, L"Platform") == L"PCWIN64");
    CHECK(detail(mp, L"Created") == L"Tue Jan 02 10:11:12 2024");
    validate(take(m.handler->render_thumbnail(m, 128)), 128);
    const auto hdf = buffer(matlabHeader("MATLAB 7.3 MAT-file, Platform: GLNXA64, Created on: Mon Feb 05 09:00:00 2024 HDF5 schema 1.00 ."));
    auto h = openEnglish(".fig", hdf);
    const auto hp = take(h.handler->read_properties(h));
    CHECK(detail(hp, L"Format") == L"MATLAB 7.3" && detail(hp, L"Created") == L"Mon Feb 05 09:00:00 2024");
    auto mf = openFrench(".fig", mat);
    CHECK(take(mf.handler->read_properties(mf)).comment == L"Figure MATLAB");
}
EVE_TEST(zipimage_fig_refuses_unrelated_files) {
    CHECK(refused(".fig", buffer("#FIG 3.2\nLandscape\nCenter\nInches\nLetter\n100.00\nSingle\n-2\n1200 2\n")));   // Xfig drawing
    CHECK(refused(".fig", buffer("just a text file")));
    CHECK(refused(".fig", Buffer(256, std::byte{0x41})));
    CHECK(refused(".fig", packZip({{"mimetype", "application/epub+zip"}}, true)));
    CHECK(refused(".kra", kiwi()));   // the kiwi and MATLAB cards belong to .fig only
    CHECK(refused(".ora", buffer(matlabHeader("MATLAB 5.0 MAT-file, Platform: PCWIN64"))));
    CHECK(unusable(".fig", packZip({{"notes.txt", "a zip that is not a Figma export"}})));
    CHECK(unusable(".fig", packZip({{"images/a", "x"}})));
    CHECK(unusable(".fig", Buffer(buffer("PK\x03\x04truncated"))));
}
EVE_TEST(zipimage_fuzz_figma) {
    fuzz(".fig", figma({{"thumbnail.png", solidPng(64, 32, crimson)}, {"images/a", buffer("x")}}), 40);
    fuzz(".fig", figma({}), 24, 5);
    fuzz(".fig", kiwi(), 24);
    fuzz(".fig", buffer(matlabHeader("MATLAB 5.0 MAT-file, Platform: PCWIN64, Created on: Tue Jan 02 10:11:12 2024")), 24);
}

// ---- iWork, Sketch, Adobe XD, Procreate, XMind, MuseScore, FreeCAD and LEGO Digital Designer ----------------------
namespace {
struct WorkFile {
    const char* extension;
    const char* picture;
    const wchar_t* kind;
    const wchar_t* french;
};
constexpr WorkFile workFiles[]{
    {".pages", "QuickLook/Thumbnail.png", L"Apple Pages document", L"Document Apple Pages"},
    {".numbers", "QuickLook/Thumbnail.png", L"Apple Numbers spreadsheet", L"Feuille de calcul Apple Numbers"},
    {".key", "preview.png", L"Apple Keynote presentation", L"Pr\u00e9sentation Apple Keynote"},
    {".sketch", "previews/preview.png", L"Sketch document", L"Document Sketch"},
    {".xd", "renditions/thumbnail.png", L"Adobe XD document", L"Document Adobe XD"},
    {".procreate", "QuickLook/Thumbnail.png", L"Procreate artwork", L"Illustration Procreate"},
    {".xmind", "Thumbnails/thumbnail.png", L"XMind mind map", L"Carte mentale XMind"},
    {".mscz", "Thumbnails/thumbnail.png", L"MuseScore score", L"Partition MuseScore"},
    {".fcstd", "thumbnails/Thumbnail.png", L"FreeCAD document", L"Document FreeCAD"},
    {".lxf", "IMAGE100.LIF", L"LEGO Digital Designer model", L"Mod\u00e8le LEGO Digital Designer"},
};
Buffer workFile(const WorkFile& work, Entries extra = {}) {
    Entries entries{{"document.xml", buffer("<document/>")}, {work.picture, solidPng(96, 64, teal)}};
    for (auto& entry : extra) entries.push_back(std::move(entry));
    return packZipBytes(entries);
}
}
EVE_TEST(zipimage_work_files_show_their_embedded_picture) {
    for (const auto& work : workFiles) {
        const auto file = workFile(work);
        auto d = openEnglish(work.extension, file);
        CHECK(d.handler->name() == "ZipImageHandler");
        CHECK(centreIs(d, teal));
        const auto p = take(d.handler->read_properties(d));
        CHECK(p.comment == work.kind);
        CHECK(detail(p, L"Format") == work.kind);
        CHECK(detail(p, L"Files") == L"2");
        CHECK(detail(p, L"Resolution") == L"96 \u00d7 64");
        validate(take(d.handler->render_preview(d, 256)), 256);
    }
}
EVE_TEST(zipimage_work_files_speak_french) {
    for (const auto& work : workFiles) {
        const auto file = workFile(work);
        auto d = openFrench(work.extension, file);
        const auto p = take(d.handler->read_properties(d));
        CHECK(p.comment == work.french);
        CHECK(detail(p, L"Fichiers") == L"2");
        CHECK(detail(p, L"R\u00e9solution") == L"96 \u00d7 64");
    }
}
EVE_TEST(zipimage_iwork_prefers_its_jpeg_thumbnail) {
    const auto file = packZipBytes({{"Index/Document.iwa", buffer("x")},
                                    {"preview.png", solidPng(64, 64, teal)},
                                    {"QuickLook/Thumbnail.jpg", solidJpeg(96, 64, 200)}});
    auto d = openEnglish(".pages", file);
    const auto image = take(d.handler->render_thumbnail(d, 200));
    const auto px = pixel(image, image.width / 2, image.height / 2);
    for (int c = 0; c < 3; ++c) CHECK(px[static_cast<size_t>(c)] >= 190 && px[static_cast<size_t>(c)] <= 210);
}
EVE_TEST(zipimage_work_files_without_a_picture_are_a_labelled_card) {
    for (const auto& work : workFiles) {
        const auto file = packZipBytes({{"document.xml", buffer("<document/>")}, {"data/notes.txt", buffer("hello")}});
        auto d = openEnglish(work.extension, file);
        const auto p = take(d.handler->read_properties(d));
        CHECK(p.comment == work.kind);
        CHECK(detail(p, L"Files") == L"2");
        CHECK(!has(p, L"Resolution"));
        const auto thumb = take(d.handler->render_thumbnail(d, 128));
        validate(thumb, 128);
        CHECK(colors(thumb) > 2);
        validate(take(d.handler->render_preview(d, 300)), 300);
    }
    // A picture that does not decode falls back to the same card.
    const auto broken = packZipBytes({{"preview.png", buffer("not a PNG, only text padded to look longer than it is")}});
    auto b = openEnglish(".key", broken);
    CHECK(take(b.handler->read_properties(b)).comment == L"Apple Keynote presentation");
    validate(take(b.handler->render_thumbnail(b, 128)), 128);
}
EVE_TEST(zipimage_work_files_refuse_other_content) {
    // Keynote's extension is also used by PEM private keys and Apple's old key stores: none of them is a ZIP.
    CHECK(refused(".key", buffer("-----BEGIN PRIVATE KEY-----\nMIIEvQIBADANBgkqhkiG9w0BAQEFAASC\n-----END PRIVATE KEY-----\n")));
    CHECK(refused(".pages", buffer("plain text pretending to be a document")));
    CHECK(refused(".xd", Buffer(256, std::byte{0x41})));
    CHECK(refused(".sketch", buffer("PK\x03\x04 but not really a zip, just text")));
    CHECK(unusable(".xmind", packZip({}, true)));
    // Formats of the same family do not borrow each other's pictures.
    CHECK(refused(".mscz", kiwi()));
}
EVE_TEST(zipimage_fuzz_work_files) {
    fuzz(".pages", workFile(workFiles[0], {{"QuickLook/Thumbnail.jpg", solidJpeg(48, 32)}}), 32);
    fuzz(".sketch", workFile(workFiles[3]), 24, 3);
    fuzz(".lxf", workFile(workFiles[9]), 24, 5);
}
