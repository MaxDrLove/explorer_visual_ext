#include "t_data_db.h"

// SQLite in the data viewer: the real files of t_data_fixtures.h (made by Python's sqlite3), then the handler around the
// reader. The writer-built variations are in t_data_sqlite.cpp and the hostile files in t_data_hostile.cpp.
using namespace tests;
using namespace tests::sq;
namespace fx = tests::fixtures;

namespace {
using Kind = dsq::Object::Kind;
using K = dsq::Value::Kind;

std::string pad(int n, int width, char fill = '0') {
    auto s = std::to_string(n);
    return std::string(s.size() < size_t(width) ? size_t(width) - s.size() : 0, fill) + s;
}
std::vector<std::wstring> names(const dsq::Database& db) {
    std::vector<std::wstring> out;
    for (const auto& o : db.objects) out.push_back(o.name);
    return out;
}
std::vector<std::wstring> columnNames(const dsq::Object& table) {
    std::vector<std::wstring> out;
    for (const auto& c : table.columns) out.push_back(c.name);
    return out;
}
}

EVE_TEST(data_sqlite_real_header_and_schema) {
    const auto db = readDb(blob(fx::sqSmall));
    const auto& h = db.header;
    EQ(h.pageSize, 512);
    EQ(h.pages, 10);
    EQ(h.available, 10);
    EQ(h.fileSize, 5120);
    EQ(h.encoding, dsq::utf8);
    EQ(h.userVersion, 10200);
    EQ(h.applicationId, 0x47504B47);
    EQ(h.schemaFormat, 4);
    EQ(h.schemaCookie, 6);
    EQ(h.changeCounter, 7);
    EQ(h.versionNumber, 3050004);
    EQ(h.freelist, 0);
    EQ(h.reserved, 0);
    CHECK(!h.wal && !h.truncated && !db.partial && !db.approximate);
    EQ(db.hint, L"GeoPackage");
    EQ(db.tables, 3);
    EQ(db.indexes, 3);
    EQ(db.views, 1);
    EQ(db.triggers, 1);
    EQ(names(db), W({L"my table", L"idx_a", L"other", L"sqlite_autoindex_other_1", L"sqlite_autoindex_other_2",
                     L"nodata", L"v1", L"trg"}));

    const auto& t = tableOf(db, L"my table");
    CHECK(t.plain() && t.counted && t.exact && !t.withoutRowid && !t.virtualTable);
    EQ(t.rootPage, 2);
    EQ(t.rows, 5);
    EQ(columnNames(t), W({L"id", L"a", L"b c", L"d", L"e"}));
    EQ(t.columns[0].type, L"INTEGER");
    EQ(t.columns[1].type, L"TEXT");
    EQ(t.columns[2].type, L"REAL");
    EQ(t.columns[3].type, L"BLOB");
    EQ(t.columns[4].type, L"");
    CHECK(t.columns[0].primaryKey && t.columns[0].rowidAlias);
    CHECK(t.columns[1].notNull && !t.columns[1].primaryKey && !t.columns[1].rowidAlias);
    CHECK(t.columns[2].realAffinity && !t.columns[0].realAffinity && !t.columns[1].realAffinity);

    const auto& other = tableOf(db, L"other");
    EQ(columnNames(other), W({L"k", L"v"}));
    CHECK(other.columns[0].primaryKey && !other.columns[0].rowidAlias);
    CHECK(other.columns[1].notNull && other.columns[1].unique);
    EQ(other.rows, 2);
    EQ(tableOf(db, L"nodata").rows, 0);
    EQ(db.rows, 7);

    const auto* idx = db.find(L"idx_a", Kind::index);
    CHECK(idx && !idx->internal);
    EQ(idx->table, L"my table");
    EQ(columnNames(*idx), W({L"a"}));
    const auto* automatic = db.find(L"sqlite_autoindex_other_1", Kind::index);
    CHECK(automatic && automatic->internal && automatic->sql.empty());
    CHECK(db.find(L"v1", Kind::view) && db.find(L"trg", Kind::trigger));
    EQ(db.find(L"trg", Kind::trigger)->table, L"other");
    CHECK(!db.find(L"v1") && !db.find(L"missing"));
    EQ(db.listing().size(), 3);
}

