#include "data_sqlite.h"

// Tolerant CREATE statement parser: declared columns with types and PRIMARY KEY / NOT NULL / UNIQUE flags, generated
// columns, WITHOUT ROWID, STRICT, virtual-table modules and index keys. Anything it does not understand is skipped.
namespace eve::data::sqlite {
namespace {
struct Token {
    enum Kind : uint8_t { word, quoted, string, number, punct } kind{};
    std::wstring text;
};
constexpr size_t maxTokens = 24000, maxColumns = 4096;

bool wordChar(wchar_t c) noexcept {
    return (c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || c == L'_' ||
           c == L'$' || c >= 0x80;
}
wchar_t upper(wchar_t c) noexcept { return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - 32) : c; }
bool same(std::wstring_view a, std::wstring_view keyword) noexcept {
    if (a.size() != keyword.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (upper(a[i]) != keyword[i]) return false;
    return true;
}

bool contains(std::wstring_view type, std::wstring_view keyword) noexcept {
    for (size_t i = 0; i + keyword.size() <= type.size(); ++i) {
        size_t k = 0;
        while (k < keyword.size() && upper(type[i + k]) == keyword[k]) ++k;
        if (k == keyword.size()) return true;
    }
    return false;
}
// The declared-type rules of SQLite's column affinity (https://sqlite.org/datatype3.html, section 3.1), in order.
bool realAffinity(std::wstring_view type) noexcept {
    for (const auto other : {L"INT", L"CHAR", L"CLOB", L"TEXT", L"BLOB"})
        if (contains(type, other)) return false;
    return contains(type, L"REAL") || contains(type, L"FLOA") || contains(type, L"DOUB");
}

std::vector<Token> tokenize(std::wstring_view s) {
    std::vector<Token> out;
    size_t i = 0;
    while (i < s.size() && out.size() < maxTokens) {
        const wchar_t c = s[i];
        if (c == L' ' || c == L'\t' || c == L'\n' || c == L'\r' || c == L'\f' || c == L'\v') { ++i; continue; }
        if (c == L'-' && i + 1 < s.size() && s[i + 1] == L'-') {
            while (i < s.size() && s[i] != L'\n') ++i;
            continue;
        }
        if (c == L'/' && i + 1 < s.size() && s[i + 1] == L'*') {
            const auto end = s.find(L"*/", i + 2);
            i = end == std::wstring_view::npos ? s.size() : end + 2;
            continue;
        }
        if (c == L'\'' || c == L'"' || c == L'`') {
            std::wstring text;
            ++i;
            while (i < s.size()) {
                if (s[i] == c) {
                    if (i + 1 < s.size() && s[i + 1] == c) { text += c; i += 2; continue; }
                    ++i;
                    break;
                }
                text += s[i++];
            }
            out.push_back({c == L'\'' ? Token::string : Token::quoted, std::move(text)});
        } else if (c == L'[') {
            const auto end = s.find(L']', i + 1);
            const auto stop = end == std::wstring_view::npos ? s.size() : end;
            out.push_back({Token::quoted, std::wstring(s.substr(i + 1, stop - i - 1))});
            i = end == std::wstring_view::npos ? s.size() : end + 1;
        } else if (wordChar(c)) {
            const size_t start = i;
            while (i < s.size() && wordChar(s[i])) ++i;
            out.push_back({c >= L'0' && c <= L'9' ? Token::number : Token::word, std::wstring(s.substr(start, i - start))});
        } else {
            out.push_back({Token::punct, std::wstring(1, c)});
            ++i;
        }
    }
    return out;
}

bool word(const std::vector<Token>& t, size_t i, std::wstring_view keyword) noexcept {
    return i < t.size() && t[i].kind == Token::word && same(t[i].text, keyword);
}
bool punct(const std::vector<Token>& t, size_t i, wchar_t c) noexcept {
    return i < t.size() && t[i].kind == Token::punct && t[i].text[0] == c;
}
// `open` indexes a '('; returns the index just after the matching ')' (or `end` when unbalanced).
size_t skipGroup(const std::vector<Token>& t, size_t open, size_t end) noexcept {
    size_t depth = 0;
    for (size_t i = open; i < end && i < t.size(); ++i) {
        if (punct(t, i, L'(')) ++depth;
        else if (punct(t, i, L')') && --depth == 0) return i + 1;
    }
    return end;
}
bool stopsType(const std::vector<Token>& t, size_t i) noexcept {
    static constexpr std::wstring_view stops[]{L"CONSTRAINT", L"PRIMARY", L"NOT", L"NULL", L"UNIQUE", L"CHECK",
        L"DEFAULT", L"COLLATE", L"REFERENCES", L"GENERATED", L"AS"};
    return std::ranges::any_of(stops, [&](auto kw) { return word(t, i, kw); });
}
std::wstring shorten(std::wstring text, size_t limit) {
    if (text.size() > limit) {
        text.resize(limit);
        text += L'…';
    }
    return text;
}
std::wstring nameOf(const Token& token) { return token.text; }

// Splits the parenthesised list that opens at `open` into its top-level comma-separated items.
std::vector<std::pair<size_t, size_t>> items(const std::vector<Token>& t, size_t open, size_t& close) {
    std::vector<std::pair<size_t, size_t>> out;
    size_t depth = 0, start = open + 1;
    close = t.size();
    for (size_t k = open; k < t.size(); ++k) {
        if (punct(t, k, L'(')) ++depth;
        else if (punct(t, k, L')')) {
            if (--depth == 0) {
                out.emplace_back(start, k);
                close = k;
                return out;
            }
        } else if (depth == 1 && punct(t, k, L',')) {
            out.emplace_back(start, k);
            start = k + 1;
        }
    }
    out.emplace_back(start, t.size());
    return out;
}
std::vector<std::wstring> names(const std::vector<Token>& t, size_t open) {
    size_t close{};
    std::vector<std::wstring> out;
    for (const auto& [b, e] : items(t, open, close))
        if (b < e && t[b].kind != Token::punct && t[b].kind != Token::number) out.push_back(nameOf(t[b]));
    return out;
}
bool sameName(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (upper(a[i]) != upper(b[i])) return false;
    return true;
}
// Index of the declared column called `name` (ASCII case-insensitive), or npos.
size_t columnIndex(const Object& o, std::wstring_view name) noexcept {
    for (size_t i = 0; i < o.columns.size(); ++i)
        if (sameName(o.columns[i].name, name)) return i;
    return std::wstring_view::npos;
}

void virtualTable(Object& o, const std::vector<Token>& t, size_t i) {
    o.virtualTable = true;
    if (!word(t, i, L"USING") || i + 1 >= t.size()) return;
    o.module = t[i + 1].text;
    if (!punct(t, i + 2, L'(')) return;
    size_t close{};
    for (const auto& [b, e] : items(t, i + 2, close)) {
        if (b >= e || t[b].kind == Token::punct || t[b].kind == Token::number) continue;
        if (e - b >= 2 && punct(t, b + 1, L'=')) continue;     // option such as tokenize='porter'
        if (o.columns.size() < maxColumns) o.columns.push_back({.name = nameOf(t[b])});
    }
}

void tableBody(Object& o, const std::vector<Token>& t, size_t open) {
    size_t close{};
    std::vector<std::wstring> tablePk;
    std::vector<std::vector<std::wstring>> tableUnique;
    for (const auto& [b, e] : items(t, open, close)) {
        if (b >= e) continue;
        size_t k = b;
        if (word(t, k, L"CONSTRAINT")) k += 2;
        if (word(t, k, L"PRIMARY")) {
            if (word(t, k + 1, L"KEY") && punct(t, k + 2, L'(')) tablePk = names(t, k + 2);
            continue;
        }
        if (word(t, k, L"UNIQUE")) {
            if (punct(t, k + 1, L'(')) tableUnique.push_back(names(t, k + 1));
            continue;
        }
        if (word(t, k, L"CHECK") || word(t, k, L"FOREIGN") || k > b) continue;
        if (t[b].kind == Token::punct || o.columns.size() >= maxColumns) continue;
        Column col;
        col.name = nameOf(t[b]);
        k = b + 1;
        while (k < e && !stopsType(t, k)) {
            if (punct(t, k, L'(')) {
                const size_t stop = skipGroup(t, k, e);
                col.type += L'(';
                for (size_t j = k + 1; j < stop; ++j) col.type += t[j].text;
                k = stop;
                continue;
            }
            if (!col.type.empty()) col.type += L' ';
            col.type += t[k++].text;
        }
        while (k < e) {
            if (word(t, k, L"PRIMARY")) {
                col.primaryKey = true;
                k += word(t, k + 1, L"KEY") ? 2 : 1;
            } else if (word(t, k, L"AUTOINCREMENT")) {
                col.autoincrement = true;
                ++k;
            } else if (word(t, k, L"NOT") && word(t, k + 1, L"NULL")) {
                col.notNull = true;
                k += 2;
            } else if (word(t, k, L"UNIQUE")) {
                col.unique = true;
                ++k;
            } else if (word(t, k, L"AS") && punct(t, k + 1, L'(')) {
                col.generated = true;
                k = skipGroup(t, k + 1, e);
                col.stored = word(t, k, L"STORED");
            } else if (punct(t, k, L'(')) {
                k = skipGroup(t, k, e);
            } else {
                ++k;
            }
        }
        col.realAffinity = realAffinity(col.type);
        o.columns.push_back(std::move(col));
    }
    for (size_t k = close + 1; k < t.size(); ++k) {
        if (word(t, k, L"WITHOUT") && word(t, k + 1, L"ROWID")) o.withoutRowid = true;
        else if (word(t, k, L"STRICT")) o.strict = true;
    }
    // Primary key columns in key order: the table-level list when present, else the flagged columns.
    std::vector<size_t> key;
    for (const auto& name : tablePk) {
        const auto i = columnIndex(o, name);
        if (i == std::wstring_view::npos) continue;
        o.columns[i].primaryKey = true;
        if (std::ranges::find(key, i) == key.end()) key.push_back(i);
    }
    for (const auto& group : tableUnique)
        if (group.size() == 1)
            if (const auto i = columnIndex(o, group[0]); i != std::wstring_view::npos) o.columns[i].unique = true;
    if (key.empty())
        for (size_t i = 0; i < o.columns.size(); ++i)
            if (o.columns[i].primaryKey) key.push_back(i);
    if (!o.withoutRowid && key.size() == 1 && same(o.columns[key[0]].type, L"INTEGER")) o.columns[key[0]].rowidAlias = true;

    // Record layout: virtual generated columns are not stored; WITHOUT ROWID rows start with the key columns.
    const auto inRecord = [&](size_t i) { return !o.columns[i].generated || o.columns[i].stored; };
    o.stored.clear();
    if (o.withoutRowid)
        for (const auto i : key)
            if (inRecord(i)) o.stored.push_back(static_cast<uint16_t>(i));
    for (size_t i = 0; i < o.columns.size(); ++i) {
        if (!inRecord(i)) continue;
        if (o.withoutRowid && std::ranges::find(key, i) != key.end()) continue;
        o.stored.push_back(static_cast<uint16_t>(i));
    }
}

void tableStatement(Object& o, const std::vector<Token>& t) {
    size_t i = 0;
    if (!word(t, i++, L"CREATE")) return;
    if (word(t, i, L"TEMP") || word(t, i, L"TEMPORARY")) ++i;
    const bool virt = word(t, i, L"VIRTUAL");
    if (virt) ++i;
    if (!word(t, i++, L"TABLE")) return;
    if (word(t, i, L"IF") && word(t, i + 1, L"NOT") && word(t, i + 2, L"EXISTS")) i += 3;
    ++i;                                            // the table name
    if (punct(t, i, L'.')) i += 2;                  // schema-qualified
    if (virt) return virtualTable(o, t, i);
    if (punct(t, i, L'(')) tableBody(o, t, i);
}

void indexStatement(Object& o, const std::vector<Token>& t) {
    size_t i = 0;
    if (!word(t, i++, L"CREATE")) return;
    if (word(t, i, L"UNIQUE")) {
        o.unique = true;
        ++i;
    }
    if (!word(t, i++, L"INDEX")) return;
    if (word(t, i, L"IF") && word(t, i + 1, L"NOT") && word(t, i + 2, L"EXISTS")) i += 3;
    ++i;
    if (punct(t, i, L'.')) i += 2;
    if (!word(t, i, L"ON")) return;
    i += 2;
    if (punct(t, i, L'.')) i += 2;
    if (!punct(t, i, L'(')) return;
    size_t close{};
    for (const auto& [b, e] : items(t, i, close)) {
        if (b >= e || o.columns.size() >= maxColumns) continue;
        const bool plain = t[b].kind != Token::punct && t[b].kind != Token::number &&
            (e - b == 1 || word(t, b + 1, L"COLLATE") || word(t, b + 1, L"ASC") || word(t, b + 1, L"DESC"));
        if (plain) {
            o.columns.push_back({.name = nameOf(t[b])});
            continue;
        }
        std::wstring expression;
        for (size_t k = b; k < e; ++k) {
            if (k > b && t[k].kind != Token::punct && t[k - 1].kind != Token::punct) expression += L' ';
            expression += t[k].text;
        }
        o.columns.push_back({.name = shorten(std::move(expression), 48)});
    }
    for (size_t k = close + 1; k < t.size(); ++k)
        if (word(t, k, L"WHERE")) o.partial = true;
}
}

void parseCreate(Object& o) {
    try {
        const auto tokens = tokenize(o.sql);
        if (tokens.empty()) return;
        if (o.kind == Object::Kind::table) tableStatement(o, tokens);
        else if (o.kind == Object::Kind::index) indexStatement(o, tokens);
    } catch (const std::bad_alloc&) {
        o.columns.clear();
        o.stored.clear();
    }
}
}
