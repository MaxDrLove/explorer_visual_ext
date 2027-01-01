#include "t_data_db.h"
#include <cfloat>
#include <cmath>
#include <limits>

// The SQLite reader against databases written by the in-test writer (t_data_db.h): every storage class and integer
// width, text encodings, page sizes, tree depth, overflow layouts, schema objects and the tolerant CREATE parser.
using namespace tests;
using namespace tests::sq;

namespace {
using Kind = dsq::Object::Kind;
using K = dsq::Value::Kind;

std::string rowText(int i) { return "row " + std::to_string(i); }
std::vector<std::wstring> columnNames(const dsq::Object& o) {
    std::vector<std::wstring> out;
    for (const auto& c : o.columns) out.push_back(c.name);
    return out;
}

// The text of each cell of every row, as the viewer prints them.
std::vector<std::vector<std::wstring>> printed(const std::vector<dsq::Row>& rows) {
    std::vector<std::vector<std::wstring>> out;
    for (const auto& r : rows) out.push_back(texts(r));
    return out;
}
dsq::Object parsed(Kind kind, std::wstring sql, std::wstring name = L"t") {
    dsq::Object o;
    o.kind = kind;
    o.name = std::move(name);
    o.sql = std::move(sql);
    dsq::parseCreate(o);
    return o;
}
// "name:TYPE:flags" per column (P primary key, N not null, U unique, A autoincrement, G generated, S stored, R rowid alias).
std::wstring shape(const dsq::Object& o) {
    std::wstring out;
    for (const auto& c : o.columns) {
        std::wstring flags;
        if (c.primaryKey) flags += L'P';
        if (c.notNull) flags += L'N';
        if (c.unique) flags += L'U';
        if (c.autoincrement) flags += L'A';
        if (c.generated) flags += L'G';
        if (c.stored) flags += L'S';
        if (c.rowidAlias) flags += L'R';
        out += (out.empty() ? L"" : L"; ") + c.name + L":" + c.type + L":" + flags;
    }
    return out;
}
}

EVE_TEST(data_sqlite_writer_integers_of_every_width) {
    const std::vector<int64_t> values{0, 1, -1, 2, 127, -128, 128, -129, 255, 256, 32767, -32768, 32768, 65535,
        8388607, -8388608, 8388608, 16777215, 2147483647, -2147483648LL, 2147483648LL, 4294967295LL,
        (1LL << 47) - 1, -(1LL << 47), 1LL << 47, (1LL << 47) + 1, (1LL << 53) + 1, INT64_MAX - 1, INT64_MAX,
        INT64_MIN + 1, INT64_MIN};
    Db db(4096);
    Rows rows;
    for (size_t i = 0; i < values.size(); ++i) rows.push_back({static_cast<int64_t>(i + 1), {N(), I(values[i])}});
    db.addTable("t", "CREATE TABLE t(id INTEGER PRIMARY KEY, v)", rows);
    const auto read = allRows(db.finish(), L"t");
    EQ(read.size(), values.size());
    for (size_t i = 0; i < values.size(); ++i) {
        EQ(read[i].cells[1].kind, K::integer);
        EQ(read[i].cells[1].integer, values[i]);
        EQ(read[i].cells[0].integer, i + 1);        // the INTEGER PRIMARY KEY column reads back as the rowid
        EQ(cellText(read[i].cells[1]), widen(std::to_string(values[i])));
    }
}

EVE_TEST(data_sqlite_writer_rowids_including_negative_and_huge) {
    const std::vector<int64_t> ids{INT64_MIN, -4294967296LL, -1, 0, 1, 127, 128, 16384, 1LL << 31, 1LL << 47, 1LL << 56,
                                   (1LL << 56) + 1, INT64_MAX};
    Db db(512);
    Rows rows;
    for (const auto id : ids) rows.push_back({id, {N(), T("r")}});
    db.addTable("t", "CREATE TABLE t(id INTEGER PRIMARY KEY, v)", rows);
    const auto read = allRows(db.finish(), L"t");
    EQ(read.size(), ids.size());
    for (size_t i = 0; i < ids.size(); ++i) {
        EQ(read[i].rowid, ids[i]);
        EQ(read[i].cells[0].integer, ids[i]);
    }
}

EVE_TEST(data_sqlite_writer_reals_texts_and_blobs) {
    const auto inf = std::numeric_limits<double>::infinity();
    const std::vector<std::pair<double, std::wstring>> reals{
        {0.0, L"0.0"}, {-0.0, L"-0.0"}, {1.5, L"1.5"}, {-2.25, L"-2.25"}, {100.0, L"100.0"}, {0.1, L"0.1"},
        {1e300, L"1e+300"}, {5e-324, L"5e-324"}, {DBL_MAX, L"1.7976931348623157e+308"}, {1e21, L"1e+21"},
        {123456789.125, L"123456789.125"}, {inf, L"Inf"}, {-inf, L"-Inf"}, {std::nan(""), L"NaN"}};
    const std::vector<std::string> strings{"", "abc", "héllo wörld", "日本語のテキスト", "😀", "a😀b", "it's \"quoted\"",
                                           " padded ", "tab\there"};
    const auto png = std::string("\x89PNG\r\n\x1a\n") + std::string(12, 'z');
    const auto sqlite = std::string("SQLite format 3\0", 16) + std::string(4, 'x');
    const std::vector<std::pair<std::string, std::wstring>> blobs{
        {"", L"x''"}, {"\x01", L"x'01'"}, {std::string("\x00\x01\x02\x03\x04\x05\x06\x07", 8), L"x'0001020304050607'"},
        {"abcdefghi", L"BLOB (9 bytes)"}, {png, L"BLOB (PNG, 20 bytes)"},
        {std::string("\xff\xd8\xff\xe0") + std::string(16, 'j'), L"BLOB (JPEG, 20 bytes)"},
        {"GIF89a" + std::string(14, 'g'), L"BLOB (GIF, 20 bytes)"},
        {std::string("RIFF\x24\x00\x00\x00WEBPVP8 ", 16) + std::string(8, 'w'), L"BLOB (WebP, 24 bytes)"},
        {std::string("\x1f\x8b\x08") + std::string(20, 'z'), L"BLOB (gzip, 23 bytes)"},
        {std::string("PK\x03\x04") + std::string(30, 'z'), L"BLOB (ZIP, 34 bytes)"},
        {"%PDF-1.7\n" + std::string(1500, 'p'), L"BLOB (PDF, 1,509 bytes)"},
        {sqlite, L"BLOB (SQLite, 20 bytes)"}, {pattern(1234), L"BLOB (1,234 bytes)"}};

    Db db(4096);
    Rows realRows, stringRows, blobRows;
    for (size_t i = 0; i < reals.size(); ++i) realRows.push_back({static_cast<int64_t>(i + 1), {N(), R(reals[i].first)}});
    for (size_t i = 0; i < strings.size(); ++i) stringRows.push_back({static_cast<int64_t>(i + 1), {N(), T(strings[i])}});
    for (size_t i = 0; i < blobs.size(); ++i) blobRows.push_back({static_cast<int64_t>(i + 1), {N(), B(blobs[i].first)}});
    db.addTable("r", "CREATE TABLE r(id INTEGER PRIMARY KEY, v)", realRows);
    db.addTable("s", "CREATE TABLE s(id INTEGER PRIMARY KEY, v)", stringRows);
    db.addTable("b", "CREATE TABLE b(id INTEGER PRIMARY KEY, v)", blobRows);
    const auto file = db.finish();

    const auto r = allRows(file, L"r");
    EQ(r.size(), reals.size());
    for (size_t i = 0; i < reals.size(); ++i) {
        EQ(r[i].cells[1].kind, K::real);
        EQ(cellText(r[i].cells[1]), reals[i].second);
        if (std::isnan(reals[i].first)) CHECK(std::isnan(r[i].cells[1].real));
        else CHECK(std::bit_cast<uint64_t>(reals[i].first) == std::bit_cast<uint64_t>(r[i].cells[1].real));
    }
    const auto s = allRows(file, L"s");
    EQ(s.size(), strings.size());
    for (size_t i = 0; i < strings.size(); ++i) {
        EQ(s[i].cells[1].kind, K::text);
        EQ(s[i].cells[1].size, strings[i].size());
        CHECK(!s[i].cells[1].cut);
        // Tabs and the like are shown as spaces; everything else is kept.
        EQ(s[i].cells[1].text, i == 8 ? L"tab here" : widen(strings[i]));
    }
    EQ(cellText(s[0].cells[1]), L"''");
    const auto b = allRows(file, L"b");
    EQ(b.size(), blobs.size());
    for (size_t i = 0; i < blobs.size(); ++i) {
        EQ(b[i].cells[1].kind, K::blob);
        EQ(b[i].cells[1].size, blobs[i].first.size());
        EQ(cellText(b[i].cells[1]), blobs[i].second);
    }
    EQ(b[0].cells[1].bytes.size(), 0);
    EQ(b[12].cells[1].bytes.size(), 16);
    CHECK(std::memcmp(b[12].cells[1].bytes.data(), blobs[12].first.data(), 16) == 0);
}

