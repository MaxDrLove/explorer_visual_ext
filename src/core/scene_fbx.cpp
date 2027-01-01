#include "scene_fbx.h"

#include "tools.h"

#include <bit>
#include <charconv>
#include <unordered_map>

#if ENABLE_EXTRA_3D
namespace eve::scene {
namespace {
constexpr std::string_view binaryMagic{"Kaydara FBX Binary  \0\x1a", 22};   // the byte after it is 1 for big-endian files
constexpr size_t binaryHeader = 27;
constexpr size_t keptValues = 64;           // values kept per node; the rest is parsed and dropped
constexpr size_t maxModels = 200'000, maxGeometries = 100'000, maxLinks = 2'000'000;

template<class T> T swapped(T v) {
    if constexpr (sizeof(T) == 1) {
        return v;
    } else if constexpr (std::is_floating_point_v<T>) {
        using U = std::conditional_t<sizeof(T) == 4, uint32_t, uint64_t>;
        return std::bit_cast<T>(std::byteswap(std::bit_cast<U>(v)));
    } else {
        return std::byteswap(v);
    }
}

// An FBX array property: located in the file (binary) or already decoded (ASCII).
struct Array {
    bool present = false, tooLarge = false, big = false;
    char type = 0;                      // binary element type; 0 once decoded
    uint64_t offset = 0;
    uint32_t length = 0, encoding = 0, stored = 0;
    std::vector<float> floats;
    std::vector<int32_t> ints;
};

struct Value {
    char type = 0;                      // C Y I L F D N (numbers), S W (string, word), R (raw), f d l i b (arrays)
    double number = 0;
    int64_t integer = 0;
    std::string text;
    uint64_t offset = 0;
    uint32_t length = 0, encoding = 0, stored = 0;
};

struct Node {
    std::string name;
    std::vector<Value> values;
    bool children = false;
    uint64_t body = 0, end = 0;         // binary: where the children start and where the record ends
    Array array;                        // ASCII Vertices / PolygonVertexIndex, decoded while reading
};

class Reader {
public:
    virtual ~Reader() = default;
    // The next node of the current level, with its properties; false at the end of the level.
    virtual bool next(Node& node) = 0;
    // Enters the children of the node just read; up() leaves them, skipping whatever was not read.
    virtual void down(const Node& node) = 0;
    virtual void up() = 0;
    virtual Array array(Node& node) = 0;
};

size_t elementSize(char type) {
    switch (type) {
    case 'f':
    case 'i': return 4;
    case 'd':
    case 'l': return 8;
    default: return 1;
    }
}

bool isArrayType(char type) { return type == 'f' || type == 'd' || type == 'l' || type == 'i' || type == 'b'; }

class BinaryReader final : public Reader {
public:
    BinaryReader(const Source& source, const Limits& limits, const Deadline& deadline, uint32_t version, bool big)
        : src_(source), limits_(limits), deadline_(deadline), wide_(version >= 7500), big_(big),
          cursor_(binaryHeader), end_(source.size()) {}

    bool next(Node& node) override {
        deadline_.tick();
        if (++seen_ > limits_.nodes) throw Timeout{};
        node.values.clear();
        node.array = {};
        node.children = false;
        const uint64_t header = wide_ ? 25 : 13;
        if (end_ < header || cursor_ > end_ - header) return false;
        std::byte raw[25];
        src_.read(cursor_, raw, header);
        uint64_t endOffset, count, length;
        if (wide_) {
            std::memcpy(&endOffset, raw, 8);
            std::memcpy(&count, raw + 8, 8);
            std::memcpy(&length, raw + 16, 8);
            endOffset = fix(endOffset);
            count = fix(count);
            length = fix(length);
        } else {
            uint32_t v[3];
            std::memcpy(v, raw, 12);
            endOffset = fix(v[0]);
            count = fix(v[1]);
            length = fix(v[2]);
        }
        if (!endOffset) return false;
        const auto nameLength = std::to_integer<size_t>(raw[header - 1]);
        const uint64_t nameAt = cursor_ + header, propsAt = nameAt + nameLength;
        if (endOffset > end_ || propsAt > endOffset || length > endOffset - propsAt) corrupt("Bad FBX record");
        node.name.resize(nameLength);
        src_.read(nameAt, node.name.data(), nameLength);
        const uint64_t propsEnd = propsAt + length;
        uint64_t p = propsAt;
        // FBX 5.x-6.x store Vertices and PolygonVertexIndex as one scalar property per element
        const bool wantsFloats = node.name == "Vertices", wantsInts = node.name == "PolygonVertexIndex";
        if ((wantsFloats || wantsInts) && count > 1 && p < propsEnd && isScalar(src_.get<char>(p))) {
            gather(node.array, p, propsEnd, count, wantsFloats);
            count = 0;
        }
        for (uint64_t i = 0; i < count && node.values.size() < keptValues; ++i) {
            if (p >= propsEnd) corrupt("Bad FBX property");
            Value v;
            v.type = src_.get<char>(p++);
            switch (v.type) {
            case 'C':
            case 'Y':
            case 'I':
            case 'L':
            case 'F':
            case 'D': scalar(v, p, propsEnd); break;
            case 'S':
            case 'R': blob(v, p, propsEnd); break;
            case 'f':
            case 'd':
            case 'l':
            case 'i':
            case 'b': packed(v, p, propsEnd); break;
            default: corrupt("Unknown FBX property type");
            }
            node.values.push_back(std::move(v));
        }
        node.body = propsEnd;
        node.end = endOffset;
        node.children = propsEnd < endOffset;
        cursor_ = endOffset;
        return true;
    }

