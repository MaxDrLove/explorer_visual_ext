#include "rich_parse_md.h"

// Markdown helpers without state: Unicode classes, link labels, reference definitions and the CommonMark raw HTML grammar.
namespace eve::rich::detail {
namespace {
struct Range {
    char32_t lo;
    char32_t hi;
};

// The general categories P* and S* above ASCII, from Unicode 16.
constexpr Range kPunctuation[] = {
    {0xA1, 0xA9}, {0xAB, 0xAC}, {0xAE, 0xB1}, {0xB4, 0xB4}, {0xB6, 0xB8},
    {0xBB, 0xBB}, {0xBF, 0xBF}, {0xD7, 0xD7}, {0xF7, 0xF7}, {0x2C2, 0x2C5},
    {0x2D2, 0x2DF}, {0x2E5, 0x2EB}, {0x2ED, 0x2ED}, {0x2EF, 0x2FF}, {0x375, 0x375},
    {0x37E, 0x37E}, {0x384, 0x385}, {0x387, 0x387}, {0x3F6, 0x3F6}, {0x482, 0x482},
    {0x55A, 0x55F}, {0x589, 0x58A}, {0x58D, 0x58F}, {0x5BE, 0x5BE}, {0x5C0, 0x5C0},
    {0x5C3, 0x5C3}, {0x5C6, 0x5C6}, {0x5F3, 0x5F4}, {0x606, 0x60F}, {0x61B, 0x61B},
    {0x61D, 0x61F}, {0x66A, 0x66D}, {0x6D4, 0x6D4}, {0x6DE, 0x6DE}, {0x6E9, 0x6E9},
    {0x6FD, 0x6FE}, {0x700, 0x70D}, {0x7F6, 0x7F9}, {0x7FE, 0x7FF}, {0x830, 0x83E},
    {0x85E, 0x85E}, {0x888, 0x888}, {0x964, 0x965}, {0x970, 0x970}, {0x9F2, 0x9F3},
    {0x9FA, 0x9FB}, {0x9FD, 0x9FD}, {0xA76, 0xA76}, {0xAF0, 0xAF1}, {0xB70, 0xB70},
    {0xBF3, 0xBFA}, {0xC77, 0xC77}, {0xC7F, 0xC7F}, {0xC84, 0xC84}, {0xD4F, 0xD4F},
    {0xD79, 0xD79}, {0xDF4, 0xDF4}, {0xE3F, 0xE3F}, {0xE4F, 0xE4F}, {0xE5A, 0xE5B},
    {0xF01, 0xF17}, {0xF1A, 0xF1F}, {0xF34, 0xF34}, {0xF36, 0xF36}, {0xF38, 0xF38},
    {0xF3A, 0xF3D}, {0xF85, 0xF85}, {0xFBE, 0xFC5}, {0xFC7, 0xFCC}, {0xFCE, 0xFDA},
    {0x104A, 0x104F}, {0x109E, 0x109F}, {0x10FB, 0x10FB}, {0x1360, 0x1368}, {0x1390, 0x1399},
    {0x1400, 0x1400}, {0x166D, 0x166E}, {0x169B, 0x169C}, {0x16EB, 0x16ED}, {0x1735, 0x1736},
    {0x17D4, 0x17D6}, {0x17D8, 0x17DB}, {0x1800, 0x180A}, {0x1940, 0x1940}, {0x1944, 0x1945},
    {0x19DE, 0x19FF}, {0x1A1E, 0x1A1F}, {0x1AA0, 0x1AA6}, {0x1AA8, 0x1AAD}, {0x1B4E, 0x1B4F},
    {0x1B5A, 0x1B6A}, {0x1B74, 0x1B7F}, {0x1BFC, 0x1BFF}, {0x1C3B, 0x1C3F}, {0x1C7E, 0x1C7F},
    {0x1CC0, 0x1CC7}, {0x1CD3, 0x1CD3}, {0x1FBD, 0x1FBD}, {0x1FBF, 0x1FC1}, {0x1FCD, 0x1FCF},
    {0x1FDD, 0x1FDF}, {0x1FED, 0x1FEF}, {0x1FFD, 0x1FFE}, {0x2010, 0x2027}, {0x2030, 0x205E},
    {0x207A, 0x207E}, {0x208A, 0x208E}, {0x20A0, 0x20C0}, {0x2100, 0x2101}, {0x2103, 0x2106},
    {0x2108, 0x2109}, {0x2114, 0x2114}, {0x2116, 0x2118}, {0x211E, 0x2123}, {0x2125, 0x2125},
    {0x2127, 0x2127}, {0x2129, 0x2129}, {0x212E, 0x212E}, {0x213A, 0x213B}, {0x2140, 0x2144},
    {0x214A, 0x214D}, {0x214F, 0x214F}, {0x218A, 0x218B}, {0x2190, 0x2429}, {0x2440, 0x244A},
    {0x249C, 0x24E9}, {0x2500, 0x2775}, {0x2794, 0x2B73}, {0x2B76, 0x2B95}, {0x2B97, 0x2BFF},
    {0x2CE5, 0x2CEA}, {0x2CF9, 0x2CFC}, {0x2CFE, 0x2CFF}, {0x2D70, 0x2D70}, {0x2E00, 0x2E2E},
    {0x2E30, 0x2E5D}, {0x2E80, 0x2E99}, {0x2E9B, 0x2EF3}, {0x2F00, 0x2FD5}, {0x2FF0, 0x2FFF},
    {0x3001, 0x3004}, {0x3008, 0x3020}, {0x3030, 0x3030}, {0x3036, 0x3037}, {0x303D, 0x303F},
    {0x309B, 0x309C}, {0x30A0, 0x30A0}, {0x30FB, 0x30FB}, {0x3190, 0x3191}, {0x3196, 0x319F},
    {0x31C0, 0x31E5}, {0x31EF, 0x31EF}, {0x3200, 0x321E}, {0x322A, 0x3247}, {0x3250, 0x3250},
    {0x3260, 0x327F}, {0x328A, 0x32B0}, {0x32C0, 0x33FF}, {0x4DC0, 0x4DFF}, {0xA490, 0xA4C6},
    {0xA4FE, 0xA4FF}, {0xA60D, 0xA60F}, {0xA673, 0xA673}, {0xA67E, 0xA67E}, {0xA6F2, 0xA6F7},
    {0xA700, 0xA716}, {0xA720, 0xA721}, {0xA789, 0xA78A}, {0xA828, 0xA82B}, {0xA836, 0xA839},
    {0xA874, 0xA877}, {0xA8CE, 0xA8CF}, {0xA8F8, 0xA8FA}, {0xA8FC, 0xA8FC}, {0xA92E, 0xA92F},
    {0xA95F, 0xA95F}, {0xA9C1, 0xA9CD}, {0xA9DE, 0xA9DF}, {0xAA5C, 0xAA5F}, {0xAA77, 0xAA79},
    {0xAADE, 0xAADF}, {0xAAF0, 0xAAF1}, {0xAB5B, 0xAB5B}, {0xAB6A, 0xAB6B}, {0xABEB, 0xABEB},
    {0xFB29, 0xFB29}, {0xFBB2, 0xFBC2}, {0xFD3E, 0xFD4F}, {0xFDCF, 0xFDCF}, {0xFDFC, 0xFDFF},
    {0xFE10, 0xFE19}, {0xFE30, 0xFE52}, {0xFE54, 0xFE66}, {0xFE68, 0xFE6B}, {0xFF01, 0xFF0F},
    {0xFF1A, 0xFF20}, {0xFF3B, 0xFF40}, {0xFF5B, 0xFF65}, {0xFFE0, 0xFFE6}, {0xFFE8, 0xFFEE},
    {0xFFFC, 0xFFFD}, {0x10100, 0x10102}, {0x10137, 0x1013F}, {0x10179, 0x10189}, {0x1018C, 0x1018E},
    {0x10190, 0x1019C}, {0x101A0, 0x101A0}, {0x101D0, 0x101FC}, {0x1039F, 0x1039F}, {0x103D0, 0x103D0},
    {0x1056F, 0x1056F}, {0x10857, 0x10857}, {0x10877, 0x10878}, {0x1091F, 0x1091F}, {0x1093F, 0x1093F},
    {0x10A50, 0x10A58}, {0x10A7F, 0x10A7F}, {0x10AC8, 0x10AC8}, {0x10AF0, 0x10AF6}, {0x10B39, 0x10B3F},
    {0x10B99, 0x10B9C}, {0x10D6E, 0x10D6E}, {0x10D8E, 0x10D8F}, {0x10EAD, 0x10EAD}, {0x10F55, 0x10F59},
    {0x10F86, 0x10F89}, {0x11047, 0x1104D}, {0x110BB, 0x110BC}, {0x110BE, 0x110C1}, {0x11140, 0x11143},
    {0x11174, 0x11175}, {0x111C5, 0x111C8}, {0x111CD, 0x111CD}, {0x111DB, 0x111DB}, {0x111DD, 0x111DF},
    {0x11238, 0x1123D}, {0x112A9, 0x112A9}, {0x113D4, 0x113D5}, {0x113D7, 0x113D8}, {0x1144B, 0x1144F},
    {0x1145A, 0x1145B}, {0x1145D, 0x1145D}, {0x114C6, 0x114C6}, {0x115C1, 0x115D7}, {0x11641, 0x11643},
    {0x11660, 0x1166C}, {0x116B9, 0x116B9}, {0x1173C, 0x1173F}, {0x1183B, 0x1183B}, {0x11944, 0x11946},
    {0x119E2, 0x119E2}, {0x11A3F, 0x11A46}, {0x11A9A, 0x11A9C}, {0x11A9E, 0x11AA2}, {0x11B00, 0x11B09},
    {0x11BE1, 0x11BE1}, {0x11C41, 0x11C45}, {0x11C70, 0x11C71}, {0x11EF7, 0x11EF8}, {0x11F43, 0x11F4F},
    {0x11FD5, 0x11FF1}, {0x11FFF, 0x11FFF}, {0x12470, 0x12474}, {0x12FF1, 0x12FF2}, {0x16A6E, 0x16A6F},
    {0x16AF5, 0x16AF5}, {0x16B37, 0x16B3F}, {0x16B44, 0x16B45}, {0x16D6D, 0x16D6F}, {0x16E97, 0x16E9A},
    {0x16FE2, 0x16FE2}, {0x1BC9C, 0x1BC9C}, {0x1BC9F, 0x1BC9F}, {0x1CC00, 0x1CCEF}, {0x1CD00, 0x1CEB3},
    {0x1CF50, 0x1CFC3}, {0x1D000, 0x1D0F5}, {0x1D100, 0x1D126}, {0x1D129, 0x1D164}, {0x1D16A, 0x1D16C},
    {0x1D183, 0x1D184}, {0x1D18C, 0x1D1A9}, {0x1D1AE, 0x1D1EA}, {0x1D200, 0x1D241}, {0x1D245, 0x1D245},
    {0x1D300, 0x1D356}, {0x1D6C1, 0x1D6C1}, {0x1D6DB, 0x1D6DB}, {0x1D6FB, 0x1D6FB}, {0x1D715, 0x1D715},
    {0x1D735, 0x1D735}, {0x1D74F, 0x1D74F}, {0x1D76F, 0x1D76F}, {0x1D789, 0x1D789}, {0x1D7A9, 0x1D7A9},
    {0x1D7C3, 0x1D7C3}, {0x1D800, 0x1D9FF}, {0x1DA37, 0x1DA3A}, {0x1DA6D, 0x1DA74}, {0x1DA76, 0x1DA83},
    {0x1DA85, 0x1DA8B}, {0x1E14F, 0x1E14F}, {0x1E2FF, 0x1E2FF}, {0x1E5FF, 0x1E5FF}, {0x1E95E, 0x1E95F},
    {0x1ECAC, 0x1ECAC}, {0x1ECB0, 0x1ECB0}, {0x1ED2E, 0x1ED2E}, {0x1EEF0, 0x1EEF1}, {0x1F000, 0x1F02B},
    {0x1F030, 0x1F093}, {0x1F0A0, 0x1F0AE}, {0x1F0B1, 0x1F0BF}, {0x1F0C1, 0x1F0CF}, {0x1F0D1, 0x1F0F5},
    {0x1F10D, 0x1F1AD}, {0x1F1E6, 0x1F202}, {0x1F210, 0x1F23B}, {0x1F240, 0x1F248}, {0x1F250, 0x1F251},
    {0x1F260, 0x1F265}, {0x1F300, 0x1F6D7}, {0x1F6DC, 0x1F6EC}, {0x1F6F0, 0x1F6FC}, {0x1F700, 0x1F776},
    {0x1F77B, 0x1F7D9}, {0x1F7E0, 0x1F7EB}, {0x1F7F0, 0x1F7F0}, {0x1F800, 0x1F80B}, {0x1F810, 0x1F847},
    {0x1F850, 0x1F859}, {0x1F860, 0x1F887}, {0x1F890, 0x1F8AD}, {0x1F8B0, 0x1F8BB}, {0x1F8C0, 0x1F8C1},
    {0x1F900, 0x1FA53}, {0x1FA60, 0x1FA6D}, {0x1FA70, 0x1FA7C}, {0x1FA80, 0x1FA89}, {0x1FA8F, 0x1FAC6},
    {0x1FACE, 0x1FADC}, {0x1FADF, 0x1FAE9}, {0x1FAF0, 0x1FAF8}, {0x1FB00, 0x1FB92}, {0x1FB94, 0x1FBEF},
};

constexpr size_t kMaxReferences = 100'000;
constexpr size_t kMaxParenNesting = 32;

constexpr bool isTagSpace(wchar_t c) noexcept {
    return c == L' ' || c == L'\t' || c == L'\n' || c == L'\r' || c == L'\f' || c == L'\v';
}

// The position after the line end when only spaces separate `pos` from it, or npos.
size_t endOfLine(std::wstring_view s, size_t pos) noexcept {
    while (pos < s.size() && isSpaceOrTab(s[pos])) ++pos;
    if (pos >= s.size()) return s.size();
    return s[pos] == L'\n' ? pos + 1 : npos;
}

constexpr bool isAttributeStart(wchar_t c) noexcept { return isAsciiAlpha(c) || c == L'_' || c == L':'; }
constexpr bool isAttributeChar(wchar_t c) noexcept {
    return isAsciiAlnum(c) || c == L'_' || c == L':' || c == L'.' || c == L'-';
}
}

std::wstring toLowerInvariant(std::wstring_view s) {
    const bool ascii = std::ranges::all_of(s, [](wchar_t c) { return c < 0x80; });
    std::wstring out(s);
    if (ascii) {
        for (wchar_t& c : out) c = asciiLower(c);
        return out;
    }
    const int n = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s.data(), static_cast<int>(s.size()), out.data(),
                                static_cast<int>(out.size()), nullptr, nullptr, 0);
    if (n <= 0) return std::wstring(s);
    out.resize(static_cast<size_t>(n));
    return out;
}

