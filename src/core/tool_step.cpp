#include "tool_scene.h"
#if ENABLE_EXTRA_3D
#include "archive_tree.h"
#include "tool_curve.h"
#include "tools.h"
#include <array>
#include <optional>
#include <span>
#include <unordered_map>

// STEP (ISO 10303-21) reader: header facts, entity statistics and a wireframe of the B-rep edges.
// The file is scanned as a stream of ';' terminated statements. Only the few entity types a wireframe needs are
// decoded; references are resolved after the scan because forward references are the norm. Everything is bounded.
namespace eve::tool {
namespace {
constexpr double pi = 3.14159265358979323846;
constexpr size_t chunkBytes = 2 * MiB, maxStatement = 8 * MiB;
constexpr size_t maxPoints = 1'000'000, maxDirections = 400'000, maxPlacements = 400'000, maxVertices = 1'000'000,
                 maxEdges = 1'000'000, maxCurves = 400'000, maxLoops = 400'000, maxPool = 4'000'000, maxTypes = 1024,
                 maxProducts = 2000, maxControl = 20'000;
constexpr uint64_t maxStatements = 4'000'000;
constexpr uint32_t none = ~0u;

struct TextHash {
    using is_transparent = void;
    size_t operator()(Text s) const noexcept { return std::hash<Text>{}(s); }
    size_t operator()(const std::string& s) const noexcept { return std::hash<Text>{}(s); }
};

// ---- Statement stream ----
class Source {
public:
    explicit Source(Reader& reader) : reader_(reader) {}
    // The next statement without its ';' (valid until the following call). A statement still open after maxStatement bytes comes back empty.
    [[nodiscard]] bool next(Text& out) {
        for (;;) {
            if (scan()) {
                out = skipping_ ? Text{} : Text(buf_).substr(start_, scan_ - start_);
                skipping_ = false;
                ++scan_;
                start_ = scan_;
                return true;
            }
            if (!skipping_ && scan_ - start_ > maxStatement) skipping_ = true;
            if (skipping_) start_ = scan_;
            if (!refill()) return false;
        }
    }
    // The byte budget ended the stream before the end of the file.
    [[nodiscard]] bool cut() const noexcept { return cut_; }

private:
    // Moves scan_ to the next ';' outside strings and comments; false when more data is needed.
    [[nodiscard]] bool scan() noexcept {
        while (scan_ < buf_.size()) {
            const char c = buf_[scan_];
            const bool last = scan_ + 1 == buf_.size();
            if (comment_) {
                if (c == '*') {
                    if (last && !eof_) return false;
                    if (!last && buf_[scan_ + 1] == '/') {
                        comment_ = false;
                        ++scan_;
                    }
                }
            } else if (quoted_) {
                quoted_ = c != '\'';
            } else if (c == '\'') {
                quoted_ = true;
            } else if (c == '/') {
                if (last && !eof_) return false;
                if (!last && buf_[scan_ + 1] == '*') {
                    comment_ = true;
                    ++scan_;
                }
            } else if (c == ';') {
                return true;
            }
            ++scan_;
        }
        return false;
    }
    bool refill() {
        if (eof_) return false;
        if (start_ > 0) {
            buf_.erase(0, start_);
            scan_ -= start_;
            start_ = 0;
        }
        const auto data = reader_.read(offset_, chunkBytes);
        if (data.empty()) {
            eof_ = true;
            cut_ = offset_ < reader_.size();
            return false;
        }
        offset_ += data.size();
        buf_.append(chars(data));
        return true;
    }

