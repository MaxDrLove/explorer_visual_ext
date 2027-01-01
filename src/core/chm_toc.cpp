#include "chm_toc.h"
#include "arc_io.h"
#include "chm_file.h"
#include "struct_common.h"
#include <chrono>

namespace eve::chm {
namespace {
constexpr size_t kMaxTag = 4096;     // longer "tags" are text
constexpr size_t kMaxTarget = 512;   // bytes of a Local value
constexpr unsigned kLatin1 = 1252, kUtf8 = CP_UTF8;

std::string_view cut(std::string_view text) noexcept {
    const size_t nul = text.find('\0');
    return nul == text.npos ? text : text.substr(0, nul);
}

std::string_view trim(std::string_view text) noexcept {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n'))
        text.remove_suffix(1);
    return text;
}

// A name written by the compiler: '\' and '/' both separate, no leading separator.
std::string plainName(std::string_view text) {
    std::string name(trim(cut(text)));
    std::ranges::replace(name, '\\', '/');
    size_t skip = 0;
    while (skip < name.size() && name[skip] == '/') ++skip;
    return name.substr(skip);
}

bool startsWith(std::string_view text, std::string_view prefix) noexcept {
    return text.size() >= prefix.size() && iequals(text.substr(0, prefix.size()), prefix);
}

bool contains(std::string_view text, std::string_view part) noexcept {
    for (size_t i = 0; i + part.size() <= text.size(); ++i)
        if (iequals(text.substr(i, part.size()), part)) return true;
    return false;
}

bool alnum(char c) noexcept { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// ---- encodings -----------------------------------------------------------------------------------------------
bool validUtf8(std::string_view text, bool& multibyte) noexcept {
    multibyte = false;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        multibyte = true;
        unsigned extra;
        uint32_t code;
        if (c >= 0xc2 && c <= 0xdf) {
            extra = 1;
            code = c & 0x1f;
        } else if (c >= 0xe0 && c <= 0xef) {
            extra = 2;
            code = c & 0x0f;
        } else if (c >= 0xf0 && c <= 0xf4) {
            extra = 3;
            code = c & 0x07;
        } else {
            return false;
        }
        if (extra > text.size() - i - 1) return false;
        for (unsigned k = 1; k <= extra; ++k) {
            const unsigned char t = static_cast<unsigned char>(text[i + k]);
            if ((t & 0xc0) != 0x80) return false;
            code = code << 6 | (t & 0x3f);
        }
        if ((extra == 2 && code < 0x800) || (extra == 3 && (code < 0x10000 || code > 0x10ffff)) ||
            (code >= 0xd800 && code <= 0xdfff))
            return false;
        i += extra + 1;
    }
    return true;
}

// A charset label ("windows-1251", "shift_jis", ...) as a code page; 0 when unknown.
unsigned labelCodePage(std::string_view label) noexcept {
    std::string name;
    for (const char c : label) name += (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
    const auto number = [&](std::string_view prefix) -> unsigned {
        if (!name.starts_with(prefix) || name.size() == prefix.size() || name.size() > prefix.size() + 4) return 0;
        unsigned value = 0;
        for (size_t i = prefix.size(); i < name.size(); ++i) {
            if (name[i] < '0' || name[i] > '9') return 0;
            value = value * 10 + static_cast<unsigned>(name[i] - '0');
        }
        return value;
    };
    if (name == "utf-8" || name == "utf8") return CP_UTF8;
    if (name == "us-ascii" || name == "ascii" || name == "iso-8859-1" || name == "latin1") return kLatin1;
    if (const unsigned n = number("windows-"); n >= 1250 && n <= 1258) return n;
    if (const unsigned n = number("cp"); n >= 1250 && n <= 1258) return n;
    if (const unsigned n = number("iso-8859-"); n >= 2 && n <= 16 && n != 12) return n == 11 ? 874 : 28590 + n;
    if (name == "gb2312" || name == "gbk" || name == "gb18030" || name == "x-gbk") return 936;
    if (name == "big5" || name == "big5-hkscs") return 950;
    if (name == "shift_jis" || name == "shift-jis" || name == "sjis" || name == "x-sjis" || name == "ms_kanji") return 932;
    if (name == "euc-jp") return 20932;
    if (name == "euc-kr" || name == "ks_c_5601-1987") return 949;
    if (name == "koi8-r") return 20866;
    if (name == "koi8-u") return 21866;
    if (name == "tis-620" || name == "windows-874") return 874;
    return 0;
}

// What the sitemap says about its own charset (<meta ... charset=...>), looked for in the head of the file.
unsigned declaredCodePage(std::string_view text) noexcept {
    const std::string_view head = text.substr(0, 8192);
    for (size_t at = 0; at + 7 < head.size(); ++at) {
        if ((head[at] | 0x20) != 'c' || !startsWith(head.substr(at), "charset")) continue;
        size_t i = at + 7;
        while (i < head.size() && (head[i] == ' ' || head[i] == '=' || head[i] == '"' || head[i] == '\'')) ++i;
        size_t end = i;
        while (end < head.size() && (alnum(head[end]) || head[end] == '-' || head[end] == '_')) ++end;
        if (const unsigned page = labelCodePage(head.substr(i, end - i))) return page;
    }
    return 0;
}

std::wstring widenPage(std::string_view bytes, unsigned codePage) {
    if (bytes.empty()) return {};
    const int n = static_cast<int>(std::min<size_t>(bytes.size(), 1 << 20));
    for (const unsigned page : {codePage, kLatin1}) {
        if (!page) continue;
        const int need = MultiByteToWideChar(page, 0, bytes.data(), n, nullptr, 0);
        if (need <= 0) continue;
        std::wstring out(static_cast<size_t>(need), L'\0');
        if (MultiByteToWideChar(page, 0, bytes.data(), n, out.data(), need) > 0) return out;
    }
    std::wstring out;   // an unknown page: Latin-1 by hand
    for (int i = 0; i < n; ++i) out += static_cast<wchar_t>(static_cast<unsigned char>(bytes[static_cast<size_t>(i)]));
    return out;
}

// ---- entities ------------------------------------------------------------------------------------------------
constexpr std::string_view kLatin1Names[96] = {
    "nbsp", "iexcl", "cent", "pound", "curren", "yen", "brvbar", "sect", "uml", "copy", "ordf", "laquo", "not", "shy",
    "reg", "macr", "deg", "plusmn", "sup2", "sup3", "acute", "micro", "para", "middot", "cedil", "sup1", "ordm",
    "raquo", "frac14", "frac12", "frac34", "iquest", "Agrave", "Aacute", "Acirc", "Atilde", "Auml", "Aring", "AElig",
    "Ccedil", "Egrave", "Eacute", "Ecirc", "Euml", "Igrave", "Iacute", "Icirc", "Iuml", "ETH", "Ntilde", "Ograve",
    "Oacute", "Ocirc", "Otilde", "Ouml", "times", "Oslash", "Ugrave", "Uacute", "Ucirc", "Uuml", "Yacute", "THORN",
    "szlig", "agrave", "aacute", "acirc", "atilde", "auml", "aring", "aelig", "ccedil", "egrave", "eacute", "ecirc",
    "euml", "igrave", "iacute", "icirc", "iuml", "eth", "ntilde", "ograve", "oacute", "ocirc", "otilde", "ouml",
    "divide", "oslash", "ugrave", "uacute", "ucirc", "uuml", "yacute", "thorn", "yuml"};

struct Named {
    std::string_view name;
    wchar_t code;
};
constexpr Named kNamed[] = {{"quot", 34}, {"amp", 38}, {"apos", 39}, {"lt", 60}, {"gt", 62}, {"euro", 0x20ac},
                            {"hellip", 0x2026}, {"ndash", 0x2013}, {"mdash", 0x2014}, {"lsquo", 0x2018},
                            {"rsquo", 0x2019}, {"ldquo", 0x201c}, {"rdquo", 0x201d}, {"bull", 0x2022},
                            {"trade", 0x2122}, {"larr", 0x2190}, {"rarr", 0x2192}};

// 0 when `name` is not an entity we know.
char32_t entityCode(std::string_view name) noexcept {
    if (name.empty()) return 0;
    if (name[0] == '#') {
        unsigned long long value = 0;
        const bool hex = name.size() > 1 && (name[1] == 'x' || name[1] == 'X');
        const size_t first = hex ? 2 : 1;
        if (first >= name.size() || name.size() - first > 8) return 0;
        for (size_t i = first; i < name.size(); ++i) {
            const char c = name[i];
            unsigned digit;
            if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
            else if (hex && c >= 'a' && c <= 'f') digit = static_cast<unsigned>(c - 'a' + 10);
            else if (hex && c >= 'A' && c <= 'F') digit = static_cast<unsigned>(c - 'A' + 10);
            else return 0;
            value = value * (hex ? 16 : 10) + digit;
        }
        return value >= 1 && value <= 0x10ffff && !(value >= 0xd800 && value <= 0xdfff) ? static_cast<char32_t>(value) : 0;
    }
    for (const Named& entry : kNamed)
        if (name == entry.name) return entry.code;
    for (size_t i = 0; i < std::size(kLatin1Names); ++i)
        if (name == kLatin1Names[i]) return static_cast<char32_t>(160 + i);
    return 0;
}

void append(std::wstring& out, char32_t code) {
    if (code >= 0x10000) {
        code -= 0x10000;
        out += static_cast<wchar_t>(0xd800 + (code >> 10));
        out += static_cast<wchar_t>(0xdc00 + (code & 0x3ff));
    } else {
        out += static_cast<wchar_t>(code);
    }
}

std::wstring unescape(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != L'&') {
            out += text[i];
            continue;
        }
        const size_t semicolon = text.find(L';', i + 1);
        if (semicolon != text.npos && semicolon - i <= 10) {
            std::string name;
            bool plain = true;
            for (size_t k = i + 1; k < semicolon; ++k) {
                if (text[k] > 0x7f) plain = false;
                name += static_cast<char>(text[k]);
            }
            if (const char32_t code = plain ? entityCode(name) : 0) {
                append(out, code);
                i = semicolon;
                continue;
            }
        }
        out += L'&';
    }
    return out;
}

// ---- sitemap scanner -----------------------------------------------------------------------------------------
struct Tag {
    std::string_view name, body;   // name lower-case is not guaranteed: compare with iequals
    bool closing{};
    size_t end{};                  // index just past '>'
};

// Reads the tag that starts at s[start] == '<'. A '>' inside a quoted attribute value does not end it.
bool readTag(std::string_view s, size_t start, Tag& tag) noexcept {
    size_t i = start + 1;
    tag.closing = i < s.size() && s[i] == '/';
    if (tag.closing) ++i;
    const size_t nameStart = i;
    while (i < s.size() && (alnum(s[i]) || s[i] == '-' || s[i] == ':')) ++i;
    if (i == nameStart) return false;
    tag.name = s.substr(nameStart, i - nameStart);
    const size_t bodyStart = i, limit = std::min(s.size(), start + kMaxTag);
    char quote = 0, previous = 0;
    for (; i < limit; ++i) {
        const char c = s[i];
        if (quote) {
            if (c == quote) quote = 0;
        } else if ((c == '"' || c == '\'') && previous == '=') {
            quote = c;
        } else if (c == '>') {
            tag.body = s.substr(bodyStart, i - bodyStart);
            tag.end = i + 1;
            return true;
        }
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') previous = c;
    }
    return false;
}

// The value of attribute `wanted` in the body of a tag; `found` tells an empty value from a missing attribute.
std::string_view attribute(std::string_view body, std::string_view wanted, bool* found = nullptr) noexcept {
    if (found) *found = false;
    size_t i = 0;
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (i < body.size()) {
        while (i < body.size() && (space(body[i]) || body[i] == '/')) ++i;
        const size_t nameStart = i;
        while (i < body.size() && !space(body[i]) && body[i] != '=' && body[i] != '/') ++i;
        const std::string_view name = body.substr(nameStart, i - nameStart);
        while (i < body.size() && space(body[i])) ++i;
        std::string_view value;
        if (i < body.size() && body[i] == '=') {
            ++i;
            while (i < body.size() && space(body[i])) ++i;
            if (i < body.size() && (body[i] == '"' || body[i] == '\'')) {
                const char quote = body[i++];
                const size_t end = body.find(quote, i);
                value = body.substr(i, (end == body.npos ? body.size() : end) - i);
                i = end == body.npos ? body.size() : end + 1;
            } else {
                const size_t valueStart = i;
                while (i < body.size() && !space(body[i])) ++i;
                value = body.substr(valueStart, i - valueStart);
            }
        }
        if (!name.empty() && iequals(name, wanted)) {
            if (found) *found = true;
            return value;
        }
        if (i == nameStart) ++i;
    }
    return {};
}

class Scanner {
public:
    Scanner(std::string_view text, unsigned page, size_t limit) : text_(text), page_(page), limit_(limit) {}

