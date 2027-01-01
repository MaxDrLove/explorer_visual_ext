#include "t_raw_fixtures.h"

// RAW handler, TIFF-structured files: preview selection, orientation and the details list. The embedded-JPEG route is
// forced (EVE_RAW_NO_WIC) so the results do not depend on the codecs installed on the machine.
namespace {
using namespace rawfx;

// The IFD0 and EXIF directory of a typical camera: every field of the details list is present.
Buffer camera(const Buffer& jpeg, bool little = true) {
    return exifTiff(jpeg,
                    {ascii(0x10F, "SONY"), ascii(0x110, "ILCE-7M4"), ascii(0x131, "ILCE-7M4 v1.00"),
                     ascii(0x132, "2023:05:14 10:32:11"), shorts(0x112, {1})},
                    {rational(0x829A, 1, 250), rational(0x829D, 28, 10), shorts(0x8827, {400}), rational(0x920A, 35, 1),
                     ascii(0x9003, "2023:05:14 10:32:10"), ascii(0xA434, "FE 35mm F1.8"), longs(0xA002, {7008}),
                     longs(0xA003, {4672})},
                    little);
}
std::vector<std::wstring> labelsOf(const Properties& p) {
    std::vector<std::wstring> labels;
    for (const auto& item : p.details) labels.push_back(item.first);
    return labels;
}
Properties propsOf(const Buffer& file, const char* ext = ".arw") {
    auto doc = openEnglish(ext, file);
    return props(doc);
}

EVE_TEST(raw_legacy_tiff_with_empty_ifd0) {
    // The hand-made file of core_legacy: an empty IFD0 chained to the directory that holds the JPEG. WIC stays on here,
    // so this also covers the decision "a TIFF container is no WIC codec" being cached for the following renders.
    const auto& jpeg = gray(32, 16, 90);
    Buffer b(44);
    std::memcpy(b.data(), "II*\0", 4);
    put(b, 4, 8);
    put(b, 10, 14);
    put(b, 14, 2, 2);
    put(b, 16, 513, 2);
    put(b, 18, 4, 2);
    put(b, 20, 1);
    put(b, 24, 44);
    put(b, 28, 514, 2);
    put(b, 30, 4, 2);
    put(b, 32, 1);
    put(b, 36, jpeg.size());
    b.insert(b.end(), jpeg.begin(), jpeg.end());
    CHECK(check(".nef", b).width == 32);
    auto doc = open(".nef", b);
    using namespace std::chrono;
    std::array<double, 21> times{};
    for (auto& ms : times) {
        const auto start = steady_clock::now();
        auto image = thumb(doc, 128);
        ms = duration<double, std::milli>(steady_clock::now() - start).count();
        CHECK(image.height == 16);
    }
    std::ranges::sort(times);
    std::cout << "RAW embedded 32x16 warm median: " << times[10] << " ms; core_legacy target < 3 ms\n";
    CHECK(times[10] < 3.0);
}

EVE_TEST(raw_every_extension_decodes_a_tiff_preview) {
    NoWic noWic;
    const auto file = tiffWithPreview(quadrants(), true, {ascii(0x10F, "ACME")});
    const auto extensions = rawExtensions();
    // The ten base extensions always; the other fourteen come together with the extra codecs.
    CHECK(extensions.size() == 10 || extensions.size() == 24);
    for (const auto& ext : extensions) {
        auto doc = openEnglish(ext, file);
        CHECK(doc.handler->name() == "RawExifHandler");
        const auto p = props(doc);
        CHECK(p.width == 64 && p.height == 32);
        CHECK(quadrantLayout(thumb(doc, 128)) == "RGBY");
        validate(take(doc.handler->render_preview(doc, 96)), 96);
    }
}

void checkLadder(bool little) {
    using L = Ladder;
    NoWic noWic;
    auto doc = openEnglish(".cr2", ladderTiff(little));
    const auto p = props(doc);
    // The largest preview gives the size when the file declares none; the camera name is not repeated.
    CHECK(p.width == L::bigSide && p.height == L::bigSide * 3 / 4);
    CHECK(p.comment == L"RAW preview | 1200 x 900 | Canon EOS 40D");
    struct Step {
        UINT side, width;
        BYTE gray;
    };
    // The smallest preview that is still at least `side` wide is decoded, and it is never enlarged.
    for (const auto& s : {Step{96, 96, L::thumbGray}, Step{200, 200, L::subGray}, Step{512, 512, L::mainGray},
                          Step{1100, 1100, L::bigGray}, Step{2048, L::bigSide, L::bigGray}}) {
        const auto image = thumb(doc, s.side);
        CHECK(image.width == s.width);
        CHECK(within(static_cast<int>(image.height), static_cast<int>(s.width * 3 / 4), 1));
        CHECK(within(level(image), s.gray, 6));
    }
}
EVE_TEST(raw_preview_ladder_little_endian) { checkLadder(true); }
EVE_TEST(raw_preview_ladder_big_endian) { checkLadder(false); }

void checkOrientations(bool little) {
    NoWic noWic;
    static constexpr std::array<const wchar_t*, 9> names{L"", L"Horizontal (normal)", L"Mirror horizontal", L"Rotate 180",
                                                         L"Mirror vertical", L"Mirror horizontal and rotate 270 CW",
                                                         L"Rotate 90 CW", L"Mirror horizontal and rotate 90 CW", L"Rotate 270 CW"};
    for (int o = 1; o <= 8; ++o) {
        auto doc = openEnglish(".nef", tiffWithPreview(quadrants(), little, {shorts(0x112, {static_cast<uint64_t>(o)})}));
        const auto image = thumb(doc, 128);
        const bool turned = o >= 5;
        CHECK(image.width == (turned ? 32u : 64u) && image.height == (turned ? 64u : 32u));
        CHECK(quadrantLayout(image) == orientedLayout[static_cast<size_t>(o)]);
        const auto p = props(doc);
        CHECK(p.width == image.width && p.height == image.height);
        CHECK(detail(p, L"Orientation") == names[static_cast<size_t>(o)]);
    }
}
EVE_TEST(raw_orientation_values_1_to_8_little_endian) { checkOrientations(true); }
EVE_TEST(raw_orientation_values_1_to_8_big_endian) { checkOrientations(false); }

EVE_TEST(raw_orientation_out_of_range_is_ignored) {
    NoWic noWic;
    for (const uint64_t o : {0ull, 9ull, 65535ull}) {
        auto doc = openEnglish(".nef", tiffWithPreview(quadrants(), true, {shorts(0x112, {o})}));
        CHECK(quadrantLayout(thumb(doc, 128)) == "RGBY");
        CHECK(detail(props(doc), L"Orientation").empty());
    }
}

EVE_TEST(raw_orientation_of_the_preview_itself_is_applied_once) {
    NoWic noWic;
    const auto turned = withExif(quadrants(), orientationTiff(6));
    // The RAF header has no orientation: the preview's own EXIF decides.
    auto raf = openEnglish(".raf", rafFile(turned));
    CHECK(quadrantLayout(thumb(raf, 128)) == orientedLayout[6]);
    CHECK(props(raf).width == 32);
    // IFD0 is the authority when it has one, and the rotation is not applied twice.
    auto normal = openEnglish(".nef", tiffWithPreview(turned, true, {shorts(0x112, {1})}));
    CHECK(quadrantLayout(thumb(normal, 128)) == "RGBY");
    auto other = openEnglish(".nef", tiffWithPreview(turned, true, {shorts(0x112, {8})}));
    CHECK(quadrantLayout(thumb(other, 128)) == orientedLayout[8]);
    auto silent = openEnglish(".nef", tiffWithPreview(turned, true));
    CHECK(quadrantLayout(thumb(silent, 128)) == orientedLayout[6]);
    // The preview's EXIF may be big endian.
    auto big = openEnglish(".nef", tiffWithPreview(withExif(quadrants(), orientationTiff(3, false)), false));
    CHECK(quadrantLayout(thumb(big, 128)) == orientedLayout[3]);
}

void checkDetails(bool little) {
    NoWic noWic;
    const auto p = propsOf(camera(quadrants(), little));
    CHECK((labelsOf(p) == std::vector<std::wstring>{L"Make", L"Model", L"Lens", L"ISO", L"Exposure time", L"F-number",
                                                    L"Focal length", L"Date taken", L"Image size", L"Software", L"Orientation"}));
    CHECK(detail(p, L"Make") == L"SONY");
    CHECK(detail(p, L"Model") == L"ILCE-7M4");
    CHECK(detail(p, L"Lens") == L"FE 35mm F1.8");
    CHECK(detail(p, L"ISO") == L"400");
    CHECK(detail(p, L"Exposure time") == L"1/250 s");
    CHECK(detail(p, L"F-number") == L"f/2.8");
    CHECK(detail(p, L"Focal length") == L"35 mm");
    CHECK(detail(p, L"Date taken") == L"2023-05-14 10:32:10");   // DateTimeOriginal, not the file date of IFD0
    CHECK(detail(p, L"Image size") == L"7008 x 4672");
    CHECK(detail(p, L"Software") == L"ILCE-7M4 v1.00");
    CHECK(detail(p, L"Orientation") == L"Horizontal (normal)");
    CHECK(p.width == 7008 && p.height == 4672);
    CHECK(p.comment == L"RAW preview | 64 x 32 | SONY ILCE-7M4");
}
EVE_TEST(raw_details_little_endian) { checkDetails(true); }
EVE_TEST(raw_details_big_endian) { checkDetails(false); }

EVE_TEST(raw_details_are_translated) {
    NoWic noWic;
    auto doc = openFrench(".arw", camera(quadrants()));
    const auto p = props(doc);
    CHECK((labelsOf(p) == std::vector<std::wstring>{L"Marque", L"Modèle", L"Objectif", L"ISO", L"Temps de pose", L"Ouverture",
                                                    L"Focale", L"Date de prise de vue", L"Taille de l’image", L"Logiciel",
                                                    L"Orientation"}));
    CHECK(detail(p, L"Orientation") == L"Horizontale (normale)");
    CHECK(p.comment.starts_with(L"Aperçu RAW | 64 x 32"));
    // Values that are data, not words, stay as they are.
    CHECK(detail(p, L"Exposure time").empty() && detail(p, L"Temps de pose") == L"1/250 s");
    auto none = openFrench(".arw", exifTiff({}, {ascii(0x10F, "SONY")}, {}));
    CHECK(detail(props(none), L"Remarque") == L"Aucun aperçu intégré");
}

EVE_TEST(raw_exposure_aperture_and_focal_formats) {
    NoWic noWic;
    struct Case {
        uint32_t n, d;
        const wchar_t* text;
    };
    const auto one = [&](unsigned tag, const Case& c, const wchar_t* label) {
        return detail(propsOf(exifTiff(quadrants(), {}, {rational(tag, c.n, c.d)})), label);
    };
    const Case exposures[]{{1, 8000, L"1/8000 s"}, {1, 250, L"1/250 s"}, {1, 60, L"1/60 s"}, {1, 3, L"1/3 s"},
                           {1, 2, L"0.5 s"}, {1, 1, L"1 s"}, {13, 10, L"1.3 s"}, {30, 1, L"30 s"}, {0, 1, L""}, {1, 0, L""}};
    for (const auto& c : exposures) CHECK(one(0x829A, c, L"Exposure time") == c.text);
    const Case apertures[]{{28, 10, L"f/2.8"}, {4, 1, L"f/4"}, {18, 10, L"f/1.8"}, {56, 10, L"f/5.6"},
                           {11, 1, L"f/11"}, {95, 10, L"f/9.5"}, {0, 1, L""}};
    for (const auto& c : apertures) CHECK(one(0x829D, c, L"F-number") == c.text);
    const Case focals[]{{35, 1, L"35 mm"}, {2400, 100, L"24 mm"}, {1055, 10, L"105.5 mm"}, {0, 1, L""}};
    for (const auto& c : focals) CHECK(one(0x920A, c, L"Focal length") == c.text);
}

EVE_TEST(raw_apex_values_fill_in_for_missing_exposure_and_aperture) {
    NoWic noWic;
    const auto p = propsOf(exifTiff(quadrants(), {}, {srational(0x9201, 8, 1), rational(0x9202, 3, 1), longs(0x8832, {800})}));
    CHECK(detail(p, L"Exposure time") == L"1/256 s");   // 2^-8
    CHECK(detail(p, L"F-number") == L"f/2.8");          // 2^(3/2)
    CHECK(detail(p, L"ISO") == L"800");
    // The direct fields win over the APEX ones and the recommended exposure index.
    const auto q = propsOf(exifTiff(quadrants(), {},
                                    {rational(0x829A, 1, 100), srational(0x9201, 8, 1), rational(0x829D, 4, 1),
                                     rational(0x9202, 3, 1), shorts(0x8827, {200}), longs(0x8832, {800})}));
    CHECK(detail(q, L"Exposure time") == L"1/100 s");
    CHECK(detail(q, L"F-number") == L"f/4");
    CHECK(detail(q, L"ISO") == L"200");
}

EVE_TEST(raw_date_taken_precedence_and_validation) {
    NoWic noWic;
    struct Case {
        const char *original, *digitized, *image;
        const wchar_t* expected;
    };
    const Case cases[]{{"2020:01:02 03:04:05", "2021:02:03 04:05:06", "2022:03:04 05:06:07", L"2020-01-02 03:04:05"},
                       {"", "2021:02:03 04:05:06", "2022:03:04 05:06:07", L"2021-02-03 04:05:06"},
                       {"", "", "2022:03:04 05:06:07", L"2022-03-04 05:06:07"},
                       {"0000:00:00 00:00:00", "not a date, not even close", "2022:03:04 05:06:07", L"2022-03-04 05:06:07"},
                       {"", "", "", L""}};
    for (const auto& c : cases) {
        std::vector<Tag> main, exif;
        if (*c.image) main.push_back(ascii(0x132, c.image));
        if (*c.original) exif.push_back(ascii(0x9003, c.original));
        if (*c.digitized) exif.push_back(ascii(0x9004, c.digitized));
        CHECK(detail(propsOf(exifTiff(quadrants(), main, exif)), L"Date taken") == c.expected);
    }
}

EVE_TEST(raw_lens_from_model_specification_or_dng_tags) {
    NoWic noWic;
    const auto lens = [&](std::vector<Tag> main, std::vector<Tag> exif) {
        return detail(propsOf(exifTiff(quadrants(), std::move(main), std::move(exif))), L"Lens");
    };
    const auto zoom = rationals(0xA432, {24, 1, 70, 1, 28, 10, 28, 10});
    CHECK(lens({}, {zoom}) == L"24-70mm f/2.8");
    CHECK(lens({}, {rationals(0xA432, {50, 1, 50, 1, 18, 10, 18, 10})}) == L"50mm f/1.8");
    CHECK(lens({}, {rationals(0xA432, {18, 1, 55, 1, 35, 10, 56, 10})}) == L"18-55mm f/3.5-5.6");
    CHECK(lens({}, {zoom, ascii(0xA434, "RF24-70mm F2.8 L IS USM")}) == L"RF24-70mm F2.8 L IS USM");   // the model name wins
    CHECK(lens({rationals(0xC630, {18, 1, 55, 1, 35, 10, 56, 10})}, {}) == L"18-55mm f/3.5-5.6");       // DNG LensInfo
    CHECK(lens({rationals(0xC630, {18, 1, 55, 1, 35, 10, 56, 10})}, {zoom}) == L"24-70mm f/2.8");
    CHECK(lens({}, {rationals(0xA432, {0, 1, 0, 1, 0, 1, 0, 1})}).empty());                              // unknown lens
}

EVE_TEST(raw_image_size_sources_and_their_order) {
    NoWic noWic;
    const auto sized = [](UINT w, UINT h, unsigned subfile = 0) {
        return std::vector<Tag>{longs(0xFE, {subfile}), longs(0x100, {w}), longs(0x101, {h})};
    };
    const auto exifSize = [](uint64_t w, uint64_t h) { return std::vector<Tag>{longs(0xA002, {w}), longs(0xA003, {h})}; };
    const auto size = [&](std::vector<Tag> main, std::vector<Tag> exif) {
        const auto p = propsOf(exifTiff(quadrants(), std::move(main), std::move(exif)));
        return std::pair{p.width, p.height};
    };
    using Size = std::pair<UINT, UINT>;
    CHECK(size(sized(3000, 2000), exifSize(6000, 4000)) == Size(6000, 4000));   // EXIF dimensions beat the directory
    CHECK(size(sized(3000, 2000), {}) == Size(3000, 2000));
    CHECK(size({}, {}) == Size(64, 32));                                        // nothing declared: the preview itself
    CHECK(size(sized(3000, 2000), exifSize(0, 0)) == Size(3000, 2000));
    CHECK(size(sized(3000, 2000), exifSize(100001, 10)) == Size(3000, 2000));   // implausible values are ignored
    // Reduced-resolution images (NewSubfileType bit 0) describe a preview, not the picture.
    {
        TiffWriter w;
        const auto jpeg = quadrants();
        const auto at = w.blob(jpeg);
        const auto reduced = w.ifd({longs(0xFE, {1}), longs(0x100, {8000}), longs(0x101, {6000})});
        const auto full = w.ifd({longs(0xFE, {0}), longs(0x100, {4000}), longs(0x101, {3000})});
        const auto p = propsOf(w.finish(w.ifd({longs(0x100, {3000}), longs(0x101, {2000}), longs(0x201, {at}),
                                               longs(0x202, {jpeg.size()}), longs(0x14A, {reduced, full})})));
        CHECK(p.width == 4000 && p.height == 3000);
    }
    // The orientation turns the reported size, in the properties and in the details.
    auto doc = openEnglish(".arw", exifTiff(quadrants(), {shorts(0x112, {6})}, exifSize(6000, 4000)));
    const auto p = props(doc);
    CHECK(p.width == 4000 && p.height == 6000);
    CHECK(detail(p, L"Image size") == L"4000 x 6000");
}

EVE_TEST(raw_text_fields_are_cleaned) {
    NoWic noWic;
    const auto p = propsOf(exifTiff(quadrants(),
                                    {ascii(0x10F, "  Acme\x01" "Corp \x07"), ascii(0x110, "Caf\xC3\xA9 \xE2\x80\xAE" "X"),
                                     ascii(0x131, "Caf\xE9 2")},
                                    {}));
    CHECK(detail(p, L"Make") == L"Acme Corp");
    CHECK(detail(p, L"Model") == L"Café ?X");   // UTF-8 is read as such and a bidirectional override is neutralised
    CHECK(detail(p, L"Software") == L"Café 2");   // Latin-1 bytes fall back to Windows-1252
    // Very long strings are cut, and an empty one says nothing.
    const auto q = propsOf(exifTiff(quadrants(), {ascii(0x10F, ""), Tag{0x110, 2, {}, Buffer(300, std::byte{'x'}), {}}}, {}));
    CHECK(detail(q, L"Make").empty());
    CHECK(detail(q, L"Model").size() <= 256);
}

EVE_TEST(raw_brand_is_not_repeated_in_the_comment) {
    NoWic noWic;
    struct Case {
        const char *make, *model;
        const wchar_t* expected;
    };
    const Case cases[]{{"Canon", "Canon EOS R5", L"Canon EOS R5"}, {"NIKON CORPORATION", "NIKON D850", L"NIKON D850"},
                       {"SONY", "ILCE-7M4", L"SONY ILCE-7M4"}, {"OM Digital Solutions", "OM-1", L"OM-1"},
                       {"Canon", "Canonet", L"Canon Canonet"}, {"FUJIFILM", "X-T4", L"FUJIFILM X-T4"},
                       {"Leica Camera AG", "", L"Leica Camera AG"}, {"", "Only Model", L"Only Model"}};
    for (const auto& c : cases) {
        std::vector<Tag> main;
        if (*c.make) main.push_back(ascii(0x10F, c.make));
        if (*c.model) main.push_back(ascii(0x110, c.model));
        const auto p = propsOf(exifTiff(quadrants(), main, {}));
        CHECK(p.comment == std::wstring(L"RAW preview | 64 x 32 | ") + c.expected);
    }
}

EVE_TEST(raw_short_values_are_read_from_the_entry_itself) {
    NoWic noWic;
    // Up to four bytes live inside the directory entry (no offset): "DJI\0" fills it exactly.
    const auto p = propsOf(exifTiff(quadrants(), {ascii(0x10F, "DJI"), ascii(0x110, "X")}, {shorts(0x8827, {100})}));
    CHECK(detail(p, L"Make") == L"DJI" && detail(p, L"Model") == L"X");
    CHECK(p.comment == L"RAW preview | 64 x 32 | DJI X");
    CHECK(detail(p, L"ISO") == L"100");
}

EVE_TEST(raw_unknown_entry_types_and_tags_are_skipped) {
    NoWic noWic;
    const auto p = propsOf(exifTiff(quadrants(),
                                    {Tag{0x10F, 99, {}, buffer("zz"), {}}, Tag{0x9999, 1, {}, buffer("abcdefgh"), {}},
                                     ascii(0x110, "Model Y"), Tag{0x111, 0, {}, buffer("ab"), {}}},
                                    {}));
    CHECK(detail(p, L"Make").empty());
    CHECK(detail(p, L"Model") == L"Model Y");
}

EVE_TEST(raw_uncompressed_rgb_strip_is_a_preview) {
    NoWic noWic;
    constexpr UINT w = 40, h = 30;
    Buffer rgb;
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) {
            rgb.push_back(static_cast<std::byte>(x * 6));   // red grows to the right, green downwards
            rgb.push_back(static_cast<std::byte>(y * 8));
            rgb.push_back(static_cast<std::byte>(77));
        }
    TiffWriter t;
    const auto at = t.blob(rgb);
    auto doc = openEnglish(".dng", t.finish(t.ifd({longs(0x100, {w}), longs(0x101, {h}), shorts(0x102, {8, 8, 8}),
                                                   shorts(0x103, {1}), shorts(0x106, {2}), longs(0x111, {at}),
                                                   shorts(0x115, {3}), longs(0x117, {rgb.size()}), shorts(0x11C, {1})})));
    const auto image = thumb(doc, 128);
    CHECK(image.width == w && image.height == h);
    for (const auto [x, y] : std::array<std::pair<UINT, UINT>, 5>{{{0, 0}, {39, 0}, {0, 29}, {20, 15}, {39, 29}}}) {
        const auto p = pixel(image, x, y);
        CHECK(within(p[2], static_cast<int>(x * 6), 2) && within(p[1], static_cast<int>(y * 8), 2) && within(p[0], 77, 2) && p[3] == 255);
    }
    CHECK(props(doc).width == w);
    // The same data as planar or 16-bit samples, or with a short strip, is not taken for a preview.
    for (const auto& change : {Tag{0x11C, 3, {2}, {}, {}}, Tag{0x102, 3, {16, 16, 16}, {}, {}}, Tag{0x117, 4, {100}, {}, {}}}) {
        TiffWriter v;
        const auto where = v.blob(rgb);
        std::vector<Tag> tags{longs(0x100, {w}), longs(0x101, {h}), shorts(0x102, {8, 8, 8}), shorts(0x103, {1}),
                              shorts(0x106, {2}), longs(0x111, {where}), shorts(0x115, {3}), longs(0x117, {rgb.size()}),
                              shorts(0x11C, {1})};
        std::erase_if(tags, [&](const Tag& t2) { return t2.id == change.id; });
        tags.push_back(change);
        auto odd = openEnglish(".dng", v.finish(v.ifd(tags)));
        CHECK(!odd.handler->render_thumbnail(odd, 64));
    }
}

