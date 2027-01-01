#include "raster_fixtures.h"
#include <cmath>
#include <limits>

// Raster handler, part 1: the legacy samples, the Netpbm family (PBM/PGM/PPM, PAM, PFM), probes, limits and translations.
namespace {
using namespace eve;
using namespace tests;
using namespace tests::raster;

Buffer pam(std::string_view header, const Buffer& data) {
    return join({bytes(header), data});
}

EVE_TEST(raster_legacy_samples) {
    // The raster assertions of core_legacy, kept here so that they run even when that test stops earlier.
    const auto qoi = bytes("qoif\0\0\0\2\0\0\0\1\4\0\xff\xff\0\0\x80\xc0\0\0\0\0\0\0\0\1"sv);
    CHECK(check(".QOI", qoi).channels == 4);
    auto d = open(".qoi", qoi);
    auto bitmap = take(d.handler->render_thumbnail(d, 32));
    CHECK(bitmap.bits[2] == 128 && bitmap.bits[3] == 128 && bitmap.bits[6] == 128);
    auto cut = open(".qoi", qoi.first(15));
    CHECK(!cut.handler->render_thumbnail(cut, 32));
    CHECK(check(".ppm", bytes("P6\n2 1\n255\n\xff\0\0\0\xff\0"sv)).width == 2);
    CHECK(check(".pnm", bytes("P6\n2 1\n255\n\xff\0\0\0\xff\0"sv)).width == 2);
    CHECK(check(".pgm", bytes("P2\n2 1\n255\n0 255\n")).channels == 1);
    CHECK(check(".pbm", bytes("P4\n2 1\n\x80"sv)).width == 2);
    Buffer tga(21);
    put(tga, 2, 2, 1); put(tga, 12, 1, 2); put(tga, 14, 1, 2); put(tga, 16, 24, 1);
    CHECK(check(".tga", tga).width == 1);
    CHECK(check(".hdr", bytes("#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 1\n\x80\x40\x20\x80"sv)).height == 1);
    Buffer pic(111);
    memcpy(pic.data(), "\x53\x80\xf6\x34", 4);
    memcpy(pic.data() + 88, "PICT\0\1\0\1", 8);
    memcpy(pic.data() + 104, "\0\x08\0\xe0", 4);
    CHECK(check(".pic", pic).channels == 3);
    Buffer photoshop(47);
    memcpy(photoshop.data(), "8BPS\0\2", 6);
    memcpy(photoshop.data() + 12, "\0\3\0\0\0\1\0\0\0\1\0\10\0\3", 14);
    CHECK(check(".psb", photoshop).channels == 3);
    photoshop[5] = std::byte{1};
    photoshop.resize(43);
    CHECK(check(".psd", photoshop).channels == 3);
    CHECK(check(".ff", bytes("farbfeld\0\0\0\2\0\0\0\1\xff\xff\0\0\0\0\xff\xff\0\0\xff\xff\0\0\xff\xff"sv)).width == 2);
    for (auto h : HandlerRegistry::handlers())
        for (auto ext : h->extensions()) CHECK(HandlerRegistry{}.lookup(ext) == h);
}

EVE_TEST(raster_registry_knows_every_extension) {
    HandlerRegistry registry;
    for (const auto ext : {".psd", ".psb", ".tga", ".hdr", ".qoi", ".ppm", ".pgm", ".pbm", ".pic", ".pnm", ".ff", ".pam",
                           ".pfm", ".xbm", ".xpm", ".pcx"}) {
        CHECK(registry.lookup(ext) == &rasterExt());
        CHECK(!HandlerRegistry::blocked(ext));
    }
    CHECK(std::string(rasterExt().name()) == "RasterExtHandler");
    CHECK(rasterExt().extensions().size() == 16);
}

EVE_TEST(raster_pnm_ascii_bitmap) {
    // P1: 1 is black, the digits need no separators and comments run to the end of the line.
    const auto p1 = buffer("P1\n# drawn by hand\n3 2 # size\n010\n1 0 1\n");
    const auto bm = render(".pbm", p1);
    dims(bm, 3, 2);
    grays(bm, {255, 0, 255, 0, 255, 0});
    const auto info = props(".pbm", p1);
    CHECK(info.width == 3 && info.height == 2 && info.channels == 1);
    CHECK(info.comment == L"3 x 2 | 1 channel");
    CHECK(detail(info, L"Image format") == L"PBM (P1)");
    CHECK(detail(info, L"Bits per channel") == L"1");
    CHECK(detail(info, L"Maximum sample value") == L"<missing>");
    // The same digits separated by blanks.
    grays(render(".pbm", buffer("P1 3 1 1 0 1")), {0, 255, 0});
}

EVE_TEST(raster_pnm_binary_bitmap_rows_are_padded) {
    // P4: each row is padded to whole bytes; the padding bits (here 1) must not leak into the image.
    const auto p4 = join({bytes("P4\n10 2\n"), octets({0xAA, 0xC0, 0x00, 0x3F})});
    const auto bm = render(".pbm", p4);
    dims(bm, 10, 2);
    for (UINT x = 0; x < 10; ++x) {
        const unsigned top = (x % 2 == 0 || x == 9) ? 0 : 255;
        pix(bm, x, 0, top, top, top);
        pix(bm, x, 1, 255, 255, 255);
    }
    CHECK(detail(props(".pbm", p4), L"Image format") == L"PBM (P4)");
}

EVE_TEST(raster_pnm_gray_levels_are_scaled_from_maxval) {
    // (v * 255 + maxval / 2) / maxval
    grays(render(".pgm", buffer("P2\n3 1\n15\n0 7 15\n")), {0, 119, 255});
    // Samples above maxval are clamped instead of wrapping around.
    grays(render(".pgm", buffer("P2\n2 1\n15\n3 99\n")), {51, 255});
    const auto info = props(".pgm", buffer("P2\n3 1\n15\n0 7 15\n"));
    CHECK(detail(info, L"Maximum sample value") == L"15");
    CHECK(detail(info, L"Image format") == L"PGM (P2)");
    // 16-bit binary samples are big-endian.
    const auto deep = join({bytes("P5\n2 1\n65535\n"), octets({0xFF, 0xFF, 0x80, 0x00})});
    grays(render(".pgm", deep), {255, 128});
    const auto deepInfo = props(".pgm", deep);
    CHECK(detail(deepInfo, L"Bits per channel") == L"16");
    CHECK(detail(deepInfo, L"Maximum sample value") == L"<missing>");
    // A raster whose first byte looks like a comment or a blank is still raster data.
    grays(render(".pgm", join({bytes("P5\n2 1\n255\n"), octets({'#', ' '})})), {35, 32});
    grays(render(".pgm", join({bytes("P5\n1 1\n255# comment\n"), octets({0x7F})})), {127});
}

EVE_TEST(raster_pnm_color_variants) {
    // ASCII colour with comments between every header token.
    const auto p3 = buffer("P3\n# c1\n2 # two\n1\n# maxval\n255\n255 0 0  0 0 255\n");
    const auto bm = render(".ppm", p3);
    dims(bm, 2, 1);
    pix(bm, 0, 0, 255, 0, 0);
    pix(bm, 1, 0, 0, 0, 255);
    CHECK(props(".ppm", p3).channels == 3);
    // 16-bit samples with an unusual maxval: 1000 -> 255, 500 -> 128.
    const auto wide = join({bytes("P6\n2 1\n1000\n"), octets({0x03, 0xE8, 0x01, 0xF4, 0, 0, 0, 0, 0x03, 0xE8, 0x03, 0xE8})});
    const auto deep = render(".ppm", wide);
    pix(deep, 0, 0, 255, 128, 0);
    pix(deep, 1, 0, 0, 255, 255);
    CHECK(detail(props(".ppm", wide), L"Maximum sample value") == L"1000");
    // Windows line endings in the header: the CRLF after maxval is a single separator.
    const auto crlf = join({bytes("P6\r\n1 1\r\n255\r\n"), octets({10, 20, 30})});
    pix(render(".ppm", crlf), 0, 0, 10, 20, 30);
    // The extension does not matter as long as the content is a Netpbm image.
    pix(render(".pnm", crlf), 0, 0, 10, 20, 30);
    pix(render(".pbm", crlf), 0, 0, 10, 20, 30);
}

EVE_TEST(raster_pam_tuple_types) {
    const auto rgba = pam("P7\nWIDTH 2\nHEIGHT 1\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n",
                          octets({255, 0, 0, 128, 0, 255, 0, 255}));
    auto bm = render(".pam", rgba);
    dims(bm, 2, 1);
    pix(bm, 0, 0, 128, 0, 0, 128);      // premultiplied
    pix(bm, 1, 0, 0, 255, 0, 255);
    auto info = props(".pam", rgba);
    CHECK(info.channels == 4);
    CHECK(detail(info, L"Image format") == L"PAM");
    CHECK(detail(info, L"Tuple type") == L"RGB_ALPHA");

    const auto ga = pam("P7\n# comment\nWIDTH 1\nHEIGHT 1\nDEPTH 2\nMAXVAL 255\nTUPLTYPE GRAYSCALE_ALPHA\nENDHDR\n",
                        octets({200, 100}));
    pix(render(".pam", ga), 0, 0, 78, 78, 78, 100);
    CHECK(props(".pam", ga).channels == 2);

    const auto bw = pam("P7\nWIDTH 2\nHEIGHT 1\nDEPTH 1\nMAXVAL 1\nTUPLTYPE BLACKANDWHITE\nENDHDR\n", octets({1, 0}));
    grays(render(".pam", bw), {255, 0});

    const auto cmyk = pam("P7\nWIDTH 2\nHEIGHT 1\nDEPTH 4\nMAXVAL 255\nTUPLTYPE CMYK\nENDHDR\n",
                          octets({255, 0, 0, 0, 0, 0, 0, 255}));
    bm = render(".pam", cmyk);
    pix(bm, 0, 0, 0, 255, 255);         // cyan
    pix(bm, 1, 0, 0, 0, 0);             // black key

    // Without TUPLTYPE the depth decides.
    const auto bare = pam("P7\nWIDTH 1\nHEIGHT 1\nDEPTH 3\nMAXVAL 255\nENDHDR\n", octets({1, 2, 3}));
    pix(render(".pam", bare), 0, 0, 1, 2, 3);

    const auto deep = pam("P7\nWIDTH 3\nHEIGHT 1\nDEPTH 1\nMAXVAL 65535\nTUPLTYPE GRAYSCALE\nENDHDR\n",
                          octets({0xFF, 0xFF, 0, 0, 0x80, 0}));
    grays(render(".pam", deep), {255, 0, 128});
}

EVE_TEST(raster_pam_rejects_bad_headers) {
    // No ENDHDR, a depth too small for the tuple type, and an impossible maxval.
    CHECK(propertiesError(".pam", buffer("P7\nWIDTH 1\nHEIGHT 1\nDEPTH 1\nMAXVAL 255\n")) == "Invalid image header");
    CHECK(renderError(".pam", buffer("P7\nWIDTH 1\nHEIGHT 1\nDEPTH 1\nMAXVAL 255\nTUPLTYPE RGB\nENDHDR\nx")) ==
          "Invalid image header");
    CHECK(propertiesError(".pam", buffer("P7\nWIDTH 1\nHEIGHT 1\nDEPTH 1\nMAXVAL 70000\nENDHDR\nx")) ==
          "Unsupported image variant");
    CHECK(renderError(".pam", buffer("P7\nWIDTH 4\nHEIGHT 4\nDEPTH 3\nMAXVAL 255\nENDHDR\nabc")) == "Image data is truncated");
}

EVE_TEST(raster_pfm_floats_are_tone_mapped) {
    // A negative scale means little-endian floats; 0.5 linear is 188 in sRGB.
    const auto gray = join({bytes("Pf\n3 1\n-1.0\n"), floats({0.f, .5f, 1.f})});
    grays(render(".pfm", gray), {0, 188, 255});
    const auto info = props(".pfm", gray);
    CHECK(info.channels == 1);
    CHECK(detail(info, L"Image format") == L"PFM (grayscale)");
    CHECK(detail(info, L"Sample byte order") == L"little-endian");
    CHECK(detail(info, L"Bits per channel") == L"32");
    // A positive scale means big-endian floats.
    const auto big = join({bytes("Pf\n2 1\n1.0\n"), floats({.5f, 1.f}, false)});
    grays(render(".pfm", big), {188, 255});
    CHECK(detail(props(".pfm", big), L"Sample byte order") == L"big-endian");
    // PFM rows run from the bottom to the top: the first row of the file ends up at the bottom.
    const auto rows = join({bytes("PF\n1 2\n-1\n"), floats({1, 0, 0, 0, 0, 1})});
    const auto bm = render(".pfm", rows);
    dims(bm, 1, 2);
    pix(bm, 0, 0, 0, 0, 255);
    pix(bm, 0, 1, 255, 0, 0);
    CHECK(props(".pfm", rows).channels == 3);
    CHECK(detail(props(".pfm", rows), L"Image format") == L"PFM (RGB)");
    // Whatever the extension, the Netpbm magic decides.
    pix(render(".pnm", rows), 0, 0, 0, 0, 255);
    // Negative numbers and NaN are black, infinity is white.
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    grays(render(".pfm", join({bytes("Pf\n3 1\n-1\n"), floats({-1.f, nan, inf})})), {0, 0, 255});
}

EVE_TEST(raster_pfm_exposure_rule_for_hdr_content) {
    // White is 1.0. When the 99th percentile of the luminance exceeds 4 the image is divided by it.
    const auto ten = [](float left, float right) {
        Out o;
        o.str("Pf\n10 10\n-1\n");
        for (int y = 0; y < 10; ++y)
            for (int x = 0; x < 10; ++x) o.f32(x < 5 ? left : right);
        return o.done();
    };
    const auto hdr = ten(8.f, 4.f);
    const auto bm = render(".pfm", hdr);
    pix(bm, 0, 0, 255, 255, 255);       // 8 / 8
    pix(bm, 9, 9, 188, 188, 188);       // 4 / 8 = 0.5
    CHECK(detail(props(".pfm", hdr), L"Display exposure") == L"\u00f7 8");
    // Below 4 the image is still display-referred: no scaling, the highlights clip.
    const auto edge = ten(3.5f, 3.5f);
    grays(render(".pfm", edge, 16), {255, 255, 255});
    CHECK(detail(props(".pfm", edge), L"Display exposure") == L"<missing>");
    // Ordinary content keeps its values.
    const auto sdr = ten(.5f, .25f);
    const auto normal = render(".pfm", sdr);
    pix(normal, 0, 0, 188, 188, 188);
    pix(normal, 9, 0, 137, 137, 137);
    CHECK(detail(props(".pfm", sdr), L"Display exposure") == L"<missing>");
    // A few very bright pixels (below the 99th percentile) do not darken the image.
    Out spark;
    spark.str("Pf\n10 10\n-1\n");
    for (int i = 0; i < 100; ++i) spark.f32(i == 0 ? 1000.f : .5f);
    pix(render(".pfm", spark.b), 1, 9, 188, 188, 188);
}

EVE_TEST(raster_pnm_rejects_bad_input) {
    // Foreign magic numbers never reach the decoder.
    CHECK(!opens(".pnm", buffer("P9\n1 1\n255\n\0")));
    CHECK(!opens(".ppm", buffer("Q6\n1 1\n255\n\0\0\0")));
    CHECK(!opens(".pgm", buffer("P")));
    CHECK(propertiesError(".pgm", buffer("P5\n0 1\n255\n")) == "Image dimensions are out of range");
    CHECK(propertiesError(".pgm", buffer("P5\n32768 32768\n255\n")) == "Image dimensions are out of range");
    CHECK(propertiesError(".ppm", buffer("P6\n20000 20000\n255\n")) == "Image dimensions are out of range");
    CHECK(propertiesError(".pgm", buffer("P5\n1 1\n0\n\0")) == "Unsupported image variant");
    CHECK(propertiesError(".pgm", buffer("P5\n1 1\n65536\n\0")) == "Unsupported image variant");
    // The largest allowed image is 16 Mi pixels: the header is fine, the missing raster is not.
    const auto bomb = join({bytes("P6\n4096 4096\n255\n"), octets({1, 2, 3, 4, 5, 6, 7, 8, 9, 10})});
    const auto info = props(".ppm", bomb);
    CHECK(info.width == 4096 && info.height == 4096 && info.channels == 3);
    CHECK(renderError(".ppm", bomb) == "Image data is truncated");
    CHECK(propertiesError(".ppm", buffer("P6\n4097 4096\n255\n")) == "Image dimensions are out of range");
    // Damaged rasters fail at render time; the properties only need the header.
    CHECK(props(".pgm", buffer("P5\n4 4\n255\nabc")).width == 4);
    CHECK(renderError(".pgm", buffer("P5\n4 4\n255\nabc")) == "Image data is truncated");
    CHECK(renderError(".pgm", buffer("P2\n2 1\n255\n0 x\n")) == "Invalid image data");
    CHECK(renderError(".pgm", buffer("P2\n2 1\n255\n7\n")) == "Image data is truncated");
    CHECK(renderError(".pbm", buffer("P1\n2 1\n0 2\n")) == "Invalid image data");
    CHECK(renderError(".pbm", buffer("P4\n16 16\n\xff\xff")) == "Image data is truncated");
    CHECK(renderError(".pfm", join({bytes("PF\n2 2\n-1\n"), floats({1, 2, 3})})) == "Image data is truncated");
    CHECK(propertiesError(".pfm", buffer("Pf\n2 2\n0\n")) == "Invalid image header");
}

EVE_TEST(raster_pnm_french_labels) {
    const auto sample = join({bytes("P6\n2 1\n1000\n"), octets({0, 1, 0, 2, 0, 3, 0, 4, 0, 5, 0, 6})});
    const auto info = propsFrench(".ppm", sample);
    CHECK(info.comment == L"2 x 1 | 3 canaux");
    CHECK(detail(info, L"Format d\u2019image") == L"PPM (P6)");
    CHECK(detail(info, L"Bits par canal") == L"16");
    CHECK(detail(info, L"Valeur maximale des \u00e9chantillons") == L"1000");
    const auto pfm = join({bytes("Pf\n1 1\n-1\n"), floats({.5f})});
    CHECK(detail(propsFrench(".pfm", pfm), L"Ordre des octets des \u00e9chantillons") == L"petit-boutiste");
    const auto english = props(".pfm", pfm);
    CHECK(detail(english, L"Sample byte order") == L"little-endian");
    const auto tuple = pam("P7\nWIDTH 1\nHEIGHT 1\nDEPTH 1\nMAXVAL 255\nTUPLTYPE GRAYSCALE\nENDHDR\n", octets({9}));
    CHECK(detail(propsFrench(".pam", tuple), L"Type de tuple") == L"GRAYSCALE");
}

EVE_TEST(raster_reject_messages_are_translated) {
    const auto french = take(Language::parse("fr"));
    for (const auto* message : {L"Image data is truncated", L"Unsupported image variant", L"Invalid image header",
                                L"Invalid image data", L"Image dimensions are out of range", L"Cannot decode the image",
                                L"Unexpected decoder failure", L"Out of memory while decoding"})
        CHECK(french.text(message) != message);
}

EVE_TEST(raster_pnm_fuzz) {
    const Buffer samples[]{
        buffer("P1\n# c\n5 3\n01010 10101 01010\n"),
        join({bytes("P4\n10 3\n"), octets({0xAA, 0xC0, 0x55, 0x40, 0xFF, 0xC0})}),
        buffer("P2\n4 2\n15\n0 1 2 3 4 5 6 7\n"),
        join({bytes("P5\n3 2\n65535\n"), octets({0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11})}),
        buffer("P3\n2 2\n255\n255 0 0 0 255 0 0 0 255 1 2 3\n"),
        join({bytes("P6\n2 2\n255\n"), octets({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12})}),
        pam("P7\nWIDTH 2\nHEIGHT 2\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", Buffer(16, std::byte{77})),
        join({bytes("Pf\n3 2\n-1\n"), floats({0, .1f, .2f, .3f, .4f, 50.f})}),
        join({bytes("PF\n2 1\n1\n"), floats({1, 2, 3, 4, 5, 6}, false)}),
    };
    for (const auto& sample : samples) {
        for (const char* ext : {".pnm", ".ppm", ".pam", ".pfm"}) fuzz(ext, sample);
        CHECK(opens(".pnm", sample));
    }
}
}
