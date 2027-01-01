#include "t_container.h"
#include "cont_blend.h"

// Blender .blend: headers, the TEST thumbnail, gzip and Zstandard packing, Blender 5 and hostile input.
namespace {
using namespace tests;
using namespace tests::container;
using namespace eve;

// Sizes of the default fixture: header, REND block, TEST block header and payload.
constexpr size_t headerBytes = 12, rendBytes = 24 + 72, testHeaderBytes = 24 + 8, testPixelBytes = 4 * 2 * 4;

Document english(const Buffer& file) { return openEnglish(".blend", file); }
Properties propertiesOf(const Document& doc) { return take(doc.handler->read_properties(doc)); }

void expectPattern(const Bitmap& image, UINT w, UINT h) {
    CHECK(image.width == w && image.height == h);
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) expectPixel(image, x, y, patternPixel(w, x, y));
}

// A card instead of a picture: square, and nothing says the file has a thumbnail.
void expectCard(const Document& doc, UINT side = 256) {
    const auto image = thumbnailOf(doc, side);
    validate(image, side);
    CHECK(image.width == side && image.height == side);
    const auto p = propertiesOf(doc);
    CHECK(p.width == 0 && p.height == 0 && p.channels == 0);
    CHECK(!hasDetail(p, L"Thumbnail"));
    validate(take(doc.handler->render_preview(doc, side)), side);
}

// Where the default fixture's TEST payload ends; cutting the file here keeps the thumbnail, one byte earlier loses it.
constexpr size_t thumbnailEnd = headerBytes + rendBytes + testHeaderBytes + testPixelBytes;

Buffer seekableZstd(const Buffer& plain, size_t split) {
    auto out = zstdOf(Bytes(plain).first(split));
    append(out, zstdOf(Bytes(plain).subspan(split)));
    append(out, zstdSkippable(zeros(40)));
    return out;
}
}

EVE_TEST(container_blend_thumbnail_is_flipped_in_every_header_variant) {
    for (const bool wide : {true, false})
        for (const bool little : {true, false}) {
            const auto file = blendFile({.wide = wide, .little = little});
            const auto doc = english(file);
            expectPattern(thumbnailOf(doc, 256), 4, 2);
            const auto p = propertiesOf(doc);
            CHECK(p.width == 4 && p.height == 2 && p.channels == 4);
            CHECK(detail(p, L"Scene") == L"Scene");
            CHECK(detail(p, L"Frames") == L"1 - 250");
            CHECK(detail(p, L"Thumbnail") == L"4 x 2");
            CHECK(detail(p, L"Compression") == L"None");
            CHECK(detail(p, L"Pointer size") == (wide ? L"64-bit" : L"32-bit"));
            CHECK(detail(p, L"Byte order") == (little ? L"Little-endian" : L"Big-endian"));
            CHECK(detail(p, L"Version") == L"2.93");
            CHECK(!hasDetail(p, L"Note"));
        }
}

EVE_TEST(container_blend_preview_shows_the_card_around_the_picture) {
    const auto doc = english(blendFile());
    const auto preview = take(doc.handler->render_preview(doc, 256));
    validate(preview, 256);
    CHECK(preview.width == 256 && preview.height == 256);
    CHECK(colors(preview) > 6);
}

EVE_TEST(container_blend_thumbnails_are_only_scaled_down) {
    const auto doc = english(blendFile({.width = 40, .height = 30}));
    expectPattern(thumbnailOf(doc, 256), 40, 30);
    const auto reduced = thumbnailOf(doc, 20);
    CHECK(reduced.width == 20 && reduced.height == 15);
    validate(reduced, 20);
}

EVE_TEST(container_blend_version_labels) {
    const std::pair<unsigned, std::wstring_view> versions[]{{249, L"2.49"}, {279, L"2.79"}, {293, L"2.93"},
                                                            {306, L"3.6"},  {402, L"4.2"},  {500, L"5.0"}};
    for (const auto& [number, label] : versions) {
        const auto doc = english(blendFile({.version = number}));
        CHECK(detail(propertiesOf(doc), L"Version") == label);
        CHECK(cont::blendVersion(number) == label);
    }
}

