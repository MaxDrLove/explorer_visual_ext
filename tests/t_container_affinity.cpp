#include "t_container_paint.h"

// Affinity Photo, Designer and Publisher: the preview PNG inside a container nobody documents.
namespace {
using namespace tests;
using namespace tests::container;
using namespace eve;

constexpr uint64_t MiBytes = 1024 * 1024;
constexpr std::wstring_view noPreview = L"No embedded preview found";

struct Piece {
    size_t at;
    Buffer data;
};
// An Affinity file of `total` bytes: the header naming `pointer`, zeros, and every piece where it belongs.
Buffer layout(uint64_t pointer, size_t total, std::initializer_list<Piece> pieces) {
    Buffer out = affinityHeader(pointer);
    out.resize(total);
    for (const auto& piece : pieces) {
        CHECK(piece.at >= 0x20 && piece.at + piece.data.size() <= total);
        std::copy(piece.data.begin(), piece.data.end(), out.begin() + static_cast<std::ptrdiff_t>(piece.at));
    }
    return out;
}
// Pictures one after the other with filler between them: the header names no chunk, so the scan has to find them.
Buffer scanned(const std::vector<Buffer>& pictures, size_t gap = 200) {
    Buffer out = affinityHeader();
    unsigned seed = 1;
    for (const auto& picture : pictures) {
        append(out, filler(gap, seed++));
        append(out, picture);
    }
    append(out, filler(gap, seed));
    return out;
}
Document affinity(const Buffer& file, const std::string& ext = ".afphoto") { return openEnglish(ext, file); }
Properties propertiesOf(const Document& doc) { return take(doc.handler->read_properties(doc)); }
std::wstring previewSize(const Buffer& file) { return detail(propertiesOf(affinity(file)), L"Preview size"); }
// The card of a file with no picture: the note, an icon and a preview that is not blank.
void expectCard(const Buffer& file) {
    const auto doc = affinity(file);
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

EVE_TEST(container_affinity_reads_the_thumbnail_chunk) {
    if (!handled(".afphoto")) return;
    const auto png = solidPng(96, 64, 0x40a060);
    const std::pair<const char*, const wchar_t*> kinds[]{{".afphoto", L"Photo"}, {".afdesign", L"Designer"}, {".afpub", L"Publisher"}};
    for (const auto& [ext, kind] : kinds) {
        const auto file = layout(0x80, 4096, {{0x80, thumbChunk(png)}, {0x400, filler(500)}});
        const auto doc = affinity(file, ext);
        const auto p = propertiesOf(doc);
        CHECK(detail(p, L"Document type") == kind);
        CHECK(detail(p, L"Preview size") == L"96 x 64");
        CHECK(!hasDetail(p, L"Note"));
        CHECK(p.width == 0 && p.height == 0);
        const auto thumb = thumbnailOf(doc, 256);
        CHECK(thumb.width == 96 && thumb.height == 64);
        expectPixel(thumb, 10, 10, {0x40, 0xa0, 0x60, 255});
        const auto preview = take(doc.handler->render_preview(doc, 256));
        validate(preview, 256);
        CHECK(preview.width == 256 && preview.height == 256 && colors(preview) > 6);
    }
}

EVE_TEST(container_affinity_the_pointer_is_tried_first) {
    if (!handled(".afphoto")) return;
    const auto blue = solidPng(64, 48, 0x2040c0), red = solidPng(200, 100, 0xc02020), green = solidPng(50, 40, 0x20c020);
    // The chunk the header names wins over a bigger picture found later in the file.
    const auto named = affinity(layout(0x40, 0x3000, {{0x40, thumbChunk(blue)}, {0x2000, red}}));
    CHECK(detail(propertiesOf(named), L"Preview size") == L"64 x 48");
    expectPixel(thumbnailOf(named), 10, 10, {0x20, 0x40, 0xc0, 255});

    // A damaged picture behind the pointer: the scan takes over.
    const auto damaged = layout(0x40, 0x3000, {{0x40, thumbChunk(pngDamaged(blue))}, {0x2000, green}});
    const auto doc = affinity(damaged);
    CHECK(detail(propertiesOf(doc), L"Preview size") == L"50 x 40");
    expectPixel(thumbnailOf(doc), 10, 10, {0x20, 0xc0, 0x20, 255});

    // The pointer names a chunk but the picture in it is not the best one the scan could find: still the named one.
    const auto both = layout(0x40, 0x3000, {{0x40, thumbChunk(green)}, {0x2000, red}});
    CHECK(previewSize(both) == L"50 x 40");
}

EVE_TEST(container_affinity_the_scan_picks_the_best_picture) {
    if (!handled(".afphoto")) return;
    const auto p32 = solidPng(32, 32, 0xff0000), p96 = solidPng(96, 64, 0x00ff00), p16 = solidPng(16, 16, 0x0000ff);
    struct Case {
        std::vector<Buffer> pictures;
        std::wstring expected;
        size_t gap;
    };
    const Case cases[]{
        {{p32, p96, p16}, L"96 x 64", 200},
        {{p16, p96, p32}, L"96 x 64", 200},
        {{p32, p96, p16}, L"96 x 64", 0},  // back to back
        {{p16}, L"16 x 16", 200},          // the only picture, however small
        {{p16, solidPng(8, 8, 0x808080)}, L"16 x 16", 200},
        {{solidPng(64, 32, 0x102030), solidPng(32, 64, 0x203040)}, L"64 x 32", 200},  // equal areas: the first
        {{solidPng(32, 64, 0x203040), solidPng(64, 32, 0x102030)}, L"32 x 64", 200},
        {{solidPng(30, 30, 0x111111), solidPng(40, 8, 0x222222)}, L"40 x 8", 200},  // a real picture beats an icon
        {{p16, solidPng(500, 400, 0x336699)}, L"500 x 400", 200},
        {{solidPng(64, 48, 0x336699), solidPng(1500, 1000, 0x993366)}, L"1500 x 1000", 200},
        {{buffer("\x89PNG\r\n\x1a\n"sv) + filler(60), p32}, L"32 x 32", 40},  // a signature with nothing valid behind it
        {{Buffer(p96.begin(), p96.begin() + 33), filler(300), p32}, L"32 x 32", 40},  // a PNG cut after its header
    };
    for (const auto& item : cases) CHECK(previewSize(scanned(item.pictures, item.gap)) == item.expected);

    // Only the first 24 pictures are weighed: the biggest of those wins, not the biggest of the file.
    std::vector<Buffer> many;
    for (unsigned i = 0; i < 30; ++i) many.push_back(solidPng(40 + i, 40, 0x405060 + i));
    CHECK(previewSize(scanned(many)) == L"63 x 40");

    // The colours of the picture that wins are the ones drawn.
    const auto doc = affinity(scanned({p32, p96, p16}));
    expectPixel(thumbnailOf(doc, 256), 10, 10, {0, 255, 0, 255});
}

EVE_TEST(container_affinity_finds_pictures_across_read_windows) {
    if (!handled(".afphoto")) return;
    const auto png = solidPng(24, 24, 0x884400);
    // The scan reads 1 MiB at a time and the signature may start anywhere near the joins.
    for (const uint64_t at : {MiBytes - 1, MiBytes - 4, MiBytes - 7, MiBytes - 8, MiBytes - 9, MiBytes - 30, MiBytes, MiBytes + 1,
                              2 * MiBytes - 7, 3 * MiBytes + 1, 4 * MiBytes - 400})
        CHECK(previewSize(layout(0, 4 * MiBytes, {{static_cast<size_t>(at), png}})) == L"24 x 24");

    // The head and the tail of a file between 8 and 16 MiB meet at 8 MiB; the join is not a blind spot.
    for (const uint64_t size : {10 * MiBytes, 16 * MiBytes})
        for (const uint64_t at : {8 * MiBytes - 8, 8 * MiBytes - 4, 8 * MiBytes}) {
            const auto stream = std::make_shared<VirtualStream>(size);
            stream->put(0, affinityHeader()).put(at, png);
            const auto doc = openWith(".afphoto", stream);
            CHECK(detail(propertiesOf(doc), L"Preview size") == L"24 x 24");
        }
}

EVE_TEST(container_affinity_skips_pictures_that_cannot_be_trusted) {
    if (!handled(".afphoto")) return;
    const auto good = solidPng(48, 48, 0x30a0d0), base = solidPng(48, 48, 0xd03030);
    Buffer iendWithData(base.begin(), base.end() - 12);
    append(iendWithData, pngChunk("IEND", bytes("xy"sv)));
    const Buffer bad[]{
        pngDamaged(base),                                       // a chunk whose CRC does not match
        pngWithSize(base, 60000, 60000),                        // a picture bomb
        pngWithSize(base, 4097, 16),
        pngWithSize(base, 0, 16),
        Buffer(base.begin(), base.end() - 12),                  // the end marker is missing
        iendWithData,
        pngDeclaring(base, 0x7fffffff),                         // a chunk that claims two gigabytes
        pngDeclaring(base, 25 * 1024 * 1024),                   // more than a preview can be
        plainPng(4097, 16, {128, 128, 128}),                    // a real picture, one pixel too wide
        Buffer(base.begin(), base.begin() + 40),                // cut in the first chunk
    };
    for (const auto& picture : bad) {
        expectCard(layout(0, 0x5000, {{0x100, picture}}));
        CHECK(previewSize(layout(0, 0x5000, {{0x100, picture}, {0x4000, good}})) == L"48 x 48");
    }

    // 4096 is the limit: the picture of that width is taken, the next width is not.
    CHECK(previewSize(layout(0, 0x5000, {{0x100, plainPng(4096, 16, {128, 128, 128})}})) == L"4096 x 16");
    CHECK(previewSize(layout(0, 0x5000, {{0x100, plainPng(16, 4096, {128, 128, 128})}})) == L"16 x 4096");
    expectCard(layout(0, 0x5000, {{0x100, plainPng(16, 4097, {128, 128, 128})}}));

    // A picture made of endless empty chunks is refused past 100000 chunks and taken before.
    CHECK(previewSize(layout(0, 0x10000, {{0x100, pngPadded(good, 2000)}})) == L"48 x 48");
    const auto flood = pngPadded(good, 100100);
    Buffer file = affinityHeader();
    append(file, flood);
    const auto start = std::chrono::steady_clock::now();
    const auto doc = affinity(file);
    const auto result = doc.handler->read_properties(doc);
    CHECK(seconds(start) < 15);
    if (result)
        CHECK(detail(*result, L"Note") == noPreview);
    else
        CHECK(result.error().message == "Reading took too long");
}

EVE_TEST(container_affinity_bad_pointers_fall_back_to_the_scan) {
    if (!handled(".afphoto")) return;
    const auto png = solidPng(96, 64, 0x40a060);
    const uint64_t pointers[]{0, 0x1f, 0x20, 0x21, 0x30, 0x10000000, 0xffffffff, UINT64_MAX, 4096, 4095};
    for (const uint64_t pointer : pointers) CHECK(previewSize(layout(pointer, 4096, {{0x100, thumbChunk(png)}})) == L"96 x 64");

    // A pointer at a chunk with another mark, or at a chunk with a size that is not "Thmb" sized.
    Buffer wrongMark = thumbChunk(png);
    wrongMark[4] = std::byte{'X'};
    CHECK(previewSize(layout(0x100, 4096, {{0x100, wrongMark}})) == L"96 x 64");
    Buffer wrongSize = thumbChunk(png);
    wrongSize[0] = std::byte{0};
    CHECK(previewSize(layout(0x100, 4096, {{0x100, wrongSize}})) == L"96 x 64");

    // Files too short to hold the pointer.
    for (const size_t size : {16u, 20u, 31u}) {
        Buffer shortFile = affinityHeader(0x20);
        shortFile.resize(size);
        expectCard(shortFile);
    }
}

EVE_TEST(container_affinity_only_a_few_pictures_are_decoded) {
    if (!handled(".afphoto")) return;
    const auto good = solidPng(48, 48, 0x30a0d0);
    // Pictures whose structure is right but which have no pixel data: the decoder refuses them.
    const auto hollow = [](unsigned i) { return pngOf(200 + i, 100, {}); };
    for (const auto n : {1u, 2u, 3u}) {
        std::vector<Buffer> pictures{good};
        for (unsigned i = 0; i < n; ++i) pictures.push_back(hollow(i));
        CHECK(previewSize(scanned(pictures)) == L"48 x 48");
    }
    // The fifth of the list is never tried, and the list is ordered by size: the small good one comes last.
    std::vector<Buffer> pictures{good};
    for (unsigned i = 0; i < 4; ++i) pictures.push_back(hollow(i));
    expectCard(scanned(pictures));
    std::vector<Buffer> only;
    for (unsigned i = 0; i < 4; ++i) only.push_back(hollow(i));
    expectCard(scanned(only));
    // Even when the pointer names one of them.
    expectCard(layout(0x40, 2048, {{0x40, thumbChunk(hollow(0))}}));
}

EVE_TEST(container_affinity_reads_are_bounded) {
    if (!handled(".afphoto")) return;
    const uint64_t size = 1ull << 30;
    // The pointer makes the reading small whatever the size of the file.
    const auto png = solidPng(64, 48, 0x2040c0);
    auto named = std::make_shared<VirtualStream>(size);
    named->put(0, affinityHeader(0x100)).put(0x100, thumbChunk(png));
    const auto namedDoc = openWith(".afphoto", named);
    CHECK(detail(propertiesOf(namedDoc), L"Preview size") == L"64 x 48");
    CHECK(named->requested < 2 * MiBytes);

    // Without a picture only the first and the last 8 MiB are looked at.
    auto none = std::make_shared<VirtualStream>(size);
    none->put(0, affinityHeader());
    const auto noneDoc = openWith(".afphoto", none);
    CHECK(detail(propertiesOf(noneDoc), L"Note") == noPreview);
    CHECK(none->requested >= 16 * MiBytes && none->requested < 32 * MiBytes);
    CHECK(none->largest <= 2 * MiBytes);

    // Pictures inside the looked-at parts are found, pictures outside are not.
    const std::pair<uint64_t, bool> places[]{{8 * MiBytes - 1024, true}, {size - 100 * 1024, true}, {size - 8 * MiBytes + 10, true},
                                             {9 * MiBytes, false}, {512 * MiBytes, false}, {size - 9 * MiBytes, false}};
    for (const auto& [at, found] : places) {
        auto stream = std::make_shared<VirtualStream>(size);
        stream->put(0, affinityHeader()).put(at, solidPng(32, 32, 0xaa5500));
        const auto doc = openWith(".afphoto", stream);
        const auto p = propertiesOf(doc);
        CHECK(found ? detail(p, L"Preview size") == L"32 x 32" : detail(p, L"Note") == noPreview);
        CHECK(stream->requested < 40 * MiBytes);
    }
}

EVE_TEST(container_affinity_a_flood_of_signatures_is_bounded) {
    if (!handled(".afphoto")) return;
    // Every eight bytes start what looks like a picture and none of them is one.
    auto stream = std::make_shared<VirtualStream>(64 * MiBytes);
    stream->put(0, affinityHeader()).cycle(0x20, bytes("\x89PNG\r\n\x1a\n"sv));
    const auto doc = openWith(".afphoto", stream);
    const auto start = std::chrono::steady_clock::now();
    const auto result = doc.handler->read_properties(doc);
    CHECK(seconds(start) < 15);
    if (result)
        CHECK(detail(*result, L"Note") == noPreview);
    else
        CHECK(result.error().message == "Reading took too long");
    CHECK(stream->requested < 64 * MiBytes);
}

EVE_TEST(container_affinity_rejects_other_content) {
    if (!handled(".afphoto")) return;
    const std::string expected = "Content does not match extension";
    Buffer wrongByte = affinityHeader();
    wrongByte[3] = std::byte{'B'};
    Buffer nonZero = affinityHeader();
    nonZero[0] = std::byte{1};
    Buffer twelve = affinityHeader();
    twelve.resize(12);
    const Buffer contents[]{buffer("hello world, plain text that goes on"), solidPng(8, 8, 0), packZip({{"a.txt", "text"}}), twelve,
                            wrongByte, nonZero, buffer("PK\x03\x04 and more bytes for a header")};
    for (const auto& content : contents)
        for (const char* ext : {".afphoto", ".afdesign", ".afpub"}) CHECK(rejection(ext, content) == expected);
    CHECK(!rejection(".afphoto", Buffer{}).empty());

    // Sixteen bytes with the magic at the start are enough to open it.
    Buffer shortest = affinityHeader();
    shortest.resize(16);
    for (const char* ext : {".afphoto", ".afdesign", ".afpub"}) CHECK(rejection(ext, shortest).empty());
}

EVE_TEST(container_affinity_french_labels) {
    if (!handled(".afphoto")) return;
    const auto fr = take(Language::parse("fr"));
    const auto bare = scanned({});
    const auto inFrench = openFrench(".afphoto", bare);
    const auto p = propertiesOf(inFrench);
    CHECK(detail(p, L"Note") == fr.text(L"No embedded preview found"));
    CHECK(detail(p, L"Note") != noPreview);
    CHECK(detail(p, L"Document type") == L"Photo");
    const auto card = [](Document doc) { return take(doc.handler->render_preview(doc, 256)); };
    const auto french = card(inFrench), english = card(affinity(bare));
    CHECK(std::memcmp(french.bits, english.bits, size_t(256) * 256 * 4) != 0);

    const auto withPicture = openFrench(".afdesign", scanned({solidPng(96, 64, 0x40a060)}));
    const auto q = propertiesOf(withPicture);
    CHECK(detail(q, L"Preview size") == L"96 x 64");
    CHECK(!hasDetail(q, L"Note"));
}

EVE_TEST(container_affinity_survives_fuzzing) {
    if (!handled(".afphoto")) return;
    const auto named = layout(0x80, 3000, {{0x80, thumbChunk(solidPng(40, 30, 0x2080c0))}, {0x500, solidPng(20, 20, 0xc08020)}});
    const auto scannedFile = scanned({solidPng(16, 16, 0xff0000), solidPng(64, 40, 0x00ff00)});
    for (const auto& sample : {named, scannedFile}) {
        fuzz(".afphoto", sample, 64);
        fuzz(".afpub", sample, 16, 3);
        sweep(".afdesign", sample, 41);
    }
}
