#include "m3d_xml.h"
#include "tools.h"
#include <cmath>
#include <map>

// AMF (Additive Manufacturing File Format): XML, optionally stored as a ZIP whose first entry is the .amf document.
#if ENABLE_EXTRA_3D
namespace eve::m3d {
namespace {
struct Volume {
    std::vector<UINT> triangles;
    std::string material;
};
struct Object {
    std::string id;
    std::vector<Point> points;
    std::vector<Volume> volumes;
};
struct Instance {
    std::string object;
    Mat m;
};

UINT pack(const float (&c)[3]) {
    if (c[0] > 0.97f && c[1] > 0.97f && c[2] > 0.97f) return Mesh::clay;
    UINT rgb = 0;
    for (const float v : c) rgb = (rgb << 8) | static_cast<UINT>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
    return rgb;
}
constexpr float kRadians = 3.14159265358979f / 180.0f;

class Amf {
public:
    Result<Model> load(std::string_view text);

private:
    std::vector<Object> objects_;
    std::map<std::string, UINT, std::less<>> materials_;
    std::vector<Instance> instances_;
    bool constellation_ = false;
    std::wstring title_, author_, generator_;

    void object(XmlPull& x);
    void mesh(XmlPull& x, Object& o);
    static void vertices(XmlPull& x, Object& o);
    static void volume(XmlPull& x, Object& o);
    void material(XmlPull& x);
    void constellation(XmlPull& x);
    void metadata(XmlPull& x);
};

void Amf::vertices(XmlPull& x, Object& o) {
    const size_t own = x.depth;
    while (x.child(own)) {
        if (x.name != "vertex") { x.skip(); continue; }
        Point p{};
        const size_t vertex = x.depth;
        while (x.child(vertex)) {
            if (x.name != "coordinates") { x.skip(); continue; }
            const size_t coordinates = x.depth;
            while (x.child(coordinates)) {
                const char axis = x.name.size() == 1 ? x.name[0] : 0;
                const float v = xmlNumber(x.content());
                if (axis == 'x') p.x = v;
                else if (axis == 'y') p.y = v;
                else if (axis == 'z') p.z = v;
            }
        }
        o.points.push_back(p);
    }
}

void Amf::volume(XmlPull& x, Object& o) {
    Volume v;
    v.material = XmlPull::decode(x.attr("materialid"));
    const size_t own = x.depth;
    while (x.child(own)) {
        if (x.name != "triangle") { x.skip(); continue; }
        UINT index[3]{};
        const size_t triangle = x.depth;
        while (x.child(triangle)) {
            const auto key = x.name;
            const UINT value = xmlIndex(x.content());
            if (key == "v1") index[0] = value;
            else if (key == "v2") index[1] = value;
            else if (key == "v3") index[2] = value;
        }
        v.triangles.insert(v.triangles.end(), {index[0], index[1], index[2]});
    }
    o.volumes.push_back(std::move(v));
}

void Amf::mesh(XmlPull& x, Object& o) {
    const size_t own = x.depth;
    while (x.child(own)) {
        if (x.name == "vertices") vertices(x, o);
        else if (x.name == "volume") volume(x, o);
        else x.skip();
    }
}

void Amf::object(XmlPull& x) {
    Object o;
    o.id = XmlPull::decode(x.attr("id"));
    const size_t own = x.depth;
    while (x.child(own)) {
        if (x.name == "mesh") mesh(x, o);
        else x.skip();
    }
    objects_.push_back(std::move(o));
}

void Amf::material(XmlPull& x) {
    const std::string id = XmlPull::decode(x.attr("id"));
    float c[3] = {1, 1, 1};
    const size_t own = x.depth;
    while (x.child(own)) {
        if (x.name != "color") { x.skip(); continue; }
        const size_t color = x.depth;
        while (x.child(color)) {
            const char channel = x.name.size() == 1 ? x.name[0] : 0;
            const float v = xmlNumber(x.content());
            if (channel == 'r') c[0] = v;
            else if (channel == 'g') c[1] = v;
            else if (channel == 'b') c[2] = v;
        }
    }
    materials_[id] = pack(c);
}

void Amf::constellation(XmlPull& x) {
    if (constellation_) { x.skip(); return; }      // the first constellation is the default arrangement
    constellation_ = true;
    const size_t own = x.depth;
    while (x.child(own)) {
        if (x.name != "instance") { x.skip(); continue; }
        Instance inst;
        inst.object = XmlPull::decode(x.attr("objectid"));
        float d[3]{}, r[3]{};
        const size_t instance = x.depth;
        while (x.child(instance)) {
            const auto key = x.name;
            const float v = xmlNumber(x.content());
            if (key == "deltax") d[0] = v;
            else if (key == "deltay") d[1] = v;
            else if (key == "deltaz") d[2] = v;
            else if (key == "rx") r[0] = v;
            else if (key == "ry") r[1] = v;
            else if (key == "rz") r[2] = v;
        }
        inst.m = translation(d[0], d[1], d[2]) * rotation(0, 0, 1, r[2] * kRadians) * rotation(0, 1, 0, r[1] * kRadians) *
                 rotation(1, 0, 0, r[0] * kRadians);
        if (instances_.size() < kMaxVisits) instances_.push_back(std::move(inst));
    }
}

void Amf::metadata(XmlPull& x) {
    const std::string type = XmlPull::decode(x.attr("type"));
    const auto value = clean(XmlPull::decode(x.content()));
    if (type == "name" && title_.empty()) title_ = value;
    else if (type == "author" && author_.empty()) author_ = value;
    else if (type == "cad" && generator_.empty()) generator_ = value;
}

Result<Model> Amf::load(std::string_view text) {
    XmlPull x(text);
    auto kind = x.next();
    while (kind == XmlPull::Kind::text) kind = x.next();
    if (kind != XmlPull::Kind::start || x.name != "amf") return fail("Invalid or unsupported AMF file");
    const std::string unit = XmlPull::decode(x.attr("unit"));
    const size_t own = x.depth;
    while (x.child(own)) {
        if (x.name == "object") object(x);
        else if (x.name == "material") material(x);
        else if (x.name == "constellation") constellation(x);
        else if (x.name == "metadata") metadata(x);
        else x.skip();
    }

    Model model;
    Sink sink(model);
    const auto draw = [&](const Object& o, const Mat& m) {
        bool first = true;
        for (const Volume& v : o.volumes) {
            const auto found = materials_.find(v.material);
            sink.add(o.points, v.triangles, m, found == materials_.end() ? Mesh::clay : found->second, first);
            first = false;
        }
    };
    bool drawn = false;
    for (const Instance& inst : instances_)
        for (const Object& o : objects_)
            if (o.id == inst.object) { draw(o, inst.m); drawn = true; break; }
    if (!drawn)
        for (const Object& o : objects_) draw(o, Mat{});
    sink.finish();
    if (model.truncated) model.notes.push_back(L"Some geometry is too large or unsupported and is not drawn");
    if (model.mesh.faces.empty()) return fail("No triangles in model");

    model.title = title_;
    if (!title_.empty()) model.details.push_back({L"Title", title_});
    if (!author_.empty()) model.details.push_back({L"Author", author_});
    if (!generator_.empty()) model.details.push_back({L"Generator", generator_});
    model.details.push_back({L"Units", clean(unit.empty() ? "millimeter" : unit, 40)});
    orient(model, Up::z);
    return model;
}
}

Result<Model> loadAmf(const Document& doc) try {
    Buffer data;
    if (doc.data.size() >= 4 && chars(doc.data).starts_with("PK\x03\x04")) {
        auto zip = ZipArchive::open(doc.stream);
        if (!zip) return std::unexpected(zip.error());
        const ZipArchive::Entry* found = nullptr;
        for (const auto& e : zip->entries()) {
            if (e.directory) continue;
            const bool amf = e.name.size() > 4 && _stricmp(e.name.c_str() + e.name.size() - 4, ".amf") == 0;
            if (amf) { found = &e; break; }
            if (!found) found = &e;
        }
        if (!found) return fail("Invalid or unsupported AMF file");
        auto extracted = zip->extract(*found, kMaxText);
        if (!extracted) return std::unexpected(extracted.error());
        data = std::move(*extracted);
    } else {
        auto all = readAll(doc, kMaxText);
        if (!all) return std::unexpected(all.error());
        data = std::move(*all);
    }
    return Amf().load(chars(data));
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported AMF file", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Format size limit exceeded", E_OUTOFMEMORY);
}
}
#endif
