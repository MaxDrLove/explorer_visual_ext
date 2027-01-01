#include "t_scene.h"
#include "t_scene_blobs.h"
#include "mesh.h"

// FBX: binary (every version layout, raw and deflated arrays, both byte orders) and ASCII; transforms, up axis, limits.
namespace {
using namespace tests;
using namespace tests::scene;

std::string describe(const FbxStyle& s) { return std::format("version {} big-endian {} deflated {}", s.version, s.big, s.zlib); }

// Models that all draw the box in `shape`; ids are 200, 201, ... in order.
FbxScene modelsOf(Poly shape, std::vector<FbxModel> models) {
    FbxScene c;
    c.geometries.push_back({100, std::move(shape)});
    int64_t id = 200;
    for (auto& m : models) {
        m.id = id++;
        if (m.geometries.empty()) m.geometries = {100};
        c.models.push_back(std::move(m));
    }
    return c;
}

// A deeply nested list of nodes: the reader must skip it without recursing.
FbxNode deepChain(size_t depth) {
    FbxNode leaf{"Leaf", {}, {}};
    FbxNode node = std::move(leaf);
    for (size_t i = 0; i < depth; ++i) {
        FbxNode parent{"Deep", {}, {}};
        parent.kids.push_back(std::move(node));
        node = std::move(parent);
    }
    return node;
}

// FBX 6.x binary: the mesh lives in the Model, arrays are one scalar property per element, connections use names.
Buffer legacyBinary(const Poly& shape, Vec scale, Vec shift) {
    const FbxStyle s{6100, false, false};
    const auto reals = [&](const std::vector<double>& v) {
        std::vector<Buffer> out;
        for (const double x : v) out.push_back(fbxReal(s, x));
        return out;
    };
    const auto property = [&](std::string_view name, const Vec& v) {
        return FbxNode{"Property", {fbxText(s, name), fbxText(s, name), fbxText(s, "A+"), fbxReal(s, v.x), fbxReal(s, v.y), fbxReal(s, v.z)}, {}};
    };
    std::vector<Buffer> indices;
    for (const int32_t i : fbxPolygons(shape)) indices.push_back(fbxInt(s, i));

    FbxNode cube{"Model", {fbxText(s, "Model::Cube"), fbxText(s, "Mesh")}, {}};
    cube.kids.push_back({"Version", {fbxInt(s, 232)}, {}});
    cube.kids.push_back({"Properties60", {}, {property("Lcl Translation", shift)}});
    cube.kids.push_back({"Vertices", reals(shape.points), {}});
    cube.kids.push_back({"PolygonVertexIndex", indices, {}});
    FbxNode root{"Model", {fbxText(s, "Model::Root"), fbxText(s, "Null")}, {}};
    root.kids.push_back({"Properties60", {}, {property("Lcl Scaling", scale)}});

    FbxNode header{"FBXHeaderExtension", {}, {}};
    header.kids.push_back({"FBXVersion", {fbxInt(s, 6100)}, {}});
    header.kids.push_back({"Creator", {fbxText(s, "FBX SDK/FBX Plugins build 20070228")}, {}});
    FbxNode objects{"Objects", {}, {}};
    objects.kids.push_back(std::move(root));
    objects.kids.push_back(std::move(cube));
    FbxNode connections{"Connections", {}, {}};
    connections.kids.push_back({"Connect", {fbxText(s, "OO"), fbxText(s, "Model::Cube"), fbxText(s, "Model::Root")}, {}});
    connections.kids.push_back({"Connect", {fbxText(s, "OO"), fbxText(s, "Model::Root"), fbxText(s, "Model::Scene")}, {}});
    return fbxFile(s, {header, objects, connections});
}

// The ASCII flavour of the same file, with the brace-less lists older exporters wrote.
std::string legacyAscii(const Poly& shape, Vec scale, Vec shift) {
    std::string out = "; FBX 6.1.0 project file\n; Created by the FBX SDK\n\nFBXHeaderExtension:  {\n\tFBXHeaderVersion: 1003\n"
                      "\tFBXVersion: 6100\n\tCreator: \"FBX SDK/FBX Plugins build 20070228\"\n}\nObjects:  {\n";
    out += std::format("\tModel: \"Model::Root\", \"Null\" {{\n\t\tProperties60:  {{\n\t\t\tProperty: \"Lcl Scaling\", \"Lcl Scaling\", \"A+\",{},{},{}\n\t\t}}\n\t}}\n",
                       scale.x, scale.y, scale.z);
    out += std::format("\tModel: \"Model::Cube\", \"Mesh\" {{\n\t\tVersion: 232\n\t\tProperties60:  {{\n"
                       "\t\t\tProperty: \"Lcl Translation\", \"Lcl Translation\", \"A+\",{},{},{}\n\t\t}}\n",
                       shift.x, shift.y, shift.z);
    out += std::format("\t\tVertices: {}\n\t\tPolygonVertexIndex: {}\n\t}}\n}}\n", csv(shape.points), csv(fbxPolygons(shape)));
    out += "Connections:  {\n\tConnect: \"OO\", \"Model::Cube\", \"Model::Root\"\n\tConnect: \"OO\", \"Model::Root\", \"Model::Scene\"\n}\n";
    return out;
}
}

