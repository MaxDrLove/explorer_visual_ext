#include "raster_fixtures.h"

// Raster handler, part 4: TGA, QOI, Softimage PIC and farbfeld, plus the checks that span every raster format.
namespace {
using namespace eve;
using namespace tests;
using namespace tests::raster;

// A pixel given with straight (not premultiplied) colour; the handler returns premultiplied pixels.
void straight(const Bitmap& image, UINT x, UINT y, unsigned r, unsigned g, unsigned b, unsigned a,
              std::source_location at = std::source_location::current()) {
    const auto mul = [a](unsigned c) { return (c * a + 127) / 255; };
    pix(image, x, y, mul(r), mul(g), mul(b), a, at);
}

// ---- TGA ------------------------------------------------------------------------------------------------------
struct Tga {
    unsigned type = 2, bits = 24, descriptor = 0x20, mapType = 0, mapLength = 0, mapBits = 0, idLength = 0;
    UINT w = 2, h = 2;
};
Buffer tgaFile(const Tga& t, Bytes body, Bytes tail = {}) {
    Out o;
    o.u8(t.idLength).u8(t.mapType).u8(t.type).le(0, 2).le(t.mapLength, 2).u8(t.mapBits);
    o.le(0, 4).le(t.w, 2).le(t.h, 2).u8(t.bits).u8(t.descriptor);
    o.zeros(t.idLength).raw(body).raw(tail);
    return o.done();
}
// Pixels as the file stores them: blue, green, red and optionally alpha.
Buffer bgr(std::initializer_list<Rgb> colors, int alpha = -1) {
    Out o;
    for (const auto& c : colors) {
        o.u8(c[2]).u8(c[1]).u8(c[0]);
        if (alpha >= 0) o.u8(alpha);
    }
    return o.done();
}
// The TGA 2.0 extension area (495 bytes, its last byte is the alpha "attributes type") and the file footer.
Buffer tgaFooter(size_t extensionAt, unsigned attributes) {
    Out o;
    o.le(495, 2).zeros(492).u8(attributes);
    o.le(extensionAt, 4).le(0, 4).str("TRUEVISION-XFILE.").u8(0);
    return o.done();
}
const Buffer colorRows = bgr({kRed, kGreen, kBlue, kYellow});

EVE_TEST(raster_tga_orientation_and_depths) {
    const auto file = tgaFile(Tga{}, colorRows);
    quad(render(".tga", file), kRed, kGreen, kBlue, kYellow);
    quad(render(".tga", file, 64, true), kRed, kGreen, kBlue, kYellow);
    const auto info = props(".tga", file);
    CHECK(info.width == 2 && info.height == 2 && info.channels == 3);
    CHECK(info.comment == L"2 x 2 | 3 channels");
    CHECK(detail(info, L"Image format") == L"TGA");
    CHECK(detail(info, L"Bits per pixel") == L"24");
    CHECK(detail(info, L"Image compression") == L"Uncompressed");
    // Without the top-left flag the first row of the file is the bottom row of the picture.
    Tga bottomUp;
    bottomUp.descriptor = 0;
    quad(render(".tga", tgaFile(bottomUp, colorRows)), kBlue, kYellow, kRed, kGreen);
    // An image ID field sits between the header and the pixels.
    Tga named;
    named.idLength = 5;
    quad(render(".tga", tgaFile(named, colorRows)), kRed, kGreen, kBlue, kYellow);
    // 15 and 16 bits are 5-5-5 words (little-endian); the top bit is not an alpha channel.
    const auto words = octets({0x00, 0xFC, 0xE0, 0x03, 0x1F, 0x00, 0xFF, 0x7F});
    for (const unsigned bits : {15u, 16u}) {
        Tga deep;
        deep.bits = bits;
        quad(render(".tga", tgaFile(deep, words)), kRed, kGreen, kBlue, kWhite);
        CHECK(detail(props(".tga", tgaFile(deep, words)), L"Bits per pixel") == std::to_wstring(bits));
    }
    // 8-bit gray.
    Tga gray;
    gray.type = 3;
    gray.bits = 8;
    gray.w = 3;
    gray.h = 1;
    grays(render(".tga", tgaFile(gray, octets({0, 128, 255}))), {0, 128, 255});
    CHECK(props(".tga", tgaFile(gray, octets({0, 128, 255}))).channels == 1);
    // A wide picture keeps its proportions.
    Tga wide;
    wide.w = 3;
    wide.h = 1;
    dims(render(".tga", tgaFile(wide, bgr({kRed, kGreen, kBlue}))), 3, 1);
    check(".tga", file);
}

EVE_TEST(raster_tga_alpha_rules) {
    Tga t;
    t.bits = 32;
    t.w = 2;
    t.h = 1;
    t.descriptor = 0x28;                                                     // top-left, 8 alpha bits
    const auto two = [](unsigned a0, unsigned a1) { return octets({0, 0, 255, a0, 0, 255, 0, a1}); };
    // A declared alpha channel is kept and comes out premultiplied.
    auto bm = render(".tga", tgaFile(t, two(128, 255)));
    pix(bm, 0, 0, 128, 0, 0, 128);
    pix(bm, 1, 0, 0, 255, 0, 255);
    CHECK(props(".tga", tgaFile(t, two(128, 255))).channels == 4);
    straight(render(".tga", tgaFile(t, two(200, 200))), 0, 0, 255, 0, 0, 200);      // constant but declared
    // Plenty of 32-bit files have an unused alpha channel of zeros.
    bm = render(".tga", tgaFile(t, two(0, 0)));
    expect(bm, 0, 0, kRed);
    expect(bm, 1, 0, kGreen);
    // ... or a constant one that the descriptor does not announce.
    t.descriptor = 0x20;
    expect(render(".tga", tgaFile(t, two(200, 200))), 0, 0, kRed);
    // Varying alpha is real even when the descriptor says nothing.
    pix(render(".tga", tgaFile(t, two(128, 255))), 0, 0, 128, 0, 0, 128);
    // An extension area states what the alpha channel means: 0 and 1 are "no usable alpha".
    t.descriptor = 0x28;
    const auto pixels = two(128, 255);
    const auto with = [&](unsigned attribute) { return tgaFile(t, pixels, tgaFooter(18 + pixels.size(), attribute)); };
    pix(render(".tga", with(3)), 0, 0, 128, 0, 0, 128);
    expect(render(".tga", with(0)), 0, 0, kRed);
    expect(render(".tga", with(1)), 0, 0, kRed);
    // 4 means premultiplied: stored colour 64 at alpha 128 is really 127 and comes out as 64 (32 when taken as straight).
    const auto stored = octets({0, 0, 64, 128, 0, 0, 0, 255});
    pix(render(".tga", tgaFile(t, stored, tgaFooter(18 + stored.size(), 4))), 0, 0, 64, 0, 0, 128);
    pix(render(".tga", tgaFile(t, stored, tgaFooter(18 + stored.size(), 3))), 0, 0, 32, 0, 0, 128);
    // A footer that points outside the file is ignored.
    auto bad = tgaFile(t, pixels, tgaFooter(18 + pixels.size(), 0));
    put(bad, bad.size() - 26, 100000, 4);
    pix(render(".tga", bad), 0, 0, 128, 0, 0, 128);
}

EVE_TEST(raster_tga_palettes_and_run_length) {
    // Colour-mapped (type 1): 8-bit indices into a 24-bit map.
    Tga mapped;
    mapped.type = 1;
    mapped.bits = 8;
    mapped.mapType = 1;
    mapped.mapLength = 3;
    mapped.mapBits = 24;
    mapped.w = 3;
    mapped.h = 1;
    const auto map = bgr({kRed, kGreen, kBlue});
    const auto indexed = render(".tga", tgaFile(mapped, join({map, octets({2, 1, 0})})));
    dims(indexed, 3, 1);
    expect(indexed, 0, 0, kBlue);
    expect(indexed, 1, 0, kGreen);
    expect(indexed, 2, 0, kRed);
    // Type 9: the same map with run-length packets (0x82: three pixels of the next index).
    mapped.type = 9;
    const auto runs = render(".tga", tgaFile(mapped, join({map, octets({0x82, 1})})));
    for (UINT x = 0; x < 3; ++x) expect(runs, x, 0, kGreen);
    CHECK(detail(props(".tga", tgaFile(mapped, join({map, octets({0x82, 1})}))), L"Image compression") == L"RLE");
    // Type 10: true colour runs; a packet may continue into the next row.
    Tga rle;
    rle.type = 10;
    rle.w = 3;
    rle.h = 2;
    Out packets;
    packets.u8(0x83).u8(0).u8(0).u8(255);                                  // four red pixels
    packets.u8(0x01).u8(0).u8(255).u8(0).u8(255).u8(0).u8(0);              // two raw ones: green, blue
    const auto bm = render(".tga", tgaFile(rle, packets.b));
    dims(bm, 3, 2);
    for (UINT x = 0; x < 3; ++x) expect(bm, x, 0, kRed);
    expect(bm, 0, 1, kRed);
    expect(bm, 1, 1, kGreen);
    expect(bm, 2, 1, kBlue);
    // A packet that is longer than what is left of the picture only fills the picture.
    Tga over = rle;
    over.w = 2;
    over.h = 1;
    Out longRun;
    longRun.u8(0xFF).u8(255).u8(0).u8(0);
    expect(render(".tga", tgaFile(over, longRun.b)), 1, 0, kBlue);
    // Gray run-length (type 11) with an 8-bit value.
    Tga gray;
    gray.type = 11;
    gray.bits = 8;
    gray.w = 4;
    gray.h = 1;
    grays(render(".tga", tgaFile(gray, octets({0x81, 10, 0x01, 20, 30}))), {10, 10, 20, 30});
}

EVE_TEST(raster_tga_rejects_bad_input) {
    Tga good;
    CHECK(opens(".tga", tgaFile(good, colorRows)));
    // The probe reads the header: depth, image type, colour map, and the size limits.
    const auto refused = [&](Tga t) { return !opens(".tga", tgaFile(t, colorRows)); };
    Tga odd = good;
    odd.bits = 12;
    CHECK(refused(odd));
    odd = good;
    odd.type = 0;
    CHECK(refused(odd));
    odd.type = 5;
    CHECK(refused(odd));
    odd.type = 12;
    CHECK(refused(odd));
    odd = good;
    odd.w = 0;
    CHECK(refused(odd));
    odd = good;
    odd.w = 4097;
    odd.h = 4096;
    CHECK(refused(odd));
    odd = good;
    odd.mapType = 2;
    CHECK(refused(odd));
    odd = good;
    odd.type = 1;                                                           // indexed without a map
    odd.bits = 8;
    CHECK(refused(odd));
    CHECK(!opens(".tga", buffer("This is plain text and not a Targa file.")));
    // Map entries and indices that stb cannot use are invalid headers.
    Tga mapped;
    mapped.type = 1;
    mapped.bits = 8;
    mapped.mapType = 1;
    mapped.mapLength = 1;
    mapped.mapBits = 12;
    mapped.w = mapped.h = 1;
    CHECK(propertiesError(".tga", tgaFile(mapped, octets({1, 2, 3, 0}))) == "Invalid image header");
    mapped.mapBits = 24;
    mapped.bits = 24;
    CHECK(propertiesError(".tga", tgaFile(mapped, octets({1, 2, 3, 0, 0, 0}))) == "Invalid image header");
    // Pixel data that ends early.
    const auto cut = tgaFile(good, octets({1, 2, 3}));
    CHECK(props(".tga", cut).width == 2);
    CHECK(renderError(".tga", cut) == "Image data is truncated");
    Tga rle;
    rle.type = 10;
    rle.w = 3;
    rle.h = 2;
    CHECK(renderError(".tga", tgaFile(rle, octets({0x82, 0, 0, 255}))) == "Image data is truncated");     // 3 of 6
    CHECK(renderError(".tga", tgaFile(rle, octets({0x83, 0, 0}))) == "Image data is truncated");          // cut value
    CHECK(renderError(".tga", tgaFile(rle, octets({0x01, 0, 0, 255, 1, 2}))) == "Image data is truncated");
    CHECK(renderError(".tga", tgaFile(rle, {})) == "Image data is truncated");
    // The largest picture is announced by the header alone; the lack of data is noticed first.
    Tga max;
    max.w = max.h = 4096;
    const auto start = std::chrono::steady_clock::now();
    for (const unsigned type : {2u, 10u}) {
        max.type = type;
        const auto bomb = tgaFile(max, {});
        CHECK(props(".tga", bomb).height == 4096);
        CHECK(renderError(".tga", bomb) == "Image data is truncated");
    }
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
}

// ---- QOI ------------------------------------------------------------------------------------------------------
struct Qoi {
    UINT w = 1, h = 1;
    unsigned channels = 4, space = 0;
    bool marker = true;
};
Buffer qoiFile(const Qoi& q, Bytes ops) {
    Out o;
    o.str("qoif").be(q.w, 4).be(q.h, 4).u8(q.channels).u8(q.space).raw(ops);
    if (q.marker) o.zeros(7).u8(1);
    return o.done();
}
Buffer qoiSample() {
    Out ops;
    ops.u8(0xFE).u8(100).u8(100).u8(100);              // RGB: (100, 100, 100)
    ops.u8(0xAA).u8(0xB3);                             // LUMA: dg = +10, dr - dg = +3, db - dg = -5
    ops.u8(0xC2);                                      // RUN of three
    ops.u8(0xFF).u8(200).u8(100).u8(50).u8(128);       // RGBA
    ops.u8(0x5B);                                      // DIFF: (-1, 0, +1)
    ops.u8(0xFE).u8(9).u8(8).u8(7);                    // RGB keeps the previous alpha
    ops.u8(17);                                        // INDEX: the hash of the first pixel
    return qoiFile(Qoi{.w = 9}, ops.b);
}

EVE_TEST(raster_qoi_operations) {
    const auto file = qoiSample();
    const auto bm = render(".qoi", file);
    dims(bm, 9, 1);
    straight(bm, 0, 0, 100, 100, 100, 255);
    for (UINT x = 1; x <= 4; ++x) straight(bm, x, 0, 113, 110, 105, 255);
    straight(bm, 5, 0, 200, 100, 50, 128);
    straight(bm, 6, 0, 199, 100, 51, 128);
    straight(bm, 7, 0, 9, 8, 7, 128);
    straight(bm, 8, 0, 100, 100, 100, 255);
    const auto info = props(".qoi", file);
    CHECK(info.width == 9 && info.height == 1 && info.channels == 4);
    CHECK(detail(info, L"Image format") == L"QOI");
    CHECK(detail(info, L"Color space") == L"sRGB");
    // The end marker is optional, and a linear colour space is reported.
    const Qoi plain{.w = 2, .space = 1, .marker = false};
    const auto bare = qoiFile(plain, octets({0xFE, 255, 0, 0, 0xC0}));
    const auto linear = render(".qoi", bare);
    expect(linear, 0, 0, kRed);
    expect(linear, 1, 0, kRed);
    CHECK(detail(props(".qoi", bare), L"Color space") == L"Linear");
    // Three channels are stored without alpha.
    const auto rgb = qoiFile(Qoi{.channels = 3}, octets({0xFE, 1, 2, 3}));
    CHECK(props(".qoi", rgb).channels == 3);
    straight(render(".qoi", rgb), 0, 0, 1, 2, 3, 255);
    // An INDEX into a slot that was never written is transparent black.
    const auto empty = render(".qoi", qoiFile(Qoi{.w = 2}, octets({0xFE, 9, 9, 9, 0})));
    straight(empty, 1, 0, 0, 0, 0, 0);
    check(".qoi", file);
}

EVE_TEST(raster_qoi_rejects_bad_input) {
    const auto ops = octets({0xFE, 1, 2, 3});
    CHECK(propertiesError(".qoi", qoiFile(Qoi{.channels = 5}, ops)) == "Invalid image header");
    CHECK(propertiesError(".qoi", qoiFile(Qoi{.channels = 2}, ops)) == "Invalid image header");
    CHECK(propertiesError(".qoi", qoiFile(Qoi{.space = 2}, ops)) == "Invalid image header");
    CHECK(propertiesError(".qoi", qoiFile(Qoi{.w = 0}, ops)) == "Image dimensions are out of range");
    CHECK(propertiesError(".qoi", qoiFile(Qoi{.w = 4097, .h = 4096}, ops)) == "Image dimensions are out of range");
    CHECK(propertiesError(".qoi", qoiFile(Qoi{.w = 0xFFFFFFFF, .h = 0xFFFFFFFF}, ops)) == "Image dimensions are out of range");
    CHECK(propertiesError(".qoi", buffer("qoif")) == "Image data is truncated");
    // Damage in the stream.
    CHECK(renderError(".qoi", qoiFile(Qoi{}, {})) == "Image data is truncated");
    CHECK(renderError(".qoi", qoiFile(Qoi{.marker = false}, octets({0xFF, 1, 2}))) == "Image data is truncated");
    CHECK(renderError(".qoi", qoiFile(Qoi{.marker = false}, octets({0xFE, 1}))) == "Image data is truncated");
    CHECK(renderError(".qoi", qoiFile(Qoi{.marker = false}, octets({0xA0}))) == "Image data is truncated");
    CHECK(renderError(".qoi", qoiFile(Qoi{}, octets({0xC1}))) == "Invalid image data");              // two pixels into one
    CHECK(renderError(".qoi", qoiFile(Qoi{.w = 2}, octets({0xFE, 1, 2, 3, 0xC5}))) == "Invalid image data");
    CHECK(renderError(".qoi", qoiFile(Qoi{.w = 2}, octets({0xFE, 1, 2, 3}))) == "Image data is truncated");
    // The largest picture passes the header checks; the missing pixels are found without decoding a thing.
    const auto bomb = qoiFile(Qoi{.w = 4096, .h = 4096}, ops);
    CHECK(props(".qoi", bomb).width == 4096);
    const auto start = std::chrono::steady_clock::now();
    CHECK(renderError(".qoi", bomb) == "Image data is truncated");
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
}

EVE_TEST(raster_qoi_sixteen_megapixels_within_budget) {
    // 4096 x 4096 is the largest accepted picture: one RGB pixel followed by runs of 62 (0xFD) and a last run of 15.
    Out ops;
    ops.u8(0xFE).u8(10).u8(20).u8(30);
    ops.raw(Buffer(270600, std::byte{0xFD}));
    ops.u8(0xCE);
    const auto file = qoiFile(Qoi{.w = 4096, .h = 4096, .channels = 3}, ops.b);
    const auto start = std::chrono::steady_clock::now();
    auto doc = openEnglish(".qoi", file);
    const auto bm = take(doc.handler->render_thumbnail(doc, 256));
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    dims(bm, 256, 256);
    pix(bm, 128, 128, 10, 20, 30);
    pix(bm, 255, 255, 10, 20, 30);
    // A Debug build is several times slower than the shipped one; this only guards against runaway work.
    CHECK(elapsed < std::chrono::seconds(8));
    std::cout << "    [raster] 16 MP QOI thumbnail: " << elapsed.count() << " ms\n";
    CHECK(propertiesError(".qoi", qoiFile(Qoi{.w = 4097, .h = 4096}, ops.b)) == "Image dimensions are out of range");
}

// ---- Softimage PIC --------------------------------------------------------------------------------------------
Buffer picFile(UINT w, UINT h, Bytes body) {
    Out o;
    o.raw(octets({0x53, 0x80, 0xF6, 0x34})).f32(5.f, false).str("a test picture").zeros(80 - 14);
    o.str("PICT").be(w, 2).be(h, 2).f32(1.f, false).be(3, 2).be(0, 2);
    o.raw(body);
    return o.done();
}
Buffer picPacket(bool chained, unsigned type, unsigned mask) { return octets({chained ? 1u : 0u, 8, type, mask}); }

EVE_TEST(raster_pic_packet_types) {
    // Uncompressed (type 0): a value for every channel of every pixel, scanlines from the top.
    const auto raw = picFile(2, 2, join({picPacket(false, 0, 0xE0), octets({255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 0})}));
    quad(render(".pic", raw), kRed, kGreen, kBlue, kYellow);
    const auto info = props(".pic", raw);
    CHECK(info.width == 2 && info.height == 2 && info.channels == 3);
    CHECK(detail(info, L"Image format") == L"Softimage PIC");
    // Pure run-length (type 1): a count, then one value per channel, repeated.
    const auto pure = picFile(4, 2, join({picPacket(false, 1, 0xE0), octets({4, 255, 0, 0, 2, 0, 255, 0, 2, 0, 0, 255})}));
    const auto runs = render(".pic", pure);
    dims(runs, 4, 2);
    for (UINT x = 0; x < 4; ++x) expect(runs, x, 0, kRed);
    expect(runs, 1, 1, kGreen);
    expect(runs, 2, 1, kBlue);
    // Mixed (type 2): below 128 it is a count - 1 of literal pixels, above 128 a repeat of count - 127, and 128 itself
    // is followed by a 16-bit count.
    const auto mixed = picFile(4, 2, join({picPacket(false, 2, 0xE0),
                                           octets({1, 255, 0, 0, 0, 255, 0, 0x81, 0, 0, 255}),
                                           octets({0x80, 0, 4, 255, 255, 0})}));
    const auto mix = render(".pic", mixed);
    expect(mix, 0, 0, kRed);
    expect(mix, 1, 0, kGreen);
    expect(mix, 2, 0, kBlue);
    expect(mix, 3, 0, kBlue);
    for (UINT x = 0; x < 4; ++x) expect(mix, x, 1, kYellow);
    // Colour and alpha in separate packets: every scanline holds the packets one after the other.
    const auto chained = picFile(2, 1, join({picPacket(true, 0, 0xE0), picPacket(false, 1, 0x10),
                                             octets({255, 0, 0, 0, 255, 0, 2, 128})}));
    const auto alpha = render(".pic", chained);
    pix(alpha, 0, 0, 128, 0, 0, 128);
    pix(alpha, 1, 0, 0, 128, 0, 128);
    CHECK(props(".pic", chained).channels == 4);
    check(".pic", raw);
    check(".pic", chained);
}

EVE_TEST(raster_pic_rejects_bad_input) {
    const auto raw = octets({255, 0, 0, 0, 255, 0});
    CHECK(opens(".pic", picFile(2, 1, join({picPacket(false, 0, 0xE0), raw}))));
    CHECK(!opens(".pic", buffer("PICT and then some more text")));
    const auto header = picFile(2, 1, {});
    CHECK(propertiesError(".pic", header) == "Invalid image header");
    CHECK(propertiesError(".pic", Buffer(header.begin(), header.begin() + 60)) == "Invalid image header");
    auto noTag = picFile(2, 1, join({picPacket(false, 0, 0xE0), raw}));
    noTag[88] = std::byte{'X'};
    CHECK(propertiesError(".pic", noTag) == "Invalid image header");
    CHECK(propertiesError(".pic", picFile(0, 1, join({picPacket(false, 0, 0xE0), raw}))) == "Image dimensions are out of range");
    CHECK(propertiesError(".pic", picFile(65535, 65535, join({picPacket(false, 0, 0xE0), raw}))) == "Image dimensions are out of range");
    // Packets that use 16-bit channels, unknown codings, no colour channel, or an endless chain.
    for (const auto& packet : {octets({0, 16, 0, 0xE0}), octets({0, 8, 3, 0xE0}), octets({0, 8, 0, 0x0F})})
        CHECK(propertiesError(".pic", picFile(2, 1, join({packet, raw}))) == "Unsupported image variant");
    Out chain;
    for (int i = 0; i < 9; ++i) chain.raw(picPacket(true, 0, 0x80));
    CHECK(propertiesError(".pic", picFile(2, 1, chain.b)) == "Unsupported image variant");
    CHECK(propertiesError(".pic", picFile(2, 1, octets({1, 8, 0, 0x80}))) == "Image data is truncated");
    // Damaged scanlines.
    CHECK(renderError(".pic", picFile(2, 1, join({picPacket(false, 0, 0xE0), octets({255, 0})}))) == "Image data is truncated");
    CHECK(renderError(".pic", picFile(2, 1, join({picPacket(false, 1, 0xE0), octets({0, 1, 2, 3})}))) == "Invalid image data");
    CHECK(renderError(".pic", picFile(2, 1, join({picPacket(false, 1, 0xE0), octets({1, 1, 2, 3})}))) == "Image data is truncated");
    // A run that is longer than the rest of the scanline is cut at its end.
    expect(render(".pic", picFile(2, 1, join({picPacket(false, 1, 0xE0), octets({3, 1, 2, 3})}))), 1, 0, {1, 2, 3});
    CHECK(renderError(".pic", picFile(2, 1, join({picPacket(false, 2, 0xE0), octets({0xFF, 1, 2, 3})}))) == "Invalid image data");
    CHECK(renderError(".pic", picFile(2, 1, join({picPacket(false, 2, 0xE0), octets({0x80, 0, 0, 1, 2, 3})}))) == "Invalid image data");
    CHECK(renderError(".pic", picFile(2, 1, join({picPacket(false, 2, 0xE0), octets({0x80, 0})}))) == "Image data is truncated");
    // The largest picture is refused quickly for lack of data.
    const auto bomb = picFile(4096, 4096, join({picPacket(false, 0, 0xE0), raw}));
    CHECK(props(".pic", bomb).width == 4096);
    const auto start = std::chrono::steady_clock::now();
    CHECK(renderError(".pic", bomb) == "Image data is truncated");
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
}

// ---- farbfeld -------------------------------------------------------------------------------------------------
Buffer farbfeldFile(UINT w, UINT h, Bytes body) {
    Out o;
    o.str("farbfeld").be(w, 4).be(h, 4).raw(body);
    return o.done();
}

EVE_TEST(raster_farbfeld_sixteen_bit_channels) {
    Out px;
    for (const unsigned v : {0xFFFFu, 0u, 0u, 0xFFFFu, 0u, 0xFFFFu, 0u, 0xFFFFu, 0u, 0u, 0xFFFFu, 0xFFFFu})
        px.be(v, 2);
    for (const unsigned v : {0x8000u, 0x8000u, 0x8000u, 0x8000u}) px.be(v, 2);
    const auto file = farbfeldFile(2, 2, px.b);
    const auto bm = render(".ff", file);
    expect(bm, 0, 0, kRed);
    expect(bm, 1, 0, kGreen);
    expect(bm, 0, 1, kBlue);
    pix(bm, 1, 1, 64, 64, 64, 128);                                       // 0x8000 / 257 rounds to 128 (premultiplied)
    const auto info = props(".ff", file);
    CHECK(info.width == 2 && info.height == 2 && info.channels == 4);
    CHECK(detail(info, L"Image format") == L"Farbfeld");
    CHECK(detail(info, L"Bits per channel") == L"16");
    // The scale is (v + 128) / 257: 0x00FF is 1 and 0xFEFF is 254.
    Out edge;
    for (const unsigned v : {0x00FFu, 0xFEFFu, 0x0080u, 0xFFFFu}) edge.be(v, 2);
    pix(render(".ff", farbfeldFile(1, 1, edge.b)), 0, 0, 1, 254, 0);
    CHECK(propertiesError(".ff", buffer("farbfeld")) == "Image data is truncated");
    CHECK(propertiesError(".ff", farbfeldFile(0, 1, {})) == "Image dimensions are out of range");
    CHECK(propertiesError(".ff", farbfeldFile(4097, 4096, {})) == "Image dimensions are out of range");
    CHECK(propertiesError(".ff", farbfeldFile(0xFFFFFFFF, 0xFFFFFFFF, {})) == "Image dimensions are out of range");
    CHECK(renderError(".ff", farbfeldFile(2, 2, octets({1, 2, 3}))) == "Image data is truncated");
    const auto start = std::chrono::steady_clock::now();
    CHECK(renderError(".ff", farbfeldFile(4096, 4096, px.b)) == "Image data is truncated");
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    check(".ff", file);
}

// ---- All formats ----------------------------------------------------------------------------------------------
constexpr std::string_view kAllExtensions[]{".psd", ".psb", ".tga", ".hdr", ".qoi", ".ppm", ".pgm", ".pbm",
                                            ".pic", ".pnm", ".ff",  ".pam", ".pfm", ".xbm", ".xpm", ".pcx"};
// Extensions of one format share a family: the handler accepts either spelling of the same kind of data.
std::string_view family(std::string_view ext) {
    if (ext == ".psb") return ".psd";
    if (ext == ".ppm" || ext == ".pgm" || ext == ".pbm" || ext == ".pam" || ext == ".pfm") return ".pnm";
    return ext;
}

EVE_TEST(raster_every_format_checks_its_magic) {
    Out psd, pcx;
    psd.str("8BPS").be(1, 2).zeros(6).be(3, 2).be(1, 4).be(1, 4).be(8, 2).be(3, 2);
    pcx.u8(10).u8(5).u8(1).u8(8).le(0, 4).le(0, 2).le(0, 2).le(72, 2).le(72, 2).zeros(49).u8(1).le(2, 2).le(1, 2).zeros(58);
    const std::pair<std::string_view, Buffer> samples[]{
        {".psd", psd.b},
        {".tga", tgaFile(Tga{}, colorRows)},
        {".hdr", buffer("#?RADIANCE\n\n-Y 1 +X 1\n\1\2\3\4")},
        {".qoi", qoiSample()},
        {".pnm", buffer("P6\n1 1\n255\nabc")},
        {".pic", picFile(1, 1, join({picPacket(false, 0, 0xE0), octets({1, 2, 3})}))},
        {".ff", farbfeldFile(1, 1, octets({0, 0, 0, 0, 0, 0, 0, 0}))},
        {".xbm", buffer("#define t_width 2\n#define t_height 2\nstatic char t_bits[] = { 0x01, 0x02 };\n")},
        {".xpm", buffer("/* XPM */\nstatic char *a[] = {\n\"1 1 1 1\",\n\"a c #ff0000\",\n\"a\"\n};\n")},
        {".pcx", pcx.b},
    };
    for (const auto& [own, data] : samples) {
        if (!opens(std::string(own), data)) throw std::runtime_error(std::format("the {} sample does not open", own));
        for (const auto other : kAllExtensions)
            if (family(other) != family(own) && opens(std::string(other), data))
                throw std::runtime_error(std::format("{} data opens as {}", own, other));
    }
    const Buffer noise[]{buffer("This is not a picture at all, just a few words of text."), Buffer{}, octets({0}),
                         Buffer(70000, std::byte{0}), Buffer(70000, std::byte{0xFF})};
    for (const auto ext : kAllExtensions)
        for (const auto& data : noise)
            if (opens(std::string(ext), data)) throw std::runtime_error(std::format("{} accepted {} bytes of noise", ext, data.size()));
}

EVE_TEST(raster_legacy_formats_french_labels) {
    const auto tga = propsFrench(".tga", tgaFile(Tga{}, colorRows));
    CHECK(tga.comment == L"2 x 2 | 3 canaux");
    CHECK(detail(tga, L"Format d\u2019image") == L"TGA");
    CHECK(detail(tga, L"Bits par pixel") == L"24");
    CHECK(detail(tga, L"Compression de l\u2019image") == L"Non compress\u00e9e");
    Tga rle;
    rle.type = 10;
    CHECK(detail(propsFrench(".tga", tgaFile(rle, octets({0x83, 0, 0, 255}))), L"Compression de l\u2019image") == L"RLE");
    const auto qoi = propsFrench(".qoi", qoiSample());
    CHECK(detail(qoi, L"Espace colorim\u00e9trique") == L"sRGB");
    CHECK(detail(propsFrench(".qoi", qoiFile(Qoi{.space = 1}, octets({0xFE, 1, 2, 3}))), L"Espace colorim\u00e9trique") ==
          L"Lin\u00e9aire");
    CHECK(detail(propsFrench(".ff", farbfeldFile(1, 1, octets({0, 0, 0, 0, 0, 0, 0, 0}))), L"Bits par canal") == L"16");
    CHECK(detail(propsFrench(".pic", picFile(1, 1, join({picPacket(false, 0, 0xE0), octets({1, 2, 3})}))), L"Format d\u2019image") ==
          L"Softimage PIC");
}

EVE_TEST(raster_legacy_formats_fuzz) {
    Tga rle, indexed, deep, rgba;
    rle.type = 10;
    rle.w = 3;
    indexed.type = 1;
    indexed.bits = 8;
    indexed.mapType = 1;
    indexed.mapLength = 3;
    indexed.mapBits = 24;
    deep.bits = 16;
    rgba.bits = 32;
    rgba.descriptor = 0x28;
    const auto pixels = octets({0, 0, 255, 128, 0, 255, 0, 255, 255, 0, 0, 64, 0, 255, 255, 255});
    const Buffer tgas[]{
        tgaFile(Tga{}, colorRows),
        tgaFile(rle, octets({0x83, 0, 0, 255, 0x01, 0, 255, 0, 255, 0, 0})),
        tgaFile(indexed, join({bgr({kRed, kGreen, kBlue}), octets({2, 1, 0, 1})})),
        tgaFile(deep, octets({0x00, 0x7C, 0xE0, 0x03, 0x1F, 0x00, 0xFF, 0x7F})),
        tgaFile(rgba, pixels, tgaFooter(18 + pixels.size(), 4)),
    };
    for (const auto& sample : tgas) fuzz(".tga", sample);
    fuzz(".qoi", qoiSample());
    fuzz(".qoi", qoiFile(Qoi{.w = 3, .h = 2, .channels = 3}, octets({0xFE, 1, 2, 3, 0xC4})));
    fuzz(".pic", picFile(2, 2, join({picPacket(false, 0, 0xE0), octets({255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 0})})));
    fuzz(".pic", picFile(4, 2, join({picPacket(false, 2, 0xE0), octets({1, 255, 0, 0, 0, 255, 0, 0x81, 0, 0, 255, 0x80, 0, 4, 255, 255, 0})})));
    fuzz(".pic", picFile(2, 1, join({picPacket(true, 0, 0xE0), picPacket(false, 1, 0x10), octets({255, 0, 0, 0, 255, 0, 2, 128})})));
    fuzz(".ff", farbfeldFile(2, 1, octets({255, 255, 0, 0, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255})));
}
}
