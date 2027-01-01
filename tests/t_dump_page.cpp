#include "t_dump_fixtures.h"
#include <set>

// DataDumpHandler, part 2: the hex page, the code viewer for text, properties, thumbnails, hostile streams and the
// registration. Detection is in t_dump.cpp, the reports of programs and fonts in t_dump_report.cpp.
namespace {
using namespace tests;
namespace fx = tests::dumpfx;
using namespace std::literals;
using fx::countPixels, fx::detail, fx::english, fx::expectSame, fx::expectStart, fx::french, fx::hasDetail, fx::pane,
    fx::propertiesOf, fx::whole;

PreviewPage pageOf(const Document& doc, size_t first = 0) { return fx::render(doc, first); }

// ---- The plain hex page -------------------------------------------------------------------------------------------
EVE_TEST(dump_page_counts_rows_and_clamps_the_first_row) {
    const auto l = fx::layoutFor(pane, 1 << 20);
    const size_t capacity = l.capacity;
    CHECK(l.perRow == 16 && capacity > 20);

    struct Case {
        size_t size, visible, total;
    };
    for (const auto& c : {Case{1, 1, 0}, Case{16, 1, 0}, Case{17, 2, 0}, Case{16 * capacity, capacity, 0},
                          Case{16 * capacity + 1, capacity, capacity + 1}}) {
        const auto page = fx::render(fx::plain(fx::noise(c.size)));
        CHECK(page.visible == c.visible && page.total == c.total && page.first == 0);
        CHECK(page.bitmap.width == pane.width && page.bitmap.height == pane.height);
        validate(page.bitmap, 900);
    }

    const auto doc = fx::plain(fx::noise(1 << 20));
    constexpr size_t rows = 1 << 16;
    auto page = fx::render(doc);
    CHECK(page.total == rows && page.visible == capacity && page.first == 0);
    page = fx::render(doc, 1234);
    CHECK(page.first == 1234 && page.visible == capacity && page.total == rows);
    page = fx::render(doc, SIZE_MAX);
    CHECK(page.first == rows - capacity && page.visible == capacity);
    page = fx::render(doc, rows - capacity + 1);
    CHECK(page.first == rows - capacity);
    // A short file cannot scroll: a first row is ignored
    CHECK(fx::render(fx::plain(fx::noise(100)), 5).first == 0);
}

EVE_TEST(dump_page_scrolling_moves_the_rows_by_one_step) {
    const auto doc = fx::plain(fx::noise(1 << 20, 3));
    const auto l = fx::layoutFor(pane, 1 << 20);
    const UINT top = whole(l.bodyTop), step = whole(l.step), rows = static_cast<UINT>(l.capacity);
    const auto a = fx::render(doc, 1000), b = fx::render(doc, 1001);
    CHECK(fx::sameRows(a.bitmap, top + step, b.bitmap, top, step * (rows - 1)));
    CHECK(!fx::sameRows(a.bitmap, top, b.bitmap, top, step));
    CHECK(fx::sameRows(a.bitmap, 0, b.bitmap, 0, top));   // the summary band and the column titles stay where they are
    // Rows keep their offsets: the same row of the file looks the same whatever the page it is on
    const auto c = fx::render(doc, 1004);
    CHECK(fx::sameRows(a.bitmap, top + 4 * step, c.bitmap, top, step * (rows - 4)));
}

EVE_TEST(dump_page_ends_with_the_last_partial_row) {
    constexpr size_t size = (1 << 20) + 5;   // the last row holds five bytes
    auto a = fx::noise(size, 1), b = fx::noise(size, 2);
    std::copy(a.end() - 5, a.end(), b.end() - 5);
    const auto l = fx::layoutFor(pane, size);
    const UINT step = whole(l.step), last = whole(l.bodyTop) + step * (static_cast<UINT>(l.capacity) - 1);
    const auto pa = fx::render(fx::plain(a), SIZE_MAX), pb = fx::render(fx::plain(b), SIZE_MAX);
    CHECK(pa.total == size / 16 + 1 && pa.first == pa.total - l.capacity && pa.visible == l.capacity);
    CHECK(fx::sameRows(pa.bitmap, last, pb.bitmap, last, step));
    CHECK(!fx::sameRows(pa.bitmap, last - step, pb.bitmap, last - step, step));
}

EVE_TEST(dump_page_one_changed_byte_changes_one_row) {
    auto a = fx::noise(4096, 9);
    auto b = a;
    b[100] ^= std::byte{0x55};   // row 6, column 4
    const auto l = fx::layoutFor(pane, a.size());
    const auto pa = fx::render(fx::plain(a)), pb = fx::render(fx::plain(b));
    for (UINT row = 0; row < l.capacity; ++row) {
        const UINT y = whole(l.bodyTop) + row * whole(l.step);
        CHECK(fx::sameRows(pa.bitmap, y, pb.bitmap, y, whole(l.step)) == (row != 6));
    }
}

EVE_TEST(dump_page_of_a_huge_file_reads_only_what_it_shows) {
    const auto stream = std::make_shared<fx::Endless>(5ull << 30);
    auto doc = take(HandlerRegistry{}.open(".bin", stream));
    doc.language = english();
    doc.view = pane;
    const auto l = fx::layoutFor(pane, stream->size());
    CHECK(l.digits == 12);
    const size_t rows = dump::rowCount(stream->size(), l.perRow);

    auto page = pageOf(doc);
    CHECK(page.total == rows && page.visible == l.capacity);
    page = pageOf(doc, 123456789);
    CHECK(page.first == 123456789 && page.visible == l.capacity);
    page = pageOf(doc, SIZE_MAX);
    CHECK(page.first == rows - l.capacity && page.visible == l.capacity);
    const auto properties = propertiesOf(doc);
    CHECK(properties.bytes == stream->size() && hasDetail(properties, L"Entropy (first 64 KiB)"));
    validate(take(doc.handler->render_thumbnail(doc, 256)), 256);

    CHECK(stream->highest == stream->size());      // the last rows were read...
    CHECK(stream->requested < 256 * 1024);          // ...and little else: the prefix, the last bytes and a few rows
    CHECK(stream->reads < 20);
}

EVE_TEST(dump_page_of_an_absurdly_large_file_is_still_a_page) {
    const auto stream = std::make_shared<fx::Endless>(1ull << 62);
    auto doc = take(HandlerRegistry{}.open(".bin", stream));
    doc.view = pane;
    const auto page = pageOf(doc, SIZE_MAX);
    CHECK(page.total == (1ull << 62) / 16 && page.first == page.total - fx::layoutFor(pane, 1ull << 62).capacity);
    validate(page.bitmap, 900);
}

EVE_TEST(dump_page_of_empty_and_tiny_files) {
    auto empty = fx::emptyFile();
    empty.view = pane;
    auto page = pageOf(empty);
    CHECK(page.visible == 0 && page.total == 0 && page.first == 0 && page.bitmap.width == pane.width);
    validate(page.bitmap, 900);
    auto properties = propertiesOf(empty);
    CHECK(properties.comment == L"Empty" && properties.bytes == 0);
    CHECK(detail(properties, L"Detected type") == L"Binary data" && detail(properties, L"Size") == L"0 bytes");
    CHECK(!hasDetail(properties, L"Entropy"));
    validate(take(empty.handler->render_thumbnail(empty, 96)), 96);

    auto one = openEnglish(".bin", fx::raw({0x00}));
    one.view = pane;
    page = pageOf(one);
    CHECK(page.visible == 1 && page.total == 0);
    properties = propertiesOf(one);
    expectSame(properties.comment, L"Binary data | 1 B | Entropy 0.0");
    validate(take(one.handler->render_thumbnail(one, 96)), 96);
}

EVE_TEST(dump_page_follows_the_theme) {
    const auto doc = fx::plain(fx::noise(8192));
    const auto light = fx::render(doc);
    setTheme(Theme::dark);
    const auto restore = wil::scope_exit([] { setTheme(Theme::light); });
    const auto dark = fx::render(doc);
    CHECK(fx::luminance(light.bitmap) > 200 && fx::luminance(dark.bitmap) < 60);
    CHECK(light.visible == dark.visible && light.total == dark.total);
    const auto l = fx::layoutFor(pane, 8192);
    const auto palette = dump::draw::colorsOf(false);
    CHECK(fx::rgbAt(dark.bitmap, pane.width - 2, 2) == palette.panel);                            // the summary band
    CHECK(fx::rgbAt(dark.bitmap, pane.width - 2, whole(l.bodyTop) + 1) == palette.page);          // the first row
    CHECK(fx::rgbAt(light.bitmap, pane.width - 2, whole(l.bodyTop) + 1) == dump::draw::colorsOf(true).page);
}

EVE_TEST(dump_page_scales_with_the_dpi) {
    const auto content = fx::noise(1 << 20);
    const Viewport big{1140, 1350, 144};
    const auto at96 = fx::render(fx::plain(content, pane)), at144 = fx::render(fx::plain(content, big));
    const auto l96 = fx::layoutFor(pane, content.size()), l144 = fx::layoutFor(big, content.size());
    CHECK(at144.bitmap.width == 1140 && at144.bitmap.height == 1350);
    CHECK(l144.scale == 1.5f && std::abs(l144.font - 1.5f * l96.font) < 1.f && l144.perRow == l96.perRow);
    CHECK(at144.visible == l144.capacity && at96.visible == l96.capacity);
    // The same pane in pixels holds fewer rows of bigger text
    const auto crowded = fx::render(fx::plain(content, {760, 900, 144}));
    CHECK(crowded.visible < at96.visible);
    validate(at144.bitmap, 1350);
}

EVE_TEST(dump_page_band_names_the_detected_format) {
    const auto colors = dump::draw::colorsOf(true);
    const auto l = fx::layoutFor(pane, 4096);
    const UINT band = whole(l.bandHeight), body = whole(l.bodyTop);
    auto pdf = fx::noise(4096, 4);
    std::memcpy(pdf.data(), "%PDF-1.7\n", 9);
    const auto known = fx::render(fx::plain(pdf)), unknown = fx::render(fx::plain(fx::noise(4096, 4)));
    CHECK(countPixels(known.bitmap, colors.chip, 0, band) > 100);   // the chip of a recognised format
    CHECK(countPixels(unknown.bitmap, colors.chip, 0, band) == 0);
    CHECK(!fx::sameRows(known.bitmap, 0, unknown.bitmap, 0, band));
    CHECK(fx::sameRows(known.bitmap, band, unknown.bitmap, band, body - band));   // the column titles do not depend on it
}

// ---- Text is shown by the code viewer -----------------------------------------------------------------------------
EVE_TEST(dump_text_in_a_dat_looks_like_the_code_viewer) {
    const auto same = [](const std::string& extension, std::string_view text) {
        const auto content = buffer(text);
        auto dat = openEnglish(".dat", content);
        auto named = openEnglish(extension, content);
        dat.view = named.view = pane;
        CHECK(dat.handler != named.handler);
        const auto a = pageOf(dat), b = pageOf(named);
        CHECK(fx::sameBitmap(a.bitmap, b.bitmap));
        CHECK(a.first == b.first && a.visible == b.visible && a.total == b.total);
    };
    same(".json", R"({"name": "value", "list": [1, 2, 3], "nested": {"ok": true}})");
    same(".csv", "id,name,city\n1,Ann,Paris\n2,Bob,Rome\n3,Eve,Oslo\n");
    same(".tsv", "id\tname\tcity\n1\tAnn\tParis\n2\tBob\tRome\n3\tEve\tOslo\n");
    same(".xaml", "<?xml version=\"1.0\"?>\n<root>\n  <item id=\"1\"/>\n  <item id=\"2\"/>\n</root>\n");
}

EVE_TEST(dump_text_in_a_dat_scrolls_beyond_the_first_read) {
    std::string text;
    for (int i = 0; i < 9000; ++i) text += std::format("line {}: the quick brown fox jumps over the lazy dog\n", i);
    auto doc = openEnglish(".dat", buffer(text));
    doc.view = pane;
    CHECK(text.size() > 2 * dump::sampleSize);
    const auto top = pageOf(doc);
    CHECK(top.visible > 10 && top.total > top.visible && top.first == 0);
    const auto deep = pageOf(doc, top.total - top.visible);
    CHECK(deep.first == top.total - top.visible && !fx::sameBitmap(top.bitmap, deep.bitmap));
    const auto properties = propertiesOf(doc);
    CHECK(properties.comment.starts_with(L"Plain text | ") && detail(properties, L"Detected type") == L"Plain text");
    CHECK(properties.bytes == text.size() && !properties.encoding.empty());
}

EVE_TEST(dump_text_in_other_codings_is_text_too) {
    for (const auto& content : {buffer("caf\xe9 cr\xe8me and a second line\nmore words here\n"),
                                buffer("caf\xc3\xa9 cr\xc3\xa8me and a second line\nmore words here\n"),
                                buffer("\xef\xbb\xbf" "bom marked text\nsecond line\n")}) {
        auto doc = openEnglish(".dat", content);
        doc.view = pane;
        CHECK(propertiesOf(doc).comment.starts_with(L"Plain text | "));
        validate(take(doc.handler->render_thumbnail(doc, 128)), 128);
        validate(pageOf(doc).bitmap, 900);
    }
    // UTF-16 text has its NUL bytes and still is text
    Buffer wide{std::byte{0xff}, std::byte{0xfe}};
    for (const wchar_t c : L"wide text in a dat file\nwith two lines\n") {
        wide.push_back(static_cast<std::byte>(c & 255));
        wide.push_back(static_cast<std::byte>(c >> 8));
    }
    auto doc = openEnglish(".dat", wide);
    doc.view = pane;
    CHECK(propertiesOf(doc).comment.starts_with(L"Plain text | "));
    CHECK(!fx::sameBitmap(pageOf(doc).bitmap, fx::render(fx::plain(fx::noise(wide.size()))).bitmap));
}

EVE_TEST(dump_text_opened_under_a_program_name_is_still_text) {
    // A shell script saved as .bin, or any text given an .exe name: what the file holds decides
    for (const std::string extension : {".bin", ".exe", ".eot"}) {
        auto doc = openEnglish(extension, buffer("just a line of text\nand another one\nand a third\n"));
        doc.view = pane;
        CHECK(propertiesOf(doc).comment.starts_with(L"Plain text | "));
        CHECK(pageOf(doc).visible > 0);
    }
}

// ---- Pictures ----------------------------------------------------------------------------------------------------
EVE_TEST(dump_a_picture_in_a_dat_is_shown_as_the_picture) {
    const auto png = solidPng(64, 64, 0x336699);
    auto doc = openEnglish(".dat", png);
    doc.view = pane;
    const auto thumbnail = take(doc.handler->render_thumbnail(doc, 128));
    validate(thumbnail, 128);
    const auto centre = fx::rgbAt(thumbnail, thumbnail.width / 2, thumbnail.height / 2);
    for (const int shift : {16, 8, 0}) CHECK(std::abs(int(centre >> shift & 255) - int(0x336699 >> shift & 255)) <= 3);
    const auto properties = propertiesOf(doc);
    CHECK(detail(properties, L"Detected type") == L"PNG image" && properties.bytes == png.size());
    // The preview stays the bytes, for someone who wants to look inside
    const auto page = pageOf(doc);
    CHECK(page.visible > 0 && page.bitmap.width == pane.width);
    // A damaged picture falls back to the hex card
    auto broken = png;
    broken.resize(40);
    auto damaged = openEnglish(".bin", broken);
    validate(take(damaged.handler->render_thumbnail(damaged, 128)), 128);
}

// ---- Properties ---------------------------------------------------------------------------------------------------
EVE_TEST(dump_properties_of_binary_data) {
    auto doc = openEnglish(".bin", fx::noise(300));
    const auto p = propertiesOf(doc);
    CHECK(p.bytes == 300);
    expectStart(p.comment, L"Binary data | 300 B | Entropy 7.");
    CHECK(p.details.size() == 4);
    CHECK(p.details[0].first == L"Detected type" && p.details[0].second == L"Binary data");
    CHECK(p.details[1].first == L"Size" && p.details[1].second == L"300 bytes");
    CHECK(detail(p, L"Entropy").ends_with(L" bits/byte") && detail(p, L"Entropy").starts_with(L"7."));
    CHECK(detail(p, L"Printable characters").ends_with(L"%"));
    CHECK(p.details[2].first == L"Entropy" && p.details[3].first == L"Printable characters");

    // Above a kilobyte the size comes with its exact byte count
    const auto big = propertiesOf(openEnglish(".bin", fx::noise(5000)));
    CHECK(detail(big, L"Size").ends_with(L"(5,000 bytes)"));
    CHECK(hasDetail(big, L"Entropy") && !hasDetail(big, L"Entropy (first 64 KiB)"));
    // Above the sample it says what the entropy was measured on
    const auto large = propertiesOf(openEnglish(".bin", fx::noise(100000)));
    CHECK(hasDetail(large, L"Entropy (first 64 KiB)") && !hasDetail(large, L"Entropy"));
    CHECK(large.comment.starts_with(L"Binary data | "));
}

EVE_TEST(dump_properties_name_the_detected_format) {
    auto png = openEnglish(".bin", solidPng(8, 8, 0xff0000));
    CHECK(detail(propertiesOf(png), L"Detected type") == L"PNG image");
    auto zip = openEnglish(".dat", packZip({{"a.txt", "hello"}}));
    const auto p = propertiesOf(zip);
    CHECK(detail(p, L"Detected type") == L"ZIP archive" && p.comment.starts_with(L"ZIP archive | "));
    auto json = openEnglish(".dat", buffer(R"({"a": [1, 2, 3], "b": "text"})"));
    const auto q = propertiesOf(json);
    CHECK(q.comment.starts_with(L"JSON data | ") && q.details.at(0).second == L"JSON data");
    CHECK(q.details.at(1).first == L"Size");
}

EVE_TEST(dump_properties_in_french) {
    const auto fr = french();
    const auto doc = openFrench(".bin", fx::noise(300));
    const auto p = propertiesOf(doc);
    const std::wstring binary(fr.text(L"Binary data"));
    expectStart(p.comment, binary + L" | 300 o | Entropie 7,");
    CHECK(detail(p, L"Type d\u00e9tect\u00e9") == binary);
    CHECK(detail(p, L"Taille") == L"300\u00a0octets");
    const auto entropy = detail(p, L"Entropie");
    CHECK(entropy.ends_with(L" bits/octet") && entropy.contains(L','));
    CHECK(detail(p, L"Caract\u00e8res imprimables").ends_with(L"\u00a0%"));

    const auto large = propertiesOf(openFrench(".bin", fx::noise(100000)));
    CHECK(detail(large, L"Taille").contains(L"100\u00a0000\u00a0octets"));
    CHECK(hasDetail(large, L"Entropie (64 premiers Kio)"));
}

// ---- Thumbnails ---------------------------------------------------------------------------------------------------
EVE_TEST(dump_thumbnails_of_binary_data_are_hex_cards) {
    const auto content = fx::noise(5000);
    for (const UINT side : {32u, 48u, 96u, 256u}) {
        const auto doc = openEnglish(".bin", content);
        const auto card = take(doc.handler->render_thumbnail(doc, side));
        validate(card, side);
        CHECK(card.width == side && card.height == side);
    }
    const auto a = openEnglish(".bin", fx::noise(5000, 1)), b = openEnglish(".bin", fx::noise(5000, 2));
    CHECK(!fx::sameBitmap(take(a.handler->render_thumbnail(a, 128)), take(b.handler->render_thumbnail(b, 128))));
    // The name under which the file was opened is in the badge
    const auto exe = openEnglish(".exe", content);
    CHECK(!fx::sameBitmap(take(a.handler->render_thumbnail(a, 128)), take(exe.handler->render_thumbnail(exe, 128))));
    // Light text on a white card, whatever the neighbouring handlers do
    const auto card = take(a.handler->render_thumbnail(a, 128));
    CHECK(fx::luminance(card) > 150);
}

EVE_TEST(dump_thumbnails_of_text_and_empty_files) {
    const auto text = openEnglish(".dat", buffer("first line\nsecond line\nthird line\n"));
    validate(take(text.handler->render_thumbnail(text, 128)), 128);
    const auto empty = fx::emptyFile();
    const auto card = take(empty.handler->render_thumbnail(empty, 128));
    validate(card, 128);
    const auto one = openEnglish(".bin", fx::raw({1, 2, 3}));
    validate(take(one.handler->render_thumbnail(one, 16)), 16);
    for (const auto* content : {"MZ", "PK"}) {
        const auto doc = openEnglish(".bin", buffer(content));
        validate(take(doc.handler->render_thumbnail(doc, 64)), 64);
    }
}

// ---- Hostile input ------------------------------------------------------------------------------------------------
EVE_TEST(dump_hostile_streams_never_crash_the_handler) {
    using Mode = fx::Hostile::Mode;
    for (const size_t allowed : {size_t{1}, size_t{2}})
        for (const auto mode : {Mode::fails, Mode::throws, Mode::shortens, Mode::empties}) {
            auto doc = take(HandlerRegistry{}.open(".bin", std::make_shared<fx::Hostile>(1 << 20, mode, allowed)));
            doc.language = english();
            doc.view = pane;
            // With two reads allowed the profile is built and only the rows beyond the first read fail
            for (const size_t first : {size_t{0}, size_t{40000}, SIZE_MAX}) {
                const auto page = doc.handler->render_preview_page(doc, 256, first);
                if (page) validate(page->bitmap, 900);
                else CHECK(!page.error().message.empty());
                if (allowed == 2 && first != 0 && (mode == Mode::fails || mode == Mode::throws)) CHECK(!page);
            }
            const auto thumbnail = doc.handler->render_thumbnail(doc, 96);
            if (thumbnail) validate(*thumbnail, 96);
            const auto properties = doc.handler->read_properties(doc);
            if (allowed == 2) CHECK(properties && properties->bytes == (1 << 20));
        }
}

EVE_TEST(dump_robust_against_damaged_content) {
    const auto text = fx::prose(3000);
    const auto png = solidPng(16, 16, 0x336699);
    const auto zip = packZip({{"a.txt", "hello"}, {"b.txt", "world"}});
    const auto wide = [] {
        Buffer out{std::byte{0xff}, std::byte{0xfe}};
        for (const wchar_t c : L"text in sixteen bits\nand a second line\n") {
            out.push_back(static_cast<std::byte>(c & 255));
            out.push_back(static_cast<std::byte>(c >> 8));
        }
        return out;
    }();
    fuzz(".bin", fx::noise(2000), 16);
    fuzz(".bin", text, 16);
    fuzz(".bin", png, 16);
    fuzz(".bin", zip, 16);
    fuzz(".dat", wide, 16);
    fuzz(".dat", buffer("id,name\n1,Ann\n2,Bob\n3,Eve\n"), 16);
    fuzz(".exe", fx::peImage(false, 1024), 24);
    fuzz(".dll", fx::peImage(true, 2048), 24);
    fuzz(".eot", fx::eotFont(512), 24);
    fuzz(".eot_", fx::eotFont(512), 24, 3);
}

// ---- Registration -------------------------------------------------------------------------------------------------
EVE_TEST(dump_registry_claims_data_programs_and_fonts) {
    constexpr std::string_view expected[]{".dat", ".bin", ".exe", ".dll", ".sys", ".ocx",
                                          ".scr", ".cpl", ".efi", ".drv", ".eot", ".eot_"};
    const HandlerRegistry registry{};
    const auto* handler = registry.lookup(".bin");
    CHECK(handler && handler->name() == "DataDumpHandler");
    CHECK(std::ranges::equal(handler->extensions(), expected));
    CHECK(handler->range_read() && handler->probe(".bin", {}) && handler->probe(".exe", fx::noise(8)));
    const auto content = fx::noise(64);
    for (const auto extension : expected) {
        CHECK(registry.lookup(extension) == handler);
        std::string upper(extension);
        for (auto& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        for (const auto& name : {std::string(extension), upper}) {
            const auto doc = take(registry.open(name, take(IByteStream::fromMemory(content))));
            CHECK(doc.handler == handler);
        }
    }
    // What Windows draws itself stays out of this handler
    for (const auto extension : {".txt", ".png", ".ttf", ".otf", ".woff"}) CHECK(registry.lookup(extension) != handler);
}

EVE_TEST(dump_translations_cover_every_text_it_shows) {
    std::set<std::wstring_view> keys;
    for (const auto& [english, translated] : Language::translations()) keys.insert(english);
    for (const auto name : dump::kindNames())
        if (!keys.contains(name)) throw std::runtime_error("untranslated format name: " + narrow(name));
    for (const auto key : {L"Detected", L"Detected type", L"Unknown format", L"Entropy", L"Entropy (first 64 KiB)",
                           L"bits/byte", L"Printable", L"Printable characters", L"Looks compressed or encrypted",
                           L"Mostly empty or repetitive", L"Offset", L"Decoded text", L"Hex dump", L"This file is empty",
                           L"Binary data", L"Empty", L"Size", L"Encoding", L"partial", L"more rows", L"byte", L"bytes"})
        if (!keys.contains(key)) throw std::runtime_error("untranslated text: " + narrow(key));
    const auto fr = french();
    for (const auto key : {L"Detected type", L"Hex dump", L"Offset", L"Decoded text", L"Entropy", L"Embedded OpenType font",
                           L"Windows DLL", L"This file is empty", L"Printable characters"})
        CHECK(fr.text(key) != key);
}
}