EVE_TEST(data_sqlite_writer_text_in_every_encoding) {
    const std::vector<std::string> strings{"", "abc", "héllo", "日本語", "😀", "a😀b😀", "a\u00a0b", "𝄞 clef",
                                           std::string(300, 'x') + "é"};
    for (const uint32_t encoding : {1u, 2u, 3u}) {
        Db db(1024, encoding);
        Rows rows;
        for (size_t i = 0; i < strings.size(); ++i) rows.push_back({static_cast<int64_t>(i + 1), {N(), T(strings[i])}});
        db.addTable("テーブル", "CREATE TABLE \"テーブル\"(id INTEGER PRIMARY KEY, \"列\" TEXT)", rows);
        const auto file = db.finish();
        const auto read = readDb(file, patient());
        EQ(read.header.encoding, encoding);
        const auto& t = tableOf(read, L"テーブル");
        EQ(columnNames(t), W({L"id", L"列"}));
        const auto all = allRows(file, L"テーブル", {.textChars = 1000});
        EQ(all.size(), strings.size());
        for (size_t i = 0; i < strings.size(); ++i) {
            const auto expected = widen(strings[i]);
            EQ(all[i].cells[1].text, expected);
            EQ(all[i].cells[1].size, encoding == 1 ? strings[i].size() : 2 * expected.size());
            CHECK(!all[i].cells[1].cut);
        }
        // The default 160-character limit cuts the last text, in the middle of no character.
        const auto& last = t.sample.back().cells[1];
        CHECK(last.cut);
        EQ(last.text, std::wstring(160, L'x'));
    }
}

EVE_TEST(data_sqlite_decode_text_neutralises_what_could_mislead) {
    const auto decode = [](std::string_view utf8, uint32_t encoding = dsq::utf8, size_t limit = 100, bool* cut = nullptr) {
        Buffer raw;
        if (encoding == dsq::utf8) raw = buffer(utf8);
        else raw = encodeText(std::string(utf8), encoding);
        return dsq::decodeText(raw, encoding, limit, cut);
    };
    EQ(decode("a\tb\nc\rd"), L"a b c d");
    EQ(decode(std::string("x\x01y\x1fz\x7fw", 7)), L"x?y?z?w");
    EQ(decode(std::string("a\0b", 3)), L"a?b");
    EQ(decode("\xc2\x85"), L"?");                                       // NEL, a C1 control
    EQ(decode("\xe2\x80\xae" "evil"), L"?evil");                      // right-to-left override
    EQ(decode("\xe2\x80\xa6\xe2\x80\x8e\xe2\x80\x8f"), L"…??");       // an ellipsis is kept, LRM and RLM are not
    EQ(decode("\xd8\x9c"), L"?");                                       // Arabic letter mark
    EQ(decode("\xe2\x81\xa6\xe2\x81\xa7\xe2\x81\xa8\xe2\x81\xa9"), L"????");    // isolates
    EQ(decode("\xe2\x80\xa8"), L"\u2028");                              // line separator is not a control here
    EQ(decode("\xff"), L"\xfffd");
    EQ(decode("\xc0\x80"), L"\xfffd\xfffd");                            // overlong encodings are rejected
    EQ(decode("\xed\xa0\x80"), L"\xfffd\xfffd\xfffd");                  // a UTF-8-encoded surrogate
    EQ(decode("\xf4\x90\x80\x80"), L"\xfffd\xfffd\xfffd\xfffd");        // beyond U+10FFFF
    EQ(decode("\xc3\x28"), L"\xfffd(");
    EQ(decode("\x80\x80"), L"\xfffd\xfffd");
    bool cut = false;
    EQ(decode("abcdef", dsq::utf8, 3, &cut), L"abc");
    CHECK(cut);
    cut = false;
    EQ(decode("abc", dsq::utf8, 3, &cut), L"abc");
    CHECK(!cut);
    cut = false;
    EQ(decode("ab\xc3", dsq::utf8, 10, &cut), L"ab");                   // a sequence cut short at the end
    CHECK(cut);

    // UTF-16: controls and bidi marks are neutralised the same way; unpaired surrogates become U+FFFD.
    for (const auto encoding : {dsq::utf16le, dsq::utf16be}) {
        EQ(decode("a\tb\x01", encoding), L"a b?");
        EQ(decode("😀 ok", encoding), L"😀 ok");
        const bool big = encoding == dsq::utf16be;
        const auto unit = [&](unsigned v) { return std::string{char(big ? v >> 8 : v & 0xff), char(big ? v & 0xff : v >> 8)}; };
        const auto raw = [&](const std::string& s) { return dsq::decodeText(bytes(s), encoding, 100); };
        EQ(raw(unit(0xd800) + unit('a')), L"\xfffd" L"a");             // a high surrogate without its pair
        EQ(raw(unit(0xdc00) + unit('b')), L"\xfffd" L"b");             // a low surrogate on its own
        EQ(raw(unit('c') + "x"), L"c");                                  // a stray last byte is dropped
        EQ(raw(unit(0x202e) + unit('d')), L"?d");
        EQ(raw(unit(0xd83d) + unit(0xde00)), L"😀");
    }
}

