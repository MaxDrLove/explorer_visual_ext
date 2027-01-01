#include "t_archive_disc.h"

// Folder trees of compressed files in the Preview pane: the headline ZIP acceptance tests, ZIP and tar through the
// handler registry, the probe matrix of every supported extension and the extension badge of the thumbnails.
namespace {
using namespace tests;
using namespace tests::fx;

// docs/readme.txt (5 bytes), docs/img/a.png (1000), src/main.cpp (531) and an empty folder:
// 3 files, 4 folders, 1536 bytes.
Buffer headlineZip() {
    return packZip({{"docs/readme.txt", "hello"},
                    {"docs/img/a.png", std::string(1000, 'p')},
                    {"src/main.cpp", std::string(531, 'c')},
                    {"empty/", ""}});
}

size_t locate(const Buffer& data, std::string_view needle, bool last = false) {
    size_t found = SIZE_MAX;
    for (size_t at = 0; at + needle.size() <= data.size(); ++at) {
        if (std::memcmp(data.data() + at, needle.data(), needle.size()) != 0) continue;
        found = at;
        if (!last) break;
    }
    CHECK(found != SIZE_MAX);
    return found;
}

// Version 7 tar headers have no "ustar" magic: blank it and seal the checksum again.
Buffer oldTarHeader(std::string_view name, uint64_t size) {
    auto block = tarBlock(name, size, '0');
    std::fill(block.begin() + 257, block.begin() + 265, std::byte{0});
    std::fill(block.begin() + 148, block.begin() + 156, std::byte{' '});
    unsigned sum = 0;
    for (const auto b : block) sum += std::to_integer<unsigned>(b);
    const auto digits = std::format("{:06o}", sum);
    std::memcpy(block.data() + 148, digits.data(), digits.size());
    block[154] = std::byte{0};
    return block;
}

// Badge-coloured pixels on the last row: the badge is as wide as the extension it names.
size_t badgeWidth(const Bitmap& image) {
    size_t width = 0;
    for (UINT x = 0; x < image.width; ++x)
        width += pixel(image, x, image.height - 1) == std::array<BYTE, 4>{0xbc, 0x68, 0x19, 0xff};
    return width;
}
}

EVE_TEST(archive_zip_folder_tree_in_preview_pane) {
    const auto zip = headlineZip();
    auto doc = openEnglish(".zip", zip);
    CHECK(doc.handler == &archiveList());
    CHECK(doc.handler->name() == "ArchiveListHandler" && doc.handler->range_read());

    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.files == 3 && properties.folders == 4 && properties.bytes == 5 + 1000 + 531);
    CHECK(properties.comment == L"3 files | 4 folders | 1.5 KiB");
    CHECK(hasDetail(properties, L"Format", L"ZIP"));
    CHECK((paths(listingOf(doc)) == Paths{L"docs/", L"docs/img/", L"docs/img/a.png", L"docs/readme.txt", L"empty/",
                                          L"src/", L"src/main.cpp"}));

    // A small pane scrolls over the 7 rows ...
    const auto top = pageOf(doc, 128);
    validate(top.bitmap, 128);
    CHECK(top.total == 7 && top.first == 0 && top.visible > 0 && top.visible < top.total);
    CHECK(shows(top.bitmap, kFileGlyph) && colors(top.bitmap) >= 6);
    const auto bottom = pageOf(doc, 128, 100);   // past the end: clamped
    validate(bottom.bitmap, 128);
    CHECK(bottom.total == 7 && bottom.first == 7 - bottom.visible && !same(top.bitmap, bottom.bitmap));
    // ... a taller one shows every row and reports that there is nothing to scroll.
    const auto all = pageOf(doc, 320);
    validate(all.bitmap, 320);
    CHECK(all.total == 0 && all.visible == 7 && all.first == 0);
    CHECK(shows(all.bitmap, kFileGlyph) && colors(all.bitmap) >= 6);

    // Folders first, each one followed by its content.
    const auto& rows = listingOf(doc).rows;
    const std::vector<std::pair<std::wstring, size_t>> expected{{L"docs", 0},  {L"img", 1}, {L"a.png", 2}, {L"readme.txt", 1},
                                                                {L"empty", 0}, {L"src", 0}, {L"main.cpp", 1}};
    CHECK(rows.size() == expected.size());
    for (size_t i = 0; i < rows.size(); ++i)
        CHECK(rows[i].node->name == expected[i].first && rows[i].depth == expected[i].second);
    validate(take(doc.handler->render_preview(doc, 200)), 200);
}

