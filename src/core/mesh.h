#pragma once
#include "graphics.h"

// Triangle-mesh model and the isometric software renderer shared by every 3D handler.
// Convention: meshes are Z-up and wound counter-clockwise when seen from outside (parsers convert other up axes).
namespace eve::geom {
struct Point {
    float x, y, z;
    Point operator-(Point p) const { return {x - p.x, y - p.y, z - p.z}; }
};
using Face = std::array<UINT, 3>;
struct Mesh {
    static constexpr size_t maxPoints = 2'100'000, maxFaces = 1'000'000;   // a 32 MiB binary STL has 2.01 million corners
    static constexpr UINT clay = 0x40b5fa;      // default face colour (0xRRGGBB)
    std::vector<Point> points;
    std::vector<Face> faces;
    Point lo{1e15f, 1e15f, 1e15f}, hi{-1e15f, -1e15f, -1e15f};
    // Optional per-face colours: `colors[i]` indexes `palette` for `faces[i]`; both stay empty for a single-colour mesh.
    std::vector<UINT> palette;
    std::vector<BYTE> colors;
    BYTE tint = 0;                              // palette index given to the faces added next (see paint)
    // Both throw wil::ResultException (WINCODEC_ERR_BADIMAGE) past the limits, for non-finite or huge coordinates and
    // for out-of-range indices; parsers run inside a try block that turns that into a Result error.
    void vertex(Point p);
    void face(UINT a, UINT b, UINT c);
    // Selects the 0xRRGGBB colour of the faces added next; past 255 distinct colours the default is used.
    void paint(UINT rgb);
};
struct RenderStats {
    size_t drawn{}, culled{};
    bool smooth{};
};
struct RenderOptions {
    bool backdrop = false;          // a faint themed glow behind the model (previews) instead of plain transparency
    RenderStats* stats = nullptr;
    unsigned threads = 0;           // 0: up to six for large meshes; the pixels never depend on it
};
// Anti-aliased z-buffer render: isometric camera fitted to the canvas, smooth or flat Lambert shading with rim light,
// back-face culling for closed solids, soft ground shadow and an overdraw budget. Consumes (transforms) the mesh.
[[nodiscard]] Result<Bitmap> renderMesh(Mesh& mesh, UINT side, const RenderOptions& options);
[[nodiscard]] inline Result<Bitmap> renderMesh(Mesh& mesh, UINT side) { return renderMesh(mesh, side, RenderOptions{}); }
}
