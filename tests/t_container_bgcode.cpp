#include "t_container.h"
#include "cont_bgcode.h"

// Prusa/Bambu binary G-code: thumbnails in three formats, packed metadata, checksums and hostile block lists.
namespace {
using namespace tests;
using namespace tests::container;
using namespace eve;

constexpr uint64_t MiBytes = 1024 * 1024;

Document english(Bytes file) { return openEnglish(".bgcode", file); }
Properties propertiesOf(const Document& doc) { return take(doc.handler->read_properties(doc)); }

Buffer bgFile(unsigned checksum, std::initializer_list<Buffer> blocks, unsigned version = 1) {
    auto out = bgHeader(version, checksum);
    for (const auto& block : blocks) append(out, block);
    return out;
}

// A block header on its own, for blocks that lie about their size.
Buffer rawHeader(unsigned type, unsigned compression, uint32_t uncompressed, uint32_t packed = 0) {
    Buffer out;
    appendInt(out, type, 2);
    appendInt(out, compression, 2);
    appendInt(out, uncompressed, 4);
    if (compression) appendInt(out, packed, 4);
    return out;
}

Buffer solidQoi(UINT w, UINT h, uint8_t r, uint8_t g, uint8_t b) {
    Buffer rgba;
    for (size_t i = 0; i < size_t(w) * h; ++i)
        for (const uint8_t v : {r, g, b, uint8_t{255}}) rgba.push_back(static_cast<std::byte>(v));
    return qoi(w, h, rgba);
}

// The facts of a file that only has this printer metadata.
Properties factsOf(std::string_view ini) { return propertiesOf(english(bgFile(0, {bgMetadata(3, ini, false)}))); }

void expectPattern(const Bitmap& image, UINT w, UINT h, bool opaque = false) {
    CHECK(image.width == w && image.height == h);
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) {
            auto expected = patternPixel(w, x, y);
            if (opaque) expected[3] = 255;
            expectPixel(image, x, y, expected);
        }
}

Buffer redPng() { return solidPng(16, 16, 0xff0000); }

// What walking a file with a good block, `hostile`, and another good block finds.
struct Walk {
    std::string printer, filament;
    bool truncated{};
};
Walk walkOf(const Buffer& hostile, bool checksum = true) {
    auto file = bgFile(checksum, {bgMetadata(3, "printer_model=MK4\n", checksum)});
    append(file, hostile);
    append(file, bgMetadata(4, "filament_type=PLA\n", checksum));
    const auto parsed = take(cont::readBgcode(english(file)));
    return {std::string(parsed.find("printer_model")), std::string(parsed.find("filament_type")), parsed.truncated};
}
}

EVE_TEST(container_bgcode_reads_the_facts_and_the_thumbnail) {
    const auto file = bgFile(1, {bgMetadata(0, "Producer=PrusaSlicer 2.7.1\n", true),
                                 bgMetadata(3, "printer_model=MK4\nfilament_type=PLA\nnozzle_diameter=0.4\nlayer_height=0.2\n"
                                               "max_layer_z=24.2\n", true),
                                 bgThumbnail(0, 16, 16, redPng(), true),
                                 bgMetadata(4, "estimated printing time (normal mode)=1h 27m 7s\nfilament used [mm]=6823.40\n"
                                               "filament used [g]=20.35\n", true),
                                 bgMetadata(2, "; perimeters = 2\n; fill_density = 15%\n", true), bgGcode(true)});
    const auto doc = english(file);
    const auto p = propertiesOf(doc);
    CHECK(detail(p, L"Printing time") == L"1h 27m 7s");
    CHECK(detail(p, L"Filament used") == L"6823.40 mm | 20.35 g");
    CHECK(detail(p, L"Layer height") == L"0.2 mm");
    CHECK(detail(p, L"Printer") == L"MK4");
    CHECK(detail(p, L"Slicer") == L"PrusaSlicer 2.7.1");
    CHECK(detail(p, L"Nozzle") == L"0.4 mm");
    CHECK(detail(p, L"Filament") == L"PLA");
    CHECK(detail(p, L"Print layers") == L"~121");
    CHECK(detail(p, L"Thumbnail") == L"16 x 16 (PNG)");
    CHECK(detail(p, L"Version") == L"1" && detail(p, L"Checksum") == L"CRC32");
    CHECK(!hasDetail(p, L"Note"));
    CHECK(p.width == 16 && p.height == 16 && p.channels == 4);

    const auto parsed = take(cont::readBgcode(doc));
    CHECK(parsed.supported && !parsed.truncated && parsed.version == 1 && parsed.checksum == 1);
    CHECK(parsed.find("perimeters") == "2" && parsed.find("fill_density") == "15%" && parsed.find("missing").empty());
    expectPixel(thumbnailOf(doc, 256), 8, 8, {255, 0, 0, 255});
    const auto preview = take(doc.handler->render_preview(doc, 256));
    validate(preview, 256);
    CHECK(preview.width == 256 && preview.height == 256 && colors(preview) > 6);
}

