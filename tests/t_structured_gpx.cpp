#include "struct_model.h"
#include "t_structured_geo_support.h"

namespace {
using namespace tests;
using namespace tests::sdoc;
namespace sx = eve::structured;

// ---- figures -----------------------------------------------------------------------------------------------------
EVE_TEST(structured_gpx_track_figures) {
    const auto fixes = hike();
    auto doc = openEnglishText(".gpx", gpxFile(gpxTrack("Col du Test", {fixes}), "<name>Morning hike</name>"));
    const auto p = props(doc);
    CHECK(detailOrEmpty(p, L"Tracks") == L"1");
    CHECK(detailOrEmpty(p, L"Segments") == L"1");
    CHECK(detailOrEmpty(p, L"Waypoints") == L"0");
    CHECK(detailOrEmpty(p, L"Points") == L"120");
    CHECK(!detail(p, L"Routes"));
    CHECK(p.vertices == 120);

    const double expected = lengthOf(fixes);
    CHECK(expected > 6500 && expected < 7600);   // the fixture itself
    const double got = metersOf(detailOrEmpty(p, L"Distance"));
    CHECK(std::fabs(got - expected) < expected * 0.005);
    CHECK(detailOrEmpty(p, L"Elevation gain") == L"+297 m");
    CHECK(detailOrEmpty(p, L"Elevation loss") == L"-80 m");
    CHECK(detailOrEmpty(p, L"Minimum elevation") == L"1000 m");
    CHECK(detailOrEmpty(p, L"Maximum elevation") == L"1217 m");
    CHECK(detailOrEmpty(p, L"Duration") == L"19 min 50 s");
    CHECK(std::fabs(numberOf(detailOrEmpty(p, L"Average speed")) - expected / 1190 * 3.6) < 0.11);
    CHECK(detailOrEmpty(p, L"Average speed").ends_with(L" km/h"));
    CHECK(detailOrEmpty(p, L"Start time") == L"2024-06-01 08:00:00 UTC");
    CHECK(detailOrEmpty(p, L"Creator") == L"Tests 1.0");
    const auto box = detailOrEmpty(p, L"Bounding box");
    CHECK(box.find(L"45.0000\u00b0 N, 6.0000\u00b0 E") != box.npos);
    CHECK(box.find(L"45.0476\u00b0 N, 6.0595\u00b0 E") != box.npos);
    // The Comment column: title, then distance, time and climb.
    CHECK(p.comment.starts_with(L"Morning hike | "));
    CHECK(p.comment.find(L" km | 19 min 50 s | +297 m") != p.comment.npos);
    validate(thumb(doc, 128), 128);
}

EVE_TEST(structured_gpx_without_time_or_elevation) {
    const auto figures = [](bool timed, bool elevated) {
        return props(openEnglishText(".gpx", gpxFile(gpxTrack("T", {hike(60, timed, elevated)}))));
    };
    const auto both = figures(true, true), untimed = figures(false, true), flat = figures(true, false), bare = figures(false, false);
    CHECK(detail(both, L"Duration") && detail(both, L"Average speed") && detail(both, L"Minimum elevation") && detail(both, L"Elevation gain"));
    for (const auto* p : {&untimed, &bare})
        CHECK(!detail(*p, L"Duration") && !detail(*p, L"Average speed") && !detail(*p, L"Start time"));
    for (const auto* p : {&flat, &bare})
        CHECK(!detail(*p, L"Elevation gain") && !detail(*p, L"Elevation loss") && !detail(*p, L"Minimum elevation") && !detail(*p, L"Maximum elevation"));
    CHECK(detail(untimed, L"Maximum elevation") && detail(flat, L"Duration") && detail(flat, L"Start time"));
    // The distance is the same whatever else the file says, and nothing else is invented.
    for (const auto* p : {&both, &untimed, &flat, &bare}) {
        CHECK(detailOrEmpty(*p, L"Distance") == detailOrEmpty(both, L"Distance"));
        CHECK(detailOrEmpty(*p, L"Points") == L"60");
    }
    CHECK(bare.comment.find(L" | ") == bare.comment.npos && bare.comment.ends_with(L" km"));   // the distance, nothing else
    for (const auto& [timed, elevated] : {std::pair{true, true}, {false, true}, {true, false}, {false, false}}) {
        auto doc = openEnglishText(".gpx", gpxFile(gpxTrack("T", {hike(60, timed, elevated)})));
        validate(thumb(doc, 200), 200);
        validate(page(doc, 400).bitmap, 400);
    }
    // A track without a clock or a relief is drawn in the colour of its feature, not in a gradient.
    const auto plain = thumb(openEnglishText(".gpx", gpxFile(gpxTrack("T", {hike(60, false, false)}))), 512);
    const auto graded = thumb(openEnglishText(".gpx", gpxFile(gpxTrack("T", {hike(60, true, true)}))), 512);
    CHECK(countColor(plain, geo::featureColor(0), 8) > 80);
    CHECK(countColor(graded, geo::featureColor(0), 8) < 10);
}

EVE_TEST(structured_gpx_moving_time_adds_up_the_segments) {
    const auto at = [](size_t n, double start, double lat0, double lon0) {
        auto fixes = hike(n, true, false, lat0, lon0);
        for (auto& f : fixes) f.time += start - kMorning;
        return fixes;
    };
    const auto first = at(10, kMorning, 45.00, 6.00), second = at(5, kMorning + 300, 45.05, 6.05), other = at(20, kMorning + 3600, 45.10, 6.10);
    auto doc = openEnglishText(".gpx", gpxFile(gpxTrack("A", {first, second}) + gpxTrack("B", {other})));
    const auto p = props(doc);
    CHECK(detailOrEmpty(p, L"Tracks") == L"2");
    CHECK(detailOrEmpty(p, L"Segments") == L"3");
    CHECK(detailOrEmpty(p, L"Points") == L"35");
    // 90 s + 40 s + 190 s: the pauses between the segments are not travelled.
    CHECK(detailOrEmpty(p, L"Duration") == L"5 min 20 s");
    CHECK(detailOrEmpty(p, L"Start time") == L"2024-06-01 08:00:00 UTC");
    // Nor are the legs that join them: the distance is that of the segments themselves.
    const double own = lengthOf(first) + lengthOf(second) + lengthOf(other);
    const double joined = own + greatCircle(first.back().lon, first.back().lat, second.front().lon, second.front().lat) +
                          greatCircle(second.back().lon, second.back().lat, other.front().lon, other.front().lat);
    const double got = metersOf(detailOrEmpty(p, L"Distance"));
    CHECK(std::fabs(got - own) < own * 0.005);
    CHECK(joined > own * 1.5);
    CHECK(std::fabs(numberOf(detailOrEmpty(p, L"Average speed")) - own / 320 * 3.6) < 0.11);
}

EVE_TEST(structured_gpx_only_track_points_carry_a_clock) {
    // Routes and waypoints are stamped with the day they were planned: that is not a time of travel.
    auto stamped = hike(30, true, true);
    const auto planned = openEnglishText(".gpx", gpxFile(gpxRoute("Plan", stamped) + gpxWaypoint("Hut", {.lat = 45.1, .lon = 6.1, .ele = 2100, .time = kMorning})));
    auto p = props(planned);
    CHECK(detail(p, L"Distance") && detail(p, L"Elevation gain") && detail(p, L"Routes") == std::optional<std::wstring>(L"1"));
    CHECK(!detail(p, L"Duration") && !detail(p, L"Start time") && !detail(p, L"Average speed"));

    // A clock before 1970 is a placeholder (GPSBabel writes 1901 for "unknown"); 1970 itself spans no time.
    auto placeholder = hike(30, false, false);
    for (size_t i = 0; i < placeholder.size(); ++i) placeholder[i].time = -2'147'483'648.0 + static_cast<double>(i);
    p = props(openEnglishText(".gpx", gpxFile(gpxTrack("old", {placeholder}))));
    CHECK(!detail(p, L"Duration") && !detail(p, L"Start time"));
    auto epoch = hike(30, false, false);
    for (auto& f : epoch) f.time = 0;
    p = props(openEnglishText(".gpx", gpxFile(gpxTrack("zero", {epoch}))));
    CHECK(!detail(p, L"Duration") && !detail(p, L"Start time"));

    // Times are trusted when at least half of the points carry one.
    const auto partial = [](size_t timed) {
        auto fixes = hike(100, false, false);
        for (size_t i = 0; i < timed; ++i) fixes[i].time = kMorning + 10 * static_cast<double>(i);
        return props(openEnglishText(".gpx", gpxFile(gpxTrack("p", {fixes}))));
    };
    CHECK(!detail(partial(10), L"Duration"));
    CHECK(detail(partial(60), L"Duration"));

    // A clock that would make the walker faster than an aeroplane keeps its duration but loses its speed.
    std::vector<Fix> jumps;
    for (size_t i = 0; i < 20; ++i) jumps.push_back({0.5 * static_cast<double>(i), 10.0, kAbsent, kMorning + static_cast<double>(i)});
    p = props(openEnglishText(".gpx", gpxFile(gpxTrack("jet", {jumps}))));
    CHECK(detailOrEmpty(p, L"Duration") == L"19 s");
    CHECK(!detail(p, L"Average speed"));
}

EVE_TEST(structured_gpx_time_zones_and_fractions) {
    const std::string body = R"(<trk><trkseg>
<trkpt lat="45.0" lon="6.0"><time>2024-06-01T10:00:00.250+02:00</time></trkpt>
<trkpt lat="45.001" lon="6.001"><time>2024-06-01T08:05:00Z</time></trkpt>
<trkpt lat="45.002" lon="6.002"><time>2024-06-01T08:10:00.750Z</time></trkpt>
</trkseg></trk>)";
    const auto p = props(openEnglishText(".gpx", gpxFile(body)));
    CHECK(detailOrEmpty(p, L"Start time") == L"2024-06-01 08:00:00 UTC");
    CHECK(detailOrEmpty(p, L"Duration") == L"10 min 1 s");   // 600.5 s
    // Unreadable times count as missing.
    const auto junk = props(openEnglishText(".gpx", gpxFile(R"(<trk><trkseg><trkpt lat="1" lon="1"><time>yesterday</time></trkpt><trkpt lat="1.001" lon="1"><time></time></trkpt></trkseg></trk>)")));
    CHECK(!detail(junk, L"Duration") && detail(junk, L"Distance"));
}

