#include "t_structured_geo_support.h"
#include <array>
#include <limits>

namespace {
using namespace tests;
using namespace tests::sdoc;
namespace sx = eve::structured;

// ---- fixtures ----------------------------------------------------------------------------------------------------
std::string kmlFile(std::string_view body, std::string_view header = {}) {
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<kml xmlns=\"http://www.opengis.net/kml/2.2\" "
           "xmlns:gx=\"http://www.google.com/kml/ext/2.2\">\n<Document>" +
           std::string(header) + std::string(body) + "</Document>\n</kml>\n";
}
std::string lonLatAlt(const Fix& f) {
    auto out = std::format("{:.7f},{:.7f}", f.lon, f.lat);
    if (f.ele != kAbsent) out += std::format(",{:.1f}", f.ele);
    return out;
}
std::string coordinates(std::span<const Fix> fixes) {
    std::string out = "<coordinates>";
    for (size_t i = 0; i < fixes.size(); ++i) out += (i ? " " : "") + lonLatAlt(fixes[i]);
    return out + "</coordinates>";
}
std::string pointOf(const Fix& f) { return "<Point>" + coordinates(std::span<const Fix>(&f, 1)) + "</Point>"; }
std::string lineOf(std::span<const Fix> fixes) { return "<LineString><tessellate>1</tessellate>" + coordinates(fixes) + "</LineString>"; }
std::string ringOf(std::span<const Fix> fixes) { return "<LinearRing>" + coordinates(fixes) + "</LinearRing>"; }
std::string polygonOf(std::span<const Fix> outer, std::initializer_list<std::vector<Fix>> holes = {}) {
    std::string out = "<Polygon><outerBoundaryIs>" + ringOf(outer) + "</outerBoundaryIs>";
    for (const auto& hole : holes) out += "<innerBoundaryIs>" + ringOf(hole) + "</innerBoundaryIs>";
    return out + "</Polygon>";
}
std::string placemark(std::string_view name, std::string_view geometry) {
    return "<Placemark><name>" + xmlText(name) + "</name>" + std::string(geometry) + "</Placemark>\n";
}
std::string folder(std::string_view name, std::string_view body) {
    return "<Folder><name>" + xmlText(name) + "</name>" + std::string(body) + "</Folder>\n";
}
enum class Order { timesFirst, paired, positionsFirst };
// A gx:Track: Google Earth writes every <when> before the positions; some tools pair them; some write positions first.
std::string trackOf(std::span<const Fix> fixes, Order order = Order::timesFirst) {
    const auto when = [](const Fix& f) { return f.time == kAbsent ? std::string() : "<when>" + isoTime(f.time) + "</when>"; };
    const auto position = [](const Fix& f) {
        return std::format("<gx:coord>{:.7f} {:.7f}{}</gx:coord>", f.lon, f.lat, f.ele == kAbsent ? std::string() : std::format(" {:.1f}", f.ele));
    };
    std::string out = "<gx:Track><altitudeMode>absolute</altitudeMode>";
    if (order == Order::timesFirst) {
        for (const auto& f : fixes) out += when(f);
        for (const auto& f : fixes) out += position(f);
    } else if (order == Order::paired) {
        for (const auto& f : fixes) out += when(f) + position(f);
    } else {
        for (const auto& f : fixes) out += position(f);
        for (const auto& f : fixes) out += when(f);
    }
    return out + "</gx:Track>";
}
// `n` fixes a minute apart, heading north-east.
std::vector<Fix> clocked(size_t n, double start = kMorning) {
    std::vector<Fix> out;
    for (size_t i = 0; i < n; ++i) out.push_back({45.0 + 0.001 * static_cast<double>(i), 6.0 + 0.001 * static_cast<double>(i), kAbsent, start + 60.0 * static_cast<double>(i)});
    return out;
}

// One of each kind of geometry, placed so that nothing overlaps: a point, a line, a lone ring, a polygon with a hole,
// a multi-geometry and a gx:Track; folders nested around the first two.
struct Everything {
    std::vector<Fix> path{{45.010, 6.000, 1000}, {45.020, 6.010, 1100}, {45.030, 6.020, 1050}};
    std::vector<Fix> mixedLine{{45.010, 6.040}, {45.020, 6.050}};
    std::vector<Fix> walk{{45.050, 6.040, 1200}, {45.055, 6.045, 1250}, {45.060, 6.050, 1300}};
    std::string text;
    Everything() {
        text = kmlFile(
            folder("Outer", folder("Inner", placemark("Pin", pointOf({45.000, 6.000})) + folder("Deeper", placemark("Path", lineOf(path))))) +
                placemark("Ring", ringOf(box(45.040, 6.000, 45.050, 6.010))) +
                placemark("Plot", polygonOf(box(45.060, 6.000, 45.090, 6.030), {box(45.070, 6.010, 45.080, 6.020)})) +
                placemark("Mixed", "<MultiGeometry>" + pointOf({45.000, 6.030}) + lineOf(mixedLine) + polygonOf(box(45.030, 6.040, 45.040, 6.050)) + "</MultiGeometry>") +
                placemark("Walk", trackOf(walk)),
            "<name>All shapes</name><description><![CDATA[<b>Every kind</b> of <i>geometry</i>]]></description>");
    }
};

// ---- what is read ------------------------------------------------------------------------------------------------
EVE_TEST(structured_kml_every_geometry_kind) {
    const Everything all;
    const auto data = parseKml(all.text);
    CHECK(data->title == L"All shapes" && data->description == L"Every kind of geometry");
    CHECK(data->counts.features == 6 && data->features.size() == 6);
    CHECK(data->counts.points == 2 && data->counts.lines == 3 && data->counts.polygons == 3 && data->counts.vertices == 28);
    CHECK(data->counts.tracks == 0 && data->counts.waypoints == 0 && data->counts.invalid == 0 && data->lineParts == 3);
    struct Expected {
        const wchar_t* name;
        geo::Shape shape;
        uint32_t vertices;
    };
    // Document order, whatever the nesting of the folders; the ring of a polygon counts its closing vertex.
    const std::array<Expected, 6> expected{{{L"Pin", geo::Shape::point, 1},
                                            {L"Path", geo::Shape::line, 3},
                                            {L"Ring", geo::Shape::polygon, 5},
                                            {L"Plot", geo::Shape::polygon, 10},
                                            {L"Mixed", geo::Shape::mixed, 8},
                                            {L"Walk", geo::Shape::line, 3}}};
    for (size_t i = 0; i < expected.size(); ++i) {
        CHECK(data->features[i].name == expected[i].name);
        CHECK(data->features[i].shape == expected[i].shape);
        CHECK(data->features[i].vertices == expected[i].vertices);
    }
    CHECK(std::fabs(data->features[1].meters - lengthOf(all.path)) < 0.01);   // the length of each feature
    CHECK(data->features[2].meters == 0 && data->features[3].meters == 0);    // a ring has no length

    auto doc = openEnglishText(".kml", all.text);
    const auto p = props(doc);
    CHECK(detailOrEmpty(p, L"Features") == L"6" && detailOrEmpty(p, L"Points") == L"2");
    CHECK(detailOrEmpty(p, L"Lines") == L"3" && detailOrEmpty(p, L"Polygons") == L"3");
    CHECK(!detail(p, L"Tracks") && !detail(p, L"Waypoints") && !detail(p, L"Segments"));   // words of GPX
    const double expectedLength = lengthOf(all.path) + lengthOf(all.mixedLine) + lengthOf(all.walk);
    CHECK(std::fabs(metersOf(detailOrEmpty(p, L"Distance")) - expectedLength) < expectedLength * 0.005);
    CHECK(detailOrEmpty(p, L"Elevation gain") == L"+200 m" && detailOrEmpty(p, L"Elevation loss") == L"-50 m");
    CHECK(detailOrEmpty(p, L"Minimum elevation") == L"1000 m" && detailOrEmpty(p, L"Maximum elevation") == L"1300 m");
    CHECK(!detail(p, L"Duration") && !detail(p, L"Start time") && !detail(p, L"Average speed"));
    CHECK(detailOrEmpty(p, L"Bounding box") == L"45.0000\u00b0 N, 6.0000\u00b0 E \u2013 45.0900\u00b0 N, 6.0500\u00b0 E");
    CHECK(p.vertices == 30);
    CHECK(p.comment.starts_with(L"All shapes | 6 features | ") && p.comment.ends_with(L" km"));
    validate(thumb(doc, 256), 256);
}

EVE_TEST(structured_kml_names_and_descriptions) {
    const std::string tooLong(400, 'L');
    const auto text = kmlFile(
        placemark("Plain", pointOf({45.0, 6.0})) + "<Placemark><name><![CDATA[Café <b>& co</b>]]></name>" + pointOf({45.1, 6.0}) + "</Placemark>" +
            "<Placemark><name>Fish &amp; Chips &#233; &#x1F600;</name>" + pointOf({45.2, 6.0}) + "</Placemark>" +
            "<Placemark><name>a&#x202E;b&#1;c</name>" + pointOf({45.3, 6.0}) + "</Placemark>" +
            "<Placemark><name>  Around  the\n   lake\t</name>" + pointOf({45.4, 6.0}) + "</Placemark>" +
            "<Placemark><name>" + tooLong + "</name>" + pointOf({45.5, 6.0}) + "</Placemark>" + "<Placemark>" + pointOf({45.6, 6.0}) + "</Placemark>",
        "<name>Doc &lt;1&gt;</name><description>&lt;p&gt;Hello&lt;br/&gt;&lt;b&gt;world&lt;/b&gt;&lt;/p&gt;</description>");
    const auto data = parseKml(text);
    CHECK(data->title == L"Doc <1>" && data->description == L"Hello world");
    CHECK(data->features.size() == 7);
    CHECK(data->features[0].name == L"Plain");
    CHECK(data->features[1].name == L"Café <b>& co</b>");   // names are text, not markup
    CHECK(data->features[2].name == L"Fish & Chips é \U0001F600");
    CHECK(data->features[3].name == L"a?b?c");   // bidi override and control character neutralised
    CHECK(data->features[4].name == L"Around the lake");
    CHECK(data->features[5].name.size() == 160 && data->features[5].name.back() == L'\u2026' && data->features[5].name.find_first_not_of(L'L') == 159);
    CHECK(data->features[6].name.empty() && data->features[6].shape == geo::Shape::point);
    // The title of the page is the first name of the document; a folder's name only serves when there is none.
    const auto folderOnly = parseKml("<kml><Folder><name>Routes</name><Folder><name>Inner</name></Folder>" + placemark("P", pointOf({45.0, 6.0})) + "</Folder></kml>");
    CHECK(folderOnly->title == L"Routes");
    const auto bare = parseKml("<kml><Placemark><name>Only</name>" + pointOf({45.0, 6.0}) + "</Placemark></kml>");
    CHECK(bare->title.empty() && bare->features[0].name == L"Only");
    auto doc = openEnglishText(".kml", text);
    CHECK(props(doc).comment.starts_with(L"Doc <1> | 7 features"));
}

EVE_TEST(structured_kml_gx_tracks_pair_positions_with_times) {
    const auto fixes = clocked(6);
    const double length = lengthOf(fixes);
    const auto figures = [](std::string_view body) { return props(openEnglishText(".kml", kmlFile(body))); };
    for (const Order order : {Order::timesFirst, Order::paired}) {
        const auto p = figures(placemark("Walk", trackOf(fixes, order)));
        CHECK(detailOrEmpty(p, L"Duration") == L"5 min 0 s");
        CHECK(detailOrEmpty(p, L"Start time") == L"2024-06-01 08:00:00 UTC");
        CHECK(std::fabs(numberOf(detailOrEmpty(p, L"Average speed")) - length / 300 * 3.6) < 0.11);
        CHECK(detailOrEmpty(p, L"Lines") == L"1" && detailOrEmpty(p, L"Points") == L"0");
    }
    // Positions that come before their times cannot be paired with them: no clock, and no invented one.
    const auto late = figures(placemark("Walk", trackOf(fixes, Order::positionsFirst)));
    CHECK(!detail(late, L"Duration") && !detail(late, L"Start time") && !detail(late, L"Average speed"));
    CHECK(std::fabs(metersOf(detailOrEmpty(late, L"Distance")) - length) < length * 0.005);
    // Two times among six positions are not a clock; half of them would be.
    std::vector<Fix> sparse = fixes;
    for (size_t i = 2; i < sparse.size(); ++i) sparse[i].time = kAbsent;
    CHECK(!detail(figures(placemark("Walk", trackOf(sparse))), L"Duration"));
    sparse = fixes;
    for (size_t i = 3; i < sparse.size(); ++i) sparse[i].time = kAbsent;
    CHECK(detailOrEmpty(figures(placemark("Walk", trackOf(sparse))), L"Duration") == L"2 min 0 s");
    // A time that is not a date is no time.
    auto broken = trackOf(fixes);
    broken.replace(broken.find(isoTime(kMorning + 60)), 20, "yesterday-ish");
    const auto skewed = parseKml(kmlFile(placemark("Walk", broken)));
    CHECK(skewed->timedVertices == 5 && skewed->untimedVertices == 1 && skewed->counts.vertices == 6);
    // Two tracks in a gx:MultiTrack, an hour apart: the pause between them is not travelled.
    const auto first = clocked(3), second = clocked(3, kMorning + 3600);
    const auto multi = figures(placemark("Both", "<gx:MultiTrack><gx:interpolate>0</gx:interpolate>" + trackOf(first) + trackOf(second) + "</gx:MultiTrack>"));
    CHECK(detailOrEmpty(multi, L"Duration") == L"4 min 0 s" && detailOrEmpty(multi, L"Lines") == L"2");
    CHECK(detailOrEmpty(multi, L"Features") == L"1");
}

EVE_TEST(structured_kml_tolerant_coordinates) {
    const auto read = [](std::string_view list) {
        return parseKml(kmlFile("<Placemark><LineString><coordinates>" + std::string(list) + "</coordinates></LineString></Placemark>"));
    };
    const auto fine = read("6,45,100 6.1,45.1,110 6.2,45.2,120");
    CHECK(fine->counts.vertices == 3 && fine->counts.invalid == 0 && fine->minEle == 100 && fine->maxEle == 120);
    // Any white space separates tuples, and it may surround the commas too.
    CHECK(read("\n\t 6,45,100\n\t 6.1,45.1,110\r\n 6.2,45.2,120\n ")->counts.vertices == 3);
    const auto spaced = read("6 , 45 , 100   6.1 , 45.1 , 110");
    CHECK(spaced->counts.vertices == 2 && spaced->counts.invalid == 0 && spaced->maxEle == 110);
    const auto flat = read("6,45 6.1,45.1 6.2,45.2");
    CHECK(flat->counts.vertices == 3 && !flat->hasElevation());
    CHECK(read("6,45,0 6.1,45.1,0")->hasElevation());   // an altitude of zero is an altitude
    const auto none = read("");
    CHECK(none->counts.vertices == 0 && none->counts.lines == 1 && none->lineParts == 0 && !none->bounds.valid);
    // What is not a coordinate is counted, not drawn, and does not spoil its neighbours.
    const auto junk = read("abc,def 6,45 6.1,45.1");
    CHECK(junk->counts.vertices == 2 && junk->counts.invalid == 1);
    const auto range = read("6,95 6,45 200,45 6.1,45.1 NaN,NaN inf,0");
    CHECK(range->counts.vertices == 2 && range->counts.invalid == 4);
    const auto lonely = read("6");
    CHECK(lonely->counts.vertices == 0 && lonely->counts.invalid == 1);
    // A polygon whose ring is empty or broken is still a polygon, with nothing to draw.
    const auto hollow = parseKml(kmlFile("<Placemark><Polygon><outerBoundaryIs><LinearRing><coordinates>x,y</coordinates></LinearRing></outerBoundaryIs></Polygon></Placemark>"));
    CHECK(hollow->counts.polygons == 1 && hollow->counts.vertices == 0 && hollow->parts.empty());
    auto doc = openEnglishText(".kml", kmlFile("<Placemark><LineString><coordinates>abc,def</coordinates></LineString></Placemark>"));
    CHECK(detailOrEmpty(props(doc), L"Invalid points") == L"1");
    validate(thumb(doc, 128), 128);   // nothing to draw: a placeholder, not a failure
    validate(page(doc, 512).bitmap, 512);
}

EVE_TEST(structured_kml_multi_geometries_stay_one_feature) {
    const std::vector<Fix> a{{45.00, 6.00}, {45.01, 6.00}}, b{{45.00, 6.01}, {45.01, 6.01}}, c{{45.00, 6.02}, {45.02, 6.02}};
    const auto text = kmlFile(placemark("Three", "<MultiGeometry>" + lineOf(a) + lineOf(b) + lineOf(c) + "</MultiGeometry>") +
                              placemark("Points", "<MultiGeometry>" + pointOf({45.0, 6.03}) + pointOf({45.0, 6.04}) + "</MultiGeometry>"));
    const auto data = parseKml(text);
    CHECK(data->counts.features == 2 && data->counts.lines == 3 && data->lineParts == 3 && data->counts.points == 2);
    CHECK(data->features[0].shape == geo::Shape::line && data->features[0].vertices == 6);   // same kind: not "mixed"
    CHECK(data->features[1].shape == geo::Shape::point && data->features[1].vertices == 2);
    const double expected = lengthOf(a) + lengthOf(b) + lengthOf(c);
    CHECK(std::fabs(data->features[0].meters - expected) < 0.01 && std::fabs(data->meters - expected) < 0.01);
    auto doc = openEnglishText(".kml", text);
    validate(page(doc, 512).bitmap, 512);
}

EVE_TEST(structured_kml_ignores_what_is_not_a_geometry) {
    const auto text = kmlFile(
        "<Style id=\"s\"><IconStyle><scale>1.1</scale><Icon><href>http://example.com/pin.png</href></Icon></IconStyle>"
        "<LineStyle><color>ff0000ff</color><width>4</width></LineStyle></Style>"
        "<StyleMap id=\"m\"><Pair><key>normal</key><styleUrl>#s</styleUrl></Pair></StyleMap>"
        "<LookAt><longitude>100</longitude><latitude>-30</latitude><range>5000</range></LookAt>"
        "<Camera><longitude>101</longitude><latitude>-31</latitude></Camera>"
        "<GroundOverlay><name>Overlay</name><Icon><href>x.png</href></Icon>"
        "<LatLonBox><north>46</north><south>45</south><east>7</east><west>6</west></LatLonBox>"
        "<gx:LatLonQuad><coordinates>1,2 3,4 5,6 7,8</coordinates></gx:LatLonQuad></GroundOverlay>"
        "<ScreenOverlay><name>Legend</name></ScreenOverlay>"
        "<NetworkLink><name>Link</name><Link><href>http://example.com/live.kml</href></Link></NetworkLink>"
        "<Placemark><name>Real</name><styleUrl>#m</styleUrl><ExtendedData><Data name=\"coordinates\"><value>1,2</value></Data>"
        "<SimpleData name=\"x\">9</SimpleData></ExtendedData>"
        "<Point><extrude>1</extrude><altitudeMode>clampToGround</altitudeMode><coordinates>6.5,45.5,0</coordinates></Point></Placemark>"
        "<Placemark><name>Empty</name><Point/></Placemark>");
    const auto data = parseKml(text);
    CHECK(data->title.empty());   // the names of overlays and links are not the document's
    CHECK(data->counts.features == 2 && data->counts.points == 1 && data->counts.lines == 0 && data->counts.vertices == 0);
    CHECK(data->features[0].name == L"Real" && data->features[1].name == L"Empty" && data->features[1].shape == geo::Shape::none);
    CHECK(data->bounds.valid && data->bounds.west == 6.5 && data->bounds.south == 45.5 && data->bounds.east == 6.5 && data->bounds.north == 45.5);
    auto doc = openEnglishText(".kml", text);
    CHECK(detailOrEmpty(props(doc), L"Bounding box") == L"45.500000\u00b0 N, 6.500000\u00b0 E");   // one point: one corner
}

// ---- the map -----------------------------------------------------------------------------------------------------
EVE_TEST(structured_kml_points_take_the_color_of_their_feature) {
    std::string body;
    for (int i = 0; i < 6; ++i) body += placemark("P" + std::to_string(i), pointOf({45.0 + 0.0025 * i, 6.015}));
    const auto text = kmlFile(body);
    auto doc = openEnglishText(".kml", text);
    const auto data = parseKml(text);
    for (const UINT side : {384u, 512u, 768u}) {
        const auto shown = page(doc, side);
        validate(shown.bitmap, side);
        const auto view = previewView(*data, side);
        for (size_t i = 0; i < 6; ++i) {
            const auto at = spotOf(view, 6.015, 45.0 + 0.0025 * static_cast<double>(i));
            CHECK(colorGap(shown.bitmap, at, geo::featureColor(i), 1) < 8);
            CHECK(colorGap(shown.bitmap, at, geo::featureColor(i + 1), 1) > 30);   // and not its neighbour's
        }
    }
    const auto card = thumb(doc, 256);
    const auto view = cardView(*data, 256);
    for (size_t i = 0; i < 6; ++i) CHECK(colorGap(card, spotOf(view, 6.015, 45.0 + 0.0025 * static_cast<double>(i)), geo::featureColor(i), 1) < 8);
    // No line, so no marker for a start or an end.
    CHECK(countInMap(page(doc, 512).bitmap, 512, geo::kStartColor, 4) == 0 && countInMap(page(doc, 512).bitmap, 512, geo::kEndColor, 4) == 0);
}

EVE_TEST(structured_kml_crowded_points_become_counts) {
    const auto lattice = [](int columns, int rows) {
        std::string body;
        for (int i = 0; i < columns * rows; ++i) body += placemark("n" + std::to_string(i), pointOf({45.0 + 0.0008 * (i / columns), 6.0 + 0.0012 * (i % columns)}));
        return kmlFile(body);
    };
    const auto& pal = sx::paletteFor(lightTheme());
    const UINT ground = geo::mapBackground(lightTheme());
    const UINT bubble = sx::blend(ground, pal.accent, .88);   // a bubble is translucent
    const auto inks = [](const Bitmap& image) {
        size_t n = 0;
        for (size_t i = 0; i < 10; ++i) n += countInMap(image, 512, geo::featureColor(i), 4);
        return n;
    };
    // 150 points are drawn one by one, each in the colour of its feature...
    auto few = openEnglishText(".kml", lattice(15, 10));
    const auto sparse = page(few, 512).bitmap;
    CHECK(inks(sparse) > 400 && countInMap(sparse, 512, bubble, 6) == 0);
    // ...300 are too many to read: they become a grid of bubbles in the accent colour, with their counts.
    auto many = openEnglishText(".kml", lattice(30, 10));
    const auto crowded = page(many, 512).bitmap;
    CHECK(inks(crowded) == 0 && countInMap(crowded, 512, bubble, 6) > 300);
    CHECK(props(many).vertices == 300 && detailOrEmpty(props(many), L"Points") == L"300");
}

EVE_TEST(structured_kml_polygons_are_filled_and_holes_cut_out) {
    const Everything all;
    const auto data = parseKml(all.text);
    auto doc = openEnglishText(".kml", all.text);
    const auto shown = page(doc, 512);
    const auto view = previewView(*data, 512);
    const bool light = lightTheme();
    const UINT ground = geo::mapBackground(light);
    const double alpha = light ? .26 : .3;   // the translucency of a fill
    const auto tinted = [&](size_t feature) { return sx::blend(ground, geo::featureColor(feature), alpha); };
    // A lone ring (feature 2), a polygon (3) and the polygon of a multi-geometry (4): each in the colour of its feature.
    CHECK(colorGap(shown.bitmap, spotOf(view, 6.005, 45.045), tinted(2), 3) < 10);
    CHECK(colorGap(shown.bitmap, spotOf(view, 6.045, 45.035), tinted(4), 3) < 10);
    CHECK(colorGap(shown.bitmap, spotOf(view, 6.005, 45.075), tinted(3), 3) < 10);   // the band around the hole
    CHECK(colorGap(shown.bitmap, spotOf(view, 6.025, 45.075), tinted(3), 3) < 10);
    CHECK(colorGap(shown.bitmap, spotOf(view, 6.015, 45.065), tinted(3), 3) < 10);
    // The hole shows the ground, whose colour is not the fill's.
    CHECK(colorGap(shown.bitmap, spotOf(view, 6.015, 45.075), ground, 3) <= 6);
    CHECK(colorGap(shown.bitmap, spotOf(view, 6.015, 45.075), tinted(3), 0) > 15);
    // A polygon on a thumbnail: the same.
    const auto card = thumb(doc, 384);
    const auto cardSpots = cardView(*data, 384);
    CHECK(colorGap(card, spotOf(cardSpots, 6.015, 45.075), ground, 2) <= 6);
    CHECK(colorGap(card, spotOf(cardSpots, 6.005, 45.075), tinted(3), 2) < 10);
}

EVE_TEST(structured_kml_lines_follow_the_elevation_and_palette) {
    const Everything all;
    const auto data = parseKml(all.text);
    CHECK(data->gradient == geo::Gradient::elevation);
    auto doc = openEnglishText(".kml", all.text);
    const auto shown = page(doc, 512);
    const auto view = previewView(*data, 512);
    // With a few lines the relief colours them: the lower half of the path is bluer than the walk, which is the higher.
    const auto path = spotOf(view, 6.005, 45.015), walk = spotOf(view, 6.0425, 45.0525);
    CHECK(colorGap(shown.bitmap, path, sx::ramp(8.5 / 48), 2) < 40);
    CHECK(colorGap(shown.bitmap, walk, sx::ramp(36.5 / 48), 2) < 40);
    CHECK(colorGap(shown.bitmap, path, sx::ramp(36.5 / 48), 2) > 60 && colorGap(shown.bitmap, walk, sx::ramp(8.5 / 48), 2) > 60);
    // The mixed feature's line has no altitude: it still shows (halo and stroke), and no start or end is marked for three lines.
    const auto mixed = spotOf(view, 6.045, 45.015);
    CHECK(colorGap(shown.bitmap, mixed, geo::mapBackground(lightTheme()), 0) > 30);
    CHECK(countInMap(shown.bitmap, 512, geo::kStartColor, 4) == 0 && countInMap(shown.bitmap, 512, geo::kEndColor, 4) == 0);
    // Without any altitude, each feature takes the colour of its palette instead.
    std::string body;
    for (int i = 0; i < 3; ++i) body += placemark("L" + std::to_string(i), lineOf(std::vector<Fix>{{45.0 + 0.004 * i, 6.00}, {45.0 + 0.004 * i, 6.03}}));
    const auto flatText = kmlFile(body);
    const auto flat = parseKml(flatText);
    CHECK(flat->gradient == geo::Gradient::none);
    auto flatDoc = openEnglishText(".kml", flatText);
    const auto flatShown = page(flatDoc, 512);
    const auto flatView = previewView(*flat, 512);
    for (size_t i = 0; i < 3; ++i) CHECK(colorGap(flatShown.bitmap, spotOf(flatView, 6.015, 45.0 + 0.004 * static_cast<double>(i)), geo::featureColor(i), 1) < 25);
}

EVE_TEST(structured_kml_a_single_line_gets_its_ends_marked) {
    const auto fixes = eastbound();
    const auto& first = fixes.front();
    const auto& last = fixes.back();
    const auto one = kmlFile(placemark("Only", lineOf(fixes)));
    const auto data = parseKml(one);
    auto doc = openEnglishText(".kml", one);
    for (const UINT side : {320u, 512u}) {
        const auto shown = page(doc, side);
        const auto view = previewView(*data, side);
        CHECK(paintedAt(shown.bitmap, spotOf(view, first.lon, first.lat), geo::kStartColor));
        CHECK(paintedAt(shown.bitmap, spotOf(view, last.lon, last.lat), geo::kEndColor));
    }
    const auto view = cardView(*data, 256);
    const auto card = thumb(doc, 256);
    CHECK(paintedAt(card, spotOf(view, first.lon, first.lat), geo::kStartColor) && paintedAt(card, spotOf(view, last.lon, last.lat), geo::kEndColor));
    // Two lines are two journeys, not one: nothing says which end is the start.
    auto shifted = fixes;
    for (auto& f : shifted) f.lat += 0.0006;
    auto two = openEnglishText(".kml", kmlFile(placemark("A", lineOf(fixes)) + placemark("B", lineOf(shifted))));
    const auto crowd = page(two, 512).bitmap;
    CHECK(countInMap(crowd, 512, geo::kStartColor, 4) == 0 && countInMap(crowd, 512, geo::kEndColor, 4) == 0);
    // Polygons and points alone have no ends either.
    auto area = openEnglishText(".kml", kmlFile(placemark("Area", polygonOf(box(45.0, 6.0, 45.01, 6.02)))));
    CHECK(countInMap(page(area, 512).bitmap, 512, geo::kStartColor, 4) == 0);
}

// ---- the list and the limits -------------------------------------------------------------------------------------
EVE_TEST(structured_kml_feature_list_scrolls) {
    std::string body;
    for (int i = 0; i < 60; ++i) body += placemark("Spot " + std::to_string(i), pointOf({45.0 + 0.0005 * i, 6.015}));
    auto doc = openEnglishText(".kml", kmlFile(body));
    const auto frame = geo::frameFor(512);
    CHECK(frame.capacity >= 5 && frame.capacity < 30);
    const auto top = page(doc, 512);
    CHECK(top.first == 0 && top.visible == frame.capacity && top.total == 60);
    const auto middle = page(doc, 512, 20);
    CHECK(middle.first == 20 && middle.visible == frame.capacity && middle.total == 60);
    const auto end = page(doc, 512, 1'000'000);
    CHECK(end.first == 60 - frame.capacity && end.visible == frame.capacity && end.total == 60);
    CHECK(identical(end.bitmap, page(doc, 512, 60 - frame.capacity).bitmap));
    CHECK(!identical(top.bitmap, middle.bitmap) && !identical(middle.bitmap, end.bitmap));
    // Only the list moves: the header, the map and the figures keep their pixels.
    const auto rowsTop = static_cast<UINT>(frame.rowsTop);
    CHECK(sameRows(top.bitmap, middle.bitmap, 0, rowsTop) && sameRows(top.bitmap, end.bitmap, 0, rowsTop));
    CHECK(!sameRows(top.bitmap, middle.bitmap, rowsTop, 512));
    CHECK(identical(top.bitmap, take(doc.handler->render_preview(doc, 512))));
    // A few features fit the page: nothing to scroll.
    auto short_ = openEnglishText(".kml", kmlFile(placemark("A", pointOf({45.0, 6.0})) + placemark("B", pointOf({45.1, 6.1}))));
    const auto whole = page(short_, 512, 5);
    CHECK(whole.total == 0 && whole.first == 0 && whole.visible == 2);
    // A tiny frame is the map alone.
    const auto tiny = page(doc, 128);
    CHECK(tiny.total == 0 && tiny.bitmap.width == 128);
}

EVE_TEST(structured_kml_many_placemarks_are_counted_and_the_list_is_cut) {
    std::string body;
    body.reserve(3'000'000);
    for (int i = 0; i < 25'000; ++i) body += placemark("Spot " + std::to_string(i), pointOf({45.0 + 0.0005 * (i / 150), 6.0 + 0.0005 * (i % 150)}));
    const auto text = kmlFile(body);
    const auto data = parseKml(text);
    CHECK(data->counts.features == 25'000 && data->features.size() == 20'000 && data->counts.points == 25'000 && data->points.size() == 25'000);
    auto english = openEnglishText(".kml", text);
    auto french = openFrench(".kml", bytes(text));
    const auto p = props(english);
    CHECK(detailOrEmpty(p, L"Features") == L"25,000" && detailOrEmpty(p, L"Points") == L"25,000");
    const auto end = page(english, 512, std::numeric_limits<size_t>::max());
    const auto frame = geo::frameFor(512);
    CHECK(end.total == 20'001 && end.visible == frame.capacity && end.first == 20'001 - frame.capacity);
    validate(end.bitmap, 512);
    // The last row says how many features are not listed, in the language of the reader.
    const auto last = page(french, 512, std::numeric_limits<size_t>::max());
    const auto rowTop = static_cast<UINT>(frame.rowsTop + static_cast<float>(frame.capacity - 1) * frame.step);
    CHECK(!sameRows(end.bitmap, last.bitmap, rowTop, rowTop + static_cast<UINT>(frame.step)));
    validate(thumb(english, 256), 256);
}

EVE_TEST(structured_kml_nesting_limits) {
    const auto nested = [](size_t depth) {
        std::string open, close;
        for (size_t i = 0; i < depth; ++i) {
            open += "<Folder><name>f" + std::to_string(i) + "</name>";
            close += "</Folder>";
        }
        return kmlFile(open + placemark("Deep", pointOf({45.0, 6.0})) + close);
    };
    const auto data = parseKml(nested(200));
    CHECK(data->title == L"f0" && data->features.size() == 1 && data->features[0].name == L"Deep");
    for (const size_t depth : {300u, 10'000u}) {
        auto doc = openEnglishText(".kml", nested(depth));
        const auto refused = doc.handler->read_properties(doc);
        CHECK(!refused);
        CHECK(refused.error().message == "XML document is nested too deeply");
        CHECK(!doc.handler->render_thumbnail(doc, 128));
        CHECK(!doc.handler->render_preview(doc, 128));
    }
    auto french = openFrench(".kml", bytes(nested(10'000)));
    CHECK(french.language.text(L"XML document is nested too deeply") != L"XML document is nested too deeply");
}

EVE_TEST(structured_kml_encodings) {
    const std::string utf8 = R"(<?xml version="1.0" encoding="UTF-8"?><kml><Placemark><name>Café €</name><Point><coordinates>6,45</coordinates></Point></Placemark></kml>)";
    const auto firstName = [](const std::string& fileBytes) { return parseKml(fileBytes)->features.at(0).name; };
    const std::wstring expected = L"Café €";
    CHECK(firstName(utf8) == expected);
    CHECK(firstName("\xEF\xBB\xBF" + utf8) == expected);
    CHECK(firstName(utf16(utf8, false)) == expected);         // UTF-16 little endian with its byte order mark
    CHECK(firstName(utf16(utf8, true)) == expected);          // big endian
    CHECK(firstName(utf16(utf8, false, false)) == expected);  // and without the mark: the "<" shows which
    CHECK(firstName(utf16(utf8, true, false)) == expected);
    auto legacy = utf8;
    legacy.replace(legacy.find("UTF-8"), 5, "windows-1252");
    CHECK(firstName(windows1252(legacy)) == expected);
    legacy.replace(legacy.find("windows-1252"), 12, "ISO-8859-1");
    CHECK(firstName(windows1252(legacy)).starts_with(L"Café "));
    // The same file as a document, through the handler.
    auto doc = openEnglish(".kml", bytes(utf16(utf8, false)));
    CHECK(props(doc).vertices == 1);
}
}