    Reader& reader_;
    std::string buf_;
    size_t start_ = 0, scan_ = 0;
    uint64_t offset_ = 0;
    bool quoted_ = false, comment_ = false, eof_ = false, cut_ = false, skipping_ = false;
};

// ---- Tokens ----
[[nodiscard]] bool space(char c) noexcept { return static_cast<unsigned char>(c) <= ' '; }
[[nodiscard]] bool alpha(char c) noexcept { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
[[nodiscard]] bool word(char c) noexcept { return alpha(c) || digit(c); }

void skip(Text s, size_t& i) noexcept {
    while (i < s.size()) {
        if (space(s[i])) {
            ++i;
        } else if (s[i] == '/' && i + 1 < s.size() && s[i + 1] == '*') {
            const auto end = s.find("*/", i + 2);
            i = end == Text::npos ? s.size() : end + 2;
        } else {
            break;
        }
    }
}

// Index of the ')' matching the '(' at s[open], skipping strings; npos when unbalanced.
[[nodiscard]] size_t closing(Text s, size_t open) noexcept {
    int depth = 0;
    bool quoted = false;
    for (size_t i = open; i < s.size(); ++i) {
        const char c = s[i];
        if (quoted) {
            quoted = c != '\'';
        } else if (c == '\'') {
            quoted = true;
        } else if (c == '(') {
            ++depth;
        } else if (c == ')' && --depth == 0) {
            return i;
        }
    }
    return Text::npos;
}

struct Arg {
    enum Kind : uint8_t { none, ref, number, text, symbol, list, bad } kind = none;
    double value{};
    uint64_t target{};
    Text span;      // text: between the quotes; symbol: between the dots; list: between the parentheses
};

// Walks the comma separated parameters of a record.
class Cursor {
public:
    explicit Cursor(Text s) noexcept : s_(s) {}
    bool next(Arg& a) {
        a = {};
        for (;;) {
            skip(s_, i_);
            if (i_ >= s_.size()) return false;
            if (s_[i_] != ',') break;
            ++i_;
        }
        const char c = s_[i_];
        if (c == '$' || c == '*') {
            ++i_;
        } else if (c == '#') {
            ++i_;
            size_t digits = 0;
            while (i_ < s_.size() && digit(s_[i_])) {
                if (digits++ < 18) a.target = a.target * 10 + static_cast<uint64_t>(s_[i_] - '0');
                ++i_;
            }
            a.kind = digits ? Arg::ref : Arg::bad;
        } else if (c == '\'') {
            const size_t begin = ++i_;
            while (i_ < s_.size()) {
                if (s_[i_] == '\'') {
                    if (i_ + 1 < s_.size() && s_[i_ + 1] == '\'') {
                        i_ += 2;
                        continue;
                    }
                    break;
                }
                ++i_;
            }
            a.span = s_.substr(begin, i_ - begin);
            if (i_ < s_.size()) ++i_;
            a.kind = Arg::text;
        } else if (c == '"') {
            ++i_;
            while (i_ < s_.size() && s_[i_] != '"') ++i_;
            if (i_ < s_.size()) ++i_;
        } else if (c == '(') {
            group(a);
        } else if (c == '.' && i_ + 1 < s_.size() && alpha(s_[i_ + 1])) {
            const size_t begin = ++i_;
            while (i_ < s_.size() && s_[i_] != '.') ++i_;
            a.span = s_.substr(begin, i_ - begin);
            if (i_ < s_.size()) ++i_;
            a.kind = Arg::symbol;
        } else if (digit(c) || c == '+' || c == '-' || c == '.') {
            const size_t begin = i_;
            while (i_ < s_.size() && (digit(s_[i_]) || s_[i_] == '+' || s_[i_] == '-' || s_[i_] == '.' || s_[i_] == 'e' || s_[i_] == 'E')) ++i_;
            if (const auto v = parseNumber(s_.substr(begin, i_ - begin))) {
                a.kind = Arg::number;
                a.value = *v;
            } else {
                a.kind = Arg::bad;
            }
        } else if (alpha(c)) {
            // A typed parameter such as LENGTH_MEASURE(5.) is read as a list holding its value.
            while (i_ < s_.size() && word(s_[i_])) ++i_;
            skip(s_, i_);
            if (i_ < s_.size() && s_[i_] == '(') group(a);
            else a.kind = Arg::bad;
        } else {
            ++i_;
            a.kind = Arg::bad;
        }
        return true;
    }

private:
    void group(Arg& a) {
        const size_t close = closing(s_, i_);
        if (close == Text::npos) {
            a.span = s_.substr(i_ + 1);
            i_ = s_.size();
        } else {
            a.span = s_.substr(i_ + 1, close - i_ - 1);
            i_ = close + 1;
        }
        a.kind = Arg::list;
    }
    Text s_;
    size_t i_ = 0;
};

[[nodiscard]] uint32_t idOf(const Arg& a) noexcept { return a.kind == Arg::ref && a.target < none ? static_cast<uint32_t>(a.target) : none; }
[[nodiscard]] double numberOf(const Arg& a) {
    if (a.kind == Arg::number) return a.value;
    if (a.kind == Arg::list) {
        Cursor c(a.span);
        Arg inner;
        if (c.next(inner) && inner.kind == Arg::number) return inner.value;
    }
    return std::numeric_limits<double>::quiet_NaN();
}
[[nodiscard]] std::string upper(Text s) {
    std::string out(s);
    for (auto& c : out)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
    return out;
}

// ---- Part 21 strings ----
void utf8(std::string& out, uint32_t cp) {
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) cp = 0xFFFD;
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | cp >> 6);
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | cp >> 12);
        out += static_cast<char>(0x80 | (cp >> 6 & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | cp >> 18);
        out += static_cast<char>(0x80 | (cp >> 12 & 0x3F));
        out += static_cast<char>(0x80 | (cp >> 6 & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}
[[nodiscard]] int hexValue(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// The contents of a quoted string: '' quotes, \\, \X\HH, \S\c, \X2\...\X0\ and \X4\...\X0\ escapes.
[[nodiscard]] std::wstring decode(Text raw) {
    std::string out;
    for (size_t i = 0; i < raw.size() && out.size() < 4096;) {
        const char c = raw[i];
        if (c == '\'') {
            out += '\'';
            i += i + 1 < raw.size() && raw[i + 1] == '\'' ? 2 : 1;
            continue;
        }
        if (c != '\\') {
            out += c;
            ++i;
            continue;
        }
        const Text rest = raw.substr(i);
        if (rest.starts_with("\\\\")) {
            out += '\\';
            i += 2;
        } else if (rest.starts_with("\\X2\\") || rest.starts_with("\\X4\\")) {
            const size_t width = rest[2] == '2' ? 4 : 8;
            i += 4;
            while (i + width <= raw.size() && raw[i] != '\\') {
                uint32_t cp = 0;
                bool ok = true;
                for (size_t k = 0; k < width && ok; ++k) {
                    const int h = hexValue(raw[i + k]);
                    ok = h >= 0;
                    cp = cp << 4 | static_cast<uint32_t>(ok ? h : 0);
                }
                if (!ok) break;
                utf8(out, cp);
                i += width;
            }
            if (raw.substr(i).starts_with("\\X0\\")) i += 4;
        } else if (rest.starts_with("\\X\\") && rest.size() >= 5 && hexValue(rest[3]) >= 0 && hexValue(rest[4]) >= 0) {
            utf8(out, static_cast<uint32_t>(hexValue(rest[3]) << 4 | hexValue(rest[4])));
            i += 5;
        } else if (rest.starts_with("\\S\\") && rest.size() >= 4) {
            utf8(out, (static_cast<unsigned char>(rest[3]) + 0x80u) & 0xFFu);
            i += 4;
        } else if (rest.size() >= 4 && rest[1] == 'P' && rest[3] == '\\') {
            i += 4;
        } else {
            out += '\\';
            ++i;
        }
    }
    return archive::decodeName(out, 1252);
}

[[nodiscard]] std::wstring textOf(const Arg& a) { return a.kind == Arg::text ? decode(a.span) : std::wstring(); }
// A string or a list of strings ("('Ann','Bob')") as "Ann, Bob".
[[nodiscard]] std::wstring joined(const Arg& a) {
    if (a.kind == Arg::text) return decode(a.span);
    std::wstring out;
    if (a.kind != Arg::list) return out;
    Cursor c(a.span);
    Arg item;
    while (c.next(item)) {
        auto part = textOf(item);
        if (part.empty()) continue;
        if (!out.empty()) out += L", ";
        out += part;
    }
    return out;
}

// "AUTOMOTIVE_DESIGN { 1 0 10303 214 3 1 1 }" -> "AP214 (AUTOMOTIVE_DESIGN)"
[[nodiscard]] std::wstring schemaName(const std::wstring& raw) {
    std::wstring name = raw.substr(0, raw.find(L'{'));
    while (!name.empty() && name.back() <= L' ') name.pop_back();
    while (!name.empty() && name.front() <= L' ') name.erase(name.begin());
    const auto key = upper(narrow(raw));
    struct Protocol {
        Text token;
        std::wstring_view label;
    };
    static constexpr Protocol protocols[] = {
        {"AP242", L"AP242"},     {"MANAGED_MODEL_BASED_3D_ENGINEERING", L"AP242"}, {"10303 442", L"AP242"},
        {"AP214", L"AP214"},     {"AUTOMOTIVE_DESIGN", L"AP214"},                  {"10303 214", L"AP214"},
        {"AP203", L"AP203"},     {"CONFIG_CONTROL_DESIGN", L"AP203"},              {"10303 403", L"AP203"},
        {"10303 203", L"AP203"}, {"AP209", L"AP209"},                              {"MULTIDISCIPLINARY_ANALYSIS", L"AP209"},
        {"AP238", L"AP238"},     {"INTEGRATED_CNC", L"AP238"},                     {"AP210", L"AP210"},
        {"AP239", L"AP239"},     {"AP233", L"AP233"}};
    for (const auto& p : protocols) {
        if (!key.contains(p.token)) continue;
        std::wstring label(p.label);
        if (name.size() > label.size() + 1 && name.starts_with(label) && name[label.size()] == L'_') name.erase(0, label.size() + 1);
        return name.empty() ? label : label + L" (" + name + L")";
    }
    return name;
}

// ---- Entity kinds ----
enum class Kind : uint8_t {
    other, generic, point, direction, vertex, placement, edge, circle, ellipse, withKnots, quasiUniform, bezier, alias,
    loop, polyline, product, siUnit, conversionUnit, lengthUnit, curveParts, rationalParts
};
struct Entry {
    Kind kind = Kind::other;
    uint64_t count = 0;
};
using Table = std::unordered_map<std::string, Entry, TextHash, std::equal_to<>>;

struct KindName {
    Text name;
    Kind kind;
};
constexpr KindName kindNames[] = {
    {"CARTESIAN_POINT", Kind::point},
    {"DIRECTION", Kind::direction},
    {"VERTEX_POINT", Kind::vertex},
    {"AXIS2_PLACEMENT_3D", Kind::placement},
    {"EDGE_CURVE", Kind::edge},
    {"CIRCLE", Kind::circle},
    {"ELLIPSE", Kind::ellipse},
    {"B_SPLINE_CURVE_WITH_KNOTS", Kind::withKnots},
    {"QUASI_UNIFORM_CURVE", Kind::quasiUniform},
    {"BEZIER_CURVE", Kind::bezier},
    {"SURFACE_CURVE", Kind::alias},
    {"SEAM_CURVE", Kind::alias},
    {"INTERSECTION_CURVE", Kind::alias},
    {"BOUNDED_SURFACE_CURVE", Kind::alias},
    {"POLY_LOOP", Kind::loop},
    {"POLYLINE", Kind::polyline},
    {"PRODUCT", Kind::product},
    {"SI_UNIT", Kind::siUnit},
    {"CONVERSION_BASED_UNIT", Kind::conversionUnit},
    {"LENGTH_UNIT", Kind::lengthUnit},
    {"B_SPLINE_CURVE", Kind::curveParts},
    {"RATIONAL_B_SPLINE_CURVE", Kind::rationalParts},
    {"BOUNDED_CURVE", Kind::generic},
    {"BOUNDED_SURFACE", Kind::generic},
    {"CURVE", Kind::generic},
    {"SURFACE", Kind::generic},
    {"GEOMETRIC_REPRESENTATION_ITEM", Kind::generic},
    {"REPRESENTATION_ITEM", Kind::generic},
};

struct PointRec {
    uint32_t id;
    Vec p;
};
struct VertexRec {
    uint32_t id, point;
};
struct PlacementRec {
    uint32_t id, location, axis, reference;
};
struct EdgeRec {
    uint32_t start, end, curve;
    bool same;
};
enum class Geo : uint8_t { circle, ellipse, spline, alias };
// circle/ellipse: `first` is the placement; alias: `first` is the underlying curve; spline: `first`/`count` index refs_.
struct CurveRec {
    uint32_t id;
    Geo geo;
    int degree;
    uint32_t first, count, knots, weights;
    double r1, r2;
};
struct LoopRec {
    uint32_t first, count;
    bool closed;
};
struct Frame {
    Vec origin, x, y, z;
};

template <class T>
[[nodiscard]] const T* lookup(const std::vector<T>& v, uint32_t id) noexcept {
    const auto it = std::ranges::lower_bound(v, id, {}, &T::id);
    return it != v.end() && it->id == id ? &*it : nullptr;
}
template <class T>
void order(std::vector<T>& v) {
    if (!std::ranges::is_sorted(v, {}, &T::id)) std::ranges::stable_sort(v, {}, &T::id);
}

[[nodiscard]] bool vectorOf(Text list, Vec& v) {
    Cursor c(list);
    Arg a;
    double n[3]{};
    int count = 0;
    while (count < 3 && c.next(a)) {
        if (a.kind != Arg::number) return false;
        n[count++] = a.value;
    }
    if (count < 2) return false;
    v = {n[0], n[1], n[2]};
    return true;
}

class Step {
public:
    Step(Reader& reader, const Limits& limits)
        : source_(reader), deadline_(limits.time), parseDeadline_(limits.time * 7 / 10) {
        for (const auto& k : kindNames) types_.emplace(std::string(k.name), Entry{k.kind, 0});
    }
    Scene run();

private:
    void statement(Text s);
    void header(Text keyword, Text args);
    void record(Text s);
    void complex(uint32_t id, Text inner);
    void simple(Kind kind, uint32_t id, Text args);
    void spline(uint32_t id, int degree, Text control, Text multiplicities, Text knots, Text weights);
    void setSiUnit(Text args);
    void setConversionUnit(Text args);
    Entry* entry(Text tag);
    void appendRefs(Text list);

    void emit();
    void put(std::span<const Vec> points);
    void drawEdge(const EdgeRec& e);
    [[nodiscard]] std::optional<Frame> frame(uint32_t placement) const;
    [[nodiscard]] const Vec* vertexPoint(uint32_t id) const;
    bool arc(const CurveRec& c, const Vec& from, const Vec& to, bool same);
    bool sampled(const CurveRec& c, const Vec& from, const Vec& to, bool same);
    Scene build();

    Source source_;
    Deadline deadline_, parseDeadline_;
    Table types_;
    std::vector<PointRec> points_, directions_;
    std::vector<VertexRec> vertices_;
    std::vector<PlacementRec> placements_;
    std::vector<EdgeRec> edges_;
    std::vector<CurveRec> curves_;
    std::vector<LoopRec> loops_;
    std::vector<uint32_t> refs_;
    std::vector<double> knots_, weights_;
    std::vector<std::wstring> products_;
    bool productsDropped_ = false;      // named products beyond the stored ones
    uint64_t statements_ = 0, total_ = 0, overflowTypes_ = 0;
    std::wstring unit_;
    std::wstring schema_, name_, stamp_, author_, organization_, preprocessor_, system_, description_;
    bool dataEnded_ = false, stopped_ = false, capped_ = false, inData_ = false;

    Wire wire_;
    std::vector<Vec> poly_, control_, scratch_;
    size_t perEdge_ = 48;
    bool emitCut_ = false;
};

Entry* Step::entry(Text tag) {
    char buffer[96];
    if (tag.empty() || tag.size() >= sizeof buffer) return nullptr;
    for (size_t i = 0; i < tag.size(); ++i) buffer[i] = tag[i] >= 'a' && tag[i] <= 'z' ? static_cast<char>(tag[i] - 32) : tag[i];
    const Text key(buffer, tag.size());
    auto it = types_.find(key);
    if (it == types_.end()) {
        if (types_.size() >= maxTypes) {
            ++overflowTypes_;
            return nullptr;
        }
        it = types_.emplace(std::string(key), Entry{}).first;
    }
    return &it->second;
}

void Step::appendRefs(Text list) {
    Cursor c(list);
    Arg a;
    size_t taken = 0;
    while (c.next(a) && taken < maxControl) {
        const auto id = idOf(a);
        if (id == none) continue;
        if (refs_.size() >= maxPool) {
            capped_ = true;
            return;
        }
        refs_.push_back(id);
        ++taken;
    }
}

void Step::setSiUnit(Text args) {
    if (!unit_.empty()) return;
    Cursor c(args);
    Arg a;
    std::string prefix, name;
    while (c.next(a))
        if (a.kind == Arg::symbol) {
            prefix = std::move(name);
            name = upper(a.span);
        }
    if (name != "METRE" && name != "METER") return;
    struct Prefix {
        Text name;
        std::wstring_view symbol;
    };
    static constexpr Prefix prefixes[] = {{"", L"m"},      {"MILLI", L"mm"},      {"CENTI", L"cm"}, {"DECI", L"dm"},
                                          {"KILO", L"km"}, {"MICRO", L"\u00b5m"}, {"NANO", L"nm"},  {"HECTO", L"hm"},
                                          {"DECA", L"dam"}, {"MEGA", L"Mm"},      {"PICO", L"pm"}};
    for (const auto& p : prefixes)
        if (p.name == prefix) {
            unit_ = std::wstring(p.symbol);
            return;
        }
}

void Step::setConversionUnit(Text args) {
    if (!unit_.empty()) return;
    Cursor c(args);
    Arg a;
    if (!c.next(a) || a.kind != Arg::text) return;
    const auto name = upper(a.span);
    if (name == "INCH") unit_ = L"in";
    else if (name == "FOOT") unit_ = L"ft";
    else if (name == "YARD") unit_ = L"yd";
    else if (name == "MILE") unit_ = L"mi";
    else if (!name.empty() && name.size() <= 16) unit_ = widen(lowered(name));
}

void Step::spline(uint32_t id, int degree, Text control, Text multiplicities, Text knots, Text weights) {
    if (curves_.size() >= maxCurves) {
        capped_ = true;
        return;
    }
    if (degree < 1 || degree > 15) return;
    const auto first = refs_.size();
    appendRefs(control);
    const auto count = refs_.size() - first;
    if (count <= static_cast<size_t>(degree)) {
        refs_.resize(first);
        return;
    }
    uint32_t knotIndex = none, weightIndex = none;
    if (!knots.empty()) {
        std::vector<double> values;
        std::vector<int> mults;
        Cursor k(knots), m(multiplicities);
        Arg a;
        while (k.next(a) && values.size() < maxControl) values.push_back(a.kind == Arg::number ? a.value : std::numeric_limits<double>::quiet_NaN());
        while (m.next(a) && mults.size() < maxControl) mults.push_back(a.kind == Arg::number && a.value >= 0 && a.value < 100 ? static_cast<int>(a.value) : 0);
        const auto expanded = expandKnots(values, mults, count, degree);
        if (expanded.empty() || knots_.size() + expanded.size() > maxPool) {
            refs_.resize(first);
            return;
        }
        knotIndex = static_cast<uint32_t>(knots_.size());
        knots_.insert(knots_.end(), expanded.begin(), expanded.end());
    }
    if (!weights.empty()) {
        Cursor w(weights);
        Arg a;
        std::vector<double> values;
        while (w.next(a) && values.size() <= count) values.push_back(a.kind == Arg::number ? a.value : 1.0);
        if (values.size() == count && weights_.size() + count <= maxPool) {
            weightIndex = static_cast<uint32_t>(weights_.size());
            weights_.insert(weights_.end(), values.begin(), values.end());
        }
    }
    curves_.push_back({id, Geo::spline, degree, static_cast<uint32_t>(first), static_cast<uint32_t>(count), knotIndex,
                       weightIndex, 0, 0});
}

void Step::simple(Kind kind, uint32_t id, Text args) {
    Cursor c(args);
    Arg v[9];
    auto read = [&](size_t count) {
        for (size_t i = 0; i < count; ++i)
            if (!c.next(v[i])) break;
    };
    switch (kind) {
    case Kind::point:
    case Kind::direction: {
        auto& target = kind == Kind::point ? points_ : directions_;
        if (target.size() >= (kind == Kind::point ? maxPoints : maxDirections)) {
            capped_ = true;
            break;
        }
        read(2);
        Vec p;
        if (v[1].kind == Arg::list && vectorOf(v[1].span, p)) target.push_back({id, p});
        break;
    }
    case Kind::vertex:
        read(2);
        if (vertices_.size() >= maxVertices) capped_ = true;
        else if (idOf(v[1]) != none) vertices_.push_back({id, idOf(v[1])});
        break;
    case Kind::placement:
        read(4);
        if (placements_.size() >= maxPlacements) capped_ = true;
        else if (idOf(v[1]) != none) placements_.push_back({id, idOf(v[1]), idOf(v[2]), idOf(v[3])});
        break;
    case Kind::edge:
        read(5);
        if (edges_.size() >= maxEdges) capped_ = true;
        else if (idOf(v[1]) != none && idOf(v[2]) != none)
            edges_.push_back({idOf(v[1]), idOf(v[2]), idOf(v[3]), !(v[4].kind == Arg::symbol && iequals(v[4].span, "F"))});
        break;
    case Kind::circle:
    case Kind::ellipse: {
        read(4);
        const double r1 = numberOf(v[2]), r2 = kind == Kind::circle ? r1 : numberOf(v[3]);
        if (curves_.size() >= maxCurves) capped_ = true;
        else if (idOf(v[1]) != none && r1 > 0 && r2 > 0 && std::isfinite(r1) && std::isfinite(r2))
            curves_.push_back({id, kind == Kind::circle ? Geo::circle : Geo::ellipse, 0, idOf(v[1]), 0, none, none, r1, r2});
        break;
    }
    case Kind::withKnots:
        read(8);
        if (v[1].kind == Arg::number && v[2].kind == Arg::list)
            spline(id, static_cast<int>(std::clamp(v[1].value, 0., 99.)), v[2].span, v[6].span, v[7].span, {});
        break;
    case Kind::quasiUniform:
    case Kind::bezier:
        read(3);
        if (v[1].kind == Arg::number && v[2].kind == Arg::list)
            spline(id, static_cast<int>(std::clamp(v[1].value, 0., 99.)), v[2].span, {}, {}, {});
        break;
    case Kind::alias: {
        Arg a;
        while (c.next(a) && a.kind != Arg::ref) {}
        if (curves_.size() >= maxCurves) capped_ = true;
        else if (idOf(a) != none) curves_.push_back({id, Geo::alias, 0, idOf(a), 0, none, none, 0, 0});
        break;
    }
    case Kind::loop:
    case Kind::polyline: {
        read(2);
        if (v[1].kind != Arg::list) break;
        if (loops_.size() >= maxLoops) {
            capped_ = true;
            break;
        }
        const auto first = refs_.size();
        appendRefs(v[1].span);
        const auto count = refs_.size() - first;
        if (count >= 2) loops_.push_back({static_cast<uint32_t>(first), static_cast<uint32_t>(count), kind == Kind::loop});
        else refs_.resize(first);
        break;
    }
    case Kind::product:
        read(2);
        if (v[0].kind == Arg::text) {
            auto name = textOf(v[1]);
            if (name.empty()) name = textOf(v[0]);
            if (name.empty()) break;
            if (products_.size() < maxProducts) products_.push_back(std::move(name));
            else productsDropped_ = true;
        }
        break;
    case Kind::siUnit:
        setSiUnit(args);
        break;
    default:
        break;
    }
}

void Step::complex(uint32_t id, Text inner) {
    Entry* first = nullptr;
    bool counted = false, isLength = false;
    Text si, conversion;
    bool hasSi = false, hasConversion = false, hasCurve = false, hasKnots = false;
    Text curveArgs, knotArgs, weightArgs;
    size_t i = 0;
    while (i < inner.size()) {
        skip(inner, i);
        const size_t begin = i;
        while (i < inner.size() && word(inner[i])) ++i;
        const Text tag = inner.substr(begin, i - begin);
        if (tag.empty()) {
            ++i;
            continue;
        }
        skip(inner, i);
        Text args;
        if (i < inner.size() && inner[i] == '(') {
            const size_t close = closing(inner, i);
            args = close == Text::npos ? inner.substr(i + 1) : inner.substr(i + 1, close - i - 1);
            i = close == Text::npos ? inner.size() : close + 1;
        }
        Entry* e = entry(tag);
        if (!e) continue;
        if (!first) first = e;
        if (!counted && e->kind != Kind::generic) {
            ++e->count;
            counted = true;
        }
        switch (e->kind) {
        case Kind::lengthUnit: isLength = true; break;
        case Kind::siUnit: si = args; hasSi = true; break;
        case Kind::conversionUnit: conversion = args; hasConversion = true; break;
        case Kind::curveParts: curveArgs = args; hasCurve = true; break;
        case Kind::withKnots: knotArgs = args; hasKnots = true; break;
        case Kind::rationalParts: weightArgs = args; break;
        default: break;
        }
    }
    if (!counted && first) ++first->count;
    if (isLength) {
        if (hasSi) setSiUnit(si);
        else if (hasConversion) setConversionUnit(conversion);
    }
    if (!hasCurve) return;
    // B_SPLINE_CURVE(degree, (control points), form, closed, self intersect) + B_SPLINE_CURVE_WITH_KNOTS((mults), (knots), spec)
    Cursor c(curveArgs);
    Arg degree, control;
    if (!c.next(degree) || !c.next(control) || degree.kind != Arg::number || control.kind != Arg::list) return;
    Text mults, knots;
    if (hasKnots) {
        Cursor k(knotArgs);
        Arg m, v;
        if (!k.next(m) || !k.next(v) || m.kind != Arg::list || v.kind != Arg::list) return;
        mults = m.span;
        knots = v.span;
    }
    Text weights;
    if (!weightArgs.empty()) {
        Cursor w(weightArgs);
        Arg list;
        if (w.next(list) && list.kind == Arg::list) weights = list.span;
    }
    spline(id, static_cast<int>(std::clamp(degree.value, 0., 99.)), control.span, mults, knots, weights);
}

void Step::record(Text s) {
    size_t i = 1;
    uint64_t id = 0;
    size_t digits = 0;
    while (i < s.size() && digit(s[i])) {
        if (digits++ < 19) id = id * 10 + static_cast<uint64_t>(s[i] - '0');
        ++i;
    }
    ++total_;
    if (!digits || id >= none) return;
    skip(s, i);
    if (i >= s.size() || s[i] != '=') return;
    ++i;
    skip(s, i);
    if (i >= s.size()) return;
    if (s[i] == '(') {
        const size_t close = closing(s, i);
        complex(static_cast<uint32_t>(id), close == Text::npos ? s.substr(i + 1) : s.substr(i + 1, close - i - 1));
        return;
    }
    const size_t begin = i;
    while (i < s.size() && word(s[i])) ++i;
    Entry* e = entry(s.substr(begin, i - begin));
    if (!e) return;
    ++e->count;
    if (e->kind == Kind::other || e->kind == Kind::generic) return;
    skip(s, i);
    if (i >= s.size() || s[i] != '(') return;
    const size_t close = s.rfind(')');
    if (close == Text::npos || close <= i) return;
    simple(e->kind, static_cast<uint32_t>(id), s.substr(i + 1, close - i - 1));
}

void Step::header(Text keyword, Text args) {
    Cursor c(args);
    Arg a;
    if (iequals(keyword, "FILE_SCHEMA")) {
        if (!c.next(a) || a.kind != Arg::list) return;
        Cursor list(a.span);
        Arg item;
        while (list.next(item)) {
            const auto name = schemaName(textOf(item));
            if (name.empty()) continue;
            if (!schema_.empty()) schema_ += L", ";
            schema_ += name;
        }
    } else if (iequals(keyword, "FILE_NAME")) {
        for (int index = 0; index < 6 && c.next(a); ++index) {
            switch (index) {
            case 0: name_ = textOf(a); break;
            case 1: stamp_ = textOf(a); break;
            case 2: author_ = meaningful(joined(a)); break;
            case 3: organization_ = meaningful(joined(a)); break;
            case 4: preprocessor_ = meaningful(textOf(a)); break;
            default: system_ = meaningful(textOf(a)); break;
            }
        }
    } else if (iequals(keyword, "FILE_DESCRIPTION")) {
        if (!c.next(a) || a.kind != Arg::list) return;
        Cursor list(a.span);
        Arg item;
        while (list.next(item)) {
            const auto part = meaningful(textOf(item));
            if (part.empty()) continue;
            if (!description_.empty()) description_ += L"; ";
            description_ += part;
        }
    }
}

void Step::statement(Text s) {
    size_t i = 0;
    skip(s, i);
    s.remove_prefix(i);
    if (s.empty()) return;
    if (s.front() == '#') {
        record(s);
        return;
    }
    size_t end = 0;
    while (end < s.size() && (word(s[end]) || s[end] == '-')) ++end;
    const Text keyword = s.substr(0, end);
    if (iequals(keyword, "DATA")) {
        inData_ = true;
    } else if (iequals(keyword, "ENDSEC")) {
        if (inData_) dataEnded_ = true;
        inData_ = false;
    } else if (iequals(keyword, "FILE_SCHEMA") || iequals(keyword, "FILE_NAME") || iequals(keyword, "FILE_DESCRIPTION")) {
        size_t open = end;
        skip(s, open);
        const size_t close = s.rfind(')');
        if (open < s.size() && s[open] == '(' && close != Text::npos && close > open) header(keyword, s.substr(open + 1, close - open - 1));
    }
}

Scene Step::run() {
    Text s;
    while (!dataEnded_ && statements_ < maxStatements && source_.next(s)) {
        ++statements_;
        if ((statements_ & 255) == 0 && parseDeadline_.expired()) {
            stopped_ = true;
            break;
        }
        statement(s);
    }
    if (!dataEnded_ && statements_ >= maxStatements) stopped_ = true;
    emit();
    return build();
}

// ---- Geometry ----
const Vec* Step::vertexPoint(uint32_t id) const {
    const auto* vertex = lookup(vertices_, id);
    if (!vertex) return nullptr;
    const auto* point = lookup(points_, vertex->point);
    return point ? &point->p : nullptr;
}

std::optional<Frame> Step::frame(uint32_t placement) const {
    const auto* place = lookup(placements_, placement);
    if (!place) return std::nullopt;
    const auto* location = lookup(points_, place->location);
    if (!location) return std::nullopt;
    Vec z{0, 0, 1};
    if (place->axis != none)
        if (const auto* d = lookup(directions_, place->axis); d && finite(d->p) && length(d->p) > 1e-12) z = d->p * (1 / length(d->p));
    Vec ref = std::abs(z.x) < 0.9 ? Vec{1, 0, 0} : Vec{0, 1, 0};
    if (place->reference != none)
        if (const auto* d = lookup(directions_, place->reference); d && finite(d->p)) {
            const Vec candidate = d->p - z * dot(d->p, z);
            if (length(candidate) > 1e-9) ref = candidate;
        }
    Vec x = ref - z * dot(ref, z);
    const double len = length(x);
    if (!(len > 1e-12)) return std::nullopt;
    x = x * (1 / len);
    return Frame{location->p, x, cross(z, x), z};
}

bool Step::arc(const CurveRec& c, const Vec& from, const Vec& to, bool same) {
    const auto f = frame(c.first);
    if (!f) return false;
    // Curves run counter-clockwise; an edge against the curve's sense starts at its end vertex.
    const Vec s = same ? from : to, t = same ? to : from;
    auto angle = [&](const Vec& p) {
        const Vec d = p - f->origin;
        return std::atan2(dot(d, f->y) / c.r2, dot(d, f->x) / c.r1);
    };
    const double a0 = angle(s);
    double sweep = angle(t) - a0;
    if (length(s - t) <= 1e-7 * std::max(1.0, c.r1)) {
        sweep = 2 * pi;
    } else {
        sweep = std::fmod(sweep, 2 * pi);
        if (sweep <= 0) sweep += 2 * pi;
    }
    if (!std::isfinite(sweep)) return false;
    const int steps = std::clamp(static_cast<int>(std::ceil(sweep / (pi / 24))), 2, static_cast<int>(std::max<size_t>(perEdge_, 2)));
    poly_.push_back(s);
    for (int i = 1; i < steps; ++i) {
        const double th = a0 + sweep * i / steps;
        poly_.push_back(f->origin + f->x * (c.r1 * std::cos(th)) + f->y * (c.r2 * std::sin(th)));
    }
    poly_.push_back(t);
    return true;
}

bool Step::sampled(const CurveRec& c, const Vec& from, const Vec& to, bool same) {
    control_.clear();
    for (uint32_t k = 0; k < c.count; ++k) {
        const auto* p = lookup(points_, refs_[c.first + k]);
        if (!p) return false;
        control_.push_back(p->p);
    }
    const auto n = static_cast<size_t>(c.count);
    std::vector<double> implicit;
    std::span<const double> knots;
    if (c.knots == none) {
        implicit = clampedKnots(n, c.degree);
        knots = implicit;
    } else {
        knots = std::span<const double>(knots_).subspan(c.knots, n + static_cast<size_t>(c.degree) + 1);
    }
    std::span<const double> weights;
    if (c.weights != none) weights = std::span<const double>(weights_).subspan(c.weights, n);
    const int samples = static_cast<int>(std::clamp<size_t>(n * 4, 16, std::max<size_t>(perEdge_, 16)));
    scratch_.clear();
    if (!sampleBSpline(control_, knots, c.degree, weights, samples, scratch_) || scratch_.size() < 2) return false;
    const Vec s = same ? from : to, t = same ? to : from;
    const double chord = length(t - s);
    if (chord <= 1e-9) {
        poly_.assign(scratch_.begin(), scratch_.end());
        poly_.front() = s;
        poly_.back() = t;
        return true;
    }
    auto nearest = [&](const Vec& p) {
        size_t best = 0;
        double bestDistance = std::numeric_limits<double>::max();
        for (size_t i = 0; i < scratch_.size(); ++i) {
            const double d = length(scratch_[i] - p);
            if (d < bestDistance) {
                bestDistance = d;
                best = i;
            }
        }
        return std::pair{best, bestDistance};
    };
    const auto [is, ds] = nearest(s);
    const auto [ie, de] = nearest(t);
    if (is == ie || ds > 0.5 * chord || de > 0.5 * chord) return false;
    const auto lo = static_cast<std::ptrdiff_t>(std::min(is, ie)), hi = static_cast<std::ptrdiff_t>(std::max(is, ie));
    poly_.assign(scratch_.begin() + lo, scratch_.begin() + hi + 1);
    poly_.front() = is < ie ? s : t;
    poly_.back() = is < ie ? t : s;
    return true;
}

void Step::put(std::span<const Vec> points) {
    wire_.begin(0, true);
    for (const auto& p : points)
        if (!wire_.add(p.x, p.y, p.z)) break;
    wire_.end();
}

void Step::drawEdge(const EdgeRec& e) {
    const Vec* a = vertexPoint(e.start);
    const Vec* b = vertexPoint(e.end);
    if (!a || !b) return;
    const CurveRec* curve = nullptr;
    uint32_t id = e.curve;
    for (int depth = 0; depth < 4 && id != none; ++depth) {
        curve = lookup(curves_, id);
        if (!curve || curve->geo != Geo::alias) break;
        id = curve->first;
    }
    poly_.clear();
    bool ok = false;
    if (curve) {
        if (curve->geo == Geo::circle || curve->geo == Geo::ellipse) ok = arc(*curve, *a, *b, e.same);
        else if (curve->geo == Geo::spline) ok = sampled(*curve, *a, *b, e.same);
    }
    if (!ok) poly_ = {*a, *b};
    put(poly_);
}

void Step::emit() {
    order(points_);
    order(directions_);
    order(vertices_);
    order(placements_);
    order(curves_);
    const size_t strands = edges_.size() + loops_.size();
    perEdge_ = std::clamp<size_t>(1'200'000 / std::max<size_t>(strands, 1), 6, 96);
    for (size_t i = 0; i < edges_.size(); ++i) {
        if ((i & 255) == 255 && deadline_.expired()) {
            emitCut_ = true;
            break;
        }
        drawEdge(edges_[i]);
    }
    for (size_t i = 0; i < loops_.size() && !emitCut_; ++i) {
        if ((i & 255) == 255 && deadline_.expired()) {
            emitCut_ = true;
            break;
        }
        const auto& loop = loops_[i];
        poly_.clear();
        for (uint32_t k = 0; k < loop.count; ++k)
            if (const auto* p = lookup(points_, refs_[loop.first + k])) poly_.push_back(p->p);
        if (poly_.size() < 2) continue;
        if (loop.closed) poly_.push_back(poly_.front());
        put(poly_);
    }
    if (wire_.empty()) {
        // Nothing connects the points: show them as a cloud, thinned to a bounded count.
        const size_t stride = std::max<size_t>(1, points_.size() / 200'000);
        for (size_t i = 0; i < points_.size(); i += stride) {
            wire_.begin(0, true);
            wire_.add(points_[i].p.x, points_[i].p.y, points_[i].p.z);
            wire_.end();
        }
    }
}

Scene Step::build() {
    Scene scene;
    scene.view = View::iso;
    scene.partial = stopped_ || emitCut_ || capped_ || wire_.full || (!dataEnded_ && source_.cut());
    using F = Fact;
    auto& facts = scene.facts;
    if (!schema_.empty()) facts.push_back({L"STEP schema", schema_, F::summary});
    std::vector<std::wstring> distinct;
    for (const auto& p : products_)
        if (std::ranges::find(distinct, p) == distinct.end()) distinct.push_back(p);
    std::wstring names;
    for (size_t i = 0; i < distinct.size() && i < 5; ++i) {
        if (i) names += L", ";
        names += distinct[i];
    }
    if (distinct.size() > 5 || productsDropped_) names += L", \u2026";
    if (!names.empty()) facts.push_back({distinct.size() > 1 ? L"Products" : L"Model name", names, F::summary});
    else if (!name_.empty()) facts.push_back({L"Model name", name_, F::summary});
    if (!wire_.empty()) {
        std::wstring size = compact(wire_.hi.x - wire_.lo.x) + L" \u00d7 " + compact(wire_.hi.y - wire_.lo.y) + L" \u00d7 " +
                            compact(wire_.hi.z - wire_.lo.z);
        if (!unit_.empty()) size += L" " + unit_;
        facts.push_back({L"Model extents", std::move(size), F::summary | F::numeric});
    }
    if (!unit_.empty()) facts.push_back({L"Model units", unit_, F::plain});
    auto count = [&](Text name) {
        const auto it = types_.find(name);
        return it == types_.end() ? uint64_t{0} : it->second.count;
    };
    const uint64_t solids = count("MANIFOLD_SOLID_BREP") + count("BREP_WITH_VOIDS") + count("FACETED_BREP");
    const uint64_t faces = count("ADVANCED_FACE") + count("FACE_SURFACE");
    const uint64_t edges = count("EDGE_CURVE");
    if (solids || faces || edges)
        facts.push_back({L"Solids / faces / edges", std::format(L"{} / {} / {}", solids, faces, edges), F::plain});
    if (!author_.empty()) facts.push_back({L"Model author", author_, F::plain});
    if (!organization_.empty()) facts.push_back({L"Model organization", organization_, F::plain});
    if (!stamp_.empty()) {
        auto stamp = stamp_;
        if (const auto t = stamp.find(L'T'); t != std::wstring::npos) stamp[t] = L' ';
        facts.push_back({L"Model created", std::move(stamp), F::plain});
    }
    if (!system_.empty()) facts.push_back({L"Authoring system", system_, F::plain});
    if (!preprocessor_.empty() && preprocessor_ != system_) facts.push_back({L"Preprocessor", preprocessor_, F::plain});
    if (!description_.empty()) facts.push_back({L"Model description", description_, F::plain});
    if (total_) facts.push_back({L"STEP entities", std::to_wstring(total_) + (scene.partial ? L"+" : L""), F::plain});
    std::vector<std::pair<uint64_t, std::string>> ranking;
    for (const auto& [name, e] : types_)
        if (e.count) ranking.emplace_back(e.count, name);
    std::ranges::sort(ranking, [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
    std::wstring kinds;
    for (size_t i = 0; i < ranking.size() && i < 5; ++i) {
        if (i) kinds += L", ";
        kinds += widen(ranking[i].second) + L" " + std::to_wstring(ranking[i].first);
    }
    if (ranking.size() > 5) kinds += L", \u2026";
    if (!kinds.empty()) facts.push_back({L"Entity types", std::move(kinds), F::plain});
    scene.title = !distinct.empty() ? distinct.front() : name_;
    scene.wire = std::move(wire_);
    return scene;
}
}

bool probeStep(Bytes prefix) {
    Text s = chars(prefix);
    if (s.starts_with("\xEF\xBB\xBF")) s.remove_prefix(3);
    size_t i = 0;
    skip(s, i);
    if (i >= s.size()) return true;
    s.remove_prefix(i);
    constexpr Text magic = "ISO-10303-21";
    const size_t shared = std::min(s.size(), magic.size());
    if (!iequals(s.substr(0, shared), magic.substr(0, shared))) return false;
    if (s.size() <= magic.size()) return true;
    size_t j = magic.size();
    skip(s, j);
    return j >= s.size() || s[j] == ';';
}

Scene readStep(Reader& reader, const Limits& limits) {
    Step step(reader, limits);
    return step.run();
}
}
#endif
