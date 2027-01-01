#include "t_data_pq.h"

// Parquet in the data viewer, against the real files of t_data_fixtures.h (written by pyarrow, and cross-checked with
// it value by value): the footer, every codec and encoding the reader supports, logical types, nested columns, the
// reports and the properties. Files that no writer produces are built in t_data_parquet_hostile.cpp.
using namespace tests;
using namespace tests::sq;
using namespace tests::pq;
namespace fx = tests::fixtures;

namespace {
using State = dpq::Sample::State;
using V = dpq::Value::Kind;

Decoded load(const fixtures::Blob& f, size_t rows = 20) { return decode(blob(f), rows); }
dv::Report parquetOf(const Decoded& d, const Language& language = english(), size_t chars = 120) {
    return eve::data::parquetReport(d.meta, &d.rows, language, chars);
}
const dpq::Element& field(const Decoded& d, size_t column) { return d.meta.schema.at(d.meta.fields.at(column)); }
std::vector<std::string> fieldNames(const Decoded& d) {
    std::vector<std::string> out;
    for (size_t i = 0; i < d.meta.fields.size(); ++i) out.push_back(field(d, i).name);
    return out;
}
std::wstring textOf(const dpq::Element& e, const dpq::Value& v) { return eve::data::parquetCell(e, v, english()).text; }

// A double as the viewer prints it: the shortest text that reads back, with ".0" for whole numbers.
std::wstring real(double v) {
    auto text = std::format("{}", v);
    if (text.find_first_of(".eE") == std::string::npos) text += ".0";
    return std::wstring(text.begin(), text.end());
}
std::wstring real(float v) {
    auto text = std::format("{}", v);
    if (text.find_first_of(".eE") == std::string::npos) text += ".0";
    return std::wstring(text.begin(), text.end());
}
std::wstring num(int64_t v) { return std::to_wstring(v); }
std::wstring fox(int r) { return std::format(L"the quick brown fox {} jumps over the lazy dog {}", r % 5, r % 3); }

// The minimum, maximum and null count of one column as the report prints them.
struct Stat {
    std::wstring min, max;
    int64_t nulls;
};
Stat statOf(const Decoded& d, size_t column) {
    const auto& e = field(d, column);
    const auto s = dpq::summarize(d.meta, e);
    Stat out{L"", L"", s.nulls};
    if (s.min) out.min = textOf(e, *s.min);
    if (s.max) out.max = textOf(e, *s.max);
    return out;
}
}

EVE_TEST(data_parquet_real_plain_types_are_decoded_exactly) {
    const auto file = blob(fx::pqPlain);
    const auto d = decode(file);
    const auto& m = d.meta;
    EQ(m.version, 2);
    EQ(m.rows, 8);
    EQ(m.groupCount, 1);
    EQ(m.groups.size(), 1);
    EQ(m.leaves, 7);
    EQ(m.fileSize, file.size());
    CHECK(m.flat && !m.truncated && m.footerSize > 100 && m.footerSize < file.size());
    EQ(m.createdBy, "parquet-cpp-arrow version 25.0.0");
    EQ(fieldNames(d), std::vector<std::string>({"id", "i32", "f32", "f64", "flag", "name", "raw"}));

    using T = dpq::Type;
    const T types[]{T::int64, T::int32, T::float32, T::float64, T::boolean, T::byteArray, T::byteArray};
    for (size_t i = 0; i < 7; ++i) {
        EQ(field(d, i).type, types[i]);
        EQ(field(d, i).repetition, i == 0 ? dpq::Repetition::required : dpq::Repetition::optional);
        EQ(field(d, i).leaf, i);
        CHECK(!field(d, i).nested);
    }
    EQ(field(d, 5).logical.kind, dpq::Logical::Kind::string);
    EQ(field(d, 6).logical.kind, dpq::Logical::Kind::none);

    EQ(d.rows.count, 8);
    CHECK(!d.rows.partial);
    for (const auto& f : d.rows.fields) {
        EQ(f.state, State::ok);
        EQ(f.values.size(), 8);
    }
    EQ(rowTexts(d, 0), W({L"1", L"0", L"0.0", L"0.0", L"true", L"alpha", L"x'0001'"}));
    EQ(rowTexts(d, 1), W({L"2", L"-1", L"1.5", L"1.5", L"false", L"''", L"''"}));
    EQ(rowTexts(d, 2), W({L"3", L"2147483647", L"-2.25", L"-2.25", L"true", L"NULL", L"NULL"}));
    EQ(rowTexts(d, 3), W({L"4", L"-2147483648", L"0.1", L"0.1", L"true", L"héllo wörld", L"x'ffffff'"}));
    EQ(rowTexts(d, 4), W({L"5", L"7", L"16777216.0", L"1e+300", L"false", L"日本語", L"abc"}));
    EQ(rowTexts(d, 5), W({L"6", L"8", L"-0.0", L"-0.0", L"false", L"😀", L"BLOB (20 bytes)"}));
    // Tabs and line feeds inside a text are shown as spaces; a one-line cell cannot hold them.
    EQ(rowTexts(d, 6), W({L"7", L"NULL", L"Inf", L"-Inf", L"NULL", L"a,b c d", L"x'80'"}));
    EQ(rowTexts(d, 7), W({L"8", L"10", L"3.4028235e+38", L"5e-324", L"true", std::wstring(40, L'x').c_str(), L"z"}));

    // What is behind the text: the value kinds and payloads.
    const auto& i32 = d.rows.fields[1].values;
    EQ(i32[2].kind, V::integer);
    EQ(i32[2].integer, INT32_MAX);
    EQ(i32[3].integer, INT32_MIN);
    EQ(i32[6].kind, V::null);
    const auto& f32 = d.rows.fields[2].values;
    CHECK(f32[3].single);
    EQ(f32[3].real, static_cast<double>(0.1f));
    CHECK(std::isinf(f32[6].real) && f32[6].real > 0);
    const auto& f64 = d.rows.fields[3].values;
    CHECK(!f64[3].single);
    EQ(f64[3].real, 0.1);
    EQ(f64[7].real, 5e-324);
    CHECK(std::signbit(f64[5].real) && f64[5].real == 0.0);
    const auto& flag = d.rows.fields[4].values;
    EQ(flag[0].kind, V::boolean);
    EQ(flag[0].integer, 1);
    EQ(flag[1].integer, 0);
    EQ(flag[6].kind, V::null);
    const auto& name = d.rows.fields[5].values;
    EQ(name[5].kind, V::bytes);
    EQ(name[5].bytes, "\xF0\x9F\x98\x80");
    EQ(name[7].size, 40);
    EQ(name[1].size, 0);
    const auto& raw = d.rows.fields[6].values;
    EQ(raw[5].size, 20);
    EQ(raw[5].bytes.size(), 20);
    for (size_t i = 0; i < 20; ++i) EQ(static_cast<uint8_t>(raw[5].bytes[i]), i);
    EQ(raw[0].bytes, std::string("\x00\x01", 2));
}

