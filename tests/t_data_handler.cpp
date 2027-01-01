#include "t_data_db.h"

// The data handler seen from outside, as the Shell drives it: registration, the probe that keeps Explorer's default
// behaviour for foreign ".db" files, thumbnails, the scrolling preview, the parse-once cache and robustness.
using namespace tests;
using namespace tests::sq;
namespace fx = tests::fixtures;

namespace {
using Clock = std::chrono::steady_clock;

constexpr const char* mismatch = "Content does not match extension";

const Buffer& smallDb() {
    static const Buffer file = blob(fx::sqSmall);
    return file;
}
Buffer withBytes(Buffer file, size_t at, std::initializer_list<uint8_t> values) {
    for (const auto v : values) file.at(at++) = by(v);
    return file;
}
// Opens and renders everything the Shell asks for; failing is fine, crashing and invalid bitmaps are not.
void survives(const char* ext, const Buffer& file) {
    auto stream = IByteStream::fromMemory(file);
    if (!stream) return;
    auto doc = HandlerRegistry{}.open(ext, *stream);
    if (!doc) return;
    doc->language = english();
    (void)doc->handler->read_properties(*doc);
    if (auto thumbnail = doc->handler->render_thumbnail(*doc, 128)) validate(*thumbnail, 128);
    if (auto page = doc->handler->render_preview_page(*doc, 256, 0)) validate(page->bitmap, 256);
}
}

EVE_TEST(data_handler_is_registered_for_every_extension) {
    const HandlerRegistry registry;
    for (const auto* ext : {".sqlite", ".sqlite3", ".db", ".parquet"}) {
        const auto* handler = registry.lookup(ext);
        CHECK(handler);
        EQ(handler->name(), "DataFileHandler");
        CHECK(handler->range_read());
        CHECK(!HandlerRegistry::blocked(ext));
    }
    CHECK(registry.lookup(".sqlite") == registry.lookup(".parquet"));
    CHECK(registry.lookup(".sqlite") == registry.lookup(".db"));
}

