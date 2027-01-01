#include "scene_model.h"

#if ENABLE_EXTRA_3D
namespace eve::scene {
double Affine::determinant() const {
    return r[0] * (r[4] * r[8] - r[5] * r[7]) - r[1] * (r[3] * r[8] - r[5] * r[6]) +
           r[2] * (r[3] * r[7] - r[4] * r[6]);
}

Affine Affine::inverse() const {
    const double det = determinant();
    if (!(std::abs(det) > 1e-300)) return {};
    const double k = 1 / det;
    Affine out;
    out.r = {(r[4] * r[8] - r[5] * r[7]) * k, (r[2] * r[7] - r[1] * r[8]) * k, (r[1] * r[5] - r[2] * r[4]) * k,
             (r[5] * r[6] - r[3] * r[8]) * k, (r[0] * r[8] - r[2] * r[6]) * k, (r[2] * r[3] - r[0] * r[5]) * k,
             (r[3] * r[7] - r[4] * r[6]) * k, (r[1] * r[6] - r[0] * r[7]) * k, (r[0] * r[4] - r[1] * r[3]) * k};
    out.t = {-(out.r[0] * t.x + out.r[1] * t.y + out.r[2] * t.z), -(out.r[3] * t.x + out.r[4] * t.y + out.r[5] * t.z),
             -(out.r[6] * t.x + out.r[7] * t.y + out.r[8] * t.z)};
    return out;
}

Affine Affine::translation(const Vec3& v) {
    Affine a;
    a.t = v;
    return a;
}

Affine Affine::scaling(const Vec3& v) {
    Affine a;
    a.r = {v.x, 0, 0, 0, v.y, 0, 0, 0, v.z};
    return a;
}

Affine Affine::rotation(char axis, double degrees) {
    const double radians = degrees * 3.14159265358979323846 / 180;
    const double c = std::cos(radians), s = std::sin(radians);
    Affine a;
    if (axis == 'X') a.r = {1, 0, 0, 0, c, -s, 0, s, c};
    else if (axis == 'Y') a.r = {c, 0, s, 0, 1, 0, -s, 0, c};
    else a.r = {c, -s, 0, s, c, 0, 0, 0, 1};
    return a;
}

Affine Affine::euler(const Vec3& degrees, std::string_view order) {
    Affine m;
    for (const char axis : order) {
        const double angle = axis == 'X' ? degrees.x : axis == 'Y' ? degrees.y : degrees.z;
        m = rotation(axis, angle) * m;
    }
    return m;
}

Affine operator*(const Affine& a, const Affine& b) {
    Affine out;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            out.r[i * 3 + j] = a.r[i * 3] * b.r[j] + a.r[i * 3 + 1] * b.r[3 + j] + a.r[i * 3 + 2] * b.r[6 + j];
    out.t = a(b.t);
    return out;
}

void Bounds::add(const Vec3& p) {
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return;
    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
}

Collector::Collector(Scene& scene, const Limits& limits, const Deadline& deadline)
    : scene_(scene), limits_(limits), deadline_(deadline) {
    soup_.reserve(3 * std::min<size_t>(limits.triangles, 4096));
}

bool Collector::begin(const Affine& world, std::span<const geom::Point> points, bool flip) {
    if (instances_ >= limits_.instances) {
        scene_.notes |= notePartial;
        return false;
    }
    deadline_.now();
    ++instances_;
    points_ = points.data();
    count_ = points.size();
    world_ = world;
    flip_ = flip;
    scene_.vertices += points.size();
    for (const auto& p : points) {
        deadline_.tick();
        scene_.bounds.add(world({p.x, p.y, p.z}));
    }
    return true;
}

void Collector::triangle(uint32_t a, uint32_t b, uint32_t c) {
    if (a >= count_ || b >= count_ || c >= count_) {
        scene_.notes |= noteDamaged;
        return;
    }
    deadline_.tick();
    const uint64_t k = scene_.triangles++;
    if (k % stride_) return;
    const size_t capacity = std::clamp<size_t>(limits_.triangles, 1, geom::Mesh::maxFaces);
    if (soup_.size() / 3 >= capacity) {
        const size_t kept = soup_.size() / 3;
        for (size_t j = 0; 2 * j < kept; ++j)
            for (size_t i = 0; i < 3; ++i) soup_[3 * j + i] = soup_[6 * j + i];
        soup_.resize(3 * ((kept + 1) / 2));
        stride_ *= 2;
        scene_.notes |= noteSimplified;
        if (k % stride_) return;
    }
    if (flip_) std::swap(b, c);
    for (const uint32_t i : {a, b, c}) {
        const auto& p = points_[i];
        const auto q = world_({p.x, p.y, p.z});
        soup_.push_back({static_cast<float>(q.x), static_cast<float>(q.y), static_cast<float>(q.z)});
    }
}

namespace {
// Proper rotations (determinant +1) that make the given axis point up and keep the view from the positive octant.
geom::Point zUp(const geom::Point& p, char up, bool negative) {
    switch (up) {
    case 'X': return negative ? geom::Point{-p.y, p.z, -p.x} : geom::Point{p.y, p.z, p.x};
    case 'Y': return negative ? geom::Point{p.z, -p.x, -p.y} : geom::Point{p.z, p.x, p.y};
    default: return negative ? geom::Point{p.x, -p.y, -p.z} : p;
    }
}
}

void Collector::finish() {
    auto& mesh = scene_.mesh;
    mesh = {};
    const auto usable = [](const geom::Point& p) {
        return std::abs(p.x) < 1e12f && std::abs(p.y) < 1e12f && std::abs(p.z) < 1e12f;
    };
    for (size_t i = 0; i + 2 < soup_.size(); i += 3) {
        const geom::Point corners[3]{zUp(soup_[i], scene_.up, scene_.upNegative),
            zUp(soup_[i + 1], scene_.up, scene_.upNegative), zUp(soup_[i + 2], scene_.up, scene_.upNegative)};
        if (!usable(corners[0]) || !usable(corners[1]) || !usable(corners[2])) continue;
        const auto base = static_cast<UINT>(mesh.points.size());
        for (const auto& corner : corners) mesh.vertex(corner);
        mesh.face(base, base + 1, base + 2);
    }
    soup_ = {};
}

std::wstring trimmed(double value) {
    if (!std::isfinite(value)) return L"?";
    if (std::abs(value) >= 1e9 || (value != 0 && std::abs(value) < 1e-4)) return std::format(L"{:.6g}", value);
    auto text = std::format(L"{:.4f}", value);
    text.erase(text.find_last_not_of(L'0') + 1);
    if (text.ends_with(L'.')) text.pop_back();
    return text == L"-0" ? L"0" : text;
}
}
#endif
