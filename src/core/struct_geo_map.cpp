#include "struct_geo.h"
#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>

namespace eve::structured::geo {
namespace {
constexpr double kPi = std::numbers::pi;
constexpr double kMaxLatitude = 85.0511287798066;
constexpr double kEquator = 40075016.686;   // metres around the Earth at the equator
constexpr double kMinSpan = 6.0e-6;         // world units (about 240 m): a lone point still gets a scale
constexpr size_t kBuckets = 48;             // colours of a track gradient
constexpr size_t kDrawnVertices = 250'000;  // beyond this the vertices are skipped evenly before being projected
constexpr UINT kPalette[]{0x2f7df6, 0xf2711c, 0x0ea5a5, 0x9b51e0, 0xe0457b, 0xc99a06, 0x5c6bc0, 0x6fae2b, 0x00a3d9, 0x8d6e63};

double mercator(double lat) noexcept {
    const double phi = std::clamp(lat, -kMaxLatitude, kMaxLatitude) * kPi / 180.0;
    return 0.5 - std::log(std::tan(kPi / 4.0 + phi / 2.0)) / (2.0 * kPi);
}
double latitudeOf(double y) noexcept { return std::atan(std::sinh(kPi * (1.0 - 2.0 * y))) * 180.0 / kPi; }

// 1, 2, 5 times a power of ten: the nearest one, or the largest one not above `value`.
double nice(double value, bool below) noexcept {
    if (!(value > 0) || !std::isfinite(value)) return 1.0;
    const double e = std::pow(10.0, std::floor(std::log10(value)));
    const double m = value / e;
    if (below) return (m >= 5 ? 5.0 : m >= 2 ? 2.0 : 1.0) * e;
    return (m < 1.5 ? 1.0 : m < 3.5 ? 2.0 : m < 7.5 ? 5.0 : 10.0) * e;
}

std::wstring trimmed(double value, Language language) {
    auto text = std::format(L"{:.3f}", value);
    while (text.back() == L'0') text.pop_back();
    if (text.back() == L'.') text.pop_back();
    if (language.french()) std::ranges::replace(text, L'.', L',');
    return text;
}

// A path geometry being written: one per colour, so that a whole track is stroked with a few calls.
struct Layer {
    wil::com_ptr<ID2D1PathGeometry> geometry;
    wil::com_ptr<ID2D1GeometrySink> sink;
    bool open = false;

    [[nodiscard]] bool used() const noexcept { return geometry != nullptr; }
    void begin(ID2D1Factory* factory, D2D1_POINT_2F at, bool filled) {
        if (!sink) {
            THROW_IF_FAILED(factory->CreatePathGeometry(geometry.put()));
            THROW_IF_FAILED(geometry->Open(sink.put()));
            sink->SetFillMode(D2D1_FILL_MODE_ALTERNATE);
        }
        sink->BeginFigure(at, filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
        open = true;
    }
    void end(bool closed) {
        if (!open) return;
        sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
        open = false;
    }
    void close() {
        if (!sink) return;
        end(false);
        THROW_IF_FAILED(sink->Close());
        sink.reset();
    }
};

class Drawer {
public:
    Drawer(Painter& painter, const Data& data, const View& view, const MapStyle& style)
        : p_(painter), d_(data), v_(view), s_(style), r_(view.rect), pal_(painter.pal), factory_(painter.canvas.factory.get()),
          unit_(std::max(7.f, style.unit)) {}
    void run();

private:
    struct Dot {
        float x, y;
        uint32_t feature;
    };
    static constexpr size_t kNone = ~size_t{0};

    Painter& p_;
    const Data& d_;
    const View& v_;
    const MapStyle& s_;
    const Rect r_;
    const Palette& pal_;
    ID2D1Factory* factory_;
    float unit_;
    std::vector<D2D1_POINT_2F> points_;
    std::vector<float> params_;