    void down(const Node& node) override {
        if (frames_.size() >= limits_.depth) corrupt("FBX nesting too deep");
        frames_.push_back({node.end, end_});
        cursor_ = node.body;
        end_ = node.end;
    }

    void up() override {
        if (frames_.empty()) return;
        cursor_ = frames_.back().resume;
        end_ = frames_.back().end;
        frames_.pop_back();
    }

    Array array(Node& node) override {
        if (node.array.present) return std::move(node.array);
        Array a;
        for (const auto& v : node.values) {
            if (!isArrayType(v.type)) continue;
            a.present = true;
            a.type = v.type;
            a.offset = v.offset;
            a.length = v.length;
            a.encoding = v.encoding;
            a.stored = v.stored;
            a.big = big_;
            break;
        }
        return a;
    }

private:
    struct Frame {
        uint64_t resume, end;
    };

    template<class T> T fix(T v) const { return big_ ? swapped(v) : v; }

    static bool isScalar(char type) { return std::string_view("CYILFD").find(type) != std::string_view::npos; }

    void gather(Array& a, uint64_t& p, uint64_t end, uint64_t count, bool floats) const {
        a.present = true;
        const size_t cap = limits_.array / 4;
        for (uint64_t i = 0; i < count; ++i) {
            deadline_.tick();
            if (p >= end) corrupt("Bad FBX property");
            Value v;
            v.type = src_.get<char>(p++);
            if (!isScalar(v.type)) corrupt("Bad FBX property");
            scalar(v, p, end);
            if ((floats ? a.floats.size() : a.ints.size()) >= cap) {
                a.tooLarge = true;
            } else if (floats) {
                a.floats.push_back(static_cast<float>(v.number));
            } else {
                a.ints.push_back(static_cast<int32_t>(std::clamp<int64_t>(
                    v.type == 'F' || v.type == 'D' ? static_cast<int64_t>(std::clamp(v.number, -2.1e9, 2.1e9)) : v.integer,
                    INT32_MIN, INT32_MAX)));
            }
        }
    }

    void scalar(Value& v, uint64_t& p, uint64_t end) const {
        const size_t size = v.type == 'C' ? 1 : v.type == 'Y' ? 2 : (v.type == 'I' || v.type == 'F') ? 4 : 8;
        if (end - p < size) corrupt("Bad FBX property");
        std::byte raw[8];
        src_.read(p, raw, size);
        p += size;
        switch (v.type) {
        case 'C': v.integer = std::to_integer<int>(raw[0]) != 0; break;
        case 'Y': {
            int16_t x;
            std::memcpy(&x, raw, 2);
            v.integer = fix(x);
            break;
        }
        case 'I': {
            int32_t x;
            std::memcpy(&x, raw, 4);
            v.integer = fix(x);
            break;
        }
        case 'L': {
            int64_t x;
            std::memcpy(&x, raw, 8);
            v.integer = fix(x);
            break;
        }
        case 'F': {
            float x;
            std::memcpy(&x, raw, 4);
            v.number = fix(x);
            return;
        }
        default: {
            double x;
            std::memcpy(&x, raw, 8);
            v.number = fix(x);
            return;
        }
        }
        v.number = static_cast<double>(v.integer);
    }