EVE_TEST(data_parquet_real_column_statistics_come_from_the_footer) {
    const auto d = load(fx::pqPlain);
    const auto stat = [&](size_t i) { return statOf(d, i); };
    EQ(stat(0).min, L"1");
    EQ(stat(0).max, L"8");
    EQ(stat(0).nulls, 0);
    EQ(stat(1).min, L"-2147483648");
    EQ(stat(1).max, L"2147483647");
    EQ(stat(1).nulls, 1);
    EQ(stat(2).min, L"-2.25");
    EQ(stat(2).max, L"Inf");
    EQ(stat(3).min, L"-Inf");
    EQ(stat(3).max, L"1e+300");
    EQ(stat(4).min, L"false");
    EQ(stat(4).max, L"true");
    EQ(stat(4).nulls, 1);
    EQ(stat(5).min, L"''");
    EQ(stat(5).max, L"😀");
    EQ(stat(5).nulls, 1);
    EQ(stat(6).max, L"x'ffffff'");

    const auto s = dpq::summarize(d.meta, field(d, 0));
    EQ(s.values, 8);
    EQ(s.codecs, 1u << dpq::codec::uncompressed);
    CHECK(s.encodings & (1u << dpq::encoding::plain));
    CHECK(!(s.encodings & (1u << dpq::encoding::rleDictionary)));
    EQ(s.compressed, s.uncompressed);
    CHECK(s.compressed > 100);

    // A file without statistics says "unknown" (-1), never zero.
    const auto none = load(fx::pqEmpty);
    EQ(dpq::summarize(none.meta, field(none, 0)).nulls, -1);
    CHECK(!dpq::summarize(none.meta, field(none, 0)).min);
    const auto ints = load(fx::pqInt96);
    EQ(dpq::summarize(ints.meta, field(ints, 0)).nulls, -1);
}

EVE_TEST(data_parquet_real_dictionary_pages_give_every_row) {
    const auto d = load(fx::pqDict, 100);
    EQ(d.meta.rows, 36);
    EQ(d.rows.count, 36);
    for (const auto& f : d.rows.fields) EQ(f.state, State::ok);
    // n: i % 4 with a NULL on every sixth row; color: ten words; w: thirds of two.
    const wchar_t* const words[]{L"red", L"green", L"blue", L"red", L"red", L"green", L"''", L"NULL", L"blue", L"violet"};
    const wchar_t* const weights[]{L"0.0", L"0.5", L"1.0"};
    for (int i = 0; i < 36; ++i)
        EQ(rowTexts(d, static_cast<size_t>(i)), W({i % 6 == 5 ? L"NULL" : num(i % 4).c_str(), words[i % 10], weights[i % 3]}));
    for (const auto& chunk : d.meta.groups[0].chunks) {
        CHECK(chunk.dictionaryPage >= 0 && chunk.dataPage > chunk.dictionaryPage);
        CHECK(std::ranges::find(chunk.encodings, dpq::encoding::plain) != chunk.encodings.end());
    }
    const auto n = statOf(d, 0), color = statOf(d, 1), w = statOf(d, 2);
    EQ(n.min, L"0");
    EQ(n.max, L"3");
    EQ(n.nulls, 6);
    EQ(color.min, L"''");
    EQ(color.max, L"violet");
    EQ(color.nulls, 3);
    EQ(w.min, L"-0.0");                 // writers record -0.0 as the minimum when zeros are present
    EQ(w.max, L"1.0");
    EQ(w.nulls, 0);
    // The default sample is the first 20 rows of the same values.
    EQ(load(fx::pqDict).rows.count, 20);
    EQ(columnTexts(load(fx::pqDict), 2).back(), L"0.5");
}

