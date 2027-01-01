#include "harness.h"
#include "mesh.h"
#include <psapi.h>
#include <atomic>
#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>
#include <set>
#include <thread>

// The software renderer (geom::renderMesh) on hand-made meshes: camera, shading, culling, depth order, anti-aliasing,
// limits, speed and memory; plus the STL/OBJ/PLY/OFF/3MF handler that draws with it. The extra 3D formats (glTF, AMF,
// Collada, VRML, X3D) are covered by t_mesh.cpp.
namespace {
using namespace tests;
using namespace eve;
using geom::Face;
using geom::Mesh;
using geom::Point;
using geom::RenderStats;

template<class T> float f(T v) { return static_cast<float>(v); }
void require(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}
double secondsSince(std::chrono::steady_clock::time_point since) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
}

// ---- Meshes (Z up, counter-clockwise seen from outside) --------------------------------------------------------
Mesh meshOf(std::initializer_list<Point> points, std::initializer_list<Face> faces) {
    Mesh m;
    for (const auto& p : points) m.vertex(p);
    for (const auto& t : faces) m.face(t[0], t[1], t[2]);
    return m;
}
// The unit cube; `colours` (0xRRGGBB per quad: bottom, roof, y-, y+, x-, x+) paints its faces.
Mesh cube(bool insideOut = false, const std::array<UINT, 6>* colours = nullptr) {
    Mesh m;
    for (int i = 0; i < 8; ++i) m.vertex({(i & 1) ? 1.f : 0.f, (i & 2) ? 1.f : 0.f, (i & 4) ? 1.f : 0.f});
    static constexpr UINT quads[6][4]{{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
    for (size_t i = 0; i < 6; ++i) {
        const auto& q = quads[i];
        if (colours) m.paint((*colours)[i]);
        if (insideOut) { m.face(q[0], q[2], q[1]); m.face(q[0], q[3], q[2]); }
        else { m.face(q[0], q[1], q[2]); m.face(q[0], q[2], q[3]); }
    }
    return m;
}
Mesh tetrahedron() {
    return meshOf({{0, 0, 0}, {2, 0, 0}, {0, 2, 0}, {0, 0, 2}}, {{0, 2, 1}, {0, 3, 2}, {0, 1, 3}, {1, 2, 3}});
}
Mesh pyramid(float height) {                    // square base on z = 0, apex above the centre
    return meshOf({{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}, {0, 0, height}},
                  {{0, 2, 1}, {0, 3, 2}, {0, 1, 4}, {1, 2, 4}, {2, 3, 4}, {3, 0, 4}});
}
Mesh torus(int n, int m) {                      // a smooth closed surface with many shades
    Mesh mesh;
    constexpr float tau = 2 * std::numbers::pi_v<float>;
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < m; ++j) {
            const float u = tau * f(i) / f(n), v = tau * f(j) / f(m);
            const float ring = 2.f + 0.7f * std::cos(v);
            mesh.vertex({ring * std::cos(u), ring * std::sin(u), 0.7f * std::sin(v)});
        }
    const auto at = [&](int i, int j) { return static_cast<UINT>((i % n) * m + j % m); };
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < m; ++j) {
            mesh.face(at(i, j), at(i + 1, j), at(i + 1, j + 1));
            mesh.face(at(i, j), at(i + 1, j + 1), at(i, j + 1));
        }
    return mesh;
}
// Three private points per triangle, like an STL file; `jitter` moves every corner a little so nothing can be welded.
Mesh soup(const Mesh& mesh, float jitter = 0) {
    Mesh out;
    float wobble = jitter;
    for (const auto& t : mesh.faces) {
        const auto base = static_cast<UINT>(out.points.size());
        for (const auto i : t) {
            const auto p = mesh.points[i];
            out.vertex({p.x + wobble, p.y - wobble, p.z + wobble});
            wobble += jitter;
        }
        out.face(base, base + 1, base + 2);
    }
    return out;
}
Mesh scaled(const Mesh& mesh, float sx, float sy, float sz, float shift = 0) {
    Mesh out;
    for (const auto& p : mesh.points) out.vertex({p.x * sx + shift, p.y * sy + shift, p.z * sz + shift});
    out.faces = mesh.faces;
    return out;
}
// The unit square on z = 0 as cells x cells quads whose inner corners wobble by `wobble` cells.
Mesh grid(int cells, float wobble) {
    Mesh m;
    for (int j = 0; j <= cells; ++j)
        for (int i = 0; i <= cells; ++i) {
            const bool inner = i > 0 && j > 0 && i < cells && j < cells;
            const float dx = inner ? wobble * std::sin(f(i * 7 + j * 13)) : 0.f, dy = inner ? wobble * std::cos(f(i * 11 + j * 5)) : 0.f;
            m.vertex({(f(i) + dx) / f(cells), (f(j) + dy) / f(cells), 0.f});
        }
    const auto at = [&](int i, int j) { return static_cast<UINT>(j * (cells + 1) + i); };
    for (int j = 0; j < cells; ++j)
        for (int i = 0; i < cells; ++i) {
            if ((i + j) & 1) {
                m.face(at(i, j), at(i + 1, j), at(i + 1, j + 1));
                m.face(at(i, j), at(i + 1, j + 1), at(i, j + 1));
            } else {
                m.face(at(i, j), at(i + 1, j), at(i, j + 1));
                m.face(at(i + 1, j), at(i + 1, j + 1), at(i, j + 1));
            }
        }
    return m;
}
// A wavy terrain of cells x cells quads (two triangles each) on the unit square: the big, open, smooth mesh.
Mesh heightField(int cells) {
    Mesh m;
    m.points.reserve(static_cast<size_t>(cells + 1) * static_cast<size_t>(cells + 1));
    m.faces.reserve(2 * static_cast<size_t>(cells) * static_cast<size_t>(cells));
    for (int j = 0; j <= cells; ++j)
        for (int i = 0; i <= cells; ++i) {
            const float u = f(i) / f(cells), v = f(j) / f(cells);
            m.vertex({u, v, 0.08f * std::sin(14 * u) * std::cos(11 * v) + 0.05f * std::sin(40 * (u + v))});
        }
    const auto at = [&](int i, int j) { return static_cast<UINT>(j * (cells + 1) + i); };
    for (int j = 0; j < cells; ++j)
        for (int i = 0; i < cells; ++i) {
            m.face(at(i, j), at(i + 1, j), at(i + 1, j + 1));
            m.face(at(i, j), at(i + 1, j + 1), at(i, j + 1));
        }
    return m;
}

