#include "stream_sniff.h"
#include "stream_bzip2.h"
#include "stream_zstd.h"
#include "tools.h"
#include <cctype>
#include <cstring>

namespace eve::stream {
namespace {
struct Magic {
    std::string_view bytes;
    Content kind;
};
constexpr Magic magics[]{
    {"\x89PNG\r\n\x1a\n"sv, Content::png},
    {"\xff\xd8\xff"sv, Content::jpeg},
    {"GIF87a"sv, Content::gif},
    {"GIF89a"sv, Content::gif},
    {"%PDF-"sv, Content::pdf},
    {"PK\x03\x04"sv, Content::zip},
    {"PK\x05\x06"sv, Content::zip},
    {"\x1f\x8b"sv, Content::gzip},
    {"\xfd""7zXZ\0"sv, Content::xz},
    {"7z\xbc\xaf\x27\x1c"sv, Content::sevenZip},
    {"Rar!\x1a\x07"sv, Content::rar},
    {"SQLite format 3\0"sv, Content::sqlite},
    {"\x7f""ELF"sv, Content::elf},
    {"\xd4\xc3\xb2\xa1"sv, Content::pcap},
    {"\xa1\xb2\xc3\xd4"sv, Content::pcap},
    {"\x4d\x3c\xb2\xa1"sv, Content::pcap},
    {"\xa1\xb2\x3c\x4d"sv, Content::pcap},
    {"\x0a\x0d\x0d\x0a"sv, Content::pcap},
};

// A cut payload may end inside a UTF-8 sequence: leave that incomplete tail out of the checks.
std::string_view withoutPartialTail(std::string_view s) noexcept {
    for (size_t back = 1; back <= 3 && back <= s.size(); ++back) {
        const auto c = static_cast<unsigned char>(s[s.size() - back]);
        if ((c & 0xc0) == 0x80) continue;
        if (c >= 0xc0) {
            const size_t need = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2;
            if (need > back) return s.substr(0, s.size() - back);
        }
        break;
    }
    return s;
}

bool validUtf8(std::string_view s) noexcept {
    for (size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        const size_t length = c >= 0xc2 && c <= 0xdf ? 2 : (c & 0xf0) == 0xe0 ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
        if (!length || s.size() - i < length) return false;
        for (size_t k = 1; k < length; ++k)
            if ((static_cast<unsigned char>(s[i + k]) & 0xc0) != 0x80) return false;
        const auto second = static_cast<unsigned char>(s[i + 1]);
        if ((c == 0xe0 && second < 0xa0) || (c == 0xed && second > 0x9f) || (c == 0xf0 && second < 0x90) ||
            (c == 0xf4 && second > 0x8f))
            return false;   // overlong, surrogate or beyond U+10FFFF
        i += length;
    }
    return true;
}

// Text has no NUL and hardly any control characters other than the usual whitespace, BEL, BS and ESC.
Content classifyText(std::string_view s) noexcept {
    size_t controls = 0;
    bool high = false;
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c == 0) return Content::binary;
        if (c >= 0x80) high = true;
        else if (c < 0x20 ? !(c == 7 || c == 8 || (c >= 9 && c <= 13) || c == 27) : c == 0x7f) ++controls;
    }
    if (controls * 100 > s.size()) return Content::binary;
    if (!high) return Content::ascii;
    return validUtf8(s) ? Content::utf8 : Content::latin;
}

bool startsWithNoCase(std::string_view s, std::string_view lowerPrefix) noexcept {
    if (s.size() < lowerPrefix.size()) return false;
    for (size_t i = 0; i < lowerPrefix.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(s[i])) != lowerPrefix[i]) return false;
    return true;
}

// `[` and `{` also open many log lines, so the first element must look like JSON too.
bool jsonStart(std::string_view s) noexcept {
    const auto skip = [&](size_t i) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
        return i;
    };
    size_t i = skip(0);
    if (i >= s.size() || (s[i] != '{' && s[i] != '[')) return false;
    const bool object = s[i] == '{';
    i = skip(i + 1);
    if (i >= s.size()) return false;
    const char c = s[i];
    if (object) return c == '"' || c == '}';
    if (c == '{' || c == '[' || c == '"' || c == ']') return true;
    constexpr auto none = std::string_view::npos;
    const auto digits = [&](size_t at) {   // end of the digit run starting at `at`
        const size_t begin = at;
        while (at < s.size() && s[at] >= '0' && s[at] <= '9') ++at;
        return at > begin ? at : none;
    };
    size_t end = none;
    for (const auto literal : {"true"sv, "false"sv, "null"sv})
        if (s.substr(i).starts_with(literal)) end = i + literal.size();
    if (end == none) {
        end = digits(i + (c == '-' ? 1 : 0));
        if (end != none && end < s.size() && s[end] == '.') end = digits(end + 1);
        if (end != none && end < s.size() && (s[end] == 'e' || s[end] == 'E')) {
            end += 1;
            if (end < s.size() && (s[end] == '+' || s[end] == '-')) ++end;
            end = digits(end);
        }
    }
    if (end == none) return false;
    end = skip(end);
    if (end >= s.size()) return false;
    if (s[end] == ',') return true;
    if (s[end] != ']') return false;
    const auto after = skip(end + 1);   // "[12] items" is a log line, "[12]" is a document
    return after >= s.size() || s[after] == ',' || s[after] == ']' || s[after] == '}';
}