bool isUnicodeWhitespace(char32_t c) noexcept {
    if (c < 0x80) return c == 0x20 || c == 0x09 || c == 0x0A || c == 0x0C || c == 0x0D;
    return c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x205F || c == 0x3000;
}

bool isUnicodePunctuation(char32_t c) noexcept {
    if (c < 0x80) return isAsciiPunctuation(static_cast<wchar_t>(c));
    const auto it = std::ranges::upper_bound(kPunctuation, c, {}, &Range::lo);
    return it != std::begin(kPunctuation) && c <= std::prev(it)->hi;
}

size_t scanLinkLabel(std::wstring_view s, size_t pos) noexcept {
    const size_t n = s.size();
    if (pos >= n || s[pos] != L'[') return npos;
    for (size_t i = pos + 1; i < n && i - pos <= kMaxLinkLabel + 1;) {
        const wchar_t c = s[i];
        if (c == L']') return i + 1;
        if (c == L'[') return npos;
        i += c == L'\\' && i + 1 < n ? 2 : 1;
    }
    return npos;
}

size_t skipSpacesAndNewline(std::wstring_view s, size_t pos) noexcept {
    const size_t n = s.size();
    while (pos < n && isSpaceOrTab(s[pos])) ++pos;
    if (pos < n && s[pos] == L'\n') {
        ++pos;
        while (pos < n && isSpaceOrTab(s[pos])) ++pos;
    }
    return pos;
}