    Sitemap run() {
        size_t pos = 0;
        while (pos < text_.size() && !full_) {
            const size_t lt = text_.find('<', pos);
            if (lt == text_.npos) break;
            if (text_.compare(lt, 4, "<!--") == 0) {
                const size_t close = text_.find("-->", lt + 4);
                if (close == text_.npos) break;
                pos = close + 3;
                continue;
            }
            Tag tag;
            if (!readTag(text_, lt, tag)) {
                pos = lt + 1;
                continue;
            }
            pos = tag.end;
            handle(tag);
        }
        flush();
        for (size_t i = 0; i + 1 < result_.nodes.size(); ++i)
            result_.nodes[i].folder = result_.nodes[i + 1].depth > result_.nodes[i].depth;
        return std::move(result_);
    }

private:
    void handle(const Tag& tag) {
        if (iequals(tag.name, "ul")) {
            flush();
            if (!tag.closing) ++depth_;
            else if (depth_ > 0) --depth_;
        } else if (iequals(tag.name, "li")) {
            flush();
        } else if (iequals(tag.name, "object")) {
            flush();
            open_ = !tag.closing;
            if (open_) {
                bool typed = false;
                const std::string_view type = attribute(tag.body, "type", &typed);
                sitemap_ = !typed || contains(type, "sitemap");
            }
        } else if (iequals(tag.name, "param") && open_ && sitemap_) {
            const std::string_view name = attribute(tag.body, "name");
            if (iequals(name, "Name") && !hasName_) {
                hasName_ = true;
                name_ = attribute(tag.body, "value");
            } else if (iequals(name, "Local") && !hasLocal_) {
                hasLocal_ = true;
                local_ = attribute(tag.body, "value");
            }
        }
    }

