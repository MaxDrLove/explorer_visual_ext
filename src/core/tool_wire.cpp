#include "tool_wire.h"
#if ENABLE_EXTRA_3D
#include <array>

namespace eve::tool {
namespace {
constexpr double kSqrt2 = 1.4142135623730951, kSqrt6 = 2.449489742783178;

constexpr uint32_t div255(uint32_t x) noexcept { return (x + 128 + ((x + 128) >> 8)) >> 8; }

// Liang-Barsky clipping of the segment to [xmin, xmax] x [ymin, ymax].
bool clip(double& x0, double& y0, double& x1, double& y1, double xmin, double ymin, double xmax, double ymax) noexcept {
    const double dx = x1 - x0, dy = y1 - y0;
    double t0 = 0, t1 = 1;
    auto inside = [&](double p, double q) {
        if (p == 0) return q >= 0;
        const double r = q / p;
        if (p < 0) {
            if (r > t1) return false;
            t0 = std::max(t0, r);
        } else {
            if (r < t0) return false;
            t1 = std::min(t1, r);
        }
        return true;
    };
    if (!inside(-dx, x0 - xmin) || !inside(dx, xmax - x0) || !inside(-dy, y0 - ymin) || !inside(dy, ymax - y0))
        return false;
    const double ax = x0 + t0 * dx, ay = y0 + t0 * dy, bx = x0 + t1 * dx, by = y0 + t1 * dy;
    x0 = ax, y0 = ay, x1 = bx, y1 = by;
    return true;
}

void project(View view, const Point& p, double& u, double& v) noexcept {
    if (view == View::plan) {
        u = p.x;
        v = -static_cast<double>(p.y);
    } else {
        u = (static_cast<double>(p.x) + p.y) / kSqrt2;
        v = (static_cast<double>(p.x) - p.y - 2.0 * p.z) / kSqrt6;
    }
}

struct Box {
    double u0 = 1e300, v0 = 1e300, u1 = -1e300, v1 = -1e300;
    void add(double u, double v) noexcept {
        u0 = std::min(u0, u), u1 = std::max(u1, u);
        v0 = std::min(v0, v), v1 = std::max(v1, v);
    }
};

double percentile(std::vector<double>& values, double q) {
    const auto at = std::min(values.size() - 1, static_cast<size_t>(q * static_cast<double>(values.size())));
    std::ranges::nth_element(values, values.begin() + static_cast<std::ptrdiff_t>(at));
    return values[at];
}

// Exact projected bounds, except that a few stray points far from everything else do not shrink the drawing to a dot.
Box projectedBox(const Wire& wire, View view) {
    Box box;
    std::vector<double> us, vs;
    const size_t stride = std::max<size_t>(1, wire.points.size() / 40000);
    us.reserve(wire.points.size() / stride + 1);
    vs.reserve(us.capacity());
    for (size_t i = 0; i < wire.points.size(); ++i) {
        double u{}, v{};
        project(view, wire.points[i], u, v);
        box.add(u, v);
        if (i % stride == 0) us.push_back(u), vs.push_back(v);
    }
    if (us.size() < 16) return box;
    const double ulo = percentile(us, .02), uhi = percentile(us, .98), vlo = percentile(vs, .02), vhi = percentile(vs, .98);
    const double du = uhi - ulo, dv = vhi - vlo;
    if (du > 0 && box.u1 - box.u0 > 8 * du) box.u0 = std::max(box.u0, ulo - du * .15), box.u1 = std::min(box.u1, uhi + du * .15);
    if (dv > 0 && box.v1 - box.v0 > 8 * dv) box.v0 = std::max(box.v0, vlo - dv * .15), box.v1 = std::min(box.v1, vhi + dv * .15);
    return box;
}

struct Fit {
    View view;
    double scale{1}, tx{}, ty{};
    void map(const Vec& local, double& x, double& y) const noexcept {
        double u{}, v{};
        project(view, {static_cast<float>(local.x), static_cast<float>(local.y), static_cast<float>(local.z)}, u, v);
        x = u * scale + tx;
        y = v * scale + ty;
    }
    void map(const Point& p, double& x, double& y) const noexcept {
        double u{}, v{};
        project(view, p, u, v);
        x = u * scale + tx;
        y = v * scale + ty;
    }
};

struct Plate {
    double x0, y0, x1, y1, z, step;   // local coordinates
};

Plate makePlate(const Wire& wire) {
    const Vec lo{wire.lo.x - wire.origin.x, wire.lo.y - wire.origin.y, wire.lo.z - wire.origin.z};
    const Vec hi{wire.hi.x - wire.origin.x, wire.hi.y - wire.origin.y, wire.hi.z - wire.origin.z};
    const double longest = std::max({hi.x - lo.x, hi.y - lo.y, 1e-9});
    const double rough = longest * 1.2 / 8, magnitude = std::pow(10., std::floor(std::log10(rough)));
    double step = magnitude * 10;
    for (double factor : {1., 2., 5.})
        if (magnitude * factor >= rough) {
            step = magnitude * factor;
            break;
        }
    const double pad = longest * .08;
    // Snap to the grid in world coordinates so that the lines fall on round numbers.
    auto floorTo = [&](double local, double origin) { return std::floor((local + origin - pad) / step) * step - origin; };
    auto ceilTo = [&](double local, double origin) { return std::ceil((local + origin + pad) / step) * step - origin; };
    return {floorTo(lo.x, wire.origin.x), floorTo(lo.y, wire.origin.y), ceilTo(hi.x, wire.origin.x),
            ceilTo(hi.y, wire.origin.y), lo.z, step};
}

void drawPlate(Raster& raster, const Fit& fit, const Plate& plate, const Wire& wire, bool light) {
    const UINT rule = light ? 0xc5d2e1 : 0x2f4057, edge = light ? 0x9fb1c7 : 0x4e6580;
    auto segment = [&](double ax, double ay, double bx, double by, UINT rgb, double opacity) {
        double x0{}, y0{}, x1{}, y1{};
        fit.map(Vec{ax, ay, plate.z}, x0, y0);
        fit.map(Vec{bx, by, plate.z}, x1, y1);
        raster.line(x0, y0, x1, y1, 1, rgb, opacity);
    };
    const auto wx = wire.origin.x, wy = wire.origin.y;
    int lines = 0;
    for (double x = std::ceil((plate.x0 + wx) / plate.step) * plate.step - wx; x < plate.x1 - plate.step * .01 && lines < 40;
         x += plate.step, ++lines)
        if (x > plate.x0 + plate.step * .01) segment(x, plate.y0, x, plate.y1, rule, .8);
    lines = 0;
    for (double y = std::ceil((plate.y0 + wy) / plate.step) * plate.step - wy; y < plate.y1 - plate.step * .01 && lines < 40;
         y += plate.step, ++lines)
        if (y > plate.y0 + plate.step * .01) segment(plate.x0, y, plate.x1, y, rule, .8);
    segment(plate.x0, plate.y0, plate.x1, plate.y0, edge, 1);
    segment(plate.x1, plate.y0, plate.x1, plate.y1, edge, 1);
    segment(plate.x1, plate.y1, plate.x0, plate.y1, edge, 1);
    segment(plate.x0, plate.y1, plate.x0, plate.y0, edge, 1);
}
}

UINT ink(bool light) noexcept { return light ? 0x1b2635 : 0xeaf0f8; }
UINT background(bool light) noexcept { return light ? 0xf7f9fc : 0x151d29; }
UINT adapt(UINT rgb, bool light) noexcept {
    if (rgb & foreground) return ink(light);
    const double r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    const double luma = (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255, bg = light ? 0.97 : 0.09;
    if (std::abs(luma - bg) >= 0.33) return rgb & 0xffffff;
    // Blend towards white (dark theme) or black (light theme) just far enough to stand out from the background.
    const double target = light ? bg - 0.45 : bg + 0.42;
    const double t = light ? (luma > 0 ? 1 - target / luma : 0) : (luma < 1 ? (target - luma) / (1 - luma) : 0);
    const double mix = std::clamp(t, 0., 1.);
    auto channel = [&](double c) {
        const double moved = light ? c * (1 - mix) : c + (255 - c) * mix;
        return static_cast<UINT>(std::clamp(moved, 0., 255.) + .5) & 255;
    };
    return channel(r) << 16 | channel(g) << 8 | channel(b);
}

Raster::Raster(UINT width, UINT height) : w_(width), h_(height) {
    THROW_HR_IF(E_INVALIDARG, !width || !height || width > maxSide || height > maxSide);
    px_.assign(size_t(width) * height, 0);
}
void Raster::blend(int x, int y, UINT rgb, unsigned alpha) noexcept {
    auto& p = px_[size_t(y) * w_ + static_cast<size_t>(x)];
    const uint32_t sr = div255(((rgb >> 16) & 255) * alpha), sg = div255(((rgb >> 8) & 255) * alpha),
                   sb = div255((rgb & 255) * alpha), inv = 255 - alpha;
    p = (alpha + div255((p >> 24) * inv)) << 24 | (sr + div255(((p >> 16) & 255) * inv)) << 16 |
        (sg + div255(((p >> 8) & 255) * inv)) << 8 | (sb + div255((p & 255) * inv));
}
void Raster::dot(double x, double y, double radius, UINT rgb, double opacity) {
    if (!std::isfinite(x) || !std::isfinite(y)) return;
    radius = std::clamp(radius, .5, 24.);
    const int x0 = static_cast<int>(std::floor(std::max(x - radius - 1, -1.))),
              x1 = static_cast<int>(std::ceil(std::min(x + radius + 1, w_ + 1.)));
    const int y0 = static_cast<int>(std::floor(std::max(y - radius - 1, -1.))),
              y1 = static_cast<int>(std::ceil(std::min(y + radius + 1, h_ + 1.)));
    for (int py = std::max(y0, 0); py <= y1 && py < static_cast<int>(h_); ++py)
        for (int px = std::max(x0, 0); px <= x1 && px < static_cast<int>(w_); ++px) {
            const double distance = std::hypot(px + .5 - x, py + .5 - y);
            const auto alpha = static_cast<unsigned>(std::clamp(radius + .5 - distance, 0., 1.) * std::clamp(opacity, 0., 1.) * 255 + .5);
            if (alpha) blend(px, py, rgb, alpha);
        }
}
void Raster::line(double x0, double y0, double x1, double y1, double width, UINT rgb, double opacity) {
    if (!(std::isfinite(x0) && std::isfinite(y0) && std::isfinite(x1) && std::isfinite(y1))) return;
    if (width < 1) {
        opacity *= std::max(width, 0.);
        width = 1;
    }
    const double half = width / 2, margin = half + 1;
    if (!clip(x0, y0, x1, y1, -margin, -margin, w_ + margin, h_ + margin)) return;
    const double alpha = std::clamp(opacity, 0., 1.) * 255;
    if (alpha < .5) return;
    const double len = std::hypot(x1 - x0, y1 - y0);
    if (len < 1e-6) return dot(x0, y0, half, rgb, opacity);
    // Work along the major axis, one pixel column per step (rows when steep).
    const bool steep = std::abs(y1 - y0) > std::abs(x1 - x0);
    if (steep) std::swap(x0, y0), std::swap(x1, y1);
    if (x0 > x1) std::swap(x0, x1), std::swap(y0, y1);
    const double run = x1 - x0, slope = (y1 - y0) / run, cosine = run / len, reach = (half + .5) / cosine;
    const int limitA = static_cast<int>(steep ? h_ : w_), limitB = static_cast<int>(steep ? w_ : h_);
    const int first = std::max(static_cast<int>(std::floor(x0)), -1), last = std::min(static_cast<int>(std::floor(x1)), limitA);
    for (int c = std::max(first, 0); c <= last && c < limitA; ++c) {
        const double a = std::max<double>(c, x0), b = std::min<double>(c + 1.0, x1), along = b - a;
        if (along <= 0) continue;
        const double centre = y0 + ((a + b) / 2 - x0) * slope;
        const int from = static_cast<int>(std::floor(centre - reach)), to = static_cast<int>(std::floor(centre + reach));
        for (int r = std::max(from, 0); r <= to && r < limitB; ++r) {
            const double distance = std::abs(r + .5 - centre) * cosine;
            const auto level = static_cast<unsigned>(std::clamp(half + .5 - distance, 0., 1.) * std::min(along, 1.) * alpha + .5);
            if (level) blend(steep ? r : c, steep ? c : r, rgb, level);
        }
    }
}
Bitmap Raster::bitmap() const {
    auto out = dib(w_, h_);
    std::memcpy(out.bits, px_.data(), px_.size() * 4);
    return out;
}
wil::com_ptr<IWICBitmapSource> Raster::source() const {
    wil::com_ptr<IWICBitmap> bitmap;
    THROW_IF_FAILED(imaging()->CreateBitmapFromMemory(w_, h_, GUID_WICPixelFormat32bppPBGRA, w_ * 4,
        static_cast<UINT>(px_.size() * 4), reinterpret_cast<BYTE*>(const_cast<uint32_t*>(px_.data())), bitmap.put()));
    return bitmap.query<IWICBitmapSource>();
}
void Raster::draw(Canvas& canvas, float x, float y) const {
    wil::com_ptr<ID2D1Bitmap> bitmap;
    THROW_IF_FAILED(canvas.target->CreateBitmap({w_, h_}, px_.data(), w_ * 4,
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96),
        bitmap.put()));
    canvas.target->DrawBitmap(bitmap.get(), D2D1::RectF(x, y, x + static_cast<float>(w_), y + static_cast<float>(h_)), 1.f,
                              D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
}

Drawn drawWire(Raster& raster, const Wire& wire, const Style& style) {
    Drawn result;
    if (wire.points.empty()) return result;
    const Deadline deadline(style.budget);
    const double W = raster.width(), H = raster.height(), pad = style.margin * std::min(W, H);
    Box box = projectedBox(wire, style.view);
    std::optional<Plate> plate;
    if (style.plate && style.view == View::iso) {
        plate = makePlate(wire);
        const std::array<std::pair<double, double>, 4> corners{{{plate->x0, plate->y0}, {plate->x1, plate->y0},
                                                                   {plate->x1, plate->y1}, {plate->x0, plate->y1}}};
        for (auto [x, y] : corners) {
            double u{}, v{};
            project(style.view, {static_cast<float>(x), static_cast<float>(y), static_cast<float>(plate->z)}, u, v);
            box.add(u, v);
        }
    }
    const double bw = box.u1 - box.u0, bh = box.v1 - box.v0, span = std::max(bw, bh);
    Fit fit{style.view};
    if (span > 0 && std::isfinite(span))
        fit.scale = std::min((W - 2 * pad) / std::max(bw, span * 1e-6), (H - 2 * pad) / std::max(bh, span * 1e-6));
    fit.tx = W / 2 - (box.u0 + box.u1) / 2 * fit.scale;
    fit.ty = H / 2 - (box.v0 + box.v1) / 2 * fit.scale;
    result.scale = fit.scale;
    if (plate) drawPlate(raster, fit, *plate, wire, style.light);

    double width = style.width;
    if (style.worldWidth > 0) width = std::clamp(style.worldWidth * fit.scale, style.width, std::max(style.width, style.maxWidth));
    std::array<UINT, 256> lut{};
    for (size_t i = 0; i < lut.size(); ++i) lut[i] = ramp(static_cast<double>(i) / 255, style.light);
    const double zLo = wire.lo.z - wire.origin.z, zSpan = wire.hi.z - wire.lo.z;
    double overdraw = 150e6;
    size_t counter = 0;
    for (const auto& strand : wire.strands) {
        if (strand.first > wire.points.size() || strand.count > wire.points.size() - strand.first) continue;
        const UINT fixed = strand.height ? 0 : adapt(strand.color, style.light);
        const auto* p = wire.points.data() + strand.first;
        double px{}, py{};
        fit.map(p[0], px, py);
        if (strand.count == 1) {
            raster.dot(px, py, std::max(width, 1.) * 1.2, fixed ? fixed : lut[128], style.opacity);
            continue;
        }
        for (uint32_t i = 1; i < strand.count; ++i) {
            double qx{}, qy{};
            fit.map(p[i], qx, qy);
            UINT color = fixed;
            if (strand.height) {
                const double t = zSpan > 1e-12 ? ((static_cast<double>(p[i].z) + p[i - 1].z) / 2 - zLo) / zSpan : .5;
                color = lut[static_cast<size_t>(std::clamp(t, 0., 1.) * 255 + .5)];
            }
            raster.line(px, py, qx, qy, width, color, style.opacity);
            overdraw -= (std::abs(qx - px) + std::abs(qy - py) + 1) * (width + 3);
            px = qx, py = qy;
            if ((++counter & 255) == 0 && (overdraw < 0 || deadline.expired())) {
                result.complete = false;
                return result;
            }
        }
    }
    return result;
}

Bitmap renderWire(const Wire& wire, UINT side, const Style& style, bool* complete) {
    Canvas canvas(side);
    const float edge = static_cast<float>(side);
    canvas.fill({0, 0, edge, edge}, background(style.light));
    Raster raster(side, side);
    const auto drawn = drawWire(raster, wire, style);
    raster.draw(canvas);
    if (complete) *complete = drawn.complete;
    return canvas.finish();
}
}
#endif