EVE_TEST(data_parquet_real_every_codec_decodes_to_the_same_rows) {
    struct Case {
        const fixtures::Blob* file;
        int32_t codec;
        const char* name;
        bool dictionary;
    };
    const Case cases[]{{&fx::pqSnappy, dpq::codec::snappy, "SNAPPY", false}, {&fx::pqGzip, dpq::codec::gzip, "GZIP", false},
                       {&fx::pqZstd, dpq::codec::zstd, "ZSTD", false},       {&fx::pqLz4, dpq::codec::lz4Raw, "LZ4_RAW", false},
                       {&fx::pqSnappyDict, dpq::codec::snappy, "SNAPPY", true}};
    for (const auto& c : cases) {
        const auto d = load(*c.file, 40);
        EQ(d.meta.rows, 40);
        EQ(d.rows.count, 40);
        EQ(d.meta.groups[0].chunks.size(), 3);
        for (const auto& chunk : d.meta.groups[0].chunks) {
            EQ(chunk.codec, c.codec);
            EQ(dpq::codecName(chunk.codec), c.name);
            EQ(chunk.dictionaryPage >= 0, c.dictionary);
            CHECK(dpq::codecSupported(chunk.codec));
        }
        for (int r = 0; r < 40; ++r) {
            const auto row = rowTexts(d, static_cast<size_t>(r));
            EQ(row[0], num(r));
            EQ(row[1], fox(r));
            EQ(row[2], r % 4 == 0 ? num(r / 4) + L".0" : real(r * 0.25));
        }
        EQ(chipsOf(parquetOf(d)).back(), c.name);
    }
    // The files of different codecs hold the same values but not the same bytes.
    CHECK(blob(fx::pqSnappy) != blob(fx::pqGzip) && blob(fx::pqGzip) != blob(fx::pqZstd));
    EQ(dpq::codecName(dpq::codec::lzo), "LZO");
    EQ(dpq::codecName(dpq::codec::brotli), "BROTLI");
    EQ(dpq::codecName(dpq::codec::lz4), "LZ4");
    EQ(dpq::codecName(dpq::codec::uncompressed), "UNCOMPRESSED");
    EQ(dpq::codecName(99), "CODEC 99");
    CHECK(!dpq::codecSupported(dpq::codec::brotli) && !dpq::codecSupported(dpq::codec::lzo) && !dpq::codecSupported(99));
    CHECK(dpq::codecSupported(dpq::codec::lz4));
}

EVE_TEST(data_parquet_real_an_unsupported_codec_is_marked_and_the_rest_stays_readable) {
    const auto d = load(fx::pqBrotli, 40);
    EQ(d.meta.rows, 40);
    EQ(d.rows.fields.size(), 3);
    for (const auto& f : d.rows.fields) {
        EQ(f.state, State::codec);
        CHECK(f.values.empty());
    }
    EQ(d.rows.count, 0);
    CHECK(!d.rows.partial);
    // The footer still tells everything about the columns.
    EQ(statOf(d, 0).min, L"0");
    EQ(statOf(d, 0).max, L"39");
    EQ(statOf(d, 2).max, L"9.75");
    const auto lines = flat(parquetOf(d));
    CHECK(contains(lines, "## First rows | 1 / 40"));       // only markers: one row says it all
    const auto marker = std::ranges::find_if(lines, [](const std::string& l) { return l.starts_with("R0:"); });
    CHECK(marker != lines.end());
    EQ(*marker, "R0:\t(unsupported codec)\t(unsupported codec)\t(unsupported codec)");
    CHECK(contains(lines, "  … 39 more rows"));
    CHECK(contains(lines, "## Column statistics | "));
    EQ(chipsOf(parquetOf(d)).back(), "BROTLI");
    EQ(eve::data::parquetProperties(d.meta, english()).columns, 3);
}

