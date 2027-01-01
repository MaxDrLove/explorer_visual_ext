#include "tool_scene.h"
#if ENABLE_EXTRA_3D
#include "archive_tree.h"
#include "tool_curve.h"
#include "tools.h"
#include <array>
#include <deque>
#include <unordered_map>

// DXF reader: plan view of the model space (ASCII and binary group codes), bounded in bytes, time and instances.
namespace eve::tool {
namespace {
constexpr double pi = 3.14159265358979323846;
constexpr size_t chunkBytes = MiB, maxLine = 64 * 1024;
constexpr size_t maxStoredPoints = 2'000'000, maxStoredItems = 1'000'000, maxInserts = 300'000, maxBlocks = 200'000,
                 maxLayers = 100'000, maxInstances = 400'000, maxText = 4096;
constexpr int maxDepth = 16;
constexpr uint32_t none = ~0u;

// AutoCAD Color Index: entry 7 is "white or black, whichever contrasts" and is mapped to the theme's ink.
constexpr uint32_t aciTable[256] = {
    0x000000, 0xff0000, 0xffff00, 0x00ff00, 0x00ffff, 0x0000ff, 0xff00ff, 0xffffff,
    0x808080, 0xc0c0c0, 0xff0000, 0xff7f7f, 0xa50000, 0xa55252, 0x7f0000, 0x7f3f3f,
    0x4c0000, 0x4c2626, 0x260000, 0x261313, 0xff3f00, 0xff9f7f, 0xa52900, 0xa56752,
    0x7f1f00, 0x7f4f3f, 0x4c1300, 0x4c2f26, 0x260900, 0x261713, 0xff7f00, 0xffbf7f,
    0xa55200, 0xa57c52, 0x7f3f00, 0x7f5f3f, 0x4c2600, 0x4c3926, 0x261300, 0x261c13,
    0xffbf00, 0xffdf7f, 0xa57c00, 0xa59152, 0x7f5f00, 0x7f6f3f, 0x4c3900, 0x4c4226,
    0x261c00, 0x262113, 0xffff00, 0xffff7f, 0xa5a500, 0xa5a552, 0x7f7f00, 0x7f7f3f,
    0x4c4c00, 0x4c4c26, 0x262600, 0x262613, 0xbfff00, 0xdfff7f, 0x7ca500, 0x91a552,
    0x5f7f00, 0x6f7f3f, 0x394c00, 0x424c26, 0x1c2600, 0x212613, 0x7fff00, 0xbfff7f,
    0x52a500, 0x7ca552, 0x3f7f00, 0x5f7f3f, 0x264c00, 0x394c26, 0x132600, 0x1c2613,
    0x3fff00, 0x9fff7f, 0x29a500, 0x67a552, 0x1f7f00, 0x4f7f3f, 0x134c00, 0x2f4c26,
    0x092600, 0x172613, 0x00ff00, 0x7fff7f, 0x00a500, 0x52a552, 0x007f00, 0x3f7f3f,
    0x004c00, 0x264c26, 0x002600, 0x132613, 0x00ff3f, 0x7fff9f, 0x00a529, 0x52a567,
    0x007f1f, 0x3f7f4f, 0x004c13, 0x264c2f, 0x002609, 0x135817, 0x00ff7f, 0x7fffbf,
    0x00a552, 0x52a57c, 0x007f3f, 0x3f7f5f, 0x004c26, 0x264c39, 0x002613, 0x13581c,
    0x00ffbf, 0x7fffdf, 0x00a57c, 0x52a591, 0x007f5f, 0x3f7f6f, 0x004c39, 0x264c42,
    0x00261c, 0x135858, 0x00ffff, 0x7fffff, 0x00a5a5, 0x52a5a5, 0x007f7f, 0x3f7f7f,
    0x004c4c, 0x264c4c, 0x002626, 0x135858, 0x00bfff, 0x7fdfff, 0x007ca5, 0x5291a5,
    0x005f7f, 0x3f6f7f, 0x00394c, 0x26427e, 0x001c26, 0x135858, 0x007fff, 0x7fbfff,
    0x0052a5, 0x527ca5, 0x003f7f, 0x3f5f7f, 0x00264c, 0x26397e, 0x001326, 0x131c58,
    0x003fff, 0x7f9fff, 0x0029a5, 0x5267a5, 0x001f7f, 0x3f4f7f, 0x00134c, 0x262f7e,
    0x000926, 0x131758, 0x0000ff, 0x7f7fff, 0x0000a5, 0x5252a5, 0x00007f, 0x3f3f7f,
    0x00004c, 0x26267e, 0x000026, 0x131358, 0x3f00ff, 0x9f7fff, 0x2900a5, 0x6752a5,
    0x1f007f, 0x4f3f7f, 0x13004c, 0x2f267e, 0x090026, 0x171358, 0x7f00ff, 0xbf7fff,
    0x5200a5, 0x7c52a5, 0x3f007f, 0x5f3f7f, 0x26004c, 0x39267e, 0x130026, 0x1c1358,
    0xbf00ff, 0xdf7fff, 0x7c00a5, 0x9152a5, 0x5f007f, 0x6f3f7f, 0x39004c, 0x42264c,
    0x1c0026, 0x581358, 0xff00ff, 0xff7fff, 0xa500a5, 0xa552a5, 0x7f007f, 0x7f3f7f,
    0x4c004c, 0x4c264c, 0x260026, 0x581358, 0xff00bf, 0xff7fdf, 0xa5007c, 0xa55291,
    0x7f005f, 0x7f3f6f, 0x4c0039, 0x4c2642, 0x26001c, 0x581358, 0xff007f, 0xff7fbf,
    0xa50052, 0xa5527c, 0x7f003f, 0x7f3f5f, 0x4c0026, 0x4c2639, 0x260013, 0x58131c,
    0xff003f, 0xff7f9f, 0xa50029, 0xa55267, 0x7f001f, 0x7f3f4f, 0x4c0013, 0x4c262f,
    0x260009, 0x581317, 0x333333, 0x505050, 0x696969, 0x828282, 0xbebebe, 0xffffff,
};

[[nodiscard]] uint32_t aciColor(int index) noexcept {
    if (index < 1 || index > 255 || index == 7) return foreground;
    return aciTable[index];
}

struct Version {
    Text code, name;
};
constexpr Version versions[] = {{"AC1006", "AutoCAD R10"},   {"AC1009", "AutoCAD R12"},   {"AC1012", "AutoCAD R13"},
                                {"AC1014", "AutoCAD R14"},   {"AC1015", "AutoCAD 2000"},  {"AC1018", "AutoCAD 2004"},
                                {"AC1021", "AutoCAD 2007"},  {"AC1024", "AutoCAD 2010"},  {"AC1027", "AutoCAD 2013"},
                                {"AC1032", "AutoCAD 2018"}};
constexpr std::wstring_view unitNames[] = {L"",    L"in",  L"ft",  L"mi",  L"mm",   L"cm",  L"m",
                                           L"km",  L"\u00b5in", L"mil", L"yd",  L"\u00c5", L"nm",  L"\u00b5m",
                                           L"dm",  L"dam", L"hm",  L"Gm",  L"AU",   L"ly",  L"pc"};

// ---- Transforms ----
struct Xf {
    double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    Vec t{};
    [[nodiscard]] Vec operator()(const Vec& p) const noexcept {
        return {m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z + t.x, m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z + t.y,
                m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z + t.z};
    }
    [[nodiscard]] Vec linear(const Vec& p) const noexcept {
        return {m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z, m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z,
                m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z};
    }
};
// a after b
[[nodiscard]] Xf compose(const Xf& a, const Xf& b) noexcept {
    Xf r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
    r.t = a(b.t);
    return r;
}

// The arbitrary axis algorithm: the object coordinate system (OCS) of an entity with the given extrusion direction.
struct Axes {
    Vec x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1};
    bool plain = true;
    [[nodiscard]] Vec operator()(const Vec& p) const noexcept { return plain ? p : x * p.x + y * p.y + z * p.z; }
};
[[nodiscard]] Axes axesOf(Vec n) noexcept {
    const double len = length(n);
    if (!(len > 1e-12) || !std::isfinite(len)) return {};
    n = n * (1 / len);
    if (std::abs(n.x) < 1e-12 && std::abs(n.y) < 1e-12 && n.z > 0) return {};
    Axes a;
    a.plain = false;
    a.z = n;
    const Vec seed = std::abs(n.x) < 1.0 / 64 && std::abs(n.y) < 1.0 / 64 ? Vec{0, 1, 0} : Vec{0, 0, 1};
    a.x = cross(seed, n);
    a.x = a.x * (1 / length(a.x));
    a.y = cross(n, a.x);
    return a;
}

// ---- Group code reader (ASCII and binary) ----
enum class Type { text, real, i16, i32, i64, flag, chunk };
[[nodiscard]] Type typeOf(int code) noexcept {
    if (code < 10 || (code >= 100 && code <= 105)) return Type::text;
    if (code < 60) return Type::real;
    if (code < 80) return Type::i16;
    if (code >= 90 && code < 100) return Type::i32;
    if (code >= 110 && code < 150) return Type::real;
    if (code >= 160 && code < 170) return Type::i64;
    if (code >= 170 && code < 180) return Type::i16;
    if (code >= 210 && code < 240) return Type::real;
    if (code >= 270 && code < 290) return Type::i16;
    if (code >= 290 && code < 300) return Type::flag;
    if (code >= 310 && code < 320) return Type::chunk;
    if ((code >= 300 && code < 370) || (code >= 390 && code < 400) || (code >= 410 && code < 420) ||
        (code >= 430 && code < 440) || (code >= 470 && code < 482) || (code >= 999 && code <= 1003) || code == 1005)
        return Type::text;
    if (code >= 370 && code < 390) return Type::i16;
    if (code >= 400 && code < 410) return Type::i16;
    if ((code >= 420 && code < 430) || (code >= 440 && code < 460) || code == 1071) return Type::i32;
    if (code >= 460 && code < 470) return Type::real;
    if (code == 1004) return Type::chunk;
    if (code >= 1010 && code < 1060) return Type::real;
    if (code >= 1060 && code < 1071) return Type::i16;
    return Type::text;
}

class Groups {
public:
    explicit Groups(Reader& reader) : reader_(reader) {}
    // One code/value pair; the value stays valid until the next call. False at the end of the data.
    bool next(int& code, Text& value) {
        if (!started_) start();
        return binary_ ? binaryGroup(code, value) : textGroup(code, value);
    }
    // The byte budget, not the end of the file, stopped the reading.
    [[nodiscard]] bool cut() const noexcept { return cut_; }
    [[nodiscard]] bool binary() const noexcept { return binary_; }

private:
    bool fill() {
        if (eof_) return false;
        buf_.erase(0, pos_);
        pos_ = 0;
        const auto chunk = reader_.read(offset_, chunkBytes);
        if (chunk.empty()) {
            eof_ = true;
            cut_ = offset_ < reader_.size();
            return false;
        }
        offset_ += chunk.size();
        buf_.append(reinterpret_cast<const char*>(chunk.data()), chunk.size());
        return true;
    }
    bool need(size_t n) {
        while (buf_.size() - pos_ < n)
            if (!fill()) return false;
        return true;
    }
    [[nodiscard]] unsigned byte(size_t at) const noexcept { return static_cast<unsigned char>(buf_[at]); }

