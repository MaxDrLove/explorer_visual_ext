#include "t_scene.h"
#include "t_scene_blobs.h"

// USDA text layers and USDZ packages: meshes, transforms, primitives, up axis, tolerant syntax, limits.
namespace {
using namespace tests;
using namespace tests::scene;

// A layer that states Z-up, so that the coordinates of the fixtures are the coordinates of the model.
std::string zLayer(std::string_view prims) { return usdaLayer(prims, "    upAxis = \"Z\"\n"); }

// One indented line of a prim body.
std::string attr(std::string_view declaration) { return "    " + std::string(declaration) + "\n"; }
std::string xformOrder(std::string_view names) { return attr(std::format("uniform token[] xformOpOrder = [{}]", names)); }

// A 2-unit cube at the origin and `shape` under an Xform with the given ops; without the cube when `alone`.
std::string placed(std::string_view ops, const Poly& shape, bool alone) {
    return (alone ? std::string() : usdaMesh("Fixed", box(2, 2, 2))) + "def Xform \"Moved\"\n{\n" + std::string(ops) +
           usdaMesh("Shape", shape) + "}\n";
}

// A layer with one mesh whose arrays are written as given, brackets included; the points are a unit square unless told otherwise.
std::string rawMesh(std::string_view counts, std::string_view indices,
                    std::string_view points = "[(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]") {
    return usdaLayer(std::format("def Mesh \"M\"\n{{\n    int[] faceVertexCounts = {}\n    int[] faceVertexIndices = {}\n"
                                 "    point3f[] points = {}\n}}\n", counts, indices, points));
}

// `depth` Xforms inside each other around a mesh.
std::string nested(size_t depth) {
    std::string out;
    for (size_t i = 0; i < depth; ++i) out += "def Xform \"X\"\n{\n";
    out += usdaMesh("Deep", box(2, 2, 2));
    for (size_t i = 0; i < depth; ++i) out += "}\n";
    return out;
}

// A layer that uses most of the corners of the grammar the reader has to step over.
// It draws an 8-vertex box of 2 x 4 x 6 and holds 3 prims and 1 mesh.
std::string tolerantLayer() {
    const Poly shape = box(2, 4, 6);
    std::string out = R"usda(#usda 1.0
# a comment before the metadata
(
    doc = """A layer with { braces }, ( parentheses ) and "quotes"
    on several lines"""
    customLayerData = {
        string creator = "Some } tool ( v1 )"
        dictionary nested = {
            int[] values = [1, 2, 3]
            string text = "]}"
        }
    }
    defaultPrim = "World"
    metersPerUnit = 0.01   # centimetres
    upAxis = "Z"
)

def Xform "World" (
    kind = "component"
    customData = {
        string note = "a ) b"
    }
)
{
    custom string userProperties:label = "has } and { and # inside"   # trailing comment
    rel material:binding = </World/Looks/M>
    uniform token[] xformOpOrder = []
    float3[] extent = [(-1, -2, -3), (1, 2, 3)]
    def "Anchor"
    {
    }
    def Mesh "Shape" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        uniform token subdivisionScheme = "none"
        normal3f[] normals = [(0, 0, 1), (0, 1, 0)] (
            interpolation = "faceVarying"
        )
        texCoord2f[] primvars:st = [(0, 0), (1, 1)] (
            interpolation = "vertex"
        )
        asset info:source = @./textures/skin.png@
        color3f inputs:diffuse.connect = </World/Looks/M/Tex.outputs:rgb>
)usda";
    out += usdaFaces(shape);
    out += "        point3f[] points = " + usdaPoints(shape) + "\n";
    out += R"usda(    }
    over "Ghost"
    {
        point3f[] points = [(0, 0, 0), (1e9, 1e9, 1e9)]
        int[] faceVertexCounts = [3]
        int[] faceVertexIndices = [0, 1, 1]
    }
    class "Proto"
    {
        def Mesh "Inside"
        {
        }
    }
}
)usda";
    return out;
}

std::vector<std::pair<std::string, std::string>> usdaSamples() {
    const std::string spin = attr("double3 xformOp:translate = (10, 0, 0)") + attr("float3 xformOp:rotateXYZ = (90, 0, 90)") +
                             xformOrder("\"xformOp:translate\", \"xformOp:rotateXYZ\"");
    return {
        {"mesh", usdaLayer(usdaMesh("Crate", box(2, 4, 6)), "    upAxis = \"Z\"\n    metersPerUnit = 0.01\n")},
        {"transforms", zLayer(placed(spin, box(4, 2, 1), false))},
        {"primitives", zLayer("def Cube \"C\"\n{\n}\ndef Sphere \"S\"\n{\n}\ndef Capsule \"P\"\n{\n    uniform token axis = \"Y\"\n}\n")},
        {"syntax", tolerantLayer()},
    };
}

// Random edits at the text level: removed and repeated ranges and punctuation where the grammar does not expect it.
void fuzzText(const std::string& ext, const std::string& text, int rounds, uint32_t seed) {
    static constexpr std::string_view pieces[] = {"\"", "\"\"\"", "'", "@", "@@@", "<", ">", "[", "]", "(", ")", "{", "}", "#",
                                                  "=", ",", ":", "\\", "\n", "-", "1e999", "nan", "inf", "99999999999", "def ",
                                                  "over ", "(((", "]]]", "}}}"};
    constexpr size_t header = 10;       // keep the signature so that the content is accepted
    std::mt19937 rng(seed);
    for (int i = 0; i < rounds; ++i) {
        std::string mutated = text;
        for (auto k = 1 + rng() % 4; k-- && mutated.size() > header;) {
            const size_t at = header + rng() % (mutated.size() - header);
            switch (rng() % 4) {
            case 0: mutated.erase(at, 1 + rng() % 40); break;
            case 1: mutated.insert(at, mutated.substr(at, 1 + rng() % 60)); break;
            case 2: mutated.insert(at, pieces[rng() % std::size(pieces)]); break;
            default: mutated.resize(at + 1);
            }
        }
        (void)survive(ext, bytes(mutated));
    }
}

