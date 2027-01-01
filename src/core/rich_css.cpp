#include "rich_css.h"
#include <cmath>
#include <cwctype>

namespace eve::rich::css {
namespace {
constexpr bool isSpace(wchar_t c) noexcept { return c == L' ' || c == L'\t' || c == L'\n' || c == L'\r' || c == L'\f'; }
constexpr bool isDigit(wchar_t c) noexcept { return c >= L'0' && c <= L'9'; }
constexpr bool isAlpha(wchar_t c) noexcept { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); }
constexpr bool isIdentStart(wchar_t c) noexcept { return isAlpha(c) || c == L'_' || c == L'-' || c >= 0x80 || c == L'\\'; }
constexpr bool isIdentChar(wchar_t c) noexcept { return isIdentStart(c) || isDigit(c); }
constexpr wchar_t lowerChar(wchar_t c) noexcept { return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c + 32) : c; }
// Case-preserving narrow copy used as a hash key; non-ASCII characters collapse to '?'.
std::string narrowAscii(std::wstring_view text) {
    std::string out;
    out.reserve(text.size());
    for (const auto c : text) out.push_back(c < 0x80 ? static_cast<char>(c) : '?');
    return out;
}
int hexValue(wchar_t c) noexcept {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}
float clampf(float v, float lo, float hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

// Comments cut out, strings kept verbatim.
std::wstring stripComments(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        const wchar_t c = text[i];
        if (c == L'"' || c == L'\'') {
            const size_t start = i++;
            while (i < text.size() && text[i] != c) i += text[i] == L'\\' ? 2 : 1;
            i = std::min(i + 1, text.size());
            out.append(text.substr(start, i - start));
        } else if (c == L'/' && i + 1 < text.size() && text[i + 1] == L'*') {
            const auto end = text.find(L"*/", i + 2);
            i = end == text.npos ? text.size() : end + 2;
            out.push_back(L' ');
        } else {
            out.push_back(c);
            ++i;
        }
    }
    return out;
}

// Index of the first top-level `stop` character at or after `from` (outside strings, () and []), or size.
size_t scanTop(std::wstring_view text, size_t from, std::wstring_view stops) {
    int depth = 0;
    for (size_t i = from; i < text.size(); ++i) {
        const wchar_t c = text[i];
        if (c == L'"' || c == L'\'') {
            ++i;
            while (i < text.size() && text[i] != c) i += text[i] == L'\\' ? 2 : 1;
        } else if (c == L'\\') {
            ++i;
        } else if (depth == 0 && stops.find(c) != stops.npos) {
            return i;
        } else if (c == L'(' || c == L'[') {
            ++depth;
        } else if (c == L')' || c == L']') {
            if (depth > 0) --depth;
        }
    }
    return text.size();
}
// Index of the `}` that closes the block whose `{` is at `open`; the end of text when unbalanced.
size_t matchBrace(std::wstring_view text, size_t open) {
    int depth = 0;
    for (size_t i = open; i < text.size(); ++i) {
        const wchar_t c = text[i];
        if (c == L'"' || c == L'\'') {
            ++i;
            while (i < text.size() && text[i] != c) i += text[i] == L'\\' ? 2 : 1;
        } else if (c == L'\\') {
            ++i;
        } else if (c == L'{') {
            ++depth;
        } else if (c == L'}' && --depth == 0) {
            return i;
        }
    }
    return text.size();
}

struct Named { std::string_view name; uint32_t rgb; };
constexpr Named kNamed[]{
    {"aliceblue", 0xf0f8ff}, {"antiquewhite", 0xfaebd7}, {"aqua", 0x00ffff}, {"aquamarine", 0x7fffd4},
    {"azure", 0xf0ffff}, {"beige", 0xf5f5dc}, {"bisque", 0xffe4c4}, {"black", 0x000000},
    {"blanchedalmond", 0xffebcd}, {"blue", 0x0000ff}, {"blueviolet", 0x8a2be2}, {"brown", 0xa52a2a},
    {"burlywood", 0xdeb887}, {"cadetblue", 0x5f9ea0}, {"chartreuse", 0x7fff00}, {"chocolate", 0xd2691e},
    {"coral", 0xff7f50}, {"cornflowerblue", 0x6495ed}, {"cornsilk", 0xfff8dc}, {"crimson", 0xdc143c},
    {"cyan", 0x00ffff}, {"darkblue", 0x00008b}, {"darkcyan", 0x008b8b}, {"darkgoldenrod", 0xb8860b},
    {"darkgray", 0xa9a9a9}, {"darkgreen", 0x006400}, {"darkgrey", 0xa9a9a9}, {"darkkhaki", 0xbdb76b},
    {"darkmagenta", 0x8b008b}, {"darkolivegreen", 0x556b2f}, {"darkorange", 0xff8c00}, {"darkorchid", 0x9932cc},
    {"darkred", 0x8b0000}, {"darksalmon", 0xe9967a}, {"darkseagreen", 0x8fbc8f}, {"darkslateblue", 0x483d8b},
    {"darkslategray", 0x2f4f4f}, {"darkslategrey", 0x2f4f4f}, {"darkturquoise", 0x00ced1}, {"darkviolet", 0x9400d3},
    {"deeppink", 0xff1493}, {"deepskyblue", 0x00bfff}, {"dimgray", 0x696969}, {"dimgrey", 0x696969},
    {"dodgerblue", 0x1e90ff}, {"firebrick", 0xb22222}, {"floralwhite", 0xfffaf0}, {"forestgreen", 0x228b22},
    {"fuchsia", 0xff00ff}, {"gainsboro", 0xdcdcdc}, {"ghostwhite", 0xf8f8ff}, {"gold", 0xffd700},
    {"goldenrod", 0xdaa520}, {"gray", 0x808080}, {"green", 0x008000}, {"greenyellow", 0xadff2f},
    {"grey", 0x808080}, {"honeydew", 0xf0fff0}, {"hotpink", 0xff69b4}, {"indianred", 0xcd5c5c},
    {"indigo", 0x4b0082}, {"ivory", 0xfffff0}, {"khaki", 0xf0e68c}, {"lavender", 0xe6e6fa},
    {"lavenderblush", 0xfff0f5}, {"lawngreen", 0x7cfc00}, {"lemonchiffon", 0xfffacd}, {"lightblue", 0xadd8e6},
    {"lightcoral", 0xf08080}, {"lightcyan", 0xe0ffff}, {"lightgoldenrodyellow", 0xfafad2}, {"lightgray", 0xd3d3d3},
    {"lightgreen", 0x90ee90}, {"lightgrey", 0xd3d3d3}, {"lightpink", 0xffb6c1}, {"lightsalmon", 0xffa07a},
    {"lightseagreen", 0x20b2aa}, {"lightskyblue", 0x87cefa}, {"lightslategray", 0x778899},
    {"lightslategrey", 0x778899}, {"lightsteelblue", 0xb0c4de}, {"lightyellow", 0xffffe0}, {"lime", 0x00ff00},
    {"limegreen", 0x32cd32}, {"linen", 0xfaf0e6}, {"magenta", 0xff00ff}, {"maroon", 0x800000},
    {"mediumaquamarine", 0x66cdaa}, {"mediumblue", 0x0000cd}, {"mediumorchid", 0xba55d3},
    {"mediumpurple", 0x9370db}, {"mediumseagreen", 0x3cb371}, {"mediumslateblue", 0x7b68ee},
    {"mediumspringgreen", 0x00fa9a}, {"mediumturquoise", 0x48d1cc}, {"mediumvioletred", 0xc71585},
    {"midnightblue", 0x191970}, {"mintcream", 0xf5fffa}, {"mistyrose", 0xffe4e1}, {"moccasin", 0xffe4b5},
    {"navajowhite", 0xffdead}, {"navy", 0x000080}, {"oldlace", 0xfdf5e6}, {"olive", 0x808000},
    {"olivedrab", 0x6b8e23}, {"orange", 0xffa500}, {"orangered", 0xff4500}, {"orchid", 0xda70d6},
    {"palegoldenrod", 0xeee8aa}, {"palegreen", 0x98fb98}, {"paleturquoise", 0xafeeee}, {"palevioletred", 0xdb7093},
    {"papayawhip", 0xffefd5}, {"peachpuff", 0xffdab9}, {"peru", 0xcd853f}, {"pink", 0xffc0cb},
    {"plum", 0xdda0dd}, {"powderblue", 0xb0e0e6}, {"purple", 0x800080}, {"rebeccapurple", 0x663399},
    {"red", 0xff0000}, {"rosybrown", 0xbc8f8f}, {"royalblue", 0x4169e1}, {"saddlebrown", 0x8b4513},
    {"salmon", 0xfa8072}, {"sandybrown", 0xf4a460}, {"seagreen", 0x2e8b57}, {"seashell", 0xfff5ee},
    {"sienna", 0xa0522d}, {"silver", 0xc0c0c0}, {"skyblue", 0x87ceeb}, {"slateblue", 0x6a5acd},
    {"slategray", 0x708090}, {"slategrey", 0x708090}, {"snow", 0xfffafa}, {"springgreen", 0x00ff7f},
    {"steelblue", 0x4682b4}, {"tan", 0xd2b48c}, {"teal", 0x008080}, {"thistle", 0xd8bfd8},
    {"tomato", 0xff6347}, {"turquoise", 0x40e0d0}, {"violet", 0xee82ee}, {"wheat", 0xf5deb3},
    {"white", 0xffffff}, {"whitesmoke", 0xf5f5f5}, {"yellow", 0xffff00}, {"yellowgreen", 0x9acd32},
    // System colours: neutral values.
    {"canvas", 0xffffff}, {"canvastext", 0x000000}, {"window", 0xffffff}, {"windowtext", 0x000000},
    {"buttonface", 0xf0f0f0}, {"buttontext", 0x000000}, {"buttonborder", 0x767676}, {"graytext", 0x6d6d6d},
    {"highlight", 0x0078d7}, {"highlighttext", 0xffffff}, {"linktext", 0x0000ee}, {"field", 0xffffff},
    {"fieldtext", 0x000000}, {"activetext", 0xff0000}, {"visitedtext", 0x551a8b}, {"mark", 0xffff00},
    {"marktext", 0x000000},
};

