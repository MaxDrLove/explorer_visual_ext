#include "t_packed_blobs.h"
#include "t_packed_fixtures.h"

namespace {
using namespace tests;
using namespace tests::packedfx;
using namespace tests::packedblobs;

std::string repeat(std::string_view text, size_t times) {
    std::string out;
    for (size_t i = 0; i < times; ++i) out += text;
    return out;
}
// The tree of the real archives (t_packed_blobs.h) and what each file holds.
const std::vector<std::pair<std::wstring, std::string>>& members() {
    static const std::vector<std::pair<std::wstring, std::string>> files{
        {L"readme.txt", repeat("7z reader test\n", 20)},
        {L"docs/guide.md", repeat("# Guide\nsecond line\n", 10)},
        {L"docs/img/ünï-çödé.txt", repeat("unicode name\n", 3)},
        {L"données/日本語.txt", repeat("nihongo\n", 4)}};
    return files;
}
const std::set<std::wstring>& treePaths() {
    static const std::set<std::wstring> paths{L"readme.txt",  L"docs/",          L"docs/guide.md",
                                               L"docs/img/",   L"docs/img/ünï-çödé.txt", L"données/",
                                               L"données/日本語.txt", L"empty/"};
    return paths;
}
// The same tree written three ways: solid with a compressed header, solid with a plain header, one folder per file.
std::array<Bytes, 3> trees() { return {blob(sevenSolid), blob(sevenPlain), blob(sevenNoSolid)}; }

sevenzip::Archive openSeven(Bytes data, size_t maxEntries = 1000, unsigned budgetMs = 1500) {
    return take(sevenzip::Archive::open(take(IByteStream::fromMemory(data)), maxEntries, budgetMs));
}
std::optional<size_t> find(const sevenzip::Archive& archive, std::wstring_view name) {
    const auto entries = archive.entries();
    for (size_t i = 0; i < entries.size(); ++i) {
        auto path = entries[i].name;
        std::ranges::replace(path, L'\\', L'/');
        if (path == name) return i;
    }
    return std::nullopt;
}
Buffer duplicate(Bytes data) { return Buffer(data.begin(), data.end()); }

// A plain header for one file stored with the Copy coder whose folder declares `declared` bytes; no data follows.
Buffer declaredFile(std::string_view name, uint64_t declared) {
    Sink names;
    names.u8(0);
    for (const wchar_t c : widen(name)) names.u16(c);
    names.u16(0);
    Sink header;
    header.u8(0x01).u8(0x04);
    header.u8(0x06).raw(sevenNumber(0)).raw(sevenNumber(1)).u8(0x09).raw(sevenNumber(0)).u8(0);
    header.u8(0x07).u8(0x0B).raw(sevenNumber(1)).u8(0);
    header.raw(sevenNumber(1)).u8(0x01).u8(0x00);   // one coder: Copy
    header.u8(0x0C).raw(sevenNumber(declared)).u8(0);
    header.u8(0);
    header.u8(0x05).raw(sevenNumber(1)).u8(0x11).raw(sevenNumber(names.data.size())).raw(names.data).u8(0);
    header.u8(0);
    return header.data;
}

// The 100k-entry archive is built once for the tests that need it.
const Buffer& huge() {
    static const Buffer data = [] {
        std::vector<SevenEntry> entries;
        entries.reserve(100000);
        for (size_t i = 0; i < 100000; ++i) entries.push_back({.name = std::format("dir{:04}/file{:06}.txt", i % 1000, i)});
        return sevenArchive(sevenEmptyEntries(entries));
    }();
    return data;
}
}

