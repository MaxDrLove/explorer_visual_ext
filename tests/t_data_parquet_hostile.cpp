#include "t_data_pq.h"
#include <random>

// Parquet files that no writer produces: Thrift and codec vectors, footers that lie about their own size, pages that
// point outside the file, decompression bombs, exhausted budgets and random damage. Every reader must answer with a
// bounded amount of work and memory: failing is fine; crashing, hanging and allocating what a header claims are not.
using namespace tests;
using namespace tests::sq;
using namespace tests::pq;
namespace thr = eve::data::thrift;
namespace fx = tests::fixtures;

namespace {
using State = dpq::Sample::State;
using V = dpq::Value::Kind;
using Clock = std::chrono::steady_clock;
constexpr dpq::Type i32 = dpq::Type::int32;

Buffer octets(std::initializer_list<uint8_t> values) {
    Buffer out;
    for (const auto v : values) out.push_back(by(v));
    return out;
}
std::string hexOf(const std::string& s) {
    std::string out;
    for (const unsigned char c : s) out += std::format("{:02x}", c);
    return out;
}
std::chrono::milliseconds since(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
}

// What a parsed footer says, as text: two footers that mean the same thing describe themselves identically.
std::string describe(const dpq::Metadata& m) {
    std::string out = std::format("version {} rows {} groups {}/{} leaves {} flat {} truncated {} by '{}' size {}\n", m.version,
                                  m.rows, m.groups.size(), m.groupCount, m.leaves, m.flat, m.truncated, m.createdBy, m.fileSize);
    for (const auto& e : m.schema)
        out += std::format("{} t{} len{} rep{} kids{} conv{} kind{} unit{} utc{} signed{} scale{} prec{} bits{} depth{} leaf{} nested{}\n",
                           e.name, static_cast<int>(e.type), e.length, static_cast<int>(e.repetition), e.children, e.converted,
                           static_cast<int>(e.logical.kind), static_cast<int>(e.logical.unit), e.logical.utc, e.logical.isSigned,
                           e.logical.scale, e.logical.precision, e.logical.bits, e.depth, e.leaf, e.nested);
    for (const auto f : m.fields) out += std::format("field {}\n", f);
    for (const auto& g : m.groups) {
        out += std::format("group rows {} bytes {} packed {}\n", g.rows, g.bytes, g.compressed);
        for (const auto& c : g.chunks) {
            out += std::format("  chunk t{} codec {} values {} raw {} packed {} data {} dict {} nulls {} distinct {} min {}:{} max {}:{} enc",
                               static_cast<int>(c.type), c.codec, c.values, c.uncompressed, c.compressed, c.dataPage,
                               c.dictionaryPage, c.stats.nulls, c.stats.distinct, c.stats.hasMin, hexOf(c.stats.min),
                               c.stats.hasMax, hexOf(c.stats.max));
            for (const auto e : c.encodings) out += std::format(" {}", e);
            out += '\n';
        }
    }
    for (const auto& [key, value] : m.keyValues) out += std::format("kv {}={}\n", key, value);
    return out;
}

SchemaItem group(std::string name, int children, int repetition = 0) {
    SchemaItem g;
    g.name = std::move(name);
    g.type = -1;
    g.repetition = repetition;
    g.children = children;
    return g;
}
// A footer description with a root and the given elements, and one row group of `chunks` default chunks.
Buffer footerOf(std::vector<SchemaItem> schema, size_t chunks = 0) {
    FileInfo f;
    f.schema = std::move(schema);
    f.rows = 3;
    if (chunks) {
        GroupInfo g;
        g.rows = 3;
        g.chunks.assign(chunks, ChunkInfo{});
        f.groups.push_back(std::move(g));
    }
    return footer(f);
}
Result<dpq::Metadata> parseSchema(std::vector<SchemaItem> schema, size_t chunks = 0) {
    const auto bytes = footerOf(std::move(schema), chunks);
    return dpq::parseFooter(bytes, 4096);
}

// A footer written by hand: a root with `columns` INT32 leaves, then `groups` row groups of `chunksPerGroup` empty column
// chunks of three bytes each (a group without chunks is a single byte), so claims far beyond what a file could hold stay
// cheap to build. `more` adds fields after the row groups.
Buffer bareFooter(size_t columns, size_t groups, size_t chunksPerGroup, const std::function<void(Tc&)>& more = {}) {
    Tc t;
    t.i32(1, 1);
    t.list(2, cStruct, columns + 1);
    t.item();
    t.i32(3, 0);
    t.str(4, "schema");
    t.i32(5, static_cast<int64_t>(columns));
    t.shut();
    for (size_t i = 0; i < columns; ++i) {
        t.item();
        t.i32(1, 1);
        t.i32(3, 0);
        t.str(4, "c" + std::to_string(i));
        t.shut();
    }
    t.i64(3, 10);
    t.list(4, cStruct, groups);
    for (size_t g = 0; g < groups; ++g) {
        t.item();
        if (chunksPerGroup) {
            t.list(1, cStruct, chunksPerGroup);
            for (size_t c = 0; c < chunksPerGroup; ++c) {
                t.item();
                t.open(3);
                t.shut();
                t.shut();
            }
            t.i64(2, 1000);
            t.i64(3, 10);
        }
        t.shut();
    }
    if (more) more(t);
    t.byte(0);
    return std::move(t.out);
}
std::vector<SchemaItem> flatSchema(size_t columns) {
    std::vector<SchemaItem> schema{group("schema", static_cast<int>(columns))};
    for (size_t i = 0; i < columns; ++i) schema.push_back(leaf("c" + std::to_string(i), i32, 0));
    return schema;
}
// head magic + footer + a footer length that may lie + tail magic.
Buffer framed(const Buffer& footerBytes, uint64_t declared, std::string_view tail = "PAR1") {
    Buffer out = textBytes("PAR1");
    append(out, footerBytes);
    leTo(out, declared, 4);
    append(out, tail);
    return out;
}
// A file of one column: the chunk's bytes (a dictionary page of `dictionaryLength` bytes first, then data pages), the
// value count of its footer entry and the row count of the file.
Buffer oneColumn(SchemaItem item, Buffer pages, int64_t values, int64_t rows, int codec = 0, std::vector<int> encodings = {0, 3},
                 size_t dictionaryLength = 0) {
    Table t;
    t.rows = rows;
    t.column(std::move(item), std::move(pages), values, codec, std::move(encodings), dictionaryLength);
    return t.file();
}

// root -> g0 -> g1 -> ... -> one INT32 leaf `depth` levels down, in a file with one row group of one chunk.
FileInfo chainInfo(size_t depth) {
    FileInfo f;
    f.schema.push_back(group("schema", 1));
    for (size_t i = 0; i + 1 < depth; ++i) f.schema.push_back(group("g" + std::to_string(i), 1));
    f.schema.push_back(leaf("value", i32, 0));
    f.rows = 3;
    GroupInfo g;
    g.rows = 3;
    g.chunks.push_back(ChunkInfo{});
    f.groups.push_back(std::move(g));
    return f;
}

// A file of five typed columns, rich enough that any misreading of a field shows: logical types of every shape,
// statistics, dictionary offsets, two row groups, key-values.
FileInfo richInfo() {
    FileInfo f;
    f.schema.push_back(group("schema", 5));
    f.schema.push_back(leaf("id", i32, 0));
    auto name = leaf("name", dpq::Type::byteArray, 1);
    name.logical = [](Tc& t) {
        t.open(1);
        t.shut();
    };
    f.schema.push_back(name);
    auto ts = leaf("ts", dpq::Type::int64, 1);
    ts.logical = [](Tc& t) {            // TIMESTAMP(isAdjustedToUTC = true, MICROS)
        t.open(8);
        t.flag(1, true);
        t.open(2);
        t.open(2);
        t.shut();
        t.shut();
        t.shut();
    };
    f.schema.push_back(ts);
    auto price = leaf("price", dpq::Type::fixed, 0, 5);     // the legacy DECIMAL(30, 3) of 16 bytes
    price.length = 16;
    price.scale = 3;
    price.precision = 30;
    f.schema.push_back(price);
    auto age = leaf("age", i32, 1);
    age.logical = [](Tc& t) {           // INT(8, unsigned)
        t.open(10);
        t.i8(1, 8);
        t.flag(2, false);
        t.shut();
    };
    f.schema.push_back(age);
    f.rows = 101;
    const int types[]{1, 6, 2, 7, 1};
    for (int g = 0; g < 2; ++g) {
        GroupInfo rowGroup;
        rowGroup.rows = 50 + g;
        rowGroup.bytes = 1000 + g;
        rowGroup.compressed = 400 + g;
        for (int c = 0; c < 5; ++c) {
            ChunkInfo chunk;
            chunk.type = types[c];
            chunk.encodings = {0, 3, 8};
            chunk.codec = g;
            chunk.values = 50 + g;
            chunk.uncompressed = 200 + c;
            chunk.compressed = 100 + c;
            chunk.dataPage = 4 + 1000 * c;
            chunk.dictionaryPage = c == 1 ? 4 : -1;
            chunk.hasStats = c != 3;
            chunk.nulls = c;
            if (c == 0) {
                chunk.min = std::string("\x00\x00\x00\x00", 4);
                chunk.max = std::string("\x63\x00\x00\x00", 4);
            } else if (c == 1) {
                chunk.min = "alpha";
                chunk.max = "omega";
            }
            rowGroup.chunks.push_back(std::move(chunk));
        }
        f.groups.push_back(std::move(rowGroup));
    }
    f.keyValues = {{"pandas", "{\"index_columns\": []}"}, {"writer", "eve tests"}};
    f.createdBy = "rich writer version 9 (build 123)";
    return f;
}
}

