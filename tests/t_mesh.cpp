#include "harness.h"
#include "groups.h"
#include "mesh.h"
#include <bit>
#include <chrono>
#include <cmath>
#include <cwchar>
#include <limits>

#undef near     // the Windows headers define it as an empty macro
// The extra 3D loaders (glTF/GLB/VRM, AMF, Collada, VRML, X3D) through the public handlers. Every model is built in
// memory from a few solids (box, tetrahedron, pyramid, torus) and written in each format; the renderer itself is
// covered by t_mesh_render.cpp.
namespace {
using namespace tests;
using namespace eve;

// ---- Solids ---------------------------------------------------------------------------------------------------
struct V3 {
    float x, y, z;
};
struct Solid {
    std::vector<V3> p;
    std::vector<std::vector<uint32_t>> f;       // polygons, counter-clockwise seen from outside
};
using Box6 = std::array<float, 6>;              // lo.xyz, hi.xyz
using Tri = std::array<uint32_t, 3>;

std::vector<Tri> trianglesOf(const Solid& s) {
    std::vector<Tri> out;
    for (const auto& poly : s.f)
        for (size_t k = 2; k < poly.size(); ++k) out.push_back({poly[0], poly[k - 1], poly[k]});
    return out;
}
std::vector<uint32_t> flat(const std::vector<Tri>& list) {
    std::vector<uint32_t> out;
    for (const auto& t : list) out.insert(out.end(), t.begin(), t.end());
    return out;
}
Box6 boundsOf(const std::vector<V3>& points) {
    Box6 b{1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f};
    for (const auto& v : points) {
        b[0] = std::min(b[0], v.x);
        b[1] = std::min(b[1], v.y);
        b[2] = std::min(b[2], v.z);
        b[3] = std::max(b[3], v.x);
        b[4] = std::max(b[4], v.y);
        b[5] = std::max(b[5], v.z);
    }
    return b;
}
Box6 boundsOf(const Solid& s) { return boundsOf(s.p); }

// Z-up shapes: the natural frame of AMF and of Collada with Z_UP.
Solid boxSolid(float w, float d, float h) {     // spans (0,0,0) .. (w,d,h)
    Solid s;
    for (int i = 0; i < 8; ++i) s.p.push_back({(i & 1) ? w : 0.f, (i & 2) ? d : 0.f, (i & 4) ? h : 0.f});
    s.f = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
    return s;
}
Solid tetraSolid() {
    return {{{0, 0, 0}, {2, 0, 0}, {0, 2, 0}, {0, 0, 2}}, {{0, 2, 1}, {0, 3, 2}, {0, 1, 3}, {1, 2, 3}}};
}
Solid pyramidSolid() {                          // square base on z = 0, apex at z = 2
    return {{{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}, {0, 0, 2}},
            {{0, 3, 2, 1}, {0, 1, 4}, {1, 2, 4}, {2, 3, 4}, {3, 0, 4}}};
}
Solid torusSolid(int n = 24, int m = 12) {      // ring around the z axis: a smooth surface with many shades
    Solid s;
    const float major = 2.f, minor = 0.7f, tau = 6.2831853f;
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < m; ++j) {
            const float u = tau * static_cast<float>(i) / static_cast<float>(n);
            const float v = tau * static_cast<float>(j) / static_cast<float>(m);
            const float ring = major + minor * std::cos(v);
            s.p.push_back({ring * std::cos(u), ring * std::sin(u), minor * std::sin(v)});
        }
    const auto at = [&](int i, int j) { return static_cast<uint32_t>((i % n) * m + j % m); };
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < m; ++j) s.f.push_back({at(i, j), at(i + 1, j), at(i + 1, j + 1), at(i, j + 1)});
    return s;
}
// Proper rotations between the axis conventions (x, y, z are the Z-up coordinates).
Solid yUp(Solid s) {                            // height on y: (x, y, z) -> (x, z, -y)
    for (auto& v : s.p) v = {v.x, v.z, -v.y};
    return s;
}
Solid xUp(Solid s) {                            // height on x: (x, y, z) -> (z, x, y)
    for (auto& v : s.p) v = {v.z, v.x, v.y};
    return s;
}
Solid upsideDown(Solid s) {                     // half turn around the x axis
    for (auto& v : s.p) v = {v.x, -v.y, -v.z};
    return s;
}
Solid moved(Solid s, float dx, float dy, float dz) {
    for (auto& v : s.p) v = {v.x + dx, v.y + dy, v.z + dz};
    return s;
}
Solid soupOf(const Solid& s) {                  // three private vertices per triangle
    Solid out;
    for (const auto& t : trianglesOf(s)) {
        const auto base = static_cast<uint32_t>(out.p.size());
        for (const auto i : t) out.p.push_back(s.p[i]);
        out.f.push_back({base, base + 1, base + 2});
    }
    return out;
}

// ---- Text and binary helpers ----------------------------------------------------------------------------------
std::string num(float v) { return std::format("{}", v); }

// Replaces every `key` of a template by its value; templates are raw strings with @NAME@ placeholders.
std::string fill(std::string text, std::initializer_list<std::pair<std::string_view, std::string>> values) {
    for (const auto& [key, value] : values)
        for (size_t at = text.find(key); at != std::string::npos; at = text.find(key, at + value.size()))
            text.replace(at, key.size(), value);
    return text;
}
std::string pointsText(const Solid& s, std::string_view sep = " ") {         // "x y z<sep>x y z<sep>..."
    std::string out;
    for (const auto& v : s.p) out += num(v.x) + ' ' + num(v.y) + ' ' + num(v.z) + std::string(sep);
    return out;
}
std::string polygonsText(const Solid& s, std::string_view sep = " ") {       // "0 1 2 -1 ..." with `sep` between numbers
    std::string out;
    for (const auto& poly : s.f) {
        for (const auto i : poly) out += std::to_string(i) + std::string(sep);
        out += "-1" + std::string(sep);
    }
    return out;
}
std::string base64Text(const Buffer& b) {
    static constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < b.size(); i += 3) {
        const uint32_t n = std::to_integer<uint32_t>(b[i]) << 16 | (i + 1 < b.size() ? std::to_integer<uint32_t>(b[i + 1]) << 8 : 0) |
                           (i + 2 < b.size() ? std::to_integer<uint32_t>(b[i + 2]) : 0);
        out += alphabet[n >> 18 & 63];
        out += alphabet[n >> 12 & 63];
        out += i + 1 < b.size() ? alphabet[n >> 6 & 63] : '=';
        out += i + 2 < b.size() ? alphabet[n & 63] : '=';
    }
    return out;
}
Buffer bytesOf(std::string_view s) { return buffer(s); }

// ---- Reading back what a handler reports -----------------------------------------------------------------------
Properties info(const std::string& ext, Bytes data) {
    auto doc = openEnglish(ext, data);
    return take(doc.handler->read_properties(doc));
}
std::wstring detail(const Properties& p, std::wstring_view label) {
    for (const auto& [key, value] : p.details)
        if (key == label) return value;
    return {};
}
// The shared labels (Title, Author, Generator, License) are translated by other modules' tables: ask the real one.
std::wstring frenchLabel(std::wstring_view english) { return std::wstring(take(Language::parse("fr")).text(english)); }
bool hasDetail(const Properties& p, std::wstring_view label) {
    return std::ranges::any_of(p.details, [&](const auto& d) { return d.first == label; });
}
// The "(x, y, z) - (x, y, z)" box of the comment, in the units of the file.
Box6 boxOf(const Properties& p) {
    Box6 b{};
    const wchar_t* at = std::wcschr(p.comment.c_str(), L'(');
    CHECK(at);
    size_t n = 0;
    while (*at && n < 6) {
        wchar_t* end{};
        const double v = std::wcstod(at, &end);
        if (end == at) {
            ++at;
            continue;
        }
        b[n++] = static_cast<float>(v);
        at = end;
    }
    CHECK(n == 6);
    return b;
}
bool near(const Box6& a, const Box6& b, float eps = 1e-3f) {
    for (size_t i = 0; i < 6; ++i)
        if (!(std::fabs(a[i] - b[i]) <= eps)) return false;
    return true;
}
// Opens the file and expects the content sniffer to refuse it.
bool refused(const std::string& ext, Bytes data) {
    auto stream = IByteStream::fromMemory(data);
    return stream && !HandlerRegistry{}.open(ext, *stream);
}
bool fails(const std::string& ext, Bytes data) {     // accepted by the sniffer, refused by the loader
    auto doc = open(ext, data);
    return !doc.handler->read_properties(doc) && !doc.handler->render_thumbnail(doc, 64) && !doc.handler->render_preview(doc, 96);
}

// ---- Looking at a render ----------------------------------------------------------------------------------------
Bitmap render(const std::string& ext, Bytes data, UINT side = 160, bool preview = true) {
    auto doc = open(ext, data);
    return take(preview ? doc.handler->render_preview(doc, side) : doc.handler->render_thumbnail(doc, side));
}
struct Shape {
    UINT left = ~0u, top = ~0u, right = 0, bottom = 0;
    double sumX = 0, sumY = 0;
    size_t area = 0;
    [[nodiscard]] double width() const { return right >= left ? right - left + 1.0 : 0; }
    [[nodiscard]] double height() const { return bottom >= top ? bottom - top + 1.0 : 0; }
    // Where the mass sits between the top (0) and the bottom (1) of the silhouette.
    [[nodiscard]] double heaviness() const { return bottom > top ? (sumY / static_cast<double>(area) - top) / (bottom - top) : 0.5; }
};
template<class Pick> Shape shapeOf(const Bitmap& image, Pick&& pick) {
    Shape s;
    for (UINT y = 0; y < image.height; ++y)
        for (UINT x = 0; x < image.width; ++x) {
            if (!pick(pixel(image, x, y))) continue;
            s.left = std::min(s.left, x);
            s.right = std::max(s.right, x);
            s.top = std::min(s.top, y);
            s.bottom = std::max(s.bottom, y);
            s.sumX += x;
            s.sumY += y;
            ++s.area;
        }
    return s;
}
Shape solidShape(const Bitmap& image) {         // pixels of the model itself: the backdrop and the shadow are translucent
    return shapeOf(image, [](const std::array<BYTE, 4>& p) { return p[3] >= 250; });
}
bool reddish(const std::array<BYTE, 4>& p) { return p[3] >= 250 && p[2] > p[1] + 40 && p[2] > p[0] + 40; }
bool greenish(const std::array<BYTE, 4>& p) { return p[3] >= 250 && p[1] > p[2] + 40 && p[1] > p[0] + 40; }
bool blueish(const std::array<BYTE, 4>& p) { return p[3] >= 250 && p[0] > p[2] + 40 && p[0] > p[1] + 40; }

// ---- glTF writer ------------------------------------------------------------------------------------------------
struct Built {
    std::string json;
    Buffer bin;
};
struct GltfSpec {
    int index = 5123;                           // componentType of the indices; 0 = a triangle soup without indices
    size_t stride = 0;                          // byteStride of the positions; 0 = tightly packed
    int mode = 4;
    std::string nodes = R"([{"mesh":0}])";
    std::string scenes = R"("scene":0,"scenes":[{"nodes":[0]}],)";
    std::string primitive;                      // more members of the primitive, each starting with a comma
    std::string more;                           // more primitives of the mesh, each starting with a comma
    std::string accessor;                       // more members of the POSITION accessor, each starting with a comma
    std::string view;                           // more members of the POSITION buffer view, each starting with a comma
    std::string top;                            // more top-level members, each starting with a comma
    std::string uri;                            // "" = the BIN chunk, "data" = a base64 data URI, anything else literally
    bool box = true;                            // write min/max on the POSITION accessor
    std::vector<float> matrices;                // MAT4s, column-major, kept after the indices: accessor 2 (indexed meshes)
};