EVE_TEST(scene_fbx_binary_cube_in_every_flavour) {
    if (!available()) return;
    for (const uint32_t version : {7100u, 7400u, 7500u, 7700u})
        for (const bool zlib : {false, true})
            for (const bool big : {false, true}) {
                auto c = fbxBox(2, 4, 6);
                c.style = {version, big, zlib};
                const auto what = describe(c.style);
                const auto p = inspect(".fbx", fbxBinary(c));
                expect(p.vertices == 8 && p.triangles == 12, what);
                expect(hasExtent(p, 2, 4, 6), what);
                expect(row(p, L"Format") == std::format(L"FBX binary {}.{}", version / 1000, version % 1000 / 100), what);
                expect(row(p, L"Objects") == L"2" && row(p, L"Meshes") == L"1", what);
                expect(noNotes(p), what);
                expect(p.comment.starts_with(L"8 vertices | 12 triangles | bbox X 2 \u00d7 Y 4 \u00d7 Z 6"), what);
            }
    check(".fbx", fbxBinary(fbxBox()));
}

EVE_TEST(scene_fbx_ascii_cube) {
    if (!available()) return;
    auto c = fbxBox(2, 4, 6);
    c.style.version = 7400;
    c.up = 1;
    c.unit = 1;
    const auto p = inspect(".fbx", fbxAscii(c));
    CHECK(p.vertices == 8 && p.triangles == 12);
    CHECK(hasExtent(p, 2, 4, 6));
    CHECK(row(p, L"Format") == L"FBX ASCII 7.4");
    CHECK(row(p, L"Up axis") == L"Y" && row(p, L"Meters per unit") == L"0.01");
    CHECK(noNotes(p));
    check(".fbx", bytes(fbxAscii(c)));
    // A byte order mark and blank lines before the header are tolerated.
    CHECK(inspect(".fbx", "\xEF\xBB\xBF\n\n" + fbxAscii(c)).triangles == 12);
}

EVE_TEST(scene_fbx_ascii_tolerates_odd_numbers_and_layout) {
    if (!available()) return;
    const std::string text =
        "; FBX 7.3.0 project file\r\nObjects:  {\r\n  Geometry: 1, \"Geometry::G\", \"Mesh\" {\r\n"
        "    Vertices: *12 {\r\n      a: 0,0,0, 2.5,0,0, 2.5,2,0, 1.#QNAN,1e0,0\r\n    }\r\n"
        "    PolygonVertexIndex: *6 {\r\n      a: 0,1,-3, 0,2,-4\r\n    }\r\n  }\r\n"
        "  Model: 2, \"Model::M\", \"Mesh\" {\r\n  }\r\n}\r\nConnections:  {\r\n  C: \"OO\",1,2\r\n  C: \"OO\",2,0\r\n}\r\n";
    const auto p = inspect(".fbx", text);
    CHECK(p.triangles >= 1);
    CHECK(hasExtent(p, 2.5, 2, 0));
    CHECK(row(p, L"Format") == L"FBX ASCII 7.3");
}

EVE_TEST(scene_fbx_model_transforms) {
    if (!available()) return;
    struct Case {
        const char* name;
        FbxModel model;
        double x, y, z;
    };
    const Case cases[] = {
        {"none", {}, 4, 2, 1},
        {"scaling", {.s = {1, 2, 3}}, 4, 4, 3},
        {"rotation about z", {.r = {0, 0, 90}}, 2, 4, 1},
        {"rotation x then z", {.r = {90, 0, 90}}, 1, 4, 2},
        {"rotation order zyx", {.r = {90, 0, 90}, .order = 5}, 2, 1, 4},
        {"pre-rotation", {.pre = {0, 0, 90}, .hasPre = true}, 2, 4, 1},
        {"pre-rotation after rotation", {.r = {90, 0, 0}, .pre = {0, 0, 90}, .hasPre = true}, 1, 4, 2},
    };
    for (const auto& k : cases)
        for (const bool ascii : {false, true}) {
            const auto c = modelsOf(box(4, 2, 1), {k.model});
            const auto p = inspect(".fbx", ascii ? bytes(fbxAscii(c)) : Bytes(fbxBinary(c)));
            expect(p.triangles == 12 && hasExtent(p, k.x, k.y, k.z), std::format("{} ascii {}", k.name, ascii));
        }
}

