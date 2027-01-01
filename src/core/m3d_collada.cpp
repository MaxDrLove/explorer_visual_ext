#include "m3d_xml.h"
#include "tools.h"
#include <cmath>
#include <map>

// Collada (.dae): geometry libraries, visual-scene nodes with transforms, instances and diffuse colours.
#if ENABLE_EXTRA_3D
namespace eve::m3d {
namespace {
constexpr size_t kMaxFloats = 3 * 2 * Mesh::maxPoints;      // one float_array
constexpr size_t kMaxCorners = 4 * Mesh::maxFaces;          // one <p>
constexpr size_t kMaxWork = 2'000'000;
constexpr size_t kMaxJoints = 8;                            // joints read per skin: the first one found places the mesh
constexpr uint32_t kNone = 0xffffffffu;
constexpr float kRadians = 3.14159265358979f / 180.0f;

bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// Next unsigned integer of a white-space separated list; false at the end, throws on anything else.
bool nextIndex(std::string_view& text, UINT& value) {
    size_t i = 0;
    while (i < text.size() && space(text[i])) ++i;
    if (i == text.size()) { text = {}; return false; }
    uint64_t v = 0;
    const size_t start = i;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
        v = v * 10 + static_cast<uint64_t>(text[i] - '0');
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, v > 0xffffffffULL);
        ++i;
    }
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, i == start || (i < text.size() && !space(text[i])));
    value = static_cast<UINT>(v);
    text.remove_prefix(i);
    return true;
}

// Vertex indices of the corners of one <p>: tokens come `stride` at a time and `offset` selects the VERTEX one.
void corners(std::string_view text, size_t stride, size_t offset, std::vector<UINT>& out) {
    UINT v;
    size_t k = 0;
    while (nextIndex(text, v)) {
        if (k == offset) {
            THROW_HR_IF(WINCODEC_ERR_BADIMAGE, out.size() >= kMaxCorners);
            out.push_back(v);
        }
        if (++k == stride) k = 0;
    }
}

std::string_view reference(std::string_view url) {
    if (url.starts_with('#')) url.remove_prefix(1);
    return url;
}

struct Input {
    std::string semantic, source;
    size_t offset = 0;
};
struct Primitive {
    enum class Kind { triangles, polylist, polygons, strips, fans } kind = Kind::triangles;
    std::string material;
    std::vector<Input> inputs;
    std::string_view vcount;
    std::vector<std::string_view> p;
};
struct Source {
    std::string_view floats;
    size_t stride = 3, offset = 0;
};
struct Part {
    std::vector<UINT> triangles;
    std::string material;
};
struct Geometry {
    std::vector<Point> points;
    std::vector<Part> parts;
};
struct Binding {
    std::string symbol, target;
};
struct Instance {
    enum class Kind { geometry, controller, node } kind = Kind::geometry;
    std::string url;
    std::vector<Binding> bindings;
    std::vector<std::string> skeletons;             // root nodes of a controller's joints
};
struct Node {
    Mat local;
    uint32_t parent = kNone;
    std::vector<Instance> instances;
    std::vector<uint32_t> kids;
};
// A <skin> (posed by joints) or a <morph>: what it deforms and, for a skin, how its joints place the mesh.
struct Controller {
    std::string source;                             // a geometry, or another controller
    bool skin = false;
    Mat bind;                                       // bind_shape_matrix
    std::vector<std::string> joints;                // the first few joints (sid or id) and their inverse bind matrices
    std::vector<Mat> inverse;
};

class Collada {
public:
    Result<Model> load(std::string_view text);

private:
    std::map<std::string, Geometry, std::less<>> geometries_;
    std::map<std::string, Controller, std::less<>> controllers_;
    std::map<std::string, std::string, std::less<>> materialEffect_, effectColor_;
    std::map<std::string, UINT, std::less<>> colors_;
    std::map<std::string, uint32_t, std::less<>> nodeIds_;
    std::multimap<std::string, uint32_t, std::less<>> nodeSids_;
    std::map<std::string, Mat, std::less<>> poses_;         // controller (and skeleton) -> placement of its mesh
    std::vector<Node> nodes_;
    struct Scene {
        std::string id;
        std::vector<uint32_t> roots;
    };
    std::vector<Scene> scenes_;
    std::string selectedScene_;
    std::wstring generator_, author_, unitName_;
    std::string up_ = "Y_UP";
    bool truncated_ = false;
    size_t steps_ = 0;                                      // parent links followed while looking for joints