EVE_TEST(data_parquet_real_logical_types_are_formatted_by_their_annotation) {
    const auto d = load(fx::pqLogical);
    EQ(d.meta.rows, 3);
    EQ(d.rows.count, 3);
    EQ(d.meta.fields.size(), 16);
    EQ(rowTexts(d, 0), W({L"1969-12-31", L"2024-05-01 12:30:45.123", L"2024-05-01T12:30:45.123456Z",
                          L"1970-01-01 00:00:00.000000001", L"01:02:03", L"01:02:03.000004", L"123.45", L"123456789.012",
                          L"12345678901234567890.1234", L"0", L"0", L"-32768", L"00010203-0405-0607-0809-0a0b0c0d0e0f", L"1.5",
                          L"x'01020304'", L"{\"a\":1}"}));
    EQ(rowTexts(d, 1), W({L"2024-02-29", L"2025-06-05 12:30:45.123", L"NULL", L"2023-11-14 22:13:20.123456789", L"23:59:59",
                          L"12:00:00", L"-0.01", L"-1.500", L"-99999999999999999999.9999", L"200", L"9223372036854775808",
                          L"0", L"ffffffff-ffff-ffff-ffff-ffffffffffff", L"-2.0", L"x'00000000'", L"[]"}));
    EQ(rowTexts(d, 2), W({L"0001-01-01", L"1960-01-01 00:00:00", L"1999-12-31T23:59:59.999999Z",
                          L"1969-12-31 23:59:59.999999999", L"00:00:00", L"NULL", L"NULL", L"0.000", L"0.0001", L"255",
                          L"18446744073709551615", L"32767", L"00000000-0000-0000-0000-000000000000", L"65504.0",
                          L"x'deadbeef'", L"NULL"}));

    using K = dpq::Logical::Kind;
    using U = dpq::Logical::Unit;
    const auto& ts = field(d, 2).logical;
    EQ(ts.kind, K::timestamp);
    EQ(ts.unit, U::micros);
    CHECK(ts.utc && !field(d, 1).logical.utc);
    EQ(field(d, 1).logical.unit, U::millis);
    EQ(field(d, 3).logical.unit, U::nanos);
    EQ(field(d, 6).logical.kind, K::decimal);
    EQ(field(d, 6).logical.precision, 5);
    EQ(field(d, 6).logical.scale, 2);
    EQ(field(d, 8).logical.precision, 30);
    EQ(field(d, 9).logical.kind, K::integer);
    CHECK(!field(d, 9).logical.isSigned && field(d, 9).logical.bits == 8);
    CHECK(field(d, 11).logical.isSigned && field(d, 11).logical.bits == 16);
    EQ(field(d, 12).logical.kind, K::uuid);
    EQ(field(d, 13).logical.kind, K::float16);
    EQ(field(d, 14).type, dpq::Type::fixed);
    EQ(field(d, 14).length, 4);

    // The statistics are formatted by the same annotations as the values.
    EQ(statOf(d, 0).min, L"0001-01-01");
    EQ(statOf(d, 0).max, L"2024-02-29");
    EQ(statOf(d, 2).nulls, 1);
    EQ(statOf(d, 6).min, L"-0.01");
    EQ(statOf(d, 8).min, L"-99999999999999999999.9999");
    EQ(statOf(d, 10).max, L"18446744073709551615");
    EQ(statOf(d, 13).max, L"65504.0");
}

EVE_TEST(data_parquet_real_int96_timestamps_keep_their_microseconds) {
    const auto d = load(fx::pqInt96);
    EQ(d.meta.fields.size(), 1);
    EQ(field(d, 0).type, dpq::Type::int96);
    EQ(columnTexts(d, 0), std::vector<std::wstring>({L"2024-05-01 12:30:45.123456", L"1970-01-01 00:00:00", L"NULL"}));
    EQ(d.rows.fields[0].values[0].size, 12);
    EQ(d.rows.fields[0].values[0].bytes.size(), 12);
}

