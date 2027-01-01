#include "txt_doc.h"
#include "txt_subs.h"

namespace eve::txt {
namespace {
unsigned byteAt(std::string_view s, size_t i) { return static_cast<unsigned char>(s[i]); }

// Extensions shared with binary formats: they get stricter binary detection so Explorer keeps its default.
bool weak(std::string_view extension) {
    static constexpr std::string_view list[]{".sub", ".s", ".cfg", ".conf", ".vert", ".frag", ".comp", ".ml", ".r",
                                             ".fs", ".mk"};
    return std::ranges::contains(list, extension);
}
bool control(unsigned c) {
    return (c < 0x20 && c != '\t' && c != '\n' && c != '\r' && c != '\f' && c != 0x1b && c != 0x1a) || c == 0x7f;
}

struct Scan {
    size_t multibyte{}, invalid{}, nonAscii{};
    bool c1{};   // a byte in 0x80-0x9f, which only Windows-1252 (not Latin-1) gives a meaning to
};
Scan scan(std::string_view s) {
    Scan found;
    for (size_t i = 0; i < s.size();) {
        const unsigned c = byteAt(s, i);
        if (c < 0x80) { ++i; continue; }
        const size_t length = c >= 0xf8 ? 0 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc2 ? 2 : 0;
        bool valid = length && i + length <= s.size();
        for (size_t k = 1; valid && k < length; ++k) valid = (byteAt(s, i + k) & 0xc0) == 0x80;
        if (valid) {
            ++found.multibyte;
            found.nonAscii += length;
            i += length;
        } else {
            ++found.invalid;
            ++found.nonAscii;
            found.c1 |= c < 0xa0;
            ++i;
        }
    }
    return found;
}
// Drops a multi-byte sequence cut by the end of a prefix.
std::string_view completeUtf8(std::string_view s) {
    size_t i = s.size(), continuation = 0;
    while (i > 0 && continuation < 3 && (byteAt(s, i - 1) & 0xc0) == 0x80) { --i; ++continuation; }
    if (i == 0) return s;
    const unsigned lead = byteAt(s, i - 1);
    const size_t need = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
    return continuation + 1 < need ? s.substr(0, i - 1) : s;
}
enum class Coding { utf8, lossy, latin1, binary };
Coding classify(std::string_view s, bool strict) {
    size_t controls = 0;
    for (const char c : s) {
        if (!c) return Coding::binary;
        controls += control(static_cast<unsigned char>(c));
    }
    if (controls * (strict ? 100 : 20) > s.size()) return Coding::binary;
    const auto found = scan(s);
    if (!found.invalid) return Coding::utf8;
    if (found.multibyte && found.invalid * 4 <= found.multibyte) return Coding::lossy;
    return found.nonAscii * 100 <= s.size() * (strict ? 10 : 30) ? Coding::latin1 : Coding::binary;
}

struct Decoded {
    std::wstring text, encoding;
};
Result<Decoded> decode(Bytes data, bool partial) {
    const auto bytes = chars(data);
    Decoded d;
    if (bytes.starts_with("\xff\xfe") || bytes.starts_with("\xfe\xff")) {
        size_t size = data.size();
        if (size % 2) {
            if (!partial) return fail("Truncated UTF-16");
            --size;
        }
        const bool little = octet(data, 0) == 0xff;
        d.encoding = little ? L"UTF-16LE" : L"UTF-16BE";
        d.text.resize(size / 2 - 1);
        for (size_t i = 0; i < d.text.size(); ++i) {
            const auto first = octet(data, 2 + i * 2), second = octet(data, 3 + i * 2);
            d.text[i] = static_cast<wchar_t>(little ? first | second << 8 : second | first << 8);
        }
        if (partial && !d.text.empty() && (d.text.back() & 0xfc00) == 0xd800) d.text.pop_back();
        return d;
    }
    const bool bom = bytes.starts_with("\xef\xbb\xbf");
    std::string_view body = bom ? bytes.substr(3) : bytes;
    if (partial) body = completeUtf8(body);
    const auto size = static_cast<int>(body.size());
    UINT page = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    d.encoding = bom ? L"UTF-8 BOM" : L"UTF-8";
    int length = size ? MultiByteToWideChar(page, flags, body.data(), size, nullptr, 0) : 0;
    if (size && !length) {
        flags = 0;
        const auto found = scan(body);
        if (!bom && !(found.multibyte && found.invalid * 4 <= found.multibyte)) {
            page = 1252;
            d.encoding = found.c1 ? L"Windows-1252" : L"Latin-1";
        }
        length = MultiByteToWideChar(page, flags, body.data(), size, nullptr, 0);
    }
    if (size && !length) return fail("Cannot decode UTF-8", HRESULT_FROM_WIN32(GetLastError()));
    d.text.resize(length);
    if (size && !MultiByteToWideChar(page, flags, body.data(), size, d.text.data(), length))
        return fail("Cannot decode UTF-8", HRESULT_FROM_WIN32(GetLastError()));
    return d;
}

bool masked(wchar_t c) noexcept {
    return c < 0x20 || (c >= 0x7f && c < 0xa0) || (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069);
}
}

bool acceptable(std::string_view extension, Bytes prefix) {
    const auto s = chars(prefix);
    if (s.empty()) return false;
    if (s.starts_with("\xff\xfe") || s.starts_with("\xfe\xff")) {
        if (s.size() % 2 || s.starts_with("\xff\xfe\0\0"sv)) return false;
    } else if (classify(completeUtf8(s), weak(extension)) == Coding::binary) {
        return false;
    }
    if (extension != ".sub") return true;
    auto decoded = decode(prefix, true);
    return decoded && looksLikeSubtitles(decoded->text);
}

Table detectTable(std::string_view extension, View text) {
    if (extension != ".csv" && extension != ".tsv") return {};
    size_t commas{}, semicolons{}, tabs{};
    bool quoted = false;
    for (const auto c : text) {
        if (c == L'"') quoted = !quoted;
        if (quoted) continue;
        if (c == L'\n' || c == L'\r') break;
        if (c == L',') ++commas;
        if (c == L';') ++semicolons;
        if (c == L'\t') ++tabs;
    }
    if (extension == ".tsv") return {L'\t', tabs + 1};
    if (semicolons > commas) return {L';', semicolons + 1};
    return {L',', commas + 1};
}

std::wstring cell(View& row, wchar_t delimiter) {
    bool quoted = false;
    std::wstring result;
    while (!row.empty()) {
        const auto c = row.front();
        row.remove_prefix(1);
        if (c == delimiter && !quoted) break;
        if (c == L'"') {
            if (quoted && row.starts_with(L'"')) row.remove_prefix(1);
            else { quoted = !quoted; continue; }
        }
        if (result.size() < columnLimit) result += c;
    }
    return result;
}

syntax::Lexer Model::lexerBefore(size_t index) const {
    std::scoped_lock lock(guard);
    if (marks.empty()) marks.emplace_back(*grammar);
    const size_t wanted = index / checkpointEvery;
    while (marks.size() <= wanted) {
        syntax::Lexer next = marks.back();
        const size_t from = (marks.size() - 1) * checkpointEvery;
        for (size_t i = from; i < from + checkpointEvery; ++i) next.skim(line(i), line(i + 1));
        marks.push_back(std::move(next));
    }
    syntax::Lexer lexer = marks[wanted];
    for (size_t i = wanted * checkpointEvery; i < index; ++i) lexer.skim(line(i), line(i + 1));
    return lexer;
}

namespace {
void indexLines(Model& model) {
    const std::wstring& t = model.text;
    model.lines.reserve(static_cast<size_t>(std::ranges::count(t, L'\n')) + 1);
    uint32_t begin = 0;
    for (size_t i = 0; i < t.size(); ++i) {
        const wchar_t c = t[i];
        if (c != L'\n' && c != L'\r') continue;
        model.lines.push_back({begin, static_cast<uint32_t>(i)});
        if (c == L'\r' && i + 1 < t.size() && t[i + 1] == L'\n') ++i;
        begin = static_cast<uint32_t>(i + 1);
    }
    if (begin < t.size()) model.lines.push_back({begin, static_cast<uint32_t>(t.size())});
}
Result<std::shared_ptr<Model>> build(const Document& doc, Bytes data, uint64_t fileBytes) {
    auto decoded = decode(data, data.size() < fileBytes);
    if (!decoded) return std::unexpected(decoded.error());
    if (decoded->text.empty()) return fail("Empty or binary text");
    if (decoded->encoding.starts_with(L"UTF-16")) {
        // UTF-16 cannot be screened by the byte probe, so check the decoded characters.
        const View head = View(decoded->text).substr(0, 65536);
        const auto controls = std::ranges::count_if(head, [](wchar_t c) { return masked(c) && !View(L"\t\n\r\f\x1b\x1a").contains(c); });
        if (controls * 20 > static_cast<ptrdiff_t>(head.size())) return fail("Empty or binary text");
    }
    auto model = std::make_shared<Model>();
    model->extension = doc.extension;
    model->text = std::move(decoded->text);
    model->encoding = std::move(decoded->encoding);
    model->fileBytes = fileBytes;
    model->truncated = data.size() < fileBytes;
    model->grammar = &syntax::grammarFor(doc.extension);
    model->table = detectTable(doc.extension, model->text);
    indexLines(*model);
    return model;
}
std::mutex loading;
}

Result<std::shared_ptr<const Model>> load(const Document& doc, bool whole) {
    const uint64_t size = doc.stream ? doc.stream->size() : doc.data.size();
    const auto needed = static_cast<size_t>(std::min<uint64_t>(size, previewBytes));
    std::scoped_lock lock(loading);
    if (doc.cache) return std::static_pointer_cast<const Model>(doc.cache);
    Buffer rest;
    Bytes data = doc.data.size() > previewBytes ? Bytes(doc.data).first(previewBytes) : Bytes(doc.data);
    const bool complete = data.size() >= needed;
    if (!complete && whole && doc.stream) {
        auto more = doc.stream->read(data.size(), needed - data.size());
        if (!more) return std::unexpected(more.error());
        rest.assign(doc.data.begin(), doc.data.end());
        rest.insert(rest.end(), more->begin(), more->end());
        data = rest;
    }
    auto model = build(doc, data, std::max<uint64_t>(size, data.size()));
    if (!model) return std::unexpected(model.error());
    if (complete || whole) doc.cache = *model;
    return std::shared_ptr<const Model>(std::move(*model));
}

void show(View raw, std::vector<syntax::Span>& spans, Shown& out, size_t limit) {
    const View head = raw.substr(0, limit);
    if (std::ranges::none_of(head, [](wchar_t c) { return c == L'\t' || masked(c); })) {
        out.view = head;
        return;
    }
    out.text.clear();
    out.map.clear();
    for (const wchar_t c : head) {
        out.map.push_back(static_cast<uint32_t>(out.text.size()));
        if (c == L'\t') out.text.append(4 - out.text.size() % 4, L' ');
        else out.text.push_back(masked(c) ? L'\u00b7' : c);
    }
    out.map.push_back(static_cast<uint32_t>(out.text.size()));
    for (auto& span : spans) {
        const size_t from = std::min<size_t>(span.start, head.size());
        const size_t to = std::min<size_t>(span.start + span.length, head.size());
        span.start = out.map[from];
        span.length = out.map[to] - out.map[from];
    }
    std::erase_if(spans, [](const syntax::Span& span) { return span.length == 0; });
    out.view = out.text;
}
}