EVE_TEST(data_sqlite_writer_every_page_size) {
    for (const uint32_t size : {512u, 1024u, 2048u, 4096u, 8192u, 16384u, 32768u, 65536u}) {
        const auto file = numbered(size, 300);
        EQ(file.size() % size, 0);
        EQ((std::to_integer<unsigned>(file[16]) << 8) | std::to_integer<unsigned>(file[17]), size == 65536 ? 1u : size);
        const auto db = readDb(file, patient());
        EQ(db.header.pageSize, size);
        EQ(db.header.pages, file.size() / size);
        EQ(db.header.available, file.size() / size);
        CHECK(!db.partial && !db.approximate);
        const auto& t = tableOf(db, L"t");
        EQ(t.rows, 300);
        CHECK(t.exact);
        EQ(t.sample.size(), 100);
        EQ(texts(t.sample[0]), W({L"1", L"row 1", L"3"}));
        EQ(texts(t.sample[99]), W({L"100", L"row 100", L"300"}));
        const auto all = allRows(file, L"t");
        EQ(all.size(), 300);
        for (size_t i = 0; i < all.size(); ++i) {
            EQ(all[i].rowid, i + 1);
            EQ(all[i].cells[1].text, widen(rowText(int(i) + 1)));
            EQ(all[i].cells[2].integer, 3 * (i + 1));
        }
    }
}

EVE_TEST(data_sqlite_writer_deep_rowid_trees) {
    for (const auto& [count, depth] : {std::pair{4000, 3}, std::pair{30000, 4}}) {
        Db db(512);
        Rows rows;
        for (int i = 1; i <= count; ++i) rows.push_back({i, {N(), T(rowText(i)), I(i)}});
        db.addTable("t", "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT, n INTEGER)", rows);
        EQ(db.depth, depth);
        const auto file = db.finish();
        const auto read = readDb(file, patient());
        const auto& t = tableOf(read, L"t");
        EQ(t.rows, count);
        CHECK(t.exact && !read.partial && !read.approximate);
        EQ(read.rows, count);
        const auto all = allRows(file, L"t", {}, patient());
        EQ(all.size(), count);
        size_t wrong = all.size();
        for (size_t i = 0; i < all.size() && wrong == all.size(); ++i) {
            const auto id = static_cast<int64_t>(i) + 1;
            if (all[i].rowid != id || all[i].cells[2].integer != id || all[i].cells[1].text != widen(rowText(static_cast<int>(id)))) wrong = i;
        }
        EQ(wrong, all.size());
    }
}

EVE_TEST(data_sqlite_writer_without_rowid_index_tree) {
    Db db(512);
    std::vector<Row> keys;
    for (int i = 0; i < 2000; ++i) keys.push_back({T("key-" + std::to_string(100000 + i)), I(i * 7), T("v" + std::to_string(i))});
    db.addWithoutRowid("k", "CREATE TABLE k(a TEXT PRIMARY KEY, b INTEGER, c TEXT) WITHOUT ROWID", keys);
    EQ(db.depth, 3);
    const auto file = db.finish();
    const auto read = readDb(file, patient());
    const auto& t = tableOf(read, L"k");
    CHECK(t.withoutRowid && t.exact);
    EQ(t.rows, 2000);                // the keys held by interior cells are rows too
    const auto all = allRows(file, L"k");
    EQ(all.size(), 2000);
    size_t wrong = all.size();
    for (size_t i = 0; i < all.size() && wrong == all.size(); ++i) {
        const std::vector<std::wstring> expected{widen("key-" + std::to_string(100000 + i)), std::to_wstring(i * 7), widen("v" + std::to_string(i))};
        if (texts(all[i]) != expected) wrong = i;
    }
    EQ(wrong, all.size());
}

EVE_TEST(data_sqlite_writer_secondary_index_trees_are_not_walked) {
    Db db(512);
    Rows rows;
    std::vector<Row> keys;
    for (int i = 1; i <= 40; ++i) rows.push_back({i, {N(), T(rowText(i))}});
    for (int i = 1; i <= 6000; ++i) keys.push_back({T("k" + std::to_string(100000 + i)), I(i)});
    db.addTable("t", "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT)", rows);
    db.addIndex("t_v", "t", "CREATE INDEX t_v ON t(v)", keys);
    const auto file = db.finish();
    const auto read = readDb(file, patient());
    EQ(read.rows, 40);
    EQ(read.indexes, 1);
    CHECK(read.header.pages > 150);
    CHECK(read.visited < 20);       // the schema page, the table and nothing of the index
}

EVE_TEST(data_sqlite_writer_overflow_chains_at_every_page_size) {
    std::string text(20000, 'a');
    for (size_t i = 0; i < text.size(); ++i) text[i] = static_cast<char>('a' + (i * 7 + i / 26) % 26);
    const auto data = pattern(20000, 3);
    const auto odd = std::string(19999, 'q') + "Z";
    const std::vector<std::pair<uint32_t, uint32_t>> layouts{{512, 0}, {512, 20}, {1024, 0}, {4096, 0}, {4096, 32}, {65536, 0}};
    for (const auto& [size, reserved] : layouts) {
        Db db(size, 1, reserved);
        db.addTable("t", "CREATE TABLE t(id INTEGER PRIMARY KEY, s TEXT, b BLOB)",
                    {{1, {N(), T(text), B(data)}}, {2, {N(), T("small"), B("tiny")}}, {3, {N(), T(odd), B(odd + odd)}}});
        const auto file = db.finish();
        if (size < 65536) CHECK(db.pageCount() > 5);       // at 64 KiB everything fits in the leaf
        const auto all = allRows(file, L"t", {.textChars = 30000, .headBytes = 16, .keepColumn = 2, .keepLimit = 50000});
        EQ(all.size(), 3);
        EQ(all[0].cells[1].text, widen(text));
        EQ(all[0].cells[1].size, 20000);
        EQ(all[0].cells[2].size, 20000);
        EQ(all[0].cells[2].bytes.size(), 20000);
        CHECK(std::memcmp(all[0].cells[2].bytes.data(), data.data(), data.size()) == 0);
        EQ(all[1].cells[1].text, L"small");
        EQ(all[1].cells[2].size, 4);
        EQ(all[2].cells[1].text, widen(odd));
        EQ(all[2].cells[2].size, 40000);
        EQ(all[2].cells[2].bytes.size(), 40000);
        EQ(std::to_integer<char>(all[2].cells[2].bytes.back()), 'Z');

        const auto read = readDb(file, patient());          // the default limits: 160 characters, 16 bytes
        const auto& t = tableOf(read, L"t");
        EQ(t.rows, 3);
        EQ(t.sample[0].cells[1].text, widen(text.substr(0, 160)));
        CHECK(t.sample[0].cells[1].cut);
        EQ(t.sample[0].cells[2].bytes.size(), 16);
        EQ(t.sample[0].cells[2].size, 20000);
        EQ(cellText(t.sample[0].cells[2]), L"BLOB (20,000 bytes)");
    }
}

