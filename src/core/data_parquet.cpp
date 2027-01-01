#include "data_parquet.h"
#include "data_thrift.h"
#include <algorithm>

namespace eve::data::parquet {
namespace {
constexpr size_t schemaCap = 65536, groupCap = 2000, chunkCap = 50000, keyValueCap = 64, nameCap = 256,
                 statCap = 256, valueCap = 2048;

uint32_t le32(Bytes b, size_t at) noexcept {
    uint32_t v = 0;
    for (size_t i = 0; i < 4; ++i) v |= static_cast<uint32_t>(std::to_integer<uint8_t>(b[at + i])) << (8 * i);
    return v;
}
int32_t clamp32(int64_t v) noexcept {
    return static_cast<int32_t>(std::clamp<int64_t>(v, INT32_MIN, INT32_MAX));
}
Type toType(int64_t v) noexcept { return v >= 0 && v <= 7 ? static_cast<Type>(v) : Type::none; }

Logical parseLogical(thrift::Reader& t) {
    using Kind = Logical::Kind;
    Logical l;
    t.each([&](const thrift::Field& f) {
        int64_t n{};
        switch (f.id) {
        case 1: l.kind = Kind::string; t.skip(f); break;
        case 2: l.kind = Kind::map; t.skip(f); break;
        case 3: l.kind = Kind::list; t.skip(f); break;
        case 4: l.kind = Kind::enumeration; t.skip(f); break;
        case 5:
            l.kind = Kind::decimal;
            if (f.type != thrift::record) t.skip(f);
            else t.each([&](const thrift::Field& g) {
                if (g.id == 1 || g.id == 2) {
                    if (t.read(g, n)) (g.id == 1 ? l.scale : l.precision) = clamp32(n);
                } else t.skip(g);
            });
            break;
        case 6: l.kind = Kind::date; t.skip(f); break;
        case 7:
        case 8:
            l.kind = f.id == 7 ? Kind::time : Kind::timestamp;
            if (f.type != thrift::record) t.skip(f);
            else t.each([&](const thrift::Field& g) {
                if (g.id == 1) t.read(g, l.utc);
                else if (g.id == 2 && g.type == thrift::record)
                    t.each([&](const thrift::Field& u) {
                        l.unit = u.id == 1 ? Logical::Unit::millis : u.id == 2 ? Logical::Unit::micros : Logical::Unit::nanos;
                        t.skip(u);
                    });
                else t.skip(g);
            });
            break;
        case 10:
            l.kind = Kind::integer;
            if (f.type != thrift::record) t.skip(f);
            else t.each([&](const thrift::Field& g) {
                if (g.id == 1) {
                    if (t.read(g, n)) l.bits = clamp32(n);
                } else if (g.id == 2) t.read(g, l.isSigned);
                else t.skip(g);
            });
            break;
        case 11: l.kind = Kind::unknown; t.skip(f); break;
        case 12: l.kind = Kind::json; t.skip(f); break;
        case 13: l.kind = Kind::bson; t.skip(f); break;
        case 14: l.kind = Kind::uuid; t.skip(f); break;
        case 15: l.kind = Kind::float16; t.skip(f); break;
        default: t.skip(f);
        }
    });
    return l;
}

// The legacy ConvertedType, for files that predate LogicalType.
Logical fromConverted(const Element& e, int32_t scale, int32_t precision) {
    using Kind = Logical::Kind;
    Logical l;
    switch (e.converted) {
    case 0: l.kind = Kind::string; break;
    case 1:
    case 2: l.kind = Kind::map; break;
    case 3: l.kind = Kind::list; break;
    case 4: l.kind = Kind::enumeration; break;
    case 5: l.kind = Kind::decimal; l.scale = scale; l.precision = precision; break;
    case 6: l.kind = Kind::date; break;
    case 7: l.kind = Kind::time; l.unit = Logical::Unit::millis; break;
    case 8: l.kind = Kind::time; l.unit = Logical::Unit::micros; break;
    case 9: l.kind = Kind::timestamp; l.unit = Logical::Unit::millis; l.utc = true; break;
    case 10: l.kind = Kind::timestamp; l.unit = Logical::Unit::micros; l.utc = true; break;
    case 11: case 12: case 13: case 14:
        l.kind = Kind::integer;
        l.bits = 8 << (e.converted - 11);
        l.isSigned = false;
        break;
    case 15: case 16: case 17: case 18:
        l.kind = Kind::integer;
        l.bits = 8 << (e.converted - 15);
        break;
    case 19: l.kind = Kind::json; break;
    case 20: l.kind = Kind::bson; break;
    default: break;
    }
    return l;
}

Element parseElement(thrift::Reader& t) {
    Element e;
    int32_t scale = 0, precision = 0;
    std::optional<Logical> logical;
    t.each([&](const thrift::Field& f) {
        int64_t n{};
        switch (f.id) {
        case 1: if (t.read(f, n)) e.type = toType(n); break;
        case 2: if (t.read(f, n)) e.length = clamp32(n); break;
        case 3:
            if (t.read(f, n)) e.repetition = n == 1 ? Repetition::optional : n == 2 ? Repetition::repeated : Repetition::required;
            break;
        case 4:
            if (t.read(f, e.name) && e.name.size() > nameCap) e.name.resize(nameCap);
            break;
        case 5: if (t.read(f, n)) e.children = clamp32(n); break;
        case 6: if (t.read(f, n)) e.converted = clamp32(n); break;
        case 7: if (t.read(f, n)) scale = clamp32(n); break;
        case 8: if (t.read(f, n)) precision = clamp32(n); break;
        case 10:
            if (f.type == thrift::record) logical = parseLogical(t);
            else t.skip(f);
            break;
        default: t.skip(f);
        }
    });
    e.logical = logical ? *logical : fromConverted(e, scale, precision);
    return e;
}

Statistics parseStatistics(thrift::Reader& t) {
    Statistics s;
    std::string min, max, minValue, maxValue;
    bool hasMin = false, hasMax = false, hasMinValue = false, hasMaxValue = false;
    const auto keep = [](std::string& v) {
        if (v.size() > statCap) v.resize(statCap);
    };
    t.each([&](const thrift::Field& f) {
        int64_t n{};
        switch (f.id) {
        case 1: hasMax = t.read(f, max); keep(max); break;
        case 2: hasMin = t.read(f, min); keep(min); break;
        case 3: if (t.read(f, n)) s.nulls = n < 0 ? -1 : n; break;
        case 4: if (t.read(f, n)) s.distinct = n < 0 ? -1 : n; break;
        case 5: hasMaxValue = t.read(f, maxValue); keep(maxValue); break;
        case 6: hasMinValue = t.read(f, minValue); keep(minValue); break;
        default: t.skip(f);
        }
    });
    if (hasMinValue) s.hasMin = true, s.min = std::move(minValue);
    else if (hasMin) s.hasMin = true, s.min = std::move(min);
    if (hasMaxValue) s.hasMax = true, s.max = std::move(maxValue);
    else if (hasMax) s.hasMax = true, s.max = std::move(max);
    return s;
}

Chunk parseChunk(thrift::Reader& t) {
    Chunk c;
    t.each([&](const thrift::Field& f) {
        int64_t n{};
        switch (f.id) {
        case 1: if (t.read(f, n)) c.type = toType(n); break;
        case 2:
            if (f.type != thrift::list) {
                t.skip(f);
                break;
            }
            for (auto s = t.sequence(); s.size && t.good(); --s.size) {
                const auto v = t.element(s.type);
                if (c.encodings.size() < 16) c.encodings.push_back(clamp32(v));
            }
            break;
        case 4: if (t.read(f, n)) c.codec = clamp32(n); break;
        case 5: if (t.read(f, n)) c.values = std::max<int64_t>(n, 0); break;
        case 6: if (t.read(f, n)) c.uncompressed = std::max<int64_t>(n, 0); break;
        case 7: if (t.read(f, n)) c.compressed = std::max<int64_t>(n, 0); break;
        case 9: if (t.read(f, n)) c.dataPage = n; break;
        case 11: if (t.read(f, n)) c.dictionaryPage = n; break;
        case 12:
            if (f.type == thrift::record) c.stats = parseStatistics(t);
            else t.skip(f);
            break;
        default: t.skip(f);
        }
    });
    return c;
}

RowGroup parseGroup(thrift::Reader& t, size_t& chunksKept, bool& truncated) {
    RowGroup g;
    t.each([&](const thrift::Field& f) {
        int64_t n{};
        switch (f.id) {
        case 1: {
            if (f.type != thrift::list) {
                t.skip(f);
                break;
            }
            const auto s = t.sequence();
            for (size_t i = 0; i < s.size && t.good(); ++i) {
                if (s.type != thrift::record) {
                    t.skip(s.type, true);
                    continue;
                }
                Chunk chunk;
                t.each([&](const thrift::Field& c) {
                    if (c.id == 3 && c.type == thrift::record) chunk = parseChunk(t);
                    else t.skip(c);
                });
                if (chunksKept < chunkCap) {
                    g.chunks.push_back(std::move(chunk));
                    ++chunksKept;
                } else truncated = true;
            }
            break;
        }
        case 2: if (t.read(f, n)) g.bytes = std::max<int64_t>(n, 0); break;
        case 3: if (t.read(f, n)) g.rows = std::max<int64_t>(n, 0); break;
        case 6: if (t.read(f, n)) g.compressed = std::max<int64_t>(n, 0); break;
        default: t.skip(f);
        }
    });
    return g;
}

// Derives depth, leaf numbers and the flat flag from the schema list: each group is followed by its children.
void shape(Metadata& m) {
    auto& schema = m.schema;
    std::vector<int32_t> left{std::max(schema[0].children, 0)};
    int32_t leaf = 0;
    for (size_t i = 1; i < schema.size(); ++i) {
        while (!left.empty() && left.back() == 0) left.pop_back();
        if (left.empty()) {
            m.truncated = true;
            break;
        }
        auto& e = schema[i];
        e.depth = static_cast<uint32_t>(left.size() - 1);
        --left.back();
        if (e.depth == 0) m.fields.push_back(static_cast<uint32_t>(i));
        const bool group = e.type == Type::none;
        e.nested = group || e.repetition == Repetition::repeated || e.depth > 0;
        if (group) left.push_back(std::max(e.children, 0));
        else e.leaf = leaf++;
    }
    while (!left.empty() && left.back() == 0) left.pop_back();
    if (!left.empty()) m.truncated = true;
    m.leaves = static_cast<size_t>(leaf);
    m.flat = std::ranges::all_of(m.fields, [&](uint32_t i) { return !schema[i].nested; });
}

// Orders two statistics values of one column the way the column's type compares.
bool precedes(const Element& e, const Value& a, const Value& b) {
    using K = Value::Kind;
    if (a.kind != b.kind) return false;
    switch (a.kind) {
    case K::integer: {
        const auto& l = e.logical;
        if (l.kind == Logical::Kind::integer && !l.isSigned)
            return e.type == Type::int32 ? static_cast<uint32_t>(a.integer) < static_cast<uint32_t>(b.integer)
                                         : static_cast<uint64_t>(a.integer) < static_cast<uint64_t>(b.integer);
        return a.integer < b.integer;
    }
    case K::boolean: return a.integer < b.integer;
    case K::real: return a.real < b.real;
    case K::bytes: {
        if (e.logical.kind != Logical::Kind::decimal) return a.bytes < b.bytes;
        // Big-endian two's complement: the sign bit decides first, then the bytes compare as unsigned.
        const bool na = !a.bytes.empty() && (static_cast<uint8_t>(a.bytes[0]) & 0x80),
                   nb = !b.bytes.empty() && (static_cast<uint8_t>(b.bytes[0]) & 0x80);
        if (na != nb) return na;
        if (a.bytes.size() != b.bytes.size()) return a.bytes.size() < b.bytes.size() != na;
        return a.bytes < b.bytes;
    }
    default: return false;
    }
}
}

bool probe(Bytes prefix) noexcept { return prefix.size() >= 4 && chars(prefix.first(4)) == magic; }

std::string_view typeName(Type type) noexcept {
    switch (type) {
    case Type::boolean: return "BOOLEAN";
    case Type::int32: return "INT32";
    case Type::int64: return "INT64";
    case Type::int96: return "INT96";
    case Type::float32: return "FLOAT";
    case Type::float64: return "DOUBLE";
    case Type::byteArray: return "BYTE_ARRAY";
    case Type::fixed: return "FIXED_LEN_BYTE_ARRAY";
    default: return "group";
    }
}
std::string codecName(int32_t value) {
    constexpr std::string_view names[]{"UNCOMPRESSED", "SNAPPY", "GZIP", "LZO", "BROTLI", "LZ4", "ZSTD", "LZ4_RAW"};
    return value >= 0 && value < 8 ? std::string(names[value]) : std::format("CODEC {}", value);
}
std::string encodingName(int32_t value) {
    switch (value) {
    case encoding::plain: return "PLAIN";
    case encoding::plainDictionary: return "PLAIN_DICTIONARY";
    case encoding::rle: return "RLE";
    case encoding::bitPacked: return "BIT_PACKED";
    case encoding::deltaBinaryPacked: return "DELTA_BINARY_PACKED";
    case encoding::deltaLengthByteArray: return "DELTA_LENGTH_BYTE_ARRAY";
    case encoding::deltaByteArray: return "DELTA_BYTE_ARRAY";
    case encoding::rleDictionary: return "RLE_DICTIONARY";
    case encoding::byteStreamSplit: return "BYTE_STREAM_SPLIT";
    default: return std::format("ENCODING {}", value);
    }
}
bool codecSupported(int32_t value) noexcept {
    return value == codec::uncompressed || value == codec::snappy || value == codec::gzip || value == codec::zstd ||
           value == codec::lz4 || value == codec::lz4Raw;
}

const std::string* Metadata::keyValue(std::string_view key) const noexcept {
    for (const auto& [k, v] : keyValues)
        if (k == key) return &v;
    return nullptr;
}

Result<Metadata> parseFooter(Bytes footer, uint64_t fileSize) {
    Metadata m;
    m.fileSize = fileSize;
    m.footerSize = footer.size();
    thrift::Reader t(footer);
    size_t chunksKept = 0;
    bool tooMany = false;
    t.each([&](const thrift::Field& f) {
        int64_t n{};
        switch (f.id) {
        case 1: if (t.read(f, n)) m.version = clamp32(n); break;
        case 2: {
            if (f.type != thrift::list) {
                t.skip(f);
                break;
            }
            const auto s = t.sequence();
            for (size_t i = 0; i < s.size && t.good(); ++i) {
                if (s.type != thrift::record) {
                    t.skip(s.type, true);
                    continue;
                }
                if (m.schema.size() >= schemaCap) {
                    tooMany = true;
                    t.fault();
                    break;
                }
                m.schema.push_back(parseElement(t));
            }
            break;
        }
        case 3: if (t.read(f, n)) m.rows = std::max<int64_t>(n, 0); break;
        case 4: {
            if (f.type != thrift::list) {
                t.skip(f);
                break;
            }
            const auto s = t.sequence();
            m.groupCount = s.size;
            for (size_t i = 0; i < s.size && t.good(); ++i) {
                if (s.type != thrift::record) {
                    t.skip(s.type, true);
                    continue;
                }
                auto group = parseGroup(t, chunksKept, m.truncated);
                if (m.groups.size() < groupCap) m.groups.push_back(std::move(group));
                else m.truncated = true;
            }
            break;
        }
        case 5: {
            if (f.type != thrift::list) {
                t.skip(f);
                break;
            }
            const auto s = t.sequence();
            for (size_t i = 0; i < s.size && t.good(); ++i) {
                if (s.type != thrift::record) {
                    t.skip(s.type, true);
                    continue;
                }
                std::string key, value;
                bool present = false;
                t.each([&](const thrift::Field& k) {
                    if (k.id == 1) t.read(k, key);
                    else if (k.id == 2) present = t.read(k, value);
                    else t.skip(k);
                });
                if (m.keyValues.size() >= keyValueCap) continue;
                if (key.size() > nameCap) key.resize(nameCap);
                if (value.size() > valueCap) value.resize(valueCap);
                if (present || !key.empty()) m.keyValues.emplace_back(std::move(key), std::move(value));
            }
            break;
        }
        case 6: t.read(f, m.createdBy); break;
        default: t.skip(f);
        }
    });
    if (tooMany) return fail("Parquet file is too complex", E_OUTOFMEMORY);
    if (!t.good() || m.schema.empty()) return fail("Invalid Parquet footer");
    shape(m);
    if (m.fields.empty()) return fail("Invalid Parquet footer");
    for (const auto& g : m.groups)
        if (g.chunks.size() != m.leaves) m.truncated = true;
    if (m.createdBy.size() > valueCap) m.createdBy.resize(valueCap);
    return m;
}

Result<Metadata> read(const IByteStream& stream) {
    const auto size = stream.size();
    if (size < 12) return fail("Not a Parquet file");
    auto tail = stream.read(size - 8, 8);
    if (!tail) return std::unexpected(tail.error());
    if (chars(Bytes(*tail).subspan(4)) != magic) return fail("Not a Parquet file");
    const size_t length = le32(*tail, 0);
    if (length == 0 || length > footerLimit || length > size - 12) return fail("Invalid Parquet footer");
    auto footer = stream.read(size - 8 - length, length);
    if (!footer) return std::unexpected(footer.error());
    return parseFooter(*footer, size);
}

std::optional<Value> statisticValue(const Element& element, std::string_view raw) {
    Value v;
    const auto bits = [&](size_t width) {
        uint64_t u = 0;
        for (size_t i = 0; i < width; ++i) u |= static_cast<uint64_t>(static_cast<uint8_t>(raw[i])) << (8 * i);
        return u;
    };
    switch (element.type) {
    case Type::boolean:
        if (raw.size() != 1) return std::nullopt;
        v.kind = Value::Kind::boolean;
        v.integer = raw[0] != 0;
        break;
    case Type::int32:
        if (raw.size() != 4) return std::nullopt;
        v.kind = Value::Kind::integer;
        v.integer = static_cast<int32_t>(bits(4));
        break;
    case Type::int64:
        if (raw.size() != 8) return std::nullopt;
        v.kind = Value::Kind::integer;
        v.integer = static_cast<int64_t>(bits(8));
        break;
    case Type::float32:
        if (raw.size() != 4) return std::nullopt;
        v.kind = Value::Kind::real;
        v.single = true;
        v.real = std::bit_cast<float>(static_cast<uint32_t>(bits(4)));
        break;
    case Type::float64:
        if (raw.size() != 8) return std::nullopt;
        v.kind = Value::Kind::real;
        v.real = std::bit_cast<double>(bits(8));
        break;
    case Type::byteArray:
    case Type::fixed:
        v.kind = Value::Kind::bytes;
        v.bytes.assign(raw);
        v.size = raw.size();
        break;
    default: return std::nullopt;
    }
    return v;
}

ColumnSummary summarize(const Metadata& meta, const Element& leaf) {
    ColumnSummary s;
    if (leaf.leaf < 0) return s;
    bool nulls = true, mins = true, maxs = true;
    int64_t nullCount = 0;
    const auto at = static_cast<size_t>(leaf.leaf);
    for (const auto& g : meta.groups) {
        if (at >= g.chunks.size()) continue;
        const auto& c = g.chunks[at];
        if (c.codec >= 0 && c.codec < 32) s.codecs |= 1u << c.codec;
        for (const auto e : c.encodings)
            if (e >= 0 && e < 32) s.encodings |= 1u << e;
        s.values += c.values;
        s.compressed += c.compressed;
        s.uncompressed += c.uncompressed;
        if (c.stats.nulls >= 0) nullCount += c.stats.nulls;
        else nulls = false;
        if (g.rows == 0) continue;
        const auto take = [&](bool has, const std::string& raw, std::optional<Value>& best, bool& known, bool smaller) {
            const auto v = has ? statisticValue(leaf, raw) : std::nullopt;
            if (!v) {
                known = false;
                return;
            }
            if (!best || (smaller ? precedes(leaf, *v, *best) : precedes(leaf, *best, *v))) best = v;
        };
        take(c.stats.hasMin, c.stats.min, s.min, mins, true);
        take(c.stats.hasMax, c.stats.max, s.max, maxs, false);
    }
    if (nulls) s.nulls = nullCount;
    if (!mins) s.min.reset();
    if (!maxs) s.max.reset();
    return s;
}
}