size_t scanLinkDestination(std::wstring_view s, size_t pos, size_t& begin, size_t& end, bool allowEmpty) noexcept {
    const size_t n = s.size();
    if (pos < n && s[pos] == L'<') {
        for (size_t i = pos + 1; i < n;) {
            const wchar_t c = s[i];
            if (c == L'>') {
                begin = pos + 1;
                end = i;
                return i + 1;
            }
            if (c == L'<' || c == L'\n') return npos;
            if (c == L'\\') {
                if (i + 1 >= n || s[i + 1] == L'\n') return npos;
                i += 2;
            } else {
                ++i;
            }
        }
        return npos;
    }
    size_t i = pos;
    size_t open = 0;
    while (i < n) {
        const wchar_t c = s[i];
        if (c == L'\\' && i + 1 < n && isAsciiPunctuation(s[i + 1])) {
            i += 2;
        } else if (c == L'(') {
            if (++open > kMaxParenNesting) return npos;
            ++i;
        } else if (c == L')') {
            if (open == 0) break;
            --open;
            ++i;
        } else if (c <= L' ' || c == 0x7F) {
            break;
        } else {
            ++i;
        }
    }
    if (open != 0 || (i == pos && !allowEmpty)) return npos;
    begin = pos;
    end = i;
    return i;
}