// ---- other kinds of content ---------------------------------------------------------------------------------------
EVE_TEST(structured_gpx_waypoints_only) {
    const auto text = gpxFile(gpxWaypoint("Summit", {.lat = 45.10, .lon = 6.10, .ele = 2100}) + gpxWaypoint("Hut", {.lat = 45.12, .lon = 6.05}) +
                              gpxWaypoint("Lake", {.lat = 45.08, .lon = 6.15}));
    auto doc = openEnglishText(".gpx", text);
    const auto p = props(doc);
    CHECK(detailOrEmpty(p, L"Tracks") == L"0");
    CHECK(detailOrEmpty(p, L"Waypoints") == L"3");
    CHECK(detailOrEmpty(p, L"Points") == L"0");
    CHECK(!detail(p, L"Distance") && !detail(p, L"Duration"));
    CHECK(p.comment == L"3 waypoints");
    CHECK(p.vertices == 3);
    const auto data = parseGpx(text);
    CHECK(data->features.size() == 3 && data->parts.empty() && data->points.size() == 3);
    CHECK(data->features[0].name == L"Summit" && data->features[1].name == L"Hut" && data->features[2].name == L"Lake");
    for (const auto& feature : data->features) CHECK(feature.shape == geo::Shape::waypoint);
    CHECK(data->bounds.valid && std::fabs(data->bounds.south - 45.08) < 1e-9 && std::fabs(data->bounds.north - 45.12) < 1e-9 &&
          std::fabs(data->bounds.west - 6.05) < 1e-9 && std::fabs(data->bounds.east - 6.15) < 1e-9);

    const auto card = thumb(doc, 256);
    validate(card, 256);
    CHECK(countColor(card, geo::kWaypointColor, 4) > 20);
    CHECK(countColor(card, geo::kStartColor) == 0 && countColor(card, geo::kEndColor) == 0);   // no route, no ends
    const auto shown = page(doc, 512);
    CHECK(shown.total == 0 && shown.visible == 3);
    const auto view = previewView(*data, 512);
    for (const auto& point : data->points) CHECK(paintedAt(shown.bitmap, spotOf(view, point.lon, point.lat), geo::kWaypointColor));
}