    void asset(XmlPull& x);
    void geometry(XmlPull& x);
    void mesh(XmlPull& x, Geometry& g);
    void primitive(XmlPull& x, Primitive::Kind kind, std::vector<Primitive>& list);
    void controllers(XmlPull& x);
    void skin(XmlPull& x, Controller& c);
    void materials(XmlPull& x);
    void effects(XmlPull& x);
    void nodes(XmlPull& x, int scene);
    void instance(XmlPull& x, Instance::Kind kind, Node& node);
    UINT colorOf(const Instance& inst, const std::string& symbol) const;

    struct Placement {
        std::string geometry;
        Mat matrix;
        bool skinned = false;               // the matrix replaces the transforms of the node
    };
    Placement place(const Instance& inst);
    Mat pose(const Instance& inst, const std::string& id, const Controller& c);
    uint32_t findJoint(const Instance& inst, const std::string& name);
    Mat worldOf(uint32_t node);
};

void Collada::asset(XmlPull& x) {
    const size_t own = x.depth;
    while (x.child(own)) {
        if (x.name == "unit") {
            unitName_ = clean(XmlPull::decode(x.attr("name")), 40);
            if (unitName_.empty()) unitName_ = clean(XmlPull::decode(x.attr("meter")), 40);
            x.skip();
        } else if (x.name == "up_axis") up_ = std::string(trim(x.content()));
        else if (x.name == "contributor") {
            const size_t contributor = x.depth;
            while (x.child(contributor)) {
                if (x.name == "authoring_tool" && generator_.empty()) generator_ = clean(XmlPull::decode(x.content()));
                else if (x.name == "author" && author_.empty()) author_ = clean(XmlPull::decode(x.content()));
                else x.skip();
            }
        } else x.skip();
    }
}

void Collada::primitive(XmlPull& x, Primitive::Kind kind, std::vector<Primitive>& list) {
    Primitive prim;
    prim.kind = kind;
    prim.material = XmlPull::decode(x.attr("material"));
    const size_t own = x.depth;
    while (x.child(own)) {
        if (x.name == "input") {
            Input in;
            in.semantic = std::string(x.attr("semantic"));
            in.source = std::string(reference(XmlPull::decode(x.attr("source"))));
            const auto offset = x.attr("offset");
            in.offset = offset.empty() ? 0 : xmlIndex(offset);
            THROW_HR_IF(WINCODEC_ERR_BADIMAGE, in.offset > 64);
            prim.inputs.push_back(std::move(in));
            x.skip();
        } else if (x.name == "vcount") prim.vcount = x.content();
        else if (x.name == "p") prim.p.push_back(x.content());
        else x.skip();
    }
    list.push_back(std::move(prim));
}

