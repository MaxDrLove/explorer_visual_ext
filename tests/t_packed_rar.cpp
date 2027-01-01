#include "t_packed_blobs.h"
#include "t_packed_fixtures.h"

// RAR 1.5-4.x and RAR5 listings. Every archive is assembled byte by byte (see t_packed_fixtures.h): nothing here can
// create RAR, and the layouts were also checked against WinRAR's and libarchive's sample archives by hand.
namespace {
using namespace tests;
using namespace tests::packedfx;
using namespace tests::packedblobs;
using Items = std::vector<RarItem>;

Built build(bool v5, const Items& items, RarOptions options = {}) {
    return v5 ? rar5(items, options) : rar4(items, options);
}

Items tree() {
    return {{.name = "readme.txt", .data = "hello rar"},
            {.name = "docs", .directory = true},
            {.name = "docs/guide.md", .data = "# guide\n", .mtime = true},
            {.name = "docs/img", .directory = true},
            {.name = "docs/img/ünï-çödé.txt", .data = "unicode"},
            {.name = "données/日本語.txt", .data = "nihongo"}};
}
const std::set<std::wstring>& treePaths() {
    static const std::set<std::wstring> paths{L"readme.txt", L"docs/", L"docs/guide.md", L"docs/img/",
                                              L"docs/img/ünï-çödé.txt", L"données/", L"données/日本語.txt"};
    return paths;
}
void expectTree(const Listed& listed, bool v5) {
    CHECK(listed.paths == treePaths());
    CHECK(listed.format == (v5 ? L"RAR5" : L"RAR4"));
    CHECK(listed.note.empty());
    CHECK(listed.listing->files == 4 && listed.listing->folders == 3 && listed.listing->bytes == 31);
    CHECK(listed.properties.files == 4 && listed.properties.folders == 3 && listed.properties.bytes == 31);
    CHECK(listed.properties.comment == L"4 files | 3 folders | 31 B");
    CHECK(detail(listed.properties, L"Format") == (v5 ? L"RAR5" : L"RAR4"));
    CHECK(listed.listing->root.kids.at(L"docs")->size == 15);   // folder sizes add up their files
}

// `count` one-byte files spread over a thousand folders.
Items numbered(size_t count) {
    Items items;
    items.reserve(count);
    for (size_t i = 0; i < count; ++i)
        items.push_back({.name = std::format("dir{:04}/file{:06}.txt", i % 1000, i), .data = "x"});
    return items;
}
// Signature and main header of a RAR5 archive, for tests that append hand-made blocks.
Buffer rar5Start() {
    Sink out;
    out.raw(rar5Signature).raw(rar5Block(1, 0, Sink().vint(0).data));
    return out.data;
}
rar::Archive readArchive(const Buffer& data, size_t maxEntries = 1000) {
    auto stream = take(IByteStream::fromMemory(data));
    return take(rar::read(*stream, maxEntries));
}
// A hundred thousand entries assembled from one template block by patching the digits of the name and the checksum:
// the general builders allocate a dozen buffers per entry, which takes minutes in a debug build.
Buffer stamped(bool v5, size_t count) {
    const std::string sample = "dir0000/file000000.txt";
    const auto one = build(v5, {{.name = sample, .data = "x"}});
    const Bytes all = one.data;
    const Bytes prefix = all.first(one.blocks[1]), entry = all.subspan(one.blocks[1], one.blocks[2] - one.blocks[1]),
                tail = all.subspan(one.blocks[2]);
    const size_t headerEnd = entry.size() - 1, nameAt = headerEnd - sample.size(), crcAt = v5 ? 4 : 2;   // the data byte follows
    Buffer out(prefix.begin(), prefix.end()), block(entry.begin(), entry.end());
    out.reserve(prefix.size() + count * entry.size() + tail.size());
    for (size_t i = 0; i < count; ++i) {
        const auto name = std::format("dir{:04}/file{:06}.txt", i % 1000, i);
        std::memcpy(block.data() + nameAt, name.data(), name.size());
        put(block, 0, crc32(Bytes(block).subspan(crcAt, headerEnd - crcAt)), crcAt);
        out.insert(out.end(), block.begin(), block.end());
    }
    out.insert(out.end(), tail.begin(), tail.end());
    return out;
}
// The 100k-entry archives are built once for all the tests that need them.
const Buffer& huge(bool v5) {
    static const Buffer rar4Data = stamped(false, 100000), rar5Data = stamped(true, 100000);
    static const bool faithful = [] {   // the fast path must produce what the builders produce
        for (const bool v : {true, false}) CHECK(stamped(v, 3) == build(v, numbered(3)).data);
        return true;
    }();
    (void)faithful;
    return v5 ? rar5Data : rar4Data;
}
// A hundred thousand entries: complete when the machine is fast enough, otherwise partial and honest about it.
void expectBoundedListing(bool v5) {
    auto doc = openEnglish(".rar", huge(v5));
    const Stopwatch watch{};
    const auto properties = take(doc.handler->read_properties(doc));
    const auto page = take(doc.handler->render_preview_page(doc, 400, 50000));
    CHECK(watch.ms() < 8000);
    const auto note = std::static_pointer_cast<const archive::Listing>(doc.cache)->note;
    if (note.empty()) {
        CHECK(properties.files == 100000 && properties.folders == 1000 && properties.bytes == 100000);
        CHECK(page.total == 101000);
    } else {
        CHECK(note == noteSlow && properties.files > 0 && properties.files < 100000);
    }
    CHECK(page.visible > 0);
}
}

