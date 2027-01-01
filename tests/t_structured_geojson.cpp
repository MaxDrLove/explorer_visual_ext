#include "t_structured_geo_support.h"
#include <array>
#include <cstdint>
#include <limits>
#include <source_location>
#include <stdexcept>

namespace {
using namespace tests;
using namespace tests::sdoc;
namespace sx = eve::structured;

// ---- fixtures ----------------------------------------------------------------------------------------------------
std::string lonLat(const Fix& f) {
    auto out = std::format("[{:.7f},{:.7f}", f.lon, f.lat);
    if (f.ele != kAbsent) out += std::format(",{:.1f}", f.ele);
    return out + "]";
}
std::string coordinateList(std::span<const Fix> fixes) {
    std::string out = "[";
    for (size_t i = 0; i < fixes.size(); ++i) out += (i ? "," : "") + lonLat(fixes[i]);
    return out + "]";
}
std::string joined(const std::vector<std::string>& parts) {
    std::string out = "[";
    for (size_t i = 0; i < parts.size(); ++i) out += (i ? "," : "") + parts[i];
    return out + "]";
}
std::string geometryOf(std::string_view type, std::string_view coordinates) {
    return "{\"type\":\"" + std::string(type) + "\",\"coordinates\":" + std::string(coordinates) + "}";
}
std::string pointOf(const Fix& f) { return geometryOf("Point", lonLat(f)); }
std::string multiPointOf(std::span<const Fix> fixes) { return geometryOf("MultiPoint", coordinateList(fixes)); }
std::string lineOf(std::span<const Fix> fixes) { return geometryOf("LineString", coordinateList(fixes)); }
std::string multiLineOf(std::initializer_list<std::vector<Fix>> lines) {
    std::vector<std::string> parts;
    for (const auto& line : lines) parts.push_back(coordinateList(line));
    return geometryOf("MultiLineString", joined(parts));
}
// The coordinates of a polygon: its outer ring, then its holes.
std::string ringsOf(std::span<const Fix> outer, std::initializer_list<std::vector<Fix>> holes = {}) {
    std::vector<std::string> parts{coordinateList(outer)};
    for (const auto& hole : holes) parts.push_back(coordinateList(hole));
    return joined(parts);
}
std::string polygonOf(std::span<const Fix> outer, std::initializer_list<std::vector<Fix>> holes = {}) {
    return geometryOf("Polygon", ringsOf(outer, holes));
}
std::string multiPolygonOf(const std::vector<std::string>& polygons) { return geometryOf("MultiPolygon", joined(polygons)); }
std::string collectionOf(const std::vector<std::string>& geometries) {
    return "{\"type\":\"GeometryCollection\",\"geometries\":" + joined(geometries) + "}";
}
std::string featureOf(std::string_view properties, std::string_view geometry) {
    return "{\"type\":\"Feature\",\"properties\":" + std::string(properties) + ",\"geometry\":" + std::string(geometry) + "}";
}
std::string named(std::string_view name, std::string_view geometry) { return featureOf("{\"name\":" + jsonString(name) + "}", geometry); }
// `members` are more members of the collection, each followed by a comma.
std::string featureCollection(const std::vector<std::string>& features, std::string_view members = {}) {
    return "{\"type\":\"FeatureCollection\"," + std::string(members) + "\"features\":" + joined(features) + "}";
}

void must(bool condition, std::string_view what, std::source_location at = std::source_location::current()) {
    if (!condition) throw std::runtime_error(std::format("{}:{}: {}", at.file_name(), at.line(), what));
}
// The colour of a translucent polygon fill over the ground of the map.
UINT tintOf(size_t feature) {
    const bool light = lightTheme();
    return sx::blend(geo::mapBackground(light), geo::featureColor(feature), light ? .26 : .3);
}
// How far the pixels around a spot stray from the ground: above 30, a line or a dot passes there.
int inkAt(const Bitmap& image, Spot at, UINT ground, int radius = 1) {
    int best = 0;
    for (long y = at.y - radius; y <= at.y + radius; ++y)
        for (long x = at.x - radius; x <= at.x + radius; ++x) {
            if (x < 0 || y < 0 || x >= static_cast<long>(image.width) || y >= static_cast<long>(image.height)) continue;
            const auto p = pixel(image, static_cast<UINT>(x), static_cast<UINT>(y));
            best = std::max({best, std::abs(int(p[2]) - int((ground >> 16) & 255)), std::abs(int(p[1]) - int((ground >> 8) & 255)),
                             std::abs(int(p[0]) - int(ground & 255))});
        }
    return best;
}

// One of each kind of geometry, none on another (about 9 km by 5 km): a point, a multi-point, a line with elevations, a
// multi-line, a polygon with a hole, a multi-polygon (a box with a hole and a triangle), a geometry collection and a
// feature without any geometry.
struct Collection {
    Fix pin{47.4225, 8.500};
    std::vector<Fix> cloud{{47.400, 8.510}, {47.405, 8.520}, {47.400, 8.530}};
    std::vector<Fix> trail{{47.410, 8.500, 400}, {47.415, 8.510, 450}, {47.420, 8.520, 430}, {47.425, 8.530, 500}};
    std::vector<Fix> splitA{{47.400, 8.540}, {47.410, 8.550}};
    std::vector<Fix> splitB{{47.415, 8.540}, {47.420, 8.550}, {47.425, 8.560}};
    std::vector<Fix> lake = box(47.430, 8.500, 47.450, 8.530);
    std::vector<Fix> lakeHole = box(47.436, 8.510, 47.444, 8.520);
    std::vector<Fix> islands = box(47.430, 8.540, 47.440, 8.560);
    std::vector<Fix> islandHole = box(47.434, 8.545, 47.436, 8.555);
    std::vector<Fix> triangle{{47.430, 8.570}, {47.430, 8.580}, {47.440, 8.575}, {47.430, 8.570}};
    Fix bundlePoint{47.400, 8.590};
    std::vector<Fix> bundleLine{{47.410, 8.585}, {47.415, 8.590}, {47.425, 8.595}};
    std::string text;
    Collection() {
        text = featureCollection(
            {featureOf(R"({"name":"Pin","kind":"poi"})", pointOf(pin)), named("Cloud", multiPointOf(cloud)), named("Trail", lineOf(trail)),
             named("Split", multiLineOf({splitA, splitB})), named("Lake", polygonOf(lake, {lakeHole})),
             named("Islands", multiPolygonOf({ringsOf(islands, {islandHole}), ringsOf(triangle)})),
             named("Bundle", collectionOf({pointOf(bundlePoint), lineOf(bundleLine)})), featureOf(R"({"name":"Nothing"})", "null")},
            R"("name":"Swiss samples","crs":{"type":"name","properties":{"name":"urn:ogc:def:crs:OGC:1.3:CRS84"}},"bbox":[8.0,47.0,9.0,48.0],)");
    }
};

// ---- what is read ------------------------------------------------------------------------------------------------
EVE_TEST(structured_geojson_every_geometry_kind) {
    const Collection all;
    const auto data = parseGeoJson(all.text);
    CHECK(data->title == L"Swiss samples");
    CHECK(data->counts.features == 8 && data->features.size() == 8);
    CHECK(data->counts.points == 5 && data->counts.lines == 4 && data->counts.polygons == 3 && data->counts.vertices == 36);
    CHECK(data->counts.invalid == 0 && data->counts.tracks == 0 && data->counts.waypoints == 0 && data->lineParts == 4);
    struct Expected {
        const wchar_t* name;
        geo::Shape shape;
        uint32_t vertices;
    };
    // The ring of a polygon counts its closing vertex; a point counts as one.
    const std::array<Expected, 8> expected{{{L"Pin", geo::Shape::point, 1},
                                            {L"Cloud", geo::Shape::point, 3},
                                            {L"Trail", geo::Shape::line, 4},
                                            {L"Split", geo::Shape::line, 5},
                                            {L"Lake", geo::Shape::polygon, 10},
                                            {L"Islands", geo::Shape::polygon, 14},
                                            {L"Bundle", geo::Shape::mixed, 4},
                                            {L"Nothing", geo::Shape::none, 0}}};
    for (size_t i = 0; i < expected.size(); ++i) {
        CHECK(data->features[i].name == expected[i].name);
        CHECK(data->features[i].shape == expected[i].shape);
        CHECK(data->features[i].vertices == expected[i].vertices);
    }
    const double split = lengthOf(all.splitA) + lengthOf(all.splitB);
    CHECK(std::fabs(data->features[2].meters - lengthOf(all.trail)) < 0.01);
    CHECK(std::fabs(data->features[3].meters - split) < 0.01);
    CHECK(data->features[0].meters == 0 && data->features[4].meters == 0 && data->features[5].meters == 0);
    // The coordinates decide the bounds, not the "bbox" of the collection (8, 47, 9, 48).
    CHECK(data->bounds.valid && std::fabs(data->bounds.west - 8.5) < 1e-9 && std::fabs(data->bounds.east - 8.595) < 1e-9);
    CHECK(std::fabs(data->bounds.south - 47.4) < 1e-9 && std::fabs(data->bounds.north - 47.45) < 1e-9);

    auto doc = openEnglishText(".geojson", all.text);
    const auto p = props(doc);
    CHECK(detailOrEmpty(p, L"Features") == L"8" && detailOrEmpty(p, L"Points") == L"5");
    CHECK(detailOrEmpty(p, L"Lines") == L"4" && detailOrEmpty(p, L"Polygons") == L"3");
    CHECK(!detail(p, L"Tracks") && !detail(p, L"Waypoints") && !detail(p, L"Segments") && !detail(p, L"Routes"));   // words of GPX
    const double total = lengthOf(all.trail) + split + lengthOf(all.bundleLine);
    CHECK(std::fabs(metersOf(detailOrEmpty(p, L"Distance")) - total) < total * 0.005);
    CHECK(detailOrEmpty(p, L"Elevation gain") == L"+120 m" && detailOrEmpty(p, L"Elevation loss") == L"-20 m");
    CHECK(detailOrEmpty(p, L"Minimum elevation") == L"400 m" && detailOrEmpty(p, L"Maximum elevation") == L"500 m");
    CHECK(!detail(p, L"Duration") && !detail(p, L"Start time") && !detail(p, L"Average speed"));
    CHECK(detailOrEmpty(p, L"Bounding box") == L"47.4000\u00b0 N, 8.5000\u00b0 E \u2013 47.4500\u00b0 N, 8.5950\u00b0 E");
    CHECK(p.vertices == 41);
    CHECK(p.comment.starts_with(L"Swiss samples | 8 features | ") && p.comment.ends_with(L" km"));
    validate(thumb(doc, 256), 256);
    validate(page(doc, 512).bitmap, 512);

    auto french = openFrench(".geojson", bytes(all.text));
    const auto q = props(french);
    CHECK(detailOrEmpty(q, L"Entit\u00e9s") == L"8" && detailOrEmpty(q, L"Polygones") == L"3" && detailOrEmpty(q, L"Lignes") == L"4");
    CHECK(detailOrEmpty(q, L"D\u00e9nivel\u00e9 positif") == L"+120 m" && detailOrEmpty(q, L"D\u00e9nivel\u00e9 n\u00e9gatif") == L"-20 m");
    CHECK(detailOrEmpty(q, L"Bo\u00eete englobante") == L"47,4000\u00b0 N, 8,5000\u00b0 E \u2013 47,4500\u00b0 N, 8,5950\u00b0 E");
    CHECK(q.comment.find(L"8 entit\u00e9s") != std::wstring::npos);
}

EVE_TEST(structured_geojson_any_root_kind_is_read) {
    struct Kind {
        std::string label, geometry;
        size_t points, lines, polygons, vertices;
        geo::Shape shape;
        uint32_t featureVertices;
    };
    const std::vector<Fix> three{{47.0, 8.0}, {47.01, 8.01}, {47.02, 8.0}};
    const std::vector<Fix> two{{47.0, 8.1}, {47.01, 8.11}};
    const std::vector<Fix> triangle{{47.0, 8.2}, {47.01, 8.21}, {47.02, 8.2}, {47.0, 8.2}};
    const std::vector<Kind> kinds{
        {"Point", pointOf({47.0, 8.0}), 1, 0, 0, 0, geo::Shape::point, 1},
        {"MultiPoint", multiPointOf(three), 3, 0, 0, 0, geo::Shape::point, 3},
        {"LineString", lineOf(three), 0, 1, 0, 3, geo::Shape::line, 3},
        {"MultiLineString", multiLineOf({three, two}), 0, 2, 0, 5, geo::Shape::line, 5},
        {"Polygon", polygonOf(box(47.0, 8.0, 47.01, 8.01), {box(47.002, 8.002, 47.004, 8.004)}), 0, 0, 1, 10, geo::Shape::polygon, 10},
        {"MultiPolygon", multiPolygonOf({ringsOf(box(47.0, 8.0, 47.01, 8.01)), ringsOf(triangle)}), 0, 0, 2, 9, geo::Shape::polygon, 9},
        {"GeometryCollection", collectionOf({pointOf({47.0, 8.0}), lineOf(two)}), 1, 1, 0, 2, geo::Shape::mixed, 3}};
    for (const auto& kind : kinds) {
        // As the root, as a feature, and in a collection of one feature.
        const std::array<std::string, 3> wrappings{kind.geometry, featureOf(R"({"name":"W"})", kind.geometry),
                                                   featureCollection({featureOf("{}", kind.geometry)})};
        for (size_t w = 0; w < wrappings.size(); ++w) {
            const auto label = std::format("{} as wrapping {}", kind.label, w);
            const auto data = parseGeoJson(wrappings[w]);
            must(data->counts.features == 1 && data->features.size() == 1, label);
            must(data->counts.points == kind.points && data->counts.lines == kind.lines && data->counts.polygons == kind.polygons, label);
            must(data->counts.vertices == kind.vertices && data->counts.invalid == 0, label);
            must(data->features[0].shape == kind.shape && data->features[0].vertices == kind.featureVertices, label);
            must(data->features[0].name == (w == 1 ? L"W" : L""), label);
            auto doc = openEnglishText(".geojson", wrappings[w]);
            must(props(doc).vertices == kind.vertices + kind.points, label);
            validate(thumb(doc, 128), 128);
            validate(page(doc, 384).bitmap, 384);
        }
    }
    // A collection without any feature has nothing to draw: a placeholder, no bounds.
    const std::string none = R"({"type":"FeatureCollection","features":[]})";
    auto doc = openEnglishText(".geojson", none);
    const auto p = props(doc);
    CHECK(detailOrEmpty(p, L"Features") == L"0" && !detail(p, L"Bounding box") && !detail(p, L"Distance") && p.vertices == 0);
    const auto shown = page(doc, 384);
    validate(shown.bitmap, 384);
    CHECK(shown.total == 0);
    validate(thumb(doc, 128), 128);
    auto french = openFrench(".geojson", bytes(none));
    CHECK(difference(page(french, 384).bitmap, shown.bitmap) > 0.0005);
    CHECK(french.language.text(L"No geometry") == L"Aucune g\u00e9om\u00e9trie");
}

EVE_TEST(structured_geojson_member_order_and_foreign_members) {
    // Members in reverse order, foreign members of every kind, a deep "properties": nothing of it matters.
    const std::string text =
        R"({"features":[{"properties":{"name":"Backwards","meta":{"deep":[1,[2,[3,{"k":null}]]]}},"geometry":{"coordinates":[[8.0,47.0],[8.1,47.1]],)"
        R"("type":"LineString","foreign":[true,false]},"id":7,"type":"Feature","extra":{"x":[1,2,3]}}],"type":"FeatureCollection","generator":"tests"})";
    const auto data = parseGeoJson(text);
    CHECK(data->counts.features == 1 && data->features[0].name == L"Backwards" && data->counts.lines == 1 && data->counts.vertices == 2);
    auto doc = openEnglishText(".geojson", text);
    const auto p = props(doc);
    CHECK(std::fabs(metersOf(detailOrEmpty(p, L"Distance")) - greatCircle(8.0, 47.0, 8.1, 47.1)) < 5);
    validate(page(doc, 320).bitmap, 320);
}

EVE_TEST(structured_geojson_feature_names) {
    struct Case {
        std::string properties;
        std::wstring expected;
    };
    // "name" wins over "title" over "label", whatever the order and the case of the keys; only text and numbers are names.
    const std::vector<Case> cases{
        {R"({"name":"A"})", L"A"},
        {R"({"title":"T"})", L"T"},
        {R"({"label":"L"})", L"L"},
        {R"({"label":"L","title":"T","name":"N"})", L"N"},
        {R"({"title":"T","name":"N"})", L"N"},
        {R"({"name":"N","title":"T"})", L"N"},
        {R"({"label":"L","title":"T"})", L"T"},
        {R"({"NAME":"N"})", L"N"},
        {R"({"Title":"T"})", L"T"},
        {R"({"name":42})", L"42"},
        {R"({"name":3.50})", L"3.50"},
        {R"({"name":true,"title":"T"})", L"T"},
        {R"({"name":{"a":1},"title":"T"})", L"T"},
        {R"({"name":[1],"label":"L"})", L"L"},
        {R"({"name":null,"title":"T"})", L"T"},
        {R"({"name":"caf\u00e9"})", L"caf\u00e9"},
        {R"({"name":"\ud83d\ude00 smile"})", L"\U0001F600 smile"},
        {R"({"name":"a\u202eb"})", L"a?b"},   // a right-to-left override could reorder the list
        {R"({"name":"a\u0001b"})", L"a?b"},
        {R"({"name":"  a \t b\n c  "})", L"a b c"},
        {R"({"name":"","title":"T"})", L"T"},
        {R"({"name":"   ","label":"L"})", L"L"},
        {R"({"name":"first","NAME":"second"})", L"first"},
        {R"({"kind":"poi"})", L""},
        {"{}", L""},
        {"null", L""},
        {R"("text")", L""},
    };
    std::vector<std::string> features;
    for (const auto& c : cases) features.push_back(featureOf(c.properties, "null"));
    const auto data = parseGeoJson(featureCollection(features));
    CHECK(data->features.size() == cases.size());
    for (size_t i = 0; i < cases.size(); ++i) must(data->features[i].name == cases[i].expected, cases[i].properties);

    const std::string tooLong(400, 'L');
    const auto clipped = parseGeoJson(featureCollection({named(tooLong, "null")}));
    const auto& name = clipped->features.at(0).name;
    CHECK(name.size() == 160 && name.back() == L'\u2026' && name.find_first_not_of(L'L') == 159);

    // The collection has a name too: text, or nothing.
    const auto one = featureOf("{}", pointOf({47.0, 8.0}));
    CHECK(parseGeoJson(featureCollection({one}, R"("name":"  My\tmap  ",)"))->title == L"My map");
    const auto numbered = featureCollection({one}, R"("name":5,)");
    CHECK(parseGeoJson(numbered)->title.empty());
    auto doc = openEnglishText(".geojson", numbered);
    CHECK(props(doc).comment.starts_with(L"1 feature"));
}

EVE_TEST(structured_geojson_elevations) {
    const auto line = [](std::string_view coordinates) { return featureCollection({named("L", geometryOf("LineString", coordinates))}); };
    const auto elevationsOf = [&](std::string_view coordinates) {
        auto doc = openEnglishText(".geojson", line(coordinates));
        return props(doc);
    };
    // Flat ground: the extremes, and no climb to report.
    const auto flat = line("[[8.0,47.0,100],[8.01,47.0,100],[8.02,47.0,100]]");
    const auto flatData = parseGeoJson(flat);
    CHECK(flatData->hasElevation() && flatData->gradient == geo::Gradient::none && flatData->gain == 0 && flatData->loss == 0);
    const auto plain = elevationsOf("[[8.0,47.0,100],[8.01,47.0,100],[8.02,47.0,100]]");
    CHECK(!detail(plain, L"Elevation gain") && !detail(plain, L"Elevation loss"));
    CHECK(detailOrEmpty(plain, L"Minimum elevation") == L"100 m" && detailOrEmpty(plain, L"Maximum elevation") == L"100 m");
    validate(page(openEnglishText(".geojson", flat), 384).bitmap, 384);

    // Up 60 m, down 30 m: the relief colours the line.
    const auto hill = line("[[8.0,47.0,100],[8.01,47.0,160],[8.02,47.0,130]]");
    CHECK(parseGeoJson(hill)->gradient == geo::Gradient::elevation);
    const auto hilly = elevationsOf("[[8.0,47.0,100],[8.01,47.0,160],[8.02,47.0,130]]");
    CHECK(detailOrEmpty(hilly, L"Elevation gain") == L"+60 m" && detailOrEmpty(hilly, L"Elevation loss") == L"-30 m");
    CHECK(detailOrEmpty(hilly, L"Minimum elevation") == L"100 m" && detailOrEmpty(hilly, L"Maximum elevation") == L"160 m");

    // A fourth number is not a time (GeoJSON has none): it is ignored.
    const auto fourth = line("[[8.0,47.0,100,1717228800],[8.01,47.0,110,1717228900]]");
    const auto timed = parseGeoJson(fourth);
    CHECK(!timed->hasTime() && timed->timedVertices == 0 && timed->hasElevation());
    const auto clocked = elevationsOf("[[8.0,47.0,100,1717228800],[8.01,47.0,110,1717228900]]");
    CHECK(!detail(clocked, L"Duration") && !detail(clocked, L"Start time") && detailOrEmpty(clocked, L"Maximum elevation") == L"110 m");

    // Not numbers, or not on Earth: no elevation at all.
    for (const auto* coordinates : {"[[8.0,47.0,null],[8.01,47.0,\"high\"]]", "[[8.0,47.0,1e9],[8.01,47.0,1e9]]", "[[8.0,47.0],[8.01,47.0]]"}) {
        must(!parseGeoJson(line(coordinates))->hasElevation(), coordinates);
        const auto bare = elevationsOf(coordinates);
        must(!detail(bare, L"Minimum elevation") && !detail(bare, L"Elevation gain"), coordinates);
    }

    // Some vertices without one: the others still count.
    const auto patchy = elevationsOf("[[8.0,47.0,100],[8.01,47.0],[8.02,47.0,120]]");
    CHECK(detailOrEmpty(patchy, L"Minimum elevation") == L"100 m" && detailOrEmpty(patchy, L"Maximum elevation") == L"120 m");
    CHECK(detailOrEmpty(patchy, L"Elevation gain") == L"+20 m" && detailOrEmpty(patchy, L"Elevation loss") == L"0 m");
}

EVE_TEST(structured_geojson_declared_bounds) {
    const auto withBbox = [](std::string_view bbox) { return featureCollection({featureOf("{}", "null")}, "\"bbox\":" + std::string(bbox) + ","); };
    const auto boundsOf = [&](std::string_view bbox) { return parseGeoJson(withBbox(bbox))->bounds; };
    // Without coordinates, the "bbox" of the file says where the features are: four numbers, or six with altitudes.
    for (const auto* good : {"[8,47,10,49]", "[8,47,0,10,49,3000]"}) {
        const auto b = boundsOf(good);
        must(b.valid && b.west == 8 && b.south == 47 && b.east == 10 && b.north == 49, good);
        auto doc = openEnglishText(".geojson", withBbox(good));
        must(detailOrEmpty(props(doc), L"Bounding box") == L"47.00\u00b0 N, 8.00\u00b0 E \u2013 49.00\u00b0 N, 10.00\u00b0 E", good);
        validate(page(doc, 384).bitmap, 384);
    }
    // Anything else is no bounding box.
    for (const auto* bad : {"[8,47,10]", "[8,47,10,49,5]", "\"8,47,10,49\"", "[10,47,8,49]", "[8,49,10,47]", "[8,47,10,95]", "[8,47,\"10\",49]",
                            "{\"west\":8}", "[]", "null"}) {
        must(!boundsOf(bad).valid, bad);
        auto doc = openEnglishText(".geojson", withBbox(bad));
        must(!detail(props(doc), L"Bounding box"), bad);
    }
    // A bare geometry may carry it too, even an empty one.
    const auto empty = parseGeoJson(R"({"type":"LineString","coordinates":[],"bbox":[8,47,10,49]})");
    CHECK(empty->bounds.valid && empty->bounds.east == 10 && empty->bounds.north == 49 && empty->vertices.empty());
}

// ---- what is wrong ----------------------------------------------------------------------------------------------
EVE_TEST(structured_geojson_broken_geometries_are_skipped) {
    const std::vector<std::string> entries{
        "42",
        "{}",
        "null",
        R"({"type":"Feature","geometry":{"type":"Point"}})",                                      // no coordinates
        R"({"type":"Feature","geometry":{"type":"Point","coordinates":"8.5,47.2"}})",            // text, not an array
        R"({"type":"Feature","geometry":{"type":"Point","coordinates":[]}})",
        R"("text")",
        R"({"type":"Feature","geometry":{"type":"Point","coordinates":[8.5]}})",
        R"({"type":"Feature","geometry":{"type":"Point","coordinates":["a","b"]}})",
        R"({"type":"Feature","geometry":{"type":"Point","coordinates":[200,95]}})",              // not on Earth
        R"({"type":"Feature","geometry":{"type":"Circle","coordinates":[8.5,47.2]}})",           // not a GeoJSON type
        R"({"type":"Feature","geometry":{"type":"LineString","coordinates":[[8.0,47.0],[8.5],[null,null],[8.1,47.1]]}})",
        "[1,2]",
        R"({"no":"type"})",
        R"({"type":"Feature","geometry":"Point"})",
        R"({"type":"Feature","geometry":[]})"};
    const auto text = featureCollection(entries);
    const auto data = parseGeoJson(text);
    // Whatever is not an object is no feature; every object is one, with or without a usable geometry.
    CHECK(data->counts.features == 12 && data->features.size() == 12);
    CHECK(data->counts.invalid == 6 && data->counts.lines == 1 && data->counts.vertices == 2 && data->counts.points == 0 && data->lineParts == 1);
    using geo::Shape;
    const std::array<Shape, 12> shapes{Shape::none, Shape::none, Shape::none, Shape::point, Shape::point, Shape::point,
                                       Shape::point, Shape::none, Shape::line, Shape::none, Shape::none, Shape::none};
    for (size_t i = 0; i < shapes.size(); ++i) must(data->features[i].shape == shapes[i], std::format("feature {}", i));
    auto doc = openEnglishText(".geojson", text);
    const auto p = props(doc);
    CHECK(p.vertices == 2 && detailOrEmpty(p, L"Invalid points") == L"6" && detailOrEmpty(p, L"Features") == L"12");
    validate(page(doc, 384).bitmap, 384);
    validate(thumb(doc, 200), 200);

    // Python writes NaN and Infinity where a number is missing: those vertices are skipped, the others kept.
    const auto odd = featureCollection({named("Odd", geometryOf("LineString", "[[8.0,47.0],[NaN,47.1],[Infinity,47.2],[8.1,-Infinity],[8.2,47.3]]"))});
    const auto oddData = parseGeoJson(odd);
    CHECK(oddData->counts.vertices == 2 && oddData->counts.invalid == 3 && oddData->meters > 30000);
    validate(page(openEnglishText(".geojson", odd), 320).bitmap, 320);
}

EVE_TEST(structured_geojson_empty_geometries) {
    const std::vector<std::string> features{
        named("a", geometryOf("LineString", "[]")),   // a line without a vertex is still a line
        named("b", geometryOf("MultiLineString", "[[],[]]")),
        named("c", geometryOf("Polygon", "[]")),
        named("d", geometryOf("Polygon", "[[]]")),
        named("e", geometryOf("MultiPoint", "[]")),
        named("f", R"({"type":"GeometryCollection"})"),
        named("g", geometryOf("LineString", "[[8.0,47.0]]"))};
    const auto text = featureCollection(features);
    const auto data = parseGeoJson(text);
    CHECK(data->counts.features == 7 && data->counts.lines == 4 && data->counts.polygons == 1 && data->counts.vertices == 1);
    CHECK(data->counts.points == 0 && data->counts.invalid == 0 && data->lineParts == 1);
    using geo::Shape;
    const std::array<Shape, 7> shapes{Shape::line, Shape::line, Shape::none, Shape::polygon, Shape::none, Shape::none, Shape::line};
    for (size_t i = 0; i < shapes.size(); ++i) must(data->features[i].shape == shapes[i], std::format("feature {}", i));
    CHECK(data->features[6].vertices == 1 && data->features[6].meters == 0 && data->meters == 0);
    auto doc = openEnglishText(".geojson", text);
    CHECK(detailOrEmpty(props(doc), L"Bounding box") == L"47.000000\u00b0 N, 8.000000\u00b0 E");   // a single point
    validate(page(doc, 384).bitmap, 384);
    validate(thumb(doc, 200), 200);

    // Nothing but empty shells: no bounds, and the placeholder of an empty map.
    const auto hollow = featureCollection({features[0], features[1], features[2], features[3], features[4], features[5]});
    CHECK(!parseGeoJson(hollow)->bounds.valid);
    auto shells = openEnglishText(".geojson", hollow);
    CHECK(!detail(props(shells), L"Bounding box") && props(shells).vertices == 0);
    validate(page(shells, 384).bitmap, 384);
    validate(thumb(shells, 96), 96);
}

EVE_TEST(structured_geojson_projected_coordinates_are_reported) {
    // Metres of a projected system (EPSG:3857) where degrees are expected: none of them can be placed.
    const auto text = featureCollection({named("Metres", geometryOf("LineString", "[[950000,6000000],[950100,6000100],[950200,6000300]]"))});
    const auto data = parseGeoJson(text);
    CHECK(data->counts.invalid == 3 && data->counts.vertices == 0 && !data->bounds.valid && data->meters == 0);
    auto doc = openEnglishText(".geojson", text);
    const auto p = props(doc);
    CHECK(detailOrEmpty(p, L"Invalid points") == L"3" && !detail(p, L"Bounding box"));
    validate(page(doc, 384).bitmap, 384);
    validate(thumb(doc, 128), 128);
    auto french = openFrench(".geojson", bytes(text));
    CHECK(detailOrEmpty(props(french), L"Points non valides") == L"3");
}

// ---- the map -----------------------------------------------------------------------------------------------------
EVE_TEST(structured_geojson_crosses_the_antimeridian) {
    // Fiji-like: the path goes from 179 E to 179 W, two degrees wide, not 358.
    const std::vector<Fix> path{{10.6, 179.0}, {10.4, 179.8}, {10.2, -179.8}, {10.0, -179.0}};
    const auto text = featureCollection({named("Pacific", lineOf(path))});
    const auto data = parseGeoJson(text);
    CHECK(data->bounds.valid && std::fabs(data->bounds.west - 179.0) < 1e-6 && std::fabs(data->bounds.east - 181.0) < 1e-6);
    CHECK(std::fabs(data->origin - 179.0) < 1e-6);
    const double expected = lengthOf(path);
    CHECK(std::fabs(data->meters - expected) < expected * 0.005);
    auto doc = openEnglishText(".geojson", text);
    const auto p = props(doc);
    CHECK(std::fabs(metersOf(detailOrEmpty(p, L"Distance")) - expected) < expected * 0.005);
    CHECK(detailOrEmpty(p, L"Bounding box") == L"10.00\u00b0 N, 179.00\u00b0 E \u2013 10.60\u00b0 N, 179.00\u00b0 W");

    const auto view = previewView(*data, 512);
    CHECK(view.metersPerPixel() < 1000 && view.x(-179.0) > view.x(179.0));
    for (const auto& f : path) must(inside(view, f.lon, f.lat), "a vertex is inside the map");
    const auto shown = page(doc, 512);
    CHECK(paintedAt(shown.bitmap, spotOf(view, 179.0, 10.6), geo::kStartColor));
    CHECK(paintedAt(shown.bitmap, spotOf(view, -179.0, 10.0), geo::kEndColor));
    const auto cardSpots = cardView(*data, 256);
    const auto card = thumb(doc, 256);
    CHECK(paintedAt(card, spotOf(cardSpots, 179.0, 10.6), geo::kStartColor) && paintedAt(card, spotOf(cardSpots, -179.0, 10.0), geo::kEndColor));

    // A polygon over the line of change of date is one shape, filled on both sides of it.
    const auto beltText = featureCollection({named("Belt", polygonOf(box(20.0, 178.5, 21.0, -178.5)))});
    const auto belt = parseGeoJson(beltText);
    CHECK(std::fabs(belt->bounds.west - 178.5) < 1e-6 && std::fabs(belt->bounds.east - 181.5) < 1e-6);
    auto beltDoc = openEnglishText(".geojson", beltText);
    const auto filled = page(beltDoc, 512).bitmap;
    const auto beltView = previewView(*belt, 512);
    for (const double lon : {179.83, 180.0, -179.83})
        must(colorGap(filled, spotOf(beltView, lon, 20.37), tintOf(0), 3) < 10, std::format("filled at {}", lon));
}

EVE_TEST(structured_geojson_a_hundred_thousand_vertex_polygon) {
    constexpr size_t corners = 100'000;
    std::string ring = "[";
    ring.reserve(corners * 32);
    for (size_t i = 0; i <= corners; ++i) {
        const double angle = 2 * std::numbers::pi * static_cast<double>(i % corners) / static_cast<double>(corners);
        if (i) ring += ',';
        ring += std::format("[{:.7f},{:.7f}]", 8.0 + 0.0733 * std::cos(angle), 47.0 + 0.05 * std::sin(angle));
    }
    ring += "]";
    const auto text = featureCollection({named("Disc", geometryOf("Polygon", "[" + ring + "]"))});
    const auto data = parseGeoJson(text);
    CHECK(data->counts.vertices == corners + 1 && data->counts.polygons == 1 && data->vertices.size() == corners + 1 && !data->decimated);
    auto doc = openEnglishText(".geojson", text);
    const auto shown = page(doc, 512);
    validate(shown.bitmap, 512);
    const auto view = previewView(*data, 512);
    CHECK(colorGap(shown.bitmap, spotOf(view, 8.0, 47.0), tintOf(0), 3) < 10);
    // East of the disc, off the graticule (a longitude west of the data would wrap around the globe).
    const auto outside = spotOf(view, 8.12, 47.03);
    CHECK(colorGap(shown.bitmap, outside, geo::mapBackground(lightTheme()), 2) <= 6);
    // Scrolling must not draw the polygon again.
    auto best = std::chrono::steady_clock::duration::max();
    for (int i = 0; i < 5; ++i) {
        const auto start = std::chrono::steady_clock::now();
        (void)page(doc, 512, 0);
        best = std::min(best, std::chrono::steady_clock::now() - start);
    }
    CHECK(best < std::chrono::milliseconds(150));
    validate(thumb(doc, 256), 256);
}

EVE_TEST(structured_geojson_features_are_drawn_in_their_colors) {
    const Collection all;
    const auto data = parseGeoJson(all.text);
    auto doc = openEnglishText(".geojson", all.text);
    const auto shown = page(doc, 512);
    validate(shown.bitmap, 512);
    const auto view = previewView(*data, 512);
    const UINT ground = geo::mapBackground(lightTheme());
    const auto& image = shown.bitmap;
    const auto at = [&](double lon, double lat) { return spotOf(view, lon, lat); };

    // Points keep the colour of their feature, whatever colours the lines.
    must(colorGap(image, at(8.500, 47.4225), geo::featureColor(0), 1) < 8, "the pin");
    must(colorGap(image, at(8.520, 47.405), geo::featureColor(1), 1) < 8, "the second point of the cloud");
    must(colorGap(image, at(8.530, 47.400), geo::featureColor(1), 1) < 8, "the third point of the cloud");
    must(colorGap(image, at(8.590, 47.400), geo::featureColor(6), 1) < 8, "the point of the collection");
    // Every line shows, the one of the collection included.
    must(inkAt(image, at(8.515, 47.4175), ground) > 30, "the trail");
    must(inkAt(image, at(8.545, 47.405), ground) > 30, "the first part of the multi-line");
    must(inkAt(image, at(8.545, 47.4175), ground) > 30, "the second part of the multi-line");
    must(inkAt(image, at(8.5875, 47.4125), ground) > 30, "the line of the collection");
    // The lines are coloured by elevation (the trail is the only one to have any; the others are at the bottom of the scale).
    must(colorGap(image, at(8.515, 47.4175), sx::ramp(19.5 / 48), 2) < 40, "the trail is mid-scale");
    must(colorGap(image, at(8.515, 47.4175), sx::ramp(.5 / 48), 2) > 60, "the trail is not at the bottom of the scale");
    must(colorGap(image, at(8.545, 47.405), sx::ramp(.5 / 48), 2) < 40, "the multi-line has no elevation");
    // Polygons are tinted with the colour of their feature, and a hole shows the ground.
    must(colorGap(image, at(8.505, 47.433), tintOf(4), 3) < 10, "the west band of the lake");
    must(colorGap(image, at(8.525, 47.447), tintOf(4), 3) < 10, "the north band of the lake");
    must(colorGap(image, at(8.515, 47.440), ground, 1) <= 6, "the hole of the lake");
    must(colorGap(image, at(8.515, 47.440), tintOf(4), 0) > 15, "the hole of the lake is not filled");
    must(colorGap(image, at(8.550, 47.438), tintOf(5), 3) < 10, "the island above its hole");
    must(colorGap(image, at(8.550, 47.435), ground, 1) <= 6, "the hole of the island");
    must(colorGap(image, at(8.575, 47.4333), tintOf(5), 3) < 10, "the triangle of the multi-polygon");
    // Four lines: nobody knows which is the start.
    CHECK(countInMap(image, 512, geo::kStartColor, 4) == 0 && countInMap(image, 512, geo::kEndColor, 4) == 0);

    // The thumbnail is the map on the whole square (the corners belong to the scale, the north arrow and the badge).
    const auto card = thumb(doc, 256);
    validate(card, 256);
    const auto cardSpots = cardView(*data, 256);
    CHECK(colorGap(card, spotOf(cardSpots, 8.500, 47.4225), geo::featureColor(0), 1) < 8);
    CHECK(colorGap(card, spotOf(cardSpots, 8.505, 47.433), tintOf(4), 2) < 10);
    CHECK(colorGap(card, spotOf(cardSpots, 8.515, 47.440), ground, 2) <= 6);
}

EVE_TEST(structured_geojson_a_single_line_gets_its_ends_marked) {
    const auto fixes = eastbound();
    const auto& first = fixes.front();
    const auto& last = fixes.back();
    const auto one = featureCollection({named("Only", lineOf(fixes))});
    const auto data = parseGeoJson(one);
    auto doc = openEnglishText(".geojson", one);
    for (const UINT side : {320u, 512u}) {
        const auto shown = page(doc, side);
        const auto view = previewView(*data, side);
        must(paintedAt(shown.bitmap, spotOf(view, first.lon, first.lat), geo::kStartColor), "start of the page");
        must(paintedAt(shown.bitmap, spotOf(view, last.lon, last.lat), geo::kEndColor), "end of the page");
    }
    const auto view = cardView(*data, 256);
    const auto card = thumb(doc, 256);
    CHECK(paintedAt(card, spotOf(view, first.lon, first.lat), geo::kStartColor) && paintedAt(card, spotOf(view, last.lon, last.lat), geo::kEndColor));

    // Two lines, in two features or in one, are two journeys: nothing says which end is the start.
    auto shifted = fixes;
    for (auto& f : shifted) f.lat += 0.0006;
    const std::array<std::string, 3> others{featureCollection({named("A", lineOf(fixes)), named("B", lineOf(shifted))}),
                                            featureCollection({named("M", multiLineOf({fixes, shifted}))}),
                                            featureCollection({named("Area", polygonOf(box(45.0, 6.0, 45.01, 6.02)))})};
    for (const auto& text : others) {
        auto many = openEnglishText(".geojson", text);
        const auto crowd = page(many, 512).bitmap;
        must(countInMap(crowd, 512, geo::kStartColor, 4) == 0 && countInMap(crowd, 512, geo::kEndColor, 4) == 0, text.substr(0, 40));
    }
}

// ---- budgets and limits ------------------------------------------------------------------------------------------
EVE_TEST(structured_geojson_budgets_bound_what_is_kept) {
    // Points: all of them are counted and bound the map, a thousand are kept for drawing.
    std::vector<Fix> cloud;
    for (int i = 0; i < 3000; ++i) cloud.push_back({47.0 + 0.0001 * (i / 60), 8.0 + 0.0001 * (i % 60)});
    const auto cloudData = parseGeoJson(featureCollection({named("Cloud", multiPointOf(cloud))}), geo::Budget{.points = 1000});
    CHECK(cloudData->points.size() == 1000 && cloudData->counts.points == 3000 && cloudData->counts.features == 1);
    CHECK(std::fabs(cloudData->bounds.east - 8.0059) < 1e-9 && std::fabs(cloudData->bounds.north - 47.0049) < 1e-9);

    // Features: the first fifty are listed, the two hundred counted.
    std::vector<std::string> features;
    for (int i = 0; i < 200; ++i) features.push_back(named("F" + std::to_string(i), pointOf({47.0 + 0.001 * i, 8.0})));
    const auto listed = parseGeoJson(featureCollection(features), geo::Budget{.features = 50});
    CHECK(listed->features.size() == 50 && listed->counts.features == 200 && listed->counts.points == 200 && listed->features[49].name == L"F49");

    // Parts: a hundred lines are kept for drawing, the length of the two thousand is exact.
    std::vector<std::string> lines;
    double expected = 0;
    for (int i = 0; i < 2000; ++i) {
        const std::vector<Fix> line{{47.0 + 0.0001 * i, 8.0}, {47.0 + 0.0001 * i, 8.001}};
        expected += lengthOf(line);
        lines.push_back(coordinateList(line));
    }
    const auto multi = parseGeoJson(featureCollection({named("Hatching", geometryOf("MultiLineString", joined(lines)))}), geo::Budget{.parts = 100});
    CHECK(multi->parts.size() == 100 && multi->lineParts == 100 && multi->counts.lines == 2000 && multi->counts.vertices == 4000);
    CHECK(std::fabs(multi->meters - expected) < expected * 1e-6);

    // Vertices: a line of 120,000 is thinned to fit ten thousand, its length and ends are kept.
    std::vector<Fix> walk;
    for (size_t i = 0; i < 120'000; ++i) {
        const auto k = static_cast<double>(i);
        walk.push_back({std::round((47.0 + 0.0004 * std::sin(k / 2000.0) + 0.000001 * k) * 1e7) / 1e7, std::round((8.0 + 0.0000012 * k) * 1e7) / 1e7});
    }
    const auto longText = featureCollection({named("Walk", lineOf(walk))});
    const auto thinned = parseGeoJson(longText, geo::Budget{.lineVertices = 10'000});
    CHECK(thinned->vertices.size() < 10'000 && thinned->vertices.size() > 1000 && thinned->decimated && thinned->counts.vertices == 120'000);
    const double length = lengthOf(walk);
    CHECK(std::fabs(thinned->meters - length) < length * 0.001);
    CHECK(std::fabs(thinned->vertices.front().lon - walk.front().lon) < 1e-9 && std::fabs(thinned->vertices.front().lat - walk.front().lat) < 1e-9);
    CHECK(std::fabs(thinned->vertices.back().lon - walk.back().lon) < 1e-9 && std::fabs(thinned->vertices.back().lat - walk.back().lat) < 1e-9);
    auto doc = openEnglishText(".geojson", longText);
    validate(page(doc, 512).bitmap, 512);
    CHECK(detailOrEmpty(props(doc), L"Points") == L"0" && detailOrEmpty(props(doc), L"Lines") == L"1");
}

EVE_TEST(structured_geojson_invalid_documents_fail_gracefully) {
    const auto failsWith = [](std::string_view text, std::string_view message) {
        auto doc = openEnglishText(".geojson", text);
        for (int kind = 0; kind < 3; ++kind) {
            const auto error = kind == 0   ? doc.handler->read_properties(doc).error_or(ExtError{})
                               : kind == 1 ? doc.handler->render_thumbnail(doc, 96).error_or(ExtError{})
                                           : doc.handler->render_preview(doc, 96).error_or(ExtError{});
            must(error.message == message, text.substr(0, 60));
        }
    };
    failsWith(R"({"type":"FeatureCollection"})", "Not a GeoJSON document");
    failsWith(R"({"type":"FeatureCollection","features":{}})", "Not a GeoJSON document");
    failsWith(R"({"type":"FeatureCollection","features":"none"})", "Not a GeoJSON document");
    failsWith(R"({"type":"FeatureCollection","features":[{"type":"Feature","geometry":{"type":"Point","coordinates":[8.5,)", "Invalid JSON document");   // cut
    failsWith(R"({"type":"FeatureCollection","features":[],})", "Invalid JSON document");                                                           // trailing comma
    failsWith(R"({"type":"FeatureCollection","features":[]} trailing)", "Invalid JSON document");
    failsWith("{\"type\":\"FeatureCollection\",\"features\":" + std::string(10'000, '[') + std::string(10'000, ']') + "}",
              "JSON document is nested too deeply");
}

EVE_TEST(structured_geojson_geometry_collections_nest_to_a_limit) {
    const auto nested = [](int levels) {
        std::string inner = pointOf({47.0, 8.0});
        for (int i = 0; i < levels; ++i) inner = collectionOf({inner});
        return inner;
    };
    for (const int levels : {1, 2, 8, 16}) must(parseGeoJson(nested(levels))->counts.points == 1, std::format("{} levels", levels));
    CHECK(parseGeoJson(nested(17))->counts.points == 0);   // past sixteen levels, what is inside is not read
    // And past the depth that JSON itself may have, the document is refused.
    auto doc = openEnglishText(".geojson", nested(100));
    CHECK(doc.handler->read_properties(doc).error_or(ExtError{}).message == "JSON document is nested too deeply");
}

EVE_TEST(structured_geojson_many_features_are_counted_and_the_list_is_cut) {
    std::vector<std::string> features;
    features.reserve(20'500);
    for (int i = 0; i < 20'500; ++i)
        features.push_back(named("P" + std::to_string(i), pointOf({47.0 + 0.00001 * (i / 150), 8.0 + 0.00001 * (i % 150)})));
    const auto text = featureCollection(features);
    const auto data = parseGeoJson(text);
    CHECK(data->counts.features == 20'500 && data->features.size() == 20'000 && data->counts.points == 20'500);
    auto doc = openEnglishText(".geojson", text);
    CHECK(detailOrEmpty(props(doc), L"Features") == L"20,500");
    const auto frame = geo::frameFor(512);
    const auto end = page(doc, 512, SIZE_MAX);
    CHECK(end.total == 20'001 && end.first == 20'001 - frame.capacity && end.visible == frame.capacity);   // one more row: "... 500 more items"
    validate(end.bitmap, 512);
    const auto top = page(doc, 512);
    CHECK(top.first == 0 && top.total == 20'001 && !identical(top.bitmap, end.bitmap));
}

EVE_TEST(structured_geojson_fuzz) {
    const Collection all;
    fuzz(".geojson", bytes(all.text));
    fuzz(".geojson", bytes(all.text), 48, 21);
    fuzz(".geojson", bytes(R"({"type":"Feature","properties":{"name":"x"},"geometry":{"type":"LineString","coordinates":[[8,47,100],[8.1,47.1,120]]}})"));
    fuzz(".geojson", bytes(R"({"type":"GeometryCollection","geometries":[{"type":"Point","coordinates":[8,47]},{"type":"MultiPoint","coordinates":[[1,2],[3,4]]}]})"));
}
}
