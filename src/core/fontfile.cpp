#include "asset_specimen.h"
#include "card.h"
#include "groups.h"

// Web fonts that Windows cannot preview: WOFF is rebuilt into an sfnt in memory, WOFF2 goes through the reference
// decoder, and the specimen is drawn with DirectWrite from that image. Nothing is installed or written to disk.
namespace eve {
namespace {
using asset::WebFont;
using Rows = std::vector<std::pair<std::wstring, std::wstring>>;

Result<std::shared_ptr<const WebFont>> loaded(const Document& doc) {
    if (doc.cache) return std::static_pointer_cast<const WebFont>(doc.cache);
    auto font = asset::loadWebFont(doc.data, doc.language.locale());
    if (!font) return std::unexpected(font.error());
    auto shared = std::make_shared<WebFont>(std::move(*font));
    doc.cache = shared;
    return shared;
}

std::wstring formatName(const WebFont& font) { return font.kind == WebFont::Kind::woff ? L"WOFF 1.0" : L"WOFF2"; }
std::wstring fullFamily(const WebFont& font) {
    const auto& names = font.info.names;
    std::wstring text = names.family;
    if (!names.style.empty()) text += (text.empty() ? L"" : L" ") + names.style;
    return text;
}
std::wstring glyphText(const WebFont& font, Language language) {
    return std::format(L"{} {}", font.info.glyphs, language.text(font.info.glyphs == 1 ? L"glyph" : L"glyphs"));
}

std::wstring summary(const WebFont& font, Language language) {
    std::vector<std::wstring> parts;
    if (auto name = fullFamily(font); !name.empty()) parts.push_back(std::move(name));
    if (!font.info.names.version.empty()) parts.push_back(font.info.names.version);
    if (font.info.glyphs) parts.push_back(glyphText(font, language));
    parts.push_back(formatName(font));
    std::wstring text;
    for (const auto& part : parts) text += (text.empty() ? L"" : L" | ") + part;
    return text;
}

// Label/value rows shared by the properties and by the information card shown when DirectWrite cannot load a font.
Rows describe(const WebFont& font, Language language) {
    const auto& n = font.info.names;
    const auto& m = font.meta;
    Rows rows;
    const auto add = [&](std::wstring_view label, std::wstring value) {
        if (!value.empty()) rows.emplace_back(std::wstring(language.text(label)), std::move(value));
    };
    const auto either = [](const std::wstring& first, const std::wstring& second) { return first.empty() ? second : first; };
    add(L"Family", n.family);
    add(L"Style", n.style);
    add(L"Full name", n.fullName);
    add(L"PostScript name", n.postscript);
    add(L"Version", n.version);
    if (font.info.glyphs) add(L"Glyphs", std::to_wstring(font.info.glyphs));
    if (font.info.unitsPerEm) add(L"Units per em", std::to_wstring(font.info.unitsPerEm));
    add(L"Format", formatName(font));
    if (font.info.valid) add(L"Outlines", font.info.cff ? L"PostScript (CFF)" : L"TrueType");
    if (font.info.fonts > 1) add(L"Fonts in collection", std::to_wstring(font.info.fonts));
    add(L"Designer", either(n.designer, m.credits));
    add(L"Manufacturer", either(n.manufacturer, m.vendor));
    add(L"License", either(n.license, m.license));
    add(L"License URL", either(n.licenseUrl, m.licenseUrl));
    add(L"Copyright", either(n.copyright, m.copyright));
    add(L"Trademark", either(n.trademark, m.trademark));
    add(L"Description", either(n.description, m.description));
    add(L"Licensee", m.licensee);
    return rows;
}

CardSpec card(const WebFont& font, Language language) {
    CardSpec spec;
    spec.title = fullFamily(font);
    for (auto& [label, value] : describe(font, language)) spec.rows.push_back({std::move(label), std::move(value)});
    return spec;
}

class FontFileHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "FontFileHandler"; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::fontFile; }
    bool probe(std::string_view, Bytes prefix) const override { return asset::hasWebFontSignature(prefix); }

    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        auto font = loaded(doc);
        if (!font) return std::unexpected(font.error());
        auto bitmap = asset::specimenThumbnail(**font, doc, side);
        if (bitmap || bitmap.error().hr == E_OUTOFMEMORY) return bitmap;
        return drawCard(doc, side, false, card(**font, doc.language));
    }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override {
        auto font = loaded(doc);
        if (!font) return std::unexpected(font.error());
        auto bitmap = asset::specimenPreview(**font, doc, side);
        if (bitmap || bitmap.error().hr == E_OUTOFMEMORY) return bitmap;
        return drawCard(doc, side, true, card(**font, doc.language));
    }
    Result<Properties> read_properties(const Document& doc) const override {
        auto font = loaded(doc);
        if (!font) return std::unexpected(font.error());
        Properties properties{.comment = summary(**font, doc.language), .bytes = (*font)->sfnt->size()};
        properties.details = describe(**font, doc.language);
        return properties;
    }
};
}
const IFormatHandler& fontFile() { static FontFileHandler h; return h; }
}
