#include "img_common.h"
#include <charconv>
#include <unordered_map>

// X11 bitmaps (XBM, both the X10 and X11 flavours) and pixmaps (XPM3, plus the line based XPM2).
namespace eve::img {
namespace {
constexpr bool blank(char c) noexcept { return c == ' ' || (c >= 9 && c <= 13); }
constexpr bool wordChar(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
constexpr char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

// Tokenizer for C source: comments are skipped; yields identifiers and numbers, single punctuation characters and
// (for XPM) the contents of string literals.
class Lexer {
    std::string_view s_;
    size_t i_{};
    bool skip() noexcept {
        for (;;) {
            while (i_ < s_.size() && blank(s_[i_])) ++i_;
            if (s_.compare(i_, 2, "/*") == 0) {
                const size_t end = s_.find("*/", i_ + 2);
                i_ = end == std::string_view::npos ? s_.size() : end + 2;
            } else if (s_.compare(i_, 2, "//") == 0) {
                const size_t end = s_.find('\n', i_);
                i_ = end == std::string_view::npos ? s_.size() : end;
            } else {
                return i_ < s_.size();
            }
        }
    }
public:
    explicit Lexer(std::string_view text) noexcept : s_(text) {}
    std::string_view next() noexcept {
        if (!skip()) return {};
        const size_t start = i_;
        if (wordChar(s_[i_])) {
            while (i_ < s_.size() && wordChar(s_[i_])) ++i_;
        } else {
            ++i_;
        }
        return s_.substr(start, i_ - start);
    }
    std::optional<std::string_view> string() noexcept {
        while (skip()) {
            if (s_[i_] != '"') {
                ++i_;
                continue;
            }
            const size_t start = ++i_;
            while (i_ < s_.size() && s_[i_] != '"') i_ += (s_[i_] == '\\' && i_ + 1 < s_.size()) ? 2 : 1;
            if (i_ >= s_.size()) return std::nullopt;
            const auto text = s_.substr(start, i_ - start);
            ++i_;
            return text;
        }
        return std::nullopt;
    }
};

std::optional<uint32_t> cNumber(std::string_view t) noexcept {
    int base = 10;
    if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) {
        t.remove_prefix(2);
        base = 16;
    } else if (t.size() > 1 && t[0] == '0') {
        t.remove_prefix(1);
        base = 8;
    }
    uint32_t v{};
    const auto [end, ec] = std::from_chars(t.data(), t.data() + t.size(), v, base);
    if (ec != std::errc{} || end != t.data() + t.size()) return std::nullopt;
    return v;
}

// ---- XBM ---------------------------------------------------------------------------------------------------------

Picture readXbm(Bytes data, bool decode) {
    Lexer lex(chars(data));
    std::optional<uint32_t> w, h;
    int hotX = -1, hotY = -1;
    bool words = false, opened = false;
    for (auto token = lex.next(); !token.empty(); token = lex.next()) {
        if (token == "{") {
            opened = true;
            break;
        }
        if (token == "#") {
            if (lex.next() != "define") continue;
            const auto name = lex.next();
            const auto value = cNumber(lex.next());
            if (!value) continue;
            if (name.ends_with("_width")) w = value;
            else if (name.ends_with("_height")) h = value;
            else if (name.ends_with("_x_hot")) hotX = static_cast<int>(std::min<uint32_t>(*value, INT32_MAX));
            else if (name.ends_with("_y_hot")) hotY = static_cast<int>(std::min<uint32_t>(*value, INT32_MAX));
        } else if (token == "short") {
            words = true;
        }
    }
    if (!w || !h || !opened) reject("Invalid image header");
    if (*w > 32768 || *h > 32768 || !validImage(*w, *h)) reject("Image dimensions are out of range");
    Picture p;
    p.w = *w;
    p.h = *h;
    p.channels = 1;
    p.format = words ? L"XBM (X10)" : L"XBM (X11)";
    if (hotX >= 0 && hotY >= 0) p.note(L"Hot spot position", std::format(L"{}, {}", hotX, hotY));
    if (!decode) return p;

    const size_t rowBytes = words ? size_t((p.w + 15) / 16) * 2 : (p.w + 7) / 8;
    std::vector<BYTE> bits;
    bits.reserve(rowBytes * p.h);
    for (auto token = lex.next(); !token.empty() && token != "}" && bits.size() < rowBytes * p.h; token = lex.next()) {
        if (token == ",") continue;
        const auto value = cNumber(token);
        if (!value) reject("Invalid image data");
        bits.push_back(static_cast<BYTE>(*value & 0xff));
        // X10 stores 16-bit words whose low byte holds the leftmost eight pixels.
        if (words && bits.size() < rowBytes * p.h) bits.push_back(static_cast<BYTE>((*value >> 8) & 0xff));
    }
    if (bits.size() < rowBytes * p.h) truncated();
    p.allocate();
    for (UINT y = 0; y < p.h; ++y) {
        for (UINT x = 0; x < p.w; ++x) {
            const bool set = (bits[y * rowBytes + (x >> 3)] >> (x & 7)) & 1;
            BYTE* px = &p.pixels[(size_t(y) * p.w + x) * 4];
            px[0] = px[1] = px[2] = set ? 0 : 255;
        }
    }
    return p;
}

// ---- XPM colours -------------------------------------------------------------------------------------------------

using Rgba = std::array<BYTE, 4>;

// X11 rgb.txt values (which differ from CSS for gray, green, maroon and purple) for the names icons actually use.
const std::unordered_map<std::string_view, uint32_t>& namedColors() {
    static const std::unordered_map<std::string_view, uint32_t> table{
        {"aliceblue", 0xF0F8FF}, {"antiquewhite", 0xFAEBD7}, {"aqua", 0x00FFFF}, {"aquamarine", 0x7FFFD4},
        {"azure", 0xF0FFFF}, {"beige", 0xF5F5DC}, {"bisque", 0xFFE4C4}, {"black", 0x000000},
        {"blanchedalmond", 0xFFEBCD}, {"blue", 0x0000FF}, {"blueviolet", 0x8A2BE2}, {"brown", 0xA52A2A},
        {"burlywood", 0xDEB887}, {"cadetblue", 0x5F9EA0}, {"chartreuse", 0x7FFF00}, {"chocolate", 0xD2691E},
        {"coral", 0xFF7F50}, {"cornflowerblue", 0x6495ED}, {"cornsilk", 0xFFF8DC}, {"crimson", 0xDC143C},
        {"cyan", 0x00FFFF}, {"darkblue", 0x00008B}, {"darkcyan", 0x008B8B}, {"darkgoldenrod", 0xB8860B},
        {"darkgray", 0xA9A9A9}, {"darkgreen", 0x006400}, {"darkkhaki", 0xBDB76B}, {"darkmagenta", 0x8B008B},
        {"darkolivegreen", 0x556B2F}, {"darkorange", 0xFF8C00}, {"darkorchid", 0x9932CC}, {"darkred", 0x8B0000},
        {"darksalmon", 0xE9967A}, {"darkseagreen", 0x8FBC8F}, {"darkslateblue", 0x483D8B},
        {"darkslategray", 0x2F4F4F}, {"darkturquoise", 0x00CED1}, {"darkviolet", 0x9400D3},
        {"deeppink", 0xFF1493}, {"deepskyblue", 0x00BFFF}, {"dimgray", 0x696969}, {"dodgerblue", 0x1E90FF},
        {"firebrick", 0xB22222}, {"floralwhite", 0xFFFAF0}, {"forestgreen", 0x228B22}, {"fuchsia", 0xFF00FF},
        {"gainsboro", 0xDCDCDC}, {"ghostwhite", 0xF8F8FF}, {"gold", 0xFFD700}, {"goldenrod", 0xDAA520},
        {"gray", 0xBEBEBE}, {"green", 0x00FF00}, {"greenyellow", 0xADFF2F}, {"honeydew", 0xF0FFF0},
        {"hotpink", 0xFF69B4}, {"indianred", 0xCD5C5C}, {"indigo", 0x4B0082}, {"ivory", 0xFFFFF0},
        {"khaki", 0xF0E68C}, {"lavender", 0xE6E6FA}, {"lavenderblush", 0xFFF0F5}, {"lawngreen", 0x7CFC00},
        {"lemonchiffon", 0xFFFACD}, {"lightblue", 0xADD8E6}, {"lightcoral", 0xF08080}, {"lightcyan", 0xE0FFFF},
        {"lightgoldenrod", 0xEEDD82}, {"lightgoldenrodyellow", 0xFAFAD2}, {"lightgray", 0xD3D3D3},
        {"lightgreen", 0x90EE90}, {"lightpink", 0xFFB6C1}, {"lightsalmon", 0xFFA07A}, {"lightseagreen", 0x20B2AA},
        {"lightskyblue", 0x87CEFA}, {"lightslateblue", 0x8470FF}, {"lightslategray", 0x778899},
        {"lightsteelblue", 0xB0C4DE}, {"lightyellow", 0xFFFFE0}, {"lime", 0x00FF00}, {"limegreen", 0x32CD32},
        {"linen", 0xFAF0E6}, {"magenta", 0xFF00FF}, {"maroon", 0xB03060}, {"mediumaquamarine", 0x66CDAA},
        {"mediumblue", 0x0000CD}, {"mediumorchid", 0xBA55D3}, {"mediumpurple", 0x9370DB},
        {"mediumseagreen", 0x3CB371}, {"mediumslateblue", 0x7B68EE}, {"mediumspringgreen", 0x00FA9A},
        {"mediumturquoise", 0x48D1CC}, {"mediumvioletred", 0xC71585}, {"midnightblue", 0x191970},
        {"mintcream", 0xF5FFFA}, {"mistyrose", 0xFFE4E1}, {"moccasin", 0xFFE4B5}, {"navajowhite", 0xFFDEAD},
        {"navy", 0x000080}, {"navyblue", 0x000080}, {"oldlace", 0xFDF5E6}, {"olive", 0x808000},
        {"olivedrab", 0x6B8E23}, {"orange", 0xFFA500}, {"orangered", 0xFF4500}, {"orchid", 0xDA70D6},
        {"palegoldenrod", 0xEEE8AA}, {"palegreen", 0x98FB98}, {"paleturquoise", 0xAFEEEE},
        {"palevioletred", 0xDB7093}, {"papayawhip", 0xFFEFD5}, {"peachpuff", 0xFFDAB9}, {"peru", 0xCD853F},
        {"pink", 0xFFC0CB}, {"plum", 0xDDA0DD}, {"powderblue", 0xB0E0E6}, {"purple", 0xA020F0},
        {"rebeccapurple", 0x663399}, {"red", 0xFF0000}, {"rosybrown", 0xBC8F8F}, {"royalblue", 0x4169E1},
        {"saddlebrown", 0x8B4513}, {"salmon", 0xFA8072}, {"sandybrown", 0xF4A460}, {"seagreen", 0x2E8B57},
        {"seashell", 0xFFF5EE}, {"sienna", 0xA0522D}, {"silver", 0xC0C0C0}, {"skyblue", 0x87CEEB},
        {"slateblue", 0x6A5ACD}, {"slategray", 0x708090}, {"snow", 0xFFFAFA}, {"springgreen", 0x00FF7F},
        {"steelblue", 0x4682B4}, {"tan", 0xD2B48C}, {"teal", 0x008080}, {"thistle", 0xD8BFD8},
        {"tomato", 0xFF6347}, {"turquoise", 0x40E0D0}, {"violet", 0xEE82EE}, {"violetred", 0xD02090},
        {"wheat", 0xF5DEB3}, {"white", 0xFFFFFF}, {"whitesmoke", 0xF5F5F5}, {"yellow", 0xFFFF00},
        {"yellowgreen", 0x9ACD32}};
    return table;
}

// One to four hex digits per channel scale to eight bits the way XParseColor does.
std::optional<BYTE> hexChannel(std::string_view digits) noexcept {
    if (digits.empty() || digits.size() > 4) return std::nullopt;
    uint32_t v{};
    const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), v, 16);
    if (ec != std::errc{} || end != digits.data() + digits.size()) return std::nullopt;
    switch (digits.size()) {
        case 1: return static_cast<BYTE>(v * 17);
        case 2: return static_cast<BYTE>(v);
        case 3: return static_cast<BYTE>(v >> 4);
        default: return static_cast<BYTE>(v >> 8);
    }
}

