#include "t_data_db.h"
#include <map>

// Hostile and damaged SQLite files: cyclic and dangling page references, lying varints and counts, declared sizes that
// exceed the file, files of gigabytes that exist only on paper, a clock on slow storage, truncation at every sixteenth
// and a 5,000-round fuzz of the B-tree walker. Every read must end inside its budgets with a partial answer.
using namespace tests;
using namespace tests::sq;

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr uint32_t pageBytes = 512;

// ---- Reading a finished file like a hostile file's author would ------------------------------------------------
uint32_t be(const Buffer& file, size_t at, size_t n) {
    uint32_t v = 0;
    for (size_t i = 0; i < n; ++i) v = v << 8 | std::to_integer<uint32_t>(file.at(at + i));
    return v;
}
size_t startOf(uint32_t no) { return size_t(no - 1) * pageBytes; }
size_t cellsOn(const Buffer& file, uint32_t no) { return be(file, startOf(no) + (no == 1 ? 100 : 0) + 3, 2); }
// Where cell `index` of b-tree page `no` begins.
size_t cellAt(const Buffer& file, uint32_t no, size_t index) {
    const size_t base = startOf(no) + (no == 1 ? 100 : 0);
    const bool interior = file.at(base) == std::byte{0x05};
    return startOf(no) + be(file, base + (interior ? 12 : 8) + 2 * index, 2);
}
uint32_t childOf(const Buffer& file, uint32_t no, size_t index) { return be(file, cellAt(file, no, index), 4); }
// Largest rowid below child `index` of an interior table page (the tests keep it under 16,384: two varint bytes).
int64_t keyOf(const Buffer& file, uint32_t no, size_t index) {
    const size_t at = cellAt(file, no, index) + 4;
    const uint32_t first = be(file, at, 1);
    return first < 0x80 ? first : (first & 0x7f) << 7 | (be(file, at + 1, 1) & 0x7f);
}
bool pageIs(const Buffer& file, uint32_t no, uint8_t type) { return file.at(startOf(no)) == std::byte{type}; }

struct Fetched {
    std::vector<dsq::Row> rows;
    bool damaged{}, exhausted{};
    uint32_t visited{};
    [[nodiscard]] std::vector<int64_t> ids() const {
        std::vector<int64_t> out;
        for (const auto& row : rows) out.push_back(row.rowid);
        return out;
    }
};
// Every row of one table through the Reader, plus what the reader noticed on the way.
Fetched fetch(const IByteStream& stream, std::wstring_view name, const dsq::Decode& decode = {}) {
    Fetched out;
    dsq::Reader reader(stream, patient());
    take(reader.open());
    dsq::Database db;
    reader.schema(db);
    if (const auto* table = db.find(name))
        reader.rows(*table, decode, [&](const dsq::Row& row) {
            out.rows.push_back(row);
            return true;
        });
    out.damaged = reader.damaged();
    out.exhausted = reader.exhausted();
    out.visited = reader.visited();
    return out;
}
Fetched fetch(const Buffer& file, std::wstring_view name, const dsq::Decode& decode = {}) {
    const auto stream = memory(file);
    return fetch(*stream, name, decode);
}
bool ascending(const std::vector<int64_t>& ids) { return std::ranges::adjacent_find(ids, std::greater_equal<>{}) == ids.end(); }

// ---- Hand-made pages -------------------------------------------------------------------------------------------
// A database whose table `evil(a, b)` is one page holding `cells`; `patch` corrupts that page (page 2) afterwards.
Buffer evil(const std::vector<Buffer>& cells, const std::function<void(Buffer&)>& patch = {}, uint8_t type = 0x0d,
            uint32_t pageSize = pageBytes) {
    Db db(pageSize);
    const auto no = db.alloc();
    db.page(no) = db.layout(type, cells);
    if (patch) patch(db.page(no));
    db.addEntry("table", "evil", "evil", no, "CREATE TABLE evil(a, b)");
    return db.finish();
}
Buffer cellOf(uint64_t declared, uint64_t rowid, const Buffer& payload) {
    Buffer c;
    varintTo(c, declared);
    varintTo(c, rowid);
    c.insert(c.end(), payload.begin(), payload.end());
    return c;
}
// A record whose header lists `types` and whose body is `body`, whatever the types promise.
Buffer rawRecord(const std::vector<uint64_t>& types, const Buffer& body = {}) {
    size_t inner = 0;
    for (const auto t : types) inner += varintLength(t);
    size_t header = inner + varintLength(inner + 1);
    header = inner + varintLength(header);
    Buffer out;
    varintTo(out, header);
    for (const auto t : types) varintTo(out, t);
    out.insert(out.end(), body.begin(), body.end());
    return out;
}
const Buffer& fineRecord() {
    static const Buffer payload = record({I(7), T("ok")});
    return payload;
}
Buffer goodCell(int64_t rowid = 1) { return Db::leafCell(rowid, fineRecord()); }

void expectRows(const char* what, const Buffer& file, size_t rows, bool damaged) {
    const auto f = fetch(file, L"evil");
    if (f.rows.size() != rows || f.damaged != damaged)
        throw std::runtime_error(std::format("{}: {} row(s), damaged {}; expected {} row(s), damaged {}", what, f.rows.size(),
                                             f.damaged, rows, damaged));
}

// A table whose b-tree is `levels` interior pages (no cells, only a right-most pointer) above one leaf with one row.
Buffer chain(size_t levels) {
    Db db(pageBytes);
    std::vector<uint32_t> nodes;
    for (size_t i = 0; i <= levels; ++i) nodes.push_back(db.alloc());
    for (size_t i = 0; i < levels; ++i) db.page(nodes[i]) = db.layout(0x05, {}, nodes[i + 1]);
    db.page(nodes[levels]) = db.layout(0x0d, {Db::leafCell(7, record({N(), T("deep")}))});
    db.addEntry("table", "t", "t", nodes[0], "CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT)");
    return db.finish();
}

