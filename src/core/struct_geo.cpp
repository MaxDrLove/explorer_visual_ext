#include "struct_flow.h"
#include "struct_geo.h"
#include "struct_model.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <mutex>

namespace eve::structured {
namespace geo {
Frame frameFor(UINT side) {
    Frame f;
    f.side = side;
    const auto edge = static_cast<float>(side);
    f.font = std::clamp(std::round(edge / 38.f), 10.f, 19.f);
    f.step = std::round(f.font * 1.42f);
    f.margin = std::round(f.font * .6f);
    f.head = std::round(f.step * 1.8f);
    if (side < 200) {
        f.compact = true;
        f.map = {0, 0, edge, edge};
        f.tilesTop = f.tilesBottom = f.infoTop = f.rowsTop = edge;
        return f;
    }
    const float top = f.head + std::round(f.margin * .6f);
    f.map = {f.margin, top, edge - f.margin, top + std::round(edge * (side >= 240 ? .47f : .56f))};
    float y = f.map.b + std::round(f.margin * .7f);
    f.tilesTop = f.tilesBottom = y;
    if (side >= 240) {
        f.tilesBottom = y + std::round(f.step * 2.3f);
        y = f.tilesBottom + std::round(f.margin * .5f);
    }
    f.infoTop = y;
    f.rowsTop = y + f.step + std::round(f.margin * .4f);
    f.capacity = std::max<size_t>(1, static_cast<size_t>(std::max(0.f, edge - f.rowsTop) / f.step));
    return f;
}
}

namespace {
using namespace geo;

double wrapped(double lon) noexcept {
    while (lon > 180.0) lon -= 360.0;
    while (lon < -180.0) lon += 360.0;
    return lon;
}

std::wstring coordinateText(double lat, double lon, int digits, Language language) {
    lon = wrapped(lon);
    return std::format(L"{}\u00b0 {}, {}\u00b0 {}", decimal(std::fabs(lat), digits, language), lat < 0 ? L'S' : L'N',
                       decimal(std::fabs(lon), digits, language), lon < 0 ? (language.french() ? L'O' : L'W') : L'E');
}

std::wstring boundsText(const Bounds& b, Language language) {
    const double span = std::max(b.east - b.west, b.north - b.south);
    const int digits = span < 0.001 ? 6 : span < 0.01 ? 5 : span < 0.1 ? 4 : span < 1 ? 3 : 2;
    const auto corner = coordinateText(b.south, b.west, digits, language);
    if (span <= 0) return corner;
    return corner + L" \u2013 " + coordinateText(b.north, b.east, digits, language);
}

// UTC, to the second.
std::wstring timeText(double seconds) {
    if (!std::isfinite(seconds) || std::fabs(seconds) > 2.5e11) return {};
    const std::chrono::sys_seconds at{std::chrono::seconds{static_cast<long long>(std::floor(seconds))}};
    return std::format(L"{:%Y-%m-%d %H:%M:%S} UTC", at);
}

std::wstring speedText(double metersPerSecond, Language language) { return decimal(metersPerSecond * 3.6, 1, language) + L" km/h"; }

// "+120 m" or "-20 m"; a climb of nothing is just "0 m".
std::wstring climbText(double meters, wchar_t sign, Language language) {
    const auto digits = decimal(meters, 0, language);
    return digits == L"0" ? L"0 m" : std::wstring(1, sign) + digits + L" m";
}

// The properties are read by people and by scripts: to the metre.
std::wstring preciseDistance(double meters, Language language) {
    if (meters < 1000) return decimal(meters, 1, language) + L" m";
    const double km = meters / 1000;
    return decimal(km, km < 100 ? 3 : 2, language) + L" km";
}

std::wstring_view shapeLabel(Shape shape, Language language) {
    switch (shape) {
    case Shape::track: return language.text(L"Track");
    case Shape::route: return language.text(L"Route");
    case Shape::waypoint: return language.text(L"Waypoint");
    case Shape::point: return language.text(L"Point");
    case Shape::line: return language.text(L"Line");
    case Shape::polygon: return language.text(L"Polygon");
    case Shape::mixed: return language.text(L"Mixed");
    default: return language.text(L"Feature");
    }
}

struct Tile {
    std::wstring value;
    std::wstring_view label;
};

class Geo final : public Model {
public:
    explicit Geo(DataPtr data) : d_(std::move(data)) {
        std::array<uint32_t, 8> seen{};
        ordinals_.reserve(d_->features.size());
        for (const auto& feature : d_->features) ordinals_.push_back(++seen[static_cast<size_t>(feature.shape) % seen.size()]);
    }
    Bitmap thumbnail(const Document& doc, UINT side) override;
    PreviewPage page(const Document& doc, UINT side, size_t first) override;
    Properties properties(const Document& doc) override;

private:
    struct Columns {
        struct Column {
            float x = 0, w = 0;
            bool shown = false;
        } chip, name, points, length;
    };
    struct Cached {
        UINT side = 0;
        bool light = false, french = false;
        std::shared_ptr<const Bitmap> bitmap;
    };