EVE_TEST(scene_fbx_instances_and_hierarchy) {
    if (!available()) return;
    // Two models drawing one mesh: the second moved 10 units.
    auto moved = modelsOf(box(2, 2, 2), {{}, {.t = {10, 0, 0}}});
    const auto twice = inspect(".fbx", fbxBinary(moved));
    CHECK(twice.vertices == 16 && twice.triangles == 24);
    CHECK(hasExtent(twice, 12, 2, 2));
    // A child inherits its parent's scale: the child lands at x = 6, the parent's own copy stays at the origin.
    auto chain = modelsOf(box(2, 2, 2), {{.s = {2, 2, 2}}, {.t = {3, 0, 0}, .parent = 200}});
    const auto nested = inspect(".fbx", fbxBinary(chain));
    CHECK(nested.triangles == 24);
    CHECK(hasExtent(nested, 10, 4, 4));
    chain.models[1].parent = 0;
    const auto unparented = inspect(".fbx", fbxBinary(chain));
    expect(hasExtent(unparented, 6, 4, 4), show(unparented));
    // Only the child draws the mesh.
    chain.models[1].parent = 200;
    chain.models[0].geometries = {999};
    const auto only = inspect(".fbx", fbxBinary(chain));
    CHECK(only.triangles == 12 && hasExtent(only, 4, 4, 4));
    // A mesh nobody owns is still drawn, untransformed.
    FbxScene loose;
    loose.geometries.push_back({100, box(3, 1, 2)});
    const auto orphan = inspect(".fbx", fbxBinary(loose));
    CHECK(orphan.triangles == 12 && hasExtent(orphan, 3, 1, 2));
}

EVE_TEST(scene_fbx_up_axis_and_units) {
    if (!available()) return;
    for (const int up : {0, 1, 2})
        for (const bool ascii : {false, true}) {
            auto c = fbxBox();
            c.up = up;
            const auto p = inspect(".fbx", ascii ? bytes(fbxAscii(c)) : Bytes(fbxBinary(c)));
            expect(row(p, L"Up axis") == std::wstring(1, L"XYZ"[up]), std::format("up {} ascii {}", up, ascii));
        }
    // UnitScaleFactor is in centimetres.
    for (const auto& [unit, meters] : {std::pair{1.0, L"0.01"}, {100.0, L"1"}, {2.54, L"0.0254"}}) {
        auto c = fbxBox();
        c.unit = unit;
        CHECK(row(inspect(".fbx", fbxBinary(c)), L"Meters per unit") == meters);
    }
    // Nothing is claimed when the file says nothing.
    const auto silent = inspect(".fbx", fbxBinary(fbxBox()));
    CHECK(row(silent, L"Up axis").empty() && row(silent, L"Meters per unit").empty());
}

EVE_TEST(scene_fbx_model_stands_upright_whatever_the_up_axis) {
    if (!available()) return;
    // The same Z-up model authored for X-up, Y-up and Z-up files must come out identical; a wrong declaration must not.
    const Poly upright = box(4, 2, 1, {0, 0, 0.5});
    const auto file = [&](char authored, int declared) {
        FbxScene c;
        c.geometries.push_back({100, authoredUp(upright, authored)});
        c.models.push_back({.id = 200, .geometries = {100}});
        c.up = declared;
        return fbxBinary(c);
    };
    const auto reference = thumbnail(".fbx", file('Z', 2));
    validate(reference, 96);
    CHECK(colors(reference) > 4);
    CHECK(sameBits(reference, thumbnail(".fbx", file('Y', 1))));
    CHECK(sameBits(reference, thumbnail(".fbx", file('X', 0))));
    CHECK(!sameBits(reference, thumbnail(".fbx", file('Y', 2))));
    CHECK(!sameBits(reference, thumbnail(".fbx", file('Z', 1))));
    // The box is reported along the axes of the file.
    CHECK(hasExtent(inspect(".fbx", file('Y', 1)), 2, 1, 4));
    CHECK(hasExtent(inspect(".fbx", file('X', 0)), 1, 4, 2));
}