    void start() {
        started_ = true;
        (void)need(32);
        constexpr Text sentinel = "AutoCAD Binary DXF";
        if (Text(buf_).substr(pos_).starts_with(sentinel)) {
            binary_ = true;
            pos_ += std::min<size_t>(22, buf_.size() - pos_);
            (void)need(2);
            wide_ = buf_.size() - pos_ >= 2 && buf_[pos_ + 1] == 0;
        } else if (Text(buf_).starts_with("\xEF\xBB\xBF")) {
            pos_ = 3;
        }
    }

    bool line(Text& out) {
        for (;;) {
            const auto end = buf_.find('\n', pos_);
            if (end != std::string::npos) {
                out = Text(buf_).substr(pos_, end - pos_);
                pos_ = end + 1;
                break;
            }
            if (buf_.size() - pos_ < maxLine && fill()) continue;
            const auto n = std::min(buf_.size() - pos_, maxLine);
            if (!n) return false;
            out = Text(buf_).substr(pos_, n);
            pos_ += n;
            break;
        }
        if (!out.empty() && out.back() == '\r') out.remove_suffix(1);
        return true;
    }
    bool textGroup(int& code, Text& value) {
        Text text;
        for (int attempts = 0;; ++attempts) {
            if (!line(text)) return false;
            text = trim(text);
            int parsed{};
            const auto [end, rc] = std::from_chars(text.data(), text.data() + text.size(), parsed);
            if (rc == std::errc{} && end == text.data() + text.size()) {
                code = parsed;
                break;
            }
            if (attempts == 63) return false;   // not a DXF file, or hopelessly misaligned
        }
        if (!line(value)) return false;
        value = trim(value);
        return true;
    }

    bool binaryGroup(int& code, Text& value) {
        if (!need(wide_ ? 2 : 1)) return false;
        unsigned c = byte(pos_++);
        if (wide_) {
            c |= byte(pos_++) << 8;
        } else if (c == 255) {
            if (!need(2)) return false;
            c = byte(pos_) | byte(pos_ + 1) << 8;
            pos_ += 2;
        }
        code = static_cast<int>(c);
        char scratch[32];
        auto number = [&](auto v) {
            const auto [end, rc] = std::to_chars(scratch, scratch + sizeof scratch, v);
            text_.assign(scratch, rc == std::errc{} ? end : scratch);
            value = text_;
            return true;
        };
        switch (typeOf(code)) {
        case Type::text:
            for (;;) {
                const auto nul = buf_.find('\0', pos_);
                if (nul != std::string::npos) {
                    value = Text(buf_).substr(pos_, nul - pos_);
                    pos_ = nul + 1;
                    return true;
                }
                if (buf_.size() - pos_ < maxLine && fill()) continue;
                const auto n = std::min(buf_.size() - pos_, maxLine);
                if (!n) return false;
                value = Text(buf_).substr(pos_, n);
                pos_ += n;
                return true;
            }
        case Type::real: {
            if (!need(8)) return false;
            double v{};
            std::memcpy(&v, buf_.data() + pos_, 8);
            pos_ += 8;
            return std::isfinite(v) ? number(v) : number(0.0);
        }
        case Type::i16: {
            if (!need(2)) return false;
            int16_t v{};
            std::memcpy(&v, buf_.data() + pos_, 2);
            pos_ += 2;
            return number(static_cast<int>(v));
        }
        case Type::i32: {
            if (!need(4)) return false;
            int32_t v{};
            std::memcpy(&v, buf_.data() + pos_, 4);
            pos_ += 4;
            return number(v);
        }
        case Type::i64: {
            if (!need(8)) return false;
            int64_t v{};
            std::memcpy(&v, buf_.data() + pos_, 8);
            pos_ += 8;
            return number(v);
        }
        case Type::flag:
            if (!need(1)) return false;
            return number(static_cast<int>(byte(pos_++)));
        case Type::chunk: {
            if (!need(1)) return false;
            const size_t n = byte(pos_++);
            if (!need(n)) return false;
            pos_ += n;
            value = {};
            return true;
        }
        }
        return false;
    }

