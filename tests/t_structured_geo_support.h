#pragma once
#include "struct_geo.h"
#include "t_structured_support.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cwchar>
#include <numbers>
#include <span>

// Fixtures and helpers of the GPX, KML and GeoJSON tests: files built in memory, an independent great-circle
// distance, and the projection of a coordinate onto the pixels of a rendered map.
namespace tests::sdoc {
namespace geo = eve::structured::geo;

constexpr double kAbsent = -1e9;          // leaves a value out of a generated file
constexpr double kMorning = 1717228800;   // 2024-06-01T08:00:00Z

// Vincenty's formula on the sphere (atan2): not the haversine under test, on the same mean radius.
inline double greatCircle(double lon0, double lat0, double lon1, double lat1) {
    constexpr double rad = std::numbers::pi / 180.0, radius = 6371008.8;
    const double p0 = lat0 * rad, p1 = lat1 * rad, dl = (lon1 - lon0) * rad;
    const double a = std::cos(p1) * std::sin(dl);
    const double b = std::cos(p0) * std::sin(p1) - std::sin(p0) * std::cos(p1) * std::cos(dl);
    return radius * std::atan2(std::hypot(a, b), std::sin(p0) * std::sin(p1) + std::cos(p0) * std::cos(p1) * std::cos(dl));
}

struct Fix {
    double lat = 0, lon = 0, ele = kAbsent, time = kAbsent;   // time: seconds since 1970 (UTC)
};
inline double lengthOf(std::span<const Fix> fixes) {
    double total = 0;
    for (size_t i = 1; i < fixes.size(); ++i) total += greatCircle(fixes[i - 1].lon, fixes[i - 1].lat, fixes[i].lon, fixes[i].lat);
    return total;
}
inline std::string isoTime(double seconds) {
    const std::chrono::sys_seconds at{std::chrono::seconds{static_cast<long long>(seconds)}};
    return std::format("{:%Y-%m-%dT%H:%M:%SZ}", at);
}
inline std::string xmlText(std::string_view text) {
    std::string out;
    for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out += c;
        }
    }
    return out;
}

inline std::string gpxFix(std::string_view tag, const Fix& f) {
    std::string out = std::format("<{} lat=\"{:.7f}\" lon=\"{:.7f}\">", tag, f.lat, f.lon);
    if (f.ele != kAbsent) out += std::format("<ele>{:.1f}</ele>", f.ele);
    if (f.time != kAbsent) out += "<time>" + isoTime(f.time) + "</time>";
    return out + "</" + std::string(tag) + ">";
}
inline std::string gpxSegment(std::span<const Fix> fixes) {
    std::string out = "<trkseg>";
    for (const auto& f : fixes) out += gpxFix("trkpt", f);
    return out + "</trkseg>";
}
inline std::string gpxTrack(std::string_view name, std::initializer_list<std::vector<Fix>> segments) {
    std::string out = "<trk><name>" + xmlText(name) + "</name>";
    for (const auto& segment : segments) out += gpxSegment(segment);
    return out + "</trk>";
}
inline std::string gpxRoute(std::string_view name, std::span<const Fix> fixes) {
    std::string out = "<rte><name>" + xmlText(name) + "</name>";
    for (const auto& f : fixes) out += gpxFix("rtept", f);
    return out + "</rte>";
}
inline std::string gpxWaypoint(std::string_view name, const Fix& f) {
    auto out = gpxFix("wpt", f);
    out.insert(out.size() - 6, "<name>" + xmlText(name) + "</name>");   // before </wpt>
    return out;
}
// `metadata` is what goes inside <metadata> (nothing: no element).
inline std::string gpxFile(std::string_view body, std::string_view metadata = {}, std::string_view creator = "Tests 1.0") {
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<gpx version=\"1.1\" creator=\"" + std::string(creator) +
                      "\" xmlns=\"http://www.topografix.com/GPX/1/1\">\n";
    if (!metadata.empty()) out += "<metadata>" + std::string(metadata) + "</metadata>\n";
    return out + std::string(body) + "\n</gpx>\n";
}