Argb pack(float r, float g, float b, float a) noexcept {
    const auto byte = [](float v) { return static_cast<uint32_t>(std::lround(clampf(v, 0.f, 255.f))); };
    return byte(a * 255.f) << 24 | byte(r) << 16 | byte(g) << 8 | byte(b);
}
float hueToChannel(float p, float q, float t) noexcept {
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.f / 6) return p + (q - p) * 6 * t;
    if (t < 1.f / 2) return q;
    if (t < 2.f / 3) return p + (q - p) * (2.f / 3 - t) * 6;
    return p;
}
// Component of a colour function: a number or a percentage of `full`; nullopt when it is neither.
std::optional<float> component(std::wstring_view token, float full) noexcept {
    size_t used{};
    const auto number = scanNumber(token, used);
    if (!number) return std::nullopt;
    const auto rest = token.substr(used);
    if (rest.empty()) return *number;
    if (rest == L"%") return *number * full / 100.f;
    return std::nullopt;
}
std::optional<Argb> parseFunctionColor(std::string_view fn, std::wstring_view args, bool dark, int depth);

std::optional<Argb> parseColorDepth(std::wstring_view text, bool dark, int depth) {
    text = trim(text);
    if (text.empty() || depth > 6) return std::nullopt;
    if (text.front() == L'#') {
        const auto hex = text.substr(1);
        if (hex.size() != 3 && hex.size() != 4 && hex.size() != 6 && hex.size() != 8) return std::nullopt;
        uint32_t digits[8]{};
        for (size_t i = 0; i < hex.size(); ++i) {
            const int v = hexValue(hex[i]);
            if (v < 0) return std::nullopt;
            digits[i] = static_cast<uint32_t>(v);
        }
        uint32_t r, g, b, a = 255;
        if (hex.size() <= 4) {
            r = digits[0] * 17; g = digits[1] * 17; b = digits[2] * 17;
            if (hex.size() == 4) a = digits[3] * 17;
        } else {
            r = digits[0] * 16 + digits[1]; g = digits[2] * 16 + digits[3]; b = digits[4] * 16 + digits[5];
            if (hex.size() == 8) a = digits[6] * 16 + digits[7];
        }
        return a << 24 | r << 16 | g << 8 | b;
    }
    if (const auto paren = text.find(L'('); paren != text.npos && text.back() == L')')
        return parseFunctionColor(lowerAscii(trim(text.substr(0, paren))),
                                  text.substr(paren + 1, text.size() - paren - 2), dark, depth);
    if (!isAlpha(text.front())) return std::nullopt;
    if (equalsNoCase(text, "transparent")) return 0u;
    const auto name = lowerAscii(text);
    for (const auto& entry : kNamed)
        if (entry.name == name) return 0xff000000u | entry.rgb;
    return std::nullopt;
}

std::optional<Argb> parseFunctionColor(std::string_view fn, std::wstring_view args, bool dark, int depth) {
    if (fn == "light-dark") {
        const auto parts = splitTop(args, L',', 4);
        if (parts.size() != 2) return std::nullopt;
        return parseColorDepth(parts[dark ? 1 : 0], dark, depth + 1);
    }
    if (fn == "color-mix") {
        const auto parts = splitTop(args, L',', 6);
        if (parts.size() != 3) return std::nullopt;
        float weights[2]{-1, -1};
        std::optional<Argb> colors[2];
        for (int i = 0; i < 2; ++i) {
            auto tokens = splitSpace(parts[static_cast<size_t>(i) + 1], 8);
            for (size_t t = 0; t < tokens.size();) {
                size_t used{};
                if (const auto pct = scanNumber(tokens[t], used); pct && tokens[t].substr(used) == L"%") {
                    weights[i] = *pct;
                    tokens.erase(tokens.begin() + static_cast<std::ptrdiff_t>(t));
                } else {
                    ++t;
                }
            }
            std::wstring joined;
            for (const auto token : tokens) joined.append(token).push_back(L' ');
            colors[i] = parseColorDepth(joined, dark, depth + 1);
            if (!colors[i]) return std::nullopt;
        }
        if (weights[0] < 0 && weights[1] < 0) weights[0] = weights[1] = 50;
        else if (weights[0] < 0) weights[0] = 100 - weights[1];
        else if (weights[1] < 0) weights[1] = 100 - weights[0];
        const float sum = weights[0] + weights[1];
        if (sum <= 0) return std::nullopt;
        const float w0 = weights[0] / sum, w1 = weights[1] / sum;
        const auto channel = [&](int shift) {
            return w0 * static_cast<float>((*colors[0] >> shift) & 255u) + w1 * static_cast<float>((*colors[1] >> shift) & 255u);
        };
        return pack(channel(16), channel(8), channel(0), channel(24) / 255.f);
    }
    const bool rgb = fn == "rgb" || fn == "rgba", hsl = fn == "hsl" || fn == "hsla";
    if (!rgb && !hsl) return std::nullopt;
    std::wstring flat(args);
    for (auto& c : flat)
        if (c == L',' || c == L'/') c = L' ';
    const auto tokens = splitSpace(flat, 8);
    if (tokens.size() != 3 && tokens.size() != 4) return std::nullopt;
    float alpha = 1;
    if (tokens.size() == 4) {
        const auto a = component(tokens[3], 1.f);
        if (!a) return std::nullopt;
        alpha = clampf(*a, 0.f, 1.f);
    }
    if (rgb) {
        float c[3];
        for (size_t i = 0; i < 3; ++i) {
            const auto v = component(tokens[i], 255.f);
            if (!v) return std::nullopt;
            c[i] = *v;
        }
        return pack(c[0], c[1], c[2], alpha);
    }
    size_t used{};
    const auto hueNumber = scanNumber(tokens[0], used);
    if (!hueNumber) return std::nullopt;
    float hue = *hueNumber;
    if (const auto unit = lowerAscii(tokens[0].substr(used)); unit == "turn") hue *= 360;
    else if (unit == "rad") hue *= 180.f / 3.14159265f;
    else if (unit == "grad") hue *= 0.9f;
    hue = std::fmod(hue, 360.f);
    if (hue < 0) hue += 360;
    const auto s = component(tokens[1], 1.f), l = component(tokens[2], 1.f);
    if (!s || !l) return std::nullopt;
    const float sat = clampf(tokens[1].ends_with(L'%') ? *s : *s / 100.f, 0.f, 1.f);
    const float light = clampf(tokens[2].ends_with(L'%') ? *l : *l / 100.f, 0.f, 1.f);
    const float h = hue / 360.f;
    if (sat == 0) return pack(light * 255, light * 255, light * 255, alpha);
    const float q = light < 0.5f ? light * (1 + sat) : light + sat - light * sat, p = 2 * light - q;
    return pack(hueToChannel(p, q, h + 1.f / 3) * 255, hueToChannel(p, q, h) * 255,
                hueToChannel(p, q, h - 1.f / 3) * 255, alpha);
}

