#pragma once
#include "mesh.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Format-independent description of a scene-graph file (FBX, USD): what was decoded, the totals, and a drawable mesh.
#if ENABLE_EXTRA_3D
namespace eve::scene {
// Malformed or truncated input. Parsers catch it around one structure (a mesh, a section) so the rest stays usable.
struct Corrupt {
    const char* what;
};
// A time or count budget ran out; whatever was decoded so far is kept.
struct Timeout {};
// One structure is beyond the size limits, or uses an encoding this reader does not decode.
struct TooLarge {};
struct Unsupported {};
[[noreturn]] inline void corrupt(const char* what) { throw Corrupt{what}; }

struct Limits {
    uint64_t input = 256 * MiB;                 // file size
    size_t array = 96 * MiB;                    // bytes of one decoded array
    size_t nodes = 8'000'000;                   // FBX nodes, USD paths and specs
    size_t depth = 32;                          // nesting of nodes, prims and transform hierarchies
    size_t instances = 20'000;                  // mesh instances drawn
    size_t triangles = geom::Mesh::maxFaces;    // triangles kept for drawing
    std::chrono::milliseconds time{6000};
};

class Deadline {
    std::chrono::steady_clock::time_point end_;
    mutable unsigned polls_ = 0;
public:
    explicit Deadline(std::chrono::milliseconds budget) : end_(std::chrono::steady_clock::now() + budget) {}
    void now() const {
        if (std::chrono::steady_clock::now() >= end_) throw Timeout{};
    }
    // Cheap enough for inner loops: looks at the clock once every 1024 calls.
    void tick() const {
        if ((++polls_ & 1023) == 0) now();
    }
};

struct Vec3 {
    double x = 0, y = 0, z = 0;
};
// Column-vector convention: p' = r * p + t; `a * b` applies b first.
struct Affine {
    std::array<double, 9> r{1, 0, 0, 0, 1, 0, 0, 0, 1};
    Vec3 t;
    [[nodiscard]] Vec3 operator()(const Vec3& p) const {
        return {r[0] * p.x + r[1] * p.y + r[2] * p.z + t.x, r[3] * p.x + r[4] * p.y + r[5] * p.z + t.y,
                r[6] * p.x + r[7] * p.y + r[8] * p.z + t.z};
    }
    [[nodiscard]] double determinant() const;
    [[nodiscard]] Affine inverse() const;   // identity for a singular matrix
    [[nodiscard]] static Affine translation(const Vec3& v);
    [[nodiscard]] static Affine scaling(const Vec3& v);
    [[nodiscard]] static Affine rotation(char axis, double degrees);
    // Angles in degrees about X, Y and Z; `order` ("XYZ", "ZYX", ...) lists the axes in the order they are applied.
    [[nodiscard]] static Affine euler(const Vec3& degrees, std::string_view order);
};
[[nodiscard]] Affine operator*(const Affine& a, const Affine& b);

struct Bounds {
    static constexpr double inf = std::numeric_limits<double>::infinity();
    Vec3 lo{inf, inf, inf}, hi{-inf, -inf, -inf};
    [[nodiscard]] bool valid() const { return lo.x <= hi.x && lo.y <= hi.y && lo.z <= hi.z; }
    void add(const Vec3& p);
};

// Why a file shows less than the whole scene; every bit maps to one translated sentence.
enum Note : unsigned {
    noteNoGeometry = 1,         // no mesh or shape found
    noteReferences = 2,         // references, payloads or variants are not followed
    noteDamaged = 4,            // part of the data was unreadable
    noteVersion = 8,            // file version this reader does not decode
    noteEncoding = 16,          // geometry stored in an encoding this reader does not decode
    noteTooLarge = 32,          // file or layer over the size limit
    noteSimplified = 64,        // more triangles than are drawn
    notePartial = 128,          // time or count limit reached before the end
    noteNoLayer = 256,          // USDZ without a USD layer
};

struct Scene {
    std::string format;         // "FBX binary 7.4", "USDC 0.8.0", ...
    std::string generator;      // creating application
    char up = 'Y';              // 'X', 'Y' or 'Z'
    bool upNegative = false;
    bool upStated = false;
    double metersPerUnit = 0;   // 0: not stated
    uint64_t objects = 0, meshes = 0, materials = 0, textures = 0, files = 0;
    uint64_t vertices = 0, triangles = 0;   // everything decoded, drawn or not
    Bounds bounds;              // in the file's own axes and units
    unsigned notes = 0;
    geom::Mesh mesh;            // at most Limits::triangles faces, Z up
};

// Accumulates mesh instances: exact totals and bounds over everything, a bounded triangle soup for drawing.
// When the soup is full it keeps every second triangle of what it holds and doubles the stride.
class Collector {
public:
    Collector(Scene& scene, const Limits& limits, const Deadline& deadline);
    [[nodiscard]] const Deadline& deadline() const noexcept { return deadline_; }
    [[nodiscard]] const Limits& limits() const noexcept { return limits_; }
    [[nodiscard]] Scene& scene() noexcept { return scene_; }
    // Starts one instance of a mesh; `points` must stay alive until the next begin(). False when the instance
    // budget is spent. Mirroring transforms flip the winding so faces keep pointing outwards.
    [[nodiscard]] bool begin(const Affine& world, std::span<const geom::Point> points, bool flip = false);
    void triangle(uint32_t a, uint32_t b, uint32_t c);
    // Orients the retained triangles Z up and fills scene.mesh.
    void finish();
private:
    Scene& scene_;
    const Limits& limits_;
    const Deadline& deadline_;
    std::vector<geom::Point> soup_;     // three corners per kept triangle, world space
    uint64_t stride_ = 1;
    size_t instances_ = 0;
    const geom::Point* points_ = nullptr;
    size_t count_ = 0;
    Affine world_;
    bool flip_ = false;
};

[[nodiscard]] std::wstring trimmed(double value);   // "12.5", "-0.01", "1.23457e+12"
}
#endif
