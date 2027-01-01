#pragma once
#include "t_data_db.h"
#include "data_thrift.h"

// A small Parquet *writer* for the data tests: a Thrift compact protocol encoder, page builders (data pages v1 and
// v2, dictionary pages, the RLE / bit-packed hybrid, literal-only snappy / lz4 / zstd wrappers) and a footer builder
// whose every field can be set to a lie. The real pyarrow files of t_data_fixtures.h prove the decoder against another
// implementation; this writer builds what no real writer produces.
namespace tests::pq {
namespace dpq = tests::sq::dpq;
using tests::sq::by;

inline void leTo(Buffer& out, uint64_t v, size_t n) {
    for (size_t i = 0; i < n; ++i) out.push_back(by(v >> (8 * i)));
}
inline void append(Buffer& out, const Buffer& more) { out.insert(out.end(), more.begin(), more.end()); }
inline void append(Buffer& out, std::string_view text) {
    for (const char c : text) out.push_back(by(static_cast<uint8_t>(c)));
}
inline Buffer textBytes(std::string_view text) {
    Buffer out;
    append(out, text);
    return out;
}
inline void uleb(Buffer& out, uint64_t v) {
    for (; v >= 0x80; v >>= 7) out.push_back(by(v | 0x80));
    out.push_back(by(v));
}

// ---- Thrift compact protocol writer ----------------------------------------------------------------------------
enum Ct : int { cTrue = 1, cFalse = 2, cByte = 3, cI16 = 4, cI32 = 5, cI64 = 6, cDouble = 7, cBinary = 8, cList = 9,
                cSet = 10, cMap = 11, cStruct = 12 };

class Tc {
public:
    Buffer out;
    void byte(uint64_t v) { out.push_back(by(v)); }
    void var(uint64_t v) { uleb(out, v); }
    void zig(int64_t v) { var((static_cast<uint64_t>(v) << 1) ^ static_cast<uint64_t>(v >> 63)); }
    // Field header: a delta from the previous id when it fits in a nibble, else the long form.
    void head(int id, int type) {
        const int delta = id - last_.back();
        if (delta > 0 && delta <= 15) byte(static_cast<uint64_t>(delta << 4 | type));
        else {
            byte(static_cast<uint64_t>(type));
            zig(id);
        }
        last_.back() = id;
    }
    void i16(int id, int64_t v) { head(id, cI16); zig(v); }
    void i32(int id, int64_t v) { head(id, cI32); zig(v); }
    void i64(int id, int64_t v) { head(id, cI64); zig(v); }
    void i8(int id, int v) { head(id, cByte); byte(static_cast<uint64_t>(v)); }
    void flag(int id, bool v) { head(id, v ? cTrue : cFalse); }
    void real(int id, double v) {
        head(id, cDouble);
        leTo(out, std::bit_cast<uint64_t>(v), 8);
    }
    void str(int id, std::string_view s) {
        head(id, cBinary);
        text(s);
    }
    void text(std::string_view s) {
        var(s.size());
        append(out, s);
    }
    void open(int id) {
        head(id, cStruct);
        last_.push_back(0);
    }
    void item() { last_.push_back(0); }     // a struct list element begins
    void shut() {
        byte(0);
        last_.pop_back();
    }
    void sequence(int element, size_t n) {
        if (n < 15) byte(static_cast<uint64_t>(n << 4 | static_cast<size_t>(element)));
        else {
            byte(0xf0u | static_cast<uint64_t>(element));
            var(n);
        }
    }
    void list(int id, int element, size_t n) {
        head(id, cList);
        sequence(element, n);
    }
    void ints(int id, const std::vector<int>& values) {
        list(id, cI32, values.size());
        for (const int v : values) zig(v);
    }

private:
    std::vector<int> last_{0};
};

// Unknown fields of every Thrift type, as a newer writer might add them; readers must skip them all.
inline void extras(Tc& t) {
    t.flag(100, true);
    t.flag(101, false);
    t.i8(102, -5);
    t.i16(103, -30000);
    t.i32(104, 123456789);
    t.i64(105, -1234567890123ll);
    t.real(106, 2.5);
    t.str(107, "unknown field");
    t.list(108, cI32, 3);
    for (const int v : {1, -2, 3}) t.zig(v);
    t.list(109, cStruct, 2);
    for (int i = 0; i < 2; ++i) {
        t.item();
        t.i32(1, i);
        t.str(2, "element");
        t.open(3);
        t.i64(1, 7);
        t.shut();
        t.shut();
    }
    t.head(110, cSet);
    t.sequence(cI64, 2);
    t.zig(-1);
    t.zig(1ll << 40);
    t.head(111, cMap);
    t.var(2);
    t.byte(cI32 << 4 | cBinary);
    t.zig(1);
    t.text("one");
    t.zig(2);
    t.text("two");
    t.head(112, cMap);
    t.var(0);
    t.open(113);
    t.list(1, cList, 1);
    t.sequence(cI16, 2);
    t.zig(4);
    t.zig(-4);
    t.shut();
}

// ---- Footer description ----------------------------------------------------------------------------------------
struct SchemaItem {
    std::string name;
    int type{-1};                   // -1: a group
    int repetition{1};              // 0 required, 1 optional, 2 repeated
    int children{0};
    int length{-1};
    int converted{-1};
    int scale{-1}, precision{-1};
    std::function<void(Tc&)> logical;   // the fields of the LogicalType union
};
struct ChunkInfo {
    int type{1};
    std::vector<int> encodings{0, 3};
    std::vector<std::string> path;
    int codec{0};
    int64_t values{0}, uncompressed{0}, compressed{0}, dataPage{4}, dictionaryPage{-1};
    bool hasStats{};
    std::optional<std::string> min, max;
    int64_t nulls{-1};
};
struct GroupInfo {
    std::vector<ChunkInfo> chunks;
    int64_t bytes{}, rows{}, compressed{};
};
struct FileInfo {
    int64_t version{1};
    std::vector<SchemaItem> schema;     // schema[0] is the root
    int64_t rows{};
    std::vector<GroupInfo> groups;
    std::vector<std::pair<std::string, std::string>> keyValues;
    std::string createdBy{"eve tests version 1"};
    bool unknown{};                     // sprinkle unknown fields into every struct
};

inline Buffer footer(const FileInfo& f) {
    Tc t;
    t.i32(1, f.version);
    t.list(2, cStruct, f.schema.size());
    for (const auto& e : f.schema) {
        t.item();
        if (e.type >= 0) t.i32(1, e.type);
        if (e.length >= 0) t.i32(2, e.length);
        t.i32(3, e.repetition);
        t.str(4, e.name);
        if (e.children != 0) t.i32(5, e.children);
        if (e.converted >= 0) t.i32(6, e.converted);
        if (e.scale >= 0) t.i32(7, e.scale);
        if (e.precision >= 0) t.i32(8, e.precision);
        if (e.logical) {
            t.open(10);
            e.logical(t);
            t.shut();
        }
        if (f.unknown) extras(t);
        t.shut();
    }
    t.i64(3, f.rows);
    t.list(4, cStruct, f.groups.size());
    for (const auto& g : f.groups) {
        t.item();
        t.list(1, cStruct, g.chunks.size());
        for (const auto& c : g.chunks) {
            t.item();
            t.i64(2, 0);
            t.open(3);
            t.i32(1, c.type);
            t.ints(2, c.encodings);
            t.list(3, cBinary, c.path.size());
            for (const auto& part : c.path) t.text(part);
            t.i32(4, c.codec);
            t.i64(5, c.values);
            t.i64(6, c.uncompressed);
            t.i64(7, c.compressed);
            t.i64(9, c.dataPage);
            if (c.dictionaryPage >= 0) t.i64(11, c.dictionaryPage);
            if (c.hasStats) {
                t.open(12);
                if (c.nulls >= 0) t.i64(3, c.nulls);
                if (c.max) t.str(5, *c.max);
                if (c.min) t.str(6, *c.min);
                if (f.unknown) extras(t);
                t.shut();
            }
            if (f.unknown) extras(t);
            t.shut();
            if (f.unknown) extras(t);
            t.shut();
        }
        t.i64(2, g.bytes);
        t.i64(3, g.rows);
        if (g.compressed > 0) t.i64(6, g.compressed);
        if (f.unknown) extras(t);
        t.shut();
    }
    if (!f.keyValues.empty()) {
        t.list(5, cStruct, f.keyValues.size());
        for (const auto& [key, value] : f.keyValues) {
            t.item();
            t.str(1, key);
            t.str(2, value);
            t.shut();
        }
    }
    if (!f.createdBy.empty()) t.str(6, f.createdBy);
    if (f.unknown) extras(t);
    t.byte(0);
    return std::move(t.out);
}

// PAR1 + body + footer + footer length + PAR1. The body starts at offset 4.
inline Buffer seal(const Buffer& body, const Buffer& foot) {
    Buffer out = textBytes("PAR1");
    append(out, body);
    append(out, foot);
    leTo(out, foot.size(), 4);
    append(out, "PAR1");
    return out;
}

// ---- Pages -----------------------------------------------------------------------------------------------------
struct PageSpec {
    int type{0};                        // 0 data page v1, 2 dictionary page, 3 data page v2
    int64_t values{};                   // num_values in the header
    int encoding{0}, definitionEncoding{3};
    Buffer body;                        // the bytes as stored (after compression)
    int64_t uncompressed{-1}, compressed{-1};   // header sizes; default: the body's size
    int64_t nulls{}, rows{}, definitionBytes{}, repetitionBytes{};
    bool isCompressed{true};
    bool unknown{};                     // unknown header fields of every Thrift type, as a newer writer might add
};
inline Buffer page(const PageSpec& p) {
    Tc t;
    t.i32(1, p.type);
    t.i32(2, p.uncompressed >= 0 ? p.uncompressed : static_cast<int64_t>(p.body.size()));
    t.i32(3, p.compressed >= 0 ? p.compressed : static_cast<int64_t>(p.body.size()));
    if (p.unknown) {
        t.i32(4, 0x1badcafe);           // the crc
        extras(t);
    }
    if (p.type == 2) {
        t.open(7);
        t.i32(1, p.values);
        t.i32(2, p.encoding);
        if (p.unknown) extras(t);
        t.shut();
    } else if (p.type == 3) {
        t.open(8);
        t.i32(1, p.values);
        t.i32(2, p.nulls);
        t.i32(3, p.rows ? p.rows : p.values);
        t.i32(4, p.encoding);
        t.i32(5, p.definitionBytes);
        t.i32(6, p.repetitionBytes);
        t.flag(7, p.isCompressed);
        if (p.unknown) extras(t);
        t.shut();
    } else {
        t.open(5);
        t.i32(1, p.values);
        t.i32(2, p.encoding);
        t.i32(3, p.definitionEncoding);
        t.i32(4, 3);
        if (p.unknown) extras(t);
        t.shut();
    }
    t.byte(0);
    Buffer out = std::move(t.out);
    append(out, p.body);
    return out;
}

// ---- Value encodings -------------------------------------------------------------------------------------------
template<class T> Buffer plain(const std::vector<T>& values) {
    Buffer out;
    for (const auto v : values) {
        if constexpr (std::is_same_v<T, float>) leTo(out, std::bit_cast<uint32_t>(v), 4);
        else if constexpr (std::is_same_v<T, double>) leTo(out, std::bit_cast<uint64_t>(v), 8);
        else leTo(out, static_cast<uint64_t>(v), sizeof(T));
    }
    return out;
}
inline Buffer plainBytes(const std::vector<std::string>& values) {
    Buffer out;
    for (const auto& v : values) {
        leTo(out, v.size(), 4);
        append(out, v);
    }
    return out;
}
inline Buffer plainBooleans(const std::vector<bool>& values) {
    Buffer out((values.size() + 7) / 8);
    for (size_t i = 0; i < values.size(); ++i)
        if (values[i]) out[i / 8] |= by(uint64_t{1} << (i % 8));
    return out;
}
// The RLE / bit-packed hybrid: one RLE run, or one bit-packed run padded to a multiple of 8 values.
inline Buffer rleRun(uint32_t value, uint64_t count, unsigned width) {
    Buffer out;
    uleb(out, count << 1);
    leTo(out, value, (width + 7) / 8);
    return out;
}
inline Buffer packedRun(const std::vector<uint32_t>& values, unsigned width) {
    const size_t groups = (values.size() + 7) / 8;
    Buffer out, bits(groups * width);
    uleb(out, (groups << 1) | 1);
    for (size_t i = 0; i < values.size(); ++i)
        for (unsigned b = 0; b < width; ++b)
            if ((values[i] >> b) & 1) {
                const size_t bit = i * width + b;
                bits[bit / 8] |= by(uint64_t{1} << (bit % 8));
            }
    append(out, bits);
    return out;
}
// Definition levels of a v1 page: the hybrid of 1-bit levels behind its 4-byte length.
inline Buffer levelsV1(const std::vector<bool>& defined) {
    const auto run = packedRun(std::vector<uint32_t>(defined.begin(), defined.end()), 1);
    Buffer out;
    leTo(out, run.size(), 4);
    append(out, run);
    return out;
}
inline Buffer levelsV2(const std::vector<bool>& defined) {
    return packedRun(std::vector<uint32_t>(defined.begin(), defined.end()), 1);
}
inline Buffer joined(std::initializer_list<Buffer> parts) {
    Buffer out;
    for (const auto& p : parts) append(out, p);
    return out;
}

// ---- Compression wrappers: valid streams that compress nothing -------------------------------------------------
inline Buffer snappyLiterals(const Buffer& raw) {
    Buffer out;
    uleb(out, raw.size());
    for (size_t at = 0; at < raw.size(); at += 60) {
        const size_t n = std::min<size_t>(60, raw.size() - at);
        out.push_back(by((n - 1) << 2));
        out.insert(out.end(), raw.begin() + static_cast<ptrdiff_t>(at), raw.begin() + static_cast<ptrdiff_t>(at + n));
    }
    return out;
}
inline Buffer lz4Literals(const Buffer& raw) {
    Buffer out;
    if (raw.size() < 15) out.push_back(by(raw.size() << 4));
    else {
        out.push_back(by(0xf0));
        size_t rest = raw.size() - 15;
        for (; rest >= 255; rest -= 255) out.push_back(by(255));
        out.push_back(by(rest));
    }
    append(out, raw);
    return out;
}
// A zstd frame of raw blocks whose header declares `declared` bytes (the real size by default).
inline Buffer zstdRaw(const Buffer& raw, std::optional<uint32_t> declared = std::nullopt) {
    Buffer out;
    leTo(out, 0xFD2FB528u, 4);
    out.push_back(by(0xa0));                    // 4-byte content size, single segment, no checksum
    leTo(out, declared ? *declared : static_cast<uint32_t>(raw.size()), 4);
    size_t at = 0;
    do {
        const size_t n = std::min<size_t>(raw.size() - at, 128 * 1024 - 1);
        const bool last = at + n == raw.size();
        leTo(out, (n << 3) | (last ? 1 : 0), 3);
        out.insert(out.end(), raw.begin() + static_cast<ptrdiff_t>(at), raw.begin() + static_cast<ptrdiff_t>(at + n));
        at += n;
    } while (at < raw.size());
    return out;
}
// A few bytes per 64 KiB that inflate to `total` copies of one byte (content size not declared).
inline Buffer zstdRepeated(uint8_t byteValue, size_t total) {
    Buffer out;
    leTo(out, 0xFD2FB528u, 4);
    out.push_back(by(0x00));
    out.push_back(by(7 << 3));                  // a 128 KiB window
    for (size_t left = total; left > 0;) {
        const size_t n = std::min<size_t>(left, 64 * 1024);
        left -= n;
        leTo(out, (n << 3) | (1 << 1) | (left == 0 ? 1 : 0), 3);
        out.push_back(by(byteValue));
    }
    return out;
}

// ---- A whole file: one row group, one chunk per column -----------------------------------------------------------
class Table {
public:
    struct Column {
        SchemaItem item;
        ChunkInfo chunk;
        Buffer pages;
        size_t dictionaryLength{};          // the pages start with a dictionary page of this many bytes
    };
    std::vector<Column> columns;
    int64_t rows{};
    FileInfo info;