// ---- Listing ---------------------------------------------------------------------------------------------------
EVE_TEST(packed_rar5_lists_the_tree) {
    const auto built = rar5(tree());
    expectTree(list(".rar", built.data), true);
    CHECK(check(".rar", built.data).files == 4);   // thumbnail and preview render too
}
EVE_TEST(packed_rar4_lists_the_tree) {
    const auto built = rar4(tree());
    expectTree(list(".rar", built.data), false);
    CHECK(check(".rar", built.data).files == 4);
}
EVE_TEST(packed_rar_listing_is_translated) {
    for (const bool v5 : {true, false}) {
        const auto french = listFrench(".rar", build(v5, tree()).data);
        CHECK(french.properties.comment == L"4 fichiers | 3 dossiers | 31 o");
        CHECK(french.paths == treePaths());
    }
}
EVE_TEST(packed_rar_reader_exposes_offsets_and_flags) {
    for (const bool v5 : {true, false}) {
        const auto built = build(v5, tree(), {.solid = true});
        auto stream = take(IByteStream::fromMemory(built.data));
        const auto archive = take(rar::read(*stream, 100));
        CHECK(archive.version == (v5 ? 5 : 4));
        CHECK(archive.solid && !archive.volume && !archive.moreVolumes && archive.stop == rar::Stop::end);
        CHECK(archive.entries.size() == 6);
        const auto& readme = archive.entries[0];
        CHECK(readme.name == L"readme.txt" && readme.size == 9 && readme.packed == 9);
        CHECK(readme.stored && readme.hasCrc && !readme.directory && !readme.encrypted && !readme.split);
        CHECK(readme.crc == crc32("hello rar"));
        CHECK(std::string(chars(take(stream->read(readme.dataOffset, 9)))) == "hello rar");
        const auto& guide = archive.entries[2];
        CHECK(guide.name == L"docs/guide.md" && guide.crc == crc32("# guide\n"));
        CHECK(std::string(chars(take(stream->read(guide.dataOffset, 8)))) == "# guide\n");
        const auto& docs = archive.entries[1];
        CHECK(docs.directory && !docs.stored && docs.name == L"docs");
        CHECK(!readArchive(build(v5, tree()).data).solid);
    }
}
EVE_TEST(packed_rar4_decodes_the_unicode_name_extension) {
    // Each wide name is the RAR "high byte + flag bytes" delta coding against the OEM name that precedes it.
    const Items items{
        {.name = "??.txt", .data = "1", .wideName = hex("00 A0 E5 65 2C 67 2E 74 00 78 74")},   // literals and 2-byte chars
        {.name = "Xab.txt", .data = "2", .wideName = hex("00 B0 E5 65 04")},                   // copy from the OEM name
        {.name = "??.txt", .data = "3", .wideName = hex("04 50 14 30 2E 74 00 78 74")},       // shared high byte
        {.name = "abc", .data = "4", .wideName = hex("04 C0 81 B0")},                           // copy with a correction
        {.name = "ab", .data = "5", .wideName = hex("00 C0 05")},                               // copy past the OEM name: ignored
        {.name = "caf\x82.txt", .data = "6"}};                                                  // plain OEM name (CP437)
    const auto listed = list(".rar", rar4(items).data);
    CHECK((listed.paths == std::set<std::wstring>{L"日本.txt", L"日ab.txt", L"Да.txt", L"БВГ", L"ab", L"café.txt"}));
    CHECK(listed.note.empty() && listed.listing->files == 6);
}
EVE_TEST(packed_rar4_directory_flag_and_legacy_attribute) {
    const Items items{{.name = "old", .directory = true, .legacy = true},   // RAR 1.5: only the attribute says "folder"
                      {.name = "old\\note.txt", .data = "abc", .legacy = true},
                      {.name = "new", .directory = true},                    // RAR 2.9+: the window bits say "folder"
                      {.name = "new\\a.txt", .data = "d"}};
    const auto listed = list(".rar", rar4(items).data);
    CHECK((listed.paths == std::set<std::wstring>{L"old/", L"old/note.txt", L"new/", L"new/a.txt"}));
    CHECK(listed.listing->folders == 2 && listed.listing->files == 2);
}
EVE_TEST(packed_rar_sizes_beyond_four_gib) {
    const uint64_t five = uint64_t(5) << 30;
    for (const bool v5 : {true, false}) {
        const Items items{{.name = "big.iso", .data = std::string(20, 'x'), .compressed = true, .unpacked = five}};
        const auto built = build(v5, items);
        const auto listed = list(".rar", built.data);
        CHECK(listed.listing->files == 1 && listed.listing->bytes == five && listed.note.empty());
        CHECK(listed.properties.comment == L"1 file | 0 folders | 5.0 GiB");
        const auto entry = readArchive(built.data).entries.at(0);
        CHECK(entry.size == five && entry.packed == 20 && !entry.stored);
    }
}
EVE_TEST(packed_rar_compressed_members_keep_their_unpacked_size) {
    for (const bool v5 : {true, false}) {
        const Items items{{.name = "a.bin", .data = "PACKED", .compressed = true, .unpacked = 100000},
                          {.name = "b.txt", .data = "stored"}};
        const auto built = build(v5, items);
        const auto archive = readArchive(built.data);
        CHECK(archive.entries[0].size == 100000 && archive.entries[0].packed == 6);
        CHECK(!archive.entries[0].stored && archive.entries[0].hasCrc);
        CHECK(archive.entries[1].stored);
        CHECK(list(".rar", built.data).properties.comment == L"2 files | 0 folders | 97.7 KiB");
    }
}
EVE_TEST(packed_rar_names_are_sanitised) {
    // A right-to-left override or a control character must not be able to disguise a name in the listing.
    const Items items{{.name = "evil\xE2\x80\xAE" "txt.exe", .data = "x"}, {.name = "a\x01" "b.txt", .data = "y"}};
    for (const bool v5 : {true, false})
        CHECK((list(".rar", build(v5, items).data).paths == std::set<std::wstring>{L"evil?txt.exe", L"a?b.txt"}));
}