EVE_TEST(structured_gpx_single_point_and_identical_points) {
    const auto one = gpxFile(gpxTrack("Lone", {std::vector<Fix>{{.lat = 45.5, .lon = 6.5}}}));
    auto doc = openEnglishText(".gpx", one);
    const auto p = props(doc);
    CHECK(detailOrEmpty(p, L"Points") == L"1");
    CHECK(!detail(p, L"Distance"));
    CHECK(detailOrEmpty(p, L"Bounding box").find(L" \u2013 ") == std::wstring::npos);   // one corner
    const auto data = parseGpx(one);
    const auto view = cardView(*data, 256);
    CHECK(view.metersPerPixel() > 0.05 && view.metersPerPixel() < 3);   // a lone point still gets a useful scale
    const auto card = thumb(doc, 256);
    validate(card, 256);
    CHECK(paintedAt(card, spotOf(view, 6.5, 45.5), geo::kStartColor));
    CHECK(countColor(card, geo::kEndColor) > 4);   // the start is drawn inside the end marker

    std::vector<Fix> same;
    for (size_t i = 0; i < 5; ++i) same.push_back({.lat = 10, .lon = 10, .time = kMorning + 10 * static_cast<double>(i)});
    doc = openEnglishText(".gpx", gpxFile(gpxTrack("Still", {same})));
    const auto still = props(doc);
    CHECK(!detail(still, L"Distance") && !detail(still, L"Average speed"));
    CHECK(detailOrEmpty(still, L"Duration") == L"40 s");
    validate(thumb(doc, 128), 128);
    validate(page(doc, 384).bitmap, 384);
    const auto sameData = parseGpx(gpxFile(gpxTrack("Still", {same})));
    CHECK(sameData->meters == 0);
    const auto sameView = previewView(*sameData, 384);
    CHECK(std::isfinite(sameView.scale) && sameView.scale > 0);
}

