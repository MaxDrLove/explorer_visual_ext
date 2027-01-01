#pragma once
#include "harness.h"
#include "t_data_fixtures.h"
#include "data_present.h"
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <format>
#include <functional>
#include <optional>
#include <thread>
#include <utility>

// Support for the data tests: a small SQLite *writer* (valid databases of any page size, B-tree depth, text
// encoding and overflow layout, which the tests then corrupt on purpose), streams that do not fit in memory or
// answer slowly, the inflated real-world fixtures of t_data_fixtures.h, and EQ(), a CHECK that prints both values.
namespace tests::sq {
namespace dsq = eve::data::sqlite;
namespace dpq = eve::data::parquet;
namespace dv = eve::data::view;

// ---- EQ --------------------------------------------------------------------------------------------------------
template<class T> std::string show(const T& v) {
    if constexpr (std::is_same_v<T, std::wstring> || std::is_same_v<T, std::wstring_view>) return "L\"" + narrow(v) + "\"";
    else if constexpr (std::is_convertible_v<T, const wchar_t*> && !std::is_convertible_v<T, std::string_view>)
        return "L\"" + narrow(std::wstring_view(v)) + "\"";
    else if constexpr (std::is_convertible_v<T, std::string_view>) return "\"" + std::string(std::string_view(v)) + "\"";
    else if constexpr (std::is_same_v<T, bool>) return v ? "true" : "false";
    else if constexpr (std::is_same_v<T, wchar_t> || std::is_same_v<T, char>) return std::format("U+{:04X}", static_cast<unsigned>(static_cast<std::make_unsigned_t<T>>(v)));
    else if constexpr (std::is_same_v<T, std::byte>) return std::format("{:#04x}", std::to_integer<unsigned>(v));
    else if constexpr (requires { v.first; v.second; }) return "(" + show(v.first) + ", " + show(v.second) + ")";
    else if constexpr (std::is_enum_v<T>) return std::to_string(static_cast<long long>(v));
    else if constexpr (requires { std::begin(v); std::end(v); }) {
        std::string out = "[";
        for (const auto& e : v) out += (out.size() > 1 ? ", " : "") + show(e);
        return out + "]";
    } else return std::format("{}", v);
}
template<class T> inline constexpr bool plainInteger = std::is_integral_v<T> && !std::is_same_v<T, bool> &&
    !std::is_same_v<T, char> && !std::is_same_v<T, wchar_t> && !std::is_same_v<T, char8_t> &&
    !std::is_same_v<T, char16_t> && !std::is_same_v<T, char32_t>;
template<class A, class E> void expectEqual(const A& a, const E& e, const char* file, int line, const char* what) {
    bool same;
    if constexpr (plainInteger<A> && plainInteger<E>) same = std::cmp_equal(a, e);
    else same = a == e;
    if (!same) throw std::runtime_error(std::format("{}:{}: {} is {}, expected {}", file, line, what, show(a), show(e)));
}
#define EQ(actual, expected) ::tests::sq::expectEqual((actual), (expected), __FILE__, __LINE__, #actual)

// ---- Fixtures --------------------------------------------------------------------------------------------------
inline Buffer blob(const fixtures::Blob& f) {
    const std::string_view hex(f.zhex);
    Buffer packed(hex.size() / 2);
    for (size_t i = 0; i < packed.size(); ++i) {
        unsigned v = 0;
        CHECK(std::from_chars(hex.data() + 2 * i, hex.data() + 2 * i + 2, v, 16).ec == std::errc{});
        packed[i] = static_cast<std::byte>(v);
    }
    Buffer out(f.size);
    mz_ulong n = static_cast<mz_ulong>(f.size);
    CHECK(mz_uncompress(reinterpret_cast<unsigned char*>(out.data()), &n,
                        reinterpret_cast<const unsigned char*>(packed.data()), static_cast<mz_ulong>(packed.size())) == MZ_OK);
    CHECK(n == f.size);
    return out;
}
inline const Language& english() {
    static const Language language = take(Language::parse("en"));
    return language;
}
inline const Language& french() {
    static const Language language = take(Language::parse("fr"));
    return language;
}
inline std::shared_ptr<IByteStream> memory(const Buffer& data) { return take(IByteStream::fromMemory(data)); }

inline Document openStream(std::string ext, std::shared_ptr<IByteStream> stream, const char* language = "en") {
    auto doc = take(HandlerRegistry{}.open(std::move(ext), std::move(stream)));
    doc.language = take(Language::parse(language));
    return doc;
}
// The refusal message of HandlerRegistry::open, or empty when the bytes were accepted.
inline std::string refusal(std::string ext, const Buffer& data) {
    auto opened = HandlerRegistry{}.open(std::move(ext), take(IByteStream::fromMemory(data)));
    return opened ? std::string{} : opened.error().message;
}
inline std::wstring detail(const Properties& p, std::wstring_view label) {
    for (const auto& [name, value] : p.details)
        if (name == label) return value;
    return L"<missing " + std::wstring(label) + L">";
}
inline bool hasDetail(const Properties& p, std::wstring_view label) {
    return std::ranges::any_of(p.details, [&](const auto& d) { return d.first == label; });
}
inline bool sameBits(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height &&
           std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}
inline bool hasPixel(const Bitmap& image, std::array<BYTE, 4> bgra, int tolerance = 0) {
    for (size_t i = 0; i < size_t(image.width) * image.height; ++i) {
        bool close = true;
        for (size_t k = 0; k < 4; ++k) close &= std::abs(int(image.bits[4 * i + k]) - int(bgra[k])) <= tolerance;
        if (close) return true;
    }
    return false;
}
inline std::string pattern(size_t n, unsigned seed = 1) {
    std::string s(n, '\0');
    for (size_t i = 0; i < n; ++i) s[i] = static_cast<char>((i * 31 * seed + 7 + i / 251) & 0xff);
    return s;
}

// ---- Values and records ----------------------------------------------------------------------------------------
struct Val {
    enum class Kind : uint8_t { null, integer, real, text, blob };
    Kind kind{Kind::null};
    bool raw{};             // bytes are stored as given, whatever the database's text encoding
    int64_t integer{};
    double real{};
    std::string bytes;
};
inline Val N() { return {}; }
inline Val I(int64_t v) { Val x; x.kind = Val::Kind::integer; x.integer = v; return x; }
inline Val R(double v) { Val x; x.kind = Val::Kind::real; x.real = v; return x; }
inline Val T(std::string s) { Val x; x.kind = Val::Kind::text; x.bytes = std::move(s); return x; }
inline Val B(std::string s) { Val x; x.kind = Val::Kind::blob; x.bytes = std::move(s); return x; }
inline Val Raw(std::string s) { Val x = T(std::move(s)); x.raw = true; return x; }
using Row = std::vector<Val>;
using Rows = std::vector<std::pair<int64_t, Row>>;

constexpr std::byte by(uint64_t v) noexcept { return static_cast<std::byte>(v & 0xff); }
inline void beTo(Buffer& out, uint64_t v, size_t n) {
    for (size_t i = n; i-- > 0;) out.push_back(by(v >> (8 * i)));
}
inline void varintTo(Buffer& out, uint64_t v) {
    std::array<std::byte, 9> t{};
    if (v >> 56) {      // nine bytes: eight groups of seven bits, then a full byte
        t[8] = by(v);
        v >>= 8;
        for (int i = 7; i >= 0; --i) {
            t[static_cast<size_t>(i)] = by((v & 0x7f) | 0x80);
            v >>= 7;
        }
        out.insert(out.end(), t.begin(), t.end());
        return;
    }
    size_t n = 0;
    do {
        t[n++] = by(v & 0x7f);
        v >>= 7;
    } while (v);
    for (size_t i = n; i-- > 0;) out.push_back(i ? t[i] | std::byte{0x80} : t[i]);
}
inline size_t varintLength(uint64_t v) {
    Buffer t;
    varintTo(t, v);
    return t.size();
}
inline Buffer encodeText(const std::string& utf8, uint32_t encoding) {
    if (encoding == 1) return buffer(utf8);
    Buffer out;
    for (const wchar_t c : widen(utf8)) {
        const auto hi = by(static_cast<uint64_t>(c) >> 8), lo = by(static_cast<uint64_t>(c));
        if (encoding == 2) out.insert(out.end(), {lo, hi});
        else out.insert(out.end(), {hi, lo});
    }
    return out;
}
// A record: header size, serial types, then the values (SQLite file format, section 2.1).
inline Buffer record(const Row& row, uint32_t encoding = 1) {
    Buffer types, body;
    for (const auto& v : row) {
        switch (v.kind) {
        case Val::Kind::null: varintTo(types, 0); break;
        case Val::Kind::integer: {
            const auto x = v.integer;
            if (x == 0 || x == 1) {
                varintTo(types, 8 + static_cast<uint64_t>(x));
                break;
            }
            const size_t size = x >= -128 && x <= 127 ? 1 : x >= -32768 && x <= 32767 ? 2
                : x >= -8388608 && x <= 8388607 ? 3 : x >= INT32_MIN && x <= INT32_MAX ? 4
                : x >= -(int64_t{1} << 47) && x < (int64_t{1} << 47) ? 6 : 8;
            varintTo(types, size == 6 ? 5 : size == 8 ? 6 : size);
            beTo(body, static_cast<uint64_t>(x), size);
            break;
        }
        case Val::Kind::real:
            varintTo(types, 7);
            beTo(body, std::bit_cast<uint64_t>(v.real), 8);
            break;
        case Val::Kind::text: {
            const auto text = v.raw ? buffer(v.bytes) : encodeText(v.bytes, encoding);
            varintTo(types, 13 + 2 * text.size());
            body.insert(body.end(), text.begin(), text.end());
            break;
        }
        case Val::Kind::blob:
            varintTo(types, 12 + 2 * v.bytes.size());
            body.insert(body.end(), bytes(v.bytes).begin(), bytes(v.bytes).end());
            break;
        }
    }
    size_t header = types.size() + 1;
    while (varintLength(header) + types.size() != header) header = varintLength(header) + types.size();
    Buffer out;
    varintTo(out, header);
    out.insert(out.end(), types.begin(), types.end());
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

// ---- The writer ------------------------------------------------------------------------------------------------
class Db {
public:
    struct Meta {
        uint32_t userVersion = 0, applicationId = 0, freePages = 0, version = 3045001, changeCounter = 2;
        bool wal = false;
    };
    int depth = 0;      // levels of the tree that table() or index() built last

    explicit Db(uint32_t pageSize = 4096, uint32_t encoding = 1, uint32_t reserved = 0)
        : pageSize_(pageSize), encoding_(encoding), reserved_(reserved) {
        pages_.emplace_back(pageSize_);
    }
    [[nodiscard]] uint32_t pageSize() const noexcept { return pageSize_; }
    [[nodiscard]] uint32_t usable() const noexcept { return pageSize_ - reserved_; }
    [[nodiscard]] uint32_t encoding() const noexcept { return encoding_; }
    [[nodiscard]] uint32_t pageCount() const noexcept { return static_cast<uint32_t>(pages_.size()); }
    Buffer& page(uint32_t no) { return pages_.at(no - 1); }
    uint32_t alloc() {
        pages_.emplace_back(pageSize_);
        return pageCount();
    }

    // One b-tree page holding `cells` (already in key order); `first` leaves room for the 100-byte file header.
    [[nodiscard]] Buffer layout(uint8_t type, const std::vector<Buffer>& cells, uint32_t right = 0, bool first = false) const {
        Buffer p(pageSize_);
        const size_t base = first ? 100 : 0;
        const bool interior = type == 0x05 || type == 0x02;
        size_t end = usable(), pointer = base + (interior ? 12 : 8);
        for (const auto& c : cells) {
            CHECK(pointer + 2 + c.size() <= end);
            end -= c.size();
            std::memcpy(p.data() + end, c.data(), c.size());
            putBE(p, pointer, end, 2);
            pointer += 2;
        }
        p[base] = by(type);
        putBE(p, base + 3, cells.size(), 2);
        putBE(p, base + 5, end == 65536 ? 0 : end, 2);
        if (interior) putBE(p, base + 8, right, 4);
        return p;
    }
    // Cells without overflow, for generators that build single pages.
    [[nodiscard]] static Buffer leafCell(int64_t rowid, const Buffer& payload) {
        Buffer c;
        varintTo(c, payload.size());
        varintTo(c, static_cast<uint64_t>(rowid));
        c.insert(c.end(), payload.begin(), payload.end());
        return c;
    }
    [[nodiscard]] static Buffer interiorCell(uint32_t child, int64_t rowid) {
        Buffer c;
        beTo(c, child, 4);
        varintTo(c, static_cast<uint64_t>(rowid));
        return c;
    }

    // A rowid table (table b-tree); returns the root page, which is `root` when that is given.
    uint32_t table(const Rows& rows, uint32_t root = 0) {
        struct Pending {
            std::vector<Buffer> cells;
            uint32_t right = 0;
            int64_t key = 0;
            uint8_t type = 0x0d;
        };
        const size_t room = usable() - (root == 1 ? 100 : 0);
        std::vector<Pending> level;
        Pending current;
        size_t used = 8;
        for (const auto& [rowid, row] : rows) {
            auto cell = tableCell(rowid, row);
            if (!current.cells.empty() && used + cell.size() + 2 > room) {
                level.push_back(std::move(current));
                current = {};
                used = 8;
            }
            used += cell.size() + 2;
            current.cells.push_back(std::move(cell));
            current.key = rowid;
        }
        level.push_back(std::move(current));    // an empty table is one empty leaf
        depth = 1;
        while (level.size() > 1) {
            std::vector<uint32_t> pages;
            std::vector<int64_t> keys;
            for (const auto& p : level) {
                const auto no = alloc();
                write(no, p.type, p.cells, p.right);
                pages.push_back(no);
                keys.push_back(p.key);
            }
            std::vector<Pending> up;
            size_t at = 0;
            for (const auto size : split(pages.size(), (room - 12) / 15 + 1)) {
                Pending p;
                p.type = 0x05;
                for (size_t t = 0; t + 1 < size; ++t) p.cells.push_back(interiorCell(pages[at + t], keys[at + t]));
                p.right = pages[at + size - 1];
                p.key = keys[at + size - 1];
                up.push_back(std::move(p));
                at += size;
            }
            level = std::move(up);
            ++depth;
        }
        const auto no = root ? root : alloc();
        write(no, level[0].type, level[0].cells, level[0].right);
        return no;
    }
    // An index b-tree (also the storage of a WITHOUT ROWID table): `keys` must already be sorted.
    uint32_t index(const std::vector<Row>& keys, uint32_t root = 0) {
        struct Pending {
            std::vector<Buffer> cells;
            uint32_t right = 0;
            uint8_t type = 0x0a;
        };
        std::vector<Buffer> bodies;
        size_t widest = 0;
        for (const auto& k : keys) {
            bodies.push_back(indexBody(k));
            widest = std::max(widest, bodies.back().size());
        }
        const size_t room = usable() - (root == 1 ? 100 : 0);
        const size_t leafCap = (room - 8) / (widest + 2), interiorCap = (room - 12) / (widest + 4 + 2);
        CHECK(leafCap >= 2 && interiorCap >= 2);
        std::vector<Pending> level;
        std::vector<Buffer> separators;     // separators[i] sits between level[i] and level[i + 1]
        const size_t n = bodies.size();
        if (n <= leafCap) {
            Pending only;
            only.cells = bodies;
            level.push_back(std::move(only));
        } else {
            const size_t leaves = (n + leafCap + 1) / (leafCap + 1), total = n - (leaves - 1);
            size_t at = 0;
            for (size_t i = 0; i < leaves; ++i) {
                const size_t count = total / leaves + (i < total % leaves ? 1 : 0);
                Pending leaf;
                leaf.cells.assign(bodies.begin() + static_cast<ptrdiff_t>(at), bodies.begin() + static_cast<ptrdiff_t>(at + count));
                level.push_back(std::move(leaf));
                at += count;
                if (i + 1 < leaves) separators.push_back(bodies[at++]);
            }
        }
        depth = 1;
        while (level.size() > 1) {
            std::vector<uint32_t> pages;
            for (const auto& p : level) {
                const auto no = alloc();
                write(no, p.type, p.cells, p.right);
                pages.push_back(no);
            }
            std::vector<Pending> up;
            std::vector<Buffer> upSeparators;
            size_t at = 0;
            for (const auto size : split(pages.size(), interiorCap + 1)) {
                Pending p;
                p.type = 0x02;
                for (size_t t = 0; t + 1 < size; ++t) {
                    Buffer c;
                    beTo(c, pages[at + t], 4);
                    c.insert(c.end(), separators[at + t].begin(), separators[at + t].end());
                    p.cells.push_back(std::move(c));
                }
                p.right = pages[at + size - 1];
                if (at + size < pages.size()) upSeparators.push_back(separators[at + size - 1]);
                up.push_back(std::move(p));
                at += size;
            }
            level = std::move(up);
            separators = std::move(upSeparators);
            ++depth;
        }
        const auto no = root ? root : alloc();
        write(no, level[0].type, level[0].cells, level[0].right);
        return no;
    }

    // Schema entries (sqlite_master rows, in the order added).
    void addTable(const std::string& name, const std::string& sql, const Rows& rows = {}) {
        entries_.push_back({"table", name, name, table(rows), sql});
    }
    void addWithoutRowid(const std::string& name, const std::string& sql, const std::vector<Row>& sortedRows) {
        entries_.push_back({"table", name, name, index(sortedRows), sql});
    }
    void addIndex(const std::string& name, const std::string& on, const std::string& sql, const std::vector<Row>& sortedKeys) {
        entries_.push_back({"index", name, on, index(sortedKeys), sql});
    }
    void addAutoIndex(const std::string& name, const std::string& on, const std::vector<Row>& sortedKeys) {
        entries_.push_back({"index", name, on, index(sortedKeys), std::nullopt});
    }
    void addView(const std::string& name, const std::string& sql) { entries_.push_back({"view", name, name, 0, sql}); }
    void addTrigger(const std::string& name, const std::string& on, const std::string& sql) {
        entries_.push_back({"trigger", name, on, 0, sql});
    }
    void addVirtual(const std::string& name, const std::string& sql) { entries_.push_back({"table", name, name, 0, sql}); }
    void addEntry(const std::string& type, const std::string& name, const std::string& on, uint32_t root,
                  std::optional<std::string> sql) {
        entries_.push_back({type, name, on, root, std::move(sql)});
    }

    // Writes the schema into page 1 and the 100-byte header; returns the whole file.
    [[nodiscard]] Buffer finish(const Meta& meta = {}) {
        uint32_t trunk = 0;
        if (meta.freePages) {
            trunk = alloc();
            std::vector<uint32_t> leaves;
            for (uint32_t i = 1; i < meta.freePages; ++i) leaves.push_back(alloc());
            auto& t = page(trunk);
            putBE(t, 0, 0, 4);
            putBE(t, 4, leaves.size(), 4);
            for (size_t i = 0; i < leaves.size(); ++i) putBE(t, 8 + 4 * i, leaves[i], 4);
        }
        Rows rows;
        int64_t id = 1;
        for (const auto& e : entries_)
            rows.push_back({id++, {T(e.type), T(e.name), T(e.table), I(e.root), e.sql ? T(*e.sql) : N()}});
        table(rows, 1);
        auto& h = page(1);
        std::memcpy(h.data(), "SQLite format 3", 16);
        putBE(h, 16, pageSize_ == 65536 ? 1 : pageSize_, 2);
        h[18] = h[19] = by(meta.wal ? 2 : 1);
        h[20] = by(reserved_);
        h[21] = by(64);
        h[22] = h[23] = by(32);
        putBE(h, 24, meta.changeCounter, 4);
        putBE(h, 28, pages_.size(), 4);
        putBE(h, 32, trunk, 4);
        putBE(h, 36, meta.freePages, 4);
        putBE(h, 40, entries_.size(), 4);
        putBE(h, 44, 4, 4);
        putBE(h, 56, encoding_, 4);
        putBE(h, 60, meta.userVersion, 4);
        putBE(h, 68, meta.applicationId, 4);
        putBE(h, 92, meta.changeCounter, 4);
        putBE(h, 96, meta.version, 4);
        Buffer out;
        for (const auto& p : pages_) out.insert(out.end(), p.begin(), p.end());
        return out;
    }

private:
    struct Entry {
        std::string type, name, table;
        uint32_t root;
        std::optional<std::string> sql;
    };
    uint32_t pageSize_, encoding_, reserved_;
    std::vector<Buffer> pages_;
    std::vector<Entry> entries_;

    void write(uint32_t no, uint8_t type, const std::vector<Buffer>& cells, uint32_t right) {
        page(no) = layout(type, cells, right, no == 1);
    }
    [[nodiscard]] static std::vector<size_t> split(size_t n, size_t largest) {
        const size_t groups = (n + largest - 1) / largest;
        std::vector<size_t> sizes(groups, n / groups);
        for (size_t i = 0; i < n % groups; ++i) ++sizes[i];
        return sizes;
    }
    // The part of a payload kept in the cell, with the overflow chain for the rest (file format, section 1.6).
    struct Spill {
        Buffer local;
        uint32_t overflow = 0;
    };
    Spill spill(const Buffer& payload, bool isIndex) {
        const size_t u = usable(), p = payload.size();
        const size_t x = isIndex ? (u - 12) * 64 / 255 - 23 : u - 35, m = (u - 12) * 32 / 255 - 23;
        if (p <= x) return {payload, 0};
        const size_t k = m + (p - m) % (u - 4), local = k <= x ? k : m;
        Spill s{Buffer(payload.begin(), payload.begin() + static_cast<ptrdiff_t>(local)), 0};
        uint32_t previous = 0;
        for (size_t at = local; at < p;) {
            const auto no = alloc();
            if (previous) putBE(page(previous), 0, no, 4);
            else s.overflow = no;
            const size_t n = std::min(u - 4, p - at);
            std::memcpy(page(no).data() + 4, payload.data() + at, n);
            at += n;
            previous = no;
        }
        return s;
    }
    Buffer tableCell(int64_t rowid, const Row& row) {
        const auto payload = record(row, encoding_);
        const auto s = spill(payload, false);
        Buffer c;
        varintTo(c, payload.size());
        varintTo(c, static_cast<uint64_t>(rowid));
        c.insert(c.end(), s.local.begin(), s.local.end());
        if (s.overflow) beTo(c, s.overflow, 4);
        return c;
    }
    Buffer indexBody(const Row& row) {
        const auto payload = record(row, encoding_);
        const auto s = spill(payload, true);
        Buffer c;
        varintTo(c, payload.size());
        c.insert(c.end(), s.local.begin(), s.local.end());
        if (s.overflow) beTo(c, s.overflow, 4);
        return c;
    }
};

// A database with one rowid table `t(id INTEGER PRIMARY KEY, v)` of `count` rows (v = "row N" text).
inline Buffer numbered(uint32_t pageSize, size_t count, uint32_t encoding = 1) {
    Db db(pageSize, encoding);
    Rows rows;
    for (size_t i = 1; i <= count; ++i) rows.push_back({static_cast<int64_t>(i), {N(), T("row " + std::to_string(i)), I(static_cast<int64_t>(i) * 3)}});
    db.addTable("t", "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT, n INTEGER)", rows);
    return db.finish();
}

// Patches a finished file: child pointer `index` of the interior table page `no` (index == cell count: the right-most).
inline void setChild(Buffer& file, uint32_t pageSize, uint32_t no, size_t index, uint32_t child) {
    const size_t base = size_t(no - 1) * pageSize + (no == 1 ? 100 : 0);
    const size_t cells = (std::to_integer<size_t>(file.at(base + 3)) << 8) | std::to_integer<size_t>(file.at(base + 4));
    if (index >= cells) {
        putBE(file, base + 8, child, 4);
        return;
    }
    const size_t pointer = base + 12 + 2 * index;
    const size_t offset = (std::to_integer<size_t>(file.at(pointer)) << 8) | std::to_integer<size_t>(file.at(pointer + 1));
    putBE(file, size_t(no - 1) * pageSize + offset, child, 4);
}

// ---- Streams ---------------------------------------------------------------------------------------------------
// Memory that counts its reads and can be slow, like a network share.
struct SlowStream final : IByteStream {
    Buffer data;
    std::chrono::milliseconds delay{0};
    mutable size_t reads = 0;
    mutable uint64_t requested = 0;
    explicit SlowStream(Buffer d, std::chrono::milliseconds wait = {}) : data(std::move(d)), delay(wait) {}
    uint64_t size() const override { return data.size(); }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        ++reads;
        if (delay.count()) std::this_thread::sleep_for(delay);
        if (offset > data.size()) return Buffer{};
        length = static_cast<size_t>(std::min<uint64_t>(length, data.size() - offset));
        requested += length;
        return Buffer(data.begin() + static_cast<ptrdiff_t>(offset), data.begin() + static_cast<ptrdiff_t>(offset + length));
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};
// A file that exists only as a function from page number (1-based) to bytes: gigabytes that cost nothing.
struct PagedStream final : IByteStream {
    uint32_t pageSize{};
    uint64_t pages{};
    std::function<Buffer(uint32_t)> page;
    mutable size_t reads = 0;
    PagedStream(uint32_t size, uint64_t count, std::function<Buffer(uint32_t)> generator)
        : pageSize(size), pages(count), page(std::move(generator)) {}
    uint64_t size() const override { return pages * pageSize; }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        ++reads;
        Buffer out;
        const uint64_t end = std::min<uint64_t>(offset + length, size());
        for (uint64_t at = offset; at < end;) {
            auto content = page(static_cast<uint32_t>(at / pageSize + 1));
            content.resize(pageSize);
            const size_t from = static_cast<size_t>(at % pageSize), n = static_cast<size_t>(std::min<uint64_t>(pageSize - from, end - at));
            out.insert(out.end(), content.begin() + static_cast<ptrdiff_t>(from), content.begin() + static_cast<ptrdiff_t>(from + n));
            at += n;
        }
        return out;
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};

// A database whose table `big` has `fanout * fanout` leaf pages of `perLeaf` rows each (three b-tree levels), generated on
// demand. With fanout 200 it is 40,000 leaves: twice the reader's page budget, and over 160 MB that is never allocated.
inline std::shared_ptr<PagedStream> hugeTable(uint32_t fanout, size_t perLeaf = 3, uint32_t pageSize = 4096) {
    const uint64_t total = 2 + fanout + uint64_t(fanout) * fanout;
    Db schema(pageSize);
    schema.addEntry("table", "big", "big", 2, "CREATE TABLE big(id INTEGER PRIMARY KEY)");
    auto first = schema.finish();
    first.resize(pageSize);
    putBE(first, 28, total, 4);
    const auto generator = [=, head = std::move(first)](uint32_t no) -> Buffer {
        const Db scratch(pageSize);
        if (no == 1) return head;
        if (no == 2 || no <= 2 + fanout) {      // the root and its children: interior pages
            const uint32_t index = no == 2 ? 0 : no - 2;        // 0: the root; 1..fanout: the middle pages
            std::vector<Buffer> cells;
            for (uint32_t j = 0; j + 1 < fanout; ++j) {
                const uint64_t child = index == 0 ? 3 + j : 3 + fanout + uint64_t(index - 1) * fanout + j;
                const uint64_t leaves = index == 0 ? uint64_t(j + 1) * fanout : uint64_t(index - 1) * fanout + j + 1;
                cells.push_back(Db::interiorCell(static_cast<uint32_t>(child), static_cast<int64_t>(leaves * perLeaf)));
            }
            const uint64_t right = index == 0 ? 2 + fanout : 3 + fanout + uint64_t(index - 1) * fanout + fanout - 1;
            return scratch.layout(0x05, cells, static_cast<uint32_t>(right), false);
        }
        const uint64_t leaf = no - 3 - fanout;
        std::vector<Buffer> cells;
        for (size_t r = 0; r < perLeaf; ++r) {
            const auto id = static_cast<int64_t>(leaf * perLeaf + r + 1);
            cells.push_back(Db::leafCell(id, record({N()})));
        }
        return scratch.layout(0x0d, cells, 0, false);
    };
    return std::make_shared<PagedStream>(pageSize, total, generator);
}

// ---- Reading and describing ------------------------------------------------------------------------------------
// Budgets for tests that read everything: a debug build on a busy machine must not trip the 300 ms default.
inline dsq::Options patient() {
    dsq::Options options;
    options.time = std::chrono::seconds(60);
    options.firstRows = 100;
    return options;
}
// The production limits with only the clock relaxed; tests of the time budget pass their own options.
inline dsq::Options steady() {
    dsq::Options options;
    options.time = std::chrono::seconds(60);
    return options;
}
inline dsq::Database readStream(const IByteStream& stream, const dsq::Options& options = steady()) {
    return take(dsq::read(stream, options));
}
inline dsq::Database readDb(const Buffer& file, const dsq::Options& options = steady()) {
    const auto stream = memory(file);
    return readStream(*stream, options);
}
// Every row of one table (no sampling limit), through the Reader.
inline std::vector<dsq::Row> allRows(const IByteStream& stream, std::wstring_view name, const dsq::Decode& decode = {},
                                     const dsq::Options& options = patient()) {
    dsq::Reader reader(stream, options);
    take(reader.open());
    dsq::Database db;
    reader.schema(db);
    const auto* table = db.find(name);
    if (!table) throw std::runtime_error("no table " + narrow(name));
    std::vector<dsq::Row> out;
    reader.rows(*table, decode, [&](const dsq::Row& row) {
        out.push_back(row);
        return true;
    });
    return out;
}
inline std::vector<dsq::Row> allRows(const Buffer& file, std::wstring_view name, const dsq::Decode& decode = {},
                                     const dsq::Options& options = patient()) {
    const auto stream = memory(file);
    return allRows(*stream, name, decode, options);
}
inline const dsq::Object& tableOf(const dsq::Database& db, std::wstring_view name) {
    const auto* o = db.find(name);
    if (!o) throw std::runtime_error("no table " + narrow(name));
    return *o;
}
inline std::wstring cellText(const dsq::Value& v) { return eve::data::sqliteCell(v, english()).text; }
inline std::vector<std::wstring> texts(const dsq::Row& row) {
    std::vector<std::wstring> out;
    for (const auto& v : row.cells) out.push_back(cellText(v));
    return out;
}
inline std::vector<std::wstring> W(std::initializer_list<const wchar_t*> list) { return {list.begin(), list.end()}; }

// A report as text lines: "## heading | aside", notes indented two spaces per level, "H0:<TAB>cell..." for a grid head
// and "R0:" for its rows.
inline std::vector<std::string> flat(const dv::Report& report) {
    std::vector<std::string> out;
    using K = dv::Line::Kind;
    for (const auto& l : report.lines) {
        switch (l.kind) {
        case K::gap: out.emplace_back(); break;
        case K::heading: out.push_back("## " + narrow(l.text) + " | " + narrow(l.aside)); break;
        case K::text:
            out.push_back(std::string(size_t(l.indent) * 2, ' ') + narrow(l.text) + (l.aside.empty() ? "" : " | " + narrow(l.aside)));
            break;
        case K::head:
        case K::row: {
            std::string s = (l.kind == K::head ? "H" : "R") + std::to_string(l.grid) + ":";
            for (const auto& c : l.cells) s += "\t" + narrow(c.text);
            out.push_back(std::move(s));
            break;
        }
        }
    }
    return out;
}
inline std::vector<std::string> chipsOf(const dv::Report& report) {
    std::vector<std::string> out;
    for (const auto& c : report.chips) out.push_back(narrow(c.text));
    return out;
}
inline dv::Report reportOf(const Buffer& file, const Language& language = english(), size_t chars = 120) {
    return eve::data::sqliteReport(readDb(file), language, chars);
}
inline Properties propertiesOf(const Document& doc) { return take(doc.handler->read_properties(doc)); }
inline bool contains(const std::vector<std::string>& lines, std::string_view wanted) {
    return std::ranges::find(lines, wanted) != lines.end();
}
// First difference between two line lists, for readable failures.
inline void expectLines(const std::vector<std::string>& actual, const std::vector<std::string>& expected, const char* file, int line) {
    for (size_t i = 0; i < std::max(actual.size(), expected.size()); ++i) {
        const std::string a = i < actual.size() ? actual[i] : "<end>", e = i < expected.size() ? expected[i] : "<end>";
        if (a != e) throw std::runtime_error(std::format("{}:{}: line {} is \"{}\", expected \"{}\"", file, line, i, a, e));
    }
}
#define EQ_LINES(actual, expected) ::tests::sq::expectLines((actual), (expected), __FILE__, __LINE__)
}
