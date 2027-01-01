#include "t_container.h"
#include "cont_heatshrink.h"
#include "cont_qoi.h"

// The two small decoders written for binary G-code: QOI thumbnails and Heatshrink packed metadata.
namespace {
using namespace tests;
using namespace tests::container;
using namespace eve;

// A QOI file from raw opcodes, so that each test can spell out what every opcode must produce.
Buffer qoiStream(UINT w, UINT h, std::initializer_list<unsigned> ops, unsigned channels = 4, bool marker = false) {
    Buffer out = buffer("qoif");
    appendInt(out, w, 4, false);
    appendInt(out, h, 4, false);
    out.push_back(static_cast<std::byte>(channels));
    out.push_back(std::byte{0});
    for (const auto op : ops) out.push_back(static_cast<std::byte>(op));
    if (marker) {
        append(out, zeros(7));
        out.push_back(std::byte{1});
    }
    return out;
}

std::array<int, 4> at(const cont::Raster& image, size_t index) {
    return {image.rgba.at(index * 4), image.rgba.at(index * 4 + 1), image.rgba.at(index * 4 + 2), image.rgba.at(index * 4 + 3)};
}
using Rgba = std::array<int, 4>;

std::string failure(Bytes file) {
    auto decoded = cont::decodeQoi(file);
    return decoded ? std::string() : decoded.error().message;
}

// Pictures that make the reference encoder emit every kind of opcode: runs, palette hits, small and medium colour steps,
// new colours and new alpha values.
Buffer busyPicture(UINT w, UINT h, bool alpha) {
    Buffer out;
    uint32_t seed = 12345;
    const auto next = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<int>(seed >> 24);
    };
    const std::array<std::array<int, 3>, 4> palette{{{200, 10, 10}, {10, 200, 10}, {10, 10, 200}, {90, 90, 90}}};
    std::array<int, 4> px{0, 0, 0, 255};
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        switch ((i / 16) % 6) {
        case 0: break;
        case 1:
            for (int c = 0; c < 3; ++c) px[c] = (px[c] + next() % 4 - 2) & 255;
            break;
        case 2: {
            const int green = next() % 20 - 10;
            px[1] = (px[1] + green) & 255;
            px[0] = (px[0] + green + next() % 8 - 4) & 255;
            px[2] = (px[2] + green + next() % 8 - 4) & 255;
            break;
        }
        case 3:
            for (int c = 0; c < 3; ++c) px[c] = next();
            break;
        case 4:
            for (int c = 0; c < 3; ++c) px[c] = next();
            px[3] = alpha ? next() : 255;
            break;
        default:
            for (int c = 0; c < 3; ++c) px[c] = palette[static_cast<size_t>(next() % 4)][static_cast<size_t>(c)];
            break;
        }
        for (const int v : px) out.push_back(static_cast<std::byte>(v));
    }
    return out;
}

// How many opcodes of each kind a QOI stream holds: rgb, rgba, index, diff, luma, run.
std::array<int, 6> census(const Buffer& stream) {
    std::array<int, 6> count{};
    size_t i = 14;
    while (i + 8 < stream.size()) {
        const unsigned op = std::to_integer<unsigned>(stream[i]);
        if (op == 0xfe) { ++count[0]; i += 4; }
        else if (op == 0xff) { ++count[1]; i += 5; }
        else switch (op >> 6) {
        case 0: ++count[2]; i += 1; break;
        case 1: ++count[3]; i += 1; break;
        case 2: ++count[4]; i += 2; break;
        default: ++count[5]; i += 1; break;
        }
    }
    return count;
}

Buffer packedBase64(std::string_view text) { return take(base64Decode(text, 1 << 20)); }
Buffer bytesOf(std::string_view text) { return buffer(text); }
}