EVE_TEST(archive_zip_5000_entries_scroll) {
    auto doc = openEnglish(".zip", manyZip(5000));
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.files == 5000 && properties.folders == 50);

    constexpr size_t rows = 5000 + 50;
    const auto top = pageOf(doc, 320);
    validate(top.bitmap, 320);
    CHECK(top.first == 0 && top.total == rows && top.visible >= 10 && top.visible < top.total);
    const size_t page = top.visible;
    const auto next = pageOf(doc, 320, page);
    const auto middle = pageOf(doc, 320, 2500);
    CHECK(next.first == page && middle.first == 2500 && next.visible == page && middle.visible == page);
    CHECK(next.total == rows && middle.total == rows);
    CHECK(!same(top.bitmap, next.bitmap) && !same(next.bitmap, middle.bitmap) && !same(top.bitmap, middle.bitmap));

    // The last page is full: `first` is clamped to total - visible however far the scrollbar asks.
    const auto last = pageOf(doc, 320, rows - 1);
    CHECK(last.visible == page && last.first == rows - page && last.total == rows);
    for (const size_t asked : {rows, rows + 1000, size_t{1} << 40, SIZE_MAX}) {
        const auto beyond = pageOf(doc, 320, asked);
        CHECK(beyond.first == last.first && beyond.visible == page && same(beyond.bitmap, last.bitmap));
    }
    // One row further down changes the picture, and a taller pane shows more rows.
    const auto one = pageOf(doc, 320, 1);
    CHECK(one.first == 1 && !same(one.bitmap, top.bitmap));
    const auto tall = pageOf(doc, 640);
    CHECK(tall.total == rows && tall.visible > top.visible && tall.visible < tall.total);
}

EVE_TEST(archive_summary_is_localised) {
    const auto zip = headlineZip();
    auto english = openEnglish(".zip", zip);
    auto french = openFrench(".zip", zip);
    CHECK(take(english.handler->read_properties(english)).comment == L"3 files | 4 folders | 1.5 KiB");
    CHECK(take(french.handler->read_properties(french)).comment == L"3 fichiers | 4 dossiers | 1,5 Kio");
    // Singular forms and plain bytes.
    const auto single = packZip({{"only.txt", "x"}});
    auto one = openEnglish(".zip", single);
    auto un = openFrench(".zip", single);
    CHECK(take(one.handler->read_properties(one)).comment == L"1 file | 0 folders | 1 B");
    CHECK(take(un.handler->read_properties(un)).comment == L"1 fichier | 0 dossiers | 1 o");

    // Notes are translated too: a truncated tar.gz gets the partial-listing note in the language of the document.
    const auto tar = tarArchive({{"a.txt", noise(30000, 1)}, {"b.txt", noise(30000, 2)}});
    auto broken = gzMember(tar, {.name = "x.tar"});
    broken.resize(broken.size() * 2 / 3);
    auto damagedFrench = openFrench(".tgz", broken);
    auto damagedEnglish = openEnglish(".tgz", broken);
    CHECK(hasDetail(take(damagedFrench.handler->read_properties(damagedFrench)), L"Remarque",
                    L"Liste partielle : archive endommagée ou tronquée"));
    CHECK(hasDetail(take(damagedEnglish.handler->read_properties(damagedEnglish)), L"Note",
                    L"Partial listing: damaged or truncated"));
}

