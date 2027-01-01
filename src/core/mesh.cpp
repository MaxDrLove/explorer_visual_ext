#include "mesh.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <system_error>
#include <thread>

namespace eve::geom {
void Mesh::vertex(Point p) {
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, points.size() >= maxPoints ||
        !(std::abs(p.x) < 1e12f && std::abs(p.y) < 1e12f && std::abs(p.z) < 1e12f));
    points.push_back(p);
    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
}
void Mesh::face(UINT a, UINT b, UINT c) {
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, faces.size() >= maxFaces || std::max({a, b, c}) >= points.size());
    faces.push_back({a, b, c});
    if (tint || !colors.empty()) {
        colors.resize(faces.size() - 1);
        colors.push_back(tint);
    }
}
void Mesh::paint(UINT rgb) {
    if (palette.empty()) {
        if (rgb == clay) { tint = 0; return; }
        palette.push_back(clay);
    }
    const auto found = std::ranges::find(palette, rgb);
    if (found != palette.end()) tint = static_cast<BYTE>(found - palette.begin());
    else if (palette.size() < 255) { palette.push_back(rgb); tint = static_cast<BYTE>(palette.size() - 1); }
    else tint = 0;
}

namespace {
constexpr size_t kSliceSamples = 1u << 19;      // z-buffer samples per slice of pixel rows (4 MB of depth and colour)
constexpr int kMaxSlicePixels = 32;
constexpr size_t kChunk = 1u << 15;             // points or faces per unit of parallel work
constexpr size_t kParallelFaces = 50'000;       // smaller meshes are drawn on the calling thread
constexpr unsigned kMaxThreads = 6;
constexpr uint16_t kNoSpan = 0x00ff;            // first slice 255, last slice 0: no slice matches
constexpr float kLevels = 188.f;                // brightness 0..1.355 is quantised to 0..255
constexpr float kMargin = 0.055f;
constexpr float kCrease = 0.88f;                // vertex normals within ~28 degrees of the face normal are smoothed
constexpr size_t kWeldFaces = 200'000;          // triangle soups up to this size are welded to get smooth normals

// Hot loops below use raw pointers and hand-inlined arithmetic: the Debug build does not inline anything.
#pragma optimize("gt", on)

unsigned workerCount() {
    static const unsigned count = std::clamp(std::thread::hardware_concurrency(), 1u, kMaxThreads);
    return count;
}

// Runs body(index, worker) for every index below `count` on up to `threads` threads, the caller being worker 0. The body
// must not throw; its results must not depend on which worker ran it.
template <class Body>
void parallelFor(size_t count, unsigned threads, Body&& body) {
    threads = static_cast<unsigned>(std::min<size_t>(threads, count));
    if (threads <= 1) {
        for (size_t i = 0; i < count; ++i) body(i, 0u);
        return;
    }
    std::atomic<size_t> next{0};
    const auto run = [&](unsigned worker) {
        for (size_t i; (i = next.fetch_add(1, std::memory_order_relaxed)) < count;) body(i, worker);
    };
    std::vector<std::thread> helpers;
    helpers.reserve(threads - 1);
    for (unsigned t = 1; t < threads; ++t) {
        try { helpers.emplace_back(run, t); } catch (const std::system_error&) { break; }    // the others do the work
    }
    run(0);
    for (auto& helper : helpers) helper.join();
}

int ceilInt(float v) {
    const int t = static_cast<int>(v);
    return t + (static_cast<float>(t) < v);
}
// Brightness of a unit view-space normal (x right, y up, z towards the viewer): ambient sky + key light from the upper
// left + rim + a faint sheen.
float brightness(float nx, float ny, float nz) {
    float diffuse = -0.40f * nx + 0.60f * ny + 0.69f * nz;
    if (diffuse < 0) diffuse = 0;
    float sheen = -0.2177f * nx + 0.3265f * ny + 0.9197f * nz;
    if (sheen < 0) sheen = 0;
    sheen *= sheen; sheen *= sheen; sheen *= sheen; sheen *= sheen;
    const float rim = 1.f - nz;
    return 0.34f + 0.06f * ny + 0.60f * diffuse + 0.10f * rim * rim * rim + 0.22f * sheen;
}
uint32_t quantise(float b) {
    const int q = static_cast<int>(b * kLevels + 0.5f);
    return static_cast<uint32_t>(q < 0 ? 0 : q > 255 ? 255 : q);
}

std::vector<uint32_t> buildLut(const Mesh& mesh) {
    const size_t count = std::max<size_t>(mesh.palette.size(), 1);
    std::vector<uint32_t> lut(count * 256);
    for (size_t p = 0; p < count; ++p) {
        const UINT rgb = p < mesh.palette.size() ? mesh.palette[p] : Mesh::clay;
        const float base[3] = {((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f};
        for (size_t q = 0; q < 256; ++q) {
            const float s = static_cast<float>(q) / kLevels, lit = std::min(s, 1.f);
            const float glow = std::clamp((s - 1.f) * 2.5f, 0.f, 1.f) * 0.55f;
            uint32_t word = 0xff000000u;
            for (int c = 0; c < 3; ++c) {
                const float v = base[c] * lit;
                const int level = static_cast<int>((v + (1.f - v) * glow) * 255.f + 0.5f);
                word |= static_cast<uint32_t>(std::clamp(level, 0, 255)) << (16 - 8 * c);
            }
            lut[p * 256 + q] = word;
        }
    }
    return lut;
}

// One slice of the z-buffer: `rows` sample rows starting at sample row `first`.
struct Target {
    int width, first, rows;
    float* depth;
    uint32_t* color;
    const uint32_t* lut;
};

// Whether `p` comes before `q` in (y, x) order; written without short circuits so that it compiles without branches.
bool before(const Point& p, const Point& q) {
    return (p.y < q.y) | ((p.y == q.y) & (p.x < q.x));
}

// Scanline fill of a screen-space triangle (x, y in samples, z = nearness, larger is nearer). Edges are evaluated from
// their canonical (top, then left) endpoint so triangles sharing an edge agree exactly: no cracks, no double hits.
void fillTriangle(const Point& a, const Point& b, const Point& c, uint32_t shade, const Target& t) {
    float ymin = a.y < b.y ? a.y : b.y, ymax = a.y < b.y ? b.y : a.y;
    if (c.y < ymin) ymin = c.y;
    if (c.y > ymax) ymax = c.y;
    int r0 = ceilInt(ymin - 0.5f), r1 = ceilInt(ymax - 0.5f) - 1;
    if (r0 < t.first) r0 = t.first;
    if (r1 >= t.first + t.rows) r1 = t.first + t.rows - 1;
    if (r0 > r1) return;

    const float d1x = b.x - a.x, d1y = b.y - a.y, d2x = c.x - a.x, d2y = c.y - a.y;
    const float area = d1x * d2y - d2x * d1y;
    if (std::fabs(area) < 1e-6f) return;

    // Sort the corners by rank (the three points are distinct: the area is not zero).
    const int ba = before(b, a), ca = before(c, a), cb = before(c, b);
    const Point* sorted[3];
    sorted[ba + ca] = &a;
    sorted[1 - ba + cb] = &b;
    sorted[2 - ca - cb] = &c;
    const Point* const top = sorted[0];
    const Point* const mid = sorted[1];
    const Point* const bot = sorted[2];
    const float slopeLong = bot->y > top->y ? (bot->x - top->x) / (bot->y - top->y) : 0.f;
    const float slopeUp = mid->y > top->y ? (mid->x - top->x) / (mid->y - top->y) : 0.f;
    const float slopeLow = bot->y > mid->y ? (bot->x - mid->x) / (bot->y - mid->y) : 0.f;

    const uint32_t q0 = shade & 255, q1 = (shade >> 8) & 255, q2 = (shade >> 16) & 255;
    const bool flat = q0 == q1 && q1 == q2;
    const uint32_t* lut = t.lut + static_cast<size_t>(shade >> 24) * 256;
    // Depth and shade gradients are only needed once a sample is really covered (most tiny triangles cover none).
    bool ready = false;
    float dzdx = 0, dzdy = 0, dsdx = 0, dsdy = 0;
    for (int r = r0; r <= r1; ++r) {
        const float yc = static_cast<float>(r) + 0.5f;
        const float xl = top->x + (yc - top->y) * slopeLong;
        const float xs = yc < mid->y ? top->x + (yc - top->y) * slopeUp : mid->x + (yc - mid->y) * slopeLow;
        int i0 = ceilInt((xl < xs ? xl : xs) - 0.5f), i1 = ceilInt((xl < xs ? xs : xl) - 0.5f) - 1;
        if (i0 < 0) i0 = 0;
        if (i1 >= t.width) i1 = t.width - 1;
        if (i0 > i1) continue;
        if (!ready) {
            ready = true;
            const float inv = 1.f / area;
            const float dz1 = b.z - a.z, dz2 = c.z - a.z;
            dzdx = (dz1 * d2y - dz2 * d1y) * inv;
            dzdy = (dz2 * d1x - dz1 * d2x) * inv;
            if (!flat) {
                const float s1 = static_cast<float>(q1) - static_cast<float>(q0), s2 = static_cast<float>(q2) - static_cast<float>(q0);
                dsdx = (s1 * d2y - s2 * d1y) * inv;
                dsdy = (s2 * d1x - s1 * d2x) * inv;
            }
        }
        const size_t row = static_cast<size_t>(r - t.first) * static_cast<size_t>(t.width) + static_cast<size_t>(i0);
        float* d = t.depth + row;
        uint32_t* p = t.color + row;
        const float fx = static_cast<float>(i0) + 0.5f - a.x, fy = yc - a.y;
        float z = a.z + dzdx * fx + dzdy * fy;
        if (flat) {
            const uint32_t color = lut[q0];
            for (int i = i0; i <= i1; ++i, ++d, ++p, z += dzdx)
                if (z > *d) { *d = z; *p = color; }
        } else {
            float s = static_cast<float>(q0) + dsdx * fx + dsdy * fy;
            for (int i = i0; i <= i1; ++i, ++d, ++p, z += dzdx, s += dsdx)
                if (z > *d) {
                    int q = static_cast<int>(s + 0.5f);
                    if (q < 0) q = 0;
                    if (q > 255) q = 255;
                    *d = z;
                    *p = lut[q];
                }
        }
    }
}

// Triangle soups (STL) repeat every corner: `rep[i]` is the first point at the same position as point i.
std::vector<UINT> weld(const Point* P, size_t np) {
    std::vector<UINT> rep(np);
    size_t capacity = 16;
    while (capacity < np * 2) capacity <<= 1;
    std::vector<UINT> table(capacity, ~0u);
    const size_t mask = capacity - 1;
    for (size_t i = 0; i < np; ++i) {
        uint32_t k[3];
        std::memcpy(k, &P[i], sizeof k);
        uint32_t h = k[0] * 0x9E3779B1u;
        h = (h ^ (h >> 15)) + k[1] * 0x85EBCA77u;
        h = (h ^ (h >> 13)) + k[2] * 0xC2B2AE3Du;
        h ^= h >> 16;
        size_t probes = 0;
        for (size_t slot = h & mask;; slot = (slot + 1) & mask) {
            const UINT at = table[slot];
            if (at == ~0u) { table[slot] = rep[i] = static_cast<UINT>(i); break; }
            if (P[at].x == P[i].x && P[at].y == P[i].y && P[at].z == P[i].z) { rep[i] = at; break; }
            if (++probes == 32) { rep[i] = static_cast<UINT>(i); break; }   // crafted collisions: stay unwelded
        }
    }
    return rep;
}

// First and last slice (first | last << 8) of sample rows that a triangle can touch; kNoSpan when no sample centre lies
// inside its bounding box, so most sub-sample triangles of huge meshes never reach the rasteriser.
uint16_t spanOf(const Point& a, const Point& b, const Point& c, int size, int sliceRows) {
    float ymin = a.y < b.y ? a.y : b.y, ymax = a.y < b.y ? b.y : a.y;
    if (c.y < ymin) ymin = c.y;
    if (c.y > ymax) ymax = c.y;
    float xmin = a.x < b.x ? a.x : b.x, xmax = a.x < b.x ? b.x : a.x;
    if (c.x < xmin) xmin = c.x;
    if (c.x > xmax) xmax = c.x;
    int r0 = ceilInt(ymin - 0.5f), r1 = ceilInt(ymax - 0.5f) - 1;
    int c0 = ceilInt(xmin - 0.5f), c1 = ceilInt(xmax - 0.5f) - 1;
    if (r0 < 0) r0 = 0;
    if (r1 >= size) r1 = size - 1;
    if (c0 < 0) c0 = 0;
    if (c1 >= size) c1 = size - 1;
    if (r0 > r1 || c0 > c1) return kNoSpan;
    return static_cast<uint16_t>((r0 / sliceRows) | ((r1 / sliceRows) << 8));
}

struct Frame {
    int side, n;                    // pixels per edge and samples per pixel edge
    bool backdrop, dark;
    float scale, ox, oy;            // sample = origin + scale * view coordinate
    bool shadow;
    float zg, invAx2, invAy2;       // ground plane height and squared inverse radii of the shadow ellipse
    int sx0, sy0, sx1, sy1;         // pixel box of the shadow
};

template <int N>
void resolveRows(const Frame& f, const Target& t, int py0, int py1, BYTE* bits) {
    constexpr unsigned n2 = N * N;
    const int side = f.side;
    const float invScale = 1.f / f.scale;
    // Previews get a faint radial glow that fades to transparent, so the bitmap blends into any window colour.
    const float glow[3] = {f.dark ? 70.f : 214.f, f.dark ? 92.f : 226.f, f.dark ? 128.f : 244.f};
    const float glowAlpha = f.dark ? 0.50f : 0.55f;
    const float shadowMax = f.backdrop ? (f.dark ? 0.55f : 0.26f) : 0.20f;
    const float half = .5f * static_cast<float>(side), invReach = 1.f / (0.7f * static_cast<float>(side) * 0.7f * static_cast<float>(side));
    for (int py = py0; py < py1; ++py) {
        const float gy = (static_cast<float>(py) + 0.5f - half);
        const float Y = (f.oy - (static_cast<float>(py) + 0.5f) * static_cast<float>(N)) * invScale;
        const bool shadowRow = f.shadow && py >= f.sy0 && py <= f.sy1;
        BYTE* dst = bits + static_cast<size_t>(py) * static_cast<size_t>(side) * 4;
        const uint32_t* rowSamples = t.color + static_cast<size_t>(py * N - t.first) * static_cast<size_t>(t.width);
        for (int px = 0; px < side; ++px, dst += 4) {
            unsigned sb = 0, sg = 0, sr = 0, sa = 0;
            const uint32_t* s = rowSamples + static_cast<size_t>(px) * N;
            for (int dy = 0; dy < N; ++dy, s += t.width)
                for (int dx = 0; dx < N; ++dx) {
                    const uint32_t v = s[dx];
                    sb += v & 255; sg += (v >> 8) & 255; sr += (v >> 16) & 255; sa += v >> 24;
                }
            const unsigned cb = (sb + n2 / 2) / n2, cg = (sg + n2 / 2) / n2, cr = (sr + n2 / 2) / n2, ca = (sa + n2 / 2) / n2;
            if (ca == 255) {        // fully covered: nothing shows through
                dst[0] = static_cast<BYTE>(cb); dst[1] = static_cast<BYTE>(cg); dst[2] = static_cast<BYTE>(cr); dst[3] = 255;
                continue;
            }
            const bool shadowPixel = shadowRow && px >= f.sx0 && px <= f.sx1;
            if (!sa && !f.backdrop && !shadowPixel) {        // empty and nothing behind it
                std::memset(dst, 0, 4);
                continue;
            }
            float shade = 0;
            if (shadowPixel) {
                const float X = ((static_cast<float>(px) + 0.5f) * static_cast<float>(N) - f.ox) * invScale;
                const float gx = (2.f * f.zg - 1.41421356f * X - 2.44948974f * Y) * 0.5f;
                const float gz = (1.41421356f * X - 2.44948974f * Y + 2.f * f.zg) * 0.5f;
                const float r2 = gx * gx * f.invAx2 + gz * gz * f.invAy2;
                if (r2 < 1.56f) {
                    float u = (1.56f - r2) * (1.f / 1.26f);
                    if (u > 1.f) u = 1.f;
                    shade = shadowMax * u * u * (3.f - 2.f * u);
                }
            }
            // Under-layer in premultiplied 0..255: glow, then the black shadow over it.
            float ga = 0;
            if (f.backdrop) {
                const float gx = static_cast<float>(px) + 0.5f - half;
                const float u = 1.f - (gx * gx + gy * gy) * invReach;
                if (u > 0) ga = glowAlpha * u * u;
            }
            const float keep = 1.f - shade;
            const unsigned ub = static_cast<unsigned>(glow[2] * ga * keep + 0.5f), ug = static_cast<unsigned>(glow[1] * ga * keep + 0.5f),
                ur = static_cast<unsigned>(glow[0] * ga * keep + 0.5f),
                ua = static_cast<unsigned>((ga + shade - ga * shade) * 255.f + 0.5f);
            const unsigned rest = 255 - ca;
            dst[0] = static_cast<BYTE>(std::min(255u, cb + (ub * rest + 127) / 255));
            dst[1] = static_cast<BYTE>(std::min(255u, cg + (ug * rest + 127) / 255));
            dst[2] = static_cast<BYTE>(std::min(255u, cr + (ur * rest + 127) / 255));
            dst[3] = static_cast<BYTE>(std::min(255u, ca + (ua * rest + 127) / 255));
        }
    }
}

void resolve(const Frame& f, const Target& t, int py0, int py1, BYTE* bits) {
    if (f.n == 2) resolveRows<2>(f, t, py0, py1, bits);
    else if (f.n == 3) resolveRows<3>(f, t, py0, py1, bits);
    else resolveRows<4>(f, t, py0, py1, bits);
}
}

Result<Bitmap> renderMesh(Mesh& mesh, UINT side, const RenderOptions& options) try {
    const size_t np = mesh.points.size(), nf = mesh.faces.size();
    if (side < 8 || !np || !nf) return fail("Degenerate mesh");
    Point* const P = mesh.points.data();
    const Face* const F = mesh.faces.data();
    constexpr float inf = std::numeric_limits<float>::infinity();
    const unsigned threads = nf >= kParallelFaces ? (options.threads ? std::min(options.threads, kMaxThreads) : workerCount()) : 1;
    const auto pieces = [](size_t count) { return (count + kChunk - 1) / kChunk; };
    const auto pieceEnd = [](size_t piece, size_t count) { return std::min(count, (piece + 1) * kChunk); };

    // Centre on the bounding box and normalise to unit size, then rotate into the view basis:
    // x right, y up, z towards the viewer (camera at (+1,+1,+1) looking at the origin).
    struct Box { float lo[3], hi[3]; };
    std::vector<Box> boxes(pieces(np));
    parallelFor(boxes.size(), threads, [&](size_t piece, unsigned) {
        Box& box = boxes[piece];
        for (int k = 0; k < 3; ++k) { box.lo[k] = inf; box.hi[k] = -inf; }
        for (size_t i = piece * kChunk, stop = pieceEnd(piece, np); i < stop; ++i) {
            const Point& p = P[i];
            const float sum = p.x + p.y + p.z;
            if (!(sum - sum == 0.f)) continue;
            if (p.x < box.lo[0]) box.lo[0] = p.x;
            if (p.x > box.hi[0]) box.hi[0] = p.x;
            if (p.y < box.lo[1]) box.lo[1] = p.y;
            if (p.y > box.hi[1]) box.hi[1] = p.y;
            if (p.z < box.lo[2]) box.lo[2] = p.z;
            if (p.z > box.hi[2]) box.hi[2] = p.z;
        }
    });
    float lo[3] = {inf, inf, inf}, hi[3] = {-inf, -inf, -inf};
    for (const Box& box : boxes)
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], box.lo[k]);
            hi[k] = std::max(hi[k], box.hi[k]);
        }
    if (!(lo[0] <= hi[0])) return fail("Degenerate mesh");
    const float extent = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});
    if (!(extent > 0) || !(extent < 1e30f)) return fail("Degenerate mesh");
    const float cx = .5f * (lo[0] + hi[0]), cy = .5f * (lo[1] + hi[1]), cz = .5f * (lo[2] + hi[2]), k = 1.f / extent;
    parallelFor(pieces(np), threads, [&](size_t piece, unsigned) {
        for (size_t i = piece * kChunk, stop = pieceEnd(piece, np); i < stop; ++i) {
            Point& p = P[i];
            const float x = (p.x - cx) * k, y = (p.y - cy) * k, z = (p.z - cz) * k;
            p = {(y - x) * 0.70710678f, 0.81649658f * z - 0.40824829f * (x + y), 0.57735027f * (x + y + z)};
        }
    });
    const float footprintX = (hi[0] - lo[0]) * k, footprintY = (hi[1] - lo[1]) * k, height = (hi[2] - lo[2]) * k;

    bool smooth = np * 10 < nf * 29;     // shared vertices
    std::vector<UINT> rep;
    if (!smooth && nf <= kWeldFaces) { rep = weld(P, np); smooth = true; }
    const UINT* const R = rep.empty() ? nullptr : rep.data();

    // Face normals (view space, zero for invalid faces), the sums that classify the mesh, and the extent of what is drawn.
    struct Sums {
        double positive = 0, negative = 0, volume = 0, spanSum = 0;
        float minX = std::numeric_limits<float>::infinity(), maxX = -std::numeric_limits<float>::infinity(),
            minY = std::numeric_limits<float>::infinity(), maxY = -std::numeric_limits<float>::infinity();
    };
    std::vector<Point> faceNormals(nf);
    Point* const FN = faceNormals.data();
    std::vector<Sums> sums(pieces(nf));
    parallelFor(sums.size(), threads, [&](size_t piece, unsigned) {
        Sums& sum = sums[piece];
        for (size_t i = piece * kChunk, stop = pieceEnd(piece, nf); i < stop; ++i) {
            const Face& f = F[i];
            if (f[0] >= np || f[1] >= np || f[2] >= np) continue;
            const Point& a = P[f[0]];
            const Point& b = P[f[1]];
            const Point& c = P[f[2]];
            const float e1x = b.x - a.x, e1y = b.y - a.y, e1z = b.z - a.z, e2x = c.x - a.x, e2y = c.y - a.y, e2z = c.z - a.z;
            const float nx = e1y * e2z - e1z * e2y, ny = e1z * e2x - e1x * e2z, nz = e1x * e2y - e1y * e2x;
            const float len2 = nx * nx + ny * ny + nz * nz;
            if (!(len2 > 1e-30f && len2 < 1e30f)) continue;
            FN[i] = {nx, ny, nz};
            if (nz > 0) sum.positive += nz; else sum.negative -= nz;
            sum.volume += a.x * nx + a.y * ny + a.z * nz;       // a . (b x c) = a . ((b - a) x (c - a))
            float xmin = a.x < b.x ? a.x : b.x, xmax = a.x < b.x ? b.x : a.x, ymin = a.y < b.y ? a.y : b.y,
                ymax = a.y < b.y ? b.y : a.y;
            if (c.x < xmin) xmin = c.x;
            if (c.x > xmax) xmax = c.x;
            if (c.y < ymin) ymin = c.y;
            if (c.y > ymax) ymax = c.y;
            sum.spanSum += (xmax - xmin) + (ymax - ymin);
            if (xmin < sum.minX) sum.minX = xmin;
            if (xmax > sum.maxX) sum.maxX = xmax;
            if (ymin < sum.minY) sum.minY = ymin;
            if (ymax > sum.maxY) sum.maxY = ymax;
        }
    });
    double positive = 0, negative = 0, volume = 0, spanSum = 0;
    float minX = inf, maxX = -inf, minY = inf, maxY = -inf;
    for (const Sums& sum : sums) {
        positive += sum.positive;
        negative += sum.negative;
        volume += sum.volume;
        spanSum += sum.spanSum;
        minX = std::min(minX, sum.minX);
        maxX = std::max(maxX, sum.maxX);
        minY = std::min(minY, sum.minY);
        maxY = std::max(maxY, sum.maxY);
    }

    // Fit the drawn faces to the canvas.
    if (!(minX <= maxX)) return fail("Degenerate mesh");
    const float spanX = maxX - minX, spanY = maxY - minY;
    const int n = side <= 160 ? 4 : side <= 400 ? 3 : 2;
    const float sideF = static_cast<float>(side);
    const float scale = sideF * (1.f - 2.f * kMargin) * static_cast<float>(n) / std::max(spanX, spanY);
    if (!(scale > 0) || !(scale < 1e30f)) return fail("Degenerate mesh");

    // Limit overdraw from overlapping, full-frame triangles in untrusted meshes (estimated covered samples).
    const double samples = static_cast<double>(side) * n;
    const double budget = 48e6 + 8.0 * samples * samples;
    const double areaSum = 0.5 * (positive + negative);
    if (areaSum * scale * scale + spanSum * scale + static_cast<double>(nf) > budget)
        return fail("Mesh overdraw limit exceeded");

    // Screen space: x, y in samples (y down), z = nearness in samples.
    const float ox = sideF * static_cast<float>(n) * .5f - scale * (minX + maxX) * .5f;
    const float oy = sideF * static_cast<float>(n) * .5f + scale * (minY + maxY) * .5f;
    parallelFor(pieces(np), threads, [&](size_t piece, unsigned) {
        for (size_t i = piece * kChunk, stop = pieceEnd(piece, np); i < stop; ++i) {
            Point& p = P[i];
            p = {ox + scale * p.x, oy - scale * p.y, scale * p.z};
        }
    });

    // Smooth surfaces: area-weighted vertex normals. Every worker owns a range of vertices and visits all faces, so the
    // sums are taken in face order whatever the number of threads.
    std::vector<Point> normals;
    std::vector<BYTE> cornerShade;      // the quantised brightness of every vertex normal
    if (smooth) {
        normals.assign(np, {0, 0, 0});
        Point* const N = normals.data();
        const size_t ranges = threads, per = (np + ranges - 1) / ranges;
        parallelFor(ranges, threads, [&](size_t range, unsigned) {
            const size_t v0 = range * per, owned = std::min(np, v0 + per) - std::min(np, v0);
            for (size_t i = 0; i < nf; ++i) {
                const Point& fn = FN[i];
                if (fn.x == 0 && fn.y == 0 && fn.z == 0) continue;
                const Face& f = F[i];
                for (size_t v = 0; v < 3; ++v) {
                    const size_t at = R ? R[f[v]] : f[v];
                    if (at - v0 < owned) {
                        Point& m = N[at];
                        m.x += fn.x; m.y += fn.y; m.z += fn.z;
                    }
                }
            }
        });
        cornerShade.resize(np);
        BYTE* const shades = cornerShade.data();
        parallelFor(pieces(np), threads, [&](size_t piece, unsigned) {
            for (size_t i = piece * kChunk, stop = pieceEnd(piece, np); i < stop; ++i) {
                Point& v = N[i];
                const float len2 = v.x * v.x + v.y * v.y + v.z * v.z;
                if (len2 > 1e-30f) {
                    const float s = 1.f / std::sqrt(len2);
                    v = {v.x * s, v.y * s, v.z * s};
                } else v = {0, 0, 0};
                shades[i] = static_cast<BYTE>(quantise(brightness(v.x, v.y, v.z)));
            }
        });
    }
    const Point* const N = normals.data();

    // Closed solids (as much surface facing the viewer as away, consistently wound) skip their back faces.
    bool cull = false;
    float orient = 1.f;
    if (smooth && positive > 0 && negative > 0 && std::fabs(positive - negative) <= 0.05 * (positive + negative)) {
        const size_t step = std::max<size_t>(1, nf / 65536);
        size_t tested = 0, bad = 0;
        for (size_t i = 0; i < nf; i += step) {
            const Point& fn = FN[i];
            const float len2 = fn.x * fn.x + fn.y * fn.y + fn.z * fn.z;
            if (len2 == 0) continue;
            const Face& f = F[i];
            const float limit = 0.1f * std::sqrt(len2);
            ++tested;
            for (size_t v = 0; v < 3; ++v) {
                const Point& m = N[R ? R[f[v]] : f[v]];
                // A face is at odds with its neighbours when it points against the smoothed normal of a corner; a
                // sharp corner (the tip of a spire) may leave it perpendicular, which is still consistent.
                if (fn.x * m.x + fn.y * m.y + fn.z * m.z < -limit) { ++bad; break; }
            }
        }
        cull = bad * 500 <= tested;
        orient = volume < 0 ? -1.f : 1.f;
    }

    // The canvas is drawn in slices of pixel rows (one z-buffer each, so memory stays bounded and slices can be drawn
    // in parallel).
    const int size = static_cast<int>(side) * n;       // samples per edge
    const int slicePixels = std::min(static_cast<int>(side),
        std::clamp(static_cast<int>(kSliceSamples / (static_cast<size_t>(size) * static_cast<size_t>(n))), 8, kMaxSlicePixels));
    const int sliceRows = slicePixels * n;
    const int slices = (static_cast<int>(side) + slicePixels - 1) / slicePixels;

    // Pass B: culling, per-vertex brightness packed with the palette index into one word per face, and the slices a
    // face touches.
    const bool painted = mesh.colors.size() == nf && !mesh.palette.empty();
    const auto lut = buildLut(mesh);
    const BYTE* const colors = painted ? mesh.colors.data() : nullptr;
    const size_t paletteSize = std::max<size_t>(mesh.palette.size(), 1);
    std::vector<uint32_t> shade(nf);
    std::vector<uint16_t> spans(nf);
    struct Count { size_t drawn = 0, culled = 0; };
    std::vector<Count> counts(pieces(nf));
    parallelFor(counts.size(), threads, [&](size_t piece, unsigned) {
        Count& count = counts[piece];
        for (size_t i = piece * kChunk, stop = pieceEnd(piece, nf); i < stop; ++i) {
            const Point& fn = FN[i];
            const float nz = fn.z;
            if (nz == 0 || (cull && nz * orient <= 0)) { spans[i] = kNoSpan; ++count.culled; continue; }
            const Face& f = F[i];
            const float side_ = nz > 0 ? 1.f : -1.f;
            const float len2 = fn.x * fn.x + fn.y * fn.y + fn.z * fn.z;
            uint32_t q0 = 0, q1 = 0, q2 = 0;
            bool flat = true;
            if (smooth) {
                const size_t v0 = R ? R[f[0]] : f[0], v1 = R ? R[f[1]] : f[1], v2 = R ? R[f[2]] : f[2];
                const Point& m0 = N[v0];
                const Point& m1 = N[v1];
                const Point& m2 = N[v2];
                // Vertex normals within the crease angle of the face normal are smoothed (compared without a square root).
                const float d0 = fn.x * m0.x + fn.y * m0.y + fn.z * m0.z, d1 = fn.x * m1.x + fn.y * m1.y + fn.z * m1.z,
                    d2 = fn.x * m2.x + fn.y * m2.y + fn.z * m2.z, need = kCrease * kCrease * len2;
                if (d0 > 0 && d1 > 0 && d2 > 0 && d0 * d0 >= need && d1 * d1 >= need && d2 * d2 >= need) {
                    if (side_ > 0) {
                        q0 = cornerShade[v0];
                        q1 = cornerShade[v1];
                        q2 = cornerShade[v2];
                    } else {
                        q0 = quantise(brightness(-m0.x, -m0.y, -m0.z));
                        q1 = quantise(brightness(-m1.x, -m1.y, -m1.z));
                        q2 = quantise(brightness(-m2.x, -m2.y, -m2.z));
                    }
                    flat = false;
                }
            }
            if (flat) {
                const float inv = side_ / std::sqrt(len2);
                q0 = q1 = q2 = quantise(brightness(fn.x * inv, fn.y * inv, nz * inv));
            }
            const uint32_t palette = colors && colors[i] < paletteSize ? colors[i] : 0;
            shade[i] = q0 | q1 << 8 | q2 << 16 | palette << 24;
            ++count.drawn;
            spans[i] = spanOf(P[f[0]], P[f[1]], P[f[2]], size, sliceRows);
        }
    });
    size_t drawn = 0, culled = 0;
    for (const Count& count : counts) { drawn += count.drawn; culled += count.culled; }
    if (options.stats) *options.stats = {drawn, culled, smooth};
    if (!drawn) return fail("Degenerate mesh");
    std::vector<Point>().swap(faceNormals);
    std::vector<Point>().swap(normals);
    std::vector<BYTE>().swap(cornerShade);

    Frame frame{};
    frame.side = static_cast<int>(side);
    frame.n = n;
    frame.backdrop = options.backdrop;
    frame.dark = !lightTheme();
    frame.scale = scale;
    frame.ox = ox;
    frame.oy = oy;
    frame.zg = -height * .5f;
    const float ax = std::max(0.46f * footprintX, 0.12f * std::max(footprintX, footprintY)),
        ay = std::max(0.46f * footprintY, 0.12f * std::max(footprintX, footprintY));
    frame.shadow = height > 0 || footprintX > 0 || footprintY > 0;
    if (frame.shadow) {
        frame.invAx2 = 1.f / (ax * ax);
        frame.invAy2 = 1.f / (ay * ay);
        // Screen box of the ellipse (radius 1.25): centre (0, 2 zg / sqrt 6), half extents from the axes.
        const float reach = 1.25f * std::sqrt(ax * ax + ay * ay);
        const float halfX = reach * 0.70710678f, halfY = reach * 0.40824829f;
        const float centreY = 2.f * frame.zg * 0.40824829f;
        const float perPixel = 1.f / static_cast<float>(n);
        frame.sx0 = std::max(0, static_cast<int>((ox + scale * -halfX) * perPixel) - 1);
        frame.sx1 = std::min(static_cast<int>(side) - 1, static_cast<int>((ox + scale * halfX) * perPixel) + 1);
        frame.sy0 = std::max(0, static_cast<int>((oy - scale * (centreY + halfY)) * perPixel) - 1);
        frame.sy1 = std::min(static_cast<int>(side) - 1, static_cast<int>((oy - scale * (centreY - halfY)) * perPixel) + 1);
    }

    auto out = dib(side, side);
    const unsigned workers = std::min(threads, static_cast<unsigned>(slices));
    const size_t planeCells = static_cast<size_t>(sliceRows) * static_cast<size_t>(size);
    struct Plane {
        std::vector<float> depth;
        std::vector<uint32_t> color;
    };
    std::vector<Plane> planes(workers);
    for (Plane& plane : planes) {
        plane.depth.resize(planeCells);
        plane.color.resize(planeCells);
    }
    const uint16_t* const spanData = spans.data();
    const uint32_t* const shades = shade.data();
    parallelFor(static_cast<size_t>(slices), workers, [&](size_t slice, unsigned worker) {
        Plane& plane = planes[worker];
        const int py0 = static_cast<int>(slice) * slicePixels, py1 = std::min(static_cast<int>(side), py0 + slicePixels);
        const Target target{size, py0 * n, (py1 - py0) * n, plane.depth.data(), plane.color.data(), lut.data()};
        const size_t cells = static_cast<size_t>(target.rows) * static_cast<size_t>(size);
        std::fill_n(plane.depth.data(), cells, -inf);
        std::memset(plane.color.data(), 0, cells * sizeof(uint32_t));
        for (size_t i = 0; i < nf; ++i) {
            const unsigned span = spanData[i];
            if ((span & 255u) > slice || (span >> 8) < slice) continue;
            const Face& f = F[i];
            fillTriangle(P[f[0]], P[f[1]], P[f[2]], shades[i], target);
        }
        resolve(frame, target, py0, py1, out.bits);
    });
    return out;
} catch (const wil::ResultException& e) {
    return fail("Cannot render the model", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Cannot render the model", E_OUTOFMEMORY);
}
}
#pragma optimize("", on)