// ---- Thrift ----------------------------------------------------------------------------------------------------
EVE_TEST(data_parquet_hostile_thrift_integers_and_strings) {
    std::mt19937_64 rng(3);
    std::vector<int64_t> values{0, 1, -1, 2, -2, 63, -64, 64, -65, 8191, -8192, INT32_MAX, INT32_MIN, INT64_MAX, INT64_MIN};
    for (int i = 0; i < 300; ++i) values.push_back(static_cast<int64_t>(rng()) >> (rng() % 64));
    for (const auto v : values) {
        Tc t;
        t.zig(v);
        thr::Reader r(t.out);
        EQ(r.zigzag(), v);
        CHECK(r.good());
        EQ(r.remaining(), 0);
    }

    // Ten bytes are the most a 64-bit value takes; an eleventh, or a missing one, is a fault that sticks.
    const auto eleven = octets({0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01});
    thr::Reader a(eleven);
    EQ(a.varint(), 0);
    CHECK(!a.good());
    const auto endless = octets({0x80});
    thr::Reader b(endless);
    (void)b.varint();
    CHECK(!b.good());
    EQ(b.octet(), 0);
    CHECK(b.text().empty());
    CHECK(b.sequence().size == 0);
    CHECK(!b.good());
    const auto tenth = octets({0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01});
    thr::Reader c(tenth);
    EQ(c.varint(), UINT64_MAX);
    CHECK(c.good());

    // A string cannot be longer than what is left, whatever it claims.
    Tc s;
    s.text("hello");
    thr::Reader hello(s.out);
    EQ(std::string(hello.text()), "hello");
    CHECK(hello.good());
    Tc e;
    e.text("");
    thr::Reader none(e.out);
    CHECK(none.text().empty());
    CHECK(none.good());
    for (const auto& lie : {octets({0x05, 'a', 'b'}), octets({0xff, 0xff, 0xff, 0xff, 0x0f}),
                            octets({0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01}), octets({0x01})}) {
        thr::Reader r(lie);
        CHECK(r.text().empty());
        CHECK(!r.good());
    }
    // A double needs its eight bytes.
    Tc d;
    d.real(1, -2.5);
    d.byte(0);
    thr::Reader reals(d.out);
    reals.each([&](const thr::Field& f) { EQ(reals.real64(), -2.5); EQ(f.id, 1); });
    CHECK(reals.good());
    const auto shortReal = octets({1, 2, 3});
    thr::Reader cut(shortReal);
    (void)cut.real64();
    CHECK(!cut.good());
}