    Reader& reader_;
    uint64_t offset_ = 0;
    std::string buf_, text_;
    size_t pos_ = 0;
    bool started_ = false, binary_ = false, wide_ = true, eof_ = false, cut_ = false;
};

// ---- Entities ----
enum class Kind : uint8_t {
    other, section, endsec, eof, endtab, layer, block, endblk, line, point, circle, arc, ellipse, lwpolyline, polyline,
    vertex, seqend, spline, face3d, solid, text, mtext, insert, dimension, leader, count
};
struct KindName {
    Text name;
    Kind kind;
};
constexpr KindName kindNames[] = {
    {"LINE", Kind::line},       {"LWPOLYLINE", Kind::lwpolyline}, {"INSERT", Kind::insert}, {"VERTEX", Kind::vertex},
    {"CIRCLE", Kind::circle},   {"ARC", Kind::arc},             {"POLYLINE", Kind::polyline}, {"TEXT", Kind::text},
    {"MTEXT", Kind::mtext},     {"SPLINE", Kind::spline},       {"POINT", Kind::point},       {"ELLIPSE", Kind::ellipse},
    {"3DFACE", Kind::face3d},   {"SOLID", Kind::solid},         {"TRACE", Kind::solid},       {"DIMENSION", Kind::dimension},
    {"LEADER", Kind::leader},   {"SEQEND", Kind::seqend},       {"LAYER", Kind::layer},       {"BLOCK", Kind::block},
    {"ENDBLK", Kind::endblk},   {"SECTION", Kind::section},     {"ENDSEC", Kind::endsec},     {"EOF", Kind::eof},
    {"ENDTAB", Kind::endtab}};
[[nodiscard]] Kind kindOf(Text name) noexcept {
    for (const auto& item : kindNames)
        if (iequals(item.name, name)) return item.kind;
    return Kind::other;
}
[[nodiscard]] Text nameOf(Kind kind) noexcept {
    for (const auto& item : kindNames)
        if (item.kind == kind) return item.name;
    return {};
}

struct Paint {
    uint32_t layer = 0;
    int aci = 256;          // 0 = by block, 256 = by layer
    int64_t rgb = -1;       // true colour
};
struct Entity {
    Kind kind = Kind::other;
    std::string type, layer, name, text;
    int aci = 256;
    int64_t rgb = -1;
    bool paper = false;
    double x[4]{}, y[4]{}, z[4]{};
    bool has11 = false;
    double d[20]{};         // codes 40..59
    bool hasD[20]{};
    int n[10]{};            // codes 70..79
    Vec normal{0, 0, 1};
    double elevation = 0;
    std::vector<Vec> verts, fit;
    std::vector<double> bulges, knots, weights;

    void clear() {
        kind = Kind::other;
        type.clear();
        layer.clear();
        name.clear();
        text.clear();
        aci = 256;
        rgb = -1;
        paper = has11 = false;
        std::ranges::fill(x, 0.);
        std::ranges::fill(y, 0.);
        std::ranges::fill(z, 0.);
        std::ranges::fill(d, 0.);
        std::ranges::fill(hasD, false);
        std::ranges::fill(n, 0);
        normal = {0, 0, 1};
        elevation = 0;
        verts.clear();
        fit.clear();
        bulges.clear();
        knots.clear();
        weights.clear();
    }
    [[nodiscard]] double value(int code, double fallback) const noexcept {
        const int i = code - 40;
        return i >= 0 && i < 20 && hasD[i] ? d[i] : fallback;
    }
};

struct Layer {
    std::string name;
    int aci = 7;
    int64_t rgb = -1;
    bool visible = true, zero = false;
};
struct Insert {
    uint32_t block = none;
    Vec at{}, scale{1, 1, 1}, normal{0, 0, 1};
    double angle = 0, dx = 0, dy = 0;
    int columns = 1, rows = 1;
    Paint paint;
};
struct Item {
    uint32_t first = 0, count = 0;
    Paint paint;
    uint32_t insert = none;
};
struct Block {
    std::string name;
    bool defined = false;
    Vec base{};
    std::vector<Vec> points;
    std::vector<Item> items;
    std::vector<Insert> inserts;
};
struct Ctx {
    Xf xf;
    uint32_t color = foreground, layer = 0;
    int depth = 0;
};
enum class Section { none, header, tables, blocks, entities, other };
enum class Var { none, version, units, min, max, codePage };

[[nodiscard]] std::string keyOf(Text name) {
    auto key = lowered(name);
    return key;
}
[[nodiscard]] double number(Text v) noexcept { return parseNumber(v).value_or(0.0); }
[[nodiscard]] int integer(Text v) noexcept {
    const double value = number(v);
    return value > -2e9 && value < 2e9 ? static_cast<int>(value) : 0;
}

// Approximate size of a string in text heights: characters and lines, ignoring MTEXT formatting.
void measure(Text s, bool mtext, size_t& longest, size_t& lines) {
    size_t current = 0;
    longest = 0;
    lines = 1;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (mtext && c == '\\' && i + 1 < s.size()) {
            const char k = s[i + 1];
            if (k == 'P' || k == 'p') {
                longest = std::max(longest, current);
                current = 0;
                ++lines;
            } else if (k == '\\' || k == '{' || k == '}') {
                ++current;
            } else if (k == 'U' && i + 2 < s.size() && s[i + 2] == '+') {
                ++current;
                i += 4;
            } else {
                const auto semi = s.find(';', i);
                if (semi != Text::npos && semi - i < 40) i = semi - 1;
            }
            ++i;
        } else if (mtext && (c == '{' || c == '}')) {
            continue;
        } else if (!mtext && c == '%' && i + 2 < s.size() && s[i + 1] == '%') {
            ++current;
            i += 2;
        } else {
            ++current;
        }
    }
    longest = std::max(longest, current);
}

// Smooth curve through fit points (uniform Catmull-Rom) for splines that carry no usable knot vector.
void interpolate(std::span<const Vec> in, std::vector<Vec>& out) {
    const size_t n = in.size();
    const int steps = n > 2000 ? 1 : n > 400 ? 3 : 8;
    out.push_back(in[0]);
    for (size_t i = 0; i + 1 < n; ++i) {
        const Vec &p0 = in[i ? i - 1 : 0], &p1 = in[i], &p2 = in[i + 1], &p3 = in[i + 2 < n ? i + 2 : n - 1];
        for (int s = 1; s <= steps; ++s) {
            const double t = static_cast<double>(s) / steps, t2 = t * t, t3 = t2 * t;
            auto f = [&](double a, double b, double c, double d) {
                return 0.5 * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - d) * t2 + (3 * b - a - 3 * c + d) * t3);
            };
            out.push_back({f(p0.x, p1.x, p2.x, p3.x), f(p0.y, p1.y, p2.y, p3.y), f(p0.z, p1.z, p2.z, p3.z)});
        }
    }
}

class Dxf {
public:
    Dxf(Reader& reader, const Limits& limits)
        : groups_(reader), deadline_(limits.time), parseDeadline_(limits.time * 7 / 10) {
        layers_.push_back({"0", 7, -1, true, true});
        layerIds_["0"] = 0;
    }
    Scene run();

private:
    // Parsing
    void feed(int code, Text v);
    void begin(Text type);
    void close();
    void setHeader(int code, Text v);
    void addLayer();
    void beginBlock();
    void entity();
    void finishPolyline();