// A one-page database whose sqlite_master holds exactly these records.
Buffer schemaOf(const std::vector<Row>& entries, uint32_t pageSize = 4096) {
    Db db(pageSize);
    auto file = db.finish();
    std::vector<Buffer> cells;
    int64_t id = 1;
    for (const auto& entry : entries) cells.push_back(Db::leafCell(id++, record(entry)));
    auto page = db.layout(0x0d, cells, 0, true);
    std::copy(file.begin(), file.begin() + 100, page.begin());
    return page;
}

// Text that never repeats at the size of an overflow page.
std::string prose(size_t n) {
    std::string out;
    for (size_t i = 0; i < n; ++i) out += static_cast<char>('a' + (i * 7 + i / 508) % 26);
    return out;
}

// Tables with overflow pages, a WITHOUT ROWID table, an index, a view and a trigger.
Buffer rich(uint32_t pageSize, uint32_t encoding) {
    Db db(pageSize, encoding);
    Rows docs;
    for (int i = 1; i <= 60; ++i)
        docs.push_back({i, {N(), T(prose(300 + size_t(i) * 40)), B(pattern(200 + size_t(i) * 30, static_cast<unsigned>(i)))}});
    db.addTable("docs", "CREATE TABLE docs(id INTEGER PRIMARY KEY, body TEXT, data BLOB)", docs);
    std::vector<Row> keys;
    for (int i = 0; i < 80; ++i) keys.push_back({T(std::format("key{:03}", i)), I(i)});
    db.addWithoutRowid("kv", "CREATE TABLE kv(k TEXT PRIMARY KEY, v INTEGER) WITHOUT ROWID", keys);
    db.addIndex("kv_v", "kv", "CREATE INDEX kv_v ON kv(k)", keys);
    db.addView("v", "CREATE VIEW v AS SELECT k FROM kv");
    db.addTrigger("g", "kv", "CREATE TRIGGER g AFTER INSERT ON kv BEGIN SELECT 1; END");
    return db.finish();
}
}

// ---- Cycles and dangling references ----------------------------------------------------------------------------
EVE_TEST(data_hostile_cyclic_interior_pages_are_visited_once) {
    const auto clean = numbered(pageBytes, 4000);
    const auto info = readDb(clean);
    const uint32_t root = tableOf(info, L"t").rootPage, pages = info.header.pages;
    const auto whole = fetch(clean, L"t");
    EQ(whole.rows.size(), 4000u);
    CHECK(!whole.damaged);

    const uint32_t middle = childOf(clean, root, 0), leaf = childOf(clean, middle, 0);
    CHECK(pageIs(clean, middle, 0x05) && pageIs(clean, leaf, 0x0d));
    const int64_t underRoot = keyOf(clean, root, 0), underMiddle = keyOf(clean, middle, 0), secondLeaf = keyOf(clean, middle, 1);
    const size_t rootCells = cellsOn(clean, root);
    CHECK(underRoot > underMiddle && secondLeaf > underMiddle && rootCells >= 2);

    // rows `ids`, in this order and nothing else; a walk that visited a page twice would repeat rowids
    const auto expectIds = [&](const char* what, const Buffer& file, const std::vector<int64_t>& expected) {
        const auto f = fetch(file, L"t");
        const auto db = readDb(file);
        const auto& t = tableOf(db, L"t");
        if (f.ids() != expected || !f.damaged || f.visited >= pages || !db.partial || t.exact)
            throw std::runtime_error(std::format("{}: {} row(s) (first {}), damaged {}, visited {} of {} pages, partial {}, exact {}",
                                                 what, f.rows.size(), f.rows.empty() ? -1 : f.rows.front().rowid, f.damaged,
                                                 f.visited, pages, db.partial, t.exact));
    };
    const auto range = [](int64_t from, int64_t to) {
        std::vector<int64_t> out;
        for (auto i = from; i <= to; ++i) out.push_back(i);
        return out;
    };

    auto selfLoop = clean;                      // the root's first child is the root
    setChild(selfLoop, pageBytes, root, 0, root);
    expectIds("root -> root", selfLoop, range(underRoot + 1, 4000));

    auto twoCycle = clean;                      // root -> middle -> root
    setChild(twoCycle, pageBytes, middle, 0, root);
    expectIds("root -> middle -> root", twoCycle, range(underMiddle + 1, 4000));

    auto diamond = clean;                       // the second leaf of `middle` is the first one again
    setChild(diamond, pageBytes, middle, 1, leaf);
    auto expected = range(1, underMiddle);
    for (auto id = secondLeaf + 1; id <= 4000; ++id) expected.push_back(id);
    expectIds("leaf reached twice", diamond, expected);

    auto rightmost = clean;                     // the right-most child of the root is the root
    setChild(rightmost, pageBytes, root, rootCells, root);
    expectIds("rightmost -> root", rightmost, range(1, keyOf(clean, root, rootCells - 1)));

    auto selfInterior = clean;                  // a middle page whose right-most child is itself
    setChild(selfInterior, pageBytes, middle, cellsOn(clean, middle), middle);
    const auto looped = fetch(selfInterior, L"t");
    CHECK(looped.damaged);
    CHECK(ascending(looped.ids()));
    CHECK(looped.rows.size() < 4000);
}