EVE_TEST(archive_zip_encrypted_entries_and_multi_part) {
    auto zip = headlineZip();
    zip[locate(zip, "PK\x01\x02") + 8] |= std::byte{1};   // the general-purpose "encrypted" bit of the first entry
    auto doc = openEnglish(".zip", zip);
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.files == 3 && properties.comment == L"3 files | 4 folders | 1.5 KiB | 1 encrypted entry");

    // The last volume of a split archive has its central directory but not the entries: reported, not listed.
    auto split = headlineZip();
    split[locate(split, "PK\x05\x06", true) + 4] = std::byte{1};   // this is disk number 1
    auto parts = tryOpen(".zip", split);
    CHECK(parts.has_value());
    const auto refused = parts->handler->read_properties(*parts);
    CHECK(!refused && refused.error().message == "Multi-part ZIP archives are not supported");

    // A ZIP whose central directory is gone opens (the magic is right) and fails to list, in every render.
    auto cut = headlineZip();
    cut.resize(cut.size() - 40);
    auto broken = tryOpen(".zip", cut);
    CHECK(broken.has_value());
    CHECK(!broken->handler->read_properties(*broken));
    CHECK(!broken->handler->render_thumbnail(*broken, 64));
    CHECK(!broken->handler->render_preview_page(*broken, 128, 0));
}

EVE_TEST(archive_zip_family_and_empty_archives) {
    const auto zip = headlineZip();
    for (const auto ext : {".jar", ".war", ".apk", ".xpi", ".vsix", ".nupkg", ".whl", ".kmz", ".msix", ".love"}) {
        auto doc = openEnglish(ext, zip);
        CHECK(doc.handler == &archiveList());
        CHECK(take(doc.handler->read_properties(doc)).files == 3);
    }
    // No entries at all: the pane says so instead of staying blank.
    auto empty = openEnglish(".zip", packZip({}));
    const auto properties = take(empty.handler->read_properties(empty));
    CHECK(properties.files == 0 && properties.folders == 0 && properties.comment == L"0 files | 0 folders | 0 B");
    const auto page = pageOf(empty, 200);
    validate(page.bitmap, 200);
    CHECK(page.total == 0 && page.visible == 0);
    // Names: backslashes separate folders, "." parts vanish, control characters are neutralised.
    auto odd = openEnglish(".zip", packZip({{"win\\dir\\f.txt", "x"}, {"a/./b//c.txt", "y"}, {"\x01\x02.txt", "z"}}));
    const auto names = paths(listingOf(odd));
    CHECK(listingOf(odd).files == 3 && names.contains(L"win/dir/f.txt") && names.contains(L"a/b/c.txt"));
    CHECK(names.contains(L"??.txt"));
}

EVE_TEST(archive_folder_and_file_rows_are_drawn) {
    auto nested = openEnglish(".zip", packZip({{"a/x.txt", "1"}, {"b/y.txt", "2"}, {"c/z.txt", "3"}}));
    auto flat = openEnglish(".zip", packZip({{"x.txt", "1"}, {"y.txt", "2"}, {"z.txt", "3"}}));
    const auto deep = pageOf(nested, 320), plain = pageOf(flat, 320);
    CHECK(deep.visible == 6 && plain.visible == 3);
    // Only the header has a folder glyph in the flat listing; the nested one adds three more.
    CHECK(glyphs(plain.bitmap, kFolderGlyph) > 0);
    CHECK(glyphs(deep.bitmap, kFolderGlyph) > 2 * glyphs(plain.bitmap, kFolderGlyph));
    CHECK(shows(deep.bitmap, kFileGlyph) && shows(plain.bitmap, kFileGlyph));
    // The thumbnail lists the top level only.
    const auto thumbnail = take(nested.handler->render_thumbnail(nested, 256));
    validate(thumbnail, 256);
    CHECK(glyphs(thumbnail, kFolderGlyph) > glyphs(take(flat.handler->render_thumbnail(flat, 256)), kFolderGlyph));
}