    [[nodiscard]] bool hasGeometry() const noexcept { return !d_.vertices.empty() || !d_.points.empty(); }
    [[nodiscard]] bool gradient() const noexcept { return d_.gradient != Gradient::none && (d_.format == Format::gpx || d_.lineParts <= 8); }
    [[nodiscard]] float unwrappedX(double lon) const noexcept {
        return static_cast<float>(r_.l + ((lon + 180.0) / 360.0 - v_.left) * v_.scale);
    }
    [[nodiscard]] bool inside(float x, float y, float slack = 0) const noexcept {
        return x >= r_.l - slack && x <= r_.r + slack && y >= r_.t - slack && y <= r_.b + slack;
    }
    [[nodiscard]] double param(const Vertex& v, double carry) const noexcept;
    void project(const Part& part, bool withParam);
    void disc(float x, float y, float radius, UINT fill, float alpha = 1.f, UINT ring = 0xffffff, float ringWidth = 1.2f);
    void graticule();
    void polygons();
    void lines();
    void points();
    void markers();
    void scaleBar();
    void northArrow();
    void placeholder();
};

double Drawer::param(const Vertex& v, double carry) const noexcept {
    if (d_.gradient == Gradient::time) {
        if (!std::isfinite(v.t)) return carry;
        return std::clamp((static_cast<double>(v.t) + d_.timeOrigin - d_.firstTime) / (d_.lastTime - d_.firstTime), 0.0, 1.0);
    }
    if (!std::isfinite(v.ele)) return carry;
    return std::clamp((static_cast<double>(v.ele) - d_.minEle) / (d_.maxEle - d_.minEle), 0.0, 1.0);
}

// Projects a part into points_ (and params_), skipping the vertices within a fraction of a pixel of the last one kept;
// the last vertex of the part always stays.
void Drawer::project(const Part& part, bool withParam) {
    points_.clear();
    params_.clear();
    const size_t stride = std::max<size_t>(1, d_.vertices.size() / kDrawnVertices);
    double carry = 0;
    const auto take = [&](size_t i, bool force) {
        const Vertex& v = d_.vertices[i];
        const float x = v_.x(v.lon), y = v_.y(v.lat);
        if (withParam) carry = param(v, carry);
        if (!std::isfinite(x) || !std::isfinite(y)) return;
        if (!points_.empty() && !force) {
            const float dx = x - points_.back().x, dy = y - points_.back().y;
            if (dx * dx + dy * dy < 0.36f) return;
        }
        points_.push_back({x, y});
        if (withParam) params_.push_back(static_cast<float>(carry));
    };
    for (size_t i = part.begin; i < part.end; i += stride) take(i, i + 1 == part.end);
    if ((part.end - 1 - part.begin) % stride != 0) take(part.end - 1, true);
}

void Drawer::disc(float x, float y, float radius, UINT fill, float alpha, UINT ring, float ringWidth) {
    auto* target = p_.canvas.target.get();
    const auto ellipse = D2D1::Ellipse(D2D1::Point2F(x, y), radius, radius);
    target->FillEllipse(ellipse, p_.brush(fill, alpha));
    if (ringWidth > 0) target->DrawEllipse(ellipse, p_.brush(ring), ringWidth);
}

// ---- graticule ---------------------------------------------------------------------------------------------------
void Drawer::graticule() {
    const double perDegree = v_.scale / 360.0;
    if (!(perDegree > 0) || !std::isfinite(perDegree)) return;
    const double target = std::max(44.0, std::min<double>(r_.w(), r_.h()) / 4.5);
    const double step = std::min(90.0, nice(target / perDegree, false));
    if (step < 1e-7) return;
    const int digits = std::clamp(static_cast<int>(std::ceil(-std::log10(step) - 1e-9)), 0, 7);
    // A map of the whole world has nothing to grid beyond the date line.
    const bool world = d_.bounds.valid && d_.bounds.east - d_.bounds.west > 300.0;
    const double lonMin = world ? std::max(v_.lonAt(r_.l), d_.bounds.west) : v_.lonAt(r_.l);
    const double lonMax = world ? std::min(v_.lonAt(r_.r), d_.bounds.east) : v_.lonAt(r_.r);
    const float gridLeft = world ? std::max(r_.l, unwrappedX(lonMin)) : r_.l, gridRight = world ? std::min(r_.r, unwrappedX(lonMax)) : r_.r;
    const double latTop = std::min(v_.latAt(r_.t), kMaxLatitude), latBottom = std::max(v_.latAt(r_.b), -kMaxLatitude);
    const auto lon0 = static_cast<long long>(std::ceil(lonMin / step)), lon1 = static_cast<long long>(std::floor(lonMax / step));
    const auto lat0 = static_cast<long long>(std::ceil(latBottom / step)), lat1 = static_cast<long long>(std::floor(latTop / step));
    if (lon1 - lon0 > 80 || lat1 - lat0 > 80) return;

    const float size = unit_ * .7f, lineHeight = size * 1.36f;
    const auto& language = s_.language;
    const auto half = [](float v) { return std::floor(v) + .5f; };
    const float ink = pal_.light ? .1f : .09f;
    for (auto k = lon0; k <= lon1; ++k) {
        const float x = half(unwrappedX(static_cast<double>(k) * step));
        p_.line(x, r_.t, x, r_.b, pal_.text, 1.f, ink);
    }
    for (auto k = lat0; k <= lat1; ++k) {
        const float y = half(v_.y(static_cast<double>(k) * step));
        p_.line(gridLeft, y, gridRight, y, pal_.text, 1.f, ink);
    }
    if (!s_.labels) return;

    // Longitudes along the top edge, latitudes along the left edge, clear of the scale bar and the north arrow.
    float lastRight = r_.l;
    const float reserveRight = s_.north ? unit_ * 3.f : 0.f;
    for (auto k = lon0; k <= lon1; ++k) {
        double value = static_cast<double>(k) * step;
        if (value > 180.0) value -= 360.0;
        if (value < -180.0) value += 360.0;
        const auto label = std::format(L"{}\u00b0{}", decimal(std::fabs(value), digits, language),
                                       value < 0 ? (language.french() ? L"O" : L"W") : value > 0 && value < 180 ? L"E" : L"");
        const float x = unwrappedX(static_cast<double>(k) * step) + 3, w = Painter::proportional(label, size) + 2;
        if (x < lastRight + 6 || x + w > r_.r - reserveRight) continue;
        p_.text(label, x, r_.t + 2, w, lineHeight, pal_.faint, Align::left, size, false, false);
        lastRight = x + w;
    }
    float lastBottom = r_.t + lineHeight + 4;
    const float limit = r_.b - (s_.scale ? unit_ * 5.6f : unit_ * 1.f);
    for (auto k = lat1; k >= lat0; --k) {
        const double value = static_cast<double>(k) * step;
        const float y = v_.y(value), top = y - lineHeight - 1;
        if (top < lastBottom + 2 || y > limit) continue;
        const auto label = std::format(L"{}\u00b0{}", decimal(std::fabs(value), digits, language), value < 0 ? L"S" : value > 0 ? L"N" : L"");
        p_.text(label, r_.l + 3, top, Painter::proportional(label, size) + 2, lineHeight, pal_.faint, Align::left, size, false, false);
        lastBottom = y;
    }
}

// ---- polygons ----------------------------------------------------------------------------------------------------
void Drawer::polygons() {
    if (d_.counts.polygons == 0) return;
    Layer layers[std::size(kPalette)];
    for (const auto& part : d_.parts) {
        if (!part.ring) continue;
        project(part, false);
        if (points_.size() < 3) continue;
        float west = points_[0].x, east = west, north = points_[0].y, south = north;
        for (const auto& q : points_) {
            west = std::min(west, q.x);
            east = std::max(east, q.x);
            north = std::min(north, q.y);
            south = std::max(south, q.y);
        }
        if (east - west < .75f && south - north < .75f) continue;   // smaller than a pixel
        if (east < r_.l || west > r_.r || south < r_.t || north > r_.b) continue;
        auto& layer = layers[part.feature % std::size(kPalette)];
        layer.begin(factory_, points_.front(), true);
        layer.sink->AddLines(points_.data() + 1, static_cast<UINT32>(points_.size() - 1));
        layer.end(true);
    }
    for (size_t i = 0; i < std::size(layers); ++i) {
        auto& layer = layers[i];
        if (!layer.used()) continue;
        layer.close();
        auto* target = p_.canvas.target.get();
        target->FillGeometry(layer.geometry.get(), p_.brush(kPalette[i], pal_.light ? .26f : .3f));
        target->DrawGeometry(layer.geometry.get(), p_.brush(kPalette[i], .95f), std::max(1.f, unit_ * .1f));
    }
}

// ---- lines -------------------------------------------------------------------------------------------------------
void Drawer::lines() {
    if (d_.lineParts == 0) return;
    const bool colored = gradient();
    const float base = std::clamp(unit_ * .17f, 1.4f, 3.4f);
    const float width = d_.lineParts > 20000 ? std::max(1.f, base * .55f) : d_.lineParts > 1000 ? base * .75f : base;
    const float casing = width + std::max(1.6f, unit_ * .13f);
    auto* target = p_.canvas.target.get();
    wil::com_ptr<ID2D1StrokeStyle> stroke;
    THROW_IF_FAILED(factory_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                                            D2D1_LINE_JOIN_ROUND, 4.f),
                                                nullptr, 0, stroke.put()));
    Layer halo;
    std::vector<Layer> layers(colored ? kBuckets : std::size(kPalette));
    std::vector<Dot> singles;
    for (const auto& part : d_.parts) {
        if (part.ring) continue;
        project(part, colored);
        const size_t n = points_.size();
        if (n == 0) continue;
        float west = points_[0].x, east = west, north = points_[0].y, south = north;
        for (const auto& q : points_) {
            west = std::min(west, q.x);
            east = std::max(east, q.x);
            north = std::min(north, q.y);
            south = std::max(south, q.y);
        }
        if (n == 1 || (east - west < .5f && south - north < .5f)) {
            singles.push_back({points_[0].x, points_[0].y, part.feature});
            continue;
        }
        halo.begin(factory_, points_[0], false);
        halo.sink->AddLines(points_.data() + 1, static_cast<UINT32>(n - 1));
        halo.end(false);
        size_t current = kNone;
        for (size_t k = 1; k < n; ++k) {
            size_t bucket = part.feature % std::size(kPalette);
            if (colored) bucket = std::min<size_t>(kBuckets - 1, static_cast<size_t>((params_[k - 1] + params_[k]) * .5f * static_cast<float>(kBuckets)));
            if (bucket != current) {
                if (current != kNone) layers[current].end(false);
                current = bucket;
                layers[current].begin(factory_, points_[k - 1], false);
            }
            layers[current].sink->AddLine(points_[k]);
        }
        if (current != kNone) layers[current].end(false);
    }
    halo.close();
    if (halo.used()) target->DrawGeometry(halo.geometry.get(), p_.brush(pal_.light ? 0x1b2533 : 0x05080c, pal_.light ? .5f : .6f), casing, stroke.get());
    for (size_t i = 0; i < layers.size(); ++i) {
        auto& layer = layers[i];
        if (!layer.used()) continue;
        layer.close();
        const UINT color = colored ? ramp((static_cast<double>(i) + .5) / static_cast<double>(kBuckets)) : kPalette[i];
        target->DrawGeometry(layer.geometry.get(), p_.brush(color), width, stroke.get());
    }
    for (const auto& dot : singles)
        disc(dot.x, dot.y, casing / 2 + .4f, colored ? ramp(.5) : featureColor(dot.feature), 1.f, pal_.light ? 0x1b2533 : 0x05080c, 1.f);
}

// ---- points ------------------------------------------------------------------------------------------------------
void Drawer::points() {
    if (d_.points.empty()) return;
    const bool waypoints = d_.format == Format::gpx;
    std::vector<Dot> shown;
    for (const auto& q : d_.points) {
        const float x = v_.x(q.lon), y = v_.y(q.lat);
        if (std::isfinite(x) && std::isfinite(y) && inside(x, y, 2.f)) shown.push_back({x, y, q.feature});
    }
    if (shown.empty()) return;
    // Waypoints and points shrink as they crowd, so that a route among them stays visible.
    const float crowd = std::clamp(1.f - static_cast<float>(shown.size() - std::min<size_t>(shown.size(), 30)) / 360.f, .6f, 1.f);
    const float radius = std::clamp(unit_ * .3f, 2.2f, 6.f) * crowd;
    const UINT ring = pal_.light ? 0xffffff : 0x10151c;
    if (shown.size() <= 200) {
        for (const auto& dot : shown) disc(dot.x, dot.y, radius, waypoints ? kWaypointColor : featureColor(dot.feature), 1.f, ring, 1.3f * crowd);
        return;
    }
    // Too many to read: a grid of counts.
    const float cell = std::max(unit_ * 2.6f, 18.f);
    const auto columns = static_cast<size_t>(std::ceil(r_.w() / cell)) + 1, rows = static_cast<size_t>(std::ceil(r_.h() / cell)) + 1;
    struct Cell {
        uint32_t count = 0;
        double x = 0, y = 0;
    };
    std::vector<Cell> grid(columns * rows);
    for (const auto& dot : shown) {
        const auto column = std::min(columns - 1, static_cast<size_t>(std::max(0.f, (dot.x - r_.l) / cell)));
        const auto row = std::min(rows - 1, static_cast<size_t>(std::max(0.f, (dot.y - r_.t) / cell)));
        auto& c = grid[row * columns + column];
        ++c.count;
        c.x += dot.x;
        c.y += dot.y;
    }
    const float size = unit_ * .72f;
    for (const auto& c : grid) {
        if (!c.count) continue;
        const auto x = static_cast<float>(c.x / c.count), y = static_cast<float>(c.y / c.count);
        if (c.count == 1) {
            disc(x, y, std::clamp(unit_ * .3f, 2.2f, 6.f) * .8f, pal_.accent, 1.f, ring, 1.f);
            continue;
        }
        const float big = std::min(cell * .5f, unit_ * .7f + unit_ * .22f * std::log2(static_cast<float>(c.count)));
        disc(x, y, big, pal_.accent, .88f, ring, 1.3f);
        if (big >= size * .95f) {
            const auto label = countText(c.count, s_.language);
            p_.text(label, x - big, y - size * .68f, big * 2, size * 1.4f, 0xffffff, Align::center, size, true, false);
        }
    }
}

// ---- start and end -----------------------------------------------------------------------------------------------
void Drawer::markers() {
    if (d_.lineParts == 0 || (d_.format != Format::gpx && d_.lineParts != 1)) return;
    const Part* first = nullptr;
    const Part* last = nullptr;
    for (const auto& part : d_.parts) {
        if (part.ring) continue;
        if (!first) first = &part;
        last = &part;
    }
    if (!first || !last) return;
    const Vertex& a = d_.vertices[first->begin];
    const Vertex& b = d_.vertices[last->end - 1];
    const float ax = v_.x(a.lon), ay = v_.y(a.lat), bx = v_.x(b.lon), by = v_.y(b.lat);
    const float radius = std::clamp(unit_ * .5f, 3.5f, 9.f);
    const float gap = std::hypot(ax - bx, ay - by);
    if (!std::isfinite(gap)) return;
    // A loop: the end is drawn whole and the start as a dot inside it.
    disc(bx, by, radius, kEndColor, 1.f, 0xffffff, std::max(1.4f, radius * .3f));
    disc(ax, ay, gap < radius * 1.5f ? radius * .55f : radius, kStartColor, 1.f, 0xffffff, gap < radius * 1.5f ? 0.f : std::max(1.4f, radius * .3f));
}

// ---- scale bar and north arrow -----------------------------------------------------------------------------------
void Drawer::scaleBar() {
    const double mpp = v_.metersPerPixel();
    if (!(mpp > 0) || !std::isfinite(mpp)) return;
    const auto& language = s_.language;
    const float reach = std::clamp(r_.w() * .26f, unit_ * 3.5f, unit_ * 9.f);
    struct Bar {
        float pixels;
        std::wstring label;
    };
    std::vector<Bar> bars;
    const double meters = nice(reach * mpp, true);
    bars.push_back({static_cast<float>(meters / mpp),
                    meters >= 1000 ? trimmed(meters / 1000, language) + L" km" : trimmed(meters, language) + L" m"});
    if (!language.french() && r_.h() >= unit_ * 16) {
        const double feet = reach * mpp * 3.280839895, miles = reach * mpp / 1609.344;
        if (feet < 1000) {
            const double f = nice(feet, true);
            bars.push_back({static_cast<float>(f / 3.280839895 / mpp), trimmed(f, language) + L" ft"});
        } else {
            const double m = nice(miles, true);
            bars.push_back({static_cast<float>(m * 1609.344 / mpp), trimmed(m, language) + L" mi"});
        }
    }
    const float size = unit_ * .72f, lineHeight = size * 1.36f, tick = unit_ * .45f, pad = unit_ * .45f;
    float width = 0;
    for (const auto& bar : bars) width = std::max({width, bar.pixels, Painter::proportional(bar.label, size) + 2});
    const float height = static_cast<float>(bars.size()) * (lineHeight + tick + 3) + pad;
    const float left = r_.l + unit_ * .7f, bottom = r_.b - unit_ * .7f;
    p_.rounded(left - pad, bottom - height - pad * .4f, left + width + pad, bottom + pad, 3.f, pal_.light ? 0xf4f6f0 : 0x141a17, .78f);
    float y = bottom - height + pad * .5f;
    for (const auto& bar : bars) {
        p_.text(bar.label, left, y, width + 2, lineHeight, pal_.text, Align::left, size, false, false);
        const float base = y + lineHeight + tick + 1;
        p_.line(left, base, left + bar.pixels, base, pal_.text, 1.6f, .9f);
        p_.line(left, base - tick, left, base, pal_.text, 1.6f, .9f);
        p_.line(left + bar.pixels, base - tick, left + bar.pixels, base, pal_.text, 1.6f, .9f);
        y += lineHeight + tick + 3;
    }
}

void Drawer::northArrow() {
    const float cx = r_.r - unit_ * 1.5f, cy = r_.t + unit_ * 2.15f, h = unit_ * 1.5f, w = unit_ * .9f;
    if (cx - w < r_.l || cy + h > r_.b) return;
    p_.rounded(cx - unit_ * 1.05f, cy - unit_ * 1.75f, cx + unit_ * 1.05f, cy + unit_ * 1.35f, unit_ * .5f, pal_.light ? 0xf4f6f0 : 0x141a17, .78f);
    auto* target = p_.canvas.target.get();
    const auto shape = [&](std::initializer_list<D2D1_POINT_2F> corners, UINT color, float alpha) {
        wil::com_ptr<ID2D1PathGeometry> geometry;
        THROW_IF_FAILED(factory_->CreatePathGeometry(geometry.put()));
        wil::com_ptr<ID2D1GeometrySink> sink;
        THROW_IF_FAILED(geometry->Open(sink.put()));
        bool first = true;
        for (const auto& corner : corners) {
            if (first) sink->BeginFigure(corner, D2D1_FIGURE_BEGIN_FILLED);
            else sink->AddLine(corner);
            first = false;
        }
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        THROW_IF_FAILED(sink->Close());
        target->FillGeometry(geometry.get(), p_.brush(color, alpha));
    };
    shape({{cx, cy - h / 2}, {cx - w / 2, cy + h / 2}, {cx, cy + h * .22f}}, pal_.text, .92f);
    shape({{cx, cy - h / 2}, {cx + w / 2, cy + h / 2}, {cx, cy + h * .22f}}, pal_.faint, .8f);
    const float size = unit_ * .75f;
    p_.text(L"N", cx - unit_, cy - unit_ * 1.62f, unit_ * 2, size * 1.4f, pal_.text, Align::center, size, true, false);
}

void Drawer::placeholder() {
    const float size = unit_ * 1.1f;
    p_.text(s_.language.text(L"No geometry"), r_.l, (r_.t + r_.b) / 2 - size, r_.w(), size * 2, pal_.faint, Align::center, size, false, false);
}

void Drawer::run() {
    p_.clipTo(r_.l, r_.t, r_.r, r_.b);
    p_.fill(r_.l, r_.t, r_.r, r_.b, mapBackground(pal_.light));
    if (s_.grid) graticule();
    polygons();
    lines();
    points();
    if (s_.markers) markers();
    if (!hasGeometry()) placeholder();
    if (s_.north) northArrow();
    if (s_.scale && hasGeometry()) scaleBar();
    p_.frame(r_.l + .5f, r_.t + .5f, r_.r - .5f, r_.b - .5f, pal_.rule, 1.f, .9f);
    p_.unclip();
}
}

