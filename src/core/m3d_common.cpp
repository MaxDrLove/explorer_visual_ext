#include "m3d.h"
#include "tools.h"
#include <charconv>
#include <cmath>

#if ENABLE_EXTRA_3D
namespace eve::m3d {
Mat operator*(const Mat& a, const Mat& b) {
    Mat r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 4; ++j) {
            float s = a.m[i * 4] * b.m[j] + a.m[i * 4 + 1] * b.m[4 + j] + a.m[i * 4 + 2] * b.m[8 + j];
            if (j == 3) s += a.m[i * 4 + 3];
            r.m[i * 4 + j] = s;
        }
    return r;
}
Point apply(const Mat& m, Point p) {
    return {m.m[0] * p.x + m.m[1] * p.y + m.m[2] * p.z + m.m[3], m.m[4] * p.x + m.m[5] * p.y + m.m[6] * p.z + m.m[7],
            m.m[8] * p.x + m.m[9] * p.y + m.m[10] * p.z + m.m[11]};
}
float determinant(const Mat& m) {
    return m.m[0] * (m.m[5] * m.m[10] - m.m[6] * m.m[9]) - m.m[1] * (m.m[4] * m.m[10] - m.m[6] * m.m[8]) +
           m.m[2] * (m.m[4] * m.m[9] - m.m[5] * m.m[8]);
}
Mat translation(float x, float y, float z) {
    Mat r;
    r.m[3] = x; r.m[7] = y; r.m[11] = z;
    return r;
}
Mat scaling(float x, float y, float z) {
    Mat r;
    r.m[0] = x; r.m[5] = y; r.m[10] = z;
    return r;
}
Mat rotation(float x, float y, float z, float radians) {
    const float length = std::sqrt(x * x + y * y + z * z);
    if (!(length > 0) || !std::isfinite(length) || !std::isfinite(radians)) return {};
    x /= length; y /= length; z /= length;
    const float c = std::cos(radians), s = std::sin(radians), t = 1 - c;
    Mat r;
    const float v[9] = {t * x * x + c, t * x * y - s * z, t * x * z + s * y,
                        t * x * y + s * z, t * y * y + c, t * y * z - s * x,
                        t * x * z - s * y, t * y * z + s * x, t * z * z + c};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.m[i * 4 + j] = v[i * 3 + j];
    return r;
}
Mat fromQuaternion(float x, float y, float z, float w) {
    const float length = std::sqrt(x * x + y * y + z * z + w * w);
    if (!(length > 0) || !std::isfinite(length)) return {};
    x /= length; y /= length; z /= length; w /= length;
    Mat r;
    const float v[9] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w),
                        2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
                        2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.m[i * 4 + j] = v[i * 3 + j];
    return r;
}
Mat fromColumnMajor(const float (&v)[16]) {
    Mat r;
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 4; ++col) r.m[row * 4 + col] = v[col * 4 + row];
    return r;
}
Mat fromRowMajor(const float (&v)[16]) {
    Mat r;
    for (int i = 0; i < 12; ++i) r.m[i] = v[i];
    return r;
}

