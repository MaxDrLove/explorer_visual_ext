#pragma once
#include "core.h"
#include <chrono>
#include <optional>

// Read-only Parquet reader over ranged reads: the footer (Thrift compact), schema tree, row groups and column chunk
// statistics, plus the first rows of flat columns (PLAIN, dictionary, RLE, DELTA_* and BYTE_STREAM_SPLIT encodings;
// UNCOMPRESSED, SNAPPY, GZIP, ZSTD and LZ4_RAW pages). Nothing is read whole: the footer is bounded, and page
// decoding stops at the first rows under byte and time budgets.
namespace eve::data::parquet {
inline constexpr std::string_view magic{"PAR1"};
inline constexpr size_t footerLimit = 16 * MiB, pageLimit = 16 * MiB;

// True when the prefix starts with the PAR1 magic.
[[nodiscard]] bool probe(Bytes prefix) noexcept;

enum class Type : int8_t { none = -1, boolean, int32, int64, int96, float32, float64, byteArray, fixed };
enum class Repetition : int8_t { required, optional, repeated };
namespace codec {
inline constexpr int32_t uncompressed = 0, snappy = 1, gzip = 2, lzo = 3, brotli = 4, lz4 = 5, zstd = 6, lz4Raw = 7;
}
namespace encoding {
inline constexpr int32_t plain = 0, plainDictionary = 2, rle = 3, bitPacked = 4, deltaBinaryPacked = 5,
                         deltaLengthByteArray = 6, deltaByteArray = 7, rleDictionary = 8, byteStreamSplit = 9;
}
[[nodiscard]] std::string_view typeName(Type type) noexcept;
[[nodiscard]] std::string codecName(int32_t value);
[[nodiscard]] std::string encodingName(int32_t value);
[[nodiscard]] bool codecSupported(int32_t value) noexcept;

struct Logical {
    enum class Kind : uint8_t {
        none, string, map, list, enumeration, decimal, date, time, timestamp, integer, unknown, json, bson, uuid,
        float16
    };
    enum class Unit : uint8_t { millis, micros, nanos };
    Kind kind{Kind::none};
    Unit unit{Unit::millis};
    bool utc{}, isSigned{true};
    int32_t scale{}, precision{}, bits{};
};
struct Element {
    std::string name;
    Type type{Type::none};          // none: a group
    int32_t length{};               // FIXED_LEN_BYTE_ARRAY byte length
    Repetition repetition{Repetition::required};
    int32_t children{};
    int32_t converted{-1};          // legacy ConvertedType, already folded into `logical`
    Logical logical;
    uint32_t depth{};               // 0 for the direct children of the root
    int32_t leaf{-1};               // index of the column chunk that stores this leaf
    bool nested{};                  // a group, a repeated field, or a field below a group
};
struct Statistics {
    std::string min, max;
    bool hasMin{}, hasMax{};
    int64_t nulls{-1}, distinct{-1};
};
struct Chunk {
    Type type{Type::none};
    std::vector<int32_t> encodings;
    int32_t codec{};
    int64_t values{}, uncompressed{}, compressed{}, dataPage{}, dictionaryPage{-1};
    Statistics stats;
};
struct RowGroup {
    int64_t rows{}, bytes{}, compressed{};
    std::vector<Chunk> chunks;      // one per leaf, in schema order
};
struct Metadata {
    int32_t version{};
    std::vector<Element> schema;    // schema[0] is the root
    std::vector<uint32_t> fields;   // schema indices of the root's direct children
    int64_t rows{};
    std::vector<RowGroup> groups;   // capped; see groupCount
    size_t groupCount{};            // declared number of row groups
    std::vector<std::pair<std::string, std::string>> keyValues;
    std::string createdBy;
    uint64_t fileSize{}, footerSize{};
    size_t leaves{};
    bool flat{};                    // every column is a direct, non-repeated child of the root
    bool truncated{};               // the schema is inconsistent, or a cap dropped row groups or chunks
    [[nodiscard]] const std::string* keyValue(std::string_view key) const noexcept;
};

// Reads the last bytes of the file, then the footer.
[[nodiscard]] Result<Metadata> read(const IByteStream& stream);
// Parses a footer that was already read (`fileSize` bounds the offsets it may claim).
[[nodiscard]] Result<Metadata> parseFooter(Bytes footer, uint64_t fileSize);

struct Value {
    enum class Kind : uint8_t { null, boolean, integer, real, bytes };
    Kind kind{Kind::null};
    bool single{};              // real: a FLOAT (shortest round-trip as float)
    int64_t integer{};          // boolean, INT32 (sign-extended), INT64
    double real{};
    uint64_t size{};            // bytes: full length (`bytes` keeps at most 1 KiB)
    std::string bytes;          // BYTE_ARRAY, FIXED_LEN_BYTE_ARRAY and INT96 payload
};

// Everything the footer says about one leaf column, merged over the row groups.
struct ColumnSummary {
    uint32_t codecs{}, encodings{}; // bit sets of codec and encoding numbers
    int64_t values{}, compressed{}, uncompressed{};
    int64_t nulls{-1};              // -1 when some row group does not record it
    std::optional<Value> min, max;
};
[[nodiscard]] ColumnSummary summarize(const Metadata& meta, const Element& leaf);
// A statistics blob decoded as the column's physical type.
[[nodiscard]] std::optional<Value> statisticValue(const Element& element, std::string_view raw);

struct Sample {
    enum class State : uint8_t { skipped, ok, nested, codec, encoding, failed };
    State state{State::skipped};
    std::vector<Value> values;
};
struct Rows {
    std::vector<Sample> fields;     // one per Metadata::fields entry
    size_t count{};                 // rows available in every decoded field
    bool partial{};                 // a budget ran out or a page was damaged
};
struct SampleOptions {
    size_t rows = 20, fields = 24;
    std::chrono::milliseconds time{250};
    size_t bytes = 24 * MiB;        // everything read or decompressed
};
// Decodes the first rows of the flat columns; nested, repeated and unsupported columns are marked, never guessed.
[[nodiscard]] Rows sample(const IByteStream& stream, const Metadata& meta, const SampleOptions& options = {});

// Page decompression (`expected` is the size the page header declares; nothing larger than `limit` is produced).
[[nodiscard]] Result<Buffer> decompress(int32_t method, Bytes in, size_t expected, size_t limit = pageLimit);
[[nodiscard]] Result<Buffer> snappyDecompress(Bytes in, size_t limit = pageLimit);
[[nodiscard]] Result<Buffer> lz4Decompress(Bytes in, size_t expected);
}