// ---- Listing ---------------------------------------------------------------------------------------------------
EVE_TEST(packed_7z_lists_the_tree) {
    for (const Bytes data : trees()) {
        const auto listed = list(".7z", data);
        CHECK(listed.paths == treePaths());
        CHECK(listed.format == L"7z" && listed.note.empty());
        CHECK(listed.listing->files == 4 && listed.listing->folders == 4 && listed.listing->bytes == 571);
        CHECK(listed.properties.comment == L"4 files | 4 folders | 571 B");
        CHECK(detail(listed.properties, L"Format") == L"7z");
    }
    CHECK(check(".7z", blob(sevenSolid)).files == 4);   // thumbnail and preview render too
}
EVE_TEST(packed_7z_listing_is_translated) {
    const auto french = listFrench(".7z", blob(sevenSolid));
    CHECK(french.properties.comment == L"4 fichiers | 4 dossiers | 571 o");
    CHECK(french.paths == treePaths());
    CHECK(listFrench(".7z", blob(sevenHeader)).note == L"Noms de fichiers chiffrés");
    CHECK(listFrench(".7z", blob(sevenData)).properties.comment == L"4 fichiers | 4 dossiers | 571 o | 4 entrées chiffrées");
}
EVE_TEST(packed_7z_reader_reports_sizes_and_kinds) {
    for (const Bytes data : trees()) {
        const auto archive = openSeven(data);
        CHECK(!archive.encryptedNames() && !archive.damaged() && !archive.timedOut() && !archive.limited());
        CHECK(archive.entries().size() == 8);
        size_t folders = 0;
        for (const auto& entry : archive.entries()) {
            CHECK(!entry.encrypted);
            folders += entry.directory;
            if (entry.directory) CHECK(entry.size == 0);
        }
        CHECK(folders == 4);
        for (const auto& [name, text] : members()) {
            const auto index = find(archive, name);
            CHECK(index.has_value());
            CHECK(!archive.entries()[*index].directory && archive.entries()[*index].size == text.size());
        }
    }
}
EVE_TEST(packed_7z_reader_caps_entries) {
    const auto capped = openSeven(blob(sevenSolid), 3);
    CHECK(capped.entries().size() == 3 && capped.limited());
    const auto exact = openSeven(blob(sevenSolid), 8);
    CHECK(exact.entries().size() == 8 && !exact.limited());
}
EVE_TEST(packed_7z_names_are_sanitised_and_nested) {
    const auto data = sevenArchive(sevenEmptyEntries({{.name = "dir", .directory = true},
                                                      {.name = "dir/empty.txt"},
                                                      {.name = "top.txt"},
                                                      {.name = "a\xE2\x80\xAE" "b.txt"},   // right-to-left override
                                                      {.name = "line\nbreak.txt"},
                                                      {.name = "deep/er/still/x.txt"}}));
    const auto listed = list(".7z", data);
    const std::set<std::wstring> expected{L"dir/",   L"dir/empty.txt",   L"top.txt",         L"a?b.txt",
                                          L"line?break.txt", L"deep/",       L"deep/er/",        L"deep/er/still/",
                                          L"deep/er/still/x.txt"};
    CHECK(listed.paths == expected);
    CHECK(listed.listing->files == 5 && listed.listing->folders == 4 && listed.listing->bytes == 0);
    check(".7z", data);
}
EVE_TEST(packed_7z_empty_archives_open) {
    for (const auto& data : {sevenEmptyArchive(), sevenArchive(sevenEmptyEntries({}))}) {
        const auto listed = list(".7z", data);
        CHECK(listed.listing->files == 0 && listed.listing->folders == 0 && listed.note.empty());
        CHECK(listed.properties.comment == L"0 files | 0 folders | 0 B");
        check(".7z", data);
    }
}
EVE_TEST(packed_7z_content_decides_not_the_extension) {
    CHECK(list(".rar", blob(sevenPlain)).format == L"7z");
    CHECK(list(".xz", blob(sevenPlain)).format == L"7z");
    CHECK(list(".txz", blob(sevenPlain)).format == L"7z");
    CHECK(list(".7z", blob(xzText)).format == L"XZ");
}

// ---- Encryption and unsupported methods ------------------------------------------------------------------------
EVE_TEST(packed_7z_encrypted_content_is_flagged) {
    const auto listed = list(".7z", blob(sevenData));
    CHECK(listed.paths == treePaths());   // the names are readable, only the data is encrypted
    CHECK(listed.listing->encrypted == 4 && listed.note.empty());
    CHECK(listed.properties.comment == L"4 files | 4 folders | 571 B | 4 encrypted entries");
    const auto archive = openSeven(blob(sevenData));
    for (const auto& entry : archive.entries()) CHECK(entry.encrypted == !entry.directory);
    const auto result = archive.extract(*find(archive, L"readme.txt"), 1024);
    CHECK(!result && result.error().hr == E_ACCESSDENIED);
    check(".7z", blob(sevenData));
}
EVE_TEST(packed_7z_encrypted_header_hides_the_names) {
    const auto listed = list(".7z", blob(sevenHeader));
    CHECK(listed.listing->files == 0 && listed.listing->folders == 0);
    CHECK(listed.note == noteEncryptedNames && detail(listed.properties, L"Note") == noteEncryptedNames);
    CHECK(listed.format == L"7z");
    const auto archive = openSeven(blob(sevenHeader));
    CHECK(archive.encryptedNames() && archive.entries().empty() && !archive.damaged());
    check(".7z", blob(sevenHeader));
}
EVE_TEST(packed_7z_lists_ppmd_folders_it_cannot_extract) {
    const auto listed = list(".7z", blob(sevenPpmd));
    const std::set<std::wstring> expected{L"ppmd/", L"ppmd/first.txt", L"ppmd/sub/", L"ppmd/sub/second.txt"};
    CHECK(listed.paths == expected);
    CHECK(listed.listing->files == 2 && listed.listing->folders == 2 && listed.listing->bytes == 270 && listed.note.empty());
    const auto archive = openSeven(blob(sevenPpmd));
    const auto result = archive.extract(*find(archive, L"ppmd/first.txt"), 1024);
    CHECK(!result && result.error().message == "Unsupported 7z compression method");
}

