#include "m3d_xml.h"
#include "tools.h"
#include <cmath>
#include <unordered_map>

// VRML97, VRML 1.0, classic X3D (.wrl) and XML X3D (.x3d): one generic node tree built by iterative parsers, then
// flattened by an explicit-stack traversal, so that the nesting depth never uses the call stack.
#if ENABLE_EXTRA_3D
namespace eve::m3d {
namespace {
constexpr size_t kMaxNodes = 400'000, kMaxFrames = 100'000;
constexpr size_t kMaxStored = 12'000'000;       // numbers kept by all fields together
constexpr size_t kMaxWork = 64'000'000;         // points and indices copied while tessellating
constexpr float kPi = 3.14159265358979f;

struct Field {
    std::string_view name;
    std::vector<float> values;
};
struct VNode {
    std::string_view type;
    std::string def;
    std::vector<Field> fields;
    std::vector<uint32_t> kids;
    bool ccw = true;

    [[nodiscard]] const std::vector<float>* field(std::string_view key) const {
        for (const auto& f : fields) if (f.name == key) return &f.values;
        return nullptr;
    }
};

// Fields worth keeping; everything else (normals, colours, texture coordinates, ...) is parsed and dropped.
bool keeps(std::string_view type, std::string_view field) {
    if (field == "point") return type == "Coordinate" || type == "Coordinate3" || type == "CoordinateDouble";
    if (field == "diffuseColor") return type == "Material";
    static constexpr std::string_view names[] = {"coordIndex", "index", "stripCount", "fanCount", "translation", "rotation",
        "scale", "scaleFactor", "center", "scaleOrientation", "matrix", "size", "radius", "bottomRadius", "height", "width",
        "depth", "xDimension", "zDimension", "xSpacing", "zSpacing", "whichChoice", "whichChild"};
    return std::ranges::find(names, field) != std::end(names);
}

struct Tree {
    static constexpr size_t npos = static_cast<size_t>(-1);
    std::vector<VNode> pool;
    std::unordered_map<std::string, uint32_t> defs;
    std::wstring title, generator;
    size_t stored = 0, links = 0;
    bool v1 = false;

    Tree() { pool.emplace_back().type = "Group"; }
    uint32_t make(std::string_view type, uint32_t parent, std::string& def) {
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, pool.size() >= kMaxNodes || ++links > 4 * kMaxNodes);
        const auto index = static_cast<uint32_t>(pool.size());
        auto& n = pool.emplace_back();
        n.type = type;
        n.def = std::move(def);
        def.clear();
        pool[parent].kids.push_back(index);
        return index;
    }
    void use(std::string_view name, uint32_t parent) {
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, ++links > 4 * kMaxNodes);
        if (const auto it = defs.find(std::string(name)); it != defs.end()) pool[parent].kids.push_back(it->second);
    }
    // A DEF is visible once its node is complete, so a USE can never point at an ancestor.
    void done(uint32_t node) {
        if (!pool[node].def.empty()) defs[pool[node].def] = node;
    }
    // Index of the stored field `name` of `node`, created on demand; npos when that field is not kept.
    size_t slot(uint32_t node, std::string_view name) {
        auto& n = pool[node];
        if (!keeps(n.type, name)) return npos;
        for (size_t i = 0; i < n.fields.size(); ++i) if (n.fields[i].name == name) return i;
        n.fields.push_back({name, {}});
        return n.fields.size() - 1;
    }
    void put(uint32_t node, size_t index, float v) {
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, ++stored > kMaxStored);
        pool[node].fields[index].values.push_back(v);
    }
};

class Lexer {
public:
    enum class Kind { end, open, close, lbracket, rbracket, ident, number, string };
    struct Token {
        Kind kind = Kind::end;
        std::string_view text;
        float value = 0;
    };
    explicit Lexer(std::string_view s) : s_(s) {}
    Token next() {
        if (peeked_) { peeked_ = false; return token_; }
        return read();
    }
    const Token& peek() {
        if (!peeked_) { token_ = read(); peeked_ = true; }
        return token_;
    }

private:
    std::string_view s_;
    size_t pos_ = 0;
    bool peeked_ = false;
    Token token_;