Rgba resolveColor(std::string_view text) {
    while (!text.empty() && blank(text.front())) text.remove_prefix(1);
    while (!text.empty() && blank(text.back())) text.remove_suffix(1);
    std::string name;
    for (const char c : text)
        if (!blank(c) && c != '_') name.push_back(lower(c));
    if (name == "none" || name == "background") return {0, 0, 0, 0};
    if (name.starts_with('#')) {
        const std::string_view hex = std::string_view(name).substr(1);
        if (hex.size() % 3 == 0) {
            const size_t n = hex.size() / 3;
            const auto r = hexChannel(hex.substr(0, n)), g = hexChannel(hex.substr(n, n)), b = hexChannel(hex.substr(2 * n));
            if (r && g && b) return {*r, *g, *b, 255};
        }
    } else if (name.starts_with("rgb:")) {
        std::array<std::optional<BYTE>, 3> channel;
        std::string_view rest = std::string_view(name).substr(4);
        for (auto& c : channel) {
            const size_t slash = rest.find('/');
            c = hexChannel(rest.substr(0, slash));
            rest = slash == std::string_view::npos ? std::string_view{} : rest.substr(slash + 1);
        }
        if (channel[0] && channel[1] && channel[2]) return {*channel[0], *channel[1], *channel[2], 255};
    } else {
        // X11 spells it both ways and numbers the grays: gray0 .. gray100.
        if (const size_t pos = name.find("grey"); pos != std::string::npos) name.replace(pos, 4, "gray");
        if (name.size() > 4 && name.starts_with("gray")) {
            uint32_t level{};
            const auto [end, ec] = std::from_chars(name.data() + 4, name.data() + name.size(), level);
            if (ec == std::errc{} && end == name.data() + name.size() && level <= 100) {
                const auto v = static_cast<BYTE>((level * 255 + 50) / 100);
                return {v, v, v, 255};
            }
        }
        if (const auto it = namedColors().find(name); it != namedColors().end()) {
            const uint32_t rgb = it->second;
            return {static_cast<BYTE>(rgb >> 16), static_cast<BYTE>(rgb >> 8), static_cast<BYTE>(rgb), 255};
        }
    }
    return {128, 128, 128, 255};
}