    // Geometry
    void put(std::span<const Vec> points, const Paint& paint);
    void putInsert(Insert in);
    void draw(std::span<const Vec> points, const Paint& paint, const Ctx& ctx);
    void expand(const Insert& in, const Ctx& parent);
    void play(const Block& block, const Ctx& ctx);
    bool resolve(const Paint& paint, const Ctx& ctx, uint32_t& color) const;
    bool tick();
    void bulge(std::vector<Vec>& out, const Vec& a, const Vec& b, double bulge);
    void arc(const Axes& axes, const Vec& center, double radius, double from, double to);
    void ellipse();
    void spline();
    void textBox();
    void faces();

    uint32_t layerOf(const std::string& name);
    uint32_t blockOf(const std::string& name);
    [[nodiscard]] Paint paint() { return {layerOf(e_.layer), e_.aci < 0 ? -e_.aci : e_.aci, e_.rgb}; }
    [[nodiscard]] std::wstring text(Text raw) const { return archive::decodeName(std::string(raw), codePage_); }
    Scene build();

    Groups groups_;
    Deadline deadline_, parseDeadline_;
    Entity e_;
    Section section_ = Section::none;
    Var var_ = Var::none;
    bool done_ = false, partial_ = false, stop_ = false, entitiesSeen_ = false, blocksSeen_ = false;
    size_t groupsRead_ = 0, ticks_ = 0, instances_ = 0, storedPoints_ = 0, storedItems_ = 0, entityCount_ = 0;
    UINT codePage_ = 1252;

    // Header
    std::string version_;
    int units_ = 0;
    Vec min_{}, max_{};
    bool hasMin_ = false, hasMax_ = false;

    Wire wire_;
    std::vector<Layer> layers_;
    std::unordered_map<std::string, uint32_t> layerIds_, blockIds_;
    std::string lastLayer_;
    uint32_t lastLayerId_ = 0;
    std::deque<Block> blocks_;    // stable addresses: current_ must survive the placeholders created by forward references
    Block paper_;
    Block* current_ = nullptr;
    bool discard_ = false;
    std::vector<Insert> rootInserts_;
    std::vector<uint32_t> chain_;
    std::array<size_t, static_cast<size_t>(Kind::count)> counts_{};
    std::unordered_map<std::string, size_t> otherCounts_;
    std::vector<Vec> scratch_;

    // An open POLYLINE collecting its VERTEX records.
    struct Poly {
        bool open = false;
        Paint paint;
        Vec normal{0, 0, 1};
        int flags = 0, m = 0, n = 0;
        double elevation = 0;
        std::vector<Vec> points;
        std::vector<double> bulges;
        std::vector<std::array<int, 4>> faces;
        bool paper = false;
    } poly_;
    bool paperEntity_ = false;
};

uint32_t Dxf::layerOf(const std::string& name) {
    if (name.empty()) return 0;
    if (name == lastLayer_) return lastLayerId_;
    const auto key = keyOf(name);
    auto it = layerIds_.find(key);
    if (it == layerIds_.end()) {
        if (layers_.size() >= maxLayers) return 0;
        it = layerIds_.emplace(key, static_cast<uint32_t>(layers_.size())).first;
        layers_.push_back({name, 7, -1, true, false});
    }
    lastLayer_ = name;
    lastLayerId_ = it->second;
    return it->second;
}
uint32_t Dxf::blockOf(const std::string& name) {
    const auto key = keyOf(name);
    auto it = blockIds_.find(key);
    if (it == blockIds_.end()) {
        if (blocks_.size() >= maxBlocks) return none;
        it = blockIds_.emplace(key, static_cast<uint32_t>(blocks_.size())).first;
        blocks_.emplace_back();
        blocks_.back().name = name;
    }
    return it->second;
}

bool Dxf::tick() {
    if ((++ticks_ & 1023) == 0 && deadline_.expired()) {
        stop_ = partial_ = true;
    }
    return stop_;
}

// ---- Parsing ----
void Dxf::setHeader(int code, Text v) {
    switch (var_) {
    case Var::version:
        if (code == 1) version_.assign(v);
        break;
    case Var::units:
        if (code == 70) units_ = integer(v);
        break;
    case Var::min:
    case Var::max: {
        Vec& target = var_ == Var::min ? min_ : max_;
        bool& has = var_ == Var::min ? hasMin_ : hasMax_;
        if (code == 10) target.x = number(v), has = true;
        else if (code == 20) target.y = number(v);
        else if (code == 30) target.z = number(v);
        break;
    }
    case Var::codePage:
        if (code == 3) {
            const auto digits = v.find_first_of("0123456789");
            if (digits != Text::npos && (istarts(v, "ANSI_") || istarts(v, "DOS"))) {
                const int page = integer(v.substr(digits));
                if (page > 0 && page < 70000 && IsValidCodePage(static_cast<UINT>(page))) codePage_ = static_cast<UINT>(page);
            }
        }
        break;
    default:
        break;
    }
}

void Dxf::feed(int code, Text v) {
    if (section_ == Section::header) {
        if (code == 9) {
            var_ = iequals(v, "$ACADVER")         ? Var::version
                   : iequals(v, "$INSUNITS")      ? Var::units
                   : iequals(v, "$EXTMIN")        ? Var::min
                   : iequals(v, "$EXTMAX")        ? Var::max
                   : iequals(v, "$DWGCODEPAGE")   ? Var::codePage
                                                  : Var::none;
        } else {
            setHeader(code, v);
        }
        return;
    }
    Entity& e = e_;
    if (e.kind == Kind::other || e.kind == Kind::endsec || e.kind == Kind::eof) return;
    switch (code) {
    case 2:
        e.name.assign(v);
        if (e.kind == Kind::section) {
            section_ = iequals(v, "HEADER")     ? Section::header
                       : iequals(v, "TABLES")   ? Section::tables
                       : iequals(v, "BLOCKS")   ? Section::blocks
                       : iequals(v, "ENTITIES") ? Section::entities
                                                : Section::other;
            var_ = Var::none;
        }
        return;
    case 3:
        if (e.kind == Kind::block && e.name.empty()) e.name.assign(v);
        if (e.kind == Kind::mtext && e.text.size() < maxText) e.text.append(v);
        return;
    case 1:
        if ((e.kind == Kind::text || e.kind == Kind::mtext) && e.text.size() < maxText) e.text.append(v);
        return;
    case 8:
        e.layer.assign(v);
        return;
    case 62:
        e.aci = integer(v);
        return;
    case 420:
        e.rgb = static_cast<int64_t>(std::clamp(number(v), -2e9, 2e9)) & 0xffffff;
        return;
    case 67:
        e.paper = integer(v) == 1;
        return;
    case 210:
        e.normal.x = number(v);
        return;
    case 220:
        e.normal.y = number(v);
        return;
    case 230:
        e.normal.z = number(v);
        return;
    case 38:
        e.elevation = number(v);
        return;
    default:
        break;
    }
    const Kind kind = e.kind;
    const bool listed = kind == Kind::lwpolyline || kind == Kind::leader || kind == Kind::spline;
    if (listed && code >= 10 && code <= 39) {
        // Repeated vertices: 10/20/30 are control points, 11/21/31 (splines only) fit points; the rest are tangents.
        const int column = code % 10, axis = code / 10 - 1;
        const bool fit = kind == Kind::spline && column == 1;
        if (column > 1 || (column == 1 && !fit)) return;
        auto& list = fit ? e.fit : e.verts;
        if (axis == 0) {
            if (list.size() < 1'000'000) list.push_back({number(v), 0, 0});
            if (kind == Kind::lwpolyline && e.bulges.size() < list.size()) e.bulges.push_back(0);
        } else if (!list.empty()) {
            (axis == 1 ? list.back().y : list.back().z) = number(v);
        }
        return;
    }
    if (kind == Kind::lwpolyline && code == 42 && !e.bulges.empty()) {
        e.bulges.back() = number(v);
        return;
    }
    if (kind == Kind::spline && code == 40) {
        if (e.knots.size() < 1'000'000) e.knots.push_back(number(v));
        return;
    }
    if (kind == Kind::spline && code == 41) {
        if (e.weights.size() < 1'000'000) e.weights.push_back(number(v));
        return;
    }
    if (code >= 10 && code <= 33) {
        const int slot = code % 10;
        if (slot > 3) return;
        const int axis = code / 10 - 1;
        (axis == 0 ? e.x : axis == 1 ? e.y : e.z)[slot] = number(v);
        if (slot == 1 && axis == 0) e.has11 = true;
        return;
    }
    if (code >= 40 && code < 60) {
        e.d[code - 40] = number(v);
        e.hasD[code - 40] = true;
        return;
    }
    if (code >= 70 && code < 80) {
        e.n[code - 70] = integer(v);
        return;
    }
}

