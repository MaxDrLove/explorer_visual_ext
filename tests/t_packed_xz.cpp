#include "t_packed_blobs.h"
#include "t_packed_fixtures.h"
#include "tar.h"

namespace {
using namespace tests;
using namespace tests::packedfx;
using namespace tests::packedblobs;

Buffer duplicate(Bytes data) { return Buffer(data.begin(), data.end()); }

// The 1200 bytes that `xzText` holds.
std::string fox() {
    std::string text;
    while (text.size() < 1200) text += "The quick brown fox jumps over the lazy dog. ";
    text.resize(1200);
    return text;
}
std::string lines(size_t count) {
    std::string text;
    for (size_t i = 0; i < count; ++i) text += std::format("line {:04}\n", i);
    return text;
}

// Everything xz::decode hands to its sink, in order.
struct Decoded {
    xz::End end{};
    std::string text;
};
Decoded decoded(const IByteStream& stream, uint64_t maxOutput = 16 * MiB, unsigned budgetMs = 5000) {
    Decoded out;
    out.end = xz::decode(stream, maxOutput, budgetMs, [&](Bytes chunk) {
        out.text.append(chars(chunk));
        return true;
    });
    return out;
}
Decoded decoded(Bytes data, uint64_t maxOutput = 16 * MiB, unsigned budgetMs = 5000) {
    return decoded(*take(IByteStream::fromMemory(data)), maxOutput, budgetMs);
}
xz::Info inspected(Bytes data) { return xz::inspect(*take(IByteStream::fromMemory(data))); }

// A stream header, a zero-filled block for every record, an index written from `records` (whose sizes and count need
// not be true) and a footer whose backward size can be overridden.
Buffer forged(const std::vector<std::pair<uint64_t, uint64_t>>& records, uint64_t declared, unsigned check = 1,
              std::optional<uint32_t> backward = {}) {
    Sink flags;
    flags.u8(0).u8(check);
    Sink out;
    out.u8(0xFD).u8('7').u8('z').u8('X').u8('Z').u8(0).raw(flags.data).u32(crc32(flags.data));
    for (const auto& record : records)
        if (record.first <= MiB) out.zeros((record.first + 3) / 4 * 4);
    Sink index;
    index.u8(0).raw(xzVli(declared));
    for (const auto& [unpadded, uncompressed] : records) index.raw(xzVli(unpadded)).raw(xzVli(uncompressed));
    while (index.data.size() % 4) index.u8(0);
    index.u32(crc32(index.data));
    out.raw(index.data);
    Sink back;
    back.u32(backward.value_or(static_cast<uint32_t>(index.data.size() / 4 - 1))).raw(flags.data);
    return out.u32(crc32(back.data)).raw(back.data).u8('Y').u8('Z').data;
}

// A tar of `count` empty files, written without the per-entry cost of the harness builder.
Buffer emptyFilesTar(size_t count) {
    const Buffer pattern = tarBlock("dir0000/file000000.txt", 0, '0');
    Buffer tar;
    tar.reserve((count + 2) * 512);
    for (size_t i = 0; i < count; ++i) {
        const auto name = std::format("dir{:04}/file{:06}.txt", i % 1000, i);
        tar.insert(tar.end(), pattern.begin(), pattern.end());
        std::byte* block = tar.data() + tar.size() - 512;
        std::memcpy(block, name.data(), name.size());
        std::memcpy(block + 148, "        ", 8);
        unsigned sum = 0;
        for (size_t at = 0; at < 512; ++at) sum += std::to_integer<unsigned>(block[at]);
        const auto octal = std::format("{:06o}", sum);
        std::memcpy(block + 148, octal.data(), 6);
        block[154] = std::byte{0};
        block[155] = std::byte{' '};
    }
    tar.resize(tar.size() + 1024);
    return tar;
}
const Buffer& hugeTarXz() {
    static const Buffer data = xzStream(emptyFilesTar(100000));
    return data;
}
// The tar listed directly, the reference for what the same tar inside an xz must give.
Listed plainTar(const Buffer& tar) {
    archive::Listing listing;
    take(archive::listTar(listing, *take(IByteStream::fromMemory(tar))));
    Listed listed{.listing = std::make_shared<const archive::Listing>(std::move(listing))};
    collect(listed.listing->root, L"", listed.paths);
    return listed;
}

const std::set<std::wstring> txzPaths{L"src/", L"src/main.c", L"README.md", L"docs/", L"docs/guide.txt"};
}