// ---------------------------------------------------------------------------------------------------- calc()
struct Quantity {
    float px{}, pct{}, number{};
    bool isNumber{};
    bool ok{true};
};
class Calc {
public:
    Calc(std::wstring_view text, const UnitContext& context) : s_(text), ctx_(context) {}
    Quantity parse() {
        auto q = additive(0);
        skip();
        if (i_ != s_.size()) q.ok = false;
        return q;
    }
private:
    std::wstring_view s_;
    const UnitContext& ctx_;
    size_t i_{};
    void skip() { while (i_ < s_.size() && isSpace(s_[i_])) ++i_; }
    static Quantity invalid() { Quantity q; q.ok = false; return q; }
    Quantity additive(int depth) {
        auto left = multiplicative(depth);
        for (;;) {
            skip();
            if (!left.ok || i_ >= s_.size() || (s_[i_] != L'+' && s_[i_] != L'-')) return left;
            const bool plus = s_[i_++] == L'+';
            auto right = multiplicative(depth);
            if (!right.ok || left.isNumber != right.isNumber) return invalid();
            const float sign = plus ? 1.f : -1.f;
            left.px += sign * right.px;
            left.pct += sign * right.pct;
            left.number += sign * right.number;
        }
    }
    Quantity multiplicative(int depth) {
        auto left = factor(depth);
        for (;;) {
            skip();
            if (!left.ok || i_ >= s_.size() || (s_[i_] != L'*' && s_[i_] != L'/')) return left;
            const bool times = s_[i_++] == L'*';
            auto right = factor(depth);
            if (!right.ok) return invalid();
            if (times) {
                if (left.isNumber) std::swap(left, right);
                if (!right.isNumber) return invalid();
                left.px *= right.number;
                left.pct *= right.number;
                left.number *= right.number;
            } else {
                if (!right.isNumber || right.number == 0) return invalid();
                left.px /= right.number;
                left.pct /= right.number;
                left.number /= right.number;
            }
        }
    }
    Quantity factor(int depth) {
        skip();
        if (depth > 12 || i_ >= s_.size()) return invalid();
        if (s_.substr(i_).starts_with(L"-webkit-") || s_.substr(i_).starts_with(L"-moz-")) ++i_;   // vendor calc()
        const wchar_t c = s_[i_];
        if (c == L'(') {
            ++i_;
            auto q = additive(depth + 1);
            skip();
            if (i_ >= s_.size() || s_[i_] != L')') return invalid();
            ++i_;
            return q;
        }
        if (isDigit(c) || c == L'.' || c == L'+' || c == L'-') {
            if ((c == L'-' || c == L'+') && i_ + 1 < s_.size() && (s_[i_ + 1] == L'(' || isAlpha(s_[i_ + 1]))) {
                // -(…) or -fn(…)
                ++i_;
                auto q = factor(depth + 1);
                if (c == L'-') { q.px = -q.px; q.pct = -q.pct; q.number = -q.number; }
                return q;
            }
            size_t used{};
            const auto n = scanNumber(s_.substr(i_), used);
            if (!n) return invalid();
            i_ += used;
            size_t j = i_;
            while (j < s_.size() && (isAlpha(s_[j]) || s_[j] == L'%')) ++j;
            const auto unit = lowerAscii(s_.substr(i_, j - i_));
            i_ = j;
            return dimension(*n, unit);
        }
        if (isAlpha(c)) {
            size_t j = i_;
            while (j < s_.size() && (isAlpha(s_[j]) || isDigit(s_[j]) || s_[j] == L'-')) ++j;
            const auto name = lowerAscii(s_.substr(i_, j - i_));
            i_ = j;
            skip();
            if (i_ >= s_.size() || s_[i_] != L'(') return constant(name);
            ++i_;
            std::vector<Quantity> args;
            for (;;) {
                args.push_back(additive(depth + 1));
                if (!args.back().ok || args.size() > 16) return invalid();
                skip();
                if (i_ >= s_.size()) return invalid();
                if (s_[i_] == L',') { ++i_; continue; }
                if (s_[i_] == L')') { ++i_; break; }
                return invalid();
            }
            return function(name, args);
        }
        return invalid();
    }
    Quantity constant(const std::string& name) {
        Quantity q;
        q.isNumber = true;
        if (name == "pi") q.number = 3.14159265f;
        else if (name == "e") q.number = 2.71828183f;
        else return invalid();
        return q;
    }
    Quantity dimension(float n, const std::string& unit) {
        Quantity q;
        if (unit.empty()) { q.isNumber = true; q.number = n; return q; }
        if (unit == "%") { q.pct = n; return q; }
        float factor;
        if (unit == "px") factor = 1;
        else if (unit == "em") factor = ctx_.fontSize;
        else if (unit == "rem") factor = ctx_.rootFontSize;
        else if (unit == "ex" || unit == "ch") factor = ctx_.fontSize * 0.5f;
        else if (unit == "lh" || unit == "rlh") factor = ctx_.fontSize * 1.5f;
        else if (unit == "pt") factor = 4.f / 3.f;
        else if (unit == "pc") factor = 16;
        else if (unit == "in") factor = 96;
        else if (unit == "cm") factor = 96 / 2.54f;
        else if (unit == "mm") factor = 96 / 25.4f;
        else if (unit == "q") factor = 96 / 101.6f;
        else if (unit == "vw" || unit == "svw" || unit == "lvw" || unit == "dvw") factor = ctx_.viewportWidth / 100;
        else if (unit == "vh" || unit == "svh" || unit == "lvh" || unit == "dvh") factor = ctx_.viewportHeight / 100;
        else if (unit == "vmin") factor = std::min(ctx_.viewportWidth, ctx_.viewportHeight) / 100;
        else if (unit == "vmax") factor = std::max(ctx_.viewportWidth, ctx_.viewportHeight) / 100;
        else return invalid();
        q.px = n * factor;
        return q;
    }
    // Lengths with percentages that cannot be compared are compared with the percentage resolved against the base.
    float scalar(const Quantity& q) const { return q.isNumber ? q.number : q.px + q.pct * ctx_.percentBase / 100.f; }
    Quantity function(const std::string& name, const std::vector<Quantity>& args) {
        if (name == "calc" || name == "webkit-calc" || name == "moz-calc") return args.size() == 1 ? args[0] : invalid();
        if (args.empty()) return invalid();
        const bool symbolic = ctx_.percentBase <= 0;
        const auto pick = [&](auto better) {
            size_t best = 0;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i].isNumber != args[0].isNumber) return invalid();
                if (symbolic && (args[i].pct != 0) != (args[0].pct != 0)) continue;
                if (better(scalar(args[i]), scalar(args[best]))) best = i;
            }
            return args[best];
        };
        if (name == "min") return pick([](float a, float b) { return a < b; });
        if (name == "max") return pick([](float a, float b) { return a > b; });
        if (name == "clamp" && args.size() == 3) {
            if (args[0].isNumber != args[1].isNumber || args[1].isNumber != args[2].isNumber) return invalid();
            if (symbolic && args[1].pct != 0 && args[1].px == 0) return args[1];
            const auto& upper = scalar(args[1]) > scalar(args[2]) ? args[2] : args[1];
            return scalar(upper) < scalar(args[0]) ? args[0] : upper;
        }
        if (name == "abs" && args.size() == 1) {
            auto q = args[0];
            q.px = std::abs(q.px); q.pct = std::abs(q.pct); q.number = std::abs(q.number);
            return q;
        }
        return invalid();
    }
};