void Dxf::begin(Text type) {
    e_.clear();
    e_.kind = kindOf(type);
    if (e_.kind == Kind::other) e_.type.assign(type);
}

void Dxf::addLayer() {
    if (e_.name.empty() || layers_.size() >= maxLayers) return;
    const auto id = layerOf(e_.name);
    auto& layer = layers_[id];
    layer.name = e_.name;
    const int aci = e_.aci == 256 ? 7 : e_.aci;
    layer.aci = aci < 0 ? -aci : aci;
    layer.rgb = e_.rgb;
    layer.visible = aci >= 0 && !(e_.n[0] & 1);
    layer.zero = e_.name == "0";
}

void Dxf::beginBlock() {
    blocksSeen_ = true;
    const auto& name = e_.name;
    if (name.empty()) {
        discard_ = true;
        current_ = nullptr;
        return;
    }
    const bool layout = istarts(name, "*model_space") || istarts(name, "*paper_space");
    const auto id = blockOf(name);
    if (layout || id == none) {
        discard_ = true;
        current_ = nullptr;
        return;
    }
    current_ = &blocks_[id];
    discard_ = false;
    current_->defined = true;
    current_->base = {e_.x[0], e_.y[0], e_.z[0]};
    // A redefinition replaces the old contents.
    storedPoints_ -= std::min(storedPoints_, current_->points.size());
    current_->points.clear();
    current_->items.clear();
    current_->inserts.clear();
}

void Dxf::close() {
    switch (e_.kind) {
    case Kind::section:
    case Kind::eof:
    case Kind::other:
    case Kind::count:
        if (e_.kind == Kind::eof) done_ = true;
        if (e_.kind == Kind::other && section_ == Section::entities && !current_ && !e_.type.empty()) {
            ++entityCount_;
            ++otherCounts_[e_.type];
        }
        break;
    case Kind::endsec:
        if (section_ == Section::entities) {
            entitiesSeen_ = true;
            // The rest (objects, thumbnails) is of no use; blocks defined after the entities still are.
            if (blocksSeen_ || rootInserts_.empty()) done_ = true;
        } else if (section_ == Section::blocks && entitiesSeen_) {
            done_ = true;
        }
        section_ = Section::none;
        var_ = Var::none;
        break;
    case Kind::endtab:
        break;
    case Kind::layer:
        if (section_ == Section::tables) addLayer();
        break;
    case Kind::block:
        if (section_ == Section::blocks) beginBlock();
        break;
    case Kind::endblk:
        current_ = nullptr;
        discard_ = false;
        break;
    default:
        if (section_ == Section::entities || (section_ == Section::blocks && (current_ || discard_))) entity();
        break;
    }
}

// ---- Geometry helpers ----
void Dxf::bulge(std::vector<Vec>& out, const Vec& a, const Vec& b, double value) {
    const double dx = b.x - a.x, dy = b.y - a.y, d = std::hypot(dx, dy);
    if (!(std::abs(value) > 1e-9) || !(d > 1e-12) || !std::isfinite(value)) {
        out.push_back(b);
        return;
    }
    const double theta = 4 * std::atan(value);
    const double h = d / 2 / std::tan(theta / 2);       // signed distance from the chord's midpoint to the centre
    const double cx = (a.x + b.x) / 2 - dy / d * h, cy = (a.y + b.y) / 2 + dx / d * h;
    const double r = std::hypot(a.x - cx, a.y - cy), start = std::atan2(a.y - cy, a.x - cx);
    const int steps = std::clamp(static_cast<int>(std::ceil(std::abs(theta) / (pi / 32))), 2, 64);
    for (int i = 1; i < steps; ++i) {
        const double t = start + theta * i / steps;
        out.push_back({cx + r * std::cos(t), cy + r * std::sin(t), a.z + (b.z - a.z) * i / steps});
    }
    out.push_back(b);
}

// Points of the arc (counter-clockwise, radians) in the OCS, converted to world coordinates.
void Dxf::arc(const Axes& axes, const Vec& center, double radius, double from, double to) {
    if (!(radius > 0) || !std::isfinite(radius)) return;
    double sweep = to - from;
    while (sweep <= 0) sweep += 2 * pi;
    while (sweep > 2 * pi + 1e-9) sweep -= 2 * pi;
    const bool full = sweep >= 2 * pi - 1e-9;
    const size_t stored = wire_.points.size() + storedPoints_;
    const int fine = stored < 300'000 ? 64 : stored < 1'000'000 ? 24 : 12;
    const int steps = std::clamp(static_cast<int>(std::ceil(sweep / (2 * pi) * fine)), 2, fine);
    scratch_.clear();
    for (int i = 0; i <= steps; ++i) {
        const double t = full && i == steps ? from : from + sweep * i / steps;
        scratch_.push_back(axes({center.x + radius * std::cos(t), center.y + radius * std::sin(t), center.z}));
    }
    if (full) scratch_.back() = scratch_.front();
    put(scratch_, paint());
}

void Dxf::ellipse() {
    const Vec center{e_.x[0], e_.y[0], e_.z[0]}, major{e_.x[1], e_.y[1], e_.z[1]};
    const double ratio = e_.value(40, 1), from = e_.value(41, 0), to = e_.value(42, 2 * pi);
    const double radius = length(major);
    if (!(radius > 0) || !(ratio > 0) || !std::isfinite(ratio) || !finite(center)) return;
    Vec normal = e_.normal;
    if (!(length(normal) > 1e-12)) normal = {0, 0, 1};
    Vec minor = cross(normal, major);
    const double minorLength = length(minor);
    if (!(minorLength > 0)) return;
    minor = minor * (radius * std::min(ratio, 1e6) / minorLength);
    double sweep = to - from;
    while (sweep <= 0) sweep += 2 * pi;
    while (sweep > 2 * pi + 1e-9) sweep -= 2 * pi;
    const int steps = std::clamp(static_cast<int>(std::ceil(sweep / (2 * pi) * 72)), 4, 72);
    scratch_.clear();
    for (int i = 0; i <= steps; ++i) {
        const double t = from + sweep * i / steps;
        scratch_.push_back(center + major * std::cos(t) + minor * std::sin(t));
    }
    put(scratch_, paint());
}