EVE_TEST(container_bgcode_metadata_in_every_packing_and_checksum) {
    const Buffer packed11 = slicerMetadata11(), packed12 = slicerMetadata12();
    for (const bool checksum : {false, true})
        for (unsigned compression = 0; compression < 4; ++compression) {
            const auto block = bgMetadata(3, slicerMetadata, checksum, compression, compression == 2 ? packed11 : packed12);
            const auto doc = english(bgFile(checksum, {block}));
            const auto p = propertiesOf(doc);
            CHECK(detail(p, L"Slicer") == L"PrusaSlicer 2.7.1");
            CHECK(detail(p, L"Printer") == L"MK4");
            CHECK(detail(p, L"Printing time") == L"1h 27m 7s");
            CHECK(detail(p, L"Filament used") == L"6823.40 mm | 20.35 g");
            CHECK(detail(p, L"Print layers") == L"~121");
            CHECK(detail(p, L"Checksum") == (checksum ? L"CRC32" : L"None"));
            CHECK(detail(p, L"Note") == L"Saved without a thumbnail");
        }
}

EVE_TEST(container_bgcode_print_facts_edge_cases) {
    struct Case {
        std::string_view ini;
        std::wstring_view label;
        std::wstring expected;
    };
    const Case cases[]{
        {"total_layer_number=150\nmax_layer_z=24.2\nlayer_height=0.2\n", L"Print layers", L"150"},
        {"total_layer_number=0\nmax_layer_z=24.2\nlayer_height=0.2\n", L"Print layers", L"~121"},
        {"max_layer_z=24.3\nlayer_height=0.2\nfirst_layer_height=0.3\n", L"Print layers", L"~121"},
        {"max_layer_z=24.2\n", L"Print layers", L""},
        {"max_layer_z=0.1\nlayer_height=0.2\n", L"Print layers", L""},
        {"max_layer_z=abc\nlayer_height=0.2\n", L"Print layers", L""},
        {"max_layer_z=1e9\nlayer_height=0.2\n", L"Print layers", L""},
        {"layer_height=0.2\n", L"Layer height", L"0.2 mm"},
        {"filament used [mm]=12.5\n", L"Filament used", L"12.5 mm"},
        {"filament used [g]=3\n", L"Filament used", L"3 g"},
        {"total filament used [g]=7.5\n", L"Filament used", L"7.5 g"},
        {"filament used [g]=2\ntotal filament used [g]=9\n", L"Filament used", L"2 g"},
        {"filament used [mm]=1\nfilament used [g]=2\n", L"Filament used", L"1 mm | 2 g"},
        {"; printer_model = Bambu X1C \n", L"Printer", L"Bambu X1C"},
        {"printer_model=M\x01K\x02\n", L"Printer", L"M?K"},
        {"no equals sign here\nprinter_model=MK3\n", L"Printer", L"MK3"},
        {"printer_model=first\nprinter_model=second\n", L"Printer", L"first"},
        {"printer_model=MK4\r\nfilament_type=PETG\r\n", L"Filament", L"PETG"},
        {"=empty key\nprinter_model=MK4\n", L"Printer", L"MK4"},
    };
    const auto narrow = [](std::wstring_view text) {
        std::string out;
        for (const wchar_t c : text) out.push_back(c < 128 ? static_cast<char>(c) : '?');
        return out;
    };
    for (const auto& [ini, label, expected] : cases) {
        const auto value = detail(factsOf(ini), label);
        if (value != expected) throw std::runtime_error(std::format("'{}' gives '{}' instead of '{}'", ini, narrow(value), narrow(expected)));
    }
    // Long values are cut for display, long keys are ignored, and the number of entries is capped.
    const auto longValue = detail(factsOf("printer_model=" + std::string(300, 'x') + "\n"), L"Printer");
    CHECK(longValue.size() == 81 && longValue.back() == L'\u2026');
    CHECK(detail(factsOf(std::string(120, 'k') + "=v\nprinter_model=MK4\n"), L"Printer") == L"MK4");
    std::string many;
    for (int i = 0; i < 5000; ++i) many += std::format("key{}=value{}\n", i, i);
    const auto doc = english(bgFile(0, {bgMetadata(3, many, false)}));
    CHECK(take(cont::readBgcode(doc)).metadata.size() == 4096);
}

