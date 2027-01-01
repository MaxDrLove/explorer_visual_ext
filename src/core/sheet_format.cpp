#include "sheet_format.h"
#include <charconv>
#include <cmath>

namespace eve::sheet {
namespace {
constexpr size_t none = static_cast<size_t>(-1);
constexpr size_t maxCodeChars = 512;   // Excel itself stops at 255; longer codes are hostile and shown as General

enum class T : uint8_t {
    literal, digit, point, group, percent, exponent, slash, text, general,
    year, month, day, hour, minute, second, ampm, subsecond, elapsed, space, skip
};
struct Token {
    T type{};
    std::wstring text;   // literal text; the placeholder (0 # ?) of a digit; h, m or s of an elapsed time
    int count{};         // letters in a date field; zeros of a subsecond; AM/PM 5 or A/P 3
    bool plus{};         // exponent: the sign is always written
    bool lower{};        // AM/PM written in lower case
};
struct Condition {
    wchar_t op{};        // 0 none, '<' '>' '=' and 'l' <=, 'g' >=, 'n' <>
    double value{};
};
struct Section {
    std::vector<Token> tokens;
    Condition condition;
    std::optional<uint32_t> color;
    bool date{}, fraction{}, exponent{}, general{}, textual{}, grouping{};
    int percents{}, thousands{};
};

wchar_t lowered(wchar_t c) noexcept { return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c + 32) : c; }
bool matches(std::wstring_view s, size_t at, std::wstring_view lowerCase) noexcept {
    if (at + lowerCase.size() > s.size()) return false;
    for (size_t i = 0; i < lowerCase.size(); ++i)
        if (lowered(s[at + i]) != lowerCase[i]) return false;
    return true;
}
bool sameText(std::wstring_view a, std::wstring_view lowerCase) noexcept {
    return a.size() == lowerCase.size() && matches(a, 0, lowerCase);
}

void bracket(Section& sec, std::wstring_view body) {
    if (body.empty()) return;
    // Softened like the rest of the grid so that the eight colours stay readable on a light page.
    static constexpr std::pair<std::wstring_view, uint32_t> colors[]{
        {L"red", 0xcf222e}, {L"blue", 0x0969da}, {L"green", 0x1a7f37}, {L"magenta", 0xbf3989},
        {L"cyan", 0x0e8a9a}, {L"yellow", 0x9a6700}, {L"black", 0x000000}, {L"white", 0xffffff}};
    for (const auto& [name, rgb] : colors) {
        if (!sameText(body, name)) continue;
        sec.color = rgb;
        return;
    }
    if (body[0] == L'$') {   // [$€-407]: the currency symbol, then a locale id
        const auto dash = body.find(L'-');
        const auto symbol = body.substr(1, dash == std::wstring_view::npos ? dash : dash - 1);
        if (!symbol.empty()) {
            if (!sec.tokens.empty() && sec.tokens.back().type == T::literal) sec.tokens.back().text += symbol;
            else sec.tokens.push_back({T::literal, std::wstring(symbol)});
        }
        return;
    }
    if (body[0] == L'<' || body[0] == L'>' || body[0] == L'=') {
        size_t n = 1;
        wchar_t op = body[0];
        if (body.size() > 1 && body[1] == L'=' && op != L'=') op = op == L'<' ? L'l' : L'g', n = 2;
        else if (body.size() > 1 && body[1] == L'>' && op == L'<') op = L'n', n = 2;
        const std::wstring number(body.substr(n));
        wchar_t* end{};
        const double value = std::wcstod(number.c_str(), &end);
        if (end != number.c_str()) sec.condition = {op, value};
        return;
    }
    const wchar_t first = lowered(body[0]);
    if ((first == L'h' || first == L'm' || first == L's') &&
        std::ranges::all_of(body, [&](wchar_t c) { return lowered(c) == first; })) {
        Token token{T::elapsed, std::wstring(1, first), static_cast<int>(body.size())};
        sec.tokens.push_back(std::move(token));
    }
}

void finish(Section& sec) {
    auto& t = sec.tokens;
    for (const auto& token : t) {
        switch (token.type) {
        case T::year: case T::month: case T::day: case T::hour: case T::minute: case T::second: case T::ampm:
        case T::subsecond: case T::elapsed: sec.date = true; break;
        case T::percent: ++sec.percents; break;
        case T::text: sec.textual = true; break;
        case T::general: sec.general = true; break;
        case T::exponent: sec.exponent = true; break;
        default: break;
        }
    }
    if (sec.date) {
        const auto timeLike = [](const Token& k, T field, wchar_t elapsed) {
            return k.type == field || (k.type == T::elapsed && k.text[0] == elapsed);
        };
        for (size_t i = 1; i + 1 < t.size(); ++i) {   // ss.000
            if (t[i].type != T::point || !timeLike(t[i - 1], T::second, L's') || t[i + 1].type != T::digit ||
                t[i + 1].text != L"0")
                continue;
            size_t end = i + 1;
            while (end < t.size() && t[end].type == T::digit && t[end].text == L"0") ++end;
            Token sub{T::subsecond};
            sub.count = static_cast<int>(end - i - 1);
            t.erase(t.begin() + static_cast<std::ptrdiff_t>(i) + 1, t.begin() + static_cast<std::ptrdiff_t>(end));
            t[i] = std::move(sub);
        }
        for (auto& k : t) {   // d/m/yyyy, d.m.yyyy, mmm d, yyyy: the separators are plain text in a date
            if (k.type == T::slash) k = {T::literal, L"/"};
            else if (k.type == T::group) k = {T::literal, L","};
            else if (k.type == T::point) k = {T::literal, L"."};
        }
        for (size_t i = 0; i < t.size(); ++i) {
            if (t[i].type != T::month || t[i].count > 2) continue;
            bool minute = false;
            for (size_t j = i; j-- > 0 && !minute;) {
                if (t[j].type == T::literal || t[j].type == T::space) continue;
                minute = timeLike(t[j], T::hour, L'h');
                break;
            }
            for (size_t j = i + 1; j < t.size() && !minute; ++j) {
                if (t[j].type == T::literal || t[j].type == T::space) continue;
                minute = timeLike(t[j], T::second, L's');
                break;
            }
            if (minute) t[i].type = T::minute;
        }
        return;
    }
    size_t lastDigit = none, firstDigit = none;
    for (size_t i = 0; i < t.size(); ++i)
        if (t[i].type == T::digit) lastDigit = i, firstDigit = firstDigit == none ? i : firstDigit;
    if (lastDigit != none) {
        for (size_t i = lastDigit + 1; i < t.size() && t[i].type == T::group; ++i) {   // 0,, scales by 1000 per comma
            t[i].type = T::skip;
            ++sec.thousands;
        }
        for (size_t i = firstDigit; i < lastDigit; ++i)
            if (t[i].type == T::group) sec.grouping = true;
    }
    for (size_t i = 1; i < t.size(); ++i)
        if (t[i].type == T::slash && t[i - 1].type == T::digit) sec.fraction = true;
}

Section parseSection(std::wstring_view s) {
    Section sec;
    auto& tokens = sec.tokens;
    const auto literal = [&](std::wstring_view text) {
        if (!tokens.empty() && tokens.back().type == T::literal) tokens.back().text += text;
        else tokens.push_back({T::literal, std::wstring(text)});
    };
    for (size_t i = 0; i < s.size(); ++i) {
        const wchar_t c = s[i];
        switch (c) {
        case L'"': {
            const auto end = s.find(L'"', i + 1);
            literal(s.substr(i + 1, end == std::wstring_view::npos ? end : end - i - 1));
            i = end == std::wstring_view::npos ? s.size() : end;
            break;
        }
        case L'\\':
            if (++i < s.size()) literal(s.substr(i, 1));
            break;
        case L'_':
            if (++i < s.size()) tokens.push_back({T::space});
            break;
        case L'*':
            ++i;
            break;
        case L'[': {
            const auto end = s.find(L']', i + 1);
            bracket(sec, s.substr(i + 1, end == std::wstring_view::npos ? end : end - i - 1));
            i = end == std::wstring_view::npos ? s.size() : end;
            break;
        }
        case L'0': case L'#': case L'?': tokens.push_back({T::digit, std::wstring(1, c)}); break;
        case L'.': tokens.push_back({T::point}); break;
        case L',': tokens.push_back({T::group}); break;
        case L'%': tokens.push_back({T::percent}); break;
        case L'@': tokens.push_back({T::text}); break;
        case L'/': tokens.push_back({T::slash}); break;
        case L'E': case L'e':
            if (i + 1 < s.size() && (s[i + 1] == L'+' || s[i + 1] == L'-')) {
                Token token{T::exponent};
                token.plus = s[i + 1] == L'+';
                tokens.push_back(std::move(token));
                ++i;
            } else {
                literal(s.substr(i, 1));
            }
            break;
        case L'y': case L'Y': case L'm': case L'M': case L'd': case L'D': case L'h': case L'H': case L's': case L'S': {
            size_t end = i;
            while (end < s.size() && lowered(s[end]) == lowered(c)) ++end;
            const wchar_t letter = lowered(c);
            const T type = letter == L'y' ? T::year : letter == L'm' ? T::month : letter == L'd' ? T::day
                         : letter == L'h' ? T::hour : T::second;
            tokens.push_back({type, {}, static_cast<int>(end - i)});
            i = end - 1;
            break;
        }
        case L'a': case L'A':
            if (matches(s, i, L"am/pm") || matches(s, i, L"a/p")) {
                const int width = matches(s, i, L"am/pm") ? 5 : 3;
                Token token{T::ampm, {}, width};
                token.lower = c == L'a';
                tokens.push_back(std::move(token));
                i += static_cast<size_t>(width) - 1;
            } else {
                literal(s.substr(i, 1));
            }
            break;
        case L'g': case L'G':
            if (matches(s, i, L"general")) {
                tokens.push_back({T::general});
                i += 6;
            } else {
                literal(s.substr(i, 1));
            }
            break;
        default: literal(s.substr(i, 1));
        }
    }
    finish(sec);
    return sec;
}

std::vector<std::wstring_view> splitSections(std::wstring_view code) {
    std::vector<std::wstring_view> parts;
    size_t start = 0;
    bool quote = false, square = false;
    for (size_t i = 0; i < code.size(); ++i) {
        const wchar_t c = code[i];
        if (quote) {
            quote = c != L'"';
        } else if (square) {
            square = c != L']';
        } else if (c == L'"') {
            quote = true;
        } else if (c == L'[') {
            square = true;
        } else if (c == L'\\' || c == L'_' || c == L'*') {
            ++i;
        } else if (c == L';') {
            parts.push_back(code.substr(start, i - start));
            start = i + 1;
        }
    }
    parts.push_back(code.substr(start));
    if (parts.size() > 4) parts.resize(4);
    return parts;
}
std::vector<Section> parseCode(std::wstring_view code) {
    std::vector<Section> sections;
    for (const auto part : splitSections(code)) sections.push_back(parseSection(part));
    return sections;
}

// ---- decimal digits -----------------------------------------------------------------------------------------------
// |v| as 0.d1d2d3... x 10^point with 15 significant digits (what Excel keeps), so 2.675 rounds to 2.68 as it does there.
struct Decimal {
    std::string digits;   // no trailing zeros; empty is zero
    int point = 1;
};
void trim(Decimal& d) {
    while (!d.digits.empty() && d.digits.back() == '0') d.digits.pop_back();
}
Decimal decompose(double v) {
    Decimal d;
    if (!(v > 0)) return d;
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof buffer, v, std::chars_format::scientific, 14);
    const std::string_view s(buffer, static_cast<size_t>(result.ptr - buffer));
    const auto e = s.find('e');
    if (e == std::string_view::npos || e + 2 > s.size()) return d;
    d.digits.push_back(s[0]);
    for (size_t i = 2; i < e; ++i) d.digits.push_back(s[i]);
    int exponent = 0;
    std::from_chars(s.data() + e + 2, s.data() + s.size(), exponent);
    if (s[e + 1] == '-') exponent = -exponent;
    d.point = exponent + 1;
    trim(d);
    return d;
}
// Keeps `decimals` digits after the point, rounding half up.
void roundAt(Decimal& d, int decimals) {
    const int keep = d.point + decimals;
    if (keep >= static_cast<int>(d.digits.size())) return;
    const bool up = keep >= 0 && d.digits[static_cast<size_t>(keep)] >= '5';
    d.digits.resize(static_cast<size_t>(std::max(keep, 0)));
    if (up) {
        int i = keep - 1;
        while (i >= 0 && d.digits[static_cast<size_t>(i)] == '9') d.digits[static_cast<size_t>(i--)] = '0';
        if (i >= 0) ++d.digits[static_cast<size_t>(i)];
        else d.digits.insert(d.digits.begin(), '1'), ++d.point;
    }
    trim(d);
    if (d.digits.empty()) d.point = 1;
}
std::string wholeDigits(const Decimal& d) {
    if (d.digits.empty() || d.point <= 0) return {};
    std::string s = d.digits.substr(0, static_cast<size_t>(d.point));
    if (static_cast<size_t>(d.point) > s.size()) s.append(static_cast<size_t>(d.point) - s.size(), '0');
    return s;
}
std::string fractionDigits(const Decimal& d) {
    if (d.digits.empty() || d.point >= static_cast<int>(d.digits.size())) return {};
    std::string s;
    if (d.point < 0) s.assign(static_cast<size_t>(-d.point), '0');
    s += d.digits.substr(static_cast<size_t>(std::max(d.point, 0)));
    return s;
}
std::wstring widened(std::string_view ascii) { return {ascii.begin(), ascii.end()}; }

