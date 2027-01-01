#include "t_raw_fixtures.h"

// RAW handler, vendor containers (Fujifilm, Canon, Minolta, Sigma) and maker notes (Nikon, Olympus, Pentax, Sony,
// Panasonic). The container walkers are asked where the previews are (no scanner) and the handler what it shows. A
// decoy JPEG that no structure points at is appended when the real preview is large enough (640 px or more) to keep the
// last-resort scanner away: finding the decoy instead of the preview means the structure was not followed.
namespace {
using namespace rawfx;

constexpr BYTE bigGray = 200, smallGray = 60, decoyGray = 33;
const Buffer& decoy() { return gray(500, 375, decoyGray); }

// A TIFF with a single directory.
Buffer block(bool little, std::vector<Tag> tags) {
    TiffWriter w(little);
    return w.finish(w.ifd(std::move(tags)));
}

// ---- Fujifilm RAF ---------------------------------------------------------------------------------------------------
EVE_TEST(raw_raf_header_points_at_the_camera_jpeg) {
    NoWic noWic;
    const auto own = exifTiff({}, {ascii(0x10F, "FUJIFILM"), ascii(0x110, "X-T4"), shorts(0x112, {1})},
                              {shorts(0x8827, {800}), rational(0x829A, 1, 500), rational(0x829D, 40, 10), rational(0x920A, 23, 1),
                               ascii(0x9003, "2022:08:01 12:00:00"), longs(0xA002, {6240}), longs(0xA003, {4160})});
    const auto jpeg = withExif(gray(800, 600, bigGray), own);
    const auto file = joined(rafFile(jpeg, "X-T4"), decoy());

    const auto walked = walk(file);
    CHECK(walked.format == raw::Format::raf);
    CHECK(walked.found.size() == 1 && walked.found[0].offset == 0x200 && walked.found[0].length == jpeg.size());
    CHECK(walked.meta.make == "FUJIFILM" && walked.meta.model == "X-T4");

    auto doc = openEnglish(".raf", file);
    CHECK(doc.handler->name() == "RawExifHandler");
    const auto p = props(doc);
    // The camera data sits in the JPEG's own EXIF block; the header only names the model.
    CHECK(p.width == 6240 && p.height == 4160);
    CHECK(p.comment == L"RAW preview | 800 x 600 | FUJIFILM X-T4");
    CHECK(detail(p, L"Make") == L"FUJIFILM" && detail(p, L"Model") == L"X-T4");
    CHECK(detail(p, L"ISO") == L"800" && detail(p, L"Exposure time") == L"1/500 s");
    CHECK(detail(p, L"F-number") == L"f/4" && detail(p, L"Focal length") == L"23 mm");
    CHECK(detail(p, L"Date taken") == L"2022-08-01 12:00:00" && detail(p, L"Image size") == L"6240 x 4160");
    CHECK(shows(doc, 256, 256, bigGray));
}

EVE_TEST(raw_raf_damaged_header_fields) {
    NoWic noWic;
    const auto& jpeg = gray(800, 600, bigGray);
    const auto base = rafFile(jpeg, "GFX 100");
    const uint64_t size = base.size(), length = jpeg.size();
    struct Damage {
        uint64_t offset, length;
    };
    // The length is only a hint (too long, too short, unknown); an offset outside the file or in the middle of the JPEG
    // leaves nothing but the scanner.
    const Damage damages[]{{0x200, length},        {0x200, 0},         {0x200, length + 100},    {0x200, length - 20},
                           {size + 1000, length}, {0x200, 5},         {0x200, 0xFFFFFFF0},      {0x10, length},
                           {0, 0},                {0xFFFFFFFF, 0xFFFFFFFF}};
    for (const auto& d : damages) {
        auto file = base;
        putBE(file, 84, d.offset);
        putBE(file, 88, d.length);
        auto doc = openEnglish(".raf", file);
        CHECK(shows(doc, 200, 200, bigGray));
        CHECK(props(doc).width == 800);
    }
}

EVE_TEST(raw_raf_header_too_short_or_not_fuji) {
    NoWic noWic;
    const auto& jpeg = gray(800, 600, bigGray);
    // The JPEG moved 16 bytes up: the header's offset now points into the middle of it.
    auto moved = rafFile(jpeg);
    moved.erase(moved.begin() + 0x1F0, moved.begin() + 0x200);
    CHECK(walk(moved).format == raw::Format::raf);
    CHECK(shows(openEnglish(".raf", moved), 200, 200, bigGray));
    // The extension is not trusted: a RAF signature works under any RAW extension, a RAF extension needs the signature.
    for (const auto* ext : {".cr2", ".nef", ".arw"}) CHECK(shows(openEnglish(ext, rafFile(jpeg)), 200, 200, bigGray));
    CHECK(!HandlerRegistry{}.open(".raf", take(IByteStream::fromMemory(buffer("FUJIFILMCCD-RA")))));
}

// ---- Canon CR3 --------------------------------------------------------------------------------------------------------
EVE_TEST(raw_cr3_thumbnail_and_preview_boxes) {
    NoWic noWic;
    const Cr3 parts{.thumbnail = gray(160, 120, smallGray), .preview = gray(800, 600, bigGray)};
    const auto file = joined(cr3File(parts), decoy());
    const auto walked = walk(file);
    CHECK(walked.format == raw::Format::cr3 && walked.found.size() == 2);
    CHECK(walked.has(offsetOf(file, parts.thumbnail)) && walked.has(offsetOf(file, parts.preview)));
    for (const auto& c : walked.found) CHECK(c.length == (c.offset == offsetOf(file, parts.thumbnail) ? parts.thumbnail : parts.preview).size());

    auto doc = openEnglish(".cr3", file);
    const auto p = props(doc);
    CHECK(p.width == 800 && p.height == 600 && p.comment == L"RAW preview | 800 x 600");
    CHECK(shows(doc, 128, 128, smallGray));    // the small box is big enough
    CHECK(shows(doc, 160, 160, smallGray));    // ... up to its own size, it is never enlarged
    CHECK(shows(doc, 400, 400, bigGray));      // too small for 400: the PRVW box
    CHECK(shows(doc, 2048, 800, bigGray));
}

EVE_TEST(raw_cr3_only_one_of_the_preview_boxes) {
    NoWic noWic;
    const auto& thumbnail = gray(160, 120, smallGray);
    const auto& preview = gray(800, 600, bigGray);
    auto thumbOnly = openEnglish(".cr3", cr3File({.thumbnail = thumbnail}));
    CHECK(props(thumbOnly).width == 160 && shows(thumbOnly, 1000, 160, smallGray));
    auto previewOnly = openEnglish(".cr3", cr3File({.preview = preview}));
    CHECK(props(previewOnly).width == 800 && shows(previewOnly, 64, 64, bigGray));
    // No JPEG at all: the file is still listed by what it knows.
    Cr3 bare;
    bare.cmt1 = block(true, {ascii(0x10F, "Canon"), ascii(0x110, "Canon EOS R6")});
    auto none = openEnglish(".cr3", cr3File(bare));
    const auto p = props(none);
    CHECK(detail(p, L"Model") == L"Canon EOS R6" && detail(p, L"Note") == L"No embedded preview");
    CHECK(!none.handler->render_thumbnail(none, 128));
}

EVE_TEST(raw_cr3_metadata_boxes) {
    NoWic noWic;
    Cr3 parts{.preview = quadrants(800, 600)};
    parts.cmt1 = block(true, {ascii(0x10F, "Canon"), ascii(0x110, "Canon EOS R5"), shorts(0x112, {6}), ascii(0x132, "2022:01:02 03:04:05"),
                              ascii(0x131, "Firmware Version 1.8.1")});
    parts.cmt2 = block(true, {rational(0x829A, 1, 125), rational(0x829D, 40, 10), shorts(0x8827, {640}), rational(0x920A, 85, 1),
                              ascii(0x9003, "2022:03:04 05:06:07"), longs(0xA002, {8192}), longs(0xA003, {5464})});
    parts.cmt3 = block(true, {shorts(0x0001, {1, 2, 3}), ascii(0x0095, "RF24-105mm F4 L IS USM")});
    const auto file = cr3File(parts);

    const auto walked = walk(file);
    CHECK(walked.meta.make == "Canon" && walked.meta.model == "Canon EOS R5" && walked.meta.orientation == 6);
    CHECK(walked.meta.iso == 640 && walked.meta.width == 8192 && walked.meta.height == 5464);
    CHECK(walked.meta.lens == "RF24-105mm F4 L IS USM" && walked.meta.date == "2022-03-04 05:06:07");

    auto doc = openEnglish(".cr3", file);
    const auto p = props(doc);
    // The EXIF block's capture date wins over IFD0's DateTime; the orientation turns the reported size too.
    CHECK(detail(p, L"Make") == L"Canon" && detail(p, L"Model") == L"Canon EOS R5");
    CHECK(detail(p, L"Lens") == L"RF24-105mm F4 L IS USM" && detail(p, L"ISO") == L"640");
    CHECK(detail(p, L"Exposure time") == L"1/125 s" && detail(p, L"F-number") == L"f/4" && detail(p, L"Focal length") == L"85 mm");
    CHECK(detail(p, L"Date taken") == L"2022-03-04 05:06:07" && detail(p, L"Software") == L"Firmware Version 1.8.1");
    CHECK(detail(p, L"Image size") == L"5464 x 8192" && detail(p, L"Orientation") == L"Rotate 90 CW");
    CHECK(p.width == 5464 && p.height == 8192 && p.comment == L"RAW preview | 600 x 800 | Canon EOS R5");
    const auto image = thumb(doc, 400);
    CHECK(image.width == 300 && image.height == 400);
    CHECK(quadrantLayout(image) == orientedLayout[6]);

    // LensModel in the EXIF block beats the maker note; the maker note fills in when the EXIF block has none.
    parts.cmt2 = block(true, {ascii(0xA434, "RF 50mm F1.2 L USM")});
    CHECK(walk(cr3File(parts)).meta.lens == "RF 50mm F1.2 L USM");
    parts.cmt2 = {};
    CHECK(walk(cr3File(parts)).meta.lens == "RF24-105mm F4 L IS USM");
}

EVE_TEST(raw_cr3_hostile_boxes_stay_bounded) {
    NoWic noWic;
    const Cr3 parts{.thumbnail = gray(160, 120, smallGray), .preview = gray(800, 600, bigGray)};
    const auto good = cr3File(parts);
    const Buffer ftyp(good.begin(), good.begin() + 24), rest(good.begin() + 24, good.end());
    const auto recovered = [&](const Buffer& file) {
        CHECK(walk(file).found.empty());
        auto doc = openEnglish(".cr3", file);
        CHECK(shows(doc, 400, 400, bigGray));   // the structure says nothing, the scanner finds both JPEGs
    };
    // More boxes than the walker reads before it gives up.
    Buffer many = ftyp;
    for (int i = 0; i < 1000; ++i) pushBytes(many, box("free", {}));
    recovered(joined(many, rest));
    // A box smaller than its own header, a 64-bit size that is zero, and a zero size (= to the end of the file).
    Buffer tiny = ftyp, wide = ftyp, toEnd = ftyp;
    pushNumber(tiny, 4, 4, false);
    pushBytes(tiny, bytes("free"));
    pushBytes(tiny, rest);
    pushNumber(wide, 1, 4, false);
    pushBytes(wide, bytes("free"));
    pushNumber(wide, 0, 8, false);
    pushBytes(wide, rest);
    pushNumber(toEnd, 0, 4, false);
    pushBytes(toEnd, bytes("mdat"));
    pushBytes(toEnd, rest);
    recovered(tiny);
    recovered(wide);
    recovered(toEnd);
    // moov boxes nested deeper than the walker follows.
    Buffer deep = rest;
    for (int i = 0; i < 40; ++i) deep = box("moov", deep);
    recovered(joined(ftyp, deep));
    // A declared size beyond the file is clamped, the boxes inside are still read.
    auto oversized = good;
    putBE(oversized, 24, 0xFFFFFFF0);
    CHECK(walk(oversized).found.size() == 2);
    CHECK(shows(openEnglish(".cr3", oversized), 400, 400, bigGray));
}

EVE_TEST(raw_cr3_truncated_preview_never_hides_a_complete_one) {
    NoWic noWic;
    const Cr3 parts{.thumbnail = gray(160, 120, smallGray), .preview = gray(800, 600, bigGray)};
    auto file = cr3File(parts);
    file.resize(offsetOf(file, parts.preview) + 1000);
    CHECK(walk(file).found.size() == 2);
    auto doc = openEnglish(".cr3", file);
    CHECK(shows(doc, 128, 128, smallGray));   // the complete thumbnail is enough for 128 px
    (void)doc.handler->render_thumbnail(doc, 700);   // the cut preview: a picture or a clean failure, nothing else
    // Cut anywhere: a clean result, never an exception or a hang.
    for (const size_t cut : {size_t{1}, size_t{7}, size_t{11}, size_t{24}, size_t{100}, offsetOf(file, parts.thumbnail) + 20}) {
        auto prefix = file;
        prefix.resize(std::min(cut, prefix.size()));
        if (auto opened = HandlerRegistry{}.open(".cr3", take(IByteStream::fromMemory(prefix)))) {
            (void)opened->handler->read_properties(*opened);
            (void)opened->handler->render_thumbnail(*opened, 128);
        }
    }
}

// ---- Canon CRW (CIFF) ----------------------------------------------------------------------------------------------------
Buffer unixStamp(uint32_t seconds) {
    Buffer b;
    pushNumber(b, seconds, 4, true);
    pushNumber(b, 0, 4, true);
    pushNumber(b, 0, 4, true);
    return b;
}
Buffer imageInfo(uint32_t w, uint32_t h, uint32_t rotation) {
    Buffer b;
    for (const uint32_t v : {w, h, uint32_t{0x3F800000}, rotation, uint32_t{8}, uint32_t{24}, uint32_t{0}}) pushNumber(b, v, 4, true);
    return b;
}
// Where the record table of a CRW file starts (the last four bytes of the file point at it, counted from the heap).
size_t crwTable(const Buffer& file) {
    uint32_t back = 0;
    for (size_t i = 0; i < 4; ++i) back |= std::to_integer<uint32_t>(file[file.size() - 4 + i]) << (8 * i);
    return 26 + back;
}

EVE_TEST(raw_crw_ciff_heap_records) {
    if (!needs(".crw")) return;
    NoWic noWic;
    const auto jpeg = padded(gray(800, 600, bigGray), 2048), thumbnail = padded(gray(160, 120, smallGray), 2048);
    const auto file = crwFile({{0x2007, jpeg},
                               {0x2008, thumbnail},
                               {0x2804, ciffBlock({{0x080A, buffer("Canon\0Canon EOS D60\0"sv)}})},
                               {0x300A, ciffBlock({{0x180E, unixStamp(1700000000)}, {0x1810, imageInfo(3072, 2048, 90)}})},
                               {0x0003, decoy()}});
    const auto walked = walk(file);
    CHECK(walked.format == raw::Format::crw && walked.found.size() == 2);
    CHECK(walked.has(offsetOf(file, jpeg)) && walked.has(offsetOf(file, thumbnail)));
    CHECK(walked.meta.make == "Canon" && walked.meta.model == "Canon EOS D60" && walked.meta.date == "2023-11-14 22:13:20");
    CHECK(walked.meta.width == 3072 && walked.meta.height == 2048 && walked.meta.orientation == 6);

    auto doc = openEnglish(".crw", file);
    CHECK(doc.handler->name() == "RawExifHandler");
    const auto p = props(doc);
    CHECK(p.width == 2048 && p.height == 3072);
    CHECK(p.comment == L"RAW preview | 600 x 800 | Canon EOS D60");
    CHECK(detail(p, L"Make") == L"Canon" && detail(p, L"Model") == L"Canon EOS D60");
    CHECK(detail(p, L"Date taken") == L"2023-11-14 22:13:20" && detail(p, L"Image size") == L"2048 x 3072");
    CHECK(detail(p, L"Orientation") == L"Rotate 90 CW");
    const auto image = thumb(doc, 256);
    CHECK(image.width == 192 && image.height == 256 && within(level(image), bigGray, 6));   // turned by the ImageInfo rotation
    const auto little = thumb(doc, 100);
    CHECK(little.height == 100 && within(level(little), smallGray, 6));
}

EVE_TEST(raw_crw_nested_blocks_and_damaged_records) {
    if (!needs(".crw")) return;
    NoWic noWic;
    const auto jpeg = padded(gray(800, 600, bigGray), 2048);
    // The model sits three blocks deep; the JPEG is behind a record whose type bits say "inline" (so it is not data).
    const auto deep = ciffBlock({{0x3000, ciffBlock({{0x2800, ciffBlock({{0x080A, buffer("Canon\0Canon PowerShot Pro70\0"sv)}})}})}});
    auto file = crwFile({{0x2007, jpeg}, {0x300A, deep}, {0x4001, buffer("inline record")}});
    CHECK(walk(file).meta.model == "Canon PowerShot Pro70");
    CHECK(walk(file).found.size() == 1);

    // Records pointing outside their block are skipped; the others still count.
    const auto table = crwTable(file);
    auto damaged = file;
    put(damaged, table + 2 + 10 * 0 + 2, 0x7FFFFFFF);   // first record: absurd length
    put(damaged, table + 2 + 10 * 1 + 6, 0xFFFFFF00);   // second record: offset outside
    const auto walked = walk(damaged);
    CHECK(walked.found.empty() && walked.meta.model.empty());
    CHECK(shows(openEnglish(".crw", damaged), 300, 300, bigGray));   // the scanner still finds the JPEG

    // A record table that claims thousands of records, or lies behind the end of the block.
    auto many = file;
    put(many, table, 0xFFFF, 2);
    CHECK(walk(many).found.size() <= 1);
    auto lost = file;
    put(lost, lost.size() - 4, 0xFFFFFFF0);
    CHECK(walk(lost).found.empty());
    CHECK(shows(openEnglish(".crw", lost), 300, 300, bigGray));
}

// ---- Minolta MRW ------------------------------------------------------------------------------------------------------------
EVE_TEST(raw_mrw_prd_sizes_and_the_ttw_tiff) {
    if (!needs(".mrw")) return;
    NoWic noWic;
    const auto& preview = gray(800, 600, bigGray);
    TiffWriter t(false);
    const auto at = t.blob(preview);
    const auto ifd1 = t.ifd({longs(0x201, {at}), longs(0x202, {preview.size()}), shorts(0x103, {6})});
    const auto exif = t.ifd({rational(0x829A, 1, 60), rational(0x829D, 56, 10), shorts(0x8827, {100})});
    const auto ttw = t.finish(t.ifd({ascii(0x10F, "KONICA MINOLTA"), ascii(0x110, "DYNAX 5D"), longs(0x8769, {exif})}, ifd1));
    const auto file = joined(mrwFile(3008, 2000, ttw), decoy());

    const auto walked = walk(file);
    CHECK(walked.format == raw::Format::mrw && walked.found.size() == 1 && walked.has(offsetOf(file, preview)));
    CHECK(walked.meta.width == 3008 && walked.meta.height == 2000 && walked.meta.iso == 100);

    auto doc = openEnglish(".mrw", file);
    const auto p = props(doc);
    CHECK(p.width == 3008 && p.height == 2000);
    CHECK(p.comment == L"RAW preview | 800 x 600 | KONICA MINOLTA DYNAX 5D");
    CHECK(detail(p, L"Exposure time") == L"1/60 s" && detail(p, L"F-number") == L"f/5.6" && detail(p, L"ISO") == L"100");
    CHECK(shows(doc, 300, 300, bigGray));
}

EVE_TEST(raw_mrw_blocks_out_of_range) {
    if (!needs(".mrw")) return;
    NoWic noWic;
    const auto& preview = gray(800, 600, bigGray);
    TiffWriter t(false);
    const auto at = t.blob(preview);
    const auto ttw = t.finish(t.ifd({ascii(0x10F, "MINOLTA"), longs(0x201, {at}), longs(0x202, {preview.size()})}));
    const auto good = mrwFile(3008, 2000, ttw);
    // The block sizes are not trusted: a huge total, a huge PRD, and a TTW that claims more than the file holds.
    auto total = good;
    putBE(total, 4, 0xFFFFFF00);
    CHECK(shows(openEnglish(".mrw", total), 300, 300, bigGray));
    auto prd = good;
    putBE(prd, 12, 0xFFFFFFF0);
    CHECK(shows(openEnglish(".mrw", prd), 300, 300, bigGray));
    auto sizes = good;
    putBE(sizes, 28, 0xFFFF, 2);   // PRD image height
    putBE(sizes, 30, 0xFFFF, 2);   // PRD image width: 65535 x 65535 is not a sensible size, and it is not reported
    CHECK(walk(sizes).meta.width == 0 && walk(sizes).found.size() == 1);
    CHECK(shows(openEnglish(".mrw", sizes), 300, 300, bigGray));
    auto ttw2 = good;
    putBE(ttw2, 44, 0x7FFFFFFF);   // the TTW block claims more than the file holds: its TIFF is still read
    CHECK(walk(ttw2).found.size() == 1);
    auto none = good;
    putBE(none, 12, 0);   // a PRD block of length zero: the next "block" starts inside the PRD's own fields
    CHECK(walk(none).found.empty());
    CHECK(shows(openEnglish(".mrw", none), 300, 300, bigGray));
}

// ---- Sigma X3F -------------------------------------------------------------------------------------------------------------
EVE_TEST(raw_x3f_jpeg_and_rgb_sections) {
    if (!needs(".x3f")) return;
    NoWic noWic;
    const auto& jpeg = gray(800, 600, bigGray);
    Buffer rows;   // 64 x 48, red on the left and blue on the right
    for (UINT y = 0; y < 48; ++y)
        for (UINT x = 0; x < 64; ++x)
            for (const BYTE c : x < 32 ? std::array<BYTE, 3>{255, 0, 0} : std::array<BYTE, 3>{0, 0, 255}) rows.push_back(static_cast<std::byte>(c));
    const auto information = x3fProperties({{"CAMMANUF", "SIGMA"}, {"CAMMODEL", "DP2 Merrill"}, {"ISO", "200"}, {"SHUTTER", "0.004"},
                                            {"APERTURE", "2.8"}, {"FLENGTH", "30"}, {"TIME", "1700000000"}});
    auto file = x3fFile(4704, 3136, 0,
                        {{.format = 3, .cols = 64, .rows = 48, .rowSize = 192, .data = rows, .section = "IMAG"},
                         {.format = 18, .cols = 800, .rows = 600, .data = jpeg},
                         {.format = 18, .cols = 500, .rows = 375, .data = decoy(), .type = 1},   // raw data, not a picture
                         {.format = 18, .data = decoy(), .section = "CAMF"}},
                        information);
    const auto walked = walk(file);
    CHECK(walked.format == raw::Format::x3f && walked.found.size() == 2);
    CHECK(walked.has(offsetOf(file, rows)) && walked.has(offsetOf(file, jpeg)));
    CHECK(walked.meta.make == "SIGMA" && walked.meta.model == "DP2 Merrill" && walked.meta.iso == 200);
    CHECK(walked.meta.exposure == 0.004 && walked.meta.aperture == 2.8 && walked.meta.focal == 30);
    CHECK(walked.meta.date == "2023-11-14 22:13:20" && walked.meta.width == 4704 && walked.meta.height == 3136);

    auto doc = openEnglish(".x3f", file);
    const auto p = props(doc);
    CHECK(p.width == 4704 && p.height == 3136 && p.comment == L"RAW preview | 800 x 600 | SIGMA DP2 Merrill");
    CHECK(detail(p, L"Make") == L"SIGMA" && detail(p, L"Model") == L"DP2 Merrill" && detail(p, L"ISO") == L"200");
    CHECK(detail(p, L"Exposure time") == L"1/250 s" && detail(p, L"F-number") == L"f/2.8" && detail(p, L"Focal length") == L"30 mm");
    CHECK(detail(p, L"Date taken") == L"2023-11-14 22:13:20");
    CHECK(shows(doc, 300, 300, bigGray));
    // The uncompressed rows are the smallest preview that is big enough for 40 px, read as R, G, B.
    const auto tiny = thumb(doc, 40);
    CHECK(tiny.width == 40 && tiny.height == 30);
    const auto left = pixel(tiny, 5, 15), right = pixel(tiny, 35, 15);
    CHECK(left[2] > 200 && left[0] < 60 && right[0] > 200 && right[2] < 60);

    // The header's rotation (90 = EXIF 6) turns the preview and the reported size.
    put(file, 36, 90);
    auto turned = openEnglish(".x3f", file);
    const auto q = props(turned);
    CHECK(q.width == 3136 && q.height == 4704 && detail(q, L"Orientation") == L"Rotate 90 CW");
    const auto tall = thumb(turned, 40);
    CHECK(tall.width == 30 && tall.height == 40);
}

EVE_TEST(raw_x3f_directory_is_bounded) {
    if (!needs(".x3f")) return;
    NoWic noWic;
    const auto& jpeg = gray(800, 600, bigGray);
    const auto good = x3fFile(4704, 3136, 0, {{.format = 18, .cols = 800, .rows = 600, .data = jpeg}});
    CHECK(walk(good).found.size() == 1);
    // Directory offset in the last four bytes: outside the file, into the header, or not a "SECd" at all.
    for (const uint64_t dir : {uint64_t{0xFFFFFFF0}, uint64_t{0}, uint64_t{10}, uint64_t{good.size() - 3}}) {
        auto file = good;
        put(file, file.size() - 4, dir);
        CHECK(walk(file).found.empty());
        CHECK(shows(openEnglish(".x3f", file), 300, 300, bigGray));
    }
    // Entry count and section lengths that point outside the file.
    auto many = good;
    const auto dir = good.size() - 4 - (12 + 12);
    put(many, dir + 8, 0xFFFFFFFF);
    CHECK(walk(many).found.size() <= 1);
    auto length = good;
    put(length, dir + 12 + 4, 0xFFFFFF00);   // a section "length" of 4 GB is no JPEG: the scanner still finds the real one
    CHECK(walk(length).found.size() <= 1);
    CHECK(shows(openEnglish(".x3f", length), 300, 300, bigGray));
    // An image section that claims more rows than the file holds is not read as pixels.
    const auto lying = x3fFile(4704, 3136, 0, {{.format = 3, .cols = 1000, .rows = 1000, .rowSize = 3000, .data = Buffer(64)}});
    CHECK(walk(lying).found.empty());
}

// ---- Maker notes ------------------------------------------------------------------------------------------------------------
// Nikon: "Nikon\0" + version, then a complete TIFF whose offsets count from its own header.
Buffer nikonNote(const Buffer& jpeg, bool little) {
    TiffWriter inner(little);
    const auto at = inner.blob(jpeg);
    const auto preview = inner.ifd({shorts(0x103, {6}), longs(0x201, {at}), longs(0x202, {jpeg.size()})});
    const auto ifd = inner.ifd({ascii(0x0001, "0210"), shorts(0x0002, {0, 1600}), longs(0x0011, {preview}),
                                rationals(0x0084, {24, 1, 70, 1, 28, 10, 28, 10})});
    Buffer note = buffer("Nikon\0\x02\x10\0\0"sv);
    pushBytes(note, inner.finish(ifd));
    return note;
}

EVE_TEST(raw_nikon_note_preview_ifd_and_lens) {
    NoWic noWic;
    const auto& jpeg = gray(800, 600, bigGray);
    for (const bool little : {true, false}) {
        TiffWriter w(little);
        const auto exif = w.ifd({undefined(0x927C, nikonNote(jpeg, !little))});   // the note may use the other byte order
        const auto file = joined(w.finish(w.ifd({ascii(0x10F, "NIKON CORPORATION"), ascii(0x110, "NIKON D850"), longs(0x8769, {exif})})), decoy());
        const auto walked = walk(file);
        CHECK(walked.found.size() == 1 && walked.has(offsetOf(file, jpeg)));
        CHECK(walked.meta.lens == "24-70mm f/2.8" && walked.meta.iso == 1600);

        auto doc = openEnglish(".nef", file);
        const auto p = props(doc);
        CHECK(p.comment == L"RAW preview | 800 x 600 | NIKON D850");
        CHECK(detail(p, L"Lens") == L"24-70mm f/2.8" && detail(p, L"ISO") == L"1600");
        CHECK(shows(doc, 300, 300, bigGray));
    }
    // An older note (no inner TIFF header) is a plain directory after an 8 byte header.
    Buffer old = buffer("Nikon\0\x01\0"sv);
    TiffWriter plain = TiffWriter::note(true, {});
    plain.ifd({ascii(0x0001, "0100"), shorts(0x0002, {0, 800}), ascii(0x0004, "RAW")});
    pushBytes(old, plain.bytes());
    TiffWriter w(true);
    const auto exif = w.ifd({undefined(0x927C, old)});
    const auto walked = walk(w.finish(w.ifd({ascii(0x10F, "NIKON"), longs(0x8769, {exif})})));
    CHECK(walked.meta.iso == 800);
}

// Olympus: the note is a directory 12 bytes in, offsets count from the start of the note.
EVE_TEST(raw_olympus_note_thumbnail_and_the_magic_variants) {
    NoWic noWic;
    const auto& thumbnail = gray(320, 240, smallGray);
    auto note = TiffWriter::note(true, "OLYMPUS\0II\x03\0"sv);
    note.ifd({undefined(0x0100, thumbnail)});
    struct Variant {
        std::string_view magic;
        bool little;
        uint32_t expected;
    };
    for (const auto& v : {Variant{"IIRO", true, 0x4F52}, Variant{"IIRS", true, 0x5352}, Variant{"MMOR", false, 0x4F52}}) {
        TiffWriter w(v.little, v.magic);
        const auto exif = w.ifd({undefined(0x927C, note.bytes())});
        const auto file = w.finish(w.ifd({ascii(0x10F, "OLYMPUS IMAGING CORP."), ascii(0x110, "E-M5"), longs(0x8769, {exif})}));
        const auto header = raw::tiffHeader(file);
        CHECK(header.ok && header.magic == v.expected && header.little == v.little);
        const auto walked = walk(file);
        CHECK(walked.format == raw::Format::tiff && walked.found.size() == 1 && walked.has(offsetOf(file, thumbnail)));
        auto doc = openEnglish(".orf", file);
        CHECK(props(doc).comment == L"RAW preview | 320 x 240 | OLYMPUS IMAGING CORP. E-M5");
        CHECK(shows(doc, 128, 128, smallGray));
        CHECK(HandlerRegistry{}.lookup(".orf")->probe(".orf", file));
    }
}

EVE_TEST(raw_olympus_camera_settings_preview_pair) {
    NoWic noWic;
    const auto& big = gray(800, 600, bigGray);
    for (const bool inNote : {false, true}) {   // offsets count from the TIFF header (real files) or from the note
        TiffWriter w(true, "IIRS"sv);
        auto note = TiffWriter::note(true, "OLYMPUS\0II\x03\0"sv);
        const uint32_t start = inNote ? 12 + 18 + 30 : w.blob(big);
        note.ifd({longs(0x2020, {12 + 18})});                                       // the directory that starts 12 bytes in
        note.ifd({longs(0x0101, {start}), longs(0x0102, {big.size()})});           // camera settings
        if (inNote) CHECK(note.blob(big) == start);
        const auto exif = w.ifd({undefined(0x927C, note.bytes())});
        const auto file = joined(w.finish(w.ifd({ascii(0x10F, "OM Digital Solutions"), ascii(0x110, "OM-1"), longs(0x8769, {exif})})), decoy());
        const auto walked = walk(file);
        CHECK(walked.has(offsetOf(file, big)));
        auto doc = openEnglish(".orf", file);
        // "OM Digital Solutions" + "OM-1": a model that starts with the make's first word stands on its own.
        CHECK(props(doc).comment == L"RAW preview | 800 x 600 | OM-1");
        CHECK(shows(doc, 300, 300, bigGray));
    }
}

EVE_TEST(raw_pentax_preview_pairs_in_both_note_layouts) {
    NoWic noWic;
    const auto& big = gray(800, 600, bigGray);
    {   // "AOC\0": the offsets count from the TIFF header
        TiffWriter w(true);
        const auto at = w.blob(big);
        auto note = TiffWriter::note(true, "AOC\0II"sv);
        note.ifd({longs(0x0003, {big.size()}), longs(0x0004, {at})});
        const auto exif = w.ifd({undefined(0x927C, note.bytes())});
        const auto file = joined(w.finish(w.ifd({ascii(0x10F, "PENTAX Corporation"), ascii(0x110, "PENTAX K-5"), longs(0x8769, {exif})})), decoy());
        CHECK(walk(file).has(offsetOf(file, big)));
        auto doc = openEnglish(".pef", file);
        CHECK(props(doc).comment == L"RAW preview | 800 x 600 | PENTAX K-5");
        CHECK(shows(doc, 300, 300, bigGray));
    }
    {   // "PENTAX \0": the offsets count from the start of the note (10 bytes of header, 30 of directory)
        TiffWriter w(true);
        auto note = TiffWriter::note(true, "PENTAX \0II"sv);
        note.ifd({longs(0x0003, {big.size()}), longs(0x0004, {10 + 30})});
        CHECK(note.blob(big) == 10 + 30);
        const auto exif = w.ifd({undefined(0x927C, note.bytes())});
        const auto file = joined(w.finish(w.ifd({ascii(0x10F, "RICOH IMAGING COMPANY, LTD."), ascii(0x110, "PENTAX K-3 III"), longs(0x8769, {exif})})), decoy());
        CHECK(walk(file).has(offsetOf(file, big)));
        auto doc = openEnglish(".pef", file);
        CHECK(shows(doc, 300, 300, bigGray));
    }
}

EVE_TEST(raw_sony_and_panasonic_preview_blobs) {
    NoWic noWic;
    const auto big = padded(gray(800, 600, bigGray), 2048);
    {   // Sony: an unnamed byte array in the note (offsets count from the TIFF header)
        TiffWriter w(true);
        const auto at = w.blob(big);
        auto note = TiffWriter::note(true, "SONY DSC \0\0\0"sv);
        note.ifd({remote(0x2001, 7, static_cast<uint32_t>(big.size()), at)});
        const auto exif = w.ifd({undefined(0x927C, note.bytes())});
        const auto file = joined(w.finish(w.ifd({ascii(0x10F, "SONY"), ascii(0x110, "ILCE-7RM3"), longs(0x8769, {exif})})), decoy());
        const auto walked = walk(file);
        CHECK(walked.found.size() == 1 && walked.has(offsetOf(file, big)));
        CHECK(shows(openEnglish(".arw", file), 300, 300, bigGray));
    }
    {   // Panasonic RW2: "IIU\0", JpgFromRaw (0x2E) in IFD0 and the sensor borders decide the size
        TiffWriter w(true, "IIU\0"sv);
        const auto exif = w.ifd({longs(0xA002, {5000}), longs(0xA003, {4000})});
        const auto file = joined(w.finish(w.ifd({ascii(0x10F, "Panasonic"), ascii(0x110, "DMC-GH4"), longs(0x4, {15}), longs(0x5, {28}),
                                                 longs(0x6, {3015}), longs(0x7, {4060}), undefined(0x2E, big), longs(0x8769, {exif})})),
                                decoy());
        const auto header = raw::tiffHeader(file);
        CHECK(header.ok && header.magic == 0x55);
        const auto walked = walk(file);
        CHECK(walked.found.size() == 1 && walked.has(offsetOf(file, big)));
        CHECK(walked.meta.width == 4032 && walked.meta.height == 3000);   // borders beat the EXIF dimensions
        auto doc = openEnglish(".rw2", file);
        const auto p = props(doc);
        CHECK(p.width == 4032 && p.height == 3000 && detail(p, L"Image size") == L"4032 x 3000");
        CHECK(p.comment == L"RAW preview | 800 x 600 | Panasonic DMC-GH4");
        CHECK(shows(doc, 300, 300, bigGray));
    }
}

EVE_TEST(raw_headers_with_extra_fields_before_ifd0) {
    NoWic noWic;
    const auto& jpeg = gray(800, 600, bigGray);
    // Canon CR2: "CR\2\0" and the offset of the raw directory follow the TIFF header.
    TiffWriter cr2(true);
    cr2.blob(buffer("CR\x02\0\x2A\x01\0\0"sv));
    const auto at = cr2.blob(jpeg);
    const auto file2 = joined(cr2.finish(cr2.ifd({ascii(0x10F, "Canon"), shorts(0x103, {6}), longs(0x201, {at}), longs(0x202, {jpeg.size()})})), decoy());
    CHECK(walk(file2).has(at));
    CHECK(shows(openEnglish(".cr2", file2), 300, 300, bigGray));
    // Phase One IIQ: a "IIIICwaR" block sits between the header and IFD0.
    TiffWriter iiq(true);
    Buffer phase = buffer("IIIICwaR"sv);
    phase.resize(2500, std::byte{0x11});
    iiq.blob(phase);
    const auto jpegAt = iiq.blob(jpeg);
    const auto file = joined(iiq.finish(iiq.ifd({ascii(0x10F, "Phase One A/S"), ascii(0x110, "IQ180"), longs(0x201, {jpegAt}), longs(0x202, {jpeg.size()})})), decoy());
    const auto header = raw::tiffHeader(file);
    CHECK(header.ok && header.ifd0 > 2500);
    CHECK(walk(file).has(jpegAt));
    for (const auto* ext : {".iiq", ".dng", ".3fr"})
        if (registered(ext)) CHECK(shows(openEnglish(ext, file), 300, 300, bigGray));
}
}