// Pixel code to palette index: a direct table for the common one and two character codes.
class Codes {
    size_t width_;
    std::vector<uint32_t> direct_;
    std::unordered_map<uint64_t, uint32_t> map_;
public:
    explicit Codes(size_t width) : width_(width) {
        if (width <= 2) direct_.assign(size_t(1) << (8 * width), 0);
    }
    void set(uint64_t key, uint32_t index) {
        if (width_ <= 2) direct_[key] = index;
        else map_[key] = index;
    }
    [[nodiscard]] uint32_t find(uint64_t key) const {
        if (width_ <= 2) return direct_[key];
        const auto it = map_.find(key);
        return it == map_.end() ? 0 : it->second;
    }
};

std::vector<std::string_view> words(std::string_view text) {
    std::vector<std::string_view> out;
    for (size_t i = 0; i < text.size();) {
        while (i < text.size() && blank(text[i])) ++i;
        const size_t start = i;
        while (i < text.size() && !blank(text[i])) ++i;
        if (i > start) out.push_back(text.substr(start, i - start));
    }
    return out;
}

bool colorKey(std::string_view w) noexcept { return w == "c" || w == "m" || w == "g" || w == "g4" || w == "s"; }

// "<code> c #RRGGBB m white ...": the colour key wins over gray over monochrome over the symbolic name.
Rgba colorEntry(std::string_view line, size_t width) {
    if (line.size() < width) reject("Invalid image data");
    const auto parts = words(line.substr(width));
    std::array<std::string, 5> value;   // c, g4, g, m, s
    for (size_t i = 0; i < parts.size();) {
        if (!colorKey(parts[i])) {
            ++i;
            continue;
        }
        const std::string_view key = parts[i++];
        std::string text;
        while (i < parts.size() && !colorKey(parts[i])) text += (text.empty() ? "" : " ") + std::string(parts[i++]);
        const size_t slot = key == "c" ? 0 : key == "g4" ? 1 : key == "g" ? 2 : key == "m" ? 3 : 4;
        if (value[slot].empty()) value[slot] = text;
    }
    for (const auto& v : value)
        if (!v.empty()) return resolveColor(v);
    return {128, 128, 128, 255};
}

