#pragma once
#include "harness.h"
#include <bit>
#include <cmath>
#include <cwchar>

// Fixtures for the scene-graph tests (FBX, USD, USDZ): small writers that produce the files the handler must decode.
// Everything goes through the public handler interface; the internal readers are compiled out of some builds.
namespace tests::scene {

// The scene group is compiled out when ENABLE_EXTRA_3D is OFF; the tests then have nothing to check.
inline bool available() { return HandlerRegistry{}.lookup(".fbx") != nullptr; }

// The sentences of the "Note" rows.
namespace note {
inline constexpr std::wstring_view noGeometry = L"No mesh or shape found", noLayer = L"The package has no USD layer",
    version = L"Unsupported file version", encoding = L"Geometry encoding not supported",
    tooLarge = L"Part of the scene is over the size limits", damaged = L"Some data is damaged or truncated",
    partial = L"Reading stopped at a size or time limit", references = L"References and variants are not followed",
    simplified = L"The drawing is simplified";
}

// CHECK with a message that says which loop iteration failed.
inline void expect(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}

// What the handler reported, one detail per line, for failure messages.
inline std::string show(const Properties& p) {
    std::string out = std::format("{} vertices, {} triangles", p.vertices, p.triangles);
    for (const auto& [name, value] : p.details) out += "\n  " + narrow(name) + " = " + narrow(value);
    return out;
}

inline Properties inspect(std::string ext, Bytes data) {
    auto doc = openEnglish(std::move(ext), data);
    return take(doc.handler->read_properties(doc));
}
inline Properties inspect(std::string ext, std::string_view text) { return inspect(std::move(ext), bytes(text)); }

// The value of the first detail with this label, empty when there is none.
inline std::wstring row(const Properties& p, std::wstring_view label) {
    for (const auto& [name, value] : p.details)
        if (name == label) return value;
    return {};
}
inline bool hasNote(const Properties& p, std::wstring_view sentence) {
    for (const auto& [name, value] : p.details)
        if (name == L"Note" && value == sentence) return true;
    return false;
}
inline bool noNotes(const Properties& p) {
    return std::ranges::none_of(p.details, [](const auto& detail) { return detail.first == L"Note"; });
}
inline bool approx(double a, double b, double tolerance = 2e-3) { return std::abs(a - b) <= tolerance; }

// The size of the bounding box along the source axes, NaN when there is none.
inline std::array<double, 3> extent(const Properties& p) {
    double x = NAN, y = NAN, z = NAN;
    const auto text = row(p, L"Bounding box");
    (void)swscanf_s(text.c_str(), L"X %lf \u00d7 Y %lf \u00d7 Z %lf", &x, &y, &z);
    return {x, y, z};
}
inline bool hasExtent(const Properties& p, double x, double y, double z) {
    const auto e = extent(p);
    return approx(e[0], x) && approx(e[1], y) && approx(e[2], z);
}

inline Bitmap thumbnail(std::string ext, Bytes data, UINT side = 96) {
    auto doc = open(std::move(ext), data);
    return take(doc.handler->render_thumbnail(doc, side));
}
inline Bitmap thumbnail(std::string ext, std::string_view text, UINT side = 96) {
    return thumbnail(std::move(ext), bytes(text), side);
}
// Whether the registry accepts the content for this extension (the probe and the open succeed).
inline bool opens(const std::string& ext, Bytes data) {
    auto stream = IByteStream::fromMemory(data);
    return stream && HandlerRegistry{}.open(ext, *stream).has_value();
}
inline bool opens(const std::string& ext, std::string_view text) { return opens(ext, bytes(text)); }
inline bool sameBits(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height &&
           std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}

// Opens damaged input the way the Shell would and draws everything it can; only crashes and hangs are failures.
// Returns the properties when the content was accepted at all.
inline std::optional<Properties> survive(const std::string& ext, Bytes data) {
    const auto start = std::chrono::steady_clock::now();
    std::optional<Properties> found;
    try {
        if (auto stream = IByteStream::fromMemory(data)) {
            if (auto doc = HandlerRegistry{}.open(ext, *stream)) {
                doc->language = take(Language::parse("en"));
                if (auto p = doc->handler->read_properties(*doc)) found = std::move(*p);
                (void)doc->handler->render_thumbnail(*doc, 64);
                (void)doc->handler->render_preview(*doc, 128);
            }
        }
    } catch (const std::exception&) {
    }
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
    return found;
}
// Cuts `data` at every sixteenth of its length and at a few bytes short of the end.
inline void survive_truncation(const std::string& ext, const Buffer& data) {
    for (size_t i = 0; i <= 16; ++i) (void)survive(ext, Bytes(data).first(data.size() * i / 16));
    for (size_t cut : {size_t{1}, size_t{2}, size_t{7}, size_t{13}})
        if (data.size() > cut) (void)survive(ext, Bytes(data).first(data.size() - cut));
}

// Overwrites a few 4- or 8-byte fields with extreme values: sizes, counts and offsets are where readers go wrong.
inline void fuzzFields(const std::string& ext, Bytes sample, int rounds, uint32_t seed) {
    static constexpr uint64_t extremes[] = {0, 1, 2, 3, 15, 16, 255, 256, 0x7FFF, 0xFFFF, 0x7FFFFFFF, 0x80000000,
                                            0xFFFFFFFF, 0x100000000, 0x7FFFFFFFFFFFFFFF, 0xFFFFFFFFFFFFFFFF};
    std::mt19937 rng(seed);
    for (int i = 0; i < rounds; ++i) {
        Buffer mutated(sample.begin(), sample.end());
        for (auto k = 1 + rng() % 3; k--;) {
            const size_t width = (rng() & 1) ? 8 : 4;
            if (mutated.size() < width) break;
            const size_t at = rng() % (mutated.size() - width + 1);
            uint64_t value = extremes[rng() % std::size(extremes)];
            if (rng() % 4 == 0) value = mutated.size() + rng() % 5;      // around the end of the file
            put(mutated, at, value, width);
        }
        (void)survive(ext, mutated);
    }
}

// A stream that claims a huge size and only hands out zeros after the first bytes; counts what it was asked for.
struct HugeStream final : IByteStream {
    Buffer head;
    uint64_t length;
    mutable uint64_t requested = 0;
    HugeStream(Buffer h, uint64_t n) : head(std::move(h)), length(n) {}
    uint64_t size() const override { return length; }
    Result<Buffer> read(uint64_t offset, size_t count) const override {
        if (offset >= length) return Buffer{};
        count = static_cast<size_t>(std::min<uint64_t>(count, length - offset));
        requested += count;
        Buffer out(count);
        for (size_t i = 0; i < count && offset + i < head.size(); ++i) out[i] = head[static_cast<size_t>(offset) + i];
        return out;
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};

// ---- Geometry --------------------------------------------------------------------------------------------------
struct Vec {
    double x = 0, y = 0, z = 0;
};
struct Poly {
    std::vector<double> points;                 // x, y, z per vertex
    std::vector<std::vector<int>> faces;
};

// 8 vertices and 6 quads, centred on `c`; vertex i sits at +x when bit 0 is set, +y for bit 1, +z for bit 2.
inline Poly box(double sx, double sy, double sz, Vec c = {}) {
    Poly p;
    for (int i = 0; i < 8; ++i) {
        p.points.push_back(c.x + (i & 1 ? sx : -sx) / 2);
        p.points.push_back(c.y + (i & 2 ? sy : -sy) / 2);
        p.points.push_back(c.z + (i & 4 ? sz : -sz) / 2);
    }
    p.faces = {{1, 3, 7, 5}, {0, 4, 6, 2}, {2, 6, 7, 3}, {0, 1, 5, 4}, {4, 5, 7, 6}, {0, 2, 3, 1}};
    return p;
}
// n x n quads in the XY plane, 1 unit apart.
inline Poly grid(int n) {
    Poly p;
    for (int j = 0; j <= n; ++j)
        for (int i = 0; i <= n; ++i) p.points.insert(p.points.end(), {double(i), double(j), 0.0});
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const int a = j * (n + 1) + i;
            p.faces.push_back({a, a + 1, a + n + 2, a + n + 1});
        }
    return p;
}
// The same polygons with the coordinates permuted the way a Y-up or X-up file authors a Z-up model.
inline Poly authoredUp(Poly p, char up) {
    for (size_t i = 0; i + 2 < p.points.size(); i += 3) {
        const double x = p.points[i], y = p.points[i + 1], z = p.points[i + 2];
        if (up == 'Y') std::tie(p.points[i], p.points[i + 1], p.points[i + 2]) = std::tuple{y, z, x};
        if (up == 'X') std::tie(p.points[i], p.points[i + 1], p.points[i + 2]) = std::tuple{z, x, y};
    }
    return p;
}

// ---- FBX -------------------------------------------------------------------------------------------------------
struct FbxStyle {
    uint32_t version = 7400;        // 7500 and later use 64-bit record headers
    bool big = false;               // big-endian numbers
    bool zlib = false;              // arrays are deflated
};
struct FbxNode {
    std::string name;
    std::vector<Buffer> props;
    std::vector<FbxNode> kids;
};

inline Buffer zlibPack(Bytes data) {
    size_t n = 0;
    void* p = tdefl_compress_mem_to_heap(data.data(), data.size(), &n, tdefl_create_comp_flags_from_zip_params(6, 1, 0));
    CHECK(p);
    auto release = wil::scope_exit([&] { mz_free(p); });
    return {static_cast<std::byte*>(p), static_cast<std::byte*>(p) + n};
}

inline void fbxNumber(Buffer& out, uint64_t value, size_t size, bool big) {
    const size_t at = out.size();
    out.resize(at + size);
    if (big) putBE(out, at, value, size);
    else put(out, at, value, size);
}
inline Buffer fbxScalar(const FbxStyle& s, char type, uint64_t bits, size_t size) {
    Buffer b{static_cast<std::byte>(type)};
    fbxNumber(b, bits, size, s.big);
    return b;
}
inline Buffer fbxInt(const FbxStyle& s, int32_t v) { return fbxScalar(s, 'I', static_cast<uint32_t>(v), 4); }
inline Buffer fbxLong(const FbxStyle& s, int64_t v) { return fbxScalar(s, 'L', static_cast<uint64_t>(v), 8); }
inline Buffer fbxReal(const FbxStyle& s, double v) { return fbxScalar(s, 'D', std::bit_cast<uint64_t>(v), 8); }
inline Buffer fbxText(const FbxStyle& s, std::string_view text) {
    Buffer b{std::byte{'S'}};
    fbxNumber(b, text.size(), 4, s.big);
    const auto raw = bytes(text);
    b.insert(b.end(), raw.begin(), raw.end());
    return b;
}
// An array property. `count` is what the header declares and `elements` what follows it in the file's byte order;
// `encoding` -1 follows the style, 0 stores the elements as they are, 1 deflates them, anything else is written as is.
inline Buffer fbxPacked(const FbxStyle& s, char type, uint64_t count, Bytes elements, int encoding = -1) {
    const auto mode = encoding < 0 ? (s.zlib ? 1u : 0u) : static_cast<uint32_t>(encoding);
    const Buffer packed = mode == 1 ? zlibPack(elements) : Buffer(elements.begin(), elements.end());
    Buffer b{static_cast<std::byte>(type)};
    fbxNumber(b, count, 4, s.big);
    fbxNumber(b, mode, 4, s.big);
    fbxNumber(b, packed.size(), 4, s.big);
    b.insert(b.end(), packed.begin(), packed.end());
    return b;
}
inline Buffer fbxDoubles(const FbxStyle& s, const std::vector<double>& values, int encoding = -1) {
    Buffer raw;
    for (const double v : values) fbxNumber(raw, std::bit_cast<uint64_t>(v), 8, s.big);
    return fbxPacked(s, 'd', values.size(), raw, encoding);
}
inline Buffer fbxInts(const FbxStyle& s, const std::vector<int32_t>& values, int encoding = -1) {
    Buffer raw;
    for (const int32_t v : values) fbxNumber(raw, static_cast<uint32_t>(v), 4, s.big);
    return fbxPacked(s, 'i', values.size(), raw, encoding);
}

inline void fbxWrite(Buffer& out, const FbxNode& node, const FbxStyle& s) {
    const size_t width = s.version >= 7500 ? 8 : 4, header = out.size();
    out.resize(header + 3 * width + 1 + node.name.size());
    out[header + 3 * width] = static_cast<std::byte>(node.name.size());
    if (!node.name.empty()) std::memcpy(out.data() + header + 3 * width + 1, node.name.data(), node.name.size());
    const size_t listAt = out.size();
    for (const auto& p : node.props) out.insert(out.end(), p.begin(), p.end());
    const uint64_t listSize = out.size() - listAt;
    if (!node.kids.empty()) {
        for (const auto& kid : node.kids) fbxWrite(out, kid, s);
        out.resize(out.size() + 3 * width + 1);     // the NULL record that closes the list
    }
    const auto set = [&](size_t i, uint64_t v) {
        if (s.big) putBE(out, header + i * width, v, width);
        else put(out, header + i * width, v, width);
    };
    set(0, out.size());
    set(1, node.props.size());
    set(2, listSize);
}
inline Buffer fbxFile(const FbxStyle& s, const std::vector<FbxNode>& top) {
    Buffer out(27);
    std::memcpy(out.data(), "Kaydara FBX Binary  \0\x1a", 22);
    out[22] = static_cast<std::byte>(s.big ? 1 : 0);
    if (s.big) putBE(out, 23, s.version, 4);
    else put(out, 23, s.version, 4);
    for (const auto& node : top) fbxWrite(out, node, s);
    out.resize(out.size() + (s.version >= 7500 ? 25 : 13));
    return out;
}

// What the FBX writers below describe: geometries, the models that carry them, and the scene settings.
struct FbxGeometry {
    int64_t id = 100;
    Poly shape;
    std::optional<std::vector<int32_t>> indices;    // replaces the polygons of the shape
};
struct FbxModel {
    int64_t id = 200;
    Vec t, r, s{1, 1, 1}, pre;
    bool hasPre = false;
    int order = -1;                             // RotationOrder, written when it is 0 or more
    std::vector<int64_t> geometries;            // geometries connected to this model
    int64_t parent = 0;                         // 0: the scene root
};
struct FbxScene {
    FbxStyle style;
    std::vector<FbxGeometry> geometries;
    std::vector<FbxModel> models;
    std::optional<int> up;                      // GlobalSettings UpAxis: 0 = X, 1 = Y, 2 = Z
    std::optional<double> unit;                 // UnitScaleFactor, in centimetres
    std::string creator = "EVE test";
    std::string application, applicationVersion;
    int materials = 0, textures = 0;
    std::vector<std::pair<int64_t, int64_t>> links;     // extra "OO" connections: child, parent
};
// One box, one model.
inline FbxScene fbxBox(double sx = 2, double sy = 2, double sz = 2) {
    FbxScene c;
    c.geometries.push_back({100, box(sx, sy, sz)});
    c.models.push_back({.id = 200, .geometries = {100}});
    return c;
}

// The index list of an FBX mesh: the last index of each polygon is stored as ~index.
inline std::vector<int32_t> fbxPolygons(const Poly& p) {
    std::vector<int32_t> out;
    for (const auto& face : p.faces)
        for (size_t i = 0; i < face.size(); ++i) out.push_back(i + 1 == face.size() ? ~face[i] : face[i]);
    return out;
}

inline FbxNode fbxRow(const FbxStyle& s, std::string_view name, std::string_view type, const std::vector<double>& values) {
    FbxNode n{"P", {fbxText(s, name), fbxText(s, type), fbxText(s, ""), fbxText(s, "A")}, {}};
    for (const double v : values)
        n.props.push_back(type == "int" || type == "enum" ? fbxInt(s, static_cast<int32_t>(v)) : fbxReal(s, v));
    return n;
}
inline std::vector<std::pair<std::string, std::vector<double>>> modelRows(const FbxModel& m) {
    std::vector<std::pair<std::string, std::vector<double>>> rows;
    rows.push_back({"Lcl Translation", {m.t.x, m.t.y, m.t.z}});
    rows.push_back({"Lcl Rotation", {m.r.x, m.r.y, m.r.z}});
    rows.push_back({"Lcl Scaling", {m.s.x, m.s.y, m.s.z}});
    if (m.hasPre) rows.push_back({"PreRotation", {m.pre.x, m.pre.y, m.pre.z}});
    if (m.order >= 0) rows.push_back({"RotationOrder", {static_cast<double>(m.order)}});
    return rows;
}

inline std::vector<FbxNode> fbxNodes(const FbxScene& c) {
    const FbxStyle& s = c.style;
    std::vector<FbxNode> top;
    FbxNode header{"FBXHeaderExtension", {}, {}};
    header.kids.push_back({"FBXVersion", {fbxInt(s, static_cast<int32_t>(s.version))}, {}});
    header.kids.push_back({"Creator", {fbxText(s, c.creator)}, {}});
    if (!c.application.empty()) {
        FbxNode info{"SceneInfo", {fbxText(s, "SceneInfo::GlobalInfo"), fbxText(s, "UserData")}, {}};
        FbxNode rows{"Properties70", {}, {}};
        rows.kids.push_back({"P", {fbxText(s, "Original|ApplicationName"), fbxText(s, "KString"), fbxText(s, ""),
                                   fbxText(s, ""), fbxText(s, c.application)}, {}});
        if (!c.applicationVersion.empty())
            rows.kids.push_back({"P", {fbxText(s, "Original|ApplicationVersion"), fbxText(s, "KString"), fbxText(s, ""),
                                       fbxText(s, ""), fbxText(s, c.applicationVersion)}, {}});
        info.kids.push_back(std::move(rows));
        header.kids.push_back(std::move(info));
    }
    top.push_back(std::move(header));

    FbxNode globals{"GlobalSettings", {}, {}};
    globals.kids.push_back({"Version", {fbxInt(s, 1000)}, {}});
    FbxNode settings{"Properties70", {}, {}};
    if (c.up) settings.kids.push_back(fbxRow(s, "UpAxis", "int", {static_cast<double>(*c.up)}));
    if (c.unit) settings.kids.push_back(fbxRow(s, "UnitScaleFactor", "double", {*c.unit}));
    globals.kids.push_back(std::move(settings));
    top.push_back(std::move(globals));

    FbxNode objects{"Objects", {}, {}};
    for (const auto& g : c.geometries) {
        FbxNode node{"Geometry", {fbxLong(s, g.id), fbxText(s, "Geometry::Mesh"), fbxText(s, "Mesh")}, {}};
        node.kids.push_back({"Vertices", {fbxDoubles(s, g.shape.points)}, {}});
        node.kids.push_back({"PolygonVertexIndex", {fbxInts(s, g.indices ? *g.indices : fbxPolygons(g.shape))}, {}});
        objects.kids.push_back(std::move(node));
    }
    for (const auto& m : c.models) {
        FbxNode node{"Model", {fbxLong(s, m.id), fbxText(s, "Model::Node"), fbxText(s, "Mesh")}, {}};
        node.kids.push_back({"Version", {fbxInt(s, 232)}, {}});
        FbxNode rows{"Properties70", {}, {}};
        for (const auto& [name, values] : modelRows(m))
            rows.kids.push_back(fbxRow(s, name, name == "RotationOrder" ? "enum" : name, values));
        node.kids.push_back(std::move(rows));
        objects.kids.push_back(std::move(node));
    }
    for (int i = 0; i < c.materials; ++i)
        objects.kids.push_back({"Material", {fbxLong(s, 300 + i), fbxText(s, "Material::M"), fbxText(s, "")}, {}});
    for (int i = 0; i < c.textures; ++i)
        objects.kids.push_back({"Texture", {fbxLong(s, 400 + i), fbxText(s, "Texture::T"), fbxText(s, "")}, {}});
    top.push_back(std::move(objects));

    FbxNode connections{"Connections", {}, {}};
    const auto link = [&](int64_t child, int64_t parent) {
        connections.kids.push_back({"C", {fbxText(s, "OO"), fbxLong(s, child), fbxLong(s, parent)}, {}});
    };
    for (const auto& m : c.models) {
        link(m.id, m.parent);
        for (const int64_t g : m.geometries) link(g, m.id);
    }
    for (const auto& [child, parent] : c.links) link(child, parent);
    top.push_back(std::move(connections));
    return top;
}
inline Buffer fbxBinary(const FbxScene& c) { return fbxFile(c.style, fbxNodes(c)); }

template<class T> std::string csv(const std::vector<T>& v) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) out += std::format("{}{}", i ? "," : "", v[i]);
    return out;
}

