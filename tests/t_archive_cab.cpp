#include "t_archive_fixtures.h"

// Microsoft Cabinet listings: folder tree from the CFFILE table, compression named from the CFFOLDER table, multi-cabinet
// sets, reserve fields, UTF-8 and legacy names, and damaged or hostile headers.
namespace {
using namespace tests;
using namespace tests::fx;

// docs\readme.txt (5 bytes), docs\img\a.png (1000) in folder 0 and src\main.cpp (531) in folder 1.
Buffer sampleCab(const Cab& options = {}) {
    return cabinet({{"docs\\readme.txt", 5, 0}, {"docs\\img\\a.png", 1000, 0}, {"src\\main.cpp", 531, 1}}, options);
}
const Paths kSampleTree{L"docs/", L"docs/readme.txt", L"docs/img/", L"docs/img/a.png", L"src/", L"src/main.cpp"};

// Offset of the CFFILE table (CFHEADER.coffFiles).
size_t fileTable(const Buffer& data) { return arc::View(data).le32(16); }
}

EVE_TEST(archive_cab_folders_and_files_through_the_handler) {
    const auto data = sampleCab();
    const auto listing = list(arc::listCab, data);
    CHECK(listing.format == L"CAB (stored)" && listing.note.empty());
    CHECK(paths(listing) == kSampleTree);
    CHECK(listing.files == 3 && listing.folders == 3 && listing.bytes == 5 + 1000 + 531);

    auto doc = openEnglish(".cab", data);
    CHECK(doc.handler == &archiveList());
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.files == 3 && properties.folders == 3 && properties.bytes == 1536);
    CHECK(properties.comment == L"3 files | 3 folders | 1.5 KiB");
    CHECK(hasDetail(properties, L"Format", L"CAB (stored)"));
    const auto page = pageOf(doc, 320);
    validate(page.bitmap, 320);
    CHECK(page.total == 0 && page.visible == 6 && shows(page.bitmap, kFileGlyph) && colors(page.bitmap) >= 6);
    const auto narrow = pageOf(doc, 96);
    CHECK(narrow.total == 6 && narrow.visible < 6);
    validate(take(doc.handler->render_thumbnail(doc, 128)), 128);
    (void)check(".cab", data);

    auto french = openFrench(".cab", data);
    CHECK(take(french.handler->read_properties(french)).comment == L"3 fichiers | 3 dossiers | 1,5 Kio");
}

EVE_TEST(archive_cab_compression_named_from_the_folder_table) {
    const std::vector<std::pair<std::vector<unsigned>, std::wstring_view>> cases{
        {{0, 0}, L"CAB (stored)"},
        {{1, 1}, L"CAB (MSZIP)"},
        {{0x1503, 0x1503}, L"CAB (LZX)"},   // the window size lives in the high byte
        {{0x1722, 0x1722}, L"CAB (Quantum)"},
        {{0, 1}, L"CAB"},                   // mixed folders: no single name
        {{7, 7}, L"CAB"},                   // unknown method
    };
    for (const auto& [methods, expected] : cases) {
        Cab options;
        options.methods = methods;
        const auto listing = list(arc::listCab, sampleCab(options));
        CHECK(listing.format == expected && paths(listing) == kSampleTree);
    }
    Cab none;
    none.folders = 0;   // a cabinet without folders still lists its files
    CHECK(list(arc::listCab, sampleCab(none)).format == L"CAB");
}