    void blob(Value& v, uint64_t& p, uint64_t end) const {
        if (end - p < 4) corrupt("Bad FBX property");
        const auto length = fix(src_.get<uint32_t>(p));
        p += 4;
        if (length > end - p) corrupt("Bad FBX property");
        if (v.type == 'S') {
            v.text.resize(std::min<size_t>(length, 256));
            src_.read(p, v.text.data(), v.text.size());
        }
        v.length = length;
        p += length;
    }

    void packed(Value& v, uint64_t& p, uint64_t end) const {
        if (end - p < 12) corrupt("Bad FBX array");
        v.length = fix(src_.get<uint32_t>(p));
        v.encoding = fix(src_.get<uint32_t>(p + 4));
        v.stored = fix(src_.get<uint32_t>(p + 8));
        p += 12;
        v.offset = p;
        const uint64_t size = v.encoding == 0 ? static_cast<uint64_t>(v.length) * elementSize(v.type) : v.stored;
        if (size > end - p) corrupt("Bad FBX array");
        p += size;
    }

    const Source& src_;
    const Limits& limits_;
    const Deadline& deadline_;
    bool wide_, big_;
    uint64_t cursor_, end_;
    size_t seen_ = 0;
    std::vector<Frame> frames_;
};

class AsciiReader final : public Reader {
public:
    AsciiReader(const Source& source, const Limits& limits, const Deadline& deadline)
        : in_(source, deadline), limits_(limits) {}

    bool next(Node& node) override {
        if (++seen_ > limits_.nodes) throw Timeout{};
        if (pending_) {
            skip(1);
            pending_ = false;
        }
        node.values.clear();
        node.children = false;
        node.array = {};
        for (;;) {
            text::skipSpace(in_, Dialect::fbx);
            const int c = in_.peek();
            if (c < 0) return false;
            if (c == '}') {
                in_.get();
                if (level_ == 0) continue;
                closed_ = true;
                return false;
            }
            node.name = text::word(in_, Dialect::fbx);
            text::skipBlanks(in_);
            if (!node.name.empty() && in_.peek() == ':') {
                in_.get();
                break;
            }
            text::skipLine(in_);
        }
        const bool wantsFloats = node.name == "Vertices", wantsInts = node.name == "PolygonVertexIndex";
        for (;;) {
            text::skipBlanks(in_);
            const int c = in_.peek();
            if (c < 0) break;
            if (c == '\n') {
                in_.get();
                break;
            }
            if (c == ';') {
                text::skipLine(in_);
                break;
            }
            if (c == '{') {
                in_.get();
                node.children = true;
                break;
            }
            if (c == '}') break;
            if (c == ',') {
                in_.get();
                text::skipSpace(in_, Dialect::fbx);
                continue;
            }
            if (c == '*') {
                in_.get();
                (void)text::word(in_, Dialect::fbx, 32);
                continue;
            }
            if ((wantsFloats || wantsInts) && text::numberStart(c)) {
                list(node);             // runs over line breaks, so the node ends here
                break;
            }
            Value v;
            if (c == '"') {
                v.type = 'S';
                v.text = text::quoted(in_, 256);
            } else {
                const std::string token = text::word(in_, Dialect::fbx, 64);
                if (token.empty()) {
                    in_.get();
                    continue;
                }
                word(v, token);
            }
            if (node.values.size() < keptValues) node.values.push_back(std::move(v));
        }
        if (node.children && (wantsFloats || wantsInts)) block(node);
        pending_ = node.children;
        return true;
    }

    void down(const Node&) override {
        if (++level_ > limits_.depth) corrupt("FBX nesting too deep");
        pending_ = false;
        closed_ = false;
    }

    void up() override {
        if (level_ == 0) return;
        if (!closed_) skip(pending_ ? 2 : 1);
        pending_ = false;
        closed_ = false;
        --level_;
    }

    Array array(Node& node) override { return std::move(node.array); }

private:
    static void word(Value& v, const std::string& token) {
        const char* const end = token.data() + token.size();
        int64_t whole = 0;
        double real = 0;
        const bool isInteger = std::from_chars(token.data(), end, whole).ptr == end;
        if (std::from_chars(token.data(), end, real).ptr == end) {
            v.type = 'N';
            v.number = real;
            v.integer = isInteger ? whole : static_cast<int64_t>(std::clamp(real, -9.2e18, 9.2e18));
        } else {
            v.type = 'W';
            v.text = token;
        }
    }

    void list(Node& node) {
        Array& a = node.array;
        a.present = true;
        const size_t cap = limits_.array / 4;
        const bool whole = node.name == "Vertices" ? text::list(in_, a.floats, cap, Dialect::fbx)
                                                   : text::list(in_, a.ints, cap, Dialect::fbx);
        if (!whole) a.tooLarge = true;
    }