// ---------------------------------------------------------------------------------------------------- media
bool mediaFeature(std::wstring_view inner, const Media& media) {
    const UnitContext units{16, 16, media.width, media.height, 0};
    const auto lengthOf = [&](std::wstring_view text) -> std::optional<float> {
        const auto length = parseLength(text, units);
        return length.valid && length.pct == 0 ? std::optional<float>(length.px) : std::nullopt;
    };
    const auto compare = [](float left, std::wstring_view op, float right) {
        if (op == L"<") return left < right;
        if (op == L"<=") return left <= right;
        if (op == L">") return left > right;
        if (op == L">=") return left >= right;
        return left == right;
    };
    inner = trim(inner);
    const auto feature = [&](std::string_view name, float& value) {
        if (name == "width" || name == "device-width") { value = media.width; return true; }
        if (name == "height" || name == "device-height") { value = media.height; return true; }
        return false;
    };
    // Range syntax: (width >= 600px), (400px <= width <= 700px).
    if (inner.find_first_of(L"<>") != inner.npos || (inner.find(L'=') != inner.npos && inner.find(L':') == inner.npos)) {
        std::vector<std::wstring_view> parts;
        std::vector<std::wstring_view> ops;
        size_t start = 0;
        for (size_t i = 0; i < inner.size();) {
            if (inner[i] == L'<' || inner[i] == L'>' || inner[i] == L'=') {
                size_t len = (i + 1 < inner.size() && inner[i + 1] == L'=' && inner[i] != L'=') ? 2 : 1;
                parts.push_back(trim(inner.substr(start, i - start)));
                ops.push_back(inner.substr(i, len));
                i += len;
                start = i;
            } else {
                ++i;
            }
        }
        parts.push_back(trim(inner.substr(start)));
        if (parts.size() < 2 || parts.size() > 3) return false;
        const auto flip = [](std::wstring_view op) -> std::wstring_view {
            if (op == L"<") return L">";
            if (op == L"<=") return L">=";
            if (op == L">") return L"<";
            if (op == L">=") return L"<=";
            return op;
        };
        float v{};
        if (parts.size() == 2) {
            if (feature(lowerAscii(parts[0]), v)) { const auto n = lengthOf(parts[1]); return n && compare(v, ops[0], *n); }
            if (feature(lowerAscii(parts[1]), v)) { const auto n = lengthOf(parts[0]); return n && compare(v, flip(ops[0]), *n); }
            return false;
        }
        if (!feature(lowerAscii(parts[1]), v)) return false;
        const auto a = lengthOf(parts[0]), b = lengthOf(parts[2]);
        return a && b && compare(v, flip(ops[0]), *a) && compare(v, ops[1], *b);
    }
    const auto colon = inner.find(L':');
    const auto name = lowerAscii(trim(inner.substr(0, colon)));
    if (colon == inner.npos)
        return name == "color" || name == "hover" || name == "any-hover" || name == "pointer" || name == "any-pointer";
    const auto value = trim(inner.substr(colon + 1));
    const auto lowered = lowerAscii(value);
    float v{};
    if (name.starts_with("min-") && feature(name.substr(4), v)) { const auto n = lengthOf(value); return n && v >= *n; }
    if (name.starts_with("max-") && feature(name.substr(4), v)) { const auto n = lengthOf(value); return n && v <= *n; }
    if (feature(name, v)) { const auto n = lengthOf(value); return n && v == *n; }
    if (name == "prefers-color-scheme") return lowered == (media.dark ? "dark" : "light");
    if (name == "orientation") return lowered == (media.height >= media.width ? "portrait" : "landscape");
    if (name == "prefers-reduced-motion") return lowered == "no-preference";
    if (name == "prefers-contrast" || name == "forced-colors" || name == "prefers-reduced-transparency")
        return lowered == "no-preference" || lowered == "none";
    if (name == "hover") return lowered == "hover";
    if (name == "any-hover") return lowered == "hover";
    if (name == "pointer" || name == "any-pointer") return lowered == "fine";
    if (name == "display-mode") return lowered == "browser";
    if (name == "scripting") return lowered == "none";
    if (name == "color" || name == "min-color") return true;
    if (name == "resolution" || name == "min-resolution" || name == "-webkit-min-device-pixel-ratio" ||
        name == "min--moz-device-pixel-ratio")
        return name.starts_with("min") || name.starts_with("-webkit-min") ? true : lowered == "1dppx" || lowered == "96dpi";
    if (name == "max-resolution" || name == "-webkit-max-device-pixel-ratio") return true;
    return false;
}
bool mediaQueryPart(std::wstring_view part, const Media& media) {
    bool negate = false, result = true;
    const auto tokens = splitSpace(part, 64);
    bool seenType = false;
    for (size_t i = 0; i < tokens.size(); ++i) {
        const auto token = tokens[i];
        if (token.front() == L'(') {
            if (token.back() != L')') return false;
            result = result && mediaFeature(token.substr(1, token.size() - 2), media);
            continue;
        }
        const auto word = lowerAscii(token);
        if (word == "not" && i == 0) negate = true;
        else if (word == "only" && i == 0) continue;
        else if (word == "and") continue;
        else if (!seenType && (word == "all" || word == "screen")) seenType = true;
        else if (!seenType) { result = false; seenType = true; }   // print, speech, tty, ...
        else return false;
    }
    return result != negate;
}
}  // namespace