EVE_TEST(data_hostile_overflow_chains_that_loop_or_leave_the_file_cut_the_value) {
    const std::string text = prose(20000);
    Db db(pageBytes);
    db.addTable("t", "CREATE TABLE t(a)", {{1, {T(text)}}});
    const auto clean = db.finish();
    const uint32_t root = tableOf(readDb(clean), L"t").rootPage, pages = uint32_t(clean.size() / pageBytes);
    const size_t pointer = startOf(root) + pageBytes - 4;      // the overflow pointer closes the only cell of the leaf
    const uint32_t first = be(clean, pointer, 4), second = be(clean, startOf(first), 4);
    CHECK(first > 1 && first < pages && second > 1 && second < pages && second != first);

    dsq::Decode wide;
    wide.textChars = 30000;
    const auto whole = fetch(clean, L"t", wide);
    EQ(whole.rows.size(), 1u);
    CHECK(!whole.damaged);
    EQ(narrow(whole.rows[0].cells[0].text), text);
    EQ(whole.rows[0].cells[0].size, 20000u);

    // What is left of the value when the chain breaks after its first page: the local bytes and one overflow page.
    const auto expectCut = [&](const char* what, const Buffer& file) {
        const auto f = fetch(file, L"t", wide);
        const bool ok = f.rows.size() == 1 && f.damaged && f.visited < 20 && f.rows[0].cells[0].size == 20000 &&
                        f.rows[0].cells[0].text.size() > 600 && f.rows[0].cells[0].text.size() < 800 &&
                        narrow(f.rows[0].cells[0].text) == text.substr(0, f.rows[0].cells[0].text.size());
        if (!ok)
            throw std::runtime_error(std::format("{}: {} row(s), damaged {}, visited {}, text {} chars", what, f.rows.size(), f.damaged,
                                                 f.visited, f.rows.empty() ? 0 : f.rows[0].cells[0].text.size()));
    };
    auto loop = clean;
    putBE(loop, startOf(first), first, 4);                      // the first overflow page points to itself
    expectCut("self loop", loop);
    auto cycle = clean;
    putBE(cycle, startOf(second), first, 4);                    // first -> second -> first
    const auto twoPages = fetch(cycle, L"t", wide);
    CHECK(twoPages.damaged && twoPages.visited < 20);
    CHECK(twoPages.rows.size() == 1 && twoPages.rows[0].cells[0].text.size() > 1100 && twoPages.rows[0].cells[0].text.size() < 1300);
    auto stop = clean;
    putBE(stop, startOf(first), 0, 4);                          // the chain ends after one page
    expectCut("early end", stop);
    for (const uint32_t target : {pages + 1, 0x7fffffffu, 0xffffffffu}) {
        auto dangling = clean;
        putBE(dangling, startOf(first), target, 4);
        expectCut("next page outside the file", dangling);
    }

    // The pointer stored in the cell itself: without a usable first overflow page the row is unreadable.
    for (const uint32_t target : {0u, pages + 1, 0xffffffffu}) {
        auto headless = clean;
        putBE(headless, pointer, target, 4);
        const auto f = fetch(headless, L"t");
        EQ(f.rows.size(), 0u);
        CHECK(f.damaged);
    }
}

EVE_TEST(data_hostile_b_tree_depth_is_limited) {
    for (const size_t levels : {size_t(0), size_t(1), size_t(39), size_t(40)}) {
        const auto f = fetch(chain(levels), L"t");
        EQ(f.rows.size(), 1u);
        EQ(f.rows[0].rowid, 7);
        CHECK(!f.damaged);
        const auto db = readDb(chain(levels));
        EQ(tableOf(db, L"t").rows, 1u);
        CHECK(tableOf(db, L"t").exact);
    }
    // One level more, and a chain of thousands of pages that would overflow the stack of a recursive walker.
    for (const size_t levels : {size_t(41), size_t(42), size_t(3000)}) {
        const auto file = chain(levels);
        const auto f = fetch(file, L"t");
        EQ(f.rows.size(), 0u);
        CHECK(f.damaged);
        CHECK(f.visited < 100u);
        const auto db = readDb(file);
        CHECK(db.partial);
        CHECK(!tableOf(db, L"t").counted);
        (void)eve::data::sqliteReport(db, english(), 120);
    }
}

EVE_TEST(data_hostile_page_numbers_outside_the_file_are_skipped) {
    const auto clean = numbered(pageBytes, 4000);
    const auto info = readDb(clean);
    const uint32_t root = tableOf(info, L"t").rootPage, pages = info.header.pages;
    const size_t cells = cellsOn(clean, root);
    CHECK(cells >= 3);
    const int64_t lostMiddle = keyOf(clean, root, 1) - keyOf(clean, root, 0), lostRight = 4000 - keyOf(clean, root, cells - 1);

    for (const uint32_t target : {0u, pages + 1, 0x7fffffffu, 0xffffffffu}) {
        auto file = clean;
        setChild(file, pageBytes, root, 1, target);
        const auto f = fetch(file, L"t");
        CHECK(f.damaged);
        CHECK(ascending(f.ids()));
        EQ(f.rows.size(), size_t(4000 - lostMiddle));
        EQ(f.rows.front().rowid, 1);
        EQ(f.rows.back().rowid, 4000);

        auto right = clean;
        setChild(right, pageBytes, root, cells, target);
        const auto r = fetch(right, L"t");
        CHECK(r.damaged);
        EQ(r.rows.size(), size_t(4000 - lostRight));
        EQ(r.rows.back().rowid, 4000 - lostRight);
    }

    // Root pages in the schema: beyond the file, zero, the schema page itself and the page of an index.
    Db db(pageBytes);
    db.addTable("good", "CREATE TABLE good(a)", {{1, {I(1)}}, {2, {I(2)}}});
    db.addEntry("table", "beyond", "beyond", 999, "CREATE TABLE beyond(a)");
    db.addEntry("table", "huge", "huge", 0xffffffffu, "CREATE TABLE huge(a)");
    db.addEntry("table", "zero", "zero", 0, "CREATE TABLE zero(a)");
    db.addEntry("table", "self", "self", 1, "CREATE TABLE self(a)");
    db.addIndex("i", "good", "CREATE INDEX i ON good(a)", {{I(1)}, {I(2)}});
    const auto indexRoot = db.pageCount();
    db.addEntry("table", "wrongKind", "wrongKind", indexRoot, "CREATE TABLE wrongKind(a)");
    const auto file = db.finish();
    const auto read = readDb(file);
    EQ(tableOf(read, L"good").rows, 2u);
    CHECK(tableOf(read, L"good").exact);
    for (const auto* name : {L"beyond", L"huge", L"wrongKind"}) {
        CHECK(!tableOf(read, name).counted);
        EQ(fetch(file, name).rows.size(), 0u);
        CHECK(fetch(file, name).damaged);
    }
    CHECK(read.partial);
    EQ(fetch(file, L"zero").rows.size(), 0u);
    (void)eve::data::sqliteReport(read, english(), 120);
    (void)eve::data::sqliteProperties(read, english());
}