    // `{ a: 1,2,3 }` after Vertices or PolygonVertexIndex.
    void block(Node& node) {
        for (;;) {
            text::skipSpace(in_, Dialect::fbx);
            const int c = in_.peek();
            if (c < 0) break;
            if (c == '}') {
                in_.get();
                break;
            }
            const std::string name = text::word(in_, Dialect::fbx, 16);
            text::skipBlanks(in_);
            if (name == "a" && in_.peek() == ':') {
                in_.get();
                list(node);
            } else if (name.empty()) {
                in_.get();
            } else {
                text::skipLine(in_);
            }
        }
        node.children = false;
    }

    void skip(size_t depth) {
        while (depth) {
            const int c = in_.peek();
            if (c < 0) return;
            if (c == '"') {
                (void)text::quoted(in_, 0);
            } else if (c == ';') {
                text::skipLine(in_);
            } else {
                in_.get();
                if (c == '{') ++depth;
                else if (c == '}') --depth;
            }
        }
    }

    TextReader in_;
    const Limits& limits_;
    size_t level_ = 0, seen_ = 0;
    bool pending_ = false, closed_ = false;
};

Buffer arrayBytes(const Source& src, const Array& a, const Limits& limits) {
    if (!isArrayType(a.type)) corrupt("Bad FBX array");
    if (a.encoding > 1) throw Unsupported{};
    const size_t elem = elementSize(a.type);
    if (a.length > limits.array / elem || a.stored > limits.array) throw TooLarge{};
    const size_t size = static_cast<size_t>(a.length) * elem;
    if (a.encoding == 0) return src.bytes(a.offset, size);
    const Buffer packed = src.bytes(a.offset, a.stored);
    auto inflated = inflateZlib(packed, size);
    if (!inflated || inflated->size() != size) corrupt("Bad FBX array");
    return std::move(*inflated);
}

template<class T> T element(const std::byte* p, char type, bool big) {
    const auto load = [&]<class S>(S) {
        S x;
        std::memcpy(&x, p, sizeof x);
        return static_cast<T>(big ? swapped(x) : x);
    };
    switch (type) {
    case 'f': return load(float{});
    case 'd': return load(double{});
    case 'l': return load(int64_t{});
    case 'i': return load(int32_t{});
    default: return static_cast<T>(std::to_integer<int>(*p));
    }
}

void loadPoints(const Source& src, Array& a, const Limits& limits, std::vector<geom::Point>& out) {
    out.clear();
    if (a.tooLarge) throw TooLarge{};
    if (!a.type) {
        out.resize(a.floats.size() / 3);
        for (size_t i = 0; i < out.size(); ++i) out[i] = {a.floats[3 * i], a.floats[3 * i + 1], a.floats[3 * i + 2]};
        a.floats = {};
        return;
    }
    if (a.type != 'd' && a.type != 'f') corrupt("Bad FBX vertices");
    const Buffer bytes = arrayBytes(src, a, limits);
    const size_t elem = elementSize(a.type);
    out.resize(bytes.size() / elem / 3);
    for (size_t i = 0; i < out.size(); ++i) {
        const std::byte* p = bytes.data() + 3 * i * elem;
        out[i] = {element<float>(p, a.type, a.big), element<float>(p + elem, a.type, a.big),
                  element<float>(p + 2 * elem, a.type, a.big)};
    }
}

void loadIndices(const Source& src, Array& a, const Limits& limits, std::vector<int32_t>& out) {
    out.clear();
    if (a.tooLarge) throw TooLarge{};
    if (!a.type) {
        out = std::move(a.ints);
        return;
    }
    const Buffer bytes = arrayBytes(src, a, limits);
    const size_t elem = elementSize(a.type);
    out.resize(bytes.size() / elem);
    for (size_t i = 0; i < out.size(); ++i) {
        if (a.type == 'l') {
            const auto x = element<int64_t>(bytes.data() + i * elem, a.type, a.big);
            out[i] = static_cast<int32_t>(std::clamp<int64_t>(x, INT32_MIN, INT32_MAX));
        } else if (a.type == 'i') {
            out[i] = element<int32_t>(bytes.data() + i * elem, a.type, a.big);
        } else {
            const auto x = element<double>(bytes.data() + i * elem, a.type, a.big);
            out[i] = static_cast<int32_t>(std::clamp(x, -2147483648.0, 2147483647.0));
        }
    }
}

bool numeric(const Value& v) { return std::string_view("CYILFDN").find(v.type) != std::string_view::npos; }

double numberAt(const Node& n, size_t i, double fallback = 0) {
    return i < n.values.size() && numeric(n.values[i]) ? n.values[i].number : fallback;
}

Vec3 vectorAt(const Node& n, size_t i, double fallback) {
    return {numberAt(n, i, fallback), numberAt(n, i + 1, fallback), numberAt(n, i + 2, fallback)};
}

std::string textAt(const Node& n, size_t i) { return i < n.values.size() ? n.values[i].text : std::string(); }

struct Model {
    int64_t id = 0, parent = 0;
    bool hasParent = false;
    Vec3 t, r, s{1, 1, 1}, pre, post, roff, rp, soff, sp, gt, gr, gs{1, 1, 1};
    int order = 0;
    Affine local, geometric;

