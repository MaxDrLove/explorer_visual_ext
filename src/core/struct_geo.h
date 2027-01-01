#pragma once
#include "struct_common.h"
#include <memory>

// Geographic files (GPX, KML, GeoJSON) reduced to one description of what they draw, and a map drawn from it with
// a Web Mercator projection: no tiles, no network. The reading is bounded: the figures (distance, elevation, bounds) are
// computed over every coordinate, while the coordinates kept for drawing are decimated beyond a budget.
namespace eve::structured::geo {
enum class Format : uint8_t { gpx, kml, geoJson };
// What a feature is made of; `mixed` when it holds several kinds.
enum class Shape : uint8_t { none, track, route, waypoint, point, line, polygon, mixed };
enum class Gradient : uint8_t { none, time, elevation };

struct Vertex {
    double lon, lat;
    float ele, t;   // metres (NaN = unknown); seconds since Data::timeOrigin (NaN = unknown)
};
struct Point {
    double lon, lat;
    uint32_t feature;
};
// A line (track segment, route, LineString) or a polygon ring: vertices[begin, end).
struct Part {
    uint32_t feature, begin, end;
    bool ring, hole;
};
struct Feature {
    std::wstring name;
    Shape shape = Shape::none;
    uint32_t vertices = 0;
    double meters = 0;
};
// Longitudes are "unwrapped" from Data::origin, so west <= east even across the antimeridian (east may exceed 180).
struct Bounds {
    double west = 0, south = 0, east = 0, north = 0;
    bool valid = false;
};
struct Counts {
    size_t tracks = 0, segments = 0, routes = 0, waypoints = 0;
    size_t features = 0, points = 0, lines = 0, polygons = 0;
    size_t vertices = 0;   // valid coordinates of lines and rings
    size_t invalid = 0;    // coordinates out of range or not numbers: skipped
};
// What is kept for drawing; counts and figures are not affected.
struct Budget {
    size_t lineVertices = 2'000'000;
    size_t points = 400'000;
    size_t parts = 500'000;
    size_t features = 20'000;
};

struct Data {
    Format format = Format::gpx;
    std::wstring title, description, creator, author;
    std::vector<Vertex> vertices;
    std::vector<Part> parts;
    std::vector<Point> points;
    std::vector<Feature> features;   // the first Budget::features; Counts::features is the real number
    Counts counts;
    double meters = 0, gain = 0, loss = 0;
    double minEle = kNan, maxEle = kNan;
    double firstTime = kNan, lastTime = kNan, timeOrigin = kNan;   // seconds since 1970 (UTC)
    // Timed lines only: their spans added up (a pause between two tracks is not travelled) and the distance they cover.
    double movingSeconds = 0, timedMeters = 0;
    size_t timedVertices = 0, untimedVertices = 0;   // line coordinates with and without a time
    Bounds bounds;
    double origin = 0;   // the longitude where the unwrapped axis starts
    Gradient gradient = Gradient::none;
    size_t lineParts = 0;
    bool truncated = false;   // reading stopped at a size or time limit: the figures cover the part that was read
    bool decimated = false;   // vertices were thinned to fit the budget
    uint64_t consumed = 0;    // bytes of the file that were read

    [[nodiscard]] double unwrap(double lon) const noexcept { return lon < origin ? lon + 360.0 : lon; }
    // Times are trusted when at least half of the coordinates carry one and they span a second or more.
    [[nodiscard]] bool hasTime() const noexcept {
        return std::isfinite(firstTime) && movingSeconds >= 1.0 && timedVertices >= untimedVertices;
    }
    [[nodiscard]] bool hasElevation() const noexcept { return std::isfinite(minEle); }
    [[nodiscard]] double duration() const noexcept { return hasTime() ? movingSeconds : 0.0; }
    // Metres per second over the timed lines; 0 when unknown or beyond what travels (1500 km/h: a bogus clock).
    [[nodiscard]] double speed() const noexcept {
        const double value = hasTime() && timedMeters > 0 ? timedMeters / movingSeconds : 0.0;
        return value <= 1500.0 / 3.6 ? value : 0.0;
    }
};
using DataPtr = std::shared_ptr<const Data>;

// Receives coordinates from a parser and keeps Data consistent: bounds across the antimeridian, distance, elevation
// and time figures over every coordinate, decimation beyond the budget.
class Builder {
public:
    Builder(Format format, const Budget& budget);
    void beginFeature(std::wstring name = {});
    void nameFeature(std::wstring name);
    void endFeature();
    void beginLine(Shape shape);   // track, route or line
    void beginRing(bool hole);
    void vertex(double lon, double lat, double ele = kNan, double time = kNan);
    void endPart();
    void point(Shape shape, double lon, double lat);   // waypoint or point
    [[nodiscard]] bool featureOpen() const noexcept { return featureOpen_; }
    [[nodiscard]] bool partOpen() const noexcept { return partOpen_; }
    // Lines shorter than two coordinates are not lines: callers count what they report from what the builder kept.
    [[nodiscard]] size_t partVertices() const noexcept { return partSeen_; }
    // Bounds declared by the file (GeoJSON "bbox"), used only when no coordinate was read.
    void declare(double west, double south, double east, double north);
    [[nodiscard]] std::shared_ptr<Data> finish();
    Data data;

private:
    Budget budget_;
    bool featureOpen_ = false, partOpen_ = false, storing_ = false, ring_ = false, hole_ = false, tailValid_ = false, full_ = false;
    unsigned mask_ = 0;
    size_t feature_ = 0, openBegin_ = 0, stride_ = 1, partSeen_ = 0;
    uint32_t featureVertices_ = 0;
    double featureMeters_ = 0;
    std::wstring name_;
    Shape shape_ = Shape::none;
    Vertex tail_{}, previous_{};
    bool hasPrevious_ = false;
    double anchor_ = kNan;
    double partFirst_ = kNan, partLast_ = kNan, partMeters_ = 0;
    size_t partTimed_ = 0;
    bool declared_ = false;
    Bounds declaredBounds_;
    double latMin_ = 91, latMax_ = -91;
    bool binned_[360]{};
    double binMin_[360], binMax_[360];