Built gltfOf(const std::vector<V3>& points, const std::vector<uint32_t>& indices, const GltfSpec& spec = {}) {
    Built out;
    const size_t stride = spec.stride ? spec.stride : 12;
    for (const auto& v : points) {
        const size_t at = out.bin.size();
        out.bin.resize(at + stride);
        put(out.bin, at, std::bit_cast<uint32_t>(v.x));
        put(out.bin, at + 4, std::bit_cast<uint32_t>(v.y));
        put(out.bin, at + 8, std::bit_cast<uint32_t>(v.z));
    }
    const size_t positionBytes = out.bin.size();
    out.bin.resize((positionBytes + 3) & ~size_t{3});
    const size_t indexAt = out.bin.size();
    const size_t width = spec.index == 5121 ? 1 : spec.index == 5123 ? 2 : 4;
    for (const auto i : indices) {
        const size_t at = out.bin.size();
        out.bin.resize(at + width);
        put(out.bin, at, i, width);
    }
    const size_t indexBytes = out.bin.size() - indexAt;
    out.bin.resize((out.bin.size() + 3) & ~size_t{3});
    const size_t matrixAt = out.bin.size();
    for (const float f : spec.matrices) {
        const size_t at = out.bin.size();
        out.bin.resize(at + 4);
        put(out.bin, at, std::bit_cast<uint32_t>(f));
    }
    const auto b = boundsOf(points);
    const bool indexed = !indices.empty();
    std::string uri;
    if (spec.uri == "data") uri = R"(,"uri":"data:application/octet-stream;base64,)" + base64Text(out.bin) + "\"";
    else if (!spec.uri.empty()) uri = ",\"uri\":\"" + spec.uri + "\"";
    out.json = fill(R"json({"asset":{"version":"2.0","generator":"eve-tests"},@SCENES@"nodes":@NODES@,
"meshes":[{"primitives":[{"attributes":{"POSITION":0}@INDICES@,"mode":@MODE@@PRIMITIVE@}@MORE@]}],
"accessors":[{"bufferView":0,"componentType":5126,"count":@N@,"type":"VEC3"@BOX@@ACCESSOR@}@INDEX_ACCESSOR@@MATRIX_ACCESSOR@],
"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":@POSITION_BYTES@@STRIDE@@VIEW@}@INDEX_VIEW@@MATRIX_VIEW@],
"buffers":[{"byteLength":@BYTES@@URI@}]@TOP@})json",
        {{"@SCENES@", spec.scenes}, {"@NODES@", spec.nodes}, {"@INDICES@", indexed ? ",\"indices\":1" : ""},
         {"@MODE@", std::to_string(spec.mode)}, {"@PRIMITIVE@", spec.primitive}, {"@MORE@", spec.more},
         {"@N@", std::to_string(points.size())},
         {"@BOX@", spec.box ? std::format(R"(,"min":[{},{},{}],"max":[{},{},{}])", num(b[0]), num(b[1]), num(b[2]), num(b[3]), num(b[4]), num(b[5])) : ""},
         {"@ACCESSOR@", spec.accessor},
         {"@INDEX_ACCESSOR@", indexed ? std::format(R"(,{{"bufferView":1,"componentType":{},"count":{},"type":"SCALAR"}})", spec.index, indices.size()) : ""},
         {"@MATRIX_ACCESSOR@", spec.matrices.empty() ? "" : std::format(R"(,{{"bufferView":{},"componentType":5126,"count":{},"type":"MAT4"}})", indexed ? 2 : 1, spec.matrices.size() / 16)},
         {"@POSITION_BYTES@", std::to_string(positionBytes)},
         {"@STRIDE@", spec.stride ? ",\"byteStride\":" + std::to_string(spec.stride) : ""}, {"@VIEW@", spec.view},
         {"@INDEX_VIEW@", indexed ? std::format(R"(,{{"buffer":0,"byteOffset":{},"byteLength":{}}})", indexAt, indexBytes) : ""},
         {"@MATRIX_VIEW@", spec.matrices.empty() ? "" : std::format(R"(,{{"buffer":0,"byteOffset":{},"byteLength":{}}})", matrixAt, 4 * spec.matrices.size())},
         {"@BYTES@", std::to_string(out.bin.size())}, {"@URI@", uri}, {"@TOP@", spec.top}});
    return out;
}
Built gltfOf(const Solid& solid, GltfSpec spec = {}) {
    if (!spec.index) {
        const auto soup = soupOf(solid);
        return gltfOf(soup.p, {}, spec);
    }
    return gltfOf(solid.p, flat(trianglesOf(solid)), spec);
}
Buffer glbFile(std::string json, const Buffer& bin) {
    while (json.size() % 4) json += ' ';
    const size_t padded = (bin.size() + 3) & ~size_t{3};
    Buffer out(20 + json.size() + (bin.empty() ? 0 : 8 + padded));
    std::memcpy(out.data(), "glTF", 4);
    put(out, 4, 2);
    put(out, 8, out.size());
    put(out, 12, json.size());
    std::memcpy(out.data() + 16, "JSON", 4);
    std::memcpy(out.data() + 20, json.data(), json.size());
    if (!bin.empty()) {
        const size_t at = 20 + json.size();
        put(out, at, padded);
        std::memcpy(out.data() + at + 4, "BIN\0", 4);
        std::memcpy(out.data() + at + 8, bin.data(), bin.size());
    }
    return out;
}
Buffer glbOf(const Solid& solid, const GltfSpec& spec = {}) {
    const auto built = gltfOf(solid, spec);
    return glbFile(built.json, built.bin);
}
Buffer glbOf(const Built& built) { return glbFile(built.json, built.bin); }
Buffer gltfText(const Solid& solid, GltfSpec spec = {}) {      // .gltf with the buffer embedded as a data URI
    spec.uri = "data";
    return bytesOf(gltfOf(solid, spec).json);
}
// One mesh per part, each with its own flat colour and node.
struct Part {
    Solid solid;
    std::array<float, 3> rgb;
};
Buffer coloredGlb(const std::vector<Part>& parts, std::string_view top = {}) {
    Buffer bin;
    std::string meshes, accessors, views, materials, nodes;
    for (size_t k = 0; k < parts.size(); ++k) {
        const auto& s = parts[k].solid;
        const size_t positionAt = bin.size();
        for (const auto& v : s.p) {
            const size_t at = bin.size();
            bin.resize(at + 12);
            put(bin, at, std::bit_cast<uint32_t>(v.x));
            put(bin, at + 4, std::bit_cast<uint32_t>(v.y));
            put(bin, at + 8, std::bit_cast<uint32_t>(v.z));
        }
        const size_t indexAt = bin.size();
        const auto list = flat(trianglesOf(s));
        for (const auto i : list) {
            const size_t at = bin.size();
            bin.resize(at + 4);
            put(bin, at, i);
        }
        const auto b = boundsOf(s);
        const std::string sep = k ? "," : "";
        views += std::format(R"({}{{"buffer":0,"byteOffset":{},"byteLength":{}}},{{"buffer":0,"byteOffset":{},"byteLength":{}}})", sep,
                             positionAt, s.p.size() * 12, indexAt, list.size() * 4);
        accessors += std::format(R"({}{{"bufferView":{},"componentType":5126,"count":{},"type":"VEC3","min":[{},{},{}],"max":[{},{},{}]}},)"
                                 R"({{"bufferView":{},"componentType":5125,"count":{},"type":"SCALAR"}})",
                                 sep, 2 * k, s.p.size(), num(b[0]), num(b[1]), num(b[2]), num(b[3]), num(b[4]), num(b[5]), 2 * k + 1, list.size());
        meshes += std::format(R"({}{{"primitives":[{{"attributes":{{"POSITION":{}}},"indices":{},"material":{}}}]}})", sep, 2 * k, 2 * k + 1, k);
        materials += std::format(R"({}{{"pbrMetallicRoughness":{{"baseColorFactor":[{},{},{},1]}}}})", sep, num(parts[k].rgb[0]),
                                 num(parts[k].rgb[1]), num(parts[k].rgb[2]));
        nodes += std::format(R"({}{{"mesh":{}}})", sep, k);
    }
    std::string roots;
    for (size_t k = 0; k < parts.size(); ++k) roots += (k ? "," : "") + std::to_string(k);
    const auto json = std::format(R"({{"asset":{{"version":"2.0"}},"scene":0,"scenes":[{{"nodes":[{}]}}],"nodes":[{}],"meshes":[{}],)"
                                  R"("materials":[{}],"accessors":[{}],"bufferViews":[{}],"buffers":[{{"byteLength":{}}}]{}}})",
                                  roots, nodes, meshes, materials, accessors, views, bin.size(), top);
    return glbFile(json, bin);
}

// ---- AMF, Collada, VRML and X3D writers ----------------------------------------------------------------------------
std::string amfObject(int id, const Solid& s, std::string_view volume = {}) {
    std::string out = std::format(R"(<object id="{}"><mesh><vertices>)", id);
    for (const auto& v : s.p)
        out += std::format("<vertex><coordinates><x>{}</x><y>{}</y><z>{}</z></coordinates></vertex>", num(v.x), num(v.y), num(v.z));
    out += std::format("</vertices><volume{}>", volume);
    for (const auto& t : trianglesOf(s))
        out += std::format("<triangle><v1>{}</v1><v2>{}</v2><v3>{}</v3></triangle>", t[0], t[1], t[2]);
    return out + "</volume></mesh></object>";
}
std::string amfText(std::string_view body, std::string_view unit = "millimeter") {
    return std::format(R"(<?xml version="1.0" encoding="UTF-8"?><amf unit="{}" version="1.1">{}</amf>)", unit, body);
}
std::string amfOf(const Solid& s) { return amfText(amfObject(0, s)); }

constexpr std::string_view kDaeNode = R"(<node id="n0"><instance_geometry url="#g0"/></node>)";
std::string daeIndices(const std::vector<uint32_t>& list, bool normals) {     // a NORMAL input at offset 1 doubles the stride
    std::string out;
    for (const auto i : list) out += normals ? std::format("{} 0 ", i) : std::format("{} ", i);
    return out;
}
std::string daeMesh(std::string_view id, const std::vector<V3>& points, std::string_view primitive, bool normals = false) {
    std::string values;
    for (const auto& v : points) values += num(v.x) + ' ' + num(v.y) + ' ' + num(v.z) + ' ';
    std::string out = std::format(
        R"(<geometry id="{0}" name="{0}"><mesh><source id="{0}-p"><float_array id="{0}-pa" count="{1}">{2}</float_array>)"
        R"(<technique_common><accessor source="#{0}-pa" count="{3}" stride="3"><param name="X" type="float"/>)"
        R"(<param name="Y" type="float"/><param name="Z" type="float"/></accessor></technique_common></source>)",
        id, points.size() * 3, values, points.size());
    if (normals)
        out += std::format(R"(<source id="{0}-n"><float_array id="{0}-na" count="3">0 0 1</float_array><technique_common>)"
                           R"(<accessor source="#{0}-na" count="1" stride="3"><param name="X" type="float"/>)"
                           R"(<param name="Y" type="float"/><param name="Z" type="float"/></accessor></technique_common></source>)", id);
    return out + std::format(R"(<vertices id="{0}-v"><input semantic="POSITION" source="#{0}-p"/></vertices>{1}</mesh></geometry>)", id, primitive);
}
// `kind` is triangles, polylist or polygons; the primitive is filled from the polygons of the solid.
std::string daeGeometry(std::string_view id, const Solid& s, std::string_view kind = "triangles", bool normals = false) {
    auto inputs = std::format(R"(<input semantic="VERTEX" source="#{}-v" offset="0"/>)", id);
    if (normals) inputs += std::format(R"(<input semantic="NORMAL" source="#{}-n" offset="1"/>)", id);
    std::string primitive;
    if (kind == "triangles") {
        const auto list = flat(trianglesOf(s));
        primitive = std::format("<triangles count=\"{}\">{}<p>{}</p></triangles>", list.size() / 3, inputs, daeIndices(list, normals));
    } else if (kind == "polylist") {
        std::string counts, body;
        for (const auto& poly : s.f) {
            counts += std::to_string(poly.size()) + ' ';
            body += daeIndices(poly, normals);
        }
        primitive = std::format("<polylist count=\"{}\">{}<vcount>{}</vcount><p>{}</p></polylist>", s.f.size(), inputs, counts, body);
    } else {
        std::string body;
        for (const auto& poly : s.f) body += "<p>" + daeIndices(poly, normals) + "</p>";
        primitive = std::format("<polygons count=\"{}\">{}{}</polygons>", s.f.size(), inputs, body);
    }
    return daeMesh(id, s.p, primitive, normals);
}
std::string daeText(std::string_view geometries, std::string_view scene = kDaeNode, std::string_view up = "Z_UP",
                    std::string_view unit = R"(<unit name="meter" meter="1"/>)", std::string_view libraries = {}) {
    return std::format(R"(<?xml version="1.0" encoding="utf-8"?>
<COLLADA xmlns="http://www.collada.org/2005/11/COLLADASchema" version="1.4.1">
<asset><contributor><author>Tester</author><authoring_tool>eve-tests</authoring_tool></contributor>{}<up_axis>{}</up_axis></asset>
{}<library_geometries>{}</library_geometries>
<library_visual_scenes><visual_scene id="Scene">{}</visual_scene></library_visual_scenes>
<scene><instance_visual_scene url="#Scene"/></scene></COLLADA>)", unit, up, libraries, geometries, scene);
}
std::string daeOf(const Solid& s, std::string_view up = "Z_UP", std::string_view kind = "triangles", bool normals = false) {
    return daeText(daeGeometry("g0", s, kind, normals), kDaeNode, up);
}

std::string vrmlShape(const Solid& s, std::string_view appearance = {}, std::string_view options = {}) {
    return std::format("Shape {{ {} geometry IndexedFaceSet {{ {} coord Coordinate {{ point [ {} ] }} coordIndex [ {} ] }} }}\n",
                       appearance, options, pointsText(s, ", "), polygonsText(s, ", "));
}
std::string vrmlOf(const Solid& s) { return "#VRML V2.0 utf8\n# test model\n" + vrmlShape(s); }
std::string x3dShape(const Solid& s, std::string_view appearance = {}) {
    return std::format(R"(<Shape>{}<IndexedFaceSet coordIndex="{}"><Coordinate point="{}"/></IndexedFaceSet></Shape>)", appearance,
                       polygonsText(s), pointsText(s, ", "));
}
std::string x3dText(std::string_view scene, std::string_view head = {}) {
    return std::format(R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE X3D PUBLIC "ISO//Web3D//DTD X3D 3.3//EN" "http://www.web3d.org/specifications/x3d-3.3.dtd">
<X3D profile="Interchange" version="3.3" xmlns:xsd="http://www.w3.org/2001/XMLSchema-instance"><head>{}</head><Scene>{}</Scene></X3D>)",
                       head, scene);
}
std::string x3dOf(const Solid& s) { return x3dText(x3dShape(s)); }
std::string classicX3dOf(const Solid& s) {
    return "#X3D V3.0 utf8\nPROFILE Interchange\nCOMPONENT Geometry3D:2\nMETA \"title\" \"Classic\"\n" + vrmlShape(s);
}

// ---- Shapes used by the matrix tests --------------------------------------------------------------------------------
Solid joined(std::initializer_list<Solid> parts) {
    Solid out;
    for (const auto& part : parts) {
        const auto base = static_cast<uint32_t>(out.p.size());
        out.p.insert(out.p.end(), part.p.begin(), part.p.end());
        for (auto poly : part.f) {
            for (auto& i : poly) i += base;
            out.f.push_back(std::move(poly));
        }
    }
    return out;
}
// Three arms of different lengths (3, 2 and 5) meeting at a corner: no mirror or axis swap leaves it unchanged.
Solid tripodSolid() {
    return joined({boxSolid(3, 1, 1), moved(boxSolid(1, 1, 1), 0, 1, 0), moved(boxSolid(1, 1, 4), 0, 0, 1)});
}
// The solid in the axes of a Y-up file (glTF, VRML, X3D, Collada Y_UP) whose render shows it exactly as the Z-up solid.
Solid facing(Solid s) {
    for (auto& v : s.p) v = {-v.x, v.z, v.y};
    return s;
}
Solid sameAxes(Solid s) { return s; }
// A GLB whose mesh is modelled Z-up and stood up by the armature above its only joint, as Z-up exporters write rigs.
Buffer skinnedGlb(const Solid& s) {
    auto zUp = s;
    for (auto& v : zUp.p) v = {v.x, -v.z, v.y};
    return glbOf(gltfOf(zUp, {.nodes = R"([{"mesh":0,"skin":0},{"children":[2],"matrix":[1,0,0,0, 0,0,-1,0, 0,1,0,0, 0,0,0,1]},{}])",
                              .scenes = R"("scene":0,"scenes":[{"nodes":[0,1]}],)",
                              .top = R"(,"skins":[{"joints":[2],"inverseBindMatrices":2}])",
                              .matrices = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}}));
}

// Every way a model can be written; `frame` turns a Z-up solid into the axes of that file.
struct Variant {
    std::string name, ext;
    Solid (*frame)(Solid);
    Buffer (*make)(const Solid&);
    bool soup = false;                          // vertices are not shared between triangles
};
const std::vector<Variant>& variants() {
    static const std::vector<Variant> list = {
        {"glb u16", ".glb", facing, [](const Solid& s) { return glbOf(s); }},
        {"glb u32", ".glb", facing, [](const Solid& s) { return glbOf(s, {.index = 5125}); }},
        {"glb u8", ".glb", facing, [](const Solid& s) { return glbOf(s, {.index = 5121}); }},
        {"glb strided", ".glb", facing, [](const Solid& s) { return glbOf(s, {.stride = 20}); }},
        {"glb soup", ".glb", facing, [](const Solid& s) { return glbOf(s, {.index = 0}); }, true},
        {"glb skinned", ".glb", facing, skinnedGlb},
        {"vrm", ".vrm", facing, [](const Solid& s) { return glbOf(s); }},
        {"gltf data uri", ".gltf", facing, [](const Solid& s) { return gltfText(s); }},
        {"amf", ".amf", sameAxes, [](const Solid& s) { return bytesOf(amfOf(s)); }},
        {"amf zip", ".amf", sameAxes, [](const Solid& s) { return packZip({{"model.amf", amfOf(s)}}); }},
        {"dae triangles", ".dae", sameAxes, [](const Solid& s) { return bytesOf(daeOf(s)); }},
        {"dae polylist y-up", ".dae", facing, [](const Solid& s) { return bytesOf(daeOf(s, "Y_UP", "polylist")); }},
        {"dae polygons x-up", ".dae", [](Solid s) { for (auto& v : s.p) v = {v.z, v.x, v.y}; return s; },
         [](const Solid& s) { return bytesOf(daeOf(s, "X_UP", "polygons", true)); }},
        {"wrl", ".wrl", facing, [](const Solid& s) { return bytesOf(vrmlOf(s)); }},
        {"wrl gzip", ".wrl", facing, [](const Solid& s) { return gzip(vrmlOf(s)); }},
        {"x3d xml", ".x3d", facing, [](const Solid& s) { return bytesOf(x3dOf(s)); }},
        {"x3d classic", ".x3d", facing, [](const Solid& s) { return bytesOf(classicX3dOf(s)); }},
    };
    return list;
}

// Counts the bytes really requested from the stream.
struct CountingStream final : IByteStream {
    Bytes data;
    mutable uint64_t requested = 0;
    mutable size_t reads = 0;
    explicit CountingStream(Bytes d) : data(d) {}
    uint64_t size() const override { return data.size(); }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (offset > data.size()) return Buffer{};
        length = static_cast<size_t>(std::min<uint64_t>(length, data.size() - offset));
        requested += length;
        ++reads;
        return Buffer(data.begin() + static_cast<ptrdiff_t>(offset), data.begin() + static_cast<ptrdiff_t>(offset + length));
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};
}