// ---- Rendering and measuring -----------------------------------------------------------------------------------
Bitmap draw(Mesh mesh, UINT side = 160, RenderStats* stats = nullptr, bool backdrop = false) {
    return take(geom::renderMesh(mesh, side, {.backdrop = backdrop, .stats = stats}));
}
struct Footprint {
    size_t count{};
    double cx{}, cy{};
    UINT x0 = ~0u, y0 = ~0u, x1{}, y1{};
    UINT width() const { return count ? x1 - x0 + 1 : 0; }
    UINT height() const { return count ? y1 - y0 + 1 : 0; }
};
// Pixels at least `threshold` opaque: the model (fully covered pixels by default), not its soft shadow.
Footprint footprint(const Bitmap& image, BYTE threshold = 250) {
    Footprint r;
    for (UINT y = 0; y < image.height; ++y)
        for (UINT x = 0; x < image.width; ++x) {
            if (pixel(image, x, y)[3] < threshold) continue;
            ++r.count;
            r.cx += x + 0.5;
            r.cy += y + 0.5;
            r.x0 = std::min(r.x0, x);
            r.x1 = std::max(r.x1, x);
            r.y0 = std::min(r.y0, y);
            r.y1 = std::max(r.y1, y);
        }
    if (r.count) {
        r.cx /= static_cast<double>(r.count);
        r.cy /= static_cast<double>(r.count);
    }
    return r;
}
// Pixels with a channel that differs by more than `tolerance`.
size_t differing(const Bitmap& a, const Bitmap& b, int tolerance = 2) {
    CHECK(a.width == b.width && a.height == b.height);
    size_t count = 0;
    for (size_t i = 0; i < size_t(a.width) * a.height; ++i) {
        bool differs = false;
        for (size_t c = 0; c < 4; ++c) differs |= std::abs(int(a.bits[4 * i + c]) - int(b.bits[4 * i + c])) > tolerance;
        count += differs;
    }
    return count;
}
double luma(const std::array<BYTE, 4>& p) { return 0.114 * p[0] + 0.587 * p[1] + 0.299 * p[2]; }
// Covered area in pixels of a flat-coloured model drawn without a backdrop: the premultiplied colour relative to a
// fully covered pixel (the soft shadow is black, so it adds nothing).
double coverage(const Bitmap& image) {
    const auto where = footprint(image);
    const auto inner = pixel(image, static_cast<UINT>(where.cx), static_cast<UINT>(where.cy));
    double sum = 0;
    for (size_t i = 0; i < size_t(image.width) * image.height; ++i)
        sum += image.bits[4 * i] + image.bits[4 * i + 1] + image.bits[4 * i + 2];
    return sum / (inner[0] + inner[1] + inner[2]);
}
// Share of the model's pixels that lie in the lower half of its bounding box: a spire standing on its base is bottom
// heavy, an upside-down one top heavy.
double lowerShare(const Bitmap& image) {
    const auto box = footprint(image);
    const double middle = (box.y0 + box.y1 + 1) / 2.0;
    size_t lower = 0;
    for (UINT y = 0; y < image.height; ++y)
        for (UINT x = 0; x < image.width; ++x) lower += pixel(image, x, y)[3] >= 250 && y + 0.5 > middle;
    return static_cast<double>(lower) / static_cast<double>(box.count);
}
// Share of the model's pixels whose right neighbour has exactly the same colour: high for flat facets, lower where a
// smooth gradient runs across the surface.
double sameAsNeighbour(const Bitmap& image) {
    size_t total = 0, same = 0;
    for (UINT y = 0; y < image.height; ++y)
        for (UINT x = 0; x + 1 < image.width; ++x) {
            const auto a = pixel(image, x, y), b = pixel(image, x + 1, y);
            if (a[3] != 255 || b[3] != 255) continue;
            ++total;
            same += a == b;
        }
    return total ? static_cast<double>(same) / static_cast<double>(total) : 0.0;
}
bool nearModel(const Bitmap& image, UINT x, UINT y, UINT reach = 2) {
    for (UINT yy = y > reach ? y - reach : 0; yy <= std::min(y + reach, image.height - 1); ++yy)
        for (UINT xx = x > reach ? x - reach : 0; xx <= std::min(x + reach, image.width - 1); ++xx)
            if (pixel(image, xx, yy)[3] >= 250) return true;
    return false;
}
bool reddish(const std::array<BYTE, 4>& p) { return p[3] == 255 && p[2] > 60 && p[0] < 30 && p[1] < 30; }
bool greenish(const std::array<BYTE, 4>& p) { return p[3] == 255 && p[1] > 60 && p[0] < 30 && p[2] < 30; }
bool blueish(const std::array<BYTE, 4>& p) { return p[3] == 255 && p[0] > 60 && p[1] < 30 && p[2] < 30; }

// Isometric camera constants: the view is fitted so the larger screen extent spans 89 % of the canvas.
constexpr double kFit = 0.89;

// ---- Camera, lighting, anti-aliasing ----------------------------------------------------------------------------
EVE_TEST(mesh_render_single_triangle_geometry) {
    const UINT side = 200;
    RenderStats stats;
    const auto image = draw(meshOf({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 1, 2}}), side, &stats);
    CHECK(stats.drawn == 1 && stats.culled == 0);
    // Seen from (+1,+1,+1) this triangle is isosceles: a horizontal base of sqrt(2) view units, apex 1/sqrt(6) above.
    const double unit = kFit * side / std::numbers::sqrt2;
    const double area = 0.5 / std::numbers::sqrt3 * unit * unit;
    const auto where = footprint(image);
    CHECK(where.count > 0.9 * area && where.count < area);
    CHECK(std::abs(where.cx - side / 2.0) < 1);
    CHECK(std::abs(where.cy - (side / 2.0 + unit / (6 * std::sqrt(6.0)))) < 1.5);
    // Anti-aliasing is exact to a fraction of a pixel: the summed coverage is the analytic area.
    CHECK(std::abs(coverage(image) - area) < 0.01 * area);
}