EVE_TEST(data_handler_probe_refuses_files_that_are_not_sqlite) {
    // Thumbs.db and other OLE2 compound documents share the extension.
    Buffer ole(8192);
    const uint8_t signature[]{0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    for (size_t i = 0; i < sizeof signature; ++i) ole[i] = by(signature[i]);
    put(ole, 24, 0x003E, 2);
    put(ole, 26, 0x0003, 2);
    EQ(refusal(".db", ole), mismatch);

    // Random bytes, and a LevelDB-like table: data blocks and the 0xdb4775248b80fb57 footer magic.
    Buffer noise(8192);
    std::mt19937 rng(11);
    for (auto& b : noise) b = by(rng());
    EQ(refusal(".db", noise), mismatch);
    Buffer level = buffer(pattern(4096));
    const uint8_t footer[]{0x57, 0xfb, 0x80, 0x8b, 0x24, 0x75, 0x47, 0xdb};
    level.insert(level.end(), reinterpret_cast<const std::byte*>(footer), reinterpret_cast<const std::byte*>(footer) + 8);
    EQ(refusal(".db", level), mismatch);

    // The magic must be complete: "SQLite format 2", a missing NUL and another text are all refused.
    EQ(refusal(".sqlite", withBytes(smallDb(), 14, {'2'})), mismatch);
    EQ(refusal(".sqlite", withBytes(smallDb(), 15, {'X'})), mismatch);
    EQ(refusal(".sqlite", withBytes(smallDb(), 0, {'s'})), mismatch);
    EQ(refusal(".sqlite3", buffer("SQLite format 3 but not really, and long enough to be 100 bytes of something..."
                                  "........................................")), mismatch);

    // Other formats under a database extension.
    EQ(refusal(".db", buffer("PAR1" + std::string(200, 'x'))), mismatch);
    EQ(refusal(".sqlite", buffer("<?xml version=\"1.0\"?>" + std::string(200, ' '))), mismatch);
    EQ(refusal(".sqlite", buffer(std::string(4096, '\0'))), mismatch);

    // A real database is accepted under all three extensions.
    for (const auto* ext : {".sqlite", ".sqlite3", ".db"}) EQ(refusal(ext, smallDb()), "");
}

EVE_TEST(data_handler_probe_checks_the_page_size_and_the_length) {
    // Page sizes: powers of two from 512 to 32768, and the raw value 1 standing for 65536.
    for (const uint32_t raw : {512u, 1024u, 2048u, 4096u, 8192u, 16384u, 32768u, 1u})
        EQ(refusal(".db", withBytes(smallDb(), 16, {uint8_t(raw >> 8), uint8_t(raw)})), "");
    for (const uint32_t raw : {0u, 2u, 256u, 511u, 513u, 1000u, 3000u, 65535u})
        EQ(refusal(".db", withBytes(smallDb(), 16, {uint8_t(raw >> 8), uint8_t(raw)})), mismatch);
    // Fewer than 100 bytes cannot hold the header.
    auto shortFile = smallDb();
    shortFile.resize(99);
    EQ(refusal(".db", shortFile), mismatch);
    shortFile = smallDb();
    shortFile.resize(100);
    EQ(refusal(".db", shortFile), "");
}

EVE_TEST(data_handler_accepted_but_damaged_files_fail_without_crashing) {
    // The magic and page size pass the probe, the rest of the header does not.
    const std::vector<std::pair<size_t, uint8_t>> damage{{21, 0}, {22, 31}, {23, 0}, {59, 9}, {57, 9}};
    for (const auto& [at, value] : damage) {
        auto doc = open(".db", withBytes(smallDb(), at, {value}));
        CHECK(!doc.handler->read_properties(doc));
        CHECK(!doc.handler->render_thumbnail(doc, 128));
        CHECK(!doc.handler->render_preview_page(doc, 256, 0));
    }
    // A header alone: no pages behind it.
    auto headerOnly = smallDb();
    headerOnly.resize(100);
    auto doc = open(".sqlite", headerOnly);
    doc.language = english();
    if (auto p = doc.handler->read_properties(doc)) EQ(p->bytes, 100);
    if (auto page = doc.handler->render_preview_page(doc, 256, 0)) validate(page->bitmap, 256);
}

EVE_TEST(data_handler_renders_valid_bitmaps_at_every_size) {
    const auto& file = smallDb();
    for (const UINT side : {16u, 24u, 32u, 48u, 64u, 96u, 111u, 112u, 128u, 192u, 256u, 512u}) {
        auto doc = openStream(".sqlite", memory(file));
        const auto thumbnail = take(doc.handler->render_thumbnail(doc, side));
        validate(thumbnail, side);
        CHECK(colors(thumbnail) > 2);
    }
    for (const UINT side : {64u, 96u, 128u, 256u, 400u, 512u, 1024u}) {
        auto doc = openStream(".sqlite", memory(file));
        const auto page = take(doc.handler->render_preview_page(doc, side, 0));
        validate(page.bitmap, side);
        CHECK(colors(page.bitmap) > 8);
        EQ(page.first, 0);
    }
    // render_preview is the first page.
    auto doc = openStream(".sqlite", memory(file));
    const auto preview = take(doc.handler->render_preview(doc, 256));
    const auto first = take(doc.handler->render_preview_page(doc, 256, 0));
    CHECK(sameBits(preview, first.bitmap));
}

EVE_TEST(data_handler_thumbnails_follow_content_and_extension) {
    const auto render = [](const char* ext, const Buffer& file, UINT side = 256) {
        auto doc = openStream(ext, memory(file));
        return take(doc.handler->render_thumbnail(doc, side));
    };
    const auto multi = blob(fx::sqMulti);
    const auto a = render(".sqlite", smallDb()), again = render(".sqlite", smallDb());
    CHECK(sameBits(a, again));                                              // deterministic
    CHECK(!sameBits(a, render(".sqlite", multi)));                          // other tables
    CHECK(!sameBits(a, render(".db", smallDb())));                          // other extension badge
    CHECK(!sameBits(render(".sqlite", smallDb(), 96), render(".db", smallDb(), 96)));
    // A database without tables still has a card, and not the same as one with tables.
    Db empty(4096);
    const auto none = empty.finish();
    const auto card = render(".sqlite", none);
    validate(card, 256);
    CHECK(!sameBits(card, a));
    // Many tables: the card lists the first five and hints at the rest; it still renders.
    Db wide(1024);
    for (int i = 0; i < 40; ++i) wide.addTable(std::format("table_{:02}", i), "CREATE TABLE x(a)", {{1, {I(i)}}});
    validate(render(".sqlite", wide.finish()), 256);
}

EVE_TEST(data_handler_preview_scrolls_clamps_and_keeps_its_cache) {
    const auto file = numbered(4096, 300);
    for (const UINT side : {256u, 512u}) {
        const auto stream = std::make_shared<SlowStream>(file);
        auto doc = openStream(".sqlite", stream);
        const auto& handler = *doc.handler;
        const auto top = take(handler.render_preview_page(doc, side, 0));
        const size_t lines = reportOf(file, english(), dv::charsPerLine(side, true)).lines.size();
        EQ(top.first, 0);
        CHECK(top.visible > 3 && top.visible < lines);
        EQ(top.total, lines);                       // more lines than fit: the total is reported
        validate(top.bitmap, side);
        const auto reads = stream->reads;

        // Any first line inside the list scrolls to it; pages differ from each other.
        const auto mid = take(handler.render_preview_page(doc, side, 5));
        EQ(mid.first, 5);
        EQ(mid.visible, top.visible);
        EQ(mid.total, lines);
        CHECK(!sameBits(mid.bitmap, top.bitmap));
        const auto next = take(handler.render_preview_page(doc, side, 6));
        CHECK(!sameBits(next.bitmap, mid.bitmap));

        // Past the end it clamps so that the last line is the last row of the report.
        const auto last = take(handler.render_preview_page(doc, side, 100000));
        EQ(last.first + last.visible, lines);
        EQ(last.total, lines);
        CHECK(last.first > 0 && last.first < 100000);
        const auto edge = take(handler.render_preview_page(doc, side, last.first));
        CHECK(sameBits(edge.bitmap, last.bitmap));
        const auto beyond = take(handler.render_preview_page(doc, side, last.first + 1));
        EQ(beyond.first, last.first);
        CHECK(sameBits(beyond.bitmap, last.bitmap));
        const auto before = take(handler.render_preview_page(doc, side, last.first - 1));
        EQ(before.first, last.first - 1);
        CHECK(!sameBits(before.bitmap, last.bitmap));
        CHECK(!sameBits(last.bitmap, top.bitmap));

        // Scrolling re-renders from the parsed structure and reads nothing.
        EQ(stream->reads, reads);
    }
}

EVE_TEST(data_handler_short_reports_do_not_scroll) {
    auto doc = openStream(".sqlite", memory(blob(fx::sqFts)));
    const auto page = take(doc.handler->render_preview_page(doc, 512, 0));
    EQ(page.first, 0);
    EQ(page.total, 0);                  // everything fits: the host keeps its scrollbar away
    const auto asked = take(doc.handler->render_preview_page(doc, 512, 40));
    EQ(asked.first, 0);
    CHECK(sameBits(asked.bitmap, page.bitmap));
}

EVE_TEST(data_handler_parses_once_and_upgrades_the_glance) {
    const auto stream = std::make_shared<SlowStream>(numbered(4096, 400));
    auto doc = openStream(".sqlite", stream);
    const auto& handler = *doc.handler;
    const auto opened = stream->reads;
    const auto properties = take(handler.read_properties(doc));
    const auto afterProperties = stream->reads;
    CHECK(afterProperties > opened);
    take(handler.render_thumbnail(doc, 256));
    EQ(stream->reads, afterProperties);             // the thumbnail reuses the glance
    take(handler.render_preview_page(doc, 512, 0));
    const auto afterPreview = stream->reads;
    CHECK(afterPreview > afterProperties);          // the preview needs the sample rows
    take(handler.render_preview_page(doc, 512, 7));
    take(handler.render_preview(doc, 300));
    take(handler.render_thumbnail(doc, 128));
    EQ(take(handler.read_properties(doc)).comment, properties.comment);
    EQ(stream->reads, afterPreview);

    // The glance has no sample rows, the preview has: the property list agrees in both.
    EQ(properties.columns, 3);
    EQ(properties.lines, 400);
    EQ(properties.bytes, stream->size());
    EQ(detail(properties, L"Database tables"), L"1");
}

EVE_TEST(data_handler_french_render_differs_from_english) {
    const auto& file = smallDb();
    auto en = openStream(".sqlite", memory(file), "en");
    auto fr = openStream(".sqlite", memory(file), "fr");
    const auto e = take(en.handler->render_preview_page(en, 512, 0));
    const auto f = take(fr.handler->render_preview_page(fr, 512, 0));
    CHECK(!sameBits(e.bitmap, f.bitmap));
    validate(f.bitmap, 512);
    CHECK(!sameBits(take(en.handler->render_thumbnail(en, 256)), take(fr.handler->render_thumbnail(fr, 256))));
    // "SQLite database" is translated in a shared table, so the French text is looked up rather than spelled out.
    EQ(propertiesOf(fr).comment, std::format(L"{} — 3 tables · 7 lignes", french().text(L"SQLite database")));
    // The French report is written in French from the title down to the row counts.
    const auto report = eve::data::sqliteReport(readDb(file), french(), 120);
    EQ(narrow(report.title), "SQLite · GeoPackage");
    EQ(narrow(report.subtitle), "3 tables · 7 lignes");
    Db plain(4096);
    plain.addTable("t", "CREATE TABLE t(a)", {{1, {I(1)}}});
    const auto plainFile = plain.finish();
    EQ(eve::data::sqliteReport(readDb(plainFile), french(), 120).title, std::wstring(french().text(L"SQLite database")));
    EQ(narrow(eve::data::sqliteReport(readDb(plainFile), english(), 120).title), "SQLite database");
}

EVE_TEST(data_handler_wide_and_hostile_content_renders) {
    // 60 columns of long names with long texts, bidirectional controls, emoji and embedded NULs.
    Db db(4096);
    std::string sql = "CREATE TABLE wide(";
    Row row;
    for (int i = 0; i < 60; ++i) {
        sql += (i ? ", " : "") + std::string("column_with_a_long_name_") + std::to_string(i) + " TEXT";
        row.push_back(T(std::string(300, char('a' + i % 26)) + "\xE2\x80\xAE" "rtl\xE2\x80\xAC \xF0\x9F\x98\x80"));
    }
    sql += ")";
    Rows rows;
    for (int r = 1; r <= 30; ++r) rows.push_back({r, row});
    db.addTable("wide", sql, rows);
    db.addTable("emoji \xF0\x9F\x98\x80 \xE2\x80\xAE" "table", "CREATE TABLE \"emoji \xF0\x9F\x98\x80 \xE2\x80\xAE" "table\"(a)",
                {{1, {T(std::string("nul\0inside", 10))}}, {2, {B(std::string(5000, '\x7f'))}}});
    const auto file = db.finish();
    for (const UINT side : {128u, 256u, 512u, 1024u}) {
        auto doc = openStream(".db", memory(file));
        const auto thumbnail = take(doc.handler->render_thumbnail(doc, side));
        validate(thumbnail, side);
        const auto page = take(doc.handler->render_preview_page(doc, side, 0));
        validate(page.bitmap, side);
        CHECK(colors(page.bitmap) > 8);
    }
    const auto report = reportOf(file);
    for (const auto& line : flat(report))
        for (const char c : line) CHECK(static_cast<unsigned char>(c) >= 0x20 || c == '\t');     // no control characters reach the screen
}

EVE_TEST(data_handler_slow_storage_gives_a_bounded_answer) {
    const auto file = numbered(512, 25000);
    const auto stream = std::make_shared<SlowStream>(file, std::chrono::milliseconds(60));
    auto doc = openStream(".sqlite", stream);
    const auto start = Clock::now();
    const auto properties = take(doc.handler->read_properties(doc));
    const auto thumbnail = take(doc.handler->render_thumbnail(doc, 256));
    const auto page = take(doc.handler->render_preview_page(doc, 512, 0));
    const auto elapsed = Clock::now() - start;
    CHECK(elapsed < std::chrono::seconds(4));
    validate(thumbnail, 256);
    validate(page.bitmap, 512);
    EQ(detail(properties, L"Database tables"), L"1");
    // The count is cut short by the budget and says so.
    CHECK(hasDetail(properties, L"Rows"));
    CHECK(detail(properties, L"Rows").starts_with(L"~"));
    CHECK(stream->requested < file.size() / 2);     // the whole file is never read for a glance and a page
}

EVE_TEST(data_handler_survives_truncation_at_every_sixteenth) {
    const std::vector<std::pair<const char*, Buffer>> samples{
        {".sqlite", blob(fx::sqSmall)}, {".db", blob(fx::sqMulti)}, {".sqlite3", blob(fx::sqUtf16le)},
        {".sqlite", blob(fx::sqUtf16be)}, {".db", blob(fx::sqWal)}, {".sqlite", blob(fx::sqFts)},
        {".sqlite", numbered(512, 2500)}};
    for (const auto& [ext, file] : samples)
        for (size_t k = 0; k <= 16; ++k) {
            auto cut = file;
            cut.resize(file.size() * k / 16);
            survives(ext, cut);
        }
}

EVE_TEST(data_handler_fuzz_sqlite_files) {
    fuzz(".sqlite", smallDb(), 96);
    fuzz(".db", blob(fx::sqMulti), 96);
    fuzz(".sqlite3", blob(fx::sqUtf16le), 48, 3);
    fuzz(".sqlite", blob(fx::sqUtf16be), 48, 4);
    fuzz(".db", blob(fx::sqWal), 48, 5);
    fuzz(".sqlite", blob(fx::sqFts), 48, 6);
    fuzz(".sqlite", numbered(512, 1200), 48, 8);
    fuzz(".db", numbered(4096, 40, 3), 48, 9);
}