// ---- numbers --------------------------------------------------------------------------------------------------------
// The digit placeholders of tokens [begin, end): whole digits fill 0 # ? right to left (extra digits go to the leftmost),
// the fraction fills left to right. Literals and spaces between placeholders are kept in place.
std::wstring digitsText(const std::vector<Token>& t, size_t begin, size_t end, const Decimal& d, bool grouping,
                        const Locale& locale) {
    size_t pointAt = end, first = none, last = none;
    for (size_t i = begin; i < end; ++i) {
        if (t[i].type == T::point) {
            pointAt = i;
            break;
        }
        if (t[i].type == T::digit) first = first == none ? i : first, last = i;
    }
    const auto plain = [&](size_t from, size_t to) {
        std::wstring s;
        for (size_t i = from; i < to; ++i) {
            if (t[i].type == T::literal) s += t[i].text;
            else if (t[i].type == T::space) s += L' ';
            else if (t[i].type == T::percent) s += L'%';
        }
        return s;
    };
    std::wstring out;
    const std::string whole = wholeDigits(d);
    if (first == none) {
        out = plain(begin, pointAt);
    } else {
        out = plain(begin, first);
        std::wstring reversed;
        size_t remaining = whole.size();
        int emitted = 0;
        for (size_t i = last + 1; i-- > first;) {
            const Token& k = t[i];
            if (k.type == T::literal) {
                reversed.append(k.text.rbegin(), k.text.rend());
            } else if (k.type == T::space) {
                reversed += L' ';
            } else if (k.type == T::percent) {
                reversed += L'%';
            } else if (k.type == T::digit) {
                const auto emit = [&](wchar_t c) {
                    reversed += c;
                    ++emitted;
                    bool more = remaining > 0;
                    for (size_t j = first; j < i && !more; ++j) more = t[j].type == T::digit && t[j].text == L"0";
                    if (grouping && emitted % 3 == 0 && more) reversed += locale.group;
                };
                if (remaining > 0) {
                    if (i == first) {
                        while (remaining > 0) emit(static_cast<wchar_t>(whole[--remaining]));
                    } else {
                        emit(static_cast<wchar_t>(whole[--remaining]));
                    }
                } else if (k.text == L"0") {
                    emit(L'0');
                } else if (k.text == L"?") {
                    reversed += L' ';
                }
            }
        }
        out.append(reversed.rbegin(), reversed.rend());
        out += plain(last + 1, pointAt);
    }
    if (pointAt == end) return out;
    out += locale.decimal;
    const std::string fraction = fractionDigits(d);
    size_t used = 0;
    for (size_t i = pointAt + 1; i < end; ++i) {
        const Token& k = t[i];
        if (k.type == T::digit) {
            if (used < fraction.size()) out += static_cast<wchar_t>(fraction[used]);
            else if (k.text == L"0") out += L'0';
            else if (k.text == L"?") out += L' ';
            ++used;
        } else if (k.type == T::literal) {
            out += k.text;
        } else if (k.type == T::space) {
            out += L' ';
        } else if (k.type == T::percent) {
            out += L'%';
        }
    }
    return out;
}
int decimalsIn(const std::vector<Token>& t, size_t begin, size_t end) {
    int n = 0;
    bool afterPoint = false;
    for (size_t i = begin; i < end; ++i) {
        if (t[i].type == T::point) afterPoint = true;
        else if (afterPoint && t[i].type == T::digit) ++n;
    }
    return n;
}