// ---- projection ------------------------------------------------------------------------------------------------
double View::worldX(double lon) const noexcept { return ((lon < origin ? lon + 360.0 : lon) + 180.0) / 360.0; }
float View::x(double lon) const noexcept { return static_cast<float>(rect.l + (worldX(lon) - left) * scale); }
float View::y(double lat) const noexcept { return static_cast<float>(rect.t + (mercator(lat) - top) * scale); }
double View::lonAt(double px) const noexcept { return (left + (px - rect.l) / scale) * 360.0 - 180.0; }
double View::latAt(double py) const noexcept { return latitudeOf(top + (py - rect.t) / scale); }
double View::metersPerPixel() const noexcept { return kEquator * std::cos(centerLat * kPi / 180.0) / scale; }

float paddingFor(const Rect& rect) noexcept { return std::max(6.f, std::min(rect.w(), rect.h()) * .08f); }

View fit(const Data& data, const Rect& rect, float padding) {
    View v;
    v.rect = rect;
    Bounds b = data.bounds;
    v.origin = data.origin;
    if (!b.valid) {   // no geometry: the inhabited world
        b = {-180.0, -58.0, 180.0, 80.0, true};
        v.origin = -180.0;
    }
    const double x0 = (b.west + 180.0) / 360.0, x1 = (b.east + 180.0) / 360.0;
    const double y0 = mercator(b.north), y1 = mercator(b.south);
    const double spanX = std::max(x1 - x0, kMinSpan), spanY = std::max(y1 - y0, kMinSpan);
    const double roomX = std::max(1.f, rect.w() - 2 * padding), roomY = std::max(1.f, rect.h() - 2 * padding);
    v.scale = std::min(roomX / spanX, roomY / spanY);
    const double cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
    v.left = cx - rect.w() / (2.0 * v.scale);
    v.top = cy - rect.h() / (2.0 * v.scale);
    v.centerLat = latitudeOf(cy);
    return v;
}

UINT featureColor(size_t feature) noexcept { return kPalette[feature % std::size(kPalette)]; }
UINT mapBackground(bool light) noexcept { return light ? 0xe8ece4 : 0x1c2420; }

void drawMap(Painter& painter, const Data& data, const View& view, const MapStyle& style) { Drawer(painter, data, view, style).run(); }
}
