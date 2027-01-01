#include "doc_common.h"

namespace eve::doc {
namespace {
constexpr size_t maxNodes = 150000, maxDepth = 64, maxTag = 32768, maxAttributes = 64, maxNodeText = 256 * 1024;

char fold(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
bool space(char c) noexcept { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; }
bool letter(char c) noexcept { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

void appendUtf8(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xc0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xe0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (cp & 0x3f));
    } else {
        out += static_cast<char>(0xf0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (cp & 0x3f));
    }
}
char32_t namedReference(std::string_view name) noexcept {
    struct Named { std::string_view name; char32_t cp; };
    static constexpr Named table[]{
        {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", 0xa0}, {"copy", 0xa9},
        {"reg", 0xae}, {"laquo", 0xab}, {"raquo", 0xbb}, {"middot", 0xb7}, {"ndash", 0x2013}, {"mdash", 0x2014},
        {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"ldquo", 0x201c}, {"rdquo", 0x201d}, {"bull", 0x2022},
        {"hellip", 0x2026}, {"trade", 0x2122}, {"euro", 0x20ac}};
    for (const auto& entry : table)
        if (entry.name == name) return entry.cp;
    return 0;
}
char32_t numericReference(std::string_view digits) noexcept {
    unsigned base = 10;
    if (!digits.empty() && (digits[0] == 'x' || digits[0] == 'X')) {
        base = 16;
        digits.remove_prefix(1);
    }
    if (digits.empty() || digits.size() > 8) return 0;
    uint32_t value = 0;
    for (const char c : digits) {
        unsigned digit;
        if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
        else if (base == 16 && fold(c) >= 'a' && fold(c) <= 'f') digit = static_cast<unsigned>(fold(c) - 'a') + 10;
        else return 0;
        if (digit >= base) return 0;
        value = value * base + digit;
    }
    if (value == 0 || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return 0;
    return value;
}
int hexValue(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (fold(c) >= 'a' && fold(c) <= 'f') return fold(c) - 'a' + 10;
    return -1;
}
std::string_view localOf(std::string_view qualified) noexcept {
    const auto colon = qualified.rfind(':');
    return colon == qualified.npos ? qualified : qualified.substr(colon + 1);
}
bool inlineTag(std::string_view name) noexcept {
    static constexpr std::string_view inlines[]{"a", "b", "i", "u", "em", "strong", "span", "sup", "sub", "small",
                                                "font", "code", "s", "strike", "abbr", "cite", "emphasis", "style",
                                                "strikethrough"};
    return std::ranges::any_of(inlines, [&](std::string_view n) { return iequals(n, name); });
}
bool voidElement(std::string_view name) noexcept {
    static constexpr std::string_view voids[]{"area", "base", "br", "col", "embed", "hr", "img", "input", "link",
                                              "meta", "param", "source", "track", "wbr"};
    return std::ranges::any_of(voids, [&](std::string_view n) { return iequals(n, name); });
}
// Position just after a <!DOCTYPE ...> or similar declaration; internal subsets are skipped, never interpreted.
size_t skipDeclaration(std::string_view s) noexcept {
    int depth = 0;
    char quote = 0;
    for (size_t i = 2; i < s.size(); ++i) {
        const char c = s[i];
        if (quote) {
            if (c == quote) quote = 0;
            continue;
        }
        if (s.compare(i, 4, "<!--") == 0) {
            const auto end = s.find("-->", i + 4);
            if (end == s.npos) return s.size();
            i = end + 2;
            continue;
        }
        if (c == '"' || c == '\'') quote = c;
        else if (c == '[') ++depth;
        else if (c == ']') --depth;
        else if (c == '>' && depth <= 0) return i + 1;
    }
    return s.size();
}
void readAttributes(std::string_view a, Node& node) {
    size_t i = 0;
    while (i < a.size() && node.attributes.size() < maxAttributes) {
        while (i < a.size() && (space(a[i]) || a[i] == '/')) ++i;
        const size_t start = i;
        while (i < a.size() && !space(a[i]) && a[i] != '=' && a[i] != '/') ++i;
        if (i == start) break;
        const auto name = a.substr(start, i - start);
        while (i < a.size() && space(a[i])) ++i;
        std::string value;
        if (i < a.size() && a[i] == '=') {
            ++i;
            while (i < a.size() && space(a[i])) ++i;
            if (i < a.size() && (a[i] == '"' || a[i] == '\'')) {
                const char quote = a[i++];
                const auto end = a.find(quote, i);
                value = unescape(a.substr(i, end == a.npos ? a.npos : end - i));
                i = end == a.npos ? a.size() : end + 1;
            } else {
                const size_t from = i;
                while (i < a.size() && !space(a[i])) ++i;
                value = unescape(a.substr(from, i - from));
            }
        }
        node.attributes.emplace_back(std::string(localOf(name)), std::move(value));
    }
}
void collect(const Node& node, std::string& out, size_t depth) {
    if (out.size() > 1024 * 1024) return;
    // Character data and child elements interleave in the order they were written.
    size_t done = 0;
    const auto own = [&](size_t upTo) {
        upTo = std::min(upTo, node.text.size());
        if (upTo > done) out.append(node.text, done, upTo - done);
        done = std::max(done, upTo);
    };
    if (depth > maxDepth) {
        own(node.text.size());
        return;
    }
    for (const auto& child : node.children) {
        own(child.anchor);
        const bool block = !inlineTag(child.name);
        if (block && !out.empty() && out.back() != ' ') out += ' ';
        collect(child, out, depth + 1);
        if (block && !out.empty() && out.back() != ' ') out += ' ';
    }
    own(node.text.size());
}
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) c = fold(c);
    return out;
}
std::string_view trim(std::string_view s) noexcept {
    while (!s.empty() && (space(s.front()) || s.front() == '\0')) s.remove_prefix(1);
    while (!s.empty() && (space(s.back()) || s.back() == '\0')) s.remove_suffix(1);
    return s;
}
bool iequals(std::string_view a, std::string_view b) noexcept {
    return a.size() == b.size() && std::ranges::equal(a, b, [](char x, char y) { return fold(x) == fold(y); });
}
bool istarts(std::string_view s, std::string_view prefix) noexcept {
    return s.size() >= prefix.size() && iequals(s.substr(0, prefix.size()), prefix);
}
bool icontains(std::string_view s, std::string_view needle) noexcept {
    return !std::ranges::search(s, needle, [](char x, char y) { return fold(x) == fold(y); }).empty();
}

std::string unescape(std::string_view s) {
    if (s.find('&') == s.npos) return std::string(s);
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') {
            out += s[i];
            continue;
        }
        const auto semicolon = s.find(';', i + 1);
        char32_t cp = 0;
        if (semicolon != s.npos && semicolon - i <= 12) {
            const auto name = s.substr(i + 1, semicolon - i - 1);
            cp = !name.empty() && name[0] == '#' ? numericReference(name.substr(1)) : namedReference(name);
        }
        if (!cp) {
            out += '&';
            continue;
        }
        appendUtf8(out, cp);
        i = semicolon;
    }
    return out;
}