// ---- The single-file card -----------------------------------------------------------------------------------------
EVE_TEST(packed_xz_card_shows_the_real_size_and_the_check) {
    struct Sample {
        Bytes data;
        uint64_t size;
        std::wstring_view note;
    };
    const Sample samples[]{{blob(xzText), 1200, L"Compressed size 124 B | Check CRC64"},
                           {blob(xzCrc32), 72, L"Compressed size 76 B | Check CRC32"},
                           {blob(xzSha), 52, L"Compressed size 104 B | Check SHA-256"},
                           {blob(xzNone), 45, L"Compressed size 68 B | No integrity check"}};
    for (const auto& [data, size, note] : samples) {
        const auto listed = list(".xz", data);
        CHECK((listed.paths == std::set<std::wstring>{L"data"}));
        CHECK(listed.format == L"XZ" && listed.note == note);
        CHECK(listed.listing->files == 1 && listed.listing->folders == 0 && listed.listing->bytes == size);
        CHECK(detail(listed.properties, L"Format") == L"XZ" && detail(listed.properties, L"Note") == note);
        CHECK(listed.properties.files == 1 && listed.properties.bytes == size);
    }
    CHECK(check(".xz", blob(xzText)).files == 1);   // thumbnail and preview render too
}
EVE_TEST(packed_xz_listing_is_translated) {
    CHECK(listFrench(".xz", blob(xzSha)).note == L"Taille compressée 104 o | Contrôle SHA-256");
    CHECK(listFrench(".xz", blob(xzNone)).note == L"Taille compressée 68 o | Aucun contrôle d’intégrité");
    const auto tar = listFrench(".txz", blob(txz));
    CHECK(tar.properties.comment == L"3 fichiers | 2 dossiers | 317 o");
    const auto damaged = listFrench(".xz", blob(xzText).first(100));
    CHECK(damaged.note.ends_with(L"Archive tronquée ou endommagée : la liste est partielle"));
}
EVE_TEST(packed_xz_empty_stream_is_a_zero_byte_file) {
    // what `xz` writes for an empty input: a header, an index without records and a footer
    const auto listed = list(".xz", forged({}, 0));
    CHECK(listed.format == L"XZ" && listed.listing->files == 1 && listed.listing->bytes == 0);
    CHECK(listed.note == L"Compressed size 32 B | Check CRC32");
    CHECK(decoded(forged({}, 0)).end == xz::End::finished);
}
EVE_TEST(packed_xz_reserved_check_types_are_named_by_number) {
    const auto listed = list(".xz", forged({}, 0, 7));
    CHECK(listed.note == L"Compressed size 32 B | Check #7");
}