    static bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ','; }
    static bool delimiter(char c) {
        return space(c) || c == '{' || c == '}' || c == '[' || c == ']' || c == '"' || c == '#';
    }
    static bool number(std::string_view t, float& out) {
        const char lead = t.empty() ? ' ' : t[0];
        if (!((lead >= '0' && lead <= '9') || lead == '+' || lead == '-' || lead == '.')) return false;
        const char* const end = t.data() + t.size();
        if (t.size() > 2 && lead == '0' && (t[1] == 'x' || t[1] == 'X')) {
            uint32_t v = 0;
            const auto [p, ec] = std::from_chars(t.data() + 2, end, v, 16);
            out = static_cast<float>(v);
            return ec == std::errc{} && p == end;
        }
        const char* const begin = t.data() + (lead == '+' ? 1 : 0);
        const auto [p, ec] = std::from_chars(begin, end, out);
        return ec == std::errc{} && p == end;
    }
    Token read() {
        for (;;) {
            while (pos_ < s_.size() && space(s_[pos_])) ++pos_;
            if (pos_ < s_.size() && s_[pos_] == '#') {
                while (pos_ < s_.size() && s_[pos_] != '\n') ++pos_;
                continue;
            }
            break;
        }
        if (pos_ >= s_.size()) return {};
        const char c = s_[pos_];
        if (c == '{') { ++pos_; return {Kind::open, "{"}; }
        if (c == '}') { ++pos_; return {Kind::close, "}"}; }
        if (c == '[') { ++pos_; return {Kind::lbracket, "["}; }
        if (c == ']') { ++pos_; return {Kind::rbracket, "]"}; }
        if (c == '"') {
            const size_t start = ++pos_;
            while (pos_ < s_.size() && s_[pos_] != '"') pos_ += s_[pos_] == '\\' ? 2 : 1;
            const auto stop = std::min(pos_, s_.size());
            pos_ = std::min(pos_ + 1, s_.size());
            return {Kind::string, s_.substr(start, stop - start)};
        }
        const size_t start = pos_;
        while (pos_ < s_.size() && !delimiter(s_[pos_])) ++pos_;
        Token t{Kind::ident, s_.substr(start, pos_ - start)};
        if (number(t.text, t.value)) t.kind = Kind::number;
        return t;
    }
};

// Consumes a balanced [...] or {...} block whose opening token has just been read.
void skipBlock(Lexer& lex) {
    size_t depth = 1;
    while (depth) {
        const auto t = lex.next();
        if (t.kind == Lexer::Kind::end) return;
        if (t.kind == Lexer::Kind::open || t.kind == Lexer::Kind::lbracket) ++depth;
        else if (t.kind == Lexer::Kind::close || t.kind == Lexer::Kind::rbracket) --depth;
    }
}