EVE_TEST(structured_gpx_metadata_and_names) {
    const auto text = gpxFile(gpxTrack("Lap 1", {hike(30)}) + gpxTrack("Lap 2", {hike(30, true, true, 45.01, 6.01)}) +
                                  gpxWaypoint("Caf\xC3\xA9 <Ros\xC3\xA9> & co", {.lat = 45.02, .lon = 6.02}) +
                                  gpxRoute("Plan", hike(10, false, false, 45.03, 6.03)),
                              "<name>Morning run</name><desc>Around  the\n lake</desc><author><name>Ann</name></author>");
    const auto data = parseGpx(text);
    CHECK(data->title == L"Morning run");
    CHECK(data->description == L"Around the lake");   // white space folded
    CHECK(data->author == L"Ann" && data->creator == L"Tests 1.0");
    CHECK(data->features.size() == 4);
    CHECK(data->features[0].name == L"Lap 1" && data->features[0].shape == geo::Shape::track);
    CHECK(data->features[1].name == L"Lap 2");
    CHECK(data->features[2].name == L"Caf\u00e9 <Ros\u00e9> & co" && data->features[2].shape == geo::Shape::waypoint);
    CHECK(data->features[3].name == L"Plan" && data->features[3].shape == geo::Shape::route);
    CHECK(data->features[0].vertices == 30 && data->features[0].meters > 1000);
    const auto p = props(openEnglishText(".gpx", text));
    CHECK(detailOrEmpty(p, L"Author") == L"Ann");
    CHECK(detailOrEmpty(p, L"Routes") == L"1" && detailOrEmpty(p, L"Tracks") == L"2" && detailOrEmpty(p, L"Waypoints") == L"1");
    CHECK(p.comment.starts_with(L"Morning run | "));
    // GPX 1.0 wrote the author as plain text.
    const auto old = parseGpx(R"(<gpx version="1.0" creator="Old"><name>Old name</name><author>Bob</author><trk><trkseg><trkpt lat="1" lon="1"/><trkpt lat="1" lon="2"/></trkseg></trk></gpx>)");
    CHECK(old->title == L"Old name" && old->author == L"Bob" && old->counts.vertices == 2);
    // A name that is not text is neutralised, not drawn.
    const auto hostile = parseGpx(gpxFile(gpxTrack("a\xE2\x80\xAE" "b\x01" "c", {hike(5)})));
    CHECK(hostile->features[0].name == L"a?b?c");
}