    void flush() {
        if (hasName_ || hasLocal_) {
            if (result_.nodes.size() >= limit_) {
                result_.truncated = true;
                full_ = true;
            } else {
                Node node;
                node.depth = static_cast<uint16_t>(std::min<unsigned>(depth_ > 0 ? depth_ - 1 : 0, kMaxDepth));
                node.title = decodeText(name_, page_);
                node.target = entryTarget(local_);
                if (node.title.empty()) node.title = targetTitle(node.target);
                result_.nodes.push_back(std::move(node));
            }
        }
        hasName_ = hasLocal_ = false;
        name_ = local_ = {};
    }

    // The Local value as UTF-8 with '/' separators (the anchor stays: it tells two entries of one page apart).
    std::string entryTarget(std::string_view written) const {
        written = trim(written.substr(0, kMaxTarget));
        std::string value = narrow(unescape(widenPage(written, page_)));
        std::ranges::replace(value, '\\', '/');
        for (char& c : value)
            if (static_cast<unsigned char>(c) < 0x20) c = '?';
        return value;
    }
    static std::wstring targetTitle(const std::string& target) {
        std::string_view name = target;
        name = name.substr(0, name.find('#'));
        name = name.substr(name.rfind('/') == name.npos ? 0 : name.rfind('/') + 1);
        return structured::tidy(widen(name));
    }