// `n` fixes heading north-east (0.0004 degrees north and 0.0005 east per fix, about 59 m), one every 10 s, climbing
// 3 m per fix for 40 fixes, descending 4 m for 20, then climbing again: 297 m of gain, 80 m of loss when n >= 120.
inline std::vector<Fix> hike(size_t n = 120, bool timed = true, bool elevated = true, double lat0 = 45.0, double lon0 = 6.0) {
    std::vector<Fix> out;
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        const auto k = static_cast<double>(i);
        Fix f{lat0 + 0.0004 * k, lon0 + 0.0005 * k};
        if (elevated) f.ele = i <= 40 ? 1000 + 3 * k : i <= 60 ? 1120 - 4 * (k - 40) : 1040 + 3 * (k - 60);
        if (timed) f.time = kMorning + 10 * k;
        out.push_back(f);
    }
    return out;
}
// A gentle S heading east: the ends sit in the middle of the left and right edges of the map.
inline std::vector<Fix> eastbound(size_t n = 60) {
    std::vector<Fix> out;
    for (size_t i = 0; i < n; ++i) {
        const auto k = static_cast<double>(i);
        out.push_back({45.0 + 0.001 * std::sin(k / 8.0), 6.0 + 0.0008 * k, kAbsent, kMorning + 10 * k});
    }
    return out;
}
// A circle of about 1 km radius that ends where it started.
inline std::vector<Fix> loop(size_t n = 72) {
    std::vector<Fix> out;
    for (size_t i = 0; i <= n; ++i) {
        const double angle = 2 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(n);
        out.push_back({45.0 + 0.009 * std::sin(angle), 6.0 + 0.0127 * std::cos(angle)});
    }
    return out;
}

// A closed rectangle, as the ring of a polygon.
inline std::vector<Fix> box(double south, double west, double north, double east) {
    return {{south, west}, {south, east}, {north, east}, {north, west}, {south, west}};
}

// "523.4 m" or "7.049 km" -> metres (English text).
inline double metersOf(const std::wstring& text) {
    const double value = std::wcstod(text.c_str(), nullptr);
    return text.ends_with(L" km") ? value * 1000 : value;
}
inline double numberOf(const std::wstring& text) { return std::wcstod(text.c_str(), nullptr); }

// ---- the parsed description (what was read, not what was drawn) ---------------------------------------------------
inline std::shared_ptr<geo::Data> parseGpx(std::string_view text, const geo::Budget& budget = {}) {
    const auto stream = take(IByteStream::fromMemory(bytes(text)));
    return take(geo::readGpx(*stream, budget));
}
inline std::shared_ptr<geo::Data> parseKml(std::string_view text, const geo::Budget& budget = {}) {
    const auto stream = take(IByteStream::fromMemory(bytes(text)));
    return take(geo::readKml(*stream, budget));
}
inline std::shared_ptr<geo::Data> parseGeoJson(std::string_view text, const geo::Budget& budget = {}) {
    return take(geo::readGeoJson(text, budget));
}

// ---- pixels of a rendered map -------------------------------------------------------------------------------------
// The view the preview page draws its map with, and the one of the thumbnail (the whole square).
inline geo::View previewView(const geo::Data& data, UINT side) { return geo::viewFor(data, geo::frameFor(side).map); }
inline geo::View cardView(const geo::Data& data, UINT side) {
    const geo::Rect rect{0, 0, static_cast<float>(side), static_cast<float>(side)};
    return geo::fit(data, rect, std::max(geo::paddingFor(rect), static_cast<float>(side) * .12f));
}
struct Spot {
    long x, y;
};
inline Spot spotOf(const geo::View& view, double lon, double lat) { return {std::lround(view.x(lon)), std::lround(view.y(lat))}; }
inline bool paintedAt(const Bitmap& image, Spot at, UINT rgb, int tolerance = 10) {
    return at.x >= 0 && at.y >= 0 && isColor(image, static_cast<UINT>(at.x), static_cast<UINT>(at.y), rgb, tolerance);
}
inline bool inside(const geo::View& view, double lon, double lat, float slack = .5f) {
    const float x = view.x(lon), y = view.y(lat);
    return x >= view.rect.l - slack && x <= view.rect.r + slack && y >= view.rect.t - slack && y <= view.rect.b + slack;
}
// The smallest channel-wise distance between 0xRRGGBB and the pixels within `radius` of a spot (a thin line is
// anti-aliased, so the pixel nearest to its vertex may be a blend).
inline int colorGap(const Bitmap& image, Spot at, UINT rgb, int radius = 2) {
    int best = 255;
    for (long y = at.y - radius; y <= at.y + radius; ++y)
        for (long x = at.x - radius; x <= at.x + radius; ++x) {
            if (x < 0 || y < 0 || x >= static_cast<long>(image.width) || y >= static_cast<long>(image.height)) continue;
            const auto p = pixel(image, static_cast<UINT>(x), static_cast<UINT>(y));
            best = std::min(best, std::max({std::abs(int(p[2]) - int((rgb >> 16) & 255)), std::abs(int(p[1]) - int((rgb >> 8) & 255)),
                                            std::abs(int(p[0]) - int(rgb & 255))}));
        }
    return best;
}

