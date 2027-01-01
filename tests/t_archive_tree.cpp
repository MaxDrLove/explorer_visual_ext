#include "harness.h"
#include "archive_tree.h"

// The folder-tree model and renderer every archive format shares.
namespace {
using namespace tests;
using namespace eve;

bool same(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height && std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}
Document host() { return openEnglish(".zip", packZip({{"a.txt", "x"}})); }
archive::Listing numbered(int files, int perFolder = 50) {
    archive::Listing listing;
    for (int i = 0; i < files; ++i)
        CHECK(archive::add(listing, std::format(L"dir{}/file{}.txt", i / perFolder, i), false, static_cast<uint64_t>(i) * 10));
    return listing;
}

EVE_TEST(tree_add_builds_folders_and_totals) {
    archive::Listing l;
    CHECK(archive::add(l, L"a/b/c.txt", false, 10));
    CHECK(l.files == 1 && l.folders == 2 && l.bytes == 10 && l.nodes == 3);
    CHECK(l.root.kids.at(L"a")->size == 10 && l.root.kids.at(L"a")->folder);   // folders accumulate their contents
    CHECK(archive::add(l, L"a/d.txt", false, 5));
    CHECK(l.files == 2 && l.folders == 2 && l.bytes == 15 && l.root.kids.at(L"a")->size == 15);
    CHECK(archive::add(l, L"a/e/", true, 0));
    CHECK(l.folders == 3 && l.files == 2);
    CHECK(archive::add(l, L"a/e", true, 0));   // the same folder again changes nothing
    CHECK(l.folders == 3 && l.nodes == 5);
    CHECK(archive::add(l, L"a/secret.bin", false, 7, true));
    CHECK(l.encrypted == 1 && l.files == 3);
}
EVE_TEST(tree_add_normalises_paths) {
    archive::Listing l;
    CHECK(archive::add(l, L"\\win\\path\\f.txt", false, 1));
    CHECK(archive::add(l, L"./dot//slash/./g.txt", false, 1));
    CHECK(l.root.kids.contains(L"win") && l.root.kids.at(L"win")->kids.contains(L"path"));
    CHECK(l.root.kids.contains(L"dot") && l.root.kids.at(L"dot")->kids.contains(L"slash"));
    CHECK(archive::add(l, L"", false, 1) && archive::add(l, L"/", true, 0) && archive::add(l, L"./.", true, 0));
    CHECK(l.files == 2 && l.folders == 4 && l.nodes == 6);   // win, path, dot, slash and the two files
    CHECK(archive::add(l, L"../escape.txt", false, 1));          // only ever a label in a listing, never a path
    CHECK(l.root.kids.contains(L".."));
}
EVE_TEST(tree_deep_paths_are_folded) {
    archive::Listing l;
    std::wstring path;
    for (int i = 0; i < 200; ++i) path += std::format(L"p{}/", i);
    path += L"leaf.txt";
    CHECK(archive::add(l, path, false, 1));
    CHECK(l.nodes == archive::maxDepth && l.folders == archive::maxDepth - 1 && l.files == 1);
    const archive::Node* node = &l.root;
    size_t depth = 0;
    while (!node->kids.empty()) {
        node = node->kids.begin()->second.get();
        ++depth;
    }
    CHECK(depth == archive::maxDepth && node->name.ends_with(L"leaf.txt") && !node->folder);
}
EVE_TEST(tree_node_budget_is_enforced) {
    archive::Listing l;
    size_t accepted = 0;
    for (size_t i = 0; i <= archive::maxNodes + 5; ++i) {
        if (!archive::add(l, std::format(L"f{}", i), false, 1)) break;
        ++accepted;
    }
    CHECK(accepted == archive::maxNodes);
    CHECK(l.files == archive::maxNodes);
}
EVE_TEST(tree_decode_name) {
    using archive::decodeName;
    CHECK(decodeName("plain.txt") == L"plain.txt" && decodeName("").empty());
    CHECK(decodeName("caf\xc3\xa9.txt") == L"caf\u00e9.txt");           // valid UTF-8
    CHECK(decodeName("caf\x82.txt", 437) == L"caf\u00e9.txt");          // not UTF-8: the legacy code page decides
    CHECK(decodeName("caf\xe9.txt", 1252) == L"caf\u00e9.txt");
    CHECK(decodeName("a\tb\x01" "c") == L"a?b?c");                      // controls cannot disguise a name
    CHECK(decodeName("evil\xe2\x80\xae" "gpj.exe") == L"evil?gpj.exe");  // right-to-left override
    CHECK(decodeName(std::string(100000, 'a')).size() == 32768);         // bounded
}
EVE_TEST(tree_summary_and_properties) {
    const auto en = take(Language::parse("en")), fr = take(Language::parse("fr"));
    archive::Listing l;
    CHECK(archive::summary(l, en) == L"0 files | 0 folders | 0 B");
    CHECK(archive::add(l, L"a/b.txt", false, 1536));
    CHECK(archive::summary(l, en) == L"1 file | 1 folder | 1.5 KiB");
    CHECK(archive::add(l, L"a/c.txt", false, 100, true));
    CHECK(archive::summary(l, en) == L"2 files | 1 folder | 1.6 KiB | 1 encrypted entry");
    CHECK(archive::summary(l, fr) == L"2 fichiers | 1 dossier | 1,6 Kio | 1 entr\u00e9e chiffr\u00e9e");
    l.format = L"ZIP";
    l.note = L"Names are encrypted";
    const auto doc = host();
    const auto p = archive::properties(doc, l);
    CHECK(p.files == 2 && p.folders == 1 && p.bytes == 1636 && p.comment == archive::summary(l, doc.language));
    CHECK(p.details.size() == 2 && p.details[0].first == L"Format" && p.details[0].second == L"ZIP");
    CHECK(p.details[1].second == L"Names are encrypted");
}
EVE_TEST(tree_orders_folders_first_and_naturally) {
    archive::Listing l;
    for (const auto* path : {L"b.txt", L"A.txt", L"Zeta/x.txt", L"alpha/y.txt", L"file10.txt", L"file2.txt", L"file1.txt"})
        CHECK(archive::add(l, path, false, 1));
    take(archive::renderPage(host(), l, 320, 0));   // builds the ordered row list
    std::vector<std::wstring> names;
    for (const auto& row : l.rows) names.push_back(std::wstring(row.depth, L'>') + row.node->name);
    const std::vector<std::wstring> expected{L"alpha", L">y.txt", L"Zeta", L">x.txt", L"A.txt", L"b.txt",
                                             L"file1.txt", L"file2.txt", L"file10.txt"};
    CHECK(names == expected);
}
EVE_TEST(tree_pages_scroll_and_clamp) {
    const auto doc = host();
    const auto l = numbered(200);   // 200 files + 4 folders
    const auto first = take(archive::renderPage(doc, l, 320, 0));
    validate(first.bitmap, 320);
    CHECK(first.first == 0 && first.visible > 5 && first.visible < 60 && first.total == 204);
    const auto middle = take(archive::renderPage(doc, l, 320, 50));
    validate(middle.bitmap, 320);
    CHECK(middle.first == 50 && middle.visible == first.visible && middle.total == first.total);
    CHECK(!same(first.bitmap, middle.bitmap));
    const auto last = take(archive::renderPage(doc, l, 320, ~size_t{0}));
    CHECK(last.first == last.total - last.visible);                       // clamped to the final page
    CHECK(take(archive::renderPage(doc, l, 320, last.first)).first == last.first);
    CHECK(same(last.bitmap, take(archive::renderPage(doc, l, 320, last.first)).bitmap));
    CHECK(same(first.bitmap, take(archive::renderPage(doc, l, 320, 0)).bitmap));   // scrolling back is exact
    // A taller render of the same listing shows more rows.
    const auto big = take(archive::renderPage(doc, l, 800, 0));
    CHECK(big.visible > first.visible && big.total == first.total);
}
EVE_TEST(tree_small_listings_do_not_scroll) {
    const auto doc = host();
    const auto l = numbered(3);
    const auto page = take(archive::renderPage(doc, l, 480, 0));
    validate(page.bitmap, 480);
    CHECK(page.total == 0 && page.first == 0);
    const auto later = take(archive::renderPage(doc, l, 480, 99));
    CHECK(later.first == 0 && same(page.bitmap, later.bitmap));   // nothing to scroll to
    archive::Listing empty;
    const auto none = take(archive::renderPage(doc, empty, 320, 0));
    validate(none.bitmap, 320);
    CHECK(none.total == 0);
    validate(take(archive::renderThumbnail(doc, empty, 128)), 128);
}
EVE_TEST(tree_thumbnail_is_bounded_and_skips_the_wrapper_folder) {
    const auto doc = host();
    const auto l = numbered(400, 500);   // a single wrapper folder holding 400 files
    for (const UINT side : {16u, 96u, 256u, 512u}) validate(take(archive::renderThumbnail(doc, l, side)), side);
    // A release archive wraps everything in one folder; the thumbnail lists the contents, not the wrapper.
    archive::Listing wrapped, flat;
    for (const auto* name : {L"one.txt", L"two.txt", L"three.txt"}) {
        CHECK(archive::add(wrapped, std::wstring(L"release/") + name, false, 1));
        CHECK(archive::add(flat, name, false, 1));
    }
    wrapped.folders = flat.folders;   // the header counts folders; make it equal so only the rows can differ
    CHECK(same(take(archive::renderThumbnail(doc, wrapped, 256)), take(archive::renderThumbnail(doc, flat, 256))));
}
EVE_TEST(tree_sizes_saturate_instead_of_wrapping) {
    archive::Listing l;
    CHECK(archive::add(l, L"a/big1.bin", false, ~uint64_t{0}));
    CHECK(archive::add(l, L"a/big2.bin", false, 5));
    CHECK(l.files == 2 && l.bytes == ~uint64_t{0} && l.root.kids.at(L"a")->size == ~uint64_t{0});
    validate(take(archive::renderThumbnail(host(), l, 128)), 128);
}
EVE_TEST(tree_note_replaces_empty_archive_when_nothing_is_listed) {
    const auto doc = host();
    archive::Listing plain, encrypted;
    encrypted.note = L"Encrypted file names";
    // Without a note the archive is truly empty; with one, the reason is shown instead of "Empty archive".
    const auto emptyThumb = take(archive::renderThumbnail(doc, plain, 256));
    const auto notedThumb = take(archive::renderThumbnail(doc, encrypted, 256));
    validate(notedThumb, 256);
    CHECK(!same(emptyThumb, notedThumb));
    const auto emptyPage = take(archive::renderPage(doc, plain, 320, 0));
    const auto notedPage = take(archive::renderPage(doc, encrypted, 320, 0));
    validate(notedPage.bitmap, 320);
    CHECK(notedPage.total == 0 && !same(emptyPage.bitmap, notedPage.bitmap));
    encrypted.note = std::wstring(5000, L'x');   // a hostile or very long note is clipped, not fatal
    validate(take(archive::renderPage(doc, encrypted, 320, 0)).bitmap, 320);
    validate(take(archive::renderThumbnail(doc, encrypted, 64)), 64);
}
EVE_TEST(tree_listing_is_parsed_once_per_document) {
    const auto doc = host();
    int builds = 0;
    const auto build = [&]() -> Result<archive::Listing> {
        ++builds;
        archive::Listing l;
        CHECK(archive::add(l, L"a.txt", false, 1));
        return l;
    };
    const auto a = take(archive::cached(doc, build));
    const auto b = take(archive::cached(doc, build));
    CHECK(builds == 1 && a == b && a->files == 1);
    const auto other = host();
    const auto failing = [&]() -> Result<archive::Listing> { return fail("Cannot draw the archive listing"); };
    CHECK(!archive::cached(other, failing));
    CHECK(!other.cache);   // failures are not remembered
}
}