// VRML97, VRML 1.0 and classic X3D. Parser frames: a node body (`Type { ... }`, expecting field names) or the value of
// one field (a number run, a [list], or a node); lists are popped by `]`, single values as soon as they are complete.
void parseVrml(std::string_view text, Tree& tree) {
    using Kind = Lexer::Kind;
    struct Frame {
        uint32_t node;
        bool body, list;
        size_t slot;
        std::string_view field;
    };
    Lexer lex(text);
    std::vector<Frame> st;
    st.push_back({0, true, false, Tree::npos, {}});
    st.push_back({0, false, true, Tree::npos, "children"});
    std::string def;
    const auto push = [&](Frame f) {
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, st.size() >= kMaxFrames);
        st.push_back(f);
    };
    const auto settle = [&] {      // a single-valued field is complete (a node body is closed by its own brace)
        if (!st.back().list && !st.back().body && st.size() > 2) st.pop_back();
    };
    for (auto t = lex.next(); t.kind != Kind::end; t = lex.next()) {
        for (bool again = true; again;) {
            again = false;
            const auto top = st.size() - 1;
            const uint32_t node = st[top].node;
            if (st[top].body) {
                if (t.kind == Kind::close) {
                    tree.done(node);
                    if (st.size() > 2) {
                        st.pop_back();
                        settle();
                    }
                } else if (t.kind == Kind::ident) {
                    if (t.text == "DEF") def = std::string(lex.next().text);
                    else if (t.text == "USE") tree.use(lex.next().text, node);
                    else if (lex.peek().kind == Kind::open) {       // VRML 1.0 lists its nodes straight in the body
                        const auto child = tree.make(t.text, node, def);
                        lex.next();
                        push({child, true, false, Tree::npos, {}});
                    } else push({node, false, false, tree.slot(node, t.text), t.text});
                }
                continue;
            }
            switch (t.kind) {
            case Kind::lbracket: st[top].list = true; break;
            case Kind::rbracket:
                if (st[top].list && st.size() > 2) st.pop_back();
                break;
            case Kind::number:
                if (st[top].slot != Tree::npos) tree.put(node, st[top].slot, t.value);
                break;
            case Kind::string:
                if (st[top].field == "title" && tree.pool[node].type == "WorldInfo" && tree.title.empty()) tree.title = clean(t.text);
                settle();
                break;
            case Kind::open: skipBlock(lex); break;
            case Kind::close:
                if (st.size() > 2) { st.pop_back(); again = true; }
                break;
            case Kind::ident:
                if (t.text == "TRUE" || t.text == "FALSE") {
                    if (st[top].field == "ccw") tree.pool[node].ccw = t.text == "TRUE";
                    settle();
                } else if (t.text == "NULL") settle();
                else if (t.text == "DEF") def = std::string(lex.next().text);
                else if (t.text == "USE") {
                    tree.use(lex.next().text, node);
                    settle();
                } else if (t.text == "PROTO" || t.text == "EXTERNPROTO") {
                    lex.next();
                    const auto iface = lex.next();
                    if (iface.kind == Kind::lbracket) skipBlock(lex);
                    const auto body = lex.next();
                    if (body.kind == Kind::open || body.kind == Kind::lbracket) skipBlock(lex);
                } else if (t.text == "ROUTE") {
                    lex.next();
                    lex.next();
                    lex.next();
                } else if (lex.peek().kind == Kind::open) {
                    const auto child = tree.make(t.text, node, def);
                    lex.next();
                    push({child, true, false, Tree::npos, {}});
                } else if (!st[top].list && st.size() > 2) {
                    st.pop_back();
                    again = true;
                }
                break;
            default: break;
            }
        }
    }
}

// X3D XML: elements are nodes and attributes are fields.
void parseX3d(std::string_view text, Tree& tree) {
    XmlPull x(text);
    std::vector<uint32_t> open{0};
    for (;;) {
        const auto kind = x.next();
        if (kind == XmlPull::Kind::done) break;
        if (kind == XmlPull::Kind::end) {
            if (open.size() > 1) {
                tree.done(open.back());
                open.pop_back();
            }
            continue;
        }
        if (kind != XmlPull::Kind::start) continue;
        const auto name = x.name;
        if (name == "head") {
            const size_t own = x.depth;
            while (x.child(own)) {
                if (x.name == "meta") {
                    const auto key = x.attr("name");
                    const auto content = XmlPull::decode(x.attr("content"));
                    if (key == "title" && tree.title.empty()) tree.title = clean(content);
                    else if (key == "generator" && tree.generator.empty()) tree.generator = clean(content);
                }
                x.skip();
            }
            continue;
        }
        static constexpr std::string_view ignored[] = {"ProtoDeclare", "ExternProtoDeclare", "ProtoInstance", "Script",
            "ROUTE", "IMPORT", "EXPORT", "meta", "component", "unit", "field", "IS"};
        if (std::ranges::find(ignored, name) != std::end(ignored)) {
            x.skip();
            continue;
        }
        if (const auto use = x.attr("USE"); !use.empty()) {
            tree.use(XmlPull::decode(use), open.back());
            x.skip();
            continue;
        }
        std::string def = XmlPull::decode(x.attr("DEF"));
        const uint32_t node = tree.make(name, open.back(), def);
        for (const auto& a : x.attrs) {
            if (a.name == "ccw") tree.pool[node].ccw = a.value != "false" && a.value != "FALSE";
            else if (a.name == "title" && name == "WorldInfo") {
                if (tree.title.empty()) tree.title = clean(XmlPull::decode(a.value));
            } else if (const size_t s = tree.slot(node, a.name); s != Tree::npos) {
                std::string_view rest = a.value;
                float v = 0;
                while (nextNumber(rest, v)) tree.put(node, s, v);
            }
        }
        open.push_back(node);
    }
}