EVE_TEST(scene_fbx_details) {
    if (!available()) return;
    auto c = fbxBox();
    c.geometries.push_back({101, box(1, 1, 1)});
    c.models.push_back({.id = 201, .geometries = {101}});
    c.materials = 2;
    c.textures = 1;
    c.application = "Blender";
    c.applicationVersion = "4.2";
    const auto p = inspect(".fbx", fbxBinary(c));
    CHECK(p.triangles == 24);
    CHECK(row(p, L"Objects") == L"7");          // 2 meshes, 2 models, 2 materials and 1 texture
    CHECK(row(p, L"Meshes") == L"2");
    CHECK(row(p, L"Materials") == L"2" && row(p, L"Textures") == L"1");
    CHECK(row(p, L"Generator") == L"Blender 4.2");
    c.application.clear();
    CHECK(row(inspect(".fbx", fbxBinary(c)), L"Generator") == L"EVE test");
    CHECK(row(inspect(".fbx", fbxAscii(c)), L"Generator") == L"EVE test");
}

EVE_TEST(scene_fbx_legacy_6x_files) {
    if (!available()) return;
    // The cube sits under a parent scaled by 2, so it comes out 4 units wide.
    const Poly cube = box(2, 2, 2);
    for (const bool ascii : {false, true}) {
        const auto p = ascii ? inspect(".fbx", legacyAscii(cube, {2, 2, 2}, {3, 0, 0}))
                             : inspect(".fbx", legacyBinary(cube, {2, 2, 2}, {3, 0, 0}));
        const auto what = std::format("ascii {}", ascii);
        expect(p.vertices == 8 && p.triangles == 12, what);
        expect(hasExtent(p, 4, 4, 4), what);
        expect(row(p, L"Format") == (ascii ? L"FBX ASCII 6.1" : L"FBX binary 6.1"), what);
        expect(row(p, L"Generator") == L"FBX SDK/FBX Plugins build 20070228", what);
    }
    check(".fbx", legacyBinary(cube, {1, 1, 1}, {0, 0, 0}));
}

EVE_TEST(scene_fbx_heavy_mesh_is_simplified_but_counted) {
    if (!available()) return;
    FbxScene c;
    c.style.zlib = true;
    // Just over the triangle budget of the drawing (geom::Mesh::maxFaces).
    constexpr int n = 710;
    c.geometries.push_back({100, grid(n)});
    c.models.push_back({.id = 200, .geometries = {100}});
    const auto data = fbxBinary(c);
    const auto p = inspect(".fbx", data);
    CHECK(p.vertices == size_t(n + 1) * (n + 1) && p.triangles == size_t(n) * n * 2);
    CHECK(p.triangles > geom::Mesh::maxFaces);
    expect(hasExtent(p, n, n, 0), show(p));
    CHECK(hasNote(p, note::simplified));
    CHECK(!hasNote(p, note::damaged));
    const auto picture = thumbnail(".fbx", data, 128);
    CHECK(picture.width == 128 && picture.height == 128);
}

EVE_TEST(scene_fbx_cards_when_there_is_nothing_to_draw) {
    if (!available()) return;
    // A scene without meshes: a card with the reason.
    FbxScene bare;
    bare.models.push_back({.id = 200});
    check(".fbx", fbxBinary(bare));
    const auto none = inspect(".fbx", fbxBinary(bare));
    CHECK(none.triangles == 0 && none.vertices == 0);
    expect(hasNote(none, note::noGeometry) && row(none, L"Format") == L"FBX binary 7.4", show(none));
    CHECK(row(none, L"Geometry").empty() && row(none, L"Bounding box").empty());
    CHECK(row(none, L"Objects") == L"1" && row(none, L"Meshes").empty());
    // Versions nobody can read.
    for (const uint32_t version : {99u, 20000u}) {
        auto c = fbxBox();
        c.style.version = version;
        const auto p = inspect(".fbx", fbxBinary(c));
        expect(hasNote(p, note::version) && hasNote(p, note::noGeometry), std::format("version {}", version));
        expect(row(p, L"Format") == L"FBX binary" && p.triangles == 0, std::format("version {}", version));
    }
    // Arrays in an encoding other than raw or deflate (Draco and friends).
    auto c = fbxBox();
    auto nodes = fbxNodes(c);
    auto& vertices = nodes[2].kids[0].kids[0];
    CHECK(vertices.name == "Vertices");
    vertices.props = {fbxDoubles(c.style, c.geometries[0].shape.points, 2)};
    check(".fbx", fbxFile(c.style, nodes));
    const auto draco = inspect(".fbx", fbxFile(c.style, nodes));
    CHECK(hasNote(draco, note::encoding) && hasNote(draco, note::noGeometry) && draco.triangles == 0);
    CHECK(inspect(".fbx", fbxBinary(c)).triangles == 12);
}