EVE_TEST(data_parquet_hostile_thrift_fields_lists_and_skipping) {
    // Ids by delta and in the long form (the delta of 998 does not fit a nibble).
    Tc t;
    t.i32(1, 5);
    t.i32(2, -6);
    t.i32(1000, 7);
    t.i32(1001, 8);
    t.byte(0);
    thr::Reader r(t.out);
    std::vector<std::pair<int, int64_t>> seen;
    r.each([&](const thr::Field& f) {
        int64_t v{};
        CHECK(r.read(f, v));
        seen.emplace_back(f.id, v);
    });
    CHECK(r.good());
    EQ(r.remaining(), 0);
    const std::vector<std::pair<int, int64_t>> expected{{1, 5}, {2, -6}, {1000, 7}, {1001, 8}};
    EQ(seen, expected);

    // A value of another type than asked for is skipped whole, and reported.
    Tc m;
    m.i32(1, 5);
    m.str(2, "text");
    m.flag(3, true);
    m.byte(0);
    thr::Reader q(m.out);
    q.each([&](const thr::Field& f) {
        std::string text;
        int64_t n{};
        bool flag = false;
        if (f.id == 1) CHECK(!q.read(f, text));
        else if (f.id == 2) CHECK(!q.read(f, n));
        else CHECK(!q.read(f, text) && !flag);
    });
    CHECK(q.good());
    EQ(q.remaining(), 0);

    // Lists: short and long headers; a count above what is left is a fault, as are absurd counts.
    Tc l;
    l.list(1, cI32, 3);
    for (const int v : {1, -2, 3}) l.zig(v);
    l.list(2, cI64, 20);
    for (int i = 0; i < 20; ++i) l.zig(i * 1000);
    l.byte(0);
    thr::Reader lr(l.out);
    std::vector<int64_t> numbers;
    lr.each([&](const thr::Field& f) {
        EQ(f.type, thr::list);
        for (auto s = lr.sequence(); s.size && lr.good(); --s.size) numbers.push_back(lr.element(s.type));
    });
    CHECK(lr.good());
    EQ(numbers.size(), 23);
    EQ(numbers[1], -2);
    EQ(numbers[22], 19000);
    for (const uint64_t claim : {1000ull, 1ull << 31, 1ull << 40, UINT64_MAX}) {
        Tc lie;
        lie.head(1, cList);
        lie.byte(0xf5);
        lie.var(claim);
        lie.zig(1);
        lie.zig(2);
        lie.byte(0);
        thr::Reader lier(lie.out);
        lier.each([&](const thr::Field& f) { lier.skip(f); });
        CHECK(!lier.good());
    }
    Tc shortList;
    shortList.list(1, cI32, 9);
    shortList.zig(1);
    shortList.byte(0);
    thr::Reader shorter(shortList.out);
    shorter.each([&](const thr::Field& f) { shorter.skip(f); });
    CHECK(!shorter.good());

    // A boolean takes a byte in a list (1 is true; 2 and 0 are false), and none in a field header.
    Tc bools;
    bools.list(1, cTrue, 4);
    for (const int v : {1, 2, 0, 1}) bools.byte(static_cast<uint64_t>(v));
    bools.byte(0);
    thr::Reader br(bools.out);
    std::vector<int64_t> flags;
    br.each([&](const thr::Field& f) {
        for (auto s = br.sequence(); s.size && br.good(); --s.size) flags.push_back(br.element(s.type));
        EQ(f.id, 1);
    });
    CHECK(br.good());
    const std::vector<int64_t> wanted{1, 0, 0, 1};
    EQ(flags, wanted);

    // Fields of every type that a newer writer might add are skipped to the last byte.
    Tc unknown;
    extras(unknown);
    unknown.byte(0);
    thr::Reader skipper(unknown.out);
    size_t fields = 0;
    skipper.each([&](const thr::Field& f) {
        ++fields;
        skipper.skip(f);
    });
    CHECK(skipper.good());
    EQ(skipper.remaining(), 0);
    EQ(fields, 14);

    // A type nibble that does not exist, and a missing stop byte.
    for (const auto& bad : {octets({0x1d, 0x00}), octets({0x1f, 0x00}), octets({0x15, 0x02}), octets({0x15})}) {
        thr::Reader r2(bad);
        r2.each([&](const thr::Field& f) { r2.skip(f); });
        CHECK(!r2.good());
    }
}

EVE_TEST(data_parquet_hostile_thrift_nesting_bombs_stop_at_the_depth_limit) {
    // `levels` structs inside each other, then lists of lists, then maps of maps.
    const auto structs = [](size_t levels) {
        Buffer b(levels - 1, by(0x1c));
        b.insert(b.end(), levels, by(0));
        return b;
    };
    const auto lists = [](size_t levels) {
        Buffer b(1 + levels, by(0x19));
        b.push_back(by(0x05));
        b.push_back(by(0));
        return b;
    };
    const auto maps = [](size_t levels) {
        Buffer b{by(0x1b)};
        for (size_t i = 0; i < levels; ++i) {
            b.push_back(by(0x01));
            b.push_back(by(0x5b));
            b.push_back(by(0x00));
        }
        b.push_back(by(0x00));
        b.push_back(by(0x00));
        return b;
    };
    const auto parses = [](const Buffer& b) {
        thr::Reader r(b);
        r.each([&](const thr::Field& f) { r.skip(f); });
        return r.good();
    };
    CHECK(parses(structs(1)));
    CHECK(parses(structs(thr::Reader::maxDepth)));
    CHECK(!parses(structs(thr::Reader::maxDepth + 1)));
    CHECK(!parses(structs(100000)));
    CHECK(parses(lists(3)));
    CHECK(!parses(lists(thr::Reader::maxDepth + 5)));
    CHECK(!parses(lists(100000)));
    CHECK(parses(maps(3)));
    CHECK(!parses(maps(thr::Reader::maxDepth + 5)));
    CHECK(!parses(maps(100000)));

    // The same bombs inside a footer: no stack overflow, just an invalid footer.
    for (const size_t levels : {30u, 100000u}) {
        Tc t;
        t.i32(1, 1);
        Buffer bomb = structs(levels);
        t.head(100, cStruct);
        append(t.out, Buffer(bomb.begin() + 1, bomb.end()));
        const auto r = dpq::parseFooter(t.out, 4096);
        CHECK(!r);
        EQ(r.error().message, "Invalid Parquet footer");
    }
    // A map that claims more pairs than there are bytes, and a map that lies about its element types.
    const auto hugeMap = octets({0x1b, 0xff, 0xff, 0xff, 0xff, 0x0f, 0x55, 0x00, 0x00});
    CHECK(!parses(hugeMap));
    const auto oddMap = octets({0x1b, 0x02, 0x0d, 0x00, 0x00, 0x00, 0x00});
    CHECK(!parses(oddMap));
}