    std::string_view text_;
    unsigned page_;
    size_t limit_;
    Sitemap result_;
    unsigned depth_{};
    bool open_{}, sitemap_{}, hasName_{}, hasLocal_{}, full_{};
    std::string_view name_, local_;
};

std::string utf8FromUtf16(Bytes data, bool bigEndian) {
    std::wstring wide;
    wide.reserve(data.size() / 2);
    for (size_t i = 0; i + 1 < data.size(); i += 2) {
        const unsigned a = std::to_integer<unsigned>(data[i]), b = std::to_integer<unsigned>(data[i + 1]);
        wide += static_cast<wchar_t>(bigEndian ? a << 8 | b : b << 8 | a);
    }
    return narrow(wide);
}

// #SYSTEM writes names in the code page of the book, the directory of the file stores UTF-8.
std::string utf8Name(const std::string& name, unsigned codePage) {
    bool multibyte = false;
    if (validUtf8(name, multibyte)) return name;
    return narrow(widenPage(name, codePage));
}
}

// ---- #SYSTEM -------------------------------------------------------------------------------------------------
System parseSystem(Bytes data) {
    System out;
    const arc::View view(data);
    if (data.size() < 8) return out;
    out.version = view.le32(0);
    size_t pos = 4;
    int64_t unixTime = 0;
    while (pos + 4 <= data.size()) {
        const unsigned code = view.le16(pos), length = view.le16(pos + 2);
        pos += 4;
        if (length > data.size() - pos) break;
        const std::string_view body = view.text(pos, length);
        const arc::View record = view.sub(pos, length);
        pos += length;
        switch (code) {
        case 0: out.contents = plainName(body); out.found = true; break;
        case 1: out.index = plainName(body); out.found = true; break;
        case 2: out.topic = plainName(body); out.found = true; break;
        case 3: out.title = std::string(trim(cut(body))); out.found = true; break;
        case 4:
            if (length >= 20) {
                out.lcid = record.le32(0);
                out.fullText = record.le32(8) != 0;
                const uint64_t filetime = length >= 28 ? record.le64(20) : 0;
                constexpr uint64_t epoch = 11644473600ull;   // 1601 -> 1970 in seconds
                if (const uint64_t seconds = filetime / 10'000'000ull; seconds > epoch + 788918400ull &&
                                                                       seconds < epoch + 4102444800ull)
                    out.built = static_cast<int64_t>(seconds - epoch);
                out.found = true;
            }
            break;
        case 5: out.window = std::string(trim(cut(body))); break;
        case 6: out.compiled = std::string(trim(cut(body))); break;
        case 9: out.compiler = std::string(trim(cut(body))); break;
        case 10:
            if (length >= 4) unixTime = record.le32(0);
            break;
        default: break;
        }
    }
    if (!out.built && unixTime > 788918400 && unixTime < 4102444800) out.built = unixTime;
    const unsigned page = codePageOf(out.lcid);
    for (std::string* name : {&out.contents, &out.index, &out.topic, &out.window, &out.compiled}) *name = utf8Name(*name, page);
    return out;
}

