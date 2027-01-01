#include "t_archive_disc.h"

// ISO 9660 and UDF listings from hand-built images: primary, Joliet and Rock Ridge names, multi-extent files, loops,
// depth, cut images and raw sectors; UDF allocation descriptors, entry types, revisions, the metadata partition and the
// ISO bridge.
namespace {
using namespace tests;
using namespace tests::fx;

const Paths kIsoTree{L"README.TXT", L"DOCS/", L"DOCS/GUIDE.TXT", L"DOCS/IMG/", L"DOCS/IMG/LOGO.PNG", L"SRC/", L"SRC/MAIN.C"};
const Paths kLongTree{L"Read Me.txt", L"docs/", L"docs/guide.txt", L"docs/img/", L"docs/img/logo.png", L"src/", L"src/main.c"};
const Paths kUdfTree{L"README.TXT", L"docs/", L"docs/guide.txt", L"docs/img/", L"docs/img/logo.png", L"src/", L"src/main.c"};
constexpr uint64_t kSampleBytes = 1536 + 100 + 2048 + 531;
constexpr std::wstring_view kDamaged = L"Partial listing: damaged or truncated";
constexpr std::wstring_view kTooMany = L"Partial listing: too many entries";
constexpr std::wstring_view kIsoLabel = L"Disc volume label: TESTDISC";

// A chain of `levels` folders L00/L01/... ending in one file.
IsoItem nested(unsigned levels) {
    IsoItem branch{.name = "F.TXT;1", .size = 1};
    for (unsigned i = levels; i-- > 0;) {
        IsoItem folder{.name = std::format("L{:02}", i), .directory = true};
        folder.kids.push_back(std::move(branch));
        branch = std::move(folder);
    }
    IsoItem root{.directory = true};
    root.kids.push_back(std::move(branch));
    return root;
}
Buffer cut(const Buffer& image, size_t bytes) {
    return Buffer(image.begin(), image.begin() + static_cast<ptrdiff_t>(std::min(bytes, image.size())));
}

// Rock Ridge moved DEEP/MOVED into the root folder `parking`, leaving a link (CL) behind; `stray` adds a file that
// really lives in the parking folder.
IsoItem relocation(std::string parking, bool stray = false) {
    IsoItem parked{.name = "RR_MOVED", .rockRidge = std::move(parking), .directory = true,
                   .kids = {{.name = "MOVED", .rockRidge = "moved", .directory = true, .relocated = true,
                             .kids = {{.name = "FILE.TXT;1", .rockRidge = "file.txt", .size = 7}}}}};
    if (stray) parked.kids.push_back({.name = "STRAY.TXT;1", .rockRidge = "stray.txt", .size = 3});
    return {.directory = true,
            .kids = {{.name = "DEEP", .rockRidge = "deep", .directory = true,
                      .kids = {{.name = "MOVED", .rockRidge = "moved", .childLink = "RR_MOVED/MOVED"},
                               {.name = "NEAR.TXT;1", .rockRidge = "near.txt", .size = 5}}},
                     std::move(parked)}};
}
}

EVE_TEST(archive_iso_primary_volume_through_the_handler) {
    const auto volume = isoImage(sampleIso());
    const auto listing = list(arc::listDisc, volume.image);
    CHECK(listing.format == L"ISO 9660" && listing.note == kIsoLabel);
    CHECK(paths(listing) == kIsoTree);
    CHECK(listing.files == 4 && listing.folders == 3 && listing.bytes == kSampleBytes);

    auto doc = openEnglish(".iso", volume.image);
    CHECK(doc.handler == &archiveList());
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.files == 4 && properties.folders == 3 && properties.bytes == kSampleBytes);
    CHECK(properties.comment == L"4 files | 3 folders | 4.1 KiB");
    CHECK(hasDetail(properties, L"Format", L"ISO 9660"));
    CHECK(hasDetail(properties, L"Note", kIsoLabel));
    const auto page = pageOf(doc, 320);
    validate(page.bitmap, 320);
    CHECK(page.total == 0 && page.visible == 7 && shows(page.bitmap, kFileGlyph) && colors(page.bitmap) >= 6);
    (void)check(".iso", volume.image);

    auto french = openFrench(".iso", volume.image);
    const auto fr = take(french.handler->read_properties(french));
    CHECK(fr.comment == L"4 fichiers | 3 dossiers | 4,1 Kio");
    CHECK(hasDetail(fr, L"Remarque", L"Nom du volume du disque: TESTDISC"));

    // Labels are padded with spaces on the disc; an empty label leaves no note.
    CHECK(list(arc::listDisc, isoImage(sampleIso(), {.label = "My Disc"}).image).note == L"Disc volume label: My Disc");
    CHECK(list(arc::listDisc, isoImage(sampleIso(), {.label = ""}).image).note.empty());
}