std::wstring renderDecimal(const Section& sec, double x, const Locale& locale) {
    Decimal d = decompose(x);
    roundAt(d, decimalsIn(sec.tokens, 0, sec.tokens.size()));
    return digitsText(sec.tokens, 0, sec.tokens.size(), d, sec.grouping, locale);
}

std::wstring renderExponent(const Section& sec, double x, const Locale& locale) {
    const auto& t = sec.tokens;
    size_t at = 0;
    while (at < t.size() && t[at].type != T::exponent) ++at;
    int wholeSlots = 0, exponentSlots = 0;
    bool afterPoint = false;
    for (size_t i = 0; i < at; ++i) {
        if (t[i].type == T::point) afterPoint = true;
        else if (!afterPoint && t[i].type == T::digit) ++wholeSlots;
    }
    for (size_t i = at + 1; i < t.size(); ++i)
        if (t[i].type == T::digit) ++exponentSlots;
    const int step = std::max(wholeSlots, 1);
    Decimal d = decompose(x);
    int e = 0;
    if (!d.digits.empty()) {
        e = d.point - 1;
        if (step > 1) e = static_cast<int>(std::floor(static_cast<double>(e) / step)) * step;
        d.point -= e;
    }
    roundAt(d, decimalsIn(t, 0, at));
    if (!d.digits.empty() && d.point > step) {
        d.point -= step;
        e += step;
    }
    std::wstring out = digitsText(t, 0, at, d, false, locale);
    out += L'E';
    out += e < 0 ? L'-' : (t[at].plus ? L'+' : L'\0');
    if (out.back() == L'\0') out.pop_back();
    std::wstring digits = std::to_wstring(std::abs(e));
    while (static_cast<int>(digits.size()) < exponentSlots) digits.insert(digits.begin(), L'0');
    out += digits;
    for (size_t i = at + 1; i < t.size(); ++i) {
        if (t[i].type == T::literal) out += t[i].text;
        else if (t[i].type == T::space) out += L' ';
    }
    return out;
}