EVE_TEST(data_parquet_real_nested_columns_are_marked_never_guessed) {
    const auto d = load(fx::pqNested);
    const auto& m = d.meta;
    EQ(m.rows, 3);
    CHECK(!m.flat && !m.truncated);
    EQ(m.leaves, 7);
    EQ(m.fields.size(), 5);
    EQ(fieldNames(d), std::vector<std::string>({"id", "tags", "point", "attrs", "name"}));
    EQ(m.schema.size(), 13);                            // root, 5 fields, the list and key_value groups, 5 inner leaves
    CHECK(!field(d, 0).nested && field(d, 1).nested && field(d, 2).nested && field(d, 3).nested && !field(d, 4).nested);
    EQ(field(d, 1).type, dpq::Type::none);
    EQ(field(d, 1).logical.kind, dpq::Logical::Kind::list);
    EQ(field(d, 3).logical.kind, dpq::Logical::Kind::map);
    // Leaves of nested groups sit below their fields; the chunks follow the leaf order.
    EQ(m.groups[0].chunks.size(), 7);
    const std::vector<std::string> paths{"id", "tags.list.element", "point.x", "point.y", "attrs.key_value.key",
                                         "attrs.key_value.value", "name"};
    std::vector<std::string> seen, stack;
    for (size_t i = 1; i < m.schema.size(); ++i) {
        const auto& e = m.schema[i];
        stack.resize(e.depth);
        stack.push_back(e.name);
        if (e.leaf >= 0) {
            std::string path;
            for (const auto& part : stack) path += (path.empty() ? "" : ".") + part;
            EQ(static_cast<size_t>(e.leaf), seen.size());
            seen.push_back(path);
        }
    }
    EQ(seen, paths);

    EQ(d.rows.fields[0].state, State::ok);
    EQ(d.rows.fields[1].state, State::nested);
    EQ(d.rows.fields[2].state, State::nested);
    EQ(d.rows.fields[3].state, State::nested);
    EQ(d.rows.fields[4].state, State::ok);
    EQ(d.rows.count, 3);
    EQ(columnTexts(d, 0), std::vector<std::wstring>({L"1", L"2", L"3"}));
    EQ(columnTexts(d, 4), std::vector<std::wstring>({L"one", L"two", L"three"}));
    CHECK(d.rows.fields[1].values.empty());

    const auto report = flat(parquetOf(d));
    EQ(report[2], "## Schema | 7 leaf columns");
    for (const auto* line : {"R0:\t1\t(nested)\t(nested)\t(nested)\tone", "R0:\t3\t(nested)\t(nested)\t(nested)\tthree",
                             "  tags | group · LIST", "    list | group · repeated", "      element | BYTE_ARRAY · STRING",
                             "  attrs | group · MAP", "      key | BYTE_ARRAY · STRING · required"})
        CHECK(contains(report, line));
    EQ(detail(eve::data::parquetProperties(m, english()), L"Leaf columns"), L"7");
    EQ(eve::data::parquetProperties(m, english()).columns, 5);
    // Statistics are still listed per leaf, by dotted path.
    CHECK(contains(report, "R1:\ttags.list.element\tUNCOMPRESSED\tPLAIN+DICT\t69 B\ta\tb\t2"));
    CHECK(contains(report, "R1:\tattrs.key_value.value\tUNCOMPRESSED\tPLAIN+DICT\t90 B\t1\t3\t1"));
}

EVE_TEST(data_parquet_real_row_groups_are_walked_in_order) {
    const auto d = load(fx::pqGroups, 100);
    EQ(d.meta.groupCount, 3);
    EQ(d.meta.groups.size(), 3);
    EQ(d.meta.groups[0].rows, 4);
    EQ(d.meta.groups[1].rows, 4);
    EQ(d.meta.groups[2].rows, 2);
    CHECK(!d.meta.truncated);
    EQ(d.rows.count, 10);
    for (int i = 0; i < 10; ++i) EQ(rowTexts(d, static_cast<size_t>(i)), W({num(i).c_str(), std::format(L"row{}", i).c_str()}));
    // A sample that ends inside a later group, and one inside the first.
    EQ(decode(blob(fx::pqGroups), 6).rows.count, 6);
    EQ(columnTexts(decode(blob(fx::pqGroups), 6), 1).back(), L"row5");
    EQ(columnTexts(decode(blob(fx::pqGroups), 3), 0), std::vector<std::wstring>({L"0", L"1", L"2"}));
    // Statistics merge over the groups: the smallest minimum and the largest maximum.
    EQ(statOf(d, 0).min, L"0");
    EQ(statOf(d, 0).max, L"9");
    EQ(statOf(d, 0).nulls, 0);
    EQ(dpq::summarize(d.meta, field(d, 0)).values, 10);
    // Each group is listed with its own sizes.
    const auto lines = flat(parquetOf(d));
    CHECK(contains(lines, "## Row groups | 3"));
    CHECK(contains(lines, "R2:\t0\t4\t174 B\t174 B"));
    CHECK(contains(lines, "R2:\t2\t2\t142 B\t142 B"));
    EQ(chipsOf(parquetOf(d))[3], "3 row groups");
}

EVE_TEST(data_parquet_real_many_small_pages_are_all_decoded) {
    const auto d = load(fx::pqPages, 100);
    EQ(d.meta.rows, 60);
    EQ(d.rows.count, 60);
    CHECK(d.meta.groups[0].chunks[0].compressed > 60 * 8);      // 64-byte pages: the column is spread over many pages
    const auto ids = columnTexts(d, 0);
    for (int i = 0; i < 60; ++i) EQ(ids[static_cast<size_t>(i)], num(i));
    EQ(columnTexts(load(fx::pqPages), 0).size(), 20);
    EQ(columnTexts(load(fx::pqPages, 33), 0).back(), L"32");
}