EVE_TEST(archive_iso_joliet_rock_ridge_and_level_1_names) {
    const auto joliet = list(arc::listDisc, isoImage(sampleIso(), {.joliet = true}).image);
    CHECK(joliet.format == L"ISO 9660 + Joliet" && joliet.note == kIsoLabel);
    CHECK(paths(joliet) == kLongTree && joliet.bytes == kSampleBytes);

    const auto rock = list(arc::listDisc, isoImage(sampleIso(), {.rockRidge = true}).image);
    CHECK(rock.format == L"ISO 9660 + Rock Ridge" && paths(rock) == kLongTree && rock.bytes == kSampleBytes);

    // Joliet is preferred to Rock Ridge when a disc has both.
    const auto both = list(arc::listDisc, isoImage(sampleIso(), {.joliet = true, .rockRidge = true}).image);
    CHECK(both.format == L"ISO 9660 + Joliet" && paths(both) == kLongTree);

    // Level 1 names: the ";1" version and a lone trailing dot are not part of a name; other semicolons stay.
    const IsoItem odd{.directory = true,
                      .kids = {{.name = "NOEXT.;1", .size = 1},
                               {.name = "DATA.BIN;32767", .size = 2},
                               {.name = "A;B.TXT;1", .size = 4},
                               {.name = "KEEP.TXT;X", .size = 8},
                               {.name = "CAF\xc9.TXT;1", .size = 16}}};
    const auto names = list(arc::listDisc, isoImage(odd).image);
    CHECK((paths(names) == Paths{L"NOEXT", L"DATA.BIN", L"A;B.TXT", L"KEEP.TXT;X", L"CAF\u00c9.TXT"}));
    CHECK(names.files == 5 && names.bytes == 31);
}

EVE_TEST(archive_iso_rock_ridge_relocated_folders_appear_at_their_links) {
    // The moved folder is listed where its link is; the parking folder, which only holds RE entries, is not shown.
    const Paths moved{L"deep/", L"deep/moved/", L"deep/moved/file.txt", L"deep/near.txt"};
    for (const char* parking : {"rr_moved", ".rr_moved", "RR_MOVED"})
        given(parking, [&] {
            const auto listing = list(arc::listDisc, isoImage(relocation(parking), {.rockRidge = true}).image);
            CHECK(listing.format == L"ISO 9660 + Rock Ridge" && paths(listing) == moved);
            CHECK(listing.files == 2 && listing.folders == 2 && listing.bytes == 12);
        });

    // Whatever else is stored in the parking folder keeps it visible.
    const auto stray = list(arc::listDisc, isoImage(relocation("rr_moved", true), {.rockRidge = true}).image);
    CHECK((paths(stray) == Paths{L"deep/", L"deep/moved/", L"deep/moved/file.txt", L"deep/near.txt", L"rr_moved/",
                                 L"rr_moved/stray.txt"}));

    // Only an alternate name marks the folder as a Rock Ridge one: on a plain disc it is an ordinary folder.
    const auto plain = list(arc::listDisc, isoImage(relocation("rr_moved")).image);
    CHECK(plain.format == L"ISO 9660" && paths(plain).contains(L"RR_MOVED/") && plain.folders == 3);
}