// ---- Extraction (used for comic covers) ------------------------------------------------------------------------
EVE_TEST(packed_7z_extracts_every_member) {
    for (const Bytes data : trees()) {
        const auto archive = openSeven(data);
        for (const auto& [name, text] : members()) {
            const auto index = find(archive, name);
            CHECK(index.has_value());
            const auto content = take(archive.extract(*index, 1024));
            CHECK(std::string(chars(content)) == text);
        }
    }
}
EVE_TEST(packed_7z_extraction_is_bounded_by_the_callers_limits) {
    for (const Bytes data : trees()) {
        const auto archive = openSeven(data);
        const auto readme = *find(archive, L"readme.txt");
        const auto refused = archive.extract(readme, 299);   // the file holds 300 bytes
        CHECK(!refused && refused.error().message == "Archive entry too large" && refused.error().hr == E_OUTOFMEMORY);
        CHECK(archive.extract(readme, 300).has_value());
        for (const auto& [name, text] : members()) CHECK(!archive.extract(*find(archive, name), 1024, 10));   // reach
        CHECK(!archive.extract(*find(archive, L"docs"), 1024));   // a folder has no content
        CHECK(!archive.extract(1000, 1024));
    }
}
EVE_TEST(packed_7z_huge_declared_sizes_are_only_labels) {
    for (const uint64_t declared : {uint64_t(5) << 30, uint64_t(1) << 62}) {
        const auto data = sevenArchive(declaredFile("huge.bin", declared));
        const auto listed = list(".7z", data);
        CHECK((listed.paths == std::set<std::wstring>{L"huge.bin"}) && listed.note.empty());
        CHECK(listed.listing->files == 1 && listed.listing->bytes == declared);
        const auto archive = openSeven(data);
        CHECK(!archive.extract(0, 1 << 20));                                   // above the caller's limit
        const auto unbounded = archive.extract(0, SIZE_MAX);
        CHECK(!unbounded && unbounded.error().message == "Archive entry too large");   // refused before any allocation
    }
    CHECK(list(".7z", sevenArchive(declaredFile("huge.bin", uint64_t(5) << 30))).properties.comment ==
          L"1 file | 0 folders | 5.0 GiB");
}

