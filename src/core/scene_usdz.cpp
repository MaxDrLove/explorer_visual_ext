#include "scene_usd.h"
#include "tools.h"

// USDZ: an uncompressed ZIP whose first USD layer is the scene; the other entries are textures and further layers.
#if ENABLE_EXTRA_3D
namespace eve::scene {
namespace {
constexpr size_t maxEntries = 20'000;

bool endsWith(std::string_view name, std::string_view suffix) {
    if (name.size() < suffix.size()) return false;
    const auto tail = name.substr(name.size() - suffix.size());
    return std::equal(tail.begin(), tail.end(), suffix.begin(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == b;
    });
}

bool isLayer(std::string_view name) { return endsWith(name, ".usdc") || endsWith(name, ".usda") || endsWith(name, ".usd"); }

bool isTexture(std::string_view name) {
    for (const std::string_view extension : {".png", ".jpg", ".jpeg", ".exr", ".tif", ".tiff", ".hdr", ".webp", ".avif", ".ktx",
                                              ".ktx2", ".dds", ".tga", ".bmp"})
        if (endsWith(name, extension)) return true;
    return false;
}
}

Scene readUsdz(std::shared_ptr<IByteStream> stream, const Limits& limits, const Deadline& deadline) {
    Scene scene;
    scene.format = "USDZ";
    auto zip = ZipArchive::open(std::move(stream), maxEntries);
    if (!zip) {
        scene.notes |= noteDamaged | noteNoGeometry;
        return scene;
    }
    const ZipArchive::Entry* layer = nullptr;
    uint64_t textures = 0;
    for (const auto& entry : zip->entries()) {
        if (entry.directory) continue;
        ++scene.files;
        if (!layer && isLayer(entry.name)) layer = &entry;
        else if (isTexture(entry.name)) ++textures;
    }
    if (!layer) {
        scene.textures = textures;
        scene.notes |= noteNoLayer | noteNoGeometry;
        return scene;
    }
    Scene inner;
    bool read = false;
    if (layer->size > limits.input || (layer->method == 0 && layer->size > 32 * MiB)) {
        scene.notes |= noteTooLarge;
    } else if (auto bytes = zip->extract(*layer, static_cast<size_t>(limits.input))) {
        (void)usd::guarded(scene, [&] {
            const Source source(std::move(*bytes));
            inner = readUsd(source, limits, deadline);
            read = true;
        });
    } else {
        scene.notes |= noteDamaged;
    }
    const unsigned notes = scene.notes;
    const uint64_t files = scene.files;
    if (read) scene = std::move(inner);
    scene.notes |= notes;
    scene.files = files;
    scene.format = std::format("USDZ ({})", read ? scene.format : std::string("USD"));
    scene.textures = std::max(scene.textures, textures);
    if (!read) scene.notes |= noteNoGeometry;
    return scene;
}
}
#endif