EVE_TEST(archive_iso_multi_extent_files_loops_depth_cut_and_raw_images) {
    // A 3 GB file recorded in three extents is one entry.
    const IsoItem huge{.directory = true,
                       .kids = {{.name = "SMALL.TXT;1", .size = 10},
                                {.name = "HUGE.BIN;1", .size = 3000000000u, .parts = 3},
                                {.name = "LAST.TXT;1", .size = 20}}};
    const auto parts = list(arc::listDisc, isoImage(huge).image);
    CHECK((paths(parts) == Paths{L"SMALL.TXT", L"HUGE.BIN", L"LAST.TXT"}) && parts.files == 3);
    CHECK(parts.bytes == 3000000030ull);

    // A folder whose record points back at an ancestor, or at itself, is listed once and not entered again.
    auto looped = sampleIso();
    looped.kids[1].kids.push_back({.name = "UP", .directory = true, .linkTo = ""});
    looped.kids[1].kids[1].kids.push_back({.name = "SELF", .directory = true, .linkTo = "DOCS/IMG"});
    const auto cyclic = list(arc::listDisc, isoImage(looped).image);
    const auto cyclicPaths = paths(cyclic);
    CHECK(cyclic.note == kIsoLabel && cyclic.files == 4 && cyclic.folders == 5);
    CHECK(cyclicPaths.contains(L"DOCS/UP/") && cyclicPaths.contains(L"DOCS/IMG/SELF/"));
    CHECK(!cyclicPaths.contains(L"DOCS/UP/DOCS/") && !cyclicPaths.contains(L"DOCS/IMG/SELF/LOGO.PNG"));

    // Nesting stops at 32 levels and says so.
    const auto shallow = list(arc::listDisc, isoImage(nested(20)).image);
    CHECK(shallow.folders == 20 && shallow.files == 1 && shallow.note == kIsoLabel);
    const auto deep = list(arc::listDisc, isoImage(nested(40)).image);
    CHECK(deep.folders == 32 && deep.files == 0 && noted(deep, kDamaged));

    // An image cut inside the folder area lists what it still holds.
    const auto volume = isoImage(sampleIso());
    const auto partial = list(arc::listDisc, cut(volume.image, volume.extents.at("DOCS") * kSector));
    CHECK((paths(partial) == Paths{L"README.TXT", L"DOCS/", L"SRC/"}) && noted(partial, kDamaged));
    // ... and one without its folders holds nothing.
    CHECK(failure(tryList(arc::listDisc, cut(volume.image, 17 * kSector))) == "Invalid or unsupported disc image");

    // Raw 2352-byte sectors (MODE 1) hold the same tree.
    for (const bool joliet : {false, true})
        given(joliet ? "raw Joliet" : "raw primary", [&] {
            const auto raw = isoImage(sampleIso(), {.joliet = joliet, .raw = true});
            CHECK(raw.image.size() % 2352 == 0);
            const auto listing = list(arc::listDisc, raw.image);
            CHECK(paths(listing) == (joliet ? kLongTree : kIsoTree) && listing.bytes == kSampleBytes);
            (void)check(".iso", raw.image);
        });
    CHECK(list(arc::listDisc, isoImage(sampleIso(), {.padding = 300}).image).files == 4);
}

EVE_TEST(archive_iso_rejects_foreign_empty_and_unsupported_images) {
    const auto png = solidPng(16, 16, 0x336699);
    const Buffer zeros(200 * kSector);
    CHECK(failure(tryList(arc::listDisc, zeros)) == "Invalid or unsupported disc image");
    CHECK(failure(tryList(arc::listDisc, png)) == "Invalid or unsupported disc image");
    CHECK(!tryOpen(".iso", zeros) && !tryOpen(".iso", png) && !tryOpen(".iso", buffer("CD001")));

    // A volume whose root folder is empty.
    CHECK(failure(tryList(arc::listDisc, isoImage({.directory = true}).image)) == "Empty archive");
    // Logical blocks of 512 bytes are not supported.
    auto blocks = isoImage(sampleIso()).image;
    put(blocks, 16 * kSector + 128, 512, 2);
    CHECK(failure(tryList(arc::listDisc, blocks)) == "Invalid or unsupported disc image");
    // A root folder that starts beyond the image.
    auto reaching = isoImage(sampleIso()).image;
    put(reaching, 16 * kSector + 158, 0x7fffffff, 4);
    CHECK(failure(tryList(arc::listDisc, reaching)) == "Invalid or unsupported disc image");
    // The first 20 sectors of a disc: the probe accepts the volume descriptors, the listing finds no folder.
    const auto prefix = cut(isoImage(sampleIso()).image, 20 * kSector);
    auto doc = openEnglish(".iso", prefix);
    CHECK(!doc.handler->read_properties(doc));
}