std::wstring tidy(std::string_view utf8, size_t maxChars) {
    const auto wide = widen(utf8);
    std::wstring out;
    out.reserve(std::min(wide.size(), maxChars + 2));
    bool pending = false, clipped = false;
    for (const wchar_t c : wide) {
        const bool blank = c == L' ' || (c >= 9 && c <= 13) || c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) ||
                           c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000;
        if (blank) {
            pending = !out.empty();
            continue;
        }
        const bool hidden = c < 0x20 || (c >= 0x7f && c <= 0x9f) || c == 0x200b || c == 0x200e || c == 0x200f ||
                            (c >= 0x202a && c <= 0x202e) || (c >= 0x2060 && c <= 0x2064) ||
                            (c >= 0x2066 && c <= 0x2069) || c == 0x61c || c == 0xfeff || c == 0xfffe || c == 0xffff;
        if (hidden) continue;
        if (out.size() + (pending ? 1 : 0) >= maxChars) {
            clipped = true;
            break;
        }
        if (pending) out += L' ';
        pending = false;
        out += c;
    }
    if (clipped) {
        if (!out.empty() && out.back() >= 0xd800 && out.back() <= 0xdbff) out.pop_back();
        out += L'\u2026';
    }
    return out;
}

std::string plainText(std::string_view s) {
    std::string out;
    size_t i = 0;
    while (i < s.size() && out.size() < 256 * 1024) {
        const auto lt = s.find('<', i);
        out += unescape(s.substr(i, lt == s.npos ? s.npos : lt - i));
        if (lt == s.npos) break;
        const auto tag = s.substr(lt, std::min<size_t>(s.size() - lt, 4096));
        if (tag.starts_with("<!--")) {
            const auto end = tag.find("-->");
            i = end == tag.npos ? s.size() : lt + end + 3;
            continue;
        }
        const auto end = tag.find('>');
        const bool markup = tag.size() > 1 && (letter(tag[1]) || tag[1] == '/' || tag[1] == '!' || tag[1] == '?');
        if (end == tag.npos || !markup) {
            out += '<';
            i = lt + 1;
            continue;
        }
        auto name = tag.substr(1, end - 1);
        if (name.starts_with('/')) name.remove_prefix(1);
        name = name.substr(0, name.find_first_of(" \t\r\n/"));
        if (!inlineTag(name) && !out.empty() && out.back() != ' ') out += ' ';
        i = lt + end + 1;
    }
    return out;
}