EVE_TEST(container_bgcode_picks_the_thumbnail_that_fits_the_request) {
    const auto file = bgFile(1, {bgThumbnail(0, 220, 124, solidPng(220, 124, 0x0000ff), true), bgThumbnail(0, 16, 16, redPng(), true),
                                 bgThumbnail(1, 300, 300, solidJpeg(300, 300, 90), true),
                                 bgThumbnail(2, 48, 48, solidQoi(48, 48, 0, 200, 0), true)});
    const auto doc = english(file);
    const auto p = propertiesOf(doc);
    CHECK(p.width == 300 && p.height == 300 && p.channels == 3);
    CHECK(detail(p, L"Thumbnail") == L"300 x 300 (JPG)");

    const auto tiny = thumbnailOf(doc, 16);
    CHECK(tiny.width == 16 && tiny.height == 16);
    expectPixel(tiny, 8, 8, {255, 0, 0, 255});
    const auto medium = thumbnailOf(doc, 32);
    CHECK(medium.width == 32 && medium.height == 32);
    expectPixel(medium, 16, 16, {0, 200, 0, 255});
    const auto wide = thumbnailOf(doc, 200);
    CHECK(wide.width == 200 && wide.height >= 112 && wide.height <= 113);
    expectPixel(wide, 10, 10, {0, 0, 255, 255});
    const auto large = thumbnailOf(doc, 256);
    CHECK(large.width == 256 && large.height == 256);
    expectPixel(large, 10, 10, {90, 90, 90, 255}, 4);
    const auto huge = thumbnailOf(doc, 400);
    CHECK(huge.width == 300 && huge.height == 300);   // never enlarged
    expectPixel(huge, 10, 10, {90, 90, 90, 255}, 4);
    for (const UINT side : {16u, 32u, 200u, 256u, 400u}) validate(take(doc.handler->render_preview(doc, side)), side);
}

EVE_TEST(container_bgcode_thumbnail_formats) {
    // PNG, QOI with alpha and QOI without: the same picture comes out of each.
    const auto rgba = pattern(24, 16);
    expectPattern(thumbnailOf(english(bgFile(1, {bgThumbnail(2, 24, 16, qoi(24, 16, rgba), true)}))), 24, 16);
    Buffer opaque = rgba;
    for (size_t i = 3; i < opaque.size(); i += 4) opaque[i] = std::byte{255};
    expectPattern(thumbnailOf(english(bgFile(1, {bgThumbnail(2, 24, 16, qoi(24, 16, opaque, 3), true)}))), 24, 16, true);
    const auto doc = english(bgFile(1, {bgThumbnail(2, 24, 16, qoi(24, 16, rgba), true)}));
    CHECK(detail(propertiesOf(doc), L"Thumbnail") == L"24 x 16 (QOI)");
    // Images are decoded by what they contain, whatever the block says.
    const auto mislabelled = english(bgFile(1, {bgThumbnail(1, 16, 16, redPng(), true)}));
    expectPixel(thumbnailOf(mislabelled), 8, 8, {255, 0, 0, 255});
    const auto notQoi = english(bgFile(1, {bgThumbnail(2, 16, 16, redPng(), true)}));
    const auto card = thumbnailOf(notQoi, 128);
    validate(card, 128);
    CHECK(card.width == 128 && card.height == 128);   // the picture cannot be read: the icon takes its place
    const auto notImage = english(bgFile(1, {bgThumbnail(0, 16, 16, buffer("this is not a picture"), true)}));
    CHECK(thumbnailOf(notImage, 128).width == 128);
    validate(take(notImage.handler->render_preview(notImage, 128)), 128);
}

