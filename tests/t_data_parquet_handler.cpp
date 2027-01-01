#include "t_data_pq.h"

// The data handler seen from outside for Parquet files, as the Shell drives it: the probe that leaves other content
// under ".parquet" and Parquet content under database extensions alone, damaged files, thumbnails, the scrolling
// preview, the parse-once cache and robustness against truncation and random damage.
using namespace tests;
using namespace tests::sq;
using namespace tests::pq;
namespace fx = tests::fixtures;

namespace {
constexpr const char* mismatch = "Content does not match extension";

const std::vector<std::pair<const char*, const fixtures::Blob*>>& allFixtures() {
    static const std::vector<std::pair<const char*, const fixtures::Blob*>> list{
        {"pqPlain", &fx::pqPlain},     {"pqDict", &fx::pqDict},       {"pqSnappy", &fx::pqSnappy},   {"pqGzip", &fx::pqGzip},
        {"pqZstd", &fx::pqZstd},       {"pqLz4", &fx::pqLz4},         {"pqBrotli", &fx::pqBrotli},   {"pqSnappyDict", &fx::pqSnappyDict},
        {"pqLogical", &fx::pqLogical}, {"pqInt96", &fx::pqInt96},     {"pqNested", &fx::pqNested},   {"pqGroups", &fx::pqGroups},
        {"pqPages", &fx::pqPages},     {"pqV2", &fx::pqV2},           {"pqDelta", &fx::pqDelta},     {"pqDeltaV2", &fx::pqDeltaV2},
        {"pqMeta", &fx::pqMeta},       {"pqEmpty", &fx::pqEmpty}};
    return list;
}

// `columns` required INT32 columns of three rows: a long schema, a long statistics grid, a report taller than a preview.
Buffer wideFile(int columns) {
    Table t;
    t.rows = 3;
    for (int i = 0; i < columns; ++i) {
        PageSpec p;
        p.values = 3;
        p.body = plain<int32_t>({i, i + 1, i + 2});
        t.column(leaf("column_" + std::to_string(i), dpq::Type::int32, 0), page(p), 3);
    }
    return t.file();
}
// `columns` required INT32 columns of 75,000 values, each one a single 300 KB page: every chunk costs reads of its own
// and is far apart from the others, like the columns of a real file.
Buffer heavyFile(int columns) {
    constexpr int count = 75000;
    Table t;
    t.rows = count;
    for (int i = 0; i < columns; ++i) {
        std::vector<int32_t> values(count);
        for (int r = 0; r < count; ++r) values[static_cast<size_t>(r)] = i * 1000 + r;
        PageSpec p;
        p.values = count;
        p.body = plain(values);
        t.column(leaf("heavy_" + std::to_string(i), dpq::Type::int32, 0), page(p), count);
    }
    return t.file();
}
Buffer withTail(Buffer file, size_t fromEnd, std::initializer_list<uint8_t> values) {
    size_t at = file.size() - fromEnd;
    for (const auto v : values) file.at(at++) = by(v);
    return file;
}
// Opens and renders everything the Shell asks for; failing is fine, crashing and invalid bitmaps are not.
void survives(const Buffer& file, const char* ext = ".parquet") {
    auto stream = IByteStream::fromMemory(file);
    if (!stream) return;
    auto doc = HandlerRegistry{}.open(ext, *stream);
    if (!doc) return;
    doc->language = english();
    (void)doc->handler->read_properties(*doc);
    if (auto card = doc->handler->render_thumbnail(*doc, 128)) validate(*card, 128);
    if (auto shown = doc->handler->render_preview_page(*doc, 256, 0)) validate(shown->bitmap, 256);
}
std::string errorOf(const Buffer& file, const char* what = "properties") {
    auto doc = openStream(".parquet", memory(file));
    if (std::string_view(what) == "thumbnail") {
        const auto r = doc.handler->render_thumbnail(doc, 128);
        return r ? std::string{} : r.error().message;
    }
    if (std::string_view(what) == "preview") {
        const auto r = doc.handler->render_preview_page(doc, 256, 0);
        return r ? std::string{} : r.error().message;
    }
    const auto r = doc.handler->read_properties(doc);
    return r ? std::string{} : r.error().message;
}
}