// ---- the map ----------------------------------------------------------------------------------------------------
EVE_TEST(structured_gpx_markers_sit_on_the_route_ends) {
    const auto fixes = eastbound();
    const auto text = gpxFile(gpxTrack("East", {fixes}));
    auto doc = openEnglishText(".gpx", text);
    const auto data = parseGpx(text);
    const Fix &first = fixes.front(), &last = fixes.back();

    for (const UINT side : {192u, 256u, 384u}) {
        const auto card = thumb(doc, side);
        validate(card, side);
        const auto view = cardView(*data, side);
        CHECK(paintedAt(card, spotOf(view, first.lon, first.lat), geo::kStartColor));
        CHECK(paintedAt(card, spotOf(view, last.lon, last.lat), geo::kEndColor));
        CHECK(view.x(first.lon) < view.x(last.lon));   // east is on the right
        // The route is fitted to the square with its padding on every side.
        const float pad = std::max(geo::paddingFor(view.rect), static_cast<float>(side) * .12f);
        for (const auto& f : fixes) {
            CHECK(view.x(f.lon) >= view.rect.l + pad - 1.5f && view.x(f.lon) <= view.rect.r - pad + 1.5f);
            CHECK(view.y(f.lat) >= view.rect.t + pad - 1.5f && view.y(f.lat) <= view.rect.b - pad + 1.5f);
        }
    }
    for (const UINT side : {320u, 512u, 768u}) {
        const auto shown = page(doc, side);
        validate(shown.bitmap, side);
        const auto view = previewView(*data, side);
        CHECK(paintedAt(shown.bitmap, spotOf(view, first.lon, first.lat), geo::kStartColor));
        CHECK(paintedAt(shown.bitmap, spotOf(view, last.lon, last.lat), geo::kEndColor));
        CHECK(shown.total == 0 && shown.visible == 1);
        for (const auto& f : fixes) CHECK(inside(view, f.lon, f.lat));
    }
    // The same track without its ends marked... is the same track: markers belong to routes, not to waypoints.
    const auto marked = thumb(doc, 256);
    CHECK(countColor(marked, geo::kStartColor) > 20 && countColor(marked, geo::kEndColor) > 20);
}

EVE_TEST(structured_gpx_loop_shows_the_start_inside_the_end) {
    const auto fixes = loop();
    const auto text = gpxFile(gpxTrack("Loop", {fixes}));
    auto doc = openEnglishText(".gpx", text);
    const auto data = parseGpx(text);
    const auto shown = page(doc, 512);
    const auto view = previewView(*data, 512);
    const auto where = spotOf(view, fixes.front().lon, fixes.front().lat);
    CHECK(paintedAt(shown.bitmap, where, geo::kStartColor));   // the start is a dot...
    CHECK(countColorIn(shown.bitmap, geo::kEndColor, UINT(where.x - 12), UINT(where.y - 12), UINT(where.x + 12), UINT(where.y + 12)) > 15);   // ...in the red end marker
    // A loop of two kilometres across: the scale is in tens of metres per pixel at most.
    CHECK(view.metersPerPixel() > 1 && view.metersPerPixel() < 20);
}