EVE_TEST(data_parquet_real_data_page_v2_with_nulls) {
    const auto d = load(fx::pqV2, 24);
    EQ(d.rows.count, 24);
    for (const auto& f : d.rows.fields) EQ(f.state, State::ok);
    for (int i = 0; i < 24; ++i) {
        const auto row = rowTexts(d, static_cast<size_t>(i));
        EQ(row[0], num(i));
        EQ(row[1], i % 5 == 2 ? std::wstring(L"NULL") : std::format(L"v2-{}", i % 4));
        EQ(row[2], i % 7 == 0 ? std::wstring(L"NULL") : real(i / 8.0));
    }
    EQ(d.meta.groups[0].chunks[0].codec, dpq::codec::snappy);
    EQ(statOf(d, 1).nulls, 5);
    EQ(statOf(d, 2).nulls, 4);
}

EVE_TEST(data_parquet_real_delta_and_byte_stream_split_encodings) {
    for (const auto* file : {&fx::pqDelta, &fx::pqDeltaV2}) {
        const auto d = load(*file, 40);
        EQ(d.rows.count, 40);
        for (const auto& f : d.rows.fields) EQ(f.state, State::ok);
        for (int k = 0; k < 40; ++k) {
            const auto row = rowTexts(d, static_cast<size_t>(k));
            EQ(row[0], num(int64_t(k) * k - 100));
            EQ(row[1], k % 4 == 1 ? std::wstring(L"NULL") : num(k * 3 - 20));
            EQ(row[2], std::format(L"name-{:03}-{}", k, std::wstring(static_cast<size_t>(k % 5), L'z')));
            EQ(row[3], std::format(L"common/prefix/{}/item{}", k / 10, k));
            EQ(row[4], real(k / 7.0));
            EQ(row[5], real(static_cast<float>(k / 7.0)));
        }
        const auto& chunks = d.meta.groups[0].chunks;
        CHECK(chunks[0].encodings.end() != std::ranges::find(chunks[0].encodings, dpq::encoding::deltaBinaryPacked));
        CHECK(chunks[2].encodings.end() != std::ranges::find(chunks[2].encodings, dpq::encoding::deltaLengthByteArray));
        CHECK(chunks[3].encodings.end() != std::ranges::find(chunks[3].encodings, dpq::encoding::deltaByteArray));
        CHECK(chunks[4].encodings.end() != std::ranges::find(chunks[4].encodings, dpq::encoding::byteStreamSplit));
        EQ(statOf(d, 0).max, L"1421");
        EQ(statOf(d, 2).max, L"name-039-zzzz");
        EQ(statOf(d, 3).max, L"common/prefix/3/item39");
        EQ(statOf(d, 5).max, L"5.571429");
    }
    // Only the first rows are decoded, in the middle of a delta block as well.
    const auto few = load(fx::pqDelta, 5);
    EQ(few.rows.count, 5);
    EQ(columnTexts(few, 0), std::vector<std::wstring>({L"-100", L"-99", L"-96", L"-91", L"-84"}));
    EQ(load(fx::pqDeltaV2, 1).rows.count, 1);
    const auto lines = flat(parquetOf(load(fx::pqDelta, 40)));
    const auto row = std::ranges::find_if(lines, [](const std::string& l) { return l.starts_with("R1:\ti\t"); });
    CHECK(row != lines.end());
    CHECK(row->find("\tDELTA\t") != std::string::npos);
}

EVE_TEST(data_parquet_real_key_value_metadata) {
    const auto d = load(fx::pqMeta);
    EQ(d.meta.keyValues.size(), 3);
    const auto* note = d.meta.keyValue("note");
    CHECK(note && *note == "hello");
    const auto* pandas = d.meta.keyValue("pandas");
    CHECK(pandas && pandas->starts_with("{\"index_columns\""));
    CHECK(d.meta.keyValue("ARROW:schema") != nullptr);
    CHECK(d.meta.keyValue("absent") == nullptr);
    EQ(columnTexts(d, 0), std::vector<std::wstring>({L"1", L"2", L"3"}));
    EQ(columnTexts(d, 1), std::vector<std::wstring>({L"x", L"y", L"NULL"}));

    const auto lines = flat(parquetOf(d));
    CHECK(contains(lines, "## Metadata | 3"));
    CHECK(contains(lines, "  note"));
    CHECK(contains(lines, "    hello"));
    CHECK(contains(lines, "  ARROW:schema | (binary data)"));
    CHECK(contains(lines, "  pandas"));
    const auto json = std::ranges::find_if(lines, [](const std::string& l) { return l.starts_with("    {\"index_columns\""); });
    CHECK(json != lines.end());
}