UINT codePageOf(std::string_view name) noexcept {
    struct Named { std::string_view name; UINT page; };
    static constexpr Named table[]{
        {"koi8-r", 20866}, {"koi8-u", 21866}, {"cp866", 866}, {"ibm866", 866}, {"cp437", 437}, {"latin1", 1252},
        {"iso-8859-1", 1252}, {"iso-8859-2", 28592}, {"iso-8859-3", 28593}, {"iso-8859-4", 28594},
        {"iso-8859-5", 28595}, {"iso-8859-6", 28596}, {"iso-8859-7", 28597}, {"iso-8859-8", 28598},
        {"iso-8859-9", 28599}, {"iso-8859-13", 28603}, {"iso-8859-15", 28605}, {"macintosh", 10000},
        {"gb2312", 936}, {"gbk", 936}, {"gb18030", 54936}, {"big5", 950}, {"shift-jis", 932}, {"shift_jis", 932},
        {"sjis", 932}, {"euc-jp", 20932}, {"euc-kr", 949}, {"tis-620", 874}};
    for (const auto& entry : table)
        if (entry.name == name) return entry.page;
    for (const std::string_view prefix : {"windows-"sv, "cp"sv}) {
        if (!name.starts_with(prefix)) continue;
        UINT page = 0;
        for (const char c : name.substr(prefix.size())) {
            if (c < '0' || c > '9' || page > 9999) return 0;
            page = page * 10 + static_cast<UINT>(c - '0');
        }
        if ((page >= 1250 && page <= 1258) || page == 874 || page == 866 || page == 437 || page == 932 ||
            page == 936 || page == 949 || page == 950)
            return page;
    }
    return 0;
}
std::string declaredEncoding(std::string_view head) {
    const auto start = head.find_first_not_of(" \t\r\n\xef\xbb\xbf");
    if (start == head.npos || !istarts(head.substr(start), "<?xml")) return {};
    const auto end = head.find("?>", start);
    const auto declaration = head.substr(start, end == head.npos ? head.npos : end - start);
    const auto at = lower(declaration).find("encoding");
    if (at == std::string::npos) return {};
    auto rest = declaration.substr(at + 8);
    rest = rest.substr(std::min(rest.find_first_not_of(" \t\r\n"), rest.size()));
    if (rest.empty() || rest[0] != '=') return {};
    rest.remove_prefix(1);
    rest = rest.substr(std::min(rest.find_first_not_of(" \t\r\n"), rest.size()));
    if (rest.empty() || (rest[0] != '"' && rest[0] != '\'')) return {};
    const char quote = rest[0];
    rest.remove_prefix(1);
    return lower(rest.substr(0, rest.find(quote)));
}
std::string convertToUtf8(std::string_view bytes, UINT page) {
    if (bytes.empty() || bytes.size() > static_cast<size_t>(INT_MAX)) return std::string(bytes);
    const int count = MultiByteToWideChar(page, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    if (count <= 0) return std::string(bytes);
    std::wstring wide(static_cast<size_t>(count), L'\0');
    if (MultiByteToWideChar(page, 0, bytes.data(), static_cast<int>(bytes.size()), wide.data(), count) != count)
        return std::string(bytes);
    return narrow(wide);
}
std::string utf8Text(Bytes raw) {
    const auto s = chars(raw);
    if (s.starts_with("\xef\xbb\xbf"sv)) return std::string(s.substr(3));
    const bool littleBom = s.starts_with("\xff\xfe"sv), bigBom = s.starts_with("\xfe\xff"sv);
    const bool littleBare = s.size() >= 4 && s[0] == '<' && s[1] == '\0' && s[3] == '\0';
    const bool bigBare = s.size() >= 4 && s[0] == '\0' && s[1] == '<' && s[2] == '\0';
    if (littleBom || bigBom || littleBare || bigBare) {
        const bool little = littleBom || littleBare;
        const size_t skip = littleBom || bigBom ? 2 : 0;
        std::wstring wide((s.size() - skip) / 2, L'\0');
        for (size_t i = 0; i < wide.size(); ++i) {
            const auto a = static_cast<unsigned char>(s[skip + 2 * i]), b = static_cast<unsigned char>(s[skip + 2 * i + 1]);
            wide[i] = static_cast<wchar_t>(little ? (a | (b << 8)) : ((a << 8) | b));
        }
        return narrow(wide);
    }
    const auto page = codePageOf(declaredEncoding(s.substr(0, 1024)));
    return page ? convertToUtf8(s, page) : std::string(s);
}
std::wstring dimensions(uint64_t width, uint64_t height) {
    return std::format(L"{} \u00d7 {}", width, height);
}
std::wstring decimal(double value, int digits, Language language) {
    auto text = std::format(L"{:.{}f}", value, digits);
    if (language.french()) std::ranges::replace(text, L'.', L',');
    return text;
}
std::wstring dateText(std::string_view iso, bool withTime) {
    iso = trim(iso);
    const auto digits = [&](size_t at, size_t n) {
        if (at + n > iso.size()) return false;
        for (size_t i = at; i < at + n; ++i)
            if (iso[i] < '0' || iso[i] > '9') return false;
        return true;
    };
    if (digits(0, 4) && iso.size() >= 10 && iso[4] == '-' && digits(5, 2) && iso[7] == '-' && digits(8, 2)) {
        const bool clock = iso.size() >= 16 && (iso[10] == 'T' || iso[10] == ' ') && digits(11, 2) && iso[13] == ':' &&
                           digits(14, 2);
        // Midnight on the Unix, DOS or year-one epoch is what tools write when they know no real date.
        if (clock && iso.substr(11, 5) == "00:00") {
            const auto day = iso.substr(0, 10);
            if (day == "1970-01-01" || day == "1980-01-01" || day == "0001-01-01") return {};
        }
        auto out = widen(iso.substr(0, 10));
        if (withTime && clock) out += L' ' + widen(iso.substr(11, 5));
        return out;
    }
    return tidy(iso, 40);
}
std::optional<uint64_t> count(std::string_view digits) noexcept {
    digits = trim(digits);
    if (digits.empty() || digits.size() > 18) return std::nullopt;
    uint64_t n = 0;
    for (const char c : digits) {
        if (c < '0' || c > '9') return std::nullopt;
        n = n * 10 + static_cast<uint64_t>(c - '0');
    }
    return n;
}

const std::string* Node::attribute(std::string_view local) const noexcept {
    for (const auto& [key, value] : attributes)
        if (iequals(key, local)) return &value;
    return nullptr;
}
std::string_view Node::attr(std::string_view local) const noexcept {
    const auto* value = attribute(local);
    return value ? std::string_view(*value) : std::string_view{};
}
const Node* Node::child(std::string_view local) const noexcept {
    for (const auto& c : children)
        if (c.is(local)) return &c;
    return nullptr;
}
const Node* Node::find(std::string_view local) const noexcept {
    for (const auto& c : children) {
        if (c.is(local)) return &c;
        if (const auto* deeper = c.find(local)) return deeper;
    }
    return nullptr;
}
std::vector<const Node*> Node::all(std::string_view local, size_t limit) const {
    std::vector<const Node*> found;
    std::vector<const Node*> pending{this};
    while (!pending.empty() && found.size() < limit) {
        const Node* node = pending.back();
        pending.pop_back();
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it) pending.push_back(&*it);
        if (node != this && node->is(local)) found.push_back(node);
    }
    return found;
}
std::string Node::content() const {
    std::string out;
    collect(*this, out, 0);
    return std::string(trim(out));
}