    DataPtr d_;
    std::vector<uint32_t> ordinals_;
    std::mutex mutex_;
    Cached cached_;

    [[nodiscard]] bool gradient() const noexcept { return d_->gradient != Gradient::none && (d_->format == Format::gpx || d_->lineParts <= 8); }
    [[nodiscard]] size_t hidden() const noexcept { return d_->counts.features > d_->features.size() ? d_->counts.features - d_->features.size() : 0; }
    [[nodiscard]] std::wstring title(const Document& doc) const;
    [[nodiscard]] std::wstring headline(Language language) const;
    [[nodiscard]] std::vector<Tile> tilesOf(Language language) const;
    [[nodiscard]] Columns columns(const Frame& f) const;
    [[nodiscard]] Bitmap mapCard(const Document& doc, UINT side, bool light);
    [[nodiscard]] Bitmap renderTop(const Document& doc, UINT side, bool light);
    [[nodiscard]] std::shared_ptr<const Bitmap> top(const Document& doc, UINT side, bool light);
    void header(Painter& p, const Frame& f, const Document& doc) const;
    void tiles(Painter& p, const Frame& f, const Document& doc) const;
    void info(Painter& p, const Frame& f, const Document& doc) const;
    void swatch(Painter& p, float x, float y, float size, size_t index) const;
    void row(Painter& p, const Frame& f, const Columns& c, size_t index, float y, const Document& doc) const;
};

std::wstring Geo::title(const Document& doc) const {
    if (!d_->title.empty()) return d_->title;
    switch (d_->format) {
    case Format::gpx: return std::wstring(doc.language.text(L"GPS Exchange Format"));
    case Format::kml: return std::wstring(doc.language.text(L"Keyhole Markup Language"));
    default: return L"GeoJSON";
    }
}

std::wstring Geo::headline(Language language) const {
    const Data& d = *d_;
    if (d.format == Format::gpx) {
        if (d.meters > 0) return distanceText(d.meters, language);
        if (d.counts.waypoints && d.counts.waypoints == d.counts.features) return countNoun(d.counts.waypoints, language, L"waypoint", L"waypoints");
    }
    return countNoun(d.counts.features, language, L"feature", L"features");
}

// The figures that matter most for this kind of file, at most four.
std::vector<Tile> Geo::tilesOf(Language language) const {
    const Data& d = *d_;
    std::vector<Tile> all;
    const auto add = [&](std::wstring value, std::wstring_view label) { all.push_back({std::move(value), language.text(label)}); };
    if (d.format == Format::gpx) {
        if (d.meters > 0) add(distanceText(d.meters, language), L"Distance");
        if (d.hasTime()) add(durationText(d.duration(), language), L"Duration");
        if (d.hasElevation()) add(climbText(d.gain, L'+', language), L"Elevation gain");
        if (d.speed() > 0) add(speedText(d.speed(), language), L"Average speed");
        if (d.counts.waypoints) add(countText(d.counts.waypoints, language), L"Waypoints");
        if (d.counts.tracks) add(countText(d.counts.tracks, language), L"Tracks");
        if (d.counts.vertices) add(countText(d.counts.vertices, language), L"Points");
    } else {
        add(countText(d.counts.features, language), L"Features");
        if (d.counts.lines) add(countText(d.counts.lines, language), L"Lines");
        if (d.counts.polygons) add(countText(d.counts.polygons, language), L"Polygons");
        if (d.counts.points) add(countText(d.counts.points, language), L"Points");
        if (d.meters > 0) add(distanceText(d.meters, language), L"Distance");
        if (d.hasElevation()) add(decimal(d.minEle, 0, language) + L" \u2013 " + decimal(d.maxEle, 0, language) + L" m", L"Elevation");
    }
    if (all.size() > 4) all.resize(4);
    return all;
}

// Columns of a row of the list; the name takes what the others leave (about a third of the width at least).
Geo::Columns Geo::columns(const Frame& f) const {
    Columns c;
    const float gap = std::round(f.font * .45f);
    const float swatchWidth = std::round(f.font * .8f);
    const float left = f.margin + swatchWidth + gap, right = static_cast<float>(f.side) - f.margin;
    float room = right - left;
    const float minimum = room * .34f;
    c.length.w = std::round(f.font * 5.2f);
    c.chip.w = std::round(f.font * 5.4f);
    c.points.w = std::round(f.font * 3.8f);
    for (auto* column : {&c.length, &c.chip, &c.points}) {
        if (room - column->w - gap < minimum) continue;
        column->shown = true;
        room -= column->w + gap;
    }
    float x = left;
    if (c.chip.shown) {
        c.chip.x = x;
        x += c.chip.w + gap;
    }
    c.name = {x, std::max(8.f, right - x - (c.length.shown ? c.length.w + gap : 0) - (c.points.shown ? c.points.w + gap : 0)), true};
    float edge = right;
    if (c.length.shown) {
        edge -= c.length.w;
        c.length.x = edge;
        edge -= gap;
    }
    if (c.points.shown) {
        edge -= c.points.w;
        c.points.x = edge;
    }
    return c;
}

void Geo::swatch(Painter& p, float x, float y, float size, size_t index) const {
    const auto& feature = d_->features[index];
    const bool line = feature.shape == Shape::track || feature.shape == Shape::route || feature.shape == Shape::line;
    if (line && gradient()) {   // the colours of its track
        const float third = size / 3;
        p.fill(x, y, x + third, y + size, ramp(.1));
        p.fill(x + third, y, x + third * 2, y + size, ramp(.5));
        p.fill(x + third * 2, y, x + size, y + size, ramp(.9));
        return;
    }
    const UINT color = d_->format == Format::gpx && feature.shape == Shape::waypoint ? kWaypointColor : featureColor(index);
    p.rounded(x, y, x + size, y + size, size * .25f, color);
}

void Geo::row(Painter& p, const Frame& f, const Columns& c, size_t index, float y, const Document& doc) const {
    const auto& pal = p.pal;
    const auto& lang = doc.language;
    const auto& feature = d_->features[index];
    const auto side = static_cast<float>(f.side);
    if (index % 2) p.fill(f.margin * .5f, y, side - f.margin * .5f - 6, y + f.step, pal.panel, .5f);
    const float swatchSize = std::round(f.font * .8f);
    swatch(p, f.margin, y + (f.step - swatchSize) / 2, swatchSize, index);
    const float textSize = f.font * .92f, textY = y + (f.step - textSize * 1.36f) / 2;
    if (c.chip.shown) {
        const float h = std::round(f.step * .74f), chipY = y + (f.step - h) / 2, size = f.font * .76f;
        const UINT tint = feature.shape == Shape::waypoint || feature.shape == Shape::point ? pal.warn
                          : feature.shape == Shape::polygon                                  ? pal.ok
                                                                                             : pal.accent;
        p.rounded(c.chip.x, chipY, c.chip.x + c.chip.w, chipY + h, h * .28f, blend(pal.background, tint, .2));
        p.text(shapeLabel(feature.shape, lang), c.chip.x, chipY + (h - size * 1.36f) / 2, c.chip.w, h, pal.text, Align::center, size, true, true);
    }
    const bool named = !feature.name.empty();
    const auto name = named ? feature.name : std::format(L"{} {}", shapeLabel(feature.shape, lang), ordinals_[index]);
    p.text(name, c.name.x, textY, c.name.w, f.step, named ? pal.text : pal.faint, Align::left, textSize, false);
    const bool pointLike = feature.shape == Shape::waypoint || feature.shape == Shape::point;
    if (c.points.shown && feature.vertices && !pointLike)
        p.text(countText(feature.vertices, lang), c.points.x, textY, c.points.w, f.step, pal.faint, Align::right, textSize * .92f, false);
    if (c.length.shown && feature.meters > 0)
        p.text(distanceText(feature.meters, lang), c.length.x, textY, c.length.w, f.step, pal.text, Align::right, textSize * .92f, false);
}

void Geo::header(Painter& p, const Frame& f, const Document& doc) const {
    const auto& pal = p.pal;
    const auto side = static_cast<float>(f.side);
    p.fill(0, 0, side, f.head, pal.band);
    // A track with its two ends for a logo.
    const float g = std::round(f.head * .56f), gx = f.margin, gy = std::round((f.head - g) / 2);
    p.rounded(gx, gy, gx + g, gy + g, g * .2f, mapBackground(pal.light));
    const std::array<std::pair<float, float>, 4> path{{{.18f, .74f}, {.4f, .36f}, {.62f, .62f}, {.82f, .26f}}};
    for (size_t i = 0; i + 1 < path.size(); ++i)
        p.line(gx + g * path[i].first, gy + g * path[i].second, gx + g * path[i + 1].first, gy + g * path[i + 1].second, pal.accent, std::max(1.6f, g * .12f));
    const float dot = std::max(1.8f, g * .11f);
    const auto mark = [&](const std::pair<float, float>& at, UINT color) {
        const float cx = gx + g * at.first, cy = gy + g * at.second;
        p.rounded(cx - dot, cy - dot, cx + dot, cy + dot, dot, color);
    };
    mark(path.front(), kStartColor);
    mark(path.back(), kEndColor);

    const float x = gx + g + f.margin * .8f, size = f.font * 1.1f;
    const auto right = headline(doc.language);
    const float rightWidth = std::min(Painter::proportional(right, f.font * .9f) + 4, (side - x) * .45f);
    p.text(title(doc), x, (f.head - size * 1.36f) / 2, side - x - rightWidth - f.margin * 2, f.head, pal.text, Align::left, size, true);
    p.text(right, side - f.margin - rightWidth, (f.head - f.font * .9f * 1.36f) / 2, rightWidth, f.head, pal.faint, Align::right, f.font * .9f, false);
}

void Geo::tiles(Painter& p, const Frame& f, const Document& doc) const {
    if (f.tilesBottom <= f.tilesTop) return;
    const auto list = tilesOf(doc.language);
    if (list.empty()) return;
    const auto& pal = p.pal;
    const auto count = static_cast<float>(list.size());
    const float gap = f.margin * .7f, w = (f.map.w() - gap * (count - 1)) / count, h = f.tilesBottom - f.tilesTop;
    for (size_t i = 0; i < list.size(); ++i) {
        const float x = f.margin + static_cast<float>(i) * (w + gap);
        p.rounded(x, f.tilesTop, x + w, f.tilesBottom, 4, pal.panel);
        const float size = f.font * 1.22f;
        p.text(list[i].value, x + f.margin * .8f, f.tilesTop + h * .08f, w - f.margin * 1.4f, h, pal.text, Align::left, size, true);
        p.text(list[i].label, x + f.margin * .8f, f.tilesTop + h * .08f + size * 1.4f, w - f.margin * 1.4f, h, pal.faint, Align::left, f.font * .78f);
    }
}

void Geo::info(Painter& p, const Frame& f, const Document& doc) const {
    if (!d_->bounds.valid) return;
    const auto& lang = doc.language;
    const auto& pal = p.pal;
    const float size = f.font * .9f, y = f.infoTop + (f.step - size * 1.36f) / 2;
    float reach = f.map.w();
    if (d_->truncated) {
        const auto partial = lang.text(L"Partial");
        const float w = Painter::proportional(partial, size, true) + 4;
        p.text(partial, f.map.r - w, y, w, f.step, pal.warn, Align::right, size, true);
        reach -= w + f.margin;
    }
    p.text(std::format(L"{}: {}", lang.text(L"Bounding box"), boundsText(d_->bounds, lang)), f.margin, y, reach, f.step, pal.faint, Align::left, size, false);
}

// The whole square is the map: the thumbnail, and the preview of a tiny frame.
Bitmap Geo::mapCard(const Document& doc, UINT side, bool light) {
    Canvas canvas(side);
    const auto S = static_cast<float>(side);
    const float unit = std::clamp(S * .042f, 7.f, 16.f);
    Painter p(canvas, unit, light, doc.language);
    const auto& pal = p.pal;
    const Rect rect{0, 0, S, S};
    MapStyle style;
    style.unit = unit;
    style.labels = false;
    style.scale = S >= 160;
    style.north = S >= 128;
    style.language = doc.language;
    drawMap(p, *d_, fit(*d_, rect, std::max(paddingFor(rect), S * .12f)), style);
    if (S >= 128) {
        const auto& lang = doc.language;
        std::vector<std::wstring> chips;
        if (d_->format == Format::gpx) {
            if (d_->meters > 0) chips.push_back(distanceText(d_->meters, lang));
            if (d_->hasTime()) chips.push_back(durationText(d_->duration(), lang));
            if (chips.empty()) chips.push_back(headline(lang));
        } else {
            chips.push_back(headline(lang));
            if (d_->meters > 0) chips.push_back(distanceText(d_->meters, lang));
        }
        const float m = std::round(S * .035f), h = std::round(S * .075f), size = S * .045f;
        float x = m;
        for (const auto& label : chips) {
            const float w = Painter::proportional(label, size, true) + size * 1.2f;
            if (x + w > S * .62f) break;
            x += p.chip(label, x, m, h, pal.band, pal.text, size) + m * .5f;
        }
    }
    return canvas.finish();
}

Bitmap Geo::thumbnail(const Document& doc, UINT side) {
    auto bitmap = mapCard(doc, side, lightTheme());
    stampBadge(bitmap, doc);
    return bitmap;
}

// The part of the page that does not move while the list scrolls: header, map, figures, bounds.
Bitmap Geo::renderTop(const Document& doc, UINT side, bool light) {
    const auto f = frameFor(side);
    Canvas canvas(side);
    Painter p(canvas, f.font, light, doc.language);
    p.fill(0, 0, static_cast<float>(side), static_cast<float>(side), p.pal.background);
    header(p, f, doc);
    MapStyle style;
    style.unit = f.font;
    style.language = doc.language;
    drawMap(p, *d_, viewFor(*d_, f.map), style);
    tiles(p, f, doc);
    info(p, f, doc);
    return canvas.finish();
}

std::shared_ptr<const Bitmap> Geo::top(const Document& doc, UINT side, bool light) {
    std::lock_guard lock(mutex_);
    const bool french = doc.language.french();
    if (!cached_.bitmap || cached_.side != side || cached_.light != light || cached_.french != french)
        cached_ = {side, light, french, std::make_shared<const Bitmap>(renderTop(doc, side, light))};
    return cached_.bitmap;
}

PreviewPage Geo::page(const Document& doc, UINT side, size_t first) {
    const auto f = frameFor(side);
    const bool light = lightTheme();
    if (f.compact) return PreviewPage{mapCard(doc, side, light), 0, 0, 0};
    const auto fixed = top(doc, side, light);
    const size_t count = d_->features.size() + (hidden() ? 1 : 0);
    const size_t base = std::min(first, count > f.capacity ? count - f.capacity : 0);
    const size_t visible = std::min(f.capacity, count - base);
    Canvas canvas(side);
    Painter p(canvas, f.font, light, doc.language);
    wil::com_ptr<ID2D1Bitmap> image;
    THROW_IF_FAILED(canvas.target->CreateBitmap(D2D1::SizeU(fixed->width, fixed->height), fixed->bits, fixed->width * 4,
                                                D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                                image.put()));
    canvas.target->DrawBitmap(image.get(), D2D1::RectF(0, 0, static_cast<float>(fixed->width), static_cast<float>(fixed->height)), 1.f,
                              D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    const auto c = columns(f);
    for (size_t k = 0; k < visible; ++k) {
        const size_t index = base + k;
        const float y = f.rowsTop + static_cast<float>(k) * f.step;
        if (index < d_->features.size()) row(p, f, c, index, y, doc);
        else
            p.text(std::format(L"\u2026 {} {}", countText(hidden(), doc.language), doc.language.text(L"more items")), f.margin,
                   y + (f.step - f.font * 1.36f) / 2, f.map.w(), f.step, p.pal.faint);
    }
    flow::Layout scroll;
    scroll.side = side;
    scroll.top = f.rowsTop;
    scroll.margin = f.margin;
    flow::drawScrollThumb(p, scroll, base, visible, count);
    return PreviewPage{canvas.finish(), base, visible, count > visible ? count : 0};
}

Properties Geo::properties(const Document& doc) {
    const auto& lang = doc.language;
    const Data& d = *d_;
    Properties out;
    out.vertices = d.counts.vertices + d.counts.points + d.counts.waypoints;
    const auto add = [&](std::wstring_view key, std::wstring value) { out.details.emplace_back(std::wstring(lang.text(key)), std::move(value)); };
    if (d.format == Format::gpx) {
        add(L"Tracks", countText(d.counts.tracks, lang));
        if (d.counts.segments) add(L"Segments", countText(d.counts.segments, lang));
        if (d.counts.routes) add(L"Routes", countText(d.counts.routes, lang));
        add(L"Waypoints", countText(d.counts.waypoints, lang));
        add(L"Points", countText(d.counts.vertices, lang));
    } else {
        add(L"Features", countText(d.counts.features, lang));
        add(L"Points", countText(d.counts.points, lang));
        add(L"Lines", countText(d.counts.lines, lang));
        add(L"Polygons", countText(d.counts.polygons, lang));
    }
    if (d.meters > 0) add(L"Distance", preciseDistance(d.meters, lang));
    if (d.hasElevation()) {
        if (d.format == Format::gpx || d.gain > 0 || d.loss > 0) {
            add(L"Elevation gain", climbText(d.gain, L'+', lang));
            add(L"Elevation loss", climbText(d.loss, L'-', lang));
        }
        add(L"Minimum elevation", decimal(d.minEle, 0, lang) + L" m");
        add(L"Maximum elevation", decimal(d.maxEle, 0, lang) + L" m");
    }
    if (d.hasTime()) {
        add(L"Duration", durationText(d.duration(), lang));
        if (d.speed() > 0) add(L"Average speed", speedText(d.speed(), lang));
        add(L"Start time", timeText(d.firstTime));
    }
    if (d.bounds.valid) add(L"Bounding box", boundsText(d.bounds, lang));
    if (!d.creator.empty()) add(L"Creator", d.creator);
    if (!d.author.empty()) add(L"Author", d.author);
    if (d.counts.invalid) add(L"Invalid points", countText(d.counts.invalid, lang));
    if (d.truncated) add(L"Truncated at", sizeText(d.consumed, lang));

    // What Explorer shows in its Comment column: the title, then the figures.
    std::wstring comment = d.title;
    const auto join = [&](const std::wstring& part) {
        if (part.empty()) return;
        if (!comment.empty()) comment += L" | ";
        comment += part;
    };
    if (d.format == Format::gpx) {
        if (d.meters > 0) join(distanceText(d.meters, lang));
        if (d.hasTime()) join(durationText(d.duration(), lang));
        if (d.hasElevation() && d.gain > 0) join(climbText(d.gain, L'+', lang));
        if (comment.size() == d.title.size()) join(headline(lang));   // waypoints only: say how many
    } else {
        join(headline(lang));
        if (d.meters > 0) join(distanceText(d.meters, lang));
    }
    out.comment = std::move(comment);
    return out;
}

Result<ModelPtr> modelFrom(Result<std::shared_ptr<Data>> data) {
    if (!data) return std::unexpected(data.error());
    return ModelPtr(std::make_shared<Geo>(std::move(*data)));
}
}

Result<ModelPtr> openGeoJson(Buffer text) { return modelFrom(geo::readGeoJson(chars(text))); }

Result<ModelPtr> openGpx(const Document& doc) {
    if (!doc.stream) return fail("Missing stream", E_POINTER);
    return modelFrom(geo::readGpx(*doc.stream));
}

Result<ModelPtr> openKml(const Document& doc) {
    if (!doc.stream) return fail("Missing stream", E_POINTER);
    return modelFrom(geo::readKml(*doc.stream));
}
}