void Dxf::spline() {
    const auto& control = e_.verts;
    scratch_.clear();
    const bool rational = (e_.n[0] & 4) != 0;
    const int samples = std::clamp(static_cast<int>(std::min<size_t>(control.size(), 1000)) * 12, 24, 600);
    const bool smooth = sampleBSpline(control, e_.knots, e_.n[1], rational ? std::span<const double>(e_.weights) : std::span<const double>(),
                                      samples, scratch_);
    if (!smooth) {
        if (e_.fit.size() >= 3) {
            interpolate(e_.fit, scratch_);
        } else {
            const auto& source = e_.fit.size() >= 2 ? e_.fit : control;
            scratch_.assign(source.begin(), source.end());
        }
        if ((e_.n[0] & 1) && scratch_.size() > 1) scratch_.push_back(scratch_.front());
    }
    put(scratch_, paint());
}

void Dxf::textBox() {
    const bool multi = e_.kind == Kind::mtext;
    const double height = e_.value(40, 0);
    if (!(height > 0) || !std::isfinite(height)) return;
    size_t longest = 0, lines = 1;
    measure(e_.text, multi, longest, lines);
    if (longest == 0) return;
    double width = static_cast<double>(longest) * height * 0.6 * (multi ? 1 : std::max(e_.value(41, 1), 0.05));
    double tall = height;
    double angle = multi ? e_.value(50, 0) : e_.value(50, 0) * pi / 180;
    Vec origin{e_.x[0], e_.y[0], e_.z[0]};
    Axes axes{};
    double dx = 0, dy = 0;
    if (multi) {
        const double reference = e_.value(41, 0);
        if (reference > 0 && width > reference) {
            lines = std::max<size_t>(lines, static_cast<size_t>(std::ceil(width / reference)));
            width = reference;
        }
        if (e_.value(42, 0) > 0) width = e_.value(42, 0);
        tall = height + static_cast<double>(lines - 1) * height * 1.5;
        if (e_.value(43, 0) > 0) tall = e_.value(43, 0);
        if (e_.has11 && (e_.x[1] != 0 || e_.y[1] != 0)) angle = std::atan2(e_.y[1], e_.x[1]);
        const int anchor = e_.n[1] > 0 && e_.n[1] <= 9 ? e_.n[1] : 1;
        const int column = (anchor - 1) % 3, row = (anchor - 1) / 3;
        dx = column == 0 ? 0 : column == 1 ? -width / 2 : -width;
        dy = row == 0 ? -tall : row == 1 ? -tall / 2 : 0;
        axes = axesOf({0, 0, 1});
    } else {
        axes = axesOf(e_.normal);
        const int across = e_.n[2], down = e_.n[3];   // groups 72 and 73
        if (e_.has11 && (across != 0 || down != 0)) {
            if (across == 3 || across == 5) {
                width = std::hypot(e_.x[1] - e_.x[0], e_.y[1] - e_.y[0]);
            } else {
                origin = {e_.x[1], e_.y[1], e_.z[1]};
                dx = across == 1 || across == 4 ? -width / 2 : across == 2 ? -width : 0;
            }
            dy = across == 4 || down == 2 ? -tall / 2 : down == 3 ? -tall : 0;
        }
    }
    if (!(width > 0) || !std::isfinite(width) || !std::isfinite(tall)) return;
    const double cs = std::cos(angle), sn = std::sin(angle);
    const Vec corners[5] = {{dx, dy, 0}, {dx + width, dy, 0}, {dx + width, dy + tall, 0}, {dx, dy + tall, 0}, {dx, dy, 0}};
    scratch_.clear();
    for (const auto& c : corners) {
        const Vec local{origin.x + c.x * cs - c.y * sn, origin.y + c.x * sn + c.y * cs, origin.z};
        scratch_.push_back(multi ? local : axes(local));
    }
    put(scratch_, paint());
}

// 3DFACE: outline with optional invisible edges.
void Dxf::faces() {
    Vec c[4];
    for (int i = 0; i < 4; ++i) c[i] = {e_.x[i], e_.y[i], e_.z[i]};
    const bool triangle = c[3].x == c[2].x && c[3].y == c[2].y && c[3].z == c[2].z;
    const int count = triangle ? 3 : 4, hidden = e_.n[0];
    const auto paintValue = paint();
    if (!hidden) {
        scratch_.assign(c, c + count);
        scratch_.push_back(c[0]);
        put(scratch_, paintValue);
        return;
    }
    for (int k = 0; k < count; ++k) {
        const int bit = k == count - 1 ? 3 : k;
        if (hidden >> bit & 1) continue;
        const Vec edge[2] = {c[k], c[(k + 1) % count]};
        put(edge, paintValue);
    }
}

void Dxf::finishPolyline() {
    if (!poly_.open) return;
    poly_.open = false;
    const auto paintValue = poly_.paint;
    auto& pts = poly_.points;
    paperEntity_ = poly_.paper;
    if (poly_.flags & 64) {                 // polyface mesh: faces are loops of 1-based vertex numbers, negative = hidden edge
        for (const auto& face : poly_.faces) {
            size_t count = 0;
            int ids[4];
            bool hidden = false;
            for (const int index : face) {
                const auto at = static_cast<size_t>(std::abs(index));
                if (index == 0 || at > pts.size()) break;
                hidden = hidden || index < 0;
                ids[count++] = static_cast<int>(at);
            }
            if (count < 2) continue;
            if (!hidden) {
                scratch_.clear();
                for (size_t k = 0; k < count; ++k) scratch_.push_back(pts[static_cast<size_t>(ids[k]) - 1]);
                scratch_.push_back(scratch_.front());
                put(scratch_, paintValue);
                continue;
            }
            for (size_t k = 0; k < count; ++k) {
                if (face[k] < 0) continue;
                const Vec edge[2] = {pts[static_cast<size_t>(ids[k]) - 1], pts[static_cast<size_t>(ids[(k + 1) % count]) - 1]};
                put(edge, paintValue);
            }
        }
        return;
    }
    if (poly_.flags & 16) {                 // polygon mesh: M x N grid of vertices
        const auto m = static_cast<size_t>(std::max(poly_.m, 0)), n = static_cast<size_t>(std::max(poly_.n, 0));
        if (m == 0 || n == 0 || m * n > pts.size()) return;
        for (size_t i = 0; i < m; ++i) {
            scratch_.clear();
            for (size_t j = 0; j < n; ++j) scratch_.push_back(pts[i * n + j]);
            if (poly_.flags & 32) scratch_.push_back(scratch_.front());
            put(scratch_, paintValue);
        }
        for (size_t j = 0; j < n; ++j) {
            scratch_.clear();
            for (size_t i = 0; i < m; ++i) scratch_.push_back(pts[i * n + j]);
            if (poly_.flags & 1) scratch_.push_back(scratch_.front());
            put(scratch_, paintValue);
        }
        return;
    }
    if (pts.empty()) return;
    const bool threeD = poly_.flags & 8, closed = poly_.flags & 1;
    const auto axes = threeD ? Axes{} : axesOf(poly_.normal);
    scratch_.clear();
    scratch_.push_back(pts[0]);
    for (size_t i = 1; i < pts.size(); ++i) bulge(scratch_, pts[i - 1], pts[i], threeD ? 0 : poly_.bulges[i - 1]);
    if (closed && pts.size() > 2) bulge(scratch_, pts.back(), pts.front(), threeD ? 0 : poly_.bulges.back());
    if (!axes.plain)
        for (auto& p : scratch_) p = axes(p);
    put(scratch_, paintValue);
}