namespace {
// An array property whose header says whatever the test wants it to.
Buffer arrayProperty(const FbxStyle& s, char type, uint32_t count, uint32_t encoding, uint32_t stored, Bytes payload = {}) {
    Buffer b{static_cast<std::byte>(type)};
    fbxNumber(b, count, 4, s.big);
    fbxNumber(b, encoding, 4, s.big);
    fbxNumber(b, stored, 4, s.big);
    b.insert(b.end(), payload.begin(), payload.end());
    return b;
}
// The box with the properties of its Vertices and PolygonVertexIndex nodes replaced.
Buffer boxWith(const Buffer& vertices, const Buffer& indices) {
    const auto c = fbxBox();
    auto nodes = fbxNodes(c);
    auto& geometry = nodes[2].kids[0];
    geometry.kids[0].props = {vertices};
    geometry.kids[1].props = {indices};
    return fbxFile(c.style, nodes);
}

// Six files with the same mesh in every flavour of the format.
std::vector<std::pair<std::string, Buffer>> fbxSamples() {
    std::vector<std::pair<std::string, Buffer>> out;
    auto c = modelsOf(box(4, 2, 1), {{.r = {0, 0, 30}}, {.t = {6, 0, 0}, .parent = 200}});
    c.materials = 1;
    c.textures = 1;
    c.up = 1;
    c.unit = 2.54;
    c.application = "Blender";
    for (const FbxStyle style : {FbxStyle{7400, false, true}, FbxStyle{7500, false, false}, FbxStyle{7100, true, true}}) {
        c.style = style;
        out.emplace_back("binary " + describe(style), fbxBinary(c));
    }
    c.style = {7400, false, false};
    out.emplace_back("ascii", buffer(fbxAscii(c)));
    out.emplace_back("legacy binary", legacyBinary(box(2, 2, 2), {2, 2, 2}, {3, 0, 0}));
    out.emplace_back("legacy ascii", buffer(legacyAscii(box(2, 2, 2), {2, 2, 2}, {3, 0, 0})));
    return out;
}
}

EVE_TEST(scene_fbx_array_headers_are_not_trusted) {
    if (!available()) return;
    const FbxStyle s;
    const Buffer tiny = zlibPack(Buffer(24 * 8)), bomb = zlibPack(Buffer(size_t{16} << 20));
    const Buffer goodVertices = fbxDoubles(s, box(2, 2, 2).points), goodIndices = fbxInts(s, fbxPolygons(box(2, 2, 2)));
    const Buffer none, junk(16, std::byte{0x55}), padding(64);
    struct Case {
        const char* name;
        uint32_t count, encoding, stored;
        const Buffer* payload;
        std::wstring_view note;
    };
    const Case cases[] = {
        {"4 billion raw elements", 0xFFFFFFFF, 0, 0, &none, note::damaged},
        {"raw elements past the end of the record", 1'000'000, 0, 0, &junk, note::damaged},
        {"4 billion deflated elements", 0xFFFFFFFF, 1, static_cast<uint32_t>(tiny.size()), &tiny, note::tooLarge},
        {"stored size past the end of the record", 24, 1, 0xFFFFFFF0, &tiny, note::damaged},
        {"16 MiB zlib bomb for 24 elements", 24, 1, static_cast<uint32_t>(bomb.size()), &bomb, note::damaged},
        {"deflated data shorter than declared", 1000, 1, static_cast<uint32_t>(tiny.size()), &tiny, note::damaged},
        {"not a zlib stream", 24, 1, 16, &junk, note::damaged},
        {"unknown encoding", 24, 2, 64, &padding, note::encoding},
        {"encoding 4 billion", 24, 0xFFFFFFFF, 64, &padding, note::encoding},
    };
    for (const auto& k : cases)
        for (const char type : {'d', 'i'}) {
            const auto broken = arrayProperty(s, type, k.count, k.encoding, k.stored, *k.payload);
            const auto what = std::format("{} in a '{}' array", k.name, type);
            const auto p = survive(".fbx", type == 'd' ? boxWith(broken, goodIndices) : boxWith(goodVertices, broken));
            expect(p.has_value(), what);
            expect(p->triangles == 0 && hasNote(*p, k.note) && hasNote(*p, note::noGeometry), what);
        }
}