// ---- sitemaps ------------------------------------------------------------------------------------------------
Sitemap parseSitemap(Bytes data, unsigned codePage, size_t maxNodes) {
    if (data.size() > kMaxSitemap) data = data.first(kMaxSitemap);
    std::string converted;
    std::string_view text = chars(data);
    unsigned page = codePage ? codePage : kLatin1;
    if (data.size() >= 3 && std::to_integer<unsigned>(data[0]) == 0xef && std::to_integer<unsigned>(data[1]) == 0xbb &&
        std::to_integer<unsigned>(data[2]) == 0xbf) {
        text.remove_prefix(3);
        page = kUtf8;
    } else if (data.size() >= 2 && ((data[0] == std::byte{0xff} && data[1] == std::byte{0xfe}) ||
                                    (data[0] == std::byte{0xfe} && data[1] == std::byte{0xff}))) {
        converted = utf8FromUtf16(data.subspan(2), data[0] == std::byte{0xfe});
        text = converted;
        page = kUtf8;
    } else if (const unsigned declared = declaredCodePage(text)) {
        page = declared;
    } else if (bool multibyte = false; validUtf8(text, multibyte) && multibyte) {
        page = kUtf8;
    }
    return Scanner(text, page, maxNodes).run();
}

// ---- helpers -------------------------------------------------------------------------------------------------
unsigned codePageOf(uint32_t lcid) noexcept {
    wchar_t name[LOCALE_NAME_MAX_LENGTH]{};
    if (!lcid || !LCIDToLocaleName(lcid, name, LOCALE_NAME_MAX_LENGTH, 0)) return 0;
    DWORD page = 0;
    if (!GetLocaleInfoEx(name, LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER, reinterpret_cast<LPWSTR>(&page),
                         sizeof page / sizeof(wchar_t)))
        return 0;
    return page > 1 && IsValidCodePage(page) ? page : 0;
}

