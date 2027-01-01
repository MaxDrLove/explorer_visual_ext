#include "t_postscript_fixtures.h"

// The pictures of PostScript-family files: DOS EPS TIFF and WMF previews, EPSI bitmaps, XMP thumbnails, the order in
// which they are tried, and the bounds on what is read and drawn. The descriptive comments are in t_postscript.cpp.
namespace {
using namespace psfx;

using Pixel = std::array<BYTE, 4>;   // B, G, R, A
constexpr uint32_t redColor = 0x1E1EDC, blueColor = 0xDC1E1E;   // COLORREF is 0x00BBGGRR

bool reddish(const Pixel& p) { return p[2] > 150 && p[1] < 100 && p[0] < 100; }
bool bluish(const Pixel& p) { return p[0] > 150 && p[1] < 100 && p[2] < 100; }
bool whitish(const Pixel& p) { return p[0] > 235 && p[1] > 235 && p[2] > 235; }
bool grayish(const Pixel& p, int expected, int tolerance = 6) {
    return within(p[0], expected, tolerance) && within(p[1], expected, tolerance) && within(p[2], expected, tolerance);
}
// What a picture shows a quarter of the way in from its left and from its right edge, a quarter down (clear of the badge).
std::pair<Pixel, Pixel> sides(const Bitmap& image) {
    return {pixel(image, image.width / 4, image.height / 4), pixel(image, image.width * 3 / 4, image.height / 4)};
}
// Pixels of the middle column that have this gray level: a card that shows the picture has many.
size_t grayRun(const Bitmap& image, int level) {
    size_t count = 0;
    for (UINT y = 0; y < image.height; ++y) count += grayish(pixel(image, image.width / 2, y), level, 4);
    return count;
}
template<class F> std::chrono::milliseconds timed(F&& work) {
    const auto start = std::chrono::steady_clock::now();
    work();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
}
// PostScript-looking text of at least `size` bytes.
std::string filler(size_t size) {
    constexpr std::string_view line = "0.5 setlinewidth 100 200 moveto 300 400 lineto stroke % padding padding padding\n";
    std::string text;
    text.reserve(size + line.size());
    while (text.size() < size) text += line;
    return text;
}
// A layout whose previews have these kinds and longest sides (0 = size not known).
ps::Layout shapes(std::initializer_list<std::pair<ps::Kind, UINT>> list) {
    ps::Layout layout;
    for (const auto& [kind, side] : list) {
        ps::Preview p;
        p.kind = kind;
        p.width = side;
        p.height = side / 2;
        layout.previews.push_back(std::move(p));
    }
    return layout;
}
// The program of an Illustrator-style file: the XMP packet carries these JPEG thumbnails.
std::string programWithThumbnails(const std::vector<Buffer>& jpegs) {
    Xmp x;
    x.title = "Logo";
    for (const auto& jpeg : jpegs) x.images.push_back(thumbnailText(jpeg));
    return epsProgram({"%%BoundingBox: 0 0 400 200"}, xmpPacket(x));
}
std::string twoColourProgram() { return epsProgram({"%%Title: (Two colours)", "%%BoundingBox: 0 0 128 64"}); }
Buffer redWmf() { return placeableWmf({0, 0, 288, 144}, 96, {0, 0, 144, 144}, redColor); }   // left half red, 288 x 144 px
// A 64 x 32 TIFF that the decoder accepts but cannot read the pixels of: its only strip lies far outside the file.
Buffer hollowTiff() {
    auto tiff = grayTiff(64, 32, true, true, 100);
    put(tiff, raw::rd32(tiff, 4, true) + 2 + 5 * 12 + 8, 0x7FFFFFF0);   // StripOffsets is the sixth entry
    return tiff;
}
// A TIFF that the decoder refuses outright: its directory is beyond the end of the file (so its size is not known either).
Buffer headlessTiff() {
    auto tiff = grayTiff(64, 32, true, true, 100);
    put(tiff, 4, 0x00FFFFFF);
    return tiff;
}

EVE_TEST(postscript_handler_is_registered_for_both_extensions) {
    if (!postScriptBuilt()) return;
    const HandlerRegistry registry;
    for (const auto ext : {".eps", ".ai"}) {
        const auto* handler = registry.lookup(ext);
        expect(handler && handler->name() == "PostScriptHandler" && handler->range_read(), ext);
    }
}

// ---- DOS EPS ------------------------------------------------------------------------------------------------------------
EVE_TEST(postscript_dos_eps_shows_its_tiff_preview) {
    if (!postScriptBuilt()) return;
    const auto tiff = wicTiff(128, 64);
    for (const bool previewsFirst : {false, true}) {
        const auto what = previewsFirst ? "previews first" : "program first";
        const auto file = dosEps(twoColourProgram(), {}, tiff, previewsFirst);
        const auto layout = analyzed(file);
        expect(layout.dos && layout.previews.size() == 1 && layout.title() == "Two colours", what);
        const auto& p = layout.previews[0];
        expect(p.kind == ps::Kind::tiff && p.width == 128 && p.height == 64 && p.length == tiff.size() &&
               p.offset == offsetOf(file, tiff), what);
        const auto doc = openEnglish(".eps", file);
        const auto image = thumb(doc, 96);
        expect(image.width == 96 && image.height == 48, what);
        const auto [left, right] = sides(image);
        expect(reddish(left) && bluish(right), what);
        const auto info = props(doc);
        expect(info.comment == L"Encapsulated PostScript | 128 x 64 pt" && detail(info, L"Preview") == L"TIFF 128 x 64" &&
               detail(info, L"Note").empty(), what);
    }
}

EVE_TEST(postscript_dos_eps_reads_tiffs_of_both_byte_orders) {
    if (!postScriptBuilt()) return;
    const auto program = epsProgram({"%%BoundingBox: 0 0 40 20"});
    for (const bool little : {true, false})
        for (const bool shortSizes : {true, false}) {
            const auto what = std::format("{} endian, {} size fields", little ? "little" : "big", shortSizes ? "SHORT" : "LONG");
            const auto file = dosEps(program, {}, grayTiff(40, 20, little, shortSizes, 150));
            const auto layout = analyzed(file);
            expect(layout.previews.size() == 1 && layout.previews[0].width == 40 && layout.previews[0].height == 20, what);
            const auto image = thumb(openEnglish(".eps", file), 64);
            expect(image.width == 40 && image.height == 20 && within(level(image), 150, 4), what);
        }
}

EVE_TEST(postscript_dos_eps_previews_may_lie_beyond_the_first_64_kib) {
    if (!postScriptBuilt()) return;
    const auto program = epsProgram({"%%Title: (Long program)", "%%BoundingBox: 0 0 128 64"}, filler(150 * 1024));
    const auto tiff = wicTiff(128, 64);
    const auto file = dosEps(program, redWmf(), tiff);
    const auto layout = analyzed(file);
    expect(layout.previews.size() == 2 && layout.previews[0].offset > 150 * 1024 && layout.previews[0].width == 128, "layout");
    const auto doc = openEnglish(".eps", file);
    const auto [left, right] = sides(thumb(doc, 128));
    CHECK(reddish(left) && bluish(right));
    CHECK(detail(props(doc), L"Title") == L"Long program");
}

EVE_TEST(postscript_dos_eps_without_a_program_section_keeps_its_previews) {
    if (!postScriptBuilt()) return;
    const auto file = dosEps("", {}, wicTiff(64, 32));
    const auto layout = analyzed(file);
    CHECK(layout.dos && layout.dsc.version.empty() && layout.previews.size() == 1);
    const auto doc = openEnglish(".eps", file);
    const auto [left, right] = sides(thumb(doc, 64));
    CHECK(reddish(left) && bluish(right));
    const auto info = props(doc);
    CHECK(info.comment == L"Encapsulated PostScript");
    CHECK(info.width == 64 && info.height == 32);   // no bounding box: the size of the largest preview
}

EVE_TEST(postscript_dos_eps_sections_outside_the_file_are_ignored) {
    if (!postScriptBuilt()) return;
    const auto whole = dosEps(epsProgram({"%%Title: (Two colours)", "%%BoundingBox: 0 0 64 32"}), redWmf(), grayTiff(64, 32, true, true, 100));
    struct Damage {
        const char* name;
        size_t field;       // where the 32-bit word lives: program 4/8, metafile 12/16, TIFF 20/24
        uint64_t value;
        size_t previews;    // what is left of the two previews
        bool program;       // whether the DSC comments are still read
    };
    const Damage cases[]{
        {"program offset beyond the end", 4, 0x7FFFFFFF, 2, false},
        {"program length beyond the end", 8, 0xFFFFFFF0, 2, false},
        {"program inside the header", 4, 10, 2, false},
        {"empty program", 8, 0, 2, false},
        {"TIFF offset beyond the end", 20, 0x7FFFFFFF, 1, true},
        {"TIFF length beyond the end", 24, 0x40000000, 1, true},
        {"TIFF length that wraps around", 24, 0xFFFFFFFF, 1, true},
        {"TIFF inside the header", 20, 4, 1, true},
        {"empty TIFF", 24, 0, 1, true},
        {"metafile offset beyond the end", 12, 0x7FFFFFFF, 1, true},
        {"metafile shorter than its own header", 16, 10, 1, true},
        {"empty metafile", 16, 0, 1, true},
    };
    for (const auto& c : cases) {
        auto file = whole;
        put(file, c.field, c.value);
        const auto layout = analyzed(file);
        expect(layout.dos && layout.previews.size() == c.previews, std::string(c.name) + ": previews");
        expect((layout.title() == "Two colours") == c.program, std::string(c.name) + ": program");
        const auto doc = openEnglish(".eps", file);
        expect(props(doc).comment.starts_with(L"Encapsulated PostScript"), std::string(c.name) + ": properties");
        const auto icon = thumb(doc, 64);
        expect(icon.width && icon.width <= 64 && icon.height <= 64, std::string(c.name) + ": thumbnail");
        const auto card = take(doc.handler->render_preview(doc, 192));
        expect(card.width == 192 && card.height == 192, std::string(c.name) + ": preview");
    }
}

EVE_TEST(postscript_dos_eps_programs_may_carry_xmp_thumbnails) {
    if (!postScriptBuilt()) return;
    const auto file = dosEps(programWithThumbnails({gray(200, 100, 120)}), {}, {}, false);
    const auto layout = analyzed(file);
    CHECK(layout.dos && layout.previews.size() == 1 && layout.previews[0].kind == ps::Kind::xmp);
    CHECK(shows(openEnglish(".eps", file), 128, 128, 120));
}

EVE_TEST(postscript_all_kinds_of_preview_are_listed_in_file_order) {
    if (!postScriptBuilt()) return;
    Xmp x;
    x.images = {thumbnailText(gray(200, 100, 120))};
    const auto rows = packRows(32, 16, 8, [](UINT, UINT) { return 90; });
    const auto program = epsProgram({}, epsiSection(32, 16, 8, rows) + xmpPacket(x));
    const auto doc = openEnglish(".eps", dosEps(program, redWmf(), wicTiff(64, 32)));
    const auto info = props(doc);
    CHECK(detail(info, L"Preview") == L"TIFF 64 x 32, WMF 288 x 144, EPSI 32 x 16, XMP JPEG 200 x 100");
    CHECK(info.width == 288 && info.height == 144);   // no bounding box: the largest preview gives the size
    CHECK(detail(info, L"Note").empty());
    const auto [left, right] = sides(thumb(doc, 64));   // the smallest raster that is big enough: the 64 px TIFF
    CHECK(reddish(left) && bluish(right));
}

EVE_TEST(postscript_broken_tiff_previews_fall_through_to_the_next_one) {
    if (!postScriptBuilt()) return;
    const auto rows = packRows(32, 16, 8, [](UINT, UINT) { return 200; });
    const auto program = epsProgram({"%%BoundingBox: 0 0 64 32"}, epsiSection(32, 16, 8, rows));
    // a TIFF that fails while its pixels are read: the EPSI bitmap takes over
    const auto instead = openEnglish(".eps", dosEps(program, {}, hollowTiff()));
    CHECK(detail(props(instead), L"Preview") == L"TIFF 64 x 32, EPSI 32 x 16");
    const auto image = thumb(instead, 64);
    CHECK(image.width == 32 && grayish(pixel(image, 8, 8), 200));
    // a TIFF that cannot even be opened: the metafile is drawn once every raster has failed
    const auto drawn = openEnglish(".eps", dosEps(epsProgram({"%%BoundingBox: 0 0 288 144"}), redWmf(), headlessTiff()));
    CHECK(detail(props(drawn), L"Preview") == L"TIFF, WMF 288 x 144");
    const auto picture = thumb(drawn, 128);
    CHECK(picture.width == 128 && reddish(pixel(picture, 32, 16)));
    // and with nothing left the card still comes out, with its note
    for (const auto& damaged : {hollowTiff(), headlessTiff()}) {
        const auto lonely = openEnglish(".eps", dosEps(epsProgram({"%%BoundingBox: 0 0 64 32"}), {}, damaged));
        validate(thumb(lonely, 64), 64);
        const auto card = take(lonely.handler->render_preview(lonely, 256));
        CHECK(card.width == 256 && grayRun(card, 100) < 20);
    }
}

EVE_TEST(postscript_rasters_are_preferred_to_the_metafile) {
    if (!postScriptBuilt()) return;
    // The metafile is the only preview that is big enough for a large thumbnail, and it is still the last resort.
    const auto file = dosEps(epsProgram({"%%BoundingBox: 0 0 288 144"}), placeableWmf({0, 0, 2880, 1440}, 96, {0, 0, 1440, 1440}, redColor),
                             wicTiff(32, 16));
    const auto image = thumb(openEnglish(".eps", file), 200);
    CHECK(image.width == 32 && image.height == 16);   // the small TIFF, not enlarged
    const auto [left, right] = sides(image);
    CHECK(reddish(left) && bluish(right));
}

// ---- Windows metafiles ------------------------------------------------------------------------------------------------
EVE_TEST(postscript_metafile_previews_are_drawn_on_white) {
    const auto image = take(ps::renderMetafile(redWmf(), 128));
    CHECK(image.width == 128 && image.height == 64);
    CHECK(reddish(pixel(image, 32, 32)) && whitish(pixel(image, 96, 32)));
    CHECK(pixel(image, 0, 0)[3] == 255 && pixel(image, 127, 63)[3] == 255);   // opaque everywhere, not just where it was drawn
    const auto reduced = take(ps::renderMetafile(redWmf(), 40));
    CHECK(reduced.width == 40 && reduced.height == 20 && reddish(pixel(reduced, 10, 10)) && whitish(pixel(reduced, 30, 10)));
    const auto capped = take(ps::renderMetafile(redWmf(), 5000));
    CHECK(capped.width == 1024 && capped.height == 512);   // a metafile is drawn at 1024 px at most
}

EVE_TEST(postscript_metafile_geometry_follows_the_header) {
    struct Frame {
        const char* name;
        MetaRect frame, paint;
    };
    const Frame frames[]{
        {"origin at zero", {0, 0, 288, 144}, {0, 0, 144, 144}},
        {"positive origin", {100, 50, 388, 194}, {100, 50, 244, 194}},
        {"negative origin", {-144, -72, 144, 72}, {-144, -72, 0, 72}},
    };
    for (const auto& f : frames) {
        const auto image = take(ps::renderMetafile(placeableWmf(f.frame, 96, f.paint, redColor), 96));
        expect(image.width == 96 && image.height == 48 && reddish(pixel(image, 24, 24)) && whitish(pixel(image, 72, 24)), f.name);
    }
    // Twips: 2880 x 1440 units at 1440 per inch are 2 x 1 inch, or 192 x 96 pixels.
    const auto twips = placeableWmf({0, 0, 2880, 1440}, 1440, {1440, 0, 2880, 1440}, blueColor);
    const auto layout = analyzed(dosEps(epsProgram({}), twips));
    CHECK(layout.previews.size() == 1 && layout.previews[0].kind == ps::Kind::wmf);
    CHECK(layout.previews[0].width == 192 && layout.previews[0].height == 96);
    const auto image = take(ps::renderMetafile(twips, 96));
    CHECK(image.width == 96 && image.height == 48 && whitish(pixel(image, 24, 24)) && bluish(pixel(image, 72, 24)));
    // A tall picture: the longer side is the one that is limited.
    const auto tall = take(ps::renderMetafile(placeableWmf({0, 0, 100, 400}, 96, {0, 0, 100, 200}, redColor), 64));
    CHECK(tall.width == 16 && tall.height == 64 && reddish(pixel(tall, 8, 16)) && whitish(pixel(tall, 8, 48)));
}

EVE_TEST(postscript_metafile_drawing_shows_in_the_document) {
    if (!postScriptBuilt()) return;
    const auto file = dosEps(epsProgram({"%%BoundingBox: 0 0 288 144"}), redWmf());
    const auto layout = analyzed(file);
    CHECK(layout.previews.size() == 1 && layout.previews[0].kind == ps::Kind::wmf);
    CHECK(layout.previews[0].width == 288 && layout.previews[0].height == 144);
    const auto doc = openEnglish(".eps", file);
    const auto image = thumb(doc, 128);
    CHECK(image.width == 128 && image.height == 64);
    const auto [left, right] = sides(image);
    CHECK(reddish(left) && whitish(right));
    CHECK(detail(props(doc), L"Preview") == L"WMF 288 x 144");
    // the picture is centred in the card: with only its left quarter painted, the middle column crosses the white page
    const auto quarter = openEnglish(".eps", dosEps(epsProgram({"%%BoundingBox: 0 0 288 144"}),
                                                    placeableWmf({0, 0, 288, 144}, 96, {0, 0, 72, 144}, redColor)));
    CHECK(grayRun(take(quarter.handler->render_preview(quarter, 384)), 255) > 100);
}

EVE_TEST(postscript_metafile_inputs_that_are_not_drawings_are_refused) {
    const auto good = redWmf();
    CHECK(ps::renderMetafile(good, 64).has_value());
    const auto patched = [&](size_t at, uint64_t value, size_t n = 2) {
        auto damaged = good;
        put(damaged, at, value, n);
        return damaged;
    };
    const auto header = Buffer(good.begin(), good.begin() + 22);
    const auto withBody = [&](Bytes body) {
        auto file = header;
        pushBytes(file, body);
        return file;
    };
    const std::vector<std::pair<std::string, Buffer>> refused{
        {"nothing", {}},
        {"ten bytes", Buffer(10)},
        {"the placeable key missing", patched(0, 0, 4)},
        {"no width", patched(10, 0)},
        {"no height", patched(12, 0)},
        {"no resolution", patched(14, 0)},
        {"a header without a body", header},
        {"a body of zeros", withBody(Buffer(300))},
        {"a truncated body header", withBody(Bytes(good).subspan(22, 10))},
        {"more than 2 MiB", padded(good, 2 * MiB + 1)},
    };
    for (const auto& [name, data] : refused) expect(!ps::renderMetafile(data, 64), name);
    CHECK(!ps::renderMetafile(good, 0));   // nothing to draw on
    // Whatever these turn out to be, they neither crash nor take long.
    std::mt19937 rng(11);
    Buffer noise(400);
    for (auto& b : noise) b = static_cast<std::byte>(rng());
    const auto took = timed([&] {
        (void)ps::renderMetafile(withBody(noise), 64);
        (void)ps::renderMetafile(Bytes(good).first(good.size() - 7), 64);
        (void)ps::renderMetafile(patched(22 + 18 + 4, 0x7FFF), 64);                  // a record of an absurd function number
        (void)ps::renderMetafile(patched(22 + 18, 0xFFFFFFFF, 4), 64);               // and one that claims 16 GiB
        (void)ps::renderMetafile(placeableWmf({0, 0, 32767, 32767}, 1, {0, 0, 10, 10}, redColor), 64);   // 3 million pixels a side
    });
    CHECK(took < std::chrono::seconds(2));
}

EVE_TEST(postscript_metafile_record_floods_are_bounded) {
    const MetaRect frame{0, 0, 288, 144}, paint{0, 0, 144, 144};
    Result<Bitmap> busy = fail("not run"), flood = fail("not run"), dust = fail("not run");
    const auto busyTime = timed([&] { busy = ps::renderMetafile(placeableWmf(frame, 96, paint, redColor, 3000), 64); });
    const auto floodTime = timed([&] { flood = ps::renderMetafile(placeableWmf(frame, 96, paint, redColor, 40000), 64); });
    // the largest metafile that is accepted at all, made only of the smallest possible records
    const auto crumbs = placeableWmf(frame, 96, paint, redColor, 340000);
    CHECK(crumbs.size() > 2000000 && crumbs.size() <= 2 * MiB);
    const auto dustTime = timed([&] { dust = ps::renderMetafile(crumbs, 64); });
    CHECK(busy.has_value() && reddish(pixel(*busy, 16, 16)));   // many records, still under the limit
    CHECK(!flood && !dust);                                      // too many: refused before GDI gets to see them
    CHECK(busyTime < std::chrono::seconds(2) && floodTime < std::chrono::seconds(2) && dustTime < std::chrono::seconds(2));
}

// ---- EPSI bitmaps ---------------------------------------------------------------------------------------------------------
EVE_TEST(postscript_epsi_previews_are_drawn_in_gray) {
    if (!postScriptBuilt()) return;
    for (const UINT depth : {1u, 2u, 4u, 8u}) {
        const UINT levels = (1u << depth) - 1, dark = levels / 4, light = levels - levels / 4;
        const auto rows = packRows(32, 16, depth, [&](UINT x, UINT) { return x < 16 ? dark : light; });
        const auto doc = openEnglish(".eps", buffer(epsProgram({"%%BoundingBox: 0 0 32 16"}, epsiSection(32, 16, depth, rows))));
        const auto what = std::format("{}-bit", depth);
        const auto image = thumb(doc, 96);
        const auto [left, right] = sides(image);
        expect(image.width == 32 && image.height == 16, what);
        expect(grayish(left, static_cast<int>(dark * 255 / levels)) && grayish(right, static_cast<int>(light * 255 / levels)), what);
        const auto info = props(doc);
        expect(detail(info, L"Preview") == L"EPSI 32 x 16" && detail(info, L"Note").empty(), what);
    }
}

EVE_TEST(postscript_epsi_previews_shrink_to_the_requested_size) {
    if (!postScriptBuilt()) return;
    const auto rows = packRows(128, 64, 8, [](UINT x, UINT) { return x * 2; });
    const auto doc = openEnglish(".eps", buffer(epsProgram({"%%BoundingBox: 0 0 128 64"}, epsiSection(128, 64, 8, rows))));
    const auto image = thumb(doc, 64);
    CHECK(image.width == 64 && image.height == 32);
    CHECK(grayish(pixel(image, 16, 8), 64) && grayish(pixel(image, 48, 8), 192));
    CHECK(thumb(doc, 400).width == 128);   // never enlarged
}

EVE_TEST(postscript_epsi_previews_are_shown_in_the_preview_card) {
    if (!postScriptBuilt()) return;
    const auto rows = packRows(48, 48, 8, [](UINT, UINT) { return 120; });
    const auto doc = openEnglish(".eps", buffer(epsProgram({"%%Title: (Flat gray)", "%%BoundingBox: 0 0 48 48"}, epsiSection(48, 48, 8, rows))));
    const auto card = take(doc.handler->render_preview(doc, 384));
    validate(card, 384);
    CHECK(card.width == 384 && card.height == 384);
    CHECK(grayRun(card, 120) > 100);   // the bitmap, enlarged inside the card
    const auto bare = openEnglish(".eps", buffer(epsProgram({"%%Title: (Flat gray)", "%%BoundingBox: 0 0 48 48"})));
    CHECK(grayRun(take(bare.handler->render_preview(bare, 384)), 120) < 20);
}

// ---- Choosing among the previews ----------------------------------------------------------------------------------------
EVE_TEST(postscript_previews_are_tried_smallest_sufficient_first) {
    using K = ps::Kind;
    const auto layout = shapes({{K::tiff, 1000}, {K::xmp, 256}, {K::text, 64}, {K::wmf, 300}});
    const auto order = [&](UINT side) { return ps::tryOrder(layout, side); };
    CHECK((order(100) == std::vector<size_t>{1, 0, 2, 3}));    // 256 then 1000 are enough; then 64; the metafile is last
    CHECK((order(32) == std::vector<size_t>{2, 1, 0, 3}));     // all are enough: the smallest first
    CHECK((order(256) == std::vector<size_t>{1, 0, 2, 3}));    // exactly as large as wanted counts as enough
    CHECK((order(257) == std::vector<size_t>{0, 1, 2, 3}));    // only the 1000 px one is enough
    CHECK((order(2000) == std::vector<size_t>{0, 1, 2, 3}));   // none is: the largest first
    CHECK((order(1) == std::vector<size_t>{2, 1, 0, 3}));

    const auto unknown = shapes({{K::tiff, 0}, {K::xmp, 128}, {K::tiff, 0}});
    CHECK((ps::tryOrder(unknown, 64) == std::vector<size_t>{1, 0, 2}));   // pictures of unknown size come after the known ones
    const auto same = shapes({{K::xmp, 200}, {K::xmp, 200}, {K::xmp, 100}});
    CHECK((ps::tryOrder(same, 150) == std::vector<size_t>{0, 1, 2}));     // ties keep the order of the file
    const auto metafileOnly = shapes({{K::wmf, 5000}, {K::text, 16}});
    CHECK((ps::tryOrder(metafileOnly, 64) == std::vector<size_t>{1, 0}));
    CHECK(ps::tryOrder(ps::Layout{}, 64).empty());
}

EVE_TEST(postscript_the_xmp_thumbnail_is_chosen_for_the_size) {
    if (!postScriptBuilt()) return;
    const auto doc = openEnglish(".eps", buffer(programWithThumbnails({gray(64, 32, 50), gray(256, 128, 200)})));
    CHECK(detail(props(doc), L"Preview") == L"XMP JPEG 64 x 32, XMP JPEG 256 x 128");
    CHECK(shows(doc, 48, 48, 50));      // the small one is big enough
    CHECK(shows(doc, 100, 100, 200));   // it is not any more
    CHECK(shows(doc, 512, 256, 200));   // nothing is big enough: the largest, at its own size
    const auto card = take(doc.handler->render_preview(doc, 384));
    CHECK(grayRun(card, 200) > 100 && grayRun(card, 50) < 20);   // the preview card asks for about three quarters of its side
}

EVE_TEST(postscript_a_broken_tiff_does_not_hide_an_xmp_thumbnail) {
    if (!postScriptBuilt()) return;
    const auto program = programWithThumbnails({gray(200, 100, 120)});
    for (const auto& damaged : {hollowTiff(), headlessTiff()}) {
        CHECK(shows(openEnglish(".eps", dosEps(program, {}, damaged)), 128, 128, 120));
        CHECK(shows(openEnglish(".eps", dosEps(program, {}, damaged, true)), 128, 128, 120));   // previews before the program
    }
}

// ---- Large and hostile files ----------------------------------------------------------------------------------------------
EVE_TEST(postscript_large_programs_are_read_at_both_ends) {
    if (!postScriptBuilt()) return;
    Xmp x;
    x.title = "Tail title";
    x.images = {thumbnailText(gray(96, 48, 77))};
    const auto head = lines({"%!PS-Adobe-3.0 EPSF-3.0", "%%Title: (Big picture)", "%%BoundingBox: (atend)", "%%EndComments"});
    const auto tail = xmpPacket(x) + "\n" + lines({"%%Trailer", "%%BoundingBox: 0 0 300 150", "%%EOF"});
    const auto file = buffer(head + filler(6 * MiB) + tail);
    const auto layout = analyzed(file);
    CHECK(layout.dsc.box && layout.dsc.box->right == 300 && layout.dsc.box->top == 150);   // declared "(atend)", found in the trailer
    CHECK(layout.previews.size() == 1 && layout.previews[0].kind == ps::Kind::xmp);        // the thumbnail is in the last 4 MiB
    CHECK(layout.title() == "Big picture");
    const auto doc = openEnglish(".eps", file);
    CHECK(shows(doc, 96, 96, 77));
    const auto info = props(doc);
    CHECK(info.width == 300 && info.height == 150);
}

EVE_TEST(postscript_the_xmp_search_is_limited_to_the_ends_of_the_program) {
    if (!postScriptBuilt()) return;
    Xmp x;
    x.images = {thumbnailText(gray(96, 48, 77))};
    const auto head = lines({"%!PS-Adobe-3.0 EPSF-3.0", "%%BoundingBox: 0 0 10 10", "%%EndComments"});
    const auto packet = xmpPacket(x) + "\n";
    const auto tail = std::string("%%Trailer\n%%EOF\n");
    const auto found = [&](size_t before, size_t after) {
        return analyzed(buffer(head + filler(before) + packet + filler(after) + tail)).previews.size();
    };
    CHECK(found(3 * MiB, 1 * MiB) == 1);       // inside the first 4 MiB
    CHECK(found(10 * MiB, 64 * 1024) == 1);    // inside the last 4 MiB
    CHECK(found(5 * MiB, 7 * MiB) == 0);       // in the middle of a 12 MiB program: nobody looks there
    CHECK(found(100, 100) == 1);
}

EVE_TEST(postscript_illustrator_programs_may_sit_at_the_end_of_the_pdf) {
    if (!postScriptBuilt()) return;
    const auto program = epsProgram({"%%Creator: Adobe Illustrator(R) 24.0", "%%Title: (Poster)", "%%BoundingBox: 0 0 100 50"});
    const auto file = buffer("%PDF-1.5\n" + filler(6 * MiB) + "\n" + program);
    const auto layout = analyzed(file);
    CHECK(layout.pdf && layout.dsc.illustrator && layout.title() == "Poster");
    const auto doc = openEnglish(".ai", file);
    const auto info = props(doc);
    CHECK(info.comment == L"Adobe Illustrator | 100 x 50 pt" && info.width == 100 && info.height == 50);
    // the program start has to begin a line: a mention inside a stream is not a program
    const auto mention = buffer("%PDF-1.5\n1 0 obj\n<</Note (see %!PS-Adobe-3.0 EPSF-3.0 for details)>>\nendobj\n%%EOF\n");
    CHECK(analyzed(mention).dsc.version.empty());
}

EVE_TEST(postscript_oversized_pictures_are_not_decoded) {
    if (!postScriptBuilt()) return;
    const auto program = epsProgram({"%%BoundingBox: 0 0 64 32"});
    // TIFFs whose tags claim far more than 16 Mpx, with a few bytes of pixels behind them
    for (const UINT side : {17000u, 50000u}) {
        auto tiff = grayTiff(8, 8, true, true, 100);
        const auto ifd = raw::rd32(tiff, 4, true);
        put(tiff, ifd + 2 + 8, side, 2);        // ImageWidth
        put(tiff, ifd + 2 + 12 + 8, side, 2);   // ImageLength
        const auto doc = openEnglish(".eps", dosEps(program, {}, tiff));
        const auto took = timed([&] {
            const auto icon = thumb(doc, 64);
            expect(icon.width <= 64 && icon.height <= 64, std::format("{} px a side", side));
            validate(take(doc.handler->render_preview(doc, 256)), 256);
        });
        expect(took < std::chrono::seconds(3), std::format("{} px a side took {} ms", side, took.count()));
    }
    // an XMP thumbnail whose JPEG header announces 16000 x 16000
    const auto oversized = withSize(gray(64, 32, 90), 16000, 16000);
    const auto doc = openEnglish(".eps", buffer(programWithThumbnails({oversized})));
    const auto took = timed([&] { validate(thumb(doc, 64), 64); });
    CHECK(took < std::chrono::seconds(3));
}

EVE_TEST(postscript_hostile_files_stay_bounded) {
    if (!postScriptBuilt()) return;
    const auto tiff = wicTiff(32, 16);
    const auto program = twoColourProgram();
    std::vector<std::pair<std::string, Buffer>> hostile;

    auto overlapping = dosEps(program, redWmf(), tiff);
    for (const size_t field : {4, 12, 20}) {
        put(overlapping, field, 30);
        put(overlapping, field + 4, overlapping.size() - 30);
    }
    hostile.emplace_back("three sections on top of each other", overlapping);

    std::string rows = "%%BeginPreview: 4096 4096 8 4096\n";
    while (rows.size() < 2 * MiB) rows += "%" + std::string(128, 'F') + "\n";
    hostile.emplace_back("a bitmap that promises 16 Mpx", buffer(epsProgram({}, rows)));

    hostile.emplace_back("a title that opens a million parentheses", buffer(epsProgram({"%%Title: " + std::string(MiB, '(')})));

    std::string comments = "%!PS-Adobe-3.0\n";
    while (comments.size() < 3 * MiB) comments += "%%Title: (x)\n%%BoundingBox: 0 0 1 1\n";
    hostile.emplace_back("three MiB of comments", buffer(comments));

    hostile.emplace_back("an unending run of program starts", buffer("%PDF-1.4\nx" + [] {
        std::string text;
        while (text.size() < 3 * MiB) text += "%!PS-Adobe-";
        return text;
    }()));   // none of them begins a line

    hostile.emplace_back("megabytes of garbage in every section",
                         dosEps(std::string(300000, '%'), Buffer(1 * MiB, std::byte{0x41}), Buffer(1 * MiB, std::byte{0x42})));

    for (const auto& [name, file] : hostile) {
        const auto took = timed([&] {
            auto opened = HandlerRegistry{}.open(name.starts_with("an unending") ? ".ai" : ".eps", take(IByteStream::fromMemory(file)));
            expect(opened.has_value(), name + ": refused");
            const auto& doc = *opened;
            (void)doc.handler->read_properties(doc);
            if (const auto icon = doc.handler->render_thumbnail(doc, 64)) expect(icon->width <= 64 && icon->height <= 64, name);
            if (const auto card = doc.handler->render_preview(doc, 192)) expect(card->width == 192, name);
        });
        expect(took < std::chrono::seconds(3), std::format("{} took {} ms", name, took.count()));
    }
}

EVE_TEST(postscript_mutated_files_never_crash_or_hang) {
    if (!postScriptBuilt()) return;
    Xmp x;
    x.title = "Fuzzed";
    x.images = {thumbnailText(gray(64, 32, 120))};
    const auto rows = packRows(16, 8, 4, [](UINT x2, UINT y) { return (x2 + y) % 16; });
    const auto dos = dosEps(epsProgram({"%%BoundingBox: 0 0 64 32"}), redWmf(), wicTiff(64, 32));
    const auto epsi = buffer(epsProgram({"%%BoundingBox: 0 0 16 8"}, epsiSection(16, 8, 4, rows)));
    const auto thumbnail = buffer(epsProgram({"%%BoundingBox: 0 0 64 32"}, xmpPacket(x)));
    const auto pdf = buffer(illustratorPdf(epsProgram({"%%Creator: Adobe Illustrator(R) 24.0", "%%BoundingBox: 0 0 64 32"}), xmpPacket(x)));
    fuzz(".eps", dos, 40);
    fuzz(".eps", epsi, 24);
    fuzz(".eps", thumbnail, 32);
    fuzz(".ai", pdf, 32);
    fuzz(".ai", dos, 16);
}
}