EVE_TEST(container_blend_scene_name_is_neutralised) {
    const auto name = [](std::string scene) {
        const auto doc = english(blendFile({.scene = std::move(scene)}));
        return detail(propertiesOf(doc), L"Scene");
    };
    CHECK(name("Caf\xC3\xA9 01") == L"Caf\u00e9 01");
    CHECK(name("a\xE2\x80\xAE" "b") == L"a?b");
    CHECK(name("x\x01y") == L"x?y");
    CHECK(name("") == L"");
    const auto shown = detail(propertiesOf(english(blendFile({.scene = std::string(63, 'n')}))), L"Scene");
    CHECK(shown == std::wstring(63, L'n'));
}

EVE_TEST(container_blend_frame_range_is_shown_only_when_sane) {
    const auto frames = [](int first, int last) {
        return detail(propertiesOf(english(blendFile({.first = first, .last = last}))), L"Frames");
    };
    CHECK(frames(1, 250) == L"1 - 250");
    CHECK(frames(0, 0) == L"0 - 0");
    CHECK(frames(-1, 10).empty());
    CHECK(frames(10, 5).empty());
    CHECK(frames(1, 100000000).empty());
    CHECK(frames(1, 99999999) == L"1 - 99999999");
}

EVE_TEST(container_blend_gzip_and_zstd_give_the_same_picture) {
    const auto plain = blendFile({.version = 306});
    const Buffer gz = gzipOf(plain), zst = zstdOf(plain), seekable = seekableZstd(plain, thumbnailEnd - 10);
    CHECK(cont::blendProbe(gz) && cont::blendProbe(zst) && cont::blendProbe(seekable));
    const std::tuple<const Buffer*, std::wstring_view> variants[]{
        {&plain, L"None"}, {&gz, L"gzip"}, {&zst, L"Zstandard"}, {&seekable, L"Zstandard"}};
    for (const auto& [file, label] : variants) {
        const auto doc = english(*file);
        expectPattern(thumbnailOf(doc, 256), 4, 2);
        const auto p = propertiesOf(doc);
        CHECK(detail(p, L"Compression") == label);
        CHECK(detail(p, L"Version") == L"3.6");
        CHECK(detail(p, L"Scene") == L"Scene" && detail(p, L"Frames") == L"1 - 250");
        CHECK(detail(p, L"Pointer size") == L"64-bit" && detail(p, L"Byte order") == L"Little-endian");
    }
}

EVE_TEST(container_blend_big_endian_32_bit_files_can_be_packed_too) {
    const auto plain = blendFile({.wide = false, .little = false, .version = 279});
    for (const auto& file : {gzipOf(plain), zstdOf(plain)}) {
        const auto doc = english(file);
        expectPattern(thumbnailOf(doc, 256), 4, 2);
        const auto p = propertiesOf(doc);
        CHECK(detail(p, L"Pointer size") == L"32-bit" && detail(p, L"Byte order") == L"Big-endian");
        CHECK(detail(p, L"Version") == L"2.79");
    }
}

EVE_TEST(container_blend_thumbnail_behind_a_large_block) {
    // Plain files seek; packed ones stream and give up after about 8 MiB of decoded data.
    for (const size_t gap : {size_t(2) << 20, size_t(9) << 20}) {
        const auto plain = blendFile({.gap = gap});
        const Buffer gz = gzipOf(plain), zst = zstdOf(plain);
        const auto reachable = [&](const Buffer& file) {
            const auto doc = english(file);
            const auto p = propertiesOf(doc);
            if (!p.width) {
                CHECK(detail(p, L"Note") == L"Saved without a thumbnail");
                CHECK(detail(p, L"Scene") == L"Scene");
                return false;
            }
            expectPattern(thumbnailOf(doc, 256), 4, 2);
            return true;
        };
        CHECK(reachable(plain));
        CHECK(reachable(gz) == (gap < (8u << 20)));
        CHECK(reachable(zst) == (gap < (8u << 20)));
    }
}

EVE_TEST(container_blend_block_walk_is_bounded) {
    // REND counts as the first of at most 16 blocks looked at.
    CHECK(propertiesOf(english(blendFile({.blocks = 14}))).width == 4);
    const auto late = english(blendFile({.blocks = 15}));
    const auto p = propertiesOf(late);
    CHECK(p.width == 0 && detail(p, L"Note") == L"Saved without a thumbnail");
    expectCard(late);
}