EVE_TEST(mesh_render_edges_are_anti_aliased) {
    const auto image = draw(meshOf({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 1, 2}}), 120);
    std::set<BYTE> levels;
    size_t partial = 0;
    for (UINT y = 0; y < image.height; ++y)
        for (UINT x = 0; x < image.width; ++x) {
            const auto a = pixel(image, x, y)[3];
            if (a > 60 && a < 250) { ++partial; levels.insert(a); }
        }
    CHECK(partial > 150);
    CHECK(levels.size() >= 8);      // the two slanted edges cross every coverage level
}

EVE_TEST(mesh_render_cube_is_lit_from_the_upper_left) {
    const UINT side = 200;
    RenderStats stats;
    const auto image = draw(cube(), side, &stats);
    CHECK(stats.drawn == 6 && stats.culled == 6 && stats.smooth);
    // Face centres: the roof straight above the middle, the x+ wall on the left, the y+ wall on the right.
    const double unit = kFit * side / (2 * std::sqrt(2.0 / 3.0));
    const double mid = side / 2.0, rise = unit / std::sqrt(6.0), run = unit / (2 * std::numbers::sqrt2);
    const auto at = [&](double dx, double dy) {
        return pixel(image, static_cast<UINT>(mid + dx), static_cast<UINT>(mid + dy));
    };
    const auto roof = at(0, -rise), left = at(-run, rise / 2), right = at(run, rise / 2);
    CHECK(luma(roof) > luma(left) + 20 && luma(left) > luma(right) + 20);
    // Flat faces have one colour all over, and the model is the default light blue, lit from the upper left.
    for (const auto* face : {&roof, &left, &right}) CHECK((*face)[3] == 255 && (*face)[0] > (*face)[2]);
    for (int dy = -3; dy <= 3; ++dy)
        for (int dx = -3; dx <= 3; ++dx) {
            CHECK(at(dx, -rise + dy) == roof);
            CHECK(at(-run + dx, rise / 2 + dy) == left);
            CHECK(at(run + dx, rise / 2 + dy) == right);
        }
    // Painted faces keep their own colours under the same lighting.
    const std::array<UINT, 6> colours{0xffffff, 0xff0000, 0xffffff, 0x0000ff, 0xffffff, 0x00ff00};
    const auto painted = draw(cube(false, &colours), side);
    const auto tile = [&](double dx, double dy) {
        return pixel(painted, static_cast<UINT>(mid + dx), static_cast<UINT>(mid + dy));
    };
    const auto rgb = [](const std::array<BYTE, 4>& p) { return std::format("#{:02x}{:02x}{:02x}/{:02x}", p[2], p[1], p[0], p[3]); };
    const auto paintedRoof = tile(0, -rise), paintedLeft = tile(-run, rise / 2), paintedRight = tile(run, rise / 2);
    require(reddish(paintedRoof) && greenish(paintedLeft) && blueish(paintedRight),
        std::format("roof {} left {} right {}", rgb(paintedRoof), rgb(paintedLeft), rgb(paintedRight)));
}

EVE_TEST(mesh_render_keeps_its_margin_and_centres_every_shape) {
    struct Shape {
        Mesh mesh;
        UINT smallest;      // a needle is thinner than a sample on tiny canvases and may vanish there
    };
    std::vector<Shape> shapes;
    shapes.push_back({cube(), 8});
    shapes.push_back({scaled(cube(), 1, 1, 100), 160});     // a needle
    shapes.push_back({scaled(cube(), 100, 100, 1), 8});     // a plate
    shapes.push_back({scaled(cube(), 100, 1, 1), 160});     // a beam
    shapes.push_back({scaled(cube(), 1e6f, 1e6f, 1e6f, 1e5f), 8});
    shapes.push_back({scaled(torus(24, 12), 1e-6f, 1e-6f, 1e-6f), 8});
    shapes.push_back({pyramid(5), 8});
    shapes.push_back({tetrahedron(), 8});
    shapes.push_back({torus(24, 12), 8});
    for (const auto& [shape, smallest] : shapes)
        for (const UINT side : {8u, 16u, 33u, 96u, 160u, 161u, 256u, 400u, 401u, 512u, 1024u, 2048u}) {
            if (side < smallest) continue;
            const auto name = std::format("side {}, {} points, extent {}", side, shape.points.size(), shape.hi.x - shape.lo.x);
            const auto image = draw(shape, side);
            try { validate(image, side); }
            catch (const std::exception& e) { throw std::runtime_error(name + ": " + e.what()); }
            if (side < 96) continue;
            const auto box = footprint(image, 128);
            require(box.count > 0, name + ": nothing drawn");
            require(std::max(box.width(), box.height()) >= 0.8 * side, name + ": does not fill the canvas");
            require(box.x0 >= 3 && box.y0 >= 3 && box.x1 + 4 <= side && box.y1 + 4 <= side, name + ": no margin");
        }
}

EVE_TEST(mesh_render_is_the_same_picture_at_any_scale_and_offset) {
    const auto reference = draw(torus(24, 12), 160);
    const std::array<std::array<float, 2>, 4> transforms{{{1e-4f, 0.f}, {1e4f, 0.f}, {3.f, -50.f}, {250.f, 1e4f}}};
    for (const auto& [scale, shift] : transforms) {
        const auto image = draw(scaled(torus(24, 12), scale, scale, scale, shift), 160);
        require(differing(image, reference, 6) <= 60, std::format("scale {} shift {}", scale, shift));
    }
}

