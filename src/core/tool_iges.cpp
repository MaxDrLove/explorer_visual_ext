#include "tool_scene.h"
#if ENABLE_EXTRA_3D
#include "archive_tree.h"
#include "tool_curve.h"
#include "tools.h"
#include <array>
#include <span>
#include <unordered_map>

// IGES reader: global-section facts and a wireframe of the curves and of the isolines of the surfaces.
// A file is a list of 80-column records tagged S, G, D, P or T in column 73. Directory entries are small structs,
// parameter text stays as raw 64-column lines and an entity is only parsed when it is drawn. Everything is bounded.
namespace eve::tool {
namespace {
constexpr double pi = 3.14159265358979323846;
constexpr double notANumber = std::numeric_limits<double>::quiet_NaN();
constexpr size_t chunkBytes = 2 * MiB, recordBytes = 80, dataBytes = 64, maxEntities = 1'000'000, maxGlobal = 64 * 1024,
                 maxNumbers = 400'000, maxStart = 2048, maxDepth = 8, maxMembers = 20'000, maxDots = 20'000;
constexpr uint64_t maxRecords = 5'000'000;

struct Affine {
    std::array<double, 9> m{1, 0, 0, 0, 1, 0, 0, 0, 1};
    Vec t;
    [[nodiscard]] Vec operator()(const Vec& p) const noexcept {
        return {m[0] * p.x + m[1] * p.y + m[2] * p.z + t.x, m[3] * p.x + m[4] * p.y + m[5] * p.z + t.y,
                m[6] * p.x + m[7] * p.y + m[8] * p.z + t.z};
    }
    // Applies `inner` first and this transformation second.
    [[nodiscard]] Affine after(const Affine& inner) const noexcept {
        Affine out;
        for (size_t r = 0; r < 3; ++r)
            for (size_t c = 0; c < 3; ++c)
                out.m[r * 3 + c] = m[r * 3] * inner.m[c] + m[r * 3 + 1] * inner.m[3 + c] + m[r * 3 + 2] * inner.m[6 + c];
        out.t = (*this)(inner.t);
        return out;
    }
};

// One directory entry (two 80-column records).
struct Entity {
    uint32_t seq{};         // sequence number of its first directory record: what other entities point at
    uint32_t param{};       // first parameter record
    int32_t matrix{};       // pointer to a transformation matrix
    int32_t color{};        // 1..8 standard colours, negative: pointer to a colour definition
    uint16_t type{}, form{}, lines{};
    uint8_t blank{}, use{};
};
struct ParamRecord {
    uint32_t seq{}, back{};
};

// Sequence numbers count up from 1 in step with the records, which makes the guess exact; the search covers odd files.
template <class T>
[[nodiscard]] const T* find(const std::vector<T>& items, uint32_t seq, size_t guess) noexcept {
    if (guess < items.size() && items[guess].seq == seq) return &items[guess];
    const auto it = std::ranges::lower_bound(items, seq, {}, &T::seq);
    return it != items.end() && it->seq == seq ? std::to_address(it) : nullptr;
}

[[nodiscard]] int32_t integerField(Text s) noexcept {
    s = trim(s);
    if (!s.empty() && s.front() == '+') s.remove_prefix(1);
    int32_t value{};
    const auto result = std::from_chars(s.data(), s.data() + s.size(), value);
    return result.ec == std::errc{} ? value : 0;
}
// A Fortran style real ("1.5D-3") or integer. Blank is the default value 0; anything else is not a number.
[[nodiscard]] double number(Text token) noexcept {
    token = trim(token);
    if (token.empty()) return 0;
    std::array<char, 48> buffer;
    if (token.size() >= buffer.size()) return notANumber;
    for (size_t i = 0; i < token.size(); ++i) buffer[i] = token[i] == 'D' || token[i] == 'd' ? 'E' : token[i];
    const auto value = parseNumber(Text(buffer.data(), token.size()));
    return value ? *value : notANumber;
}
[[nodiscard]] size_t toCount(double v, size_t cap = maxNumbers) noexcept {
    if (!(v >= 0)) return 0;
    return v >= static_cast<double>(cap) ? cap : static_cast<size_t>(v);
}
[[nodiscard]] int toInt(double v) noexcept { return v > -1e9 && v < 1e9 ? static_cast<int>(v) : 0; }
[[nodiscard]] uint32_t toPointer(double v) noexcept {
    v = std::abs(v);
    return v >= 1 && v < 4e9 ? static_cast<uint32_t>(v) : 0;
}
[[nodiscard]] size_t guessOf(uint32_t pointer, uint32_t step) noexcept { return pointer ? (pointer - 1) / step : 0; }

// Two-digit fields of the status number ("00010200").
[[nodiscard]] uint8_t pair(Text s, size_t at) noexcept {
    auto d = [&](size_t i) { return i < s.size() && digit(s[i]) ? s[i] - '0' : 0; };
    return static_cast<uint8_t>(d(at) * 10 + d(at + 1));
}

// A parameter record: values separated by the delimiter and ended by the record delimiter; "nHtext" strings are
// skipped by their declared length.
class Params {
public:
    Params(Text text, char delimiter, char record) : s_(text), delimiter_(delimiter), record_(record) {}
    void delimiters(char delimiter, char record) noexcept {
        delimiter_ = delimiter;
        record_ = record;
    }
    [[nodiscard]] bool next(Text& token, bool& string) noexcept {
        if (done_) return false;
        size_t begin = i_;
        while (begin < s_.size() && s_[begin] == ' ') ++begin;
        size_t digits = begin;
        while (digits < s_.size() && digit(s_[digits])) ++digits;
        size_t end = begin;
        string = false;
        if (digits > begin && digits < s_.size() && s_[digits] == 'H') {
            size_t length = 0;
            for (size_t k = begin; k < digits && length < s_.size(); ++k) length = length * 10 + static_cast<size_t>(s_[k] - '0');
            const size_t from = digits + 1;
            length = std::min(length, s_.size() - from);
            end = from + length;
            while (end < s_.size() && s_[end] == ' ') ++end;
            token = s_.substr(from, length);
            string = true;
            if (end < s_.size() && s_[end] != delimiter_ && s_[end] != record_) {
                // Some exporters declare a wrong length: the text then ends at the next delimiter.
                end = from;
                while (end < s_.size() && s_[end] != delimiter_ && s_[end] != record_) ++end;
                token = s_.substr(from, end - from);
            }
        } else {
            while (end < s_.size() && s_[end] != delimiter_ && s_[end] != record_) ++end;
            token = trim(s_.substr(begin, end - begin));
        }
        if (end >= s_.size()) {
            done_ = true;
            i_ = s_.size();
        } else {
            done_ = s_[end] == record_;
            i_ = end + 1;
        }
        return true;
    }

private:
    Text s_;
    size_t i_ = 0;
    char delimiter_, record_;
    bool done_ = false;
};

[[nodiscard]] bool drawable(unsigned type) noexcept {
    switch (type) {
    case 100: case 102: case 104: case 106: case 110: case 112: case 116: case 126: case 128: case 408: return true;
    default: return false;
    }
}
[[nodiscard]] bool isCurve(unsigned type) noexcept {
    switch (type) {
    case 100: case 104: case 106: case 110: case 112: case 126: return true;
    default: return false;
    }
}

constexpr std::array<uint32_t, 8> palette{0x000000, 0xff0000, 0x00ff00, 0x0000ff, 0xffff00, 0xff00ff, 0x00ffff, 0xffffff};

constexpr auto entityNames = std::to_array<std::pair<uint16_t, Text>>({
    {100, "CIRCULAR_ARC"}, {102, "COMPOSITE_CURVE"}, {104, "CONIC_ARC"}, {106, "COPIOUS_DATA"}, {108, "PLANE"}, {110, "LINE"},
    {112, "PARAMETRIC_SPLINE_CURVE"}, {114, "PARAMETRIC_SPLINE_SURFACE"}, {116, "POINT"}, {118, "RULED_SURFACE"},
    {120, "SURFACE_OF_REVOLUTION"}, {122, "TABULATED_CYLINDER"}, {123, "DIRECTION"}, {124, "TRANSFORMATION_MATRIX"},
    {125, "FLASH"}, {126, "RATIONAL_B_SPLINE_CURVE"}, {128, "RATIONAL_B_SPLINE_SURFACE"}, {130, "OFFSET_CURVE"},
    {140, "OFFSET_SURFACE"}, {141, "BOUNDARY"}, {142, "CURVE_ON_SURFACE"}, {143, "BOUNDED_SURFACE"}, {144, "TRIMMED_SURFACE"},
    {186, "MANIFOLD_SOLID_BREP"}, {202, "ANGULAR_DIMENSION"}, {206, "DIAMETER_DIMENSION"}, {210, "GENERAL_LABEL"},
    {212, "GENERAL_NOTE"}, {214, "LEADER"}, {216, "LINEAR_DIMENSION"}, {222, "RADIUS_DIMENSION"}, {230, "SECTIONED_AREA"},
    {308, "SUBFIGURE_DEFINITION"}, {314, "COLOR_DEFINITION"}, {402, "ASSOCIATIVITY_INSTANCE"}, {404, "DRAWING"},
    {406, "PROPERTY"}, {408, "SUBFIGURE_INSTANCE"}, {410, "VIEW"}, {412, "RECTANGULAR_ARRAY"}, {414, "CIRCULAR_ARRAY"},
    {502, "VERTEX_LIST"}, {504, "EDGE_LIST"}, {508, "LOOP"}, {510, "FACE"}, {514, "SHELL"}});

[[nodiscard]] std::wstring entityName(unsigned type) {
    for (const auto& [id, name] : entityNames)
        if (id == type) return widen(name);
    return std::format(L"ENTITY_{}", type);
}

[[nodiscard]] std::wstring versionName(int flag) {
    switch (flag) {
    case 1: return L"1.0";
    case 2: return L"ANSI Y14.26M-1981";
    case 3: return L"2.0";
    case 4: return L"3.0";
    case 5: return L"ANSI Y14.26M-1987";
    case 6: return L"4.0";
    case 7: return L"ANSI Y14.26M-1989";
    case 8: return L"5.0";
    case 9: return L"5.1";
    case 10: return L"5.2";
    case 11: return L"5.3";
    default: return {};
    }
}

[[nodiscard]] std::wstring unitName(int flag, const std::wstring& named) {
    switch (flag) {
    case 1: return L"in";
    case 2: return L"mm";
    case 4: return L"ft";
    case 5: return L"mi";
    case 6: return L"m";
    case 7: return L"km";
    case 8: return L"mil";
    case 9: return L"\u00b5m";
    case 10: return L"cm";
    case 11: return L"\u00b5in";
    default: return named;
    }
}

[[nodiscard]] bool allDigits(Text s) noexcept {
    return !s.empty() && std::ranges::all_of(s, [](char c) { return digit(c); });
}
// "yymmdd.hhmmss" or "yyyymmdd.hhmmss" as "yyyy-mm-dd hh:mm:ss".
[[nodiscard]] std::wstring stamp(Text raw) {
    raw = trim(raw);
    const size_t dot = raw.find('.');
    if ((dot != 6 && dot != 8) || raw.size() != dot + 7 || !allDigits(raw.substr(0, dot)) || !allDigits(raw.substr(dot + 1)))
        return widen(raw);
    const int yy = integerField(raw.substr(0, dot - 4));
    const int year = dot == 8 ? yy : yy < 70 ? 2000 + yy : 1900 + yy;
    return std::format(L"{:04}-{}-{} {}:{}:{}", year, widen(raw.substr(dot - 4, 2)), widen(raw.substr(dot - 2, 2)),
                       widen(raw.substr(dot + 1, 2)), widen(raw.substr(dot + 3, 2)), widen(raw.substr(dot + 5, 2)));
}

class Iges {
public:
    Iges(Reader& reader, const Limits& limits)
        : reader_(reader), deadline_(limits.time), scanDeadline_(limits.time * 7 / 10), directoryBudget_(limits.bytes / 3) {}
    [[nodiscard]] Scene run();

private:
    using Color = std::optional<uint32_t>;