EVE_TEST(structured_gpx_gradient_follows_the_clock) {
    const auto fixes = eastbound();
    const auto text = gpxFile(gpxTrack("East", {fixes}));
    const auto data = parseGpx(text);
    CHECK(data->gradient == geo::Gradient::time);
    auto doc = openEnglishText(".gpx", text);
    const auto shown = page(doc, 512);
    const auto view = previewView(*data, 512);
    // A tenth and nine tenths of the way: the blue end of the ramp, then its orange end.
    const Fix &early = fixes[6], &late = fixes[53];
    const auto a = spotOf(view, early.lon, early.lat), b = spotOf(view, late.lon, late.lat);
    const UINT blue = sx::ramp(6.0 / 59), orange = sx::ramp(53.0 / 59);
    CHECK(((blue >> 16) & 255) + 80 < ((orange >> 16) & 255) && (blue & 255) > (orange & 255) + 80);   // the ramp itself: red rises, blue falls
    CHECK(colorGap(shown.bitmap, a, blue) < 40 && colorGap(shown.bitmap, b, orange) < 40);
    CHECK(colorGap(shown.bitmap, a, orange) > 60 && colorGap(shown.bitmap, b, blue) > 60);   // and they are not swapped
    CHECK(shown.visible == 1);
}

EVE_TEST(structured_gpx_gradient_follows_the_elevation_without_a_clock) {
    const auto fixes = hike(120, false, true);
    const auto text = gpxFile(gpxTrack("Up and down", {fixes}));
    const auto data = parseGpx(text);
    CHECK(data->gradient == geo::Gradient::elevation);
    auto doc = openEnglishText(".gpx", text);
    const auto shown = page(doc, 512);
    const auto view = previewView(*data, 512);
    const auto low = spotOf(view, fixes[8].lon, fixes[8].lat), high = spotOf(view, fixes[112].lon, fixes[112].lat);
    const UINT valley = sx::ramp((1024.0 - 1000) / 217), ridge = sx::ramp((1196.0 - 1000) / 217);
    CHECK(colorGap(shown.bitmap, low, valley) < 40 && colorGap(shown.bitmap, high, ridge) < 40);
    CHECK(colorGap(shown.bitmap, low, ridge) > 60 && colorGap(shown.bitmap, high, valley) > 60);
    // Flat ground has no relief to colour.
    const auto flat = parseGpx(gpxFile(gpxTrack("Flat", {std::vector<Fix>{{.lat = 45, .lon = 6, .ele = 100}, {.lat = 45.01, .lon = 6.01, .ele = 100}}})));
    CHECK(flat->gradient == geo::Gradient::none);
}

EVE_TEST(structured_gpx_crosses_the_antimeridian) {
    std::vector<Fix> fixes;
    for (size_t i = 0; i < 40; ++i) {
        double lon = 179.9 + 0.005 * static_cast<double>(i);
        if (lon > 180) lon -= 360;
        fixes.push_back({10.0 + 0.0003 * static_cast<double>(i), lon});
    }
    const auto text = gpxFile(gpxTrack("Date line", {fixes}));
    const auto data = parseGpx(text);
    // The bounds run east across 180 degrees instead of round the whole world.
    CHECK(data->bounds.valid && std::fabs(data->bounds.east - data->bounds.west - 0.195) < 1e-9);
    CHECK(data->bounds.west == 179.9 && data->bounds.east > 180.0);
    const double expected = lengthOf(fixes);
    CHECK(expected > 20000 && expected < 25000);
    auto doc = openEnglishText(".gpx", text);
    const auto p = props(doc);
    CHECK(std::fabs(metersOf(detailOrEmpty(p, L"Distance")) - expected) < expected * 0.005);
    const auto box = detailOrEmpty(p, L"Bounding box");
    CHECK(box.find(L"179.900\u00b0 E") != box.npos && box.find(L"179.905\u00b0 W") != box.npos);

    const auto card = thumb(doc, 256);
    const auto view = cardView(*data, 256);
    CHECK(paintedAt(card, spotOf(view, fixes.front().lon, fixes.front().lat), geo::kStartColor));
    CHECK(paintedAt(card, spotOf(view, fixes.back().lon, fixes.back().lat), geo::kEndColor));
    CHECK(view.x(fixes.front().lon) < 256 * .25f && view.x(fixes.back().lon) > 256 * .75f);   // fitted, not spread over the globe
    for (const auto& f : fixes) CHECK(inside(view, f.lon, f.lat));
    const auto shown = page(doc, 512);
    const auto big = previewView(*data, 512);
    CHECK(paintedAt(shown.bitmap, spotOf(big, fixes.back().lon, fixes.back().lat), geo::kEndColor));
    // The scale bar is a few kilometres wide, not a world's worth.
    CHECK(big.metersPerPixel() > 10 && big.metersPerPixel() < 200);
}