EVE_TEST(data_parquet_real_a_file_without_rows_says_so) {
    const auto d = load(fx::pqEmpty);
    EQ(d.meta.rows, 0);
    EQ(d.meta.fields.size(), 7);
    EQ(d.rows.count, 0);
    const auto lines = flat(parquetOf(d));
    CHECK(contains(lines, "## First rows | 0 / 0"));
    CHECK(contains(lines, "  No rows"));
    CHECK(std::ranges::any_of(lines, [](const std::string& l) { return l.starts_with("R1:\tid\t") && l.ends_with("\t–"); }));
    EQ(chipsOf(parquetOf(d))[1], "0 rows");
    EQ(eve::data::parquetProperties(d.meta, english()).lines, 0);
    EQ(eve::data::parquetProperties(d.meta, english()).columns, 7);
    EQ(eve::data::parquetProperties(d.meta, french()).comment, L"Fichier Parquet — 7 colonnes · 0 ligne");
}

EVE_TEST(data_parquet_real_report_in_english_is_exact) {
    const auto d = load(fx::pqPlain);
    const auto report = parquetOf(d);
    EQ(narrow(report.title), "Parquet file");
    EQ(narrow(report.subtitle), "7 columns · 8 rows");
    EQ(report.glyph, dv::Glyph::columns);
    EQ(chipsOf(report), std::vector<std::string>({"2.0 KiB", "8 rows", "7 columns", "1 row group", "UNCOMPRESSED"}));
    EQ_LINES(flat(report), std::vector<std::string>({
        "Written by: parquet-cpp-arrow version 25.0.0",
        "",
        "## Schema | 7 columns",
        "  id | INT64 · required",
        "  i32 | INT32",
        "  f32 | FLOAT",
        "  f64 | DOUBLE",
        "  flag | BOOLEAN",
        "  name | BYTE_ARRAY · STRING",
        "  raw | BYTE_ARRAY",
        "",
        "## First rows | 8 / 8",
        "H0:\tid\ti32\tf32\tf64\tflag\tname\traw",
        "R0:\t1\t0\t0.0\t0.0\ttrue\talpha\tx'0001'",
        "R0:\t2\t-1\t1.5\t1.5\tfalse\t''\t''",
        "R0:\t3\t2147483647\t-2.25\t-2.25\ttrue\tNULL\tNULL",
        "R0:\t4\t-2147483648\t0.1\t0.1\ttrue\théllo wörld\tx'ffffff'",
        "R0:\t5\t7\t16777216.0\t1e+300\tfalse\t日本語\tabc",
        "R0:\t6\t8\t-0.0\t-0.0\tfalse\t😀\tBLOB (20 bytes)",
        "R0:\t7\tNULL\tInf\t-Inf\tNULL\ta,b c d\tx'80'",
        "R0:\t8\t10\t3.4028235e+38\t5e-324\ttrue\t" + std::string(40, 'x') + "\tz",
        "",
        "## Column statistics | ",
        "H1:\tcolumn\tcodec\tencoding\tsize\tmin\tmax\tnulls",
        "R1:\tid\tUNCOMPRESSED\tPLAIN\t129 B\t1\t8\t0",
        "R1:\ti32\tUNCOMPRESSED\tPLAIN\t81 B\t-2147483648\t2147483647\t1",
        "R1:\tf32\tUNCOMPRESSED\tPLAIN\t85 B\t-2.25\tInf\t0",
        "R1:\tf64\tUNCOMPRESSED\tPLAIN\t135 B\t-Inf\t1e+300\t0",
        "R1:\tflag\tUNCOMPRESSED\tPLAIN\t42 B\tfalse\ttrue\t1",
        "R1:\tname\tUNCOMPRESSED\tPLAIN\t145 B\t''\t😀\t1",
        "R1:\traw\tUNCOMPRESSED\tPLAIN\t96 B\t''\tx'ffffff'\t1",
        "",
        "## Row groups | 1",
        "H2:\t#\trows\tuncompressed\tcompressed",
        "R2:\t0\t8\t713 B\t713 B",
        "",
        "## Metadata | 1",
        "  ARROW:schema | (binary data)",
    }));
    // The thumbnail glance: the first five columns with their short types, and a hint for the rest.
    EQ(report.glance.size(), 5);
    EQ(narrow(report.glance[0].first), "id");
    EQ(narrow(report.glance[0].second), "INT64");
    EQ(narrow(report.glance[4].second), "BOOLEAN");
    EQ(narrow(report.glanceMore), "+ 2 more columns");
}