// ---- Footers ---------------------------------------------------------------------------------------------------
EVE_TEST(data_parquet_hostile_unknown_footer_fields_change_nothing) {
    FileInfo info = richInfo();
    const auto plain = footer(info);
    info.unknown = true;
    const auto noisy = footer(info);
    CHECK(noisy.size() > plain.size() + 2000);
    const auto a = take(dpq::parseFooter(plain, 70000));
    const auto b = take(dpq::parseFooter(noisy, 70000));
    EQ(describe(a), describe(b));

    // And what was written is what comes out, field by field.
    EQ(a.version, 1);
    EQ(a.rows, 101);
    EQ(a.createdBy, "rich writer version 9 (build 123)");
    EQ(a.fileSize, 70000);
    EQ(a.groupCount, 2);
    EQ(a.groups.size(), 2);
    EQ(a.leaves, 5);
    CHECK(a.flat && !a.truncated);
    EQ(a.keyValues.size(), 2);
    EQ(*a.keyValue("writer"), "eve tests");
    CHECK(a.keyValue("missing") == nullptr);
    const auto& name = a.schema[2];
    EQ(name.logical.kind, dpq::Logical::Kind::string);
    const auto& ts = a.schema[3];
    EQ(ts.logical.kind, dpq::Logical::Kind::timestamp);
    EQ(ts.logical.unit, dpq::Logical::Unit::micros);
    CHECK(ts.logical.utc);
    const auto& price = a.schema[4];
    EQ(price.logical.kind, dpq::Logical::Kind::decimal);
    EQ(price.logical.scale, 3);
    EQ(price.logical.precision, 30);
    EQ(price.length, 16);
    const auto& age = a.schema[5];
    EQ(age.logical.kind, dpq::Logical::Kind::integer);
    EQ(age.logical.bits, 8);
    CHECK(!age.logical.isSigned);
    const auto& chunk = a.groups[1].chunks[1];
    EQ(chunk.codec, 1);
    EQ(chunk.values, 51);
    EQ(chunk.dictionaryPage, 4);
    EQ(chunk.dataPage, 1004);
    EQ(chunk.encodings, (std::vector<int32_t>{0, 3, 8}));
    EQ(chunk.stats.min, "alpha");
    EQ(chunk.stats.max, "omega");
    EQ(chunk.stats.nulls, 1);
    // The merged statistics of the id column span both row groups.
    const auto summary = dpq::summarize(a, a.schema[1]);
    EQ(summary.nulls, 0);
    CHECK(summary.min && summary.max);
    EQ(summary.min->integer, 0);
    EQ(summary.max->integer, 99);
    EQ(summary.values, 101);
    EQ(summary.codecs, 3u);
}

EVE_TEST(data_parquet_hostile_pages_with_unknown_header_fields_decode) {
    const std::vector<std::wstring> numbers{L"5", L"-6", L"7", L"8"};
    const std::vector<std::wstring> indexed{L"10", L"20", L"30", L"20", L"10", L"30"};
    for (const bool unknown : {false, true}) {
        PageSpec v1;
        v1.values = 4;
        v1.body = plain(std::vector<int32_t>{5, -6, 7, 8});
        v1.unknown = unknown;
        EQ(columnTexts(decode(oneColumn(leaf("a", i32, 0), page(v1), 4, 4)), 0), numbers);

        PageSpec v2 = v1;
        v2.type = 3;
        EQ(columnTexts(decode(oneColumn(leaf("a", i32, 0), page(v2), 4, 4)), 0), numbers);

        PageSpec dictionary;
        dictionary.type = 2;
        dictionary.values = 3;
        dictionary.body = plain(std::vector<int32_t>{10, 20, 30});
        dictionary.unknown = unknown;
        PageSpec indices;
        indices.values = 6;
        indices.encoding = 8;
        indices.body = joined({Buffer{by(2)}, packedRun({0, 1, 2, 1, 0, 2}, 2)});
        indices.unknown = unknown;
        const auto head = page(dictionary);
        EQ(columnTexts(decode(oneColumn(leaf("a", i32, 0), joined({head, page(indices)}), 6, 6, 0, {0, 8, 3}, head.size())), 0),
           indexed);
    }
}

// ---- Footer caps and lies --------------------------------------------------------------------------------------
EVE_TEST(data_parquet_hostile_footer_caps_bound_the_work) {
    const auto start = Clock::now();
    // 65,536 schema elements are read; a 65,537th refuses the footer before anything more is allocated.
    const auto widest = take(parseSchema(flatSchema(65535)));
    EQ(widest.schema.size(), 65536);
    EQ(widest.leaves, 65535);
    EQ(widest.fields.size(), 65535);
    CHECK(widest.flat && !widest.truncated);
    const auto tooWide = parseSchema(flatSchema(65536));
    CHECK(!tooWide);
    EQ(tooWide.error().message, "Parquet file is too complex");

    // A list of 200,000 empty row groups is 200 KB of footer: all are counted, 2,000 are kept.
    const auto many = take(dpq::parseFooter(bareFooter(1, 200000, 0), 1 << 20));
    EQ(many.groupCount, 200000);
    EQ(many.groups.size(), 2000);
    CHECK(many.truncated);

    // 60,000 chunks of 3 bytes: the first 50 groups keep their 1,000 chunks, later groups are cut off.
    const auto chunky = take(dpq::parseFooter(bareFooter(1000, 60, 1000), 1 << 20));
    EQ(chunky.groupCount, 60);
    EQ(chunky.groups.size(), 60);
    EQ(chunky.groups[0].chunks.size(), 1000);
    EQ(chunky.groups[49].chunks.size(), 1000);
    EQ(chunky.groups[50].chunks.size(), 0);
    EQ(chunky.groups[59].chunks.size(), 0);
    CHECK(chunky.truncated);

    // Lists that claim more elements than the footer has bytes are refused without reserving them.
    for (const uint64_t claim : {1ull << 20, 1ull << 32, UINT64_MAX >> 1}) {
        Tc t;
        t.i32(1, 1);
        t.head(2, cList);
        t.byte(0xfc);
        t.var(claim);
        t.byte(0);
        const auto r = dpq::parseFooter(t.out, 1 << 20);
        CHECK(!r);
        EQ(r.error().message, "Invalid Parquet footer");
    }
    CHECK(since(start).count() < 30000);
}