// ---- Culling and depth ------------------------------------------------------------------------------------------
EVE_TEST(mesh_render_culls_only_closed_consistent_solids) {
    RenderStats stats;
    const auto reference = draw(cube(), 160, &stats);
    CHECK(stats.drawn == 6 && stats.culled == 6);
    // Wound inside out it is still a closed solid: the same faces are drawn, lit the same way.
    CHECK(differing(draw(cube(true), 160, &stats), reference, 0) == 0);
    CHECK(stats.drawn == 6 && stats.culled == 6);
    // Tetrahedron: only the slanted face looks at the viewer.
    draw(tetrahedron(), 160, &stats);
    require(stats.drawn == 1 && stats.culled == 3, std::format("tetrahedron: drawn {} culled {}", stats.drawn, stats.culled));
    // Torus: roughly half of the faces turn away.
    const auto ring = torus(24, 12);
    draw(ring, 160, &stats);
    CHECK(stats.drawn + stats.culled == ring.faces.size() && stats.culled > ring.faces.size() / 3 && stats.drawn > ring.faces.size() / 3);

    // An open box (no lid) is not closed: every wall is drawn and the bottom shows from inside.
    auto open = cube();
    open.faces.erase(open.faces.begin() + 2, open.faces.begin() + 4);
    draw(std::move(open), 160, &stats);
    CHECK(stats.drawn == 10 && stats.culled == 0);

    // Inconsistent winding (a flipped roof) disables culling instead of punching holes; the picture is unchanged.
    auto flipped = cube();
    for (const size_t i : {size_t{2}, size_t{3}}) std::swap(flipped.faces[i][1], flipped.faces[i][2]);
    const auto image = draw(std::move(flipped), 160, &stats);
    CHECK(stats.drawn == 12 && stats.culled == 0);
    CHECK(differing(image, reference, 8) <= 24);

    // A lone triangle is two-sided: seen from behind it is lit like its front.
    const auto front = draw(meshOf({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 1, 2}}), 160, &stats);
    const auto back = draw(meshOf({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 2, 1}}), 160, &stats);
    CHECK(stats.drawn == 1 && differing(front, back, 0) == 0);
}

EVE_TEST(mesh_render_nearer_triangles_hide_farther_ones) {
    // A big red triangle and a small blue one lying within its screen footprint, lifted towards or away from the
    // viewer along the view direction: the picture shows blue only when it is in front, whatever the drawing order.
    const auto layered = [](float lift, bool blueFirst) {
        Mesh m;
        const auto add = [&](std::initializer_list<Point> corners, UINT colour) {
            const auto base = static_cast<UINT>(m.points.size());
            for (const auto& p : corners) m.vertex(p);
            m.paint(colour);
            m.face(base, base + 1, base + 2);
        };
        const auto blue = [&] { add({{1 + lift, 1 + lift, lift}, {4 + lift, 1 + lift, lift}, {1 + lift, 4 + lift, lift}}, 0x0000ff); };
        const auto red = [&] { add({{0, 0, 0}, {10, 0, 0}, {0, 10, 0}}, 0xff0000); };
        if (blueFirst) { blue(); red(); } else { red(); blue(); }
        return m;
    };
    const auto tally = [](const Bitmap& image) {
        std::array<size_t, 2> count{};
        for (UINT y = 0; y < image.height; ++y)
            for (UINT x = 0; x < image.width; ++x) {
                count[0] += reddish(pixel(image, x, y));
                count[1] += blueish(pixel(image, x, y));
            }
        return count;
    };
    const auto nearFirst = draw(layered(1, true)), nearLast = draw(layered(1, false));
    CHECK(differing(nearFirst, nearLast, 0) == 0);
    const auto [red, blue] = tally(nearFirst);
    const double share = static_cast<double>(blue) / static_cast<double>(red + blue);
    CHECK(red > 1000 && share > 0.06 && share < 0.10);      // 4.5 of the 50 square units of the big triangle
    const auto farFirst = draw(layered(-1, true)), farLast = draw(layered(-1, false));
    CHECK(differing(farFirst, farLast, 0) == 0);
    CHECK(tally(farFirst)[1] == 0 && tally(farFirst)[0] > 1000);
}

EVE_TEST(mesh_render_order_of_faces_never_matters) {
    // 400 random triangles interpenetrate in a unit cube; six colours make any depth mistake visible.
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> any(0.f, 1.f);
    Mesh jumble;
    for (int i = 0; i < 400; ++i) {
        const auto base = static_cast<UINT>(jumble.points.size());
        for (int k = 0; k < 3; ++k) jumble.vertex({any(rng), any(rng), any(rng)});
        jumble.paint(0x202020u * static_cast<UINT>(1 + i % 6) + 0x0a1b2c);
        jumble.face(base, base + 1, base + 2);
    }
    const auto reference = draw(jumble, 192);
    CHECK(colors(reference, 200) > 100);
    for (int round = 0; round < 3; ++round) {
        std::vector<size_t> order(jumble.faces.size());
        std::iota(order.begin(), order.end(), size_t{0});
        if (round == 0) std::ranges::reverse(order);
        else std::ranges::shuffle(order, rng);
        Mesh other;
        other.points = jumble.points;
        other.palette = jumble.palette;
        for (const auto i : order) {
            other.faces.push_back(jumble.faces[i]);
            other.colors.push_back(jumble.colors[i]);
        }
        // Only an exact depth tie between two faces of different colours may differ, in a single sample.
        require(differing(draw(std::move(other), 192), reference, 24) == 0, std::format("order {}", round));
    }
}

EVE_TEST(mesh_render_tiles_without_seams) {
    // A square made of 1,152 triangles with wobbling inner corners looks exactly like the same square as two
    // triangles: shared edges leave no crack and no double hit, in every band of the z-buffer.
    const auto whole = grid(1, 0), tiled = grid(24, 0.3f);
    for (const UINT side : {96u, 160u, 161u, 400u, 1024u, 2048u}) {
        const auto expected = draw(whole, side), image = draw(tiled, side);
        size_t inside = 0, cracks = 0;
        for (UINT y = 0; y < side; ++y)
            for (UINT x = 0; x < side; ++x)
                if (pixel(expected, x, y)[3] == 255) {
                    ++inside;
                    cracks += pixel(image, x, y)[3] != 255;
                }
        const auto name = std::format("side {}", side);
        require(inside > static_cast<size_t>(side) * side / 8, name + ": square not drawn");
        require(cracks == 0, std::format("{}: {} cracked pixels", name, cracks));
        require(differing(image, expected, 4) <= side / 8, std::format("{}: {} different pixels", name, differing(image, expected, 4)));
    }
}