namespace {
bool extra3D() { return HandlerRegistry{}.lookup(".glb") != nullptr; }      // the handler is an optional build feature
void require(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}
std::string replaced(std::string text, std::string_view from, std::string_view to) {
    const auto at = text.find(from);
    require(at != std::string::npos, "template text not found: " + std::string(from));
    return text.replace(at, from.size(), to);
}
Box6 bbox(const std::string& ext, Bytes data) { return boxOf(info(ext, data)); }
// The triangle count of a model, or 0 when the loader gives up (so that a failed CHECK names the case).
size_t trianglesIn(const std::string& ext, Bytes data) {
    auto doc = open(ext, data);
    const auto p = doc.handler->read_properties(doc);
    return p ? p->triangles : 0;
}
// Share of pixels that differ by more than `tolerance` in any channel.
double difference(const Bitmap& a, const Bitmap& b, int tolerance = 3) {
    if (a.width != b.width || a.height != b.height) return 1.0;
    size_t bad = 0;
    for (size_t i = 0; i < size_t(a.width) * a.height * 4; i += 4)
        for (size_t c = 0; c < 4; ++c)
            if (std::abs(static_cast<int>(a.bits[i + c]) - static_cast<int>(b.bits[i + c])) > tolerance) {
                ++bad;
                break;
            }
    return static_cast<double>(bad) / (static_cast<double>(a.width) * a.height);
}
// A GLB with a node list; `scenes` is the text of the scene members of the document.
Box6 placed(const Solid& s, std::string nodes, std::string scenes = R"("scene":0,"scenes":[{"nodes":[0]}],)") {
    return bbox(".glb", glbOf(s, {.nodes = std::move(nodes), .scenes = std::move(scenes)}));
}
// 8 corners of a unit box as integers of the given type, with a node that rescales them.
Buffer quantizedGlb(int type, bool normalized, int low, int high, std::string_view node) {
    const size_t width = type == 5120 || type == 5121 ? 1 : 2;
    const size_t stride = (3 * width + 3) & ~size_t{3};             // vec3 of 1 or 2 byte components is padded to 4 bytes
    const auto cube = boxSolid(1, 1, 1);
    const auto list = flat(trianglesOf(cube));
    Buffer bin(8 * stride);
    for (size_t i = 0; i < 8; ++i) {
        const float c[3] = {cube.p[i].x, cube.p[i].y, cube.p[i].z};
        for (size_t k = 0; k < 3; ++k)
            put(bin, i * stride + k * width, static_cast<uint64_t>(static_cast<int64_t>(c[k] > 0.5f ? high : low)), width);
    }
    const size_t indexAt = bin.size();
    bin.resize(indexAt + 2 * list.size());
    for (size_t i = 0; i < list.size(); ++i) put(bin, indexAt + 2 * i, list[i], 2);
    const auto json = fill(R"json({"asset":{"version":"2.0"},"extensionsUsed":["KHR_mesh_quantization"],"scene":0,"scenes":[{"nodes":[0]}],
"nodes":[{"mesh":0@NODE@}],"meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],
"accessors":[{"bufferView":0,"componentType":@TYPE@,"normalized":@NORMALIZED@,"count":8,"type":"VEC3","min":[@LOW@,@LOW@,@LOW@],"max":[@HIGH@,@HIGH@,@HIGH@]},
{"bufferView":1,"componentType":5123,"count":36,"type":"SCALAR"}],
"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":@POSITIONS@,"byteStride":@STRIDE@},{"buffer":0,"byteOffset":@INDEX_AT@,"byteLength":72}],
"buffers":[{"byteLength":@BYTES@}]})json",
        {{"@NODE@", std::string(node)}, {"@TYPE@", std::to_string(type)}, {"@NORMALIZED@", normalized ? "true" : "false"},
         {"@LOW@", std::to_string(low)}, {"@HIGH@", std::to_string(high)}, {"@POSITIONS@", std::to_string(8 * stride)},
         {"@STRIDE@", std::to_string(stride)}, {"@INDEX_AT@", std::to_string(indexAt)}, {"@BYTES@", std::to_string(bin.size())}});
    return glbFile(json, bin);
}
}

// ---- glTF, GLB and VRM -----------------------------------------------------------------------------------------------
EVE_TEST(mesh_gltf_solids) {
    if (!extra3D()) return;
    for (const auto& solid : {boxSolid(1, 2, 3), tetraSolid(), pyramidSolid(), torusSolid()}) {
        const auto p = info(".glb", glbOf(solid));
        CHECK(p.vertices == solid.p.size());
        CHECK(p.triangles == trianglesOf(solid).size());
        CHECK(near(boxOf(p), boundsOf(solid)));
    }
    const auto p = info(".glb", glbOf(torusSolid()));
    CHECK(p.vertices == 288 && p.triangles == 576);
    CHECK(p.comment.contains(L"vertices") && p.comment.contains(L"triangles") && p.comment.contains(L"bbox"));
}

EVE_TEST(mesh_gltf_index_types_strides_and_soups) {
    if (!extra3D()) return;
    const auto solid = torusSolid(12, 6);                        // 72 vertices and 144 triangles: fits 8-bit indices
    const Box6 box = boundsOf(solid);
    const GltfSpec specs[] = {{.index = 5121}, {.index = 5123}, {.index = 5125}, {.stride = 16}, {.index = 5125, .stride = 32}};
    for (const auto& spec : specs) {
        const auto p = info(".glb", glbOf(solid, spec));
        CHECK(p.vertices == 72 && p.triangles == 144);
        CHECK(near(boxOf(p), box));
    }
    const auto soup = info(".glb", glbOf(solid, {.index = 0}));
    CHECK(soup.vertices == 432 && soup.triangles == 144);
    CHECK(near(boxOf(soup), box));
}

EVE_TEST(mesh_gltf_quantized_and_normalized_positions) {
    if (!extra3D()) return;
    struct Case {
        int type;
        bool normalized;
        int low, high;
        const char* node;
        Box6 box;
    };
    const Case cases[] = {
        {5122, false, 0, 1000, R"(,"scale":[0.001,0.001,0.001])", {0, 0, 0, 1, 1, 1}},
        {5123, false, 0, 2000, R"(,"scale":[0.0005,0.0005,0.0005])", {0, 0, 0, 1, 1, 1}},
        {5122, true, -32767, 32767, "", {-1, -1, -1, 1, 1, 1}},
        {5121, true, 0, 255, "", {0, 0, 0, 1, 1, 1}},
        {5120, true, -127, 127, "", {-1, -1, -1, 1, 1, 1}},
    };
    for (const auto& c : cases) {
        const auto file = quantizedGlb(c.type, c.normalized, c.low, c.high, c.node);
        const auto p = info(".glb", file);
        require(p.vertices == 8 && p.triangles == 12, "component type " + std::to_string(c.type));
        require(near(boxOf(p), c.box, 2e-3f), "component type " + std::to_string(c.type) + " bounding box");
        require(detail(p, L"Extensions") == L"KHR_mesh_quantization", "extensions row");
        validate(render(".glb", file, 96), 96);
    }
}

EVE_TEST(mesh_gltf_strips_and_fans) {
    if (!extra3D()) return;
    const std::vector<V3> quad = {{0, 0, 0}, {2, 0, 0}, {0, 2, 0}, {2, 2, 0}};
    const auto strip = gltfOf(quad, {0, 1, 2, 3}, {.mode = 5});
    const auto listed = gltfOf(quad, {0, 1, 2, 2, 1, 3});
    CHECK(info(".glb", glbOf(strip)).triangles == 2);
    // A strip flips every other triangle: both halves cover the square like the explicit list does.
    const auto stripShape = solidShape(render(".glb", glbOf(strip), 128));
    const auto listShape = solidShape(render(".glb", glbOf(listed), 128));
    CHECK(stripShape.area > 1000);
    CHECK(std::abs(static_cast<double>(stripShape.area) - static_cast<double>(listShape.area)) < 0.01 * static_cast<double>(listShape.area));

    const std::vector<V3> pentagon = {{0, 0, 0}, {3, 0, 0}, {4, 2, 0}, {1.5f, 4, 0}, {-1, 2, 0}};
    const auto fan = gltfOf(pentagon, {0, 1, 2, 3, 4}, {.mode = 6});
    const auto fanList = gltfOf(pentagon, {0, 1, 2, 0, 2, 3, 0, 3, 4});
    const auto p = info(".glb", glbOf(fan));
    CHECK(p.triangles == 3 && p.vertices == 5);
    const auto fanShape = solidShape(render(".glb", glbOf(fan), 128));
    const auto fanListShape = solidShape(render(".glb", glbOf(fanList), 128));
    CHECK(fanShape.area > 1500 && fanShape.area == fanListShape.area);
}

EVE_TEST(mesh_gltf_ignores_points_and_lines) {
    if (!extra3D()) return;
    const auto cube = boxSolid(1, 1, 1);
    for (const int mode : {0, 1, 2, 3}) CHECK(fails(".glb", glbOf(cube, {.mode = mode})));
    const auto p = info(".glb", glbOf(cube, {.more = R"(,{"attributes":{"POSITION":0},"indices":1,"mode":1})"}));
    CHECK(p.vertices == 8 && p.triangles == 12);
}