Node parseXml(std::string_view s, bool html) {
    Node root;
    std::vector<Node*> stack{&root};
    size_t pos = 0, count = 0;
    const auto addText = [&](std::string_view raw, bool literal) {
        Node& top = *stack.back();
        if (stack.size() < 2 || top.text.size() >= maxNodeText) return;
        if (literal) top.text.append(raw);
        else top.text += unescape(raw);
    };
    while (pos < s.size() && count < maxNodes) {
        if (s[pos] != '<') {
            const auto end = std::min(s.find('<', pos), s.size());
            addText(s.substr(pos, end - pos), false);
            pos = end;
            continue;
        }
        const auto rest = s.substr(pos);
        if (rest.starts_with("<!--")) {
            const auto end = rest.find("-->", 4);
            pos = end == rest.npos ? s.size() : pos + end + 3;
            continue;
        }
        if (rest.starts_with("<![CDATA[")) {
            const auto end = rest.find("]]>", 9);
            addText(rest.substr(9, end == rest.npos ? rest.npos : end - 9), true);
            pos = end == rest.npos ? s.size() : pos + end + 3;
            continue;
        }
        if (rest.starts_with("<?")) {
            const auto end = rest.find("?>", 2);
            pos = end == rest.npos ? s.size() : pos + end + 2;
            continue;
        }
        if (rest.starts_with("<!")) {
            pos += skipDeclaration(rest);
            continue;
        }
        const bool closing = rest.size() > 1 && rest[1] == '/';
        size_t i = closing ? 2 : 1;
        const size_t nameStart = i;
        while (i < rest.size() && !space(rest[i]) && rest[i] != '>' && rest[i] != '/') ++i;
        const auto qualified = rest.substr(nameStart, i - nameStart);
        size_t end = i;
        char quote = 0;
        const size_t limit = std::min(rest.size(), maxTag);
        for (; end < limit; ++end) {
            const char c = rest[end];
            if (quote) {
                if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '>') {
                break;
            }
        }
        if (qualified.empty() || !(letter(qualified[0]) || qualified[0] == '_' || qualified[0] == ':') || end >= limit) {
            addText("<"sv, true);
            ++pos;
            continue;
        }
        const auto local = localOf(qualified);
        if (closing) {
            for (size_t k = stack.size(); k-- > 1;) {
                if (stack[k]->is(local)) {
                    stack.resize(k);
                    break;
                }
            }
            pos += end + 1;
            continue;
        }
        auto attributes = rest.substr(i, end - i);
        const bool selfClosed = !attributes.empty() && attributes.back() == '/';
        if (selfClosed) attributes.remove_suffix(1);
        Node& parent = *stack.back();
        parent.children.emplace_back();
        Node& node = parent.children.back();
        node.name = std::string(local);
        node.anchor = parent.text.size();
        readAttributes(attributes, node);
        ++count;
        if (!selfClosed && !(html && voidElement(node.name)) && stack.size() < maxDepth) stack.push_back(&node);
        pos += end + 1;
    }
    return root;
}