void Collada::mesh(XmlPull& x, Geometry& g) {
    std::map<std::string, Source, std::less<>> sources;
    std::map<std::string, std::string, std::less<>> vertices;       // <vertices> id -> position source id
    std::string onlyVertices;                                       // a mesh has exactly one <vertices>
    std::vector<Primitive> prims;
    const size_t own = x.depth;
    while (x.child(own)) {
        const auto name = x.name;
        if (name == "source") {
            const std::string id = XmlPull::decode(x.attr("id"));
            Source s;
            const size_t source = x.depth;
            while (x.child(source)) {
                if (x.name == "float_array") s.floats = x.content();
                else if (x.name == "technique_common") {
                    const size_t common = x.depth;
                    while (x.child(common)) {
                        if (x.name == "accessor") {
                            if (const auto stride = x.attr("stride"); !stride.empty()) s.stride = xmlIndex(stride);
                            if (const auto offset = x.attr("offset"); !offset.empty()) s.offset = xmlIndex(offset);
                        }
                        x.skip();
                    }
                } else x.skip();
            }
            sources[id] = s;
        } else if (name == "vertices") {
            const std::string id = XmlPull::decode(x.attr("id"));
            const size_t v = x.depth;
            while (x.child(v)) {
                if (x.name == "input" && x.attr("semantic") == "POSITION") {
                    vertices[id] = std::string(reference(XmlPull::decode(x.attr("source"))));
                    if (onlyVertices.empty()) onlyVertices = vertices[id];
                }
                x.skip();
            }
        } else if (name == "triangles") primitive(x, Primitive::Kind::triangles, prims);
        else if (name == "polylist") primitive(x, Primitive::Kind::polylist, prims);
        else if (name == "polygons") primitive(x, Primitive::Kind::polygons, prims);
        else if (name == "tristrips") primitive(x, Primitive::Kind::strips, prims);
        else if (name == "trifans") primitive(x, Primitive::Kind::fans, prims);
        else x.skip();
    }
    if (prims.empty()) return;

    // Positions: the source behind the first VERTEX input of the first primitive. Some exporters name a <vertices> that
    // does not exist (or give every mesh the same id): the mesh's own one stands in.
    std::string positionSource;
    for (const Input& in : prims[0].inputs)
        if (in.semantic == "VERTEX" || in.semantic == "POSITION") {
            const auto v = vertices.find(in.source);
            if (v != vertices.end()) positionSource = v->second;
            else positionSource = in.semantic == "VERTEX" && !sources.contains(in.source) ? onlyVertices : in.source;
            break;
        }
    const auto found = sources.find(positionSource);
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, found == sources.end());
    const Source& src = found->second;
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, src.stride < 3 || src.stride > 16);
    const auto floats = numbers(src.floats, kMaxFloats);
    if (floats.size() > src.offset + 2) {
        const size_t n = (floats.size() - src.offset) / src.stride;
        g.points.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            const size_t at = src.offset + i * src.stride;
            if (at + 2 >= floats.size()) break;
            g.points.push_back({floats[at], floats[at + 1], floats[at + 2]});
        }
    }

    for (const Primitive& prim : prims) {
        size_t stride = 1, vertexOffset = 0;
        bool hasVertex = false;
        for (const Input& in : prim.inputs) {
            stride = std::max(stride, in.offset + 1);
            if (!hasVertex && (in.semantic == "VERTEX" || in.semantic == "POSITION")) { vertexOffset = in.offset; hasVertex = true; }
        }
        if (!hasVertex) continue;
        Part part;
        part.material = prim.material;
        std::vector<UINT> ring, counts;
        using Kind = Primitive::Kind;
        if (prim.kind == Kind::triangles) {
            for (const auto text : prim.p) corners(text, stride, vertexOffset, ring);
            ring.resize(ring.size() / 3 * 3);
            part.triangles = std::move(ring);
        } else if (prim.kind == Kind::polylist) {
            std::vector<UINT> all;
            for (const auto text : prim.p) corners(text, stride, vertexOffset, all);
            std::string_view list = prim.vcount;
            UINT vc;
            size_t at = 0;
            while (nextIndex(list, vc) && at < all.size()) {
                const size_t n = std::min<size_t>(vc, all.size() - at);
                triangulate(g.points, std::span<const UINT>(all).subspan(at, n), part.triangles);
                at += n;
            }
        } else if (prim.kind == Kind::polygons) {
            for (const auto text : prim.p) {
                ring.clear();
                corners(text, stride, vertexOffset, ring);
                triangulate(g.points, ring, part.triangles);
            }
        } else {
            for (const auto text : prim.p) {
                ring.clear();
                corners(text, stride, vertexOffset, ring);
                for (size_t k = 0; k + 2 < ring.size(); ++k) {
                    if (prim.kind == Kind::strips) {
                        const bool odd = k & 1;
                        part.triangles.insert(part.triangles.end(), {ring[k + (odd ? 1 : 0)], ring[k + (odd ? 0 : 1)], ring[k + 2]});
                    } else part.triangles.insert(part.triangles.end(), {ring[0], ring[k + 1], ring[k + 2]});
                }
            }
        }
        g.parts.push_back(std::move(part));
    }
}