std::vector<std::pair<std::string, Buffer>> usdzSamples() {
    const Buffer wood = solidPng(4, 4, 0x8B5A2B);
    const auto layer = buffer(zLayer(usdaMesh("Crate", box(2, 4, 6))));
    return {
        {"stored", packZipBytes({{"scene.usda", layer}, {"wood.png", wood}}, true)},
        {"deflated", packZipBytes({{"scene.usda", layer}, {"textures/wood.png", wood}, {"notes.txt", buffer("hello")}})},
        {"crate", packZipBytes({{"scene.usdc", crateVersion(8)}}, true)},
    };
}

// A deflated ZIP of one layer whose headers claim `claimed` bytes once extracted.
Buffer claimedSize(std::string_view text, uint32_t claimed) {
    auto zip = packZip({{"scene.usda", text}});
    const auto patch = [&](std::string_view signature, size_t field) {
        const auto* first = reinterpret_cast<const std::byte*>(signature.data());
        const auto hit = std::search(zip.begin(), zip.end(), first, first + signature.size());
        CHECK(hit != zip.end());
        put(zip, static_cast<size_t>(hit - zip.begin()) + field, claimed);
    };
    patch("PK\x03\x04", 22);        // local header
    patch("PK\x01\x02", 24);        // central directory
    return zip;
}
}

EVE_TEST(scene_usda_mesh_and_layer_details) {
    if (!available()) return;
    const auto text = usdaLayer("def Xform \"Root\"\n{\n" + usdaMesh("Crate", box(2, 4, 6)) + "}\n",
                                "    upAxis = \"Z\"\n    metersPerUnit = 0.01\n    doc = \"Blender v4.2.1\"\n");
    const auto p = inspect(".usda", text);
    expect(p.vertices == 8 && p.triangles == 12 && hasExtent(p, 2, 4, 6), show(p));
    CHECK(row(p, L"Format") == L"USDA 1.0");
    CHECK(row(p, L"Geometry") == L"8 vertices | 12 triangles");
    CHECK(row(p, L"Bounding box") == L"X 2 \u00d7 Y 4 \u00d7 Z 6");
    CHECK(row(p, L"Up axis") == L"Z" && row(p, L"Meters per unit") == L"0.01");
    CHECK(row(p, L"Objects") == L"2" && row(p, L"Meshes") == L"1");
    CHECK(row(p, L"Generator") == L"Blender v4.2.1");
    CHECK(noNotes(p));
    CHECK(p.comment == L"8 vertices | 12 triangles | bbox X 2 \u00d7 Y 4 \u00d7 Z 6");
    check(".usda", bytes(text));
    // The same content under the generic extension.
    CHECK(inspect(".usd", text).triangles == 12);
}

EVE_TEST(scene_usda_polygons_are_fanned) {
    if (!available()) return;
    Poly mixed;
    mixed.points = {0, 0, 0, 1, 0, 0, 2, 1, 0, 1, 2, 0, 0, 1, 0, 3, 0, 0, 4, 0, 0, 3, 1, 0};
    mixed.faces = {{0, 1, 2, 3, 4}, {5, 6, 7}, {1, 5, 7, 2}, {0, 1}, {3}};
    const auto p = inspect(".usda", usdaLayer(usdaMesh("Mixed", mixed)));
    // A pentagon gives three triangles, a triangle one and a quad two; a segment and a point give none.
    expect(p.vertices == 8 && p.triangles == 6 && hasExtent(p, 4, 2, 0), show(p));
    CHECK(noNotes(p));
}