bool isGeometry(std::string_view t) {
    static constexpr std::string_view names[] = {"IndexedFaceSet", "IndexedTriangleSet", "IndexedTriangleStripSet",
        "IndexedTriangleFanSet", "TriangleSet", "TriangleStripSet", "TriangleFanSet", "IndexedQuadSet", "QuadSet", "Box",
        "Sphere", "Cone", "Cylinder", "ElevationGrid", "Cube"};
    return std::ranges::find(names, t) != std::end(names);
}
bool isContainer(std::string_view t) {
    static constexpr std::string_view names[] = {"Group", "Transform", "X3D", "Scene", "Anchor", "Collision", "Billboard",
        "StaticGroup", "Switch", "LOD"};
    return std::ranges::find(names, t) != std::end(names);
}

float scalar(const std::vector<float>* v, float fallback) { return v && !v->empty() ? (*v)[0] : fallback; }

Mat transformOf(const VNode& n) {
    const auto* t = n.field("translation");
    const auto* r = n.field("rotation");
    const auto* s = n.field("scale");
    if (!s) s = n.field("scaleFactor");
    const auto* c = n.field("center");
    const auto* so = n.field("scaleOrientation");
    const auto has = [](const std::vector<float>* v, size_t count) { return v && v->size() >= count; };
    Mat m;
    if (has(t, 3)) m = m * translation((*t)[0], (*t)[1], (*t)[2]);
    if (has(c, 3)) m = m * translation((*c)[0], (*c)[1], (*c)[2]);
    if (has(r, 4)) m = m * rotation((*r)[0], (*r)[1], (*r)[2], (*r)[3]);
    if (has(so, 4)) m = m * rotation((*so)[0], (*so)[1], (*so)[2], (*so)[3]);
    if (has(s, 3)) m = m * scaling((*s)[0], (*s)[1], (*s)[2]);
    if (has(so, 4)) m = m * rotation((*so)[0], (*so)[1], (*so)[2], -(*so)[3]);
    if (has(c, 3)) m = m * translation(-(*c)[0], -(*c)[1], -(*c)[2]);
    return m;
}

UINT diffuse(const VNode& material) {
    const auto* c = material.field("diffuseColor");
    if (!c || c->size() < 3) return Mesh::clay;
    if ((*c)[0] > 0.97f && (*c)[1] > 0.97f && (*c)[2] > 0.97f) return Mesh::clay;
    UINT rgb = 0;
    for (size_t i = 0; i < 3; ++i) rgb = (rgb << 8) | static_cast<UINT>(std::clamp((*c)[i], 0.0f, 1.0f) * 215.0f + 40.0f);
    return rgb;
}