void Collada::geometry(XmlPull& x) {
    const std::string id = XmlPull::decode(x.attr("id"));
    Geometry g;
    const size_t own = x.depth;
    while (x.child(own)) {
        if (x.name == "mesh") mesh(x, g);
        else x.skip();
    }
    if (!id.empty() && !g.parts.empty()) geometries_[id] = std::move(g);
}

void Collada::controllers(XmlPull& x) {
    const size_t own = x.depth;
    while (x.child(own)) {
        if (x.name != "controller") { x.skip(); continue; }
        const std::string id = XmlPull::decode(x.attr("id"));
        const size_t controller = x.depth;
        Controller c;
        while (x.child(controller)) {
            if (x.name == "skin") {
                c.skin = true;
                c.source = std::string(reference(XmlPull::decode(x.attr("source"))));
                skin(x, c);
            } else if (x.name == "morph") {
                c.source = std::string(reference(XmlPull::decode(x.attr("source"))));
                x.skip();
            } else x.skip();
        }
        if (!id.empty() && !c.source.empty()) controllers_[id] = std::move(c);
    }
}

// Reads the bind shape and the first joints with their inverse bind matrices; the weights are not needed.
void Collada::skin(XmlPull& x, Controller& c) {
    std::map<std::string, std::string_view, std::less<>> arrays;        // source id -> text of its array
    std::string jointSource, matrixSource;
    const size_t own = x.depth;
    while (x.child(own)) {
        if (x.name == "bind_shape_matrix") {
            auto text = x.content();
            float m[16];
            bool ok = true;
            try {
                for (float& v : m) ok = ok && nextNumber(text, v);
            } catch (const wil::ResultException&) { ok = false; }
            if (ok) c.bind = fromRowMajor(m);
        } else if (x.name == "source") {
            const std::string id = XmlPull::decode(x.attr("id"));
            const size_t source = x.depth;
            while (x.child(source)) {
                if (x.name == "Name_array" || x.name == "IDREF_array" || x.name == "float_array") arrays.try_emplace(id, x.content());
                else x.skip();
            }
        } else if (x.name == "joints") {
            const size_t joints = x.depth;
            while (x.child(joints)) {
                if (x.name == "input") {
                    const auto semantic = x.attr("semantic");
                    const std::string source = std::string(reference(XmlPull::decode(x.attr("source"))));
                    if (semantic == "JOINT") jointSource = source;
                    else if (semantic == "INV_BIND_MATRIX") matrixSource = source;
                }
                x.skip();
            }
        } else x.skip();
    }
    const auto names = arrays.find(jointSource), matrices = arrays.find(matrixSource);
    if (names == arrays.end() || matrices == arrays.end()) return;
    std::string_view list = names->second, values = matrices->second;
    const auto word = [](std::string_view& text) {
        size_t i = 0;
        while (i < text.size() && space(text[i])) ++i;
        size_t j = i;
        while (j < text.size() && !space(text[j])) ++j;
        const auto token = text.substr(i, j - i);
        text.remove_prefix(j);
        return token;
    };
    try {
        for (auto name = word(list); !name.empty() && c.joints.size() < kMaxJoints; name = word(list)) {
            float m[16];
            bool ok = true;
            for (float& v : m) ok = ok && nextNumber(values, v);
            if (!ok) break;
            c.joints.push_back(XmlPull::decode(name));
            c.inverse.push_back(fromRowMajor(m));
        }
    } catch (const wil::ResultException&) {
        c.joints.clear();
        c.inverse.clear();
    }
}

void Collada::materials(XmlPull& x) {
    const size_t own = x.depth;
    while (x.child(own)) {
        if (x.name != "material") { x.skip(); continue; }
        const std::string id = XmlPull::decode(x.attr("id"));
        const size_t material = x.depth;
        while (x.child(material)) {
            if (x.name == "instance_effect") materialEffect_[id] = std::string(reference(XmlPull::decode(x.attr("url"))));
            x.skip();
        }
    }
}