std::string percentDecode(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && hexValue(s[i + 1]) >= 0 && hexValue(s[i + 2]) >= 0) {
            out += static_cast<char>(hexValue(s[i + 1]) * 16 + hexValue(s[i + 2]));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}
std::optional<std::string> joinPath(std::string_view baseFile, std::string_view href, bool decode) {
    href = trim(href);
    if (href.empty()) return std::nullopt;
    const auto colon = href.find(':');
    if (colon != href.npos && colon < href.find_first_of("/\\?#")) return std::nullopt;
    std::string path(href.substr(0, href.find_first_of("?#")));
    std::ranges::replace(path, '\\', '/');
    if (decode) path = percentDecode(path);
    std::string full;
    if (!path.starts_with('/')) {
        std::string base(baseFile);
        std::ranges::replace(base, '\\', '/');
        const auto slash = base.rfind('/');
        if (slash != base.npos) full = base.substr(0, slash + 1);
    }
    full += path;
    std::vector<std::string> segments;
    for (const auto part : std::views::split(full, '/')) {
        const std::string_view segment(part.begin(), part.end());
        if (segment.empty() || segment == ".") continue;
        if (segment == "..") {
            if (segments.empty()) return std::nullopt;
            segments.pop_back();
        } else {
            segments.emplace_back(segment);
        }
    }
    if (segments.empty()) return std::nullopt;
    std::string joined;
    for (const auto& segment : segments) {
        if (!joined.empty()) joined += '/';
        joined += segment;
    }
    return joined;
}
}