EVE_TEST(container_bgcode_checksums_are_enforced) {
    // A damaged metadata block is ignored; its neighbours still count.
    Buffer params;
    appendInt(params, 0, 2);
    const auto damagedMetadata = bgBlock(3, 0, params, bytes("printer_model=MK4\n"), 18, true, true);
    const auto p = propertiesOf(english(bgFile(1, {damagedMetadata, bgMetadata(4, "filament used [mm]=10\n", true)})));
    CHECK(!hasDetail(p, L"Printer") && detail(p, L"Filament used") == L"10 mm");
    // A damaged picture keeps its row but is never drawn.
    const auto good = english(bgFile(1, {bgThumbnail(0, 16, 16, redPng(), true)}));
    const auto damaged = english(bgFile(1, {bgThumbnail(0, 16, 16, redPng(), true, true)}));
    CHECK(thumbnailOf(good, 256).width == 16);
    const auto icon = thumbnailOf(damaged, 256);
    CHECK(icon.width == 256 && icon.height == 256);
    CHECK(propertiesOf(damaged).width == 16);
    // Without checksums there is nothing to verify: the same bytes are trusted.
    CHECK(thumbnailOf(english(bgFile(0, {bgThumbnail(0, 16, 16, redPng(), false)})), 256).width == 16);
    // A header that promises checksums over blocks that have none reads nothing useful and fails cleanly.
    const auto lying = bgFile(1, {bgMetadata(3, printerMetadata, false), bgThumbnail(0, 16, 16, redPng(), false)});
    CHECK(exercise(".bgcode", lying));
}

EVE_TEST(container_bgcode_unknown_versions_and_checksum_types_give_a_card) {
    for (const auto& [version, checksum] : std::vector<std::pair<unsigned, unsigned>>{{2, 1}, {0, 1}, {1, 2}, {1, 65535}, {9, 9}}) {
        const auto doc = english(bgFile(checksum, {bgMetadata(3, printerMetadata, false), bgThumbnail(0, 16, 16, redPng(), false)}, version));
        const auto p = propertiesOf(doc);
        CHECK(detail(p, L"Note") == L"Unsupported binary G-code version");
        CHECK(detail(p, L"Version") == std::to_wstring(version));
        CHECK(!hasDetail(p, L"Checksum") && !hasDetail(p, L"Thumbnail") && !hasDetail(p, L"Printer"));
        CHECK(p.width == 0 && p.height == 0);
        const auto image = thumbnailOf(doc, 128);
        validate(image, 128);
        CHECK(image.width == 128 && image.height == 128);
        validate(take(doc.handler->render_preview(doc, 128)), 128);
        const auto parsed = take(cont::readBgcode(doc));
        CHECK(!parsed.supported && parsed.thumbnails.empty() && parsed.metadata.empty());
    }
}

EVE_TEST(container_bgcode_files_without_pictures_or_blocks_give_a_card) {
    const auto empty = english(bgHeader());
    const auto p = propertiesOf(empty);
    CHECK(detail(p, L"Note") == L"Saved without a thumbnail" && detail(p, L"Checksum") == L"CRC32");
    CHECK(p.width == 0 && p.channels == 0 && !hasDetail(p, L"Thumbnail"));
    const auto image = thumbnailOf(empty, 128);
    validate(image, 128);
    CHECK(image.width == 128 && image.height == 128);
    validate(take(empty.handler->render_preview(empty, 128)), 128);
    const auto withoutPicture = propertiesOf(english(bgFile(1, {bgMetadata(3, printerMetadata, true), bgGcode(true)})));
    CHECK(detail(withoutPicture, L"Note") == L"Saved without a thumbnail" && detail(withoutPicture, L"Printer") == L"MK4");
    // Nothing but a G-code block: the walk stops at once.
    const auto gcodeOnly = propertiesOf(english(bgFile(1, {bgGcode(true), bgMetadata(3, printerMetadata, true)})));
    CHECK(!hasDetail(gcodeOnly, L"Printer") && detail(gcodeOnly, L"Note") == L"Saved without a thumbnail");
}