EVE_TEST(data_sqlite_writer_megabyte_blob_is_not_read_whole) {
    Db db(4096);
    db.addTable("t", "CREATE TABLE t(id INTEGER PRIMARY KEY, data BLOB, note TEXT)",
                {{1, {N(), B(pattern(1000000)), T("after the blob")}}, {2, {N(), B("x"), T("second")}}});
    const auto file = db.finish();
    EQ(file.size() > 1000000, true);
    const auto stream = std::make_shared<SlowStream>(file);
    const auto read = readStream(*stream);
    const auto& t = tableOf(read, L"t");
    EQ(t.rows, 2);
    EQ(t.sample[0].cells[1].size, 1000000);
    EQ(t.sample[0].cells[1].bytes.size(), 16);
    EQ(cellText(t.sample[0].cells[1]), L"BLOB (1,000,000 bytes)");
    // The note lies a megabyte behind the blob: past what the reader assembles, so it says so instead of guessing.
    CHECK(t.sample[0].cells[2].cut);
    EQ(t.sample[1].cells[2].text, L"second");
    CHECK(stream->requested < file.size() / 3);
    CHECK(read.visited < 100);
}

EVE_TEST(data_sqlite_writer_records_with_hundreds_of_columns) {
    std::string sql = "CREATE TABLE w(";
    Row row;
    for (int i = 0; i < 400; ++i) {
        sql += (i ? ", c" : "c") + std::to_string(i) + " INTEGER";
        row.push_back(I(i * 3 - 200));
    }
    sql += ")";
    for (const uint32_t size : {512u, 4096u}) {         // the statement spills, and takes a leaf of the schema b-tree alone
        Db db(size);
        db.addTable("a", "CREATE TABLE a(x)");
        db.addTable("b", "CREATE TABLE b(y)");
        db.addTable("w", sql, {{1, row}});
        db.addTable("z", "CREATE TABLE z(q)");
        const auto read = readDb(db.finish(), patient());
        const auto& t = tableOf(read, L"w");
        EQ(t.columns.size(), 400);
        EQ(t.columns[399].name, L"c399");
        EQ(t.sample.size(), 1);
        EQ(t.sample[0].cells.size(), 400);
        for (size_t i = 0; i < 64; ++i) EQ(t.sample[0].cells[i].integer, int64_t(i) * 3 - 200);
        for (size_t i = 64; i < 400; ++i) EQ(t.sample[0].cells[i].kind, K::null);     // only 64 fields of a record are decoded
        CHECK(t.sql.size() <= 600);       // only the start of a long CREATE statement is kept
        EQ(read.tables, 4);
        CHECK(tableOf(read, L"z").sampled);
    }
}

EVE_TEST(data_sqlite_parse_create_columns_and_flags) {
    const std::vector<std::pair<std::wstring, std::wstring>> cases{
        {L"CREATE TABLE t(a INTEGER PRIMARY KEY, b TEXT NOT NULL, c UNIQUE)", L"a:INTEGER:PR; b:TEXT:N; c::U"},
        {L"CREATE TABLE t(a integer primary key, b text not null)", L"a:integer:PR; b:text:N"},
        {L"CREATE TABLE t(a INT PRIMARY KEY)", L"a:INT:P"},
        {L"CREATE TABLE t(a INTEGER, b INTEGER, PRIMARY KEY(a, b))", L"a:INTEGER:P; b:INTEGER:P"},
        {L"CREATE TABLE t(a INTEGER, PRIMARY KEY(a))", L"a:INTEGER:PR"},
        {L"CREATE TABLE t(a INTEGER PRIMARY KEY AUTOINCREMENT)", L"a:INTEGER:PAR"},
        {L"CREATE TABLE t(a, b, c)", L"a::; b::; c::"},
        {L"CREATE TABLE t(price DECIMAL(10,2) NOT NULL, name VARCHAR(255), u VARCHAR ( 20 ))",
         L"price:DECIMAL(10,2):N; name:VARCHAR(255):; u:VARCHAR(20):"},
        {L"CREATE TABLE t(a UNSIGNED BIG INT, b DOUBLE PRECISION, c CHARACTER(20), d NATIVE CHARACTER(70))",
         L"a:UNSIGNED BIG INT:; b:DOUBLE PRECISION:; c:CHARACTER(20):; d:NATIVE CHARACTER(70):"},
        {L"CREATE TABLE \"my table\"(\"a b\" INTEGER, [c d] TEXT, `e f` REAL, 'g h' BLOB, \"x\"\"y\" NUM)",
         L"a b:INTEGER:; c d:TEXT:; e f:REAL:; g h:BLOB:; x\"y:NUM:"},
        {L"CREATE TABLE t( -- first\n a INTEGER, /* mid, comma */ b TEXT -- tail\n)", L"a:INTEGER:; b:TEXT:"},
        {L"CREATE TABLE t(a INTEGER, b TEXT, CONSTRAINT pk PRIMARY KEY(a), CONSTRAINT u1 UNIQUE(b), CHECK(a > 0), "
         L"FOREIGN KEY(b) REFERENCES o(x))",
         L"a:INTEGER:PR; b:TEXT:U"},
        {L"CREATE TABLE t(a TEXT DEFAULT 'x,y' COLLATE NOCASE NOT NULL, b INTEGER DEFAULT (1+2) CHECK (b > 0), "
         L"c REAL DEFAULT -1.5, d TEXT REFERENCES o(id) ON DELETE CASCADE)",
         L"a:TEXT:N; b:INTEGER:; c:REAL:; d:TEXT:"},
        {L"CREATE TABLE t(a INTEGER, b INTEGER AS (a * 2), c INTEGER GENERATED ALWAYS AS (a + 1) STORED, "
         L"d TEXT GENERATED ALWAYS AS (a) VIRTUAL, e AS (1))",
         L"a:INTEGER:; b:INTEGER:G; c:INTEGER:GS; d:TEXT:G; e::G"},
        {L"CREATE TEMP TABLE IF NOT EXISTS main.t(a INTEGER)", L"a:INTEGER:"},
        {L"create table if not exists \"main\".\"t\"(a)", L"a::"},
        {L"CREATE TABLE t(a INTEGER", L"a:INTEGER:"},
        {L"CREATE TABLE t(a INTEGER, b TEXT,", L"a:INTEGER:; b:TEXT:"},
        {L"CREATE TABLE t(a 'unterminated", L"a:unterminated:"},
        {L"CREATE TABLE t(,,,)", L""},
        {L"CREATE TABLE t()", L""},
        {L"CREATE TABLE t", L""},
        {L"CREATE TABLE", L""},
        {L"CREATE", L""},
        {L"", L""},
        {L"SELECT 1", L""},
        {L"CREATE VIEW v AS SELECT 1", L""},
    };
    for (const auto& [sql, expected] : cases) {
        const auto o = parsed(Kind::table, sql);
        if (shape(o) != expected) EQ(shape(o), expected);
        CHECK(o.sql == sql);
    }
}