    void bin(double lon, double lat);
    void push(const Vertex& v);
    void compact();
    void closePart();
};

// ---- reading -------------------------------------------------------------------------------------------------
[[nodiscard]] Result<std::shared_ptr<Data>> readGpx(const IByteStream& stream, const Budget& budget = {});
[[nodiscard]] Result<std::shared_ptr<Data>> readKml(const IByteStream& stream, const Budget& budget = {});
[[nodiscard]] Result<std::shared_ptr<Data>> readGeoJson(std::string_view text, const Budget& budget = {});
// Great-circle distance on the mean Earth sphere.
[[nodiscard]] double haversine(double lon0, double lat0, double lon1, double lat1) noexcept;

// ---- the map -------------------------------------------------------------------------------------------------
struct Rect {
    float l = 0, t = 0, r = 0, b = 0;
    [[nodiscard]] float w() const noexcept { return r - l; }
    [[nodiscard]] float h() const noexcept { return b - t; }
};
// Maps longitude/latitude to pixels: Web Mercator (latitudes clipped to +-85.0511 degrees) of the unwrapped longitude.
struct View {
    Rect rect;
    double left = 0, top = 0, scale = 1;   // world x/y (one turn of the Earth = 1) of the rect's corner; pixels per unit
    double origin = 0, centerLat = 0;
    [[nodiscard]] double worldX(double lon) const noexcept;
    [[nodiscard]] float x(double lon) const noexcept;
    [[nodiscard]] float y(double lat) const noexcept;
    [[nodiscard]] double lonAt(double px) const noexcept;   // unwrapped longitude
    [[nodiscard]] double latAt(double py) const noexcept;
    [[nodiscard]] double metersPerPixel() const noexcept;
};
[[nodiscard]] float paddingFor(const Rect& rect) noexcept;
// Fits the bounds (at least a few metres wide, so that one point still shows) into `rect`, leaving `padding`.
[[nodiscard]] View fit(const Data& data, const Rect& rect, float padding);
[[nodiscard]] inline View viewFor(const Data& data, const Rect& rect) { return fit(data, rect, paddingFor(rect)); }

struct MapStyle {
    bool grid = true;     // graticule lines
    bool labels = true;   // graticule coordinates along the edges
    bool scale = true;
    bool north = true;
    bool markers = true;  // start and end of the track
    float unit = 13;      // text size; the strokes and markers follow
    Language language;
};
// Draws the map inside view.rect (clipped to it): background, graticule, polygons, lines, points, markers, scale bar.
// The colours follow the painter's palette (light or dark).
void drawMap(Painter& painter, const Data& data, const View& view, const MapStyle& style);

// Colours shared with the list of features and the tests.
inline constexpr UINT kStartColor = 0x1fb84a, kEndColor = 0xe53935, kWaypointColor = 0xf59e0b;
[[nodiscard]] UINT featureColor(size_t feature) noexcept;
[[nodiscard]] UINT mapBackground(bool light) noexcept;

// ---- the preview page ----------------------------------------------------------------------------------------
struct Frame {
    UINT side = 0;
    float font = 0, step = 0, margin = 0, head = 0;
    Rect map;
    float tilesTop = 0, tilesBottom = 0, infoTop = 0, rowsTop = 0;
    size_t capacity = 0;
    bool compact = false;   // too small for anything but the map
};
[[nodiscard]] Frame frameFor(UINT side);
}