    void property(const Node& row, size_t first) {
        const std::string name = textAt(row, 0);
        if (name == "Lcl Translation") t = vectorAt(row, first, 0);
        else if (name == "Lcl Rotation") r = vectorAt(row, first, 0);
        else if (name == "Lcl Scaling") s = vectorAt(row, first, 1);
        else if (name == "PreRotation") pre = vectorAt(row, first, 0);
        else if (name == "PostRotation") post = vectorAt(row, first, 0);
        else if (name == "RotationOffset") roff = vectorAt(row, first, 0);
        else if (name == "RotationPivot") rp = vectorAt(row, first, 0);
        else if (name == "ScalingOffset") soff = vectorAt(row, first, 0);
        else if (name == "ScalingPivot") sp = vectorAt(row, first, 0);
        else if (name == "GeometricTranslation") gt = vectorAt(row, first, 0);
        else if (name == "GeometricRotation") gr = vectorAt(row, first, 0);
        else if (name == "GeometricScaling") gs = vectorAt(row, first, 1);
        else if (name == "RotationOrder") order = static_cast<int>(numberAt(row, first));
    }

    // FBX: T * Roff * Rp * Rpre * R * Rpost^-1 * Rp^-1 * Soff * Sp * S * Sp^-1; identity factors are skipped.
    void build() {
        using A = Affine;
        static constexpr std::array<std::string_view, 6> orders{"XYZ", "XZY", "YZX", "YXZ", "ZXY", "ZYX"};
        const std::string_view sequence = orders[static_cast<size_t>(std::clamp(order, 0, 5))];
        const auto apply = [](Affine& into, const Vec3& v, double neutral, auto make) {
            if (v.x != neutral || v.y != neutral || v.z != neutral) into = into * make(v);
        };
        const auto shift = [](const Vec3& v) { return A::translation(v); };
        const auto unshift = [](const Vec3& v) { return A::translation(v).inverse(); };
        const auto rotate = [](const Vec3& v) { return A::euler(v, "XYZ"); };

        local = {};
        apply(local, t, 0, shift);
        apply(local, roff, 0, shift);
        apply(local, rp, 0, shift);
        apply(local, pre, 0, rotate);
        apply(local, r, 0, [&](const Vec3& v) { return A::euler(v, sequence); });
        apply(local, post, 0, [](const Vec3& v) { return A::euler(v, "XYZ").inverse(); });
        apply(local, rp, 0, unshift);
        apply(local, soff, 0, shift);
        apply(local, sp, 0, shift);
        apply(local, s, 1, A::scaling);
        apply(local, sp, 0, unshift);

        geometric = {};
        apply(geometric, gt, 0, shift);
        apply(geometric, gr, 0, rotate);
        apply(geometric, gs, 1, A::scaling);
    }
};

struct Geometry {
    int64_t id = 0;
    Array vertices, indices;
    std::vector<int64_t> owners;        // models it is connected to
};

class Scan {
public:
    Scan(Reader& in, const Source& source, const Limits& limits, Scene& scene)
        : in_(in), src_(source), limits_(limits), scene_(scene) {}

    void run() {
        Node top;
        while (in_.next(top)) {
            if (top.name == "FBXHeaderExtension") header(top);
            else if (top.name == "GlobalSettings") globals(top);
            else if (top.name == "Objects") objects(top);
            else if (top.name == "Model") {             // FBX 5.x keeps models at the top level
                ++scene_.objects;
                model(top);
            }
            else if (top.name == "Connections") connections(top);
            else if (top.name == "Creator" && creator_.empty()) creator_ = textAt(top, 0);
            else if (top.name == "FBXVersion" && !version_) version_ = static_cast<uint32_t>(numberAt(top, 0));
        }
    }