EVE_TEST(raw_dng_layout_prefers_the_jpeg_preview_over_the_lossless_raw) {
    NoWic noWic;
    const auto& preview = gray(1024, 768, 150);
    // A lossless (SOF3) JPEG is what DNG raw strips hold: never a preview, whatever its declared size.
    Buffer lossless = buffer("\xFF\xD8\xFF\xC3\x00\x0B\x10\x0F\xA0\x17\x70\x01\x01\x11\x00"sv);
    lossless.resize(4096, std::byte{0x55});
    TiffWriter t;
    const auto rawAt = t.blob(lossless), previewAt = t.blob(preview);
    const auto rawIfd = t.ifd({longs(0xFE, {0}), longs(0x100, {6000}), longs(0x101, {4000}), shorts(0x103, {7}),
                               longs(0x111, {rawAt}), longs(0x117, {lossless.size()})});
    const auto previewIfd = t.ifd({longs(0xFE, {1}), longs(0x100, {1024}), longs(0x101, {768}), shorts(0x103, {7}),
                                   longs(0x111, {previewAt}), longs(0x117, {preview.size()})});
    auto doc = openEnglish(".dng", t.finish(t.ifd({undefined(0xC612, {std::byte{1}, std::byte{4}, std::byte{0}, std::byte{0}}),
                                                   ascii(0xC614, "Leica M10"), longs(0x14A, {rawIfd, previewIfd})})));
    const auto p = props(doc);
    CHECK(p.width == 6000 && p.height == 4000);
    CHECK(detail(p, L"Image size") == L"6000 x 4000");
    CHECK(detail(p, L"Model") == L"Leica M10");   // UniqueCameraModel stands in for the missing Model tag
    CHECK(p.comment == L"RAW preview | 1024 x 768 | Leica M10");
    const auto image = thumb(doc, 96);
    CHECK(image.width == 96 && within(level(image), 150, 6));
}