EVE_TEST(scene_usda_transforms) {
    if (!available()) return;
    struct Case {
        const char* name;
        std::string ops;
        bool slab;                      // a 4 x 2 x 1 slab alone, else a 2-unit cube next to a fixed one
        std::array<double, 3> extent;
    };
    const std::string shift = attr("double3 xformOp:translate = (10, 0, 0)"), lift = attr("double3 xformOp:translate = (0, 5, 0)"),
                      grow = attr("float3 xformOp:scale = (2, 2, 2)");
    const Case cases[] = {
        {"translate", shift + xformOrder("\"xformOp:translate\""), false, {12, 2, 2}},
        {"ops missing from the order are not applied", shift, false, {2, 2, 2}},
        {"translate listed first is applied last", lift + grow + xformOrder("\"xformOp:translate\", \"xformOp:scale\""), false, {4, 8, 4}},
        {"scale listed first is applied last", lift + grow + xformOrder("\"xformOp:scale\", \"xformOp:translate\""), false, {4, 13, 4}},
        {"an op and its inverse", shift + xformOrder("\"xformOp:translate\", \"!invert!xformOp:translate\""), false, {2, 2, 2}},
        {"an inverted op", attr("double3 xformOp:translate = (0, 10, 0)") + xformOrder("\"!invert!xformOp:translate\""), false, {2, 12, 2}},
        {"rotation about a pivot",
         attr("double3 xformOp:translate = (0, 0, 5)") + attr("double3 xformOp:translate:pivot = (1, 0, 0)") +
             attr("float xformOp:rotateZ = 90") +
             xformOrder("\"xformOp:translate\", \"xformOp:translate:pivot\", \"xformOp:rotateZ\", \"!invert!xformOp:translate:pivot\""),
         false, {3, 3, 7}},
        {"rotateZ", attr("float xformOp:rotateZ = 90") + xformOrder("\"xformOp:rotateZ\""), true, {2, 4, 1}},
        {"rotateXYZ turns about X first", attr("float3 xformOp:rotateXYZ = (90, 0, 90)") + xformOrder("\"xformOp:rotateXYZ\""), true, {1, 4, 2}},
        {"rotateZYX turns about Z first", attr("float3 xformOp:rotateZYX = (90, 0, 90)") + xformOrder("\"xformOp:rotateZYX\""), true, {2, 1, 4}},
        {"orient", attr("quatf xformOp:orient = (0.7071068, 0, 0, 0.7071068)") + xformOrder("\"xformOp:orient\""), true, {2, 4, 1}},
        {"matrix with a translation",
         attr("matrix4d xformOp:transform = ((1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (10, 0, 0, 1))") + xformOrder("\"xformOp:transform\""),
         false, {12, 2, 2}},
        {"matrix with a scale",
         attr("matrix4d xformOp:transform = ((2, 0, 0, 0), (0, 2, 0, 0), (0, 0, 2, 0), (0, 0, 0, 1))") + xformOrder("\"xformOp:transform\""),
         false, {4, 4, 4}},
        {"matrix with a rotation",
         attr("matrix4d xformOp:transform = ((0, 1, 0, 0), (-1, 0, 0, 0), (0, 0, 1, 0), (0, 0, 0, 1))") + xformOrder("\"xformOp:transform\""),
         true, {2, 4, 1}},
    };
    for (const auto& k : cases) {
        const auto p = inspect(".usda", usdaLayer(placed(k.ops, k.slab ? box(4, 2, 1) : box(2, 2, 2), k.slab)));
        expect(p.triangles == (k.slab ? 12u : 24u) && hasExtent(p, k.extent[0], k.extent[1], k.extent[2]), std::format("{}\n{}", k.name, show(p)));
    }

    // A child inherits its parent's transform, unless it resets the stack.
    const auto tower = [&](bool reset) {
        return usdaLayer("def Xform \"Parent\"\n{\n" + grow + xformOrder("\"xformOp:scale\"") + "    def Xform \"Child\"\n    {\n" + shift +
                         xformOrder(reset ? "\"!resetXformStack!\", \"xformOp:translate\"" : "\"xformOp:translate\"") +
                         usdaMesh("Shape", box(2, 2, 2)) + "    }\n}\n");
    };
    CHECK(hasExtent(inspect(".usda", tower(false)), 4, 4, 4));
    CHECK(hasExtent(inspect(".usda", tower(true)), 2, 2, 2));
    // Translations of nested Xforms add up.
    const auto stacked = usdaLayer(usdaMesh("Fixed", box(2, 2, 2)) + "def Xform \"A\"\n{\n" + attr("double3 xformOp:translate = (0, 0, 3)") +
                                   xformOrder("\"xformOp:translate\"") + "def Xform \"B\"\n{\n" + attr("double3 xformOp:translate = (0, 0, 4)") +
                                   xformOrder("\"xformOp:translate\"") + usdaMesh("Shape", box(2, 2, 2)) + "}\n}\n");
    CHECK(hasExtent(inspect(".usda", stacked), 2, 2, 9));
    // A mesh is transformable too.
    const auto self = usdaLayer(usdaMesh("Fixed", box(2, 2, 2)) + usdaMesh("Self", box(2, 2, 2), shift + xformOrder("\"xformOp:translate\"")));
    CHECK(hasExtent(inspect(".usda", self), 12, 2, 2));
    // A mirror turns the winding around; the drawing must still come out.
    const auto mirrored = usdaLayer(placed(attr("float3 xformOp:scale = (-1, 1, 1)") + xformOrder("\"xformOp:scale\""), box(4, 2, 1, {1, 0, 0}), true));
    check(".usda", bytes(mirrored));
    CHECK(hasExtent(inspect(".usda", mirrored), 4, 2, 1));
}

EVE_TEST(scene_usda_primitives) {
    if (!available()) return;
    struct Case {
        const char* name;
        std::string prim;
        uint64_t vertices, triangles;
        std::array<double, 3> extent;
    };
    const auto prim = [](std::string_view type, std::string_view body = {}) {
        return std::format("def {} \"P\"\n{{\n{}}}\n", type, body);
    };
    const Case cases[] = {
        {"cube", prim("Cube"), 8, 12, {2, 2, 2}},
        {"cube with a size", prim("Cube", attr("double size = 3")), 8, 12, {3, 3, 3}},
        {"sphere", prim("Sphere"), 266, 528, {2, 2, 2}},
        {"sphere with a radius", prim("Sphere", attr("double radius = 2")), 266, 528, {4, 4, 4}},
        {"cylinder", prim("Cylinder", attr("double radius = 1") + attr("double height = 4")), 50, 96, {2, 2, 4}},
        {"cylinder along Y", prim("Cylinder", attr("double height = 4") + attr("uniform token axis = \"Y\"")), 50, 96, {2, 4, 2}},
        {"cylinder along X", prim("Cylinder", attr("double height = 4") + attr("uniform token axis = \"X\"")), 50, 96, {4, 2, 2}},
        {"cone", prim("Cone"), 26, 48, {2, 2, 2}},
        {"capsule", prim("Capsule"), 194, 384, {1, 1, 2}},
        {"capsule along X", prim("Capsule", attr("uniform token axis = \"X\"")), 194, 384, {2, 1, 1}},
    };
    for (const auto& k : cases) {
        const auto p = inspect(".usda", usdaLayer(k.prim));
        const auto what = std::format("{}\n{}", k.name, show(p));
        expect(p.vertices == k.vertices && p.triangles == k.triangles && hasExtent(p, k.extent[0], k.extent[1], k.extent[2]), what);
        expect(row(p, L"Objects") == L"1" && row(p, L"Meshes") == L"1" && noNotes(p), what);
    }
    // All of them at once.
    std::string all;
    for (const char* type : {"Cube", "Sphere", "Cylinder", "Cone", "Capsule"}) all += prim(type);
    const auto sum = inspect(".usda", usdaLayer(all));
    expect(sum.vertices == 544 && sum.triangles == 1068 && row(sum, L"Meshes") == L"5" && row(sum, L"Objects") == L"5", show(sum));
    check(".usda", bytes(usdaLayer(all)));
    // A shape this reader does not tessellate is a card that says so.
    const auto plane = inspect(".usda", usdaLayer(prim("Plane") + prim("Xform")));
    expect(plane.triangles == 0 && hasNote(plane, note::noGeometry) && row(plane, L"Objects") == L"2" && row(plane, L"Meshes").empty(), show(plane));
}