void orient(Model& model, Up up, bool faceCamera) {
    auto& mesh = model.mesh;
    if (!mesh.points.empty()) {
        model.lo = {std::min(model.lo.x, mesh.lo.x), std::min(model.lo.y, mesh.lo.y), std::min(model.lo.z, mesh.lo.z)};
        model.hi = {std::max(model.hi.x, mesh.hi.x), std::max(model.hi.y, mesh.hi.y), std::max(model.hi.z, mesh.hi.z)};
    }
    if (up == Up::z) return;
    Point lo{1e15f, 1e15f, 1e15f}, hi{-1e15f, -1e15f, -1e15f};
    for (auto& p : mesh.points) {
        if (up == Up::y) p = faceCamera ? Point{-p.x, p.z, p.y} : Point{p.x, -p.z, p.y};
        else p = {p.y, p.z, p.x};
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    mesh.lo = lo;
    mesh.hi = hi;
}

void Bounds::add(Point p) {
    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
}
void Bounds::add(const Bounds& other) {
    if (!other.empty()) { add(other.lo); add(other.hi); }
}

bool Sink::add(std::span<const Point> points, std::span<const UINT> triangles, const Mat& m, UINT rgb, bool countPoints) {
    const size_t faces = triangles.size() / 3;
    if (countPoints) model_.vertices += points.size();
    model_.triangles += faces;
    if (!faces || points.empty()) return true;
    for (const UINT i : triangles.first(faces * 3)) THROW_HR_IF(WINCODEC_ERR_BADIMAGE, i >= points.size());
    auto& mesh = model_.mesh;
    if (mesh.points.size() + points.size() > Mesh::maxPoints || mesh.faces.size() + faces > Mesh::maxFaces) {
        full_ = model_.truncated = true;
        if (localData_ != points.data() || localSize_ != points.size()) {      // instances share one scan
            local_ = {};
            for (const Point& p : points) local_.add(p);
            localData_ = points.data();
            localSize_ = points.size();
        }
        Bounds world = boxOf(m, local_.lo, local_.hi);
        skipped_.add(world);
        model_.lo = {std::min(model_.lo.x, world.lo.x), std::min(model_.lo.y, world.lo.y), std::min(model_.lo.z, world.lo.z)};
        model_.hi = {std::max(model_.hi.x, world.hi.x), std::max(model_.hi.y, world.hi.y), std::max(model_.hi.z, world.hi.z)};
        return false;
    }
    const auto base = static_cast<UINT>(mesh.points.size());
    mesh.paint(rgb);
    for (const Point& p : points) mesh.vertex(apply(m, p));
    const bool flip = determinant(m) < 0;
    for (size_t i = 0; i < faces; ++i) {
        const UINT a = triangles[3 * i], b = triangles[3 * i + 1], c = triangles[3 * i + 2];
        mesh.face(base + a, base + (flip ? c : b), base + (flip ? b : c));
    }
    return true;
}

void Sink::skip(size_t vertices, size_t triangles, const Bounds* box) {
    model_.vertices += vertices;
    model_.triangles += triangles;
    model_.truncated = true;
    if (!box || box->empty()) return;
    skipped_.add(*box);
    model_.lo = {std::min(model_.lo.x, box->lo.x), std::min(model_.lo.y, box->lo.y), std::min(model_.lo.z, box->lo.z)};
    model_.hi = {std::max(model_.hi.x, box->hi.x), std::max(model_.hi.y, box->hi.y), std::max(model_.hi.z, box->hi.z)};
}

void Sink::finish() {
    if (skipped_.empty() || !model_.mesh.faces.empty()) return;
    box(skipped_.lo, skipped_.hi, Mesh::clay);
    model_.boxOnly = true;
}

void Sink::box(Point lo, Point hi, UINT rgb) {
    const Point c[8] = {{lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, hi.y, lo.z}, {lo.x, hi.y, lo.z},
                        {lo.x, lo.y, hi.z}, {hi.x, lo.y, hi.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z}};
    static constexpr UINT t[36] = {0, 3, 2, 0, 2, 1, 4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4,
                                   2, 3, 7, 2, 7, 6, 3, 0, 4, 3, 4, 7, 1, 2, 6, 1, 6, 5};
    auto& mesh = model_.mesh;
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, mesh.points.size() + 8 > Mesh::maxPoints || mesh.faces.size() + 12 > Mesh::maxFaces);
    const auto base = static_cast<UINT>(mesh.points.size());
    mesh.paint(rgb);
    for (const Point& p : c) mesh.vertex(p);
    for (size_t i = 0; i < 36; i += 3) mesh.face(base + t[i], base + t[i + 1], base + t[i + 2]);
}

void triangulate(std::span<const Point> points, std::span<const UINT> polygon, std::vector<UINT>& out) {
    const size_t n = polygon.size();
    if (n < 3) return;
    const auto fan = [&] {
        for (size_t i = 1; i + 1 < n; ++i) out.insert(out.end(), {polygon[0], polygon[i], polygon[i + 1]});
    };
    if (n == 3 || n > 64) return fan();
    for (const UINT i : polygon) THROW_HR_IF(WINCODEC_ERR_BADIMAGE, i >= points.size());
    double nx = 0, ny = 0, nz = 0;
    for (size_t i = 0; i < n; ++i) {
        const Point& a = points[polygon[i]];
        const Point& b = points[polygon[(i + 1) % n]];
        nx += (static_cast<double>(a.y) - b.y) * (static_cast<double>(a.z) + b.z);
        ny += (static_cast<double>(a.z) - b.z) * (static_cast<double>(a.x) + b.x);
        nz += (static_cast<double>(a.x) - b.x) * (static_cast<double>(a.y) + b.y);
    }
    if (!(nx * nx + ny * ny + nz * nz > 1e-30)) return fan();
    bool convex = true;
    for (size_t i = 0; i < n && convex; ++i) {
        const Point& a = points[polygon[(i + n - 1) % n]];
        const Point& b = points[polygon[i]];
        const Point& c = points[polygon[(i + 1) % n]];
        const double ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z, vx = c.x - b.x, vy = c.y - b.y, vz = c.z - b.z;
        const double dot = (uy * vz - uz * vy) * nx + (uz * vx - ux * vz) * ny + (ux * vy - uy * vx) * nz;
        convex = dot >= 0;
    }
    if (convex) return fan();

    // Ear clipping in the plane that drops the dominant axis of the normal.
    const int drop = std::abs(nx) >= std::abs(ny) && std::abs(nx) >= std::abs(nz) ? 0 : std::abs(ny) >= std::abs(nz) ? 1 : 2;
    const double sign = (drop == 0 ? nx : drop == 1 ? ny : nz) > 0 ? 1.0 : -1.0;
    const auto flat = [&](UINT i) {
        const Point& p = points[i];
        return drop == 0 ? std::pair<double, double>{p.y, p.z} : drop == 1 ? std::pair<double, double>{p.z, p.x}
                                                                          : std::pair<double, double>{p.x, p.y};
    };
    const auto side = [&](std::pair<double, double> a, std::pair<double, double> b, std::pair<double, double> p) {
        return ((b.first - a.first) * (p.second - a.second) - (b.second - a.second) * (p.first - a.first)) * sign;
    };
    std::vector<UINT> ring(polygon.begin(), polygon.end());
    while (ring.size() > 3) {
        bool clipped = false;
        for (size_t k = 0; k < ring.size() && !clipped; ++k) {
            const size_t p = (k + ring.size() - 1) % ring.size(), q = (k + 1) % ring.size();
            const auto a = flat(ring[p]), b = flat(ring[k]), c = flat(ring[q]);
            if (!(side(a, b, c) > 0)) continue;
            bool blocked = false;
            for (size_t j = 0; j < ring.size() && !blocked; ++j) {
                if (j == p || j == k || j == q) continue;
                const auto v = flat(ring[j]);
                blocked = side(a, b, v) > 0 && side(b, c, v) > 0 && side(c, a, v) > 0;
            }
            if (blocked) continue;
            out.insert(out.end(), {ring[p], ring[k], ring[q]});
            ring.erase(ring.begin() + static_cast<std::ptrdiff_t>(k));
            clipped = true;
        }
        if (!clipped) {     // self-touching polygon: cut a corner anyway so the loop always ends
            out.insert(out.end(), {ring.back(), ring[0], ring[1]});
            ring.erase(ring.begin());
        }
    }
    out.insert(out.end(), {ring[0], ring[1], ring[2]});
}

