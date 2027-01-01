#include "data_sqlite.h"
#include <bit>
#include <optional>
#include <set>
#include <unordered_set>

namespace eve::data::sqlite {
namespace {
using Clock = std::chrono::steady_clock;
constexpr int maxDepth = 40;
constexpr size_t maxObjects = 4096, maxSchemaText = 32768, keptSql = 600, schemaBudget = 4000, maxCounted = 256;
constexpr uint64_t maxRows = 1ull << 62;    // a hostile file can claim far more rows than any real table holds

unsigned at(Bytes b, size_t i) noexcept { return i < b.size() ? octet(b, i) : 0u; }
uint32_t u16(Bytes b, size_t i) noexcept { return at(b, i) << 8 | at(b, i + 1); }
uint32_t u32(Bytes b, size_t i) noexcept { return u16(b, i) << 16 | u16(b, i + 2); }

// SQLite varint: 1 to 9 bytes, the ninth carries all eight bits. Returns the byte count, 0 when truncated.
size_t varint(Bytes b, size_t i, uint64_t& out) noexcept {
    uint64_t v = 0;
    for (size_t n = 0; n < 9; ++n) {
        if (i + n >= b.size()) return 0;
        const unsigned c = octet(b, i + n);
        if (n == 8) {
            out = v << 8 | c;
            return 9;
        }
        v = v << 7 | (c & 0x7f);
        if (!(c & 0x80)) {
            out = v;
            return n + 1;
        }
    }
    return 0;
}

wchar_t clean(wchar_t c) noexcept {
    if (c == L'\n' || c == L'\r' || c == L'\t') return L' ';
    if (c < 0x20 || (c >= 0x7f && c < 0xa0) || c == 0x061c || c == 0x200e || c == 0x200f ||
        (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069))
        return L'?';
    return c;
}
void append(std::wstring& out, uint32_t cp) {
    if (cp >= 0x10000) {
        cp -= 0x10000;
        out += static_cast<wchar_t>(0xd800 + (cp >> 10));
        out += static_cast<wchar_t>(0xdc00 + (cp & 0x3ff));
    } else {
        out += clean(static_cast<wchar_t>(cp));
    }
}
std::wstring fromUtf8(Bytes raw, size_t maxChars, bool& cut) {
    std::wstring out;
    size_t i = 0;
    while (i < raw.size() && out.size() < maxChars) {
        const unsigned c = octet(raw, i);
        if (c < 0x80) {
            append(out, c);
            ++i;
            continue;
        }
        size_t need = 0;
        uint32_t cp = 0, least = 0;
        if (c >= 0xc2 && c < 0xe0) { need = 1; cp = c & 0x1f; least = 0x80; }
        else if (c >= 0xe0 && c < 0xf0) { need = 2; cp = c & 0x0f; least = 0x800; }
        else if (c >= 0xf0 && c < 0xf5) { need = 3; cp = c & 0x07; least = 0x10000; }
        if (need && i + need >= raw.size()) break;
        bool good = need != 0;
        for (size_t k = 1; good && k <= need; ++k) {
            const unsigned d = octet(raw, i + k);
            good = (d & 0xc0) == 0x80;
            cp = cp << 6 | (d & 0x3f);
        }
        good = good && cp >= least && cp <= 0x10ffff && !(cp >= 0xd800 && cp <= 0xdfff);
        append(out, good ? cp : 0xfffd);
        i += good ? need + 1 : 1;
    }
    cut = cut || i < raw.size();
    return out;
}
std::wstring fromUtf16(Bytes raw, bool big, size_t maxChars, bool& cut) {
    std::wstring out;
    size_t i = 0;
    const auto unit = [&](size_t k) { return big ? at(raw, k) << 8 | at(raw, k + 1) : at(raw, k + 1) << 8 | at(raw, k); };
    while (i + 1 < raw.size() && out.size() < maxChars) {
        const unsigned c = unit(i);
        i += 2;
        if (c >= 0xd800 && c < 0xdc00) {
            if (i + 1 >= raw.size()) break;
            const unsigned low = unit(i);
            if (low >= 0xdc00 && low < 0xe000) {
                out += static_cast<wchar_t>(c);
                out += static_cast<wchar_t>(low);
                i += 2;
            } else {
                out += L'\xfffd';
            }
        } else if (c >= 0xdc00 && c < 0xe000) {
            out += L'\xfffd';
        } else {
            out += clean(static_cast<wchar_t>(c));
        }
    }
    cut = cut || i + 1 < raw.size();
    return out;
}

// Payload byte count of a serial type; ~0 for the reserved types 10 and 11.
uint64_t serialSize(uint64_t type) noexcept {
    static constexpr uint8_t fixed[]{0, 1, 2, 3, 4, 6, 8, 8, 0, 0};
    if (type < 10) return fixed[type];
    if (type < 12) return ~0ull;
    return (type - 12) / 2;
}
int64_t bigEndian(Bytes b, size_t i, size_t count) noexcept {
    uint64_t v = 0;
    for (size_t k = 0; k < count; ++k) v = v << 8 | at(b, i + k);
    if (count < 8 && (v >> (count * 8 - 1) & 1)) v |= ~0ull << (count * 8);
    return static_cast<int64_t>(v);
}

// Decodes up to `spec.maxColumns` record fields into `out`. False when the record header is corrupt; the fields
// decoded before the problem stay in `out`. `keep` is the record position whose blob keeps its whole content.
bool decodeRecord(Bytes payload, uint64_t total, uint32_t encoding, const Decode& spec, size_t keep,
                  std::vector<Value>& out) {
    uint64_t headerSize{};
    const size_t n = varint(payload, 0, headerSize);
    if (!n || headerSize < n || headerSize > total || headerSize > payload.size()) return false;
    const Bytes header = payload.first(static_cast<size_t>(headerSize));
    const size_t wide = encoding == utf8 ? 4 : 2;
    uint64_t data = headerSize;
    size_t p = n;
    while (p < header.size() && out.size() < spec.maxColumns) {
        uint64_t type{};
        const size_t k = varint(header, p, type);
        if (!k) return false;
        p += k;
        const uint64_t size = serialSize(type);
        if (size == ~0ull || size > total - data) return false;
        const uint64_t have = data < payload.size() ? std::min<uint64_t>(size, payload.size() - data) : 0;
        const Bytes content = have ? payload.subspan(static_cast<size_t>(data), static_cast<size_t>(have)) : Bytes{};
        Value v;
        if (type == 0) {
        } else if (type == 8 || type == 9) {
            v.kind = Value::Kind::integer;
            v.integer = type - 8;
        } else if (type < 7) {
            if (have < size) v.cut = true;
            else {
                v.kind = Value::Kind::integer;
                v.integer = bigEndian(content, 0, static_cast<size_t>(size));
            }
        } else if (type == 7) {
            if (have < size) v.cut = true;
            else {
                v.kind = Value::Kind::real;
                v.real = std::bit_cast<double>(static_cast<uint64_t>(bigEndian(content, 0, 8)));
            }
        } else if (type & 1) {
            v.kind = Value::Kind::text;
            v.size = size;
            const auto take = static_cast<size_t>(std::min<uint64_t>(have, spec.textChars * wide));
            bool cut = have < size || take < have;
            v.text = encoding == utf8 ? fromUtf8(content.first(take), spec.textChars, cut)
                                      : fromUtf16(content.first(take), encoding == utf16be, spec.textChars, cut);
            v.cut = cut;
        } else {
            v.kind = Value::Kind::blob;
            v.size = size;
            const size_t wanted = out.size() == keep ? spec.keepLimit : spec.headBytes;
            const auto take = static_cast<size_t>(std::min<uint64_t>(have, wanted));
            v.cut = have < size;
            const Bytes part = content.first(take);
            v.bytes.assign(part.begin(), part.end());
        }
        out.push_back(std::move(v));
        data += size;
    }
    return true;
}

bool sameText(std::wstring_view a, std::wstring_view b) noexcept {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}
bool startsWith(std::wstring_view text, std::wstring_view prefix) noexcept {
    return text.size() >= prefix.size() && sameText(text.substr(0, prefix.size()), prefix);
}
bool endsWith(std::wstring_view text, std::wstring_view suffix) noexcept {
    return text.size() >= suffix.size() && sameText(text.substr(text.size() - suffix.size()), suffix);
}

class Pager {
    const IByteStream& in_;
    uint32_t pageSize_, available_, perChunk_;
    struct Chunk {
        uint64_t index{}, used{};
        std::shared_ptr<const Buffer> data;
    };
    std::vector<Chunk> chunks_;
    uint64_t tick_{};
    static constexpr size_t chunkBytes = 32 * 1024, cached = 32;
public:
    struct Ref {
        std::shared_ptr<const Buffer> owner;
        Bytes bytes;
    };
    Pager(const IByteStream& in, uint32_t pageSize, uint32_t available)
        : in_(in), pageSize_(pageSize), available_(available), perChunk_(std::max<uint32_t>(1, chunkBytes / pageSize)) {}
    Ref page(uint32_t number) {
        if (number == 0 || number > available_) return {};
        const uint64_t index = (number - 1) / perChunk_;
        Chunk* chunk = nullptr;
        for (auto& c : chunks_)
            if (c.index == index) chunk = &c;
        if (!chunk) {
            const uint64_t first = index * perChunk_;
            const size_t length = static_cast<size_t>(std::min<uint64_t>(perChunk_, available_ - first)) * pageSize_;
            auto data = in_.read(first * pageSize_, length);
            if (!data) return {};
            auto shared = std::make_shared<const Buffer>(std::move(*data));
            if (chunks_.size() < cached) chunk = &chunks_.emplace_back();
            else chunk = &*std::ranges::min_element(chunks_, {}, &Chunk::used);
            chunk->index = index;
            chunk->data = std::move(shared);
        }
        chunk->used = ++tick_;
        const size_t within = static_cast<size_t>((number - 1) % perChunk_) * pageSize_;
        if (within + pageSize_ > chunk->data->size()) return {};
        return {chunk->data, Bytes(chunk->data->data() + within, pageSize_)};
    }
};

struct Node {
    Bytes page;
    size_t count{}, pointers{};
    uint32_t rightmost{};
    bool valid{}, leaf{}, table{};
};
struct Cell {
    uint32_t child{}, overflow{};
    int64_t rowid{};
    uint64_t payload{};
    Bytes head;
};
struct Estimate {
    uint64_t rows{}, leaves{};
    bool valid{}, exact{};
};
struct Census {
    uint64_t rows{}, leaves{};
    bool complete{true};
};
using Seen = std::unordered_set<uint32_t>;
using Visit = std::function<bool(const Cell&)>;
}

struct Reader::Impl {
    const IByteStream& in;
    Options options;
    Header h;
    std::optional<Pager> pager;
    uint32_t usable{}, pagesLeft{}, visits{};
    Clock::time_point deadline;
    bool spent{}, bad{}, opened{};