// ---- Lying cells -----------------------------------------------------------------------------------------------
EVE_TEST(data_hostile_lying_varints_and_sizes_are_rejected) {
    const auto& ok = fineRecord();
    expectRows("clean", evil({goodCell(1), goodCell(2)}), 2, false);

    // declared payloads no file could hold
    expectRows("payload 2^62", evil({goodCell(1), cellOf(1ull << 62, 2, ok)}), 1, true);
    expectRows("payload 1 GB", evil({goodCell(1), cellOf(1ull << 30, 2, ok)}), 1, true);
    expectRows("payload 2^64-1", evil({goodCell(1), cellOf(~0ull, 2, ok)}), 1, true);

    // records whose own header lies
    Buffer bomb;
    varintTo(bomb, 1ull << 40);
    bomb.push_back(by(1));
    bomb.push_back(by(7));
    expectRows("header size 2^40", evil({goodCell(1), cellOf(bomb.size(), 2, bomb)}), 1, true);
    const Buffer zero{by(0), by(1), by(7)};
    expectRows("header size 0", evil({goodCell(1), cellOf(zero.size(), 2, zero)}), 1, true);
    const Buffer beyond{by(9), by(1), by(7)};
    expectRows("header longer than the record", evil({goodCell(1), cellOf(beyond.size(), 2, beyond)}), 1, true);

    // A field that promises more than the record holds: the fields before it survive.
    const auto partial = rawRecord({1, (1ull << 60) + 13}, Buffer{by(5)});
    expectRows("text of 2^59 bytes", evil({goodCell(1), cellOf(partial.size(), 2, partial)}), 2, true);
    const auto reserved = rawRecord({1, 10}, Buffer{by(5)});
    expectRows("reserved serial type 10", evil({goodCell(1), cellOf(reserved.size(), 2, reserved)}), 2, true);
    const auto eleven = rawRecord({1, 11}, Buffer{by(5)});
    expectRows("reserved serial type 11", evil({goodCell(1), cellOf(eleven.size(), 2, eleven)}), 2, true);
    const auto blob = rawRecord({1, (1ull << 41) + 12}, Buffer{by(5)});
    expectRows("blob of 2^40 bytes", evil({goodCell(1), cellOf(blob.size(), 2, blob)}), 2, true);
    const auto first = fetch(evil({cellOf(partial.size(), 2, partial)}), L"evil");
    EQ(first.rows.size(), 1u);
    EQ(first.rows[0].cells.size(), 2u);
    EQ(first.rows[0].cells[0].integer, 5);
    CHECK(first.rows[0].cells[1].kind == dsq::Value::Kind::null);

    // an enormous rowid is just a negative one
    const auto negative = fetch(evil({goodCell(1), cellOf(ok.size(), 1ull << 63, ok)}), L"evil");
    EQ(negative.rows.size(), 2u);
    EQ(negative.rows[1].rowid, std::numeric_limits<int64_t>::min());
    CHECK(!negative.damaged);
    const auto maximal = fetch(evil({cellOf(ok.size(), ~0ull, ok)}), L"evil");
    EQ(maximal.rows.size(), 1u);
    EQ(maximal.rows[0].rowid, -1);

    // 5,000 constant columns cost no body: only the first 64 are decoded
    const auto wide = rawRecord(std::vector<uint64_t>(5000, 9));
    const auto columns = fetch(evil({cellOf(wide.size(), 1, wide)}, {}, 0x0d, 65536), L"evil");
    EQ(columns.rows.size(), 1u);
    EQ(columns.rows[0].cells.size(), 64u);
    for (const auto& cell : columns.rows[0].cells) {
        CHECK(cell.kind == dsq::Value::Kind::integer);
        EQ(cell.integer, 1);
    }
    CHECK(!columns.damaged);
}