EVE_TEST(scene_usda_up_axis_and_units) {
    if (!available()) return;
    // The same Z-up model authored for X-up, Y-up and Z-up layers must come out identical; a wrong declaration must not.
    const Poly upright = box(4, 2, 1, {0, 0, 0.5});
    const auto file = [&](char authored, std::string_view declared) {
        return usdaLayer(usdaMesh("Shape", authoredUp(upright, authored)), declared.empty() ? std::string() : attr(std::format("upAxis = \"{}\"", declared)));
    };
    const auto reference = thumbnail(".usda", file('Z', "Z"));
    validate(reference, 96);
    CHECK(colors(reference) > 4);
    CHECK(sameBits(reference, thumbnail(".usda", file('Y', "Y"))));
    CHECK(sameBits(reference, thumbnail(".usda", file('X', "X"))));
    CHECK(sameBits(reference, thumbnail(".usda", file('Y', ""))));      // USD assumes Y-up
    CHECK(sameBits(reference, thumbnail(".usda", file('Y', "W"))));     // ...and ignores what it does not know
    CHECK(!sameBits(reference, thumbnail(".usda", file('Y', "Z"))));
    CHECK(!sameBits(reference, thumbnail(".usda", file('Z', "Y"))));
    // The box is reported along the axes of the file.
    CHECK(hasExtent(inspect(".usda", file('Y', "Y")), 2, 1, 4));
    CHECK(hasExtent(inspect(".usda", file('X', "X")), 1, 4, 2));
    for (const auto* declared : {"X", "Y", "Z"}) CHECK(row(inspect(".usda", file('Z', declared)), L"Up axis") == std::wstring(1, static_cast<wchar_t>(*declared)));
    for (const auto* silent : {"", "W", "y"}) CHECK(row(inspect(".usda", file('Z', silent)), L"Up axis").empty());

    const auto meters = [](std::string_view value) {
        return row(inspect(".usda", usdaLayer(usdaMesh("Shape", box(1, 1, 1)), attr(std::format("metersPerUnit = {}", value)))), L"Meters per unit");
    };
    CHECK(meters("0.01") == L"0.01" && meters("1") == L"1" && meters("0.0254") == L"0.0254" && meters("1e-3") == L"0.001");
    for (const auto* invalid : {"0", "-1", "\"cm\"", "nan", "inf"}) expect(meters(invalid).empty(), invalid);
}

EVE_TEST(scene_usda_time_samples_use_the_first_sample) {
    if (!available()) return;
    const std::string quad = attr("int[] faceVertexCounts = [4]") + attr("int[] faceVertexIndices = [0, 1, 2, 3]");
    const std::string sampled = "    point3f[] points.timeSamples = {\n        1001: [(0, 0, 0), (4, 0, 0), (4, 2, 0), (0, 2, 0)],\n"
                                "        1002: [(0, 0, 0), (40, 0, 0), (40, 20, 0), (0, 20, 0)],\n    }\n";
    const std::string plain = attr("point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]");
    struct Case {
        const char* name;
        std::string points;
        double x, y;
    };
    const Case cases[] = {
        {"samples only", sampled, 4, 2},
        {"a plain value before the samples", plain + sampled, 1, 1},
        {"a plain value after the samples", sampled + plain, 1, 1},
    };
    for (const auto& k : cases) {
        const auto p = inspect(".usda", usdaLayer("def Mesh \"M\"\n{\n" + quad + k.points + "}\n"));
        expect(p.vertices == 4 && p.triangles == 2 && hasExtent(p, k.x, k.y, 0), std::format("{}\n{}", k.name, show(p)));
    }
    // An animated translation counts from its first sample too.
    const auto moving = usdaLayer(usdaMesh("Fixed", box(2, 2, 2)) + "def Xform \"Moved\"\n{\n" +
                                  "    double3 xformOp:translate.timeSamples = {\n        0: (10, 0, 0),\n        5: (100, 0, 0),\n    }\n" +
                                  xformOrder("\"xformOp:translate\"") + usdaMesh("Shape", box(2, 2, 2)) + "}\n");
    CHECK(hasExtent(inspect(".usda", moving), 12, 2, 2));
}

EVE_TEST(scene_usda_tolerant_syntax) {
    if (!available()) return;
    const std::string text = tolerantLayer();
    const auto expectDrawn = [](const std::string& ext, const std::string& content, const std::string& what) {
        const auto p = inspect(ext, content);
        expect(p.vertices == 8 && p.triangles == 12 && hasExtent(p, 2, 4, 6), what + "\n" + show(p));
        expect(noNotes(p) && row(p, L"Objects") == L"3" && row(p, L"Meshes") == L"1", what + "\n" + show(p));
        expect(row(p, L"Generator") == L"Some } tool ( v1 )" && row(p, L"Up axis") == L"Z" && row(p, L"Meters per unit") == L"0.01", what + "\n" + show(p));
    };
    expectDrawn(".usda", text, "as written");
    expectDrawn(".usd", text, "as .usd");
    std::string crlf, tabs;
    for (const char c : text) {
        if (c == '\n') crlf += '\r';
        crlf += c;
    }
    for (size_t i = 0; i < text.size(); ++i) {
        if (text.compare(i, 4, "    ") == 0) {
            tabs += '\t';
            i += 3;
        } else {
            tabs += text[i];
        }
    }
    expectDrawn(".usda", crlf, "Windows line endings");
    expectDrawn(".usda", tabs, "tabs");
    expectDrawn(".usda", "\xEF\xBB\xBF" + text, "byte order mark");
    expectDrawn(".usda", "\xEF\xBB\xBF" + crlf, "byte order mark and Windows line endings");
    check(".usda", bytes(text));
}