// The same scene as ASCII FBX 7.x.
inline std::string fbxAscii(const FbxScene& c) {
    std::string out = std::format("; FBX {}.{}.0 project file\n; ----\n", c.style.version / 1000, c.style.version % 1000 / 100);
    out += std::format("FBXHeaderExtension:  {{\n\tFBXVersion: {}\n\tCreator: \"{}\"\n", c.style.version, c.creator);
    if (!c.application.empty()) {
        out += "\tSceneInfo: \"SceneInfo::GlobalInfo\", \"UserData\" {\n\t\tProperties70:  {\n";
        out += std::format("\t\t\tP: \"Original|ApplicationName\", \"KString\", \"\", \"\", \"{}\"\n", c.application);
        if (!c.applicationVersion.empty())
            out += std::format("\t\t\tP: \"Original|ApplicationVersion\", \"KString\", \"\", \"\", \"{}\"\n", c.applicationVersion);
        out += "\t\t}\n\t}\n";
    }
    out += "}\nGlobalSettings:  {\n\tVersion: 1000\n\tProperties70:  {\n";
    if (c.up) out += std::format("\t\tP: \"UpAxis\", \"int\", \"Integer\", \"\",{}\n", *c.up);
    if (c.unit) out += std::format("\t\tP: \"UnitScaleFactor\", \"double\", \"Number\", \"\",{}\n", *c.unit);
    out += "\t}\n}\nObjects:  {\n";
    for (const auto& g : c.geometries) {
        out += std::format("\tGeometry: {}, \"Geometry::Mesh\", \"Mesh\" {{\n", g.id);
        out += std::format("\t\tVertices: *{} {{\n\t\t\ta: {}\n\t\t}}\n", g.shape.points.size(), csv(g.shape.points));
        const auto polygons = g.indices ? *g.indices : fbxPolygons(g.shape);
        out += std::format("\t\tPolygonVertexIndex: *{} {{\n\t\t\ta: {}\n\t\t}}\n\t}}\n", polygons.size(), csv(polygons));
    }
    for (const auto& m : c.models) {
        out += std::format("\tModel: {}, \"Model::Node\", \"Mesh\" {{\n\t\tVersion: 232\n\t\tProperties70:  {{\n", m.id);
        for (const auto& [name, values] : modelRows(m)) {
            if (name == "RotationOrder") out += std::format("\t\t\tP: \"{}\", \"enum\", \"\", \"\",{}\n", name, values[0]);
            else out += std::format("\t\t\tP: \"{}\", \"{}\", \"\", \"A\",{}\n", name, name, csv(values));
        }
        out += "\t\t}\n\t}\n";
    }
    for (int i = 0; i < c.materials; ++i) out += std::format("\tMaterial: {}, \"Material::M\", \"\" {{\n\t}}\n", 300 + i);
    for (int i = 0; i < c.textures; ++i) out += std::format("\tTexture: {}, \"Texture::T\", \"\" {{\n\t}}\n", 400 + i);
    out += "}\nConnections:  {\n";
    for (const auto& m : c.models) {
        out += std::format("\tC: \"OO\",{},{}\n", m.id, m.parent);
        for (const int64_t g : m.geometries) out += std::format("\tC: \"OO\",{},{}\n", g, m.id);
    }
    for (const auto& [child, parent] : c.links) out += std::format("\tC: \"OO\",{},{}\n", child, parent);
    out += "}\n";
    return out;
}