// ---- tar.xz -------------------------------------------------------------------------------------------------------
EVE_TEST(packed_xz_txz_lists_the_tar_inside) {
    // x.tar.xz arrives as .xz: the first decoded block tells that the payload is a tar
    for (const char* ext : {".txz", ".xz"}) {
        const auto listed = list(ext, blob(txz));
        CHECK(listed.format == L"TAR.XZ" && listed.note.empty());
        CHECK(listed.paths == txzPaths);
        CHECK(listed.listing->files == 3 && listed.listing->folders == 2 && listed.listing->bytes == 317);
        CHECK(listed.properties.comment == L"3 files | 2 folders | 317 B");
        CHECK(detail(listed.properties, L"Format") == L"TAR.XZ");
    }
    CHECK(check(".txz", blob(txz)).files == 3);
}
EVE_TEST(packed_xz_txz_extension_does_not_invent_a_tar) {
    const auto listed = list(".txz", blob(xzText));
    CHECK(listed.format == L"XZ" && listed.listing->files == 1 && listed.listing->bytes == 1200);
    CHECK((listed.paths == std::set<std::wstring>{L"data"}));
}
EVE_TEST(packed_xz_tar_across_blocks_and_steps_matches_the_plain_tar) {
    const std::string longName = "archive/" + std::string(140, 'n') + "/deep.txt";
    const Buffer tar = tarArchive({{.name = "docs", .type = '5'},
                                   {.name = "docs/a.txt", .data = std::string(300, 'a')},
                                   {.name = longName, .data = std::string(90000, 'b')},
                                   {.name = "données/日本語.txt", .data = "x"},
                                   {.name = "pax/" + std::string(120, 'p') + ".bin", .data = "pax", .longName = TarItem::Long::pax},
                                   {.name = "last.txt", .data = std::string(70000, 'c')}});
    const auto plain = plainTar(tar);
    CHECK(plain.listing->files == 5 && plain.listing->folders == 5 && plain.paths.contains(L"docs/a.txt"));
    for (const size_t blockSize : {size_t(0), size_t(20000), size_t(70000)}) {
        const auto packed = list(".txz", xzStream(tar, {.blockSize = blockSize}));
        CHECK(packed.format == L"TAR.XZ" && packed.note.empty());
        CHECK(packed.paths == plain.paths);
        CHECK(packed.listing->files == plain.listing->files && packed.listing->folders == plain.listing->folders &&
              packed.listing->bytes == plain.listing->bytes);
    }
}
EVE_TEST(packed_xz_empty_tar_needs_the_txz_extension) {
    const Buffer zeros(2048);   // an archive made only of end-of-archive blocks
    const auto stream = xzStream(zeros);
    const auto tar = list(".txz", stream);
    CHECK(tar.format == L"TAR.XZ" && tar.listing->files == 0 && tar.note.empty());
    const auto other = list(".xz", stream);
    CHECK(other.format == L"XZ" && other.listing->files == 1 && other.listing->bytes == 2048);
}
EVE_TEST(packed_xz_tar_without_a_terminator_and_with_damage_is_partial) {
    const Buffer tar = tarArchive({{.name = "a.txt", .data = "alpha"}, {.name = "b/c.txt", .data = "gamma"}}, false);
    auto data = xzStream(tar);
    const auto clean = list(".txz", data);
    CHECK(clean.listing->files == 2 && clean.paths.contains(L"b/c.txt"));
    data[12 + 12 + ((3 + tar.size() + 1 + 3) & ~size_t(3))] ^= std::byte{1};   // the CRC32 of the block
    const auto listed = list(".txz", data);
    CHECK(listed.listing->files == 2 && listed.note == notePartial);
}
EVE_TEST(packed_xz_tar_listing_stops_at_the_end_marker) {
    const Buffer tar = tarArchive({{.name = "a.txt", .data = "alpha"}, {.name = "b/c.txt", .data = "gamma"}});
    Sink padded;
    padded.raw(tar).zeros(6 * MiB);   // the tar is followed by a lot of padding that must not be decoded
    const Buffer file = xzStream(padded.data);   // CountingStream only views its bytes
    const auto stream = std::make_shared<CountingStream>(file);
    const Stopwatch watch;
    const auto listed = list(".txz", stream);
    CHECK(listed.listing->files == 2 && listed.note.empty());
    CHECK(stream->requested < 512 * 1024 && watch.ms() < 2000);
}
EVE_TEST(packed_xz_card_reads_the_index_and_one_step_not_the_file) {
    const Buffer payload(8 * MiB, std::byte{'x'});
    const Buffer file = xzStream(payload);
    const auto stream = std::make_shared<CountingStream>(file);
    const auto listed = list(".xz", stream);
    CHECK(listed.listing->bytes == 8 * MiB && listed.format == L"XZ");
    CHECK(stream->requested < 512 * 1024);
}