EVE_TEST(scene_usda_hidden_and_inactive_prims) {
    if (!available()) return;
    // A huge box that must not be drawn (or must, for the last ones) next to a visible unit-size one.
    const auto huge = [](std::string_view metadata, std::string_view body) { return usdaMesh("Huge", box(100, 100, 100), body, metadata); };
    const auto group = [](std::string_view metadata, std::string_view body) {
        return std::format("def Xform \"G\" {}\n{{\n{}{}}}\n", metadata, body, usdaMesh("Huge", box(100, 100, 100)));
    };
    struct Case {
        const char* name;
        std::string prims;
        bool drawn;
        const wchar_t* objects;
    };
    const Case cases[] = {
        {"active = false", huge("(\n    active = false\n)", ""), false, L"2"},
        {"invisible", huge("", attr("token visibility = \"invisible\"")), false, L"2"},
        {"guide purpose", huge("", attr("uniform token purpose = \"guide\"")), false, L"2"},
        {"proxy purpose", huge("", attr("uniform token purpose = \"proxy\"")), false, L"2"},
        {"under an invisible prim", group("", attr("token visibility = \"invisible\"")), false, L"3"},
        {"under an inactive prim", group("(\n    active = false\n)", ""), false, L"3"},
        {"inherited visibility", huge("", attr("token visibility = \"inherited\"")), true, L"2"},
        {"render purpose", huge("", attr("uniform token purpose = \"render\"")), true, L"2"},
        {"active = true", huge("(\n    active = true\n)", ""), true, L"2"},
    };
    for (const auto& k : cases) {
        const auto p = inspect(".usda", zLayer(usdaMesh("Visible", box(2, 2, 2)) + k.prims));
        const auto what = std::format("{}\n{}", k.name, show(p));
        expect(p.triangles == (k.drawn ? 24u : 12u) && p.vertices == (k.drawn ? 16u : 8u), what);
        expect(hasExtent(p, k.drawn ? 100 : 2, k.drawn ? 100 : 2, k.drawn ? 100 : 2), what);
        expect(row(p, L"Objects") == k.objects && row(p, L"Meshes") == (k.drawn ? L"2" : L"1"), what);
    }
}

EVE_TEST(scene_usda_references_are_reported_not_followed) {
    if (!available()) return;
    const std::string mesh = usdaMesh("Crate", box(2, 4, 6));
    const auto under = [&](std::string_view metadata, std::string_view body = {}) {
        return usdaLayer(std::format("def Xform \"A\" (\n    {}\n)\n{{\n{}", metadata, body) + mesh + "}\n");
    };
    struct Case {
        const char* name;
        std::string text;
    };
    const Case cases[] = {
        {"sublayers", usdaLayer(mesh, "    subLayers = [@./base.usda@, @./detail.usda@]\n")},
        {"a reference", under("references = @./part.usd@")},
        {"a prepended reference with a prim path", under("prepend references = [@./part.usd@</Part>]")},
        {"a payload", under("payload = @./part.usd@")},
        {"a variant set",
         under("variants = {\n        string shape = \"box\"\n    }\n    prepend variantSets = \"shape\"",
               "    variantSet \"shape\" = {\n        \"box\" {\n            def Mesh \"InVariant\"\n            {\n"
               "                point3f[] points = [(0, 0, 0)]\n            }\n        }\n    }\n")},
    };
    for (const auto& k : cases) {
        const auto p = inspect(".usda", k.text);
        const auto what = std::format("{}\n{}", k.name, show(p));
        expect(hasNote(p, note::references) && p.triangles == 12 && hasExtent(p, 2, 4, 6), what);
        expect(!hasNote(p, note::noGeometry), what);
    }
    CHECK(!hasNote(inspect(".usda", usdaLayer(mesh)), note::references));
    // Only a reference: nothing to draw, and the card says why.
    const auto empty = inspect(".usda", usdaLayer("def Xform \"A\" (\n    references = @./part.usd@\n)\n{\n}\n"));
    expect(empty.triangles == 0 && hasNote(empty, note::references) && hasNote(empty, note::noGeometry), show(empty));
    check(".usda", bytes(usdaLayer("def Xform \"A\" (\n    references = @./part.usd@\n)\n{\n}\n")));
}

EVE_TEST(scene_usda_left_handed_orientation) {
    if (!available()) return;
    const auto text = usdaLayer(usdaMesh("M", box(2, 4, 6), attr("uniform token orientation = \"leftHanded\"")));
    const auto p = inspect(".usda", text);
    expect(p.vertices == 8 && p.triangles == 12 && hasExtent(p, 2, 4, 6) && noNotes(p), show(p));
    check(".usda", bytes(text));
}

EVE_TEST(scene_usda_bad_indices) {
    if (!available()) return;
    struct Case {
        const char* name;
        std::string text;
        uint64_t triangles;
        bool damaged;
    };
    const Case cases[] = {
        {"a good triangle then one past the points", rawMesh("[3, 3]", "[0, 1, 2, 0, 1, 99]"), 1, true},
        {"a negative index", rawMesh("[3, 3]", "[0, 1, 2, 0, -1, 2]"), 1, true},
        {"a count that overruns the indices", rawMesh("[3, 9]", "[0, 1, 2, 0, 1, 2]"), 1, true},
        {"a negative count", rawMesh("[3, -1, 3]", "[0, 1, 2, 0, 2, 3]"), 1, true},
        {"counts that are missing indices", rawMesh("[3, 3]", "[0, 1, 2]"), 1, true},
        {"points that are not triples", rawMesh("[3]", "[0, 1, 2]", "[(0, 0, 0), (1, 0, 0), (1, 1)]"), 0, true},
        {"faces of fewer than three vertices", rawMesh("[2, 1, 0, 3]", "[0, 1, 2, 0, 1, 2]"), 1, false},
        {"more indices than the counts use", rawMesh("[3]", "[0, 1, 2, 3, 0, 1]"), 1, false},
        {"no indices", rawMesh("[3]", "[]"), 0, false},
        {"no counts", rawMesh("[]", "[0, 1, 2]"), 0, false},
        {"no points", rawMesh("[3]", "[0, 1, 2]", "[]"), 0, false},
        {"indices that are not integers", rawMesh("[3]", "[0, 1.5, 2]"), 1, false},
    };
    for (const auto& k : cases) {
        const auto p = survive(".usda", bytes(k.text));
        expect(p.has_value(), k.name);
        expect(p->triangles == k.triangles && hasNote(*p, note::damaged) == k.damaged, std::format("{}\n{}", k.name, show(*p)));
        expect(hasNote(*p, note::noGeometry) == (k.triangles == 0), k.name);
    }
}