    void emit(Collector& out) {
        resolve();
        std::vector<geom::Point> points;
        std::vector<int32_t> polygons;
        for (auto& g : geometries_) {
            out.deadline().now();
            try {
                loadPoints(src_, g.vertices, limits_, points);
                loadIndices(src_, g.indices, limits_, polygons);
            } catch (const Corrupt&) {
                scene_.notes |= noteDamaged;
                continue;
            } catch (const TooLarge&) {
                scene_.notes |= noteTooLarge;
                continue;
            } catch (const Unsupported&) {
                scene_.notes |= noteEncoding;
                continue;
            }
            if (g.owners.empty()) {
                if (out.begin({}, points)) triangulate(out, polygons);
                continue;
            }
            for (const int64_t owner : g.owners) {
                const auto it = modelAt_.find(owner);
                if (it == modelAt_.end()) continue;
                const Affine world = worldOf(it->second) * models_[it->second].geometric;
                if (!out.begin(world, points, world.determinant() < 0)) break;
                triangulate(out, polygons);
            }
        }
    }

    [[nodiscard]] uint32_t version() const noexcept { return version_; }
    [[nodiscard]] const std::string& generator() const noexcept { return generator_; }

    void finish() {
        if (!generator_.empty()) return;
        generator_ = !application_.empty() ? application_ : creator_;
        if (!application_.empty() && !applicationVersion_.empty()) generator_ += ' ' + applicationVersion_;
    }

private:
    template<class F> void each(const Node& parent, F&& fn) {
        if (!parent.children) return;
        in_.down(parent);
        Node child;
        while (in_.next(child)) fn(child);
        in_.up();
    }

    // Rows of a Properties70 / Properties60 list: the name first, then the values from `first`.
    template<class F> void rows(const Node& list, F&& fn) {
        each(list, [&](Node& row) {
            if (row.name == "P") fn(row, size_t{4});
            else if (row.name == "Property") fn(row, size_t{3});
        });
    }

    static bool isProperties(const Node& n) { return n.name == "Properties70" || n.name == "Properties60"; }

    void header(const Node& node) {
        each(node, [&](Node& child) {
            if (child.name == "Creator") {
                creator_ = textAt(child, 0);
            } else if (child.name == "FBXVersion") {
                if (!version_) version_ = static_cast<uint32_t>(numberAt(child, 0));
            } else if (child.name == "SceneInfo") {
                each(child, [&](Node& info) {
                    if (!isProperties(info)) return;
                    rows(info, [&](Node& row, size_t first) {
                        const std::string name = textAt(row, 0);
                        if (name == "Original|ApplicationName" && application_.empty()) application_ = textAt(row, first);
                        else if (name == "Original|ApplicationVersion") applicationVersion_ = textAt(row, first);
                        else if (name == "LastSaved|ApplicationName" && application_.empty()) application_ = textAt(row, first);
                    });
                });
            }
        });
    }

    void globals(const Node& node) {
        each(node, [&](Node& child) {
            if (!isProperties(child)) return;
            rows(child, [&](Node& row, size_t first) {
                const std::string name = textAt(row, 0);
                if (name == "UpAxis") {
                    up_ = static_cast<int>(numberAt(row, first, 1));
                    scene_.upStated = true;
                } else if (name == "UpAxisSign") {
                    sign_ = numberAt(row, first, 1);
                } else if (name == "UnitScaleFactor") {
                    unit_ = numberAt(row, first, 0);
                }
            });
        });
        if (scene_.upStated) {
            scene_.up = "XYZ"[std::clamp(up_, 0, 2)];
            scene_.upNegative = sign_ < 0;
        }
        if (unit_ > 0 && std::isfinite(unit_)) scene_.metersPerUnit = unit_ * 0.01;
    }

    void objects(const Node& node) {
        each(node, [&](Node& obj) {
            ++scene_.objects;
            if (obj.name == "Geometry") geometry(obj);
            else if (obj.name == "Model") model(obj);
            else if (obj.name == "Material") ++scene_.materials;
            else if (obj.name == "Texture") ++scene_.textures;
        });
    }

    // Old files (5.x-6.x) name objects with strings and refer to them by name; newer ones use 64-bit ids.
    int64_t identify(const Node& obj) {
        if (obj.values.empty()) return 0;
        if (obj.values[0].type != 'S') return obj.values[0].integer;
        const int64_t id = --synthetic_;
        names_[obj.values[0].text] = id;
        return id;
    }