EVE_TEST(archive_iso_fifty_thousand_entries_and_entry_cap) {
    IsoItem root{.directory = true};
    for (unsigned i = 0; i < 50000; ++i) root.kids.push_back({.name = std::format("F{:06}.TXT;1", i), .size = 1});
    const auto volume = isoImage(root);
    CHECK(volume.image.size() < 32 * MiB);

    const auto started = now();
    const auto all = list(arc::listDisc, volume.image);
    CHECK(now() - started < 60s);
    CHECK(all.files == 50000 && all.folders == 0 && all.bytes == 50000 && all.note == kIsoLabel);

    const auto capped = list(arc::listDisc, volume.image, Limits{.entries = 1000});
    CHECK(capped.files == 1000 && noted(capped, kTooMany));
}

EVE_TEST(archive_udf_volume_through_the_handler) {
    const auto volume = udfImage(sampleUdf());
    const auto listing = list(arc::listDisc, volume.image);
    CHECK(listing.format == L"UDF 2.01" && listing.note == L"Disc volume label: UDFDISC");
    CHECK(paths(listing) == kUdfTree);
    CHECK(listing.files == 4 && listing.folders == 3 && listing.bytes == kSampleBytes);

    auto doc = openEnglish(".iso", volume.image);
    CHECK(doc.handler == &archiveList());
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.files == 4 && properties.folders == 3 && properties.bytes == kSampleBytes);
    CHECK(hasDetail(properties, L"Format", L"UDF 2.01"));
    const auto page = pageOf(doc, 320);
    validate(page.bitmap, 320);
    CHECK(page.total == 0 && page.visible == 7 && shows(page.bitmap, kFileGlyph));
    (void)check(".iso", volume.image);

    auto french = openFrench(".iso", volume.image);
    CHECK(hasDetail(take(french.handler->read_properties(french)), L"Remarque", L"Nom du volume du disque: UDFDISC"));
}

EVE_TEST(archive_udf_allocation_descriptors_entry_types_and_revisions) {
    // Every way of recording folders and files lists the same tree; embedded data needs files that fit in the entry.
    auto fitting = sampleUdf();
    fitting.kids[1].kids[1].kids[0].size = 1024;
    for (const auto data : {UdfData::shortAd, UdfData::longAd, UdfData::embedded})
        for (const bool extended : {false, true})
            for (const bool wide : {false, true})
                given(std::format("data {} extended {} wide {}", static_cast<int>(data), extended, wide), [&] {
                    const auto listing = list(arc::listDisc, udfImage(fitting, {.data = data, .extended = extended, .wideNames = wide}).image);
                    CHECK(paths(listing) == kUdfTree && listing.files == 4 && listing.bytes == 3191);
                });

    const std::vector<std::pair<unsigned, std::wstring_view>> revisions{
        {0x0102, L"UDF 1.02"}, {0x0150, L"UDF 1.50"}, {0x0200, L"UDF 2.00"},
        {0x0201, L"UDF 2.01"}, {0x0250, L"UDF 2.50"}, {0x0260, L"UDF 2.60"}};
    for (const auto& [revision, format] : revisions)
        given(std::format("revision {:#x}", revision), [&] {
            const auto listing = list(arc::listDisc, udfImage(sampleUdf(), {.revision = revision}).image);
            CHECK(listing.format == format && paths(listing) == kUdfTree && listing.bytes == kSampleBytes);
        });

    // UDF 2.50 keeps its structures in a metadata partition.
    for (const auto data : {UdfData::shortAd, UdfData::longAd})
        given(std::format("metadata data {}", static_cast<int>(data)), [&] {
            const auto listing = list(arc::listDisc, udfImage(sampleUdf(), {.data = data, .metadata = true, .revision = 0x0250}).image);
            CHECK(listing.format == L"UDF 2.50" && paths(listing) == kUdfTree && listing.bytes == kSampleBytes);
        });
    // A volume that does not declare "*OSTA UDF Compliant" is just UDF: the revision field means nothing.
    auto plain = udfImage(sampleUdf()).image;
    std::memset(plain.data() + 259 * kSector + 217, 0, 19);   // the logical volume descriptor's domain identifier
    CHECK(list(arc::listDisc, plain).format == L"UDF");
}