std::wstring renderFraction(const Section& sec, double x) {
    const auto& t = sec.tokens;
    size_t slash = 0;
    while (slash < t.size() && t[slash].type != T::slash) ++slash;
    size_t numeratorAt = slash;
    while (numeratorAt > 0 && t[numeratorAt - 1].type == T::digit) --numeratorAt;
    size_t wholeSlots = 0;
    for (size_t i = 0; i < numeratorAt; ++i) wholeSlots += t[i].type == T::digit;
    size_t denominatorEnd = slash + 1, denominatorSlots = 0;
    while (denominatorEnd < t.size() && t[denominatorEnd].type == T::digit) ++denominatorEnd, ++denominatorSlots;
    long fixed = 0;
    std::wstring rest;
    if (!denominatorSlots && denominatorEnd < t.size() && t[denominatorEnd].type == T::literal) {
        size_t n = 0;
        const auto& text = t[denominatorEnd].text;
        while (n < text.size() && text[n] >= L'0' && text[n] <= L'9') fixed = fixed * 10 + (text[n++] - L'0');
        rest = text.substr(n);
        ++denominatorEnd;
    }
    const long maxDenominator = fixed ? fixed : static_cast<long>(std::pow(10, std::clamp<size_t>(denominatorSlots, 1, 3))) - 1;
    double whole = wholeSlots ? std::floor(x) : 0;
    const double fraction = x - whole;
    long bestP = 0, bestQ = fixed ? fixed : 1;
    double best = 1e9;
    for (long q = fixed ? fixed : 1; q <= maxDenominator; ++q) {
        const long p = std::lround(fraction * static_cast<double>(q));
        const double error = std::abs(fraction - static_cast<double>(p) / static_cast<double>(q));
        if (error < best - 1e-12) best = error, bestP = p, bestQ = q;
    }
    if (wholeSlots && bestP >= bestQ) {
        whole += 1;
        bestP = 0;
    }
    std::wstring out;
    const bool blank = wholeSlots && bestP == 0;
    for (size_t i = 0; i < t.size(); ++i) {
        const Token& k = t[i];
        if (i < numeratorAt) {
            if (k.type == T::digit) {
                if (i != 0 && t[i - 1].type == T::digit) continue;
                if (whole != 0 || k.text == L"0") out += std::to_wstring(static_cast<long long>(whole));
                else if (k.text == L"?") out += L' ';
            } else if (k.type == T::literal) {
                out += k.text;
            } else if (k.type == T::space) {
                out += L' ';
            }
        } else if (i == numeratorAt) {
            std::wstring numerator = blank ? L"" : std::to_wstring(bestP);
            if (numerator.size() < slash - numeratorAt) numerator.insert(0, slash - numeratorAt - numerator.size(), L' ');
            out += numerator;
        } else if (i == slash) {
            out += blank ? L' ' : L'/';
        } else if (i > slash && i < denominatorEnd) {
            if (i == slash + 1) {
                std::wstring denominator = blank ? L"" : std::to_wstring(bestQ);
                const size_t width = fixed ? std::to_wstring(fixed).size() : denominatorSlots;
                if (denominator.size() < width) denominator.append(width - denominator.size(), L' ');
                out += denominator;
            }
        } else if (i >= denominatorEnd || i > slash) {
            if (k.type == T::literal) out += k.text;
            else if (k.type == T::space) out += L' ';
            else if (k.type == T::percent) out += L'%';
        }
    }
    return out + rest;
}