    void geometry(const Node& obj) {
        if (geometries_.size() >= maxGeometries) {
            scene_.notes |= notePartial;
            return;
        }
        Geometry g;
        g.id = identify(obj);
        each(obj, [&](Node& child) {
            if (child.name == "Vertices") g.vertices = in_.array(child);
            else if (child.name == "PolygonVertexIndex") g.indices = in_.array(child);
        });
        if (!g.vertices.present || !g.indices.present) return;
        ++scene_.meshes;
        geometryAt_[g.id] = geometries_.size();
        geometries_.push_back(std::move(g));
    }

    void model(const Node& obj) {
        if (models_.size() >= maxModels) {
            scene_.notes |= notePartial;
            return;
        }
        Model m;
        m.id = identify(obj);
        Geometry inlined;
        each(obj, [&](Node& child) {
            if (isProperties(child)) rows(child, [&](Node& row, size_t first) { m.property(row, first); });
            else if (child.name == "Channel" && textAt(child, 0) == "Transform") channels(child, m);
            else if (child.name == "Vertices") inlined.vertices = in_.array(child);
            else if (child.name == "PolygonVertexIndex") inlined.indices = in_.array(child);
        });
        m.build();
        modelAt_[m.id] = models_.size();
        models_.push_back(m);
        if (!inlined.vertices.present || !inlined.indices.present || geometries_.size() >= maxGeometries) return;
        ++scene_.meshes;
        inlined.id = --synthetic_;
        inlined.owners.push_back(m.id);
        geometries_.push_back(std::move(inlined));
    }

    // FBX 5.x: Channel "Transform" > Channel "T" | "R" | "S" > Channel "X" | "Y" | "Z" > Default
    void channels(const Node& transform, Model& m) {
        each(transform, [&](Node& group) {
            const std::string kind = textAt(group, 0);
            Vec3* const vector = kind == "T" ? &m.t : kind == "R" ? &m.r : kind == "S" ? &m.s : nullptr;
            if (group.name != "Channel" || !vector) return;
            each(group, [&](Node& axis) {
                const std::string name = textAt(axis, 0);
                double* const slot = name == "X" ? &vector->x : name == "Y" ? &vector->y : name == "Z" ? &vector->z : nullptr;
                if (axis.name != "Channel" || !slot) return;
                each(axis, [&](Node& leaf) {
                    if (leaf.name == "Default") *slot = numberAt(leaf, 0, *slot);
                });
            });
        });
    }

    void connections(const Node& node) {
        each(node, [&](Node& c) {
            if ((c.name != "C" && c.name != "Connect") || c.values.size() < 3 || c.values[0].text != "OO") return;
            if (links_.size() >= maxLinks) {
                scene_.notes |= notePartial;
                return;
            }
            const auto key = [&](const Value& v) -> std::optional<int64_t> {
                if (v.type != 'S' && v.type != 'W') return v.integer;
                const auto it = names_.find(v.text);
                if (it == names_.end()) return std::nullopt;
                return it->second;
            };
            const auto child = key(c.values[1]), parent = key(c.values[2]);
            if (child && parent) links_.emplace_back(*child, *parent);
        });
    }

    void resolve() {
        for (const auto& [child, parent] : links_) {
            if (const auto m = modelAt_.find(child); m != modelAt_.end()) {
                Model& model = models_[m->second];
                if (!model.hasParent && modelAt_.contains(parent)) {
                    model.parent = parent;
                    model.hasParent = true;
                }
            } else if (const auto g = geometryAt_.find(child); g != geometryAt_.end() && modelAt_.contains(parent)) {
                geometries_[g->second].owners.push_back(parent);
            }
        }
    }

    Affine worldOf(size_t index) {
        chain_.clear();
        for (size_t current = index;;) {
            chain_.push_back(current);
            const Model& m = models_[current];
            if (!m.hasParent) break;
            const auto it = modelAt_.find(m.parent);
            if (it == modelAt_.end()) break;
            current = it->second;
            if (std::find(chain_.begin(), chain_.end(), current) != chain_.end()) {
                scene_.notes |= noteDamaged;
                break;
            }
            if (chain_.size() > limits_.depth) {
                scene_.notes |= notePartial;
                break;
            }
        }
        Affine world;
        for (size_t i = chain_.size(); i-- > 0;) world = world * models_[chain_[i]].local;
        return world;
    }