    void scan(uint64_t offset, bool guard);
    void feed(Text text, bool first);
    void record(Text line);
    void directory(Text line, uint32_t seq);
    void parameter(Text line, uint32_t seq);
    void global();
    void locateParameters();
    [[nodiscard]] bool numbersOf(const Entity& e);
    [[nodiscard]] Affine matrixOf(int32_t pointer, int depth);
    [[nodiscard]] Color colorOf(int32_t value);
    void claim(const Entity& e);
    void draw();
    void entity(size_t index, const Affine& parent, Color inherited, size_t depth);
    void put(std::span<const Vec> points, const Affine& xf, Color color);
    void arc(const Affine& xf, Color color);
    void conic(unsigned form, const Affine& xf, Color color);
    void copious(const Entity& e, const Affine& xf, Color color);
    void parametric(const Affine& xf, Color color);
    void spline(const Affine& xf, Color color);
    void surface(const Affine& xf, Color color);
    [[nodiscard]] Scene build();
    [[nodiscard]] std::wstring text(size_t index) const;

    Reader& reader_;
    Deadline deadline_, scanDeadline_;
    uint64_t directoryBudget_;
    uint64_t scanOffset_ = 0;
    uint64_t records_ = 0, visits_ = 0;
    size_t stride_ = 0;
    bool fixed_ = false, pending_ = false, terminated_ = false, stop_ = false, capped_ = false, timeCut_ = false,
         directoryCut_ = false, directorySkipped_ = false, cut_ = false;
    std::string carry_, start_, global_, pdata_, text_;
    std::array<std::string, 27> g_;
    char delimiter_ = ',', record_ = ';';
    Entity pendingEntity_;
    std::vector<Entity> entities_;
    std::vector<ParamRecord> params_;
    std::vector<bool> claimed_;
    std::unordered_map<uint16_t, uint64_t> typeCounts_;
    std::unordered_map<uint32_t, Affine> matrices_;
    std::unordered_map<uint32_t, Color> colors_;
    std::vector<double> nums_;
    std::vector<Vec> pts_;
    int inner_ = 3;
    int curveSamples_ = 64, lineSamples_ = 32;
    Wire wire_;
};

// ---- Reading ----
void Iges::feed(Text text, bool first) {
    if (first) {
        const Text head = text.substr(0, 4096);
        const size_t eol = head.find_first_of("\r\n");
        fixed_ = eol == Text::npos && reader_.size() >= 2 * recordBytes;
        stride_ = fixed_ ? recordBytes : eol == Text::npos ? 0 : eol + (head[eol] == '\r' && eol + 1 < head.size() && head[eol + 1] == '\n' ? 2 : 1);
    }
    size_t i = 0;
    while (i < text.size() && !terminated_ && !stop_) {
        if (fixed_) {
            const size_t take = std::min(recordBytes - carry_.size(), text.size() - i);
            carry_.append(text.substr(i, take));
            i += take;
            if (carry_.size() < recordBytes) break;
            record(carry_);
            carry_.clear();
            continue;
        }
        const size_t end = text.find_first_of("\r\n", i);
        if (end == Text::npos) {
            if (carry_.size() < 4096) carry_.append(text.substr(i));
            break;
        }
        if (carry_.empty()) {
            record(text.substr(i, end - i));
        } else {
            carry_.append(text.substr(i, end - i));
            record(carry_);
            carry_.clear();
        }
        i = end + 1;
    }
}

void Iges::scan(uint64_t offset, bool guard) {
    const uint64_t size = reader_.size();
    const bool first = offset == 0;
    carry_.clear();
    bool head = first;
    while (offset < size && !terminated_ && !stop_) {
        if (scanDeadline_.expired()) {
            timeCut_ = true;
            break;
        }
        if (guard && params_.empty() && !entities_.empty() && reader_.requested() >= directoryBudget_) {
            directoryCut_ = true;
            break;
        }
        const auto chunk = reader_.read(offset, chunkBytes);
        if (chunk.empty()) break;
        offset += chunk.size();
        feed(chars(chunk), head);
        head = false;
    }
    scanOffset_ = offset;
    if (offset >= size && !carry_.empty() && !terminated_ && !stop_) record(carry_);
    carry_.clear();
}

void Iges::record(Text line) {
    if (line.size() < 73) return;
    if (++records_ > maxRecords) {
        stop_ = capped_ = true;
        return;
    }
    const auto seq = static_cast<uint32_t>(std::max(0, integerField(line.substr(73, 7))));
    switch (line[72]) {
    case 'S':
        if (start_.size() < maxStart) {
            start_.append(trim(line.substr(0, 72)));
            start_ += ' ';
        }
        break;
    case 'G':
        if (global_.size() < maxGlobal) global_.append(line.substr(0, 72));
        break;
    case 'D': directory(line, seq); break;
    case 'P': parameter(line, seq); break;
    case 'T': terminated_ = true; break;
    default: break;
    }
}

void Iges::directory(Text line, uint32_t seq) {
    if (entities_.size() >= maxEntities) {
        stop_ = capped_ = true;
        return;
    }
    auto field = [&](size_t k) { return integerField(line.substr(k * 8, 8)); };
    if (!pending_) {
        pendingEntity_ = {};
        pendingEntity_.seq = seq;
        pendingEntity_.type = static_cast<uint16_t>(std::clamp(field(0), 0, 65535));
        pendingEntity_.param = static_cast<uint32_t>(std::max(0, field(1)));
        pendingEntity_.matrix = field(6);
        const Text status = line.substr(64, 8);
        pendingEntity_.blank = pair(status, 0);
        pendingEntity_.use = pair(status, 4);
        pending_ = true;
        return;
    }
    pendingEntity_.color = field(2);
    pendingEntity_.lines = static_cast<uint16_t>(std::clamp(field(3), 0, 65535));
    pendingEntity_.form = static_cast<uint16_t>(std::clamp(field(4), 0, 65535));
    entities_.push_back(pendingEntity_);
    ++typeCounts_[pendingEntity_.type];
    pending_ = false;
}

void Iges::parameter(Text line, uint32_t seq) {
    params_.push_back({seq, static_cast<uint32_t>(std::max(0, integerField(line.substr(64, 8))))});
    pdata_.append(line.substr(0, dataBytes));
}

void Iges::global() {
    // The first parameters declare the delimiters ("1H,,1H;" by default); the first one is read with its own character
    // and no record delimiter is known yet (a parameter delimiter of ';' must not end the record).
    const auto own = [](char c) { return c > ' ' && c < 127 && !digit(c) && c != 'H'; };
    char delimiter = global_.size() >= 3 && global_.starts_with("1H") && own(global_[2]) ? global_[2] : ',', record = '\0';
    Params p(global_, delimiter, record);
    Text token;
    bool string = false;
    if (p.next(token, string) && string && token.size() == 1) delimiter = token.front();
    p.delimiters(delimiter, record);
    record = p.next(token, string) && string && token.size() == 1 ? token.front() : ';';
    p.delimiters(delimiter, record);
    delimiter_ = delimiter;
    record_ = record;
    for (size_t k = 3; k < g_.size() && p.next(token, string); ++k) g_[k] = std::string(token);
}

// The directory filled its share of the budget: jump to the parameter section using the terminate record.
void Iges::locateParameters() {
    const uint64_t size = reader_.size();
    if (stride_ < recordBytes || size < 4 * stride_) return;
    // Fixed records run back to back, so the last whole one is the terminate record; otherwise it is on the last line.
    const size_t window = fixed_ ? recordBytes : 3 * stride_;
    const auto tail = reader_.read(fixed_ ? (size / recordBytes - 1) * recordBytes : size - std::min<uint64_t>(size, window), window);
    Text rest = chars(tail);
    Text last;
    while (!rest.empty()) {
        const size_t end = fixed_ ? Text::npos : rest.find_first_of("\r\n");
        const Text line = rest.substr(0, end);
        if (line.size() >= 73 && line[72] == 'T') last = line;
        if (end == Text::npos) break;
        rest.remove_prefix(end + 1);
    }
    if (last.size() < 32 || last[0] != 'S' || last[8] != 'G' || last[16] != 'D' || last[24] != 'P') return;
    const auto count = [&](size_t at) { return static_cast<uint64_t>(std::max(0, integerField(last.substr(at, 7)))); };
    const uint64_t offset = (count(1) + count(9) + count(17)) * stride_;
    if (offset >= size) return;
    directorySkipped_ = entities_.size() * 2 < count(17);
    pending_ = false;
    directoryCut_ = false;
    scan(offset, false);
}

// ---- Entity access ----
bool Iges::numbersOf(const Entity& e) {
    nums_.clear();
    const auto* first = find(params_, e.param, e.param ? e.param - 1 : 0);
    if (!first) return false;
    const auto begin = static_cast<size_t>(first - params_.data());
    const size_t lines = e.lines ? e.lines : 1;
    text_.clear();
    for (size_t k = begin; k < params_.size() && k < begin + lines; ++k) text_.append(pdata_, k * dataBytes, dataBytes);
    Params p(text_, delimiter_, record_);
    Text token;
    bool string = false, head = true;
    while (p.next(token, string)) {
        if (head) {
            head = false;
            if (string || integerField(token) != e.type) return false;
            continue;
        }
        if (nums_.size() >= maxNumbers) return false;
        nums_.push_back(string ? notANumber : number(token));
    }
    return true;
}

Affine Iges::matrixOf(int32_t pointer, int depth) {
    if (pointer <= 0 || depth > 4) return {};
    const auto seq = static_cast<uint32_t>(pointer);
    const auto* e = find(entities_, seq, guessOf(seq, 2));
    if (!e || e->type != 124) return {};
    const auto index = static_cast<uint32_t>(e - entities_.data());
    if (const auto it = matrices_.find(index); it != matrices_.end()) return it->second;
    Affine result;
    if (numbersOf(*e) && nums_.size() >= 12) {
        Affine raw;
        raw.m = {nums_[0], nums_[1], nums_[2], nums_[4], nums_[5], nums_[6], nums_[8], nums_[9], nums_[10]};
        raw.t = {nums_[3], nums_[7], nums_[11]};
        const bool valid = std::ranges::all_of(raw.m, [](double v) { return std::isfinite(v); }) && finite(raw.t);
        if (valid) result = matrixOf(e->matrix, depth + 1).after(raw);
    }
    matrices_.emplace(index, result);
    return result;
}

Iges::Color Iges::colorOf(int32_t value) {
    if (value >= 1 && value <= 8) return palette[static_cast<size_t>(value - 1)];
    if (value >= 0) return std::nullopt;
    const auto seq = static_cast<uint32_t>(-static_cast<int64_t>(value));
    if (const auto it = colors_.find(seq); it != colors_.end()) return it->second;
    Color result;
    const auto* e = find(entities_, seq, guessOf(seq, 2));
    if (e && e->type == 314 && numbersOf(*e) && nums_.size() >= 3) {
        auto channel = [&](double percent) {
            return static_cast<uint32_t>(std::lround(std::clamp(std::isfinite(percent) ? percent : 0., 0., 100.) * 2.55));
        };
        result = channel(nums_[0]) << 16 | channel(nums_[1]) << 8 | channel(nums_[2]);
    }
    colors_.emplace(seq, result);
    return result;
}

// Members of composite curves and subfigures are drawn through their owner.
void Iges::claim(const Entity& e) {
    if (!numbersOf(e)) return;
    const size_t at = e.type == 102 ? 0 : 2;
    if (nums_.size() <= at) return;
    const size_t count = std::min(toCount(nums_[at]), maxMembers);
    for (size_t k = 0; k < count && at + 1 + k < nums_.size(); ++k) {
        const auto seq = toPointer(nums_[at + 1 + k]);
        if (const auto* child = find(entities_, seq, guessOf(seq, 2))) claimed_[static_cast<size_t>(child - entities_.data())] = true;
    }
}

// ---- Drawing ----
void Iges::put(std::span<const Vec> points, const Affine& xf, Color color) {
    if (points.empty()) return;
    wire_.begin(color.value_or(0), !color);
    for (const auto& p : points) {
        const Vec q = xf(p);
        wire_.add(q.x, q.y, q.z);
    }
    wire_.end();
}

void Iges::arc(const Affine& xf, Color color) {
    const auto& n = nums_;
    if (n.size() < 7) return;
    const double cx = n[1], cy = n[2], sx = n[3] - cx, sy = n[4] - cy, ex = n[5] - cx, ey = n[6] - cy;
    const double r1 = std::hypot(sx, sy), r2 = std::hypot(ex, ey), a1 = std::atan2(sy, sx);
    double sweep = std::atan2(ey, ex) - a1;
    if (!(r1 > 0) || !std::isfinite(r2) || !std::isfinite(sweep) || !std::isfinite(n[0])) return;
    if (sweep <= 1e-9) sweep += 2 * pi;     // the end point equal to the start point is a full circle
    const int steps = std::clamp(static_cast<int>(std::ceil(sweep / (pi / 24))), 4, std::max(8, curveSamples_));
    pts_.clear();
    for (int i = 0; i <= steps; ++i) {
        const double t = static_cast<double>(i) / steps, a = a1 + sweep * t, r = r1 + (r2 - r1) * t;
        pts_.push_back({cx + r * std::cos(a), cy + r * std::sin(a), n[0]});
    }
    put(pts_, xf, color);
}

// A, B, C, D, E, F, ZT, start (x, y), end (x, y) of A x^2 + B xy + C y^2 + D x + E y + F = 0; only ellipses are
// followed, the other conics show as the chord between their end points.
void Iges::conic(unsigned form, const Affine& xf, Color color) {
    const auto& n = nums_;
    if (n.size() < 11) return;
    const double A = n[0], B = n[1], C = n[2], D = n[3], E = n[4], F = n[5], z = n[6];
    const Vec s{n[7], n[8], z}, e{n[9], n[10], z};
    pts_.clear();
    const double det = 4 * A * C - B * B;
    if (form == 1 && det > 0 && std::isfinite(det)) {
        const double xc = (B * E - 2 * C * D) / det, yc = (B * D - 2 * A * E) / det;
        const double f = F + 0.5 * (D * xc + E * yc), phi = 0.5 * std::atan2(B, A - C);
        const double c = std::cos(phi), sn = std::sin(phi);
        const double l1 = A * c * c + B * c * sn + C * sn * sn, l2 = A * sn * sn - B * c * sn + C * c * c;
        if (l1 != 0 && l2 != 0 && -f / l1 > 0 && -f / l2 > 0) {
            const double a1 = std::sqrt(-f / l1), a2 = std::sqrt(-f / l2);
            auto angle = [&](const Vec& p) {
                const double dx = p.x - xc, dy = p.y - yc;
                return std::atan2((-dx * sn + dy * c) / a2, (dx * c + dy * sn) / a1);
            };
            const double t1 = angle(s);
            double sweep = angle(e) - t1;
            if (std::isfinite(sweep)) {
                if (sweep <= 1e-9) sweep += 2 * pi;
                const int steps = std::clamp(static_cast<int>(std::ceil(sweep / (pi / 24))), 4, std::max(8, curveSamples_));
                for (int i = 0; i <= steps; ++i) {
                    const double t = t1 + sweep * i / steps, u = a1 * std::cos(t), v = a2 * std::sin(t);
                    pts_.push_back({xc + u * c - v * sn, yc + u * sn + v * c, z});
                }
            }
        }
    }
    if (pts_.empty()) pts_ = {s, e};
    put(pts_, xf, color);
}

// IP, N, then ZT and (x, y) pairs, (x, y, z) triples or (x, y, z, i, j, k) sextuples.
void Iges::copious(const Entity& e, const Affine& xf, Color color) {
    const auto& n = nums_;
    if (n.size() < 2) return;
    const int ip = toInt(n[0]);
    if (ip < 1 || ip > 3) return;
    const size_t width = ip == 1 ? 2 : ip == 2 ? 3 : 6, declared = toCount(n[1]);
    size_t at = 2;
    double z = 0;
    if (ip == 1) {
        if (n.size() < 3) return;
        z = n[2];
        at = 3;
    }
    const size_t count = std::min(declared, (n.size() - at) / width);
    pts_.clear();
    for (size_t k = 0; k < count; ++k) {
        const double* v = &n[at + k * width];
        pts_.push_back({v[0], v[1], ip == 1 ? z : v[2]});
    }
    if (e.form >= 1 && e.form <= 3) {      // forms 1 to 3 are unconnected points
        for (size_t k = 0; k < pts_.size() && k < maxDots; ++k) put(std::span<const Vec>(&pts_[k], 1), xf, color);
        return;
    }
    put(pts_, xf, color);
}

// CTYPE, H, NDIM, N, T(1..N+1), then per segment x, y and z cubic coefficients A, B, C, D.
void Iges::parametric(const Affine& xf, Color color) {
    const auto& n = nums_;
    if (n.size() < 5) return;
    const size_t segments = toCount(n[3], 50'000);
    if (!segments || n.size() < 4 + (segments + 1) + 12 * segments) return;
    const double* t = &n[4];
    const double* c = &n[4 + segments + 1];
    pts_.clear();
    for (size_t i = 0; i < segments; ++i, c += 12) {
        const double span = t[i + 1] - t[i];
        if (!(span >= 0) || !std::isfinite(span)) continue;
        for (int k = i ? 1 : 0; k <= 6; ++k) {
            const double s = span * k / 6;
            auto poly = [&](const double* q) { return q[0] + s * (q[1] + s * (q[2] + s * q[3])); };
            pts_.push_back({poly(c), poly(c + 4), poly(c + 8)});
        }
    }
    put(pts_, xf, color);
}

// K, M, PROP1..4, knots T(0..K+M+1), weights W(0..K), control points (x, y, z) (0..K).
void Iges::spline(const Affine& xf, Color color) {
    const auto& n = nums_;
    if (n.size() < 6) return;
    const size_t k = toCount(n[0], 200'000);
    const int degree = toInt(n[1]);
    if (degree < 1 || degree > 15) return;
    const size_t count = k + 1, d = static_cast<size_t>(degree);
    if (count <= d || n.size() < 6 + (count + d + 1) + count + 3 * count) return;
    const std::span<const double> knots(&n[6], count + d + 1), weights(&n[6 + count + d + 1], count);
    const double* q = &n[6 + count + d + 1 + count];
    std::vector<Vec> control(count);
    for (size_t i = 0; i < count; ++i) control[i] = {q[3 * i], q[3 * i + 1], q[3 * i + 2]};
    const int samples = std::clamp(static_cast<int>(std::min<size_t>(count, 4000) * 4), 16, std::max(16, curveSamples_ * 4));
    pts_.clear();
    if (!sampleBSpline(control, knots, degree, weights, samples, pts_)) {
        pts_ = control;
    }
    put(pts_, xf, color);
}

// K1, K2, M1, M2, PROP1..5, knots S, knots T, weights, control points (x, y, z); i (u) runs fastest.
void Iges::surface(const Affine& xf, Color color) {
    const auto& n = nums_;
    if (n.size() < 9) return;
    const int k1 = toInt(n[0]), k2 = toInt(n[1]), m1 = toInt(n[2]), m2 = toInt(n[3]);
    if (k1 < 1 || k2 < 1 || m1 < 1 || m2 < 1 || m1 > 15 || m2 > 15) return;
    const auto n1 = static_cast<size_t>(k1) + 1, n2 = static_cast<size_t>(k2) + 1;
    if (n1 <= static_cast<size_t>(m1) || n2 <= static_cast<size_t>(m2) || n1 * n2 > 200'000) return;
    const size_t ks = n1 + static_cast<size_t>(m1) + 1, kt = n2 + static_cast<size_t>(m2) + 1, cells = n1 * n2;
    if (n.size() < 9 + ks + kt + 4 * cells) return;
    const std::span<const double> knotsU(&n[9], ks), knotsV(&n[9 + ks], kt), weights(&n[9 + ks + kt], cells);
    const double* net = &n[9 + ks + kt + cells];
    std::vector<Vec> control;
    std::vector<double> w;
    auto iso = [&](bool fixU, double t) {
        const size_t nf = fixU ? n1 : n2, nv = fixU ? n2 : n1;
        const int pf = fixU ? m1 : m2, pv = fixU ? m2 : m1;
        const auto kf = fixU ? knotsU : knotsV, kv = fixU ? knotsV : knotsU;
        const size_t span = knotSpan(kf, nf, pf, t);
        std::array<double, 16> basis{};
        basisFunctions(kf, span, pf, t, basis);
        control.assign(nv, {});
        w.assign(nv, 0);
        for (size_t v = 0; v < nv; ++v) {
            double hx = 0, hy = 0, hz = 0, hw = 0;
            for (size_t r = 0; r <= static_cast<size_t>(pf); ++r) {
                const size_t f = span - static_cast<size_t>(pf) + r, cell = fixU ? f + v * n1 : v + f * n1;
                const double wt = weights[cell] * basis[r];
                hx += net[3 * cell] * wt;
                hy += net[3 * cell + 1] * wt;
                hz += net[3 * cell + 2] * wt;
                hw += wt;
            }
            if (!(std::abs(hw) > 1e-12)) return;
            control[v] = {hx / hw, hy / hw, hz / hw};
            w[v] = hw;
        }
        pts_.clear();
        if (sampleBSpline(control, kv, pv, w, lineSamples_, pts_)) put(pts_, xf, color);
    };
    for (int direction = 0; direction < 2; ++direction) {
        const bool fixU = direction == 0;
        const auto knots = fixU ? knotsU : knotsV;
        const size_t count = fixU ? n1 : n2;
        const auto degree = static_cast<size_t>(fixU ? m1 : m2);
        const double lo = knots[degree], hi = knots[count];
        if (!(hi > lo)) continue;
        for (int k = 0; k <= inner_ + 1; ++k) iso(fixU, lo + (hi - lo) * k / (inner_ + 1));
    }
}

void Iges::entity(size_t index, const Affine& parent, Color inherited, size_t depth) {
    // Composite curves and subfigures may list each other over and over: the visits are paid for with time.
    if (depth > maxDepth || cut_) return;
    if ((++visits_ & 15) == 0 && deadline_.expired()) {
        cut_ = true;
        return;
    }
    const Entity e = entities_[index];
    if (!drawable(e.type)) return;
    const Affine xf = parent.after(matrixOf(e.matrix, 0));
    const Color own = colorOf(e.color), color = own ? own : inherited;
    if (!numbersOf(e)) return;
    switch (e.type) {
    case 100: arc(xf, color); break;
    case 104: conic(e.form, xf, color); break;
    case 106: copious(e, xf, color); break;
    case 110:
        if (nums_.size() >= 6) {
            pts_ = {{nums_[0], nums_[1], nums_[2]}, {nums_[3], nums_[4], nums_[5]}};
            put(pts_, xf, color);
        }
        break;
    case 112: parametric(xf, color); break;
    case 116:
        if (nums_.size() >= 3) {
            const Vec p{nums_[0], nums_[1], nums_[2]};
            put(std::span<const Vec>(&p, 1), xf, color);
        }
        break;
    case 126: spline(xf, color); break;
    case 128: surface(xf, color); break;
    case 102: {
        std::vector<uint32_t> members;
        const size_t count = nums_.empty() ? 0 : std::min(toCount(nums_[0]), maxMembers);
        for (size_t k = 0; k < count && 1 + k < nums_.size(); ++k) members.push_back(toPointer(nums_[1 + k]));
        for (const auto seq : members)
            if (const auto* child = find(entities_, seq, guessOf(seq, 2)))
                entity(static_cast<size_t>(child - entities_.data()), xf, color, depth + 1);
        break;
    }
    case 408: {
        // DE of the definition, then the translation and the scale of this instance.
        if (nums_.size() < 5) break;
        const auto seq = toPointer(nums_[0]);
        const double scale = std::isfinite(nums_[4]) && nums_[4] != 0 ? nums_[4] : 1;
        Affine place;
        place.m = {scale, 0, 0, 0, scale, 0, 0, 0, scale};
        place.t = {nums_[1], nums_[2], nums_[3]};
        const auto* definition = find(entities_, seq, guessOf(seq, 2));
        if (!definition || definition->type != 308 || !numbersOf(*definition) || nums_.size() < 3) break;
        std::vector<uint32_t> members;
        const size_t count = std::min(toCount(nums_[2]), maxMembers);
        for (size_t k = 0; k < count && 3 + k < nums_.size(); ++k) members.push_back(toPointer(nums_[3 + k]));
        const Affine world = xf.after(place);
        for (const auto member : members)
            if (const auto* child = find(entities_, member, guessOf(member, 2)))
                entity(static_cast<size_t>(child - entities_.data()), world, color, depth + 1);
        break;
    }
    default: break;
    }
}

void Iges::draw() {
    const size_t count = entities_.size();
    claimed_.assign(count, false);
    size_t curves = 0, surfaces = 0;
    for (size_t i = 0; i < count; ++i) {
        if ((i & 255) == 255 && deadline_.expired()) {
            cut_ = true;
            return;
        }
        const Entity& e = entities_[i];
        if (e.type == 102 || e.type == 308) claim(e);
        if (e.blank) continue;
        if (isCurve(e.type)) ++curves;
        if (e.type == 128) ++surfaces;
    }
    inner_ = surfaces <= 1500 ? 3 : surfaces <= 6000 ? 1 : 0;
    const auto lines = static_cast<size_t>(2 * (inner_ + 2));
    lineSamples_ = static_cast<int>(std::clamp<size_t>(500'000 / std::max<size_t>(surfaces * lines, 1), 8, 48));
    curveSamples_ = static_cast<int>(std::clamp<size_t>(900'000 / std::max<size_t>(curves, 1), 8, 96));
    for (size_t i = 0; i < count; ++i) {
        if ((i & 63) == 63 && deadline_.expired()) {
            cut_ = true;
            break;
        }
        const Entity& e = entities_[i];
        // Definitions and parametric-space curves are not part of the model as such.
        if (claimed_[i] || e.blank || e.use == 2 || e.use == 5) continue;
        entity(i, Affine{}, std::nullopt, 0);
    }
}

// ---- Result ----
std::wstring Iges::text(size_t index) const {
    const auto& raw = g_[index];
    const auto value = trim(raw);
    return value.empty() ? std::wstring() : meaningful(archive::decodeName(value, 1252));
}

Scene Iges::build() {
    Scene scene;
    using F = Fact;
    const double dx = wire_.hi.x - wire_.lo.x, dy = wire_.hi.y - wire_.lo.y, dz = wire_.hi.z - wire_.lo.z;
    const bool flat = !wire_.empty() && dz <= 1e-6 * std::max(dx, dy);
    scene.view = flat ? View::plan : View::iso;
    scene.partial = (!terminated_ && scanOffset_ < reader_.size()) || timeCut_ || capped_ || cut_ || directorySkipped_ || wire_.full ||
                    reader_.failed;
    auto& facts = scene.facts;
    if (const auto version = versionName(toInt(number(g_[23]))); !version.empty())
        facts.push_back({L"IGES version", version, F::summary});
    auto name = text(3);
    if (name.empty()) {
        name = text(4);
        if (const auto slash = name.find_last_of(L"/\\"); slash != std::wstring::npos) name.erase(0, slash + 1);
    }
    if (!name.empty()) facts.push_back({L"Model name", name, F::summary});
    const std::wstring unit = unitName(toInt(number(g_[14])), text(15));
    if (!wire_.empty()) {
        std::wstring size = compact(dx) + L" \u00d7 " + compact(dy) + L" \u00d7 " + compact(dz);
        if (!unit.empty()) size += L" " + unit;
        facts.push_back({L"Model extents", std::move(size), F::summary | F::numeric});
    }
    if (!unit.empty()) facts.push_back({L"Model units", unit, F::plain});
    if (const double scale = number(g_[13]); std::isfinite(scale) && scale > 0 && std::abs(scale - 1) > 1e-9)
        facts.push_back({L"Model scale", compact(scale), F::numeric});
    if (const auto author = text(21); !author.empty()) facts.push_back({L"Model author", author, F::plain});
    if (const auto organization = text(22); !organization.empty()) facts.push_back({L"Model organization", organization, F::plain});
    const Text created = !trim(g_[25]).empty() ? trim(g_[25]) : trim(g_[18]);
    if (!created.empty()) facts.push_back({L"Model created", stamp(created), F::plain});
    if (const auto system = text(5); !system.empty()) facts.push_back({L"Authoring system", system, F::plain});
    if (const auto preprocessor = text(6); !preprocessor.empty() && preprocessor != text(5))
        facts.push_back({L"Preprocessor", preprocessor, F::plain});
    if (const auto description = meaningful(archive::decodeName(trim(start_), 1252)); !description.empty())
        facts.push_back({L"Model description", description, F::plain});
    if (!entities_.empty()) facts.push_back({L"IGES entities", std::to_wstring(entities_.size()) + (scene.partial ? L"+" : L""), F::plain});
    std::vector<std::pair<uint64_t, unsigned>> ranking;
    for (const auto& [type, count] : typeCounts_) ranking.emplace_back(count, type);
    std::ranges::sort(ranking, [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
    std::wstring kinds;
    for (size_t i = 0; i < ranking.size() && i < 5; ++i) {
        if (i) kinds += L", ";
        kinds += entityName(ranking[i].second) + L" " + std::to_wstring(ranking[i].first);
    }
    if (ranking.size() > 5) kinds += L", \u2026";
    if (!kinds.empty()) facts.push_back({L"Entity types", std::move(kinds), F::plain});
    scene.title = name;
    scene.wire = std::move(wire_);
    return scene;
}

Scene Iges::run() {
    scan(0, true);
    global();
    if (directoryCut_) locateParameters();
    draw();
    return build();
}
}

bool probeIges(Bytes prefix) {
    const Text s = chars(prefix);
    if (s.empty()) return true;
    const size_t limit = std::min(s.size(), recordBytes);
    for (size_t i = 0; i < limit; ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c == '\r' || c == '\n') {
            if (i < 73) return false;
            break;
        }
        if (c < 32 || c == 127) return false;
    }
    if (s.size() < 73) return true;
    if (s[72] != 'S') return false;
    bool digits = false;
    for (size_t i = 73; i < limit; ++i) {
        if (digit(s[i])) digits = true;
        else if (s[i] != ' ') return false;
    }
    return digits || s.size() <= 73;
}

Scene readIges(Reader& reader, const Limits& limits) {
    Iges iges(reader, limits);
    return iges.run();
}
}
#endif