EVE_TEST(data_parquet_hostile_footer_schema_lies_never_break_the_shape) {
    const auto flat3 = [](int declared) {
        auto schema = flatSchema(3);
        schema[0].children = declared;
        return schema;
    };
    const auto exact = take(parseSchema(flat3(3)));
    CHECK(!exact.truncated && exact.flat);
    EQ(exact.fields.size(), 3);
    EQ(exact.leaves, 3);
    EQ(exact.schema[3].leaf, 2);
    EQ(exact.schema[3].depth, 0);

    // The root promises more children than there are: what exists is kept, the footer is marked as cut.
    const auto promised = take(parseSchema(flat3(5)));
    CHECK(promised.truncated);
    EQ(promised.fields.size(), 3);
    EQ(promised.leaves, 3);
    // It promises fewer: the elements past the promise belong to nobody and are not columns.
    const auto surplus = take(parseSchema(flat3(1)));
    CHECK(surplus.truncated);
    EQ(surplus.fields.size(), 1);
    EQ(surplus.leaves, 1);
    EQ(surplus.schema.size(), 4);
    EQ(surplus.schema[2].leaf, -1);
    // No children at all (or a nonsensical count) leaves nothing to show.
    for (const int none : {0, -1, INT32_MIN}) {
        const auto r = parseSchema(flat3(none));
        CHECK(!r);
        EQ(r.error().message, "Invalid Parquet footer");
    }
    const auto onlyRoot = parseSchema({group("schema", 0)});
    CHECK(!onlyRoot);
    EQ(onlyRoot.error().message, "Invalid Parquet footer");
    const auto noSchema = parseSchema({});
    CHECK(!noSchema);
    EQ(noSchema.error().message, "Invalid Parquet footer");

    // A group that claims two billion children swallows its siblings; nothing is reserved for them.
    auto greedy = std::vector<SchemaItem>{group("schema", 2), group("g", INT32_MAX), leaf("a", i32, 0), leaf("b", i32, 0)};
    const auto swallowed = take(parseSchema(greedy));
    CHECK(swallowed.truncated && !swallowed.flat);
    EQ(swallowed.fields.size(), 1);
    EQ(swallowed.leaves, 2);
    EQ(swallowed.schema[2].depth, 1);
    CHECK(swallowed.schema[2].nested);
    // A group closed early hands the next element back to its parent.
    auto early = std::vector<SchemaItem>{group("schema", 2), group("g", 1), leaf("a", i32, 0), leaf("b", i32, 0)};
    const auto handed = take(parseSchema(early));
    CHECK(!handed.truncated && !handed.flat);
    EQ(handed.fields.size(), 2);
    EQ(handed.schema[2].depth, 1);
    EQ(handed.schema[3].depth, 0);
    CHECK(!handed.schema[3].nested);
    // A physical type that does not exist makes the element a group without children: never a crash, never a column.
    auto odd = flatSchema(3);
    odd[2].type = 99;
    const auto strange = take(parseSchema(odd));
    EQ(strange.leaves, 2);
    CHECK(!strange.flat);
    EQ(strange.fields.size(), 3);
    // Leaves whose row groups have the wrong number of chunks mark the footer as inconsistent, whichever way it is off.
    for (const size_t chunks : {size_t{1}, size_t{2}, size_t{4}, size_t{50}}) {
        const auto r = take(parseSchema(flatSchema(3), chunks));
        CHECK(r.truncated);
        EQ(r.groups[0].chunks.size(), chunks);
    }
    const auto match = take(parseSchema(flatSchema(3), 3));
    CHECK(!match.truncated);
}

EVE_TEST(data_parquet_hostile_footer_strings_and_numbers_are_clamped) {
    FileInfo info = richInfo();
    info.version = int64_t{1} << 40;
    info.rows = -5;
    info.groups[0].rows = -1;
    info.groups[0].bytes = -9;
    info.groups[0].compressed = 0;
    info.groups[0].chunks[0].values = -3;
    info.groups[0].chunks[0].compressed = -7;
    info.groups[0].chunks[0].uncompressed = INT64_MAX;
    info.groups[1].rows = INT64_MAX;
    info.createdBy = std::string(5000, 'w');
    info.schema[1].name = std::string(1000, 'n');
    info.schema[2].name = "";
    info.groups[1].chunks[1].min = std::string(1000, 'a');
    info.groups[1].chunks[1].max = std::string(300, 'z');
    for (int i = 0; i < 10000; ++i) info.keyValues.emplace_back("key" + std::to_string(i), "v");
    info.keyValues[0] = {std::string(500, 'k'), std::string(5000, 'v')};
    const auto m = take(dpq::parseFooter(footer(info), 1));
    EQ(m.version, INT32_MAX);
    EQ(m.rows, 0);
    EQ(m.groups[0].rows, 0);
    EQ(m.groups[0].bytes, 0);
    EQ(m.groups[0].chunks[0].values, 0);
    EQ(m.groups[0].chunks[0].compressed, 0);
    EQ(m.groups[0].chunks[0].uncompressed, INT64_MAX);
    EQ(m.groups[1].rows, INT64_MAX);
    EQ(m.createdBy.size(), 2048);
    EQ(m.schema[1].name.size(), 256);
    EQ(m.schema[2].name, "");
    EQ(m.keyValues.size(), 64);
    EQ(m.keyValues[0].first.size(), 256);
    EQ(m.keyValues[0].second.size(), 2048);
    EQ(m.keyValues[63].first, "key61");
    EQ(m.groups[1].chunks[1].stats.min.size(), 256);
    EQ(m.groups[1].chunks[1].stats.max.size(), 256);
    CHECK(m.groups[1].chunks[1].stats.hasMin && m.groups[1].chunks[1].stats.hasMax);

    // Key-values: a key alone is kept, a value alone is kept, an empty pair is not.
    const auto kv = take(dpq::parseFooter(bareFooter(1, 0, 0, [](Tc& t) {
        t.list(5, cStruct, 4);
        t.item();
        t.str(1, "only-key");
        t.shut();
        t.item();
        t.shut();
        t.item();
        t.str(2, "only-value");
        t.shut();
        t.item();
        t.str(1, "both");
        t.str(2, "yes");
        t.shut();
    }), 1));
    EQ(kv.keyValues.size(), 3);
    EQ(kv.keyValues[0], (std::pair<std::string, std::string>{"only-key", ""}));
    EQ(kv.keyValues[1], (std::pair<std::string, std::string>{"", "only-value"}));
    EQ(*kv.keyValue("both"), "yes");
    CHECK(kv.keyValue("nothing") == nullptr);

    // Statistics that are not as wide as the column's type are ignored rather than misread.
    FileInfo odd = richInfo();
    odd.groups[1].chunks[0].min = "ab";
    const auto damaged = take(dpq::parseFooter(footer(odd), 1));
    const auto& id = damaged.schema[1];
    EQ(id.type, dpq::Type::int32);
    CHECK(!dpq::statisticValue(id, "ab"));
    CHECK(!dpq::statisticValue(id, std::string(5, 'x')));
    CHECK(dpq::statisticValue(id, std::string("\x01\x00\x00\x00", 4)));
    const auto summary = dpq::summarize(damaged, id);
    CHECK(!summary.min);
    CHECK(summary.max);
}