EVE_TEST(data_handler_parquet_probe_reads_the_magic_of_the_head) {
    const auto parquet = blob(fx::pqPlain);
    EQ(refusal(".parquet", parquet), "");
    // Parquet content is only for Parquet: the database extensions and others leave it to Explorer.
    for (const auto* ext : {".sqlite", ".sqlite3", ".db"}) EQ(refusal(ext, parquet), mismatch);
    // Other content under ".parquet".
    EQ(refusal(".parquet", blob(fx::sqSmall)), mismatch);
    EQ(refusal(".parquet", buffer("PAR2" + std::string(200, 'x'))), mismatch);
    EQ(refusal(".parquet", buffer("par1" + std::string(200, 'x'))), mismatch);
    EQ(refusal(".parquet", buffer(" PAR1" + std::string(200, 'x'))), mismatch);
    EQ(refusal(".parquet", buffer(std::string(4096, '\0'))), mismatch);
    EQ(refusal(".parquet", buffer("PAR")), mismatch);
    EQ(refusal(".parquet", buffer("<?xml version=\"1.0\"?>" + std::string(100, ' '))), mismatch);
    Buffer noise(8192);
    std::mt19937 rng(21);
    for (auto& b : noise) b = by(rng());
    EQ(refusal(".parquet", noise), mismatch);
    // The probe only sees the head: a file that starts like Parquet is opened, and fails later with its own message.
    EQ(refusal(".parquet", buffer("PAR1")), "");
    EQ(refusal(".parquet", buffer("PAR1" + std::string(100, 'x'))), "");
    // Only the head is looked at: a PAR1 file is accepted whatever follows it.
    auto damaged = parquet;
    for (size_t i = 4; i < damaged.size(); ++i) damaged[i] = by(0xAA);
    EQ(refusal(".parquet", damaged), "");
    // The handler lists every extension once.
    for (const auto* ext : {".parquet", ".sqlite", ".sqlite3", ".db"}) CHECK(HandlerRegistry{}.lookup(ext) != nullptr);
}

EVE_TEST(data_handler_parquet_damaged_files_fail_with_their_own_message) {
    const auto good = blob(fx::pqPlain);
    EQ(errorOf(good), "");
    // Too short to hold the magic, a length and the magic.
    EQ(errorOf(buffer("PAR1")), "Not a Parquet file");
    EQ(errorOf(buffer("PAR1PAR1PAR1")), "Invalid Parquet footer");         // 12 bytes: footer length 0x31524150
    EQ(errorOf(buffer("PAR1" + std::string(7, 'x'))), "Not a Parquet file");
    // The closing magic is missing or damaged.
    EQ(errorOf(withTail(good, 1, {'2'})), "Not a Parquet file");
    EQ(errorOf(withTail(good, 4, {'p', 'a', 'r', '1'})), "Not a Parquet file");
    auto cut = good;
    cut.resize(good.size() - 4);
    EQ(errorOf(cut), "Not a Parquet file");
    // The footer length is zero, larger than the file, or above the 16 MiB limit.
    EQ(errorOf(withTail(good, 8, {0, 0, 0, 0})), "Invalid Parquet footer");
    EQ(errorOf(withTail(good, 8, {0xff, 0xff, 0xff, 0x7f})), "Invalid Parquet footer");
    EQ(errorOf(withTail(good, 8, {0xff, 0xff, 0xff, 0xff})), "Invalid Parquet footer");
    EQ(errorOf(withTail(good, 8, {0x01, 0x00, 0x00, 0x01})), "Invalid Parquet footer");      // 16 MiB + 1
    const auto footerLength = static_cast<uint32_t>(take(dpq::read(*memory(good))).footerSize);
    auto longer = good;
    put(longer, good.size() - 8, footerLength + 1, 4);       // one stray byte in front of the footer
    const auto stray = errorOf(longer);
    CHECK(stray.empty() || stray == "Invalid Parquet footer");
    // A footer that is not Thrift at all.
    auto garbage = good;
    for (size_t i = good.size() - 8 - footerLength; i < good.size() - 8; ++i) garbage[i] = by(0xAB);
    EQ(errorOf(garbage), "Invalid Parquet footer");
    // Every entry point reports the same damage; none of them crashes.
    EQ(errorOf(garbage, "thumbnail"), "Invalid Parquet footer");
    EQ(errorOf(garbage, "preview"), "Invalid Parquet footer");
    // A file whose body is destroyed but whose footer is intact still describes itself; its rows are marked, not invented.
    auto hollow = good;
    for (size_t i = 4; i < good.size() - 8 - footerLength; ++i) hollow[i] = by(0xAB);
    EQ(errorOf(hollow), "");
    EQ(errorOf(hollow, "preview"), "");
}