EVE_TEST(data_sqlite_real_rows_exact) {
    const auto db = readDb(blob(fx::sqSmall));
    const auto& t = tableOf(db, L"my table");
    EQ(t.sample.size(), 5);
    EQ(texts(t.sample[0]), W({L"1", L"hello", L"3.5", L"x'00ff'", L"NULL"}));
    EQ(texts(t.sample[1]), W({L"2", L"wörld ☃", L"-0.25", L"x''", L"7"}));
    EQ(texts(t.sample[2]), W({L"3", L"''", L"1e+100", L"BLOB (30 bytes)", L"text in a loose column"}));
    EQ(texts(t.sample[4]), W({L"5", L"five", L"100.0", L"BLOB (9 bytes)", L"9223372036854775807"}));
    // A 200-character text keeps its first 160 characters and an ellipsis; the cell is still the whole value's prefix.
    const auto& long4 = t.sample[3].cells[1];
    CHECK(long4.cut);
    EQ(long4.size, 200);
    EQ(texts(t.sample[3])[1], std::wstring(160, L'a') + L"…");
    EQ(texts(t.sample[3])[2], L"0.0");
    EQ(texts(t.sample[3])[4], L"-9223372036854775808");
    // Whole numbers of a REAL column come back as reals; a NOT NULL text column never yields NULL.
    for (const auto& row : t.sample) {
        EQ(row.cells[2].kind, K::real);
        CHECK(row.cells[1].kind == K::text);
    }
    EQ(t.sample[4].cells[2].real, 100.0);
    EQ(t.sample[4].cells[4].kind, K::integer);
    EQ(t.sample[4].cells[4].integer, INT64_MAX);
    EQ(t.sample[3].cells[4].integer, INT64_MIN);
    EQ(t.sample[3].cells[3].kind, K::null);
    EQ(t.sample[2].cells[3].size, 30);
    EQ(t.sample[4].cells[3].size, 9);
    EQ(t.sample[4].cells[3].bytes.size(), 9);
    EQ(t.sample[4].rowid, 5);

    const auto& other = tableOf(db, L"other");
    EQ(texts(other.sample[0]), W({L"one", L"11"}));
    EQ(texts(other.sample[1]), W({L"two", L"21"}));
    CHECK(tableOf(db, L"nodata").sample.empty() && tableOf(db, L"nodata").sampled);
}

EVE_TEST(data_sqlite_real_report_golden) {
    const auto report = reportOf(blob(fx::sqSmall));
    EQ(narrow(report.title), "SQLite · GeoPackage");
    EQ(narrow(report.subtitle), "3 tables · 7 rows");
    EQ(chipsOf(report), std::vector<std::string>({"5.0 KiB", "3 tables", "7 rows", "10 pages × 512 B", "UTF-8"}));
    const auto clipped = std::string(160, 'a') + "…";
    EQ_LINES(flat(report), std::vector<std::string>({
        "## Database tables | 3",
        "  my table | 5 rows",
        "  other | 2 rows",
        "  nodata | 0 rows",
        "",
        "## my table | 5 rows · 5 columns",
        "  id INTEGER PK · a TEXT NOT NULL · b c REAL · d BLOB · e",
        "H0:\tid\ta\tb c\td\te",
        "R0:\t1\thello\t3.5\tx'00ff'\tNULL",
        "R0:\t2\twörld ☃\t-0.25\tx''\t7",
        "R0:\t3\t''\t1e+100\tBLOB (30 bytes)\ttext in a loose column",
        "R0:\t4\t" + clipped + "\t0.0\tNULL\t-9223372036854775808",
        "R0:\t5\tfive\t100.0\tBLOB (9 bytes)\t9223372036854775807",
        "",
        "## other | 2 rows · 2 columns",
        "  k TEXT PK · v INTEGER NOT NULL UNIQUE",
        "H1:\tk\tv",
        "R1:\tone\t11",
        "R1:\ttwo\t21",
        "",
        "## nodata | 0 rows · 1 column",
        "  x",
        "  No rows",
        "",
        "## Indexes | 1",
        "  idx_a | my table (a)",
        "  + 2 automatic",
        "",
        "## Views | 1",
        "  v1",
        "",
        "## Triggers | 1",
        "  trg | other",
    }));
    // The thumbnail's glance list: the tables with their row counts.
    EQ(report.glance.size(), 3);
    EQ(report.glance[0].first, L"my table");
    EQ(report.glance[0].second, L"5");
    EQ(report.glance[2].second, L"0");
    CHECK(report.glanceMore.empty());
}