// ---- dates ----------------------------------------------------------------------------------------------------------
constexpr long long daysFromCivil(long long y, unsigned m, unsigned d) noexcept {   // since 1970-01-01
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const auto yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<long long>(doe) - 719468;
}
void civilFromDays(long long z, int& y, int& m, int& d) noexcept {
    z += 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const auto doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long long year = static_cast<long long>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    m = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    y = static_cast<int>(year + (m <= 2));
}
constexpr long long epoch1904 = daysFromCivil(1904, 1, 1);

struct When {
    Date date;
    long long ms{};        // milliseconds since midnight
    long long totalMs{};   // milliseconds since the epoch of the workbook's date system
};
bool split(double serial, bool date1904, long long quantum, When& when) {
    if (!(serial >= 0) || serial > 2'958'466) return false;
    // The time is rounded to the smallest unit the format shows, as Excel does: 11:59:59.6 is 12:00:00 in h:mm.
    long long total = std::llround(serial * 86'400'000.0);
    total = (total + quantum / 2) / quantum * quantum;
    const long long days = total / 86'400'000;
    when.ms = total % 86'400'000;
    when.totalMs = total;
    Date& date = when.date;
    if (date1904) {
        civilFromDays(days + epoch1904, date.year, date.month, date.day);
        date.weekday = static_cast<int>((days + 5) % 7);
    } else {
        date.weekday = static_cast<int>((days + 6) % 7);
        if (days == 0) date = {1900, 1, 0, 6};
        else if (days == 60) date = {1900, 2, 29, 3};   // the leap day Excel invented
        else civilFromDays(days - (days < 60 ? 25568 : 25569), date.year, date.month, date.day);
    }
    return date.year <= 9999;
}