EVE_TEST(archive_cab_names_utf8_legacy_separators_and_controls) {
    // _A_NAME_IS_UTF (0x80) names are UTF-8; the others use the system code page, and UTF-8 is recognised anyway.
    const auto utf8 = list(arc::listCab, cabinet({{"dossier\\r\xc3\xa9sum\xc3\xa9.txt", 42, 0, 0xa0}}));
    CHECK((paths(utf8) == Paths{L"dossier/", L"dossier/r\u00e9sum\u00e9.txt"}));
    const auto plainUtf8 = list(arc::listCab, cabinet({{"dossier\\r\xc3\xa9sum\xc3\xa9.txt", 42, 0}}));
    CHECK(paths(plainUtf8) == paths(utf8));
    const auto legacy = list(arc::listCab, cabinet({{"caf\xe9.txt", 1, 0}}));
    CHECK(legacy.files == 1);
    if (GetACP() == 1252) CHECK(paths(legacy) == Paths{L"caf\u00e9.txt"});

    // A trailing separator is a folder entry; '/', a leading separator and doubled ones are tolerated.
    const auto odd = list(arc::listCab, cabinet({{"empty\\", 0, 0},
                                                 {"\\lead\\file.txt", 3, 0},
                                                 {"a//b\\\\c.txt", 4, 0},
                                                 {"x/y/z.txt", 5, 0},
                                                 {"bad\x01name.txt", 6, 0}}));
    CHECK((paths(odd) == Paths{L"empty/", L"lead/", L"lead/file.txt", L"a/", L"a/b/", L"a/b/c.txt", L"x/", L"x/y/",
                               L"x/y/z.txt", L"bad?name.txt"}));
    CHECK(odd.files == 4 && odd.folders == 6 && odd.bytes == 3 + 4 + 5 + 6);

    // The folder index is not needed for a listing: continued files and bogus indexes list like any other.
    const auto continued = list(arc::listCab, cabinet({{"first.bin", 10, 0xfffd}, {"last.bin", 20, 0xfffe},
                                                       {"both.bin", 30, 0xffff}, {"odd.bin", 40, 99}}));
    CHECK((paths(continued) == Paths{L"first.bin", L"last.bin", L"both.bin", L"odd.bin"}) && continued.bytes == 100);
}

EVE_TEST(archive_cab_multi_cabinet_sets_and_reserve_fields) {
    Cab middle;
    middle.flags = 3;
    middle.previous = "set1.cab";
    middle.previousDisk = "Disk 1";
    middle.next = "set3.cab";
    middle.nextDisk = "Disk 3";
    middle.index = 1;
    const auto both = list(arc::listCab, sampleCab(middle));
    CHECK(paths(both) == kSampleTree && both.note == L"Multi-cabinet set: part 2");

    Cab last;
    last.flags = 1;
    last.previous = "set2.cab";
    last.previousDisk = "Disk 2";
    last.index = 2;
    CHECK(list(arc::listCab, sampleCab(last)).note == L"Multi-cabinet set: part 3");
    Cab first;
    first.flags = 2;
    first.next = "set2.cab";
    first.nextDisk = "Disk 2";
    CHECK(list(arc::listCab, sampleCab(first)).note == L"Multi-cabinet set: part 1");

    auto doc = openFrench(".cab", sampleCab(middle));
    CHECK(hasDetail(take(doc.handler->read_properties(doc)), L"Remarque", L"Jeu de cabinets multiples : partie 2"));

    // Per-cabinet, per-folder and per-data-block reserve areas shift the tables but change nothing else.
    Cab reserved;
    reserved.flags = 4;
    reserved.headerReserve = 20;
    reserved.folderReserve = 8;
    reserved.dataReserve = 4;
    CHECK(paths(list(arc::listCab, sampleCab(reserved))) == kSampleTree);
    reserved.flags = 7;
    reserved.previous = "before.cab";
    reserved.previousDisk = "A";
    reserved.next = "after.cab";
    reserved.nextDisk = "B";
    reserved.methods = {1, 1};
    const auto everything = list(arc::listCab, sampleCab(reserved));
    CHECK(paths(everything) == kSampleTree && everything.format == L"CAB (MSZIP)" && everything.note == L"Multi-cabinet set: part 1");
}

