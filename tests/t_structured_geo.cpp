#include "t_structured_geo_support.h"
#include <array>

// What GPX, KML and GeoJSON share: the XML scanner's edge cases, probes, declared sizes, nesting, drawing at every size,
// the language of the labels and robustness.
namespace {
using namespace tests;
using namespace tests::sdoc;
namespace sx = eve::structured;

// One of each kind of KML geometry, with a CDATA name that contains a reference.
constexpr std::string_view kSampleKml =
    R"(<?xml version="1.0" encoding="UTF-8"?><kml xmlns="http://www.opengis.net/kml/2.2" xmlns:gx="http://www.google.com/kml/ext/2.2"><Document><name>Sample</name>)"
    R"(<Folder><name>Spots</name><Placemark><name>A</name><Point><coordinates>6,45,100</coordinates></Point></Placemark>)"
    R"(<Placemark><name><![CDATA[B &amp; C]]></name><LineString><coordinates>6,45 6.1,45.1 6.2,45.05</coordinates></LineString></Placemark>)"
    R"(<Placemark><Polygon><outerBoundaryIs><LinearRing><coordinates>6,45 6.2,45 6.2,45.2 6,45.2 6,45</coordinates></LinearRing></outerBoundaryIs></Polygon></Placemark>)"
    R"(<Placemark><gx:Track><when>2024-06-01T08:00:00Z</when><when>2024-06-01T08:01:00Z</when><gx:coord>6 45 0</gx:coord><gx:coord>6.01 45.01 5</gx:coord></gx:Track></Placemark>)"
    R"(</Folder></Document></kml>)";

constexpr std::string_view kSampleGeoJson =
    R"({"type":"FeatureCollection","features":[{"type":"Feature","properties":{"name":"A"},"geometry":{"type":"Point","coordinates":[6,45]}},)"
    R"({"type":"Feature","properties":{},"geometry":{"type":"LineString","coordinates":[[6,45],[6.1,45.1],[6.2,45.05]]}}]})";

// A timed hike, a waypoint and a route.
std::string sampleGpx() {
    const auto walk = hike(40);
    const auto round = loop(8);
    return gpxFile(gpxTrack("Morning hike", {walk}) + gpxWaypoint("Summit", {45.016, 6.02, 1130}) + gpxRoute("Way home", round), "<name>Sample</name><desc>Tests</desc>");
}

EVE_TEST(structured_geo_cdata_is_literal) {
    const auto data = parseKml(kSampleKml);
    CHECK(data->features.size() == 4 && data->features[1].name == L"B &amp; C");   // CDATA: no reference is resolved
    const auto plain = parseKml(
        "<kml><Placemark><name><![CDATA[Tom &amp; Jerry <b>]]></name><Point><coordinates>6,45</coordinates></Point></Placemark>"
        "<Placemark><name>Tom &amp; Jerry</name><Point><coordinates>6,46</coordinates></Point></Placemark></kml>");
    CHECK(plain->features.size() == 2);
    CHECK(plain->features[0].name == L"Tom &amp; Jerry <b>");
    CHECK(plain->features[1].name == L"Tom & Jerry");   // character data: resolved
}

EVE_TEST(structured_geo_probes) {
    const auto& handler = structuredDoc();
    const auto accepts = [&](std::string_view text, std::string_view ext) { return handler.probe(ext, bytes(text)); };
    // XML: the root element after the byte order mark, the declaration and the comments.
    CHECK(accepts(R"(<gpx version="1.1"/>)", ".gpx"));
    CHECK(accepts("\xEF\xBB\xBF<?xml version=\"1.0\"?>\n<!-- written by hand -->\n<gpx>", ".GPX"));
    CHECK(accepts(utf16(R"(<?xml version="1.0" encoding="UTF-16"?><gpx creator="x"></gpx>)", false), ".gpx"));
    CHECK(accepts(utf16(R"(<kml><Document/></kml>)", true), ".kml"));
    CHECK(accepts(R"(<kml xmlns="http://www.opengis.net/kml/2.2"><Document/></kml>)", ".kml"));
    CHECK(!accepts("<kml/>", ".gpx"));
    CHECK(!accepts("<gpx/>", ".kml"));
    CHECK(!accepts("<gpxx/>", ".gpx"));   // another element that starts alike
    CHECK(!accepts("<html><body><gpx/></body></html>", ".gpx"));
    CHECK(!accepts("<!-- <gpx/> -->", ".gpx"));
    CHECK(!accepts("<?xml version=\"1.0\"", ".kml"));   // a declaration that never ends
    CHECK(!accepts(R"({"type":"FeatureCollection","features":[]})", ".gpx"));
    CHECK(!accepts("<gpx/>", ".xml"));
    CHECK(!accepts("", ".gpx"));
    // GeoJSON: a GeoJSON type, or (when the window cuts the file) a member that gives it away.
    CHECK(accepts(R"({"type":"FeatureCollection","features":[]})", ".geojson"));
    CHECK(accepts(R"({"type":"Point","coordinates":[1,2]})", ".geojson"));
    CHECK(accepts(R"({"crs":{},"type":"Feature","geometry":null})", ".geojson"));
    CHECK(accepts("\xEF\xBB\xBF{\"type\":\"GeometryCollection\",\"geometries\":[]}", ".geojson"));
    CHECK(!accepts(R"({"type":"Topology","objects":{}})", ".geojson"));
    CHECK(!accepts(R"({"type":"Banana"})", ".geojson"));
    CHECK(!accepts(R"([{"type":"Point"}])", ".geojson"));
    CHECK(!accepts(R"({"nbformat":4,"cells":[]})", ".geojson"));
    CHECK(!accepts(R"({"type":"Point"})", ".json"));
    const std::string cut = R"({"features":[{"type":"Feature","properties":{"name":")" + std::string(70000, 'x');
    CHECK(accepts(cut, ".geojson"));
    CHECK(!accepts(R"({"items":[{"name":")" + std::string(70000, 'x'), ".geojson"));
    // Through the registry: a GPX named .kml is not opened.
    CHECK(!HandlerRegistry{}.open(".kml", take(IByteStream::fromMemory(bytes(sampleGpx())))));
    CHECK(HandlerRegistry{}.open(".gpx", take(IByteStream::fromMemory(bytes(sampleGpx())))));
}

EVE_TEST(structured_geo_declared_sizes_stay_bounded) {
    // 1 GB of GeoJSON: refused from its declared length, nothing is read beyond the probe window.
    auto huge = std::make_shared<Declared>(1ull << 30, R"({"type":"FeatureCollection","features":[)");
    auto opened = openStream(".geojson", huge);
    CHECK(opened);
    const auto refused = opened->handler->read_properties(*opened);
    CHECK(!refused);
    CHECK(refused.error().message == "Format size limit exceeded");
    CHECK(huge->requested <= 65536);

    // 1 GB of GPX that is blank after its first track: read up to the bound of the scanner, and said so.
    auto stub = std::make_shared<Declared>(
        1ull << 30, R"(<?xml version="1.0"?><gpx version="1.1"><trk><name>Stub</name><trkseg><trkpt lat="45" lon="6"/><trkpt lat="45.001" lon="6.001"/></trkseg></trk>)");
    stub->chunk = 1 << 20;
    auto doc = take(openStream(".gpx", stub));
    doc.language = take(Language::parse("en"));
    const auto start = std::chrono::steady_clock::now();
    const auto p = props(doc);
    CHECK(detailOrEmpty(p, L"Tracks") == L"1");
    CHECK(detail(p, L"Truncated at"));
    const auto read = stub->requested;
    std::cout << "  gpx stub: " << (read >> 20) << " MiB requested of 1024" << std::endl;
    CHECK(read <= (264ull << 20));
    validate(thumb(doc, 96), 96);   // the parsed model is kept: the file is not read again
    CHECK(stub->requested == read);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(25));
}

EVE_TEST(structured_geo_gpx_nesting_limit) {
    const auto nested = [](size_t depth) {
        std::string open, close;
        for (size_t i = 0; i < depth; ++i) {
            open += "<extensions>";
            close += "</extensions>";
        }
        return gpxFile(gpxTrack("Deep", {hike(4)}) + open + close);
    };
    CHECK(detailOrEmpty(props(openEnglishText(".gpx", nested(200))), L"Tracks") == L"1");
    for (const size_t depth : {300u, 10'000u}) {
        auto doc = openEnglishText(".gpx", nested(depth));
        const auto refused = doc.handler->read_properties(doc);
        CHECK(!refused);
        CHECK(refused.error().message == "XML document is nested too deeply");
        CHECK(!doc.handler->render_thumbnail(doc, 128));
        CHECK(!doc.handler->render_preview(doc, 128));
    }
}

EVE_TEST(structured_geo_every_size_is_drawn) {
    const std::array<std::pair<std::string, std::string>, 3> samples{
        {{".gpx", sampleGpx()}, {".kml", std::string(kSampleKml)}, {".geojson", std::string(kSampleGeoJson)}}};
    for (const auto& [ext, text] : samples) {
        auto doc = openEnglishText(ext, text);
        for (const UINT side : {16u, 32u, 64u, 200u, 512u, 1024u}) {
            validate(thumb(doc, side), side);
            validate(page(doc, side).bitmap, side);
        }
    }
}

EVE_TEST(structured_geo_labels_follow_the_language) {
    const auto text = sampleGpx();
    auto english = openEnglishText(".gpx", text);
    auto french = openFrench(".gpx", bytes(text));
    const auto en = props(english), fr = props(french);
    CHECK(!en.details.empty() && fr.details.size() == en.details.size());
    size_t translated = 0;
    for (size_t i = 0; i < en.details.size() && i < fr.details.size(); ++i) {
        CHECK(fr.details[i].first == french.language.text(en.details[i].first));
        translated += fr.details[i].first != en.details[i].first;
    }
    CHECK(translated >= 3);
    CHECK(detail(fr, L"Traces") && detail(fr, L"Points de passage") && detail(fr, L"Durée") && detail(fr, L"Dénivelé positif"));
    CHECK(!identical(page(english, 512).bitmap, page(french, 512).bitmap));

    // A single waypoint or feature is counted in the singular; zero and one are singular in French.
    const auto single = gpxFile(gpxWaypoint("Only", {45.0, 6.0}));
    CHECK(props(openEnglishText(".gpx", single)).comment == L"1 waypoint");
    CHECK(props(openFrench(".gpx", bytes(single))).comment == L"1 point de passage");
    const auto one = props(openEnglishText(".geojson", R"({"type":"Point","coordinates":[6,45]})")).comment;
    CHECK(one.find(L"1 feature") != std::wstring::npos && one.find(L"1 features") == std::wstring::npos);
}

EVE_TEST(structured_geo_count_nouns_agree_with_the_count) {
    const auto english = take(Language::parse("en"));
    const auto french = take(Language::parse("fr"));
    CHECK(sx::countNoun(0, english, L"cell", L"cells") == L"0 cells");
    CHECK(sx::countNoun(1, english, L"cell", L"cells") == L"1 cell");
    CHECK(sx::countNoun(2, english, L"cell", L"cells") == L"2 cells");
    CHECK(sx::countNoun(12'345, english, L"feature", L"features") == L"12,345 features");
    CHECK(sx::countNoun(1, french, L"request", L"requests") == L"1 requête");
    CHECK(sx::countNoun(0, french, L"request", L"requests") == L"0 requête");
    CHECK(sx::countNoun(2, french, L"request", L"requests") == L"2 requêtes");
    CHECK(sx::countNoun(1, french, L"waypoint", L"waypoints") == L"1 point de passage");
}

EVE_TEST(structured_geo_fuzz) {
    fuzz(".gpx", bytes(sampleGpx()), 96);
    fuzz(".gpx", bytes(gpxFile(gpxWaypoint("A &amp; B", {45.0, 6.0}) + gpxRoute("R", eastbound(6)))), 48, 13);
    fuzz(".gpx", bytes(utf16(sampleGpx(), true)), 48, 29);
    fuzz(".kml", bytes(kSampleKml), 96);
    fuzz(".kml", bytes(utf16(std::string(kSampleKml), false)), 48, 17);
}
}