// ---- The index ----------------------------------------------------------------------------------------------------
EVE_TEST(packed_xz_index_gives_the_size_without_decoding) {
    const auto info = inspected(blob(xzText));
    CHECK(info.indexed && info.packed == 124 && info.unpacked == 1200 && info.blocks == 1 && info.streams == 1);
    CHECK(info.check == 4);
    CHECK(inspected(blob(xzCrc32)).check == 1 && inspected(blob(xzSha)).check == 10 && inspected(blob(xzNone)).check == 0);
    CHECK(xz::looksLikeXz(blob(xzText)) && !xz::looksLikeXz(blob(sevenPlain)) && !xz::looksLikeXz(blob(xzText).first(5)));
}
EVE_TEST(packed_xz_index_sums_blocks_and_streams) {
    const Buffer data = buffer(lines(400));   // 4000 bytes
    const auto blocks = xzStream(data, {.blockSize = 1000});
    auto info = inspected(blocks);
    CHECK(info.indexed && info.blocks == 4 && info.streams == 1 && info.unpacked == 4000 && info.packed == blocks.size());

    const auto chained = xzStreams({xzStream(data, {.blockSize = 1500}), xzStream(data), xzStream(buffer("tail"), {.check = 0})});
    info = inspected(chained);
    CHECK(info.indexed && info.streams == 3 && info.blocks == 5 && info.unpacked == 8004 && info.check == 1);
    const auto listed = list(".xz", chained);
    CHECK(listed.listing->bytes == 8004 && listed.note.starts_with(L"Compressed size"));

    // streams may also follow each other without padding, and a file may end in padding
    const auto tight = xzStreams({xzStream(data), xzStream(data)}, false);
    info = inspected(tight);
    CHECK(info.indexed && info.streams == 2 && info.unpacked == 8000);
    auto padded = duplicate(xzStream(data));
    padded.resize(padded.size() + 8);
    info = inspected(padded);
    CHECK(info.indexed && info.streams == 1 && info.unpacked == 4000);
}
EVE_TEST(packed_xz_damaged_index_is_reported_not_guessed) {
    auto data = duplicate(xzStream(buffer(lines(50))));
    data[data.size() - 13] ^= std::byte{0x10};   // the last byte of the index CRC
    const auto info = inspected(data);
    CHECK(!info.indexed && info.unpacked == 0);
    const auto listed = list(".xz", data);
    CHECK(listed.listing->bytes == 0 && listed.note.ends_with(notePartial));
}
EVE_TEST(packed_xz_absurd_index_fields_are_harmless) {
    const Stopwatch watch;
    // 2^40 records declared by an index that is a few bytes long, and one that says it is 16 GiB
    for (const auto& data : {forged({}, uint64_t(1) << 40), forged({}, ~uint64_t(0) >> 1), forged({{30, 100}}, 0),
                             forged({{30, 100}}, 1, 1, 0xFFFFFFFF), forged({{30, 100}}, 1, 1, 1 << 30)}) {
        const auto info = inspected(data);
        CHECK(!info.indexed);
        const auto listed = list(".xz", data);
        CHECK(listed.listing->bytes == 0 && listed.note.ends_with(notePartial));
    }
    // sizes that add up beyond 2^64
    CHECK(!inspected(forged({{30, uint64_t(1) << 63}, {30, uint64_t(1) << 63}}, 2)).indexed);
    CHECK(!inspected(forged({{30, ~uint64_t(0) >> 1}, {30, ~uint64_t(0) >> 1}, {30, 2}}, 3)).indexed);
    // a single giant block is only a number on the card
    const auto giant = list(".xz", forged({{30, uint64_t(1) << 62}}, 1));
    CHECK(giant.listing->files == 1 && giant.listing->bytes == uint64_t(1) << 62 && giant.note.ends_with(notePartial));
    CHECK(watch.ms() < 3000);
}

