#pragma once
#include "core.h"
#include <chrono>
#include <functional>

// Read-only SQLite 3 reader over ranged reads, without the SQLite library: file header, schema (sqlite_master with a
// tolerant CREATE parser), B-tree traversal of table and index trees (overflow chains, WITHOUT ROWID), record decoding
// and row counts. Every walk is bounded by a page-visit budget, a depth limit and a time budget, so a hostile or
// damaged file ends in a partial result instead of a hang.
namespace eve::data::sqlite {
inline constexpr std::string_view magic{"SQLite format 3\0", 16};

// True when the prefix starts with the 16-byte magic and a plausible page size.
[[nodiscard]] bool probe(Bytes prefix) noexcept;

enum Encoding : uint32_t { utf8 = 1, utf16le = 2, utf16be = 3 };

struct Header {
    uint32_t pageSize{}, reserved{}, pages{}, available{}, freelist{}, schemaCookie{}, schemaFormat{}, encoding{utf8},
        userVersion{}, applicationId{}, versionNumber{}, changeCounter{};
    uint8_t writeVersion{}, readVersion{};
    uint64_t fileSize{};
    bool wal{};         // file format version 2: recent changes may live in the -wal file
    bool truncated{};   // the file holds fewer pages than the header declares
};

struct Value {
    enum class Kind : uint8_t { null, integer, real, text, blob };
    Kind kind{Kind::null};
    bool cut{};             // text shortened to the kept prefix, or content beyond what was assembled
    int64_t integer{};
    double real{};
    uint64_t size{};        // byte length of a text or blob value
    std::wstring text;      // text: decoded prefix
    Buffer bytes;           // blob: leading bytes (Decode::headBytes), or the whole value for Decode::keepColumn
};
struct Row {
    int64_t rowid{};
    std::vector<Value> cells;   // aligned with Object::columns when the schema parsed, raw record fields otherwise
};

struct Column {
    std::wstring name, type;
    bool primaryKey{}, notNull{}, unique{}, autoincrement{}, generated{}, stored{}, rowidAlias{};
    bool realAffinity{};    // SQLite stores whole numbers of such columns as integers; rows() reads them back as reals
};
struct Object {
    enum class Kind : uint8_t { table, index, view, trigger, other };
    Kind kind{Kind::other};
    std::wstring name, table, sql, module;
    uint32_t rootPage{};
    std::vector<Column> columns;                // tables: declared columns; indexes: the key column names
    std::vector<uint16_t> stored;               // tables: declared column stored at each record position
    bool withoutRowid{}, virtualTable{}, strict{}, internal{}, shadow{}, unique{}, partial{};
    uint64_t rows{};                            // tables: row count (see `exact`)
    bool counted{}, exact{};
    std::vector<Row> sample;                    // first rows, only for the tables that were sampled
    bool sampled{};
    [[nodiscard]] bool plain() const noexcept {
        return kind == Kind::table && !internal && !shadow && !virtualTable;
    }
};

struct Options {
    std::chrono::milliseconds time{300};
    uint32_t pages = 20000;         // page visits for the whole read (schema, samples and counts)
    size_t sampleTables = 4, firstRows = 25, otherRows = 8;
    bool count = true;
    size_t textChars = 160;
};
struct Decode {
    size_t textChars = 160;         // characters kept per text value
    size_t maxColumns = 64;         // record fields decoded (the rest are ignored)
    size_t payloadLimit = 96 * 1024;    // bytes of a record assembled across its overflow pages
    size_t headBytes = 16;          // leading bytes kept for every blob
    size_t keepColumn = SIZE_MAX;   // declared column whose blob keeps up to keepLimit bytes
    size_t keepLimit = 0;
};

struct Database {
    Header header;
    std::vector<Object> objects;    // schema order; capped, see the totals below
    size_t tables{}, indexes{}, views{}, triggers{};
    uint64_t rows{};                // sum of the table row counts
    bool approximate{};             // at least one count is an estimate or unknown
    bool partial{};                 // a budget ran out, or part of the file is damaged
    uint32_t visited{};
    std::wstring hint;              // recognised application (Firefox places, Fossil, ...)
    [[nodiscard]] const Object* find(std::wstring_view name, Object::Kind kind = Object::Kind::table) const noexcept;
    [[nodiscard]] std::vector<const Object*> listing() const;   // plain tables first, then virtual, shadow, internal
};

// Reads the header and the schema, samples the first rows of the first tables and counts every table's rows.
[[nodiscard]] Result<Database> read(const IByteStream& stream, const Options& options = {});

// Random access for callers that need specific tables (Clip Studio files); shares the same budgets.
class Reader {
public:
    using RowVisitor = std::function<bool(const Row&)>;
    Reader(const IByteStream& stream, const Options& options = {});
    ~Reader();
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;
    [[nodiscard]] Result<Header> open();
    // Reads sqlite_master into `db.objects`.
    void schema(Database& db);
    // Visits the rows of `table` in rowid (or key) order until `visit` returns false.
    void rows(const Object& table, const Decode& decode, const RowVisitor& visit);
    void sample(Object& table, size_t limit);
    // Counts one table: exact when it fits the budget, otherwise an estimate (`exact` false).
    void count(Object& table);
    // Schema plus samples plus counts, as read() does after open().
    void fill(Database& db);
    [[nodiscard]] bool damaged() const noexcept;
    [[nodiscard]] bool exhausted() const noexcept;
    [[nodiscard]] uint32_t visited() const noexcept;
    struct Impl;
private:
    std::unique_ptr<Impl> impl_;
};

// Decoded text with controls and bidirectional overrides neutralised; at most `maxChars` UTF-16 units.
[[nodiscard]] std::wstring decodeText(Bytes raw, uint32_t encoding, size_t maxChars, bool* cut = nullptr);
// Application name for an application_id / user_version pair; empty when unknown.
[[nodiscard]] std::wstring_view applicationName(uint32_t applicationId, uint32_t userVersion) noexcept;
// Fills `object.columns`, `stored`, flags and keys from its CREATE statement (tolerant; never throws).
void parseCreate(Object& object);
}