std::wstring languageName(uint32_t lcid, bool localized) {
    wchar_t name[LOCALE_NAME_MAX_LENGTH]{};
    if (!lcid || !LCIDToLocaleName(lcid, name, LOCALE_NAME_MAX_LENGTH, 0)) return {};
    wchar_t text[128]{};
    const int n = GetLocaleInfoEx(name, localized ? LOCALE_SLOCALIZEDDISPLAYNAME : LOCALE_SENGLISHDISPLAYNAME, text,
                                  static_cast<int>(std::size(text)));
    return n > 1 ? structured::tidy(std::wstring_view(text, static_cast<size_t>(n - 1))) : std::wstring();
}

std::wstring decodeText(std::string_view bytes, unsigned codePage, size_t maxChars) {
    bytes = trim(bytes);
    if (bool multibyte = false; validUtf8(bytes, multibyte) && multibyte) codePage = kUtf8;
    return structured::clip(structured::tidy(unescape(widenPage(bytes, codePage))), maxChars);
}

std::wstring dateText(int64_t seconds) {
    if (seconds <= 0 || seconds > 253'402'300'799) return {};
    using namespace std::chrono;
    const year_month_day day{floor<days>(sys_seconds{std::chrono::seconds{seconds}})};
    wchar_t text[16];
    swprintf_s(text, L"%04d-%02u-%02u", static_cast<int>(day.year()), static_cast<unsigned>(day.month()),
               static_cast<unsigned>(day.day()));
    return text;
}

std::string entryName(std::string_view written) {
    std::string name(trim(cut(written)));
    std::ranges::replace(name, '\\', '/');
    if (name.find(':') != name.npos && name.find(':') < name.find('/')) return {};   // ms-its:, http:, mailto:, ...
    name = name.substr(0, name.find_first_of("#?"));
    std::vector<std::string_view> parts;
    for (size_t start = 0; start <= name.size();) {
        const size_t end = std::min(name.find('/', start), name.size());
        const std::string_view part = std::string_view(name).substr(start, end - start);
        if (part == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        start = end + 1;
    }
    if (parts.empty()) return {};
    std::string result;
    for (const auto part : parts) {
        result += '/';
        result += part;
    }
    return result;
}
}
