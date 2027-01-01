#pragma once
#if ENABLE_EXTRA_3D
#include "tool_core.h"
#include <algorithm>
#include <array>
#include <span>

// Vector and curve helpers shared by the DXF, STEP and IGES readers.
namespace eve::tool {
[[nodiscard]] inline Vec operator+(const Vec& a, const Vec& b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
[[nodiscard]] inline Vec operator-(const Vec& a, const Vec& b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
[[nodiscard]] inline Vec operator*(const Vec& a, double s) noexcept { return {a.x * s, a.y * s, a.z * s}; }
[[nodiscard]] inline double dot(const Vec& a, const Vec& b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }
[[nodiscard]] inline Vec cross(const Vec& a, const Vec& b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
[[nodiscard]] inline double length(const Vec& a) noexcept { return std::sqrt(dot(a, a)); }
[[nodiscard]] inline bool finite(const Vec& a) noexcept {
    return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z);
}


// Samples a (rational) B-spline curve over its valid domain [knots[degree], knots[n]] with de Boor's algorithm.
// False, leaving `out` untouched, when the degree or the knot vector is unusable; the caller then falls back to the
// control polygon. `weights` is ignored unless it has one entry per control point.
inline bool sampleBSpline(std::span<const Vec> control, std::span<const double> knots, int degree,
                          std::span<const double> weights, int samples, std::vector<Vec>& out) {
    const auto n = static_cast<int>(control.size());
    if (degree < 1 || degree > 15 || n <= degree || static_cast<int>(knots.size()) != n + degree + 1 || samples < 1)
        return false;
    for (size_t i = 0; i < knots.size(); ++i)
        if (!std::isfinite(knots[i]) || (i && knots[i] < knots[i - 1])) return false;
    const auto d = static_cast<size_t>(degree), count = static_cast<size_t>(n);
    const double t0 = knots[d], t1 = knots[count];
    if (!(t1 > t0)) return false;
    const bool rational = weights.size() == count;
    std::array<std::array<double, 4>, 16> work;
    for (int s = 0; s <= samples; ++s) {
        const double t = s == samples ? t1 : t0 + (t1 - t0) * s / samples;
        size_t k = d;
        while (k < count - 1 && t >= knots[k + 1]) ++k;
        for (size_t j = 0; j <= d; ++j) {
            const auto index = k - d + j;
            const double w = rational ? weights[index] : 1;
            work[j] = {control[index].x * w, control[index].y * w, control[index].z * w, w};
        }
        for (size_t r = 1; r <= d; ++r)
            for (size_t j = d; j >= r; --j) {
                const auto i = k - d + j;
                const double span = knots[i + d - r + 1] - knots[i];
                const double alpha = span > 0 ? (t - knots[i]) / span : 0;
                for (size_t c = 0; c < 4; ++c) work[j][c] = (1 - alpha) * work[j - 1][c] + alpha * work[j][c];
            }
        const auto& p = work[d];
        if (std::abs(p[3]) > 1e-12) out.push_back({p[0] / p[3], p[1] / p[3], p[2] / p[3]});
    }
    return true;
}

// The knot vector of `count` control points from distinct knot values and their multiplicities (STEP style).
// Empty when the multiplicities do not add up to count + degree + 1.
inline std::vector<double> expandKnots(std::span<const double> values, std::span<const int> multiplicities, size_t count,
                                       int degree) {
    std::vector<double> out;
    if (values.size() != multiplicities.size() || degree < 1) return out;
    const size_t want = count + static_cast<size_t>(degree) + 1;
    for (size_t i = 0; i < values.size(); ++i) {
        if (multiplicities[i] < 1 || out.size() + static_cast<size_t>(multiplicities[i]) > want) return {};
        out.insert(out.end(), static_cast<size_t>(multiplicities[i]), values[i]);
    }
    if (out.size() != want) out.clear();
    return out;
}

// Clamped uniform knots (0 .. 1) for `count` control points: the implicit knot vector of Bezier and quasi-uniform curves.
inline std::vector<double> clampedKnots(size_t count, int degree) {
    std::vector<double> out;
    if (degree < 1 || count <= static_cast<size_t>(degree)) return out;
    const size_t inner = count - static_cast<size_t>(degree);
    for (size_t i = 0; i < static_cast<size_t>(degree); ++i) out.push_back(0);
    for (size_t i = 0; i <= inner; ++i) out.push_back(static_cast<double>(i) / static_cast<double>(inner));
    for (size_t i = 0; i < static_cast<size_t>(degree); ++i) out.push_back(1);
    return out;
}

// The knot span [knots[k], knots[k+1]) holding t for `count` control points, clamped to the valid domain.
[[nodiscard]] inline size_t knotSpan(std::span<const double> knots, size_t count, int degree, double t) {
    const auto d = static_cast<size_t>(degree);
    const auto it = std::upper_bound(knots.begin() + static_cast<std::ptrdiff_t>(d),
                                     knots.begin() + static_cast<std::ptrdiff_t>(count) + 1, t);
    return std::clamp(static_cast<size_t>(it - knots.begin()) - 1, d, count - 1);
}

// The degree + 1 non-zero basis functions at t in span k (Piegl & Tiller, A2.2): out[j] = N(k - degree + j).
inline void basisFunctions(std::span<const double> knots, size_t k, int degree, double t, std::array<double, 16>& out) {
    std::array<double, 16> left{}, right{};
    out[0] = 1;
    for (size_t j = 1; j <= static_cast<size_t>(degree); ++j) {
        left[j] = t - knots[k + 1 - j];
        right[j] = knots[k + j] - t;
        double saved = 0;
        for (size_t r = 0; r < j; ++r) {
            const double denominator = right[r + 1] + left[j - r];
            const double part = denominator != 0 ? out[r] / denominator : 0;
            out[r] = saved + right[r + 1] * part;
            saved = left[j - r] * part;
        }
        out[j] = saved;
    }
}
}
#endif