// ---- Encryption, volumes, odd blocks ----------------------------------------------------------------------------
EVE_TEST(packed_rar_encrypted_headers_keep_the_archive_openable) {
    for (const bool v5 : {true, false}) {
        const auto data = build(v5, {}, {.encryptedHeaders = true}).data;
        const auto listed = list(".rar", data);
        CHECK(listed.note == noteEncryptedNames);
        CHECK(listed.paths.empty() && listed.listing->files == 0);
        CHECK(listed.format == (v5 ? L"RAR5" : L"RAR4"));
        CHECK(detail(listed.properties, L"Note") == noteEncryptedNames);
        const auto french = listFrench(".rar", data);
        CHECK(french.note == L"Noms de fichiers chiffrés");
        CHECK(detail(french.properties, L"Remarque") == L"Noms de fichiers chiffrés");
        check(".rar", data);   // the card still renders
        CHECK(readArchive(data).stop == rar::Stop::encryptedNames);
    }
}
EVE_TEST(packed_rar_counts_encrypted_entries) {
    const Items items{{.name = "secret.txt", .data = "xxxx", .encrypted = true},
                      {.name = "plain.txt", .data = "yy"},
                      {.name = "docs/vault.bin", .data = "zzz", .encrypted = true}};
    for (const bool v5 : {true, false}) {
        const auto built = build(v5, items);
        const auto listed = list(".rar", built.data);
        CHECK(listed.listing->encrypted == 2 && listed.listing->files == 3 && listed.note.empty());
        CHECK(listed.properties.comment == L"3 files | 1 folder | 9 B | 2 encrypted entries");
        CHECK(listFrench(".rar", built.data).properties.comment ==
              L"3 fichiers | 1 dossier | 9 o | 2 entrées chiffrées");
        const auto archive = readArchive(built.data);
        CHECK(archive.entries[0].encrypted && !archive.entries[0].stored && !archive.entries[0].hasCrc);
        CHECK(!archive.entries[1].encrypted && archive.entries[1].stored);
        const Items single{items[0]};
        CHECK(list(".rar", build(v5, single).data).properties.comment ==
              L"1 file | 0 folders | 4 B | 1 encrypted entry");
    }
}
EVE_TEST(packed_rar_multi_volume_is_noted) {
    for (const bool v5 : {true, false}) {
        const Items items{{.name = "a.txt", .data = "a"}, {.name = "b.bin", .data = "bb", .split = 2}};
        const auto first = build(v5, items, {.volume = true, .moreVolumes = true});
        const auto listed = list(".rar", first.data);
        CHECK(listed.note == noteVolume && listed.listing->files == 2);
        const auto archive = readArchive(first.data);
        CHECK(archive.volume && archive.moreVolumes && archive.stop == rar::Stop::end);
        CHECK(archive.entries[1].split && !archive.entries[1].stored && !archive.entries[0].split);
        // the last volume has the volume flag but no "more volumes" end flag; a split entry alone is enough too
        CHECK(list(".rar", build(v5, items, {.volume = true}).data).note == noteVolume);
        CHECK(list(".rar", build(v5, items).data).note == noteVolume);
        CHECK(list(".rar", build(v5, {items[0]}).data).note.empty());
        CHECK(listFrench(".rar", first.data).note == L"Archive multivolume : seule cette partie est listée");
        // a cut in the middle of a header adds the damage note in front of the volume note
        const auto volume = build(v5, items, {.volume = true});
        const Buffer cut(volume.data.begin(), volume.data.begin() + static_cast<ptrdiff_t>(volume.blocks[2] + 3));
        CHECK(list(".rar", cut).note == std::wstring(notePartial) + L" | " + std::wstring(noteVolume));
    }
}
EVE_TEST(packed_rar_end_block_is_optional) {
    for (const bool v5 : {true, false}) {
        const auto listed = list(".rar", build(v5, tree(), {.end = false}).data);
        CHECK(listed.note.empty() && listed.listing->files == 4);
    }
}
EVE_TEST(packed_rar5_skips_service_and_unknown_blocks) {
    Sink out;
    out.raw(rar5Start());
    out.raw(rar5File({.name = "CMT", .data = "archive comment"}, 3));   // service header with a data area
    out.raw(rar5Block(9, 0, Sink().vint(0).data));                     // a block type nobody defined yet
    out.raw(rar5File({.name = "real.txt", .data = "real"}));
    out.raw(rar5File({.name = "QO", .data = "quick open"}, 3));
    out.raw(rar5Block(5, 0, Sink().vint(0).data));
    const auto listed = list(".rar", out.data);
    CHECK((listed.paths == std::set<std::wstring>{L"real.txt"}));
    CHECK(listed.note.empty());
}
EVE_TEST(packed_rar4_skips_service_and_unknown_blocks) {
    Sink out;
    out.raw(rar4Signature).raw(rar4Block(0x73, 0, Sink().u16(0).u32(0).data));
    out.raw(rar4File({.name = "CMT", .data = "archive comment"}, 0x7A));   // service block (comment, recovery record, ...)
    out.raw(rar4Block(0x79, 0x8000, Sink().u32(5).data)).raw("12345");    // old-style sub block with ADD_SIZE
    out.raw(rar4File({.name = "real.txt", .data = "real"}));
    out.raw(rar4Block(0x7B, 0, {}));
    const auto listed = list(".rar", out.data);
    CHECK((listed.paths == std::set<std::wstring>{L"real.txt"}));
    CHECK(listed.note.empty());
}
EVE_TEST(packed_rar5_handles_extra_records_and_unknown_sizes) {
    const auto fileFields = [](uint64_t fileFlags, uint64_t size, std::string_view name) {
        Sink fields;
        fields.vint(fileFlags).vint(size).vint(0x20).u32(0).vint(0).vint(1).vint(name.size()).raw(name);
        return fields.data;
    };
    // WinRAR puts a time, a hash and sometimes an encryption record in the extra area: the reader must walk them all.
    Sink records;
    const auto record = [&](uint64_t type, Bytes body) {
        Sink one;
        one.vint(type).raw(body);
        records.vint(one.data.size()).raw(one.data);
    };
    record(3, Sink().vint(0x02).u32(1234).data);
    record(1, Sink().vint(0).vint(0).u8(15).zeros(32).data);
    record(2, Sink().vint(0).zeros(32).data);
    Sink out;
    out.raw(rar5Start());
    out.raw(rar5Block(2, 0, fileFields(0x04, 3, "locked.bin"), records.data, 3)).raw("abc");
    out.raw(rar5Block(2, 0, fileFields(0x04 | 0x08, 777777, "stream.bin"), {}, 2)).raw("zz");   // size unknown: shown as 0
    out.raw(rar5Block(5, 0, Sink().vint(0).data));
    const auto listed = list(".rar", out.data);
    CHECK((listed.paths == std::set<std::wstring>{L"locked.bin", L"stream.bin"}));
    CHECK(listed.listing->encrypted == 1 && listed.listing->bytes == 3 && listed.note.empty());
}