// Tessellated solids (Y axis, centred at the origin); faces are turned outwards by testing against the centre.
void outward(const std::vector<Point>& p, std::vector<UINT>& t) {
    for (size_t i = 0; i + 2 < t.size(); i += 3) {
        const Point a = p[t[i]], b = p[t[i + 1]], c = p[t[i + 2]];
        const Point u = b - a, v = c - a;
        const float nx = u.y * v.z - u.z * v.y, ny = u.z * v.x - u.x * v.z, nz = u.x * v.y - u.y * v.x;
        if (nx * (a.x + b.x + c.x) + ny * (a.y + b.y + c.y) + nz * (a.z + b.z + c.z) < 0) std::swap(t[i + 1], t[i + 2]);
    }
}
void ring(std::vector<Point>& p, float radius, float y, UINT segments) {
    for (UINT i = 0; i < segments; ++i) {
        const float a = 2 * kPi * static_cast<float>(i) / static_cast<float>(segments);
        p.push_back({radius * std::cos(a), y, radius * std::sin(a)});
    }
}
void band(std::vector<UINT>& t, UINT lower, UINT upper, UINT segments) {
    for (UINT i = 0; i < segments; ++i) {
        const UINT j = (i + 1) % segments;
        t.insert(t.end(), {lower + i, lower + j, upper + i, lower + j, upper + j, upper + i});
    }
}
void cap(std::vector<UINT>& t, UINT centre, UINT start, UINT segments) {
    for (UINT i = 0; i < segments; ++i) t.insert(t.end(), {centre, start + i, start + (i + 1) % segments});
}

void primitive(const VNode& g, std::vector<Point>& p, std::vector<UINT>& t) {
    constexpr UINT n = 16, stacks = 8;
    if (g.type == "Box" || g.type == "Cube") {
        float w = 2, h = 2, d = 2;
        if (const auto* s = g.field("size"); s && s->size() >= 3) { w = (*s)[0]; h = (*s)[1]; d = (*s)[2]; }
        w = scalar(g.field("width"), w);
        h = scalar(g.field("height"), h);
        d = scalar(g.field("depth"), d);
        for (int i = 0; i < 8; ++i)
            p.push_back({(i & 1 ? 0.5f : -0.5f) * w, (i & 2 ? 0.5f : -0.5f) * h, (i & 4 ? 0.5f : -0.5f) * d});
        t = {0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4, 2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5};
    } else if (g.type == "Sphere") {
        const float r = scalar(g.field("radius"), 1);
        p.push_back({0, r, 0});
        for (UINT s = 1; s < stacks; ++s) {
            const float a = kPi * static_cast<float>(s) / static_cast<float>(stacks);
            ring(p, r * std::sin(a), r * std::cos(a), n);
        }
        p.push_back({0, -r, 0});
        cap(t, 0, 1, n);
        for (UINT s = 0; s + 2 < stacks; ++s) band(t, 1 + s * n, 1 + (s + 1) * n, n);
        cap(t, static_cast<UINT>(p.size() - 1), 1 + (stacks - 2) * n, n);
    } else if (g.type == "Cylinder") {
        const float r = scalar(g.field("radius"), 1), h = scalar(g.field("height"), 2);
        ring(p, r, -h / 2, n);
        ring(p, r, h / 2, n);
        p.push_back({0, -h / 2, 0});
        p.push_back({0, h / 2, 0});
        band(t, 0, n, n);
        cap(t, 2 * n, 0, n);
        cap(t, 2 * n + 1, n, n);
    } else {    // Cone
        const float r = scalar(g.field("bottomRadius"), 1), h = scalar(g.field("height"), 2);
        ring(p, r, -h / 2, n);
        p.push_back({0, -h / 2, 0});
        p.push_back({0, h / 2, 0});
        cap(t, n, 0, n);
        cap(t, n + 1, 0, n);
    }
    outward(p, t);
}

UINT indexOf(float f) {
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, !(f >= 0 && f < 16777216.0f) || f != std::floor(f));
    return static_cast<UINT>(f);
}

// Index lists with -1 separators: one polygon (or strip, or fan) per run.
template<class F> void runs(const std::vector<float>& list, F&& flush) {
    std::vector<UINT> run;
    for (const float f : list) {
        if (f < 0) {
            if (!run.empty()) flush(run);
            run.clear();
        } else run.push_back(indexOf(f));
    }
    if (!run.empty()) flush(run);
}

class Evaluator {
public:
    Evaluator(Tree& tree, Model& model) : tree_(tree), sink_(model), model_(model) {}
    void run() {
        if (tree_.v1) walkV1();
        else walk();
        sink_.finish();
    }

private:
    Tree& tree_;
    Sink sink_;
    Model& model_;
    size_t work_ = 0;
    bool stop_ = false;
    std::unordered_map<uint32_t, std::vector<Point>> points_;