EVE_TEST(data_parquet_hostile_the_footer_is_framed_by_its_length) {
    const auto body = footer(richInfo());
    const auto whole = framed(body, body.size());
    const auto stream = memory(whole);
    const auto ok = take(dpq::read(*stream));
    EQ(ok.footerSize, body.size());
    EQ(ok.fileSize, whole.size());
    EQ(ok.leaves, 5);

    // One byte too long reaches the head magic; one byte short starts in the middle of the footer; neither parses.
    for (const uint64_t declared : {uint64_t{0}, uint64_t(body.size() + 1), uint64_t(body.size() + 4), uint64_t(body.size() - 1),
                                    uint64_t(body.size() / 2), uint64_t(0xffffffff), uint64_t(1) << 31}) {
        const auto r = dpq::read(*memory(framed(body, declared)));
        CHECK(!r);
        EQ(r.error().message, "Invalid Parquet footer");
    }
    for (const auto* tail : {"PAR2", "par1", "PARE", "\0\0\0\0"}) {
        const auto r = dpq::read(*memory(framed(body, body.size(), std::string_view(tail, 4))));
        CHECK(!r);
        EQ(r.error().message, "Not a Parquet file");
    }
    for (const size_t n : {size_t{1}, size_t{4}, size_t{8}, size_t{11}}) {
        const auto r = dpq::read(*memory(Buffer(n, by('P'))));
        CHECK(!r);
        EQ(r.error().message, "Not a Parquet file");
    }
    const auto magics = dpq::read(*memory(textBytes("PAR1PAR1PAR1")));   // a footer length of 0x31524150
    CHECK(!magics);

    // A footer of exactly 16 MiB is read (the bytes after the struct's stop are never looked at); one byte more is refused
    // before it is read.
    for (const size_t length : {size_t{16} << 20, (size_t{16} << 20) + 1}) {
        auto padded = body;
        padded.resize(length);
        const auto file = framed(padded, length);
        const auto r = dpq::read(*memory(file));
        if (length == (size_t{16} << 20)) {
            CHECK(r);
            EQ(r->footerSize, length);
        } else {
            CHECK(!r);
            EQ(r.error().message, "Invalid Parquet footer");
        }
    }
}

// ---- Deep and wide schemas -------------------------------------------------------------------------------------
// The schema list is capped at 65,536 elements, so a hostile file nests a group inside a group that many times. A path
// built for each element by walking all its ancestors costs minutes there; the viewer shows only the top of a path.
EVE_TEST(data_parquet_hostile_a_chain_of_nested_groups_renders_in_linear_time) {
    const auto file = seal(Buffer{}, footer(chainInfo(60000)));
    const auto stream = memory(file);
    const auto meta = take(dpq::read(*stream));
    EQ(meta.schema.size(), 60001);
    EQ(meta.leaves, 1);
    CHECK(!meta.flat && !meta.truncated);
    EQ(meta.schema[60000].depth, 59999);
    EQ(meta.schema[60000].name, "value");

    const auto start = Clock::now();
    const auto report = eve::data::parquetReport(meta, nullptr, english(), 120, true);
    const auto lines = flat(report);
    // The statistics row names the leaf by the start of its path.
    CHECK(std::ranges::any_of(lines, [](const std::string& l) { return l.starts_with("## Schema"); }));
    const auto row = std::ranges::find_if(lines, [](const std::string& l) { return l.starts_with("R") && l.contains("g0.g1.g2.g3"); });
    CHECK(row != lines.end());
    CHECK(row->contains("…"));

    // Through the handler, as the Shell drives it.
    auto doc = openStream(".parquet", memory(file));
    const auto props = propertiesOf(doc);
    EQ(props.columns, 1);
    EQ(detail(props, L"Row groups"), L"1");
    validate(take(doc.handler->render_thumbnail(doc, 256)), 256);
    validate(take(doc.handler->render_thumbnail(doc, 32)), 32);
    const auto top = take(doc.handler->render_preview_page(doc, 400, 0));
    validate(top.bitmap, 400);
    const auto past = take(doc.handler->render_preview_page(doc, 400, 100000));
    CHECK(past.first <= past.total);
    CHECK(since(start).count() < 5000);
}

// ---- Codecs ----------------------------------------------------------------------------------------------------
namespace {
// The bytes of a decompressed page as text, or "!" and the error message.
std::string asText(const Result<Buffer>& r) {
    return r ? std::string(reinterpret_cast<const char*>(r->data()), r->size()) : "!" + r.error().message;
}
// The harness's gzip() compresses with a single probe; a bomb needs the real ratio.
Buffer bestGzip(std::string_view s) {
    size_t n{};
    void* p = tdefl_compress_mem_to_heap(s.data(), s.size(), &n, 128 | TDEFL_GREEDY_PARSING_FLAG);
    CHECK(p);
    auto freeData = wil::scope_exit([&] { mz_free(p); });
    Buffer b(10);
    memcpy(b.data(), "\x1f\x8b\x08", 3);
    b.resize(n + 18);
    memcpy(b.data() + 10, p, n);
    put(b, n + 10, static_cast<UINT>(mz_crc32(0, reinterpret_cast<const BYTE*>(s.data()), s.size())));
    put(b, n + 14, static_cast<UINT>(s.size()));
    return b;
}
Buffer damage(Buffer b, std::mt19937& rng) {
    const auto pick = [&](size_t n) { return n ? static_cast<size_t>(rng() % n) : size_t{0}; };
    const auto at = [&](size_t i) { return b.begin() + static_cast<ptrdiff_t>(i); };
    for (size_t k = 1 + pick(4); k-- > 0 && !b.empty();) {
        switch (pick(6)) {
        case 0: b[pick(b.size())] = by(rng()); break;                       // a random byte
        case 1: b[pick(b.size())] ^= by(uint64_t{1} << pick(8)); break;     // a flipped bit
        case 2: b.resize(pick(b.size() + 1)); break;                        // a truncation
        case 3: b.insert(at(pick(b.size() + 1)), by(rng())); break;         // a stray byte
        case 4: b.erase(at(pick(b.size()))); break;                         // a lost byte
        default: {                                                          // a varint that never ends
            const auto i = pick(b.size());
            b[i] = by(0xff);
            if (i + 1 < b.size()) b[i + 1] = by(0xff);
        }
        }
    }
    return b;
}
}