EVE_TEST(container_bgcode_walk_is_bounded_and_skips_what_it_cannot_use) {
    Buffer params, notIni;
    appendInt(params, 0, 2);
    appendInt(notIni, 1, 2);

    // Stop: an unknown block type or compression, a G-code block, a header that cuts off.
    for (const auto& stopper : {rawHeader(9, 0, 10), rawHeader(6, 0, 10), rawHeader(3, 4, 10, 10), rawHeader(0xffff, 0xffff, 1, 1)}) {
        auto hostile = stopper;
        append(hostile, zeros(40));
        const auto walk = walkOf(hostile);
        CHECK(walk.printer == "MK4" && walk.filament.empty() && !walk.truncated);
    }
    CHECK(walkOf(bgGcode(true)).filament.empty());

    // Skip: metadata the reader refuses or cannot decode; the next block is still read.
    const Buffer skipped[]{
        bgBlock(3, 1, params, zeros(20), 0xffffffffu, true),                        // claims 4 GiB
        bgBlock(3, 1, params, bytes("not a zlib stream at all"), 100, true),           // undecodable
        bgBlock(3, 2, params, bytes("\x01\x02\x03\x04\x05"), 216, true),               // Heatshrink stream far too short
        bgBlock(3, 2, params, zeros(3 * MiBytes), 1000, true),                         // packed larger than the 2 MiB limit
        bgBlock(3, 0, notIni, bytes("printer_model=OTHER\n"), 20, true),               // an encoding that is not INI
        bgBlock(3, 0, params, bytes("printer_model=OTHER\n"), 20, true, true),         // checksum mismatch
    };
    for (const auto& block : skipped) {
        const auto walk = walkOf(block);
        CHECK(walk.printer == "MK4" && walk.filament == "PLA" && !walk.truncated);
    }

    // Blocks that promise more than the file holds end the walk and are reported as truncated.
    auto longer = rawHeader(3, 0, 0xffffffffu);
    append(longer, params);
    auto walk = walkOf(longer);
    CHECK(walk.printer == "MK4" && walk.filament.empty() && walk.truncated);
    auto longerPacked = rawHeader(3, 1, 100, 0xffffffffu);
    append(longerPacked, params);
    walk = walkOf(longerPacked);
    CHECK(walk.printer == "MK4" && walk.filament.empty() && walk.truncated);
}

EVE_TEST(container_bgcode_unusable_thumbnails_are_skipped_not_fatal) {
    const auto thumbnail = [](unsigned compression, unsigned format, UINT w, UINT h, const Buffer& image) {
        Buffer params;
        appendInt(params, format, 2);
        appendInt(params, w, 2);
        appendInt(params, h, 2);
        const Buffer data = compression ? zlibPack(image) : image;
        return bgBlock(5, compression, params, data, image.size(), true);
    };
    const auto file = bgFile(1, {thumbnail(0, 3, 16, 16, redPng()),            // unknown format
                                 thumbnail(0, 0, 0, 0, redPng()),              // no size
                                 thumbnail(0, 0, 4097, 16, redPng()),          // wider than any real thumbnail
                                 thumbnail(0, 0, 16, 5000, redPng()),          // taller than any real thumbnail
                                 thumbnail(1, 0, 16, 16, redPng()),            // packed thumbnails do not exist
                                 thumbnail(0, 0, 16, 16, {}),                // no image at all
                                 thumbnail(0, 0, 16, 16, redPng())});          // the only usable one
    const auto doc = english(file);
    const auto parsed = take(cont::readBgcode(doc));
    CHECK(parsed.thumbnails.size() == 1 && !parsed.truncated);
    CHECK(propertiesOf(doc).width == 16);
    expectPixel(thumbnailOf(doc), 8, 8, {255, 0, 0, 255});
}