    // The points of a Coordinate node, converted once (instances share them).
    const std::vector<Point>& pointsOf(uint32_t node) {
        auto [it, fresh] = points_.try_emplace(node);
        if (fresh)
            for (auto& f : tree_.pool[node].fields)
                if (f.name == "point") {
                    it->second.reserve(f.values.size() / 3);
                    for (size_t i = 0; i + 2 < f.values.size(); i += 3)
                        it->second.push_back({f.values[i], f.values[i + 1], f.values[i + 2]});
                    std::vector<float>().swap(f.values);
                }
        return it->second;
    }
    const std::vector<Point>* coordinates(uint32_t geometry) {
        for (const uint32_t k : tree_.pool[geometry].kids) {
            const auto type = tree_.pool[k].type;
            if (type == "Coordinate" || type == "CoordinateDouble" || type == "Coordinate3") return &pointsOf(k);
        }
        return nullptr;
    }
    const std::vector<Point>* tessellate(uint32_t index, std::vector<Point>& generated, std::vector<UINT>& t,
                                         const std::vector<Point>* shared) {
        const VNode& g = tree_.pool[index];
        const auto type = g.type;
        if (type == "Box" || type == "Cube" || type == "Sphere" || type == "Cone" || type == "Cylinder") {
            primitive(g, generated, t);
            return &generated;
        }
        if (type == "ElevationGrid") {
            const auto nx = static_cast<size_t>(std::max(0.0f, scalar(g.field("xDimension"), 0))),
                       nz = static_cast<size_t>(std::max(0.0f, scalar(g.field("zDimension"), 0)));
            const float sx = scalar(g.field("xSpacing"), 1), sz = scalar(g.field("zSpacing"), 1);
            const auto* h = g.field("height");
            if (nx < 2 || nz < 2 || !h || nx > 1 << 20 || nz > 1 << 20 || nx * nz > Mesh::maxPoints || h->size() < nx * nz) {
                model_.truncated = true;
                return nullptr;
            }
            generated.reserve(nx * nz);
            for (size_t k = 0; k < nz; ++k)
                for (size_t i = 0; i < nx; ++i)
                    generated.push_back({static_cast<float>(i) * sx, (*h)[k * nx + i], static_cast<float>(k) * sz});
            for (size_t k = 0; k + 1 < nz; ++k)
                for (size_t i = 0; i + 1 < nx; ++i) {
                    const auto a = static_cast<UINT>(k * nx + i), b = static_cast<UINT>((k + 1) * nx + i);
                    t.insert(t.end(), {a, b, a + 1, a + 1, b, b + 1});
                }
            return &generated;
        }
        const auto* pts = shared ? shared : coordinates(index);
        if (!pts) return nullptr;
        const auto* list = g.field(type == "IndexedFaceSet" ? "coordIndex" : "index");
        if (type == "IndexedFaceSet") {
            if (!list) return nullptr;
            runs(*list, [&](std::vector<UINT>& poly) {
                if (!g.ccw) std::ranges::reverse(poly);
                triangulate(*pts, poly, t);
            });
        } else if (type == "IndexedTriangleSet" || type == "IndexedQuadSet") {
            if (!list) return nullptr;
            std::vector<UINT> all;
            for (const float f : *list) if (f >= 0) all.push_back(indexOf(f));
            if (type == "IndexedTriangleSet")
                for (size_t i = 0; i + 3 <= all.size(); i += 3) t.insert(t.end(), {all[i], all[i + 1], all[i + 2]});
            else
                for (size_t i = 0; i + 4 <= all.size(); i += 4)
                    t.insert(t.end(), {all[i], all[i + 1], all[i + 2], all[i], all[i + 2], all[i + 3]});
        } else if (type == "IndexedTriangleStripSet" || type == "IndexedTriangleFanSet") {
            if (!list) return nullptr;
            const bool strip = type == "IndexedTriangleStripSet";
            runs(*list, [&](const std::vector<UINT>& r) {
                for (size_t k = 0; k + 2 < r.size(); ++k) {
                    if (strip) t.insert(t.end(), {r[k + (k & 1 ? 1 : 0)], r[k + (k & 1 ? 0 : 1)], r[k + 2]});
                    else t.insert(t.end(), {r[0], r[k + 1], r[k + 2]});
                }
            });
        } else {    // TriangleSet, QuadSet, TriangleStripSet, TriangleFanSet: the vertices in order
            const auto count = static_cast<UINT>(pts->size());
            if (type == "TriangleSet") {
                for (UINT i = 0; i + 3 <= count; i += 3) t.insert(t.end(), {i, i + 1, i + 2});
            } else if (type == "QuadSet") {
                for (UINT i = 0; i + 4 <= count; i += 4) t.insert(t.end(), {i, i + 1, i + 2, i, i + 2, i + 3});
            } else {
                const bool strip = type == "TriangleStripSet";
                const auto* counts = g.field(strip ? "stripCount" : "fanCount");
                if (!counts) return nullptr;
                UINT at = 0;
                for (const float f : *counts) {
                    const UINT n = indexOf(f);
                    if (n > count - at) break;
                    for (UINT k = 0; k + 2 < n; ++k) {
                        if (strip) t.insert(t.end(), {at + k + (k & 1 ? 1 : 0), at + k + (k & 1 ? 0 : 1), at + k + 2});
                        else t.insert(t.end(), {at, at + k + 1, at + k + 2});
                    }
                    at += n;
                }
            }
        }
        return pts;
    }
    void emit(uint32_t geometry, const Mat& world, UINT rgb, const std::vector<Point>* shared) {
        std::vector<Point> generated;
        std::vector<UINT> t;
        const auto* pts = tessellate(geometry, generated, t, shared);
        if (!pts || t.empty()) return;
        work_ += pts->size() + t.size();
        if (work_ > kMaxWork) {
            model_.truncated = stop_ = true;
            return;
        }
        sink_.add(*pts, t, world, rgb);
    }
    void shape(uint32_t index, const Mat& world) {
        UINT rgb = Mesh::clay;
        int64_t geometry = -1;
        for (const uint32_t k : tree_.pool[index].kids) {
            const VNode& n = tree_.pool[k];
            if (isGeometry(n.type)) {
                if (geometry < 0) geometry = k;
            } else if (n.type == "Appearance") {
                for (const uint32_t m : n.kids)
                    if (tree_.pool[m].type == "Material") rgb = diffuse(tree_.pool[m]);
            }
        }
        if (geometry >= 0) emit(static_cast<uint32_t>(geometry), world, rgb, nullptr);
    }