size_t scanLinkTitle(std::wstring_view s, size_t pos, size_t& begin, size_t& end) noexcept {
    const size_t n = s.size();
    if (pos >= n) return npos;
    const wchar_t open = s[pos];
    if (open != L'"' && open != L'\'' && open != L'(') return npos;
    const wchar_t close = open == L'(' ? L')' : open;
    for (size_t i = pos + 1; i < n;) {
        const wchar_t c = s[i];
        if (c == L'\\' && i + 1 < n && isAsciiPunctuation(s[i + 1])) {
            i += 2;
        } else if (c == close) {
            begin = pos + 1;
            end = i;
            return i + 1;
        } else if (open == L'(' && c == L'(') {
            return npos;
        } else {
            ++i;
        }
    }
    return npos;
}

std::wstring normalizeLabel(std::wstring_view label) {
    std::wstring out;
    out.reserve(label.size());
    bool space = false;
    bool ascii = true;
    for (const wchar_t c : label) {
        if (c == L' ' || c == L'\t' || c == L'\n' || c == L'\r') {
            space = !out.empty();
            continue;
        }
        if (space) {
            out.push_back(L' ');
            space = false;
        }
        out.push_back(c);
        if (c >= 0x80) ascii = false;
    }
    if (ascii) {
        for (wchar_t& c : out)
            if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c + 32);
        return out;
    }
    out = toLowerInvariant(out);
    std::wstring folded;
    folded.reserve(out.size());
    for (const wchar_t c : out) {
        if (c == L'\u00DF' || c == L'\u1E9E') folded.append(L"ss");
        else folded.push_back(c);
    }
    return folded;
}

