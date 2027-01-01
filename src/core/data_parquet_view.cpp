#include "data_present.h"
#include "tools.h"
#include <charconv>
#include <cmath>

namespace eve::data {
namespace {
using parquet::Element;
using parquet::Logical;
using parquet::Metadata;
using parquet::Rows;
using parquet::Sample;
using parquet::Type;
using parquet::Value;
using view::Cell;
using view::Line;
using Kind = Logical::Kind;

constexpr size_t nameLimit = 40, textLimit = 120, schemaLimit = 400, statsLimit = 200, groupLimit = 25, entryLimit = 16,
                 entryLines = 3;

std::wstring clean(std::string_view raw, size_t limit) {
    bool cut = false;
    auto text = sqlite::decodeText({reinterpret_cast<const std::byte*>(raw.data()), raw.size()}, sqlite::utf8, limit, &cut);
    if (cut) text += L'…';
    return text;
}
std::wstring ascii(std::string_view s) { return {s.begin(), s.end()}; }

bool readable(std::string_view raw, bool clipped) {
    if (clipped) raw.remove_suffix(std::min<size_t>(3, raw.size()));    // the cut may split a character
    for (const char c : raw)
        if (static_cast<uint8_t>(c) < 0x20 && c != '\t' && c != '\n' && c != '\r') return false;
    return raw.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(),
                                              static_cast<int>(std::min<size_t>(raw.size(), INT_MAX)), nullptr, 0) > 0;
}

int64_t floorDiv(int64_t a, int64_t b) noexcept {
    const auto q = a / b;
    return a % b != 0 && (a < 0) != (b < 0) ? q - 1 : q;
}
// Days since 1970-01-01 as an ISO date (proleptic Gregorian calendar).
std::wstring dateText(int64_t days) {
    days += 719468;
    const int64_t era = floorDiv(days, 146097);
    const auto doe = static_cast<uint32_t>(days - era * 146097);
    const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100),
                   mp = (5 * doy + 2) / 153, day = doy - (153 * mp + 2) / 5 + 1, month = mp < 10 ? mp + 3 : mp - 9;
    const int64_t year = static_cast<int64_t>(yoe) + era * 400 + (month <= 2);
    return std::format(L"{}{:04}-{:02}-{:02}", year < 0 ? L"-" : L"", year < 0 ? -year : year, month, day);
}
std::wstring clockText(int64_t seconds, int64_t fraction, int digits) {
    auto out = std::format(L"{:02}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60);
    if (fraction > 0) {
        auto f = std::format(L"{:0{}}", fraction, digits);
        while (f.size() > 1 && f.back() == L'0') f.pop_back();
        out += L'.' + f;
    }
    return out;
}
struct Scale {
    int64_t per;
    int digits;
};
Scale scaleOf(Logical::Unit unit) noexcept {
    return unit == Logical::Unit::micros ? Scale{1'000'000, 6} : unit == Logical::Unit::nanos ? Scale{1'000'000'000, 9}
                                                                                              : Scale{1000, 3};
}
std::wstring timestampText(int64_t value, const Logical& l) {
    const auto [per, digits] = scaleOf(l.unit);
    const int64_t seconds = floorDiv(value, per), days = floorDiv(seconds, 86400);
    return dateText(days) + (l.utc ? L"T" : L" ") + clockText(seconds - days * 86400, value - seconds * per, digits) +
           (l.utc ? L"Z" : L"");
}
std::wstring timeText(int64_t value, const Logical& l) {
    const auto [per, digits] = scaleOf(l.unit);
    const int64_t seconds = floorDiv(value, per);
    return clockText(seconds, value - seconds * per, digits);
}
std::wstring int96Text(std::string_view b) {
    uint64_t nanos = 0;
    uint32_t julian = 0;
    for (size_t i = 0; i < 8; ++i) nanos |= static_cast<uint64_t>(static_cast<uint8_t>(b[i])) << (8 * i);
    for (size_t i = 0; i < 4; ++i) julian |= static_cast<uint32_t>(static_cast<uint8_t>(b[8 + i])) << (8 * i);
    if (nanos >= 86'400'000'000'000ull) return {};
    const auto seconds = static_cast<int64_t>(nanos / 1'000'000'000ull);
    return dateText(static_cast<int64_t>(julian) - 2440588) + L" " +
           clockText(seconds, static_cast<int64_t>(nanos % 1'000'000'000ull), 9);
}

// An integer written with `scale` decimals: 12345 at scale 2 is 123.45.
std::wstring decimalText(bool negative, std::string digits, int32_t scale) {
    if (scale > 0 && scale <= 100) {
        if (digits.size() <= static_cast<size_t>(scale)) digits.insert(0, static_cast<size_t>(scale) + 1 - digits.size(), '0');
        digits.insert(digits.size() - static_cast<size_t>(scale), ".");
    } else if (scale < 0 && scale >= -100) {
        if (digits != "0") digits.append(static_cast<size_t>(-scale), '0');
    } else if (scale != 0) {
        digits += std::format("E{}", -static_cast<int64_t>(scale));
    }
    return (negative ? L"-" : L"") + ascii(digits);
}
std::wstring decimalText(int64_t value, int32_t scale) {
    const uint64_t magnitude = value < 0 ? 0 - static_cast<uint64_t>(value) : static_cast<uint64_t>(value);
    return decimalText(value < 0, std::to_string(magnitude), scale);
}
// Big-endian two's complement bytes to a decimal string, by long division on the magnitude.
std::wstring decimalText(std::string_view bytes, int32_t scale) {
    if (bytes.empty() || bytes.size() > 64) return {};
    std::vector<uint8_t> magnitude(bytes.size());
    for (size_t i = 0; i < bytes.size(); ++i) magnitude[i] = static_cast<uint8_t>(bytes[i]);
    const bool negative = magnitude[0] & 0x80;
    if (negative) {
        unsigned carry = 1;
        for (size_t i = magnitude.size(); i-- > 0;) {
            const unsigned v = static_cast<uint8_t>(~magnitude[i]) + carry;
            magnitude[i] = static_cast<uint8_t>(v & 0xff);
            carry = v >> 8;
        }
    }
    std::string digits;
    for (bool more = true; more;) {
        unsigned rest = 0;
        more = false;
        for (auto& b : magnitude) {
            const unsigned current = rest * 256 + b;
            b = static_cast<uint8_t>(current / 10);
            rest = current % 10;
            more = more || b != 0;
        }
        digits.push_back(static_cast<char>('0' + rest));
    }
    std::ranges::reverse(digits);
    return decimalText(negative, std::move(digits), scale);
}

double halfToDouble(unsigned h) noexcept {
    const unsigned exponent = (h >> 10) & 31, mantissa = h & 1023;
    const double v = exponent == 0    ? std::ldexp(static_cast<double>(mantissa), -24)
                     : exponent == 31 ? (mantissa ? std::nan("") : HUGE_VAL)
                                      : std::ldexp(static_cast<double>(1024 + mantissa), static_cast<int>(exponent) - 25);
    return h & 0x8000 ? -v : v;
}
std::wstring realText(double v, bool single) {
    if (std::isnan(v)) return L"NaN";
    if (std::isinf(v)) return v < 0 ? L"-Inf" : L"Inf";
    std::array<char, 64> buffer{};
    const auto end = single ? std::to_chars(buffer.data(), buffer.data() + buffer.size(), static_cast<float>(v)).ptr
                            : std::to_chars(buffer.data(), buffer.data() + buffer.size(), v).ptr;
    std::string text(buffer.data(), end);
    if (text.find_first_of(".eE") == std::string::npos) text += ".0";
    return ascii(text);
}
std::wstring hexText(std::string_view raw) {
    std::wstring out;
    for (const char c : raw) out += std::format(L"{:02x}", static_cast<uint8_t>(c));
    return out;
}
std::wstring blobText(std::string_view raw, uint64_t size, const Language& language) {
    if (size <= 8 && raw.size() == size) return L"x'" + hexText(raw) + L"'";
    return std::format(L"BLOB ({})", view::counted(size, L"byte", L"bytes", language));
}

Cell bytesCell(const Element& e, const Value& v, const Language& language) {
    const auto& l = e.logical;
    const std::string_view raw = v.bytes;
    const bool clipped = v.bytes.size() < v.size;
    if (e.type == Type::int96 && raw.size() == 12) {
        if (auto t = int96Text(raw); !t.empty()) return {std::move(t), Typesetter::function};
    }
    if (l.kind == Kind::decimal) {
        if (auto t = decimalText(raw, l.scale); !t.empty()) return {std::move(t), Typesetter::number, true};
    } else if (l.kind == Kind::uuid && raw.size() == 16) {
        const auto h = hexText(raw);
        return {std::format(L"{}-{}-{}-{}-{}", h.substr(0, 8), h.substr(8, 4), h.substr(12, 4), h.substr(16, 4), h.substr(20)),
                Typesetter::string};
    } else if (l.kind == Kind::float16 && raw.size() == 2) {
        return {realText(halfToDouble(static_cast<uint8_t>(raw[0]) | static_cast<unsigned>(static_cast<uint8_t>(raw[1])) << 8),
                         true),
                Typesetter::number, true};
    }
    const bool text = l.kind == Kind::string || l.kind == Kind::enumeration || l.kind == Kind::json ||
                      (l.kind == Kind::none && e.type == Type::byteArray && readable(raw, clipped));
    if (!text) return {blobText(raw, v.size, language), Typesetter::faint};
    if (raw.empty() && !clipped) return {L"''", Typesetter::faint};
    auto shown = clean(raw, textLimit);
    if (clipped && shown.back() != L'…') shown += L'…';
    return {std::move(shown), Typesetter::string};
}
Cell integerCell(const Element& e, int64_t v) {
    const auto& l = e.logical;
    switch (l.kind) {
    case Kind::date: return {dateText(v), Typesetter::function};
    case Kind::timestamp: return {timestampText(v, l), Typesetter::function};
    case Kind::time: return {timeText(v, l), Typesetter::function};
    case Kind::decimal: return {decimalText(v, l.scale), Typesetter::number, true};
    case Kind::integer:
        if (!l.isSigned)
            return {std::to_wstring(e.type == Type::int32 ? static_cast<uint64_t>(static_cast<uint32_t>(v))
                                                           : static_cast<uint64_t>(v)),
                    Typesetter::number, true};
        [[fallthrough]];
    default: return {std::to_wstring(v), Typesetter::number, true};
    }
}

std::wstring unitText(Logical::Unit unit) {
    return unit == Logical::Unit::micros ? L"µs" : unit == Logical::Unit::nanos ? L"ns" : L"ms";
}
std::wstring logicalText(const Logical& l) {
    switch (l.kind) {
    case Kind::string: return L"STRING";
    case Kind::map: return L"MAP";
    case Kind::list: return L"LIST";
    case Kind::enumeration: return L"ENUM";
    case Kind::decimal: return std::format(L"DECIMAL({}, {})", l.precision, l.scale);
    case Kind::date: return L"DATE";
    case Kind::time: return std::format(L"TIME({}{})", unitText(l.unit), l.utc ? L", UTC" : L"");
    case Kind::timestamp: return std::format(L"TIMESTAMP({}{})", unitText(l.unit), l.utc ? L", UTC" : L"");
    case Kind::integer: return std::format(L"{}INT{}", l.isSigned ? L"" : L"U", l.bits > 0 ? std::to_wstring(l.bits) : L"");
    case Kind::unknown: return L"UNKNOWN";
    case Kind::json: return L"JSON";
    case Kind::bson: return L"BSON";
    case Kind::uuid: return L"UUID";
    case Kind::float16: return L"FLOAT16";
    default: return {};
    }
}
std::wstring repetitionText(const Element& e) {
    return e.repetition == parquet::Repetition::repeated ? L"repeated" : L"required";
}
// "INT64 · TIMESTAMP(µs, UTC)"; optional, the usual case, goes unsaid
std::wstring typeText(const Element& e) {
    std::wstring out = e.type == Type::none ? L"group" : ascii(parquet::typeName(e.type));
    if (e.type == Type::fixed) out += std::format(L"({})", e.length);
    if (const auto logical = logicalText(e.logical); !logical.empty()) out += L" · " + logical;
    if (e.repetition != parquet::Repetition::optional) out += L" · " + repetitionText(e);
    return out;
}
std::wstring shortType(const Element& e) {
    if (const auto logical = logicalText(e.logical); !logical.empty() && e.logical.kind != Kind::unknown) {
        const auto cut = logical.find(L'(');
        return cut == std::wstring::npos ? logical : logical.substr(0, cut);
    }
    switch (e.type) {
    case Type::byteArray: return L"BINARY";
    case Type::fixed: return std::format(L"FIXED({})", e.length);
    case Type::none: return L"group";
    default: return ascii(parquet::typeName(e.type));
    }
}

std::wstring summary(const Metadata& meta, const Language& language) {
    return std::format(L"{} · {}", view::counted(meta.fields.size(), L"column", L"columns", language),
                       view::counted(static_cast<uint64_t>(std::max<int64_t>(meta.rows, 0)), L"row", L"rows", language));
}
uint32_t codecsOf(const Metadata& meta) {
    uint32_t bits = 0;
    for (const auto& g : meta.groups)
        for (const auto& c : g.chunks)
            if (c.codec >= 0 && c.codec < 32) bits |= 1u << c.codec;
    return bits;
}
std::wstring codecsText(uint32_t bits) {
    std::wstring out;
    for (int i = 0; i < 32; ++i)
        if (bits & (1u << i)) out += (out.empty() ? L"" : L", ") + ascii(parquet::codecName(i));
    return out;
}
// Value encodings in short form; RLE and BIT_PACKED only describe the levels, so they show when nothing else does.
std::wstring encodingsText(uint32_t bits) {
    struct Entry {
        int number;
        const wchar_t* label;
    };
    constexpr Entry entries[]{{0, L"PLAIN"}, {2, L"DICT"}, {8, L"DICT"}, {5, L"DELTA"}, {6, L"DELTA_LEN"}, {7, L"DELTA_STR"},
                              {9, L"BSS"}};
    std::wstring out;
    const auto add = [&](std::wstring_view label) {
        if (out.find(label) == std::wstring::npos) out += (out.empty() ? L"" : L"+") + std::wstring(label);
    };
    for (const auto& [number, label] : entries)
        if (bits & (1u << number)) add(label);
    for (int i = 10; i < 32; ++i)
        if (bits & (1u << i)) add(std::format(L"#{}", i));
    if (out.empty()) {
        if (bits & (1u << 3)) add(L"RLE");
        if (bits & (1u << 4)) add(L"BITPACK");
    }
    return out;
}

// The dotted name of the element that ends `chain` (schema indices from the top of the tree down). Only the beginning is
// ever shown, so a path that is already long stops growing: a schema that nests 60,000 groups deep costs nothing extra.
std::string dottedPath(const Metadata& meta, const std::vector<size_t>& chain) {
    constexpr size_t maxBytes = 256, maxParts = 128;
    std::string path;
    for (size_t k = 0; k < chain.size() && k < maxParts && path.size() < maxBytes; ++k)
        path += (path.empty() ? "" : ".") + meta.schema[chain[k]].name;
    return path;
}

void schemaSection(const Metadata& meta, const Language& language, std::vector<Line>& out) {
    const bool nested = meta.leaves != meta.fields.size();
    out.push_back(view::heading(std::wstring(language.text(L"Schema")),
                                nested ? view::counted(meta.leaves, L"leaf column", L"leaf columns", language)
                                       : view::counted(meta.leaves, L"column", L"columns", language)));
    for (size_t i = 1; i < meta.schema.size() && i <= schemaLimit; ++i) {
        const auto& e = meta.schema[i];
        out.push_back(view::note(clean(e.name, nameLimit), e.type == Type::none ? Typesetter::plain : Typesetter::property,
                                 static_cast<uint8_t>(std::min<uint32_t>(e.depth + 1, 40)), typeText(e), Typesetter::type));
    }
    if (meta.schema.size() > schemaLimit + 1)
        out.push_back(view::note(std::format(L"… {} {}", meta.schema.size() - 1 - schemaLimit, language.text(L"more columns")),
                                 Typesetter::faint, 1));
    out.push_back(view::gap());
}

bool marked(Sample::State s) noexcept { return s != Sample::State::ok && s != Sample::State::skipped; }
std::wstring markerText(Sample::State s, const Language& language) {
    switch (s) {
    case Sample::State::nested: return std::wstring(language.text(L"(nested)"));
    case Sample::State::codec: return std::wstring(language.text(L"(unsupported codec)"));
    case Sample::State::encoding: return std::wstring(language.text(L"(unsupported encoding)"));
    default: return std::wstring(language.text(L"(unreadable)"));
    }
}

void rowsSection(const Metadata& meta, const Rows& rows, const Language& language, uint32_t grid, std::vector<Line>& out) {
    std::vector<size_t> shown;
    for (size_t f = 0; f < rows.fields.size() && f < meta.fields.size(); ++f)
        if (rows.fields[f].state != Sample::State::skipped) shown.push_back(f);
    if (shown.empty()) {
        if (std::max<int64_t>(meta.rows, 0) != 0) return;
        out.push_back(view::heading(std::wstring(language.text(L"First rows")), L"0 / 0"));
        out.push_back(view::note(std::wstring(language.text(L"No rows")), Typesetter::faint, 1));
        out.push_back(view::gap());
        return;
    }
    const auto total = static_cast<uint64_t>(std::max<int64_t>(meta.rows, 0));
    size_t count = rows.count;
    const bool decoded = std::ranges::any_of(shown, [&](size_t f) { return rows.fields[f].state == Sample::State::ok; });
    if (!decoded && total > 0) count = 1;   // only markers: one row says it all
    out.push_back(view::heading(std::wstring(language.text(L"First rows")),
                                std::format(L"{} / {}", view::grouped(count, language), view::grouped(total, language))));
    if (count == 0) {
        out.push_back(view::note(std::wstring(language.text(L"No rows")), Typesetter::faint, 1));
        out.push_back(view::gap());
        return;
    }
    std::vector<std::vector<Cell>> cells(count);
    std::vector<bool> numeric(shown.size(), true), seen(shown.size(), false);
    for (size_t c = 0; c < shown.size(); ++c) {
        const auto& column = rows.fields[shown[c]];
        const auto& element = meta.schema[meta.fields[shown[c]]];
        for (size_t r = 0; r < count; ++r) {
            Cell cell;
            if (marked(column.state)) cell = {markerText(column.state, language), Typesetter::faint, false, true};
            else if (r < column.values.size()) cell = parquetCell(element, column.values[r], language);
            else cell = {L"", Typesetter::faint};
            if (column.state == Sample::State::ok && r < column.values.size() && column.values[r].kind != Value::Kind::null) {
                seen[c] = true;
                if (!cell.right) numeric[c] = false;
            }
            cells[r].push_back(std::move(cell));
        }
    }
    Line head{.kind = Line::Kind::head, .indent = 1, .grid = grid};
    for (size_t c = 0; c < shown.size(); ++c)
        head.cells.push_back({clean(meta.schema[meta.fields[shown[c]]].name, nameLimit), Typesetter::property,
                              numeric[c] && seen[c]});
    out.push_back(std::move(head));
    bool stripe = false;
    for (auto& r : cells) {
        out.push_back(Line{.kind = Line::Kind::row, .indent = 1, .cells = std::move(r), .grid = grid, .stripe = stripe});
        stripe = !stripe;
    }
    if (total > count)
        out.push_back(view::note(std::format(L"… {} {}", view::grouped(total - count, language), language.text(L"more rows")),
                                 Typesetter::faint, 1));
    if (shown.size() < meta.fields.size())
        out.push_back(view::note(std::format(L"+ {} {}", meta.fields.size() - shown.size(), language.text(L"more columns")),
                                 Typesetter::faint, 1));
    out.push_back(view::gap());
}

void statisticsSection(const Metadata& meta, const Language& language, uint32_t grid, std::vector<Line>& out) {
    if (meta.groups.empty() || meta.leaves == 0) return;
    out.push_back(view::heading(std::wstring(language.text(L"Column statistics")), {}));
    Line head{.kind = Line::Kind::head, .indent = 1, .grid = grid};
    for (const auto* label : {L"column", L"codec", L"encoding", L"size", L"min", L"max", L"nulls"})
        head.cells.push_back({std::wstring(language.text(label)), Typesetter::property,
                              std::wstring_view(label) == L"size" || std::wstring_view(label) == L"nulls"});
    out.push_back(std::move(head));
    bool stripe = false;
    size_t shown = 0;
    std::vector<size_t> chain;      // the element being visited and its ancestors
    for (size_t i = 1; i < meta.schema.size(); ++i) {
        const auto& e = meta.schema[i];
        chain.resize(std::min<size_t>(e.depth, chain.size()));
        chain.push_back(i);
        if (e.leaf < 0) continue;
        if (++shown > statsLimit) break;
        const auto s = parquet::summarize(meta, e);
        Line row{.kind = Line::Kind::row, .indent = 1, .grid = grid, .stripe = stripe};
        stripe = !stripe;
        row.cells.push_back({clean(dottedPath(meta, chain), 60), Typesetter::plain});
        row.cells.push_back({codecsText(s.codecs), Typesetter::type});
        row.cells.push_back({encodingsText(s.encodings), Typesetter::faint});
        row.cells.push_back({sizeText(static_cast<uint64_t>(std::max<int64_t>(s.compressed, 0)), language),
                             Typesetter::number, true});
        row.cells.push_back(s.min ? parquetCell(e, *s.min, language) : Cell{});
        row.cells.push_back(s.max ? parquetCell(e, *s.max, language) : Cell{});
        row.cells.push_back(s.nulls >= 0 ? Cell{view::grouped(static_cast<uint64_t>(s.nulls), language), Typesetter::number, true}
                                         : Cell{L"–", Typesetter::faint, true});
        out.push_back(std::move(row));
    }
    if (meta.leaves > statsLimit)
        out.push_back(view::note(std::format(L"… {} {}", meta.leaves - statsLimit, language.text(L"more columns")),
                                 Typesetter::faint, 1));
    out.push_back(view::gap());
}

void groupsSection(const Metadata& meta, const Language& language, uint32_t grid, std::vector<Line>& out) {
    if (meta.groups.empty()) return;
    out.push_back(view::heading(std::wstring(language.text(L"Row groups")), view::grouped(meta.groupCount, language)));
    Line head{.kind = Line::Kind::head, .indent = 1, .grid = grid};
    for (const auto* label : {L"#", L"rows", L"uncompressed", L"compressed"})
        head.cells.push_back({std::wstring(language.text(label)), Typesetter::property, true});
    out.push_back(std::move(head));
    bool stripe = false;
    for (size_t i = 0; i < meta.groups.size() && i < groupLimit; ++i) {
        const auto& g = meta.groups[i];
        Line row{.kind = Line::Kind::row, .indent = 1, .grid = grid, .stripe = stripe};
        stripe = !stripe;
        const auto size = [&](int64_t n) {
            return n > 0 ? Cell{sizeText(static_cast<uint64_t>(n), language), Typesetter::number, true}
                         : Cell{L"–", Typesetter::faint, true};
        };
        row.cells.push_back({std::to_wstring(i), Typesetter::faint, true});
        row.cells.push_back({view::grouped(static_cast<uint64_t>(std::max<int64_t>(g.rows, 0)), language), Typesetter::number, true});
        row.cells.push_back(size(g.bytes));
        int64_t compressed = g.compressed;
        if (compressed <= 0)
            for (const auto& c : g.chunks) compressed += std::max<int64_t>(c.compressed, 0);
        row.cells.push_back(size(compressed));
        out.push_back(std::move(row));
    }
    if (meta.groupCount > groupLimit)
        out.push_back(view::note(std::format(L"… {} {}", meta.groupCount - groupLimit, language.text(L"more items")),
                                 Typesetter::faint, 1));
    out.push_back(view::gap());
}

void metadataSection(const Metadata& meta, const Language& language, size_t chars, std::vector<Line>& out) {
    if (meta.keyValues.empty()) return;
    out.push_back(view::heading(std::wstring(language.text(L"Metadata")), view::grouped(meta.keyValues.size(), language)));
    size_t shown = 0;
    for (const auto& [key, value] : meta.keyValues) {
        if (shown++ == entryLimit) {
            out.push_back(view::note(std::format(L"… {} {}", meta.keyValues.size() - entryLimit, language.text(L"more items")),
                                     Typesetter::faint, 1));
            break;
        }
        if (key.starts_with("ARROW:") || !readable(value, true)) {
            out.push_back(view::note(clean(key, 48), Typesetter::property, 1, std::wstring(language.text(L"(binary data)")),
                                     Typesetter::faint));
            continue;
        }
        out.push_back(view::note(clean(key, 48), Typesetter::property, 1));
        view::paragraph(out, clean(value, 600), chars, Typesetter::string, 2, entryLines);
    }
    out.push_back(view::gap());
}
}

view::Cell parquetCell(const Element& element, const Value& v, const Language& language) {
    using K = Value::Kind;
    switch (v.kind) {
    case K::boolean: return {v.integer ? L"true" : L"false", Typesetter::keyword};
    case K::integer: return integerCell(element, v.integer);
    case K::real: return {realText(v.real, v.single), Typesetter::number, true};
    case K::bytes: return bytesCell(element, v, language);
    default: return {L"NULL", Typesetter::faint, false, true};
    }
}

view::Report parquetReport(const Metadata& meta, const Rows* rows, const Language& language, size_t chars, bool body) {
    view::Report r;
    r.glyph = view::Glyph::columns;
    r.title = language.text(L"Parquet file");
    r.brief = L"Parquet";
    r.subtitle = summary(meta, language);
    r.empty = language.text(L"No columns");
    r.more = language.text(L"more lines");
    for (size_t i = 0; i < meta.fields.size() && i < 5; ++i) {
        const auto& e = meta.schema[meta.fields[i]];
        r.glance.emplace_back(clean(e.name, nameLimit), shortType(e));
    }
    if (meta.fields.size() > 5)
        r.glanceMore = std::format(L"+ {} {}", meta.fields.size() - 5, language.text(L"more columns"));

    r.chips.push_back({sizeText(meta.fileSize, language)});
    r.chips.push_back({view::counted(static_cast<uint64_t>(std::max<int64_t>(meta.rows, 0)), L"row", L"rows", language)});
    r.chips.push_back({view::counted(meta.fields.size(), L"column", L"columns", language)});
    r.chips.push_back({view::counted(meta.groupCount, L"row group", L"row groups", language)});
    if (const auto codecs = codecsText(codecsOf(meta)); !codecs.empty()) r.chips.push_back({codecs});
    if (meta.truncated || (rows && rows->partial)) r.chips.push_back({std::wstring(language.text(L"partial")), true});
    if (!body) return r;

    auto& lines = r.lines;
    if (!meta.createdBy.empty())
        lines.push_back(view::note(std::format(L"{}{}: {}", language.text(L"Written by"), language.french() ? L" " : L"",
                                               clean(meta.createdBy, 100)),
                                   Typesetter::faint));
    if (meta.truncated || (rows && rows->partial))
        view::paragraph(lines, language.text(L"Partial result: damaged pages or a read limit"), chars, Typesetter::removed);
    if (!lines.empty()) lines.push_back(view::gap());

    if (meta.fields.empty()) {
        lines.push_back(view::note(std::wstring(language.text(L"No columns")), Typesetter::faint));
        return r;
    }
    uint32_t grid = 0;
    schemaSection(meta, language, lines);
    if (rows) rowsSection(meta, *rows, language, grid++, lines);
    statisticsSection(meta, language, grid++, lines);
    groupsSection(meta, language, grid++, lines);
    metadataSection(meta, language, chars, lines);
    while (!lines.empty() && lines.back().kind == Line::Kind::gap) lines.pop_back();
    return r;
}

Properties parquetProperties(const Metadata& meta, const Language& language) {
    Properties p;
    p.comment = std::format(L"{} — {}", language.text(L"Parquet file"), summary(meta, language));
    p.bytes = meta.fileSize;
    p.columns = meta.fields.size();
    p.lines = static_cast<size_t>(std::clamp<int64_t>(meta.rows, 0, static_cast<int64_t>(SIZE_MAX >> 1)));
    const auto add = [&](std::wstring_view label, std::wstring value) {
        p.details.emplace_back(std::wstring(language.text(label)), std::move(value));
    };
    add(L"Row groups", view::grouped(meta.groupCount, language));
    if (meta.leaves != meta.fields.size()) add(L"Leaf columns", std::to_wstring(meta.leaves));
    if (const auto codecs = codecsText(codecsOf(meta)); !codecs.empty()) add(L"Codecs", codecs);
    int64_t packed = 0, plain = 0;
    for (const auto& g : meta.groups)
        for (const auto& c : g.chunks) {
            packed += std::max<int64_t>(c.compressed, 0);
            plain += std::max<int64_t>(c.uncompressed, 0);
        }
    if (packed > 0) add(L"Compressed size", sizeText(static_cast<uint64_t>(packed), language));
    if (plain > 0) add(L"Uncompressed size", sizeText(static_cast<uint64_t>(plain), language));
    if (!meta.createdBy.empty()) add(L"Written by", clean(meta.createdBy, 120));
    add(L"Format version", std::to_wstring(meta.version));
    return p;
}
}
