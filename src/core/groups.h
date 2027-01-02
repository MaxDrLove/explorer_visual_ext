#pragma once
#include <algorithm>
#include <array>
#include <iterator>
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
inline constexpr Ext ebook[]{".epub", ".fb2", ".mobi", ".prc", ".azw", ".azw3", ".djvu", ".djv"};
// LibreOffice's (OpenDocument) files, served by the e-book handler. Their Preview pane entry replaces Office's.
inline constexpr Ext openDocument[]{".odt", ".ods", ".odp", ".odg", ".odm", ".ott", ".ots", ".otp", ".otg"};
template<size_t A, size_t B>
constexpr std::array<Ext, A + B> join(const Ext (&first)[A], const Ext (&second)[B]) {
    std::array<Ext, A + B> all{};
    std::copy(std::begin(first), std::end(first), all.begin());
    std::copy(std::begin(second), std::end(second), all.begin() + A);
    return all;
}
inline constexpr auto bookDocument = join(ebook, openDocument);
inline constexpr Ext comicBook[]{".cbz", ".cbr", ".cb7", ".cbt"};

// Always built
// Audio and video (MediaHandler). Windows already thumbnails and gives icons to `mediaNative`; those are previewed only.
inline constexpr Ext mediaNative[]{".mp4", ".m4v", ".mov", ".avi", ".wmv", ".asf", ".3gp", ".3g2", ".mpg", ".mpeg", ".mpe",
                                   ".m2ts", ".mkv", ".webm", ".mp3", ".m4a", ".wav", ".wma", ".aac", ".flac", ".ogg", ".opus"};
inline constexpr Ext mediaFile[]{".mp4", ".m4v", ".mov", ".qt", ".avi", ".wmv", ".asf", ".3gp", ".3g2", ".mpg", ".mpeg",
                                 ".mpe", ".m2v", ".m1v", ".m2ts", ".mkv", ".webm", ".flv", ".f4v", ".ogv", ".ogm", ".vob",
                                 ".divx", ".rm", ".rmvb", ".dv",
                                 ".mp3", ".mp2", ".m4a", ".m4b", ".aac", ".wav", ".wma", ".flac", ".ogg", ".oga", ".opus",
                                 ".spx", ".mka", ".ape", ".wv", ".aif", ".aiff", ".aifc", ".au", ".snd", ".mid", ".midi",
                                 ".amr", ".awb", ".ac3", ".dts", ".caf", ".tta", ".dsf", ".dff", ".mpc"};
// Google Drive's pointer files: a few lines of JSON with the address of the document in the browser.
inline constexpr Ext googleDocument[]{".gdoc", ".gsheet", ".gslides", ".gdraw", ".gform", ".gsite", ".gmap", ".gjam",
                                      ".gscript", ".gtable"};
inline constexpr Ext sketchUp[]{".skp", ".skb"};
// Microsoft Office's Word and PowerPoint packages (Excel's are the spreadsheet handler's).
inline constexpr Ext officeDocument[]{".docx", ".docm", ".dotx", ".dotm", ".pptx", ".pptm", ".potx", ".potm", ".ppsx", ".ppsm"};
inline constexpr Ext structuredDoc[]{".ipynb", ".har", ".gpx", ".kml", ".geojson"};
inline constexpr Ext packedArchive[]{".rar", ".7z", ".xz", ".txz"};
inline constexpr Ext compressedStream[]{".bz2", ".tbz2", ".zst", ".tzst"};
inline constexpr Ext zipImage[]{".kra", ".ora", ".fig", ".pages", ".numbers", ".key", ".sketch", ".xd", ".procreate", ".xmind",
                                ".mscz", ".fcstd", ".lxf"};
inline constexpr Ext binaryThumb[]{".blend", ".bgcode"};
inline constexpr Ext paletteFile[]{".gpl", ".aco", ".ase"};
inline constexpr Ext fontFile[]{".woff", ".woff2"};
inline constexpr Ext dataFile[]{".sqlite", ".sqlite3", ".db", ".parquet"};
}
