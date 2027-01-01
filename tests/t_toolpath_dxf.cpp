#include "t_toolpath.h"
#include <limits>

namespace {
using namespace tests;
using namespace tests::tp;

struct Layer {
    std::string_view name;
    int color = 7, flags = 0;
};
using Vertex = std::array<double, 3>;    // x, y, bulge

enum class Type { text, real, i16, i32 };
Type typeOf(int code) {
    if (code < 10 || (code >= 100 && code <= 102) || (code >= 300 && code <= 369) || code == 999 || (code >= 1000 && code <= 1009)) return Type::text;
    if (code < 60 || (code >= 110 && code <= 149) || (code >= 210 && code <= 239) || (code >= 1010 && code <= 1059)) return Type::real;
    if (code < 90 || (code >= 270 && code <= 289) || (code >= 370 && code <= 409)) return Type::i16;
    if (code < 100 || (code >= 420 && code <= 459)) return Type::i32;
    return Type::text;
}

// A DXF file as group-code/value pairs that can be written as ASCII (any line ending) or as binary DXF.
class Dxf {
public:
    template <class T>
    Dxf& g(int code, const T& value) {
        if constexpr (std::is_convertible_v<const T&, std::string_view>)
            pairs_.emplace_back(code, std::string(std::string_view(value)));
        else
            pairs_.emplace_back(code, std::format("{}", value));
        return *this;
    }
    Dxf& section(std::string_view name) { return g(0, "SECTION").g(2, name); }
    Dxf& end() { return g(0, "ENDSEC"); }
    Dxf& finish() { return g(0, "EOF"); }
    Dxf& header(std::string_view version = "AC1032", int units = 0) {
        section("HEADER").g(9, "$ACADVER").g(1, version);
        if (units) g(9, "$INSUNITS").g(70, units);
        return end();
    }
    Dxf& layers(std::initializer_list<Layer> list) {
        section("TABLES").g(0, "TABLE").g(2, "LAYER").g(70, list.size());
        for (const auto& layer : list)
            g(0, "LAYER").g(2, layer.name).g(70, layer.flags).g(62, layer.color).g(6, "CONTINUOUS");
        return g(0, "ENDTAB").end();
    }
    Dxf& entities() { return section("ENTITIES"); }
    Dxf& block(std::string_view name, double x = 0, double y = 0) {
        return g(0, "BLOCK").g(8, "0").g(2, name).g(70, 0).g(10, x).g(20, y).g(30, 0).g(3, name);
    }
    Dxf& endblock() { return g(0, "ENDBLK").g(8, "0"); }

    Dxf& line(double x0, double y0, double x1, double y1, std::string_view layer = "0", int color = 256) {
        g(0, "LINE").g(8, layer);
        if (color != 256) g(62, color);
        return g(10, x0).g(20, y0).g(30, 0).g(11, x1).g(21, y1).g(31, 0);
    }
    Dxf& circle(double x, double y, double radius) {
        return g(0, "CIRCLE").g(8, "0").g(10, x).g(20, y).g(30, 0).g(40, radius);
    }
    Dxf& arc(double x, double y, double radius, double from, double to) {
        return g(0, "ARC").g(8, "0").g(10, x).g(20, y).g(30, 0).g(40, radius).g(50, from).g(51, to);
    }
    Dxf& lwpolyline(std::initializer_list<Vertex> vertices, bool closed = false) {
        g(0, "LWPOLYLINE").g(8, "0").g(90, vertices.size()).g(70, closed ? 1 : 0);
        for (const auto& [x, y, bulge] : vertices) {
            g(10, x).g(20, y);
            if (bulge != 0) g(42, bulge);
        }
        return *this;
    }
    Dxf& polyline(std::initializer_list<std::array<double, 3>> vertices, int flags) {
        g(0, "POLYLINE").g(8, "0").g(66, 1).g(10, 0).g(20, 0).g(30, 0).g(70, flags);
        for (const auto& [x, y, z] : vertices) g(0, "VERTEX").g(8, "0").g(10, x).g(20, y).g(30, z).g(70, flags & 8 ? 32 : 0);
        return g(0, "SEQEND").g(8, "0");
    }
    Dxf& insert(std::string_view name, double x, double y, std::string_view layer = "0", double scale = 1,
                double angle = 0, int color = 256) {
        g(0, "INSERT").g(8, layer);
        if (color != 256) g(62, color);
        g(2, name).g(10, x).g(20, y).g(30, 0);
        if (scale != 1) g(41, scale).g(42, scale).g(43, scale);
        if (angle != 0) g(50, angle);
        return *this;
    }
    Dxf& array(int columns, int rows, double dx, double dy) { return g(70, columns).g(71, rows).g(44, dx).g(45, dy); }