std::wstring unescapeString(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        const wchar_t c = text[i];
        if (c == L'\\' && i + 1 < text.size() && isAsciiPunctuation(text[i + 1])) {
            out.push_back(text[i + 1]);
            i += 2;
        } else if (c == L'&') {
            const size_t used = matchReference(text, i, RefMode::strict, out);
            if (used != 0) {
                i += used;
            } else {
                out.push_back(c);
                ++i;
            }
        } else {
            out.push_back(c);
            ++i;
        }
    }
    return out;
}

void ReferenceMap::add(std::wstring_view label, LinkTarget target) {
    if (map_.size() >= kMaxReferences) return;
    map_.try_emplace(std::wstring(label), std::move(target));
}

const LinkTarget* ReferenceMap::find(std::wstring_view label) const {
    const auto it = map_.find(std::wstring(label));
    return it == map_.end() ? nullptr : &it->second;
}

size_t parseReferenceDefinition(std::wstring_view s, ReferenceMap& refs) {
    if (s.empty() || s[0] != L'[') return 0;
    const size_t labelEnd = scanLinkLabel(s, 0);
    if (labelEnd == npos || labelEnd >= s.size() || s[labelEnd] != L':') return 0;
    std::wstring label = normalizeLabel(s.substr(1, labelEnd - 2));
    if (label.empty()) return 0;

    size_t destBegin = 0;
    size_t destEnd = 0;
    const size_t afterDestination =
        scanLinkDestination(s, skipSpacesAndNewline(s, labelEnd + 1), destBegin, destEnd, false);
    if (afterDestination == npos) return 0;

    bool hasTitle = false;
    size_t titleBegin = 0;
    size_t titleEnd = 0;
    size_t end = npos;
    const size_t titleStart = skipSpacesAndNewline(s, afterDestination);
    if (titleStart > afterDestination) {
        const size_t afterTitle = scanLinkTitle(s, titleStart, titleBegin, titleEnd);
        if (afterTitle != npos) {
            end = endOfLine(s, afterTitle);
            hasTitle = end != npos;
        }
    }
    if (!hasTitle) end = endOfLine(s, afterDestination);  // a title that is not alone on its line does not count
    if (end == npos) return 0;

    LinkTarget target;
    target.destination = unescapeString(s.substr(destBegin, destEnd - destBegin));
    target.hasTitle = hasTitle;
    if (hasTitle) target.title = unescapeString(s.substr(titleBegin, titleEnd - titleBegin));
    refs.add(label, std::move(target));
    return end;
}