// ---- Robustness ------------------------------------------------------------------------------------------------
EVE_TEST(packed_7z_probe_rejects_other_content) {
    const std::vector<Buffer> samples{packZip({{"a.txt", "x"}}),
                                      buffer("this is plain text and not an archive"),
                                      hex("37 7A BC AF 27"),                // the signature cut short
                                      hex("37 7A BC AF 27 1D 00 04"),      // one wrong signature byte
                                      hex("4D 5A 90 00 37 7A BC AF 27 1C 00 04"),   // a stub: the signature is not at offset 0
                                      Buffer(64, std::byte{0})};
    for (const auto& sample : samples) CHECK(refusal(".7z", sample) == "Content does not match extension");
}
EVE_TEST(packed_7z_truncated_at_every_offset) {
    for (const Bytes whole : {blob(sevenPlain), blob(sevenSolid), blob(sevenHeader), blob(sevenData)}) {
        for (size_t length = 1; length < whole.size(); ++length) {
            auto opened = HandlerRegistry{}.open(".7z", take(IByteStream::fromMemory(whole.first(length))));
            if (!opened) {
                CHECK(length < 6 && opened.error().message == "Content does not match extension");
                continue;
            }
            opened->language = take(Language::parse("en"));
            const auto result = opened->handler->read_properties(*opened);
            // the next header sits at the end of the file: without it there is nothing to list
            if (result) CHECK(result->files == 0 && std::static_pointer_cast<const archive::Listing>(opened->cache)->note == notePartial);
        }
    }
}
EVE_TEST(packed_7z_damage_is_reported_not_fatal) {
    const Buffer good = duplicate(blob(sevenPlain));
    auto headerDamage = good;
    headerDamage[headerDamage.size() - 5] ^= std::byte{0x40};   // the next header no longer matches its CRC
    auto startDamage = good;
    startDamage[8] ^= std::byte{1};                              // neither does the start header
    for (const auto& data : {headerDamage, startDamage}) {
        const auto listed = list(".7z", data);
        CHECK(listed.listing->files == 0 && listed.note == notePartial);
        check(".7z", data);
    }
    auto future = good;
    future[6] = std::byte{9};   // a major version this reader does not know
    CHECK(failure(".7z", future) == "Invalid or unsupported 7z archive");
}
EVE_TEST(packed_7z_absurd_entry_counts_stop_cleanly) {
    // counts that fit the reader are damage (the header is far too short for them), the others are refused outright
    for (const uint64_t count : {uint64_t(1) << 20, uint64_t(1) << 24, uint64_t(1) << 28, uint64_t(1) << 30, uint64_t(1) << 31,
                                 uint64_t(1) << 32, uint64_t(1) << 40, uint64_t(1) << 62, ~uint64_t(0)}) {
        const auto data = sevenArchive(sevenEmptyEntries({{.name = "a.txt"}}, count));
        const Stopwatch watch{};
        auto doc = openEnglish(".7z", data);
        const auto result = doc.handler->read_properties(doc);
        CHECK(watch.ms() < 3000);
        if (count < (uint64_t(1) << 31)) {
            CHECK(result && result->files == 0);
            CHECK(std::static_pointer_cast<const archive::Listing>(doc.cache)->note == notePartial);
        } else {
            CHECK(!result && result.error().message == "Invalid or unsupported 7z archive");
        }
    }
}
EVE_TEST(packed_7z_allocation_cap_is_enforced) {
    for (const uint64_t size : {uint64_t(100) << 20, uint64_t(1) << 30, uint64_t(4) << 30, uint64_t(1) << 62}) {
        const Stopwatch watch{};
        const auto data = sevenArchive(sevenHugeEncodedHeader(size), Buffer(16));
        auto doc = openEnglish(".7z", data);
        const auto result = doc.handler->read_properties(doc);
        CHECK(watch.ms() < 2000);
        CHECK(!result && result.error().message == "Archive is too complex");
    }
    // a header that asks for little is decoded, found to be garbage and reported as damage
    const auto modest = list(".7z", sevenArchive(sevenHugeEncodedHeader(1 << 20), Buffer(16)));
    CHECK(modest.listing->files == 0 && modest.note == notePartial);
}
EVE_TEST(packed_7z_reads_only_the_header) {
    const Buffer filler(4 * MiB, std::byte{0x5A});
    const auto data = sevenArchive(sevenEmptyEntries({{.name = "a/b.txt"}, {.name = "c.txt"}}), filler);
    const auto stream = std::make_shared<CountingStream>(data);
    const auto listed = list(".7z", stream);
    CHECK(listed.listing->files == 2 && listed.note.empty());
    CHECK(stream->requested < 256 * 1024);   // the packed 4 MiB is skipped
}
EVE_TEST(packed_7z_lists_a_hundred_thousand_entries_in_time) {
    auto doc = openEnglish(".7z", huge());
    const Stopwatch watch{};
    const auto properties = take(doc.handler->read_properties(doc));
    const auto page = take(doc.handler->render_preview_page(doc, 400, 50000));
    CHECK(watch.ms() < 8000);
    const auto note = std::static_pointer_cast<const archive::Listing>(doc.cache)->note;
    if (note.empty()) {
        CHECK(properties.files == 100000 && properties.folders == 1000 && properties.bytes == 0);
        CHECK(page.total == 101000);
    } else {
        CHECK(note == noteSlow && properties.files > 0 && properties.files < 100000);
    }
    CHECK(page.visible > 0);
}
EVE_TEST(packed_7z_reader_honours_its_time_budget) {
    const auto archive = openSeven(huge(), 200000, 1);
    CHECK(archive.timedOut() && archive.entries().size() < 100000 && !archive.damaged());
}
EVE_TEST(packed_7z_survives_fuzzing) {
    for (const Bytes sample : {blob(sevenSolid), blob(sevenPlain), blob(sevenNoSolid), blob(sevenData), blob(sevenHeader),
                               blob(sevenPpmd), blob(comicSeven)})
        fuzz(".7z", duplicate(sample));
    fuzz(".7z", sevenArchive(sevenEmptyEntries({{.name = "a", .directory = true}, {.name = "a/b.txt"}, {.name = "c"}})));
}
