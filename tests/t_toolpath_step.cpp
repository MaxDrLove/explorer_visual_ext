#include "t_toolpath.h"
#include <chrono>
#include <limits>
#include <random>

namespace {
using namespace tests;
using namespace tests::tp;

using V3 = std::array<double, 3>;

std::string num(double v) { return std::format("{:.6f}", v); }
std::string triple(const V3& v) { return std::format("({},{},{})", num(v[0]), num(v[1]), num(v[2])); }

// An ISO 10303-21 file: the header fields are raw Part 21 parameters, entities are numbered in the order they are added.
class P21 {
public:
    std::string schema = "('AUTOMOTIVE_DESIGN { 1 0 10303 214 1 1 1 1 }')", description = "('Box test')";
    std::string name = "'box.stp'", stamp = "'2024-03-15T10:15:30'", author = "('Ada Lovelace')",
                organisation = "('Analytical Engines')", preprocessor = "'EVE Writer 1.0'", system = "'EVE CAD 2024'";

    uint32_t add(std::string_view entity) {
        lines_.push_back(std::format("#{}={};", next_, entity));
        ++count_;
        return next_++;
    }
    void raw(std::string statement) { lines_.push_back(std::move(statement)); }     // verbatim and not counted
    [[nodiscard]] uint32_t next() const { return next_; }
    [[nodiscard]] size_t count() const { return count_; }

    uint32_t point(const V3& p) { return add("CARTESIAN_POINT(''," + triple(p) + ")"); }
    uint32_t direction(const V3& d) { return add("DIRECTION(''," + triple(d) + ")"); }
    uint32_t vertex(uint32_t at) { return add(std::format("VERTEX_POINT('',#{})", at)); }
    uint32_t vertexAt(const V3& p) { return vertex(point(p)); }
    // An edge along `curve` between two new vertices; without a curve the straight LINE through them is written.
    uint32_t edge(const V3& a, const V3& b, uint32_t curve = 0, bool same = true) {
        const auto pa = point(a), pb = point(b);
        const auto va = vertex(pa), vb = vertex(pb);
        if (!curve) {
            const auto axis = direction({b[0] - a[0], b[1] - a[1], b[2] - a[2]});
            const auto vector = add(std::format("VECTOR('',#{},1.)", axis));
            curve = add(std::format("LINE('',#{},#{})", pa, vector));
        }
        return add(std::format("EDGE_CURVE('',#{},#{},#{},{})", va, vb, curve, same ? ".T." : ".F."));
    }
    uint32_t placement(const V3& at, const V3& axis = {0, 0, 1}, const V3& ref = {1, 0, 0}) {
        const auto p = point(at), z = direction(axis), x = direction(ref);
        return add(std::format("AXIS2_PLACEMENT_3D('',#{},#{},#{})", p, z, x));
    }
    uint32_t circle(const V3& at, double radius, const V3& axis = {0, 0, 1}, const V3& ref = {1, 0, 0}) {
        const auto frame = placement(at, axis, ref);
        return add(std::format("CIRCLE('',#{},{})", frame, num(radius)));
    }
    uint32_t ellipse(const V3& at, double major, double minor, const V3& axis = {0, 0, 1}, const V3& ref = {1, 0, 0}) {
        const auto frame = placement(at, axis, ref);
        return add(std::format("ELLIPSE('',#{},{},{})", frame, num(major), num(minor)));
    }
    // Quadratic B-spline with a single span; `weights` (for example "1.,3.,1.") makes it the rational complex entity.
    uint32_t bezier(const V3& a, const V3& b, const V3& c, std::string_view weights = {}, bool plain = false) {
        const auto pa = point(a), pb = point(b), pc = point(c);
        const auto list = std::format("#{},#{},#{}", pa, pb, pc);
        if (plain) return add(std::format("BEZIER_CURVE('',2,({}),.UNSPECIFIED.,.F.,.F.)", list));
        if (weights.empty())
            return add(std::format("B_SPLINE_CURVE_WITH_KNOTS('',2,({}),.UNSPECIFIED.,.F.,.F.,(3,3),(0.,1.),.UNSPECIFIED.)", list));
        return add(std::format("(BOUNDED_CURVE()B_SPLINE_CURVE(2,({}),.UNSPECIFIED.,.F.,.F.)"
                               "B_SPLINE_CURVE_WITH_KNOTS((3,3),(0.,1.),.UNSPECIFIED.)CURVE()GEOMETRIC_REPRESENTATION_ITEM()"
                               "RATIONAL_B_SPLINE_CURVE(({}))REPRESENTATION_ITEM(''))",
                               list, weights));
    }
    uint32_t alias(uint32_t curve) { return add(std::format("SURFACE_CURVE('',#{},(),.PCURVE_S1.)", curve)); }
    uint32_t chain(std::initializer_list<V3> points, bool closed) {
        std::string list;
        for (const auto& p : points) {
            const auto id = point(p);
            list += std::format("{}#{}", list.empty() ? "" : ",", id);
        }
        return add(std::format("{}('',({}))", closed ? "POLY_LOOP" : "POLYLINE", list));
    }
    void product(std::string_view id, std::string_view label) { add(std::format("PRODUCT('{}','{}','',(#9))", id, label)); }
    void lengthUnit(std::string_view prefix = ".MILLI.") { add(std::format("(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT({},.METRE.))", prefix)); }
    // Eight points and vertices, twelve LINE/EDGE_CURVE pairs, six faces and the solid around them.
    void box(double w, double d, double h, const V3& at = {0, 0, 0}) {
        std::array<uint32_t, 8> points{}, vertices{};
        for (size_t i = 0; i < 8; ++i) {
            points[i] = point({at[0] + (i & 1 ? w : 0), at[1] + (i & 2 ? d : 0), at[2] + (i & 4 ? h : 0)});
            vertices[i] = vertex(points[i]);
        }
        const std::array<uint32_t, 3> axes{direction({1, 0, 0}), direction({0, 1, 0}), direction({0, 0, 1})};
        const std::array<double, 3> lengths{w, d, h};
        std::array<uint32_t, 3> vectors{};
        for (size_t k = 0; k < 3; ++k) vectors[k] = add(std::format("VECTOR('',#{},{})", axes[k], num(lengths[k])));
        std::string faces;
        for (int k = 0; k < 6; ++k) faces += std::format("{}#{}", k ? "," : "", add("ADVANCED_FACE('',(),#1,.T.)"));
        for (size_t bit = 0; bit < 3; ++bit)
            for (size_t i = 0; i < 8; ++i) {
                if (i & (size_t{1} << bit)) continue;
                const auto line = add(std::format("LINE('',#{},#{})", points[i], vectors[bit]));
                add(std::format("EDGE_CURVE('',#{},#{},#{},.T.)", vertices[i], vertices[i | size_t{1} << bit], line));
            }
        const auto shell = add(std::format("CLOSED_SHELL('',({}))", faces));
        add(std::format("MANIFOLD_SOLID_BREP('Solid',#{})", shell));
    }

