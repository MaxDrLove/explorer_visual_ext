#pragma once
#include "core.h"

// Clip Studio Paint documents (.clip): a CSFCHUNK container whose raster blocks (CHNKExta) are never read, around one
// embedded SQLite database (CHNKSQLi) that holds the canvas description and a PNG preview. The database is read in
// place through the SQLite reader, so only the few pages that matter are fetched. Compiled with ENABLE_EXTRA_CODECS.
namespace eve::data::clip {
inline constexpr std::string_view magic{"CSFCHUNK", 8};

// True when the prefix starts with the container magic and a plausible first-chunk offset.
[[nodiscard]] bool probe(Bytes prefix) noexcept;

struct Info {
    uint64_t fileSize{}, declaredSize{};        // stream length; file size recorded by the container header
    uint64_t databaseOffset{}, databaseSize{};  // the CHNKSQLi payload; size 0: the file holds no database
    size_t chunks{};                            // chunk headers read while locating the database
    bool truncated{};                           // the database ends beyond the end of the file
    bool damaged{};                             // the database is corrupt or only partly readable
    bool canvas{};                              // the Canvas table was read
    int64_t unit{-1};                           // Canvas.CanvasUnit: 0 pixel, 1 cm, 2 mm, 3 inch, 5 point
    double width{}, height{}, resolution{};     // canvas size in `unit`; dots per inch
    uint32_t pixelWidth{}, pixelHeight{};       // canvas size in pixels (0 when it cannot be derived)
    uint32_t channelBits{};                     // bits per colour channel: 8, 16 or 32 (0 when unknown)
    std::wstring version;                       // Project.ProjectInternalVersion
    uint64_t layers{};                          // Layer rows without the hidden root folder
    bool layersKnown{}, layersExact{};
    uint32_t previewWidth{}, previewHeight{};   // CanvasPreview.ImageWidth / ImageHeight
    Buffer preview;                             // CanvasPreview.ImageData, still encoded (PNG); only when requested
};

// Locates the database and reads the canvas, project and layer count, plus the preview image when `picture`.
// A container without a database succeeds with `databaseSize == 0`; a file that is not a container fails.
[[nodiscard]] Result<Info> read(const IByteStream& stream, bool picture = true);
}
