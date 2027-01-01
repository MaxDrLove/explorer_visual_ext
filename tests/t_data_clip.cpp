#include "t_data_db.h"

// Clip Studio Paint documents: a CSFCHUNK container around one embedded SQLite database. The files are assembled here
// (a real one cannot be shipped); the codec is an optional build, so every test returns quietly when no handler claims
// ".clip".
using namespace tests;
using namespace tests::sq;

namespace {
using Clock = std::chrono::steady_clock;

constexpr const char* mismatch = "Content does not match extension";

struct Sheet {
    int64_t unit = 0;               // 0 pixel, 1 cm, 2 mm, 3 inch, 5 point
    double width = 64, height = 48, dpi = 72;
    int64_t channelBytes = 1;
    bool integers = false;          // SQLite stores whole REAL values as integers
};
struct Layout {
    bool head = true;               // the first chunk is CHNKHead
    bool pointer = true;            // and it records where CHNKSQLi starts
    size_t raster = 3000;           // bytes of CHNKExta between the head and the database
    size_t filler = 0;              // empty CHNKExta chunks in front of the database
};

bool available() { return HandlerRegistry{}.lookup(".clip") != nullptr; }

std::string asString(const Buffer& b) { return std::string(reinterpret_cast<const char*>(b.data()), b.size()); }
Buffer patched(Buffer file, size_t at, uint8_t value) {
    file.at(at) = by(value);
    return file;
}

Val number(const Sheet& c, double v) { return c.integers ? I(static_cast<int64_t>(v)) : R(v); }

Buffer database(const Sheet& canvas = {}, int layers = 4, const std::string& picture = asString(solidPng(16, 16, 0xE0402A))) {
    Db db(4096);
    db.addTable("Project", "CREATE TABLE Project(MainId INTEGER PRIMARY KEY, ProjectInternalVersion TEXT, ProjectName TEXT)",
                {{1, {N(), T("1.1.0"), T("Sample")}}});
    db.addTable("Canvas",
                "CREATE TABLE Canvas(MainId INTEGER PRIMARY KEY, CanvasUnit INTEGER, CanvasWidth REAL, CanvasHeight REAL, "
                "CanvasResolution REAL, CanvasChannelBytes INTEGER)",
                {{1, {N(), I(canvas.unit), number(canvas, canvas.width), number(canvas, canvas.height),
                      number(canvas, canvas.dpi), I(canvas.channelBytes)}}});
    Rows rows;
    for (int i = 1; i <= layers + 1; ++i) rows.push_back({i, {N(), T(i == 1 ? "Root" : "Layer " + std::to_string(i - 1))}});
    db.addTable("Layer", "CREATE TABLE Layer(MainId INTEGER PRIMARY KEY, LayerName TEXT)", rows);
    db.addTable("CanvasPreview",
                "CREATE TABLE CanvasPreview(MainId INTEGER PRIMARY KEY, ImageWidth INTEGER, ImageHeight INTEGER, ImageData BLOB)",
                {{1, {N(), I(16), I(16), B(picture)}}});
    return db.finish();
}

Buffer chunk(std::string_view tag, const Buffer& payload) {
    auto out = buffer(tag);
    beTo(out, payload.size(), 8);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

Buffer clipFile(const Buffer& db, const Layout& layout = {}) {
    Buffer middle;
    for (size_t i = 0; i < layout.filler; ++i) {
        const auto empty = chunk("CHNKExta", {});
        middle.insert(middle.end(), empty.begin(), empty.end());
    }
    const auto raster = chunk("CHNKExta", Buffer(layout.raster, by(0x5a)));
    middle.insert(middle.end(), raster.begin(), raster.end());

    Buffer head;
    if (layout.head) {
        Buffer payload(40);
        if (layout.pointer) putBE(payload, 8, 24 + 16 + payload.size() + middle.size(), 8);
        head = chunk("CHNKHead", payload);
    }
    auto file = buffer("CSFCHUNK");
    beTo(file, 0, 8);                   // the size, patched below
    beTo(file, 24, 8);                  // the first chunk follows the header
    for (const auto* part : {&head, &middle}) file.insert(file.end(), part->begin(), part->end());
    for (const auto& c : {chunk("CHNKSQLi", db), chunk("CHNKFoot", {})}) file.insert(file.end(), c.begin(), c.end());
    putBE(file, 8, file.size(), 8);
    return file;
}

// A damaged preview may decode to an empty (fully transparent) picture, so unlike validate() this does not ask for a
// visible pixel; every other invariant of a bitmap must hold.
void sane(const Bitmap& image, UINT side) {
    CHECK(image.width && image.height && image.width <= side && image.height <= side);
    for (size_t i = 0; i < size_t(image.width) * image.height; ++i) {
        const auto* p = image.bits + 4 * i;
        CHECK(p[0] <= p[3] && p[1] <= p[3] && p[2] <= p[3]);    // premultiplied alpha
    }
}

// Opens and renders everything the Shell asks for; failing is fine, crashing and invalid bitmaps are not.
void survives(const Buffer& file) {
    auto stream = IByteStream::fromMemory(file);
    if (!stream) return;
    auto doc = HandlerRegistry{}.open(".clip", *stream);
    if (!doc) return;
    doc->language = english();
    (void)doc->handler->read_properties(*doc);
    if (auto thumbnail = doc->handler->render_thumbnail(*doc, 128)) sane(*thumbnail, 128);
    if (auto page = doc->handler->render_preview_page(*doc, 256, 0)) sane(page->bitmap, 256);
}

Properties propertiesOfFile(const Buffer& file, const char* language = "en") {
    const auto doc = openStream(".clip", memory(file), language);
    return propertiesOf(doc);
}
}

EVE_TEST(data_clip_is_registered_and_its_probe_checks_the_magic) {
    if (!available()) return;
    const HandlerRegistry registry;
    const auto* handler = registry.lookup(".clip");
    EQ(handler->name(), "DataFileHandler");
    CHECK(handler->range_read());
    CHECK(registry.lookup(".clip") == registry.lookup(".parquet"));

    const auto file = clipFile(database());
    EQ(refusal(".clip", file), "");
    EQ(refusal(".clip", patched(file, 7, 'X')), mismatch);                      // CSFCHUNX
    EQ(refusal(".clip", Buffer(file.begin(), file.begin() + 23)), mismatch);    // shorter than the header
    auto before = file;
    putBE(before, 16, 23, 8);                                                   // a first chunk inside the header
    EQ(refusal(".clip", before), mismatch);
    EQ(refusal(".clip", buffer("not a clip studio file at all, just text")), mismatch);
}

EVE_TEST(data_clip_a_pixel_canvas_gives_properties_and_a_thumbnail_of_the_preview) {
    if (!available()) return;
    const auto file = clipFile(database({.unit = 0, .width = 64, .height = 48, .dpi = 72}, 4));
    auto doc = openStream(".clip", memory(file));
    const auto p = propertiesOf(doc);
    EQ(p.comment, L"Clip Studio Paint document — 64 × 48 px · 72 dpi · 4 layers");
    EQ(p.width, 64);
    EQ(p.height, 48);
    EQ(p.bytes, file.size());
    EQ(detail(p, L"Resolution"), L"72 dpi");
    EQ(detail(p, L"Layers"), L"4");
    EQ(detail(p, L"Bits per channel"), L"8");
    EQ(detail(p, L"Format version"), L"1.1.0");
    EQ(detail(p, L"Preview image"), L"16 × 16 px");
    CHECK(!hasDetail(p, L"Print size"));        // a pixel canvas has no physical size
    CHECK(!hasDetail(p, L"Status"));

    for (const UINT side : {96u, 256u, 512u}) {
        const auto thumbnail = take(doc.handler->render_thumbnail(doc, side));
        validate(thumbnail, side);
        CHECK(hasPixel(thumbnail, {0x2A, 0x40, 0xE0, 0xFF}, 2));     // the preview picture, in BGRA
        const auto page = take(doc.handler->render_preview_page(doc, side, 0));
        validate(page.bitmap, side);
        CHECK(hasPixel(page.bitmap, {0x2A, 0x40, 0xE0, 0xFF}, 2));
    }

    // The properties need no picture, so a glance does not ask for it; the thumbnail still gets one afterwards.
    auto fresh = openStream(".clip", memory(file));
    (void)propertiesOf(fresh);
    CHECK(hasPixel(take(fresh.handler->render_thumbnail(fresh, 256)), {0x2A, 0x40, 0xE0, 0xFF}, 2));
}

EVE_TEST(data_clip_physical_canvases_are_converted_to_pixels) {
    if (!available()) return;
    struct Case {
        Sheet canvas;
        std::wstring pixels, print, dpi;
    };
    const std::vector<Case> cases{
        {{.unit = 2, .width = 210, .height = 297, .dpi = 350}, L"2894 × 4093 px", L"210 × 297 mm", L"350 dpi"},
        {{.unit = 1, .width = 21, .height = 29.7, .dpi = 300}, L"2480 × 3508 px", L"21 × 29.7 cm", L"300 dpi"},
        {{.unit = 3, .width = 8.5, .height = 11, .dpi = 300}, L"2550 × 3300 px", L"8.5 × 11 in", L"300 dpi"},
        {{.unit = 5, .width = 612, .height = 792, .dpi = 144}, L"1224 × 1584 px", L"612 × 792 pt", L"144 dpi"},
        {{.unit = 0, .width = 1920, .height = 1080, .dpi = 96}, L"1920 × 1080 px", L"", L"96 dpi"},
    };
    for (const auto& c : cases) {
        for (const bool integers : {false, true}) {
            auto canvas = c.canvas;
            canvas.integers = integers && canvas.width == std::floor(canvas.width) && canvas.height == std::floor(canvas.height);
            const auto p = propertiesOfFile(clipFile(database(canvas, 2)));
            CHECK(p.comment.contains(c.pixels));
            EQ(detail(p, L"Resolution"), c.dpi);
            if (c.print.empty()) CHECK(!hasDetail(p, L"Print size"));
            else EQ(detail(p, L"Print size"), c.print);
            EQ(std::to_wstring(p.width) + L" × " + std::to_wstring(p.height) + L" px", c.pixels);
        }
    }

    // An unknown unit cannot be converted: the canvas is shown as stored and the pixel size stays unknown.
    const auto unknown = propertiesOfFile(clipFile(database({.unit = 4, .width = 100, .height = 50, .dpi = 72})));
    EQ(unknown.comment, L"Clip Studio Paint document — 100 × 50 · 72 dpi · 4 layers");
    EQ(unknown.width, 0);
    EQ(unknown.height, 0);

    // Channel depth is stored in bytes; anything but 1, 2 or 4 is ignored.
    for (const auto& [depth, bits] : std::vector<std::pair<int64_t, std::wstring>>{{1, L"8"}, {2, L"16"}, {4, L"32"}}) {
        Sheet canvas;
        canvas.channelBytes = depth;
        EQ(detail(propertiesOfFile(clipFile(database(canvas))), L"Bits per channel"), bits);
    }
    Sheet odd;
    odd.channelBytes = 3;
    CHECK(!hasDetail(propertiesOfFile(clipFile(database(odd))), L"Bits per channel"));
}

EVE_TEST(data_clip_unusable_canvases_and_layer_counts_are_handled) {
    if (!available()) return;
    for (const double side : {0.0, -5.0}) {
        const auto p = propertiesOfFile(clipFile(database({.unit = 0, .width = side, .height = 48, .dpi = 72}, 3)));
        EQ(p.comment, L"Clip Studio Paint document — 3 layers");
        EQ(p.width, 0);
        EQ(p.height, 0);
        EQ(detail(p, L"Layers"), L"3");
    }
    // The hidden root folder is not a layer: a file with only the root has none, and one layer is singular.
    EQ(detail(propertiesOfFile(clipFile(database({}, 0))), L"Layers"), L"0");
    EQ(propertiesOfFile(clipFile(database({}, 1))).comment, L"Clip Studio Paint document — 64 × 48 px · 72 dpi · 1 layer");
    EQ(detail(propertiesOfFile(clipFile(database({}, 1500))), L"Layers"), L"1,500");
}

EVE_TEST(data_clip_the_chunk_walk_finds_the_database_without_the_head_pointer) {
    if (!available()) return;
    const auto expected = propertiesOfFile(clipFile(database())).comment;
    EQ(expected, L"Clip Studio Paint document — 64 × 48 px · 72 dpi · 4 layers");

    Layout noPointer;
    noPointer.pointer = false;                  // the head says nothing: the chunk headers are walked
    EQ(propertiesOfFile(clipFile(database(), noPointer)).comment, expected);
    Layout noHead;
    noHead.head = false;                        // the container starts with a raster block
    EQ(propertiesOfFile(clipFile(database(), noHead)).comment, expected);
    Layout many;
    many.pointer = false;
    many.filler = 2000;                         // thousands of empty blocks in front of the database
    const auto start = Clock::now();
    EQ(propertiesOfFile(clipFile(database(), many)).comment, expected);
    CHECK(Clock::now() - start < std::chrono::seconds(5));

    // A head that points at a raster block or into the middle of nothing falls back to the walk as well.
    for (const uint64_t wrong : {uint64_t{0}, uint64_t{24}, uint64_t{80}, uint64_t{1} << 40, ~uint64_t{0}}) {
        auto file = clipFile(database());
        putBE(file, 24 + 16 + 8, wrong, 8);
        EQ(propertiesOfFile(file).comment, expected);
    }
}

EVE_TEST(data_clip_damaged_truncated_and_empty_databases_are_reported) {
    if (!available()) return;
    const auto status = [](const Buffer& file, const char* language = "en") {
        const auto doc = openStream(".clip", memory(file), language);
        const auto p = propertiesOf(doc);
        validate(take(doc.handler->render_thumbnail(doc, 128)), 128);
        validate(take(doc.handler->render_preview(doc, 256)), 256);
        return p;
    };
    const auto good = clipFile(database());

    // The payload of CHNKSQLi is not a database.
    const auto garbage = status(clipFile(buffer(std::string(5000, 'x'))));
    EQ(detail(garbage, L"Status"), L"Damaged file");
    EQ(garbage.comment, L"Clip Studio Paint document");
    // No database chunk at all, and an empty one.
    Buffer bare = buffer("CSFCHUNK");
    beTo(bare, 0, 8);
    beTo(bare, 24, 8);
    for (const auto& c : {chunk("CHNKHead", Buffer(40)), chunk("CHNKFoot", {})}) bare.insert(bare.end(), c.begin(), c.end());
    EQ(detail(status(bare), L"Status"), L"Damaged file");
    EQ(detail(status(clipFile(Buffer{})), L"Status"), L"Damaged file");

    // The file ends inside the database.
    const Buffer cut(good.begin(), good.end() - 100);
    const auto truncated = status(cut);
    EQ(detail(truncated, L"Status"), L"Truncated file");
    const Buffer half(good.begin(), good.begin() + static_cast<ptrdiff_t>(good.size() / 2));
    EQ(detail(status(half), L"Status"), L"Truncated file");

    // A preview that is not a picture still leaves the facts, and French names the state.
    const auto noPicture = status(clipFile(database({}, 4, "this is not a PNG")));
    CHECK(!hasDetail(noPicture, L"Status"));
    EQ(noPicture.comment, L"Clip Studio Paint document — 64 × 48 px · 72 dpi · 4 layers");
    EQ(detail(status(clipFile(buffer(std::string(5000, 'x'))), "fr"), L"État"), L"Fichier endommagé");
    EQ(detail(status(cut, "fr"), L"État"), std::wstring(french().text(L"Truncated file")));
}

EVE_TEST(data_clip_labels_follow_the_language) {
    if (!available()) return;
    const auto file = clipFile(database({.unit = 2, .width = 210, .height = 297, .dpi = 350}, 4));
    const auto en = propertiesOfFile(file, "en");
    const auto fr = propertiesOfFile(file, "fr");
    EQ(fr.comment, L"Document Clip Studio Paint — 2894 × 4093 px · 350 dpi · 4 calques");
    CHECK(fr.comment != en.comment);
    EQ(fr.details.size(), en.details.size());
    EQ(detail(fr, std::wstring(french().text(L"Resolution"))), L"350 dpi");
    EQ(detail(fr, std::wstring(french().text(L"Layers"))), L"4");
    EQ(detail(fr, std::wstring(french().text(L"Print size"))), L"210 × 297 mm");
    EQ(detail(fr, std::wstring(french().text(L"Bits per channel"))), L"8");
    EQ(detail(fr, L"Version du format"), L"1.1.0");
    EQ(detail(fr, L"Image d’aperçu"), L"16 × 16 px");

    auto inEnglish = openStream(".clip", memory(file), "en");
    auto inFrench = openStream(".clip", memory(file), "fr");
    const auto sheetEn = take(inEnglish.handler->render_preview_page(inEnglish, 512, 0));
    const auto sheetFr = take(inFrench.handler->render_preview_page(inFrench, 512, 0));
    CHECK(!sameBits(sheetEn.bitmap, sheetFr.bitmap));      // the card's rows are text
    CHECK(sameBits(take(inEnglish.handler->render_thumbnail(inEnglish, 256)), take(inFrench.handler->render_thumbnail(inFrench, 256))));
}

EVE_TEST(data_clip_hostile_containers_stay_bounded) {
    if (!available()) return;
    const auto db = database();
    const auto within = [](const Buffer& file) {
        const auto start = Clock::now();
        survives(file);
        return Clock::now() - start < std::chrono::seconds(5);
    };

    // Chunks that declare more than the file holds, up to 2^64 - 1.
    for (const uint64_t length : {uint64_t{1} << 31, uint64_t{1} << 62, ~uint64_t{0}, ~uint64_t{0} - 15}) {
        auto file = clipFile(db);
        putBE(file, 24 + 8, length, 8);                 // CHNKHead
        CHECK(within(file));
        putBE(file, 24 + 16 + 40 + 16 + 3000 + 8, length, 8);   // CHNKSQLi
        CHECK(within(file));
        putBE(file, 8, length, 8);                      // and a file size that lies too
        CHECK(within(file));
    }

    // More empty chunks than the walk is willing to read: the database is never reached, politely.
    Layout endless;
    endless.pointer = false;
    endless.filler = 30000;
    const auto lost = clipFile(db, endless);
    CHECK(within(lost));
    const auto doc = openStream(".clip", memory(lost));
    EQ(detail(propertiesOf(doc), L"Status"), L"Damaged file");

    // A first chunk that is not a chunk, and unknown tags in the middle.
    auto notChunk = clipFile(db);
    notChunk[24] = by('X');
    CHECK(within(notChunk));
    if (auto opened = HandlerRegistry{}.open(".clip", memory(notChunk))) {
        opened->language = english();
        CHECK(!opened->handler->read_properties(*opened));
        CHECK(!opened->handler->render_thumbnail(*opened, 128));
    }
    auto unknownTag = clipFile(db, Layout{.pointer = false});
    unknownTag[24 + 16 + 40] = by('?');
    CHECK(within(unknownTag));

    // A database that claims two billion pages and the largest page size.
    auto huge = db;
    putBE(huge, 16, 1, 2);                              // page size 1 means 65536
    putBE(huge, 28, 0x7fffffff, 4);
    CHECK(within(clipFile(huge)));
    auto cyclic = db;
    cyclic[100] = by(0x05);                             // the schema page becomes an interior page...
    putBE(cyclic, 108, 1, 4);                           // ...whose right-most child is the schema page itself
    CHECK(within(clipFile(cyclic)));
}

EVE_TEST(data_clip_truncations_and_mutations_never_break_the_handler) {
    if (!available()) return;
    const auto file = clipFile(database());
    for (size_t i = 0; i <= 16; ++i) {
        const auto size = i == 16 ? file.size() : file.size() * i / 16;
        survives(Buffer(file.begin(), file.begin() + static_cast<ptrdiff_t>(size)));
    }
    fuzz(".clip", file, 160, 17);
    fuzz(".clip", clipFile(database({.unit = 2, .width = 210, .height = 297, .dpi = 350, .integers = true}), Layout{.pointer = false}), 160, 19);

    // Random damage to the database part only: the container is fine, the tables are not.
    std::mt19937 rng(23);
    const auto db = database();
    for (int round = 0; round < 200; ++round) {
        auto damaged = db;
        for (auto k = 1 + rng() % 6; k--;) damaged[rng() % damaged.size()] = by(rng());
        if (round % 5 == 0) damaged.resize(rng() % damaged.size() + 1);
        survives(clipFile(damaged));
    }
}
