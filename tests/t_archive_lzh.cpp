#include "t_archive_fixtures.h"

// LZH/LHA listings: header levels 0-3, directories, Shift-JIS names, symbolic links, header checksums and CRCs,
// cut or hostile headers, and the method-signature probe.
namespace {
using namespace tests;
using namespace tests::fx;

// docs/a.txt (level 0), docs/b.txt (level 1), src/c.txt (level 2), each with 20 original bytes, and an empty folder.
Buffer sampleLzh() {
    return lzhArchive({lzhEntry({.name = "a.txt", .dir = "docs", .level = 0}),
                       lzhEntry({.name = "b.txt", .dir = "docs", .level = 1}),
                       lzhEntry({.name = "c.txt", .dir = "src", .level = 2}),
                       lzhEntry({.name = "empty", .level = 0, .directory = true})});
}
const Paths kSampleTree{L"docs/", L"docs/a.txt", L"docs/b.txt", L"src/", L"src/c.txt", L"empty/"};

// Level 3: 32-bit extended-header sizes; `dir` already uses 0xFF as its separator.
Buffer level3(const std::string& name, const std::string& dir = {}) {
    std::vector<Extra> extras{{0x00, std::string(2, '\0')}, {0x01, name}};
    if (!dir.empty()) extras.push_back({0x02, dir + '\xff'});
    Buffer chained;
    for (size_t i = 0; i < extras.size(); ++i) {
        chained.push_back(static_cast<std::byte>(extras[i].type));
        pushText(chained, extras[i].data);
        push(chained, i + 1 < extras.size() ? 5 + extras[i + 1].data.size() : 0, 4);
    }
    Buffer out;
    push(out, 4, 2);   // word size
    pushText(out, "-lh5-");
    push(out, 10);
    push(out, 20);
    push(out, 0x65920000);
    out.push_back(std::byte{0x20});
    out.push_back(std::byte{3});
    push(out, 0, 2);
    out.push_back(std::byte{'U'});
    push(out, 32 + chained.size());
    push(out, 5 + extras[0].data.size());
    pushData(out, chained);
    put(out, 33, arc::lzhCrc16(out), 2);   // CRC of the header with its own field zeroed
    out.resize(out.size() + 10, std::byte{0x55});
    return out;
}

// Level 0 and 1 headers start with [size][checksum]: seal them again after a field was patched.
void reseal(Buffer& entry, size_t at = 0) {
    unsigned sum = 0;
    for (size_t i = at + 2; i < at + 2 + std::to_integer<size_t>(entry[at]); ++i) sum += std::to_integer<unsigned>(entry[i]);
    entry[at + 1] = static_cast<std::byte>(sum & 255);
}
}

EVE_TEST(archive_lzh_levels_0_1_2_and_directories_through_the_handler) {
    const auto data = sampleLzh();
    const auto listing = list(arc::listLzh, data);
    CHECK(listing.format == L"LZH" && listing.note.empty());
    CHECK(paths(listing) == kSampleTree);
    CHECK(listing.files == 3 && listing.folders == 3 && listing.bytes == 60);

    for (const char* ext : {".lzh", ".lha"}) {
        auto doc = openEnglish(ext, data);
        CHECK(doc.handler == &archiveList());
        const auto properties = take(doc.handler->read_properties(doc));
        CHECK(properties.files == 3 && properties.folders == 3 && properties.bytes == 60);
        CHECK(properties.comment == L"3 files | 3 folders | 60 B");
        CHECK(hasDetail(properties, L"Format", L"LZH"));
        const auto page = pageOf(doc, 320);
        validate(page.bitmap, 320);
        CHECK(page.total == 0 && page.visible == 6 && shows(page.bitmap, kFileGlyph) && colors(page.bitmap) >= 6);
        (void)check(ext, data);
    }

    // Level 3, and directory entries in every level.
    const auto levels = lzhArchive({level3("three.txt", "lvl3"),
                                    lzhEntry({.name = "d0", .level = 0, .directory = true}),
                                    lzhEntry({.name = "d1", .dir = "up", .level = 1, .directory = true}),
                                    lzhEntry({.name = "d2", .dir = "up", .level = 2, .directory = true})});
    CHECK((paths(list(arc::listLzh, levels)) ==
           Paths{L"lvl3/", L"lvl3/three.txt", L"d0/", L"up/", L"up/d1/", L"up/d2/"}));

    // Extended headers longer than the first read window (1 KiB) in levels 1 and 2.
    const std::string deep(1500, 'd');
    for (const unsigned level : {1u, 2u}) {
        const auto listed = list(arc::listLzh, lzhArchive({lzhEntry({.name = "x.txt", .dir = deep, .level = level})}));
        CHECK((paths(listed) == Paths{std::wstring(1500, L'd') + L"/", std::wstring(1500, L'd') + L"/x.txt"}));
    }
}