constexpr std::wstring_view englishMonths[]{L"January", L"February", L"March", L"April", L"May", L"June", L"July",
                                            L"August", L"September", L"October", L"November", L"December"};
constexpr std::wstring_view englishMonthsShort[]{L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun", L"Jul", L"Aug",
                                                 L"Sep", L"Oct", L"Nov", L"Dec"};
constexpr std::wstring_view frenchMonths[]{L"janvier", L"février", L"mars", L"avril", L"mai", L"juin", L"juillet",
                                           L"août", L"septembre", L"octobre", L"novembre", L"décembre"};
constexpr std::wstring_view frenchMonthsShort[]{L"janv.", L"févr.", L"mars", L"avr.", L"mai", L"juin", L"juil.",
                                                L"août", L"sept.", L"oct.", L"nov.", L"déc."};
constexpr std::wstring_view englishDays[]{L"Sunday", L"Monday", L"Tuesday", L"Wednesday", L"Thursday", L"Friday",
                                          L"Saturday"};
constexpr std::wstring_view englishDaysShort[]{L"Sun", L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat"};
constexpr std::wstring_view frenchDays[]{L"dimanche", L"lundi", L"mardi", L"mercredi", L"jeudi", L"vendredi",
                                         L"samedi"};
constexpr std::wstring_view frenchDaysShort[]{L"dim.", L"lun.", L"mar.", L"mer.", L"jeu.", L"ven.", L"sam."};

std::wstring two(long long n, int width) {
    std::wstring s = std::to_wstring(n);
    while (static_cast<int>(s.size()) < width) s.insert(s.begin(), L'0');
    return s;
}

std::wstring renderDate(const Section& sec, double serial, const Locale& locale, bool date1904) {
    long long quantum = 1000;   // milliseconds of the smallest unit shown
    bool twelve = false;
    for (const auto& k : sec.tokens) {
        if (k.type == T::subsecond) quantum = std::min<long long>(quantum, k.count >= 3 ? 1 : k.count == 2 ? 10 : 100);
        twelve |= k.type == T::ampm;
    }
    When when;
    if (!split(serial, date1904, quantum, when)) return std::wstring(10, L'#');
    const Date& date = when.date;
    const long long hour = when.ms / 3'600'000, minute = when.ms / 60'000 % 60, second = when.ms / 1000 % 60;
    std::wstring out;
    for (const auto& k : sec.tokens) {
        switch (k.type) {
        case T::literal: out += k.text; break;
        case T::space: out += L' '; break;
        case T::year: out += k.count <= 2 ? two(date.year % 100, 2) : two(date.year, 4); break;
        case T::month: {
            const auto month = static_cast<size_t>(std::clamp(date.month, 1, 12) - 1);
            if (k.count <= 2) out += two(date.month, k.count);
            else if (k.count == 3) out += locale.french ? frenchMonthsShort[month] : englishMonthsShort[month];
            else if (k.count == 4) out += locale.french ? frenchMonths[month] : englishMonths[month];
            else out += (locale.french ? frenchMonths[month] : englishMonths[month]).substr(0, 1);
            break;
        }
        case T::day: {
            const auto day = static_cast<size_t>(date.weekday);
            if (k.count <= 2) out += two(date.day, k.count);
            else if (k.count == 3) out += locale.french ? frenchDaysShort[day] : englishDaysShort[day];
            else out += locale.french ? frenchDays[day] : englishDays[day];
            break;
        }
        case T::hour: {
            long long h = hour;
            if (twelve) h = h % 12 == 0 ? 12 : h % 12;
            out += two(h, k.count >= 2 ? 2 : 1);
            break;
        }
        case T::minute: out += two(minute, k.count >= 2 ? 2 : 1); break;
        case T::second: out += two(second, k.count >= 2 ? 2 : 1); break;
        case T::ampm: {
            const bool pm = hour >= 12;
            std::wstring mark = k.count == 3 ? (pm ? L"P" : L"A") : (pm ? L"PM" : L"AM");
            if (k.lower) for (auto& c : mark) c = lowered(c);
            out += mark;
            break;
        }
        case T::subsecond: {
            out += locale.decimal;
            std::wstring digits = two(when.ms % 1000, 3);
            digits.resize(static_cast<size_t>(std::clamp(k.count, 1, 3)));
            out += digits;
            break;
        }
        case T::elapsed: {
            const long long unit = k.text[0] == L'h' ? 3'600'000 : k.text[0] == L'm' ? 60'000 : 1000;
            out += two(when.totalMs / unit, k.count);
            break;
        }
        default: break;
        }
    }
    return out;
}

std::wstring renderPlain(const Section& sec, double x, const Locale& locale) {
    std::wstring out;
    for (const auto& k : sec.tokens) {
        if (k.type == T::literal) out += k.text;
        else if (k.type == T::space) out += L' ';
        else if (k.type == T::percent) out += L'%';
        else if (k.type == T::general || k.type == T::text) out += generalNumber(x, 11, locale);
    }
    return out;
}

bool matchesCondition(const Condition& c, double v) noexcept {
    switch (c.op) {
    case L'<': return v < c.value;
    case L'>': return v > c.value;
    case L'=': return v == c.value;
    case L'l': return v <= c.value;
    case L'g': return v >= c.value;
    case L'n': return v != c.value;
    default: return true;
    }
}
// The section a value uses, and whether the minus sign has to be written (single sections and conditions only).
const Section* choose(const std::vector<Section>& sections, double v, bool& minus) {
    const size_t n = sections.size();
    for (size_t i = 0; i < std::min<size_t>(n, 3); ++i) {
        Condition c = sections[i].condition;
        if (!c.op && n > 1) {
            if (n == 2) c = i == 0 ? Condition{L'g', 0} : Condition{};
            else c = i == 0 ? Condition{L'>', 0} : i == 1 ? Condition{L'<', 0} : Condition{};
        }
        if (matchesCondition(c, v)) {
            minus = v < 0 && (i == 0 || sections[i].condition.op);
            return &sections[i];
        }
    }
    minus = v < 0;
    return &sections.front();
}
}