// ---- Decoder ------------------------------------------------------------------------------------------------------
EVE_TEST(packed_xz_decoder_returns_the_payload_and_says_why_it_stopped) {
    const auto all = decoded(blob(xzText));
    CHECK(all.end == xz::End::finished && all.text == fox());
    CHECK(decoded(blob(xzCrc32)).text == "crc32 check crc32 check crc32 check crc32 check crc32 check crc32 check ");
    CHECK(decoded(blob(xzSha)).end == xz::End::finished && decoded(blob(xzNone)).text.size() == 45);

    const auto stream = take(IByteStream::fromMemory(blob(xzText)));
    size_t seen = 0;
    CHECK(xz::decode(*stream, 1 * MiB, 5000, [&](Bytes chunk) {
        seen += chunk.size();
        return false;
    }) == xz::End::stopped);
    CHECK(seen > 0);
    const auto limited = decoded(blob(xzText), 100);
    CHECK(limited.end == xz::End::limit && limited.text.size() >= 100 && fox().starts_with(limited.text));
}
EVE_TEST(packed_xz_decoder_follows_every_stream) {
    const auto data = xzStreams({xzStream(buffer("one,")), xzStream(buffer("two,"), {.check = 0}), xzStream(buffer("three"))});
    const auto all = decoded(data);
    CHECK(all.end == xz::End::finished && all.text == "one,two,three");
    CHECK(decoded(xzStreams({xzStream(buffer("one,")), xzStream(buffer("two"))}, false)).text == "one,two");
}
EVE_TEST(packed_xz_decoder_accepts_the_dictionaries_real_tools_write) {
    const Buffer text = buffer(fox());
    for (const uint8_t code : std::initializer_list<uint8_t>{0, 16, 24, 28}) {   // 4 KiB ... 64 MiB, what `xz -9` writes
        const auto all = decoded(xzStream(text, {.dictionary = code}));
        CHECK(all.end == xz::End::finished && all.text == fox());
    }
}
EVE_TEST(packed_xz_decoder_detects_damage) {
    const Buffer text = buffer(fox());
    const auto good = duplicate(xzStream(text));
    CHECK(decoded(good).end == xz::End::finished);
    const auto flip = [&](size_t at) {
        auto bad = good;
        bad[at] ^= std::byte{1};
        return decoded(bad);
    };
    CHECK(flip(12 + 12 + 3 + 17).end == xz::End::damaged);   // a payload byte: the CRC32 no longer matches
    CHECK(flip(12 + 12 + 3 + 1200 + 1).end == xz::End::damaged);   // the CRC32 itself
    CHECK(flip(7).end == xz::End::damaged);                   // the stream header
    CHECK(flip(good.size() - 1).end == xz::End::damaged);     // the footer magic
    CHECK(decoded(Bytes(good).first(good.size() - 1)).end == xz::End::damaged);
    CHECK(decoded(Bytes(good).first(40)).end == xz::End::damaged);
    const CountingStream nothing{Bytes{}};   // an empty file is not a stream either
    CHECK(decoded(nothing).end == xz::End::damaged);
}
EVE_TEST(packed_xz_huge_dictionary_is_refused_not_allocated) {
    const Buffer text = buffer(fox());
    for (const uint8_t code : std::initializer_list<uint8_t>{32, 37, 39, 40}) {   // 256 MiB, 1.5 GiB, 3 GiB, 4 GiB - 1
        const Stopwatch watch;
        const auto data = xzStream(text, {.dictionary = code});
        CHECK(decoded(data).end == xz::End::memory);
        const auto listed = list(".xz", data);
        CHECK(listed.listing->bytes == 1200 && listed.note.ends_with(noteComplex));
        CHECK(watch.ms() < 2000);
    }
}