    void walk() {
        struct Frame {
            uint32_t node;
            Mat world;
        };
        std::vector<Frame> stack{{0, Mat{}}};
        size_t visits = 0;
        while (!stack.empty() && !stop_ && !sink_.full()) {
            if (++visits > kMaxVisits) {
                model_.truncated = true;
                return;
            }
            const Frame f = stack.back();
            stack.pop_back();
            const VNode& n = tree_.pool[f.node];
            if (n.type == "Shape") {
                shape(f.node, f.world);
                continue;
            }
            if (!isContainer(n.type)) continue;
            const Mat world = n.type == "Transform" ? f.world * transformOf(n) : f.world;
            if (n.type == "Switch") {
                const auto choice = static_cast<int64_t>(scalar(n.field("whichChoice"), -1));
                if (choice >= 0 && static_cast<size_t>(choice) < n.kids.size()) stack.push_back({n.kids[static_cast<size_t>(choice)], world});
            } else if (n.type == "LOD") {
                if (!n.kids.empty()) stack.push_back({n.kids[0], world});
            } else if (stack.size() + n.kids.size() <= kMaxVisits) {
                for (auto it = n.kids.rbegin(); it != n.kids.rend(); ++it) stack.push_back({*it, world});
            } else model_.truncated = true;
        }
    }