EVE_TEST(mesh_gltf_node_transforms) {
    if (!extra3D()) return;
    const auto cube = boxSolid(1, 1, 1);
    const auto slab = boxSolid(1, 2, 3);
    CHECK(near(placed(cube, R"([{"mesh":0,"translation":[1,2,3]}])"), {1, 2, 3, 2, 3, 4}));
    CHECK(near(placed(cube, R"([{"mesh":0,"scale":[2,3,4]}])"), {0, 0, 0, 2, 3, 4}));
    // A quarter turn around y sends (x, y, z) to (z, y, -x).
    CHECK(near(placed(slab, R"([{"mesh":0,"rotation":[0,0.70710678,0,0.70710678]}])"), {0, 0, -1, 3, 2, 0}));
    // The matrix is column-major: the last four numbers are the translation.
    CHECK(near(placed(cube, R"([{"mesh":0,"matrix":[1,0,0,0, 0,1,0,0, 0,0,1,0, 5,6,7,1]}])"), {5, 6, 7, 6, 7, 8}));
    CHECK(near(placed(slab, R"([{"mesh":0,"matrix":[0,1,0,0, -1,0,0,0, 0,0,1,0, 0,0,0,1]}])"), {-2, 0, 0, 0, 1, 3}));
    // Children are placed by the product of their ancestors: x -> 2 * (x + 1) + 10.
    CHECK(near(placed(cube, R"([{"children":[1],"translation":[10,0,0],"scale":[2,2,2]},{"mesh":0,"translation":[1,0,0]}])"),
               {12, 0, 0, 14, 2, 2}));
    // A mirrored node keeps its triangles.
    const auto mirrored = glbOf(cube, {.nodes = R"([{"mesh":0,"scale":[-1,1,1]}])"});
    CHECK(near(bbox(".glb", mirrored), {-1, 0, 0, 0, 1, 1}) && info(".glb", mirrored).triangles == 12);
    validate(render(".glb", mirrored, 96), 96);
}

EVE_TEST(mesh_gltf_scenes_and_instances) {
    if (!extra3D()) return;
    const auto cube = boxSolid(1, 1, 1);
    const std::string nodes = R"([{"mesh":0},{"mesh":0,"translation":[5,0,0]}])";
    const auto twice = info(".glb", glbOf(cube, {.nodes = nodes, .scenes = R"("scene":0,"scenes":[{"nodes":[0,1]}],)"}));
    CHECK(twice.vertices == 16 && twice.triangles == 24);                      // one mesh, two instances
    CHECK(near(boxOf(twice), {0, 0, 0, 6, 1, 1}));
    const std::string two = R"("scene":1,"scenes":[{"nodes":[0]},{"nodes":[1]}],)";
    const auto second = info(".glb", glbOf(cube, {.nodes = nodes, .scenes = two}));
    CHECK(second.triangles == 12 && near(boxOf(second), {5, 0, 0, 6, 1, 1}));  // only the selected scene is drawn
    const auto loose = info(".glb", glbOf(cube, {.nodes = nodes, .scenes = ""}));   // no scenes: every root node
    CHECK(loose.triangles == 24);
    const auto bare = info(".glb", glbOf(cube, {.nodes = "[]", .scenes = ""}));     // no nodes: every mesh once
    CHECK(bare.triangles == 12);
}

EVE_TEST(mesh_gltf_skinned_meshes_follow_their_bind_pose) {
    if (!extra3D()) return;
    // Column-major (x, y, z) -> (x, z, -y): the turn that Z-up exporters put on their armature node.
    const std::string standUp = R"(,"matrix":[1,0,0,0, 0,0,-1,0, 0,1,0,0, 0,0,0,1])";
    const std::string away = R"(,"translation":[100,0,0])";        // the node that carries a skinned mesh does not place it
    const std::vector<float> one = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const std::string skin = R"({"joints":[2],"inverseBindMatrices":2})";
    // Node 0 carries the skinned mesh, node 1 is the armature and node 2 the joint; the members start with a comma.
    const auto rig = [](const std::string& mesh, const std::string& armature, const std::string& joint) {
        return fill(R"([{"mesh":0,"skin":0@MESH@},{"children":[2]@ARMATURE@},{"name":"joint"@JOINT@}])",
                    {{"@MESH@", mesh}, {"@ARMATURE@", armature}, {"@JOINT@", joint}});
    };
    const auto build = [](const Solid& s, std::string nodes, const std::string& skins, std::vector<float> matrices) {
        return gltfOf(s, {.nodes = std::move(nodes), .scenes = R"("scene":0,"scenes":[{"nodes":[0,1]}],)",
                          .top = ",\"skins\":[" + skins + "]", .matrices = std::move(matrices)});
    };
    const auto at = [](const Built& built) { return bbox(".glb", glbOf(built)); };
    const auto slab = boxSolid(1, 2, 3);

    // A joint's world matrix times its inverse bind matrix places the mesh, as the specification says.
    CHECK(near(at(build(slab, rig(away, standUp, ""), skin, one)), {0, 0, -2, 1, 3, 0}));
    const std::vector<float> back = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -5, 0, 1};
    CHECK(near(at(build(slab, rig(away, "", R"(,"translation":[0,5,0])"), skin, back)), {0, 0, 0, 1, 2, 3}));
    CHECK(near(at(build(slab, rig(away, "", R"(,"translation":[0,5,0])"), R"({"joints":[2]})", {})), {0, 5, 0, 1, 7, 3}));

    // A skin that cannot place the mesh leaves it to its node.
    for (const char* unusable : {R"({"joints":[]})", R"({"joints":[9],"inverseBindMatrices":2})", R"({})"})
        require(near(at(build(slab, rig(away, "", ""), unusable, one)), {100, 0, 0, 101, 2, 3}), unusable);
    CHECK(near(at(build(slab, rig(away, "", R"(,"scale":[0,0,0])"), skin, one)), {100, 0, 0, 101, 2, 3}));     // a joint collapsed to a point
    CHECK(near(at(build(slab, R"([{"mesh":0,"skin":4,"translation":[100,0,0]},{},{}])", skin, one)), {100, 0, 0, 101, 2, 3}));
    // The first joint that works stands for the skin, whether the others are collapsed or caught in a loop.
    const std::string pair = R"({"joints":[2,3],"inverseBindMatrices":2})";
    const std::vector<float> twice = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const std::string head = R"([{"mesh":0,"skin":0,"translation":[100,0,0]},{},)";
    CHECK(near(at(build(slab, head + R"({"scale":[0,0,0]},{"translation":[0,0,9]}])", pair, twice)), {0, 0, 9, 1, 2, 12}));
    CHECK(near(at(build(slab, head + R"({"children":[4]},{"translation":[0,0,9]},{"children":[2]}])", pair, twice)), {0, 0, 9, 1, 2, 12}));

    // Matrices that cannot be read leave the mesh where its own coordinates put it.
    const auto flawed = build(slab, rig(away, standUp, ""), skin, one);
    for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{
             {R"("componentType":5126,"count":1,"type":"MAT4")", R"("componentType":5123,"count":1,"type":"MAT4")"},
             {R"("count":1,"type":"MAT4")", R"("count":1,"type":"VEC3")"},
             {R"("count":1,"type":"MAT4")", R"("count":100000,"type":"MAT4")"},
             {R"("count":1,"type":"MAT4")", R"("count":0,"type":"MAT4")"},
             {R"("inverseBindMatrices":2)", R"("inverseBindMatrices":77)"},
             {R"("bufferView":2,"componentType":5126)", R"("bufferView":55,"componentType":5126)"}}) {
        auto damaged = flawed;
        damaged.json = replaced(damaged.json, from, to);
        require(near(at(damaged), {0, 0, 0, 1, 2, 3}) && info(".glb", glbOf(damaged)).triangles == 12, to);
    }

    // The children of a skinned node still follow it.
    const auto family = build(slab, R"([{"mesh":0,"skin":0,"translation":[10,0,0],"children":[3]},{"children":[2]},{"name":"joint"},{"mesh":0,"translation":[0,0,5]}])", skin, one);
    CHECK(near(at(family), {0, 0, 0, 11, 2, 8}));

    // A figure modelled in Z-up space stands up like the same mesh on a turned node.
    const auto post = boxSolid(1, 1, 3);
    const auto figure = glbOf(build(post, rig(away, standUp, ""), skin, one));
    const auto plain = glbOf(post, {.nodes = "[{\"mesh\":0" + standUp + "}]"});
    const auto shape = solidShape(render(".glb", figure, 160));
    CHECK(shape.height() > 1.3 * shape.width());
    CHECK(difference(render(".glb", figure, 160), render(".glb", plain, 160)) < 0.001);
}

EVE_TEST(mesh_gltf_embedded_and_external_buffers) {
    if (!extra3D()) return;
    const auto solid = torusSolid(8, 6);
    const auto embedded = info(".gltf", gltfText(solid));
    CHECK(embedded.vertices == 48 && embedded.triangles == 96 && near(boxOf(embedded), boundsOf(solid)));
    CHECK(!hasDetail(embedded, L"Note"));
    // The .bin next to the file cannot be read: the declared counts and the min/max of POSITION give a bounding box.
    const auto external = bytesOf(gltfOf(solid, {.uri = "model.bin"}).json);
    const auto p = info(".gltf", external);
    CHECK(p.vertices == 48 && p.triangles == 96 && near(boxOf(p), boundsOf(solid)));
    CHECK(detail(p, L"Note").contains(L"External buffer"));
    validate(render(".gltf", external, 128), 128);
    // Without min/max there is nothing to draw.
    CHECK(fails(".gltf", bytesOf(gltfOf(solid, {.uri = "model.bin", .box = false}).json)));
    // The French card explains it in French.
    auto doc = openFrench(".gltf", external);
    CHECK(take(doc.handler->read_properties(doc)).comment.contains(L"sommets"));
}

EVE_TEST(mesh_gltf_compressed_and_sparse_geometry) {
    if (!extra3D()) return;
    const auto solid = pyramidSolid();
    const auto draco = glbOf(solid, {.primitive = R"(,"extensions":{"KHR_draco_mesh_compression":{"bufferView":0,"attributes":{"POSITION":0}}})",
                                     .top = R"(,"extensionsUsed":["KHR_draco_mesh_compression"])"});
    auto p = info(".glb", draco);
    CHECK(p.vertices == 5 && p.triangles == 6 && near(boxOf(p), boundsOf(solid)));
    CHECK(detail(p, L"Note").contains(L"Draco"));
    CHECK(detail(p, L"Extensions") == L"KHR_draco_mesh_compression");
    validate(render(".glb", draco, 128), 128);

    const auto meshopt = glbOf(solid, {.view = R"(,"extensions":{"EXT_meshopt_compression":{"buffer":0,"byteLength":60,"byteStride":12,"count":5,"mode":"ATTRIBUTES"}})"});
    p = info(".glb", meshopt);
    CHECK(p.vertices == 5 && p.triangles == 6 && near(boxOf(p), boundsOf(solid)));
    CHECK(detail(p, L"Note").contains(L"meshopt"));

    const auto sparse = glbOf(solid, {.accessor = R"(,"sparse":{"count":1,"indices":{"bufferView":1,"componentType":5123},"values":{"bufferView":0}})"});
    p = info(".glb", sparse);
    CHECK(p.vertices == 5 && p.triangles == 6 && near(boxOf(p), boundsOf(solid)) && hasDetail(p, L"Note"));
    validate(render(".glb", sparse, 128), 128);

    // Next to a readable primitive the unsupported one is only counted; here both share one accessor, counted once.
    const auto mixed = glbOf(solid, {.more = R"(,{"attributes":{"POSITION":0},"indices":1,"extensions":{"KHR_draco_mesh_compression":{}}})"});
    p = info(".glb", mixed);
    CHECK(p.vertices == 5 && p.triangles == 12 && hasDetail(p, L"Note"));
    CHECK(solidShape(render(".glb", mixed, 128)).area > 1000);
}

EVE_TEST(mesh_gltf_primitives_share_one_position_accessor) {
    if (!extra3D()) return;
    // Avatars exported with several materials cut one vertex buffer into primitives: here the bottom and the top
    // face of a cube take four of the eight points each.
    auto built = gltfOf(boxSolid(1, 1, 1), {.more = R"(,{"attributes":{"POSITION":0},"indices":2,"mode":4})"});
    built.json = replaced(built.json, R"("count":36,"type":"SCALAR"})",
                          R"("count":6,"type":"SCALAR"},{"bufferView":1,"byteOffset":12,"componentType":5123,"count":6,"type":"SCALAR"})");
    const auto file = glbOf(built);
    const auto p = info(".glb", file);
    CHECK(p.vertices == 8 && p.triangles == 4 && near(boxOf(p), {0, 0, 0, 1, 1, 1}));
    validate(render(".glb", file, 128), 128);
    // An index past the shared accessor is still refused.
    auto broken = built;
    broken.json = replaced(broken.json, R"("count":8,"type":"VEC3")", R"("count":7,"type":"VEC3")");
    CHECK(fails(".glb", glbOf(broken)));
}

EVE_TEST(mesh_gltf_details_and_materials) {
    if (!extra3D()) return;
    const auto file = glbOf(boxSolid(1, 1, 1), {.top = R"(,"materials":[{"name":"a"},{"name":"b"}],"textures":[{}],"animations":[{}],"extensionsUsed":["KHR_materials_unlit","KHR_texture_transform"])"});
    const auto p = info(".glb", file);
    CHECK(detail(p, L"Generator") == L"eve-tests");
    CHECK(detail(p, L"Nodes") == L"1" && detail(p, L"Meshes") == L"1" && detail(p, L"Materials") == L"2");
    CHECK(detail(p, L"Textures") == L"1" && detail(p, L"Animations") == L"1");
    CHECK(detail(p, L"Extensions") == L"KHR_materials_unlit, KHR_texture_transform");
    auto doc = openFrench(".glb", file);
    const auto french = take(doc.handler->read_properties(doc));
    CHECK(detail(french, frenchLabel(L"Generator")) == L"eve-tests" && detail(french, L"Nœuds") == L"1" && detail(french, L"Matériaux") == L"2");

    const auto painted = coloredGlb({{boxSolid(1, 1, 1), {0.9f, 0.1f, 0.1f}}, {moved(boxSolid(1, 1, 1), 2.5f, 0, 0), {0.1f, 0.8f, 0.1f}}});
    const auto image = render(".glb", painted, 160);
    const auto red = shapeOf(image, reddish), green = shapeOf(image, greenish);
    CHECK(red.area > 300 && green.area > 300 && shapeOf(image, blueish).area == 0);
    CHECK(red.sumX / static_cast<double>(red.area) < green.sumX / static_cast<double>(green.area));   // glTF +x points right
}

