#include "asset_palette.h"
#include "groups.h"

// GIMP, Adobe ACO and ASE colour swatches rendered as a colour grid.
namespace eve {
namespace {
using asset::Palette;

Result<std::shared_ptr<const Palette>> loaded(const Document& doc) {
    if (doc.cache) return std::static_pointer_cast<const Palette>(doc.cache);
    auto palette = asset::parsePalette(doc.extension, doc.data);
    if (!palette) return std::unexpected(palette.error());
    auto shared = std::make_shared<Palette>(std::move(*palette));
    doc.cache = shared;
    return shared;
}

class PaletteHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "PaletteHandler"; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::paletteFile; }
    bool probe(std::string_view ext, Bytes data) const override { return asset::looksLikePalette(ext, data); }
    uint64_t max_size() const noexcept override { return 16 * MiB; }

    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        auto palette = loaded(doc);
        if (!palette) return std::unexpected(palette.error());
        return asset::paletteThumbnail(**palette, doc, side);
    }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override {
        auto page = render_preview_page(doc, side, 0);
        if (!page) return std::unexpected(page.error());
        return std::move(page->bitmap);
    }
    Result<PreviewPage> render_preview_page(const Document& doc, UINT side, size_t first) const override {
        auto palette = loaded(doc);
        if (!palette) return std::unexpected(palette.error());
        return asset::palettePage(**palette, doc, side, first);
    }
    Result<Properties> read_properties(const Document& doc) const override {
        auto palette = loaded(doc);
        if (!palette) return std::unexpected(palette.error());
        return asset::paletteProperties(**palette, doc.language);
    }
};
}
const IFormatHandler& paletteFile() { static PaletteHandler h; return h; }
}
