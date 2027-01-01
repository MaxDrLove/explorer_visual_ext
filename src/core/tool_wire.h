#pragma once
#if ENABLE_EXTRA_3D
#include "graphics.h"
#include "tool_core.h"

// Software wireframe renderer: anti-aliased lines into a transparent premultiplied BGRA surface that is then
// composited onto a Direct2D canvas (or handed to the card renderer as a picture).
namespace eve::tool {
enum class View { plan, iso };
// Strand::color marker for "the theme's ink colour" (AutoCAD's colour 7 is white or black depending on the background).
inline constexpr uint32_t foreground = 0x01000000;

class Raster {
public:
    Raster(UINT width, UINT height);
    [[nodiscard]] UINT width() const noexcept { return w_; }
    [[nodiscard]] UINT height() const noexcept { return h_; }
    // Widths below one pixel fade instead of thinning; segments are clipped in double precision first.
    void line(double x0, double y0, double x1, double y1, double width, UINT rgb, double opacity = 1);
    void dot(double x, double y, double radius, UINT rgb, double opacity = 1);
    [[nodiscard]] std::span<const uint32_t> pixels() const noexcept { return px_; }
    [[nodiscard]] Bitmap bitmap() const;
    [[nodiscard]] wil::com_ptr<IWICBitmapSource> source() const;
    void draw(Canvas& canvas, float x = 0, float y = 0) const;

private:
    void blend(int x, int y, UINT rgb, unsigned alpha) noexcept;
    UINT w_, h_;
    std::vector<uint32_t> px_;
};

struct Style {
    View view = View::iso;
    bool light = false;
    double margin = 0.07;       // fraction of the shorter side kept free around the drawing
    double width = 1;           // line width in pixels
    double worldWidth = 0;      // when positive: line width in world units, kept within [width, maxWidth] pixels
    double maxWidth = 3;
    double opacity = 1;
    bool plate = false;         // draw a footprint plate with a grid under the model (iso view)
    std::chrono::milliseconds budget{400};
};
struct Drawn {
    bool complete = true;       // false when the time or overdraw budget cut the drawing short
    double scale = 1;           // pixels per world unit
};
Drawn drawWire(Raster& raster, const Wire& wire, const Style& style);

// Moves colours that would vanish into the background (black on dark, white on light) away from it.
[[nodiscard]] UINT adapt(UINT rgb, bool light) noexcept;
[[nodiscard]] UINT ink(bool light) noexcept;
[[nodiscard]] UINT background(bool light) noexcept;

// One-step helper for thumbnails: themed background plus the wire.
[[nodiscard]] Bitmap renderWire(const Wire& wire, UINT side, const Style& style, bool* complete = nullptr);
}
#endif