// True when the rows [y0, y1) of two bitmaps of the same size hold the same pixels.
inline bool sameRows(const Bitmap& a, const Bitmap& b, UINT y0, UINT y1) {
    if (a.width != b.width || a.height != b.height) return false;
    y1 = std::min(y1, a.height);
    if (y0 >= y1) return true;
    return std::memcmp(a.bits + size_t(y0) * a.width * 4, b.bits + size_t(y0) * b.width * 4, size_t(y1 - y0) * a.width * 4) == 0;
}
// The map rectangle of a preview page as pixel bounds, for counting colours inside the map only (the header has
// a little logo with the same green and red).
struct MapBox {
    UINT l, t, r, b;
};
inline MapBox mapBoxOf(UINT side) {
    const auto f = geo::frameFor(side).map;
    return {static_cast<UINT>(f.l), static_cast<UINT>(f.t), static_cast<UINT>(f.r), static_cast<UINT>(f.b)};
}
inline size_t countInMap(const Bitmap& image, UINT side, UINT rgb, int tolerance = 6) {
    const auto box = mapBoxOf(side);
    return countColorIn(image, rgb, box.l, box.t, box.r, box.b, tolerance);
}

// UTF-8 text as UTF-16 bytes (two-byte and three-byte sequences; that is all the fixtures use).
inline std::string utf16(std::string_view utf8, bool bigEndian, bool bom = true) {
    std::string out;
    const auto unit = [&](unsigned v) {
        const char hi = static_cast<char>(v >> 8), lo = static_cast<char>(v & 255);
        out += bigEndian ? hi : lo;
        out += bigEndian ? lo : hi;
    };
    if (bom) unit(0xFEFF);
    for (size_t i = 0; i < utf8.size();) {
        const auto c = static_cast<unsigned char>(utf8[i]);
        unsigned cp = c;
        size_t n = 1;
        if (c >= 0xE0) cp = c & 15, n = 3;
        else if (c >= 0xC0) cp = c & 31, n = 2;
        for (size_t k = 1; k < n && i + k < utf8.size(); ++k) cp = (cp << 6) | (static_cast<unsigned char>(utf8[i + k]) & 63);
        unit(cp);
        i += n;
    }
    return out;
}
// UTF-8 text in windows-1252 (ASCII, Latin-1 letters and the euro sign).
inline std::string windows1252(std::string_view utf8) {
    std::string out;
    for (size_t i = 0; i < utf8.size();) {
        const auto c = static_cast<unsigned char>(utf8[i]);
        if (c < 0x80) out += static_cast<char>(c), ++i;
        else if (c == 0xE2 && i + 2 < utf8.size() && static_cast<unsigned char>(utf8[i + 1]) == 0x82 && static_cast<unsigned char>(utf8[i + 2]) == 0xAC)
            out += static_cast<char>(0x80), i += 3;
        else if (c == 0xC3 && i + 1 < utf8.size()) out += static_cast<char>(0xC0 | (static_cast<unsigned char>(utf8[i + 1]) & 63)), i += 2;
        else out += '?', ++i;
    }
    return out;
}

// ---- large files --------------------------------------------------------------------------------------------------
// The 40 bytes of the i-th track point of a long walk that climbs one micro-degree north and east at every step.
inline std::string microRecord(uint64_t i) {
    std::string out = "<trkpt lat=\"00.000000\" lon=\"0.000000\"/>\n";
    const auto put = [&](size_t at, uint64_t value, size_t digits) {
        for (size_t k = digits; k-- > 0; value /= 10) out[at + k] = static_cast<char>('0' + value % 10);
    };
    const uint64_t lat = 45'000'000 + i, lon = 6'000'000 + i;
    put(12, lat / 1'000'000, 2);
    put(15, lat % 1'000'000, 6);
    put(28, lon / 1'000'000, 1);
    put(30, lon % 1'000'000, 6);
    return out;
}
// A GPX file of `count` such points, produced while it is read (84 MB for two million).
inline std::shared_ptr<RecordStream> microTrack(uint64_t count) {
    auto stream = std::make_shared<RecordStream>();
    stream->head = R"(<?xml version="1.0"?><gpx version="1.1" creator="Big"><trk><name>Long</name><trkseg>)";
    stream->tail = "</trkseg></trk></gpx>";
    stream->count = count;
    stream->recordSize = 40;
    stream->record = microRecord;
    return stream;
}
// Its length: the steps are so small that summing them by thousands is exact to a few parts per million.
inline double microLength(uint64_t count) {
    constexpr double step = 6371008.8 * std::numbers::pi / 180.0 * 1e-6;   // metres per micro-degree of latitude
    const uint64_t chunk = std::max<uint64_t>(1, (count - 1) / 1000);
    double total = 0;
    for (uint64_t i = 0; i + 1 < count; i += chunk) {
        const uint64_t n = std::min(chunk, count - 1 - i);
        const double lat = 45.0 + (static_cast<double>(i) + static_cast<double>(n) / 2) * 1e-6;
        total += static_cast<double>(n) * step * std::hypot(1.0, std::cos(lat * std::numbers::pi / 180.0));
    }
    return total;
}
}