// ---- Bombs --------------------------------------------------------------------------------------------------------
EVE_TEST(packed_xz_bomb_is_cut_short_by_the_limits) {
    const auto bomb = std::make_shared<BombStream>(4200);   // about 275 MiB of zeros behind a tar entry of 2 GiB
    uint64_t total = 0;
    const auto count = [&](Bytes chunk) {
        total += chunk.size();
        return true;
    };
    const Stopwatch watch;
    CHECK(xz::decode(*bomb, 1 * MiB, 5000, count) == xz::End::limit);
    CHECK(total >= 1 * MiB && total < 2 * MiB);
    CHECK(xz::decode(*bomb, 4 * uint64_t(MiB) * 1024, 1, count) == xz::End::time);
    CHECK(watch.ms() < 5000);
    // the handler keeps the entry it read and says that the rest was not read
    const Stopwatch whole;
    const auto listed = list(".txz", bomb);
    CHECK(listed.format == L"TAR.XZ" && listed.listing->files == 1 && listed.paths.contains(L"huge.bin"));
    CHECK(listed.note == noteBig || listed.note == noteSlow);
    CHECK(whole.ms() < 6000);
}
EVE_TEST(packed_xz_lists_a_hundred_thousand_tar_entries_in_time) {
    // 51 MiB of tar blocks: beyond what an in-memory stream accepts, so it is read through a ranged stream
    auto doc = take(HandlerRegistry{}.open(".txz", std::make_shared<CountingStream>(hugeTarXz())));
    doc.language = take(Language::parse("en"));
    const Stopwatch watch;
    const auto properties = take(doc.handler->read_properties(doc));
    const auto page = take(doc.handler->render_preview_page(doc, 400, 50000));
    CHECK(watch.ms() < 8000);
    const auto note = std::static_pointer_cast<const archive::Listing>(doc.cache)->note;
    if (note.empty()) {
        CHECK(properties.files == 100000 && properties.folders == 1000);
        CHECK(page.total == 101000);
    } else {
        CHECK(note == noteSlow && properties.files > 0 && properties.files < 100000);
    }
    CHECK(page.visible > 0);
}

// ---- Robustness ---------------------------------------------------------------------------------------------------
EVE_TEST(packed_xz_probe_rejects_other_content) {
    const Buffer zeros(4096), text = buffer("this is not an xz stream"), zip = packZip({{"a.txt", "hello"}});
    for (const char* ext : {".xz", ".txz"})
        for (const Bytes data : {Bytes(zeros), Bytes(text), Bytes(zip), Bytes(gzip("abc"))})
            CHECK(refusal(ext, data) == "Content does not match extension");
    for (size_t length = 1; length < 6; ++length)   // the signature must be complete
        CHECK(refusal(".xz", blob(xzText).first(length)) == "Content does not match extension");
}
EVE_TEST(packed_xz_content_decides_not_the_extension) {
    for (const char* ext : {".rar", ".7z"}) {
        const auto listed = list(ext, blob(txz));
        CHECK(listed.format == L"TAR.XZ" && listed.paths == txzPaths);
        CHECK(list(ext, blob(xzNone)).format == L"XZ");
    }
    CHECK(list(".xz", blob(sevenPlain)).format == L"7z" && list(".txz", blob(sevenSolid)).listing->files == 4);
}
EVE_TEST(packed_xz_truncated_at_every_offset) {
    const auto plain = blob(xzText);
    for (size_t length = 6; length < plain.size(); ++length) {
        const auto listed = list(".xz", plain.first(length));
        CHECK(listed.format == L"XZ" && listed.note.ends_with(notePartial));   // the index is gone: nothing is certain
    }
    const auto tar = blob(txz);
    for (size_t length = 6; length < tar.size(); ++length) {
        const auto listed = list(".txz", tar.first(length));
        // a partial tar is never presented as a complete one
        if (listed.note.empty()) CHECK(listed.format == L"TAR.XZ" && listed.listing->files == 3 && listed.listing->folders == 2);
        CHECK(listed.listing->files <= 3);
    }
    const auto many = xzStream(buffer(lines(300)), {.blockSize = 700});
    for (size_t length = 6; length < many.size(); length += 7) {
        const auto listed = list(".xz", Bytes(many).first(length));
        CHECK(listed.note.ends_with(notePartial));
    }
}
EVE_TEST(packed_xz_survives_fuzzing) {
    for (const Bytes sample : {blob(xzText), blob(xzCrc32), blob(xzSha), blob(xzNone), blob(txz)}) fuzz(".xz", sample);
    fuzz(".txz", blob(txz));
    fuzz(".xz", xzStream(tarArchive({{.name = "a/", .type = '5'}, {.name = "a/b.txt", .data = "bee"}}), {.blockSize = 600}));
    fuzz(".xz", xzStreams({xzStream(buffer("one")), xzStream(buffer(lines(30)), {.check = 0})}));
    fuzz(".xz", forged({{30, 100}}, 1));
}