void Collada::effects(XmlPull& x) {
    const size_t own = x.depth;
    while (x.child(own)) {
        if (x.name != "effect") { x.skip(); continue; }
        const std::string id = XmlPull::decode(x.attr("id"));
        const size_t effect = x.depth;
        size_t diffuse = 0;
        bool found = false;
        for (;;) {
            const auto kind = x.next();
            if (kind == XmlPull::Kind::done) break;
            if (kind == XmlPull::Kind::end) {
                if (x.depth < effect) break;
                if (diffuse && x.depth < diffuse) diffuse = 0;
            } else if (kind == XmlPull::Kind::start) {
                if (x.name == "diffuse") diffuse = x.depth;
                else if (diffuse && x.name == "color" && !found) {
                    const auto c = numbers(x.content(), 4);
                    if (c.size() >= 3) {
                        UINT rgb = 0;
                        for (size_t i = 0; i < 3; ++i) rgb = (rgb << 8) | static_cast<UINT>(std::clamp(c[i], 0.0f, 1.0f) * 255.0f + 0.5f);
                        colors_[id] = rgb;
                        found = true;
                    }
                }
            }
        }
    }
}

void Collada::instance(XmlPull& x, Instance::Kind kind, Node& node) {
    Instance inst;
    inst.kind = kind;
    inst.url = std::string(reference(XmlPull::decode(x.attr("url"))));
    const size_t own = x.depth;
    for (;;) {
        const auto event = x.next();
        if (event == XmlPull::Kind::done) break;
        if (event == XmlPull::Kind::end && x.depth < own) break;
        if (event == XmlPull::Kind::start && x.name == "instance_material")
            inst.bindings.push_back({XmlPull::decode(x.attr("symbol")), std::string(reference(XmlPull::decode(x.attr("target"))))});
        else if (event == XmlPull::Kind::start && x.name == "skeleton" && inst.skeletons.size() < 8) {
            const std::string root = XmlPull::decode(trim(x.content()));
            inst.skeletons.push_back(std::string(reference(root)));
        }
    }
    node.instances.push_back(std::move(inst));
}

void Collada::nodes(XmlPull& x, int scene) {
    const size_t own = x.depth;
    std::vector<uint32_t> open;
    for (;;) {
        const auto kind = x.next();
        if (kind == XmlPull::Kind::done) return;
        if (kind == XmlPull::Kind::end) {
            if (x.depth < own) return;
            if (x.name == "node" && !open.empty()) open.pop_back();
            continue;
        }
        if (kind != XmlPull::Kind::start) continue;
        const auto name = x.name;
        if (name == "node") {
            if (nodes_.size() >= kMaxVisits) { truncated_ = true; x.skip(); continue; }
            const auto index = static_cast<uint32_t>(nodes_.size());
            const std::string id = XmlPull::decode(x.attr("id"));
            const std::string sid = XmlPull::decode(x.attr("sid"));
            if (!id.empty()) nodeIds_.try_emplace(id, index);
            if (!sid.empty()) nodeSids_.emplace(sid, index);
            nodes_.emplace_back();
            if (open.empty()) {
                if (scene >= 0) scenes_[static_cast<size_t>(scene)].roots.push_back(index);
            } else {
                nodes_[open.back()].kids.push_back(index);
                nodes_[index].parent = open.back();
            }
            open.push_back(index);
            continue;
        }
        if (open.empty()) { x.skip(); continue; }
        Node& node = nodes_[open.back()];
        if (name == "matrix" || name == "translate" || name == "rotate" || name == "scale") {
            const auto v = numbers(x.content(), 16);
            Mat t;
            if (name == "matrix" && v.size() == 16) {
                float m[16];
                std::copy(v.begin(), v.end(), m);
                t = fromRowMajor(m);
            } else if (name == "translate" && v.size() == 3) t = translation(v[0], v[1], v[2]);
            else if (name == "scale" && v.size() == 3) t = scaling(v[0], v[1], v[2]);
            else if (name == "rotate" && v.size() == 4) t = rotation(v[0], v[1], v[2], v[3] * kRadians);
            node.local = node.local * t;
        } else if (name == "instance_geometry") instance(x, Instance::Kind::geometry, node);
        else if (name == "instance_controller") instance(x, Instance::Kind::controller, node);
        else if (name == "instance_node") instance(x, Instance::Kind::node, node);
        else x.skip();
    }
}