EVE_TEST(archive_cab_damaged_and_hostile_headers) {
    const auto damaged = L"Partial listing: damaged or truncated"sv;

    // The header promises more than the file holds.
    Cab oversized;
    oversized.cabinetSize = 100000;
    const auto cut = list(arc::listCab, sampleCab(oversized));
    CHECK(cut.files == 3 && noted(cut, damaged));

    // A file table cut inside the second entry keeps the first one.
    const auto whole = sampleCab();
    const size_t table = fileTable(whole);
    const auto firstEntry = 16 + std::string_view("docs\\readme.txt").size() + 1;
    const Buffer halfway(whole.begin(), whole.begin() + static_cast<ptrdiff_t>(table + firstEntry + 5));
    const auto partial = list(arc::listCab, halfway);
    CHECK((paths(partial) == Paths{L"docs/", L"docs/readme.txt"}) && noted(partial, damaged));
    // ... and one cut inside the first entry has nothing to show.
    CHECK(failure(tryList(arc::listCab, Buffer(whole.begin(), whole.begin() + static_cast<ptrdiff_t>(table + 10)))) ==
          "Invalid or unsupported cabinet file");

    // More files declared than stored: the bytes after the table are not file entries.
    Cab phantom;
    phantom.declaredFiles = 65535;
    const auto declared = list(arc::listCab, sampleCab(phantom));
    CHECK(declared.files == 3 && noted(declared, damaged));
    Cab fewer;
    fewer.declaredFiles = 2;
    const auto two = list(arc::listCab, sampleCab(fewer));
    CHECK(two.files == 2 && two.note.empty());

    // No files at all is reported as such; a wild CFFILE offset is not followed.
    CHECK(failure(tryList(arc::listCab, cabinet({}))) == "Empty archive");
    for (const uint32_t wild : {0u, 10u, 35u, 36u, 40u, 51u, 0xffffffffu, static_cast<uint32_t>(whole.size()), 0x7fffffffu}) {
        auto patched = whole;
        put(patched, 16, wild);
        CHECK(failure(tryList(arc::listCab, patched)) == "Invalid or unsupported cabinet file");
    }
    // Names of the previous/next cabinet are bounded too.
    Cab unterminated;
    unterminated.flags = 1;
    unterminated.previous = std::string(300, 'p');
    CHECK(failure(tryList(arc::listCab, sampleCab(unterminated))) == "Invalid or unsupported cabinet file");

    // A name longer than any real cabinet allows ends the walk there.
    const auto longName = list(arc::listCab, cabinet({{"ok.txt", 1, 0}, {std::string(300, 'n'), 2, 0}, {"never.txt", 3, 0}}));
    CHECK(paths(longName) == Paths{L"ok.txt"} && noted(longName, damaged));

    // Entry cap.
    const auto capped = list(arc::listCab, sampleCab(), Limits{.entries = 2});
    CHECK(capped.files == 2 && noted(capped, L"Partial listing: too many entries"));
}

EVE_TEST(archive_cab_probe_and_thirty_thousand_files) {
    const auto data = sampleCab();
    CHECK(arc::looksLikeCab(data) && tryOpen(".cab", data));
    auto version = data;
    version[25] = std::byte{2};   // major version 2: not a cabinet this reader knows
    auto magic = data;
    magic[0] = std::byte{'X'};
    const Buffer tiny(data.begin(), data.begin() + 35);
    Buffer stub = buffer("MZ");   // a self-extracting stub in front of the cabinet
    stub.resize(512);
    pushData(stub, data);
    const std::vector<const Buffer*> wrong{&version, &magic, &tiny, &stub};
    for (const auto* bad : wrong) CHECK(!arc::looksLikeCab(*bad) && !tryOpen(".cab", *bad));

    std::vector<CabFile> many;
    for (unsigned i = 0; i < 30000; ++i) many.push_back({std::format("d{:02}\\f{:05}.txt", i % 100, i), 10, 0});
    Cab single;
    single.folders = 1;
    const auto big = cabinet(many, single);
    const auto started = now();
    const auto listing = list(arc::listCab, big);
    CHECK(now() - started < 60s);
    CHECK(listing.files == 30000 && listing.folders == 100 && listing.bytes == 300000 && listing.note.empty());
}