EVE_TEST(data_sqlite_parse_create_table_options_and_record_layout) {
    auto o = parsed(Kind::table, L"CREATE TABLE t(a TEXT, b INTEGER, c, PRIMARY KEY(b, a)) WITHOUT ROWID");
    CHECK(o.withoutRowid && !o.strict && !o.virtualTable);
    EQ(shape(o), L"a:TEXT:P; b:INTEGER:P; c::");
    EQ(o.stored, std::vector<uint16_t>({1, 0, 2}));      // WITHOUT ROWID records start with the key columns, in key order
    o = parsed(Kind::table, L"CREATE TABLE t(a INTEGER PRIMARY KEY, b) WITHOUT ROWID");
    CHECK(!o.columns[0].rowidAlias);
    EQ(o.stored, std::vector<uint16_t>({0, 1}));
    o = parsed(Kind::table, L"CREATE TABLE t(a INT, b TEXT) STRICT");
    CHECK(o.strict && !o.withoutRowid);
    o = parsed(Kind::table, L"CREATE TABLE t(a INT PRIMARY KEY, b TEXT) STRICT, WITHOUT ROWID");
    CHECK(o.strict && o.withoutRowid);
    o = parsed(Kind::table, L"CREATE TABLE t(a INTEGER, b INTEGER AS (a * 2), c INTEGER AS (a + 1) STORED, d INTEGER AS (1))");
    EQ(o.stored, std::vector<uint16_t>({0, 2}));         // virtual generated columns take no room in the record
    o = parsed(Kind::table, L"CREATE TABLE t(a INTEGER, b INTEGER, c INTEGER, PRIMARY KEY(c, a)) WITHOUT ROWID");
    EQ(o.stored, std::vector<uint16_t>({2, 0, 1}));

    // REAL affinity follows SQLite's declared-type rules, in their order.
    const std::vector<std::pair<std::wstring, bool>> types{
        {L"REAL", true}, {L"real", true}, {L"FLOAT", true}, {L"Double", true}, {L"DOUBLE PRECISION", true},
        {L"FLOAT(8)", true}, {L"FLOATING POINT", false}, {L"REALTEXT", false}, {L"DOUBLEBLOB", false}, {L"NUMERIC", false},
        {L"DECIMAL(10,5)", false}, {L"INTEGER", false}, {L"TEXT", false}, {L"BLOB", false}, {L"", false}, {L"BIGINT", false}};
    for (const auto& [type, real] : types) {
        const auto column = parsed(Kind::table, L"CREATE TABLE t(a " + type + L")");
        if (column.columns.at(0).realAffinity != real) EQ(type, std::wstring(real ? L"<real>" : L"<not real>"));
    }
}

EVE_TEST(data_sqlite_parse_create_virtual_tables_and_indexes) {
    auto o = parsed(Kind::table, L"CREATE VIRTUAL TABLE docs USING fts5(title, body, tokenize='porter unicode61', prefix='2 3', content=\"\")");
    CHECK(o.virtualTable);
    EQ(o.module, L"fts5");
    EQ(shape(o), L"title::; body::");
    o = parsed(Kind::table, L"CREATE VIRTUAL TABLE r USING rtree(id, minX, maxX, minY, maxY)");
    EQ(o.module, L"rtree");
    EQ(columnNames(o), W({L"id", L"minX", L"maxX", L"minY", L"maxY"}));
    o = parsed(Kind::table, L"CREATE VIRTUAL TABLE IF NOT EXISTS main.w USING fts5(a UNINDEXED, b)");
    EQ(o.module, L"fts5");
    EQ(columnNames(o), W({L"a", L"b"}));
    o = parsed(Kind::table, L"CREATE VIRTUAL TABLE s USING spellfix1");
    CHECK(o.virtualTable && o.columns.empty());
    EQ(o.module, L"spellfix1");

    auto ix = parsed(Kind::index, L"CREATE UNIQUE INDEX IF NOT EXISTS i1 ON t(a, b COLLATE NOCASE, c DESC)", L"i1");
    CHECK(ix.unique && !ix.partial);
    EQ(columnNames(ix), W({L"a", L"b", L"c"}));
    ix = parsed(Kind::index, L"CREATE INDEX main.i2 ON main.t(lower(name), a + b, substr(c, 1, 3), \"d e\", x IS NOT NULL)", L"i2");
    CHECK(!ix.unique && !ix.partial);
    EQ(columnNames(ix), W({L"lower(name)", L"a+b", L"substr(c,1,3)", L"d e", L"x IS NOT NULL"}));
    ix = parsed(Kind::index, L"CREATE INDEX i3 ON t(a) WHERE a > 0", L"i3");
    CHECK(ix.partial);
    EQ(columnNames(ix), W({L"a"}));
    ix = parsed(Kind::index, L"CREATE INDEX i4 ON t(" + std::wstring(80, L'x') + L" + 1)", L"i4");
    EQ(ix.columns.at(0).name, std::wstring(48, L'x') + L"…");
    ix = parsed(Kind::index, L"CREATE INDEX nonsense", L"i5");
    CHECK(ix.columns.empty());
    ix = parsed(Kind::index, L"", L"sqlite_autoindex_t_1");
    CHECK(ix.columns.empty());
}

EVE_TEST(data_sqlite_parse_create_survives_hostile_statements) {
    const auto began = std::chrono::steady_clock::now();
    std::wstring many = L"CREATE TABLE t(";
    for (int i = 0; i < 100000; ++i) many += L"c" + std::to_wstring(i) + L",";
    const auto wide = parsed(Kind::table, many + L"z)");
    EQ(wide.columns.size(), 4096);                       // the statement is read for at most 24,000 tokens
    CHECK(wide.stored.size() <= 4096);
    std::wstring keys = L"CREATE INDEX i ON t(";
    for (int i = 0; i < 100000; ++i) keys += L"a,";
    EQ(parsed(Kind::index, keys + L"z)").columns.size(), 4096);
    for (const auto& text : {std::wstring(L"CREATE TABLE t") + std::wstring(3'000'000, L'('),
                             std::wstring(L"CREATE TABLE t(") + std::wstring(3'000'000, L')'),
                             std::wstring(3'000'000, L'a'), L"CREATE TABLE t(a /* " + std::wstring(3'000'000, L'*'),
                             L"CREATE TABLE t([" + std::wstring(3'000'000, L'x'), L"CREATE TABLE t(a '" + std::wstring(3'000'000, L'\'')}) {
        const auto o = parsed(Kind::table, text);
        CHECK(o.columns.size() <= 4096);
        const auto ix = parsed(Kind::index, text);
        CHECK(ix.columns.size() <= 4096);
    }
    CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(20));
}