// ---- Damage and hostile headers --------------------------------------------------------------------------------
EVE_TEST(packed_rar_damaged_header_keeps_the_listing_before_it) {
    for (const bool v5 : {true, false}) {
        auto built = build(v5, tree());
        const Buffer clean = built.data;
        put(built.data, built.blocks[4] + (v5 ? 5 : 7), 0x5A, 1);   // a byte the header checksum covers
        const auto listed = list(".rar", built.data);
        CHECK((listed.paths == std::set<std::wstring>{L"readme.txt", L"docs/", L"docs/guide.md"}));
        CHECK(listed.note == notePartial);
        CHECK(readArchive(built.data).stop == rar::Stop::damaged);
        // file data is never read, so damage there does not matter to a listing
        Buffer noisy = clean;
        noisy[readArchive(clean).entries[0].dataOffset] ^= std::byte{0xFF};
        expectTree(list(".rar", noisy), v5);
    }
}
EVE_TEST(packed_rar_reads_headers_only) {
    for (const bool v5 : {true, false}) {
        Items items;
        for (int i = 0; i < 3; ++i)
            items.push_back({.name = std::format("part{}.bin", i), .data = std::string(5 * MiB, static_cast<char>('a' + i))});
        const auto built = build(v5, items);
        const auto stream = std::make_shared<CountingStream>(built.data);
        const auto listed = list(".rar", stream);
        CHECK(listed.listing->files == 3 && listed.listing->bytes == 15 * MiB && listed.note.empty());
        CHECK(stream->requested < 256 * 1024);   // the 64 KiB probe plus a few KiB per header, never the 15 MiB of data
    }
}
EVE_TEST(packed_rar_truncated_at_every_offset) {
    for (const bool v5 : {true, false}) {
        const auto built = build(v5, tree());
        const Bytes whole(built.data);
        const size_t signature = v5 ? rar5Signature.size() : rar4Signature.size();
        size_t previous = 0;
        for (size_t length = 1; length <= whole.size(); ++length) {
            const Bytes prefix = whole.first(length);
            if (length < signature) {
                CHECK(refusal(".rar", prefix) == "Content does not match extension");
                continue;
            }
            auto doc = openEnglish(".rar", prefix);
            take(doc.handler->read_properties(doc));
            const auto listing = std::static_pointer_cast<const archive::Listing>(doc.cache);
            CHECK(listing);
            // Only a cut between two blocks is a clean end; anywhere else the listing says it is partial.
            CHECK(listing->note.empty() == built.boundary(length));
            CHECK(listing->files >= previous);
            previous = listing->files;
            if (length % 16 == 0) {
                validate(take(doc.handler->render_thumbnail(doc, 64)), 64);
                validate(take(doc.handler->render_preview(doc, 96)), 96);
            }
        }
        CHECK(previous == 4);
    }
}
EVE_TEST(packed_rar5_absurd_header_fields_stop_cleanly) {
    const Buffer start = rar5Start();
    const auto listAfter = [&](Bytes tail) { return list(".rar", join({start, tail})); };
    // a 2^40 byte header size needs a 6 byte vint, and RAR5 allows 3
    auto listed = listAfter(Sink().u32(0).raw(hex("80 80 80 80 80 20")).zeros(16).data);
    CHECK(listed.listing->files == 0 && listed.note == notePartial);
    // a 3 byte size of almost 2 MiB in a file of a few bytes
    listed = listAfter(Sink().u32(0).raw(hex("FF FF 7F")).zeros(16).data);
    CHECK(listed.listing->files == 0 && listed.note == notePartial);
    // a name length of 2^40 in a header whose checksum is right
    Sink fields;
    fields.vint(0x04).vint(1).vint(0x20).u32(0).vint(0).vint(1).vint(uint64_t(1) << 40).raw("abc");
    listed = listAfter(rar5Wrap(Sink().vint(2).vint(0).raw(fields.data).data));
    CHECK(listed.listing->files == 0 && listed.note == notePartial);
    // an extra area larger than its header
    listed = listAfter(rar5Wrap(Sink().vint(2).vint(1).vint(4096).zeros(8).data));
    CHECK(listed.listing->files == 0 && listed.note == notePartial);
    // a data area of 2^40 bytes in a small file: the entry is listed, the walk stops there
    listed = listAfter(rar5File({.name = "huge.bin", .data = "x", .packed = uint64_t(1) << 40}));
    CHECK((listed.paths == std::set<std::wstring>{L"huge.bin"}) && listed.note == notePartial);
    // an unpacked size of 2^64 - 1 is just a number
    const auto data = join({start, rar5File({.name = "max.bin", .data = "x", .unpacked = ~uint64_t(0)}),
                            rar5Block(5, 0, Sink().vint(0).data)});
    listed = list(".rar", data);
    CHECK(listed.listing->bytes == ~uint64_t(0) && listed.note.empty());
    check(".rar", data);
}
EVE_TEST(packed_rar4_absurd_header_fields_stop_cleanly) {
    // sizes of 2^64 - 1 through the "large file" high words
    auto huge = list(".rar", rar4({{.name = "huge.bin", .data = "d", .unpacked = ~uint64_t(0), .packed = ~uint64_t(0)}}).data);
    CHECK((huge.paths == std::set<std::wstring>{L"huge.bin"}) && huge.note == notePartial);
    // a header that claims to be 64 KiB long, one shorter than its own fixed part, and a name longer than the header
    const std::vector<std::pair<size_t, uint64_t>> patches{{5, 0xFFFF}, {5, 3}, {26, 0xFFFF}};
    for (const auto& [offset, value] : patches) {
        auto built = rar4(tree());
        put(built.data, built.blocks[2] + offset, value, 2);
        const auto listed = list(".rar", built.data);
        CHECK((listed.paths == std::set<std::wstring>{L"readme.txt"}) && listed.note == notePartial);
    }
    // a file header before the main header
    Sink out;
    out.raw(rar4Signature).raw(rar4File({.name = "a", .data = "x"}));
    const auto early = list(".rar", out.data);
    CHECK(early.listing->files == 0 && early.note == notePartial);
}
EVE_TEST(packed_rar_reader_stops_at_the_entry_limit) {
    for (const bool v5 : {true, false}) {
        const auto archive = readArchive(build(v5, numbered(1500)).data, 1000);
        CHECK(archive.stop == rar::Stop::limit && archive.entries.size() == 1000);
    }
}
EVE_TEST(packed_rar_reader_honours_its_time_budget) {
    for (const bool v5 : {true, false}) {
        auto stream = take(IByteStream::fromMemory(huge(v5)));
        const Stopwatch watch{};
        const auto archive = take(rar::read(*stream, 200000, 1));
        CHECK(archive.stop == rar::Stop::time && !archive.entries.empty() && archive.entries.size() < 100000);
        CHECK(watch.ms() < 3000);
    }
}
EVE_TEST(packed_rar5_lists_a_hundred_thousand_entries_in_time) { expectBoundedListing(true); }
EVE_TEST(packed_rar4_lists_a_hundred_thousand_entries_in_time) { expectBoundedListing(false); }