std::wstring generalNumber(double value, size_t maxChars, const Locale& locale) {
    if (!std::isfinite(value)) return L"#NUM!";
    if (value == 0) return L"0";
    const std::wstring sign = value < 0 ? L"-" : L"";
    Decimal d = decompose(std::abs(value));
    if (d.point >= -3 && d.point <= static_cast<int>(maxChars)) {
        const int wholeChars = std::max(d.point, 1);
        Decimal r = d;
        roundAt(r, std::max(0, static_cast<int>(maxChars) - wholeChars - 1));
        if (static_cast<int>(wholeDigits(r).size()) <= static_cast<int>(maxChars) && !r.digits.empty()) {
            const std::string whole = wholeDigits(r), fraction = fractionDigits(r);
            std::wstring text = sign + (whole.empty() ? L"0" : widened(whole));
            if (!fraction.empty()) text += locale.decimal + widened(fraction);
            return text;
        }
    }
    const int decimals = std::clamp(static_cast<int>(maxChars) - 6, 0, 5);
    int e = d.point - 1;
    d.point = 1;
    roundAt(d, decimals);
    if (d.point > 1) {
        d.point = 1;
        ++e;
    }
    std::wstring text = sign + std::wstring(1, d.digits.empty() ? L'0' : static_cast<wchar_t>(d.digits[0]));
    if (d.digits.size() > 1) text += locale.decimal + widened(d.digits.substr(1));
    return text + L"E" + (e < 0 ? L"-" : L"+") + two(std::abs(e), 2);
}

Formatted formatNumber(double value, std::wstring_view code, const Locale& locale, bool date1904) {
    if (!std::isfinite(value)) return {L"#NUM!"};
    if (code.empty() || code.size() > maxCodeChars || sameText(code, L"general")) return {generalNumber(value, 11, locale)};
    const auto sections = parseCode(code);
    bool minus = false;
    const Section* sec = choose(sections, value, minus);
    Formatted out;
    out.color = sec->color;
    const double magnitude = std::abs(value);
    if (sec->date) {
        out.text = renderDate(*sec, value, locale, date1904);
        return out;
    }
    double x = magnitude;
    for (int i = 0; i < sec->percents; ++i) x *= 100;
    for (int i = 0; i < sec->thousands; ++i) x /= 1000;
    const bool digits = std::ranges::any_of(sec->tokens, [](const Token& k) { return k.type == T::digit; });
    if (sec->general || !digits) out.text = renderPlain(*sec, x, locale);
    else if (sec->exponent) out.text = renderExponent(*sec, x, locale);
    else if (sec->fraction) out.text = renderFraction(*sec, x);
    else out.text = renderDecimal(*sec, x, locale);
    if (minus) out.text.insert(out.text.begin(), L'-');
    return out;
}

Formatted formatText(std::wstring_view text, std::wstring_view code) {
    if (code.size() > maxCodeChars) return {std::wstring(text)};
    const auto sections = parseCode(code);
    const Section* sec = sections.size() >= 4 ? &sections[3] : sections.size() == 1 && sections[0].textual ? &sections[0] : nullptr;
    if (!sec) return {std::wstring(text)};
    Formatted out;
    out.color = sec->color;
    for (const auto& k : sec->tokens) {
        if (k.type == T::literal) out.text += k.text;
        else if (k.type == T::space) out.text += L' ';
        else if (k.type == T::text) out.text += text;
    }
    return out;
}