EVE_TEST(archive_tar_tree_long_and_pax_names) {
    const std::string deep = std::string(60, 'a') + "/" + std::string(60, 'b') + "/long-file-name.txt";   // over 100 bytes
    const auto tar = tarArchive({{"docs/", "", '5'},
                                 {"docs/readme.txt", "hello"},
                                 {deep, "0123456789"},
                                 {"pax/\xc3\xbcn\xc3\xaf-\xe5\x90\x8d.txt", "pax", '0', TarItem::Long::pax},
                                 {"src/main.cpp", "int main() {}"}});
    auto doc = openEnglish(".tar", tar);
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.files == 4 && properties.folders == 5 && properties.bytes == 5 + 10 + 3 + 13);
    const std::wstring a(60, L'a'), b(60, L'b');
    CHECK((paths(listingOf(doc)) == Paths{L"docs/", L"docs/readme.txt", a + L"/", a + L"/" + b + L"/",
                                          a + L"/" + b + L"/long-file-name.txt", L"pax/", L"pax/\u00fcn\u00ef-\u540d.txt",
                                          L"src/", L"src/main.cpp"}));
    CHECK(listingOf(doc).format == L"TAR" && listingOf(doc).note.empty());
    // Scrolling and thumbnails work like for ZIP.
    const auto page = pageOf(doc, 128);
    validate(page.bitmap, 128);
    CHECK(page.total == 9 && page.visible < page.total && shows(page.bitmap, kFileGlyph));
    check(".tar", tar);
}

EVE_TEST(archive_tar_old_format_and_gzip_under_tar_extension) {
    // Version 7 tar: no "ustar" magic, only the header checksum identifies it.
    Buffer old = oldTarHeader("first.txt", 5);
    old.resize(1024);
    pushData(old, oldTarHeader("dir/second.txt", 0));
    old.resize(old.size() + 1024);
    auto doc = openEnglish(".tar", old);
    CHECK((paths(listingOf(doc)) == Paths{L"first.txt", L"dir/", L"dir/second.txt"}));
    CHECK(archiveList().probe(".tar", old));

    // A gzip stream named .tar (a misnamed .tar.gz) is read as gzip.
    const auto plain = tarArchive({{"a/b.txt", "hello"}});
    auto misnamed = openEnglish(".tar", gzMember(plain, {.name = "x.tar"}));
    CHECK((paths(listingOf(misnamed)) == Paths{L"a/", L"a/b.txt"}));
    CHECK(listingOf(misnamed).format == L"TAR.GZ");

    // The magic is there but the checksum is not: recognised as tar, then reported as damaged.
    auto broken = tarBlock("x.txt", 0, '0');
    broken[148] = std::byte{'9'};
    broken.resize(1536);
    CHECK(archiveList().probe(".tar", broken));
    auto damaged = tryOpen(".tar", broken);
    CHECK(damaged.has_value());
    const auto refused = damaged->handler->read_properties(*damaged);
    CHECK(!refused && refused.error().message == "Invalid or unsupported tar archive");
}

EVE_TEST(archive_every_extension_has_one_handler) {
    const HandlerRegistry registry{};
    for (const auto ext : archiveList().extensions()) CHECK(registry.lookup(ext) == &archiveList());
    const auto list = archiveList().extensions();
    for (const std::string_view ext : {".zip", ".tar", ".gz", ".tgz", ".cab", ".iso", ".lzh", ".lha"}) {
        CHECK(std::ranges::find(list, ext) != list.end());
        CHECK(HandlerRegistry::previewOnly(ext));   // the preview pane lists them; Windows keeps icons and thumbnails
    }
}

EVE_TEST(archive_samples_open_and_render) {
    for (const auto& sample : samples()) {
        const auto properties = check(sample.ext, sample.data);
        CHECK(properties.files >= 3 && properties.folders >= 2);
        auto doc = openEnglish(sample.ext, sample.data);
        CHECK(doc.handler == &archiveList());
        const auto& listing = listingOf(doc);
        CHECK(!listing.format.empty() && listing.files == properties.files);
        const size_t rows = listing.files + listing.folders;

        // A tall pane fits the whole tree ...
        const auto all = pageOf(doc, 320);
        validate(all.bitmap, 320);
        CHECK(all.total == 0 && all.visible == rows && shows(all.bitmap, kFileGlyph));
        // ... a short one scrolls.
        const auto part = pageOf(doc, 72);
        validate(part.bitmap, 72);
        CHECK(part.total == rows && part.visible > 0 && part.visible < rows);
        const auto last = pageOf(doc, 72, rows);
        CHECK(last.first == rows - last.visible && !same(part.bitmap, last.bitmap));
    }
}