EVE_TEST(data_sqlite_real_affinity_columns_read_back_as_reals) {
    Db db(1024);
    db.addTable("m", "CREATE TABLE m(id INTEGER PRIMARY KEY, price REAL, ratio FLOAT, amount DOUBLE PRECISION, qty NUMERIC, n INTEGER, s TEXT, any)",
                {{1, {N(), I(100), I(3), I(-7), I(5), I(42), T("x"), I(8)}},
                 {2, {N(), R(2.5), R(0.5), R(1e30), R(1.5), I(7), T("y"), R(1.25)}},
                 {3, {N(), T("abc"), N(), I(1LL << 60), I(1LL << 60), I(0), N(), B("z")}}});
    const auto rows = allRows(db.finish(), L"m");
    EQ(rows.size(), 3);
    EQ(printed(rows), (std::vector<std::vector<std::wstring>>{
        {L"1", L"100.0", L"3.0", L"-7.0", L"5", L"42", L"x", L"8"},
        {L"2", L"2.5", L"0.5", L"1e+30", L"1.5", L"7", L"y", L"1.25"},
        {L"3", L"abc", L"NULL", L"1152921504606846976.0", L"1152921504606846976", L"0", L"NULL", L"x'7a'"}}));
    EQ(rows[0].cells[1].kind, K::real);
    EQ(rows[0].cells[4].kind, K::integer);             // NUMERIC keeps whole numbers as integers
    EQ(rows[0].cells[7].kind, K::integer);
    EQ(rows[2].cells[1].kind, K::text);                // affinity is only applied to numbers
    EQ(rows[2].cells[2].kind, K::null);
}

EVE_TEST(data_sqlite_generated_columns_are_computed_not_stored) {
    Db db(1024);
    db.addTable("g", "CREATE TABLE g(a INTEGER, b INTEGER AS (a * 2), c INTEGER AS (a + 1) STORED)",
                {{1, {I(5), I(6)}}, {2, {I(-1), I(0)}}});
    const auto file = db.finish();
    const auto rows = allRows(file, L"g");
    EQ(rows.size(), 2);
    EQ(rows[0].cells.size(), 3);
    EQ(cellText(rows[0].cells[0]), L"5");
    EQ(rows[0].cells[1].kind, K::null);                // the virtual column has nothing on disk
    EQ(cellText(rows[0].cells[2]), L"6");
    EQ(cellText(rows[1].cells[2]), L"0");
    const auto english = flat(reportOf(file, tests::sq::english()));
    CHECK(contains(english, "H0:\ta\tb\tc"));
    CHECK(contains(english, "R0:\t5\t(computed)\t6"));
    CHECK(contains(english, "R0:\t-1\t(computed)\t0"));
    CHECK(contains(english, "  a INTEGER · b INTEGER GENERATED · c INTEGER GENERATED"));
    const auto french = flat(reportOf(file, tests::sq::french()));
    CHECK(contains(french, "R0:\t5\t(calculé)\t6"));
}

namespace {
std::vector<std::wstring> labels(const Properties& p) {
    std::vector<std::wstring> out;
    for (const auto& d : p.details) out.push_back(d.first);
    return out;
}
std::vector<std::string> linesOf(const dsq::Database& db, const Language& language = english(), size_t chars = 120) {
    return flat(eve::data::sqliteReport(db, language, chars));
}
Buffer singleTable(const Db::Meta& meta, uint32_t encoding = 1) {
    Db db(512, encoding);
    db.addTable("t", "CREATE TABLE t(a)", {{1, {I(1)}}});
    return db.finish(meta);
}
}

EVE_TEST(data_sqlite_schema_objects_report_and_properties) {
    Db db(1024);
    db.addTable("users", "CREATE TABLE users(id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL, email TEXT UNIQUE, age INTEGER)",
                {{1, {N(), T("Ada"), T("ada@example.org"), I(36)}},
                 {2, {N(), T("Grace"), T("grace@example.org"), I(45)}},
                 {3, {N(), T("Linus"), N(), N()}}});
    db.addAutoIndex("sqlite_autoindex_users_1", "users", {{N(), I(3)}, {T("ada@example.org"), I(1)}, {T("grace@example.org"), I(2)}});
    db.addTable("sqlite_sequence", "CREATE TABLE sqlite_sequence(name,seq)", {{1, {T("users"), I(3)}}});
    db.addIndex("idx_users_name", "users", "CREATE INDEX idx_users_name ON users(name)",
                {{T("Ada"), I(1)}, {T("Grace"), I(2)}, {T("Linus"), I(3)}});
    db.addIndex("idx_users_unique", "users", "CREATE UNIQUE INDEX idx_users_unique ON users(name, age DESC)",
                {{T("Ada"), I(36), I(1)}, {T("Grace"), I(45), I(2)}, {T("Linus"), N(), I(3)}});
    db.addIndex("idx_users_lower", "users", "CREATE INDEX idx_users_lower ON users(lower(name)) WHERE age IS NOT NULL",
                {{T("ada"), I(1)}, {T("grace"), I(2)}});
    db.addView("adults", "CREATE VIEW adults AS SELECT * FROM users WHERE age >= 18");
    db.addTrigger("users_audit", "users", "CREATE TRIGGER users_audit AFTER INSERT ON users BEGIN SELECT 1; END");
    const auto file = db.finish();

    const auto read = readDb(file);
    EQ(read.tables, 2);
    EQ(read.indexes, 4);
    EQ(read.views, 1);
    EQ(read.triggers, 1);
    EQ(read.rows, 3);
    CHECK(!read.partial && !read.approximate && read.hint.empty());
    const auto& users = tableOf(read, L"users");
    EQ(users.rows, 3);
    CHECK(users.exact && users.counted && users.sampled && users.plain());
    CHECK(tableOf(read, L"sqlite_sequence").internal && !tableOf(read, L"sqlite_sequence").plain());
    CHECK(read.find(L"sqlite_autoindex_users_1", Kind::index)->internal);
    CHECK(read.find(L"idx_users_unique", Kind::index)->unique);
    CHECK(read.find(L"idx_users_lower", Kind::index)->partial);
    EQ(read.find(L"idx_users_unique", Kind::index)->table, L"users");
    EQ(read.find(L"users_audit", Kind::trigger)->table, L"users");
    CHECK(read.find(L"users_audit", Kind::view) == nullptr);
    EQ(shape(users), L"id:INTEGER:PAR; name:TEXT:N; email:TEXT:U; age:INTEGER:");

    const std::vector<std::string> expected{
        "## Database tables | 1",
        "  users | 3 rows",
        "  + 1 internal table",
        "",
        "## users | 3 rows · 4 columns",
        "  id INTEGER PK · name TEXT NOT NULL · email TEXT UNIQUE · age INTEGER",
        "H0:\tid\tname\temail\tage",
        "R0:\t1\tAda\tada@example.org\t36",
        "R0:\t2\tGrace\tgrace@example.org\t45",
        "R0:\t3\tLinus\tNULL\tNULL",
        "",
        "## Indexes | 3",
        "  idx_users_name | users (name)",
        "  idx_users_unique | UNIQUE users (name, age)",
        "  idx_users_lower | users (lower(name))",
        "  + 1 automatic",
        "",
        "## Views | 1",
        "  adults",
        "",
        "## Triggers | 1",
        "  users_audit | users"};
    EQ_LINES(linesOf(read), expected);
    const auto report = eve::data::sqliteReport(read, english(), 120);
    EQ(report.title, L"SQLite database");
    EQ(report.subtitle, L"1 table · 3 rows");
    EQ(chipsOf(report), (std::vector<std::string>{narrow(sizeText(file.size(), english())), "1 table", "3 rows",
                                                   std::to_string(db.pageCount()) + " pages × " + narrow(sizeText(1024, english())),
                                                   "UTF-8"}));

    const auto p = eve::data::sqliteProperties(read, english());
    EQ(p.comment, L"SQLite database — 1 table · 3 rows");
    EQ(p.columns, 4);
    EQ(p.lines, 3);
    EQ(p.bytes, file.size());
    EQ(labels(p), W({L"Database tables", L"Internal tables", L"Indexes", L"Views", L"Triggers", L"Page size", L"Pages", L"Encoding",
                     L"user_version", L"Application id", L"Journal mode", L"Schema format", L"Free pages", L"Written by"}));
    EQ(detail(p, L"Database tables"), L"1");
    EQ(detail(p, L"Internal tables"), L"1");
    EQ(detail(p, L"Indexes"), L"4");
    EQ(detail(p, L"Views"), L"1");
    EQ(detail(p, L"Triggers"), L"1");
    EQ(detail(p, L"Page size"), L"1,024 bytes");
    EQ(detail(p, L"Pages"), std::to_wstring(db.pageCount()));
    EQ(detail(p, L"Encoding"), L"UTF-8");
    EQ(detail(p, L"user_version"), L"0");
    EQ(detail(p, L"Application id"), L"0");
    EQ(detail(p, L"Journal mode"), L"Rollback journal");
    EQ(detail(p, L"Schema format"), L"4");
    EQ(detail(p, L"Free pages"), L"0");
    EQ(detail(p, L"Written by"), L"SQLite 3.45.1");
}

