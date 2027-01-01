#include "t_chm_fixtures.h"
#include <fstream>

// The help file handler (properties, preview page, thumbnail) and the two text formats inside a CHM.
using namespace tests;
using namespace tests::chmfx;

namespace {
std::wstring detail(const Properties& properties, std::wstring_view label) {
    for (const auto& [key, value] : properties.details)
        if (key == label) return value;
    return {};
}

std::vector<Item> bookItems(size_t topicCount, bool withContents = true) {
    Meta meta;
    meta.title = "Sample book";
    meta.compiled = "Sample.chm";
    meta.compiler = "HTML Help Workshop";
    meta.topic = "index.htm";
    meta.built = 1700000000;
    if (withContents) meta.contents = "toc.hhc";
    std::vector<Topic> topics = {{"Welcome", "index.htm", 0}};
    std::vector<Item> items = {{"/", {}, false}, {"/#SYSTEM", systemFile(meta), false}, {"/index.htm", buffer("<html>start</html>"), true}, {"/topics/", {}, false}};
    for (size_t i = 0; i < topicCount; ++i) {
        const auto local = std::format("topics/page{:03}.htm", i);
        topics.push_back({std::format("Topic number {}", i), local, static_cast<int>(i % 5 == 0 ? 0 : 1)});
        items.push_back({"/" + local, buffer(std::format("<html>page {}</html>", i)), true});
    }
    if (withContents) items.push_back({"/toc.hhc", buffer(sitemap(topics)), true});
    return items;
}
Buffer bookBytes(size_t topicCount, bool withContents = true) { return build(bookItems(topicCount, withContents)).bytes; }

std::string utf16(const std::string& ascii, bool bigEndian = false) {
    std::string out = bigEndian ? "\xFE\xFF" : "\xFF\xFE";
    for (const char c : ascii) out += bigEndian ? std::string{'\0', c} : std::string{c, '\0'};
    return out;
}
const std::string kOneNode = "<UL><LI><OBJECT type=\"text/sitemap\"><param name=\"Name\" value=\"Topic\"><param name=\"Local\" value=\"a.htm\"></OBJECT></UL>";
}

EVE_TEST(chm_handler_properties) {
    const auto bytes = bookBytes(7);
    auto doc = openEnglish(".chm", bytes);
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.comment == L"Sample book");
    CHECK(properties.files == 9 && properties.folders == 1 && properties.bytes > 0);   // topics, index.htm and the contents
    CHECK(detail(properties, L"Title") == L"Sample book");
    CHECK(detail(properties, L"Help topics") == L"8");
    CHECK(detail(properties, L"Language").starts_with(L"English"));
    CHECK(detail(properties, L"Default topic") == L"index.htm");
    CHECK(detail(properties, L"Compiled with") == L"HTML Help Workshop");
    CHECK(detail(properties, L"Created") == L"2023-11-14");
    CHECK(detail(properties, L"Compression").starts_with(L"LZX, "));
}

EVE_TEST(chm_handler_rejects_what_is_not_a_help_file) {
    const auto garbage = buffer(std::string(4096, 'x'));
    CHECK(!HandlerRegistry{}.open(".chm", take(IByteStream::fromMemory(garbage))));
    auto cut = bookBytes(3);
    cut.resize(0x40);
    CHECK(!HandlerRegistry{}.open(".chm", take(IByteStream::fromMemory(cut))));
    auto version = bookBytes(3);
    put(version, 4, 9);
    CHECK(!HandlerRegistry{}.open(".chm", take(IByteStream::fromMemory(version))));
}

EVE_TEST(chm_handler_preview_scrolls_and_clamps) {
    const auto bytes = bookBytes(120);
    auto doc = openEnglish(".chm", bytes);
    doc.view = {480, 320, 96};
    const auto& handler = *doc.handler;
    const auto top = take(handler.render_preview_page(doc, 512, 0));
    validate(top.bitmap, 2048);
    CHECK(top.bitmap.width == 480 && top.bitmap.height == 320);
    CHECK(top.first == 0 && top.visible > 3 && top.visible < 121 && top.total == 121);   // the welcome page and 120 topics
    const auto middle = take(handler.render_preview_page(doc, 512, 5));
    CHECK(middle.first == 5 && middle.visible == top.visible && middle.total == 121);
    CHECK(!sameBits(middle.bitmap, top.bitmap));
    const auto last = take(handler.render_preview_page(doc, 512, 100000));
    CHECK(last.first + last.visible == 121 && last.total == 121 && last.first > 0 && last.first < 100000);
    const auto edge = take(handler.render_preview_page(doc, 512, last.first));
    CHECK(sameBits(edge.bitmap, last.bitmap));
    const auto beyond = take(handler.render_preview_page(doc, 512, last.first + 1));
    CHECK(beyond.first == last.first && sameBits(beyond.bitmap, last.bitmap));

    // a small book fits: nothing to scroll
    auto few = openEnglish(".chm", bookBytes(2));
    few.view = {480, 320, 96};
    const auto page = take(few.handler->render_preview_page(few, 512, 0));
    CHECK(page.total == 0 && page.visible == 3 && page.first == 0);
}