EVE_TEST(container_bgcode_block_and_thumbnail_counts_are_capped) {
    std::vector<Buffer> blocks;
    for (int i = 0; i < 70; ++i) blocks.push_back(bgMetadata(0, std::format("key{}=v{}\n", i, i), true));
    auto file = bgHeader();
    for (const auto& block : blocks) append(file, block);
    const auto parsed = take(cont::readBgcode(english(file)));
    CHECK(parsed.metadata.size() == 64 && parsed.find("key63") == "v63" && parsed.find("key64").empty());

    auto pictures = bgHeader();
    for (unsigned i = 0; i < 20; ++i) append(pictures, bgThumbnail(0, 8 + i, 8 + i, solidPng(8 + i, 8 + i, 0x102030 + i), true));
    const auto doc = english(pictures);
    CHECK(take(cont::readBgcode(doc)).thumbnails.size() == 16);
    CHECK(propertiesOf(doc).width == 23);
}

EVE_TEST(container_bgcode_decompression_bombs_in_metadata_are_refused) {
    Buffer params;
    appendInt(params, 0, 2);
    // A few KiB of zlib that inflate to megabytes, with a header that promises much less or the most allowed.
    const auto bomb = zlibPack(zeros(6 * MiBytes));
    CHECK(bomb.size() < 16 * 1024);
    for (const size_t promised : {size_t(1000), size_t(4) * MiBytes}) {
        const auto start = std::chrono::steady_clock::now();
        const auto walk = walkOf(bgBlock(3, 1, params, bomb, promised, true));
        CHECK(walk.printer == "MK4" && walk.filament == "PLA");
        CHECK(seconds(start) < 15);
    }
    // Heatshrink has no checksum of its own: a stream of zero bits must stop when the packed bytes run out.
    const auto start = std::chrono::steady_clock::now();
    const auto walk = walkOf(bgBlock(3, 3, params, zeros(2 * MiBytes), 4 * MiBytes, true));
    CHECK(walk.printer == "MK4" && walk.filament == "PLA" && seconds(start) < 15);
}

EVE_TEST(container_bgcode_truncation_keeps_what_was_read) {
    const auto file = bgFile(1, {bgMetadata(3, printerMetadata, true), bgThumbnail(0, 16, 16, redPng(), true),
                                 bgMetadata(4, "filament_type=PLA\n", true), bgGcode(true)});
    const auto headFile = bgFile(1, {bgMetadata(3, printerMetadata, true)});
    const size_t pictureStart = headFile.size(), pictureEnd = pictureStart + bgThumbnail(0, 16, 16, redPng(), true).size();
    // Cut inside the picture: the facts before it survive, the picture does not.
    for (const size_t cut : {pictureStart + 1, pictureStart + 9, pictureEnd - 5, pictureEnd - 1}) {
        const auto doc = english(Bytes(file).first(cut));
        const auto p = propertiesOf(doc);
        CHECK(detail(p, L"Printer") == L"MK4" && !hasDetail(p, L"Thumbnail") && detail(p, L"Note") == L"Saved without a thumbnail");
        CHECK(take(cont::readBgcode(doc)).truncated);
    }
    // A file that ends between two blocks is complete as far as it goes.
    const auto clean = english(Bytes(file).first(pictureStart));
    CHECK(!take(cont::readBgcode(clean)).truncated && detail(propertiesOf(clean), L"Printer") == L"MK4");
    // Cut right after the picture: everything in front of the cut is kept.
    const auto whole = english(Bytes(file).first(pictureEnd));
    CHECK(propertiesOf(whole).width == 16);
    expectPixel(thumbnailOf(whole), 8, 8, {255, 0, 0, 255});
    // Cut inside the printer metadata: no facts, and still no crash.
    const auto early = english(Bytes(file).first(headFile.size() - 3));
    CHECK(!hasDetail(propertiesOf(early), L"Printer"));
    sweep(".bgcode", file, 2);
}

EVE_TEST(container_bgcode_never_reads_gcode_blocks) {
    auto prefix = bgFile(1, {bgMetadata(3, printerMetadata, true), bgThumbnail(0, 16, 16, redPng(), true)});
    append(prefix, rawHeader(1, 0, 0xbfff0000u));   // a 3 GiB G-code block follows the thumbnails
    auto stream = std::make_shared<VirtualStream>(uint64_t(3) << 30);
    stream->put(0, prefix);
    const auto start = std::chrono::steady_clock::now();
    const auto doc = openWith(".bgcode", stream);
    const auto p = propertiesOf(doc);
    CHECK(detail(p, L"Printer") == L"MK4" && detail(p, L"Thumbnail") == L"16 x 16 (PNG)");
    expectPixel(thumbnailOf(doc), 8, 8, {255, 0, 0, 255});
    CHECK(stream->requested < 2 * MiBytes && stream->largest <= 512 * 1024);
    CHECK(seconds(start) < 15);
}