namespace {
bool separator(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ','; }
}
bool nextNumber(std::string_view& text, float& value) {
    size_t skip = 0;
    while (skip < text.size() && separator(text[skip])) ++skip;
    text.remove_prefix(skip);
    if (text.empty()) return false;
    const char* first = text.data();
    const char* const last = first + text.size();
    if (*first == '+') ++first;
    const auto [end, ec] = std::from_chars(first, last, value);
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, ec != std::errc{} || (end != last && !separator(*end)));
    text.remove_prefix(static_cast<size_t>(end - text.data()));
    return true;
}
std::vector<float> numbers(std::string_view text, size_t limit) {
    std::vector<float> out;
    float v;
    while (nextNumber(text, v)) {
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, out.size() >= limit);
        out.push_back(v);
    }
    return out;
}
std::vector<UINT> indexList(std::string_view text, size_t limit) {
    std::vector<UINT> out;
    for (;;) {
        size_t skip = 0;
        while (skip < text.size() && separator(text[skip])) ++skip;
        text.remove_prefix(skip);
        if (text.empty()) return out;
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, out.size() >= limit);
        const char* first = text.data();
        const char* const last = first + text.size();
        if (*first == '+') ++first;
        long long v{};
        const auto [end, ec] = std::from_chars(first, last, v);
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, ec != std::errc{} || (end != last && !separator(*end)) || v < -1 || v >= 0xffffffffLL);
        out.push_back(static_cast<UINT>(v));    // -1 becomes 0xffffffff: the polygon terminator of VRML and X3D
        text.remove_prefix(static_cast<size_t>(end - text.data()));
    }
}

std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n'))
        text.remove_suffix(1);
    return text;
}

std::wstring clean(std::string_view utf8, size_t limit) {
    const auto wide = widen(utf8.substr(0, limit * 4));
    std::wstring out;
    for (const wchar_t c : wide) {
        if (out.size() >= limit) break;
        if (c < 0x20 || c == 0x7f) { out += L' '; continue; }
        if ((c >= 0x80 && c < 0xa0) || c == 0x061c || c == 0x200e || c == 0x200f || c == 0xfeff || c == 0x2028 ||
            c == 0x2029 || (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069))
            continue;
        out += c;
    }
    if (!out.empty() && IS_HIGH_SURROGATE(out.back())) out.pop_back();
    const auto first = out.find_first_not_of(L' ');
    if (first == std::wstring::npos) return {};
    out.erase(0, first);
    out.erase(out.find_last_not_of(L' ') + 1);
    return out;
}

Result<Buffer> readAll(const Document& doc, uint64_t limit) {
    if (!doc.stream) {
        if (doc.data.size() > limit) return fail("Format size limit exceeded", E_INVALIDARG);
        return doc.data;
    }
    const uint64_t size = doc.stream->size();
    if (size > limit) return fail("Format size limit exceeded", E_INVALIDARG);
    Buffer out;
    out.reserve(static_cast<size_t>(size));
    constexpr uint64_t chunk = 8 * MiB;
    for (uint64_t at = 0; at < size; at += chunk) {
        auto part = doc.stream->read(at, static_cast<size_t>(std::min(chunk, size - at)));
        if (!part) return std::unexpected(part.error());
        out.insert(out.end(), part->begin(), part->end());
    }
    return out;
}

Bounds boxOf(const Mat& m, Point a, Point b) {
    Bounds out;
    for (int i = 0; i < 8; ++i) out.add(apply(m, {i & 1 ? b.x : a.x, i & 2 ? b.y : a.y, i & 4 ? b.z : a.z}));
    return out;
}
}
#endif