EVE_TEST(scene_usda_non_finite_and_huge_values) {
    if (!available()) return;
    auto shape = box(2, 2, 2);
    shape.points[21] = NAN;
    shape.points[22] = INFINITY;
    const auto nan = inspect(".usda", usdaLayer(usdaMesh("M", shape)));
    expect(nan.vertices == 8 && nan.triangles == 12 && hasExtent(nan, 2, 2, 2), show(nan));
    shape.points[21] = shape.points[22] = 1e300;
    const auto huge = survive(".usda", bytes(usdaLayer(usdaMesh("M", shape))));
    CHECK(huge.has_value() && huge->triangles == 12 && huge->vertices == 8);
    // Numbers that do not fit a double or a token, and exponents out of range.
    const std::string overlong(200, '7');
    for (const auto* points : {"[(1e999, 0, 0), (1, 0, 0), (1, 1, 0)]", "[(-1e999, 0, 0), (1, 0, 0), (1, 1, 0)]", "[(1e-999, 0, 0), (1, 0, 0), (1, 1, 0)]"})
        CHECK(survive(".usda", bytes(rawMesh("[3]", "[0, 1, 2]", points))).has_value());
    CHECK(survive(".usda", bytes(rawMesh("[3]", "[0, 1, 2]", "[(" + overlong + ", 0, 0), (1, 0, 0), (1, 1, 0)]"))).has_value());
    CHECK(survive(".usda", bytes(rawMesh("[3]", "[99999999999999999999, 1, 2]"))).has_value());
    CHECK(survive(".usda", bytes(usdaLayer("", attr("metersPerUnit = " + overlong)))).has_value());
    CHECK(survive(".usda", bytes(usdaLayer(placed(attr("double3 xformOp:translate = (1e300, 1e300, 1e300)") + xformOrder("\"xformOp:translate\""), box(2, 2, 2), true)))).has_value());
}