EVE_TEST(data_handler_parquet_renders_valid_bitmaps_at_every_size) {
    for (const auto& [name, f] : allFixtures()) {
        const auto file = blob(*f);
        for (const UINT side : {16u, 32u, 64u, 111u, 112u, 256u, 512u}) {
            auto doc = openStream(".parquet", memory(file));
            const auto thumbnail = take(doc.handler->render_thumbnail(doc, side));
            validate(thumbnail, side);
            if (side >= 32) CHECK(colors(thumbnail) > 2);
        }
        for (const UINT side : {64u, 256u, 1024u}) {
            auto doc = openStream(".parquet", memory(file));
            const auto shown = take(doc.handler->render_preview_page(doc, side, 0));
            validate(shown.bitmap, side);
            CHECK(colors(shown.bitmap) > 8);
            EQ(shown.first, 0);
        }
    }
    auto doc = openStream(".parquet", memory(blob(fx::pqPlain)));
    CHECK(sameBits(take(doc.handler->render_preview(doc, 256)), take(doc.handler->render_preview_page(doc, 256, 0)).bitmap));
}

EVE_TEST(data_handler_parquet_thumbnails_follow_the_content) {
    const auto render = [](const char* ext, const Buffer& file, UINT side = 256) {
        auto doc = openStream(ext, memory(file));
        return take(doc.handler->render_thumbnail(doc, side));
    };
    const auto plainFile = blob(fx::pqPlain);
    const auto a = render(".parquet", plainFile);
    CHECK(sameBits(a, render(".parquet", plainFile)));                                  // deterministic
    CHECK(!sameBits(a, render(".parquet", blob(fx::pqDict))));                          // other columns
    CHECK(!sameBits(a, render(".parquet", blob(fx::pqNested))));
    CHECK(!sameBits(a, render(".parquet", blob(fx::pqEmpty))));
    CHECK(!sameBits(a, render(".parquet", wideFile(40))));                              // more columns than the card lists
    // A Parquet card is not a database card.
    Db db(4096);
    db.addTable("id", "CREATE TABLE id(a)", {{1, {I(1)}}});
    CHECK(!sameBits(a, render(".sqlite", db.finish())));
    // Hundreds of columns still produce a picture of the same size.
    validate(render(".parquet", wideFile(400)), 256);
    validate(render(".parquet", wideFile(400), 64), 64);
}

EVE_TEST(data_handler_parquet_preview_scrolls_clamps_and_keeps_its_cache) {
    const auto file = wideFile(300);
    for (const UINT side : {256u, 512u}) {
        const auto stream = std::make_shared<SlowStream>(file);
        auto doc = openStream(".parquet", stream);
        const auto& handler = *doc.handler;
        const auto top = take(handler.render_preview_page(doc, side, 0));
        const auto meta = take(dpq::read(*memory(file)));
        const auto rows = dpq::sample(*memory(file), meta, sampling());
        const size_t lines = eve::data::parquetReport(meta, &rows, english(), dv::charsPerLine(side, true)).lines.size();
        EQ(top.first, 0);
        CHECK(top.visible > 3 && top.visible < lines);
        EQ(top.total, lines);
        validate(top.bitmap, side);
        const auto reads = stream->reads;

        const auto mid = take(handler.render_preview_page(doc, side, 5));
        EQ(mid.first, 5);
        EQ(mid.visible, top.visible);
        CHECK(!sameBits(mid.bitmap, top.bitmap));
        CHECK(!sameBits(take(handler.render_preview_page(doc, side, 6)).bitmap, mid.bitmap));
        // A page in the statistics grid, far below the schema.
        const auto deep = take(handler.render_preview_page(doc, side, 350));
        EQ(deep.first, 350);
        CHECK(!sameBits(deep.bitmap, mid.bitmap));

        const auto last = take(handler.render_preview_page(doc, side, 1000000));
        EQ(last.first + last.visible, lines);
        CHECK(last.first > 350 && last.first < 1000000);
        CHECK(sameBits(take(handler.render_preview_page(doc, side, last.first)).bitmap, last.bitmap));
        const auto beyond = take(handler.render_preview_page(doc, side, last.first + 1));
        EQ(beyond.first, last.first);
        CHECK(sameBits(beyond.bitmap, last.bitmap));
        const auto before = take(handler.render_preview_page(doc, side, last.first - 1));
        EQ(before.first, last.first - 1);
        CHECK(!sameBits(before.bitmap, last.bitmap));
        EQ(stream->reads, reads);                // scrolling re-renders from the parsed structure
    }
}