EVE_TEST(data_hostile_cell_pointers_outside_their_cells_are_rejected) {
    const std::vector<Buffer> three{goodCell(1), goodCell(2), goodCell(3)};
    const auto pointerTo = [](size_t index, uint32_t value) {
        return [=](Buffer& page) { putBE(page, 8 + 2 * index, value, 2); };
    };
    expectRows("clean", evil(three), 3, false);
    expectRows("pointer 0 (the page header)", evil(three, pointerTo(1, 0)), 2, true);
    expectRows("pointer into the pointer array", evil(three, pointerTo(1, 10)), 2, true);
    expectRows("pointer just below the array's end", evil(three, pointerTo(1, 13)), 2, true);
    expectRows("pointer at the end of the page", evil(three, pointerTo(1, pageBytes)), 2, true);
    expectRows("pointer at the last byte", evil(three, pointerTo(1, pageBytes - 1)), 2, true);

    // Several pointers to one cell are not an error: the same row is simply listed twice.
    const auto aimed = [&](size_t from, size_t to) {
        return [=](Buffer& page) { putBE(page, 8 + 2 * from, be(page, 8 + 2 * to, 2), 2); };
    };
    expectRows("two pointers, one cell", evil(three, aimed(1, 0)), 3, false);
    const auto shared = fetch(evil(three, aimed(1, 0)), L"evil");
    EQ(shared.rows[0].rowid, shared.rows[1].rowid);

    // Pointers into the middle of cells decode to something or nothing; either way the read ends.
    for (uint32_t shift = 1; shift < 12; ++shift) {
        const auto slid = [=](Buffer& page) { putBE(page, 8 + 2, be(page, 8, 2) + shift, 2); };
        const auto f = fetch(evil(three, slid), L"evil");
        CHECK(f.rows.size() <= 3 && f.visited < 10);
    }

    // node headers
    const auto count = [](uint32_t value) { return [=](Buffer& page) { putBE(page, 3, value, 2); }; };
    expectRows("65535 cells", evil(three, count(0xffff)), 0, true);
    expectRows("100 cells, 97 of them empty pointers", evil(three, count(100)), 3, true);
    expectRows("255 cells: the pointer array outgrows a 512-byte page", evil(three, count(255)), 0, true);
    expectRows("one cell too many", evil(three, count(4)), 3, true);
    expectRows("no cells", evil(three, count(0)), 0, false);
    const auto kind = [](uint8_t value) { return [=](Buffer& page) { page[0] = by(value); }; };
    for (const int type : {0x00, 0x02, 0x0a, 0x0f, 0xff})
        expectRows(std::format("page type {:#04x}", type).c_str(), evil(three, kind(static_cast<uint8_t>(type))), 0, true);

    // interior pages: a right-most child that is the page itself, and one cell whose child is the page itself
    expectRows("interior, right-most child is itself", evil({}, [](Buffer& page) { putBE(page, 8, 2, 4); }, 0x05), 0, true);
    expectRows("interior cell to itself", evil({Db::interiorCell(2, 10)}, [](Buffer& page) { putBE(page, 8, 2, 4); }, 0x05), 0, true);
    expectRows("interior without children", evil({}, {}, 0x05), 0, true);
}

EVE_TEST(data_hostile_sqlite_master_with_the_wrong_types_is_read_tolerantly) {
    const std::vector<Row> entries{
        {I(5), N(), I(9), I(7), R(1.5)},                                        // type, name, table, and SQL of the wrong kinds
        {T("table"), T("a"), T("a"), T("2"), T("CREATE TABLE a(x)")},           // root page as text
        {T("table"), T("b"), T("b"), I(-1), T("CREATE TABLE b(x)")},
        {T("table"), T("c"), T("c"), I(1ll << 40), T("CREATE TABLE c(x)")},
        {T("table"), T("d"), T("d"), R(2.5), N()},                              // real root page, no SQL
        {T("table"), T("e"), T("e"), I(0), T("CREATE VIRTUAL TABLE e USING fts5(x)")},
        {T("view"), T(std::string(40000, 'v')), T("v"), I(0), T("CREATE VIEW v AS SELECT 1")},
        {T("index"), T("i"), T("zzz"), I(2), T("CREATE INDEX i ON zzz(")},      // truncated SQL, unknown table
        {T("trigger"), T("g"), T("a"), I(0), T("CREATE TRIGGER g")},
        {T("table"), B("blob"), T("f"), N(), N()},                              // a BLOB where the name should be
        {T("table"), T("short")},                                               // too few fields
        {},                                                                     // an empty record
    };
    const auto file = schemaOf(entries, 65536);
    const auto db = readDb(file);
    EQ(db.objects.size(), 10u);
    EQ(db.tables, 6u);
    EQ(db.views, 1u);
    EQ(db.indexes, 1u);
    EQ(db.triggers, 1u);
    CHECK(db.partial);                  // two records could not be read at all
    EQ(db.objects[0].rootPage, 7u);
    CHECK(db.objects[0].kind == dsq::Object::Kind::other);
    for (const auto* name : {L"a", L"b", L"c", L"d"}) EQ(tableOf(db, name).rootPage, 0u);
    CHECK(tableOf(db, L"e").virtualTable);
    EQ(tableOf(db, L"e").module, L"fts5");
    EQ(db.find(std::wstring(32768, L'v'), dsq::Object::Kind::view) != nullptr, true);     // names are kept to 32,768 characters
    EQ(db.find(L"i", dsq::Object::Kind::index)->table, L"zzz");
    EQ(db.rows, 0u);
    (void)eve::data::sqliteReport(db, english(), 120);
    (void)eve::data::sqliteReport(db, french(), 40);
    auto doc = open(".sqlite", file);
    (void)propertiesOf(doc);
    if (auto page = doc.handler->render_preview_page(doc, 256, 0)) validate(page->bitmap, 256);
}

EVE_TEST(data_hostile_a_header_that_declares_more_pages_than_the_file_has) {
    const auto clean = numbered(pageBytes, 400);
    const uint32_t real = static_cast<uint32_t>(clean.size() / pageBytes);
    const auto mentions = [](const dv::Report& report, std::string_view text) {
        return std::ranges::any_of(flat(report), [&](const std::string& line) { return line.find(text) != std::string::npos; });
    };

    auto lying = clean;
    putBE(lying, 28, 0xffffffffu, 4);           // the change counters at offsets 24 and 92 still agree: the count is trusted
    const auto db = readDb(lying);
    EQ(db.header.pages, 0xffffffffu);
    EQ(db.header.available, real);
    CHECK(db.header.truncated);
    CHECK(db.partial);
    EQ(tableOf(db, L"t").rows, 400u);           // the rows themselves are unharmed
    CHECK(mentions(eve::data::sqliteReport(db, english(), 120), "The file is shorter than its header declares"));
    CHECK(mentions(eve::data::sqliteReport(db, french(), 120), "Le fichier est plus court que"));

    auto stale = lying;                          // counters that disagree: the header count is stale and ignored
    putBE(stale, 92, 7, 4);
    const auto ignored = readDb(stale);
    EQ(ignored.header.pages, real);
    CHECK(!ignored.header.truncated);
    CHECK(!ignored.partial);

    auto fewer = clean;                          // a header that claims less than the file holds: no effect on reading
    putBE(fewer, 28, 2, 4);
    const auto less = readDb(fewer);
    EQ(less.header.pages, 2u);
    CHECK(!less.header.truncated);
    EQ(tableOf(less, L"t").rows, 400u);
    CHECK(tableOf(less, L"t").exact);

    auto huge = clean;                           // 64 KiB pages on a 20 KB file: not a single whole page
    putBE(huge, 16, 1, 2);
    const auto none = readDb(huge);
    EQ(none.header.pageSize, 65536u);
    EQ(none.header.available, 0u);
    CHECK(none.header.truncated);
    CHECK(none.partial);
    CHECK(none.objects.empty());
    (void)eve::data::sqliteReport(none, english(), 120);
}