// ---------------------------------------------------------------------------------------------------- helpers
std::wstring_view trim(std::wstring_view text) noexcept {
    while (!text.empty() && isSpace(text.front())) text.remove_prefix(1);
    while (!text.empty() && isSpace(text.back())) text.remove_suffix(1);
    return text;
}
std::wstring lower(std::wstring_view text) {
    std::wstring out(text);
    for (auto& c : out) c = static_cast<wchar_t>(c < 0x80 ? lowerChar(c) : std::towlower(c));
    return out;
}
std::string lowerAscii(std::wstring_view text) {
    std::string out;
    out.reserve(text.size());
    for (const auto c : text) out.push_back(c < 0x80 ? static_cast<char>(lowerChar(c)) : '?');
    return out;
}
bool equalsNoCase(std::wstring_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (lowerChar(a[i]) != static_cast<wchar_t>(static_cast<unsigned char>(b[i]))) return false;
    return true;
}
bool startsWithNoCase(std::wstring_view a, std::string_view b) noexcept {
    return a.size() >= b.size() && equalsNoCase(a.substr(0, b.size()), b);
}
std::vector<std::wstring_view> splitTop(std::wstring_view text, wchar_t separator, size_t limit) {
    std::vector<std::wstring_view> parts;
    size_t start = 0;
    const wchar_t stops[2]{separator, 0};
    while (parts.size() < limit) {
        const auto at = scanTop(text, start, std::wstring_view(stops, 1));
        parts.push_back(trim(text.substr(start, at - start)));
        if (at >= text.size()) break;
        start = at + 1;
    }
    return parts;
}
std::vector<std::wstring_view> splitSpace(std::wstring_view text, size_t limit) {
    std::vector<std::wstring_view> parts;
    size_t i = 0;
    while (i < text.size() && parts.size() < limit) {
        while (i < text.size() && isSpace(text[i])) ++i;
        if (i >= text.size()) break;
        const auto end = scanTop(text, i, L" \t\n\r\f");
        parts.push_back(text.substr(i, end - i));
        i = end;
    }
    return parts;
}

std::optional<float> scanNumber(std::wstring_view text, size_t& used) noexcept {
    size_t i = 0;
    bool negative = false;
    if (i < text.size() && (text[i] == L'+' || text[i] == L'-')) negative = text[i++] == L'-';
    double value = 0;
    bool digits = false;
    while (i < text.size() && isDigit(text[i])) { value = value * 10 + (text[i++] - L'0'); digits = true; }
    if (i < text.size() && text[i] == L'.' && i + 1 < text.size() && isDigit(text[i + 1])) {
        ++i;
        double scale = 0.1;
        while (i < text.size() && isDigit(text[i])) { value += (text[i++] - L'0') * scale; scale *= 0.1; digits = true; }
    } else if (!digits) {
        return std::nullopt;
    }
    if (i < text.size() && (text[i] == L'e' || text[i] == L'E')) {
        size_t j = i + 1;
        bool expNegative = false;
        if (j < text.size() && (text[j] == L'+' || text[j] == L'-')) expNegative = text[j++] == L'-';
        if (j < text.size() && isDigit(text[j])) {
            int exponent = 0;
            while (j < text.size() && isDigit(text[j])) exponent = std::min(exponent * 10 + (text[j++] - L'0'), 400);
            value *= std::pow(10.0, expNegative ? -exponent : exponent);
            i = j;
        }
    }
    used = i;
    if (negative) value = -value;
    return static_cast<float>(std::clamp(value, -3.0e38, 3.0e38));
}
std::optional<float> parseNumber(std::wstring_view text) noexcept {
    text = trim(text);
    size_t used{};
    const auto n = scanNumber(text, used);
    return n && used == text.size() ? n : std::nullopt;
}
std::optional<Argb> parseColor(std::wstring_view text, bool dark) { return parseColorDepth(text, dark, 0); }
Length parseLength(std::wstring_view text, const UnitContext& context) {
    text = trim(text);
    Length out;
    if (text.empty() || text.size() > 512) return out;
    const auto q = Calc(text, context).parse();
    if (!q.ok || (q.isNumber && q.number != 0)) return out;
    out.px = q.isNumber ? 0.f : q.px;
    out.pct = q.pct;
    out.valid = std::isfinite(out.px) && std::isfinite(out.pct);
    return out;
}

// ---------------------------------------------------------------------------------------------------- declarations
std::vector<Declaration> parseDeclarations(std::wstring_view text) {
    std::vector<Declaration> out;
    size_t start = 0;
    while (start < text.size() && out.size() < 2048) {
        const auto end = scanTop(text, start, L";{");
        if (end < text.size() && text[end] == L'{') {   // nested rule (CSS nesting): skip it
            start = std::min(matchBrace(text, end) + 1, text.size());
            continue;
        }
        const auto item = text.substr(start, end - start);
        start = end + 1;
        const auto colon = scanTop(item, 0, L":");
        if (colon >= item.size()) continue;
        auto name = trim(item.substr(0, colon));
        auto value = trim(item.substr(colon + 1));
        if (name.empty() || name.size() > 64 || value.empty() || value.size() > 16384) continue;
        Declaration d;
        if (name.starts_with(L"--")) d.property = narrowAscii(name);
        else d.property = lowerAscii(name);
        if (const auto bang = value.rfind(L'!'); bang != value.npos && equalsNoCase(trim(value.substr(bang + 1)), "important")) {
            d.important = true;
            value = trim(value.substr(0, bang));
        }
        if (value.empty()) continue;
        d.value.assign(value);
        out.push_back(std::move(d));
    }
    return out;
}

bool mediaMatches(std::wstring_view query, const Media& media) {
    query = trim(query);
    if (query.empty()) return true;
    for (const auto part : splitTop(query, L',', 16))
        if (!part.empty() && mediaQueryPart(part, media)) return true;
    return false;
}