    Impl(const IByteStream& stream, const Options& o)
        : in(stream), options(o), pagesLeft(o.pages), deadline(Clock::now() + o.time) {}

    bool take() {
        if (spent) return false;
        if (!pagesLeft || Clock::now() >= deadline) return spent = true, false;
        --pagesLeft;
        ++visits;
        return true;
    }
    Node node(Bytes page, uint32_t number, bool index) const noexcept {
        Node n{.page = page};
        if (page.empty()) return n;
        const size_t base = number == 1 ? 100 : 0;
        const unsigned type = at(page, base);
        const bool leaf = type == 0x0d || type == 0x0a, interior = type == 0x05 || type == 0x02;
        if (!leaf && !interior) return n;
        n.table = type == 0x0d || type == 0x05;
        if (n.table == index) return n;
        n.leaf = leaf;
        n.count = u16(page, base + 3);
        n.pointers = base + (leaf ? 8 : 12);
        if (!leaf) n.rightmost = u32(page, base + 8);
        n.valid = n.pointers + n.count * 2 <= usable;
        return n;
    }
    uint64_t localSize(uint64_t payload, bool index) const noexcept {
        const uint64_t U = usable;
        const uint64_t X = index ? (U - 12) * 64 / 255 - 23 : U - 35;
        if (payload <= X) return payload;
        const uint64_t M = (U - 12) * 32 / 255 - 23;
        const uint64_t K = M + (payload - M) % (U - 4);
        return K <= X ? K : M;
    }
    bool cell(const Node& n, size_t i, Cell& c) const noexcept {
        const Bytes page = n.page.first(usable);
        const size_t off = u16(page, n.pointers + 2 * i);
        if (off < n.pointers + n.count * 2 || off >= usable) return false;
        size_t p = off;
        if (!n.leaf) {
            c.child = u32(page, p);
            p += 4;
            if (c.child == 0 || c.child > h.available) return false;
        }
        uint64_t key{};
        if (n.table) {
            if (!n.leaf) return varint(page, p, key) != 0;
            size_t k = varint(page, p, c.payload);
            if (!k) return false;
            p += k;
            k = varint(page, p, key);
            if (!k) return false;
            p += k;
            c.rowid = static_cast<int64_t>(key);
        } else {
            const size_t k = varint(page, p, c.payload);
            if (!k) return false;
            p += k;
        }
        if (c.payload > static_cast<uint64_t>(h.available) * usable) return false;
        const uint64_t local = localSize(c.payload, !n.table);
        if (p + local > page.size()) return false;
        c.head = page.subspan(p, static_cast<size_t>(local));
        if (c.payload > local) {
            if (p + local + 4 > page.size()) return false;
            c.overflow = u32(page, p + static_cast<size_t>(local));
            if (c.overflow == 0 || c.overflow > h.available) return false;
        }
        return true;
    }
    // Follows the overflow chain, assembling at most `limit` bytes of the payload.
    Buffer assemble(const Cell& c, size_t limit) {
        const auto want = static_cast<size_t>(std::min<uint64_t>(c.payload, limit));
        Buffer out;
        out.reserve(want);
        const size_t first = std::min(c.head.size(), want);
        out.insert(out.end(), c.head.begin(), c.head.begin() + static_cast<ptrdiff_t>(first));
        const size_t span = usable - 4;
        uint32_t next = c.overflow;
        std::vector<uint32_t> chain;
        for (size_t hops = 0; next && out.size() < want && hops < want / span + 2; ++hops) {
            if (std::ranges::find(chain, next) != chain.end() || !take()) break;
            chain.push_back(next);
            const auto ref = pager->page(next);
            if (ref.bytes.empty()) {
                bad = true;
                break;
            }
            const size_t part = std::min(span, want - out.size());
            out.insert(out.end(), ref.bytes.begin() + 4, ref.bytes.begin() + 4 + static_cast<ptrdiff_t>(part));
            next = u32(ref.bytes, 0);
        }
        if (out.size() < want && !spent) bad = true;    // the chain ended, or looped, before the declared payload did
        return out;
    }
    // In-order walk; false stops everything (visitor or budget). Interior cells of index trees are rows too.
    bool walk(uint32_t number, bool index, int depth, Seen& seen, const Visit& visit) {
        if (depth > maxDepth || !seen.insert(number).second) {
            bad = true;
            return true;
        }
        if (!take()) return false;
        const auto ref = pager->page(number);
        const Node n = node(ref.bytes, number, index);
        if (!n.valid) {
            bad = true;
            return true;
        }
        for (size_t i = 0; i < n.count; ++i) {
            Cell c;
            if (!cell(n, i, c)) {
                bad = true;
                continue;
            }
            if (!n.leaf) {
                if (!walk(c.child, index, depth + 1, seen, visit)) return false;
                if (!index) continue;
            }
            if (!visit(c)) return false;
        }
        return n.leaf || walk(n.rightmost, index, depth + 1, seen, visit);
    }
    // Leftmost-path estimate: the first leaf's cell count times the product of the fan-outs above it.
    Estimate estimate(uint32_t root, bool index) {
        uint64_t leaves = 1;
        uint32_t number = root;
        Seen seen;
        for (int depth = 0; depth <= maxDepth; ++depth) {
            if (!seen.insert(number).second || !take()) return {};
            const auto ref = pager->page(number);
            const Node n = node(ref.bytes, number, index);
            if (!n.valid) {
                bad = true;
                return {};
            }
            if (n.leaf) return {n.count * leaves, leaves, true, depth == 0};
            leaves = std::min<uint64_t>(leaves * (n.count + 1), 1ull << 40);
            Cell c;
            number = n.count && cell(n, 0, c) ? c.child : n.rightmost;
        }
        bad = true;
        return {};
    }
    void census(uint32_t number, bool index, int depth, Seen& seen, Census& total) {
        if (depth > maxDepth || !seen.insert(number).second) {
            bad = true;
            total.complete = false;
            return;
        }
        if (!take()) {
            total.complete = false;
            return;
        }
        const auto ref = pager->page(number);
        const Node n = node(ref.bytes, number, index);
        if (!n.valid) {
            bad = true;
            total.complete = false;
            return;
        }
        if (n.leaf) {
            total.rows += n.count;
            ++total.leaves;
            return;
        }
        if (index) total.rows += n.count;
        for (size_t i = 0; i < n.count && !spent; ++i) {
            Cell c;
            if (!cell(n, i, c)) {
                bad = true;
                total.complete = false;
                continue;
            }
            census(c.child, index, depth + 1, seen, total);
        }
        if (!spent) census(n.rightmost, index, depth + 1, seen, total);
    }
};

Reader::Reader(const IByteStream& stream, const Options& options) : impl_(std::make_unique<Impl>(stream, options)) {}
Reader::~Reader() = default;
bool Reader::damaged() const noexcept { return impl_->bad; }
bool Reader::exhausted() const noexcept { return impl_->spent; }
uint32_t Reader::visited() const noexcept { return impl_->visits; }

bool probe(Bytes prefix) noexcept {
    if (prefix.size() < 100 || chars(prefix).substr(0, magic.size()) != magic) return false;
    const uint32_t raw = u16(prefix, 16), size = raw == 1 ? 65536u : raw;
    return size >= 512 && size <= 65536 && std::has_single_bit(size);
}

Result<Header> Reader::open() {
    auto& m = *impl_;
    const uint64_t size = m.in.size();
    auto head = m.in.read(0, static_cast<size_t>(std::min<uint64_t>(size, 100)));
    if (!head) return std::unexpected(head.error());
    if (head->size() < 100 || chars(*head).substr(0, magic.size()) != magic) return fail("Not an SQLite 3 database");
    const Bytes b = *head;
    if (!probe(b)) return fail("Invalid SQLite page size");
    Header h;
    const uint32_t raw = u16(b, 16);
    h.pageSize = raw == 1 ? 65536u : raw;
    h.reserved = at(b, 20);
    if (h.pageSize - h.reserved < 480 || at(b, 21) != 64 || at(b, 22) != 32 || at(b, 23) != 32)
        return fail("Invalid SQLite header");
    h.writeVersion = static_cast<uint8_t>(at(b, 18));
    h.readVersion = static_cast<uint8_t>(at(b, 19));
    h.wal = h.writeVersion == 2 || h.readVersion == 2;
    h.changeCounter = u32(b, 24);
    h.freelist = u32(b, 36);
    h.schemaCookie = u32(b, 40);
    h.schemaFormat = u32(b, 44);
    h.encoding = u32(b, 56) ? u32(b, 56) : utf8;
    if (h.encoding > utf16be) return fail("Invalid SQLite text encoding");
    h.userVersion = u32(b, 60);
    h.applicationId = u32(b, 68);
    h.versionNumber = u32(b, 96);
    h.fileSize = size;
    const uint64_t whole = size / h.pageSize;
    h.available = static_cast<uint32_t>(std::min<uint64_t>(whole, 0xffffffffu));
    const uint32_t declared = u32(b, 28);
    h.pages = declared && h.changeCounter == u32(b, 92) ? declared
        : static_cast<uint32_t>(std::min<uint64_t>((size + h.pageSize - 1) / h.pageSize, 0xffffffffu));
    h.truncated = h.pages > h.available;
    m.h = h;
    m.usable = h.pageSize - h.reserved;
    m.pager.emplace(m.in, h.pageSize, h.available);
    m.opened = true;
    return h;
}

void Reader::schema(Database& db) {
    auto& m = *impl_;
    db.header = m.h;
    if (!m.opened) return;
    const Decode spec{.textChars = maxSchemaText, .maxColumns = 5, .payloadLimit = 160 * 1024, .headBytes = 0};
    const uint32_t held = m.pagesLeft > schemaBudget ? m.pagesLeft - schemaBudget : 0;
    m.pagesLeft -= held;
    Seen seen;
    m.walk(1, false, 0, seen, [&](const Cell& c) {
        const Buffer payload = m.assemble(c, spec.payloadLimit);
        std::vector<Value> f;
        if (!decodeRecord(payload, c.payload, m.h.encoding, spec, SIZE_MAX, f) || f.size() < 4) {
            m.bad = true;
            return true;
        }
        const auto text = [&](size_t i) -> std::wstring_view {
            return i < f.size() && f[i].kind == Value::Kind::text ? std::wstring_view(f[i].text) : std::wstring_view{};
        };
        const auto type = text(0);
        Object o;
        if (sameText(type, L"table")) { o.kind = Object::Kind::table; ++db.tables; }
        else if (sameText(type, L"index")) { o.kind = Object::Kind::index; ++db.indexes; }
        else if (sameText(type, L"view")) { o.kind = Object::Kind::view; ++db.views; }
        else if (sameText(type, L"trigger")) { o.kind = Object::Kind::trigger; ++db.triggers; }
        if (db.objects.size() >= maxObjects) return true;
        o.name = text(1);
        o.table = text(2);
        o.sql = text(4);
        if (f[3].kind == Value::Kind::integer && f[3].integer >= 0 && f[3].integer <= 0xffffffffLL)
            o.rootPage = static_cast<uint32_t>(f[3].integer);
        o.internal = startsWith(o.name, L"sqlite_");
        if (o.kind == Object::Kind::table || o.kind == Object::Kind::index) parseCreate(o);
        if (o.sql.size() > keptSql) o.sql.resize(keptSql);
        db.objects.push_back(std::move(o));
        return true;
    });
    m.pagesLeft += held;
    if (m.spent && m.pagesLeft && Clock::now() < m.deadline) {
        m.spent = false;
        db.partial = true;
    }

    // Shadow tables of virtual tables (FTS, R-tree), and recognisable applications.
    static constexpr std::wstring_view suffixes[]{L"_content", L"_docsize", L"_config", L"_idx", L"_data",
        L"_segments", L"_segdir", L"_stat", L"_node", L"_rowid", L"_parent"};
    std::set<std::wstring> virtuals, names;
    for (const auto& o : db.objects) {
        if (o.kind != Object::Kind::table) continue;
        names.insert(o.name);
        if (o.virtualTable) virtuals.insert(o.name);
    }
    for (auto& o : db.objects) {
        if (o.kind != Object::Kind::table || o.virtualTable || virtuals.empty()) continue;
        for (const auto suffix : suffixes)
            if (endsWith(o.name, suffix) && virtuals.contains(o.name.substr(0, o.name.size() - suffix.size()))) o.shadow = true;
    }
    const auto has = [&](const wchar_t* name) { return names.contains(name); };
    if (has(L"moz_places")) db.hint = L"Firefox places";
    else if (has(L"moz_cookies")) db.hint = L"Firefox cookies";
    else if (has(L"moz_formhistory")) db.hint = L"Firefox form history";
    else if (has(L"urls") && has(L"visits")) db.hint = L"Chromium history";
    else if (has(L"Z_PRIMARYKEY") && has(L"Z_METADATA")) db.hint = L"Apple Core Data";
    else if (has(L"django_migrations")) db.hint = L"Django";
    else if (has(L"__EFMigrationsHistory")) db.hint = L"Entity Framework";
    else if (has(L"alembic_version")) db.hint = L"Alembic";
    else if (has(L"android_metadata")) db.hint = L"Android";
    else if (has(L"CanvasPreview") && has(L"Canvas")) db.hint = L"Clip Studio";
    if (db.hint.empty()) db.hint = std::wstring(applicationName(m.h.applicationId, m.h.userVersion));
    db.partial = db.partial || m.bad;
}

void Reader::rows(const Object& table, const Decode& spec, const RowVisitor& visit) {
    auto& m = *impl_;
    if (!m.opened || table.rootPage == 0 || table.kind != Object::Kind::table) return;
    size_t keep = SIZE_MAX;
    for (size_t j = 0; spec.keepColumn != SIZE_MAX && j < table.stored.size(); ++j)
        if (table.stored[j] == spec.keepColumn) keep = j;
    Seen seen;
    m.walk(table.rootPage, table.withoutRowid, 0, seen, [&](const Cell& c) {
        const Buffer payload = m.assemble(c, spec.payloadLimit);
        std::vector<Value> fields;
        if (!decodeRecord(payload, c.payload, m.h.encoding, spec, keep, fields)) {
            m.bad = true;
            if (fields.empty()) return true;
        }
        Row row{.rowid = c.rowid};
        if (table.columns.empty()) {
            row.cells = std::move(fields);
        } else {
            row.cells.resize(table.columns.size());
            for (size_t j = 0; j < fields.size(); ++j) {
                if (j < table.stored.size()) row.cells[table.stored[j]] = std::move(fields[j]);
                else row.cells.push_back(std::move(fields[j]));
            }
            for (size_t j = 0; j < table.columns.size(); ++j) {
                auto& cell = row.cells[j];
                if (table.columns[j].rowidAlias && cell.kind == Value::Kind::null) {
                    cell.kind = Value::Kind::integer;
                    cell.integer = row.rowid;
                } else if (table.columns[j].realAffinity && cell.kind == Value::Kind::integer) {
                    cell.kind = Value::Kind::real;
                    cell.real = static_cast<double>(cell.integer);
                }
            }
        }
        return visit(row);
    });
}

void Reader::sample(Object& table, size_t limit) {
    table.sampled = true;
    if (!table.plain() || table.rootPage == 0 || limit == 0) return;
    Decode spec;
    spec.textChars = impl_->options.textChars;
    rows(table, spec, [&](const Row& row) {
        table.sample.push_back(row);
        return table.sample.size() < limit;
    });
}

void Reader::count(Object& table) {
    auto& m = *impl_;
    table.counted = true;
    if (!m.opened || table.rootPage == 0) return;
    const auto e = m.estimate(table.rootPage, table.withoutRowid);
    if (!e.valid) {
        table.counted = false;
        return;
    }
    table.rows = e.rows;
    table.exact = e.exact;
    if (e.exact || m.spent || e.leaves > m.pagesLeft) return;
    Seen seen;
    Census c;
    m.census(table.rootPage, table.withoutRowid, 0, seen, c);
    if (c.complete) {
        table.rows = c.rows;
        table.exact = true;
    } else if (c.leaves) {
        table.rows = static_cast<uint64_t>(static_cast<double>(c.rows) * static_cast<double>(e.leaves) / static_cast<double>(c.leaves));
    }
}

void Reader::fill(Database& db) {
    auto& m = *impl_;
    size_t sampled = 0;
    for (auto& t : db.objects) {
        if (sampled >= m.options.sampleTables || m.spent) break;
        if (!t.plain() || t.rootPage == 0) continue;
        sample(t, sampled == 0 ? m.options.firstRows : m.options.otherRows);
        ++sampled;
    }
    if (m.options.count) {
        struct Job {
            Object* table;
            uint64_t leaves;
        };
        std::vector<Job> jobs;
        for (auto& t : db.objects) {
            if (t.kind != Object::Kind::table || t.rootPage == 0 || jobs.size() >= maxCounted || m.spent) continue;
            const auto e = m.estimate(t.rootPage, t.withoutRowid);
            if (!e.valid) continue;
            t.rows = e.rows;
            t.counted = true;
            t.exact = e.exact;
            if (!e.exact) jobs.push_back({&t, e.leaves});
        }
        std::ranges::stable_sort(jobs, {}, &Job::leaves);
        for (const auto& job : jobs) {
            if (m.spent || job.leaves > m.pagesLeft) break;
            Seen seen;
            Census c;
            m.census(job.table->rootPage, job.table->withoutRowid, 0, seen, c);
            if (c.complete) {
                job.table->rows = c.rows;
                job.table->exact = true;
            } else if (c.leaves) {
                job.table->rows = static_cast<uint64_t>(static_cast<double>(c.rows) * static_cast<double>(job.leaves) / static_cast<double>(c.leaves));
            }
        }
    }
    db.rows = 0;
    db.approximate = false;
    for (const auto& t : db.objects) {
        if (!t.plain()) continue;
        db.rows = std::min(maxRows, db.rows + t.rows);
        if (m.options.count && (!t.counted || !t.exact) && t.rootPage) db.approximate = true;
    }
    db.partial = db.partial || m.bad || m.spent || m.h.truncated;
    db.visited = m.visits;
}

Result<Database> read(const IByteStream& stream, const Options& options) try {
    Reader reader(stream, options);
    auto header = reader.open();
    if (!header) return std::unexpected(header.error());
    Database db;
    reader.schema(db);
    reader.fill(db);
    return db;
} catch (const std::bad_alloc&) {
    return fail("SQLite database is too complex", E_OUTOFMEMORY);
}

std::wstring decodeText(Bytes raw, uint32_t encoding, size_t maxChars, bool* cut) {
    bool flag = false;
    auto text = encoding == utf8 ? fromUtf8(raw, maxChars, flag) : fromUtf16(raw, encoding == utf16be, maxChars, flag);
    if (cut) *cut = flag;
    return text;
}

std::wstring_view applicationName(uint32_t id, uint32_t userVersion) noexcept {
    switch (id) {
    case 0x0f055111: return L"Fossil repository";
    case 0x0f055112: return L"Fossil checkout";
    case 0x0f055113: return L"Fossil configuration";
    case 0x42654462: return L"Bentley BeSQLite";
    case 0x42654c6e: return L"Bentley localization";
    case 0x47504b47: return L"GeoPackage";
    case 0x47503130: return L"GeoPackage 1.0";
    case 0x45737269: return L"Esri geodatabase";
    case 0x4d504258: return L"MBTiles";
    case 0x6a035744: return L"TeXnicard";
    default: return userVersion == 0x5f4d544e ? L"Monotone" : L"";
    }
}

const Object* Database::find(std::wstring_view name, Object::Kind kind) const noexcept {
    for (const auto& o : objects)
        if (o.kind == kind && sameText(o.name, name)) return &o;
    return nullptr;
}
std::vector<const Object*> Database::listing() const {
    std::vector<const Object*> out;
    const auto rank = [](const Object& o) { return o.plain() ? 0 : o.virtualTable ? 1 : o.shadow ? 2 : 3; };
    for (int pass = 0; pass < 4; ++pass)
        for (const auto& o : objects)
            if (o.kind == Object::Kind::table && rank(o) == pass) out.push_back(&o);
    return out;
}
}