EVE_TEST(data_sqlite_many_tables_are_listed_up_to_a_limit_and_sampled_four_at_most) {
    Db db(1024);
    for (int i = 0; i < 300; ++i) {
        const auto name = std::format("t{:03}", i);
        db.addTable(name, "CREATE TABLE " + name + "(a INTEGER, b TEXT)", {{1, {I(i), T(name)}}});
    }
    const auto read = readDb(db.finish());
    EQ(read.tables, 300);
    EQ(read.rows, 300);
    CHECK(!read.approximate && !read.partial);
    size_t sampled = 0, counted = 0;
    for (const auto& o : read.objects) {
        sampled += o.sampled;
        counted += o.counted && o.exact;
    }
    EQ(sampled, 4);
    EQ(counted, 300);

    const auto lines = linesOf(read);
    CHECK(contains(lines, "## Database tables | 300"));
    CHECK(contains(lines, "  t000 | 1 row"));
    CHECK(contains(lines, "  t199 | 1 row"));
    CHECK(!contains(lines, "  t200 | 1 row"));
    CHECK(contains(lines, "  … 100 more tables"));
    CHECK(contains(lines, "## t000 | 1 row · 2 columns"));
    CHECK(contains(lines, "## t003 | 1 row · 2 columns"));
    CHECK(!contains(lines, "## t004 | 1 row · 2 columns"));
    CHECK(contains(lines, "R3:\t3\tt003"));
    CHECK(!contains(lines, "R4:\t4\tt004"));

    const auto report = eve::data::sqliteReport(read, english(), 120);
    EQ(report.glance.size(), 5);
    EQ(report.glance[0], (std::pair<std::wstring, std::wstring>{L"t000", L"1"}));
    EQ(report.glance[4], (std::pair<std::wstring, std::wstring>{L"t004", L"1"}));
    EQ(report.glanceMore, L"+ 295 more tables");
    EQ(report.subtitle, L"300 tables · 300 rows");
    const auto p = eve::data::sqliteProperties(read, english());
    EQ(detail(p, L"Database tables"), L"300");
    EQ(p.comment, L"SQLite database — 300 tables · 300 rows");
    EQ(p.lines, 300);
    EQ(p.columns, 2);
}

EVE_TEST(data_sqlite_schema_with_thousands_of_objects_is_capped_but_counted) {
    Db db(4096);
    db.addTable("t", "CREATE TABLE t(a)", {{1, {I(1)}}});
    for (int i = 0; i < 4200; ++i) {
        const auto name = "v" + std::to_string(i);
        db.addView(name, "CREATE VIEW " + name + " AS SELECT 1");
    }
    const auto read = readDb(db.finish());
    EQ(read.views, 4200);
    EQ(read.tables, 1);
    EQ(read.objects.size(), 4096);                       // the list is capped, the totals keep counting
    EQ(read.rows, 1);
    const auto lines = linesOf(read);
    CHECK(contains(lines, "## Views | 4,200"));
    CHECK(contains(lines, "  v0"));
    CHECK(contains(lines, "  v59"));
    CHECK(!contains(lines, "  v60"));
    CHECK(contains(lines, "  … 4140 more items"));
    EQ(detail(eve::data::sqliteProperties(read, english()), L"Views"), L"4200");
    EQ(lines.size(), 70);                                // the table section, the heading, 60 views and the "more" note
}

EVE_TEST(data_sqlite_hints_recognise_well_known_schemas) {
    const std::vector<std::pair<std::vector<std::string>, std::wstring>> cases{
        {{"moz_places", "moz_bookmarks", "moz_historyvisits"}, L"Firefox places"},
        {{"moz_cookies"}, L"Firefox cookies"},
        {{"moz_formhistory"}, L"Firefox form history"},
        {{"urls", "visits", "keyword_search_terms"}, L"Chromium history"},
        {{"Z_PRIMARYKEY", "Z_METADATA", "ZPERSON"}, L"Apple Core Data"},
        {{"auth_user", "django_migrations"}, L"Django"},
        {{"__EFMigrationsHistory", "Blogs"}, L"Entity Framework"},
        {{"alembic_version"}, L"Alembic"},
        {{"notes", "android_metadata"}, L"Android"},
        {{"Layer", "Canvas", "CanvasPreview"}, L"Clip Studio"},
        {{"django_migrations", "moz_places"}, L"Firefox places"},
        {{"alembic_version", "django_migrations"}, L"Django"},
        {{"urls"}, L""},
        {{"visits"}, L""},
        {{"Z_PRIMARYKEY"}, L""},
        {{"Canvas"}, L""},
        {{"CanvasPreview"}, L""},
        {{"MOZ_PLACES"}, L""},
        {{"Django_Migrations"}, L""},
        {{"users", "orders"}, L""},
        {{}, L""}};
    for (const auto& [names, hint] : cases) {
        Db db(512);
        for (const auto& name : names) db.addTable(name, "CREATE TABLE \"" + name + "\"(a)", {{1, {I(1)}}});
        const auto read = readDb(db.finish());
        if (read.hint != hint) EQ(read.hint, hint);
        const auto report = eve::data::sqliteReport(read, english(), 120);
        EQ(report.title, hint.empty() ? std::wstring(L"SQLite database") : L"SQLite · " + hint);
        const auto p = eve::data::sqliteProperties(read, english());
        CHECK(hasDetail(p, L"Application") == !hint.empty());
        if (!hint.empty()) EQ(detail(p, L"Application"), hint);
        EQ(eve::data::sqliteReport(read, french(), 120).title,
           hint.empty() ? std::wstring(french().text(L"SQLite database")) : L"SQLite · " + hint);
    }
    Db views(512);
    views.addView("moz_places", "CREATE VIEW moz_places AS SELECT 1");
    views.addView("django_migrations", "CREATE VIEW django_migrations AS SELECT 1");
    EQ(readDb(views.finish()).hint, L"");
}