EVE_TEST(archive_thumbnails_carry_the_extension_badge) {
    for (const auto& sample : samples()) {
        auto doc = open(sample.ext, sample.data);
        const auto thumbnail = take(doc.handler->render_thumbnail(doc, 96));
        validate(thumbnail, 96);
        CHECK(thumbnail.width == 96 && thumbnail.height == 96);
        CHECK((pixel(thumbnail, 95, 95) == std::array<BYTE, 4>{0xbc, 0x68, 0x19, 0xff}));   // bottom right corner
        CHECK(badgeWidth(thumbnail) >= 10 && colors(thumbnail) >= 6);
    }
    // The badge is as wide as the extension it names: ".gz" is narrower than ".tgz".
    const auto gz = gzMember(tarArchive({{"docs/", "", '5'}, {"docs/a.txt", "a"}}));
    auto narrow = open(".gz", gz), wide = open(".tgz", gz);
    const auto slim = take(narrow.handler->render_thumbnail(narrow, 96));
    const auto broad = take(wide.handler->render_thumbnail(wide, 96));
    CHECK(glyphs(slim, kBadge) > 0 && badgeWidth(slim) < badgeWidth(broad));
    // A plain compressed file lists its single content file.
    auto single = open(".gz", gzMember("just text", {.name = "note.txt"}));
    const auto plain = take(single.handler->render_thumbnail(single, 256));
    validate(plain, 256);
    CHECK(shows(plain, kFileGlyph) && shows(plain, kBadge));
}

EVE_TEST(archive_probe_rejects_wrong_content) {
    const auto png = solidPng(16, 16, 0x336699);
    const auto zeros = Buffer(70000, std::byte{0});
    const auto text = buffer("plain text, nothing to see here");
    for (const auto ext : {".zip", ".tar", ".gz", ".tgz", ".cab", ".iso", ".lzh", ".lha"}) {
        for (const auto* data : {&png, &zeros, &text}) {
            const auto result = tryOpen(ext, *data);
            CHECK(!result && result.error().message == "Content does not match extension");
            CHECK(!archiveList().probe(ext, *data));
        }
        CHECK(!archiveList().probe(ext, {}));
    }
    // Too short for the magic, or the right magic with the wrong details.
    CHECK(!archiveList().probe(".iso", buffer(std::string(0x8001, 'x') + "CD00")));   // one byte short of "CD001"
    CHECK(!archiveList().probe(".gz", buffer("\x1f\x8b\x08")));
    CHECK(!archiveList().probe(".gz", buffer(std::string("\x1f\x8b\x09\x00", 4) + std::string(20, '\0'))));   // not deflate
    CHECK(!archiveList().probe(".cab", buffer("MSCF")));
    CHECK(!archiveList().probe(".lzh", buffer(std::string(2, '\0') + "-lh5-")));
    CHECK(!archiveList().probe(".tar", Buffer(511, std::byte{'a'})));
}

EVE_TEST(archive_probe_cross_format_matrix) {
    struct Target {
        std::string_view ext;
        int family;
    };
    // A .tar may hold a gzip stream (a misnamed .tar.gz); nothing else crosses over.
    const Target targets[]{{".zip", 0}, {".tar", 1}, {".gz", 2}, {".tgz", 2}, {".cab", 3}, {".iso", 4}, {".lzh", 5}, {".lha", 5}};
    const auto familyOf = [](std::string_view ext) {
        if (ext == ".zip" || ext == ".jar") return 0;
        if (ext == ".tar") return 1;
        if (ext == ".gz" || ext == ".tgz") return 2;
        if (ext == ".cab") return 3;
        if (ext == ".iso") return 4;
        return 5;
    };
    for (const auto& sample : samples()) {
        const int owner = familyOf(sample.ext);
        for (const auto& target : targets) {
            const bool accepted = target.family == owner || (target.family == 1 && owner == 2);
            CHECK(tryOpen(std::string(target.ext), sample.data).has_value() == accepted);
        }
    }
}