struct PixmapHeader {
    UINT w{}, h{}, colors{}, width{};   // `width` = characters per pixel
    int hotX{-1}, hotY{-1};
};

PixmapHeader parseValues(std::string_view line) {
    const auto parts = words(line);
    if (parts.size() < 4) reject("Invalid image header");
    std::array<uint32_t, 4> v{};
    for (size_t i = 0; i < 4; ++i) {
        const auto n = cNumber(parts[i]);
        if (!n) reject("Invalid image header");
        v[i] = *n;
    }
    PixmapHeader hd;
    if (v[0] > 32768 || v[1] > 32768 || !validImage(v[0], v[1])) reject("Image dimensions are out of range");
    if (!v[2] || v[2] > 262144 || !v[3] || v[3] > 8) reject("Unsupported image variant");
    hd.w = v[0];
    hd.h = v[1];
    hd.colors = v[2];
    hd.width = v[3];
    if (parts.size() >= 6) {
        const auto x = cNumber(parts[4]), y = cNumber(parts[5]);
        if (x && y && *x < INT32_MAX && *y < INT32_MAX) {
            hd.hotX = static_cast<int>(*x);
            hd.hotY = static_cast<int>(*y);
        }
    }
    return hd;
}

bool startsXpm2(std::string_view text) noexcept {
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    while (!text.empty() && blank(text.front())) text.remove_prefix(1);
    return text.starts_with("! XPM2");
}