EVE_TEST(raw_sub_ifds_nest_and_directories_chain) {
    NoWic noWic;
    const auto& jpeg = gray(200, 150, 120);
    {
        TiffWriter w;   // IFD0 -> SubIFD -> SubIFD (count one: the offset is stored in the entry)
        const auto at = w.blob(jpeg);
        const auto inner = w.ifd({longs(0xFE, {1}), longs(0x201, {at}), longs(0x202, {jpeg.size()})});
        const auto outer = w.ifd({longs(0xFE, {1}), longs(0x14A, {inner})});
        auto doc = openEnglish(".pef", w.finish(w.ifd({longs(0x14A, {outer})})));
        const auto image = thumb(doc, 96);
        CHECK(image.width == 96 && within(level(image), 120, 6));
    }
    {
        TiffWriter w;   // IFD0 -> IFD1 -> IFD2: the thumbnail is in the third directory
        const auto at = w.blob(jpeg);
        const auto ifd2 = w.ifd({longs(0x201, {at}), longs(0x202, {jpeg.size()})});
        const auto ifd1 = w.ifd({ascii(0x131, "second")}, ifd2);
        auto doc = openEnglish(".pef", w.finish(w.ifd({ascii(0x131, "first")}, ifd1)));
        CHECK(within(level(thumb(doc, 96)), 120, 6));
        CHECK(detail(props(doc), L"Software") == L"first");   // camera data comes from IFD0 only
    }
}

