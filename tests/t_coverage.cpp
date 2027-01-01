#include "harness.h"
#include "groups.h"
#include <set>

// Every extension the user asked for must resolve to exactly one handler, and the hard-coded native blocklist
// must stay out of all of them.
namespace {
using namespace tests;
constexpr std::string_view requested[]{
    // Web / frontend
    ".jsx", ".mjs", ".cjs", ".mts", ".cts", ".css", ".scss", ".sass", ".less", ".vue", ".svelte", ".astro",
    ".graphql", ".gql",
    // Languages
    ".kt", ".kts", ".swift", ".dart", ".rb", ".php", ".lua", ".r", ".jl", ".scala", ".zig", ".nim", ".ex", ".exs",
    ".erl", ".hs", ".ml", ".clj", ".fs", ".fsx", ".vb", ".asm", ".s", ".proto", ".prisma",
    // Shaders
    ".glsl", ".hlsl", ".wgsl", ".metal", ".frag", ".vert", ".comp", ".cu", ".cuh",
    // Docs / configs / dev
    ".mdx", ".rst", ".adoc", ".tex", ".bib", ".org", ".properties", ".conf", ".cfg", ".tf", ".tfvars", ".hcl",
    ".nix", ".gradle", ".mk", ".psm1", ".psd1", ".bash", ".zsh", ".fish", ".cmd", ".ps1",
    // Daily use
    ".diff", ".patch", ".ndjson", ".ass", ".ssa", ".sub", ".lrc", ".gpx", ".kml", ".geojson", ".ipynb", ".har",
    // Containers with an embedded picture, and raster cousins
    ".kra", ".ora", ".fig", ".odt", ".ods", ".odp", ".odg", ".blend", ".bgcode", ".pnm", ".pfm", ".pam", ".xbm",
    ".xpm", ".pcx", ".icns",
    // Extra codecs
    ".exr", ".dds", ".ktx", ".ktx2", ".xcf", ".pdn", ".afphoto", ".afdesign", ".afpub", ".clip", ".cdr", ".eps",
    ".ai", ".jxl", ".avif", ".heic", ".heif",
    ".3fr", ".fff", ".iiq", ".erf", ".mrw", ".dcr", ".kdc", ".sr2", ".srf", ".mos", ".mef", ".x3f", ".crw", ".gpr",
    // Extra 3D
    ".glb", ".gltf", ".gcode", ".amf", ".dxf", ".fbx", ".dae", ".usdz", ".usd", ".usda", ".usdc", ".step", ".stp",
    ".iges", ".igs", ".wrl", ".x3d", ".vrm",
    // Orphans
    ".cbz", ".cbr", ".cb7", ".cbt", ".woff", ".woff2", ".gpl", ".aco", ".ase", ".parquet", ".sqlite", ".sqlite3",
    ".db",
    // Archives (folder listing in the preview pane)
    ".zip", ".rar", ".7z", ".tar", ".gz", ".tgz", ".bz2", ".tbz2", ".xz", ".txz", ".zst", ".tzst", ".cab", ".iso",
    ".lzh", ".lha",
};

// With a CMake option OFF the extensions of that group are reserved instead: known, but never registered.
EVE_TEST(coverage_requested_extensions_resolve) {
    HandlerRegistry registry;
    const auto reserved = HandlerRegistry::reserved();
    std::string missing;
    for (const auto ext : requested) {
        const bool handled = registry.lookup(ext) || std::ranges::contains(reserved, ext);
        if (!handled || HandlerRegistry::blocked(ext)) missing += std::string(ext) + ' ';
    }
    if (!missing.empty()) throw std::runtime_error("no handler for: " + missing);
}
EVE_TEST(coverage_extensions_belong_to_one_handler) {
    std::set<std::string> seen;
    for (const auto* handler : HandlerRegistry::handlers()) {
        CHECK(std::string(handler->name()).ends_with("Handler"));
        for (const auto ext : handler->extensions()) {
            CHECK(ext.size() > 1 && ext.front() == '.');
            CHECK(std::ranges::none_of(ext, [](char c) { return c >= 'A' && c <= 'Z'; }));
            CHECK(seen.insert(std::string(ext)).second);
            CHECK(!HandlerRegistry::blocked(ext));
        }
    }
}
EVE_TEST(coverage_native_blocklist_is_exact) {
    constexpr std::string_view expected[]{".jpg", ".jpeg", ".png", ".bmp", ".dib", ".gif", ".tif", ".tiff", ".webp",
        ".jxr", ".wdp", ".hdp", ".txt", ".rtf", ".pdf", ".xps", ".oxps", ".html", ".htm", ".mht", ".mhtml", ".xml",
        ".ini", ".log", ".ttf", ".otf", ".ttc", ".fon"};
    static_assert(std::size(HandlerRegistry::kWindowsNativeBlocklist) == std::size(expected));
    for (const auto ext : expected) {
        CHECK(HandlerRegistry::blocked(ext));
        CHECK(!HandlerRegistry{}.lookup(ext));
        CHECK(!HandlerRegistry::previewOnly(ext));
    }
    for (const auto ext : HandlerRegistry::kPreviewOnly) {
        CHECK(!HandlerRegistry::blocked(ext));
        CHECK(HandlerRegistry{}.lookup(ext));
    }
    // Case does not matter for the guard.
    CHECK(HandlerRegistry::blocked(".PNG") && HandlerRegistry::blocked(".TtF"));
}
EVE_TEST(coverage_translations_are_unique) {
    std::set<std::wstring> keys;
    for (const auto& [english, french] : Language::translations()) {
        CHECK(!english.empty() && !french.empty());
        if (!keys.insert(std::wstring(english)).second)
            throw std::runtime_error("duplicate translation key: " + narrow(english));
    }
}
// Each optional group is either registered or reported as reserved (CMake option OFF), never silently lost.
EVE_TEST(coverage_groups_are_wired) {
    using List = std::span<const std::string_view>;
    const auto reserved = HandlerRegistry::reserved();
    HandlerRegistry registry;
    for (const List list : {List(groups::rasterExtra), List(groups::rawExtra), List(groups::systemCodec),
                            List(groups::postScript), List(groups::paintApp), List(groups::clipStudio),
                            List(groups::model3DExtra), List(groups::sceneGraph), List(groups::cadToolpath),
                            List(groups::bookDocument), List(groups::comicBook)})
        for (const auto ext : list) CHECK(registry.lookup(ext) || std::ranges::contains(reserved, ext));
}
}