    [[nodiscard]] std::string ascii(std::string_view eol = "\n", bool pad = true) const {
        std::string out;
        for (const auto& [code, value] : pairs_) {
            out += pad ? std::format("{:>3}", code) : std::format("{}", code);
            out += eol;
            out += value;
            out += eol;
        }
        return out;
    }
    // `wide`: 16-bit group codes (R13 and later); otherwise 8-bit codes with an escape for the large ones (R12).
    [[nodiscard]] std::string binary(bool wide = true) const {
        std::string out = "AutoCAD Binary DXF\r\n";
        out += '\x1a';
        out += '\0';
        const auto put = [&](auto value) { out.append(reinterpret_cast<const char*>(&value), sizeof value); };
        for (const auto& [code, value] : pairs_) {
            if (wide) {
                put(static_cast<uint16_t>(code));
            } else if (code < 255) {
                put(static_cast<uint8_t>(code));
            } else {
                put(static_cast<uint8_t>(255));
                put(static_cast<uint16_t>(code));
            }
            switch (typeOf(code)) {
            case Type::text: out += value, out += '\0'; break;
            case Type::real: put(std::strtod(value.c_str(), nullptr)); break;
            case Type::i16: put(static_cast<int16_t>(std::stol(value))); break;
            case Type::i32: put(static_cast<int32_t>(std::stol(value))); break;
            }
        }
        return out;
    }

private:
    std::vector<std::pair<int, std::string>> pairs_;
};

// A complete drawing around `body`, which adds entities.
Dxf drawing(const std::function<void(Dxf&)>& body) {
    Dxf d;
    d.header().entities();
    body(d);
    d.end().finish();
    return d;
}
std::wstring extentsOf(const Dxf& dxf) {
    const auto text = dxf.ascii();
    return detail(props(openEnglish(".dxf", bytes(text))), L"Drawing extents");
}
Document openDxf(const Dxf& dxf) {
    const auto text = dxf.ascii();
    return openEnglish(".dxf", bytes(text));
}
Bitmap thumbOf(const Dxf& dxf, UINT side = 256) {
    const auto text = dxf.ascii();
    return thumb(openEnglish(".dxf", bytes(text)), side);
}
double firstNumber(const std::wstring& text) { return std::stod(narrow(text)); }

// The four-line plan used by several tests; the last two lines sit on layers that are switched off or frozen.
Dxf plan(bool hidden = true, std::string_view version = "AC1032") {
    Dxf d;
    d.header(version, 4).layers({{"WALLS", 1}, {"DOORS", 3}, {"WINDOWS", 5}, {"OFF", -2}, {"FROZEN", 2, 1}});
    d.entities().line(0, 0, 100, 0, "WALLS").line(0, 50, 100, 50, "DOORS").line(0, 25, 100, 25, "WINDOWS");
    if (hidden) d.line(0, 0, 300, 300, "OFF").line(0, 300, 300, 0, "FROZEN");
    return d.end().finish();
}

EVE_TEST(toolpath_dxf_probe) {
    if (!available(".dxf")) return;
    CHECK(accepted(".dxf", "  0\nSECTION\n  2\nHEADER\n  9\n$ACADVER\n  1\nAC1027\n  0\nENDSEC\n  0\nEOF\n"));
    CHECK(accepted(".dxf", "0\r\nSECTION\r\n2\r\nENTITIES\r\n0\r\nENDSEC\r\n0\r\nEOF\r\n"));
    CHECK(accepted(".dxf", "\xEF\xBB\xBF  0\nSECTION\n  2\nHEADER\n"));
    CHECK(accepted(".dxf", "999\nwritten by a tool\n  0\nSECTION\n  2\nHEADER\n"));
    CHECK(accepted(".dxf", "  0\nEOF\n"));
    CHECK(accepted(".dxf", "AutoCAD Binary DXF\r\n\x1a"));                // a cut binary file is still a DXF
    CHECK(accepted(".dxf", "  0\nSECTION"));                              // cut inside the first pair
    CHECK(!accepted(".dxf", "hello, this is not a drawing\n"));
    CHECK(!accepted(".dxf", "G28\nG1 X10 Y10 E1\nM104 S200\n"));
    CHECK(!accepted(".dxf", "ISO-10303-21;\nHEADER;\nENDSEC;\n"));
    CHECK(!accepted(".dxf", "  1\nSECTION\n  2\nHEADER\n"));              // the first group must be 0 (or a 999 comment)
    CHECK(!accepted(".dxf", "  0\nLINE\n  8\n0\n"));                        // no SECTION: not a drawing
    CHECK(!accepted(".dxf", std::string_view("\x00\x01\x02\x03\xff\xfe garbage", 14)));
    CHECK(!accepted(".dxf", std::string(200, 'A')));
    const std::string iges = std::format("{:<72}S{:>7}\n", "IGES sample", 1);
    CHECK(!accepted(".dxf", iges));
}

EVE_TEST(toolpath_dxf_header_layers_and_entities) {
    if (!available(".dxf")) return;
    const auto text = plan().ascii(), reference = plan(false).ascii();
    const auto doc = openEnglish(".dxf", bytes(text));
    const auto p = props(doc);
    CHECK_TEXT(detail(p, L"DXF version"), L"AutoCAD 2018 (AC1032)");
    CHECK_TEXT(detail(p, L"Drawing units"), L"mm");
    CHECK_TEXT(detail(p, L"Drawing extents"), L"100 \u00d7 50 mm");      // the switched-off layers do not count
    CHECK_TEXT(detail(p, L"CAD layers"), L"6");
    CHECK_TEXT(detail(p, L"Layer names"), L"WALLS, DOORS, WINDOWS, OFF, FROZEN");
    CHECK_TEXT(detail(p, L"Drawing entities"), L"5");
    CHECK_TEXT(detail(p, L"Entity types"), L"LINE 5");
    CHECK(!hasDetail(p, L"Block definitions"));
    CHECK(!hasDetail(p, L"Note"));
    CHECK_TEXT(p.comment, L"DXF version: AutoCAD 2018 (AC1032) | Drawing extents: 100 \u00d7 50 mm");
    CHECK(p.bytes == text.size());

    const auto image = thumb(doc, 256);
    CHECK(dominant(image, 0) > 40);                 // WALLS (ACI 1), DOORS (ACI 3) and WINDOWS (ACI 5)
    CHECK(dominant(image, 1) > 40);
    CHECK(dominant(image, 2) > 40);
    // the hidden lines neither draw nor stretch the fit: removing them changes nothing
    CHECK(same(image, thumb(openEnglish(".dxf", bytes(reference)), 256)));
    CHECK(colors(preview(doc, 512)) > 12);

    // layers: the default layer "0" is named only when it is the sole one, and the list is cut after five
    const auto names = [](const Dxf& dxf) {
        const auto source = dxf.ascii();
        const auto p2 = props(openEnglish(".dxf", bytes(source)));
        return std::pair{detail(p2, L"CAD layers"), detail(p2, L"Layer names")};
    };
    CHECK(names(drawing([](Dxf& d) { d.line(0, 0, 1, 1); })) == std::pair(std::wstring(L"1"), std::wstring(L"0")));
    Dxf many;
    many.header().layers({{"A"}, {"B"}, {"C"}, {"D"}, {"E"}, {"F"}, {"G"}, {"H"}}).entities().line(0, 0, 1, 1, "H").end().finish();
    CHECK(names(many) == std::pair(std::wstring(L"9"), std::wstring(L"A, B, C, D, E, \u2026")));
}

EVE_TEST(toolpath_dxf_versions_and_units) {
    if (!available(".dxf")) return;
    struct Row {
        std::string_view code;
        std::wstring_view name;
    };
    for (const auto& [code, name] : {Row{"AC1009", L"AutoCAD R12 (AC1009)"}, Row{"AC1015", L"AutoCAD 2000 (AC1015)"},
                                     Row{"AC1018", L"AutoCAD 2004 (AC1018)"}, Row{"AC1021", L"AutoCAD 2007 (AC1021)"},
                                     Row{"AC1024", L"AutoCAD 2010 (AC1024)"}, Row{"AC1027", L"AutoCAD 2013 (AC1027)"},
                                     Row{"AC9999", L"AC9999"}}) {
        Dxf d;
        d.header(code).entities().line(0, 0, 1, 1).end().finish();
        const auto text = d.ascii();
        CHECK_TEXT(detail(props(openEnglish(".dxf", bytes(text))), L"DXF version"), name);
    }
    struct Unit {
        int code;
        std::wstring_view name;
    };
    for (const auto& [code, name] : {Unit{1, L"in"}, Unit{2, L"ft"}, Unit{4, L"mm"}, Unit{5, L"cm"}, Unit{6, L"m"},
                                     Unit{0, L""}, Unit{99, L""}}) {
        Dxf d;
        d.header("AC1027", code).entities().line(0, 0, 3, 2).end().finish();
        const auto text = d.ascii();
        const auto p = props(openEnglish(".dxf", bytes(text)));
        CHECK_TEXT(detail(p, L"Drawing units"), name);
        CHECK_TEXT(detail(p, L"Drawing extents"), name.empty() ? std::wstring(L"3 \u00d7 2") : L"3 \u00d7 2 " + std::wstring(name));
    }
}

EVE_TEST(toolpath_dxf_entity_extents) {
    if (!available(".dxf")) return;
    struct Shape {
        std::string_view name;
        std::function<void(Dxf&)> draw;
        std::wstring_view extents;
    };
    const std::array<std::array<double, 2>, 4> bezier{{{0, 0}, {0, 10}, {10, 10}, {10, 0}}};
    const std::vector<Shape> shapes = {
        {"LINE", [](Dxf& d) { d.line(-5, 3, 20, 13); }, L"25 \u00d7 10"},
        {"CIRCLE", [](Dxf& d) { d.circle(5, 5, 10); }, L"20 \u00d7 20"},
        {"ARC", [](Dxf& d) { d.arc(0, 0, 10, 0, 90); }, L"10 \u00d7 10"},
        {"ARC across 0 degrees", [](Dxf& d) { d.arc(0, 0, 10, 270, 90); }, L"10 \u00d7 20"},
        {"ARC with a mirrored extrusion",
         [](Dxf& d) { d.arc(0, 0, 10, 0, 90).g(210, 0).g(220, 0).g(230, -1).line(0, 0, 10, 0); }, L"20 \u00d7 10"},
        {"LWPOLYLINE with a bulge", [](Dxf& d) { d.lwpolyline({{0, 0, 1}, {10, 0, 0}}); }, L"10 \u00d7 5"},
        {"closed LWPOLYLINE", [](Dxf& d) { d.lwpolyline({{0, 0, 0}, {10, 0, 0}, {10, 10, 0}, {0, 10, 0}}, true); }, L"10 \u00d7 10"},
        {"ELLIPSE",
         [](Dxf& d) { d.g(0, "ELLIPSE").g(8, "0").g(10, 0).g(20, 0).g(30, 0).g(11, 10).g(21, 0).g(31, 0).g(40, 0.5).g(41, 0).g(42, 6.283185307179586); },
         L"20 \u00d7 10"},
        {"SPLINE",
         [&](Dxf& d) {
             d.g(0, "SPLINE").g(8, "0").g(70, 8).g(71, 3).g(72, 8).g(73, 4);
             for (const double knot : {0., 0., 0., 0., 1., 1., 1., 1.}) d.g(40, knot);
             for (const auto& [x, y] : bezier) d.g(10, x).g(20, y).g(30, 0);
         },
         L"10 \u00d7 7.5"},                                                       // the curve, not the control polygon
        {"3DFACE",
         [](Dxf& d) { d.g(0, "3DFACE").g(8, "0").g(10, 0).g(20, 0).g(30, 0).g(11, 10).g(21, 0).g(31, 0).g(12, 10).g(22, 10).g(32, 0).g(13, 0).g(23, 10).g(33, 0); },
         L"10 \u00d7 10"},
        {"SOLID",
         [](Dxf& d) { d.g(0, "SOLID").g(8, "0").g(10, 0).g(20, 0).g(30, 0).g(11, 10).g(21, 0).g(31, 0).g(12, 0).g(22, 5).g(32, 0).g(13, 10).g(23, 5).g(33, 0); },
         L"10 \u00d7 5"},
        {"POINT", [](Dxf& d) { d.line(0, 0, 1, 0).g(0, "POINT").g(8, "0").g(10, 5).g(20, 5).g(30, 0); }, L"5 \u00d7 5"},
        {"TEXT", [](Dxf& d) { d.g(0, "TEXT").g(8, "0").g(10, 10).g(20, 10).g(30, 0).g(40, 2).g(1, "Hello").g(50, 0); }, L"6 \u00d7 2"},
        {"MTEXT", [](Dxf& d) { d.g(0, "MTEXT").g(8, "0").g(10, 10).g(20, 10).g(30, 0).g(40, 2).g(71, 1).g(1, "Hello"); }, L"6 \u00d7 2"},
        {"POLYLINE", [](Dxf& d) { d.polyline({{0, 0, 0}, {10, 0, 0}, {10, 5, 0}}, 0); }, L"10 \u00d7 5"},
        {"3D POLYLINE", [](Dxf& d) { d.polyline({{0, 0, 0}, {10, 0, 5}, {10, 10, 0}}, 8); }, L"10 \u00d7 10"},
        {"polyface mesh",
         [](Dxf& d) {
             d.g(0, "POLYLINE").g(8, "0").g(66, 1).g(10, 0).g(20, 0).g(30, 0).g(70, 64).g(71, 4).g(72, 1);
             for (const auto& [x, y] : std::array<std::array<double, 2>, 4>{{{0, 0}, {10, 0}, {10, 5}, {0, 5}}})
                 d.g(0, "VERTEX").g(8, "0").g(10, x).g(20, y).g(30, 0).g(70, 192);
             d.g(0, "VERTEX").g(8, "0").g(10, 0).g(20, 0).g(30, 0).g(70, 128).g(71, 1).g(72, 2).g(73, 3).g(74, 4);
             d.g(0, "SEQEND").g(8, "0");
         },
         L"10 \u00d7 5"},
        {"paper space alone", [](Dxf& d) { d.line(0, 0, 10, 0).g(67, 1); }, L"10 \u00d7 0"},
        {"paper space ignored next to model space", [](Dxf& d) { d.line(0, 0, 10, 0).g(67, 1).line(0, 0, 0, 5); }, L"0 \u00d7 5"},
    };
    for (const auto& shape : shapes) {
        const auto found = extentsOf(drawing(shape.draw));
        if (found != shape.extents)
            throw std::runtime_error(std::format("{}: expected \"{}\" but found \"{}\"", shape.name, narrow(shape.extents), narrow(found)));
    }
}

EVE_TEST(toolpath_dxf_closed_polylines_and_unsupported_entities) {
    if (!available(".dxf")) return;
    // the closed flag draws the last edge: the same picture as writing the first vertex again
    const auto closed = drawing([](Dxf& d) { d.lwpolyline({{0, 0, 0}, {30, 0, 0}, {30, 20, 0}, {0, 20, 0}}, true); });
    const auto explicitLoop = drawing([](Dxf& d) { d.lwpolyline({{0, 0, 0}, {30, 0, 0}, {30, 20, 0}, {0, 20, 0}, {0, 0, 0}}); });
    CHECK(same(thumbOf(closed), thumbOf(explicitLoop)));
    const auto open = drawing([](Dxf& d) { d.lwpolyline({{0, 0, 0}, {30, 0, 0}, {30, 20, 0}, {0, 20, 0}}); });
    CHECK(!same(thumbOf(closed), thumbOf(open)));

    // dimensions draw their block, leaders their vertices; hatches and unknown objects are counted but not drawn
    Dxf d;
    d.header().section("BLOCKS").block("*D1").line(0, 0, 10, 0).endblock().end();
    d.entities().g(0, "DIMENSION").g(8, "0").g(2, "*D1").g(10, 5).g(20, 5).g(30, 0).g(70, 0);
    d.g(0, "LEADER").g(8, "0").g(71, 1).g(76, 3).g(10, 0).g(20, 0).g(30, 0).g(10, 5).g(20, 5).g(30, 0).g(10, 10).g(20, 5).g(30, 0);
    d.g(0, "HATCH").g(8, "0").g(10, 0).g(20, 0).g(30, 0).g(2, "SOLID").g(70, 1).g(91, 1).g(10, -500).g(20, -500);
    d.g(0, "ACAD_PROXY_ENTITY").g(8, "0").g(10, 900).g(20, 900).g(30, 0);
    d.end().finish();
    const auto text = d.ascii();
    const auto p = props(openEnglish(".dxf", bytes(text)));
    CHECK_TEXT(detail(p, L"Drawing extents"), L"10 \u00d7 5");
    CHECK_TEXT(detail(p, L"Drawing entities"), L"4");
    CHECK_TEXT(detail(p, L"Entity types"), L"ACAD_PROXY_ENTITY 1, DIMENSION 1, HATCH 1, LEADER 1");
    CHECK(!hasDetail(p, L"Block definitions"));          // "*D1" is an anonymous block
}

EVE_TEST(toolpath_dxf_nested_inserts) {
    if (!available(".dxf")) return;
    const auto withBlocks = [](const std::function<void(Dxf&)>& body) {
        Dxf d;
        d.header().section("BLOCKS");
        d.block("A").line(0, 0, 1, 0).insert("B", 1, 0, "0", 1, 90).endblock();
        d.block("B").line(0, 0, 1, 0).endblock();
        d.block("P", 5, 5).line(5, 5, 6, 5).endblock();
        d.end().entities();
        body(d);
        d.end().finish();
        return d;
    };
    const auto nested = withBlocks([](Dxf& d) { d.insert("A", 10, 10, "0", 3); });
    CHECK_TEXT(extentsOf(nested), L"3 \u00d7 3");       // A's own line and B, rotated by 90 degrees, scaled by 3 and moved
    struct Row {
        std::string_view name;
        std::function<void(Dxf&)> body;
        std::wstring_view extents;
    };
    const std::vector<Row> rows = {
        {"scaled and rotated", [](Dxf& d) { d.insert("B", 100, 200, "0", 2, 90).insert("B", 0, 0); }, L"100 \u00d7 202"},
        {"array", [](Dxf& d) { d.insert("B", 0, 0).array(3, 2, 5, 7); }, L"11 \u00d7 7"},
        {"rotated array", [](Dxf& d) { d.insert("B", 0, 0, "0", 1, 90).array(2, 1, 5, 0); }, L"0 \u00d7 6"},
        {"base point", [](Dxf& d) { d.insert("P", 0, 0).line(0, 0, 0, 10); }, L"1 \u00d7 10"},
        {"negative scale", [](Dxf& d) { d.insert("B", 0, 0, "0", -1).line(0, 0, 5, 0); }, L"6 \u00d7 0"},
        {"unknown block", [](Dxf& d) { d.insert("MISSING", 50, 50).line(0, 0, 2, 0); }, L"2 \u00d7 0"},
    };
    for (const auto& row : rows) {
        const auto found = extentsOf(withBlocks(row.body));
        if (found != row.extents)
            throw std::runtime_error(std::format("{}: expected \"{}\" but found \"{}\"", row.name, narrow(row.extents), narrow(found)));
    }
    const auto text = nested.ascii();
    const auto p = props(openEnglish(".dxf", bytes(text)));
    CHECK_TEXT(detail(p, L"Block definitions"), L"3");
    CHECK_TEXT(detail(p, L"Entity types"), L"INSERT 1");

    // blocks written after the entities (some exporters do that) give the same picture
    Dxf late;
    late.header().entities().insert("A", 10, 10, "0", 3).end().section("BLOCKS");
    late.block("A").line(0, 0, 1, 0).insert("B", 1, 0, "0", 1, 90).endblock().block("B").line(0, 0, 1, 0).endblock().end().finish();
    CHECK(same(thumbOf(nested), thumbOf(late)));
}

EVE_TEST(toolpath_dxf_insert_cycles_and_limits) {
    if (!available(".dxf")) return;
    // C inserts D and D inserts C; E inserts itself: every block is expanded once per chain, nothing loops
    Dxf cycle;
    cycle.header().section("BLOCKS");
    cycle.block("C").line(0, 0, 1, 1).insert("D", 0, 0).endblock();
    cycle.block("D").line(0, 0, 2, 0).insert("C", 0, 0).endblock();
    cycle.block("E").line(0, 0, 0, 3).insert("E", 1, 0).endblock();
    cycle.end().entities().line(0, 0, 10, 0).insert("C", 0, 0).insert("E", 0, 0).end().finish();
    const auto cycleDoc = openDxf(cycle);
    const auto cycleProps = props(cycleDoc);
    CHECK_TEXT(detail(cycleProps, L"Drawing extents"), L"10 \u00d7 3");
    CHECK(!hasDetail(cycleProps, L"Note"));
    (void)thumb(cycleDoc, 128);

    // 10,000 nested levels: only the first levels are followed, and the file says so
    const auto chain = [](int levels) {
        Dxf d;
        d.header().section("BLOCKS");
        for (int i = 0; i < levels; ++i) {
            d.block(std::format("N{}", i)).line(0, 0, 1, 0);
            if (i + 1 < levels) d.insert(std::format("N{}", i + 1), 1, 0);
            d.endblock();
        }
        d.end().entities().line(0, 0, 0, 5).insert("N0", 0, 0).end().finish();
        return d;
    };
    const auto deepDoc = openDxf(chain(400));
    const auto deepProps = props(deepDoc);
    const auto width = firstNumber(detail(deepProps, L"Drawing extents"));
    CHECK(width >= 5 && width < 40);
    CHECK_TEXT(detail(deepProps, L"Note"), L"Only part of the file was read");
    CHECK_TEXT(detail(deepProps, L"Block definitions"), L"400");
    (void)thumb(deepDoc, 128);
    // the full ten thousand levels (forward references all the way); the time budget may cut it short, never more
    const auto abyss = openDxf(chain(10'000));
    (void)props(abyss);
    (void)thumb(abyss, 128);
    (void)preview(abyss, 200);

    // ten references per level and eight levels would be ten million lines: the work is capped
    Dxf boom;
    boom.header().section("BLOCKS");
    for (int level = 0; level < 8; ++level) {
        boom.block(std::format("B{}", level));
        if (level == 7) boom.line(0, 0, 1, 1);
        else
            for (int k = 0; k < 10; ++k) boom.insert(std::format("B{}", level + 1), k, 0);
        boom.endblock();
    }
    boom.end().entities().insert("B0", 0, 0).end().finish();
    const auto start = std::chrono::steady_clock::now();
    const auto boomDoc = openDxf(boom);
    const auto boomProps = props(boomDoc);
    CHECK_TEXT(detail(boomProps, L"Note"), L"Only part of the file was read");
    CHECK(hasDetail(boomProps, L"Drawing extents"));
    (void)thumb(boomDoc, 128);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(8));

    // an array of ten thousand by ten thousand copies is cut down to what one row can hold
    Dxf grid;
    grid.header().section("BLOCKS").block("T").line(0, 0, 1, 1).endblock().end();
    grid.entities().insert("T", 0, 0).array(10'000, 10'000, 2, 2).end().finish();
    const auto gridDoc = openDxf(grid);
    (void)thumb(gridDoc, 128);
    CHECK(hasDetail(props(gridDoc), L"Drawing extents"));
}

EVE_TEST(toolpath_dxf_colours) {
    if (!available(".dxf")) return;
    // block content follows its INSERT: BYBLOCK takes the INSERT's colour, layer 0 content takes its layer
    Dxf d;
    d.header().layers({{"RED", 1}}).section("BLOCKS");
    d.block("BOX").line(0, 0, 10, 0, "0", 0).line(0, 5, 10, 5).line(0, 10, 10, 10, "0", 5).endblock().end();
    d.entities().insert("BOX", 0, 0, "RED", 1, 0, 3).end().finish();
    const auto image = thumbOf(d);
    const auto ink = coloured(image, 0, 0, 148, 256);       // left of the badge
    CHECK(ink.count > 100);
    CHECK(ink.top[2] > ink.top[0] + 40);                      // y = 10: explicit blue
    CHECK(ink.bottom[1] > ink.bottom[0] + 40);                // y = 0: BYBLOCK, the INSERT's green
    CHECK(dominant(image, 0) > 40);                           // y = 5: layer 0 BYLAYER, so the INSERT's layer RED
    CHECK(dominant(image, 1) > 40);
    CHECK(dominant(image, 2) > 40);

    // a true colour (420) beats the ACI colour and the layer
    Dxf rgb;
    rgb.header().layers({{"RED", 1}}).entities().line(0, 0, 10, 10, "RED", 1).g(420, 0x00ff00).end().finish();
    const auto green = thumbOf(rgb);
    CHECK(dominant(green, 1) > 40);
    CHECK_TEXT(std::to_wstring(dominant(green, 0)), L"0");

    // ACI 256 and an undefined layer name fall back to the default layer
    Dxf plain;
    plain.header().entities().line(0, 0, 10, 10, "NO_SUCH_LAYER").end().finish();
    (void)thumbOf(plain, 64);
}

EVE_TEST(toolpath_dxf_binary) {
    if (!available(".dxf")) return;
    const auto sample = plan(false);
    const auto text = sample.ascii();
    const auto reference = openEnglish(".dxf", bytes(text));
    const auto expected = props(reference);
    const auto expectedImage = thumb(reference, 192);
    for (const bool wide : {true, false}) {
        const auto binary = sample.binary(wide);
        CHECK(accepted(".dxf", binary));
        const auto doc = openEnglish(".dxf", bytes(binary));
        const auto p = props(doc);
        CHECK_TEXT(detail(p, L"DXF version"), L"AutoCAD 2018 (AC1032), binary");
        for (const auto& label : {L"Drawing units", L"Drawing extents", L"CAD layers", L"Layer names", L"Drawing entities", L"Entity types"})
            CHECK_TEXT(detail(p, label), detail(expected, label));
        CHECK(same(thumb(doc, 192), expectedImage));
    }
    // true colours (group 420, above the 8-bit codes) and blocks survive the binary format too
    Dxf rich;
    rich.header("AC1032").section("BLOCKS");
    rich.block("K").line(0, 0, 5, 0).endblock().end();
    rich.entities().insert("K", 0, 0).array(2, 2, 3, 3).line(0, 0, 9, 9, "0", 1).g(420, 0x0000ff).end().finish();
    const auto expectedRich = thumbOf(rich, 128);
    CHECK(dominant(expectedRich, 2) > 20);
    for (const bool wide : {true, false}) {
        const auto binary = rich.binary(wide);
        CHECK(same(thumb(openEnglish(".dxf", bytes(binary)), 128), expectedRich));
    }
    // a binary file cut in the middle of a value, and damaged ones
    const auto whole = rich.binary();
    const auto cut = whole.substr(0, whole.size() * 2 / 3);
    const auto doc = openEnglish(".dxf", bytes(cut));
    (void)thumb(doc, 64);
    (void)props(doc);
    fuzz(".dxf", bytes(whole), 96);
    const auto narrow8 = rich.binary(false);
    fuzz(".dxf", bytes(narrow8), 96);
}

EVE_TEST(toolpath_dxf_encodings_and_line_endings) {
    if (!available(".dxf")) return;
    const auto build = [](std::string_view layerName, std::string_view codePage) {
        Dxf d;
        d.section("HEADER").g(9, "$ACADVER").g(1, "AC1027");
        if (!codePage.empty()) d.g(9, "$DWGCODEPAGE").g(3, codePage);
        d.end().layers({{layerName, 3}}).entities().line(0, 0, 10, 5, layerName).end().finish();
        return d;
    };
    const auto names = [](const std::string& text) { return detail(props(openEnglish(".dxf", bytes(text))), L"Layer names"); };
    CHECK_TEXT(names(build("Cal\xE9", "ANSI_1252").ascii()), L"Cal\u00e9");              // the code page of the file
    CHECK_TEXT(names(build("Cal\xC3\xA9", "ANSI_1252").ascii()), L"Cal\u00e9");           // UTF-8 (R2007+) wins when valid
    CHECK_TEXT(names(build("Cal\xC3\xA9", "").ascii()), L"Cal\u00e9");
    CHECK_TEXT(names(build("\xCF\xEB\xE0\xED", "ANSI_1251").ascii()), L"\u041f\u043b\u0430\u043d");   // Cyrillic code page
    CHECK_TEXT(names(build("\xCF\xEB\xE0\xED", "ANSI_1253").ascii()), L"\u039f\u03bb\u03b0\u03bd");   // the same bytes, Greek

    // line endings, a byte order mark and unpadded group codes change nothing
    const auto sample = plan();
    const auto lf = sample.ascii("\n"), crlf = sample.ascii("\r\n"), unpadded = sample.ascii("\n", false);
    const auto reference = thumb(openEnglish(".dxf", bytes(lf)), 128);
    CHECK(same(reference, thumb(openEnglish(".dxf", bytes(crlf)), 128)));
    CHECK(same(reference, thumb(openEnglish(".dxf", bytes(unpadded)), 128)));
    const auto bom = "\xEF\xBB\xBF" + lf;
    CHECK(same(reference, thumb(openEnglish(".dxf", bytes(bom)), 128)));
    CHECK_TEXT(detail(props(openEnglish(".dxf", bytes(crlf))), L"Drawing extents"), L"100 \u00d7 50 mm");
    CHECK_TEXT(detail(props(openEnglish(".dxf", bytes(bom))), L"DXF version"), L"AutoCAD 2018 (AC1032)");
}

EVE_TEST(toolpath_dxf_absurd_values_and_declared_sizes) {
    if (!available(".dxf")) return;
    Dxf d;
    d.header().section("BLOCKS").block("S").line(0, 0, 1, 0).endblock().end();
    d.section("TABLES").g(0, "TABLE").g(2, "LAYER").g(70, 10'000'000).g(0, "LAYER").g(2, "A").g(70, 0).g(62, 1).g(0, "ENDTAB").end();
    d.entities().line(0, 0, 10, 10, "A");
    d.line(0, 0, 1e308, 1e308);
    d.line(std::nan(""), std::nan(""), 5, 5);
    d.line(-1e300, 0, 3, 3);
    d.circle(0, 0, 1e300).circle(0, 0, -5).circle(0, 0, std::numeric_limits<double>::infinity());
    d.lwpolyline({{0, 0, 1e308}, {10, 0, 0}});
    d.lwpolyline({{0, 0, std::numeric_limits<double>::infinity()}, {10, 0, std::nan("")}});
    d.g(0, "LWPOLYLINE").g(8, "0").g(90, 2147483647).g(70, 0).g(10, 1).g(20, 1).g(10, 2).g(20, 2);      // a declared size of 2^31
    d.g(0, "SPLINE").g(8, "0").g(71, 3).g(72, 2000000000).g(73, 2000000000).g(10, 0).g(20, 0).g(10, 1).g(20, 1);
    d.g(0, "TEXT").g(8, "0").g(10, 0).g(20, 0).g(40, 1e300).g(1, "x");
    d.insert("S", 0, 0, "0", 1e308).insert("S", 0, 0, "0", std::nan("")).insert("MISSING", 1e300, 1e300);
    d.insert("S", 0, 0).array(1'999'999'999, 1'999'999'999, 0, 0);
    d.end().finish();
    const auto start = std::chrono::steady_clock::now();
    const auto doc = openDxf(d);
    const auto p = props(doc);
    (void)thumb(doc, 160);
    (void)preview(doc, 256);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(6));
    CHECK_TEXT(detail(p, L"Drawing extents"), L"10 \u00d7 10");       // the absurd coordinates were dropped, not fitted to

    // nothing but garbage inside a drawing shell
    Dxf junk;
    junk.header().entities().g(0, "LINE").g(10, "abc").g(20, "").g(11, "1e999").g(21, "--").g(0, "CIRCLE").g(40, "x").end().finish();
    const auto junkDoc = openDxf(junk);
    (void)thumb(junkDoc, 64);
    (void)props(junkDoc);
    Dxf nothing;
    nothing.header().entities().g(0, "CIRCLE").g(40, "x").g(0, "ARC").g(40, "").g(0, "TEXT").g(1, "no height").end().finish();
    CHECK_TEXT(detail(props(openDxf(nothing)), L"Note"), L"Nothing drawable was found in the file");

    // a header that lists an absurd extent is not trusted
    Dxf header;
    header.section("HEADER").g(9, "$EXTMIN").g(10, 0).g(20, 0).g(30, 0).g(9, "$EXTMAX").g(10, 1e20).g(20, 1e20).g(30, 0).end().entities().end().finish();
    CHECK(!hasDetail(props(openDxf(header)), L"Drawing extents"));
}

EVE_TEST(toolpath_dxf_header_extents_without_entities) {
    if (!available(".dxf")) return;
    Dxf d;
    d.section("HEADER").g(9, "$ACADVER").g(1, "AC1021").g(9, "$EXTMIN").g(10, 0).g(20, 0).g(30, 0);
    d.g(9, "$EXTMAX").g(10, 100).g(20, 50).g(30, 0).end().entities().end().finish();
    const auto doc = openDxf(d);
    const auto p = props(doc);
    CHECK_TEXT(detail(p, L"DXF version"), L"AutoCAD 2007 (AC1021)");
    CHECK_TEXT(detail(p, L"Drawing extents"), L"100 \u00d7 50");
    CHECK_TEXT(detail(p, L"Note"), L"Nothing drawable was found in the file");
    CHECK(colors(thumb(doc, 128)) > 1);                        // a card, not an exception
    CHECK(colors(preview(doc, 300)) > 2);
}

EVE_TEST(toolpath_dxf_truncation_and_empty_files) {
    if (!available(".dxf")) return;
    const auto text = plan(false).ascii();
    for (const size_t cut : {size_t{4}, size_t{9}, size_t{40}, size_t{120}, text.size() / 2, text.size() * 3 / 4, text.size() - 7}) {
        const auto part = text.substr(0, cut);
        auto opened = HandlerRegistry{}.open(".dxf", take(IByteStream::fromMemory(bytes(part))));
        if (!opened) continue;
        opened->language = take(Language::parse("en"));
        (void)props(*opened);
        (void)thumb(*opened, 96);
        (void)preview(*opened, 160);
    }
    // the part before the cut is drawn
    const auto halfway = openEnglish(".dxf", bytes(text.substr(0, text.size() * 3 / 4)));
    CHECK(hasDetail(props(halfway), L"Drawing extents"));
    // an empty file
    auto empty = openStream(".dxf", std::make_shared<GeneratedStream>(0, [](uint64_t, char*, size_t) {}));
    CHECK_TEXT(detail(props(empty), L"Note"), L"The file is empty");
    (void)thumb(empty, 96);
    (void)preview(empty, 200);
    // whitespace only is not a drawing
    CHECK(!accepted(".dxf", std::string(64, '\n')));
}

EVE_TEST(toolpath_dxf_large_drawing_is_sampled_within_budget) {
    if (!available(".dxf")) return;
    // 150 MiB of LINE entities generated on demand: the reader stops at its byte and time budget
    const std::string record = "  0\nLINE\n  8\n0\n 10\n0.0\n 20\n0.0\n 30\n0.0\n 11\n1.0\n 21\n1.0\n 31\n0.0\n";
    const std::string head = "  0\nSECTION\n  2\nENTITIES\n";
    const uint64_t total = 150ull << 20;
    auto stream = std::make_shared<GeneratedStream>(total, [&](uint64_t offset, char* out, size_t length) {
        for (size_t done = 0; done < length;) {
            const uint64_t at = offset + done;
            const bool inHead = at < head.size();
            const size_t inside = inHead ? static_cast<size_t>(at) : static_cast<size_t>((at - head.size()) % record.size());
            const std::string& source = inHead ? head : record;
            const size_t n = std::min(length - done, source.size() - inside);
            std::memcpy(out + done, source.data() + inside, n);
            done += n;
        }
    });
    const auto start = std::chrono::steady_clock::now();
    const auto doc = openStream(".dxf", stream);
    const auto p = props(doc);
    (void)thumb(doc, 128);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
    CHECK(stream->requested < 120ull << 20);                   // never the whole file
    CHECK_TEXT(detail(p, L"Note"), L"Only part of the file was read");
    CHECK_TEXT(detail(p, L"Drawing extents"), L"1 \u00d7 1");
    CHECK(p.bytes == total);
}

EVE_TEST(toolpath_dxf_french) {
    if (!available(".dxf")) return;
    Dxf d;
    d.header("AC1032", 4).layers({{"MURS", 1}}).section("BLOCKS");
    d.block("PORTE").line(0, 0, 1, 0).endblock().end();
    d.entities().line(0, 0, 12.5, 7.5, "MURS").insert("PORTE", 1, 1).end().finish();
    const auto text = d.ascii();
    const auto doc = openFrench(".dxf", bytes(text));
    const auto p = props(doc);
    CHECK_TEXT(detail(p, L"Version DXF"), L"AutoCAD 2018 (AC1032)");
    CHECK_TEXT(detail(p, L"Unit\u00e9s du dessin"), L"mm");
    CHECK_TEXT(detail(p, L"\u00c9tendue du dessin"), L"12,5 \u00d7 7,5 mm");
    CHECK_TEXT(detail(p, L"Calques"), L"2");
    // "Layer names" is translated by another area's file (documents.inc): the label is French once merged, English before
    const auto layerNames = detail(p, L"Noms des calques");
    CHECK_TEXT(layerNames.empty() ? detail(p, L"Layer names") : layerNames, L"MURS");
    CHECK_TEXT(detail(p, L"Entit\u00e9s du dessin"), L"2");
    CHECK_TEXT(detail(p, L"Types d\u2019entit\u00e9s"), L"INSERT 1, LINE 1");
    CHECK_TEXT(detail(p, L"D\u00e9finitions de blocs"), L"1");
    CHECK_TEXT(p.comment, L"Version DXF: AutoCAD 2018 (AC1032) | \u00c9tendue du dessin: 12,5 \u00d7 7,5 mm");
    CHECK(!hasDetail(p, L"DXF version"));
    (void)thumb(doc, 128);
    (void)preview(doc, 256);

    Dxf noEntities;
    noEntities.header().entities().end().finish();
    const auto emptyText = noEntities.ascii();
    CHECK_TEXT(detail(props(openFrench(".dxf", bytes(emptyText))), L"Remarque"), L"Aucun \u00e9l\u00e9ment dessinable trouv\u00e9 dans le fichier");
    auto empty = openStream(".dxf", std::make_shared<GeneratedStream>(0, [](uint64_t, char*, size_t) {}), true);
    CHECK_TEXT(detail(props(empty), L"Remarque"), L"Le fichier est vide");
}

EVE_TEST(toolpath_dxf_fuzz) {
    if (!available(".dxf")) return;
    const auto sample = plan().ascii();
    fuzz(".dxf", bytes(sample), 96);
    Dxf rich;
    rich.header().layers({{"L1", 1}, {"L2", 4}}).section("BLOCKS");
    rich.block("A").circle(0, 0, 2).insert("B", 3, 0, "L1", 2, 45).endblock().block("B").arc(0, 0, 1, 10, 100).endblock().end();
    rich.entities().insert("A", 5, 5).array(2, 2, 9, 9).lwpolyline({{0, 0, 0.5}, {4, 0, -0.3}, {4, 4, 0}}, true);
    rich.polyline({{0, 0, 0}, {3, 3, 3}}, 8).g(0, "TEXT").g(8, "L2").g(10, 1).g(20, 2).g(40, 1).g(1, "Hello");
    rich.g(0, "SPLINE").g(8, "L1").g(71, 2).g(10, 0).g(20, 0).g(10, 2).g(20, 4).g(10, 4).g(20, 0).end().finish();
    fuzz(".dxf", bytes(rich.ascii()), 96, 11);
    const auto crlf = rich.ascii("\r\n");
    fuzz(".dxf", bytes(crlf), 96, 13);
}
}