bool dateOf(double serial, bool date1904, Date& date) {
    When when;
    if (!split(serial, date1904, 1000, when)) return false;
    date = when.date;
    return true;
}

std::optional<double> serialOf(std::string_view iso, bool date1904) {
    const auto digits = [&](size_t at, size_t n) -> std::optional<int> {
        if (at + n > iso.size()) return std::nullopt;
        int v = 0;
        for (size_t i = at; i < at + n; ++i) {
            if (iso[i] < '0' || iso[i] > '9') return std::nullopt;
            v = v * 10 + (iso[i] - '0');
        }
        return v;
    };
    const auto y = digits(0, 4), m = digits(5, 2), d = digits(8, 2);
    if (!y || !m || !d || iso[4] != '-' || iso[7] != '-' || *m < 1 || *m > 12 || *d < 1 || *d > 31) return std::nullopt;
    const long long unix = daysFromCivil(*y, static_cast<unsigned>(*m), static_cast<unsigned>(*d));
    double serial = date1904 ? static_cast<double>(unix - epoch1904) : static_cast<double>(unix + (unix < daysFromCivil(1900, 3, 1) ? 25568 : 25569));
    if (iso.size() > 10 && (iso[10] == 'T' || iso[10] == ' ')) {
        const auto h = digits(11, 2), mi = digits(14, 2);
        if (!h || !mi || *h > 23 || *mi > 59) return std::nullopt;
        const auto s = digits(17, 2);
        serial += (*h * 3600.0 + *mi * 60.0 + s.value_or(0)) / 86400.0;
    }
    return serial;
}

std::wstring builtinFormat(uint32_t id, const Locale& locale) {
    const bool fr = locale.french;
    switch (id) {
    case 0: return L"General";
    case 1: return L"0";
    case 2: return L"0.00";
    case 3: return L"#,##0";
    case 4: return L"#,##0.00";
    case 5: return fr ? L"#,##0 \"€\"" : L"\"$\"#,##0_);(\"$\"#,##0)";
    case 6: return fr ? L"#,##0 \"€\";[Red]-#,##0 \"€\"" : L"\"$\"#,##0_);[Red](\"$\"#,##0)";
    case 7: return fr ? L"#,##0.00 \"€\"" : L"\"$\"#,##0.00_);(\"$\"#,##0.00)";
    case 8: return fr ? L"#,##0.00 \"€\";[Red]-#,##0.00 \"€\"" : L"\"$\"#,##0.00_);[Red](\"$\"#,##0.00)";
    case 9: return L"0%";
    case 10: return L"0.00%";
    case 11: return L"0.00E+00";
    case 12: return L"# ?/?";
    case 13: return L"# ??/??";
    case 14: case 27: case 28: case 29: case 30: case 31: case 50: case 51: case 52: case 53: case 54: case 55:
    case 56: case 57: case 58: return fr ? L"dd/mm/yyyy" : L"m/d/yyyy";
    case 15: return L"d-mmm-yy";
    case 16: return L"d-mmm";
    case 17: return L"mmm-yy";
    case 18: return L"h:mm AM/PM";
    case 19: return L"h:mm:ss AM/PM";
    case 20: return L"h:mm";
    case 21: return L"h:mm:ss";
    case 22: return fr ? L"dd/mm/yyyy hh:mm" : L"m/d/yyyy h:mm";
    case 32: case 34: return L"h:mm";
    case 33: case 35: case 36: return L"h:mm:ss";
    case 37: return L"#,##0_);(#,##0)";
    case 38: return L"#,##0_);[Red](#,##0)";
    case 39: return L"#,##0.00_);(#,##0.00)";
    case 40: return L"#,##0.00_);[Red](#,##0.00)";
    case 41: return L"_(* #,##0_);_(* (#,##0);_(* \"-\"_);_(@_)";
    case 42: return fr ? L"#,##0 \"€\";-#,##0 \"€\";\"-\"" : L"_(\"$\"* #,##0_);_(\"$\"* (#,##0);_(\"$\"* \"-\"_);_(@_)";
    case 43: return L"_(* #,##0.00_);_(* (#,##0.00);_(* \"-\"??_);_(@_)";
    case 44: return fr ? L"#,##0.00 \"€\";-#,##0.00 \"€\";\"-\"??" : L"_(\"$\"* #,##0.00_);_(\"$\"* (#,##0.00);_(\"$\"* \"-\"??_);_(@_)";
    case 45: return L"mm:ss";
    case 46: return L"[h]:mm:ss";
    case 47: return L"mm:ss.0";
    case 48: return L"##0.0E+0";
    case 49: return L"@";
    default: return {};
    }
}
}