EVE_TEST(data_parquet_real_report_in_french_is_translated_throughout) {
    const auto d = load(fx::pqPlain);
    const auto report = parquetOf(d, french());
    EQ(narrow(report.title), "Fichier Parquet");
    EQ(narrow(report.subtitle), "7 colonnes · 8 lignes");
    const auto chips = chipsOf(report);
    EQ(chips.size(), 5);
    EQ(chips[1], "8 lignes");
    EQ(chips[2], "7 colonnes");
    EQ(chips[3], "1 groupe de lignes");
    const auto lines = flat(report);
    EQ(lines[0], "Écrit par : parquet-cpp-arrow version 25.0.0");
    for (const auto* wanted : {"## Schéma | 7 colonnes", "## Premières lignes | 8 / 8", "## Statistiques des colonnes | ",
                               "## Groupes de lignes | 1", "## Métadonnées | 1", "  ARROW:schema | (données binaires)",
                               "H1:\tcolonne\tcodec\tencodage\ttaille\tmin\tmax\tnuls",
                               "H2:\t#\tlignes\tdécompressé\tcompressé"})
        CHECK(contains(lines, wanted));
    // Nothing English is left in the headings of the body.
    for (const auto& line : lines)
        if (line.starts_with("## ")) {
            for (const auto* word : {"Schema", "First rows", "Column statistics", "Row groups", "Metadata"})
                CHECK(line.find(word) == std::string::npos);
        }
    const auto nested = flat(parquetOf(load(fx::pqNested), french()));
    CHECK(contains(nested, "## Schéma | 7 colonnes feuilles"));
    CHECK(std::ranges::any_of(nested, [](const std::string& l) { return l.find("(imbriquée)") != std::string::npos; }));
    const auto brotli = flat(parquetOf(load(fx::pqBrotli, 40), french()));
    CHECK(std::ranges::any_of(brotli, [](const std::string& l) { return l.find("(codec non pris en charge)") != std::string::npos; }));
    const auto empty = flat(parquetOf(load(fx::pqEmpty), french()));
    CHECK(contains(empty, "## Premières lignes | 0 / 0"));
    CHECK(contains(empty, "  Aucune ligne"));
}

EVE_TEST(data_parquet_real_properties_in_both_languages) {
    const auto d = load(fx::pqPlain);
    const auto en = eve::data::parquetProperties(d.meta, english());
    EQ(en.comment, L"Parquet file — 7 columns · 8 rows");
    EQ(en.bytes, blob(fx::pqPlain).size());
    EQ(en.columns, 7);
    EQ(en.lines, 8);
    EQ(detail(en, L"Row groups"), L"1");
    EQ(detail(en, L"Codecs"), L"UNCOMPRESSED");
    EQ(detail(en, L"Compressed size"), L"713 B");
    EQ(detail(en, L"Uncompressed size"), L"713 B");
    EQ(detail(en, L"Written by"), L"parquet-cpp-arrow version 25.0.0");
    EQ(detail(en, L"Format version"), L"2");
    CHECK(!hasDetail(en, L"Leaf columns"));

    const auto fr = eve::data::parquetProperties(d.meta, french());
    EQ(fr.comment, L"Fichier Parquet — 7 colonnes · 8 lignes");
    EQ(detail(fr, L"Groupes de lignes"), L"1");
    EQ(detail(fr, L"Codecs"), L"UNCOMPRESSED");
    EQ(detail(fr, std::wstring(french().text(L"Compressed size"))), L"713 o");
    EQ(detail(fr, L"Taille décompressée"), L"713 o");
    EQ(detail(fr, L"Écrit par"), L"parquet-cpp-arrow version 25.0.0");
    EQ(detail(fr, L"Version du format"), L"2");

    const auto codecs = eve::data::parquetProperties(load(fx::pqDeltaV2, 1).meta, english());
    EQ(detail(codecs, L"Codecs"), L"ZSTD");
    const auto groups = eve::data::parquetProperties(load(fx::pqGroups, 1).meta, english());
    EQ(detail(groups, L"Row groups"), L"3");
}

EVE_TEST(data_parquet_real_type_and_encoding_names) {
    using T = dpq::Type;
    EQ(dpq::typeName(T::boolean), "BOOLEAN");
    EQ(dpq::typeName(T::int32), "INT32");
    EQ(dpq::typeName(T::int64), "INT64");
    EQ(dpq::typeName(T::int96), "INT96");
    EQ(dpq::typeName(T::float32), "FLOAT");
    EQ(dpq::typeName(T::float64), "DOUBLE");
    EQ(dpq::typeName(T::byteArray), "BYTE_ARRAY");
    EQ(dpq::typeName(T::fixed), "FIXED_LEN_BYTE_ARRAY");
    EQ(dpq::encodingName(dpq::encoding::plain), "PLAIN");
    EQ(dpq::encodingName(dpq::encoding::plainDictionary), "PLAIN_DICTIONARY");
    EQ(dpq::encodingName(dpq::encoding::rle), "RLE");
    EQ(dpq::encodingName(dpq::encoding::bitPacked), "BIT_PACKED");
    EQ(dpq::encodingName(dpq::encoding::deltaBinaryPacked), "DELTA_BINARY_PACKED");
    EQ(dpq::encodingName(dpq::encoding::deltaLengthByteArray), "DELTA_LENGTH_BYTE_ARRAY");
    EQ(dpq::encodingName(dpq::encoding::deltaByteArray), "DELTA_BYTE_ARRAY");
    EQ(dpq::encodingName(dpq::encoding::rleDictionary), "RLE_DICTIONARY");
    EQ(dpq::encodingName(dpq::encoding::byteStreamSplit), "BYTE_STREAM_SPLIT");
}
