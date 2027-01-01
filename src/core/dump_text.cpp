#include "dump.h"
#include "stream_sniff.h"
#include "tools.h"
#include <cmath>

namespace eve::dump {
namespace {
constexpr bool tolerated(unsigned c) noexcept {
    return c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == 0x1b || c == 0x1a;
}
// Control characters that text does not contain; NUL is one of them.
constexpr bool control(unsigned c) noexcept { return (c < 0x20 && !tolerated(c)) || c == 0x7f; }
unsigned byteAt(std::string_view s, size_t i) noexcept { return static_cast<unsigned char>(s[i]); }

// What the UTF-8 and 8-bit readings need to know. A sequence cut by the end of a sample is no damage unless the
// sample is the whole file.
struct Census {
    size_t controls{}, nuls{}, high{}, multibyte{}, invalid{};
};
Census census(std::string_view s, bool whole) noexcept {
    Census found;
    for (size_t i = 0; i < s.size();) {
        const unsigned c = byteAt(s, i);
        if (c < 0x80) {
            if (c == 0) ++found.nuls;
            else found.controls += control(c);
            ++i;
            continue;
        }
        const size_t length = c >= 0xc2 && c <= 0xdf ? 2 : c >= 0xe0 && c <= 0xef ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
        size_t have = 1;
        while (length && have < length && i + have < s.size() && (byteAt(s, i + have) & 0xc0) == 0x80) ++have;
        if (length && have == length) {
            const unsigned second = byteAt(s, i + 1);
            const bool bad = (c == 0xe0 && second < 0xa0) || (c == 0xed && second > 0x9f) ||
                             (c == 0xf0 && second < 0x90) || (c == 0xf4 && second > 0x8f);
            if (!bad) {
                ++found.multibyte;
                found.high += length;
                i += length;
                continue;
            }
        } else if (length && i + have == s.size() && !whole) {
            break;
        }
        ++found.invalid;
        ++found.high;
        ++i;
    }
    return found;
}

// 16-bit units: the shape of the text they spell, counted without decoding anything.
struct Units {
    size_t count{}, strange{}, plain{};
};
bool plainUnit(unsigned high, unsigned low) noexcept {
    if (high == 0) return (low >= 0x20 && low < 0x7f) || low >= 0xa0 || low == '\t' || low == '\n' || low == '\r';
    return high == 0x20 && (low <= 0x6f || (low >= 0xa0 && low <= 0xcf));   // general punctuation, currency signs
}
Units unitsOf(Bytes bytes, bool little) noexcept {
    Units found;
    bool pending = false;   // a lead surrogate waits for its partner
    for (size_t i = 0; i + 1 < bytes.size(); i += 2) {
        const unsigned low = octet(bytes, little ? i : i + 1), high = octet(bytes, little ? i + 1 : i);
        const unsigned unit = high << 8 | low;
        const bool lead = (unit & 0xfc00) == 0xd800, trail = (unit & 0xfc00) == 0xdc00;
        ++found.count;
        found.strange += control(unit) || unit == 0xfffe || unit == 0xffff || (pending && !trail) || (trail && !pending);
        found.plain += plainUnit(high, low);
        pending = lead;
    }
    return found;
}
bool fewStrange(const Units& units) noexcept { return units.count && units.strange * 100 < units.count * 3; }

TextInfo utf16WithMark(Bytes sample, bool whole, bool little) noexcept {
    const auto coding = little ? Coding::utf16le : Coding::utf16be;
    if (sample.size() <= 2 || (whole && sample.size() % 2)) return {};
    if (little && sample.size() >= 4 && octet(sample, 2) == 0 && octet(sample, 3) == 0) return {};   // UTF-32
    if (!fewStrange(unitsOf(sample.subspan(2), little))) return {};
    return {.coding = coding, .bom = true};
}

// Latin-script UTF-16 without a mark: almost every unit is a letter, digit or punctuation mark of the first 256 code
// points, so one byte of each pair is zero and the position of the zeros tells the byte order.
TextInfo utf16WithoutMark(Bytes sample, bool whole) noexcept {
    if (sample.size() < 8 || (whole && sample.size() % 2)) return {};
    size_t zeroEven = 0, zeroOdd = 0;
    for (size_t i = 0; i + 1 < sample.size(); i += 2) {
        zeroEven += sample[i] == std::byte{};
        zeroOdd += sample[i + 1] == std::byte{};
    }
    const bool little = zeroOdd > zeroEven;
    const auto units = unitsOf(sample, little);
    if (!fewStrange(units) || units.plain * 100 < units.count * 90) return {};
    return {.coding = little ? Coding::utf16le : Coding::utf16be};
}

// ---- Structured text and tables ----------------------------------------------------------------------------------
Flavor tableFlavor(std::string_view text, bool cut, bool pipes) {
    constexpr size_t maxLines = 32;
    std::vector<std::string_view> lines;
    for (size_t pos = 0; pos < text.size() && lines.size() < maxLines;) {
        const auto end = text.find('\n', pos);
        if (end == std::string_view::npos && cut) break;   // the last line is cut by the end of the sample
        auto line = text.substr(pos, end == std::string_view::npos ? end : end - pos);
        pos = end == std::string_view::npos ? text.size() : end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (!line.empty()) lines.push_back(line);
    }
    if (lines.size() < 3) return Flavor::plain;
    struct Candidate {
        char delimiter;
        Flavor flavor;
    };
    constexpr Candidate candidates[]{{'\t', Flavor::tab}, {',', Flavor::comma}, {';', Flavor::semicolon},
                                     {'|', Flavor::pipe}};
    const auto count = [](std::string_view line, char delimiter) {
        size_t n = 0;
        bool quoted = false;
        for (const char c : line) {
            if (c == '"') quoted = !quoted;
            else if (c == delimiter && !quoted) ++n;
        }
        return n;
    };
    Flavor best = Flavor::plain;
    size_t bestCount = 0;
    for (const auto& [delimiter, flavor] : candidates) {
        if (delimiter == '|' && !pipes) continue;
        std::vector<size_t> counts;
        for (const auto line : lines) counts.push_back(count(line, delimiter));
        auto sorted = counts;
        std::ranges::sort(sorted);
        size_t mode = 0, modeRun = 0;
        for (size_t i = 0, run = 0; i < sorted.size(); ++i) {
            run = i && sorted[i] == sorted[i - 1] ? run + 1 : 1;
            if (run > modeRun) { modeRun = run; mode = sorted[i]; }
        }
        if (mode == 0 || modeRun * 100 < lines.size() * 80) continue;
        if (delimiter != '\t') {   // sentences with one comma each are prose, not rows
            size_t spaces = 0, fields = 0;
            for (size_t i = 0; i < lines.size(); ++i) {
                if (counts[i] != mode) continue;
                spaces += static_cast<size_t>(std::ranges::count(lines[i], ' '));
                fields += mode + 1;
            }
            if (spaces * 2 >= fields * 3) continue;
        }
        if (mode > bestCount) { best = flavor; bestCount = mode; }
    }
    if (best == Flavor::comma || best == Flavor::semicolon) {
        // The code viewer takes the delimiter with more occurrences in the first line; it has to agree with ours.
        const auto first = text.substr(0, text.find_first_of("\r\n"));
        if ((count(first, ';') > count(first, ',') ? Flavor::semicolon : Flavor::comma) != best) return Flavor::plain;
    }
    return best;
}

// Structured text (JSON, XML, HTML) or a table, judged from the sample only. UTF-16 is converted from its first few
// KiB, and pipes cannot become a separator the code viewer knows there.
Flavor flavorOf(Bytes sample, const TextInfo& info, bool whole) noexcept {
    try {
        std::string converted;
        std::string_view text = chars(sample);
        bool pipes = true, cut = !whole;
        if (info.utf16()) {
            constexpr size_t look = 8192;
            const bool little = info.coding == Coding::utf16le;
            std::wstring wide;
            for (size_t i = info.bom ? 2 : 0; i + 1 < std::min(sample.size(), look); i += 2)
                wide += static_cast<wchar_t>(little ? octet(sample, i) | octet(sample, i + 1) << 8
                                                    : octet(sample, i + 1) | octet(sample, i) << 8);
            converted = narrow(wide);
            text = converted;
            pipes = false;
            cut = cut || sample.size() > look;
        } else if (info.bom) {
            text.remove_prefix(3);
        }
        switch (stream::sniffContent({reinterpret_cast<const std::byte*>(text.data()), text.size()})) {
        case stream::Content::json: return Flavor::json;
        case stream::Content::xml: return Flavor::xml;
        case stream::Content::html: return Flavor::html;
        default: break;
        }
        return tableFlavor(text, cut, pipes);
    } catch (...) {
        return Flavor::plain;
    }
}
}

TextInfo classifyText(Bytes sample, bool whole) noexcept {
    if (sample.empty()) return {};
    const auto s = chars(sample);
    TextInfo info;
    if (s.starts_with("\xff\xfe"sv)) info = utf16WithMark(sample, whole, true);
    else if (s.starts_with("\xfe\xff"sv)) info = utf16WithMark(sample, whole, false);
    else {
        const bool mark = s.starts_with("\xef\xbb\xbf"sv);
        if (mark && s.size() == 3) return {};
        const auto found = census(s, whole);
        if (found.nuls) {
            info = utf16WithoutMark(sample, whole);
        } else if (found.controls * 100 >= s.size() * 3) {
            return {};
        } else if (!found.invalid) {
            info.coding = found.high ? Coding::utf8 : Coding::ascii;
        } else if (found.invalid * 4 <= found.multibyte) {
            info.coding = Coding::utf8;
        } else if (found.high * 100 <= s.size() * 30) {
            info.coding = Coding::latin1;
        }
        if (info.text() && mark) {
            info.coding = Coding::utf8;
            info.bom = true;
        }
    }
    if (info.text()) info.flavor = flavorOf(sample, info, whole);
    return info;
}

std::wstring_view flavorName(Flavor flavor) noexcept {
    switch (flavor) {
    case Flavor::plain: break;
    case Flavor::json: return L"JSON data";
    case Flavor::xml: return L"XML document";
    case Flavor::html: return L"HTML document";
    case Flavor::comma: return L"Comma-separated values";
    case Flavor::semicolon: return L"Semicolon-separated values";
    case Flavor::tab: return L"Tab-separated values";
    case Flavor::pipe: return L"Pipe-separated values";
    }
    return L"Plain text";
}

wchar_t separatorOf(Flavor flavor) noexcept {
    switch (flavor) {
    case Flavor::comma: return L',';
    case Flavor::semicolon: return L';';
    case Flavor::tab: return L'\t';
    case Flavor::pipe: return L'|';
    default: return 0;
    }
}

Stats measure(Bytes sample) noexcept {
    if (sample.empty()) return {};
    std::array<size_t, 256> counts{};
    for (const auto b : sample) ++counts[std::to_integer<unsigned>(b)];
    const double total = static_cast<double>(sample.size());
    double entropy = 0;
    size_t printable = counts[9] + counts[10] + counts[13];   // TAB, LF, CR
    for (unsigned b = 0; b < 256; ++b) {
        if (b >= 0x20 && b < 0x7f) printable += counts[b];
        if (!counts[b]) continue;
        const double p = static_cast<double>(counts[b]) / total;
        entropy -= p * std::log2(p);
    }
    return {.entropy = std::max(0.0, entropy), .printable = static_cast<double>(printable) / total};
}
}