EVE_TEST(data_parquet_hostile_snappy_vectors_and_bombs) {
    const auto snappy = [](const Buffer& in, size_t limit = 1u << 20) { return asText(dpq::snappyDecompress(in, limit)); };
    EQ(snappy(octets({0x05, 0x10, 'h', 'e', 'l', 'l', 'o'})), "hello");
    EQ(snappy(octets({0x00})), "");
    EQ(snappy(octets({0x09, 0x08, 'a', 'b', 'c', 0x09, 0x03})), "abcabcabc");                       // a copy that overlaps itself
    EQ(snappy(octets({0x0c, 0x0c, 'a', 'b', 'c', 'd', 0x1e, 0x04, 0x00})), "abcdabcdabcd");         // 2-byte offset
    EQ(snappy(octets({0x0c, 0x0c, 'a', 'b', 'c', 'd', 0x1f, 0x04, 0x00, 0x00, 0x00})), "abcdabcdabcd");   // 4-byte offset
    for (const size_t extra : {1, 2, 3, 4}) {           // literal lengths stored in 1 to 4 extra bytes
        Buffer in;
        uleb(in, 100);
        in.push_back(by((59 + extra) << 2));
        for (size_t i = 0; i < extra; ++i) in.push_back(by(i == 0 ? 99 : 0));
        in.insert(in.end(), 100, by('x'));
        EQ(snappy(in), std::string(100, 'x'));
    }

    EQ(snappy(octets({0x05, 0x00, 'a', 0x01, 0x00})), "!Invalid Snappy data");          // a copy from distance 0
    EQ(snappy(octets({0x05, 0x00, 'a', 0x01, 0x05})), "!Invalid Snappy data");          // farther back than anything written
    EQ(snappy(octets({0x04, 0x00, 'a', 0x01, 0x01})), "!Invalid Snappy data");          // a copy past the declared length
    EQ(snappy(octets({0x05, 0x10, 'h', 'e', 'l'})), "!Invalid Snappy data");            // a literal that runs off the input
    EQ(snappy(octets({0x05, 0x00, 'a'})), "!Snappy data is truncated");                 // 5 declared, 1 produced
    EQ(snappy(octets({0x80, 0x80, 0x80, 0x80, 0x10})), "!Snappy data exceeds the size limit");      // 2^32 declared
    EQ(snappy(octets({0x80, 0x80, 0x80, 0x80, 0x80, 0x01})), "!Invalid Snappy data");   // a six-byte length
    EQ(snappy(Buffer{}), "!Invalid Snappy data");

    // Legitimate output well beyond the input: 4 MiB from 196 KB of copies, and nothing past the declared length.
    constexpr size_t four = 4u << 20;
    Buffer stream;
    uleb(stream, four);
    stream.push_back(by(0x00));
    stream.push_back(by('a'));
    size_t made = 1;
    for (; four - made >= 64; made += 64) append(stream, octets({0xfe, 0x01, 0x00}));
    append(stream, octets({static_cast<uint8_t>(((four - made - 1) << 2) | 2), 0x01, 0x00}));
    const auto large = dpq::snappyDecompress(stream, 16u << 20);
    CHECK(large && large->size() == four && std::ranges::all_of(*large, [](std::byte b) { return b == by('a'); }));
    EQ(asText(dpq::snappyDecompress(stream, 1u << 20)), "!Snappy data exceeds the size limit");
    Buffer lie;
    uleb(lie, 100);
    lie.push_back(by(0x00));
    lie.push_back(by('a'));
    for (int i = 0; i < 3; ++i) append(lie, octets({0xfe, 0x01, 0x00}));
    EQ(snappy(lie), "!Invalid Snappy data");            // the second copy would pass 100 bytes

    // As a page: the size the header declares must be exact, and 16 MiB is the ceiling.
    const auto page5 = octets({0x05, 0x10, 'h', 'e', 'l', 'l', 'o'});
    EQ(asText(dpq::decompress(dpq::codec::snappy, page5, 5)), "hello");
    EQ(asText(dpq::decompress(dpq::codec::snappy, page5, 6)), "!Snappy page has an unexpected size");
    EQ(asText(dpq::decompress(dpq::codec::snappy, page5, 4)), "!Snappy data exceeds the size limit");
    EQ(asText(dpq::decompress(dpq::codec::snappy, page5, (16u << 20) + 1)), "!Parquet page is too large");
}

EVE_TEST(data_parquet_hostile_lz4_vectors_and_bombs) {
    const auto lz4 = [](const Buffer& in, size_t expected) { return asText(dpq::lz4Decompress(in, expected)); };
    EQ(lz4(octets({0x50, 'h', 'e', 'l', 'l', 'o'}), 5), "hello");
    EQ(lz4(octets({0x44, 'a', 'b', 'c', 'd', 0x04, 0x00, 0x00}), 12), "abcdabcdabcd");
    EQ(lz4(octets({0x1f, 'a', 0x01, 0x00, 0x01, 0x00}), 21), std::string(21, 'a'));         // an overlapping match
    Buffer extended = octets({0xf0, 0xff, 0x0a});                                           // 15 + 255 + 10 literals
    extended.insert(extended.end(), 280, by('x'));
    EQ(lz4(extended, 280), std::string(280, 'x'));

    EQ(lz4(octets({0x44, 'a', 'b', 'c', 'd', 0x00, 0x00, 0x00}), 12), "!Invalid LZ4 data");      // distance 0
    EQ(lz4(octets({0x44, 'a', 'b', 'c', 'd', 0x09, 0x00, 0x00}), 12), "!Invalid LZ4 data");      // farther than anything written
    EQ(lz4(octets({0x50, 'h', 'e', 'l'}), 5), "!Invalid LZ4 data");                              // literals beyond the input
    EQ(lz4(octets({0x50, 'h', 'e', 'l', 'l', 'o'}), 6), "!LZ4 data is truncated");               // the page promised more
    EQ(lz4(octets({0x50, 'h', 'e', 'l', 'l', 'o'}), 4), "!Invalid LZ4 data");                    // and here less
    Buffer endless{by(0xf0)};                                                                    // a length of a million 0xFF bytes
    endless.insert(endless.end(), 1'000'000, by(0xff));
    EQ(lz4(endless, 100), "!Invalid LZ4 data");

    // The legacy codec is Hadoop's framing, but some writers store the bare block.
    const auto block = octets({0x50, 'h', 'e', 'l', 'l', 'o'});
    Buffer hadoop = octets({0, 0, 0, 5, 0, 0, 0, 6});
    append(hadoop, block);
    EQ(asText(dpq::decompress(dpq::codec::lz4, hadoop, 5)), "hello");
    EQ(asText(dpq::decompress(dpq::codec::lz4, block, 5)), "hello");
    EQ(asText(dpq::decompress(dpq::codec::lz4Raw, block, 5)), "hello");

    for (const int method : {3, 4, 8, 99, -1}) {
        EQ(asText(dpq::decompress(method, block, 5)), "!Unsupported Parquet codec");
        CHECK(!dpq::codecSupported(method));
    }
}