EVE_TEST(mesh_vrm_meta_of_both_versions) {
    if (!extra3D()) return;
    const auto solid = tripodSolid();
    const std::string vrm0 = R"(,"extensionsUsed":["VRM"],"extensions":{"VRM":{"specVersion":"0.0","meta":{"title":"Aiko","author":"Jane Doe","version":"1.2","contactInformation":"jane@example.org","licenseName":"CC0"}}})";
    const auto old = glbOf(solid, {.top = vrm0});
    auto p = info(".vrm", old);
    CHECK(detail(p, L"Title") == L"Aiko" && detail(p, L"Author") == L"Jane Doe" && detail(p, L"Version") == L"1.2");
    CHECK(detail(p, L"Contact") == L"jane@example.org" && detail(p, L"License") == L"CC0");
    CHECK(p.triangles == 36 && detail(p, L"Extensions") == L"VRM");

    const std::string vrm1 = R"(,"extensionsUsed":["VRMC_vrm"],"extensions":{"VRMC_vrm":{"specVersion":"1.0","meta":{"name":"Robo","version":"2","authors":["Ann","Bob"],"contactInformation":"robo@example.org","licenseUrl":"https://vrm.dev/licenses/1.0/"}}})";
    const auto modern = glbOf(solid, {.top = vrm1});
    p = info(".vrm", modern);
    CHECK(detail(p, L"Title") == L"Robo" && detail(p, L"Author") == L"Ann, Bob" && detail(p, L"Version") == L"2");
    CHECK(detail(p, L"License") == L"https://vrm.dev/licenses/1.0/");

    auto french = openFrench(".vrm", old);
    const auto fr = take(french.handler->read_properties(french));
    CHECK(detail(fr, frenchLabel(L"Title")) == L"Aiko" && detail(fr, frenchLabel(L"Author")) == L"Jane Doe" && detail(fr, frenchLabel(L"License")) == L"CC0");

    // Thumbnails are the model itself; the preview of an avatar is a card showing the model and its credits.
    const auto plain = glbOf(solid);
    validate(render(".vrm", modern, 200), 200);
    CHECK(difference(render(".vrm", modern, 200), render(".glb", plain, 200)) > 0.05);
    CHECK(difference(render(".vrm", modern, 160, false), render(".glb", plain, 160, false)) < 0.25);
    // VRM 0.x avatars look towards -z: they are turned to face the camera, unlike glTF and VRM 1.0 models.
    CHECK(difference(render(".vrm", old, 160, false), render(".vrm", modern, 160, false)) > 0.10);
    // A .vrm without meta is an ordinary model with an ordinary preview.
    CHECK(difference(render(".vrm", plain, 160), render(".glb", plain, 160)) < 0.001);
}

// ---- glTF limits ---------------------------------------------------------------------------------------------------------
namespace {
std::string chain(size_t depth) {      // node i carries node i + 1 and moves it by 0.001 along x; the last one holds the mesh
    std::string nodes = "[";
    for (size_t i = 1; i < depth; ++i) nodes += std::format(R"({{"children":[{}],"translation":[0.001,0,0]}},)", i);
    return nodes + R"({"mesh":0,"translation":[0.001,0,0]}])";
}
double seconds(std::chrono::steady_clock::time_point since) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
}
}

EVE_TEST(mesh_gltf_rejects_bad_geometry) {
    if (!extra3D()) return;
    const auto cube = boxSolid(1, 1, 1);
    auto built = gltfOf(cube.p, {0, 1, 99});                                 // an index past the last vertex
    CHECK(fails(".glb", glbOf(built)));
    for (const float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 3e30f}) {
        auto points = cube.p;
        points[3].y = bad;
        require(fails(".glb", glbOf(gltfOf(points, flat(trianglesOf(cube)), {.box = false}))), "coordinate " + std::to_string(bad));
    }
    // A view that leaves its buffer, or an index type that cannot be decoded.
    auto file = gltfOf(cube);
    CHECK(fails(".glb", glbOf({replaced(file.json, R"("byteOffset":0,"byteLength":96)", R"("byteOffset":100,"byteLength":96)"), file.bin})));
    CHECK(fails(".glb", glbOf({replaced(file.json, R"("componentType":5123)", R"("componentType":5124)"), file.bin})));
    CHECK(fails(".glb", glbOf({replaced(file.json, R"("type":"VEC3")", R"("type":"MAT4")"), file.bin})));
}

EVE_TEST(mesh_gltf_survives_huge_declared_counts) {
    if (!extra3D()) return;
    const auto cube = gltfOf(boxSolid(1, 1, 1));
    const auto count = [&](std::string_view n) {
        return glbOf({replaced(cube.json, R"("count":8,"type":"VEC3")", std::format(R"("count":{},"type":"VEC3")", n)), cube.bin});
    };
    // Far more vertices than the model limit: nothing is read, a shaded bounding box stands for the geometry.
    const auto start = std::chrono::steady_clock::now();
    const auto p = info(".glb", count("10000000"));
    CHECK(p.vertices == 10'000'000 && p.triangles == 12);
    CHECK(near(boxOf(p), {0, 0, 0, 1, 1, 1}));
    validate(render(".glb", count("10000000"), 128), 128);
    // More than the buffer holds but within the limit, or absurd: refused without allocating anything.
    CHECK(fails(".glb", count("1000000")));
    for (const auto* n : {"4294967295", "4294967296", "18446744073709551615", "-8", "1e30"}) {
        auto doc = open(".glb", count(n));
        (void)doc.handler->read_properties(doc);
        (void)doc.handler->render_preview(doc, 96);
    }
    CHECK(seconds(start) < 20);
}