    static void triangulate(Collector& out, std::span<const int32_t> polygons) {
        uint32_t first = 0, previous = 0;
        unsigned seen = 0;
        for (const int32_t raw : polygons) {
            const bool last = raw < 0;
            const auto index = static_cast<uint32_t>(last ? ~raw : raw);
            if (seen == 0) {
                first = index;
                seen = 1;
            } else if (seen == 1) {
                previous = index;
                seen = 2;
            } else {
                out.triangle(first, previous, index);
                previous = index;
            }
            if (last) seen = 0;
        }
    }

    Reader& in_;
    const Source& src_;
    const Limits& limits_;
    Scene& scene_;
    std::vector<Geometry> geometries_;
    std::vector<Model> models_;
    std::unordered_map<int64_t, size_t> geometryAt_, modelAt_;
    std::unordered_map<std::string, int64_t> names_;
    std::vector<std::pair<int64_t, int64_t>> links_;
    std::vector<size_t> chain_;
    std::string creator_, application_, applicationVersion_, generator_;
    uint32_t version_ = 0;
    int64_t synthetic_ = 0;
    int up_ = 1;
    double sign_ = 1, unit_ = 0;
};

bool startsWith(Bytes bytes, size_t at, std::string_view text) {
    return bytes.size() >= at + text.size() && std::memcmp(bytes.data() + at, text.data(), text.size()) == 0;
}

// Offset of the first character after an optional UTF-8 byte order mark and blank lines.
size_t textStart(Bytes bytes) {
    size_t i = startsWith(bytes, 0, "\xEF\xBB\xBF") ? 3 : 0;
    while (i < bytes.size() && text::space(std::to_integer<int>(bytes[i]))) ++i;
    return i;
}

uint32_t asciiVersion(Bytes head) {
    const std::string_view view(reinterpret_cast<const char*>(head.data()), std::min<size_t>(head.size(), 512));
    const auto at = view.find("; FBX ");
    if (at == std::string_view::npos) return 0;
    unsigned major = 0, minor = 0;
    const char* const end = view.data() + view.size();
    const auto a = std::from_chars(view.data() + at + 6, end, major);
    if (a.ec != std::errc{} || a.ptr == end || *a.ptr != '.') return 0;
    if (std::from_chars(a.ptr + 1, end, minor).ec != std::errc{}) return 0;
    return major * 1000 + std::min(minor, 9u) * 100;
}
bool isBinary(Bytes prefix) {
    return startsWith(prefix, 0, binaryMagic) && prefix.size() > binaryMagic.size() &&
           std::to_integer<int>(prefix[binaryMagic.size()]) <= 1;
}
}

bool isFbx(Bytes prefix) {
    if (isBinary(prefix)) return true;
    const size_t at = textStart(prefix);
    return startsWith(prefix, at, "; FBX") || startsWith(prefix, at, "FBXHeaderExtension:");
}

Scene readFbx(const Source& source, const Limits& limits, const Deadline& deadline) {
    Scene scene;
    const Buffer head = source.bytes(0, static_cast<size_t>(std::min<uint64_t>(source.size(), 4096)));
    if (!isFbx(head)) corrupt("Not an FBX file");
    const bool binary = isBinary(head), big = binary && std::to_integer<int>(head[binaryMagic.size()]) == 1;
    uint32_t version = binary ? source.get<uint32_t>(23) : asciiVersion(head);
    if (big) version = swapped(version);
    std::unique_ptr<Reader> reader;
    if (binary) {
        if (version < 1000 || version > 10000) {
            scene.format = "FBX binary";
            scene.notes |= noteVersion;
            return scene;
        }
        reader = std::make_unique<BinaryReader>(source, limits, deadline, version, big);
    } else {
        reader = std::make_unique<AsciiReader>(source, limits, deadline);
    }
    Scan scan(*reader, source, limits, scene);
    const auto guarded = [&](auto&& step) {
        try {
            step();
        } catch (const Corrupt&) {
            scene.notes |= noteDamaged;
        } catch (const Timeout&) {
            scene.notes |= notePartial;
        } catch (const TooLarge&) {
            scene.notes |= noteTooLarge;
        } catch (const Unsupported&) {
            scene.notes |= noteEncoding;
        }
    };
    guarded([&] { scan.run(); });
    if (!version) version = scan.version();
    Collector out(scene, limits, deadline);
    guarded([&] { scan.emit(out); });
    out.finish();
    scan.finish();
    scene.generator = scan.generator();
    scene.format = std::format("FBX {}", binary ? "binary" : "ASCII");
    if (version) scene.format += std::format(" {}.{}", version / 1000, version % 1000 / 100);
    if (!scene.triangles) scene.notes |= noteNoGeometry;
    return scene;
}
}
#endif