EVE_TEST(archive_udf_bridge_prefers_the_udf_tree_and_falls_back_to_iso) {
    const auto iso = isoImage(sampleIso(), {.joliet = true});
    auto tree = sampleUdf();
    tree.kids.push_back({.name = "only-udf.txt", .size = 7});
    const auto bridge = udfImage(tree, {.iso = &iso.image, .vrs = 19});

    const auto both = list(arc::listDisc, bridge.image);
    const auto listed = paths(both);
    CHECK(both.format == L"UDF 2.01 + ISO 9660" && both.note == L"Disc volume label: UDFDISC");
    CHECK(listed.contains(L"only-udf.txt") && listed.contains(L"README.TXT") && listed.contains(L"docs/img/logo.png"));
    CHECK(!listed.contains(L"Read Me.txt") && both.files == 5 && both.bytes == kSampleBytes + 7);
    (void)check(".iso", bridge.image);

    // Without a readable UDF anchor the disc is still an ISO 9660 disc with Joliet names.
    auto broken = bridge.image;
    std::fill_n(broken.begin() + static_cast<ptrdiff_t>(256 * kSector), kSector, std::byte{0});
    const auto fallback = list(arc::listDisc, broken);
    CHECK(fallback.format == L"ISO 9660 + Joliet" && paths(fallback) == kLongTree && fallback.note == kIsoLabel);
}

EVE_TEST(archive_udf_big_files_loops_unicode_names_and_large_directories) {
    UdfItem root{.directory = true};
    root.kids = {{.name = "big.iso", .size = 5ull << 30},
                 {.name = "loop", .directory = true, .loop = true},
                 {.wide = L"\u30c6\u30b9\u30c8.txt", .size = 1},
                 {.wide = L"\U0001F600 smile.txt", .size = 2},
                 {.wide = std::wstring(L"lone") + wchar_t(0xd800) + L".txt", .size = 4},
                 {.name = "tab\tname.txt", .size = 8}};
    const auto odd = list(arc::listDisc, udfImage(root).image);
    CHECK((paths(odd) == Paths{L"big.iso", L"loop/", L"\u30c6\u30b9\u30c8.txt", L"\U0001F600 smile.txt",
                               L"lone\ufffd.txt", L"tab?name.txt"}));
    CHECK(odd.files == 5 && odd.folders == 1 && odd.bytes == (5ull << 30) + 15 && odd.note == L"Disc volume label: UDFDISC");

    // A folder that spans a hundred sectors of file identifiers.
    UdfItem many{.directory = true};
    uint64_t total = 0;
    for (unsigned i = 0; i < 6000; ++i) {
        many.kids.push_back({.name = std::format("f{:05}.txt", i), .size = i});
        total += i;
    }
    const auto volume = udfImage(many);
    CHECK(volume.image.size() < 32 * MiB);
    const auto started = now();
    const auto all = list(arc::listDisc, volume.image);
    CHECK(now() - started < 20s);
    CHECK(all.files == 6000 && all.folders == 0 && all.bytes == total && all.note == L"Disc volume label: UDFDISC");
    const auto capped = list(arc::listDisc, volume.image, Limits{.entries = 500});
    CHECK(capped.files == 500 && noted(capped, kTooMany));
    exercise(".iso", volume.image);
}