Mat Collada::worldOf(uint32_t node) {
    Mat m;
    for (uint32_t n = node; n != kNone && steps_ < kMaxWork; n = nodes_[n].parent, ++steps_) m = nodes_[n].local * m;
    return m;
}

// A joint is addressed by sid below the controller's skeleton roots, or by id anywhere.
uint32_t Collada::findJoint(const Instance& inst, const std::string& name) {
    std::vector<uint32_t> candidates;
    const auto [first, last] = nodeSids_.equal_range(name);
    for (auto it = first; it != last && candidates.size() < 32; ++it) candidates.push_back(it->second);
    if (const auto id = nodeIds_.find(name); id != nodeIds_.end()) candidates.push_back(id->second);
    for (const uint32_t candidate : candidates)
        for (const std::string& skeleton : inst.skeletons) {
            const auto root = nodeIds_.find(skeleton);
            if (root == nodeIds_.end()) continue;
            for (uint32_t n = candidate; n != kNone && steps_ < kMaxWork; n = nodes_[n].parent, ++steps_)
                if (n == root->second) return candidate;
        }
    return candidates.empty() ? kNone : candidates.front();
}

// Where a skin puts its mesh in the pose the file describes: joint * inverse bind * bind shape. Joints move with the
// scene, so only the first one found is used; in a bind pose every joint gives the same product.
Mat Collada::pose(const Instance& inst, const std::string& id, const Controller& c) {
    const std::string key = id + '\n' + (inst.skeletons.empty() ? std::string() : inst.skeletons.front());
    if (const auto cached = poses_.find(key); cached != poses_.end()) return cached->second;
    Mat joint;
    for (size_t k = 0; k < c.joints.size(); ++k) {
        const uint32_t node = findJoint(inst, c.joints[k]);
        if (node == kNone) continue;
        joint = worldOf(node) * c.inverse[k];
        break;
    }
    return poses_.emplace(key, joint * c.bind).first->second;
}

Collada::Placement Collada::place(const Instance& inst) {
    Placement p{inst.url, Mat{}, false};
    for (int level = 0; level < 4; ++level) {
        const auto c = controllers_.find(p.geometry);
        if (c == controllers_.end()) break;
        if (c->second.skin) {
            // A collapsed pose (a joint scaled to nothing) would hide the model: the node places it instead.
            const Mat m = pose(inst, c->first, c->second);
            const float det = determinant(m);
            if (std::isfinite(det) && std::abs(det) > 1e-18f) {
                p.matrix = p.matrix * m;
                p.skinned = true;
            }
        }
        p.geometry = c->second.source;
    }
    return p;
}

UINT Collada::colorOf(const Instance& inst, const std::string& symbol) const {
    std::string material = symbol;
    for (const Binding& b : inst.bindings)
        if (b.symbol == symbol) { material = b.target; break; }
    const auto effect = materialEffect_.find(material);
    const auto color = colors_.find(effect != materialEffect_.end() ? effect->second : material);
    if (color == colors_.end()) return Mesh::clay;
    const UINT c = color->second;
    return (c & 0xffffff) == 0xffffff ? Mesh::clay : c;
}