EVE_TEST(container_blend_without_a_thumbnail_is_a_card) {
    for (const auto& spec : {BlendSpec{.thumbnail = false}, BlendSpec{.thumbnail = false, .glob = false},
                             BlendSpec{.thumbnail = false, .render = false}}) {
        const auto doc = english(blendFile(spec));
        expectCard(doc);
        const auto p = propertiesOf(doc);
        CHECK(detail(p, L"Note") == L"Saved without a thumbnail");
        CHECK(detail(p, L"Compression") == L"None");
        CHECK(hasDetail(p, L"Scene") == spec.render);
        CHECK(detail(p, L"Version") == L"2.93");
    }
}

EVE_TEST(container_blend_thumbnail_without_a_scene_block) {
    const auto doc = english(blendFile({.render = false}));
    expectPattern(thumbnailOf(doc, 256), 4, 2);
    const auto p = propertiesOf(doc);
    CHECK(!hasDetail(p, L"Scene") && !hasDetail(p, L"Frames"));
    CHECK(detail(p, L"Thumbnail") == L"4 x 2");
}

EVE_TEST(container_blend_header_only_file_is_a_card) {
    const auto doc = english(buffer("BLENDER-v293"));
    expectCard(doc);
    CHECK(detail(propertiesOf(doc), L"Version") == L"2.93");
}

EVE_TEST(container_blend_five_header_with_thumbnail) {
    for (const bool little : {true, false}) {
        const auto file = blendFile({.little = little, .modern = true, .version = 500});
        CHECK(std::string(asText(file).substr(0, 17)) == (little ? "BLENDER17-01v0500" : "BLENDER17-01V0500"));
        for (const auto& variant : {file, gzipOf(file), zstdOf(file)}) {
            const auto doc = english(variant);
            expectPattern(thumbnailOf(doc, 256), 4, 2);
            const auto p = propertiesOf(doc);
            CHECK(detail(p, L"Version") == L"5.0");
            CHECK(detail(p, L"Pointer size") == L"64-bit");
            CHECK(detail(p, L"Byte order") == (little ? L"Little-endian" : L"Big-endian"));
            CHECK(detail(p, L"Scene") == L"Scene" && detail(p, L"Frames") == L"1 - 250");
            CHECK(p.width == 4 && p.height == 2);
        }
    }
}

EVE_TEST(container_blend_newer_header_layouts_are_reported_not_rejected) {
    auto unknownFormat = blendFile({.modern = true, .version = 500});
    unknownFormat[11] = std::byte{'2'};                                   // BLENDER17-02v0500
    auto longer = blendFile({.modern = true, .version = 500});
    longer[8] = std::byte{'8'};                                           // BLENDER18-01v05000
    longer.insert(longer.begin() + 17, std::byte{'0'});
    const Buffer* files[]{&unknownFormat, &longer};
    for (const auto* file : files) {
        CHECK(rejection(".blend", *file).empty());
        const auto doc = english(*file);
        expectCard(doc);
        const auto p = propertiesOf(doc);
        CHECK(detail(p, L"Note") == L"Newer Blender file format; the thumbnail cannot be read");
        CHECK(!hasDetail(p, L"Pointer size") && !hasDetail(p, L"Byte order"));
        CHECK(detail(p, L"Compression") == L"None");
    }
    CHECK(detail(propertiesOf(english(unknownFormat)), L"Version") == L"5.0");
    CHECK(!hasDetail(propertiesOf(english(longer)), L"Version"));
}

EVE_TEST(container_blend_blender_five_without_a_thumbnail_is_a_card) {
    const auto doc = english(blendFile({.thumbnail = false, .modern = true, .version = 500}));
    expectCard(doc);
    CHECK(detail(propertiesOf(doc), L"Note") == L"Saved without a thumbnail");
}