// ---- USDA ------------------------------------------------------------------------------------------------------
// The value of a point3f[] attribute: [(x, y, z), ...].
inline std::string usdaPoints(const Poly& p) {
    std::string points;
    for (size_t i = 0; i + 2 < p.points.size(); i += 3)
        points += std::format("{}({}, {}, {})", points.empty() ? "" : ", ", p.points[i], p.points[i + 1], p.points[i + 2]);
    return '[' + points + ']';
}
// The faceVertexCounts and faceVertexIndices attributes of a mesh.
inline std::string usdaFaces(const Poly& p) {
    std::string counts, indices;
    for (const auto& face : p.faces) {
        counts += std::format("{}{}", counts.empty() ? "" : ", ", face.size());
        for (const int i : face) indices += std::format("{}{}", indices.empty() ? "" : ", ", i);
    }
    return std::format("    int[] faceVertexCounts = [{}]\n    int[] faceVertexIndices = [{}]\n", counts, indices);
}
// A Mesh prim; `extra` is added to its body and `metadata` (a parenthesised block) follows its name.
inline std::string usdaMesh(std::string_view name, const Poly& p, std::string_view extra = {}, std::string_view metadata = {}) {
    return std::format("def Mesh \"{}\" {}\n{{\n{}    point3f[] points = {}\n{}}}\n", name, metadata, usdaFaces(p), usdaPoints(p),
                       extra);
}
// A layer with the given metadata lines (upAxis = "Z", ...) and prims.
inline std::string usdaLayer(std::string_view prims, std::string_view metadata = {}) {
    return std::format("#usda 1.0\n(\n{}\n)\n\n{}", metadata, prims);
}

}