Result<Model> Collada::load(std::string_view text) {
    XmlPull x(text);
    auto kind = x.next();
    while (kind == XmlPull::Kind::text) kind = x.next();
    if (kind != XmlPull::Kind::start || x.name != "COLLADA") return fail("Invalid or unsupported Collada file");
    const size_t own = x.depth;
    while (x.child(own)) {
        const auto name = x.name;
        if (name == "asset") asset(x);
        else if (name == "library_geometries") {
            const size_t lib = x.depth;
            while (x.child(lib)) {
                if (x.name == "geometry") geometry(x);
                else x.skip();
            }
        } else if (name == "library_controllers") controllers(x);
        else if (name == "library_materials") materials(x);
        else if (name == "library_effects") effects(x);
        else if (name == "library_visual_scenes") {
            const size_t lib = x.depth;
            while (x.child(lib)) {
                if (x.name != "visual_scene") { x.skip(); continue; }
                scenes_.push_back({XmlPull::decode(x.attr("id")), {}});
                nodes(x, static_cast<int>(scenes_.size() - 1));
            }
        } else if (name == "library_nodes") nodes(x, -1);
        else if (name == "scene") {
            const size_t scene = x.depth;
            while (x.child(scene)) {
                if (x.name == "instance_visual_scene") selectedScene_ = std::string(reference(XmlPull::decode(x.attr("url"))));
                x.skip();
            }
        } else x.skip();
    }

    Model model;
    Sink sink(model);
    size_t work = 0;
    const auto draw = [&](const Instance& inst, const Mat& world) {
        std::string id = inst.url;
        Mat placed = world;
        if (inst.kind == Instance::Kind::controller) {
            if (!controllers_.contains(inst.url)) return false;
            const Placement p = place(inst);
            id = p.geometry;
            if (p.skinned) placed = p.matrix;
        }
        const auto g = geometries_.find(id);
        if (g == geometries_.end()) return false;
        bool first = true;
        for (const Part& part : g->second.parts) {
            if (++work > kMaxWork) { truncated_ = true; return true; }
            sink.add(g->second.points, part.triangles, placed, colorOf(inst, part.material), first);
            first = false;
        }
        return !first;
    };

    struct Frame {
        uint32_t node;
        Mat world;
        bool leave = false;
    };
    std::vector<Frame> stack;
    std::vector<uint8_t> active(nodes_.size());     // nodes of the current path: instancing one of them again would loop
    const Scene* scene = nullptr;
    for (const Scene& s : scenes_)
        if (!scene || s.id == selectedScene_) scene = &s;
    size_t visits = 0;
    bool drawn = false;
    if (scene) {
        for (auto it = scene->roots.rbegin(); it != scene->roots.rend(); ++it) stack.push_back({*it, Mat{}});
        while (!stack.empty() && visits < kMaxVisits && work <= kMaxWork) {
            const Frame f = stack.back();
            stack.pop_back();
            if (f.leave) {
                active[f.node] = 0;
                continue;
            }
            if (active[f.node]) {
                truncated_ = true;
                continue;
            }
            ++visits;
            active[f.node] = 1;
            stack.push_back({f.node, Mat{}, true});
            const Node& n = nodes_[f.node];
            const Mat world = f.world * n.local;
            for (const Instance& inst : n.instances) {
                if (inst.kind == Instance::Kind::node) {
                    const auto target = nodeIds_.find(inst.url);
                    if (target != nodeIds_.end() && stack.size() < kMaxVisits) stack.push_back({target->second, world});
                } else if (draw(inst, world)) drawn = true;
            }
            if (stack.size() + n.kids.size() <= kMaxVisits)
                for (auto it = n.kids.rbegin(); it != n.kids.rend(); ++it) stack.push_back({*it, world});
        }
        if (!stack.empty()) truncated_ = true;
    }
    if (!drawn)
        for (const auto& [id, g] : geometries_) {
            bool first = true;
            for (const Part& part : g.parts) {
                sink.add(g.points, part.triangles, Mat{}, Mesh::clay, first);
                first = false;
            }
        }
    sink.finish();
    if (model.truncated || truncated_) model.notes.push_back(L"Some geometry is too large or unsupported and is not drawn");
    if (model.mesh.faces.empty()) return fail("No triangles in model");

    if (!author_.empty()) model.details.push_back({L"Author", author_});
    if (!generator_.empty()) model.details.push_back({L"Generator", generator_});
    model.details.push_back({L"Units", unitName_.empty() ? std::wstring(L"meter") : unitName_});
    const Up up = up_ == "Z_UP" ? Up::z : up_ == "X_UP" ? Up::x : Up::y;
    model.details.push_back({L"Up axis", up_.empty() ? L"Y_UP" : clean(up_, 12)});
    orient(model, up);
    return model;
}
}

Result<Model> loadCollada(const Document& doc) try {
    auto data = readAll(doc, kMaxText);
    if (!data) return std::unexpected(data.error());
    return Collada().load(chars(*data));
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported Collada file", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Format size limit exceeded", E_OUTOFMEMORY);
}
}
#endif