Content refine(std::string_view s, Content text) noexcept {
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
    const auto rest = s.substr(i);
    if (startsWithNoCase(rest, "<?xml")) return Content::xml;
    if (startsWithNoCase(rest, "<!doctype html") || startsWithNoCase(rest, "<html")) return Content::html;
    return jsonStart(rest) ? Content::json : text;
}

bool isPe(std::string_view s) noexcept {
    if (!s.starts_with("MZ"sv) || s.size() < 0x40) return false;
    uint32_t offset{};
    std::memcpy(&offset, s.data() + 0x3c, sizeof offset);
    return offset <= s.size() - 4 && s.substr(offset, 4) == "PE\0\0"sv;
}

std::string fromUtf16(Bytes head) {
    const bool little = octet(head, 0) == 0xff;
    std::wstring wide;
    wide.reserve(head.size() / 2);
    for (size_t i = 2; i + 1 < head.size(); i += 2)
        wide.push_back(static_cast<wchar_t>(little ? octet(head, i) | octet(head, i + 1) << 8
                                                   : octet(head, i) << 8 | octet(head, i + 1)));
    return narrow(wide);
}
}

Content sniffContent(Bytes head) noexcept {
    if (head.empty()) return Content::empty;
    const auto s = chars(head);
    for (const auto& magic : magics)
        if (s.starts_with(magic.bytes)) return magic.kind;
    if (s.starts_with("RIFF"sv) && s.size() >= 12 && s.substr(8, 4) == "WEBP"sv) return Content::webp;
    if (looksLikeBzip2(head)) return Content::bzip2;
    if (looksLikeZstd(head)) return Content::zstd;
    if (isPe(s)) return Content::pe;
    if (s.size() >= 2 && ((octet(head, 0) == 0xff && octet(head, 1) == 0xfe) || (octet(head, 0) == 0xfe && octet(head, 1) == 0xff))) {
        const bool utf32 = s.size() >= 4 && octet(head, 2) == 0 && octet(head, 3) == 0;
        return utf32 ? Content::binary : Content::utf16;
    }
    const auto body = s.starts_with("\xef\xbb\xbf"sv) ? s.substr(3) : s;
    const auto kind = classifyText(withoutPartialTail(body));
    return isText(kind) ? refine(body, kind) : kind;
}

std::wstring_view contentName(Content kind) noexcept {
    switch (kind) {
    case Content::empty: return L"Empty";
    case Content::ascii: return L"ASCII text";
    case Content::utf8: return L"UTF-8 text";
    case Content::latin: return L"Text (8-bit)";
    case Content::utf16: return L"UTF-16 text";
    case Content::xml: return L"XML document";
    case Content::html: return L"HTML document";
    case Content::json: return L"JSON data";
    case Content::png: return L"PNG image";
    case Content::jpeg: return L"JPEG image";
    case Content::gif: return L"GIF image";
    case Content::webp: return L"WebP image";
    case Content::pdf: return L"PDF document";
    case Content::zip: return L"ZIP archive";
    case Content::gzip: return L"gzip data";
    case Content::bzip2: return L"bzip2 data";
    case Content::xz: return L"XZ data";
    case Content::zstd: return L"Zstandard data";
    case Content::sevenZip: return L"7-Zip archive";
    case Content::rar: return L"RAR archive";
    case Content::sqlite: return L"SQLite database";
    case Content::elf: return L"ELF executable";
    case Content::pe: return L"Windows executable";
    case Content::pcap: return L"Packet capture";
    case Content::binary: break;
    }
    return L"Binary data";
}

std::vector<std::string> textLines(Bytes head, Content kind, size_t count, size_t width) {
    std::string converted;
    std::string_view text;
    if (kind == Content::utf16) {
        converted = fromUtf16(head);
        text = converted;
    } else {
        text = chars(head);
        if (text.starts_with("\xef\xbb\xbf"sv)) text.remove_prefix(3);
    }
    std::vector<std::string> lines;
    std::string line;
    const auto finish = [&] {
        if (line.size() >= width) line.resize(withoutPartialTail(line).size());
        lines.push_back(std::move(line));
        line.clear();
    };
    for (size_t i = 0; i < text.size() && lines.size() < count; ++i) {
        const char c = text[i];
        if (c == '\n' || c == '\r') {
            if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
            finish();
        } else if (c == '\x1b') {
            if (i + 1 < text.size() && text[i + 1] == '[')
                for (i += 2; i < text.size() && (text[i] < 0x40 || text[i] > 0x7e); ++i) {}
        } else if (line.size() < width) {
            if (c == '\t') line.append(4, ' ');
            else line.push_back(c);
        }
    }
    if (lines.size() < count && !line.empty()) finish();
    return lines;
}
}