    // VRML 1.0 is a state machine in document order: Separator saves and restores the state, Group lets it leak.
    void walkV1() {
        struct State {
            Mat m;
            UINT rgb = Mesh::clay;
            const std::vector<Point>* coords = nullptr;
        };
        struct Frame {
            uint32_t node;
            size_t next, end;
            State state;
            bool leak;
        };
        std::vector<Frame> stack{{0, 0, tree_.pool[0].kids.size(), State{}, true}};
        size_t visits = 0;
        while (!stack.empty() && !stop_ && !sink_.full()) {
            Frame& f = stack.back();
            if (f.next >= f.end) {
                const Frame finished = f;
                stack.pop_back();
                if (finished.leak && !stack.empty()) stack.back().state = finished.state;
                continue;
            }
            const uint32_t k = tree_.pool[f.node].kids[f.next++];
            if (++visits > kMaxVisits) {
                model_.truncated = true;
                return;
            }
            const VNode& kid = tree_.pool[k];
            const auto t = kid.type;
            if (t == "Separator" || t == "Group" || t == "TransformSeparator" || t == "Switch" || t == "WWWAnchor" || t == "LOD") {
                size_t begin = 0, end = kid.kids.size();
                if (t == "Switch") {
                    const auto which = static_cast<int64_t>(scalar(kid.field("whichChild"), -1));
                    if (which == -1) continue;
                    if (which >= 0) {
                        if (static_cast<size_t>(which) >= end) continue;
                        begin = static_cast<size_t>(which);
                        end = begin + 1;
                    }
                } else if (t == "LOD") end = std::min<size_t>(end, 1);
                if (stack.size() < kMaxFrames) stack.push_back({k, begin, end, f.state, t == "Group"});
            } else if (t == "Transform" || t == "Translation" || t == "Rotation" || t == "Scale") {
                f.state.m = f.state.m * transformOf(kid);
            } else if (t == "MatrixTransform") {
                if (const auto* v = kid.field("matrix"); v && v->size() >= 16) {
                    float m[16];
                    std::copy_n(v->begin(), 16, m);
                    f.state.m = f.state.m * fromColumnMajor(m);
                }
            } else if (t == "Material") f.state.rgb = diffuse(kid);
            else if (t == "Coordinate3") f.state.coords = &pointsOf(k);
            else if (isGeometry(t)) emit(k, f.state.m, f.state.rgb, f.state.coords);
        }
    }
};
}

Result<Model> loadVrml(const Document& doc) try {
    auto data = readAll(doc, kMaxText);
    if (!data) return std::unexpected(data.error());
    Buffer text = std::move(*data);
    if (text.size() >= 2 && octet(text, 0) == 0x1f && octet(text, 1) == 0x8b) {
        auto plain = gunzip(text, kMaxText);
        if (!plain) return std::unexpected(plain.error());
        text = std::move(*plain);
    }
    std::string_view view = chars(text);
    if (view.starts_with("\xEF\xBB\xBF")) view.remove_prefix(3);
    const auto lead = view.find_first_not_of(" \t\r\n");
    Tree tree;
    if (lead != std::string_view::npos && view[lead] == '<') parseX3d(view, tree);
    else {
        tree.v1 = view.starts_with("#VRML V1");
        parseVrml(view, tree);
    }
    Model model;
    Evaluator(tree, model).run();
    if (model.truncated && !model.boxOnly) model.notes.push_back(L"Some geometry is too large or unsupported and is not drawn");
    if (model.mesh.faces.empty()) return fail("No triangles in model");
    model.title = tree.title;
    if (!tree.title.empty()) model.details.push_back({L"Title", tree.title});
    if (!tree.generator.empty()) model.details.push_back({L"Generator", tree.generator});
    model.details.push_back({L"Units", L"meter"});
    model.details.push_back({L"Up axis", L"Y_UP"});
    orient(model, Up::y);
    return model;
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported VRML or X3D file", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Format size limit exceeded", E_OUTOFMEMORY);
}
}
#endif