EVE_TEST(archive_lzh_names_codepages_links_and_unix_modes) {
    // Shift-JIS (code page 932): a double-byte character whose trail byte is '\' must not split the path.
    const auto kana = list(arc::listLzh, lzhArchive({lzhEntry({.name = "\x83\x65\x83\x58\x83\x67.txt"})}));
    CHECK(paths(kana) == Paths{L"\u30c6\u30b9\u30c8.txt"});
    const auto backslash = list(arc::listLzh, lzhArchive({lzhEntry({.name = "\x83\x5c.txt", .dir = "docs"})}));
    CHECK((paths(backslash) == Paths{L"docs/", L"docs/\u30bd.txt"}));
    // ... nor does a name that ends with such a character look like a folder.
    const auto ends = list(arc::listLzh, lzhArchive({lzhEntry({.name = "\x83\x65\x83\x5c"})}));
    CHECK(paths(ends) == Paths{L"\u30c6\u30bd"} && ends.files == 1 && ends.folders == 0);
    const auto folder = list(arc::listLzh, lzhArchive({lzhEntry({.name = "a.txt", .dir = "\x83\x65", .level = 1})}));
    CHECK((paths(folder) == Paths{L"\u30c6/", L"\u30c6/a.txt"}));
    // Modern archivers store UTF-8.
    CHECK(paths(list(arc::listLzh, lzhArchive({lzhEntry({.name = "caf\xc3\xa9.txt"})}))) == Paths{L"caf\u00e9.txt"});
    // Amiga archivers add a comment after a NUL.
    CHECK(paths(list(arc::listLzh, lzhArchive({lzhEntry({.name = std::string("file.txt\0a comment", 18)})}))) ==
          Paths{L"file.txt"});

    // Symbolic links are "name|target" with mode 0120000: a file of size 0, never a folder.
    const auto link = list(arc::listLzh, lzhArchive({lzhEntry({.name = "link|../target/", .level = 1, .mode = 0xa1ff})}));
    CHECK(paths(link) == Paths{L"link"} && link.files == 1 && link.bytes == 0);
    // Unix modes mark folders (0040000) and files (0100000) in level 0 ('U' extension) and level 1/2 (0x50).
    for (const unsigned level : {0u, 1u, 2u}) {
        const auto modes = list(arc::listLzh, lzhArchive({lzhEntry({.name = "dir", .level = level, .mode = 0x41ed}),
                                                          lzhEntry({.name = "file", .level = level, .mode = 0x81a4})}));
        CHECK((paths(modes) == Paths{L"dir/", L"file"}) && modes.files == 1 && modes.bytes == 20);
    }
    // A trailing separator also makes a folder.
    CHECK((paths(list(arc::listLzh, lzhArchive({lzhEntry({.name = "dir/"})}))) == Paths{L"dir/"}));
    CHECK(arc::lzhCrc16(bytes("123456789")) == 0xbb3d);
}

