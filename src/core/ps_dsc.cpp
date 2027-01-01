#include "ps_dsc.h"

#include "raw_jpeg.h"
#include "tools.h"
#include <charconv>
#include <cmath>

namespace eve::ps {
namespace {
constexpr size_t maxLines = 4000;              // DSC header comments never come close to this
constexpr size_t maxValue = 512;               // kept bytes of one comment value
constexpr size_t maxThumbnailText = 1536 * 1024;
constexpr size_t maxThumbnailBytes = 1 * MiB;
constexpr size_t maxThumbnails = 4;
constexpr size_t maxPackets = 3;
constexpr size_t maxPacketBytes = 4 * MiB;
constexpr double maxCoordinate = 1e7;
constexpr UINT maxPreviewSide = 16384;

constexpr std::string_view blanks = " \t\r\n\f\v";

std::string_view trim(std::string_view s) noexcept {
    const auto first = s.find_first_not_of(blanks);
    if (first == s.npos) return {};
    return s.substr(first, s.find_last_not_of(blanks) - first + 1);
}

// Lines end with CR, LF or CRLF (Macintosh, Unix and DOS files all occur).
class Lines {
    std::string_view text_;
    size_t at_ = 0;
public:
    explicit Lines(std::string_view text) : text_(text) {}
    bool next(std::string_view& line) noexcept {
        if (at_ >= text_.size()) return false;
        const auto end = text_.find_first_of("\r\n", at_);
        if (end == text_.npos) {
            line = text_.substr(at_);
            at_ = text_.size();
            return true;
        }
        line = text_.substr(at_, end - at_);
        at_ = end + 1;
        if (text_[end] == '\r' && at_ < text_.size() && text_[at_] == '\n') ++at_;
        return true;
    }
};

bool lineStart(std::string_view text, size_t at) noexcept {
    return !at || text[at - 1] == '\n' || text[at - 1] == '\r';
}

std::optional<Box> parseBox(std::string_view v) {
    double n[4];
    for (auto& x : n) {
        v = trim(v);
        if (v.starts_with('+')) v.remove_prefix(1);
        const auto [end, error] = std::from_chars(v.data(), v.data() + v.size(), x);
        if (error != std::errc{} || !std::isfinite(x) || std::abs(x) > maxCoordinate) return std::nullopt;
        v.remove_prefix(static_cast<size_t>(end - v.data()));
    }
    const Box box{n[0], n[1], n[2], n[3]};
    if (!(box.width() > 0 && box.height() > 0)) return std::nullopt;
    return box;
}

int parseInt(std::string_view v, int limit) {
    v = trim(v);
    int n{};
    const auto [end, error] = std::from_chars(v.data(), v.data() + v.size(), n);
    return error == std::errc{} && n > 0 && n <= limit ? n : 0;
}

// Header comments and trailer comments are read the same way; a field is only ever set once, so the values of the
// header win and the trailer supplies the ones that were declared "(atend)".
void apply(Dsc& d, std::string_view key, std::string_view value) {
    if (value.starts_with("(atend)")) return;
    if (key == "Title") { if (d.title.empty()) d.title = psString(value); }
    else if (key == "Creator") { if (d.creator.empty()) d.creator = psString(value); }
    else if (key == "For") { if (d.author.empty()) d.author = psString(value); }
    else if (key == "CreationDate") { if (d.date.empty()) d.date = psString(value); }
    else if (key == "BoundingBox") { if (!d.box) d.box = parseBox(value); }
    else if (key == "HiResBoundingBox") { if (!d.hiRes) d.hiRes = parseBox(value); }
    else if (key == "Pages") { if (!d.pages) d.pages = static_cast<uint32_t>(parseInt(value, 1000000)); }
    else if (key == "LanguageLevel") { if (!d.languageLevel) d.languageLevel = parseInt(value, 3); }
}

std::optional<std::pair<std::string_view, std::string_view>> comment(std::string_view line) {
    if (!line.starts_with("%%")) return std::nullopt;
    line.remove_prefix(2);
    const auto colon = line.find(':');
    if (colon == line.npos) return std::pair{trim(line), std::string_view{}};
    return std::pair{trim(line.substr(0, colon)), trim(line.substr(colon + 1))};
}

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// XML character data with the predefined and numeric entities resolved.
std::string unescape(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size() && out.size() < maxValue * 4; ++i) {
        if (s[i] != '&') { out += s[i]; continue; }
        const auto semicolon = s.find(';', i);
        if (semicolon == s.npos || semicolon - i > 10) { out += s[i]; continue; }
        const auto name = s.substr(i + 1, semicolon - i - 1);
        uint32_t cp = 0;
        if (name == "amp") cp = '&';
        else if (name == "lt") cp = '<';
        else if (name == "gt") cp = '>';
        else if (name == "quot") cp = '"';
        else if (name == "apos") cp = '\'';
        else if (name.size() > 1 && name[0] == '#') {
            const bool hex = name[1] == 'x' || name[1] == 'X';
            const auto digits = name.substr(hex ? 2 : 1);
            const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), cp, hex ? 16 : 10);
            if (error != std::errc{} || end != digits.data() + digits.size() || cp > 0x10FFFF ||
                (cp >= 0xD800 && cp < 0xE000)) cp = 0;
        }
        if (!cp) { out += s[i]; continue; }
        appendUtf8(out, cp);
        i = semicolon;
    }
    return out;
}