EVE_TEST(container_qoi_hand_assembled_opcodes) {
    // RGB, a run of one, an index hit, RGB again, an index hit again.
    {
        const auto image = take(cont::decodeQoi(qoiStream(5, 1, {0xfe, 0x10, 0x20, 0x30, 0xc0, 0x15, 0xfe, 0x01, 0x02, 0x03, 0x15})));
        CHECK(image.width == 5 && image.height == 1 && image.rgba.size() == 20);
        const Rgba first{16, 32, 48, 255}, second{1, 2, 3, 255};
        CHECK(at(image, 0) == first && at(image, 1) == first && at(image, 2) == first);
        CHECK(at(image, 3) == second && at(image, 4) == first);
    }
    // RGB, diff (-1, 0, +1), luma (dg 10, dr-dg 4, db-dg -2), RGBA with half alpha.
    {
        const auto image = take(cont::decodeQoi(qoiStream(4, 1, {0xfe, 0x10, 0x20, 0x30, 0x5b, 0xaa, 0xa6, 0xff, 0x05, 0x06, 0x07, 0x80})));
        CHECK(at(image, 0) == Rgba({16, 32, 48, 255}));
        CHECK(at(image, 1) == Rgba({15, 32, 49, 255}));
        CHECK(at(image, 2) == Rgba({27, 42, 57, 255}));
        CHECK(at(image, 3) == Rgba({5, 6, 7, 128}));
    }
}

EVE_TEST(container_qoi_runs_and_the_implicit_first_pixel) {
    // A run before anything else repeats the decoder's initial opaque black.
    const auto black = take(cont::decodeQoi(qoiStream(1, 4, {0xc3})));
    for (size_t i = 0; i < 4; ++i) CHECK(at(black, i) == Rgba({0, 0, 0, 255}));
    // 0xc7 is a run of 8; 0xfd (the longest) is a run of 62.
    const auto eight = take(cont::decodeQoi(qoiStream(9, 1, {0xfe, 0x0a, 0x0b, 0x0c, 0xc7})));
    for (size_t i = 0; i < 9; ++i) CHECK(at(eight, i) == Rgba({10, 11, 12, 255}));
    const auto longest = take(cont::decodeQoi(qoiStream(63, 1, {0xfe, 0x01, 0x02, 0x03, 0xfd})));
    for (size_t i = 0; i < 63; ++i) CHECK(at(longest, i) == Rgba({1, 2, 3, 255}));
    // Colour steps wrap around instead of saturating: diff (-1, 0, 0) from black gives 255.
    const auto wrapped = take(cont::decodeQoi(qoiStream(1, 1, {0x5a})));
    CHECK(at(wrapped, 0) == Rgba({255, 0, 0, 255}));
}

EVE_TEST(container_qoi_roundtrips_busy_pictures) {
    for (const bool alpha : {false, true}) {
        const auto rgba = busyPicture(67, 53, alpha);
        const auto file = qoi(67, 53, rgba, alpha ? 4 : 3);
        const auto kinds = census(file);
        for (size_t kind = 0; kind < kinds.size(); ++kind)   // the fixture really covers every opcode (RGBA needs 4 channels)
            CHECK(kind == 1 && !alpha ? kinds[kind] == 0 : kinds[kind] > 2);
        const auto image = take(cont::decodeQoi(file));
        CHECK(image.width == 67 && image.height == 53);
        CHECK(image.rgba.size() == rgba.size());
        for (size_t i = 0; i < rgba.size(); ++i)
            if (static_cast<std::byte>(image.rgba[i]) != rgba[i])
                throw std::runtime_error(std::format("byte {} (pixel {}) is {}, expected {}", i, i / 4, image.rgba[i],
                                                     std::to_integer<int>(rgba[i])));
    }
}

EVE_TEST(container_qoi_end_marker_is_optional_and_trailing_bytes_are_ignored) {
    const auto rgba = busyPicture(20, 11, true);
    const auto expected = take(cont::decodeQoi(qoi(20, 11, rgba, 4, true)));
    CHECK(take(cont::decodeQoi(qoi(20, 11, rgba, 4, false))).rgba == expected.rgba);
    auto padded = qoi(20, 11, rgba, 4, true);
    append(padded, zeros(13));
    CHECK(take(cont::decodeQoi(padded)).rgba == expected.rgba);
    // Three channels give opaque pixels whatever the encoder was given.
    const auto opaque = take(cont::decodeQoi(qoi(20, 11, rgba, 3)));
    for (size_t i = 0; i < size_t(20) * 11; ++i) CHECK(at(opaque, i)[3] == 255);
}

