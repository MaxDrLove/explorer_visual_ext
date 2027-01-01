#pragma once
#include "mesh.h"

// Loaders for the extra 3D formats (glTF/GLB/VRM, AMF, Collada, VRML/X3D). Each one turns a Document into a Model:
// a Z-up, counter-clockwise geom::Mesh plus the descriptive rows shown in the properties and the preview card.
#if ENABLE_EXTRA_3D
namespace eve::m3d {
using geom::Mesh;
using geom::Point;

inline constexpr size_t kMaxText = 64 * MiB;        // text formats are read whole up to this size
inline constexpr size_t kMaxVisits = 100'000;       // scene-graph nodes visited per file

// Axis-aligned bounding box.
struct Bounds {
    Point lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    [[nodiscard]] bool empty() const { return lo.x > hi.x; }
    void add(Point p);
    void add(const Bounds& other);
};

struct Detail {
    std::wstring_view label;                        // English key, translated when shown
    std::wstring value;
};

struct Model {
    Mesh mesh;                                      // Z-up and counter-clockwise; consumed by renderMesh
    Point lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};   // whole-model box in the file's own axes and units
    size_t vertices = 0, triangles = 0;             // the whole model, even the parts the mesh did not keep
    bool boxOnly = false;                           // nothing could be decoded: the mesh is the bounding box
    bool truncated = false;                         // some geometry is not drawn (too large or unsupported)
    bool meta = false;                              // descriptive metadata (VRM) deserves the preview card
    std::wstring title;
    std::vector<Detail> details;
    std::vector<std::wstring_view> notes;           // English keys
};

// Affine transform, row-major 3x4 (column vectors): p' = M p.
struct Mat {
    float m[12]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
};
[[nodiscard]] Mat operator*(const Mat& a, const Mat& b);            // applies b first
[[nodiscard]] Point apply(const Mat& m, Point p);
[[nodiscard]] float determinant(const Mat& m);
[[nodiscard]] Mat translation(float x, float y, float z);
[[nodiscard]] Mat scaling(float x, float y, float z);
[[nodiscard]] Mat rotation(float x, float y, float z, float radians);        // axis need not be normalised
[[nodiscard]] Mat fromQuaternion(float x, float y, float z, float w);
[[nodiscard]] Mat fromColumnMajor(const float (&v)[16]);            // glTF and VRML 1.0 MatrixTransform
[[nodiscard]] Mat fromRowMajor(const float (&v)[16]);               // Collada
// Bounds of the eight transformed corners of a box.
[[nodiscard]] Bounds boxOf(const Mat& m, Point lo, Point hi);

enum class Up { x, y, z };
// Completes the model box with the drawn geometry, then rotates the mesh into the Z-up convention (a proper rotation).
// With `faceCamera`, Y-up models turn so that their +Z front looks at the isometric camera (glTF, VRML, X3D);
// without it the -Z front does (VRM 0.x avatars).
void orient(Model& model, Up up, bool faceCamera = true);

// Appends parts to a model while honouring the mesh limits; everything is counted even when it is not drawn.
class Sink {
public:
    explicit Sink(Model& model) : model_(model) {}
    // `triangles` holds three indices per face. Throws on an index past `points`. False when the part did not fit.
    // `countPoints` is false for the second and later parts that draw the same point list.
    bool add(std::span<const Point> points, std::span<const UINT> triangles, const Mat& m, UINT rgb = Mesh::clay,
             bool countPoints = true);
    // Counts geometry that cannot be decoded; `box` (world space) still extends the model box.
    void skip(size_t vertices, size_t triangles, const Bounds* box);
    // Drops what add() remembered about its last point list; call it before that list is freed or reused.
    void forget() { localData_ = nullptr; }
    // Draws the box of the skipped parts when nothing else was drawn.
    void finish();
    [[nodiscard]] bool full() const { return full_; }
private:
    Model& model_;
    Bounds skipped_, local_;
    const Point* localData_ = nullptr;
    size_t localSize_ = 0;
    bool full_ = false;
    void box(Point lo, Point hi, UINT rgb);
};

// Polygon (indices into `points`) to triangles: a fan for convex polygons, ear clipping otherwise.
void triangulate(std::span<const Point> points, std::span<const UINT> polygon, std::vector<UINT>& out);

// Numbers separated by white space and/or commas. They throw wil::ResultException on a malformed token or past `limit`.
[[nodiscard]] bool nextNumber(std::string_view& text, float& value);
[[nodiscard]] std::vector<float> numbers(std::string_view text, size_t limit);
// Non-negative integers and -1 (returned as 0xffffffff, the polygon terminator of VRML and X3D).
[[nodiscard]] std::vector<UINT> indexList(std::string_view text, size_t limit);

// File text for display: control and bidirectional characters removed, clipped to `limit` characters.
[[nodiscard]] std::wstring clean(std::string_view utf8, size_t limit = 160);
[[nodiscard]] std::string_view trim(std::string_view text);

// The whole file, from the stream in bounded reads; fails past `limit`.
[[nodiscard]] Result<Buffer> readAll(const Document& doc, uint64_t limit);

[[nodiscard]] Result<Model> loadGltf(const Document& doc);      // .glb .gltf .vrm
[[nodiscard]] Result<Model> loadAmf(const Document& doc);
[[nodiscard]] Result<Model> loadCollada(const Document& doc);
[[nodiscard]] Result<Model> loadVrml(const Document& doc);      // .wrl and .x3d in every encoding
}
#endif