// ---------------------------------------------------------------------------------------------------- selectors
namespace {
class SelectorParser {
public:
    SelectorParser(std::wstring_view text, int depth) : s_(text), depth_(depth) {}
    // Parses a selector list; unsupported selectors are dropped, a syntax error drops only its own selector.
    void list(std::vector<Selector>& out, wchar_t terminator) {
        for (;;) {
            Selector selector;
            bool keep = complex(selector, terminator);
            if (!keep) recover(terminator);
            else if (!dropped_) out.push_back(std::move(selector));
            dropped_ = false;
            skip();
            if (i_ < s_.size() && s_[i_] == L',') { ++i_; continue; }
            break;
        }
    }
    [[nodiscard]] size_t position() const noexcept { return i_; }
private:
    std::wstring_view s_;
    size_t i_{};
    int depth_;
    bool dropped_{};
    void skip() { while (i_ < s_.size() && isSpace(s_[i_])) ++i_; }
    void recover(wchar_t terminator) {
        i_ = scanTop(s_, i_, std::wstring_view(terminator ? L",)" : L","));
        dropped_ = false;
    }
    bool atEnd(wchar_t terminator) const { return i_ >= s_.size() || s_[i_] == L',' || (terminator && s_[i_] == terminator); }
    std::wstring ident() {
        std::wstring out;
        while (i_ < s_.size() && isIdentChar(s_[i_])) {
            if (s_[i_] == L'\\') {
                ++i_;
                if (i_ >= s_.size()) break;
                if (hexValue(s_[i_]) >= 0) {
                    uint32_t code = 0;
                    for (int n = 0; n < 6 && i_ < s_.size() && hexValue(s_[i_]) >= 0; ++n) code = code * 16 + static_cast<uint32_t>(hexValue(s_[i_++]));
                    if (i_ < s_.size() && isSpace(s_[i_])) ++i_;
                    if (code > 0 && code < 0x10000) out.push_back(static_cast<wchar_t>(code));
                } else {
                    out.push_back(s_[i_++]);
                }
            } else {
                out.push_back(s_[i_++]);
            }
        }
        return out;
    }
    bool complex(Selector& selector, wchar_t terminator) {
        skip();
        char combinator = 0;
        uint32_t a = 0, b = 0, c = 0;
        for (;;) {
            Compound compound;
            compound.combinator = combinator;
            if (!this->compound(compound, a, b, c)) return false;
            selector.compounds.push_back(std::move(compound));
            if (selector.compounds.size() > 32) return false;
            const size_t before = i_;
            skip();
            if (atEnd(terminator)) break;
            const bool spaced = i_ > before;
            if (s_[i_] == L'>' || s_[i_] == L'+' || s_[i_] == L'~') {
                combinator = static_cast<char>(s_[i_++]);
                skip();
            } else if (spaced) {
                combinator = ' ';
            } else {
                return false;
            }
        }
        selector.specificity = (std::min(a, 255u) << 16) | (std::min(b, 255u) << 8) | std::min(c, 255u);
        return true;
    }
    bool compound(Compound& out, uint32_t& a, uint32_t& b, uint32_t& c) {
        bool any = false;
        if (i_ < s_.size() && s_[i_] == L'*') {
            ++i_;
            any = true;
            out.tag = "*";
            if (i_ < s_.size() && s_[i_] == L'|') return false;
        } else if (i_ < s_.size() && isIdentStart(s_[i_])) {
            out.tag = lowerAscii(ident());
            any = true;
            ++c;
            if (i_ < s_.size() && s_[i_] == L'|') return false;   // namespaces are not supported
        }
        while (i_ < s_.size()) {
            const wchar_t ch = s_[i_];
            if (ch == L'#') {
                ++i_;
                auto name = ident();
                if (name.empty()) return false;
                out.id = std::move(name);
                ++a;
            } else if (ch == L'.') {
                ++i_;
                auto name = ident();
                if (name.empty()) return false;
                out.classes.push_back(std::move(name));
                ++b;
            } else if (ch == L'[') {
                if (!attribute(out)) return false;
                ++b;
            } else if (ch == L':') {
                if (!pseudo(out, a, b, c)) return false;
            } else {
                break;
            }
            any = true;
        }
        return any;
    }
    bool attribute(Compound& out) {
        ++i_;
        skip();
        AttributeTest test;
        const auto name = ident();
        if (name.empty()) return false;
        test.name = lowerAscii(name);
        skip();
        if (i_ < s_.size() && s_[i_] == L']') { ++i_; out.attributes.push_back(std::move(test)); return true; }
        if (i_ >= s_.size()) return false;
        if (s_[i_] == L'=') test.op = L'=';
        else if (i_ + 1 < s_.size() && s_[i_ + 1] == L'=' && std::wstring_view(L"~|^$*").find(s_[i_]) != std::wstring_view::npos) test.op = s_[i_++];
        else return false;
        ++i_;
        skip();
        if (i_ >= s_.size()) return false;
        if (s_[i_] == L'"' || s_[i_] == L'\'') {
            const wchar_t quote = s_[i_++];
            while (i_ < s_.size() && s_[i_] != quote) {
                if (s_[i_] == L'\\' && i_ + 1 < s_.size()) ++i_;
                test.value.push_back(s_[i_++]);
            }
            if (i_ >= s_.size()) return false;
            ++i_;
        } else {
            test.value = ident();
            if (test.value.empty()) return false;
        }
        skip();
        if (i_ < s_.size() && (s_[i_] == L'i' || s_[i_] == L'I' || s_[i_] == L's' || s_[i_] == L'S')) {
            test.insensitive = s_[i_] == L'i' || s_[i_] == L'I';
            ++i_;
            skip();
        }
        if (i_ >= s_.size() || s_[i_] != L']') return false;
        ++i_;
        out.attributes.push_back(std::move(test));
        return true;
    }
    // an+b; returns false on a syntax error.
    static bool nth(std::wstring_view text, int& a, int& b) {
        text = trim(text);
        if (const auto of = text.find(L" of "); of != text.npos) text = trim(text.substr(0, of));
        const auto word = lowerAscii(text);
        if (word == "odd") { a = 2; b = 1; return true; }
        if (word == "even") { a = 2; b = 0; return true; }
        std::string compact;
        for (const char ch : word) if (ch != ' ') compact.push_back(ch);
        const auto n = compact.find('n');
        const auto toInt = [](std::string_view t, int fallback, int& out) {
            if (t.empty()) { out = fallback; return true; }
            if (t == "+") { out = 1; return true; }
            if (t == "-") { out = -1; return true; }
            size_t p = 0;
            bool neg = false;
            if (t[p] == '+' || t[p] == '-') neg = t[p++] == '-';
            if (p >= t.size()) return false;
            int v = 0;
            for (; p < t.size(); ++p) {
                if (t[p] < '0' || t[p] > '9') return false;
                v = std::min(v * 10 + (t[p] - '0'), 1'000'000);
            }
            out = neg ? -v : v;
            return true;
        };
        if (n == std::string::npos) { a = 0; return toInt(compact, 0, b) && !compact.empty(); }
        return toInt(std::string_view(compact).substr(0, n), 1, a) && toInt(std::string_view(compact).substr(n + 1), 0, b);
    }
    bool pseudo(Compound& out, uint32_t& a, uint32_t& b, uint32_t& c) {
        ++i_;
        const bool element = i_ < s_.size() && s_[i_] == L':';
        if (element) ++i_;
        const auto name = lowerAscii(ident());
        if (name.empty()) return false;
        std::wstring_view argument;
        bool hasArgument = false;
        if (i_ < s_.size() && s_[i_] == L'(') {
            const auto close = scanTop(s_, i_ + 1, L")");
            if (close >= s_.size()) return false;
            argument = s_.substr(i_ + 1, close - i_ - 1);
            hasArgument = true;
            i_ = close + 1;
        }
        using K = Pseudo::Kind;
        if (element || name == "before" || name == "after" || name == "first-line" || name == "first-letter") {
            dropped_ = true;   // pseudo-elements are not rendered
            return true;
        }
        Pseudo p;
        ++b;
        if (!hasArgument) {
            if (name == "first-child") p.kind = K::firstChild;
            else if (name == "last-child") p.kind = K::lastChild;
            else if (name == "only-child") p.kind = K::onlyChild;
            else if (name == "first-of-type") p.kind = K::firstOfType;
            else if (name == "last-of-type") p.kind = K::lastOfType;
            else if (name == "only-of-type") p.kind = K::onlyOfType;
            else if (name == "root" || name == "scope") p.kind = K::root;
            else if (name == "empty") p.kind = K::empty;
            else if (name == "checked") p.kind = K::checked;
            else if (name == "disabled") p.kind = K::disabled;
            else if (name == "enabled") p.kind = K::enabled;
            else if (name == "link" || name == "any-link") p.kind = K::anyLink;
            else if (name == "defined") return true;
            else { dropped_ = true; return true; }   // :hover :focus :visited :active ... never match statically
            out.pseudos.push_back(std::move(p));
            return true;
        }
        if (name == "nth-child" || name == "nth-last-child" || name == "nth-of-type" || name == "nth-last-of-type") {
            if (!nth(argument, p.a, p.b)) return false;
            p.kind = name == "nth-child" ? K::nthChild : name == "nth-last-child" ? K::nthLastChild
                   : name == "nth-of-type" ? K::nthOfType : K::nthLastOfType;
            out.pseudos.push_back(std::move(p));
            return true;
        }
        if ((name == "not" || name == "is" || name == "where" || name == "matches" || name == "-webkit-any" ||
             name == "-moz-any") && depth_ < 3) {
            SelectorParser inner(argument, depth_ + 1);
            inner.list(p.list, 0);
            if (p.list.empty()) {
                if (name == "not") return true;   // :not() of nothing we can evaluate: matches everything
                dropped_ = true;
                return true;
            }
            uint32_t best = 0;
            for (const auto& s : p.list) best = std::max(best, s.specificity);
            if (name != "where") {
                a += best >> 16;
                b += (best >> 8) & 255;
                c += best & 255;
            }
            --b;   // the pseudo-class itself adds nothing here
            p.kind = name == "not" ? K::negation : K::matchesAny;
            out.pseudos.push_back(std::move(p));
            return true;
        }
        dropped_ = true;   // :has() :lang() :dir() ...
        return true;
    }
};

bool hasClass(const Node& node, std::wstring_view wanted) {
    const auto* value = node.attribute("class");
    if (!value) return false;
    size_t i = 0;
    while (i < value->size()) {
        while (i < value->size() && isSpace((*value)[i])) ++i;
        const size_t start = i;
        while (i < value->size() && !isSpace((*value)[i])) ++i;
        if (i > start && std::wstring_view(*value).substr(start, i - start) == wanted) return true;
    }
    return false;
}
bool attributeMatches(const Node& node, const AttributeTest& test) {
    const auto* raw = node.attribute(test.name);
    if (!raw) return false;
    if (!test.op) return true;
    std::wstring left(*raw), right(test.value);
    if (test.insensitive) { left = lower(left); right = lower(right); }
    switch (test.op) {
    case L'=': return left == right;
    case L'^': return !right.empty() && left.starts_with(right);
    case L'$': return !right.empty() && left.ends_with(right);
    case L'*': return !right.empty() && left.find(right) != left.npos;
    case L'|': return left == right || left.starts_with(right + L'-');
    case L'~': {
        if (right.empty()) return false;
        size_t i = 0;
        while (i < left.size()) {
            while (i < left.size() && isSpace(left[i])) ++i;
            const size_t start = i;
            while (i < left.size() && !isSpace(left[i])) ++i;
            if (i > start && std::wstring_view(left).substr(start, i - start) == right) return true;
        }
        return false;
    }
    default: return false;
    }
}
bool nthMatches(int a, int b, int64_t position) {
    if (a == 0) return position == b;
    const int64_t diff = position - b;
    return diff % a == 0 && diff / a >= 0;
}
bool matchCompound(const Compound& c, int32_t index, const std::vector<ElementView>& views, int& budget);
// `budget` counts compound tests and is shared with the selectors nested in :not()/:is(); a match that runs out of it fails.
bool matchSelectorFrom(const Selector& s, size_t compound, int32_t index, const std::vector<ElementView>& views, int& budget) {
    if (--budget < 0) return false;
    if (!matchCompound(s.compounds[compound], index, views, budget)) return false;
    if (compound == 0) return true;
    const auto& v = views[static_cast<size_t>(index)];
    switch (s.compounds[compound].combinator) {
    case '>': return v.parent >= 0 && matchSelectorFrom(s, compound - 1, v.parent, views, budget);
    case '+': return v.prev >= 0 && matchSelectorFrom(s, compound - 1, v.prev, views, budget);
    case '~':
        for (auto p = v.prev; p >= 0; p = views[static_cast<size_t>(p)].prev)
            if (matchSelectorFrom(s, compound - 1, p, views, budget)) return true;
        return false;
    default:
        for (auto p = v.parent; p >= 0; p = views[static_cast<size_t>(p)].parent)
            if (matchSelectorFrom(s, compound - 1, p, views, budget)) return true;
        return false;
    }
}
bool matchPseudo(const Pseudo& p, int32_t index, const std::vector<ElementView>& views, int& budget) {
    using K = Pseudo::Kind;
    const auto& v = views[static_cast<size_t>(index)];
    const auto sameTag = [&](int32_t other) { return views[static_cast<size_t>(other)].node->tag == v.node->tag; };
    switch (p.kind) {
    case K::firstChild: return v.prev < 0 && v.parent >= 0;
    case K::lastChild: return v.next < 0 && v.parent >= 0;
    case K::onlyChild: return v.prev < 0 && v.next < 0 && v.parent >= 0;
    case K::nthChild: return nthMatches(p.a, p.b, v.position);
    case K::nthLastChild: return nthMatches(p.a, p.b, static_cast<int64_t>(v.siblings) - v.position + 1);
    case K::firstOfType: return v.ofType == 1;
    case K::lastOfType:
    case K::onlyOfType:
    case K::nthLastOfType: {
        int64_t after = 0;
        int guard = 0;
        for (auto n = v.next; n >= 0 && ++guard < 5000; n = views[static_cast<size_t>(n)].next)
            if (sameTag(n)) ++after;
        if (p.kind == K::lastOfType) return after == 0;
        if (p.kind == K::onlyOfType) return after == 0 && v.ofType == 1;
        return nthMatches(p.a, p.b, after + 1);
    }
    case K::nthOfType: return nthMatches(p.a, p.b, v.ofType);
    case K::root: return index > 0 && v.parent == 0;
    case K::empty: return !v.hasContent;
    case K::checked: return v.node->attribute("checked") != nullptr;
    case K::disabled: return v.node->attribute("disabled") != nullptr;
    case K::enabled:
        return !v.node->attribute("disabled") &&
               (v.node->tag == "input" || v.node->tag == "button" || v.node->tag == "select" || v.node->tag == "textarea");
    case K::anyLink: return (v.node->tag == "a" || v.node->tag == "area") && v.node->attribute("href") != nullptr;
    case K::negation:
        for (const auto& s : p.list)
            if (!s.compounds.empty() && matchSelectorFrom(s, s.compounds.size() - 1, index, views, budget)) return false;
        return budget >= 0;
    case K::matchesAny:
        for (const auto& s : p.list)
            if (!s.compounds.empty() && matchSelectorFrom(s, s.compounds.size() - 1, index, views, budget)) return true;
        return false;
    case K::never: return false;
    }
    return false;
}
bool matchCompound(const Compound& c, int32_t index, const std::vector<ElementView>& views, int& budget) {
    const auto& node = *views[static_cast<size_t>(index)].node;
    if (!c.tag.empty() && c.tag != "*" && c.tag != node.tag) return false;
    if (!c.id.empty()) {
        const auto* id = node.attribute("id");
        if (!id || *id != c.id) return false;
    }
    for (const auto& cls : c.classes) if (!hasClass(node, cls)) return false;
    for (const auto& attr : c.attributes) if (!attributeMatches(node, attr)) return false;
    for (const auto& pseudo : c.pseudos) if (!matchPseudo(pseudo, index, views, budget)) return false;
    return true;
}

constexpr int kSelectorSteps = 4000;          // compound tests one selector may spend on one element
constexpr int kElementSteps = 100'000;        // ... and all the selectors of one sheet together
}  // namespace