EVE_TEST(container_qoi_rejects_bad_headers_and_streams) {
    const auto good = qoiStream(2, 1, {0xfe, 1, 2, 3, 0xc0});
    CHECK(failure(good).empty());
    auto wrong = good;
    wrong[3] = std::byte{'g'};
    CHECK(failure(wrong) == "Invalid QOI header");
    CHECK(failure(Bytes(good).first(13)) == "Invalid QOI header");
    CHECK(failure({}) == "Invalid QOI header");
    CHECK(failure(qoiStream(0, 4, {})) == "Invalid QOI header");
    CHECK(failure(qoiStream(4, 0, {})) == "Invalid QOI header");
    CHECK(failure(qoiStream(40000, 1, {})) == "Invalid QOI header");
    CHECK(failure(qoiStream(5000, 5000, {})) == "Invalid QOI header");
    CHECK(failure(qoiStream(2, 1, {0xfe, 1, 2, 3, 0xc0}, 2)) == "Invalid QOI header");
    CHECK(failure(qoiStream(2, 1, {0xfe, 1, 2, 3, 0xc0}, 5)) == "Invalid QOI header");
    // Streams that end before the picture does.
    CHECK(failure(qoiStream(2, 1, {0xfe, 1, 2, 3})) == "Truncated QOI");
    CHECK(failure(qoiStream(1, 1, {0xfe, 1, 2})) == "Truncated QOI");
    CHECK(failure(qoiStream(1, 1, {0xff, 1, 2, 3})) == "Truncated QOI");
    CHECK(failure(qoiStream(1, 1, {0xa5})) == "Truncated QOI");
    CHECK(failure(qoiStream(1, 1, {})) == "Truncated QOI");
    // A huge claim without the data: refused before any real work.
    const auto start = std::chrono::steady_clock::now();
    CHECK(failure(qoiStream(4096, 4096, {0xfe, 1, 2, 3})) == "Truncated QOI");
    CHECK(seconds(start) < 10);
    // Cutting a genuine file anywhere never throws or hangs.
    const auto rgba = busyPicture(30, 20, true);
    const auto file = qoi(30, 20, rgba);
    for (size_t cut = 0; cut < file.size() - 8; cut += 7) CHECK(!failure(Bytes(file).first(cut)).empty());
}

EVE_TEST(container_heatshrink_hand_assembled_stream) {
    // window 16, look-ahead 8: a back-reference of 3 bytes into the zeroed window, the literal 'A', then a copy of 4.
    const Buffer stream{std::byte{0x02}, std::byte{0xa0}, std::byte{0x81}, std::byte{0x80}};
    const auto plain = take(cont::heatshrinkDecode(stream, 8, 4, 3));
    const Buffer expected{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{'A'}, std::byte{'A'}, std::byte{'A'},
                          std::byte{'A'}, std::byte{'A'}};
    CHECK(plain == expected);
    // The size caps the output even in the middle of a copy.
    CHECK(take(cont::heatshrinkDecode(stream, 5, 4, 3)) == Buffer(expected.begin(), expected.begin() + 5));
    CHECK(take(cont::heatshrinkDecode({}, 0, 4, 3)).empty());
    // Asking for more than the stream holds is an error, not a read past the end.
    CHECK(!cont::heatshrinkDecode(stream, 9, 4, 3));
    CHECK(!cont::heatshrinkDecode({}, 1, 4, 3));
}