EVE_TEST(container_bgcode_read_budget_is_bounded) {
    // Twenty metadata blocks of 4 MB each: the reader gives up at its budget instead of reading 80 MB.
    constexpr uint32_t blockSize = 4'000'000;
    auto stream = std::make_shared<VirtualStream>(uint64_t(100) * MiBytes);
    stream->put(0, bgHeader(1, 0));
    uint64_t at = 10;
    for (int i = 0; i < 20; ++i) {
        stream->put(at, rawHeader(i % 2 ? 0 : 4, 0, blockSize));
        at += 8 + 2 + blockSize;
    }
    const auto start = std::chrono::steady_clock::now();
    const auto doc = openWith(".bgcode", stream);
    const auto result = doc.handler->read_properties(doc);
    CHECK(!result && result.error().message == "Read limit exceeded");
    CHECK(stream->requested < 48 * MiBytes && stream->requested > 16 * MiBytes);   // its budget, not the 80 MB
    const auto before = stream->requested;
    CHECK(!doc.handler->render_thumbnail(doc, 64));
    CHECK(stream->requested - before < 48 * MiBytes);
    CHECK(seconds(start) < 30);
}

EVE_TEST(container_bgcode_rejects_other_content) {
    const std::string mismatch = "Content does not match extension";
    CHECK(rejection(".bgcode", buffer("GCDX\x01\x00\x00\x00\x01\x00 and more bytes")) == mismatch);
    CHECK(rejection(".bgcode", buffer("; generated by PrusaSlicer\nG28\nG1 X10 Y10\n")) == mismatch);
    CHECK(rejection(".bgcode", solidPng(8, 8, 0x123456)) == mismatch);
    CHECK(rejection(".bgcode", blendFile()) == mismatch);
    CHECK(rejection(".blend", bgFile(1, {bgMetadata(3, printerMetadata, true)})) == mismatch);
    CHECK(!rejection(".bgcode", Buffer{}).empty());
    CHECK(rejection(".bgcode", bgHeader()).empty());
    (void)exercise(".bgcode", buffer("GCDE"));   // the magic and nothing else: a failure or a card, never a crash
    (void)exercise(".bgcode", buffer("GCDE\x01\x00\x00\x00\x01"));
}

EVE_TEST(container_bgcode_french_labels) {
    const auto fr = take(Language::parse("fr"));
    const auto p = propertiesOf(openFrench(".bgcode", bgFile(1, {bgMetadata(3, printerMetadata, true)})));
    CHECK(detail(p, L"Note") == fr.text(L"Saved without a thumbnail"));
    CHECK(detail(p, L"Note") == L"Enregistr\u00e9 sans miniature");
    CHECK(detail(p, L"Checksum") == L"CRC32" && detail(p, L"Printer") == L"MK4");
    const auto none = propertiesOf(openFrench(".bgcode", bgFile(0, {bgMetadata(3, printerMetadata, false)})));
    CHECK(detail(none, L"Checksum") == L"Aucune");
    const auto unsupported = propertiesOf(openFrench(".bgcode", bgFile(1, {}, 2)));
    CHECK(detail(unsupported, L"Note") == fr.text(L"Unsupported binary G-code version"));
    CHECK(detail(unsupported, L"Note") != L"Unsupported binary G-code version");
    // The drawn card says it in French too, including the note about an unreadable picture.
    const auto damaged = bgFile(1, {bgMetadata(3, printerMetadata, true), bgThumbnail(0, 16, 16, redPng(), true, true)});
    const auto card = [](Document doc) { return take(doc.handler->render_preview(doc, 256)); };
    const auto inFrench = card(openFrench(".bgcode", damaged)), inEnglish = card(english(damaged));
    CHECK(std::memcmp(inFrench.bits, inEnglish.bits, size_t(256) * 256 * 4) != 0);
}
