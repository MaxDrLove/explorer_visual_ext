#include "data_present.h"
#include "tools.h"
#include <charconv>
#include <cmath>

namespace eve::data {
namespace {
using sqlite::Database;
using sqlite::Object;
using sqlite::Value;
using view::Line;

constexpr size_t overviewLimit = 200, listLimit = 60, columnLimit = 200, nameLimit = 40;

std::wstring realText(double v) {
    if (std::isnan(v)) return L"NaN";
    if (std::isinf(v)) return v < 0 ? L"-Inf" : L"Inf";
    std::array<char, 48> buffer{};
    std::string text(buffer.data(), std::to_chars(buffer.data(), buffer.data() + buffer.size(), v).ptr);
    if (text.find_first_of(".eE") == std::string::npos) text += ".0";
    return {text.begin(), text.end()};
}
std::wstring clipped(std::wstring_view s, size_t limit) {
    return s.size() <= limit ? std::wstring(s) : std::wstring(s.substr(0, limit - 1)) + L"…";
}
std::wstring_view blobKind(const Buffer& b) {
    const auto starts = [&](std::string_view magic, size_t at = 0) {
        return b.size() >= at + magic.size() && chars(Bytes(b).subspan(at, magic.size())) == magic;
    };
    if (starts("\x89PNG")) return L"PNG";
    if (starts("\xff\xd8\xff")) return L"JPEG";
    if (starts("GIF8")) return L"GIF";
    if (starts("RIFF") && starts("WEBP", 8)) return L"WebP";
    if (starts("\x1f\x8b")) return L"gzip";
    if (starts("PK\x03\x04")) return L"ZIP";
    if (starts("%PDF")) return L"PDF";
    if (starts("SQLite format 3")) return L"SQLite";
    return {};
}
std::wstring blobText(const Value& v, const Language& language) {
    if (v.size <= 8 && v.bytes.size() == v.size) {
        std::wstring hex = L"x'";
        for (const auto b : v.bytes) hex += std::format(L"{:02x}", std::to_integer<unsigned>(b));
        return hex + L"'";
    }
    const auto size = view::counted(v.size, L"byte", L"bytes", language);
    const auto kind = blobKind(v.bytes);
    return kind.empty() ? std::format(L"BLOB ({})", size) : std::format(L"BLOB ({}, {})", kind, size);
}
std::wstring_view encodingName(uint32_t encoding) noexcept {
    return encoding == sqlite::utf16le ? L"UTF-16le" : encoding == sqlite::utf16be ? L"UTF-16be" : L"UTF-8";
}
std::wstring versionText(uint32_t number) {
    return std::format(L"SQLite {}.{}.{}", number / 1000000, number / 1000 % 1000, number % 1000);
}
bool listed(const Object& t) noexcept { return t.plain() || t.virtualTable; }

std::wstring rowsText(const Object& t, const Language& language) {
    if (!t.counted) return {};
    return std::format(L"{}{}", t.exact ? L"" : L"~", view::counted(t.rows, L"row", L"rows", language));
}
std::wstring summary(const Database& db, const Language& language) {
    size_t tables = 0;
    for (const auto& o : db.objects) tables += o.kind == Object::Kind::table && listed(o);
    return std::format(L"{} · {}{}", view::counted(tables, L"table", L"tables", language), db.approximate ? L"~" : L"",
                       view::counted(db.rows, L"row", L"rows", language));
}

// The declared columns as "name TYPE flags · ..." paragraphs wrapped to the line width.
void describeColumns(const Object& t, size_t chars, std::vector<Line>& out) {
    const size_t room = chars > 6 ? chars - 2 : 4;
    Line current = view::note({}, Typesetter::plain, 1);
    size_t used = 0;
    const auto flush = [&] {
        if (!current.text.empty()) out.push_back(std::move(current));
        current = view::note({}, Typesetter::plain, 1);
        used = 0;
    };
    const auto span = [&](size_t start, size_t length, syntax::Kind kind) {
        if (length) current.spans.push_back({static_cast<uint32_t>(start), static_cast<uint32_t>(length), kind});
    };
    for (size_t i = 0; i < t.columns.size(); ++i) {
        const auto& c = t.columns[i];
        std::wstring flags;
        const auto flag = [&](bool on, const wchar_t* text) {
            if (on) flags += (flags.empty() ? L"" : L" ") + std::wstring(text);
        };
        flag(c.primaryKey, L"PK");
        flag(c.notNull, L"NOT NULL");
        flag(c.unique, L"UNIQUE");
        flag(c.generated, L"GENERATED");
        const auto name = clipped(c.name, nameLimit), type = clipped(c.type, nameLimit);
        const size_t length = name.size() + (type.empty() ? 0 : 1 + type.size()) + (flags.empty() ? 0 : 1 + flags.size());
        if (used && used + 3 + length > room) flush();
        if (used) {
            current.text += L" · ";
            used += 3;
        }
        size_t at = current.text.size();
        current.text += name;
        span(at, name.size(), syntax::Kind::property);
        if (!type.empty()) {
            current.text += L' ';
            at = current.text.size();
            current.text += type;
            span(at, type.size(), syntax::Kind::type);
        }
        if (!flags.empty()) {
            current.text += L' ';
            at = current.text.size();
            current.text += flags;
            span(at, flags.size(), syntax::Kind::keyword);
        }
        used += length;
        if (i + 1 == columnLimit && t.columns.size() > columnLimit) {
            current.text += L" · …";
            break;
        }
    }
    flush();
}

void tableSection(const Object& t, const Language& language, size_t chars, uint32_t grid, std::vector<Line>& out) {
    std::wstring aside = rowsText(t, language);
    const auto add = [&](std::wstring text) {
        if (!aside.empty()) aside += L" · ";
        aside += text;
    };
    size_t width = t.columns.size();
    for (const auto& r : t.sample) width = std::max(width, r.cells.size());
    add(view::counted(width, L"column", L"columns", language));
    if (t.withoutRowid) add(L"WITHOUT ROWID");
    if (t.strict) add(L"STRICT");
    out.push_back(view::heading(t.name, aside));
    describeColumns(t, chars, out);

    if (t.sample.empty()) {
        out.push_back(view::note(std::wstring(language.text(t.counted && t.rows == 0 ? L"No rows" : L"Rows not shown")),
                                 Typesetter::faint, 1));
        out.push_back(view::gap());
        return;
    }
    std::vector<bool> numeric(width, true);
    std::vector<bool> seen(width, false);
    for (const auto& r : t.sample)
        for (size_t c = 0; c < width && c < r.cells.size(); ++c) {
            const auto kind = r.cells[c].kind;
            if (kind == Value::Kind::null) continue;
            seen[c] = true;
            if (kind != Value::Kind::integer && kind != Value::Kind::real) numeric[c] = false;
        }
    Line head{.kind = Line::Kind::head, .indent = 1, .grid = grid};
    for (size_t c = 0; c < width; ++c)
        head.cells.push_back({c < t.columns.size() ? clipped(t.columns[c].name, nameLimit) : L"?",
                              Typesetter::property, numeric[c] && seen[c]});
    out.push_back(std::move(head));
    bool stripe = false;
    for (const auto& r : t.sample) {
        Line row{.kind = Line::Kind::row, .indent = 1, .grid = grid, .stripe = stripe};
        stripe = !stripe;
        for (size_t c = 0; c < width; ++c) {
            const bool computed = c < t.columns.size() && t.columns[c].generated && !t.columns[c].stored;
            if (computed) row.cells.push_back({std::format(L"({})", language.text(L"computed")), Typesetter::faint, false, true});
            else row.cells.push_back(c < r.cells.size() ? sqliteCell(r.cells[c], language) : view::Cell{});
        }
        out.push_back(std::move(row));
    }
    if (t.counted && t.rows > t.sample.size())
        out.push_back(view::note(std::format(L"… {}{} {}", t.exact ? L"" : L"~",
                                             view::grouped(t.rows - t.sample.size(), language),
                                             language.text(L"more rows")),
                                 Typesetter::faint, 1));
    else if (!t.counted && t.sample.size() >= 8)
        out.push_back(view::note(L"…", Typesetter::faint, 1));
    out.push_back(view::gap());
}

std::wstring indexAside(const Object& o) {
    std::wstring keys;
    for (const auto& c : o.columns) keys += (keys.empty() ? L"" : L", ") + clipped(c.name, nameLimit);
    return std::format(L"{}{} ({})", o.unique ? L"UNIQUE " : L"", o.table, keys);
}
void objectList(const Database& db, Object::Kind kind, std::wstring_view label, const Language& language,
                std::vector<Line>& out) {
    std::vector<const Object*> objects;
    size_t automatic = 0;
    for (const auto& o : db.objects) {
        if (o.kind != kind) continue;
        if (o.internal) ++automatic;
        else objects.push_back(&o);
    }
    if (objects.empty()) return;
    // The schema keeps a bounded number of objects; the totals keep counting past that.
    const size_t total = kind == Object::Kind::index ? db.indexes : kind == Object::Kind::view ? db.views : db.triggers;
    const size_t count = std::max(objects.size(), total > automatic ? total - automatic : size_t{});
    out.push_back(view::heading(std::wstring(language.text(label)), view::grouped(count, language)));
    for (size_t i = 0; i < objects.size() && i < listLimit; ++i) {
        const auto& o = *objects[i];
        const auto aside = kind == Object::Kind::index ? indexAside(o) : kind == Object::Kind::trigger ? o.table : L"";
        out.push_back(view::note(clipped(o.name, 64), Typesetter::plain, 1, aside));
    }
    if (count > listLimit)
        out.push_back(view::note(std::format(L"… {} {}", count - listLimit, language.text(L"more items")),
                                 Typesetter::faint, 1));
    if (automatic)
        out.push_back(view::note(std::format(L"+ {} {}", automatic, language.text(L"automatic")), Typesetter::faint, 1));
    out.push_back(view::gap());
}
}

view::Cell sqliteCell(const Value& v, const Language& language) {
    using K = Value::Kind;
    switch (v.kind) {
    case K::integer: return {std::to_wstring(v.integer), Typesetter::number, true};
    case K::real: return {realText(v.real), Typesetter::number, true};
    case K::text:
        if (v.text.empty() && !v.cut) return {L"''", Typesetter::faint};
        return {v.cut ? v.text + L"…" : v.text, Typesetter::string};
    case K::blob: return {blobText(v, language), Typesetter::faint};
    default: return {L"NULL", Typesetter::faint, false, true};
    }
}

view::Report sqliteReport(const Database& db, const Language& language, size_t chars) {
    const auto& h = db.header;
    view::Report r;
    r.glyph = view::Glyph::database;
    r.title = db.hint.empty() ? std::wstring(language.text(L"SQLite database")) : L"SQLite · " + db.hint;
    r.brief = L"SQLite";
    r.subtitle = summary(db, language);
    r.empty = language.text(L"No tables");
    r.more = language.text(L"more lines");

    const auto tables = db.listing();
    std::vector<const Object*> shown;
    for (const auto* t : tables)
        if (listed(*t)) shown.push_back(t);
    for (size_t i = 0; i < shown.size() && i < 5; ++i)
        r.glance.emplace_back(clipped(shown[i]->name, 40), shown[i]->counted ? std::format(L"{}{}", shown[i]->exact ? L"" : L"~", view::grouped(shown[i]->rows, language)) : L"");
    if (shown.size() > 5) r.glanceMore = std::format(L"+ {} {}", shown.size() - 5, language.text(L"more tables"));

    r.chips.push_back({sizeText(h.fileSize, language)});
    r.chips.push_back({view::counted(shown.size(), L"table", L"tables", language)});
    r.chips.push_back({std::format(L"{}{}", db.approximate ? L"~" : L"", view::counted(db.rows, L"row", L"rows", language))});
    r.chips.push_back({std::format(L"{} × {}", view::counted(h.pages, L"page", L"pages", language),
                                   sizeText(h.pageSize, language))});
    r.chips.push_back({std::wstring(encodingName(h.encoding))});
    if (h.wal) r.chips.push_back({L"WAL", true});
    if (h.truncated || db.partial) r.chips.push_back({std::wstring(language.text(L"partial")), true});

    auto& lines = r.lines;
    if (h.wal)
        view::paragraph(lines, language.text(L"WAL mode: recent changes live in the -wal file"), chars,
                        Typesetter::function);
    if (h.truncated)
        view::paragraph(lines, language.text(L"The file is shorter than its header declares"), chars,
                        Typesetter::removed);
    else if (db.partial)
        view::paragraph(lines, language.text(L"Partial result: damaged pages or a read limit"), chars,
                        Typesetter::removed);

    if (shown.empty()) {
        lines.push_back(view::note(std::wstring(language.text(L"No tables")), Typesetter::faint));
        lines.push_back(view::gap());
    } else {
        lines.push_back(view::heading(std::wstring(language.text(L"Database tables")), view::grouped(shown.size(), language)));
        for (size_t i = 0; i < shown.size() && i < overviewLimit; ++i) {
            const auto& t = *shown[i];
            auto aside = t.virtualTable ? std::format(L"{} · {}", language.text(L"virtual"), t.module) : rowsText(t, language);
            lines.push_back(view::note(clipped(t.name, 64), Typesetter::plain, 1, std::move(aside),
                                       t.virtualTable ? Typesetter::faint : Typesetter::number));
        }
        if (shown.size() > overviewLimit)
            lines.push_back(view::note(std::format(L"… {} {}", shown.size() - overviewLimit, language.text(L"more tables")),
                                       Typesetter::faint, 1));
        if (tables.size() > shown.size())
            lines.push_back(view::note(L"+ " + view::counted(tables.size() - shown.size(), L"internal table",
                                                              L"internal tables", language),
                                       Typesetter::faint, 1));
        lines.push_back(view::gap());
    }
    uint32_t grid = 0;
    for (const auto& o : db.objects)
        if (o.plain() && o.sampled) tableSection(o, language, chars, grid++, lines);
    objectList(db, Object::Kind::index, L"Indexes", language, lines);
    objectList(db, Object::Kind::view, L"Views", language, lines);
    objectList(db, Object::Kind::trigger, L"Triggers", language, lines);
    while (!lines.empty() && lines.back().kind == Line::Kind::gap) lines.pop_back();
    return r;
}

Properties sqliteProperties(const Database& db, const Language& language) {
    const auto& h = db.header;
    size_t user = 0, internal = 0;
    const Object* first = nullptr;
    for (const auto* t : db.listing()) {
        if (listed(*t)) {
            ++user;
            if (!first && t->plain()) first = t;
        } else {
            ++internal;
        }
    }
    Properties p;
    p.comment = std::format(L"{} — {}", language.text(L"SQLite database"), summary(db, language));
    p.bytes = h.fileSize;
    p.columns = first ? first->columns.size() : 0;
    p.lines = static_cast<size_t>(std::min<uint64_t>(db.rows, SIZE_MAX));
    const auto add = [&](std::wstring_view label, std::wstring value) {
        p.details.emplace_back(std::wstring(language.text(label)), std::move(value));
    };
    if (!db.hint.empty()) add(L"Application", db.hint);
    add(L"Database tables", std::to_wstring(user));
    if (internal) add(L"Internal tables", std::to_wstring(internal));
    add(L"Indexes", std::to_wstring(db.indexes));
    add(L"Views", std::to_wstring(db.views));
    add(L"Triggers", std::to_wstring(db.triggers));
    if (db.approximate) add(L"Rows", L"~" + view::grouped(db.rows, language));
    add(L"Page size", view::counted(h.pageSize, L"byte", L"bytes", language));
    add(L"Pages", view::grouped(h.pages, language));
    add(L"Encoding", std::wstring(encodingName(h.encoding)));
    add(L"user_version", std::to_wstring(static_cast<int32_t>(h.userVersion)));    // signed, like PRAGMA user_version
    const auto name = sqlite::applicationName(h.applicationId, h.userVersion);
    add(L"Application id", h.applicationId == 0 ? L"0" : std::format(L"0x{:08X}{}", h.applicationId,
                                                                    name.empty() ? L"" : L" (" + std::wstring(name) + L")"));
    add(L"Journal mode", std::wstring(language.text(h.wal ? L"WAL" : L"Rollback journal")));
    add(L"Schema format", std::to_wstring(h.schemaFormat));
    add(L"Free pages", view::grouped(h.freelist, language));
    if (h.versionNumber) add(L"Written by", versionText(h.versionNumber));
    return p;
}
}