// ---- Shading, colours and background ----------------------------------------------------------------------------
EVE_TEST(mesh_render_smooth_surfaces_have_gradients_and_facets_do_not) {
    const auto ring = torus(32, 16);
    RenderStats stats;
    const auto smooth = draw(ring, 192, &stats);
    CHECK(stats.smooth);
    // The same torus with every corner private and slightly moved cannot be welded: each triangle keeps its own shade.
    const auto faceted = draw(soup(ring, 1e-4f), 192, &stats);
    const double smoothShare = sameAsNeighbour(smooth), facetedShare = sameAsNeighbour(faceted);
    CHECK(facetedShare > smoothShare + 0.15);
    CHECK(smoothShare < 0.75);
    CHECK(differing(faceted, smooth, 40) < footprint(smooth).count / 2);     // the same object, only shaded differently
}

EVE_TEST(mesh_render_welds_triangle_soups_up_to_a_limit) {
    // STL-like soups are welded by position for smooth shading: the picture matches the indexed mesh.
    const auto ring = torus(24, 12);
    RenderStats indexed, welded, huge;
    const auto reference = draw(ring, 160, &indexed);
    CHECK(differing(draw(soup(ring), 160, &welded), reference, 2) <= 12);
    CHECK(indexed.smooth && welded.smooth);
    // Past 200,000 faces the weld is skipped to stay fast and bounded: flat facets (the picture is still a torus).
    const auto dense = soup(torus(330, 330));
    CHECK(dense.faces.size() > 200'000 && dense.points.size() <= Mesh::maxPoints);
    const auto image = draw(dense, 96, &huge);
    CHECK(!huge.smooth && huge.drawn > 100'000);
    CHECK(footprint(image).count > 1500);
}

EVE_TEST(mesh_render_palette_semantics) {
    auto m = meshOf({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}}, {{0, 1, 2}});
    m.paint(0xff0000);
    m.face(1, 3, 2);
    CHECK((m.palette == std::vector<UINT>{Mesh::clay, 0xff0000}));          // faces before the first paint() are clay
    CHECK((m.colors == std::vector<BYTE>{0, 1}));
    m.paint(Mesh::clay);
    m.face(0, 1, 2);
    m.paint(0xff0000);
    m.face(0, 1, 3);
    CHECK((m.colors == std::vector<BYTE>{0, 1, 0, 1}) && m.palette.size() == 2);   // colours are reused
    auto plain = meshOf({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {});
    plain.paint(Mesh::clay);
    plain.face(0, 1, 2);
    CHECK(plain.palette.empty() && plain.colors.empty());                   // an unpainted mesh stays unpainted
    // More than 255 colours: the rest falls back to clay and the mesh stays consistent and drawable.
    Mesh many;
    for (UINT i = 0; i < 300; ++i) {
        many.vertex({f(i), 0, 0});
        many.vertex({f(i), 1, 0});
        many.vertex({f(i) + 1, 0, 0});
        many.paint(0x010203 + i * 0x010101);
        many.face(3 * i, 3 * i + 1, 3 * i + 2);
    }
    CHECK(many.palette.size() <= 255 && many.colors.size() == many.faces.size());
    validate(draw(std::move(many), 128), 128);
}

EVE_TEST(mesh_render_background_is_translucent_and_themed) {
    const UINT side = 200;
    const auto plain = draw(cube(), side), glow = draw(cube(), side, nullptr, true);
    for (const auto* image : {&plain, &glow})
        for (const UINT x : {0u, side - 1})
            for (const UINT y : {0u, side - 1}) CHECK(pixel(*image, x, y)[3] == 0);     // blends into any window colour
    CHECK(pixel(plain, side / 2, 5)[3] == 0);
    const auto halo = pixel(glow, side / 2, 5);
    CHECK(halo[3] > 10 && halo[3] < 120);
    size_t shadow = 0;
    for (UINT y = 0; y < side; ++y)
        for (UINT x = 0; x < side; ++x) {
            if (nearModel(plain, x, y)) continue;
            const auto a = pixel(plain, x, y)[3], b = pixel(glow, x, y)[3];
            CHECK(a < 60 && b < 180 && a <= b + 2);      // the background of the plain picture is only a faint shadow
            shadow += a != 0;
        }
    CHECK(shadow > 0);
    CHECK(footprint(plain).count == footprint(glow).count);      // the model itself is drawn identically
}

// ---- Degenerate and hostile input --------------------------------------------------------------------------------
EVE_TEST(mesh_render_rejects_degenerate_meshes) {
    const auto rejects = [](Mesh m, UINT side = 64) { return !geom::renderMesh(m, side); };
    CHECK(rejects(Mesh{}));
    CHECK(rejects(cube(), 7));
    CHECK(rejects(meshOf({{1, 1, 1}, {1, 1, 1}, {1, 1, 1}}, {{0, 1, 2}})));                  // no extent
    CHECK(rejects(meshOf({{0, 0, 0}, {1, 1, 1}, {2, 2, 2}}, {{0, 1, 2}})));                  // collinear: no area
    CHECK(rejects(meshOf({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {})));                           // points only
    // The vectors are public: hand-made meshes may hold garbage, which is skipped instead of crashing.
    constexpr float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    Mesh dirty = meshOf({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 1, 2}});
    dirty.points.push_back({nan, 0, 0});
    dirty.points.push_back({inf, 1, 0});
    dirty.points.push_back({0, -inf, 2});
    dirty.faces.push_back({0, 3, 1});           // non-finite corner
    dirty.faces.push_back({4, 5, 1});
    dirty.faces.push_back({0, 1, 99});          // index out of range
    dirty.faces.push_back({0, 0, 0});           // degenerate
    dirty.faces.push_back({~0u, 1, 2});
    RenderStats stats;
    const auto image = draw(dirty, 96, &stats);
    CHECK(stats.drawn == 1 && stats.culled == 5 && footprint(image).count > 300);
    Mesh garbage = meshOf({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 1, 2}});
    garbage.points[1] = {1e30f, 0, 0};
    garbage.points[2] = {0, 1e30f, 0};
    garbage.hi = {1e30f, 1e30f, 0};
    (void)geom::renderMesh(garbage, 64);        // must not crash whatever it answers
    // Hundreds of thousands of screen-sized triangles are an attack on the CPU: refused before any drawing.
    Mesh bomb = meshOf({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 1}}, {});
    for (UINT i = 0; i < 30'000; ++i) bomb.face(i % 4, (i + 1) % 4, (i + 2) % 4);
    const auto refused = geom::renderMesh(bomb, 64);
    CHECK(!refused && refused.error().message.find("overdraw") != std::string::npos);
    // Dense but honest: 20,000 triangles tiling the canvas are fine.
    validate(draw(heightField(100), 64), 64);
}

EVE_TEST(mesh_limits_are_enforced_while_building) {
    const auto throwsBadImage = [](auto&& action) {
        try { action(); }
        catch (const wil::ResultException& e) { return e.GetErrorCode() == WINCODEC_ERR_BADIMAGE; }
        return false;
    };
    Mesh m = meshOf({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {});
    CHECK(throwsBadImage([&] { m.face(0, 1, 3); }) && throwsBadImage([&] { m.face(~0u, 0, 1); }) && m.faces.empty());
    constexpr float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    for (const float bad : {nan, inf, -inf, 1e12f, -1e12f, 3e38f}) {
        CHECK(throwsBadImage([&] { m.vertex({bad, 0, 0}); }));
        CHECK(throwsBadImage([&] { m.vertex({0, bad, 0}); }));
        CHECK(throwsBadImage([&] { m.vertex({0, 0, bad}); }));
    }
    CHECK(m.points.size() == 3 && m.hi.x == 1);     // rejected points leave no trace
    m.vertex({9e11f, 0, 0});
    CHECK(m.points.size() == 4);

    // The limits are inclusive: exactly maxFaces faces and maxPoints points fit, one more does not.
    static_assert(Mesh::maxFaces >= 1'000'000 && Mesh::maxPoints >= 2'000'000);
    for (size_t i = 0; i < Mesh::maxFaces; ++i) m.face(0, 1, 2);
    CHECK(throwsBadImage([&] { m.face(0, 1, 2); }) && m.faces.size() == Mesh::maxFaces);
    Mesh points;
    points.points.reserve(Mesh::maxPoints);
    for (size_t i = 0; i < Mesh::maxPoints; ++i) points.vertex({f(i % 1000), f(i / 1000), 0});
    CHECK(throwsBadImage([&] { points.vertex({0, 0, 0}); }) && points.points.size() == Mesh::maxPoints);
}

EVE_TEST(mesh_render_is_thread_safe_and_deterministic) {
    // Explorer thumbnails run on many threads at once.
    const std::array<Mesh, 4> meshes{cube(), torus(24, 12), pyramid(3), tetrahedron()};
    std::vector<Bitmap> expected;
    for (const auto& mesh : meshes) expected.push_back(draw(mesh, 128));
    std::array<size_t, 8> wrong{};
    {
        std::vector<std::thread> workers;
        for (size_t t = 0; t < wrong.size(); ++t)
            workers.emplace_back([&, t] {
                for (int round = 0; round < 25; ++round) {
                    auto mesh = meshes[t % 4];
                    auto image = geom::renderMesh(mesh, 128);
                    const auto& want = expected[t % 4];
                    if (!image || std::memcmp(image->bits, want.bits, size_t(128) * 128 * 4) != 0) ++wrong[t];
                }
            });
        for (auto& worker : workers) worker.join();
    }
    for (const auto count : wrong) CHECK(count == 0);
}

EVE_TEST(mesh_render_worker_threads_never_change_the_picture) {
    // From 50k faces the renderer splits the work over threads: the pixels and the statistics must be those of one thread,
    // for a closed smooth solid (culled), a welded triangle soup and an open terrain.
    const std::array<Mesh, 3> meshes{torus(260, 120), soup(torus(260, 100)), heightField(160)};
    for (const auto& mesh : meshes) {
        CHECK(mesh.faces.size() >= 50'000);
        for (const UINT side : {UINT{160}, UINT{512}}) {
            const auto render = [&](unsigned threads, RenderStats& stats) {
                auto copy = mesh;
                return take(geom::renderMesh(copy, side, {.stats = &stats, .threads = threads}));
            };
            RenderStats reference;
            const auto expected = render(1, reference);
            CHECK(reference.drawn > 0);
            for (const unsigned threads : {0u, 2u, 3u, 6u, 64u}) {
                RenderStats stats;
                const auto image = render(threads, stats);
                CHECK(std::memcmp(image.bits, expected.bits, size_t(side) * side * 4) == 0);
                CHECK(stats.drawn == reference.drawn && stats.culled == reference.culled && stats.smooth == reference.smooth);
            }
        }
    }
}

// ---- Speed and memory ---------------------------------------------------------------------------------------------
#ifdef NDEBUG
constexpr double kSlow = 1.0;       // seconds: the real cost is about a tenth of it, this leaves room for busy machines
#else
constexpr double kSlow = 4.0;       // Debug build: the rasteriser is optimised, the parsers and containers are not
#endif

size_t privateBytes() {
    PROCESS_MEMORY_COUNTERS_EX info{};
    info.cb = sizeof info;
    return GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&info), sizeof info) ? info.PrivateUsage : 0;
}
// Samples the committed private memory of the process while it is alive.
struct PeakWatch {
    std::atomic<size_t> peak{0};
    std::atomic<bool> stopped{false};
    size_t base = privateBytes();
    std::thread thread{[this] {
        while (!stopped) {
            const size_t now = privateBytes();
            size_t seen = peak.load();
            while (now > seen && !peak.compare_exchange_weak(seen, now)) {}
            std::this_thread::yield();
        }
    }};
    size_t finish() {
        stopped = true;
        thread.join();
        return peak > base ? peak - base : 0;
    }
    ~PeakWatch() {
        stopped = true;
        if (thread.joinable()) thread.join();
    }
};

EVE_TEST(mesh_perf_one_million_triangles) {
    const auto terrain = heightField(707);
    CHECK(terrain.faces.size() > 990'000 && terrain.faces.size() <= Mesh::maxFaces);
    const auto render = [&](UINT side, RenderStats* stats, unsigned threads = 0) {
        auto copy = terrain;        // renderMesh consumes its argument
        const auto start = std::chrono::steady_clock::now();
        const auto image = take(geom::renderMesh(copy, side, {.stats = stats, .threads = threads}));
        const auto took = secondsSince(start);
        validate(image, side);
        return took;
    };
    RenderStats stats;
    const double thumbnail = render(512, &stats);
    CHECK(stats.smooth && stats.drawn == terrain.faces.size());      // an open terrain: nothing is culled
    const double preview = render(1024, nullptr);
    const double serial = render(512, nullptr, 1);
    std::cout << std::format("  1M triangles: {:.0f} ms at 512 px, {:.0f} ms at 1024 px, {:.0f} ms at 512 px on one thread\n",
        thumbnail * 1000, preview * 1000, serial * 1000);
    CHECK(thumbnail < kSlow && preview < 2 * kSlow && serial < 2 * kSlow);

    // Memory: the renderer's own working set (faces, normals, one band of the z-buffer) stays far below the meshes.
    CHECK(privateBytes() > 0);
    PeakWatch watch;
    render(512, nullptr);
    const size_t extra = watch.finish();
    std::cout << std::format("  peak extra memory while rendering: {} MiB (including a {} MiB copy of the mesh)\n", extra / MiB,
        (terrain.points.size() * sizeof(Point) + terrain.faces.size() * sizeof(Face)) / MiB);
    CHECK(extra < 120 * MiB);
}

EVE_TEST(mesh_perf_triangle_soups_of_any_size) {
    // 190k faces are welded for smooth shading, 650k faces (an STL of 32 MiB) are drawn flat.
    for (const auto& [cells, smooth] : {std::pair{308, true}, std::pair{570, false}}) {
        auto mesh = soup(heightField(cells));
        RenderStats stats;
        const auto start = std::chrono::steady_clock::now();
        const auto image = take(geom::renderMesh(mesh, 256, {.stats = &stats}));
        const auto took = secondsSince(start);
        std::cout << std::format("  soup of {} triangles: {:.0f} ms\n", mesh.faces.size(), took * 1000);
        CHECK(stats.smooth == smooth && stats.drawn == mesh.faces.size() && took < kSlow);
        validate(image, 256);
    }
}

// ---- Legacy formats -----------------------------------------------------------------------------------------------
Buffer binaryStl(const Mesh& m) {
    Buffer b(84 + 50 * m.faces.size());
    put(b, 80, m.faces.size());
    size_t at = 84;
    for (const auto& t : m.faces) {
        at += 12;       // normal
        for (const auto i : t) {
            std::memcpy(b.data() + at, &m.points[i], 12);
            at += 12;
        }
        at += 2;
    }
    return b;
}
std::string asciiStl(const Mesh& m) {
    std::string out = "solid test\r\n";
    for (const auto& t : m.faces) {
        out += "facet normal 0 0 0\r\n outer loop\r\n";
        for (const auto i : t) out += std::format("  vertex {} {} {}\r\n", m.points[i].x, m.points[i].y, m.points[i].z);
        out += " endloop\r\nendfacet\r\n";
    }
    return out + "endsolid test\r\n";
}
std::string objText(const Mesh& m, bool decorated) {
    const char* eol = decorated ? "\r\n" : "\n";
    std::string out = decorated ? "# exported by a test\r\nmtllib none.mtl\r\no thing\r\n" : "";
    for (const auto& p : m.points) out += std::format("v {} {} {}{}", p.x, p.y, p.z, eol);
    if (decorated) out += "vn 0 0 1\r\nvt 0.5 0.5\r\ng part\r\ns off\r\nusemtl none\r\n\r\n";
    for (const auto& t : m.faces) {
        if (decorated) out += std::format("f {0}/1/1 {1}/1/1 {2}/1/1\r\n", t[0] + 1, t[1] + 1, t[2] + 1);
        else out += std::format("f {} {} {}\n", t[0] + 1, t[1] + 1, t[2] + 1);
    }
    return out;
}
std::string plyText(const Mesh& m) {
    std::string out = std::format("ply\nformat ascii 1.0\ncomment made by a test\nelement vertex {}\nproperty float x\n"
        "property float y\nproperty float z\nproperty float nx\nelement face {}\nproperty list uchar int vertex_indices\n"
        "end_header\n", m.points.size(), m.faces.size());
    for (const auto& p : m.points) out += std::format("{} {} {} 0\n", p.x, p.y, p.z);
    for (const auto& t : m.faces) out += std::format("3 {} {} {}\n", t[0], t[1], t[2]);
    return out;
}
std::string offText(const Mesh& m) {
    std::string out = std::format("OFF\n# a comment\n{} {} 0\n", m.points.size(), m.faces.size());
    for (const auto& p : m.points) out += std::format("{} {} {}\n", p.x, p.y, p.z);
    for (const auto& t : m.faces) out += std::format("3 {} {} {}\n", t[0], t[1], t[2]);
    return out;
}
Buffer threeMf(const Mesh& m) {
    std::string xml = R"(<?xml version="1.0" encoding="UTF-8"?><model unit="millimeter" xmlns="http://schemas.microsoft.com/3dmanufacturing/core/2015/02"><resources><object id="1" type="model"><mesh><vertices>)";
    for (const auto& p : m.points) xml += std::format(R"(<vertex x="{}" y="{}" z="{}"/>)", p.x, p.y, p.z);
    xml += "</vertices><triangles>";
    for (const auto& t : m.faces) xml += std::format(R"(<triangle v1="{}" v2="{}" v3="{}"/>)", t[0], t[1], t[2]);
    xml += R"(</triangles></mesh></object></resources><build><item objectid="1"/></build></model>)";
    return packZip({{"[Content_Types].xml", "<Types/>"}, {"3D/3dmodel.model", xml}});
}
struct Sample {
    std::string label, ext;
    Buffer data;
    size_t vertices;        // what the handler reports: STL repeats every corner
};
std::vector<Sample> samplesOf(const Mesh& m) {
    const size_t n = m.points.size();
    return {
        {"binary stl", ".stl", binaryStl(m), 3 * m.faces.size()},
        {"ascii stl", ".stl", buffer(asciiStl(m)), 3 * m.faces.size()},
        {"plain obj", ".obj", buffer(objText(m, false)), n},
        {"decorated obj", ".obj", buffer(objText(m, true)), n},
        {"ply", ".ply", buffer(plyText(m)), n},
        {"off", ".off", buffer(offText(m)), n},
        {"3mf", ".3mf", threeMf(m), n},
    };
}

EVE_TEST(mesh_legacy_formats_render_the_same_upright_picture) {
    for (const auto& model : {pyramid(5), torus(24, 12)}) {
        const auto thumbnail = draw(model, 160), preview = draw(model, 160, nullptr, true);
        if (model.points.size() == 5) CHECK(lowerShare(thumbnail) > 0.56);     // a spire standing on its base
        for (const auto& sample : samplesOf(model)) {
            auto doc = openEnglish(sample.ext, sample.data);
            const auto properties = take(doc.handler->read_properties(doc));
            require(properties.vertices == sample.vertices && properties.triangles == model.faces.size(), sample.label + ": counts");
            require(differing(take(doc.handler->render_thumbnail(doc, 160)), thumbnail, 3) <= 25, sample.label + ": thumbnail");
            require(differing(take(doc.handler->render_preview(doc, 160)), preview, 3) <= 25, sample.label + ": preview");
        }
    }
}

EVE_TEST(mesh_legacy_previews_have_a_glow_and_thumbnails_stay_transparent) {
    auto doc = openEnglish(".off", buffer(offText(cube())));
    const auto thumbnail = take(doc.handler->render_thumbnail(doc, 200));
    const auto preview = take(doc.handler->render_preview(doc, 200));
    CHECK(pixel(thumbnail, 100, 5)[3] == 0);
    CHECK(pixel(preview, 100, 5)[3] > 10);
    CHECK(pixel(preview, 0, 0)[3] == 0 && pixel(preview, 199, 199)[3] == 0);
    CHECK(footprint(thumbnail).count == footprint(preview).count);
}

EVE_TEST(mesh_legacy_properties_report_counts_and_bounds) {
    auto stl = openEnglish(".stl", buffer(asciiStl(pyramid(5))));
    CHECK(take(stl.handler->read_properties(stl)).comment == L"18 vertices | 6 triangles | bbox (-1, -1, 0) - (1, 1, 5)");
    auto obj = openEnglish(".obj", buffer(objText(meshOf({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 1, 2}}), false)));
    CHECK(take(obj.handler->read_properties(obj)).comment == L"3 vertices | 1 triangle | bbox (0, 0, 0) - (1, 1, 0)");
    auto ply = openFrench(".ply", buffer(plyText(pyramid(5))));
    const auto french = take(ply.handler->read_properties(ply)).comment;
    CHECK(french.starts_with(L"5 sommets | 6 triangles | ") && french.find(L"(-1, -1, 0) - (1, 1, 5)") != std::wstring::npos);
}

EVE_TEST(mesh_legacy_formats_reject_bad_meshes_and_survive_damage) {
    struct Case {
        const char* ext;
        std::string_view text;
    };
    const Case bad[] = {
        {".obj", "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 4\n"},                    // past the last vertex
        {".obj", "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 0 1 2\n"},                    // OBJ counts from 1
        {".obj", "v 0 0 0\nv 1 0 0\nv nan 1 0\nf 1 2 3\n"},
        {".obj", "v 0 0 0\nv 1 0 0\nv 1e39 1 0\nf 1 2 3\n"},
        {".obj", "v 0 0 0\nv 1 0 0\nv 1e12 1 0\nf 1 2 3\n"},
        {".obj", "v 0 0 0\nv 1 0 0\nf 1 2\n"},                               // a face needs three corners
        {".ply", "ply\nformat ascii 1.0\nelement vertex 3000000\nelement face 1\nend_header\n0 0 0\n"},
        {".ply", "ply\nformat ascii 1.0\nelement vertex 3\nelement face 2000000\nend_header\n0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n"},
        {".ply", "ply\nformat binary_little_endian 1.0\nelement vertex 3\nelement face 1\nend_header\n"},
        {".off", "OFF\n3 1 0\n0 0 0\n1 0 0\n0 1 0\n3 0 1 5\n"},
        {".stl", "solid x\nvertex 0 0 0\nvertex 1 0 0\nendsolid x\n"},       // corners not a multiple of three
        {".stl", "solid x\nvertex 0 0 0\nvertex 1 0 0\nvertex 0 1 inf\nendsolid x\n"},
    };
    for (const auto& [ext, text] : bad) {
        bool rejected = true;
        if (auto stream = IByteStream::fromMemory(bytes(text)))
            if (auto doc = HandlerRegistry{}.open(ext, *stream))
                rejected = !doc->handler->read_properties(*doc) && !doc->handler->render_thumbnail(*doc, 64);
        require(rejected, std::format("{}: {}", ext, text.substr(0, 40)));
    }
    for (const auto& sample : samplesOf(pyramid(5))) fuzz(sample.ext, sample.data);
}

EVE_TEST(mesh_perf_a_32_mib_stl_through_the_handler) {
    const auto file = binaryStl(soup(heightField(570)));           // 649,800 facets
    CHECK(file.size() > 30 * MiB && file.size() < maxInput);
    auto doc = openEnglish(".stl", file);
    const auto start = std::chrono::steady_clock::now();
    const auto properties = take(doc.handler->read_properties(doc));
    const auto thumbnail = take(doc.handler->render_thumbnail(doc, 256));
    const auto preview = take(doc.handler->render_preview(doc, 512));
    const auto took = secondsSince(start);
    std::cout << std::format("  32 MiB STL: properties + thumbnail + preview in {:.0f} ms\n", took * 1000);
    validate(thumbnail, 256);
    validate(preview, 512);
    CHECK(properties.triangles == 649'800 && properties.vertices == 3 * 649'800);
    CHECK(took < 3 * kSlow);
}
}