// ---- Gigabytes on paper ----------------------------------------------------------------------------------------
EVE_TEST(data_hostile_a_gigabyte_value_is_read_by_its_head_only) {
    constexpr uint32_t span = pageBytes - 4;
    constexpr uint64_t length = 1ull << 30;
    const uint64_t type = length * 2 + 12;                      // BLOB of `length` bytes
    Buffer header;
    varintTo(header, 1 + varintLength(type));
    varintTo(header, type);
    const uint64_t payload = header.size() + length;
    const uint64_t M = (pageBytes - 12) * 32 / 255 - 23, X = pageBytes - 35, K = M + (payload - M) % span;
    const uint64_t local = K <= X ? K : M, total = 2 + (payload - local + span - 1) / span;

    Db schema(pageBytes);
    schema.addEntry("table", "big", "big", 2, "CREATE TABLE big(b BLOB)");
    auto head = schema.finish();
    putBE(head, 28, total, 4);
    Buffer cell;
    varintTo(cell, payload);
    varintTo(cell, 1);
    cell.insert(cell.end(), header.begin(), header.end());
    cell.resize(cell.size() + (local - header.size()), std::byte{0xab});
    beTo(cell, 3, 4);
    const auto leaf = Db(pageBytes).layout(0x0d, {cell});
    const auto stream = std::make_shared<PagedStream>(pageBytes, total, [=](uint32_t no) -> Buffer {
        if (no == 1) return head;
        if (no == 2) return leaf;
        Buffer page(pageBytes, std::byte{0xab});
        putBE(page, 0, no < total ? no + 1 : 0, 4);
        return page;
    });
    CHECK(stream->size() > 1'000'000'000ull);

    const auto db = readStream(*stream);
    const auto& t = tableOf(db, L"big");
    EQ(t.rows, 1u);
    CHECK(t.exact);
    EQ(t.sample.size(), 1u);
    const auto& v = t.sample[0].cells[0];
    CHECK(v.kind == dsq::Value::Kind::blob);
    EQ(v.size, length);
    CHECK(v.cut);
    EQ(v.bytes.size(), 16u);
    CHECK(db.visited < 400u);               // the 96 KiB cap on assembled payloads: about 190 overflow pages
    CHECK(stream->reads < 20u);
    const auto lines = flat(eve::data::sqliteReport(db, english(), 120));
    CHECK(std::ranges::any_of(lines, [](const std::string& l) { return l.find("BLOB (1,073,741,824 bytes)") != std::string::npos; }));
}

EVE_TEST(data_hostile_a_table_of_gigabytes_is_estimated_within_the_page_budget) {
    const auto stream = hugeTable(200);                         // 40,202 pages: twice the budget, 165 MB that is never allocated
    const auto start = Clock::now();
    const auto db = take(dsq::read(*stream, dsq::Options{}));   // production limits, clock included
    CHECK(Clock::now() - start < 10s);
    const auto& t = tableOf(db, L"big");
    EQ(t.rows, 120000u);                    // three rows on each of 200 x 200 leaves, found on the leftmost path
    CHECK(!t.exact);
    CHECK(t.counted);
    CHECK(db.approximate);
    CHECK(db.visited <= 20000u);
    CHECK(stream->reads < 50u);

    auto doc = openStream(".sqlite", stream);
    EQ(detail(propertiesOf(doc), L"Rows")[0], L'~');
}

EVE_TEST(data_hostile_page_budget_edges) {
    {   // 138 x 138 leaves: the exact count only just fits the 20,000-page budget
        const auto stream = hugeTable(138);
        const auto db = readStream(*stream);
        const auto& t = tableOf(db, L"big");
        EQ(t.rows, 138u * 138u * 3u);
        CHECK(t.exact);
        CHECK(!db.approximate);
        CHECK(db.visited <= 20000u);
        CHECK(db.visited >= 138u * 138u);
    }
    {   // 150 x 150: the census would not fit, so the leftmost-path estimate stays and is marked approximate
        const auto stream = hugeTable(150);
        const auto db = readStream(*stream);
        const auto& t = tableOf(db, L"big");
        EQ(t.rows, 150u * 150u * 3u);
        CHECK(!t.exact);
        CHECK(db.approximate);
        CHECK(db.visited < 50u);
    }
    {   // a page budget of 500 pages: the same 138 x 138 table can only be estimated
        auto options = steady();
        options.pages = 500;
        const auto stream = hugeTable(138);
        const auto db = readStream(*stream, options);
        CHECK(!tableOf(db, L"big").exact);
        CHECK(db.visited <= 500u);
    }
}

EVE_TEST(data_hostile_billions_of_declared_rows_stay_approximate_and_sane) {
    // 64 KiB pages: 1,000 x 1,000 leaves of 5,000 rows is 5 billion rows on 65 GB that exist only on paper.
    const auto stream = hugeTable(1000, 5000, 65536);
    CHECK(stream->size() > 60ull * 1000 * 1000 * 1000);
    const auto start = Clock::now();
    const auto db = take(dsq::read(*stream, dsq::Options{}));
    CHECK(Clock::now() - start < 10s);
    const auto& t = tableOf(db, L"big");
    EQ(t.rows, 5'000'000'000ull);
    CHECK(t.rows > 0xffffffffull);
    CHECK(!t.exact);
    CHECK(db.approximate);
    CHECK(db.visited < 100u);
    EQ(t.sample.size(), 25u);
    EQ(t.sample[24].rowid, 25);

    const auto report = eve::data::sqliteReport(db, english(), 120);
    const auto lines = flat(report);
    CHECK(std::ranges::any_of(lines, [](const std::string& l) { return l.find("5,000,000,000") != std::string::npos; }));
    const auto p = eve::data::sqliteProperties(db, english());
    EQ(detail(p, L"Rows"), L"~5,000,000,000");
    EQ(detail(eve::data::sqliteProperties(db, french()), L"Lignes"), L"~5\u00a0000\u00a0000\u00a0000");
}

EVE_TEST(data_hostile_row_counts_saturate_instead_of_wrapping) {
    // 300 tables rooted at the same three-level tree whose every interior page claims 32,000 children and whose leaf
    // claims 30,000 rows: each estimate is about 3e16 rows, and their sum would exceed 2^64.
    constexpr uint32_t size = 65536;
    Db db(size);
    const auto a = db.alloc(), b = db.alloc(), c = db.alloc(), leaf = db.alloc();
    const auto claim = [&](uint32_t no, uint8_t type, uint32_t child) {
        std::vector<Buffer> cells;
        if (type == 0x05) cells.push_back(Db::interiorCell(child, 10));
        else cells.push_back(Db::leafCell(1, record({I(1)})));
        db.page(no) = db.layout(type, cells, type == 0x05 ? child : 0);
        putBE(db.page(no), 3, type == 0x05 ? 32000 : 30000, 2);
    };
    claim(a, 0x05, b);
    claim(b, 0x05, c);
    claim(c, 0x05, leaf);
    claim(leaf, 0x0d, 0);
    for (int i = 0; i < 300; ++i) db.addEntry("table", std::format("t{}", i), std::format("t{}", i), a, std::format("CREATE TABLE t{}(a)", i));
    const auto file = db.finish();

    const auto read = readDb(file);
    EQ(read.tables, 300u);
    CHECK(read.approximate);
    CHECK(read.rows <= (1ull << 62));
    CHECK(read.rows > 1'000'000'000'000'000'000ull);
    uint64_t estimated = 0;
    for (const auto& t : read.objects) estimated += t.rows;
    CHECK(estimated > 0);
    (void)eve::data::sqliteReport(read, english(), 120);
    EQ(detail(eve::data::sqliteProperties(read, english()), L"Rows").front(), L'~');
}

EVE_TEST(data_hostile_the_clock_is_obeyed_on_slow_storage) {
    const auto file = numbered(pageBytes, 25000);
    SlowStream stream(file, 40ms);
    const auto start = Clock::now();
    const auto db = take(dsq::read(stream, dsq::Options{}));   // 300 ms
    const auto took = Clock::now() - start;
    CHECK(took < 2s);
    CHECK(db.partial);
    CHECK(!tableOf(db, L"t").exact);
    CHECK(stream.reads < 40u);
    CHECK(stream.requested < file.size());
    CHECK(!tableOf(db, L"t").sample.empty());

    // and with a generous clock the same storage gives the exact count
    SlowStream quick(file, 0ms);
    const auto exact = readStream(quick);
    EQ(tableOf(exact, L"t").rows, 25000u);
    CHECK(tableOf(exact, L"t").exact);
}

// ---- Truncation ------------------------------------------------------------------------------------------------
EVE_TEST(data_hostile_truncated_databases_never_yield_wrong_rows) {
    const auto clean = numbered(pageBytes, 1500);
    std::map<int64_t, std::vector<std::wstring>> full;
    for (const auto& row : fetch(clean, L"t").rows) full[row.rowid] = texts(row);
    EQ(full.size(), 1500u);

    std::vector<size_t> cuts;
    for (size_t i = 0; i <= 16; ++i) cuts.push_back(clean.size() * i / 16);
    for (uint32_t no = 1; no <= 20; ++no)
        for (const size_t delta : {size_t(0), size_t(1)}) {
            cuts.push_back(no * pageBytes - delta);
            cuts.push_back(no * pageBytes + delta);
        }
    const auto pages = clean.size() / pageBytes;
    for (size_t no = pages - 8; no < pages; ++no) cuts.push_back(no * pageBytes);     // the interior pages at the end

    for (const size_t cut : cuts) {
        if (!cut) continue;
        const Buffer part(clean.begin(), clean.begin() + static_cast<ptrdiff_t>(cut));
        const auto stream = memory(part);
        const auto result = dsq::read(*stream, steady());
        if (!result) {
            CHECK(!result.error().message.empty());
            continue;
        }
        CHECK(result->visited <= 20000u);
        if (cut < clean.size() && cut >= pageBytes) CHECK(result->header.truncated);
        const auto f = fetch(part, L"t");
        CHECK(ascending(f.ids()));
        for (const auto& row : f.rows) {
            const auto it = full.find(row.rowid);
            if (it == full.end() || it->second != texts(row))
                throw std::runtime_error(std::format("cut at {}: row {} differs from the complete file", cut, row.rowid));
        }
        (void)eve::data::sqliteReport(*result, english(), 80);
    }
}

EVE_TEST(data_hostile_truncated_databases_with_overflow_pages_end_cleanly) {
    for (const auto& [size, encoding] : {std::pair{512u, 1u}, std::pair{1024u, 2u}, std::pair{4096u, 3u}}) {
        const auto file = rich(size, encoding);
        std::vector<size_t> cuts;
        for (size_t i = 0; i <= 16; ++i) cuts.push_back(file.size() * i / 16);
        for (size_t no = 1; no <= 12; ++no) {
            cuts.push_back(no * size - 1);
            cuts.push_back(no * size + 1);
        }
        for (const size_t cut : cuts) {
            if (!cut || cut > file.size()) continue;
            const Buffer part(file.begin(), file.begin() + static_cast<ptrdiff_t>(cut));
            const auto stream = memory(part);
            const auto result = dsq::read(*stream, steady());
            if (!result) {
                CHECK(!result.error().message.empty());
                continue;
            }
            CHECK(result->visited <= 20000u);
            if (cut < file.size() && cut >= size) CHECK(result->partial);
            (void)eve::data::sqliteReport(*result, english(), 100);
            for (const auto& t : result->objects) {
                if (t.kind != dsq::Object::Kind::table) continue;
                const auto f = fetch(part, t.name);
                if (t.withoutRowid) continue;
                CHECK(ascending(f.ids()));
            }
        }
    }
}

// ---- Fuzz ------------------------------------------------------------------------------------------------------
namespace {
// Damage aimed at the structures the walker trusts: types, counts, cell pointers, page numbers and whole pages.
class Chaos {
public:
    Chaos(uint32_t pageSize, uint64_t seed) : size_(pageSize), rng_(seed) {}
    uint64_t below(uint64_t n) { return n ? rng_() % n : 0; }
    void strike(Buffer& file) {
        const uint32_t pages = static_cast<uint32_t>(file.size() / size_);
        if (pages < 2) return;
        const uint32_t no = static_cast<uint32_t>(below(pages)) + 1;
        const size_t page = size_t(no - 1) * size_, base = page + (no == 1 ? 100 : 0);
        const auto store = [&](size_t at, uint64_t value, size_t n) {
            if (at + n <= file.size()) putBE(file, at, value, n);
        };
        switch (below(13)) {
        case 0: file[page + below(size_)] ^= by(uint64_t{1} << below(8)); break;
        case 1: file[page + below(size_)] = by(rng_()); break;
        case 2: {
            static constexpr uint8_t types[]{0x00, 0x02, 0x05, 0x0a, 0x0d, 0xff};
            file[base] = by(types[below(6)]);
            break;
        }
        case 3: {
            static constexpr uint32_t counts[]{0, 1, 2, 255, 1000, 0xffff};
            store(base + 3, counts[below(6)], 2);
            break;
        }
        case 4: store(base + 5, below(1 << 16), 2); break;
        case 5: {
            const uint32_t values[]{0, 8, 12, size_ - 1, size_, static_cast<uint32_t>(below(size_))};
            store(base + 8 + 2 * below(8), values[below(6)], 2);
            break;
        }
        case 6: {
            const uint32_t numbers[]{0, 1, no, pages, pages + 1, 0xffffffffu, static_cast<uint32_t>(below(pages)) + 1};
            store(page + 4 * below(size_ / 4), numbers[below(7)], 4);
            break;
        }
        case 7: {
            const size_t at = page + below(size_ - 9);
            for (size_t i = 0; i < 9; ++i) file[at + i] = std::byte{0xff};
            break;
        }
        case 8: {
            const size_t from = size_t(below(pages)) * size_;
            if (from != page) std::copy_n(file.begin() + static_cast<ptrdiff_t>(from), size_, file.begin() + static_cast<ptrdiff_t>(page));
            break;
        }
        case 9: {
            const size_t other = size_t(below(pages)) * size_;
            if (other != page)
                std::swap_ranges(file.begin() + static_cast<ptrdiff_t>(page), file.begin() + static_cast<ptrdiff_t>(page + size_),
                                 file.begin() + static_cast<ptrdiff_t>(other));
            break;
        }
        case 10: file.resize(100 + below(file.size() - 100)); break;
        case 11: std::fill_n(file.begin() + static_cast<ptrdiff_t>(page), size_, std::byte{0}); break;
        default: store(base, below(1ull << 32), 4); break;
        }
    }
private:
    uint32_t size_;
    std::mt19937_64 rng_;
};

// Reads everything the viewer would (and more) from `file`; returns whether the header was accepted.
bool exercise(const Buffer& file, bool& partial) {
    const auto stream = memory(file);
    dsq::Options options;
    options.time = 150ms;
    const auto start = Clock::now();
    bool accepted = false;
    if (auto result = dsq::read(*stream, options)) {
        accepted = true;
        partial = result->partial;
        CHECK(result->visited <= options.pages);
        (void)eve::data::sqliteReport(*result, english(), 100);
        (void)eve::data::sqliteProperties(*result, english());
    }
    dsq::Reader reader(*stream, options);
    if (reader.open()) {
        dsq::Database db;
        reader.schema(db);
        for (const auto& object : db.objects) {
            size_t n = 0;
            reader.rows(object, {}, [&](const dsq::Row&) { return ++n < 5000; });
        }
        CHECK(reader.visited() <= options.pages);
    }
    CHECK(Clock::now() - start < 3s);
    return accepted;
}
}

EVE_TEST(data_hostile_walker_fuzz_5000_rounds) {
    const std::vector<std::pair<uint32_t, Buffer>> bases{
        {pageBytes, numbered(pageBytes, 300)},
        {pageBytes, rich(pageBytes, 1)},
        {1024, rich(1024, 2)},
    };
    constexpr int rounds = 5000;
    int accepted = 0, partial = 0;
    for (int round = 0; round < rounds; ++round) {
        const auto& [size, original] = bases[static_cast<size_t>(round) % bases.size()];
        Chaos chaos(size, 0x5eed0000ull + static_cast<uint64_t>(round));
        auto file = original;
        for (uint64_t hits = 1 + chaos.below(3); hits--;) chaos.strike(file);
        bool hurt = false;
        if (exercise(file, hurt)) {
            ++accepted;
            partial += hurt;
        }
    }
    // the damage must reach the walker in most rounds, and be noticed at least sometimes
    CHECK(accepted > rounds / 2);
    CHECK(partial > rounds / 20);
}
