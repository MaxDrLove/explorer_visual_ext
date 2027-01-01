#include "raster_fixtures.h"

// Raster handler, part 3: Radiance HDR pictures and Photoshop documents.
namespace {
using namespace eve;
using namespace tests;
using namespace tests::raster;

// ---- Radiance -------------------------------------------------------------------------------------------------
using Rgbe = std::array<unsigned, 4>;
// Mantissa 128 with exponent 129 is exactly 1.0, so these are the primary colours at full intensity.
constexpr Rgbe redE{128, 0, 0, 129}, greenE{0, 128, 0, 129}, blueE{0, 0, 128, 129}, yellowE{128, 128, 0, 129};

Buffer flat(std::initializer_list<Rgbe> pixels) {
    Out o;
    for (const auto& p : pixels)
        for (const auto v : p) o.u8(v);
    return o.done();
}
Buffer hdrFile(std::string_view resolution, Bytes body, std::string_view format = "32-bit_rle_rgbe") {
    Out o;
    o.str("#?RADIANCE\n# written by a test\nFORMAT=").str(format).str("\n\n").str(resolution).str("\n").raw(body);
    return o.done();
}

EVE_TEST(raster_hdr_orientations) {
    // The file holds the scanlines [red, green] and [blue, yellow].
    const auto body = flat({redE, greenE, blueE, yellowE});
    struct Case { const char* resolution; Rgb tl, tr, bl, br; };
    const Case cases[]{
        {"-Y 2 +X 2", kRed, kGreen, kBlue, kYellow},        // the usual top-down, left-to-right layout
        {"+Y 2 +X 2", kBlue, kYellow, kRed, kGreen},        // bottom-up
        {"-Y 2 -X 2", kGreen, kRed, kYellow, kBlue},        // mirrored
        {"+Y 2 -X 2", kYellow, kBlue, kGreen, kRed},
        {"+X 2 -Y 2", kRed, kBlue, kGreen, kYellow},        // scanlines are columns
        {"-X 2 +Y 2", kYellow, kGreen, kBlue, kRed},
    };
    for (const auto& c : cases) quad(render(".hdr", hdrFile(c.resolution, body)), c.tl, c.tr, c.bl, c.br);
    // Non-square images keep their proportions in every layout.
    const auto wide = flat({redE, greenE, blueE, yellowE, redE, greenE});
    dims(render(".hdr", hdrFile("-Y 2 +X 3", wide)), 3, 2);
    dims(render(".hdr", hdrFile("+X 2 -Y 3", wide)), 2, 3);
    const auto info = props(".hdr", hdrFile("-Y 2 +X 3", wide));
    CHECK(info.width == 3 && info.height == 2 && info.channels == 3);
    CHECK(detail(info, L"Image format") == L"Radiance HDR");
    CHECK(detail(info, L"Color model") == L"RGBE");
    dims(render(".hdr", hdrFile("+X 2 -Y 3", wide), 64, true), 2, 3);
}

EVE_TEST(raster_hdr_run_length_coding) {
    // Scanlines of 8 to 32767 pixels may be coded as 02 02 <width>, then four planes of runs and literals.
    Out coded;
    coded.u8(2).u8(2).be(8, 2);
    coded.u8(128 + 8).u8(128);                                  // red: eight times 128
    coded.u8(8);                                                // green: eight literals, alternating 128 and 0
    for (int i = 0; i < 8; ++i) coded.u8(i % 2 ? 0 : 128);
    coded.u8(128 + 5).u8(0).u8(3).u8(0).u8(0).u8(0);            // blue: a run of five zeros, then three literals
    coded.u8(128 + 8).u8(129);                                  // exponent
    const auto second = flat({blueE, blueE, blueE, blueE, blueE, blueE, blueE, blueE});   // a flat scanline
    const auto bm = render(".hdr", hdrFile("-Y 2 +X 8", join({coded.b, second})));
    dims(bm, 8, 2);
    for (UINT x = 0; x < 8; ++x) {
        expect(bm, x, 0, x % 2 ? kRed : kYellow);
        expect(bm, x, 1, kBlue);
    }
    // The original scheme: a pixel (1, 1, 1, n) repeats its predecessor n times.
    const auto old = render(".hdr", hdrFile("-Y 1 +X 4", flat({redE, {1, 1, 1, 3}})));
    dims(old, 4, 1);
    for (UINT x = 0; x < 4; ++x) expect(old, x, 0, kRed);
    // Too wide a run, a zero count and a wrong scanline width are damage, not data.
    Out overrun;
    overrun.u8(2).u8(2).be(8, 2).u8(128 + 9).u8(0);
    CHECK(renderError(".hdr", hdrFile("-Y 1 +X 8", overrun.b)) == "Invalid image data");
    Out zero;
    zero.u8(2).u8(2).be(8, 2).u8(0);
    CHECK(renderError(".hdr", hdrFile("-Y 1 +X 8", zero.b)) == "Invalid image data");
    Out narrow;
    narrow.u8(2).u8(2).be(9, 2).u8(128 + 8).u8(0);
    CHECK(renderError(".hdr", hdrFile("-Y 1 +X 8", narrow.b)) == "Invalid image data");
    CHECK(renderError(".hdr", hdrFile("-Y 1 +X 8", octets({2, 2, 0, 8, 136, 128}))) == "Image data is truncated");
}

EVE_TEST(raster_hdr_tone_mapping) {
    // value = mantissa * 2^(exponent - 136): 128 * 2^-8 = 0.5, which is 188 in sRGB.
    pix(render(".hdr", hdrFile("-Y 1 +X 1", flat({{128, 128, 128, 128}}))), 0, 0, 188, 188, 188);
    pix(render(".hdr", hdrFile("-Y 1 +X 1", flat({{200, 100, 50, 0}}))), 0, 0, 0, 0, 0);     // exponent 0 is black
    pix(render(".hdr", hdrFile("-Y 1 +X 1", flat({{255, 255, 255, 140}}))), 0, 0, 255, 255, 255);    // rescaled to white
    // Above a 99th percentile of 4 the picture is divided by it; below, highlights clip.
    Out bright;
    for (int y = 0; y < 10; ++y)
        for (int x = 0; x < 10; ++x)
            for (const unsigned v : {128u, 128u, 128u, x < 5 ? 132u : 131u}) bright.u8(v);     // 8.0 and 4.0
    const auto scaled = render(".hdr", hdrFile("-Y 10 +X 10", bright.b));
    pix(scaled, 0, 0, 255, 255, 255);
    pix(scaled, 9, 9, 188, 188, 188);
    // XYZE stores CIE coordinates: equal-energy white (1, 1, 1) is a little red in sRGB.
    const auto xyz = render(".hdr", hdrFile("-Y 1 +X 1", flat({{128, 128, 128, 129}}), "32-bit_rle_xyze"));
    const auto p = pixel(xyz, 0, 0);    // B, G, R, A
    CHECK(p[2] == 255 && p[1] >= 248 && p[1] <= 250 && p[0] >= 243 && p[0] <= 246 && p[3] == 255);
    CHECK(detail(props(".hdr", hdrFile("-Y 1 +X 1", flat({redE}), "32-bit_rle_xyze")), L"Color model") == L"XYZE");
}

EVE_TEST(raster_hdr_rejects_bad_input) {
    CHECK(!opens(".hdr", buffer("#!RADIANCE\n\n-Y 1 +X 1\n")));
    CHECK(!opens(".hdr", buffer("P6\n1 1\n255\n\0\0\0")));
    const auto one = flat({redE});
    CHECK(propertiesError(".hdr", hdrFile("-Y 1 +X 1", one, "32-bit_rle_cmyk")) == "Unsupported image variant");
    CHECK(propertiesError(".hdr", hdrFile("-Y x +X 1", one)) == "Invalid image header");
    CHECK(propertiesError(".hdr", hdrFile("-Y 1 +Y 1", one)) == "Invalid image header");
    CHECK(propertiesError(".hdr", hdrFile("-Y 1", one)) == "Invalid image header");
    CHECK(propertiesError(".hdr", hdrFile("Y 1 X 1", one)) == "Invalid image header");
    CHECK(propertiesError(".hdr", hdrFile("-Y 0 +X 1", one)) == "Image dimensions are out of range");
    CHECK(propertiesError(".hdr", hdrFile("-Y 40000 +X 1", one)) == "Image dimensions are out of range");
    CHECK(propertiesError(".hdr", hdrFile("-Y 4097 +X 4096", one)) == "Image dimensions are out of range");
    CHECK(propertiesError(".hdr", buffer("#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n")) == "Image data is truncated");
    // The largest allowed picture announces 16 Mi pixels; the missing data is noticed before any real work.
    const auto limit = hdrFile("-Y 4096 +X 4096", one);
    CHECK(props(".hdr", limit).width == 4096);
    const auto start = std::chrono::steady_clock::now();
    CHECK(renderError(".hdr", limit) == "Image data is truncated");
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    const auto cut = hdrFile("-Y 2 +X 2", flat({redE, greenE, blueE}));
    CHECK(props(".hdr", cut).height == 2);
    CHECK(renderError(".hdr", cut) == "Image data is truncated");
}

// ---- Photoshop ------------------------------------------------------------------------------------------------
struct Psd {
    unsigned version = 1, channels = 3, depth = 8, mode = 3;
    UINT w = 2, h = 2;
    Buffer colors;      // colour mode data (768 bytes of colour tables for indexed images)
    Buffer layers;      // payload of the layer and mask information section
    unsigned compression = 0;
};
Buffer psdFile(const Psd& s, Bytes image) {
    Out o;
    o.str("8BPS").be(s.version, 2).zeros(6).be(s.channels, 2).be(s.h, 4).be(s.w, 4).be(s.depth, 2).be(s.mode, 2);
    o.be(s.colors.size(), 4).raw(s.colors);
    o.be(0, 4);     // image resources
    o.be(s.layers.size(), s.version == 2 ? 8 : 4).raw(s.layers);
    o.be(s.compression, 2).raw(image);
    return o.done();
}
// The layer information block of a merged image whose first extra channel is its transparency when `count` < 0.
Buffer layerInfo(unsigned version, int count) {
    Out o;
    o.be(2, version == 2 ? 8 : 4).be(static_cast<unsigned>(count) & 0xffff, 2);
    return o.done();
}
std::vector<Buffer> rowsOf(Bytes planar, size_t rowBytes) {
    std::vector<Buffer> rows;
    for (size_t at = 0; at + rowBytes <= planar.size(); at += rowBytes)
        rows.emplace_back(planar.begin() + at, planar.begin() + at + rowBytes);
    return rows;
}
Buffer packBits(Bytes row) {
    Out o;
    for (size_t i = 0; i < row.size();) {
        size_t run = 1;
        while (i + run < row.size() && row[i + run] == row[i] && run < 128) ++run;
        if (run > 1) {
            o.u8(257 - run).u8(std::to_integer<unsigned>(row[i]));
            i += run;
            continue;
        }
        size_t n = 1;
        while (i + n < row.size() && n < 128 && !(i + n + 1 < row.size() && row[i + n] == row[i + n + 1])) ++n;
        o.u8(n - 1);
        for (size_t k = 0; k < n; ++k) o.u8(std::to_integer<unsigned>(row[i + k]));
        i += n;
    }
    return o.done();
}
// PackBits image data: a table with the byte count of every row of every channel, then the rows.
Buffer packedPlanes(unsigned version, Bytes planar, size_t rowBytes) {
    Out table, data;
    for (const auto& row : rowsOf(planar, rowBytes)) {
        const auto coded = packBits(row);
        table.be(coded.size(), version == 2 ? 4 : 2);
        data.raw(coded);
    }
    return join({table.b, data.b});
}
// ZIP with prediction: every row holds the difference to its left neighbour (bytes or big-endian words).
Buffer predicted(Bytes planar, size_t rowBytes, bool words) {
    Buffer out(planar.begin(), planar.end());
    for (size_t row = 0; row + rowBytes <= planar.size(); row += rowBytes) {
        if (words) {
            for (size_t i = rowBytes - 2; i >= 2; i -= 2) {
                const unsigned now = std::to_integer<unsigned>(planar[row + i]) << 8 | std::to_integer<unsigned>(planar[row + i + 1]);
                const unsigned before = std::to_integer<unsigned>(planar[row + i - 2]) << 8 | std::to_integer<unsigned>(planar[row + i - 1]);
                out[row + i] = static_cast<std::byte>(((now - before) >> 8) & 255);
                out[row + i + 1] = static_cast<std::byte>((now - before) & 255);
            }
        } else {
            for (size_t i = rowBytes - 1; i >= 1; --i)
                out[row + i] = static_cast<std::byte>(std::to_integer<unsigned>(planar[row + i]) -
                                                      std::to_integer<unsigned>(planar[row + i - 1]));
        }
    }
    return out;
}

// 2 x 2 RGB in planes: red plane, green plane, blue plane.
const Buffer rgbPlanes = octets({255, 0, 0, 10, 0, 255, 0, 20, 0, 0, 255, 30});
void checkRgb(const Bitmap& bm) {
    dims(bm, 2, 2);
    expect(bm, 0, 0, kRed);
    expect(bm, 1, 0, kGreen);
    expect(bm, 0, 1, kBlue);
    expect(bm, 1, 1, {10, 20, 30});
}

EVE_TEST(raster_psd_raw_rgb_and_properties) {
    const auto file = psdFile(Psd{}, rgbPlanes);
    checkRgb(render(".psd", file));
    const auto info = props(".psd", file);
    CHECK(info.width == 2 && info.height == 2 && info.channels == 3);
    CHECK(info.comment == L"2 x 2 | 3 channels");
    CHECK(detail(info, L"Image format") == L"Photoshop PSD");
    CHECK(detail(info, L"Color model") == L"RGB");
    CHECK(detail(info, L"Bits per channel") == L"8");
    CHECK(detail(info, L"Image compression") == L"Uncompressed");
    CHECK(detail(info, L"Layers") == L"<missing>");
    // The same content as a large document: version 2 has wider length fields.
    Psd big;
    big.version = 2;
    const auto psb = psdFile(big, rgbPlanes);
    checkRgb(render(".psb", psb));
    CHECK(detail(props(".psb", psb), L"Image format") == L"Photoshop PSB");
    // Either extension takes either version; the signature and the version decide.
    CHECK(opens(".psb", file) && opens(".psd", psb));
    // A preview is the same picture as the thumbnail.
    checkRgb(render(".psd", file, 64, true));
}

EVE_TEST(raster_psd_compression_methods) {
    // PackBits (1): row byte counts for every row of every channel come first; 16 bits for PSD, 32 bits for PSB.
    for (const unsigned version : {1u, 2u}) {
        Psd rle;
        rle.version = version;
        rle.compression = 1;
        const auto file = psdFile(rle, packedPlanes(version, rgbPlanes, 2));
        checkRgb(render(version == 2 ? ".psb" : ".psd", file));
        CHECK(detail(props(version == 2 ? ".psb" : ".psd", file), L"Image compression") == L"RLE");
    }
    // Long runs and literal stretches in a single row.
    Psd wide;
    wide.channels = 1;
    wide.mode = 1;
    wide.w = 300;
    wide.h = 1;
    wide.compression = 1;
    Buffer row(300, std::byte{7});
    for (size_t i = 100; i < 140; ++i) row[i] = static_cast<std::byte>(i);
    const auto rowFile = psdFile(wide, packedPlanes(1, row, 300));
    const auto bm = render(".psd", rowFile);
    dims(bm, 300, 1);
    for (UINT x = 0; x < 300; x += 7) {
        const auto v = std::to_integer<unsigned>(row[x]);
        expect(bm, x, 0, {v, v, v});
    }
    // ZIP (2) and ZIP with prediction (3).
    Psd zip;
    zip.compression = 2;
    const auto zipped = psdFile(zip, zlib(rgbPlanes));
    checkRgb(render(".psd", zipped));
    CHECK(detail(props(".psd", zipped), L"Image compression") == L"ZIP");
    Psd delta;
    delta.compression = 3;
    const auto predictedFile = psdFile(delta, zlib(predicted(rgbPlanes, 2, false)));
    checkRgb(render(".psd", predictedFile));
    CHECK(detail(props(".psd", predictedFile), L"Image compression") == L"ZIP with prediction");
    // Unknown methods are reported by the decoder, not by the properties.
    Psd odd;
    odd.compression = 9;
    const auto unknown = psdFile(odd, rgbPlanes);
    CHECK(detail(props(".psd", unknown), L"Image compression") == L"<missing>");
    CHECK(renderError(".psd", unknown) == "Unsupported image variant");
}

EVE_TEST(raster_psd_color_modes) {
    // Gray with transparency: the layer section says that the first extra channel belongs to the merged image.
    Psd ga;
    ga.channels = 2;
    ga.mode = 1;
    ga.w = 2;
    ga.h = 1;
    ga.layers = layerInfo(1, -1);
    const auto alpha = psdFile(ga, octets({200, 100, 128, 255}));
    const auto bm = render(".psd", alpha);
    pix(bm, 0, 0, 100, 100, 100, 128);          // premultiplied
    pix(bm, 1, 0, 100, 100, 100, 255);
    const auto info = props(".psd", alpha);
    CHECK(info.channels == 2 && info.comment == L"2 x 1 | 2 channels");
    CHECK(detail(info, L"Color model") == L"Grayscale" && detail(info, L"Layers") == L"1");
    // A positive layer count means that the extra channel is a mask, not transparency.
    ga.layers = layerInfo(1, 1);
    grays(render(".psd", psdFile(ga, octets({200, 100, 128, 255}))), {200, 100});
    Psd big = ga;
    big.version = 2;
    big.layers = layerInfo(2, -1);
    pix(render(".psb", psdFile(big, octets({200, 100, 128, 255}))), 0, 0, 100, 100, 100, 128);

    // CMYK is stored inverted: 255 means no ink at all.
    Psd cmyk;
    cmyk.channels = 4;
    cmyk.mode = 4;
    cmyk.w = 2;
    cmyk.h = 1;
    const auto ink = render(".psd", psdFile(cmyk, octets({255, 0, 255, 255, 255, 255, 255, 128})));
    expect(ink, 0, 0, kWhite);
    expect(ink, 1, 0, {0, 128, 128});           // full cyan ink under 50 % black
    CHECK(detail(props(".psd", psdFile(cmyk, octets({255, 0, 255, 255, 255, 255, 255, 128}))), L"Color model") == L"CMYK");

    // Indexed colour: the colour mode data holds the R, G and B tables.
    Psd indexed;
    indexed.channels = 1;
    indexed.mode = 2;
    indexed.w = 3;
    indexed.h = 1;
    indexed.colors.assign(768, std::byte{0});
    indexed.colors[0] = std::byte{255};
    indexed.colors[256 + 1] = std::byte{255};
    indexed.colors[512 + 2] = std::byte{255};
    const auto palette = render(".psd", psdFile(indexed, octets({0, 1, 2})));
    expect(palette, 0, 0, kRed);
    expect(palette, 1, 0, kGreen);
    expect(palette, 2, 0, kBlue);

    // Bitmap: one bit per pixel, 1 is black, rows are padded to whole bytes.
    Psd bw;
    bw.channels = 1;
    bw.mode = 0;
    bw.depth = 1;
    bw.w = 10;
    bw.h = 2;
    const auto mono = render(".psd", psdFile(bw, octets({0xAA, 0xC0, 0x00, 0x00})));
    grays(mono, {0, 255, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255});

    // Lab: white and black.
    Psd lab;
    lab.mode = 9;
    lab.w = 2;
    lab.h = 1;
    const auto colors = render(".psd", psdFile(lab, octets({255, 0, 128, 128, 128, 128})));
    const auto white = pixel(colors, 0, 0), black = pixel(colors, 1, 0);
    CHECK(white[0] >= 253 && white[1] >= 253 && white[2] >= 253);
    CHECK(black[0] <= 2 && black[1] <= 2 && black[2] <= 2);

    // Multichannel and duotone images show their first channel as gray.
    Psd spot;
    spot.channels = 2;
    spot.mode = 7;
    spot.w = 2;
    spot.h = 1;
    grays(render(".psd", psdFile(spot, octets({50, 60, 1, 2}))), {50, 60});
    spot.channels = 1;
    spot.mode = 8;
    grays(render(".psd", psdFile(spot, octets({70, 80}))), {70, 80});
    CHECK(detail(props(".psd", psdFile(spot, octets({70, 80}))), L"Color model") == L"Duotone");
}

EVE_TEST(raster_psd_deep_color) {
    // 16 bits: big-endian words scaled to eight bits.
    Psd deep;
    deep.depth = 16;
    deep.w = 2;
    deep.h = 1;
    const auto words = octets({0xFF, 0xFF, 0x01, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF});
    const auto bm = render(".psd", psdFile(deep, words));
    expect(bm, 0, 0, {255, 128, 0});
    expect(bm, 1, 0, {1, 0, 255});
    CHECK(detail(props(".psd", psdFile(deep, words)), L"Bits per channel") == L"16");
    // The same data with ZIP prediction: word-wise differences within each row.
    Psd zipped = deep;
    zipped.compression = 3;
    const auto viaPrediction = render(".psd", psdFile(zipped, zlib(predicted(words, 4, true))));
    expect(viaPrediction, 0, 0, {255, 128, 0});
    expect(viaPrediction, 1, 0, {1, 0, 255});
    // 32 bits: big-endian floats holding linear light, shown with the sRGB curve.
    Psd real;
    real.channels = 1;
    real.mode = 1;
    real.depth = 32;
    real.w = 3;
    real.h = 1;
    grays(render(".psd", psdFile(real, floats({0.f, .5f, 1.f}, false))), {0, 188, 255});
    CHECK(detail(props(".psd", psdFile(real, floats({0.f}, false))), L"Bits per channel") == L"32");
}

EVE_TEST(raster_psd_rejects_bad_input) {
    const auto good = psdFile(Psd{}, rgbPlanes);
    CHECK(opens(".psd", good));
    auto version = good;
    putBE(version, 4, 3, 2);
    CHECK(!opens(".psd", version));
    auto magic = good;
    magic[3] = std::byte{'X'};
    CHECK(!opens(".psd", magic));
    CHECK(!opens(".psd", buffer("8BPS\0\1")));
    // Header fields.
    auto damaged = [&](size_t at, uint64_t value, size_t n) {
        auto copy = good;
        putBE(copy, at, value, n);
        return copy;
    };
    CHECK(propertiesError(".psd", damaged(22, 7, 2)) == "Invalid image header");      // depth
    CHECK(propertiesError(".psd", damaged(12, 0, 2)) == "Invalid image header");      // channels
    CHECK(propertiesError(".psd", damaged(12, 57, 2)) == "Invalid image header");
    CHECK(propertiesError(".psd", damaged(24, 5, 2)) == "Unsupported image variant"); // mode
    CHECK(propertiesError(".psd", damaged(14, 40000, 4)) == "Image dimensions are out of range");
    CHECK(propertiesError(".psd", damaged(18, 0, 4)) == "Image dimensions are out of range");
    Psd megapixels;
    megapixels.w = megapixels.h = 5000;
    CHECK(propertiesError(".psd", psdFile(megapixels, {})) == "Image dimensions are out of range");
    // Sections that run past the end of the file.
    auto modeData = good;
    putBE(modeData, 26, 1000000, 4);
    CHECK(propertiesError(".psd", modeData) == "Image data is truncated");
    // Inconsistent modes.
    Psd rgb16bit;
    rgb16bit.depth = 1;
    CHECK(renderError(".psd", psdFile(rgb16bit, rgbPlanes)) == "Unsupported image variant");
    Psd fewChannels;
    fewChannels.channels = 2;
    CHECK(renderError(".psd", psdFile(fewChannels, rgbPlanes)) == "Invalid image header");
    // Missing pixel data; a 16 Mi pixel claim is refused before anything is allocated.
    CHECK(renderError(".psd", psdFile(Psd{}, octets({255, 0, 0}))) == "Image data is truncated");
    Psd limit;
    limit.w = limit.h = 4096;
    const auto bomb = psdFile(limit, octets({1, 2, 3}));
    CHECK(props(".psd", bomb).width == 4096);
    auto start = std::chrono::steady_clock::now();
    CHECK(renderError(".psd", bomb) == "Image data is truncated");
    limit.compression = 1;
    CHECK(renderError(".psd", psdFile(limit, octets({0, 3, 0, 3}))) == "Image data is truncated");
    // Compressed data that would inflate to more than the decoder allows.
    limit.compression = 2;
    limit.channels = 5;
    limit.depth = 32;
    limit.mode = 1;
    CHECK(renderError(".psd", psdFile(limit, octets({0x78, 0x9c, 3, 0}))) == "Image dimensions are out of range");
    Psd few;
    few.compression = 2;
    CHECK(renderError(".psd", psdFile(few, zlib(octets({1, 2, 3})))) == "Image data is truncated");
    CHECK(renderError(".psd", psdFile(few, octets({1, 2, 3, 4, 5, 6}))) == "Invalid image data");
    // Row lengths that do not add up.
    Psd rle;
    rle.compression = 1;
    CHECK(renderError(".psd", psdFile(rle, join({octets({0, 2, 0, 2, 0, 2, 0, 2, 0, 2, 0, 2}), octets({0, 1, 0, 1, 0, 1})}))) ==
          "Image data is truncated");
    CHECK(renderError(".psd", psdFile(rle, join({octets({0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1}), octets({0, 9, 0, 9, 0, 9})}))) ==
          "Invalid image data");
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
}

EVE_TEST(raster_photo_formats_french_labels) {
    Psd ga;
    ga.channels = 2;
    ga.mode = 1;
    ga.w = 2;
    ga.h = 1;
    ga.layers = layerInfo(1, -1);
    const auto info = propsFrench(".psd", psdFile(ga, octets({200, 100, 128, 255})));
    CHECK(info.comment == L"2 x 1 | 2 canaux");
    CHECK(detail(info, L"Mod\u00e8le colorim\u00e9trique") == L"Niveaux de gris");
    CHECK(detail(info, L"Calques") == L"1");
    CHECK(detail(info, L"Bits par canal") == L"8");
    CHECK(detail(info, L"Compression de l\u2019image") == L"Non compress\u00e9e");
    CHECK(detail(propsFrench(".psd", psdFile(Psd{}, rgbPlanes)), L"Mod\u00e8le colorim\u00e9trique") == L"RVB");
    Psd cmyk;
    cmyk.channels = 4;
    cmyk.mode = 4;
    cmyk.w = 2;
    cmyk.h = 1;
    CHECK(detail(propsFrench(".psd", psdFile(cmyk, octets({1, 2, 3, 4, 5, 6, 7, 8}))), L"Mod\u00e8le colorim\u00e9trique") == L"CMJN");
    Psd zipped;
    zipped.compression = 3;
    CHECK(detail(propsFrench(".psd", psdFile(zipped, zlib(rgbPlanes))), L"Compression de l\u2019image") == L"ZIP avec pr\u00e9diction");
    Psd indexed;
    indexed.channels = 1;
    indexed.mode = 2;
    indexed.colors.assign(768, std::byte{0});
    CHECK(detail(propsFrench(".psd", psdFile(indexed, octets({0, 0, 0, 0}))), L"Mod\u00e8le colorim\u00e9trique") == L"Couleurs index\u00e9es");
    CHECK(detail(propsFrench(".hdr", hdrFile("-Y 1 +X 1", flat({redE}))), L"Mod\u00e8le colorim\u00e9trique") == L"RGBE");
    CHECK(detail(propsFrench(".hdr", hdrFile("-Y 1 +X 1", flat({redE}))), L"Format d\u2019image") == L"Radiance HDR");
}

EVE_TEST(raster_photo_formats_fuzz) {
    Out coded;
    coded.u8(2).u8(2).be(8, 2).u8(128 + 8).u8(128).u8(128 + 8).u8(0).u8(128 + 8).u8(0).u8(128 + 8).u8(129);
    fuzz(".hdr", hdrFile("-Y 2 +X 2", flat({redE, greenE, blueE, yellowE})));
    fuzz(".hdr", hdrFile("-Y 1 +X 8", coded.b));
    fuzz(".hdr", hdrFile("+X 2 -Y 2", flat({redE, {1, 1, 1, 1}, blueE, yellowE}), "32-bit_rle_xyze"));
    Psd rle, zip, alpha, indexed, deep, big;
    rle.compression = 1;
    zip.compression = 3;
    alpha.channels = 2;
    alpha.mode = 1;
    alpha.layers = layerInfo(1, -1);
    indexed.channels = 1;
    indexed.mode = 2;
    indexed.colors.assign(768, std::byte{9});
    deep.depth = 16;
    big.version = 2;
    big.compression = 1;
    const Buffer samples[]{
        psdFile(Psd{}, rgbPlanes),
        psdFile(rle, packedPlanes(1, rgbPlanes, 2)),
        psdFile(zip, zlib(predicted(rgbPlanes, 2, false))),
        psdFile(alpha, octets({1, 2, 3, 4, 5, 6, 7, 8})),
        psdFile(indexed, octets({0, 1, 2, 3})),
        psdFile(deep, Buffer(24, std::byte{0x40})),
        psdFile(big, packedPlanes(2, rgbPlanes, 2)),
    };
    for (const auto& sample : samples) {
        CHECK(opens(".psd", sample));
        fuzz(".psd", sample);
    }
}
}