EVE_TEST(chm_handler_pane_size_and_themes) {
    const auto bytes = bookBytes(30);
    auto doc = openEnglish(".chm", bytes);
    const std::vector<std::array<UINT, 4>> panes = {{100, 50, 240, 160}, {600, 400, 600, 400}, {3000, 3000, 2048, 2048}};
    for (const auto& [width, height, wantWidth, wantHeight] : panes) {
        doc.view = {width, height, 96};
        const auto page = take(doc.handler->render_preview_page(doc, 256, 0));
        expect(page.bitmap.width == wantWidth && page.bitmap.height == wantHeight, std::format("pane {}x{}", width, height));
    }
    doc.view = {600, 400, 96};
    const auto reset = wil::scope_exit([] { setTheme(Theme::light); });
    setTheme(Theme::light);
    const auto light = take(doc.handler->render_preview_page(doc, 256, 0));
    setTheme(Theme::dark);
    const auto dark = take(doc.handler->render_preview_page(doc, 256, 0));
    CHECK((pixel(light.bitmap, 599, 399) == std::array<BYTE, 4>{0xff, 0xff, 0xff, 0xff}));
    CHECK((pixel(dark.bitmap, 599, 399) == std::array<BYTE, 4>{0x17, 0x11, 0x0d, 0xff}));
    CHECK(!sameBits(light.bitmap, dark.bitmap));
}

EVE_TEST(chm_handler_thumbnails_and_languages) {
    const auto bytes = bookBytes(12);
    auto doc = openEnglish(".chm", bytes);
    for (const UINT side : {32u, 96u, 256u}) {
        const auto thumbnail = take(doc.handler->render_thumbnail(doc, side));
        validate(thumbnail, side);
        CHECK(colors(thumbnail) > 2);
    }
    auto french = openFrench(".chm", bytes);
    const auto english = take(doc.handler->render_preview_page(doc, 400, 0));
    const auto translated = take(french.handler->render_preview_page(french, 400, 0));
    CHECK(!sameBits(english.bitmap, translated.bitmap));
}

EVE_TEST(chm_handler_books_without_a_table_of_contents) {
    // no contents file: the topics are listed by name; no topics at all: an empty page, still a page
    for (const size_t count : {size_t(0), size_t(6)}) {
        auto doc = openEnglish(".chm", bookBytes(count, false));
        validate(take(doc.handler->render_preview_page(doc, 300, 0)).bitmap, 300);
        validate(take(doc.handler->render_thumbnail(doc, 96)), 96);
        const auto properties = take(doc.handler->read_properties(doc));
        CHECK(properties.comment == L"Sample book");
    }
    auto tree = openEnglish(".chm", bookBytes(6, false));
    auto toc = openEnglish(".chm", bookBytes(6, true));
    tree.view = toc.view = {480, 320, 96};
    CHECK(!sameBits(take(tree.handler->render_preview_page(tree, 300, 0)).bitmap, take(toc.handler->render_preview_page(toc, 300, 0)).bitmap));
}

EVE_TEST(chm_handler_survives_hostile_files) {
    const auto bytes = bookBytes(20);
    fuzz(".chm", bytes);
    for (size_t part = 1; part < 16; ++part) {
        const Bytes cut = Bytes(bytes).first(bytes.size() * part / 16);
        auto opened = HandlerRegistry{}.open(".chm", take(IByteStream::fromMemory(cut)));
        if (!opened) continue;
        (void)opened->handler->read_properties(*opened);
        (void)opened->handler->render_preview_page(*opened, 256, 0);
    }
}

EVE_TEST(chm_handler_real_files_smoke) {
    const char* paths[] = {R"(C:\Windows\Help\mui\0409\mmc.CHM)", R"(C:\Windows\Help\mui\0409\odbcjet.chm)", R"(C:\Windows\Help\mui\0409\cliconf.chm)",
                           R"(C:\Program Files\IrfanView\i_view32.chm)"};
    for (const char* path : paths) {
        std::ifstream file(path, std::ios::binary);
        if (!file) continue;   // not on every machine
        const std::string data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        const auto bytes = buffer(data);
        auto doc = openEnglish(".chm", bytes);
        const auto properties = take(doc.handler->read_properties(doc));
        expect(!properties.comment.empty() && properties.files > 0 && properties.bytes > 0, path);
        validate(take(doc.handler->render_preview_page(doc, 512, 0)).bitmap, 512);
        validate(take(doc.handler->render_thumbnail(doc, 128)), 128);
    }
}

