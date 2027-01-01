#pragma once
#if ENABLE_EXTRA_3D
#include "tool_core.h"

// G-code: embedded slicer thumbnails, header/footer metadata and a bounded toolpath reconstruction.
namespace eve::tool {
// A picture from the file header. `data` is the encoded image (PNG, JPEG, QOI) or little-endian RGB565 pixels.
struct GcodeImage {
    enum class Kind { png, jpeg, qoi, rgb565 } kind{};
    UINT width{}, height{};     // as declared by the slicer, else read from the image header
    Buffer data;
};
struct Rgba {
    UINT width{}, height{};
    std::vector<uint8_t> pixels;    // straight (non-premultiplied) RGBA
};

struct GcodeMeta {
    std::string slicer, printer, material, flavor;
    std::optional<double> seconds, filamentMm, filamentCm3, filamentGrams, layerHeight, nozzle, nozzleTemp, bedTemp, maxZ;
    std::optional<uint64_t> layers;
    std::optional<Vec> lo, hi;                      // bounding box from the slicer's comments, in mm
    std::optional<std::pair<double, double>> bed;   // bed_shape / printable_area extents, in mm
};
struct GcodeHead {
    GcodeMeta meta;
    std::vector<GcodeImage> images;
    bool relativeE = false;     // last M82/M83 seen in the header
    bool inches = false;        // G20 seen before any G21
    bool cutOff = false;        // an image block ran past the scanned window
    bool commands = false;      // at least one motion command (G0..G3) appeared in the header window
};

struct PathLimits {
    uint64_t bytes = 12 * MiB;
    std::chrono::milliseconds time{150};
    size_t maxPoints = 1'500'000;
};
struct GcodePath {
    Wire wire;
    bool cnc = false;           // no extruder axis: the wire holds cutting moves (G1/G2/G3) instead
    bool partial = false;       // sampled, or cut by the time or byte budget
    uint64_t layers = 0;        // distinct extrusion heights; only meaningful when the whole file was read
    uint64_t scanned = 0;       // bytes interpreted
};

// Reads the first MiB (more when an image block is cut off) and the last 256 KiB of the file.
[[nodiscard]] GcodeHead scanGcodeHead(Reader& reader);
[[nodiscard]] GcodePath scanGcodePath(Reader& reader, const GcodeHead& head, const PathLimits& limits);
// Picks the smallest picture that is at least `side` pixels long, else the largest (`side` == 0: the largest).
[[nodiscard]] const GcodeImage* pickImage(const GcodeHead& head, UINT side);
[[nodiscard]] std::optional<Rgba> decodeQoi(Bytes data);
[[nodiscard]] Result<wil::com_ptr<IWICBitmapSource>> decodeGcodeImage(const GcodeImage& image);
// Accepts G/M command files and comment-only slicer headers; rejects binary data and prose.
[[nodiscard]] bool probeGcode(Bytes prefix);
[[nodiscard]] std::optional<double> parseDuration(Text text);      // "1d 2h 3m 4s", "3 hours 5 minutes", "3723", "1:02:03"
[[nodiscard]] std::string formatDuration(double seconds);          // "1h 2m 3s"
}
#endif