EVE_TEST(data_handler_parquet_short_reports_do_not_scroll) {
    auto doc = openStream(".parquet", memory(blob(fx::pqInt96)));
    const auto only = take(doc.handler->render_preview_page(doc, 1024, 0));
    EQ(only.first, 0);
    EQ(only.total, 0);
    const auto asked = take(doc.handler->render_preview_page(doc, 1024, 40));
    EQ(asked.first, 0);
    CHECK(sameBits(asked.bitmap, only.bitmap));
}

EVE_TEST(data_handler_parquet_a_glance_reads_the_footer_and_the_preview_reads_the_pages) {
    const auto stream = std::make_shared<SlowStream>(heavyFile(12));
    auto doc = openStream(".parquet", stream);
    const auto& handler = *doc.handler;
    const auto properties = take(handler.read_properties(doc));
    take(handler.render_thumbnail(doc, 256));
    take(handler.render_thumbnail(doc, 64));
    const auto glanceReads = stream->reads;
    CHECK(stream->requested < 400 * 1024);                  // the probe and the footer: not one of the 3.6 MB of pages
    EQ(properties.columns, 12);
    EQ(properties.lines, 75000);
    EQ(properties.bytes, stream->size());
    EQ(detail(properties, L"Row groups"), L"1");
    EQ(properties.comment, L"Parquet file — 12 columns · 75,000 rows");

    // The preview needs the first rows, so the pages are read now, once.
    const auto top = take(handler.render_preview_page(doc, 512, 0));
    const auto previewReads = stream->reads;
    CHECK(previewReads > glanceReads);
    CHECK(stream->requested > 3 * 1024 * 1024);
    take(handler.render_preview_page(doc, 512, 7));
    take(handler.render_preview_page(doc, 512, 1000));
    take(handler.render_preview(doc, 300));
    take(handler.render_thumbnail(doc, 128));
    EQ(take(handler.read_properties(doc)).comment, properties.comment);
    EQ(stream->reads, previewReads);                        // everything after that comes from the parsed structure
    validate(top.bitmap, 512);

    // The first rows really are the first 20 of every column.
    const auto meta = take(dpq::read(*stream));
    const auto rows = dpq::sample(*stream, meta, sampling());
    EQ(rows.count, 20);
    EQ(rows.fields.size(), 12);
    EQ(rows.fields.at(0).values.at(19).integer, 19);
    EQ(rows.fields.at(11).values.at(0).integer, 11000);
}

EVE_TEST(data_handler_parquet_french_render_differs_from_english) {
    const auto file = blob(fx::pqLogical);
    auto en = openStream(".parquet", memory(file), "en");
    auto fr = openStream(".parquet", memory(file), "fr");
    const auto e = take(en.handler->render_preview_page(en, 512, 0));
    const auto f = take(fr.handler->render_preview_page(fr, 512, 0));
    CHECK(!sameBits(e.bitmap, f.bitmap));
    validate(f.bitmap, 512);
    CHECK(!sameBits(take(en.handler->render_thumbnail(en, 256)), take(fr.handler->render_thumbnail(fr, 256))));
    EQ(propertiesOf(fr).comment, L"Fichier Parquet — 16 colonnes · 3 lignes");
    EQ(propertiesOf(en).comment, L"Parquet file — 16 columns · 3 rows");
}