EVE_TEST(container_blend_hostile_thumbnail_blocks) {
    const BlendSpec legacy{}, modern{.modern = true, .version = 500};
    const auto file = [](const BlendSpec& spec, UINT w, UINT h, size_t pixelBytes, std::optional<uint64_t> length = {}) {
        auto out = blendHeader(spec);
        Buffer data;
        appendInt(data, w, 4);
        appendInt(data, h, 4);
        append(data, Buffer(pixelBytes, std::byte{0x40}));
        blendBlock(out, spec, "TEST", data, length);
        blendBlock(out, spec, "ENDB", {});
        return out;
    };
    const std::vector<Buffer> hostile{
        file(legacy, 100000, 100000, 16),                      // enormous canvas, a few bytes of data
        file(legacy, 0x80000001u, 2, 64),                      // "negative" width
        file(legacy, 4, 2, 31),                                // one byte short
        file(legacy, 8193, 1, 8193 * 4),                       // wider than a thumbnail can be
        file(legacy, 0, 0, 32),
        file(legacy, 4, 2, 0, 4),                              // block shorter than its own size fields
        file(modern, 4, 2, 32, uint64_t(1) << 41),
        file(modern, 4, 2, 32, ~uint64_t(0)),
        file(legacy, 3000, 3000, 64),                          // 36 MB of pixels claimed, 64 bytes present
    };
    for (const auto& content : hostile) {
        const auto doc = english(content);
        expectCard(doc);
        CHECK(detail(propertiesOf(doc), L"Note") == L"Saved without a thumbnail");
    }
    // The block length is only an upper bound: a generous one is fine when the pixels are there.
    const auto generous = english(file(legacy, 4, 2, 32, 0xffffffffu));
    const auto image = thumbnailOf(generous, 256);
    CHECK(image.width == 4 && image.height == 2);
    expectPixel(image, 3, 1, {64, 64, 64, 64});
    // Exactly at the edge: 8192 x 1 is still a thumbnail.
    const auto edge = english(file(legacy, 8192, 1, 8192 * 4));
    const auto p = propertiesOf(edge);
    CHECK(p.width == 8192 && p.height == 1);
}

EVE_TEST(container_blend_blocks_pointing_past_the_end_are_skipped_safely) {
    const BlendSpec spec;
    for (const uint64_t length : {uint64_t(0x7fffffff), uint64_t(1) << 20}) {
        auto out = blendHeader(spec);
        blendBlock(out, spec, "REND", renderBlock(spec));
        blendBlock(out, spec, "JUNK", zeros(10), length);
        for (const auto& variant : {out, gzipOf(out), zstdOf(out)}) {
            const auto doc = english(variant);
            expectCard(doc);
            CHECK(detail(propertiesOf(doc), L"Scene") == L"Scene");
        }
    }
}

EVE_TEST(container_blend_truncation_keeps_what_was_read) {
    const auto file = blendFile();
    const auto at = [&](size_t size) { return english(Buffer(file.begin(), file.begin() + size)); };
    expectPattern(thumbnailOf(at(thumbnailEnd), 256), 4, 2);
    expectPattern(thumbnailOf(at(file.size()), 256), 4, 2);
    for (const size_t size : {thumbnailEnd - 1, thumbnailEnd - testPixelBytes, headerBytes + rendBytes + 5,
                              headerBytes + 30, headerBytes + 5, headerBytes}) {
        const auto doc = at(size);
        CHECK(propertiesOf(doc).width == 0);
        expectCard(doc);
    }
    // A Zstandard frame that just stops is truncation; a complete frame followed by nothing is the end of the data.
    const Buffer stopped = ZstdFrame().raw(Bytes(file).first(thumbnailEnd - 10)).openEnded();
    const auto cutFrame = english(stopped);
    const auto result = cutFrame.handler->read_properties(cutFrame);
    CHECK(!result && result.error().message == "Truncated file");
    // Every prefix of every variant, packed or not, is handled without a crash or an escaping exception.
    sweep(".blend", file, 1);
    sweep(".blend", gzipOf(file), 1);
    sweep(".blend", zstdOf(file), 1);
    sweep(".blend", blendFile({.wide = false, .little = false}), 3);
    sweep(".blend", blendFile({.modern = true, .version = 500}), 3);
}

EVE_TEST(container_blend_rejects_other_content) {
    const std::string rejected = "Content does not match extension";
    const auto plain = blendFile();
    CHECK(rejection(".blend", solidPng(8, 8, 0xff0000)) == rejected);
    CHECK(rejection(".blend", buffer("hello world, this is no scene at all")) == rejected);
    CHECK(rejection(".blend", buffer("BLENDER")) == rejected);
    CHECK(rejection(".blend", buffer("BLENDER-v29")) == rejected);
    CHECK(rejection(".blend", gzipOf(bytes("a plain text, compressed and nothing else"))) == rejected);
    CHECK(rejection(".blend", zstdOf(bytes("a plain text, compressed and nothing else"))) == rejected);
    CHECK(rejection(".blend", packZip({{"a.txt", "BLENDER-v293"}})) == rejected);
    auto wideWindow = zstdOf(plain);
    wideWindow[5] = std::byte{0xd8};   // a 2^37 byte window is refused before anything is decoded
    CHECK(rejection(".blend", wideWindow) == rejected);
    CHECK(cont::blendProbe(bytes("BLENDER-v293")) && !cont::blendProbe(bytes("BLENDER-v29")));
    CHECK(rejection(".blend", buffer("BLENDER-v293")).empty());
    CHECK(rejection(".blend", plain).empty() && rejection(".blend", gzipOf(plain)).empty() &&
          rejection(".blend", zstdOf(plain)).empty());
}