size_t matchHtmlTag(std::wstring_view s, size_t pos) noexcept {
    const size_t n = s.size();
    size_t i = pos + 1;
    if (i >= n) return npos;
    const bool closing = s[i] == L'/';
    if (closing) ++i;
    if (i >= n || !isAsciiAlpha(s[i])) return npos;
    while (i < n && (isAsciiAlnum(s[i]) || s[i] == L'-')) ++i;
    if (closing) {
        while (i < n && isTagSpace(s[i])) ++i;
        return i < n && s[i] == L'>' ? i + 1 : npos;
    }

    for (;;) {
        size_t j = i;
        while (j < n && isTagSpace(s[j])) ++j;
        if (j >= n) return npos;
        if (s[j] == L'>') return j + 1;
        if (s[j] == L'/') return j + 1 < n && s[j + 1] == L'>' ? j + 2 : npos;
        if (j == i || !isAttributeStart(s[j])) return npos;  // an attribute needs whitespace before it

        size_t k = j + 1;
        while (k < n && isAttributeChar(s[k])) ++k;
        size_t m = k;
        while (m < n && isTagSpace(s[m])) ++m;
        if (m < n && s[m] == L'=') {
            ++m;
            while (m < n && isTagSpace(s[m])) ++m;
            if (m >= n) return npos;
            const wchar_t quote = s[m];
            if (quote == L'"' || quote == L'\'') {
                const size_t close = s.find(quote, m + 1);
                if (close == npos) return npos;
                k = close + 1;
            } else {
                size_t v = m;
                while (v < n && !isTagSpace(s[v]) && s[v] != L'"' && s[v] != L'\'' && s[v] != L'=' && s[v] != L'<' &&
                       s[v] != L'>' && s[v] != L'`')
                    ++v;
                if (v == m) return npos;
                k = v;
            }
        }
        i = k;
    }
}

size_t matchHtmlSpecial(std::wstring_view s, size_t pos, HtmlFailCache* cache) noexcept {
    const size_t n = s.size();
    if (pos + 1 >= n) return npos;
    const auto find = [&](std::wstring_view needle, size_t from, bool HtmlFailCache::*failed) noexcept -> size_t {
        if (cache && cache->*failed) return npos;
        const size_t p = s.find(needle, from);
        if (p == npos) {
            if (cache) cache->*failed = true;
            return npos;
        }
        return p + needle.size();
    };
    if (s[pos + 1] == L'?') return find(L"?>", pos + 2, &HtmlFailCache::noInstructionEnd);
    if (s[pos + 1] != L'!') return npos;
    if (s.substr(pos, 4) == L"<!--") {
        if (s.substr(pos, 5) == L"<!-->") return pos + 5;
        if (s.substr(pos, 6) == L"<!--->") return pos + 6;
        return find(L"-->", pos + 4, &HtmlFailCache::noCommentEnd);
    }
    if (s.substr(pos, 9) == L"<![CDATA[") return find(L"]]>", pos + 9, &HtmlFailCache::noCdataEnd);
    if (pos + 2 < n && isAsciiAlpha(s[pos + 2])) return find(L">", pos + 3, &HtmlFailCache::noDeclarationEnd);
    return npos;
}
}