// The string literals of an XPM3 file (values, colours, pixel rows) or the lines of an XPM2 one, in file order.
std::vector<std::string_view> pixmapLines(std::string_view text, bool xpm2, PixmapHeader& hd) {
    std::vector<std::string_view> lines;
    size_t needed = 0;
    auto add = [&](std::string_view line) {
        lines.push_back(line);
        if (lines.size() == 1) {
            hd = parseValues(line);
            needed = 1 + size_t(hd.colors) + hd.h;
        }
    };
    if (xpm2) {
        size_t i = text.find("XPM2") + 4;
        while (i < text.size() && (!needed || lines.size() < needed)) {
            const size_t end = std::min(text.find('\n', i), text.size());
            std::string_view line = text.substr(i, end - i);
            i = end + 1;
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (line.empty() || (line.front() == '!' && lines.empty())) continue;
            add(line);
        }
    } else {
        Lexer lex(text);
        while (!needed || lines.size() < needed) {
            const auto line = lex.string();
            if (!line) break;
            add(*line);
        }
    }
    if (lines.empty()) reject("Invalid image header");
    return lines;
}

Picture readXpm(Bytes data, bool decode) {
    const std::string_view text = chars(data);
    const bool xpm2 = startsXpm2(text);
    PixmapHeader hd;
    const auto lines = pixmapLines(text, xpm2, hd);
    Picture p;
    p.w = hd.w;
    p.h = hd.h;
    p.channels = 3;
    p.format = xpm2 ? L"XPM2" : L"XPM3";
    p.note(L"Palette entries", std::to_wstring(hd.colors));
    if (hd.hotX >= 0) p.note(L"Hot spot position", std::format(L"{}, {}", hd.hotX, hd.hotY));
    if (lines.size() < 1 + size_t(hd.colors)) truncated();

    std::vector<Rgba> palette;
    palette.reserve(hd.colors);
    Codes codes(hd.width);
    for (UINT i = 0; i < hd.colors; ++i) {
        const std::string_view line = lines[1 + i];
        palette.push_back(colorEntry(line, hd.width));
        uint64_t key = 0;
        for (UINT k = 0; k < hd.width; ++k) key = key << 8 | static_cast<unsigned char>(line[k]);
        codes.set(key, i + 1);
        if (palette.back()[3] != 255) p.channels = 4;
    }
    if (!decode) return p;
    if (lines.size() < 1 + size_t(hd.colors) + hd.h) truncated();

    p.allocate(0);
    for (UINT y = 0; y < hd.h; ++y) {
        const std::string_view row = lines[1 + hd.colors + y];
        if (row.size() < size_t(hd.w) * hd.width) reject("Invalid image data");
        BYTE* out = &p.pixels[size_t(y) * hd.w * 4];
        for (UINT x = 0; x < hd.w; ++x, out += 4) {
            uint64_t key = 0;
            for (UINT k = 0; k < hd.width; ++k) key = key << 8 | static_cast<unsigned char>(row[size_t(x) * hd.width + k]);
            const uint32_t index = codes.find(key);
            if (!index) reject("Invalid image data");
            std::ranges::copy(palette[index - 1], out);
        }
    }
    return p;
}
}

Result<Picture> decodeXbm(Bytes data, bool decode) {
    return guarded([&]() -> Result<Picture> { return readXbm(data, decode); });
}

Result<Picture> decodeXpm(Bytes data, bool decode) {
    return guarded([&]() -> Result<Picture> { return readXpm(data, decode); });
}
}