EVE_TEST(data_sqlite_header_fields_reach_the_properties) {
    Db::Meta meta;
    meta.userVersion = 7;
    meta.applicationId = 0x0f055111;
    meta.freePages = 3;
    auto file = singleTable(meta);
    auto read = readDb(file);
    EQ(read.header.userVersion, 7);
    EQ(read.header.applicationId, 0x0f055111u);
    EQ(read.header.freelist, 3);
    EQ(read.header.pages, 5);                            // page 1, the table and the three free pages
    EQ(read.hint, L"Fossil repository");
    auto p = eve::data::sqliteProperties(read, english());
    EQ(detail(p, L"user_version"), L"7");
    EQ(detail(p, L"Application id"), L"0x0F055111 (Fossil repository)");
    EQ(detail(p, L"Application"), L"Fossil repository");
    EQ(detail(p, L"Free pages"), L"3");
    EQ(detail(p, L"Pages"), L"5");
    EQ(detail(p, L"Written by"), L"SQLite 3.45.1");
    EQ(eve::data::sqliteReport(read, english(), 120).title, L"SQLite · Fossil repository");

    const std::vector<std::pair<uint32_t, std::wstring>> ids{
        {0x0f055112, L"Fossil checkout"}, {0x0f055113, L"Fossil configuration"}, {0x42654462, L"Bentley BeSQLite"},
        {0x42654c6e, L"Bentley localization"}, {0x47504b47, L"GeoPackage"}, {0x47503130, L"GeoPackage 1.0"},
        {0x45737269, L"Esri geodatabase"}, {0x4d504258, L"MBTiles"}, {0x6a035744, L"TeXnicard"}, {0x12345678, L""}};
    for (const auto& [id, name] : ids) {
        Db::Meta m;
        m.applicationId = id;
        p = eve::data::sqliteProperties(readDb(singleTable(m)), english());
        EQ(detail(p, L"Application id"), std::format(L"0x{:08X}", id) + (name.empty() ? L"" : L" (" + name + L")"));
        CHECK(hasDetail(p, L"Application") == !name.empty());
    }
    Db::Meta monotone;
    monotone.userVersion = 0x5f4d544e;
    read = readDb(singleTable(monotone));
    EQ(read.hint, L"Monotone");
    EQ(detail(eve::data::sqliteProperties(read, english()), L"Application id"), L"0");

    const std::vector<std::pair<uint32_t, std::wstring>> versions{
        {3045001, L"SQLite 3.45.1"}, {3008011, L"SQLite 3.8.11"}, {3000000, L"SQLite 3.0.0"}, {3050004, L"SQLite 3.50.4"},
        {4000000, L"SQLite 4.0.0"}};
    for (const auto& [number, text] : versions) {
        Db::Meta m;
        m.version = number;
        EQ(detail(eve::data::sqliteProperties(readDb(singleTable(m)), english()), L"Written by"), text);
    }
    Db::Meta unknown;
    unknown.version = 0;
    CHECK(!hasDetail(eve::data::sqliteProperties(readDb(singleTable(unknown)), english()), L"Written by"));

    Db::Meta wal;
    wal.wal = true;
    read = readDb(singleTable(wal));
    CHECK(read.header.wal);
    EQ(detail(eve::data::sqliteProperties(read, english()), L"Journal mode"), L"WAL");
    EQ(detail(eve::data::sqliteProperties(read, french()), L"Mode de journalisation"), L"WAL");
    const auto report = eve::data::sqliteReport(read, english(), 120);
    EQ(linesOf(read).front(), std::string("WAL mode: recent changes live in the -wal file"));
    const auto chips = chipsOf(report);
    CHECK(std::ranges::find(chips, "WAL") != chips.end());
    EQ(detail(eve::data::sqliteProperties(readDb(singleTable({})), english()), L"Journal mode"), L"Rollback journal");
    EQ(detail(eve::data::sqliteProperties(readDb(singleTable({})), french()), L"Mode de journalisation"), L"Journal de restauration");
}

EVE_TEST(data_sqlite_empty_database_and_empty_table) {
    Db empty(512);
    const auto none = readDb(empty.finish());
    EQ(none.tables, 0);
    EQ(none.rows, 0);
    CHECK(none.objects.empty() && !none.partial);
    EQ_LINES(linesOf(none), std::vector<std::string>{"No tables"});
    EQ_LINES(linesOf(none, french()), std::vector<std::string>{"Aucune table"});
    auto p = eve::data::sqliteProperties(none, english());
    EQ(p.comment, L"SQLite database — 0 tables · 0 rows");
    EQ(p.columns, 0);
    EQ(p.lines, 0);
    EQ(detail(p, L"Database tables"), L"0");

    Db db(512);
    db.addTable("t", "CREATE TABLE t(a, b)");
    db.addTable("u", "CREATE TABLE u(x)", {{1, {I(1)}}});
    const auto read = readDb(db.finish());
    EQ(tableOf(read, L"t").rows, 0);
    CHECK(tableOf(read, L"t").counted && tableOf(read, L"t").exact && tableOf(read, L"t").sample.empty());
    const std::vector<std::string> expected{
        "## Database tables | 2", "  t | 0 rows", "  u | 1 row", "",
        "## t | 0 rows · 2 columns", "  a · b", "  No rows", "",
        "## u | 1 row · 1 column", "  x", "H1:\tx", "R1:\t1"};
    EQ_LINES(linesOf(read), expected);
    p = eve::data::sqliteProperties(read, english());
    EQ(p.comment, L"SQLite database — 2 tables · 1 row");
    EQ(p.columns, 2);

    auto glance = steady();
    glance.sampleTables = 0;
    glance.count = false;
    const auto bare = readDb(singleTable({}), glance);
    CHECK(!tableOf(bare, L"t").sampled && !tableOf(bare, L"t").counted);
    const auto lines = linesOf(bare);
    CHECK(contains(lines, "## Database tables | 1"));
    CHECK(contains(lines, "  t"));
    for (const auto& line : lines) CHECK(!line.starts_with("R0:"));
}