EVE_TEST(mesh_gltf_deep_and_cyclic_node_trees) {
    if (!extra3D()) return;
    const auto cube = boxSolid(1, 1, 1);
    const auto deep = info(".glb", glbOf(cube, {.nodes = chain(10'000)}));
    CHECK(deep.triangles == 12 && near(boxOf(deep), {10, 0, 0, 11, 1, 1}, 0.01f));
    // Node 0 is its own descendant: the loop is cut and the mesh is still counted once.
    const auto loop = info(".glb", glbOf(cube, {.nodes = R"([{"mesh":0,"children":[1]},{"children":[0]}])"}));
    CHECK(loop.triangles == 12 && near(boxOf(loop), {0, 0, 0, 1, 1, 1}));
    CHECK(info(".glb", glbOf(cube, {.nodes = R"([{"mesh":0,"children":[0]}])"})).triangles == 12);
    // A node reached twice, through two parents, is drawn twice (and is not mistaken for a loop).
    const auto shared = info(".glb", glbOf(cube, {.nodes = R"([{"children":[1,2]},{"children":[3],"translation":[4,0,0]},{"children":[3]},{"mesh":0}])"}));
    CHECK(shared.triangles == 24 && near(boxOf(shared), {0, 0, 0, 5, 1, 1}));
    // Out-of-range children and roots are ignored.
    const auto stray = info(".glb", glbOf(cube, {.nodes = R"([{"mesh":0,"children":[7,-1]}])", .scenes = R"("scene":0,"scenes":[{"nodes":[0,9]}],)"}));
    CHECK(stray.triangles == 12);
}

EVE_TEST(mesh_gltf_shared_subtrees_are_bounded) {
    if (!extra3D()) return;
    // Every node lists the next one twice: 2^40 visits if they were all made. The budget cuts them at once.
    std::string nodes = "[";
    for (int i = 0; i < 40; ++i) nodes += std::format(R"({{"children":[{0},{0}]}},)", i + 1);
    nodes += R"({"mesh":0}])";
    const auto start = std::chrono::steady_clock::now();
    auto doc = open(".glb", glbOf(boxSolid(1, 1, 1), {.nodes = nodes}));
    const auto p = doc.handler->read_properties(doc);
    CHECK(p && p->triangles % 12 == 0 && p->triangles <= 12 * 100'000);
    CHECK(seconds(start) < 30);
#ifdef NDEBUG
    // A chain longer than the visit budget never reaches its mesh: refused, quickly.
    const auto chained = glbOf(boxSolid(1, 1, 1), {.nodes = chain(300'000)});
    auto other = open(".glb", chained);
    (void)other.handler->read_properties(other);
    CHECK(seconds(start) < 30);
#endif
}

EVE_TEST(mesh_gltf_json_nesting_is_bounded) {
    if (!extra3D()) return;
    const std::string deep(10'000, '[');
    const auto json = R"({"asset":{"version":"2.0"},"extras":)" + deep + std::string(10'000, ']') + "}";
    CHECK(fails(".gltf", bytesOf(json)));
    CHECK(fails(".glb", glbFile(json, {})));
    const std::string braces = R"({"asset":{"version":"2.0"},"extras":)" + [] { std::string s; for (int i = 0; i < 10'000; ++i) s += "{\"a\":"; return s; }() + "1" + std::string(10'000, '}') + "}";
    CHECK(fails(".gltf", bytesOf(braces)));
}

EVE_TEST(mesh_glb_reads_only_what_it_needs) {
    if (!extra3D()) return;
    // 40 MiB of container for a torus of 576 triangles: the unused buffer must not be pulled through the stream.
    auto built = gltfOf(torusSolid());
    const size_t used = built.bin.size();
    built.bin.resize(40 * MiB);
    built.json = replaced(built.json, std::format(R"("buffers":[{{"byteLength":{}}})", used), std::format(R"("buffers":[{{"byteLength":{}}})", 40 * MiB));
    const auto file = glbOf(built);
    CHECK(file.size() > 40 * MiB);
    auto counted = std::make_shared<CountingStream>(file);
    auto doc = take(HandlerRegistry{}.open(".glb", counted));
    doc.language = take(Language::parse("en"));
    const auto p = take(doc.handler->read_properties(doc));
    CHECK(p.triangles == 576 && p.vertices == 288);
    CHECK(counted->requested < 6 * MiB);
    const auto thumbnail = take(doc.handler->render_thumbnail(doc, 128));
    validate(thumbnail, 128);
    CHECK(counted->requested < 12 * MiB);
}

// ---- AMF ---------------------------------------------------------------------------------------------------------------
EVE_TEST(mesh_amf_plain_zipped_and_units) {
    if (!extra3D()) return;
    const auto solid = torusSolid(10, 6);                                      // 60 vertices and 120 triangles
    const auto xml = amfText(R"(<metadata type="name">Ring</metadata><metadata type="author">Ann</metadata><metadata type="cad">TestCAD 1.0</metadata>)" +
                                 amfObject(1, solid), "inch");
    const Buffer files[] = {bytesOf(xml), packZip({{"ring.amf", xml}}), packZip({{"ring.amf", xml}}, true),
                            bytesOf("\xEF\xBB\xBF\r\n  " + xml)};
    for (const auto& file : files) {
        const auto p = info(".amf", file);
        CHECK(p.vertices == 60 && p.triangles == 120 && near(boxOf(p), boundsOf(solid)));
        CHECK(detail(p, L"Units") == L"inch" && detail(p, L"Title") == L"Ring" && detail(p, L"Author") == L"Ann");
        CHECK(detail(p, L"Generator") == L"TestCAD 1.0");
    }
    const auto bare = info(".amf", bytesOf("<amf>" + amfObject(0, boxSolid(1, 1, 1)) + "</amf>"));
    CHECK(bare.triangles == 12 && detail(bare, L"Units") == L"millimeter");
    auto french = openFrench(".amf", bytesOf(xml));
    const auto fr = take(french.handler->read_properties(french));
    CHECK(detail(fr, L"Unités") == L"inch" && detail(fr, frenchLabel(L"Title")) == L"Ring" && detail(fr, frenchLabel(L"Generator")) == L"TestCAD 1.0");
    CHECK(fr.comment.contains(L"sommets"));
}

EVE_TEST(mesh_amf_objects_constellations_and_colors) {
    if (!extra3D()) return;
    const auto cube = boxSolid(1, 1, 1);
    auto p = info(".amf", bytesOf(amfText(amfObject(0, cube) + amfObject(1, moved(tetraSolid(), 3, 0, 0)))));
    CHECK(p.vertices == 12 && p.triangles == 16 && near(boxOf(p), {0, 0, 0, 5, 2, 2}));
    // A constellation lists what is really placed: the box is not part of it. Rotations are in degrees.
    const std::string layout = R"(<constellation id="0"><instance objectid="1"><deltax>10</deltax><deltay>0</deltay><deltaz>0</deltaz><rx>0</rx><ry>0</ry><rz>90</rz></instance></constellation>)";
    p = info(".amf", bytesOf(amfText(amfObject(0, cube) + amfObject(1, tetraSolid()) + layout)));
    CHECK(p.vertices == 4 && p.triangles == 4 && near(boxOf(p), {8, 0, 0, 10, 2, 2}));
    // Materials come after the objects in the file.
    const auto red = amfText(amfObject(0, tripodSolid(), R"( materialid="1")") + R"(<material id="1"><color><r>0.9</r><g>0.1</g><b>0.1</b></color></material>)");
    const auto image = render(".amf", bytesOf(red), 160);
    const auto reds = shapeOf(image, reddish).area, all = solidShape(image).area;
    CHECK(all > 1000 && static_cast<double>(reds) > 0.6 * static_cast<double>(all) && shapeOf(image, blueish).area == 0);
}

EVE_TEST(mesh_amf_sniffing_and_broken_files) {
    if (!extra3D()) return;
    const auto xml = amfOf(boxSolid(1, 1, 1));
    CHECK(!refused(".amf", bytesOf(xml)) && !refused(".amf", packZip({{"dir/shape.amf", xml}})));
    CHECK(refused(".amf", packZip({{"readme.txt", "hello"}, {"shape.amf", xml}})));
    CHECK(refused(".amf", bytesOf(R"(<?xml version="1.0"?><html><body/></html>)")));
    CHECK(refused(".amf", bytesOf("solid x\nendsolid x\n")));
    CHECK(refused(".amf", bytesOf(" ")));
    const std::string point = "<vertex><coordinates><x>0</x><y>0</y><z>0</z></coordinates></vertex>";
    CHECK(fails(".amf", bytesOf(amfText(R"(<object id="0"></object>)"))));
    CHECK(fails(".amf", bytesOf(amfText("<object id=\"0\"><mesh><vertices>" + point + "</vertices><volume><triangle><v1>0</v1><v2>5</v2><v3>9</v3></triangle></volume></mesh></object>"))));
    for (const char* bad : {"nan", "inf", "1e999", "x"})
        require(fails(".amf", bytesOf(amfText(std::format("<object id=\"0\"><mesh><vertices><vertex><coordinates><x>{}</x><y>0</y><z>0</z></coordinates></vertex>{}{}"
                                                          "</vertices><volume><triangle><v1>0</v1><v2>1</v2><v3>2</v3></triangle></volume></mesh></object>", bad, point, point)))),
                std::string("coordinate ") + bad);
}

// ---- Collada --------------------------------------------------------------------------------------------------------------
namespace {
constexpr std::string_view kMeter = R"(<unit name="meter" meter="1"/>)";
Box6 daeBox(std::string_view node, const Solid& s = boxSolid(1, 1, 1)) {
    return bbox(".dae", bytesOf(daeText(daeGeometry("g0", s), node)));
}
constexpr std::string_view kInput = R"(<input semantic="VERTEX" source="#g0-v" offset="0"/>)";
}

EVE_TEST(mesh_collada_primitive_kinds) {
    if (!extra3D()) return;
    for (const auto& solid : {boxSolid(1, 2, 3), tetraSolid(), pyramidSolid(), torusSolid(8, 5)})
        for (const char* kind : {"triangles", "polylist", "polygons"})
            for (const bool normals : {false, true}) {
                const auto what = std::string(kind) + (normals ? " with normals" : "") + ", " + std::to_string(solid.p.size()) + " vertices";
                const auto p = info(".dae", bytesOf(daeOf(solid, "Z_UP", kind, normals)));
                require(p.vertices == solid.p.size() && p.triangles == trianglesOf(solid).size(), what + ": counts");
                require(near(boxOf(p), boundsOf(solid)), what + ": bounding box");
            }
}

EVE_TEST(mesh_collada_strips_and_fans) {
    if (!extra3D()) return;
    const std::vector<V3> quad = {{0, 0, 0}, {2, 0, 0}, {0, 2, 0}, {2, 2, 0}};
    const auto listed = daeText(daeMesh("g0", quad, "<triangles count=\"2\">" + std::string(kInput) + "<p>0 1 2 2 1 3</p></triangles>"));
    const auto strip = daeText(daeMesh("g0", quad, "<tristrips count=\"1\">" + std::string(kInput) + "<p>0 1 2 3</p></tristrips>"));
    CHECK(info(".dae", bytesOf(strip)).triangles == 2);
    const auto expected = solidShape(render(".dae", bytesOf(listed), 128));
    CHECK(expected.area > 1000 && solidShape(render(".dae", bytesOf(strip), 128)).area == expected.area);

    const std::vector<V3> pentagon = {{0, 0, 0}, {3, 0, 0}, {4, 2, 0}, {1.5f, 4, 0}, {-1, 2, 0}};
    const auto fan = daeText(daeMesh("g0", pentagon, "<trifans count=\"1\">" + std::string(kInput) + "<p>0 1 2 3 4</p></trifans>"));
    const auto fanned = info(".dae", bytesOf(fan));
    CHECK(fanned.triangles == 3 && fanned.vertices == 5);
    // Several strips in one element, and a bare `vcount` polylist of triangles and a hexagon.
    std::vector<V3> two = quad;
    for (const auto& v : quad) two.push_back({v.x + 5, v.y, v.z});
    const auto strips = daeText(daeMesh("g0", two, "<tristrips count=\"2\">" + std::string(kInput) + "<p>0 1 2 3</p><p>4 5 6 7</p></tristrips>"));
    const auto p = info(".dae", bytesOf(strips));
    CHECK(p.triangles == 4 && near(boxOf(p), {0, 0, 0, 7, 2, 0}));
}

EVE_TEST(mesh_collada_survives_exporter_quirks) {
    if (!extra3D()) return;
    // A URDF writer points its VERTEX input at "g0/vertices" although the <vertices> element has another id.
    const auto cube = boxSolid(1, 2, 3);
    const auto list = flat(trianglesOf(cube));
    const auto primitive = std::format(R"(<triangles count="{}"><input semantic="VERTEX" source="#g0/vertices" offset="0"/><p>{}</p></triangles>)",
                                       list.size() / 3, daeIndices(list, false));
    const auto p = info(".dae", bytesOf(daeText(daeMesh("g0", cube.p, primitive))));
    CHECK(p.triangles == 12 && p.vertices == 8 && near(boxOf(p), boundsOf(cube)));
}

EVE_TEST(mesh_collada_up_axis_units_and_details) {
    if (!extra3D()) return;
    const auto cube = boxSolid(1, 2, 3);
    for (const std::string_view up : {"Z_UP", "Y_UP", "X_UP"}) {
        const auto file = bytesOf(daeText(daeGeometry("g0", cube), kDaeNode, up, R"(<unit name="centimeter" meter="0.01"/>)"));
        const auto p = info(".dae", file);
        require(detail(p, L"Up axis") == std::wstring(up.begin(), up.end()), "up axis row");
        CHECK(detail(p, L"Units") == L"centimeter" && detail(p, L"Author") == L"Tester" && detail(p, L"Generator") == L"eve-tests");
        require(near(boxOf(p), boundsOf(cube)), std::string(up) + ": the box is reported in the axes of the file");
    }
    // A tall box stands on its base whatever the declared up axis is.
    const auto tall = boxSolid(1, 1, 3);
    Solid (*frames[])(Solid) = {sameAxes, facing, [](Solid s) { for (auto& v : s.p) v = {v.z, v.x, v.y}; return s; }};
    const char* axes[] = {"Z_UP", "Y_UP", "X_UP"};
    for (size_t k = 0; k < 3; ++k) {
        const auto shape = solidShape(render(".dae", bytesOf(daeText(daeGeometry("g0", frames[k](tall)), kDaeNode, axes[k])), 160));
        require(shape.height() > 1.3 * shape.width(), std::string(axes[k]) + ": the tall box is upright");
    }
    auto french = openFrench(".dae", bytesOf(daeOf(cube)));
    const auto fr = take(french.handler->read_properties(french));
    CHECK(detail(fr, L"Axe vertical") == L"Z_UP" && detail(fr, L"Unités") == L"meter" && detail(fr, frenchLabel(L"Author")) == L"Tester");
}

EVE_TEST(mesh_collada_node_transforms) {
    if (!extra3D()) return;
    const auto geometry = R"(<instance_geometry url="#g0"/>)";
    const auto node = [&](std::string_view inside) { return daeBox("<node>" + std::string(inside) + geometry + "</node>"); };
    CHECK(near(node("<translate>1 2 3</translate>"), {1, 2, 3, 2, 3, 4}));
    CHECK(near(node("<scale>2 3 4</scale>"), {0, 0, 0, 2, 3, 4}));
    CHECK(near(node("<rotate>0 0 1 90</rotate>"), {-1, 0, 0, 0, 1, 1}));
    CHECK(near(node("<matrix>1 0 0 5 0 1 0 6 0 0 1 7 0 0 0 1</matrix>"), {5, 6, 7, 6, 7, 8}));     // row-major
    CHECK(near(node("<matrix>0 -1 0 0 1 0 0 0 0 0 1 0 0 0 0 1</matrix>"), {-1, 0, 0, 0, 1, 1}));
    CHECK(near(node("<translate>1 0 0</translate><scale>2 2 2</scale>"), {1, 0, 0, 3, 2, 2}));       // the last one applies first
    CHECK(near(node("<scale>2 2 2</scale><translate>1 0 0</translate>"), {2, 0, 0, 4, 2, 2}));
    CHECK(near(daeBox("<node><translate>10 0 0</translate><node><scale>2 2 2</scale>" + std::string(geometry) + "</node></node>"), {10, 0, 0, 12, 2, 2}));
    // Two instances of the same geometry through two nodes.
    const auto p = info(".dae", bytesOf(daeText(daeGeometry("g0", boxSolid(1, 1, 1)),
                                                  "<node><translate>0 0 7</translate>" + std::string(geometry) + "</node><node>" + geometry + "</node>")));
    CHECK(p.vertices == 16 && p.triangles == 24 && near(boxOf(p), {0, 0, 0, 1, 1, 8}));
}

EVE_TEST(mesh_collada_skins_are_placed_by_their_bind_pose) {
    if (!extra3D()) return;
    const std::string_view identity = "1 0 0 0 0 1 0 0 0 0 1 0 0 0 0 1";
    const auto skin = [](std::string_view id, std::string_view source, std::string_view bind, std::string_view joint, std::string_view inverse) {
        return std::format(
            R"(<controller id="{0}"><skin source="#{1}"><bind_shape_matrix>{2}</bind_shape_matrix>)"
            R"(<source id="{0}-j"><Name_array id="{0}-ja" count="1">{3}</Name_array></source>)"
            R"(<source id="{0}-b"><float_array id="{0}-ba" count="16">{4}</float_array></source>)"
            R"(<source id="{0}-w"><float_array id="{0}-wa" count="1">1</float_array></source>)"
            R"(<joints><input semantic="JOINT" source="#{0}-j"/><input semantic="INV_BIND_MATRIX" source="#{0}-b"/></joints>)"
            R"(<vertex_weights count="1"><input semantic="JOINT" source="#{0}-j" offset="0"/>)"
            R"(<input semantic="WEIGHT" source="#{0}-w" offset="1"/><vcount>1</vcount><v>0 0</v></vertex_weights></skin></controller>)",
            id, source, bind, joint, inverse);
    };
    const auto dae = [&](std::string_view scene, const std::string& controllers, const Solid& s = boxSolid(1, 1, 1)) {
        return bytesOf(daeText(daeGeometry("g0", s), scene, "Z_UP", kMeter, "<library_controllers>" + controllers + "</library_controllers>"));
    };
    const auto box = [&](std::string_view scene, const std::string& controllers) { return boxOf(info(".dae", dae(scene, controllers))); };

    // A Blender-style rig: the armature stands the mesh up, the skin knows nothing of it and the transforms of the
    // node that instantiates the skin are ignored.
    const std::string rig = R"(<node id="Armature"><rotate>1 0 0 90</rotate><node id="hip" sid="hip" type="JOINT"><translate>0 1 0</translate></node></node>)"
                            R"(<node id="Mesh"><translate>100 0 0</translate><instance_controller url="#skin"><skeleton>#hip</skeleton></instance_controller></node>)";
    const auto tall = dae(rig, skin("skin", "g0", identity, "hip", "1 0 0 0 0 1 0 -1 0 0 1 0 0 0 0 1"), boxSolid(1, 3, 1));
    const auto p = info(".dae", tall);
    CHECK(p.triangles == 12 && near(boxOf(p), {0, -1, 0, 1, 0, 3}));
    const auto shape = solidShape(render(".dae", tall, 160));
    CHECK(shape.height() > 1.3 * shape.width());

    // Without joints in the scene each part sits where its bind shape matrix puts it.
    const auto parts = skin("a", "g0", identity, "gone", identity) + skin("b", "g0", "1 0 0 0 0 1 0 0 0 0 1 5 0 0 0 1", "gone", identity);
    const auto both = info(".dae", dae(R"(<node><instance_controller url="#a"/></node><node><translate>0 50 0</translate><instance_controller url="#b"/></node>)", parts));
    CHECK(both.triangles == 24 && near(boxOf(both), {0, 0, 0, 1, 1, 6}));

    // Two rigs share a joint name: the skeleton of the instance tells which one.
    const std::string twin = R"(<node id="A"><translate>10 0 0</translate><node sid="hip" type="JOINT"/></node>)"
                             R"(<node id="B"><translate>0 0 20</translate><node sid="hip" type="JOINT"/></node>)";
    const auto rigged = [&](std::string_view root) {
        return box(twin + "<node><instance_controller url=\"#skin\"><skeleton>#" + std::string(root) + "</skeleton></instance_controller></node>",
                   skin("skin", "g0", identity, "hip", identity));
    };
    CHECK(near(rigged("A"), {10, 0, 0, 11, 1, 1}) && near(rigged("B"), {0, 0, 20, 1, 1, 21}));

    // A morph is not posed by joints (its node places it); a skin may deform a morph.
    const std::string morph = R"(<controller id="m"><morph source="#g0"><source id="t"><IDREF_array id="ta" count="0"/></source></morph></controller>)";
    CHECK(near(box(R"(<node><translate>0 0 7</translate><instance_controller url="#m"/></node>)", morph), {0, 0, 7, 1, 1, 8}));
    const auto chain = morph + skin("s", "m", "1 0 0 0 0 1 0 0 0 0 1 3 0 0 0 1", "gone", identity);
    CHECK(near(box(R"(<node><translate>0 0 7</translate><instance_controller url="#s"/></node>)", chain), {0, 0, 3, 1, 1, 4}));

    // A joint collapsed to a point would hide the mesh: the node places it instead.
    const std::string collapsed = R"(<node id="hip" sid="hip" type="JOINT"><scale>0 0 0</scale></node><node><translate>0 0 9</translate><instance_controller url="#skin"/></node>)";
    CHECK(near(box(collapsed, skin("skin", "g0", identity, "hip", identity)), {0, 0, 9, 1, 1, 10}));

    // Damaged matrices cost the pose, not the model.
    const std::string node = R"(<node id="hip" sid="hip" type="JOINT"><translate>5 5 5</translate></node><node><instance_controller url="#skin"/></node>)";
    for (const auto bind : {"1 0 oops", "1 2 3"})
        for (const auto inverse : {"1 0 0 x", "1 0 0 0 0 1", ""}) {
            const auto damaged = info(".dae", dae(node, skin("skin", "g0", bind, "hip", inverse)));
            require(damaged.triangles == 12 && near(boxOf(damaged), {0, 0, 0, 1, 1, 1}), std::string("bind '") + bind + "', inverse '" + inverse + "'");
        }
}

EVE_TEST(mesh_collada_instance_nodes_and_cycles) {
    if (!extra3D()) return;
    const auto cube = boxSolid(1, 1, 1);
    const std::string shared = R"(<library_nodes><node id="shared"><instance_geometry url="#g0"/></node></library_nodes>)";
    const std::string twice = R"(<node><translate>0 0 -5</translate><instance_node url="#shared"/></node><node><translate>0 0 5</translate><instance_node url="#shared"/></node>)";
    auto p = info(".dae", bytesOf(daeText(daeGeometry("g0", cube), twice, "Z_UP", kMeter, shared)));
    CHECK(p.vertices == 16 && p.triangles == 24 && near(boxOf(p), {0, 0, -5, 1, 1, 6}));
    // A refers to B, which refers back to A: the loop is cut, the cube stays.
    const std::string loop = R"(<library_nodes><node id="A"><instance_geometry url="#g0"/><instance_node url="#B"/></node><node id="B"><translate>3 0 0</translate><instance_node url="#A"/></node></library_nodes>)";
    const auto dae = [&](std::string_view scene, std::string_view libraries) { return bytesOf(daeText(daeGeometry("g0", cube), scene, "Z_UP", kMeter, libraries)); };
    CHECK(trianglesIn(".dae", dae(R"(<node><instance_node url="#A"/></node>)", loop)) == 12);
    p = info(".dae", dae(R"(<node><instance_node url="#A"/></node>)", loop));
    CHECK(near(boxOf(p), {0, 0, 0, 1, 1, 1}));
    const std::string self = R"(<library_nodes><node id="A"><instance_geometry url="#g0"/><instance_node url="#A"/></node></library_nodes>)";
    CHECK(trianglesIn(".dae", dae(R"(<node><instance_node url="#A"/></node>)", self)) == 12);
    // A chain of 10,000 nested nodes is walked without recursion.
    std::string nest;
    for (int i = 0; i < 10'000; ++i) nest += "<node>";
    nest += R"(<instance_geometry url="#g0"/>)";
    for (int i = 0; i < 10'000; ++i) nest += "</node>";
    CHECK(trianglesIn(".dae", dae(nest, {})) == 12);
    // A dangling reference draws nothing, and then every geometry is shown as it is.
    CHECK(trianglesIn(".dae", dae(R"(<node><instance_geometry url="#missing"/></node>)", {})) == 12);
}

EVE_TEST(mesh_collada_material_colors) {
    if (!extra3D()) return;
    const auto solid = tripodSolid();
    const auto list = flat(trianglesOf(solid));
    const auto primitive = std::format(R"(<triangles material="sym" count="{}">{}<p>{}</p></triangles>)", list.size() / 3, kInput, daeIndices(list, false));
    const std::string libraries = R"(<library_effects><effect id="e0"><profile_COMMON><technique sid="common"><phong><diffuse><color>0.1 0.8 0.1 1</color></diffuse></phong></technique></profile_COMMON></effect></library_effects>)"
                                  R"(<library_materials><material id="m0"><instance_effect url="#e0"/></material></library_materials>)";
    const std::string node = R"(<node id="n0"><instance_geometry url="#g0"><bind_material><technique_common><instance_material symbol="sym" target="#m0"/></technique_common></bind_material></instance_geometry></node>)";
    const auto image = render(".dae", bytesOf(daeText(daeMesh("g0", solid.p, primitive), node, "Z_UP", kMeter, libraries)), 160);
    const auto greens = shapeOf(image, greenish).area, all = solidShape(image).area;
    CHECK(all > 1000 && static_cast<double>(greens) > 0.6 * static_cast<double>(all) && shapeOf(image, reddish).area == 0);
}

// ---- VRML and X3D -----------------------------------------------------------------------------------------------------
namespace {
std::string vrmlDoc(std::string_view body) { return "#VRML V2.0 utf8\n" + std::string(body); }
Box6 wrlBox(std::string_view body) { return bbox(".wrl", bytesOf(vrmlDoc(body))); }
constexpr std::string_view kQuad = "Coordinate { point [ 0 0 0, 2 0 0, 0 2 0, 2 2 0 ] }";
size_t triangleCount(const std::string& ext, const std::string& text) { return info(ext, bytesOf(text)).triangles; }
}

EVE_TEST(mesh_vrml_transforms_and_grouping) {
    if (!extra3D()) return;
    const auto cube = boxSolid(1, 1, 1);
    const auto at = [&](std::string_view fields) { return wrlBox("Transform { " + std::string(fields) + " children [ " + vrmlShape(cube) + " ] }"); };
    CHECK(near(at("translation 1 2 3"), {1, 2, 3, 2, 3, 4}));
    CHECK(near(at("scale 2 3 4"), {0, 0, 0, 2, 3, 4}));
    CHECK(near(at("rotation 0 1 0 1.5707963"), {0, 0, -1, 1, 1, 0}));
    CHECK(near(at("center 1 0 0 rotation 0 0 1 1.5707963"), {0, -1, 0, 1, 0, 1}));           // turns around `center`
    CHECK(near(at("translation 10 0 0 scale 2 2 2"), {10, 0, 0, 12, 2, 2}));                 // scale first, then move
    CHECK(near(at("scale 2 1 1 scaleOrientation 0 0 1 1.5707963"), {0, 0, 0, 1, 2, 1}));     // scaling along a turned x axis
    CHECK(near(wrlBox("Transform { translation 1 0 0 children [ Transform { scale 2 2 2 children [ " + vrmlShape(cube) + " ] } ] }"), {1, 0, 0, 3, 2, 2}));
    CHECK(near(wrlBox("Group { children [ " + vrmlShape(cube) + " Transform { translation 0 0 5 children " + vrmlShape(cube) + " } ] }"), {0, 0, 0, 1, 1, 6}));
    // Switch draws its chosen child only (none by default), LOD its first level.
    CHECK(near(wrlBox("Switch { whichChoice 1 choice [ " + vrmlShape(cube) + " Transform { translation 0 0 5 children " + vrmlShape(cube) + " } ] }"), {0, 0, 5, 1, 1, 6}));
    CHECK(fails(".wrl", bytesOf(vrmlDoc("Switch { choice [ " + vrmlShape(cube) + " ] }"))));
    CHECK(near(wrlBox("LOD { range [ 10 ] level [ " + vrmlShape(cube) + " Transform { translation 0 0 5 children " + vrmlShape(cube) + " } ] }"), {0, 0, 0, 1, 1, 1}));
}

EVE_TEST(mesh_vrml_def_use_and_sharing) {
    if (!extra3D()) return;
    const auto cube = boxSolid(1, 1, 1);
    const auto text = vrmlDoc("DEF BOX Shape { geometry IndexedFaceSet { coord DEF P Coordinate { point [ " + pointsText(cube, ", ") +
                              "] } coordIndex [ " + polygonsText(cube, ", ") + "] } }\n"
                              "Transform { translation 5 0 0 children [ USE BOX ] }\n"
                              "Transform { translation -5 0 0 children [ Shape { geometry IndexedFaceSet { coord USE P coordIndex [ 0 1 3 2 -1 ] } } ] }\n");
    const auto p = info(".wrl", bytesOf(text));
    CHECK(p.triangles == 12 + 12 + 2 && near(boxOf(p), {-5, 0, 0, 6, 1, 1}));
    // An exponential fan-out of USE is cut by the budget instead of drawing 2^30 shapes.
    std::string fan = "DEF L0 Shape { geometry IndexedFaceSet { coord Coordinate { point [ 0 0 0, 1 0 0, 0 1 0 ] } coordIndex [ 0 1 2 -1 ] } }\n";
    for (int i = 1; i <= 30; ++i) fan += std::format("DEF L{0} Group {{ children [ USE L{1}, USE L{1} ] }}\n", i, i - 1);
    const auto start = std::chrono::steady_clock::now();
    auto doc = open(".wrl", bytesOf(vrmlDoc(fan)));
    const auto bounded = doc.handler->read_properties(doc);
    CHECK(bounded && bounded->triangles > 0 && bounded->triangles <= 100'000);
    CHECK(seconds(start) < 30);
    // A node cannot use itself, nor a node that is still open.
    CHECK(fails(".wrl", bytesOf(vrmlDoc("DEF A Group { children [ USE A ] }\n"))));
    CHECK(triangleCount(".wrl", vrmlDoc("DEF A Group { children [ USE A " + vrmlShape(cube) + " ] }\n")) == 12);
}

EVE_TEST(mesh_vrml_primitives_are_tessellated) {
    if (!extra3D()) return;
    struct Case {
        const char* node;
        Box6 box;
        size_t triangles;
    };
    const Case cases[] = {
        {"Box { size 2 3 4 }", {-1, -1.5f, -2, 1, 1.5f, 2}, 12},
        {"Box { }", {-1, -1, -1, 1, 1, 1}, 12},
        {"Sphere { radius 2 }", {-2, -2, -2, 2, 2, 2}, 40},
        {"Cone { bottomRadius 1 height 2 }", {-1, -1, -1, 1, 1, 1}, 20},
        {"Cylinder { radius 1 height 2 }", {-1, -1, -1, 1, 1, 1}, 20},
    };
    for (const auto& c : cases) {
        const auto file = bytesOf(vrmlDoc(std::string("Shape { appearance Appearance { material Material { diffuseColor 0.8 0.5 0.1 } } geometry ") + c.node + " }"));
        const auto p = info(".wrl", file);
        require(p.triangles >= c.triangles && near(boxOf(p), c.box, 2e-3f), c.node);
        const auto image = render(".wrl", file, 128);
        require(solidShape(image).area > 800 && colors(image, 64) >= 6, std::string(c.node) + ": render");
    }
}

EVE_TEST(mesh_vrml_x3d_geometry_nodes) {
    if (!extra3D()) return;
    const std::string header = "#X3D V3.0 utf8\nPROFILE Interchange\n";
    const auto shape = [&](std::string_view geometry) { return header + "Shape { geometry " + std::string(geometry) + " }\n"; };
    const std::string q(kQuad);
    CHECK(triangleCount(".x3d", shape("IndexedTriangleSet { index [ 0 1 2 2 1 3 ] coord " + q + " }")) == 2);
    CHECK(triangleCount(".x3d", shape("IndexedTriangleStripSet { index [ 0 1 2 3 -1 ] coord " + q + " }")) == 2);
    CHECK(triangleCount(".x3d", shape("IndexedTriangleFanSet { index [ 0 1 3 2 -1 ] coord " + q + " }")) == 2);
    CHECK(triangleCount(".x3d", shape("IndexedQuadSet { index [ 0 1 3 2 ] coord " + q + " }")) == 2);
    CHECK(triangleCount(".x3d", shape("TriangleSet { coord Coordinate { point [ 0 0 0, 2 0 0, 0 2 0, 2 0 0, 2 2 0, 0 2 0 ] } }")) == 2);
    CHECK(triangleCount(".x3d", shape("QuadSet { coord Coordinate { point [ 0 0 0, 2 0 0, 2 2 0, 0 2 0 ] } }")) == 2);
    CHECK(triangleCount(".x3d", shape("TriangleStripSet { stripCount [ 4 ] coord " + q + " }")) == 2);
    CHECK(triangleCount(".x3d", shape("TriangleFanSet { fanCount [ 4 ] coord Coordinate { point [ 0 0 0, 2 0 0, 2 2 0, 0 2 0 ] } }")) == 2);
    CHECK(triangleCount(".x3d", shape("ElevationGrid { xDimension 3 zDimension 3 xSpacing 1 zSpacing 1 height [ 0 0 0 0 1 0 0 0 0 ] }")) == 8);
    // Polygons are triangulated, concave ones too: an L shape of area 3 becomes four triangles.
    const auto ell = header + "Shape { geometry IndexedFaceSet { coord Coordinate { point [ 0 0 0, 2 0 0, 2 1 0, 1 1 0, 1 2 0, 0 2 0 ] } coordIndex [ 0 1 2 3 4 5 -1 ] } }\n";
    CHECK(triangleCount(".x3d", ell) == 4);
    const auto image = render(".x3d", bytesOf(ell), 128);
    CHECK(solidShape(image).area > 800);
}

EVE_TEST(mesh_vrml_gzip_and_old_dialects) {
    if (!extra3D()) return;
    const auto cube = boxSolid(1, 1, 1);
    CHECK(trianglesIn(".wrl", gzip(vrmlOf(cube))) == 12);
    // VRML 1.0: a state machine. Separator scopes a Translation, and Coordinate3 feeds the next faces.
    const std::string set = "Coordinate3 { point [ " + pointsText(cube, ", ") + "] } IndexedFaceSet { coordIndex [ " + polygonsText(cube, ", ") + "] }\n";
    const auto v1 = bytesOf("#VRML V1.0 ascii\nSeparator {\n Separator { Translation { translation 10 0 0 } " + set + " }\n Separator { " + set + " }\n}\n");
    CHECK(trianglesIn(".wrl", v1) == 24);
    CHECK(near(bbox(".wrl", v1), {0, 0, 0, 11, 1, 1}));
    // Group does not scope anything: the translation leaks to the next sibling.
    const auto leak = bytesOf("#VRML V1.0 ascii\nSeparator {\n Group { Translation { translation 10 0 0 } }\n " + set + "}\n");
    CHECK(trianglesIn(".wrl", leak) == 12);
    CHECK(near(bbox(".wrl", leak), {10, 0, 0, 11, 1, 1}));
    // Comments and commas are whitespace; a BOM is ignored.
    const auto odd = bytesOf("\xEF\xBB\xBF#VRML V2.0 utf8\n# comment [ ] { }\nShape { # another\n geometry Box { size 1,1,1 } }\n");
    CHECK(trianglesIn(".wrl", odd) == 12);
}

EVE_TEST(mesh_x3d_xml_encoding) {
    if (!extra3D()) return;
    const std::string head = R"(<meta name="title" content="Tripod"/><meta name="generator" content="eve-tests"/>)";
    const std::string scene = R"(<Transform translation="1 0 0"><Shape DEF="S"><IndexedFaceSet coordIndex="0 1 3 2 -1"><Coordinate point="0 0 0, 1 0 0, 0 1 0, 1 1 0"/></IndexedFaceSet></Shape></Transform>)"
                              R"(<Transform translation="-4 0 0"><Shape USE="S"/></Transform>)";
    const auto p = info(".x3d", bytesOf(x3dText(scene, head)));
    CHECK(p.triangles == 4 && near(boxOf(p), {-4, 0, 0, 2, 1, 0}));
    CHECK(detail(p, L"Title") == L"Tripod" && detail(p, L"Generator") == L"eve-tests");
    CHECK(triangleCount(".x3d", x3dText(R"(<Shape><Box size="2 2 2"/></Shape>)")) == 12);
    CHECK(triangleCount(".x3d", x3dText(R"(<Shape><Sphere radius="1"/></Shape>)")) >= 40);
    CHECK(triangleCount(".x3d", x3dText(R"(<Shape><IndexedTriangleSet index="0 1 2 2 1 3"><Coordinate point="0 0 0 2 0 0 0 2 0 2 2 0"/></IndexedTriangleSet></Shape>)")) == 2);
    CHECK(triangleCount(".x3d", x3dText(R"(<Shape><TriangleSet><Coordinate point="0 0 0 1 0 0 0 1 0"/></TriangleSet></Shape>)")) == 1);
    // Groups, a DEF'd Coordinate reused by a second set, and a Switch.
    const auto shared = x3dText(R"(<Group><Shape><IndexedFaceSet coordIndex="0 1 3 2 -1"><Coordinate DEF="C" point="0 0 0, 1 0 0, 0 1 0, 1 1 0"/></IndexedFaceSet></Shape>)"
                                R"(<Shape><IndexedFaceSet coordIndex="0 1 2 -1"><Coordinate USE="C"/></IndexedFaceSet></Shape></Group>)");
    CHECK(triangleCount(".x3d", shared) == 3);
    CHECK(triangleCount(".x3d", x3dText(R"(<Switch whichChoice="0"><Shape><Box/></Shape><Shape><Sphere/></Shape></Switch>)")) == 12);
    // Attribute values may be single-quoted and entities are decoded in titles.
    const auto quoted = x3dText("<Shape><Box size='1 1 1'/></Shape>", R"(<meta name='title' content='A &amp; B'/>)");
    const auto q = info(".x3d", bytesOf(quoted));
    CHECK(q.triangles == 12 && detail(q, L"Title") == L"A & B");
}

// ---- The same models through every format -----------------------------------------------------------------------------
namespace {
Solid mirrored(Solid s) {                       // x -> -x: a different, left-handed model (the winding is left alone)
    for (auto& v : s.p) v.x = -v.x;
    return s;
}
}

EVE_TEST(mesh_every_format_reports_the_same_model) {
    if (!extra3D()) return;
    for (const auto& solid : {boxSolid(1, 2, 3), tetraSolid(), pyramidSolid(), torusSolid(10, 6)})
        for (const auto& v : variants()) {
            const auto what = v.name + " / " + std::to_string(solid.p.size()) + " vertices";
            const auto p = info(v.ext, v.make(v.frame(solid)));
            const size_t triangles = trianglesOf(solid).size();
            require(p.triangles == triangles, what + ": triangles");
            require(p.vertices == (v.soup ? 3 * triangles : solid.p.size()), what + ": vertices");
            require(near(boxOf(p), boundsOf(v.frame(solid))), what + ": bounding box");
            require(p.comment.contains(L"vertices") && p.comment.contains(L"bbox"), what + ": summary");
        }
}

EVE_TEST(mesh_every_format_draws_the_same_upright_picture) {
    if (!extra3D()) return;
    const auto solid = tripodSolid();
    const auto reference = render(".amf", bytesOf(amfOf(solid)), 160);
    CHECK(solidShape(reference).area > 2000);
    for (const auto& v : variants()) {
        const double d = difference(render(v.ext, v.make(v.frame(solid)), 160), reference);
        require(d < 0.005, v.name + ": " + std::to_string(d * 100) + " % of the pixels differ from the Z-up reference");
    }
    // The reference is asymmetrical, so the test would notice a mirror, a half turn or a lying model.
    for (const auto& other : {upsideDown(solid), mirrored(solid), yUp(solid), xUp(solid)})
        CHECK(difference(render(".amf", bytesOf(amfOf(other)), 160), reference) > 0.03);
}

EVE_TEST(mesh_every_format_stands_on_its_base) {
    if (!extra3D()) return;
    auto spire = pyramidSolid();                // slender: the mass of its silhouette sits well below the middle
    for (auto& v : spire.p) v.z *= 2.5f;
    const auto tall = boxSolid(1, 1, 3);
    for (const auto& v : variants()) {
        const auto up = solidShape(render(v.ext, v.make(v.frame(spire)), 160));
        const auto down = solidShape(render(v.ext, v.make(v.frame(upsideDown(spire))), 160));
        require(up.heaviness() > 0.56 && down.heaviness() < 0.44,
                v.name + ": spire heaviness " + std::to_string(up.heaviness()) + " / " + std::to_string(down.heaviness()));
        const auto column = solidShape(render(v.ext, v.make(v.frame(tall)), 160));
        require(column.height() > 1.6 * column.width(), v.name + ": a tall box is taller than wide");
    }
}

EVE_TEST(mesh_every_format_renders_shaded_pictures) {
    if (!extra3D()) return;
    const auto solid = torusSolid();
    for (const auto& v : variants()) {
        const auto file = v.make(v.frame(solid));
        for (const bool preview : {false, true}) {
            const auto image = render(v.ext, file, 160, preview);
            validate(image, 160);
            const auto body = solidShape(image);
            require(colors(image, 64) >= 40, v.name + ": shaded, not flat");
            require(body.area > 3000 && body.width() > 60 && body.height() > 40, v.name + ": the model fills the picture");
            require(body.left >= 2 && body.top >= 2 && body.right + 3 <= image.width && body.bottom + 3 <= image.height, v.name + ": a margin is left");
        }
    }
}

EVE_TEST(mesh_extra_formats_are_robust_to_damage) {
    if (!extra3D()) return;
    const auto solid = torusSolid(8, 5);
    for (const auto& v : variants()) fuzz(v.ext, v.make(v.frame(solid)), 24, 11);
    // Text formats also break in the middle of their structure: every few structure characters becomes a blank.
    const std::pair<std::string, std::string> texts[] = {
        {".amf", amfOf(solid)}, {".dae", daeOf(solid, "Y_UP", "polylist")}, {".wrl", vrmlOf(solid)}, {".x3d", x3dOf(solid)},
        {".x3d", classicX3dOf(solid)}, {".gltf", gltfOf(solid, {.uri = "data"}).json},
    };
    for (const auto& [ext, text] : texts) {
        fuzz(ext, bytesOf(text), 48, 3);
        for (const char c : {'<', '>', '"', '[', ']', '{', '}', ',', '='})
            for (size_t first = 0; first < 5; ++first) {
                auto copy = text;
                size_t seen = 0;
                for (size_t at = copy.find(c); at != std::string::npos; at = copy.find(c, at + 1))
                    if (seen++ % 5 == first) copy[at] = ' ';
                auto stream = IByteStream::fromMemory(bytesOf(copy));
                CHECK(stream);
                const auto start = std::chrono::steady_clock::now();
                if (auto doc = HandlerRegistry{}.open(ext, *stream)) {
                    (void)doc->handler->read_properties(*doc);
                    (void)doc->handler->render_preview(*doc, 96);
                }
                require(seconds(start) < 3, ext + ": damaged '" + std::string(1, c) + "' took too long");
            }
    }
}

EVE_TEST(mesh_extensions_are_wired) {
    if (!extra3D()) return;
    const HandlerRegistry registry;
    for (const auto ext : groups::model3DExtra) {
        const auto* handler = registry.lookup(ext);
        require(handler && handler->name() == "Model3DExtraHandler", std::string(ext) + ": handler");
        CHECK(!HandlerRegistry::blocked(ext) && !HandlerRegistry::previewOnly(ext));
    }
    // The legacy formats stay with their own handler.
    for (const auto ext : {".stl", ".obj", ".ply", ".off", ".3mf"}) {
        const auto* handler = registry.lookup(ext);
        require(handler && handler->name() != "Model3DExtraHandler", std::string(ext) + ": legacy handler");
    }
}

EVE_TEST(mesh_sniffers_reject_foreign_content) {
    if (!extra3D()) return;
    const auto glb = glbOf(boxSolid(1, 1, 1));
    CHECK(!refused(".glb", glb) && !refused(".vrm", glb) && !refused(".gltf", glb));
    auto broken = glb;
    broken[0] = std::byte{'X'};
    CHECK(refused(".glb", broken));                                              // magic
    broken = glb;
    put(broken, 4, 1);
    CHECK(refused(".glb", broken));                                              // version 1
    broken = glb;
    std::memcpy(broken.data() + 16, "BIN\0", 4);
    CHECK(refused(".glb", broken));                                              // the first chunk must be the JSON
    CHECK(refused(".glb", bytesOf(R"({"hello":"world"})")) && refused(".gltf", bytesOf("[1,2,3]")));
    CHECK(refused(".gltf", bytesOf("plain text")) && refused(".gltf", bytesOf(" ")) && refused(".vrm", bytesOf("glTF")));
    CHECK(!refused(".gltf", bytesOf(R"({"asset":{"version":"2.0"}})")) && !refused(".gltf", bytesOf("\xEF\xBB\xBF \r\n{\"meshes\":[]}")));

    const auto dae = daeOf(boxSolid(1, 1, 1));
    CHECK(!refused(".dae", bytesOf(dae)) && !refused(".dae", bytesOf("\xEF\xBB\xBF" + dae)));
    CHECK(refused(".dae", bytesOf(amfOf(boxSolid(1, 1, 1)))) && refused(".dae", bytesOf("<html><body/></html>")));
    CHECK(refused(".dae", bytesOf(vrmlOf(boxSolid(1, 1, 1)))));

    CHECK(!refused(".wrl", bytesOf(vrmlOf(boxSolid(1, 1, 1)))) && !refused(".wrl", gzip(vrmlOf(boxSolid(1, 1, 1)))));
    CHECK(!refused(".x3d", bytesOf(x3dOf(boxSolid(1, 1, 1)))) && !refused(".x3d", bytesOf(classicX3dOf(boxSolid(1, 1, 1)))));
    CHECK(!refused(".wrl", gzip(x3dOf(boxSolid(1, 1, 1)))));
    CHECK(refused(".wrl", bytesOf("solid cube\nendsolid cube\n")) && refused(".wrl", gzip("just some text")));
    CHECK(refused(".x3d", bytesOf("<COLLADA/>")) && refused(".x3d", bytesOf(R"({"asset":{}})")) && refused(".wrl", bytesOf(" ")));
}

EVE_TEST(mesh_french_labels_of_the_extra_formats) {
    const auto french = take(Language::parse("fr"));
    const std::pair<std::wstring_view, std::wstring_view> pairs[] = {
        {L"Invalid glTF or GLB file", L"Fichier glTF ou GLB non valide"},
        {L"Invalid or unsupported AMF file", L"Fichier AMF non valide ou non pris en charge"},
        {L"Invalid or unsupported Collada file", L"Fichier Collada non valide ou non pris en charge"},
        {L"Invalid or unsupported VRML or X3D file", L"Fichier VRML ou X3D non valide ou non pris en charge"},
        {L"External buffer not loaded: bounding box shown", L"Tampon externe non chargé : boîte englobante affichée"},
        {L"Up axis", L"Axe vertical"}, {L"Materials", L"Matériaux"}, {L"Nodes", L"Nœuds"}, {L"Meshes", L"Maillages"},
        {L"Units", L"Unités"}, {L"Geometry", L"Géométrie"},
    };
    for (const auto& [english, expected] : pairs) CHECK(french.text(english) == expected);
    CHECK(french.text(L"Compressed geometry (Draco or meshopt): bounding box shown").contains(L"Draco"));
    CHECK(french.text(L"Some geometry is too large or unsupported and is not drawn") != L"Some geometry is too large or unsupported and is not drawn");
    if (!extra3D()) return;

    const auto frenchInfo = [](const std::string& ext, Bytes data) {
        auto doc = openFrench(ext, data);
        return take(doc.handler->read_properties(doc));
    };
    const auto cube = boxSolid(1, 1, 1);
    for (const auto& v : variants()) {
        const auto p = frenchInfo(v.ext, v.make(v.frame(cube)));
        require(p.comment.contains(L"sommets") && p.comment.contains(L"boîte englobante") && p.triangles == 12, v.name + ": French summary");
    }
    auto p = frenchInfo(".dae", bytesOf(daeOf(cube, "Y_UP")));
    CHECK(detail(p, frenchLabel(L"Author")) == L"Tester" && detail(p, frenchLabel(L"Generator")) == L"eve-tests" && detail(p, L"Unités") == L"meter");
    CHECK(detail(p, L"Axe vertical") == L"Y_UP");
    p = frenchInfo(".amf", bytesOf(amfOf(cube)));
    CHECK(detail(p, L"Unités") == L"millimeter");
    p = frenchInfo(".wrl", bytesOf(vrmlOf(cube)));
    CHECK(detail(p, L"Unités") == L"meter" && detail(p, L"Axe vertical") == L"Y_UP");
    p = frenchInfo(".glb", glbOf(cube, {.primitive = R"(,"extensions":{"KHR_draco_mesh_compression":{}})"}));
    CHECK(detail(p, L"Remarque").contains(L"Draco") && detail(p, L"Remarque").contains(L"boîte englobante"));
}

// @@TESTS@@