EVE_TEST(data_sqlite_real_utf16_files) {
    const auto rows = std::vector<std::vector<std::wstring>>{
        {L"héllo", L"1"}, {L"日本語", L"-2"}, {L"😀 ok", L"300"}, {L"plain", L"NULL"}, {L"''", L"0"}};
    for (const auto& [file, encoding, label] : {std::tuple{&fx::sqUtf16le, dsq::utf16le, "UTF-16le"},
                                                std::tuple{&fx::sqUtf16be, dsq::utf16be, "UTF-16be"}}) {
        const auto db = readDb(blob(*file));
        EQ(db.header.encoding, encoding);
        EQ(db.header.pageSize, 512);
        EQ(db.header.pages, 2);
        const auto& t = tableOf(db, L"t");
        EQ(t.rows, 5);
        EQ(columnNames(t), W({L"s", L"n"}));
        EQ(t.sample.size(), 5);
        for (size_t i = 0; i < rows.size(); ++i) EQ(texts(t.sample[i]), rows[i]);
        EQ(t.sample[1].cells[0].size, 6);           // three UTF-16 code units
        EQ(t.sample[2].cells[0].size, 10);          // the emoji is a surrogate pair: five code units
        EQ(t.sample[1].cells[0].text, L"日本語");
        EQ(t.sample[2].cells[0].text, L"😀 ok");
        const auto report = reportOf(blob(*file));
        EQ(chipsOf(report)[4], std::string(label));
        const auto properties = propertiesOf(openEnglish(".sqlite", blob(*file)));
        EQ(detail(properties, L"Encoding"), widen(label));
    }
}

EVE_TEST(data_sqlite_real_wal_header) {
    const auto file = blob(fx::sqWal);
    EQ(file.size(), 1024);
    EQ(static_cast<int>(file[18]), 2);
    EQ(static_cast<int>(file[19]), 2);
    const auto db = readDb(file);
    CHECK(db.header.wal);
    const auto report = reportOf(file);
    const auto chips = chipsOf(report);
    EQ(chips.back(), "WAL");
    CHECK(report.chips.back().warn);
    const auto lines = flat(report);
    EQ(lines[0], "WAL mode: recent changes live in the -wal file");
    EQ(texts(tableOf(db, L"t").sample[1]), W({L"2"}));
    EQ(detail(propertiesOf(openEnglish(".db", file)), L"Journal mode"), L"WAL");
    EQ(detail(propertiesOf(openFrench(".db", file)), L"Mode de journalisation"), L"WAL");
    // A rollback-journal file says so, and has no WAL chip.
    const auto plain = blob(fx::sqSmall);
    EQ(detail(propertiesOf(openEnglish(".db", plain)), L"Journal mode"), L"Rollback journal");
    CHECK(!contains(chipsOf(reportOf(plain)), "WAL"));
}

EVE_TEST(data_sqlite_real_multilevel_overflow_and_without_rowid) {
    const auto file = blob(fx::sqMulti);
    const auto db = readDb(file);
    EQ(db.header.pages, 27);
    EQ(db.header.changeCounter, 4);
    EQ(db.rows, 252);
    CHECK(!db.approximate && !db.partial);
    EQ(tableOf(db, L"t1").rows, 150);
    EQ(tableOf(db, L"t2").rows, 100);
    EQ(tableOf(db, L"blobs").rows, 2);
    CHECK(tableOf(db, L"t2").withoutRowid && !tableOf(db, L"t1").withoutRowid);
    EQ(tableOf(db, L"t1").sample.size(), 25);       // the first table shows 25 rows,
    EQ(tableOf(db, L"t2").sample.size(), 8);        // the others 8
    EQ(tableOf(db, L"blobs").sample.size(), 2);
    const auto* index = db.find(L"i1", Kind::index);
    CHECK(index && index->rootPage == 15);
    EQ(index->table, L"t1");

    // Every row of the two-level table and of the WITHOUT ROWID table, in order.
    const auto t1 = allRows(file, L"t1");
    EQ(t1.size(), 150);
    for (int i = 1; i <= 150; ++i) {
        EQ(t1[size_t(i) - 1].rowid, i);
        EQ(texts(t1[size_t(i) - 1]), std::vector<std::wstring>({std::to_wstring(i), widen("value-" + pad(i, 4))}));
    }
    const auto t2 = allRows(file, L"t2");
    EQ(t2.size(), 100);
    for (int i = 0; i < 100; ++i)
        EQ(texts(t2[size_t(i)]), std::vector<std::wstring>({widen("key-" + pad(i, 5)), std::to_wstring(i * 7)}));

    // The row whose 2,000-byte blob and 1,500-character note spill into overflow pages.
    const auto blobs = allRows(file, L"blobs", {.textChars = 2000, .headBytes = 16, .keepColumn = 1, .keepLimit = 4000});
    EQ(blobs.size(), 2);
    const auto& big = blobs[0].cells[1];
    EQ(big.kind, K::blob);
    EQ(big.size, 2000);
    EQ(big.bytes.size(), 2000);
    for (size_t i = 0; i < 2000; ++i) EQ(std::to_integer<size_t>(big.bytes[i]), (i * 7) % 251);
    EQ(blobs[0].cells[2].text, std::wstring(1500, L'n'));
    EQ(blobs[0].cells[2].size, 1500);
    CHECK(!blobs[0].cells[2].cut);
    EQ(blobs[1].cells[1].kind, K::null);
    EQ(blobs[1].cells[2].text, L"short");
    // The default decode keeps the first 16 bytes of the blob and 160 characters of the note.
    const auto cut = allRows(file, L"blobs");
    EQ(cut[0].cells[1].bytes.size(), 16);
    EQ(cut[0].cells[1].size, 2000);
    EQ(cut[0].cells[2].text, std::wstring(160, L'n'));
    CHECK(cut[0].cells[2].cut);
}