bool matches(const Selector& selector, int32_t element, const std::vector<ElementView>& views) {
    if (selector.compounds.empty() || element < 0 || static_cast<size_t>(element) >= views.size()) return false;
    int budget = kSelectorSteps;
    return matchSelectorFrom(selector, selector.compounds.size() - 1, element, views, budget);
}

std::vector<ElementView> flatten(const Node& root, size_t limit) {
    struct Frame {
        const Node* node;
        size_t next;                 // index of the next child to visit
        int32_t view;                // this element's index in the table
        int32_t last{-1};            // last element child so far
        std::vector<std::pair<std::string_view, uint32_t>> tags;
    };
    std::vector<ElementView> views;
    views.reserve(std::min<size_t>(limit, 4096));
    views.push_back({&root});
    std::vector<Frame> stack;
    stack.push_back({&root, 0, 0});
    while (!stack.empty()) {
        auto& frame = stack.back();
        const Node& node = *frame.node;
        if (frame.next >= node.children.size()) {
            uint32_t count = 0;
            for (auto c = views[static_cast<size_t>(frame.view)].firstChild; c >= 0; c = views[static_cast<size_t>(c)].next) ++count;
            for (auto c = views[static_cast<size_t>(frame.view)].firstChild; c >= 0; c = views[static_cast<size_t>(c)].next)
                views[static_cast<size_t>(c)].siblings = count;
            stack.pop_back();
            continue;
        }
        const Node* child = node.children[frame.next++].get();
        if (!child) continue;
        if (child->isText()) {
            if (!views[static_cast<size_t>(frame.view)].hasContent &&
                child->text.find_first_not_of(L" \t\r\n\f") != std::wstring::npos)
                views[static_cast<size_t>(frame.view)].hasContent = true;
            continue;
        }
        if (views.size() >= limit) continue;
        const auto index = static_cast<int32_t>(views.size());
        ElementView view;
        view.node = child;
        view.parent = frame.view;
        view.prev = frame.last;
        auto& parentView = views[static_cast<size_t>(frame.view)];
        parentView.hasContent = true;
        if (frame.last >= 0) {
            views[static_cast<size_t>(frame.last)].next = index;
            view.position = views[static_cast<size_t>(frame.last)].position + 1;
        } else {
            parentView.firstChild = index;
        }
        view.ofType = 1;
        bool found = false;
        for (auto& [tag, count] : frame.tags)
            if (tag == child->tag) { view.ofType = ++count; found = true; break; }
        if (!found && frame.tags.size() < 64) frame.tags.emplace_back(child->tag, 1u);
        frame.last = index;
        views.push_back(view);
        if (stack.size() < 4096) stack.push_back({child, 0, index});
    }
    return views;
}

