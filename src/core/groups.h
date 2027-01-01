#pragma once
#include <string_view>

// Single source of truth for the extension lists of the handlers that are optional or were added in bulk.
// Every extension appears in exactly one handler; tests/t_coverage.cpp checks the requested ones resolve.
namespace eve::groups {
using Ext = std::string_view;

// ENABLE_EXTRA_CODECS
inline constexpr Ext rasterExtra[]{".exr", ".ktx", ".ktx2"};
inline constexpr Ext rawExtra[]{".3fr", ".fff", ".iiq", ".erf", ".mrw", ".dcr", ".kdc", ".sr2", ".srf",
                                ".mos", ".mef", ".x3f", ".crw", ".gpr"};
inline constexpr Ext systemCodec[]{".heic", ".heif", ".hif", ".avif", ".jp2", ".j2k", ".jpx", ".jpf", ".jxl", ".dds"};
inline constexpr Ext postScript[]{".eps", ".ai"};
inline constexpr Ext paintApp[]{".pdn", ".afphoto", ".afdesign", ".afpub", ".cdr", ".xcf"};
inline constexpr Ext clipStudio[]{".clip"};   // served by DataFileHandler (its SQLite reader), compiled only with this option

// ENABLE_EXTRA_3D
inline constexpr Ext model3DExtra[]{".glb", ".gltf", ".vrm", ".amf", ".dae", ".wrl", ".x3d"};
inline constexpr Ext sceneGraph[]{".fbx", ".usdz", ".usd", ".usda", ".usdc"};
inline constexpr Ext cadToolpath[]{".gcode", ".dxf", ".step", ".stp", ".iges", ".igs"};

// ENABLE_EBOOK
inline constexpr Ext bookDocument[]{".epub", ".fb2", ".mobi", ".prc", ".azw", ".azw3", ".djvu", ".djv",
                                    ".odt", ".ods", ".odp", ".odg"};
inline constexpr Ext comicBook[]{".cbz", ".cbr", ".cb7", ".cbt"};

// Always built
inline constexpr Ext structuredDoc[]{".ipynb", ".har", ".gpx", ".kml", ".geojson"};
inline constexpr Ext packedArchive[]{".rar", ".7z", ".xz", ".txz"};
inline constexpr Ext compressedStream[]{".bz2", ".tbz2", ".zst", ".tzst"};
inline constexpr Ext zipImage[]{".kra", ".ora", ".fig"};
inline constexpr Ext binaryThumb[]{".blend", ".bgcode"};
inline constexpr Ext paletteFile[]{".gpl", ".aco", ".ase"};
inline constexpr Ext fontFile[]{".woff", ".woff2"};
inline constexpr Ext dataFile[]{".sqlite", ".sqlite3", ".db", ".parquet"};
}