EVE_TEST(data_sqlite_real_fts_virtual_table) {
    const auto db = readDb(blob(fx::sqFts));
    const auto& docs = tableOf(db, L"docs");
    CHECK(docs.virtualTable && !docs.plain());
    EQ(docs.module, L"fts5");
    EQ(columnNames(docs), W({L"title", L"body"}));
    size_t shadows = 0;
    for (const auto& o : db.objects) shadows += o.shadow;
    EQ(shadows, 5);
    for (const auto* name : {L"docs_data", L"docs_idx", L"docs_content", L"docs_docsize", L"docs_config"})
        CHECK(tableOf(db, name).shadow);
    EQ(db.tables, 6);
    EQ(db.listing().size(), 6);
    EQ(db.listing().front()->name, L"docs");     // the virtual table first, then its shadows
    EQ(db.rows, 0);
    const auto lines = flat(reportOf(blob(fx::sqFts)));
    EQ_LINES(lines, std::vector<std::string>({"## Database tables | 1", "  docs | virtual · fts5", "  + 5 internal tables"}));
    const auto properties = propertiesOf(openEnglish(".sqlite", blob(fx::sqFts)));
    EQ(detail(properties, L"Database tables"), L"1");
    EQ(detail(properties, L"Internal tables"), L"5");
    EQ(properties.columns, 0);      // no plain table: the virtual table has no sample
}

EVE_TEST(data_handler_sqlite_properties_english_and_french) {
    const auto file = blob(fx::sqSmall);
    const auto p = propertiesOf(openEnglish(".sqlite", file));
    EQ(p.comment, L"SQLite database — 3 tables · 7 rows");
    EQ(p.bytes, 5120);
    EQ(p.columns, 5);
    EQ(p.lines, 7);
    const std::vector<std::pair<std::wstring, std::wstring>> expected{
        {L"Application", L"GeoPackage"}, {L"Database tables", L"3"}, {L"Indexes", L"3"}, {L"Views", L"1"}, {L"Triggers", L"1"},
        {L"Page size", L"512 bytes"}, {L"Pages", L"10"}, {L"Encoding", L"UTF-8"}, {L"user_version", L"10200"},
        {L"Application id", L"0x47504B47 (GeoPackage)"}, {L"Journal mode", L"Rollback journal"},
        {L"Schema format", L"4"}, {L"Free pages", L"0"}, {L"Written by", L"SQLite 3.50.4"}};
    EQ(p.details, expected);

    const auto f = propertiesOf(openFrench(".sqlite", file));
    // "SQLite database" and "Page size" are translated in shared tables, so their French text is looked up.
    EQ(f.comment, std::format(L"{} — 3 tables · 7 lignes", french().text(L"SQLite database")));
    const std::vector<std::pair<std::wstring, std::wstring>> fr{
        {L"Application", L"GeoPackage"}, {L"Tables", L"3"}, {L"Index", L"3"}, {L"Vues", L"1"}, {L"Déclencheurs", L"1"},
        {std::wstring(french().text(L"Page size")), L"512 octets"}, {L"Pages", L"10"}, {L"Encodage", L"UTF-8"}, {L"user_version", L"10200"},
        {L"Identifiant d’application", L"0x47504B47 (GeoPackage)"}, {L"Mode de journalisation", L"Journal de restauration"},
        {L"Format du schéma", L"4"}, {L"Pages libres", L"0"}, {L"Écrit par", L"SQLite 3.50.4"}};
    EQ(f.details, fr);
    const auto lines = flat(eve::data::sqliteReport(readDb(file), french(), 120));
    CHECK(contains(lines, "## Tables | 3"));
    CHECK(contains(lines, "  my table | 5 lignes"));
    CHECK(contains(lines, "## Index | 1"));
    CHECK(contains(lines, "## Vues | 1"));
    CHECK(contains(lines, "## Déclencheurs | 1"));
    CHECK(contains(lines, "  + 2 automatiques"));
    CHECK(contains(lines, "  Aucune ligne"));
}