EVE_TEST(chm_toc_system_records) {
    Meta meta;
    meta.title = "Sample book";
    meta.contents = "toc.hhc";
    meta.index = "index.hhk";
    meta.topic = "start/index.htm";
    meta.compiled = "Sample.chm";
    meta.compiler = "HTML Help Workshop";
    meta.lcid = 0x40c;
    meta.fullText = true;
    meta.built = 1700000000;
    const auto system = chm::parseSystem(systemFile(meta));
    CHECK(system.found && system.version == 3 && system.lcid == 0x40c && system.fullText && system.built == 1700000000);
    CHECK(system.contents == "toc.hhc" && system.index == "index.hhk" && system.topic == "start/index.htm");
    CHECK(system.title == "Sample book" && system.compiled == "Sample.chm" && system.compiler == "HTML Help Workshop");

    const auto whole = systemFile(meta);
    CHECK(!chm::parseSystem({}).found && !chm::parseSystem(Bytes(whole).first(6)).found);
    for (size_t length = 0; length <= whole.size(); ++length) (void)chm::parseSystem(Bytes(whole).first(length));   // a record cut short ends the list
    CHECK(chm::parseSystem(Bytes(whole).first(whole.size() - 3)).title == "Sample book");
}

EVE_TEST(chm_toc_sitemap_structure_and_text) {
    const std::vector<Topic> topics = {{"One", "a.htm", 0}, {"Two", "..\\b\\c.htm#top", 1}, {"Three", "d.htm", 1}, {"Four", "e.htm", 0}};
    const auto map = chm::parseSitemap(buffer(sitemap(topics)), 1252);
    CHECK(map.nodes.size() == 4 && !map.truncated);   // the header object is not a line
    CHECK(map.nodes[0].title == L"One" && map.nodes[0].folder && map.nodes[0].depth == 0);
    CHECK(map.nodes[1].depth == 1 && !map.nodes[1].folder && map.nodes[1].target == "../b/c.htm#top");
    CHECK(map.nodes[3].depth == 0 && !map.nodes[3].folder);

    const auto text = [](const std::string& name) {
        const std::string raw = "<UL><LI><OBJECT type=\"text/sitemap\"><param name=\"Name\" value=\"" + name +
                                "\"><param name=\"Local\" value=\"a.htm\"></OBJECT></UL>";
        const auto map = chm::parseSitemap(buffer(raw), 1252);
        return map.nodes.empty() ? std::wstring(L"<none>") : map.nodes[0].title;
    };
    CHECK(text("Fish &amp; Chips &lt;b&gt; &#65;&#x42; &eacute;") == L"Fish & Chips <b> AB \u00e9");
    CHECK(text("a &bogus; b") == L"a &bogus; b");
    CHECK(text(std::string(400, 'z')).size() == 256 && text(std::string(400, 'z')).back() == L'\u2026');

    // the text is UTF-16 or carries its own charset
    const auto wide = chm::parseSitemap(buffer(utf16(kOneNode)), 1252), wideBE = chm::parseSitemap(buffer(utf16(kOneNode, true)), 1252);
    CHECK(wide.nodes.size() == 1 && wide.nodes[0].title == L"Topic" && wideBE.nodes.size() == 1 && wideBE.nodes[0].title == L"Topic");
    const auto russian = chm::parseSitemap(buffer("<meta charset=\"windows-1251\"><UL><LI><OBJECT type=\"text/sitemap\"><param name=\"Name\" value=\"\xCF\xF0\xE8\xE2\xE5\xF2\"></OBJECT></UL>"), 1252);
    CHECK(russian.nodes.size() == 1 && russian.nodes[0].title == L"\u041f\u0440\u0438\u0432\u0435\u0442");

    // limits: the number of lines, the nesting
    std::vector<Topic> many;
    for (int i = 0; i < 10; ++i) many.push_back({std::format("T{}", i), "a.htm", 0});
    const auto cut = chm::parseSitemap(buffer(sitemap(many)), 1252, 4), exact = chm::parseSitemap(buffer(sitemap(many)), 1252, 10);
    CHECK(cut.nodes.size() == 4 && cut.truncated && exact.nodes.size() == 10 && !exact.truncated);
    std::string deep;
    for (int i = 0; i < 60; ++i) deep += "<UL><LI><OBJECT type=\"text/sitemap\"><param name=\"Name\" value=\"n\"></OBJECT>";
    for (const auto& node : chm::parseSitemap(buffer(deep), 1252).nodes) CHECK(node.depth <= chm::kMaxDepth);
    (void)chm::parseSitemap(buffer("<OBJECT type=\"text/sitemap\"><param name=\"Name\" value=\"unfinished"), 1252);
}

EVE_TEST(chm_toc_names_dates_and_languages) {
    CHECK(chm::entryName("..\\a\\b.htm#top") == "/a/b.htm" && chm::entryName("/a/b.htm") == "/a/b.htm");
    for (const auto* written : {"", "#top", "http://x/y.htm", "mailto:a@b.c", "ms-its:a.chm::/x.htm", "c:/x"}) CHECK(chm::entryName(written).empty());
    CHECK(chm::dateText(1700000000) == L"2023-11-14" && chm::dateText(0).empty() && chm::dateText(-5).empty());
    CHECK(chm::languageName(0x409, false).starts_with(L"English") && chm::codePageOf(0x409) == 1252 && chm::codePageOf(0x419) == 1251);
    CHECK(chm::decodeText("caf\xC3\xA9", 1252) == L"caf\u00e9" && chm::decodeText("  a&amp;b  ", 1252) == L"a&b");
}