EVE_TEST(raw_jpeg_split_across_strips_is_read_as_one) {
    NoWic noWic;
    const auto& jpeg = gray(200, 150, 120);
    const size_t half = jpeg.size() / 2;
    TiffWriter w;
    const auto at = w.blob(jpeg);
    auto doc = openEnglish(".orf", w.finish(w.ifd({shorts(0x103, {7}), longs(0x111, {at, at + half}),
                                                   longs(0x117, {half, jpeg.size() - half})})));
    const auto image = thumb(doc, 96);
    CHECK(image.width == 96 && within(level(image), 120, 6));
}

EVE_TEST(raw_without_a_preview_still_reports_what_it_knows) {
    NoWic noWic;
    auto doc = openEnglish(".cr2", exifTiff({}, {ascii(0x10F, "Canon"), ascii(0x110, "Canon EOS R5")},
                                            {shorts(0x8827, {640}), longs(0xA002, {8192}), longs(0xA003, {5464})}));
    const auto p = props(doc);
    CHECK(p.comment == L"RAW preview | Canon EOS R5");
    CHECK(p.width == 8192 && p.height == 5464);
    CHECK(detail(p, L"ISO") == L"640" && detail(p, L"Note") == L"No embedded preview");
    const auto image = doc.handler->render_thumbnail(doc, 96);
    CHECK(!image && image.error().message == "No embedded EXIF JPEG");
    // A TIFF that says nothing at all is not worth listing either.
    TiffWriter blank;
    auto empty = openEnglish(".cr2", blank.finish(blank.ifd({})));
    CHECK(!empty.handler->read_properties(empty));
    CHECK(!empty.handler->render_thumbnail(empty, 96));
}

EVE_TEST(raw_the_wic_switch_is_read_at_call_time_and_restored) {
    const auto before = [] {
        wchar_t value[8]{};
        return GetEnvironmentVariableW(L"EVE_RAW_NO_WIC", value, 8) ? std::wstring(value) : std::wstring(L"<unset>");
    };
    const auto initial = before();
    {
        NoWic noWic;
        CHECK(before() == L"1");
        auto doc = openEnglish(".nef", tiffWithPreview(quadrants()));
        CHECK(quadrantLayout(thumb(doc, 128)) == "RGBY");
        _putenv_s("EVE_RAW_NO_WIC", "0");   // a synthetic TIFF takes the embedded route whatever the switch says
        CHECK(quadrantLayout(thumb(doc, 128)) == "RGBY");
        auto second = openEnglish(".nef", tiffWithPreview(quadrants()));
        CHECK(quadrantLayout(thumb(second, 128)) == "RGBY");
    }
    CHECK(before() == initial);
}
}