EVE_TEST(scene_usda_deep_nesting_is_bounded) {
    if (!available()) return;
    // Up to the documented depth the mesh is drawn, beyond it the prim is skipped without recursing.
    const auto inside = inspect(".usda", usdaLayer(nested(32)));
    expect(inside.triangles == 12 && !hasNote(inside, note::partial), show(inside));
    for (const size_t depth : {size_t{33}, size_t{20'000}}) {
        const auto p = survive(".usda", bytes(usdaLayer(nested(depth))));
        expect(p.has_value() && p->triangles == 0 && hasNote(*p, note::partial) && hasNote(*p, note::noGeometry), std::format("{} levels", depth));
        expect(row(*p, L"Objects") == L"33", std::format("{} levels\n{}", depth, show(*p)));
    }
    // Brackets nested far deeper than anything sensible, closed or not.
    const std::string open(100'000, '['), close(100'000, ']');
    for (const auto& points : {open + close, open, "(" + open + close + ")"}) {
        const auto p = survive(".usda", bytes(rawMesh("[3]", "[0, 1, 2]", points)));
        CHECK(p.has_value() && p->triangles == 0);
    }
    const auto skipped = survive(".usda", bytes(usdaLayer(std::format("def Xform \"A\"\n{{\n    custom double[] deep = {}\n", open) + usdaMesh("M", box(1, 1, 1)) + "}\n")));
    CHECK(skipped.has_value());
    // Unclosed prims and strings.
    const std::string mesh = usdaMesh("M", box(2, 2, 2));
    const auto cut = survive(".usda", bytes(usdaLayer(mesh.substr(0, mesh.size() - 2))));
    CHECK(cut.has_value() && hasNote(*cut, note::damaged));
    CHECK(survive(".usda", bytes(usdaLayer("def Mesh \"M\n{\n    string s = \"never closed\n" + mesh))).has_value());
    CHECK(survive(".usda", bytes(usdaLayer("def Mesh \"M\"\n{\n    string s = \"\"\"never closed\n" + mesh))).has_value());
    CHECK(survive(".usda", bytes(usdaLayer("def Mesh \"M\"\n{\n    asset a = @@@never closed\n" + mesh))).has_value());
}

EVE_TEST(scene_usda_textures_and_materials_are_counted) {
    if (!available()) return;
    const auto shader = [](std::string_view name, std::string_view file) {
        return std::format("    def Shader \"{}\"\n    {{\n        asset inputs:file = @{}@\n    }}\n", name, file);
    };
    const auto text = usdaLayer("def Material \"Wood\"\n{\n" + shader("A", "./wood.png") + shader("B", "./wood.png") +
                                "}\ndef Material \"Metal\"\n{\n" + shader("C", "./metal.jpg") + "}\n" + usdaMesh("Crate", box(2, 4, 6)));
    const auto p = inspect(".usda", text);
    expect(row(p, L"Materials") == L"2" && row(p, L"Textures") == L"2", show(p));     // the same file twice is one texture
    expect(row(p, L"Objects") == L"6" && row(p, L"Meshes") == L"1" && p.triangles == 12, show(p));
}

EVE_TEST(scene_usda_large_mesh_spans_many_read_chunks) {
    if (!available()) return;
    const auto text = usdaLayer(usdaMesh("Terrain", grid(150)));
    CHECK(text.size() > 400'000);
    const auto p = inspect(".usda", text);
    expect(p.vertices == 151u * 151u && p.triangles == 45'000u && hasExtent(p, 150, 150, 0) && noNotes(p), show(p));
}

EVE_TEST(scene_usda_empty_and_garbage_cards) {
    if (!available()) return;
    const std::string empty = "#usda 1.0\n";
    check(".usda", bytes(empty));
    const auto p = inspect(".usda", empty);
    expect(p.triangles == 0 && hasNote(p, note::noGeometry) && row(p, L"Format") == L"USDA 1.0", show(p));
    CHECK(row(p, L"Geometry").empty() && row(p, L"Objects").empty() && row(p, L"Bounding box").empty());
    CHECK(row(inspect(".usda", "#usda\n"), L"Format") == L"USDA");
    const auto bare = inspect(".usda", "#usda 1.0\n(\n)\ndef Xform \"A\"\n{\n}\n");
    CHECK(row(bare, L"Objects") == L"1" && hasNote(bare, note::noGeometry));
    // Junk after a good header, and text that merely looks like a layer.
    std::string junk = "#usda 1.0\n";
    for (int i = 0; i < 4000; ++i) junk += static_cast<char>(1 + (i * 37) % 250);
    const auto found = survive(".usda", bytes(junk));
    CHECK(found.has_value() && found->triangles == 0);
    for (const char* text : {"#usda 1.0\n}}}}))))]]]]", "#usda 1.0\ndef", "#usda 1.0\ndef Mesh", "#usda 1.0\n(((", "#usda 1.0\n\"", "#usda 1.0\n@@@",
                             "#usda 1.0\n<", "#usda 1.0\ndef Mesh \"M\" (\n", "#usda 1.0\n= = = =", "#usda 1.0\n\x01\x02\x03\xff\xfe"})
        CHECK(survive(".usda", bytes(text)).has_value());
}

EVE_TEST(scene_usda_labels_are_translated_to_french) {
    if (!available()) return;
    const auto text = usdaLayer("def Material \"M\"\n{\n}\n" + usdaMesh("Crate", box(2, 4, 6)),
                                "    upAxis = \"Y\"\n    metersPerUnit = 0.01\n    doc = \"Blender v4.2\"\n    subLayers = [@./base.usda@]\n");
    auto doc = openFrench(".usda", bytes(text));
    const auto p = take(doc.handler->read_properties(doc));
    CHECK(row(p, L"G\u00e9om\u00e9trie") == L"8 sommets | 12 triangles");
    CHECK(row(p, L"Bo\u00eete englobante") == L"X 2 \u00d7 Y 4 \u00d7 Z 6");
    CHECK(row(p, L"Axe vertical") == L"Y" && row(p, L"M\u00e8tres par unit\u00e9") == L"0.01");
    CHECK(row(p, L"Objets") == L"2" && row(p, L"Maillages") == L"1");
    CHECK(row(p, L"G\u00e9n\u00e9rateur") == L"Blender v4.2" && row(p, L"Mat\u00e9riaux") == L"1");
    CHECK(p.comment.starts_with(L"8 sommets | 12 triangles | "));
    CHECK(std::ranges::any_of(p.details, [](const auto& detail) { return detail.second == L"Les r\u00e9f\u00e9rences et variantes ne sont pas suivies"; }));
    for (const auto* english : {L"Geometry", L"Bounding box", L"Up axis", L"Meters per unit", L"Objects", L"Meshes", L"Generator", L"Materials"})
        CHECK(row(p, english).empty());

    const std::string stub = "#usda 1.0\n";
    auto cardDoc = openFrench(".usda", bytes(stub));
    const auto card = take(cardDoc.handler->read_properties(cardDoc));
    CHECK(std::ranges::any_of(card.details, [](const auto& detail) { return detail.second == L"Aucun maillage ni forme trouv\u00e9"; }));
}

EVE_TEST(scene_usda_truncation) {
    if (!available()) return;
    for (const auto& [name, text] : usdaSamples()) survive_truncation(".usda", buffer(text));
}

EVE_TEST(scene_usda_fuzz) {
    if (!available()) return;
    uint32_t seed = 11;
    for (const auto& [name, text] : usdaSamples()) {
        fuzz(".usda", bytes(text), 120, seed);
        fuzzText(".usda", text, 200, seed++);
    }
}

EVE_TEST(scene_usdz_reads_the_first_layer) {
    if (!available()) return;
    const Buffer wood = solidPng(4, 4, 0x8B5A2B), sky = solidJpeg(4, 4);
    const auto crate = buffer(zLayer(usdaMesh("Crate", box(2, 4, 6)))), decoy = buffer(zLayer(usdaMesh("Decoy", box(10, 10, 10))));
    for (const bool store : {true, false}) {
        const auto zip = packZipBytes({{"models/Scene.USDA", crate}, {"textures/", {}}, {"textures/wood.png", wood},
                                       {"textures/SKY.JPG", sky}, {"decoy.usda", decoy}, {"readme.txt", buffer("hello")}}, store);
        const auto p = inspect(".usdz", zip);
        const auto what = std::format("stored {}\n{}", store, show(p));
        expect(p.vertices == 8 && p.triangles == 12 && hasExtent(p, 2, 4, 6), what);
        expect(row(p, L"Format") == L"USDZ (USDA 1.0)" && noNotes(p), what);
        expect(row(p, L"Textures") == L"2" && row(p, L"Files") == L"5", what);
        expect(row(p, L"Up axis") == L"Z" && row(p, L"Objects") == L"1", what);
        if (store) check(".usdz", zip);
    }
    // The first layer is the scene, whatever its name; the other layers are only files.
    CHECK(hasExtent(inspect(".usdz", packZipBytes({{"decoy.usda", decoy}, {"scene.usda", crate}}, true)), 10, 10, 10));
    // A .usd entry holds either flavour.
    const auto usd = inspect(".usdz", packZipBytes({{"scene.usd", crate}}, true));
    CHECK(usd.triangles == 12 && row(usd, L"Format") == L"USDZ (USDA 1.0)");
    const auto binary = inspect(".usdz", packZipBytes({{"scene.usd", crateVersion(8)}}, true));
    CHECK(binary.triangles == 13 && row(binary, L"Format") == L"USDZ (USDC 0.8.0)");
}

EVE_TEST(scene_usdz_with_a_crate_layer) {
    if (!available()) return;
    const Buffer wood = solidPng(4, 4, 0x8B5A2B);
    for (const bool store : {true, false}) {
        const auto zip = packZipBytes({{"scene.usdc", crateVersion(8)}, {"tex/wood.png", wood}}, store);
        const auto p = inspect(".usdz", zip);
        const auto what = std::format("stored {}\n{}", store, show(p));
        expect(p.vertices == 11 && p.triangles == 13 && hasExtent(p, 11, 2, 1.5), what);
        expect(row(p, L"Format") == L"USDZ (USDC 0.8.0)" && row(p, L"Textures") == L"1" && row(p, L"Files") == L"2", what);
        expect(row(p, L"Up axis") == L"Z" && row(p, L"Meters per unit") == L"0.01" && noNotes(p), what);
        if (!store) check(".usdz", zip);
    }
}

EVE_TEST(scene_usdz_textures_count_the_larger_of_the_two_lists) {
    if (!available()) return;
    const Buffer wood = solidPng(4, 4, 0x8B5A2B);
    const auto shader = [](int i) { return std::format("def Shader \"S{0}\"\n{{\n    asset inputs:file = @./t{0}.png@\n}}\n", i); };
    std::string prims = usdaMesh("Crate", box(2, 4, 6));
    for (int i = 0; i < 5; ++i) prims += shader(i);
    const auto layer = buffer(zLayer(prims));
    // Five distinct textures in the layer and three in the package: five.
    const auto many = inspect(".usdz", packZipBytes({{"scene.usda", layer}, {"a.png", wood}, {"b.png", wood}, {"c.PNG", wood}}, true));
    CHECK(row(many, L"Textures") == L"5");
    // One in the layer and three in the package: three.
    const auto few = inspect(".usdz", packZipBytes({{"scene.usda", buffer(zLayer(usdaMesh("Crate", box(2, 4, 6)) + shader(0)))}, {"a.png", wood}, {"b.exr", wood}, {"c.ktx2", wood}}, true));
    CHECK(row(few, L"Textures") == L"3");
}

EVE_TEST(scene_usdz_without_a_layer_is_a_card) {
    if (!available()) return;
    const Buffer wood = solidPng(4, 4, 0x8B5A2B);
    const auto zip = packZipBytes({{"textures/", {}}, {"textures/wood.png", wood}, {"readme.txt", buffer("hello")}, {"layer.usda.txt", buffer("#usda 1.0\n")}});
    check(".usdz", zip);
    const auto p = inspect(".usdz", zip);
    expect(p.triangles == 0 && p.vertices == 0 && hasNote(p, note::noLayer) && hasNote(p, note::noGeometry), show(p));
    CHECK(row(p, L"Format") == L"USDZ" && row(p, L"Textures") == L"1" && row(p, L"Files") == L"3");
    // An archive without entries is not a package at all.
    CHECK(!opens(".usdz", packZipBytes({})));
}

EVE_TEST(scene_usdz_layer_problems_are_cards) {
    if (!available()) return;
    const std::string text = zLayer(usdaMesh("Crate", box(2, 4, 6)));
    // Content that is not a layer at all.
    const auto garbage = inspect(".usdz", packZipBytes({{"scene.usda", buffer("this is not a layer")}, {"a.png", solidPng(4, 4, 0xFF0000)}}, true));
    expect(hasNote(garbage, note::damaged) && hasNote(garbage, note::noGeometry) && row(garbage, L"Format") == L"USDZ (USD)", show(garbage));
    CHECK(row(garbage, L"Textures") == L"1");
    // A layer without geometry is a card, not an error.
    const auto nothing = inspect(".usdz", packZipBytes({{"scene.usda", buffer("#usda 1.0\ndef Xform \"A\"\n{\n}\n")}}, true));
    expect(hasNote(nothing, note::noGeometry) && !hasNote(nothing, note::damaged) && row(nothing, L"Format") == L"USDZ (USDA 1.0)", show(nothing));
    // Headers that claim more than the limit: nothing is extracted.
    const auto huge = inspect(".usdz", claimedSize(text, 300u << 20));
    expect(hasNote(huge, note::tooLarge) && hasNote(huge, note::noGeometry) && huge.triangles == 0 && row(huge, L"Format") == L"USDZ (USD)", show(huge));
    // Headers that claim less than the real size, and data that does not inflate.
    const auto lying = inspect(".usdz", claimedSize(text, 16));
    expect(hasNote(lying, note::damaged) && lying.triangles == 0, show(lying));
    auto flipped = packZip({{"scene.usda", text}});
    for (size_t i = 0; i < 12; ++i) flipped[40 + i] ^= std::byte{0x5A};
    const auto broken = survive(".usdz", flipped);
    CHECK(broken.has_value() && broken->triangles == 0);
    // More entries than a package may hold.
    std::vector<std::pair<std::string, Buffer>> crowd;
    for (int i = 0; i < 20'001; ++i) crowd.emplace_back(std::format("f{}.txt", i), Buffer{std::byte{'x'}});
    const auto many = survive(".usdz", packZipBytes(crowd, true));
    expect(many.has_value() && hasNote(*many, note::damaged) && hasNote(*many, note::noGeometry) && row(*many, L"Format") == L"USDZ", many ? show(*many) : "not opened");
}

EVE_TEST(scene_usdz_truncation) {
    if (!available()) return;
    for (const auto& [name, data] : usdzSamples()) survive_truncation(".usdz", data);
}

EVE_TEST(scene_usdz_fuzz) {
    if (!available()) return;
    uint32_t seed = 31;
    for (const auto& [name, data] : usdzSamples()) {
        fuzz(".usdz", data, 150, seed);
        fuzzFields(".usdz", data, 150, seed++);
    }
}