    [[nodiscard]] std::string text(std::string_view eol = "\n") const {
        std::string out;
        const auto put = [&](std::string_view line) {
            out += line;
            out += eol;
        };
        put("ISO-10303-21;");
        put("HEADER;");
        put(std::format("FILE_DESCRIPTION({},'2;1');", description));
        put(std::format("FILE_NAME({},{},{},{},{},{},'');", name, stamp, author, organisation, preprocessor, system));
        if (!schema.empty()) put(std::format("FILE_SCHEMA({});", schema));
        put("ENDSEC;");
        put("DATA;");
        for (const auto& line : lines_) put(line);
        put("ENDSEC;");
        put("END-ISO-10303-21;");
        return out;
    }

private:
    std::vector<std::string> lines_;
    uint32_t next_ = 1;
    size_t count_ = 0;
};

// A 10 x 20 x 30 mm brick called "Brick".
P21 brick() {
    P21 f;
    f.product("B-1", "Brick");
    f.lengthUnit();
    f.box(10, 20, 30);
    return f;
}
Document openStep(const P21& f, bool french = false) {
    const auto text = f.text();
    return french ? openFrench(".step", bytes(text)) : openEnglish(".step", bytes(text));
}
Properties propsOf(const P21& f) { return props(openStep(f)); }
std::wstring extentsOf(const P21& f) { return detail(propsOf(f), L"Model extents"); }
Bitmap thumbOf(const P21& f, UINT side = 256) { return thumb(openStep(f), side); }
// "a x b x c [unit]" as three numbers.
std::array<double, 3> sizeOf(const std::wstring& extents) {
    if (extents.empty()) throw std::runtime_error("the file has no \"Model extents\"");
    std::array<double, 3> out{};
    size_t at = 0;
    for (auto& value : out) {
        value = std::stod(narrow(extents.substr(at)));
        at = extents.find(L'\u00d7', at);
        if (at == std::wstring::npos) break;
        ++at;
    }
    return out;
}
// Mean row of the pixels dominated by `channel` (the badge corner is skipped); -1 when there are none.
double centroidY(const Bitmap& image, size_t channel, int margin = 30) {
    double sum = 0;
    size_t n = 0;
    for (UINT y = 0; y < image.height; ++y)
        for (UINT x = 0; x < image.width; ++x) {
            if (x * 10 >= image.width * 6 && y * 10 >= image.height * 6) continue;
            const auto rgb = rgbAt(image, x, y);
            bool wins = true;
            for (size_t k = 0; k < 3; ++k) wins = wins && (k == channel || rgb[channel] >= rgb[k] + margin);
            if (wins) sum += y, ++n;
        }
    return n ? sum / static_cast<double>(n) : -1;
}
// Opens every prefix of `text` (every `stride` bytes) and renders it: nothing may throw or hang.
void sweep(std::string_view ext, const std::string& text, size_t stride) {
    for (size_t cut = 1; cut < text.size(); cut += stride) {
        const auto part = text.substr(0, cut);
        auto opened = HandlerRegistry{}.open(std::string(ext), take(IByteStream::fromMemory(bytes(part))));
        if (!opened) continue;
        opened->language = take(Language::parse("en"));
        (void)props(*opened);
        (void)thumb(*opened, 64);
        (void)preview(*opened, 128);
    }
}

EVE_TEST(toolpath_step_probe) {
    if (!available(".step")) return;
    constexpr std::string_view skeleton = "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\nENDSEC;\nEND-ISO-10303-21;\n";
    CHECK(accepted(".step", skeleton));
    CHECK(accepted(".stp", skeleton));
    CHECK(accepted(".step", withEol(skeleton, "\r\n")));
    CHECK(accepted(".step", "\xEF\xBB\xBF" "ISO-10303-21;\r\nHEADER;"));
    CHECK(accepted(".step", "  \r\n\t/* written by a tool */ ISO-10303-21 ;\nHEADER;"));
    CHECK(accepted(".step", "iso-10303-21;\nheader;"));
    CHECK(accepted(".step", "ISO-103"));                   // cut inside the magic
    CHECK(accepted(".step", "ISO-10303-21"));              // cut right after it
    CHECK(!accepted(".step", "ISO-10303-22;\nHEADER;"));
    CHECK(!accepted(".step", "ISO-10303-21x;\n"));
    CHECK(!accepted(".step", "ISO-10303-21 HEADER;\n"));
    CHECK(!accepted(".step", "STEP-File;\nISO-10303-21;\n"));
    CHECK(!accepted(".step", "G28\nG1 X10 Y10 E1\nM104 S200\n"));
    CHECK(!accepted(".step", "  0\nSECTION\n  2\nHEADER\n"));
    CHECK(!accepted(".step", std::format("{:<72}S{:>7}\n", "IGES sample", 1)));
    CHECK(!accepted(".step", std::string_view("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16)));
    CHECK(!accepted(".step", std::string(300, 'Z')));
}

EVE_TEST(toolpath_step_box_brep) {
    if (!available(".step")) return;
    const auto f = brick();
    const auto text = f.text();
    const auto doc = openEnglish(".step", bytes(text));
    const auto p = props(doc);
    CHECK_TEXT(detail(p, L"STEP schema"), L"AP214 (AUTOMOTIVE_DESIGN)");
    CHECK_TEXT(detail(p, L"Model name"), L"Brick");
    CHECK_TEXT(detail(p, L"Model extents"), L"10 \u00d7 20 \u00d7 30 mm");
    CHECK_TEXT(detail(p, L"Model units"), L"mm");
    CHECK_TEXT(detail(p, L"Solids / faces / edges"), L"1 / 6 / 12");
    CHECK_TEXT(detail(p, L"Model author"), L"Ada Lovelace");
    CHECK_TEXT(detail(p, L"Model organization"), L"Analytical Engines");
    CHECK_TEXT(detail(p, L"Model created"), L"2024-03-15 10:15:30");
    CHECK_TEXT(detail(p, L"Authoring system"), L"EVE CAD 2024");
    CHECK_TEXT(detail(p, L"Preprocessor"), L"EVE Writer 1.0");
    CHECK_TEXT(detail(p, L"Model description"), L"Box test");
    CHECK_TEXT(detail(p, L"STEP entities"), std::to_wstring(f.count()));
    CHECK_TEXT(detail(p, L"Entity types"), L"EDGE_CURVE 12, LINE 12, CARTESIAN_POINT 8, VERTEX_POINT 8, ADVANCED_FACE 6, \u2026");
    CHECK(!hasDetail(p, L"Note"));
    CHECK_TEXT(p.comment, L"STEP schema: AP214 (AUTOMOTIVE_DESIGN) | Model name: Brick | Model extents: 10 \u00d7 20 \u00d7 30 mm");
    CHECK(p.bytes == text.size());

    // height is colour: red top face, blue base face, green uprights; z points up in the picture
    const auto image = thumb(doc, 256);
    const std::array<size_t, 3> shades{dominant(image, 0, 30), dominant(image, 1, 30), dominant(image, 2, 30)};
    if (shades[0] < 20 || shades[1] < 20 || shades[2] < 20)
        throw std::runtime_error(std::format("red, green and blue pixels: {} {} {}", shades[0], shades[1], shades[2]));
    CHECK(centroidY(image, 0, 30) < centroidY(image, 2, 30));
    const auto drawn = coloured(image, 0, 0, 150, 256);
    CHECK(drawn.count > 150);
    CHECK(drawn.bottomY - drawn.topY > 80);
    CHECK(colors(preview(doc, 512)) > 12);

    // a second solid 100 mm away: counts add up and the extents cover both
    auto two = brick();
    two.box(10, 20, 30, {100, 0, 0});
    const auto p2 = propsOf(two);
    CHECK_TEXT(detail(p2, L"Solids / faces / edges"), L"2 / 12 / 24");
    CHECK_TEXT(detail(p2, L"Model extents"), L"110 \u00d7 20 \u00d7 30 mm");

    // the same file under the other extension
    const auto stp = props(openEnglish(".stp", bytes(text)));
    CHECK(stp.details == p.details);
}

EVE_TEST(toolpath_step_header_fields_and_schemas) {
    if (!available(".step")) return;
    struct Row {
        std::function<void(P21&)> tweak;
        std::wstring_view label, value;      // an empty value: the fact must be absent
    };
    const std::vector<Row> rows = {
        {[](P21& f) { f.schema = "('AUTOMOTIVE_DESIGN { 1 0 10303 214 1 1 1 1 }')"; }, L"STEP schema", L"AP214 (AUTOMOTIVE_DESIGN)"},
        {[](P21& f) { f.schema = "('CONFIG_CONTROL_DESIGN')"; }, L"STEP schema", L"AP203 (CONFIG_CONTROL_DESIGN)"},
        {[](P21& f) { f.schema = "('AP203_CONFIGURATION_CONTROLLED_3D_DESIGN_OF_MECHANICAL_PARTS_AND_ASSEMBLIES_MIM_LF { 1 0 10303 403 3 1 4 }')"; },
         L"STEP schema", L"AP203 (CONFIGURATION_CONTROLLED_3D_DESIGN_OF_MECHANICAL_PARTS_AND_ASSEMBLIES_MIM_LF)"},
        {[](P21& f) { f.schema = "('AP242_MANAGED_MODEL_BASED_3D_ENGINEERING_MIM_LF { 1 0 10303 442 1 1 4 }')"; },
         L"STEP schema", L"AP242 (MANAGED_MODEL_BASED_3D_ENGINEERING_MIM_LF)"},
        {[](P21& f) { f.schema = "('AP214E3_2010')"; }, L"STEP schema", L"AP214 (AP214E3_2010)"},
        {[](P21& f) { f.schema = "('INTEGRATED_CNC_SCHEMA')"; }, L"STEP schema", L"AP238 (INTEGRATED_CNC_SCHEMA)"},
        {[](P21& f) { f.schema = "('SOME_PRIVATE_SCHEMA')"; }, L"STEP schema", L"SOME_PRIVATE_SCHEMA"},
        {[](P21& f) { f.schema = "('CONFIG_CONTROL_DESIGN','AUTOMOTIVE_DESIGN')"; }, L"STEP schema", L"AP203 (CONFIG_CONTROL_DESIGN), AP214 (AUTOMOTIVE_DESIGN)"},
        {[](P21& f) { f.schema.clear(); }, L"STEP schema", L""},
        {[](P21& f) { f.author = "('Ada','Bob')"; }, L"Model author", L"Ada, Bob"},
        {[](P21& f) { f.author = "('NONE')"; }, L"Model author", L""},
        {[](P21& f) { f.author = "('')"; }, L"Model author", L""},
        {[](P21& f) { f.author = "('Unknown')"; }, L"Model author", L""},
        {[](P21& f) { f.author = "$"; }, L"Model author", L""},
        {[](P21& f) { f.organisation = "('na')"; }, L"Model organization", L""},
        {[](P21& f) { f.organisation = "('ACME, Inc.')"; }, L"Model organization", L"ACME, Inc."},
        {[](P21& f) { f.stamp = "'2024-03-15'"; }, L"Model created", L"2024-03-15"},
        {[](P21& f) { f.stamp = "''"; }, L"Model created", L""},
        {[](P21& f) { f.system = "'Tool A'"; f.preprocessor = "'Tool A'"; }, L"Preprocessor", L""},
        {[](P21& f) { f.system = "'Tool A'"; f.preprocessor = "'Tool B'"; }, L"Preprocessor", L"Tool B"},
        {[](P21& f) { f.system = "'Tool A'"; f.preprocessor = "'Tool B'"; }, L"Authoring system", L"Tool A"},
        {[](P21& f) { f.system = "'-'"; }, L"Authoring system", L""},
        {[](P21& f) { f.description = "('ViewDefinition [CoordinationView]','Second; line')"; }, L"Model description",
         L"ViewDefinition [CoordinationView]; Second; line"},
        {[](P21& f) { f.description = "('')"; }, L"Model description", L""},
        {[](P21& f) { f.name = "'part-42.stp'"; }, L"Model name", L"part-42.stp"},       // no product: the file name
    };
    for (size_t i = 0; i < rows.size(); ++i) {
        P21 f;
        f.edge({0, 0, 0}, {1, 0, 0});
        rows[i].tweak(f);
        const auto p = propsOf(f);
        const auto found = detail(p, rows[i].label);
        if (found != rows[i].value)
            throw std::runtime_error(std::format("row {} ({}): expected \"{}\" but found \"{}\"", i, narrow(rows[i].label),
                                                 narrow(rows[i].value), narrow(found)));
        if (rows[i].value.empty() && hasDetail(p, rows[i].label))
            throw std::runtime_error(std::format("row {}: \"{}\" should be absent", i, narrow(rows[i].label)));
    }

    // a header without any of the optional fields still reads
    P21 bare;
    bare.schema.clear();
    bare.author = bare.organisation = bare.preprocessor = bare.system = bare.name = bare.stamp = bare.description = "$";
    bare.edge({0, 0, 0}, {4, 3, 0});
    const auto p = propsOf(bare);
    CHECK_TEXT(detail(p, L"Model extents"), L"4 \u00d7 3 \u00d7 0");
    CHECK(!hasDetail(p, L"STEP schema") && !hasDetail(p, L"Model name") && !hasDetail(p, L"Model created"));
}

EVE_TEST(toolpath_step_products_and_string_escapes) {
    if (!available(".step")) return;
    struct Row {
        std::vector<std::string> entities;
        std::wstring_view label, value;
    };
    const std::vector<Row> rows = {
        {{"PRODUCT('P1','Brick','',(#9))"}, L"Model name", L"Brick"},
        {{"PRODUCT('P1','Brick','',(#9))", "PRODUCT('P2','Lid','',(#9))"}, L"Products", L"Brick, Lid"},
        {{"PRODUCT('P1','Brick','',(#9))", "PRODUCT('P2','Brick','',(#9))"}, L"Model name", L"Brick"},
        {{"PRODUCT('1','P1','',(#9))", "PRODUCT('2','P2','',(#9))", "PRODUCT('3','P3','',(#9))", "PRODUCT('4','P4','',(#9))",
          "PRODUCT('5','P5','',(#9))", "PRODUCT('6','P6','',(#9))", "PRODUCT('7','P7','',(#9))"},
         L"Products", L"P1, P2, P3, P4, P5, \u2026"},
        {{"PRODUCT('Bolt-M6','','',(#9))"}, L"Model name", L"Bolt-M6"},                       // no name: the id
        {{"product('P','lowercase entity','',(#9))"}, L"Model name", L"lowercase entity"},
        {{"PRODUCT('P','It''s here','',(#9))"}, L"Model name", L"It's here"},
        {{"PRODUCT('P','a;b (M6)','',(#9))"}, L"Model name", L"a;b (M6)"},                    // ';' and ')' inside a string
        {{R"STEP(PRODUCT('P','Back\\slash','',(#9)))STEP"}, L"Model name", L"Back\\slash"},
        {{R"STEP(PRODUCT('P','Caf\X2\00E9\X0\','',(#9)))STEP"}, L"Model name", L"Caf\u00e9"},
        {{R"STEP(PRODUCT('P','Caf\X\E9','',(#9)))STEP"}, L"Model name", L"Caf\u00e9"},
        {{R"STEP(PRODUCT('P','Caf\S\i','',(#9)))STEP"}, L"Model name", L"Caf\u00e9"},
        {{R"STEP(PRODUCT('P','\X2\4E2D6587\X0\','',(#9)))STEP"}, L"Model name", L"\u4e2d\u6587"},
        {{R"STEP(PRODUCT('P','\X4\0001F600\X0\','',(#9)))STEP"}, L"Model name", L"\U0001F600"},
        {{"PRODUCT('P','Caf\xC3\xA9','',(#9))"}, L"Model name", L"Caf\u00e9"},                 // UTF-8 written as is
        {{"PRODUCT('P','Caf\xE9','',(#9))"}, L"Model name", L"Caf\u00e9"},                     // Windows-1252
        {{R"STEP(PRODUCT('P','Cut \X2\00E','',(#9)))STEP"}, L"Model name", L"Cut 00E"},      // a truncated escape loses its marker only
        {{"PRODUCT($,$,$,$)", "PRODUCT('P','Valid','',(#9))", "PRODUCT()"}, L"Model name", L"Valid"},
        {{"PRODUCT($,$,$,$)"}, L"Model name", L"box.stp"},                                       // nothing usable: the file name
    };
    for (size_t i = 0; i < rows.size(); ++i) {
        P21 f;
        f.edge({0, 0, 0}, {1, 0, 0});
        for (const auto& entity : rows[i].entities) f.add(entity);
        const auto p = propsOf(f);
        const auto found = detail(p, rows[i].label);
        if (found != rows[i].value)
            throw std::runtime_error(std::format("row {} ({}): expected \"{}\" but found \"{}\"", i, narrow(rows[i].label),
                                                 narrow(rows[i].value), narrow(found)));
    }
    // the first products are the ones listed, and the count of statements still includes all of them
    P21 many;
    many.edge({0, 0, 0}, {1, 0, 0});
    for (int i = 0; i < 40; ++i) many.product(std::format("{}", i), std::format("Part {}", i));
    const auto p = propsOf(many);
    CHECK_TEXT(detail(p, L"Products"), L"Part 0, Part 1, Part 2, Part 3, Part 4, \u2026");
    CHECK_TEXT(detail(p, L"STEP entities"), std::to_wstring(many.count()));
    CHECK(!hasDetail(p, L"Model name"));
}

EVE_TEST(toolpath_step_units) {
    if (!available(".step")) return;
    struct Row {
        std::vector<std::string> entities;
        std::wstring_view unit;     // empty: the model has no known length unit
    };
    const std::vector<Row> rows = {
        {{"(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.MILLI.,.METRE.))"}, L"mm"},
        {{"(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.CENTI.,.METRE.))"}, L"cm"},
        {{"(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT($,.METRE.))"}, L"m"},
        {{"(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.KILO.,.METRE.))"}, L"km"},
        {{"(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.MICRO.,.METRE.))"}, L"\u00b5m"},
        {{"( LENGTH_UNIT ( ) NAMED_UNIT ( * ) SI_UNIT ( .MILLI. , .METRE. ) )"}, L"mm"},
        {{"(length_unit()named_unit(*)si_unit(.milli.,.metre.))"}, L"mm"},
        {{"SI_UNIT(.MILLI.,.METRE.)"}, L"mm"},
        {{"(CONVERSION_BASED_UNIT('INCH',#2)LENGTH_UNIT()NAMED_UNIT(#3))"}, L"in"},
        {{"(CONVERSION_BASED_UNIT('FOOT',#2)LENGTH_UNIT()NAMED_UNIT(#3))"}, L"ft"},
        {{"(CONVERSION_BASED_UNIT('MILE',#2)LENGTH_UNIT()NAMED_UNIT(#3))"}, L"mi"},
        {{"(CONVERSION_BASED_UNIT('FURLONG',#2)LENGTH_UNIT()NAMED_UNIT(#3))"}, L"furlong"},
        {{"(NAMED_UNIT(*)PLANE_ANGLE_UNIT()SI_UNIT($,.RADIAN.))"}, L""},                       // angles are not lengths
        {{"(MASS_UNIT()NAMED_UNIT(*)SI_UNIT(.KILO.,.GRAM.))"}, L""},
        {{"(NAMED_UNIT(*)PLANE_ANGLE_UNIT()SI_UNIT($,.RADIAN.))", "(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.CENTI.,.METRE.))"}, L"cm"},
        {{"(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.MILLI.,.METRE.))", "(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.CENTI.,.METRE.))"}, L"mm"},
        {{"(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.MILLI.,.METRE.)"}, L"mm"},                     // unbalanced: read as far as it goes
    };
    for (size_t i = 0; i < rows.size(); ++i) {
        P21 f;
        for (const auto& entity : rows[i].entities) f.add(entity);
        f.edge({0, 0, 0}, {1, 0, 0});
        const auto p = propsOf(f);
        const std::wstring expected = rows[i].unit.empty() ? L"1 \u00d7 0 \u00d7 0" : L"1 \u00d7 0 \u00d7 0 " + std::wstring(rows[i].unit);
        if (detail(p, L"Model extents") != expected || detail(p, L"Model units") != rows[i].unit)
            throw std::runtime_error(std::format("row {}: expected \"{}\" but found \"{}\" / \"{}\"", i, narrow(expected),
                                                 narrow(detail(p, L"Model extents")), narrow(detail(p, L"Model units"))));
    }
}

EVE_TEST(toolpath_step_curves_are_followed) {
    if (!available(".step")) return;
    struct Row {
        std::string_view name;
        std::function<void(P21&)> build;
        std::wstring_view extents;
    };
    // the probe edge sits at y = 20..21 so that halves of the same circle end up with different extents
    const auto probe = [](P21& f) { f.edge({0, 20, 0}, {0, 21, 0}); };
    const std::vector<Row> rows = {
        {"line", [](P21& f) { f.edge({-5, 3, 1}, {20, 13, 11}); }, L"25 \u00d7 10 \u00d7 10"},
        {"full circle", [](P21& f) { f.edge({10, 0, 0}, {10, 0, 0}, f.circle({0, 0, 0}, 10)); }, L"20 \u00d7 20 \u00d7 0"},
        {"circle off the origin", [](P21& f) { f.edge({15, 5, 0}, {15, 5, 0}, f.circle({5, 5, 0}, 10)); }, L"20 \u00d7 20 \u00d7 0"},
        {"upper half circle", [&](P21& f) { f.edge({10, 0, 0}, {-10, 0, 0}, f.circle({0, 0, 0}, 10)); probe(f); }, L"20 \u00d7 21 \u00d7 0"},
        {"lower half circle: the edge runs against the curve",
         [&](P21& f) { f.edge({10, 0, 0}, {-10, 0, 0}, f.circle({0, 0, 0}, 10), false); probe(f); }, L"20 \u00d7 31 \u00d7 0"},
        {"circle lifted along its axis", [](P21& f) { f.edge({3, 0, 7}, {3, 0, 7}, f.circle({0, 0, 7}, 3)); }, L"6 \u00d7 6 \u00d7 0"},
        {"circle in the YZ plane", [](P21& f) { f.edge({0, 5, 0}, {0, 5, 0}, f.circle({0, 0, 0}, 5, {1, 0, 0}, {0, 1, 0})); }, L"0 \u00d7 10 \u00d7 10"},
        {"ellipse", [](P21& f) { f.edge({10, 0, 0}, {10, 0, 0}, f.ellipse({0, 0, 0}, 10, 5)); }, L"20 \u00d7 10 \u00d7 0"},
        {"ellipse turned by its reference direction",
         [](P21& f) { f.edge({0, 10, 0}, {0, 10, 0}, f.ellipse({0, 0, 0}, 10, 5, {0, 0, 1}, {0, 1, 0})); }, L"10 \u00d7 20 \u00d7 0"},
        {"circle behind an alias curve", [](P21& f) { f.edge({10, 0, 0}, {10, 0, 0}, f.alias(f.circle({0, 0, 0}, 10))); }, L"20 \u00d7 20 \u00d7 0"},
        {"alias of an alias", [](P21& f) { f.edge({10, 0, 0}, {10, 0, 0}, f.alias(f.alias(f.circle({0, 0, 0}, 10)))); }, L"20 \u00d7 20 \u00d7 0"},
        {"circle with a missing placement",
         [](P21& f) {
             f.raw("#8000=CIRCLE('',#8001,5.);");
             f.edge({0, 0, 0}, {10, 0, 0}, 8000);
         },
         L"10 \u00d7 0 \u00d7 0"},
        {"closed poly loop", [](P21& f) { f.chain({{0, 0, 0}, {10, 0, 0}, {10, 5, 0}}, true); }, L"10 \u00d7 5 \u00d7 0"},
        {"open polyline", [](P21& f) { f.chain({{0, 0, 0}, {10, 0, 5}, {10, 10, 0}}, false); }, L"10 \u00d7 10 \u00d7 5"},
    };
    for (const auto& row : rows) {
        P21 f;
        row.build(f);
        const auto found = extentsOf(f);
        if (found != row.extents)
            throw std::runtime_error(std::format("{}: expected \"{}\" but found \"{}\"", row.name, narrow(row.extents), narrow(found)));
    }

    // B-splines are sampled: the apex of the parabola through (0,0), (5,10), (10,0) is at y = 5, a little less when sampled
    for (const auto& [label, weights, plain, lowest, highest] :
         {std::tuple{"B_SPLINE_CURVE_WITH_KNOTS", std::string_view{}, false, 4.9, 5.0},
          std::tuple{"BEZIER_CURVE", std::string_view{}, true, 4.9, 5.0},
          std::tuple{"rational complex entity", std::string_view{"1.,3.,1."}, false, 7.3, 7.5}}) {
        P21 f;
        f.edge({0, 0, 0}, {10, 0, 0}, f.bezier({0, 0, 0}, {5, 10, 0}, {10, 0, 0}, weights, plain));
        const auto size = sizeOf(extentsOf(f));
        if (std::abs(size[0] - 10) > 1e-6 || size[1] < lowest || size[1] > highest || size[2] != 0)
            throw std::runtime_error(std::format("{}: unexpected extents \"{}\"", label, narrow(extentsOf(f))));
    }
    // the curve replaces the chord: the straight version of the same edge is flat
    P21 chord;
    chord.edge({0, 0, 0}, {10, 0, 0});
    CHECK_TEXT(extentsOf(chord), L"10 \u00d7 0 \u00d7 0");
}

EVE_TEST(toolpath_step_points_only_model_is_a_cloud) {
    if (!available(".step")) return;
    P21 f;
    f.lengthUnit();
    for (int x = 0; x < 5; ++x)
        for (int y = 0; y < 5; ++y)
            for (int z = 0; z < 5; ++z) f.point({static_cast<double>(x), static_cast<double>(y), static_cast<double>(z)});
    const auto doc = openStep(f);
    const auto p = props(doc);
    CHECK_TEXT(detail(p, L"Model extents"), L"4 \u00d7 4 \u00d7 4 mm");      // taken from the points when no edge is drawable
    CHECK(!hasDetail(p, L"Solids / faces / edges"));
    CHECK_TEXT(detail(p, L"Entity types"), L"CARTESIAN_POINT 125, LENGTH_UNIT 1");
    const auto image = thumb(doc, 256);
    const auto dots = dominant(image, 1, 30);
    if (dots < 40) throw std::runtime_error(std::format("only {} green pixels in the cloud", dots));   // one colour for all dots
    const auto ink = coloured(image, 0, 0, 150, 256);
    CHECK(ink.left < 100 && ink.right > 110 && ink.topY < 100 && ink.bottomY > 140);

    // nothing but a header: a truthful card, no picture and no size
    P21 none;
    const auto np = propsOf(none);
    CHECK_TEXT(detail(np, L"Note"), L"Nothing drawable was found in the file");
    CHECK(!hasDetail(np, L"Model extents"));
    CHECK_TEXT(detail(np, L"STEP schema"), L"AP214 (AUTOMOTIVE_DESIGN)");
    const auto doc2 = openStep(none);
    (void)thumb(doc2, 128);
    CHECK(colors(preview(doc2, 384)) > 2);
}

EVE_TEST(toolpath_step_tolerant_syntax_and_end_of_data) {
    if (!available(".step")) return;
    const auto f = brick();
    const auto reference = f.text();
    const auto referenceImage = thumb(openEnglish(".step", bytes(reference)), 192);
    const auto referenceProps = props(openEnglish(".step", bytes(reference)));

    const auto same_picture = [&](const std::string& variant, const char* what) {
        const auto doc = openEnglish(".step", bytes(variant));
        if (!same(thumb(doc, 192), referenceImage)) throw std::runtime_error(std::string("another picture: ") + what);
        const auto p = props(doc);
        if (detail(p, L"Model extents") != detail(referenceProps, L"Model extents") ||
            detail(p, L"STEP entities") != detail(referenceProps, L"STEP entities"))
            throw std::runtime_error(std::string("other facts: ") + what);
    };
    same_picture(f.text("\r\n"), "CRLF");
    same_picture(f.text("\r"), "CR");
    same_picture(f.text(" "), "no line breaks");
    same_picture(f.text("\n\n\t  \n"), "blank lines");
    std::string messy;
    for (const char c : reference) {
        if (c == ',') messy += " /* a comment; with a semicolon */ ,\t";
        else if (c == '(') messy += "(\t";
        else if (c == '=') messy += " = ";
        else messy += c;
    }
    same_picture(messy, "comments and blanks between tokens");
    std::string lowered = reference;
    for (auto& c : lowered) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    same_picture(lowered, "lower case keywords");
    same_picture("\xEF\xBB\xBF" + reference, "UTF-8 byte order mark");
    same_picture("/* written by hand */\n" + reference, "a comment before the magic");

    // everything after the end of the DATA section is ignored
    same_picture(reference + "#999=CARTESIAN_POINT('',(1.E9,1.E9,1.E9));\nDATA;\n#1000=CARTESIAN_POINT('',(7.,7.,7.));\nENDSEC;\n", "text after the file");
    std::string early = reference;
    const auto at = early.find("ENDSEC;\nEND-ISO");
    early.insert(at, "ENDSEC;\nDATA;\n#998=EDGE_CURVE('',#1,#2,#3,.T.);\n");       // a second DATA section is never reached
    CHECK(props(openEnglish(".step", bytes(early))).details == referenceProps.details);

    // a file cut short is drawn as far as it goes and is not pretended to be complete or partial
    const auto cut = openEnglish(".step", bytes(reference.substr(0, reference.size() * 2 / 3)));
    const auto p = props(cut);
    CHECK(hasDetail(p, L"Model extents"));
    CHECK(std::stoi(narrow(detail(p, L"STEP entities"))) < static_cast<int>(f.count()));
    (void)thumb(cut, 96);
}

EVE_TEST(toolpath_step_malformed_references_cycles_and_absurd_values) {
    if (!available(".step")) return;
    P21 f;
    const auto a = f.vertexAt({0, 0, 0}), b = f.vertexAt({10, 0, 0});
    f.add(std::format("EDGE_CURVE('',#{},#{},#{},.T.)", a, b, f.next() + 1));
    f.add("LINE('',#1,#1)");
    // nothing referenced exists; self references; mutual references
    f.raw("#900=EDGE_CURVE('',#901,#902,#903,.T.);");
    f.raw("#910=VERTEX_POINT('',#910);#911=VERTEX_POINT('',#912);#912=VERTEX_POINT('',#911);");
    f.raw("#913=EDGE_CURVE('',#910,#911,#912,.T.);#914=EDGE_CURVE('',#914,#914,#914,.T.);");
    const auto loopA = f.next();
    f.add(std::format("SURFACE_CURVE('',#{},(),.PCURVE_S1.)", loopA + 1));
    f.add(std::format("SEAM_CURVE('',#{},(),.PCURVE_S1.)", loopA));
    f.add(std::format("EDGE_CURVE('',#{},#{},#{},.T.)", a, b, loopA));
    const auto selfPlacement = f.next();
    f.add(std::format("AXIS2_PLACEMENT_3D('',#{0},#{0},#{0})", selfPlacement));
    const auto lostCircle = f.add(std::format("CIRCLE('',#{},5.)", selfPlacement));
    f.add(std::format("EDGE_CURVE('',#{},#{},#{},.T.)", a, a, lostCircle));
    // arguments of the wrong kind, missing or in excess
    uint32_t junkId = 7000;
    for (const char* junk : {"EDGE_CURVE('',$,$,$,.T.);", "EDGE_CURVE('',*,*,*,*);", "EDGE_CURVE();", "VERTEX_POINT('',$);",
                             "CARTESIAN_POINT('',$);", "CARTESIAN_POINT('',());", "CARTESIAN_POINT('',(abc,def,ghi));",
                             "CARTESIAN_POINT('',(1.,2.,3.,4.,5.,6.));", "CIRCLE('',$,$);", "CIRCLE('',#1,-5.);", "CIRCLE('',#1,0.);",
                             "ELLIPSE('',#1,1.,$);", "DIRECTION('',(0.,0.,0.));", "AXIS2_PLACEMENT_3D('',$,$,$);", "POLY_LOOP('',());",
                             "POLY_LOOP('',(#1));", "POLYLINE('');", "PRODUCT();", "PRODUCT($,$,$,$);", "(LENGTH_UNIT();", "();",
                             "B_SPLINE_CURVE_WITH_KNOTS('',0,(#1,#2,#3),.U.,.F.,.F.,(3,3),(0.,1.),.U.);",
                             "B_SPLINE_CURVE_WITH_KNOTS('',99,(#1,#2,#3),.U.,.F.,.F.,(3,3),(0.,1.),.U.);",
                             "B_SPLINE_CURVE_WITH_KNOTS('',-2,(#1,#2,#3),.U.,.F.,.F.,(3,3),(0.,1.),.U.);",
                             "B_SPLINE_CURVE_WITH_KNOTS('',2,(#1,#2,#3),.U.,.F.,.F.,(1,1),(0.,1.),.U.);",
                             "B_SPLINE_CURVE_WITH_KNOTS('',2,(#1,#2,#3),.U.,.F.,.F.,(3,3),(0.),.U.);",
                             "B_SPLINE_CURVE_WITH_KNOTS('',2,(#1,#2,#3),.U.,.F.,.F.,(3,3),(1.,0.),.U.);",
                             "B_SPLINE_CURVE_WITH_KNOTS('',2,(#1,#2,#3),.U.,.F.,.F.,(3,3),(x,y),.U.);",
                             "B_SPLINE_CURVE_WITH_KNOTS('',2,(#1,#2,#3),.U.,.F.,.F.,(1000000000,1000000000),(0.,1.),.U.);",
                             "BEZIER_CURVE('',3,(#5),.U.,.F.,.F.);", "BEZIER_CURVE('',3,(),.U.,.F.,.F.);"})
        f.raw(std::format("#{}={}", junkId++, junk));
    // identifiers that are not identifiers, and statements that are not statements
    for (const char* junk : {"#99999999999999999999=CARTESIAN_POINT('',(1.,1.,1.));", "#4294967295=CARTESIAN_POINT('',(1.,1.,1.));",
                             "#4294967296=CARTESIAN_POINT('',(1.,1.,1.));", "#-5=CARTESIAN_POINT('',(1.,1.,1.));",
                             "#abc=CARTESIAN_POINT('',(1.,1.,1.));", "#=CARTESIAN_POINT('',(1.,1.,1.));", "#12;", "#13=;", "#14=(;",
                             "#15=()", "#16=((((;", "CARTESIAN_POINT('',(1.,1.,1.));", "=;", ";;;", "'lonely string';",
                             "#0=CARTESIAN_POINT('',(1.,2.,3.));#0=CARTESIAN_POINT('',(4.,5.,6.));"})
        f.raw(junk);
    // nested brackets a hundred thousand deep must not blow the stack
    f.raw("#1000=CARTESIAN_POINT(''," + std::string(100'000, '(') + "1." + std::string(100'000, ')') + ");");
    f.raw("#1001=(" + std::string(100'000, '(') + "LENGTH_UNIT()" + std::string(100'000, ')') + ");");
    // a two-coordinate point is flat; only the first three coordinates of a longer one count
    const auto flatPoint = f.add("CARTESIAN_POINT('',(0.,5.))");
    const auto flatVertex = f.add(std::format("VERTEX_POINT('',#{})", flatPoint));
    const auto tallPoint = f.add("CARTESIAN_POINT('',(0.,0.,7.,99.))");
    const auto tallVertex = f.add(std::format("VERTEX_POINT('',#{})", tallPoint));
    f.add(std::format("EDGE_CURVE('',#{},#{},#9999,.T.)", a, flatVertex));
    f.add(std::format("EDGE_CURVE('',#{},#{},#9999,.T.)", a, tallVertex));
    const auto text = f.text();
    const auto start = std::chrono::steady_clock::now();
    const auto doc = openEnglish(".step", bytes(text));
    const auto p = props(doc);
    CHECK_TEXT(detail(p, L"Model extents"), L"10 \u00d7 5 \u00d7 7");
    CHECK(!hasDetail(p, L"Note"));
    CHECK_TEXT(detail(p, L"Model name"), L"box.stp");                           // the empty products name nothing
    (void)thumb(doc, 192);
    (void)preview(doc, 384);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(20));

    // absurd numbers: the points that are too large to place are dropped, the rest is drawn
    P21 g;
    g.raw("#1=CARTESIAN_POINT('',(0.,0.,0.));#2=CARTESIAN_POINT('',(1.E300,0.,0.));#3=CARTESIAN_POINT('',(1.E999,0.,0.));");
    g.raw("#4=CARTESIAN_POINT('',(-1.E15,0.,0.));#5=CARTESIAN_POINT('',(nan,inf,-inf));#6=CARTESIAN_POINT('',(0.,3.,0.));");
    for (int id = 1; id <= 6; ++id) g.raw(std::format("#{}=VERTEX_POINT('',#{});", 10 + id, id));
    for (int id = 12; id <= 16; ++id) g.raw(std::format("#{}=EDGE_CURVE('',#11,#{},#{},.T.);", 20 + id, id, id));
    const auto gp = propsOf(g);
    CHECK_TEXT(detail(gp, L"Model extents"), L"0 \u00d7 3 \u00d7 0");
    CHECK(gp.comment.find(L"nan") == std::wstring::npos && gp.comment.find(L'?') == std::wstring::npos);
    (void)thumbOf(g, 128);

    // nothing but absurd geometry: no picture, and a card that says so
    P21 h;
    h.raw("#1=CARTESIAN_POINT('',(1.E300,1.E300,1.E300));#2=VERTEX_POINT('',#1);#3=EDGE_CURVE('',#2,#2,#9,.T.);");
    const auto hp = propsOf(h);
    (void)thumbOf(h, 96);
    CHECK_TEXT(detail(hp, L"Note"), L"Nothing drawable was found in the file");
    CHECK(!hasDetail(hp, L"Model extents"));
}

EVE_TEST(toolpath_step_oversized_statement_is_skipped) {
    if (!available(".step")) return;
    // one statement far beyond the size limit is dropped as a whole; reading resumes right after its ';'
    P21 f;
    f.edge({0, 0, 0}, {10, 0, 0});
    f.raw("#5000=FOO('" + std::string(12 * 1024 * 1024, 'x') + "');");
    f.edge({0, 0, 0}, {0, 5, 0});
    const auto text = f.text();
    const auto start = std::chrono::steady_clock::now();
    const auto doc = openEnglish(".step", bytes(text));
    const auto p = props(doc);
    CHECK_TEXT(detail(p, L"Model extents"), L"10 \u00d7 5 \u00d7 0");
    CHECK(!hasDetail(p, L"Note"));
    CHECK_TEXT(detail(p, L"STEP entities"), std::to_wstring(f.count()));        // the dropped statement is not an entity
    (void)thumb(doc, 96);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(30));
}

EVE_TEST(toolpath_step_huge_ids_are_only_looked_up) {
    if (!available(".step")) return;
    // ten million and four billion sized identifiers cost nothing: references are searched, never indexed
    P21 f;
    f.raw("#10000001=CARTESIAN_POINT('',(0.,0.,0.));");
    f.raw("#10000002=CARTESIAN_POINT('',(7.,0.,0.));");
    f.raw("#10000003=VERTEX_POINT('',#10000001);");
    f.raw("#10000004=VERTEX_POINT('',#10000002);");
    f.raw("#10000005=EDGE_CURVE('',#10000003,#10000004,#10000006,.T.);");
    f.raw("#4294967294=CARTESIAN_POINT('',(0.,9.,0.));");
    f.raw("#4294967293=VERTEX_POINT('',#4294967294);");
    f.raw("#4294967292=EDGE_CURVE('',#10000003,#4294967293,#1,.T.);");
    f.raw("#4294967295=CARTESIAN_POINT('',(500.,500.,500.));");                  // the reader's own "none": dropped
    f.raw("#5000000000=CARTESIAN_POINT('',(600.,600.,600.));");
    const auto start = std::chrono::steady_clock::now();
    const auto p = propsOf(f);
    CHECK_TEXT(detail(p, L"Model extents"), L"7 \u00d7 9 \u00d7 0");
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
}

std::shared_ptr<GeneratedStream> hugeModel(uint64_t total) {
    constexpr size_t width = 96;
    static const std::string head =
        "ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION((''),'2;1');\n"
        "FILE_NAME('huge.stp','2024-01-01T00:00:00',(''),(''),'','','');\nFILE_SCHEMA(('AUTOMOTIVE_DESIGN'));\nENDSEC;\nDATA;\n";
    // point, vertex, point, vertex, edge: five records of exactly `width` bytes per segment
    const auto record = [](uint64_t k) {
        const uint64_t id = k + 1, group = k / 5;
        const auto x = static_cast<double>(group % 1000), y = static_cast<double>(group / 1000 % 1000);
        std::string body;
        switch (k % 5) {
        case 0: body = std::format("CARTESIAN_POINT('',({:.1f},{:.1f},0.0))", x, y); break;
        case 2: body = std::format("CARTESIAN_POINT('',({:.1f},{:.1f},1.0))", x + 1, y); break;
        case 1:
        case 3: body = std::format("VERTEX_POINT('',#{})", id - 1); break;
        default: body = std::format("EDGE_CURVE('',#{},#{},#{},.T.)", id - 3, id - 1, id - 3); break;
        }
        std::string line = std::format("#{:010}={}", id, body);
        line.resize(width - 2, ' ');
        line += ";\n";
        return line;
    };
    return std::make_shared<GeneratedStream>(total, [record](uint64_t offset, char* out, size_t length) {
        for (size_t done = 0; done < length;) {
            const uint64_t at = offset + done;
            if (at < head.size()) {
                const size_t n = std::min(length - done, head.size() - static_cast<size_t>(at));
                std::memcpy(out + done, head.data() + at, n);
                done += n;
                continue;
            }
            const uint64_t k = (at - head.size()) / width;
            const auto inside = static_cast<size_t>((at - head.size()) % width);
            const auto line = record(k);
            const size_t n = std::min(length - done, width - inside);
            std::memcpy(out + done, line.data() + inside, n);
            done += n;
        }
    });
}

EVE_TEST(toolpath_step_huge_file_is_read_within_budget) {
    if (!available(".step")) return;
    const uint64_t total = 200ull << 20;
    const auto stream = hugeModel(total);
    const auto start = std::chrono::steady_clock::now();
    const auto doc = openStream(".step", stream);
    const auto p = props(doc);
    const auto image = thumb(doc, 128);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
    CHECK(stream->requested < (90ull << 20));                  // the byte budget (one cached parse), never the whole file
    CHECK(stream->requested > (1ull << 20));
    CHECK_TEXT(detail(p, L"Note"), L"Only part of the file was read");
    CHECK(detail(p, L"STEP entities").ends_with(L"+"));
    CHECK_TEXT(detail(p, L"STEP schema"), L"AP214 (AUTOMOTIVE_DESIGN)");
    CHECK(hasDetail(p, L"Model extents"));
    CHECK(p.bytes == total);
    CHECK(colors(image) > 12);
    (void)preview(doc, 300);
}

EVE_TEST(toolpath_step_truncation_garbage_and_empty_files) {
    if (!available(".step")) return;
    auto f = brick();
    f.edge({10, 0, 0}, {10, 0, 0}, f.circle({0, 0, 0}, 10));
    f.edge({0, 0, 0}, {10, 0, 0}, f.bezier({0, 0, 0}, {5, 10, 0}, {10, 0, 0}, "1.,2.,1."));
    sweep(".step", f.text(), 53);

    // random bytes behind a valid header: no geometry, but the header facts survive
    std::mt19937 rng(99);
    std::string junk;
    for (size_t i = 0; i < (1u << 16); ++i) junk += static_cast<char>(rng());
    const auto noisy = "ISO-10303-21;\nHEADER;\nFILE_SCHEMA(('AUTOMOTIVE_DESIGN'));\nENDSEC;\nDATA;\n" + junk;
    const auto doc = openEnglish(".step", bytes(noisy));
    const auto p = props(doc);
    CHECK_TEXT(detail(p, L"STEP schema"), L"AP214 (AUTOMOTIVE_DESIGN)");
    CHECK_TEXT(detail(p, L"Note"), L"Nothing drawable was found in the file");
    (void)thumb(doc, 96);
    (void)preview(doc, 200);

    // a header that never ends
    const auto unfinished = "ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION(('" + std::string(1 << 20, 'd');
    const auto stuck = openEnglish(".step", bytes(unfinished));
    (void)props(stuck);
    (void)thumb(stuck, 96);

    // an empty file is a card that says so
    auto empty = openStream(".step", std::make_shared<GeneratedStream>(0, [](uint64_t, char*, size_t) {}));
    const auto ep = props(empty);
    CHECK_TEXT(detail(ep, L"Note"), L"The file is empty");
    CHECK(ep.bytes == 0);
    (void)thumb(empty, 96);
    (void)preview(empty, 200);
    CHECK(!accepted(".step", std::string(64, 'x')));
}

EVE_TEST(toolpath_step_french) {
    if (!available(".stp")) return;
    P21 f;
    f.product("B-1", "Brique");
    f.lengthUnit();
    f.box(10.5, 20, 30);
    const auto text = f.text();
    const auto doc = openFrench(".stp", bytes(text));
    const auto p = props(doc);
    CHECK_TEXT(detail(p, L"Sch\u00e9ma STEP"), L"AP214 (AUTOMOTIVE_DESIGN)");
    CHECK_TEXT(detail(p, L"Nom du mod\u00e8le"), L"Brique");
    CHECK_TEXT(detail(p, L"Dimensions du mod\u00e8le"), L"10,5 \u00d7 20 \u00d7 30 mm");
    CHECK_TEXT(detail(p, L"Unit\u00e9s du mod\u00e8le"), L"mm");
    CHECK_TEXT(detail(p, L"Solides / faces / ar\u00eates"), L"1 / 6 / 12");
    CHECK_TEXT(detail(p, L"Auteur du mod\u00e8le"), L"Ada Lovelace");
    CHECK_TEXT(detail(p, L"Organisation"), L"Analytical Engines");
    CHECK_TEXT(detail(p, L"Mod\u00e8le cr\u00e9\u00e9 le"), L"2024-03-15 10:15:30");
    CHECK_TEXT(detail(p, L"Syst\u00e8me de cr\u00e9ation"), L"EVE CAD 2024");
    CHECK_TEXT(detail(p, L"Pr\u00e9processeur"), L"EVE Writer 1.0");
    CHECK_TEXT(detail(p, L"Description du mod\u00e8le"), L"Box test");
    CHECK_TEXT(detail(p, L"Entit\u00e9s STEP"), std::to_wstring(f.count()));
    CHECK_HAS(detail(p, L"Types d\u2019entit\u00e9s"), L"EDGE_CURVE 12");
    CHECK(!hasDetail(p, L"STEP schema") && !hasDetail(p, L"Model extents"));
    CHECK_TEXT(p.comment, L"Sch\u00e9ma STEP: AP214 (AUTOMOTIVE_DESIGN) | Nom du mod\u00e8le: Brique | Dimensions du mod\u00e8le: 10,5 \u00d7 20 \u00d7 30 mm");
    (void)thumb(doc, 128);
    (void)preview(doc, 256);

    P21 none;
    const auto noneText = none.text();
    CHECK_TEXT(detail(props(openFrench(".step", bytes(noneText))), L"Remarque"), L"Aucun \u00e9l\u00e9ment dessinable trouv\u00e9 dans le fichier");
    auto empty = openStream(".step", std::make_shared<GeneratedStream>(0, [](uint64_t, char*, size_t) {}), true);
    CHECK_TEXT(detail(props(empty), L"Remarque"), L"Le fichier est vide");
    const auto partial = props(openStream(".step", hugeModel(200ull << 20), true));
    CHECK_TEXT(detail(partial, L"Remarque"), L"Seule une partie du fichier a \u00e9t\u00e9 lue");
}

EVE_TEST(toolpath_step_fuzz) {
    if (!available(".step")) return;
    auto f = brick();
    f.edge({10, 0, 0}, {10, 0, 0}, f.circle({0, 0, 0}, 10));
    f.edge({0, 0, 0}, {10, 0, 0}, f.bezier({0, 0, 0}, {5, 10, 0}, {10, 0, 0}, "1.,2.,1."));
    f.edge({0, 0, 0}, {10, 0, 0}, f.alias(f.ellipse({0, 0, 0}, 3, 2)));
    f.chain({{0, 0, 0}, {1, 1, 1}, {2, 0, 2}}, true);
    fuzz(".step", bytes(f.text()), 96);
    fuzz(".step", bytes(f.text("\r\n")), 96, 11);
    fuzz(".stp", bytes(f.text(" ")), 96, 13);
}
}