EVE_TEST(structured_gpx_invalid_coordinates_are_skipped) {
    const std::string body = R"(<trk><trkseg>
<trkpt lat="45.0" lon="6.0"/>
<trkpt lat="91" lon="6.1"/>
<trkpt lat="45.01" lon="200"/>
<trkpt lat="abc" lon="6.2"/>
<trkpt lat="45.02"/>
<trkpt lat="nan" lon="nan"/>
<trkpt lat="45.03" lon="6.03"/>
<trkpt lat="-90" lon="-180"/>
<trkpt lat="45.04" lon="6.04"/>
</trkseg></trk>)";
    auto doc = openEnglishText(".gpx", gpxFile(body));
    const auto p = props(doc);
    CHECK(detailOrEmpty(p, L"Invalid points") == L"5");
    CHECK(detailOrEmpty(p, L"Points") == L"4");   // the pole at the date line is valid
    validate(thumb(doc, 128), 128);
    validate(page(doc, 400).bitmap, 400);
    // Clean files do not mention it.
    CHECK(!detail(props(openEnglishText(".gpx", gpxFile(gpxTrack("ok", {hike(5)})))), L"Invalid points"));
}

EVE_TEST(structured_gpx_poles_and_the_whole_world_render) {
    std::vector<Fix> fixes{{.lat = 90, .lon = 0}, {.lat = -90, .lon = 0}, {.lat = 0, .lon = 180}, {.lat = 0, .lon = -180}, {.lat = 0, .lon = 0}};
    const auto text = gpxFile(gpxTrack("World", {fixes}) + gpxWaypoint("Pole", {.lat = -90, .lon = 90}));
    auto doc = openEnglishText(".gpx", text);
    const auto p = props(doc);
    CHECK(!detail(p, L"Invalid points"));
    const auto box = detailOrEmpty(p, L"Bounding box");
    CHECK(box.find(L"90.00\u00b0 N") != box.npos && box.find(L"90.00\u00b0 S") != box.npos);
    const auto data = parseGpx(text);
    for (const UINT side : {128u, 256u, 512u}) {
        const auto view = side >= 256 ? previewView(*data, side) : cardView(*data, side);
        CHECK(std::isfinite(view.scale) && view.scale > 0 && std::isfinite(view.metersPerPixel()));
        validate(thumb(doc, side), side);
    }
    validate(page(doc, 512).bitmap, 512);
    validate(page(doc, 1024).bitmap, 1024);
}

// ---- budgets ----------------------------------------------------------------------------------------------------
EVE_TEST(structured_gpx_decimation_keeps_the_figures) {
    const auto text = gpxFile(gpxTrack("Long", {hike(5000)}));
    const auto full = parseGpx(text);
    geo::Budget tight;
    tight.lineVertices = 400;
    const auto thin = parseGpx(text, tight);
    CHECK(!full->decimated && full->vertices.size() == 5000);
    CHECK(thin->decimated && thin->vertices.size() < 400 && thin->vertices.size() > 100);
    CHECK(thin->counts.vertices == 5000 && thin->features[0].vertices == 5000);
    CHECK(std::fabs(thin->meters - full->meters) < 1e-6 && std::fabs(thin->gain - full->gain) < 1e-9 && std::fabs(thin->loss - full->loss) < 1e-9);
    CHECK(thin->minEle == full->minEle && thin->maxEle == full->maxEle);
    CHECK(thin->firstTime == full->firstTime && thin->lastTime == full->lastTime && thin->movingSeconds == full->movingSeconds);
    CHECK(thin->bounds.west == full->bounds.west && thin->bounds.north == full->bounds.north && thin->bounds.east == full->bounds.east);
    // Both ends of the track stay.
    CHECK(thin->vertices.front().lon == full->vertices.front().lon && thin->vertices.front().lat == full->vertices.front().lat);
    CHECK(thin->vertices.back().lon == full->vertices.back().lon && thin->vertices.back().lat == full->vertices.back().lat);
    CHECK(thin->parts.size() == 1 && thin->parts[0].end == thin->vertices.size());
    // The kept vertices still follow the track in order.
    for (size_t i = 1; i < thin->vertices.size(); ++i) CHECK(thin->vertices[i].lat > thin->vertices[i - 1].lat);

    // Too many points or tracks: the first are kept, all are counted.
    geo::Budget tiny;
    tiny.points = 10;
    tiny.parts = 3;
    tiny.features = 4;
    std::string body;
    for (int i = 0; i < 20; ++i) body += gpxWaypoint("w" + std::to_string(i), {.lat = 45.0 + 0.001 * i, .lon = 6.0});
    for (int i = 0; i < 8; ++i) body += gpxTrack("t" + std::to_string(i), {hike(6, false, false, 46.0 + 0.01 * i, 6.0)});
    const auto capped = parseGpx(gpxFile(body), tiny);
    CHECK(capped->counts.waypoints == 20 && capped->points.size() == 10);
    CHECK(capped->counts.tracks == 8 && capped->counts.features == 28 && capped->features.size() == 4);
    CHECK(capped->parts.size() <= 3);
    double expected = 0;
    for (int i = 0; i < 8; ++i) expected += lengthOf(hike(6, false, false, 46.0 + 0.01 * i, 6.0));
    CHECK(std::fabs(capped->meters - expected) < expected * 0.001);
}