void Dxf::put(std::span<const Vec> points, const Paint& paint) {
    if (points.empty() || discard_) return;
    Block* target = current_ ? current_ : paperEntity_ ? &paper_ : nullptr;
    if (!target) {
        draw(points, paint, Ctx{});
        return;
    }
    if (storedPoints_ + points.size() > maxStoredPoints || storedItems_ >= maxStoredItems) {
        partial_ = true;
        return;
    }
    target->items.push_back({static_cast<uint32_t>(target->points.size()), static_cast<uint32_t>(points.size()), paint, none});
    target->points.insert(target->points.end(), points.begin(), points.end());
    storedPoints_ += points.size();
    ++storedItems_;
}

void Dxf::putInsert(Insert in) {
    if (discard_ || in.block == none) return;
    Block* target = current_ ? current_ : paperEntity_ ? &paper_ : nullptr;
    if (!target) {
        if (rootInserts_.size() >= maxInserts) {
            partial_ = true;
            return;
        }
        rootInserts_.push_back(in);
        return;
    }
    if (storedItems_ >= maxStoredItems) {
        partial_ = true;
        return;
    }
    target->items.push_back({0, 0, in.paint, static_cast<uint32_t>(target->inserts.size())});
    target->inserts.push_back(in);
    ++storedItems_;
}

bool Dxf::resolve(const Paint& paint, const Ctx& ctx, uint32_t& color) const {
    uint32_t index = paint.layer < layers_.size() ? paint.layer : 0;
    if (ctx.depth > 0 && layers_[index].zero) index = ctx.layer;
    const auto& layer = layers_[index];
    if (!layer.visible) return false;
    if (paint.rgb >= 0) color = static_cast<uint32_t>(paint.rgb) & 0xffffff;
    else if (paint.aci == 0) color = ctx.color;
    else if (paint.aci >= 1 && paint.aci <= 255) color = aciColor(paint.aci);
    else color = layer.rgb >= 0 ? static_cast<uint32_t>(layer.rgb) & 0xffffff : aciColor(layer.aci);
    return true;
}

void Dxf::draw(std::span<const Vec> points, const Paint& paint, const Ctx& ctx) {
    uint32_t color{};
    if (wire_.full || !resolve(paint, ctx, color)) return;
    wire_.begin(color);
    for (const auto& p : points) {
        const Vec world = ctx.depth ? ctx.xf(p) : p;
        if (!wire_.add(world.x, world.y, world.z) && wire_.full) break;
    }
    wire_.end();
}

void Dxf::play(const Block& block, const Ctx& ctx) {
    for (const auto& item : block.items) {
        if (tick()) return;
        if (item.insert != none) expand(block.inserts[item.insert], ctx);
        else draw(std::span(block.points).subspan(item.first, item.count), item.paint, ctx);
    }
}

void Dxf::expand(const Insert& in, const Ctx& parent) {
    if (stop_ || in.block >= blocks_.size()) return;
    if (++instances_ > maxInstances || parent.depth >= maxDepth) {
        partial_ = true;
        return;
    }
    const Block& block = blocks_[in.block];
    if (!block.defined || std::ranges::contains(chain_, in.block)) return;
    uint32_t color{};
    if (!resolve(in.paint, parent, color)) return;
    const uint32_t layer = parent.depth > 0 && in.paint.layer < layers_.size() && layers_[in.paint.layer].zero
                               ? parent.layer
                               : in.paint.layer;
    const Axes axes = axesOf(in.normal);
    const double cs = std::cos(in.angle), sn = std::sin(in.angle);
    Xf scaled;    // Rz * S
    scaled.m[0][0] = cs * in.scale.x, scaled.m[0][1] = -sn * in.scale.y;
    scaled.m[1][0] = sn * in.scale.x, scaled.m[1][1] = cs * in.scale.y;
    scaled.m[2][2] = in.scale.z;
    Xf basis;     // OCS axes as columns
    const Vec columnsOf[3] = {axes.x, axes.y, axes.z};
    for (int i = 0; i < 3; ++i) {
        basis.m[0][i] = columnsOf[i].x;
        basis.m[1][i] = columnsOf[i].y;
        basis.m[2][i] = columnsOf[i].z;
    }
    const Xf linear = compose(basis, scaled);
    const int columns = std::clamp(in.columns, 1, 10000), rows = std::clamp(in.rows, 1, std::max(1, 10000 / columns));
    const Vec anchor = scaled.linear(block.base);
    chain_.push_back(in.block);
    for (int r = 0; r < rows && !stop_; ++r)
        for (int c = 0; c < columns && !stop_; ++c) {
            const double ox = c * in.dx, oy = r * in.dy;
            const Vec offset{cs * ox - sn * oy, sn * ox + cs * oy, 0};
            Xf xf = linear;
            xf.t = axes(in.at + offset - anchor);
            if (!finite(xf.t)) continue;
            if (r || c) {
                if (++instances_ > maxInstances) {
                    partial_ = stop_ = true;
                    break;
                }
            }
            play(block, Ctx{compose(parent.xf, xf), color, layer, parent.depth + 1});
        }
    chain_.pop_back();
}

void Dxf::entity() {
    Entity& e = e_;
    if (e.kind == Kind::seqend) {
        finishPolyline();
        return;
    }
    if (e.kind == Kind::vertex) {
        if (!poly_.open || poly_.points.size() >= 2'000'000) return;
        const int flags = e.n[0];
        if (poly_.flags & 64) {
            if ((flags & 192) == 192) poly_.points.push_back({e.x[0], e.y[0], e.z[0]});
            else if (flags & 128) poly_.faces.push_back({e.n[1], e.n[2], e.n[3], e.n[4]});
        } else if (poly_.flags & 16) {
            if (flags & 64) poly_.points.push_back({e.x[0], e.y[0], e.z[0]});
        } else if (!(flags & 16)) {
            const double z = poly_.flags & 8 ? e.z[0] : (e.z[0] != 0 ? e.z[0] : poly_.elevation);
            poly_.points.push_back({e.x[0], e.y[0], z});
            poly_.bulges.push_back(e.value(42, 0));
        }
        return;
    }
    finishPolyline();    // a POLYLINE without SEQEND ends at the next real entity
    paperEntity_ = e.paper && !current_;
    if (!current_ && !paperEntity_ && section_ == Section::entities) {
        ++entityCount_;
        if (e.kind != Kind::other) ++counts_[static_cast<size_t>(e.kind)];
    }
    const auto axes = axesOf(e.normal);
    switch (e.kind) {
    case Kind::line:
        scratch_.assign({Vec{e.x[0], e.y[0], e.z[0]}, Vec{e.x[1], e.y[1], e.z[1]}});
        put(scratch_, paint());
        break;
    case Kind::point: {
        const Vec p{e.x[0], e.y[0], e.z[0]};
        put(std::span(&p, 1), paint());
        break;
    }
    case Kind::circle:
        arc(axes, {e.x[0], e.y[0], e.z[0]}, e.value(40, 0), 0, 2 * pi);
        break;
    case Kind::arc:
        arc(axes, {e.x[0], e.y[0], e.z[0]}, e.value(40, 0), e.value(50, 0) * pi / 180, e.value(51, 360) * pi / 180);
        break;
    case Kind::ellipse:
        ellipse();
        break;
    case Kind::lwpolyline: {
        const auto& v = e.verts;
        if (v.empty()) break;
        scratch_.clear();
        scratch_.push_back({v[0].x, v[0].y, e.elevation});
        for (size_t i = 1; i < v.size(); ++i)
            bulge(scratch_, {v[i - 1].x, v[i - 1].y, e.elevation}, {v[i].x, v[i].y, e.elevation}, e.bulges[i - 1]);
        if ((e.n[0] & 1) && v.size() > 2)
            bulge(scratch_, {v.back().x, v.back().y, e.elevation}, {v[0].x, v[0].y, e.elevation}, e.bulges.back());
        if (!axes.plain)
            for (auto& p : scratch_) p = axes(p);
        put(scratch_, paint());
        break;
    }
    case Kind::polyline:
        poly_ = {};
        poly_.open = true;
        poly_.paint = paint();
        poly_.normal = e.normal;
        poly_.flags = e.n[0];
        poly_.m = e.n[1];
        poly_.n = e.n[2];
        poly_.elevation = e.z[0];
        poly_.paper = paperEntity_;
        break;
    case Kind::spline:
        spline();
        break;
    case Kind::face3d:
        faces();
        break;
    case Kind::solid: {
        Vec c[4];
        for (int i = 0; i < 4; ++i) c[i] = axes({e.x[i], e.y[i], e.z[i]});
        const bool triangle = c[3].x == c[2].x && c[3].y == c[2].y && c[3].z == c[2].z;
        if (triangle) scratch_.assign({c[0], c[1], c[2], c[0]});
        else scratch_.assign({c[0], c[1], c[3], c[2], c[0]});
        put(scratch_, paint());
        break;
    }
    case Kind::text:
    case Kind::mtext:
        textBox();
        break;
    case Kind::insert: {
        if (e.name.empty()) break;
        Insert in;
        in.block = blockOf(e.name);
        in.at = {e.x[0], e.y[0], e.z[0]};
        in.scale = {e.value(41, 1), e.value(42, 1), e.value(43, 1)};
        if (!finite(in.at) || !finite(in.scale)) break;
        in.angle = e.value(50, 0) * pi / 180;
        in.normal = e.normal;
        in.columns = std::max(e.n[0], 1);
        in.rows = std::max(e.n[1], 1);
        in.dx = e.value(44, 0);
        in.dy = e.value(45, 0);
        in.paint = paint();
        putInsert(in);
        break;
    }
    case Kind::dimension: {
        if (e.name.empty()) break;
        Insert in;
        in.block = blockOf(e.name);
        in.paint = paint();
        putInsert(in);
        break;
    }
    case Kind::leader:
        if (e.verts.size() >= 2) {
            scratch_.assign(e.verts.begin(), e.verts.end());
            put(scratch_, paint());
        }
        break;
    default:
        break;
    }
}