    // `pages` is the chunk's bytes: optionally a dictionary page (`dictionaryLength`), then the data pages.
    Table& column(SchemaItem item, Buffer pages, int64_t values, int codec = 0, std::vector<int> encodings = {0, 3},
                  size_t dictionaryLength = 0) {
        Column c;
        c.chunk.type = std::max(item.type, 0);
        c.chunk.encodings = std::move(encodings);
        c.chunk.path = {item.name};
        c.chunk.codec = codec;
        c.chunk.values = values;
        c.chunk.uncompressed = c.chunk.compressed = static_cast<int64_t>(pages.size());
        c.item = std::move(item);
        c.pages = std::move(pages);
        c.dictionaryLength = dictionaryLength;
        columns.push_back(std::move(c));
        return *this;
    }
    // Lays the chunks out after the magic and completes the footer description.
    std::pair<Buffer, FileInfo> layout() const {
        Buffer body;
        FileInfo f = info;
        f.rows = rows;
        if (f.schema.empty()) {
            SchemaItem root;
            root.name = "schema";
            root.repetition = 0;
            root.children = static_cast<int>(columns.size());
            f.schema.push_back(root);
            for (const auto& c : columns) f.schema.push_back(c.item);
        }
        GroupInfo g;
        g.rows = rows;
        for (const auto& c : columns) {
            ChunkInfo chunk = c.chunk;
            const int64_t at = 4 + static_cast<int64_t>(body.size());
            if (c.dictionaryLength) {
                chunk.dictionaryPage = at;
                chunk.dataPage = at + static_cast<int64_t>(c.dictionaryLength);
            } else chunk.dataPage = at;
            g.bytes += chunk.uncompressed;
            g.compressed += chunk.compressed;
            g.chunks.push_back(std::move(chunk));
            append(body, c.pages);
        }
        f.groups.push_back(std::move(g));
        return {std::move(body), std::move(f)};
    }
    Buffer file() const {
        auto [body, f] = layout();
        return seal(body, footer(f));
    }
};

inline SchemaItem leaf(std::string name, dpq::Type type, int repetition = 1, int converted = -1) {
    SchemaItem e;
    e.name = std::move(name);
    e.type = static_cast<int>(type);
    e.repetition = repetition;
    e.converted = converted;
    return e;
}

// ---- What the decoder made of a file ---------------------------------------------------------------------------
struct Decoded {
    dpq::Metadata meta;
    dpq::Rows rows;
};
// The production limits with only the clock relaxed, as tests::sq::steady() does for SQLite.
inline dpq::SampleOptions sampling(size_t count = 20) {
    dpq::SampleOptions options;
    options.rows = count;
    options.time = std::chrono::seconds(60);
    return options;
}
inline Decoded decode(const Buffer& file, size_t count = 20) {
    const auto stream = tests::sq::memory(file);
    Decoded d;
    d.meta = take(dpq::read(*stream));
    d.rows = dpq::sample(*stream, d.meta, sampling(count));
    return d;
}
// One decoded cell as text, in English.
inline std::wstring cellAt(const Decoded& d, size_t column, size_t row) {
    const auto& element = d.meta.schema.at(d.meta.fields.at(column));
    return eve::data::parquetCell(element, d.rows.fields.at(column).values.at(row), tests::sq::english()).text;
}
inline std::vector<std::wstring> columnTexts(const Decoded& d, size_t column) {
    std::vector<std::wstring> out;
    for (size_t r = 0; r < d.rows.fields.at(column).values.size(); ++r) out.push_back(cellAt(d, column, r));
    return out;
}
inline std::vector<std::wstring> rowTexts(const Decoded& d, size_t row) {
    std::vector<std::wstring> out;
    for (size_t c = 0; c < d.rows.fields.size(); ++c) out.push_back(cellAt(d, c, row));
    return out;
}
}