EVE_TEST(container_blend_garbage_header_fails_cleanly) {
    for (const std::string_view header : {"BLENDERxxxxxxxx", "BLENDER-x293", "BLENDER-vABC", "BLENDER17+01v0500",
                                          "BLENDER17-01x0500", "BLENDER99-01v0500"}) {
        const auto doc = open(".blend", bytes(header));
        const auto result = doc.handler->read_properties(doc);
        CHECK(!result && result.error().message == "Corrupt Blender file");
        CHECK(!doc.handler->render_thumbnail(doc, 96));
    }
}

EVE_TEST(container_blend_decompression_bombs_are_cut_short) {
    const BlendSpec spec;
    auto head = blendHeader(spec);
    blendBlock(head, spec, "REND", renderBlock(spec));
    blendBlock(head, spec, "JUNK", {}, 1u << 30);   // the thumbnail would come after a gigabyte of nothing

    // 512 MiB of zeros as 4096 RLE blocks: 16 KiB of file.
    auto rle = ZstdFrame().raw(head);
    rle.repeat(0, size_t(512) << 20);
    const auto zstdBomb = rle.finish();
    CHECK(zstdBomb.size() < 32 * 1024);
    // 12 MiB of zeros deflated to about 12 KiB.
    auto inflated = head;
    append(inflated, zeros(size_t(12) << 20));
    const auto gzipBomb = gzipBest(inflated);
    if (gzipBomb.size() >= inflated.size() / 16)
        throw std::runtime_error(std::format("the gzip bomb is {} bytes, barely compressed", gzipBomb.size()));

    for (const auto* bomb : {&zstdBomb, &gzipBomb}) {
        const auto start = std::chrono::steady_clock::now();
        const auto doc = english(*bomb);
        const auto p = propertiesOf(doc);
        CHECK(p.width == 0 && detail(p, L"Note") == L"Saved without a thumbnail");
        CHECK(detail(p, L"Scene") == L"Scene");
        expectCard(doc);
        CHECK(seconds(start) < 10);
    }
}

EVE_TEST(container_blend_corrupt_packed_streams_fail_cleanly) {
    const auto plain = blendFile();
    auto gz = gzipOf(plain);
    gz[gz.size() / 2] ^= std::byte{0xff};
    gz[12] ^= std::byte{0x55};
    auto zst = zstdOf(plain);
    zst[zst.size() / 2] ^= std::byte{0xff};
    zst[8] = std::byte{0xff};
    for (const auto* file : {&gz, &zst}) {
        auto stream = IByteStream::fromMemory(*file);
        auto opened = HandlerRegistry{}.open(".blend", *stream);
        if (!opened) continue;
        (void)opened->handler->read_properties(*opened);
        (void)opened->handler->render_thumbnail(*opened, 64);
    }
    // A gzip stream cut after its first chunk of data stops with an error, not a hang.
    const auto whole = gzipOf(plain);
    const Buffer cut(whole.begin(), whole.begin() + 40);
    auto stream = IByteStream::fromMemory(cut);
    if (auto opened = HandlerRegistry{}.open(".blend", *stream)) CHECK(!opened->handler->read_properties(*opened));
}

EVE_TEST(container_blend_huge_plain_file_reads_only_block_headers) {
    // 4.5 GiB: two 2.25 GiB blocks, then the scene summary, then the thumbnail.
    const BlendSpec spec;
    constexpr uint64_t block = 0x90000000ull;
    auto first = blendHeader(spec);
    blendBlock(first, spec, "JUNK", {}, block);
    const uint64_t second = first.size() + block;
    Buffer between;
    blendBlock(between, spec, "JUNK", {}, block);
    const uint64_t tail = second + between.size() + block;
    Buffer last;
    blendBlock(last, spec, "REND", renderBlock(spec));
    blendBlock(last, spec, "TEST", thumbnailBlock(spec));
    blendBlock(last, spec, "ENDB", {});
    auto stream = std::make_shared<VirtualStream>(tail + last.size());
    stream->put(0, first).put(second, between).put(tail, last);
    const auto start = std::chrono::steady_clock::now();
    const auto doc = openWith(".blend", stream);
    expectPattern(thumbnailOf(doc, 256), 4, 2);
    CHECK(detail(propertiesOf(doc), L"Scene") == L"Scene");
    CHECK(stream->requested < 2 * 1024 * 1024);
    CHECK(seconds(start) < 10);
}