Scene Dxf::run() {
    int code{};
    Text value;
    begin("");
    while (!done_ && groups_.next(code, value)) {
        if ((++groupsRead_ & 1023) == 0 && parseDeadline_.expired()) {
            partial_ = true;
            break;
        }
        if (code == 0) {
            close();
            begin(value);
        } else {
            feed(code, value);
        }
    }
    const bool complete = done_;
    if (!done_) close();
    finishPolyline();
    if (!complete && groups_.cut()) partial_ = true;
    if (!complete && !groups_.cut() && deadline_.expired()) partial_ = true;
    Ctx root;
    for (const auto& in : rootInserts_) {
        if (stop_) break;
        expand(in, root);
    }
    if (wire_.empty() && !stop_) {
        paper_.defined = true;
        play(paper_, Ctx{});
    }
    return build();
}

Scene Dxf::build() {
    Scene scene;
    scene.view = View::plan;
    scene.partial = partial_ || wire_.full;
    using F = Fact;
    auto& facts = scene.facts;
    if (!version_.empty()) {
        std::wstring name = widen(version_);
        for (const auto& v : versions)
            if (iequals(version_, v.code)) name = widen(v.name) + L" (" + widen(v.code) + L")";
        facts.push_back({L"DXF version", name + (groups_.binary() ? L", binary" : L""), F::summary});
    }
    if (units_ > 0 && units_ < static_cast<int>(std::size(unitNames))) facts.push_back({L"Drawing units", std::wstring(unitNames[static_cast<size_t>(units_)])});
    std::optional<Vec> lo, hi;
    if (!wire_.empty()) {
        lo = wire_.lo;
        hi = wire_.hi;
    } else if (hasMin_ && hasMax_ && finite(min_) && finite(max_) && max_.x >= min_.x && max_.y >= min_.y &&
               std::abs(max_.x) < 1e9 && std::abs(max_.y) < 1e9 && std::abs(min_.x) < 1e9 && std::abs(min_.y) < 1e9) {
        lo = min_;
        hi = max_;
    }
    if (lo && hi) {
        std::wstring size = compact(hi->x - lo->x) + L" \u00d7 " + compact(hi->y - lo->y);
        if (units_ > 0 && units_ < static_cast<int>(std::size(unitNames))) size += L" " + std::wstring(unitNames[static_cast<size_t>(units_)]);
        facts.push_back({L"Drawing extents", std::move(size), F::summary | F::numeric});
    }
    std::wstring names;
    size_t listed = 0;
    const size_t skipDefault = layers_.size() > 1 ? 1 : 0;   // "0" always exists; name it only when it is the sole layer
    for (size_t i = skipDefault; i < layers_.size() && listed < 5; ++i) {
        if (layers_[i].name.empty()) continue;
        if (listed++) names += L", ";
        names += text(layers_[i].name);
    }
    facts.push_back({L"CAD layers", std::to_wstring(layers_.size()), F::plain});
    if (layers_.size() > skipDefault + listed) names += L", \u2026";
    if (!names.empty()) facts.push_back({L"Layer names", std::move(names), F::plain});
    if (entityCount_) {
        facts.push_back({L"Drawing entities", std::to_wstring(entityCount_), F::plain});
        std::vector<std::pair<size_t, std::string>> ranking;
        for (size_t i = 0; i < counts_.size(); ++i)
            if (counts_[i]) ranking.emplace_back(counts_[i], std::string(nameOf(static_cast<Kind>(i))));
        for (const auto& [name, count] : otherCounts_) ranking.emplace_back(count, name);
        std::ranges::sort(ranking, [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
        std::wstring kinds;
        for (size_t i = 0; i < ranking.size() && i < 5; ++i) {
            if (i) kinds += L", ";
            kinds += text(ranking[i].second) + L" " + std::to_wstring(ranking[i].first);
        }
        if (ranking.size() > 5) kinds += L", \u2026";
        if (!kinds.empty()) facts.push_back({L"Entity types", std::move(kinds), F::plain});
    }
    size_t userBlocks = 0;
    for (const auto& b : blocks_)
        if (b.defined && !b.name.empty() && b.name.front() != '*') ++userBlocks;
    if (userBlocks) facts.push_back({L"Block definitions", std::to_wstring(userBlocks), F::plain});
    scene.wire = std::move(wire_);
    return scene;
}

// Tolerant line splitting for the probe.
bool splitLine(Text& s, Text& line) {
    if (s.empty()) return false;
    const auto end = s.find('\n');
    line = s.substr(0, end);
    s.remove_prefix(end == Text::npos ? s.size() : end + 1);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    line = trim(line);
    return true;
}
}

bool probeDxf(Bytes prefix) {
    Text s = chars(prefix);
    if (s.empty()) return true;
    if (s.starts_with("\xEF\xBB\xBF")) s.remove_prefix(3);
    if (s.starts_with("AutoCAD Binary DXF")) return true;
    for (int i = 0; i < 32; ++i) {
        Text code, value;
        if (!splitLine(s, code)) return false;
        if (!splitLine(s, value)) return code == "0" || code == "999";   // cut inside the first pair
        if (code == "999") continue;                                        // leading comments
        return code == "0" && (iequals(value, "SECTION") || iequals(value, "EOF"));
    }
    return false;
}

Scene readDxf(Reader& reader, const Limits& limits) {
    Dxf dxf(reader, limits);
    return dxf.run();
}
}
#endif