EVE_TEST(structured_gpx_long_tracks_are_decimated_not_dropped) {
    CHECK(microRecord(0) == "<trkpt lat=\"45.000000\" lon=\"6.000000\"/>\n");   // the generator itself
    CHECK(microRecord(1'234'567) == "<trkpt lat=\"46.234567\" lon=\"7.234567\"/>\n");
    constexpr uint64_t count = 300'000;
    const auto stream = microTrack(count);
    geo::Budget tight;
    tight.lineVertices = 50'000;
    const auto data = take(geo::readGpx(*stream, tight));
    CHECK(data->decimated && !data->truncated && data->consumed == stream->size());
    CHECK(data->vertices.size() <= 50'000 && data->vertices.size() > 20'000);
    CHECK(data->counts.vertices == count && data->features[0].vertices == count);
    const double expected = microLength(count);
    CHECK(std::fabs(data->meters - expected) < expected * 0.002);   // over every point, not the kept ones
    CHECK(std::fabs(data->vertices.front().lat - 45.0) < 1e-9 && std::fabs(data->vertices.back().lat - (45.0 + static_cast<double>(count - 1) * 1e-6)) < 1e-9);
    // Through the handler, with the default budget, nothing is thinned and the figures are the same.
    auto doc = take(openStream(".gpx", stream));
    doc.language = take(Language::parse("en"));
    const auto p = props(doc);
    CHECK(detailOrEmpty(p, L"Points") == L"300,000");
    CHECK(std::fabs(metersOf(detailOrEmpty(p, L"Distance")) - expected) < expected * 0.002);
    CHECK(detailOrEmpty(p, L"Creator") == L"Big" && !detail(p, L"Truncated at"));
}

EVE_TEST(structured_gpx_two_million_points) {
    constexpr uint64_t count = 2'100'000;
    const auto stream = microTrack(count);
    CHECK(stream->size() > 84'000'000);
    auto doc = take(openStream(".gpx", stream));
    doc.language = take(Language::parse("en"));
    const auto p = props(doc);
    // A machine that is busy may stop the reading at its time limit: the figures then cover what was read, and say so.
    if (!detail(p, L"Truncated at")) {
        CHECK(detailOrEmpty(p, L"Points") == L"2,100,000");
        CHECK(std::fabs(metersOf(detailOrEmpty(p, L"Distance")) - microLength(count)) < microLength(count) * 0.005);
    } else {
        CHECK(p.vertices > 0 && p.vertices < count);
    }
    validate(thumb(doc, 256), 256);
    const auto shown = page(doc, 512);
    validate(shown.bitmap, 512);
    CHECK(countColor(shown.bitmap, geo::featureColor(0), 8) > 100);   // the thinned track is drawn
}
}