EVE_TEST(container_blend_huge_zstd_file_is_read_in_a_bounded_way) {
    const BlendSpec spec;
    auto head = blendHeader(spec);
    blendBlock(head, spec, "REND", renderBlock(spec));
    blendBlock(head, spec, "JUNK", {}, 0xf0000000u);
    ZstdFrame frame;
    frame.raw(head);
    const auto prefix = frame.openEnded();
    auto stream = std::make_shared<VirtualStream>(uint64_t(4) << 30);
    stream->put(0, prefix).cycle(prefix.size(), std::array<std::byte, 4>{std::byte{2}, std::byte{0}, std::byte{0x10}, std::byte{0}});
    const auto start = std::chrono::steady_clock::now();
    const auto doc = openWith(".blend", stream);
    const auto p = propertiesOf(doc);
    CHECK(p.width == 0 && detail(p, L"Compression") == L"Zstandard" && detail(p, L"Scene") == L"Scene");
    CHECK(stream->requested < 2 * 1024 * 1024);
    CHECK(seconds(start) < 10);
}

EVE_TEST(container_blend_huge_gzip_file_is_read_in_a_bounded_way) {
    const BlendSpec spec;
    auto head = blendHeader(spec);
    blendBlock(head, spec, "REND", renderBlock(spec));
    blendBlock(head, spec, "JUNK", {}, 0xf0000000u);
    // Deflate "stored" blocks (5 bytes of framing per 65535 bytes) make the compressed size equal the decoded size.
    constexpr size_t stored = 65535;
    const std::array<std::byte, 5> framing{std::byte{0}, std::byte{0xff}, std::byte{0xff}, std::byte{0}, std::byte{0}};
    Buffer prefix = buffer(std::string_view("\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\xff", 10));
    append(prefix, framing);
    append(prefix, head);
    append(prefix, zeros(stored - head.size()));
    Buffer period(framing.begin(), framing.end());
    append(period, zeros(stored));
    auto stream = std::make_shared<VirtualStream>(uint64_t(4) << 30);
    stream->put(0, prefix).cycle(prefix.size(), period);
    const auto start = std::chrono::steady_clock::now();
    const auto doc = openWith(".blend", stream);
    const auto p = propertiesOf(doc);
    CHECK(p.width == 0 && detail(p, L"Compression") == L"gzip" && detail(p, L"Scene") == L"Scene");
    CHECK(stream->requested < 12 * 1024 * 1024);
    CHECK(seconds(start) < 15);
}

EVE_TEST(container_blend_french_labels) {
    const auto fr = take(Language::parse("fr"));
    const auto doc = openFrench(".blend", blendFile({.thumbnail = false}));
    const auto p = propertiesOf(doc);
    CHECK(detail(p, L"Note") == fr.text(L"Saved without a thumbnail"));
    CHECK(detail(p, L"Note") == L"Enregistr\u00e9 sans miniature");
    CHECK(detail(p, L"Compression") == L"Aucune");
    CHECK(detail(p, L"Pointer size") == L"64 bits");
    CHECK(detail(p, L"Byte order") == L"Petit-boutiste");
    const auto big = openFrench(".blend", blendFile({.wide = false, .little = false}));
    CHECK(detail(propertiesOf(big), L"Pointer size") == L"32 bits");
    CHECK(detail(propertiesOf(big), L"Byte order") == L"Gros-boutiste");
    const auto newer = openFrench(".blend", [] { auto file = blendFile({.modern = true, .version = 500}); file[11] = std::byte{'2'}; return file; }());
    CHECK(detail(propertiesOf(newer), L"Note") == fr.text(L"Newer Blender file format; the thumbnail cannot be read"));
    // The card itself is drawn in French too.
    const auto plain = blendFile({.thumbnail = false});
    const auto card = [](Document doc) { return take(doc.handler->render_preview(doc, 256)); };
    const auto inFrench = card(openFrench(".blend", plain)), inEnglish = card(english(plain));
    CHECK(std::memcmp(inFrench.bits, inEnglish.bits, size_t(256) * 256 * 4) != 0);
}
