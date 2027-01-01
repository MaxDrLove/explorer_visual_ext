#include "rich_parse.h"

#include <optional>

// HTML front end: byte decoding (BOM, <meta charset>, UTF-8 or Windows-1252), the tokenizer and parseHtml(). The tree
// construction rules live in rich_parse_builder.cpp.
namespace eve::rich::detail {
namespace {
void appendUtf8(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::wstring_view clampName(std::wstring_view name) noexcept {
    if (name.size() <= kMaxNameLength) return name;
    name.remove_suffix(name.size() - kMaxNameLength);
    if (isHighSurrogate(name.back())) name.remove_suffix(1);
    return name;
}

// --- encodings ----------------------------------------------------------------------------------------------------
constexpr unsigned kUtf8 = 65001;
constexpr unsigned kUtf16Le = 1200;
constexpr unsigned kUtf16Be = 1201;
constexpr unsigned kLatin = 1252;

struct Label {
    std::string_view name;
    unsigned codePage;
};
// Encoding labels of the WHATWG registry, mapped to the closest Windows code page.
constexpr Label kLabels[] = {
    {"utf-8", kUtf8}, {"utf8", kUtf8}, {"unicode-1-1-utf-8", kUtf8}, {"unicode11utf8", kUtf8},
    {"unicode20utf8", kUtf8}, {"x-unicode20utf8", kUtf8},
    {"utf-16", kUtf16Le}, {"utf-16le", kUtf16Le}, {"ucs-2", kUtf16Le}, {"unicode", kUtf16Le},
    {"csunicode", kUtf16Le}, {"iso-10646-ucs-2", kUtf16Le}, {"utf-16be", kUtf16Be}, {"unicodefffe", kUtf16Be},
    {"windows-1252", kLatin}, {"cp1252", kLatin}, {"x-cp1252", kLatin}, {"iso-8859-1", kLatin},
    {"iso8859-1", kLatin}, {"iso88591", kLatin}, {"iso_8859-1", kLatin}, {"latin1", kLatin}, {"l1", kLatin},
    {"ascii", kLatin}, {"us-ascii", kLatin}, {"ansi_x3.4-1968", kLatin}, {"iso-ir-100", kLatin},
    {"cp819", kLatin}, {"ibm819", kLatin}, {"csisolatin1", kLatin},
    {"iso-8859-2", 28592}, {"iso8859-2", 28592}, {"iso_8859-2", 28592}, {"latin2", 28592}, {"l2", 28592},
    {"iso-8859-3", 28593}, {"iso8859-3", 28593}, {"iso_8859-3", 28593}, {"latin3", 28593}, {"l3", 28593},
    {"iso-8859-4", 28594}, {"iso8859-4", 28594}, {"iso_8859-4", 28594}, {"latin4", 28594}, {"l4", 28594},
    {"iso-8859-5", 28595}, {"iso8859-5", 28595}, {"iso_8859-5", 28595}, {"cyrillic", 28595},
    {"iso-8859-6", 28596}, {"iso8859-6", 28596}, {"iso_8859-6", 28596}, {"arabic", 28596},
    {"iso-8859-7", 28597}, {"iso8859-7", 28597}, {"iso_8859-7", 28597}, {"greek", 28597}, {"greek8", 28597},
    {"iso-8859-8", 28598}, {"iso8859-8", 28598}, {"iso_8859-8", 28598}, {"hebrew", 28598},
    {"iso-8859-8-i", 28598}, {"logical", 28598}, {"visual", 28598},
    {"iso-8859-9", 1254}, {"iso8859-9", 1254}, {"iso_8859-9", 1254}, {"latin5", 1254}, {"l5", 1254},
    {"iso-8859-13", 28603}, {"iso8859-13", 28603}, {"iso-8859-15", 28605}, {"iso8859-15", 28605},
    {"iso_8859-15", 28605}, {"latin9", 28605}, {"l9", 28605},
    {"windows-874", 874}, {"dos-874", 874}, {"iso-8859-11", 874}, {"tis-620", 874},
    {"koi8-r", 20866}, {"koi8", 20866}, {"koi8_r", 20866}, {"koi", 20866}, {"koi8-u", 21866}, {"koi8-ru", 21866},
    {"ibm866", 866}, {"cp866", 866}, {"866", 866},
    {"macintosh", 10000}, {"mac", 10000}, {"x-mac-roman", 10000}, {"x-mac-cyrillic", 10007},
    {"shift_jis", 932}, {"shift-jis", 932}, {"sjis", 932}, {"x-sjis", 932}, {"ms_kanji", 932},
    {"windows-31j", 932}, {"csshiftjis", 932}, {"euc-jp", 51932}, {"x-euc-jp", 51932},
    {"iso-2022-jp", 50220}, {"csiso2022jp", 50220},
    {"gbk", 936}, {"gb2312", 936}, {"gb_2312", 936}, {"gb_2312-80", 936}, {"x-gbk", 936}, {"chinese", 936},
    {"csgb2312", 936}, {"iso-ir-58", 936}, {"gb18030", 54936}, {"hz-gb-2312", 52936},
    {"big5", 950}, {"big5-hkscs", 950}, {"cn-big5", 950}, {"csbig5", 950}, {"x-x-big5", 950},
    {"euc-kr", 949}, {"ks_c_5601-1987", 949}, {"ks_c_5601", 949}, {"ksc5601", 949}, {"korean", 949},
    {"windows-949", 949}, {"cseuckr", 949}, {"iso-ir-149", 949},
};

unsigned labelCodePage(std::string_view label) noexcept {
    for (const Label& known : kLabels)
        if (known.name == label) return known.codePage;
    // windows-1250..1258 and their cp/x-cp spellings
    for (const std::string_view prefix : {"windows-", "x-cp", "cp"}) {
        if (!label.starts_with(prefix)) continue;
        const std::string_view rest = label.substr(prefix.size());
        if (rest.size() == 4 && rest.starts_with("125") && rest[3] >= '0' && rest[3] <= '8')
            return 1250u + static_cast<unsigned>(rest[3] - '0');
    }
    return 0;
}

std::string narrowTrimmed(std::wstring_view value) {
    while (!value.empty() && isHtmlSpace(value.front())) value.remove_prefix(1);
    while (!value.empty() && isHtmlSpace(value.back())) value.remove_suffix(1);
    return toNarrowLower(value);
}

const std::wstring* findAttribute(const TagToken& tag, std::string_view name) noexcept {
    for (const Attribute& a : tag.attributes)
        if (a.name == name) return &a.value;
    return nullptr;
}

// The charset named by a Content-Type style value ("text/html; charset=utf-8"), lower-cased; empty when none.
std::string charsetOfContent(std::wstring_view content) {
    const std::string lower = toNarrowLower(content);
    const size_t at = lower.find("charset");
    if (at == std::string::npos) return {};
    size_t i = at + 7;
    while (i < lower.size() && isHtmlSpace(static_cast<wchar_t>(lower[i]))) ++i;
    if (i >= lower.size() || lower[i] != '=') return {};
    ++i;
    while (i < lower.size() && isHtmlSpace(static_cast<wchar_t>(lower[i]))) ++i;
    if (i < lower.size() && (lower[i] == '"' || lower[i] == '\'')) ++i;
    size_t end = i;
    while (end < lower.size() && !isHtmlSpace(static_cast<wchar_t>(lower[end])) && lower[end] != ';' &&
           lower[end] != '"' && lower[end] != '\'')
        ++end;
    return lower.substr(i, end - i);
}

// The code page announced by a <meta> element in the first 4 KiB (charset=, or http-equiv content-type); 0 if none.
unsigned declaredCodePage(std::string_view raw) {
    const size_t limit = std::min<size_t>(raw.size(), 4096);
    std::wstring head(limit, L'\0');
    for (size_t i = 0; i < limit; ++i) head[i] = static_cast<wchar_t>(static_cast<unsigned char>(raw[i]));
    size_t pos = 0;
    TagToken tag;
    while ((pos = head.find(L'<', pos)) != npos) {
        if (head.compare(pos, 4, L"<!--") == 0) {
            const size_t close = head.find(L"-->", pos + 4);
            if (close == npos) return 0;
            pos = close + 3;
            continue;
        }
        const size_t next = scanTag(head, pos, tag);
        if (next == npos) {
            ++pos;
            continue;
        }
        if (tag.eof) return 0;
        pos = next;
        if (tag.end || tag.name != "meta") continue;
        std::string label;
        if (const std::wstring* charset = findAttribute(tag, "charset")) {
            label = narrowTrimmed(*charset);
        } else if (const std::wstring* equiv = findAttribute(tag, "http-equiv");
                   equiv != nullptr && narrowTrimmed(*equiv) == "content-type") {
            if (const std::wstring* content = findAttribute(tag, "content")) label = charsetOfContent(*content);
        }
        if (const unsigned codePage = labelCodePage(label)) return codePage;
    }
    return 0;
}

std::optional<std::wstring> fromCodePage(std::string_view raw, unsigned codePage, DWORD flags) {
    if (raw.empty()) return std::wstring();
    const int size = static_cast<int>(raw.size());
    const int needed = MultiByteToWideChar(codePage, flags, raw.data(), size, nullptr, 0);
    if (needed <= 0) return std::nullopt;
    std::wstring out(static_cast<size_t>(needed), L'\0');
    if (MultiByteToWideChar(codePage, flags, raw.data(), size, out.data(), needed) != needed) return std::nullopt;
    return out;
}

std::wstring fromWindows1252(std::string_view raw) {
    std::wstring out(raw.size(), L'\0');
    for (size_t i = 0; i < raw.size(); ++i) {
        const auto b = static_cast<unsigned char>(raw[i]);
        out[i] = b >= 0x80 && b <= 0x9F ? static_cast<wchar_t>(kWindows1252[b - 0x80]) : static_cast<wchar_t>(b);
    }
    return out;
}

std::wstring fromUtf16(std::string_view raw, bool bigEndian) {
    const size_t count = raw.size() / 2;
    std::wstring out(count, L'\0');
    for (size_t i = 0; i < count; ++i) {
        const auto first = static_cast<unsigned>(static_cast<unsigned char>(raw[2 * i]));
        const auto second = static_cast<unsigned>(static_cast<unsigned char>(raw[2 * i + 1]));
        out[i] = static_cast<wchar_t>(bigEndian ? (first << 8) | second : (second << 8) | first);
    }
    return out;
}

// Removes a UTF-8 sequence that the truncation at kMaxInput cut in two.
void dropPartialUtf8Tail(std::string_view& raw) noexcept {
    const size_t n = raw.size();
    for (size_t back = 1; back <= 3 && back <= n; ++back) {
        const auto b = static_cast<unsigned char>(raw[n - back]);
        if ((b & 0xC0) == 0x80) continue;
        const size_t need = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1;
        if (need > back) raw.remove_suffix(back);
        return;
    }
}

// LF line ends, no NUL, no lone surrogates.
void normalize(std::wstring& s) {
    wchar_t* const data = s.data();
    const size_t n = s.size();
    size_t out = 0;
    for (size_t in = 0; in < n; ++in) {
        wchar_t c = data[in];
        if (c == L'\r') {
            if (in + 1 < n && data[in + 1] == L'\n') ++in;
            c = L'\n';
        } else if (c == L'\0') {
            c = 0xFFFD;
        } else if (isHighSurrogate(c)) {
            if (in + 1 < n && isLowSurrogate(data[in + 1])) {
                data[out++] = c;
                c = data[++in];
            } else {
                c = 0xFFFD;
            }
        } else if (isLowSurrogate(c)) {
            c = 0xFFFD;
        }
        data[out++] = c;
    }
    s.resize(out);
}

// --- tokenizer ------------------------------------------------------------------------------------------------------
void addAttribute(TagToken& tag, std::wstring_view name, std::wstring_view value) {
    std::string key = toNarrowLower(clampName(name));
    for (const Attribute& existing : tag.attributes)
        if (existing.name == key) return;  // the first of duplicate names wins
    if (value.size() > kMaxAttributeValue) {
        value.remove_suffix(value.size() - kMaxAttributeValue);
        if (isHighSurrogate(value.back())) value.remove_suffix(1);
    }
    tag.attributes.push_back(Attribute{std::move(key), value.find(L'&') == npos
                                                           ? std::wstring(value)
                                                           : decodeReferences(value, RefMode::attribute)});
}

void emitText(TreeBuilder& builder, std::wstring_view raw) {
    if (raw.empty()) return;
    builder.text(raw.find(L'&') == npos ? std::wstring(raw) : decodeReferences(raw, RefMode::text));
}

// Whether s[pos] is a '<' that starts a tag, an end tag, a comment, a doctype or a processing instruction.
bool startsMarkup(std::wstring_view s, size_t pos) noexcept {
    if (s[pos] != L'<' || pos + 1 >= s.size()) return false;
    const wchar_t c = s[pos + 1];
    return isAsciiAlpha(c) || c == L'/' || c == L'!' || c == L'?';
}

// The end of the text that starts before `from`: the next '<' that begins markup, or the end of the input.
size_t textEnd(std::wstring_view s, size_t from) noexcept {
    for (size_t p = s.find(L'<', from); p != npos; p = s.find(L'<', p + 1))
        if (startsMarkup(s, p)) return p;
    return s.size();
}

// `pos` is just after "<!--"; returns the position after the comment, or the end of the input.
size_t skipComment(std::wstring_view s, size_t pos) noexcept {
    const size_t n = s.size();
    if (pos < n && s[pos] == L'>') return pos + 1;
    if (s.substr(pos, 2) == L"->") return pos + 2;
    for (size_t i = pos;;) {
        i = s.find(L"--", i);
        if (i == npos) return n;
        i += 2;
        while (i < n && s[i] == L'-') ++i;
        if (i < n && s[i] == L'>') return i + 1;
        if (i + 1 < n && s[i] == L'!' && s[i + 1] == L'>') return i + 2;
    }
}

// The position of the "</name" that ends a raw text element, or the end of the input.
size_t findRawEnd(std::wstring_view s, size_t from, std::string_view name) noexcept {
    const size_t n = s.size();
    for (size_t p = s.find(L"</", from); p != npos; p = s.find(L"</", p + 2)) {
        const size_t after = p + 2 + name.size();
        if (after >= n) return n;
        bool same = true;
        for (size_t k = 0; same && k < name.size(); ++k) same = asciiLower(s[p + 2 + k]) == static_cast<wchar_t>(name[k]);
        if (same && (isHtmlSpace(s[after]) || s[after] == L'/' || s[after] == L'>')) return p;
    }
    return n;
}
}  // namespace

std::string toNarrowLower(std::wstring_view text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        char32_t cp = asciiLower(text[i]);
        if (isHighSurrogate(text[i]) && i + 1 < text.size() && isLowSurrogate(text[i + 1])) {
            cp = 0x10000 + ((static_cast<char32_t>(text[i]) - 0xD800) << 10) + (static_cast<char32_t>(text[i + 1]) - 0xDC00);
            ++i;
        } else if (cp >= 0xD800 && cp <= 0xDFFF) {
            cp = 0xFFFD;
        }
        appendUtf8(out, cp);
    }
    return out;
}

std::wstring collapseSpace(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    bool pending = false;
    for (const wchar_t c : text) {
        if (isHtmlSpace(c)) {
            pending = !out.empty();
            continue;
        }
        if (pending) out.push_back(L' ');
        pending = false;
        out.push_back(c);
    }
    return out;
}

std::wstring decodeInput(Bytes bytes, bool html, bool& truncated) {
    std::string_view raw = chars(bytes);
    if (raw.size() > kMaxInput) {
        raw = raw.substr(0, kMaxInput);
        truncated = true;
    }

    unsigned codePage = 0;  // 0: not announced, guess between UTF-8 and Windows-1252
    size_t bom = 0;
    if (raw.starts_with("\xEF\xBB\xBF")) {
        codePage = kUtf8;
        bom = 3;
    } else if (raw.starts_with("\xFF\xFE")) {
        codePage = kUtf16Le;
        bom = 2;
    } else if (raw.starts_with("\xFE\xFF")) {
        codePage = kUtf16Be;
        bom = 2;
    } else if (html) {
        if (raw.size() >= 4 && raw[0] == '<' && raw[1] == '\0' && raw[3] == '\0') {
            codePage = kUtf16Le;
        } else if (raw.size() >= 4 && raw[0] == '\0' && raw[1] == '<' && raw[2] == '\0') {
            codePage = kUtf16Be;
        } else {
            codePage = declaredCodePage(raw);
            if (codePage == kUtf16Le || codePage == kUtf16Be) codePage = kUtf8;  // a UTF-16 claim in 8-bit bytes
        }
    }
    raw.remove_prefix(bom);

    std::wstring text;
    if (codePage == kUtf16Le || codePage == kUtf16Be) {
        text = fromUtf16(raw, codePage == kUtf16Be);
    } else {
        if (truncated && (codePage == 0 || codePage == kUtf8)) dropPartialUtf8Tail(raw);
        std::optional<std::wstring> decoded;
        if (codePage == 0) {
            decoded = fromCodePage(raw, CP_UTF8, MB_ERR_INVALID_CHARS);
            if (!decoded) decoded = fromWindows1252(raw);
        } else if (codePage == kUtf8) {
            decoded = fromCodePage(raw, CP_UTF8, 0);
        } else if (codePage != kLatin) {
            decoded = fromCodePage(raw, codePage, 0);
        }
        text = decoded ? std::move(*decoded) : fromWindows1252(raw);
    }
    normalize(text);
    return text;
}

size_t scanTag(std::wstring_view s, size_t pos, TagToken& tag, bool keepAttributes) {
    const size_t n = s.size();
    tag.name.clear();
    tag.attributes.clear();
    tag.end = tag.selfClosing = tag.eof = false;
    size_t i = pos + 1;
    if (i < n && s[i] == L'/') {
        tag.end = true;
        keepAttributes = false;
        ++i;
    }
    if (i >= n || !isAsciiAlpha(s[i])) return npos;

    const size_t nameStart = i;
    while (i < n && !isHtmlSpace(s[i]) && s[i] != L'/' && s[i] != L'>') ++i;
    tag.name = toNarrowLower(clampName(s.substr(nameStart, i - nameStart)));

    for (;;) {
        while (i < n && isHtmlSpace(s[i])) ++i;
        if (i >= n) {
            tag.eof = true;
            return n;
        }
        if (s[i] == L'>') return i + 1;
        if (s[i] == L'/') {
            if (i + 1 < n && s[i + 1] == L'>') {
                tag.selfClosing = true;
                return i + 2;
            }
            ++i;
            continue;
        }

        const size_t nameBegin = i++;  // the first character belongs to the name even when it is '='
        while (i < n && !isHtmlSpace(s[i]) && s[i] != L'/' && s[i] != L'>' && s[i] != L'=') ++i;
        const std::wstring_view name = s.substr(nameBegin, i - nameBegin);

        size_t k = i;
        while (k < n && isHtmlSpace(s[k])) ++k;
        std::wstring_view value;
        if (k < n && s[k] == L'=') {
            ++k;
            while (k < n && isHtmlSpace(s[k])) ++k;
            if (k >= n) {
                tag.eof = true;
                return n;
            }
            if (s[k] == L'"' || s[k] == L'\'') {
                const size_t close = s.find(s[k], k + 1);
                if (close == npos) {
                    tag.eof = true;
                    return n;
                }
                value = s.substr(k + 1, close - k - 1);
                i = close + 1;
            } else {
                size_t end = k;
                while (end < n && !isHtmlSpace(s[end]) && s[end] != L'>') ++end;
                value = s.substr(k, end - k);
                i = end;
            }
        }
        if (keepAttributes && tag.attributes.size() < kMaxAttributes) addAttribute(tag, name, value);
    }
}

void runHtml(std::wstring_view src, TreeBuilder& builder) {
    const size_t n = src.size();
    size_t i = 0;
    TagToken tag;
    while (i < n) {
        if (!startsMarkup(src, i)) {  // text, including a '<' that starts nothing
            const size_t end = textEnd(src, i + 1);
            emitText(builder, src.substr(i, end - i));
            i = end;
            continue;
        }

        const wchar_t next = src[i + 1];
        if (next == L'!') {
            if (src.substr(i, 4) == L"<!--") {
                i = skipComment(src, i + 4);
            } else if (builder.inForeign() && src.substr(i, 9) == L"<![CDATA[") {
                const size_t close = src.find(L"]]>", i + 9);
                const size_t end = close == npos ? n : close;
                builder.text(std::wstring(src.substr(i + 9, end - i - 9)));
                i = close == npos ? n : close + 3;
            } else {  // a doctype or a bogus comment: both end at the first '>'
                const size_t gt = src.find(L'>', i + 2);
                i = gt == npos ? n : gt + 1;
            }
            continue;
        }
        if (next == L'?') {
            const size_t gt = src.find(L'>', i + 2);
            i = gt == npos ? n : gt + 1;
            continue;
        }
        if (next == L'/' && (i + 2 >= n || !isAsciiAlpha(src[i + 2]))) {
            if (i + 2 >= n) {
                builder.text(L"</");
                break;
            }
            const size_t gt = src.find(L'>', i + 2);  // "</>" is dropped, "</3" starts a bogus comment
            i = gt == npos ? n : gt + 1;
            continue;
        }

        const size_t after = scanTag(src, i, tag, !builder.full());
        if (after == npos) {  // a '<' that starts no tag is text
            builder.text(L"<");
            ++i;
            continue;
        }
        i = after;
        if (tag.eof) break;
        if (tag.end) {
            builder.endTag(tag.name);
            continue;
        }
        if (tag.name == "image") tag.name = "img";

        const Raw raw = builder.startTag(std::move(tag));
        if (raw == Raw::none) continue;
        if (raw == Raw::plaintext) {
            builder.rawContent(std::wstring(src.substr(i)));
            break;
        }
        const size_t end = findRawEnd(src, i, builder.rawName());
        const std::wstring_view body = src.substr(i, end - i);
        builder.rawContent(raw == Raw::charData ? decodeReferences(body, RefMode::text) : std::wstring(body));
        i = end;
        if (i < n) {
            TagToken closing;
            i = scanTag(src, i, closing, false);  // the end tag belongs to the raw element, which is already closed
            if (i == npos) i = n;
        }
    }
}
}  // namespace eve::rich::detail

namespace eve::rich {
Result<Tree> parseHtml(Bytes bytes) {
    try {
        Tree tree;
        tree.root = makeElement("#document");
        bool truncated = false;
        const std::wstring source = detail::decodeInput(bytes, true, truncated);
        tree.truncated = truncated;
        detail::TreeBuilder builder(tree);
        detail::runHtml(source, builder);
        return tree;
    } catch (const std::bad_alloc&) {
        return fail("HTML parser: out of memory");
    } catch (const std::exception& e) {
        return fail(std::format("HTML parser: {}", e.what()));
    }
}
}  // namespace eve::rich