EVE_TEST(data_handler_parquet_wide_and_hostile_content_renders) {
    // Long names, control characters, bidirectional overrides, emoji and a 5,000-character text in a value.
    Table t;
    t.rows = 2;
    const std::string hostile = "a\x01\x02\t\xE2\x80\xAE" "rtl\xE2\x80\xAC \xF0\x9F\x98\x80 " + std::string(5000, 'w');
    PageSpec p;
    p.values = 2;
    p.body = plainBytes({hostile, std::string("nul\0inside", 10)});
    t.column(leaf(std::string(300, 'n') + "\xE2\x80\xAE" "name", dpq::Type::byteArray, 0, 0), page(p), 2);
    t.info.keyValues = {{std::string(500, 'k'), std::string(5000, 'v')}, {"ctrl\x01", "line one\nline two\r\nline three"}};
    t.info.createdBy = "writer \xE2\x80\xAE with a long name " + std::string(400, 'c');
    const auto file = t.file();
    for (const UINT side : {128u, 256u, 512u, 1024u}) {
        auto doc = openStream(".parquet", memory(file));
        validate(take(doc.handler->render_thumbnail(doc, side)), side);
        const auto shown = take(doc.handler->render_preview_page(doc, side, 0));
        validate(shown.bitmap, side);
        CHECK(colors(shown.bitmap) > 8);
    }
    const auto d = decode(file);
    const auto lines = flat(eve::data::parquetReport(d.meta, &d.rows, english(), 120));
    for (const auto& line : lines)
        for (const char c : line) CHECK(static_cast<unsigned char>(c) >= 0x20 || c == '\t');   // no control characters reach the screen
    // The hostile text is cut to what a cell can show, with an ellipsis.
    const auto cell = cellAt(d, 0, 0);
    CHECK(cell.size() <= 125 && cell.back() == L'…');
}

EVE_TEST(data_handler_parquet_slow_storage_gives_a_bounded_answer) {
    const auto file = heavyFile(12);
    const auto stream = std::make_shared<SlowStream>(file, std::chrono::milliseconds(60));
    const auto meta = take(dpq::read(*stream));
    dpq::SampleOptions tight;
    tight.time = std::chrono::milliseconds(150);
    const auto start = std::chrono::steady_clock::now();
    const auto rows = dpq::sample(*stream, meta, tight);
    const auto took = std::chrono::steady_clock::now() - start;
    // Every column costs two reads of 60 ms: the 150 ms budget ends the sampling after the first columns.
    size_t sampled = 0;
    for (const auto& column : rows.fields) sampled += column.state == dpq::Sample::State::ok;
    CHECK(sampled >= 1 && sampled < 12);
    CHECK(rows.partial);
    CHECK(took < std::chrono::milliseconds(1200));
    const auto report = eve::data::parquetReport(meta, &rows, english(), 120);
    CHECK(contains(chipsOf(report), "partial"));
    CHECK(contains(flat(report), "Partial result: damaged pages or a read limit"));

    // The handler gives its answers in the same bounded way.
    auto doc = openStream(".parquet", std::make_shared<SlowStream>(file, std::chrono::milliseconds(60)));
    const auto begun = std::chrono::steady_clock::now();
    const auto shown = take(doc.handler->render_preview_page(doc, 512, 0));
    CHECK(std::chrono::steady_clock::now() - begun < std::chrono::milliseconds(2500));
    validate(shown.bitmap, 512);
}

EVE_TEST(data_handler_parquet_survives_truncation_at_every_sixteenth) {
    for (const auto& [name, f] : allFixtures()) {
        const auto file = blob(*f);
        for (size_t k = 0; k <= 16; ++k) {
            auto cut = file;
            cut.resize(file.size() * k / 16);
            survives(cut);
        }
    }
    const auto wide = wideFile(60);
    for (size_t k = 0; k <= 16; ++k) {
        auto cut = wide;
        cut.resize(wide.size() * k / 16);
        survives(cut);
    }
}

EVE_TEST(data_handler_parquet_readers_survive_truncation_at_every_byte) {
    // Without the drawing: the reader and the sampler on every prefix of small files.
    for (const auto* f : {&fx::pqInt96, &fx::pqMeta, &fx::pqGroups, &fx::pqPages, &fx::pqV2}) {
        const auto file = blob(*f);
        for (size_t n = 0; n <= file.size(); ++n) {
            const Buffer cut(file.begin(), file.begin() + static_cast<ptrdiff_t>(n));
            if (cut.empty()) continue;
            const auto stream = memory(cut);
            const auto meta = dpq::read(*stream);
            if (!meta) continue;
            const auto rows = dpq::sample(*stream, *meta, sampling(100));
            EQ(rows.fields.size(), meta->fields.size());
            for (const auto& column : rows.fields) CHECK(column.values.size() <= 100);
        }
    }
}

EVE_TEST(data_handler_parquet_fuzz_files) {
    int seed = 1;
    for (const auto& [name, f] : allFixtures()) fuzz(".parquet", blob(*f), 24, static_cast<uint32_t>(seed++));
    fuzz(".parquet", wideFile(30), 48, 77);
}