EVE_TEST(scene_fbx_deep_nesting_is_skipped) {
    if (!available()) return;
    const auto c = fbxBox(2, 4, 6);
    auto nodes = fbxNodes(c);
    nodes[2].kids.insert(nodes[2].kids.begin(), deepChain(600));
    nodes.insert(nodes.begin() + 1, deepChain(600));
    const auto binary = inspect(".fbx", fbxFile(c.style, nodes));
    CHECK(binary.triangles == 12 && hasExtent(binary, 2, 4, 6) && noNotes(binary));

    const std::string_view objects = "Objects:  {\n";
    std::string text = fbxAscii(c), nest;
    for (int i = 0; i < 100'000; ++i) nest += "D:{";
    nest.append(100'000, '}');
    text.insert(text.find(objects) + objects.size(), nest + "\n");
    const auto ascii = inspect(".fbx", text);
    CHECK(ascii.triangles == 12 && hasExtent(ascii, 2, 4, 6) && noNotes(ascii));
    // Blocks that never close swallow the rest of the file without overflowing anything.
    text.insert(text.find(objects) + objects.size(), "U:" + std::string(100'000, '{') + "\n");
    const auto open = survive(".fbx", bytes(text));
    CHECK(open.has_value() && open->triangles == 0);
}

EVE_TEST(scene_fbx_hierarchy_depth_is_bounded) {
    if (!available()) return;
    // Every model draws the box and is the child of the previous one.
    const auto chain = [](size_t depth) {
        std::vector<FbxModel> models(depth);
        for (size_t i = 1; i < depth; ++i) models[i].parent = 200 + static_cast<int64_t>(i) - 1;
        return modelsOf(box(2, 2, 2), std::move(models));
    };
    const auto shallow = inspect(".fbx", fbxBinary(chain(30)));
    CHECK(shallow.triangles == 12 * 30 && noNotes(shallow));
    const auto deep = inspect(".fbx", fbxBinary(chain(40)));
    CHECK(deep.triangles == 12 * 40 && hasNote(deep, note::partial));
}

EVE_TEST(scene_fbx_cyclic_and_unrelated_connections) {
    if (!available()) return;
    const std::pair<const char*, std::vector<int64_t>> cycles[] = {
        {"self", {200}}, {"pair", {201, 200}}, {"triangle", {201, 202, 200}}};
    for (const auto& [name, parents] : cycles) {
        std::vector<FbxModel> models(parents.size());
        for (size_t i = 0; i < models.size(); ++i) models[i].parent = parents[i];
        const auto p = survive(".fbx", fbxBinary(modelsOf(box(2, 2, 2), std::move(models))));
        expect(p.has_value(), name);
        expect(hasNote(*p, note::damaged) && p->triangles == 12 * parents.size(), name);
    }
    // Links between ids that are not both models (or that name nothing) change nothing.
    auto c = fbxBox(3, 1, 2);
    c.links = {{100, 100}, {200, 100}, {999, 888}, {100, 999}, {200, 200'000}};
    const auto p = inspect(".fbx", fbxBinary(c));
    CHECK(p.triangles == 12 && hasExtent(p, 3, 1, 2) && noNotes(p));
}

EVE_TEST(scene_fbx_bad_indices_drop_triangles) {
    if (!available()) return;
    struct Case {
        const char* name;
        std::vector<int32_t> indices;
        uint64_t triangles;
        bool damaged;
    };
    const Case cases[] = {
        {"good quad then a triangle out of range", {0, 1, 2, ~3, 0, 1, ~100'000}, 2, true},
        {"index 2^31 - 1", {0, 1, INT32_MAX, ~0}, 0, true},
        {"~INT_MIN", {0, 1, INT32_MIN}, 0, true},
        {"polygons with fewer than three vertices", {0, ~1, 2, ~3, ~4}, 0, false},
        {"a polygon that is never closed", {0, 1, 2, 3}, 2, false},
    };
    for (const auto& k : cases) {
        auto c = fbxBox();
        c.geometries[0].indices = k.indices;
        for (const bool ascii : {false, true}) {
            const auto p = survive(".fbx", ascii ? bytes(fbxAscii(c)) : Bytes(fbxBinary(c)));
            const auto what = std::format("{} ascii {}", k.name, ascii);
            expect(p.has_value() && p->triangles == k.triangles, what);
            expect(hasNote(*p, note::damaged) == k.damaged, what);
        }
    }
}

EVE_TEST(scene_fbx_non_finite_and_huge_coordinates) {
    if (!available()) return;
    auto c = fbxBox();
    auto& points = c.geometries[0].shape.points;
    points[21] = NAN;
    points[22] = INFINITY;
    check(".fbx", fbxBinary(c));
    const auto nan = inspect(".fbx", fbxBinary(c));
    expect(nan.vertices == 8 && nan.triangles == 12 && hasExtent(nan, 2, 2, 2), show(nan));
    points[21] = points[22] = 1e300;
    const auto huge = survive(".fbx", fbxBinary(c));
    CHECK(huge.has_value() && huge->triangles == 12 && huge->vertices == 8);
    // Spelled out in the text of an ASCII file.
    CHECK(survive(".fbx", bytes(fbxAscii(c))).has_value());
    points[21] = NAN;
    points[22] = INFINITY;
    CHECK(survive(".fbx", bytes(fbxAscii(c))).has_value());
}

EVE_TEST(scene_fbx_instance_count_is_capped) {
    if (!available()) return;
    // One triangle drawn by 25,000 bare models: only the first 20,000 instances are kept.
    FbxScene c;
    c.geometries.push_back({100, Poly{{0, 0, 0, 1, 0, 0, 0, 1, 0}, {{0, 1, 2}}}});
    auto nodes = fbxNodes(c);
    for (int64_t id = 1000; id < 26'000; ++id) {
        nodes[2].kids.push_back({"Model", {fbxLong(c.style, id), fbxText(c.style, "Model::N"), fbxText(c.style, "Mesh")}, {}});
        nodes[3].kids.push_back({"C", {fbxText(c.style, "OO"), fbxLong(c.style, 100), fbxLong(c.style, id)}, {}});
    }
    const auto data = fbxFile(c.style, nodes);
    const auto p = inspect(".fbx", data);
    expect(hasNote(p, note::partial) && p.triangles == 20'000u && p.vertices == 60'000u, show(p));
    CHECK(survive(".fbx", data).has_value());
}

EVE_TEST(scene_fbx_oversized_input_is_not_read) {
    if (!available()) return;
    const auto stream = std::make_shared<HugeStream>(fbxBinary(fbxBox()), uint64_t{300} << 20);
    auto doc = take(HandlerRegistry{}.open(".fbx", stream));
    doc.language = take(Language::parse("en"));
    const auto p = take(doc.handler->read_properties(doc));
    CHECK(hasNote(p, note::tooLarge) && hasNote(p, note::noGeometry));
    CHECK(row(p, L"Format") == L"FBX" && p.triangles == 0);
    validate(take(doc.handler->render_thumbnail(doc, 96)), 96);
    validate(take(doc.handler->render_preview(doc, 200)), 200);
    CHECK(stream->requested < (1u << 20));
}

EVE_TEST(scene_fbx_broken_records_keep_what_was_read) {
    if (!available()) return;
    // A bad record after the objects: the meshes already read are still drawn, with a note.
    const auto c = fbxBox(2, 4, 6);
    auto data = fbxBinary(c);
    data.resize(data.size() - 13);
    const Buffer bad{std::byte{0x00}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0x7F}, std::byte{1}, std::byte{0}, std::byte{0},
                     std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{1}, std::byte{'X'}};
    data.insert(data.end(), bad.begin(), bad.end());
    const auto p = inspect(".fbx", data);
    CHECK(p.triangles == 12 && hasExtent(p, 2, 4, 6) && hasNote(p, note::damaged));
    // A bad record before them: nothing to draw.
    auto early = fbxBinary(c);
    put(early, 27, 0xFFFFFFF0u);
    const auto none = inspect(".fbx", early);
    CHECK(none.triangles == 0 && hasNote(none, note::damaged) && hasNote(none, note::noGeometry));
}

EVE_TEST(scene_probe_accepts_only_the_right_signatures) {
    if (!available()) return;
    const Buffer binary = fbxBinary(fbxBox()), crate = crateVersion(8), zip = packZip({{"a.txt", "hello"}}),
                 png = solidPng(4, 4, 0xFF0000), noise(4096, std::byte{0xFF}), empty;
    const std::string ascii = fbxAscii(fbxBox()), bom = "\xEF\xBB\xBF" + ascii, usda = "#usda 1.0\n(\n    upAxis = \"Z\"\n)\n";
    struct Sample {
        const char* name;
        Bytes data;
        std::vector<std::string> accepted;
    };
    const Sample samples[] = {
        {"binary FBX", binary, {".fbx"}},
        {"ASCII FBX", bytes(ascii), {".fbx"}},
        {"ASCII FBX with a byte order mark", bytes(bom), {".fbx"}},
        {"USDA", bytes(usda), {".usda", ".usd"}},
        {"crate", crate, {".usdc", ".usd"}},
        {"ZIP", zip, {".usdz"}},
        {"PNG", png, {}},
        {"empty", empty, {}},
        {"noise", noise, {}},
        {"text", bytes("hello, scene"), {}},
        {"almost a crate", bytes("PXR-USD"), {}},
        {"not USDA", bytes("#usd 1.0\n"), {}},
        {"Kaydara without the rest", bytes("Kaydara FBX Binary"), {}},
    };
    for (const auto& s : samples)
        for (const char* ext : {".fbx", ".usda", ".usdc", ".usd", ".usdz", ".FBX", ".Usdz"}) {
            std::string lower = ext;
            std::ranges::transform(lower, lower.begin(), [](char ch) { return static_cast<char>(std::tolower(ch)); });
            const bool expected = std::ranges::find(s.accepted, lower) != s.accepted.end();
            expect(opens(ext, s.data) == expected, std::format("{} as {}", s.name, ext));
        }
}

EVE_TEST(scene_fbx_labels_are_translated_to_french) {
    if (!available()) return;
    auto c = fbxBox(2, 4, 6);
    c.up = 1;
    c.unit = 1;
    c.application = "Blender";
    c.materials = 1;
    const auto french = [](Bytes data) {
        auto doc = openFrench(".fbx", data);
        return take(doc.handler->read_properties(doc));
    };
    const auto p = french(fbxBinary(c));
    CHECK(row(p, L"G\u00e9om\u00e9trie") == L"8 sommets | 12 triangles");
    CHECK(row(p, L"Bo\u00eete englobante") == L"X 2 \u00d7 Y 4 \u00d7 Z 6");
    CHECK(row(p, L"Axe vertical") == L"Y" && row(p, L"M\u00e8tres par unit\u00e9") == L"0.01");
    CHECK(row(p, L"Objets") == L"3" && row(p, L"Maillages") == L"1");
    CHECK(row(p, L"G\u00e9n\u00e9rateur") == L"Blender" && row(p, L"Mat\u00e9riaux") == L"1");
    CHECK(p.comment.starts_with(L"8 sommets | 12 triangles | "));
    for (const auto* english : {L"Geometry", L"Bounding box", L"Up axis", L"Meters per unit", L"Objects", L"Meshes",
                                L"Generator", L"Materials"})
        CHECK(row(p, english).empty());

    // The notes of the cards.
    auto wrongVersion = fbxBox();
    wrongVersion.style.version = 99;
    const Buffer goodIndices = fbxInts(FbxStyle{}, fbxPolygons(box(2, 2, 2)));
    const std::pair<Buffer, std::wstring_view> cards[] = {
        {fbxBinary(FbxScene{}), L"Aucun maillage ni forme trouv\u00e9"},
        {fbxBinary(wrongVersion), L"Version de fichier non prise en charge"},
        {boxWith(arrayProperty(FbxStyle{}, 'd', 24, 2, 64, Buffer(64)), goodIndices),
         L"Encodage de la g\u00e9om\u00e9trie non pris en charge"},
        {boxWith(arrayProperty(FbxStyle{}, 'd', 0xFFFFFFFF, 1, 16, Buffer(16)), goodIndices),
         L"Une partie de la sc\u00e8ne d\u00e9passe les limites de taille"},
        {boxWith(arrayProperty(FbxStyle{}, 'd', 24, 0, 0), goodIndices),
         L"Certaines donn\u00e9es sont endommag\u00e9es ou tronqu\u00e9es"},
    };
    for (const auto& [data, sentence] : cards) {
        const auto card = french(data);
        CHECK(std::ranges::any_of(card.details, [&](const auto& detail) { return detail.second == sentence; }));
    }
}

EVE_TEST(scene_fbx_truncation) {
    if (!available()) return;
    for (const auto& [name, data] : fbxSamples()) survive_truncation(".fbx", data);
}

EVE_TEST(scene_fbx_fuzz) {
    if (!available()) return;
    uint32_t seed = 1;
    for (const auto& [name, data] : fbxSamples()) fuzz(".fbx", data, 300, seed++);
}

EVE_TEST(scene_fbx_field_fuzz) {
    if (!available()) return;
    uint32_t seed = 100;
    for (const auto& [name, data] : fbxSamples()) fuzzFields(".fbx", data, 400, seed++);
}