// ---- Content detection and rendering --------------------------------------------------------------------------
EVE_TEST(packed_rar_probe_rejects_other_content) {
    Sink sfx;   // a self-extracting stub: the signature is not at offset 0
    sfx.raw("MZ").zeros(0x3E).raw(rar5Signature).zeros(64);
    const std::vector<Buffer> samples{packZip({{"a.txt", "x"}}),
                                      buffer("this is plain text and not an archive"),
                                      buffer("Rar!\x1A\x07"),
                                      buffer(std::string("Rar!\x1A\x07\x02\x00", 8)),   // a future RAR format
                                      buffer("R"),
                                      sfx.data,
                                      Buffer(64, std::byte{0})};
    for (const auto& sample : samples) CHECK(refusal(".rar", sample) == "Content does not match extension");
}
EVE_TEST(packed_rar_content_decides_not_the_extension) {
    CHECK(list(".7z", rar5(tree()).data).format == L"RAR5");
    CHECK(list(".xz", rar4(tree()).data).format == L"RAR4");
    CHECK(list(".rar", blob(sevenPlain)).format == L"7z");
    CHECK(list(".rar", blob(xzText)).format == L"XZ");
}
EVE_TEST(packed_rar_preview_scrolls_through_the_listing) {
    Items items;
    for (int i = 0; i < 80; ++i) items.push_back({.name = std::format("many/file{:02}.txt", i), .data = "x"});
    for (const bool v5 : {true, false}) {
        auto doc = openEnglish(".rar", build(v5, items).data);
        const auto top = take(doc.handler->render_preview_page(doc, 400, 0));
        CHECK(top.total == 81 && top.visible > 5 && top.visible < 81);
        const auto middle = take(doc.handler->render_preview_page(doc, 400, 30));
        CHECK(middle.total == 81 && middle.first == 30);
        CHECK(top.bitmap.width == middle.bitmap.width && top.bitmap.height == middle.bitmap.height);
        CHECK(std::memcmp(top.bitmap.bits, middle.bitmap.bits, size_t(4) * top.bitmap.width * top.bitmap.height) != 0);
        CHECK(take(doc.handler->render_preview_page(doc, 400, 100000)).visible > 0);   // past the end: clamped
    }
}
EVE_TEST(packed_rar_survives_fuzzing) {
    uint32_t seed = 100;
    const Items secret{{.name = "s.bin", .data = "abc", .encrypted = true}, {.name = "d", .directory = true}};
    for (const bool v5 : {true, false}) {
        fuzz(".rar", build(v5, tree()).data, 64, seed++);
        fuzz(".rar", build(v5, tree(), {.volume = true, .moreVolumes = true}).data, 32, seed++);
        fuzz(".rar", build(v5, secret).data, 32, seed++);
        fuzz(".rar", build(v5, {}, {.encryptedHeaders = true}).data, 32, seed++);
    }
}