struct Element {
    std::string_view inner;
    size_t end{};   // just past the closing tag
};
// The first <name ...>...</name> element at or after `from`. Gives up at the first unbalanced tag, which keeps
// the scan linear on hostile input.
std::optional<Element> element(std::string_view text, std::string_view name, size_t from = 0) {
    const std::string open = "<" + std::string(name);
    for (size_t at = text.find(open, from); at != text.npos; at = text.find(open, at + 1)) {
        const auto next = at + open.size();
        if (next >= text.size()) break;
        const char c = text[next];
        if (c != '>' && c != '/' && c != ' ' && c != '\t' && c != '\r' && c != '\n') continue;   // a longer tag name
        const auto close = text.find('>', next);
        if (close == text.npos) break;
        if (text[close - 1] == '/') return Element{{}, close + 1};
        const std::string end = "</" + std::string(name) + ">";
        const auto stop = text.find(end, close + 1);
        if (stop == text.npos) break;
        return Element{text.substr(close + 1, stop - close - 1), stop + end.size()};
    }
    return std::nullopt;
}

// xmp:CreatorTool="..." as written by the compact RDF form.
std::optional<std::string_view> attribute(std::string_view text, std::string_view name) {
    const std::string key = " " + std::string(name) + "=\"";
    const auto at = text.find(key);
    if (at == text.npos) return std::nullopt;
    const auto start = at + key.size(), stop = text.find('"', start);
    if (stop == text.npos) return std::nullopt;
    return text.substr(start, stop - start);
}

std::string plainValue(std::string_view text, std::string_view name) {
    if (const auto e = element(text, name); e && !trim(e->inner).empty()) return unescape(trim(e->inner));
    if (const auto a = attribute(text, name)) return unescape(trim(*a));
    return {};
}

std::string titleValue(std::string_view text) {
    if (const auto e = element(text, "dc:title")) {
        const auto item = element(e->inner, "rdf:li");
        return unescape(trim(item ? item->inner : e->inner));
    }
    if (const auto a = attribute(text, "dc:title")) return unescape(trim(*a));
    return {};
}

// Whitespace and the character references that wrap long base64 lines (&#xA; ...) are not part of the data.
std::string compactBase64(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '&') {
            const auto semicolon = text.find(';', i);
            if (i + 1 >= text.size() || text[i + 1] != '#' || semicolon == text.npos || semicolon - i > 8) return {};
            i = semicolon;
        } else if (blanks.find(c) == blanks.npos) out += c;
    }
    return out;
}

void readThumbnails(std::string_view packet, Xmp& xmp) {
    size_t from = 0;
    while (xmp.thumbnails.size() < maxThumbnails) {
        const auto image = element(packet, "xmpGImg:image", from);
        if (!image) break;
        from = image->end;
        if (image->inner.size() > maxThumbnailText) continue;
        auto decoded = base64Decode(compactBase64(image->inner), maxThumbnailBytes);
        if (!decoded || decoded->empty()) continue;
        const auto info = raw::inspectJpeg(*decoded, false, true);
        if (info.state != raw::JpegInfo::State::ok) continue;
        xmp.thumbnails.push_back({info.width, info.height, std::move(*decoded)});
    }
}
}

std::string psString(std::string_view value) {
    value = trim(value);
    if (!value.starts_with('(')) return std::string(value.substr(0, maxValue));
    std::string out;
    int depth = 0;
    for (size_t i = 0; i < value.size() && out.size() < maxValue; ++i) {
        const char c = value[i];
        if (c == '\\') {
            if (++i >= value.size()) break;
            const char e = value[i];
            if (e >= '0' && e <= '7') {
                int code = 0;
                for (int digits = 0; digits < 3 && i < value.size() && value[i] >= '0' && value[i] <= '7'; ++digits, ++i)
                    code = code * 8 + (value[i] - '0');
                --i;
                out += static_cast<char>(code & 0xFF);
            } else if (e == '\r' || e == '\n') {
                if (e == '\r' && i + 1 < value.size() && value[i + 1] == '\n') ++i;
            } else if (e == 'n' || e == 'r' || e == 't' || e == 'b' || e == 'f') out += ' ';
            else out += e;
        } else if (c == '(') {
            if (depth++ > 0) out += c;
        } else if (c == ')') {
            if (--depth <= 0) break;
            out += c;
        } else out += c;
    }
    return std::string(trim(out));
}