// ---------------------------------------------------------------------------------------------------- sheets
void Sheet::parse(std::wstring_view text, const Media& media, Origin origin) {
    if (text.size() > kMaxSheetChars) text = text.substr(0, kMaxSheetChars);
    const auto clean = stripComments(text);
    parseBlock(clean, media, origin, 0);
}

void Sheet::parseBlock(std::wstring_view text, const Media& media, Origin origin, int depth) {
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && (isSpace(text[i]) || text[i] == L';')) ++i;
        if (text.substr(i).starts_with(L"<!--")) { i += 4; continue; }
        if (text.substr(i).starts_with(L"-->")) { i += 3; continue; }
        if (i >= text.size()) break;
        if (text[i] == L'}') { ++i; continue; }
        const auto stop = scanTop(text, i, L"{;");
        const auto prelude = trim(text.substr(i, stop - i));
        if (stop >= text.size()) break;
        if (text[stop] == L';') { i = stop + 1; continue; }   // @import, @charset, a stray declaration
        const auto close = matchBrace(text, stop);
        const auto body = text.substr(stop + 1, close - stop - 1);
        i = std::min(close + 1, text.size());
        if (!prelude.empty() && prelude.front() == L'@') {
            const auto space = prelude.find_first_of(L" \t\r\n(");
            const auto name = lowerAscii(prelude.substr(1, space == prelude.npos ? prelude.npos : space - 1));
            const auto condition = space == prelude.npos ? std::wstring_view() : trim(prelude.substr(space));
            if (depth >= 6) continue;
            if (name == "media") {
                if (mediaMatches(condition, media)) parseBlock(body, media, origin, depth + 1);
            } else if (name == "supports") {
                if (lowerAscii(condition).find("not") == std::string::npos) parseBlock(body, media, origin, depth + 1);
            } else if (name == "layer") {
                parseBlock(body, media, origin, depth + 1);
            }
            continue;
        }
        addRule(prelude, body, origin);
        if (selectors_.size() >= kMaxSelectors) return;
    }
}

void Sheet::addRule(std::wstring_view selectorText, std::wstring_view body, Origin origin) {
    if (selectorText.empty()) return;
    auto declarations = parseDeclarations(body);
    if (declarations.empty()) return;
    std::vector<Selector> parsed;
    SelectorParser(selectorText, 0).list(parsed, 0);
    if (parsed.empty()) return;
    const auto ruleIndex = static_cast<uint32_t>(rules_.size());
    rules_.push_back({std::move(declarations)});
    for (auto& selector : parsed) {
        if (selectors_.size() >= kMaxSelectors) break;
        const auto& last = selector.compounds.back();
        const auto index = static_cast<uint32_t>(selectors_.size());
        if (!last.id.empty()) byId_[narrowAscii(last.id)].push_back(index);
        else if (!last.classes.empty()) byClass_[narrowAscii(last.classes.front())].push_back(index);
        else if (!last.tag.empty() && last.tag != "*") byTag_[last.tag].push_back(index);
        else any_.push_back(index);
        selectors_.push_back({std::move(selector), ruleIndex, order_++, origin});
    }
}

void Sheet::collect(int32_t element, const std::vector<ElementView>& views, std::vector<Match>& out, size_t limit) const {
    if (selectors_.empty() || element < 0) return;
    const Node& node = *views[static_cast<size_t>(element)].node;
    int allowance = kElementSteps;
    const auto consider = [&](const std::vector<uint32_t>& bucket) {
        for (const auto index : bucket) {
            if (allowance <= 0 || out.size() >= limit) return;
            const auto& entry = selectors_[index];
            int budget = std::min(allowance, kSelectorSteps);
            const int granted = budget;
            const bool hit = matchSelectorFrom(entry.selector, entry.selector.compounds.size() - 1, element, views, budget);
            allowance -= std::max(granted - std::max(budget, 0), 1);
            if (!hit) continue;
            const auto base = (uint64_t(entry.origin) << 56) | (uint64_t(entry.selector.specificity) << 24) | (entry.order & 0xffffff);
            for (const auto& d : rules_[entry.rule].declarations)
                out.push_back({&d, base | (d.important ? uint64_t(1) << 62 : 0)});
        }
    };
    if (const auto* id = node.attribute("id"); id && !byId_.empty())
        if (const auto it = byId_.find(narrowAscii(*id)); it != byId_.end()) consider(it->second);
    if (const auto* cls = node.attribute("class"); cls && !byClass_.empty()) {
        size_t i = 0;
        while (i < cls->size()) {
            while (i < cls->size() && isSpace((*cls)[i])) ++i;
            const size_t start = i;
            while (i < cls->size() && !isSpace((*cls)[i])) ++i;
            if (i > start)
                if (const auto it = byClass_.find(narrowAscii(std::wstring_view(*cls).substr(start, i - start))); it != byClass_.end())
                    consider(it->second);
        }
    }
    if (const auto it = byTag_.find(node.tag); it != byTag_.end()) consider(it->second);
    consider(any_);
}

// ---------------------------------------------------------------------------------------------------- var()
bool hasVar(std::wstring_view value) noexcept { return value.find(L"var(") != value.npos; }

namespace {
std::optional<std::wstring> substitute(std::wstring_view value, const VarMap& vars, int depth, int& steps) {
    if (depth > 8) return std::nullopt;
    std::wstring out;
    size_t i = 0;
    while (i < value.size()) {
        const auto at = value.find(L"var(", i);
        if (at == value.npos) { out.append(value.substr(i)); break; }
        if (at > 0 && isIdentChar(value[at - 1]) && value[at - 1] != L'-') { out.append(value.substr(i, at + 4 - i)); i = at + 4; continue; }
        if (++steps > 2048) return std::nullopt;   // nested references can multiply: bound the total work
        out.append(value.substr(i, at - i));
        const auto close = scanTop(value, at + 4, L")");
        if (close >= value.size()) return std::nullopt;
        const auto inner = value.substr(at + 4, close - at - 4);
        const auto comma = scanTop(inner, 0, L",");
        const auto name = narrowAscii(trim(inner.substr(0, comma)));
        std::optional<std::wstring> piece;
        if (const auto it = vars.find(name); it != vars.end()) piece = substitute(it->second, vars, depth + 1, steps);
        if (!piece && comma < inner.size()) piece = substitute(trim(inner.substr(comma + 1)), vars, depth + 1, steps);
        if (!piece) return std::nullopt;
        out.append(*piece);
        if (out.size() > 16384) return std::nullopt;
        i = close + 1;
    }
    return out;
}
}  // namespace

std::optional<std::wstring> substituteVars(std::wstring_view value, const VarMap& vars) {
    int steps = 0;
    return substitute(value, vars, 0, steps);
}
}