EVE_TEST(data_parquet_hostile_gzip_and_zstd_bombs_are_refused) {
    const std::string zeros(4u << 20, '\0');
    const auto bomb = bestGzip(zeros);
    CHECK(bomb.size() < zeros.size() / 64);
    EQ(asText(dpq::decompress(dpq::codec::gzip, bomb, zeros.size())).size(), zeros.size());
    CHECK(!dpq::decompress(dpq::codec::gzip, bomb, 1000));
    CHECK(!dpq::decompress(dpq::codec::gzip, bomb, zeros.size() - 1));
    auto cut = bomb;
    cut.resize(cut.size() - 100);                       // into the deflate stream itself
    CHECK(!dpq::decompress(dpq::codec::gzip, cut, zeros.size()));
    auto noTrailer = bomb;
    noTrailer.resize(noTrailer.size() - 5);             // only the CRC/length trailer is damaged: all or nothing
    const auto partial = dpq::decompress(dpq::codec::gzip, noTrailer, zeros.size());
    CHECK(!partial || partial->size() == zeros.size());

    // Several gzip members in one page, and a zlib stream under the GZIP name.
    Buffer members = gzip("hello ");
    append(members, gzip("world"));
    EQ(asText(dpq::decompress(dpq::codec::gzip, members, 11)), "hello world");
    Buffer zlib(mz_compressBound(11));
    auto zlibSize = static_cast<mz_ulong>(zlib.size());
    const char* text = "hello world";
    CHECK(mz_compress(reinterpret_cast<unsigned char*>(zlib.data()), &zlibSize, reinterpret_cast<const unsigned char*>(text), 11) == MZ_OK);
    zlib.resize(zlibSize);
    EQ(asText(dpq::decompress(dpq::codec::gzip, zlib, 11)), "hello world");

    // zstd: a frame that declares a gigabyte, and one that declares nothing and expands to a gigabyte.
    const auto payload = textBytes("hello parquet");
    EQ(asText(dpq::decompress(dpq::codec::zstd, zstdRaw(payload), payload.size())), "hello parquet");
    EQ(asText(dpq::decompress(dpq::codec::zstd, zstdRaw(payload, 1u << 30), payload.size())), "!Invalid ZSTD data");
    EQ(asText(dpq::decompress(dpq::codec::zstd, zstdRepeated(0x55, 1u << 30), 1000)), "!Invalid ZSTD data");
    auto damaged = zstdRaw(payload);
    damaged.resize(damaged.size() - 3);
    EQ(asText(dpq::decompress(dpq::codec::zstd, damaged, payload.size())), "!Invalid ZSTD data");
    auto magic = zstdRaw(payload);
    magic[0] ^= by(0xff);
    EQ(asText(dpq::decompress(dpq::codec::zstd, magic, payload.size())), "!Invalid ZSTD data");
    const auto sixteen = dpq::decompress(dpq::codec::zstd, zstdRepeated(0x55, 16u << 20), 16u << 20);
    CHECK(sixteen && sixteen->size() == (16u << 20));
    EQ(asText(dpq::decompress(dpq::codec::zstd, zstdRepeated(0x55, 16u << 20), (16u << 20) + 1)), "!Parquet page is too large");
}

// ---- Budgets ---------------------------------------------------------------------------------------------------
EVE_TEST(data_parquet_hostile_the_decompression_budget_is_spent_once_for_all_columns) {
    // Three columns whose only page inflates to 16 MiB: the budget (24 MiB) pays for the first, refuses the second and
    // never reaches the third.
    constexpr size_t big = 16u << 20;
    Table t;
    t.rows = 4;
    for (const char* name : {"a", "b", "c"}) {
        PageSpec p;
        p.values = 4;
        p.body = zstdRepeated(0x55, big);
        p.uncompressed = static_cast<int64_t>(big);
        t.column(leaf(name, i32, 0), page(p), 4, dpq::codec::zstd);
    }
    const auto file = t.file();
    CHECK(file.size() < 16384);
    const auto stream = memory(file);
    const auto meta = take(dpq::read(*stream));
    const auto start = Clock::now();
    const auto rows = dpq::sample(*stream, meta, sampling());
    EQ(rows.fields.size(), 3);
    EQ(rows.fields[0].state, State::ok);
    EQ(columnTexts(Decoded{meta, rows}, 0), (std::vector<std::wstring>{L"1431655765", L"1431655765", L"1431655765", L"1431655765"}));
    EQ(rows.fields[1].state, State::failed);
    CHECK(rows.fields[1].values.empty());
    EQ(rows.fields[2].state, State::skipped);
    CHECK(rows.partial);
    CHECK(since(start).count() < 10000);
}

// ---- Random damage ---------------------------------------------------------------------------------------------
EVE_TEST(data_parquet_hostile_random_damage_to_footers_stays_bounded) {
    const std::vector<Buffer> seeds{footer(richInfo()), footerOf(flatSchema(6), 6), footer(chainInfo(12)), bareFooter(5, 3, 5)};
    std::mt19937 rng(20240607);
    const auto start = Clock::now();
    size_t accepted = 0, refused = 0;
    for (int round = 0; round < 5000; ++round) {
        const auto damaged = damage(seeds[static_cast<size_t>(round) % seeds.size()], rng);
        const auto parsed = dpq::parseFooter(damaged, 1u << 20);
        if (!parsed) {
            ++refused;
            continue;
        }
        ++accepted;
        // Whatever was accepted can be described, and now and then drawn.
        (void)eve::data::parquetProperties(*parsed, english());
        if (round % 10 == 0) (void)eve::data::parquetReport(*parsed, nullptr, english(), 100, true);
    }
    CHECK(accepted > 500);
    CHECK(refused > 250);
    CHECK(since(start).count() < 60000);
}

EVE_TEST(data_parquet_hostile_random_damage_to_files_stays_bounded) {
    std::vector<Buffer> seeds;
    for (const auto* f : {&fx::pqPlain, &fx::pqDict, &fx::pqSnappy, &fx::pqGzip, &fx::pqZstd, &fx::pqNested, &fx::pqPages,
                          &fx::pqV2, &fx::pqLogical, &fx::pqDelta})
        seeds.push_back(blob(*f));
    std::mt19937 rng(7202406);
    const auto start = Clock::now();
    long long slowest = 0;
    size_t opened = 0, decoded = 0;
    for (int round = 0; round < 2500; ++round) {
        const auto began = Clock::now();
        const auto damaged = damage(seeds[static_cast<size_t>(round) % seeds.size()], rng);
        const auto stream = memory(damaged);
        if (const auto meta = dpq::read(*stream)) {
            ++opened;
            const auto rows = dpq::sample(*stream, *meta, sampling());
            for (const auto& column : rows.fields) decoded += column.values.size();
            if (round % 5 == 0) (void)eve::data::parquetReport(*meta, &rows, english(), 100, true);
        }
        slowest = std::max<long long>(slowest, since(began).count());
    }
    CHECK(opened > 500);
    CHECK(decoded > 1000);
    CHECK(slowest < 3000);
    CHECK(since(start).count() < 120000);
}

// ---- end of file ----