EVE_TEST(archive_lzh_damaged_headers_and_cut_data) {
    const auto damaged = L"Partial listing: damaged or truncated"sv;
    const auto first = lzhEntry({.name = "one.txt", .dir = "d"});
    const auto second = lzhEntry({.name = "two.txt", .dir = "d", .level = 1});
    const Paths onlyFirst{L"d/", L"d/one.txt"};

    // A wrong header checksum: the entries before it stay, and with nothing before it there is no archive.
    auto badSum = lzhArchive({first, second});
    badSum[first.size() + 1] ^= std::byte{0x5a};
    const auto partial = list(arc::listLzh, badSum);
    CHECK(paths(partial) == onlyFirst && noted(partial, damaged));
    auto firstBad = lzhArchive({first});
    firstBad[1] ^= std::byte{0x5a};
    CHECK(failure(tryList(arc::listLzh, firstBad)) == "Invalid or unsupported LZH archive");

    // Level 2 carries a CRC-16 of the whole header.
    const auto crcEntry = lzhEntry({.name = "x.txt", .level = 2});
    auto badCrc = crcEntry;
    badCrc[32] ^= std::byte{1};
    CHECK(failure(tryList(arc::listLzh, badCrc)) == "Invalid or unsupported LZH archive");
    CHECK(noted(list(arc::listLzh, lzhArchive({first, badCrc})), damaged));
    auto badLevel3 = level3("three.txt");
    badLevel3[40] ^= std::byte{1};
    CHECK(failure(tryList(arc::listLzh, badLevel3)) == "Invalid or unsupported LZH archive");

    // Data cut off: the entry is listed, the note says the archive is incomplete.
    const auto big = lzhEntry({.name = "big.bin", .dir = "d", .packed = 1000});
    const auto cutData = list(arc::listLzh, Buffer(big.begin(), big.end() - 900));
    CHECK((paths(cutData) == Paths{L"d/", L"d/big.bin"}) && noted(cutData, damaged));
    // ... a header cut in half likewise.
    const auto cutHeader = lzhArchive({first, second}, false);
    const auto half = list(arc::listLzh, Buffer(cutHeader.begin(), cutHeader.begin() + static_cast<ptrdiff_t>(first.size() + 10)));
    CHECK(paths(half) == onlyFirst && noted(half, damaged));
    // A packed size of 4 GiB - 1 is never allocated nor followed.
    auto huge = lzhEntry({.name = "huge.bin", .packed = 0});
    put(huge, 7, 0xffffffff);
    reseal(huge);
    const auto overshoot = list(arc::listLzh, huge);
    CHECK(paths(overshoot) == Paths{L"huge.bin"} && noted(overshoot, damaged));
    // A level-2 header claiming more bytes than the file holds, or fewer than its own fixed part.
    for (const uint64_t total : {uint64_t{65535}, uint64_t{10}, uint64_t{0}}) {
        auto wrong = crcEntry;
        put(wrong, 0, total, 2);
        CHECK(failure(tryList(arc::listLzh, wrong)) == "Invalid or unsupported LZH archive");
    }

    // A missing terminator is fine; bytes after the terminator are not read.
    CHECK(list(arc::listLzh, lzhArchive({first}, false)).note.empty());
    auto trailing = lzhArchive({first});
    pushText(trailing, "trailing junk that is not an entry");
    const auto clean = list(arc::listLzh, trailing);
    CHECK(paths(clean) == onlyFirst && clean.note.empty());
}

EVE_TEST(archive_lzh_probe_methods_and_sfx_stubs) {
    for (const char* method : {"-lh0-", "-lh1-", "-lh4-", "-lh5-", "-lh6-", "-lh7-", "-lzs-", "-lz5-", "-pm0-", "-pm2-"}) {
        const auto one = lzhArchive({lzhEntry({.name = "x.bin", .method = method})});
        CHECK(arc::looksLikeLzh(one) && paths(list(arc::listLzh, one)) == Paths{L"x.bin"} && tryOpen(".lzh", one));
    }
    const auto good = lzhArchive({lzhEntry({.name = "x.bin"})});
    auto unknownFamily = good;
    unknownFamily[3] = unknownFamily[4] = std::byte{'x'};
    auto unterminated = good;
    unterminated[6] = std::byte{'x'};
    auto level4 = good;
    level4[20] = std::byte{4};
    Buffer stub = buffer("MZ");   // a self-extracting stub in front of the archive is not followed
    stub.resize(300);
    pushData(stub, good);
    const Buffer tiny(good.begin(), good.begin() + 21);
    const std::vector<const Buffer*> wrong{&unknownFamily, &unterminated, &level4, &stub, &tiny};
    for (const auto* bad : wrong) CHECK(!arc::looksLikeLzh(*bad) && !tryOpen(".lzh", *bad) && !tryOpen(".lha", *bad));
    CHECK(!tryOpen(".lzh", solidPng(8, 8, 0x336699)));
}

EVE_TEST(archive_lzh_ten_thousand_entries_and_entry_cap) {
    std::vector<Buffer> entries;
    for (unsigned i = 0; i < 10000; ++i)
        entries.push_back(lzhEntry({.name = std::format("file{:05}.txt", i), .dir = std::format("d{:02}", i % 50)}));
    const auto data = lzhArchive(entries);
    const auto started = now();
    const auto all = list(arc::listLzh, data);
    CHECK(now() - started < 60s);
    CHECK(all.files == 10000 && all.folders == 50 && all.bytes == 10000 * 20 && all.note.empty());

    const auto capped = list(arc::listLzh, data, Limits{.entries = 1000});
    CHECK(capped.files == 1000 && noted(capped, L"Partial listing: too many entries"));
}