EVE_TEST(container_heatshrink_matches_the_reference_encoder) {
    const std::string_view text = slicerMetadata;
    CHECK(text.size() == 216);
    constexpr std::string_view alphabet = "etaoin shrdlu cmfwyp vbgkqj xz";
    Buffer mixed;
    for (size_t i = 0; i < 1500; ++i) {
        const size_t n = i % 300;
        mixed.push_back(static_cast<std::byte>(alphabet[((n * n) / 3 + n * 5 + (n >> 4)) % alphabet.size()]));
    }
    for (const size_t index : {400u, 777u, 1234u}) mixed[index] ^= std::byte{1};

    // Produced by the reference heatshrink encoder (python heatshrink2).
    const auto text11 = slicerMetadata11(), text12 = slicerMetadata12();
    CHECK(text11.size() == 197 && text12.size() == 199);
    CHECK(take(cont::heatshrinkDecode(text11, text.size(), 11, 4)) == bytesOf(text));
    CHECK(take(cont::heatshrinkDecode(text12, text.size(), 12, 4)) == bytesOf(text));

    const auto mixed12 = packedBase64(
        "stutl5uNvut2ul1s9uvN0ttls1huEgtcgsNikFptVwusgulqs8gu9tscgkFjtt3kFnkFhucgu14kFttdpttqtF2tN5t95tN2uUgs1uuNmud6sVtuVpvVx"
        "sVwvN3s1mu95kFntVlt1ks1nstovMgud5vVstdzu0gu1ztdsvV5tF4uFksNxvN1udhvFxsUguF5uEgu1ntV6t9okFwtVvtkgvVyu1hscgslruVrskgsdh"
        "u1kst2kFuvF2ttkt10vFxs9iu12sQCsrDILZZrFepBY7PYbrZ7TZrLIJBdZBILLd7da5Bb7XbbnZbXeZBaLTdLxarja7XcbVeLpablY7hcbDcrvardbb"
        "Vc7hYbbegcJW+QWiQWaQSC82S32qQW22XO03S9XiQSC8Xq6Wm52yzXa8W66yC9Wi83qyWK3Xmw3ewgyStlluFyBDlIL1ZwlfhK/CV+Er8JX4SvwlZ3s"
        "JX4SvwlfhK/CV+Er8JX4SvwlfhK/CV+Er8JX4SvwlfhK/CV+Er8Sv4SvwlfhK/CV+Ere9hK/CV+Er8JX4SvwlfhK/CV+Er8JX4SvwlfhK/CV+Er8JX"
        "4SvwlfiV/CV+Er8JX4SvwlfhK/CV+Er8JX4St7sEr8JX4SvwlfhK/CV+Er8JX4SvwlfhK/CV+Er8JX4SvwlfhK4A=");
    CHECK(mixed12.size() == 500);
    CHECK(take(cont::heatshrinkDecode(mixed12, mixed.size(), 12, 4)) == mixed);

    // Long runs copy from the byte just written, so the source and the destination of a copy overlap.
    const std::string runs = "A" + std::string(200, 'B') + std::string(50, 'C') + [] {
        std::string tail;
        for (int i = 0; i < 30; ++i) tail += "AB";
        return tail;
    }();
    CHECK(runs.size() == 311);
    const auto runs11 = packedBase64("oNCAA8ADwAPAA8ADwAPAA8ADwAPAA8ADwAPAAahgAeAB4AH0Og0IAHwAfAB8AGQ=");
    const auto runs8 = packedBase64("oNCAHgDwB4A8AeAPAHgDwB4A8AeAPADUMAeAPAH0N9CAfAPgHwDI");
    CHECK(runs11.size() == 47 && runs8.size() == 39);
    CHECK(take(cont::heatshrinkDecode(runs11, runs.size(), 11, 4)) == bytesOf(runs));
    CHECK(take(cont::heatshrinkDecode(runs8, runs.size(), 8, 4)) == bytesOf(runs));
    // A prefix of the output is just as good, a longer request than the data is an error.
    const Buffer whole = bytesOf(text);
    CHECK(take(cont::heatshrinkDecode(text11, 100, 11, 4)) == Buffer(whole.begin(), whole.begin() + 100));
    CHECK(!cont::heatshrinkDecode(text11, text.size() + 200, 11, 4));
    // Other window sizes decode to something else (or fail) but never to the text.
    const auto wrong = cont::heatshrinkDecode(text11, text.size(), 12, 4);
    CHECK(!wrong || *wrong != bytesOf(text));
}

EVE_TEST(container_heatshrink_rejects_bad_parameters_and_cut_streams) {
    const Buffer stream(64, std::byte{0xaa});
    for (const auto& [window, lookahead] : std::vector<std::pair<unsigned, unsigned>>{
             {3, 2}, {16, 4}, {11, 2}, {11, 11}, {11, 12}, {4, 4}, {0, 0}, {15, 15}, {255, 3}})
        CHECK(!cont::heatshrinkDecode(stream, 8, window, lookahead));
    // Every cut of a genuine stream fails cleanly.
    const auto packed = slicerMetadata11();
    const auto whole = take(cont::heatshrinkDecode(packed, 216, 11, 4));
    for (size_t cut = 0; cut < packed.size(); ++cut) {
        const auto result = cont::heatshrinkDecode(Bytes(packed).first(cut), 216, 11, 4);
        CHECK(!result);
    }
    CHECK(whole.size() == 216);
    // A hostile size with a tiny stream: an error, and nothing close to a gigabyte is allocated up front.
    const auto start = std::chrono::steady_clock::now();
    CHECK(!cont::heatshrinkDecode(zeros(1024), size_t(1) << 30, 11, 4));
    CHECK(!cont::heatshrinkDecode(stream, size_t(0x7fffffff) * 2, 12, 4));
    CHECK(seconds(start) < 10);
}