Dsc parseDsc(std::string_view header, std::string_view trailer) {
    Dsc d;
    Lines lines(header);
    std::string_view line;
    if (!lines.next(line) || !line.starts_with("%!")) return d;
    const auto banner = trim(line.substr(2, 96));
    d.epsf = banner.contains("EPSF");
    if (banner.starts_with("PS-Adobe")) d.version = std::string(banner);   // a bare "%!PS" program declares no DSC version
    size_t count = 0;
    while (lines.next(line) && ++count < maxLines) {
        if (line.empty()) continue;
        if (line[0] != '%') break;
        if (line.starts_with("%AI")) d.illustrator = true;
        const auto c = comment(line);
        if (!c) continue;
        if (c->first == "EndComments") break;
        apply(d, c->first, c->second);
    }
    if (d.creator.find("Illustrator") != std::string::npos) d.illustrator = true;

    size_t at = trailer.rfind("%%Trailer");
    while (at != trailer.npos && !lineStart(trailer, at)) at = at ? trailer.rfind("%%Trailer", at - 1) : trailer.npos;
    if (at != trailer.npos) {
        Lines tail(trailer.substr(at));
        tail.next(line);
        for (size_t n = 0; tail.next(line) && n < maxLines; ++n) {
            if (const auto c = comment(line)) {
                if (c->first == "EOF") break;
                apply(d, c->first, c->second);
            }
        }
        if (d.creator.find("Illustrator") != std::string::npos) d.illustrator = true;
    }
    return d;
}

Xmp parseXmp(std::string_view text) {
    Xmp xmp;
    size_t from = 0;
    for (size_t n = 0; n < maxPackets; ++n) {
        auto begin = text.find("<?xpacket begin", from);
        if (begin == text.npos) begin = text.find("<x:xmpmeta", from);
        if (begin == text.npos) break;
        auto end = text.find("<?xpacket end", begin);
        end = end == text.npos ? text.size() : end;
        end = std::min(end, begin + maxPacketBytes);
        const auto packet = text.substr(begin, end - begin);
        from = std::max(end, begin + 1);
        if (xmp.title.empty()) xmp.title = titleValue(packet);
        if (xmp.creator.empty()) xmp.creator = plainValue(packet, "xmp:CreatorTool");
        if (xmp.created.empty()) xmp.created = plainValue(packet, "xmp:CreateDate");
        readThumbnails(packet, xmp);
    }
    return xmp;
}

std::optional<TextBitmap> parsePreview(std::string_view text) {
    size_t at = 0;
    for (;;) {
        at = text.find("%%BeginPreview:", at);
        if (at == text.npos) return std::nullopt;
        if (lineStart(text, at)) break;
        at += 2;
    }
    Lines lines(text.substr(at));
    std::string_view line;
    lines.next(line);
    line = trim(line.substr(15));
    uint32_t n[4]{};
    for (auto& x : n) {
        line = trim(line);
        const auto [end, error] = std::from_chars(line.data(), line.data() + line.size(), x);
        if (error != std::errc{}) return std::nullopt;
        line.remove_prefix(static_cast<size_t>(end - line.data()));
    }
    const uint32_t w = n[0], h = n[1], depth = n[2];
    if (!w || !h || w > maxPreviewSide || h > maxPreviewSide || uint64_t(w) * h > maxPixels) return std::nullopt;
    if (depth != 1 && depth != 2 && depth != 4 && depth != 8) return std::nullopt;
    const size_t rowBytes = (size_t(w) * depth + 7) / 8, need = rowBytes * h;
    TextBitmap bitmap{w, h, depth, {}};
    bitmap.rows.reserve(std::min(need, text.size() / 2));   // a tiny text cannot promise a 16 MiB bitmap
    int pending = -1;   // high nibble waiting for its partner
    while (bitmap.rows.size() < need && lines.next(line)) {
        if (line.starts_with("%%EndPreview")) break;
        if (line.empty() || line[0] != '%') return std::nullopt;
        for (const char c : line.substr(1)) {
            int v;
            if (c >= '0' && c <= '9') v = c - '0';
            else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
            else if (blanks.find(c) != blanks.npos) continue;
            else return std::nullopt;
            if (pending < 0) pending = v;
            else {
                if (bitmap.rows.size() < need) bitmap.rows.push_back(static_cast<std::byte>(pending << 4 | v));
                pending = -1;
            }
        }
    }
    if (bitmap.rows.size() < need) return std::nullopt;
    return bitmap;
}

Buffer grayPixels(UINT width, UINT height, UINT depth, Bytes rows) {
    if (!validImage(width, height) || (depth != 1 && depth != 2 && depth != 4 && depth != 8)) return {};
    const size_t rowBytes = (size_t(width) * depth + 7) / 8;
    if (rows.size() < rowBytes * height) return {};
    Buffer out(size_t(width) * height);
    const unsigned levels = (1u << depth) - 1;
    for (size_t y = 0; y < height; ++y)
        for (size_t x = 0; x < width; ++x) {
            const size_t bit = x * depth;
            const auto byte = std::to_integer<unsigned>(rows[y * rowBytes + bit / 8]);
            const unsigned value = depth == 8 ? byte : (byte >> (8 - depth - bit % 8)) & levels;
            out[y * width + x] = static_cast<std::byte>(value * 255 / levels);
        }
    return out;
}
}
