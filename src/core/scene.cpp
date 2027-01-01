#include "archive_tree.h"
#include "card.h"
#include "groups.h"
#include "scene_fbx.h"
#include "scene_usd.h"
#include "tools.h"

// FBX, USD (usda, usdc, usd) and USDZ: geometry is decoded into a geom::Mesh and drawn with geom::renderMesh.
// A file whose geometry cannot be decoded gets an information card that says why.
#if ENABLE_EXTRA_3D
namespace eve {
namespace {
using scene::Scene;

enum class Kind { none, fbx, usda, usdc, usdz };

Kind kindOf(Bytes head) {
    if (scene::isFbx(head)) return Kind::fbx;
    if (scene::isCrate(head)) return Kind::usdc;
    if (scene::isUsda(head)) return Kind::usda;
    if (chars(head).starts_with("PK\x03\x04"sv)) return Kind::usdz;
    return Kind::none;
}

std::string kindName(Kind kind) {
    switch (kind) {
    case Kind::fbx: return "FBX";
    case Kind::usda: return "USDA";
    case Kind::usdc: return "USDC";
    case Kind::usdz: return "USDZ";
    default: return {};
    }
}

constexpr std::pair<unsigned, std::wstring_view> noteTexts[]{
    {scene::noteNoGeometry, L"No mesh or shape found"},
    {scene::noteNoLayer, L"The package has no USD layer"},
    {scene::noteVersion, L"Unsupported file version"},
    {scene::noteEncoding, L"Geometry encoding not supported"},
    {scene::noteTooLarge, L"Part of the scene is over the size limits"},
    {scene::noteDamaged, L"Some data is damaged or truncated"},
    {scene::notePartial, L"Reading stopped at a size or time limit"},
    {scene::noteReferences, L"References and variants are not followed"},
    {scene::noteSimplified, L"The drawing is simplified"},
};

std::wstring number(uint64_t value) { return std::format(L"{}", value); }

std::wstring triangleText(uint64_t count) { return std::format(L"{} {}", count, count == 1 ? L"triangle" : L"triangles"); }

// The size along each source axis; a min/max pair is too long for the card.
std::wstring boundsText(const scene::Bounds& b) {
    using scene::trimmed;
    return std::format(L"X {} \u00d7 Y {} \u00d7 Z {}", trimmed(b.hi.x - b.lo.x), trimmed(b.hi.y - b.lo.y),
                       trimmed(b.hi.z - b.lo.z));
}

// Label/value pairs in the order they matter; labels and values are already in the document's language.
std::vector<CardRow> rows(const Document& doc, const Scene& info, bool withFormat) {
    const auto& language = doc.language;
    std::vector<CardRow> out;
    const auto add = [&](std::wstring_view label, std::wstring value) {
        out.push_back({std::wstring(language.text(label)), std::move(value)});
    };
    for (const auto& [bit, sentence] : noteTexts)
        if (info.notes & bit) add(L"Note", std::wstring(language.text(sentence)));
    if (withFormat) add(L"Format", archive::decodeName(info.format));
    if (info.triangles)
        add(L"Geometry", std::format(L"{} {} | {}", info.vertices, language.text(L"vertices"), triangleText(info.triangles)));
    if (info.bounds.valid()) add(L"Bounding box", boundsText(info.bounds));
    if (info.upStated) add(L"Up axis", std::format(L"{}{}", info.upNegative ? L"-" : L"", static_cast<wchar_t>(info.up)));
    if (info.metersPerUnit > 0) add(L"Meters per unit", scene::trimmed(info.metersPerUnit));
    if (info.objects) add(L"Objects", number(info.objects));
    if (info.meshes) add(L"Meshes", number(info.meshes));
    if (!info.generator.empty()) add(L"Generator", archive::decodeName(info.generator));
    if (info.materials) add(L"Materials", number(info.materials));
    if (info.textures) add(L"Textures", number(info.textures));
    if (info.files) add(L"Files", number(info.files));
    return out;
}

wil::com_ptr<IWICBitmapSource> pictureOf(const Bitmap& bitmap) {
    wil::com_ptr<IWICBitmap> picture;
    THROW_IF_FAILED(imaging()->CreateBitmapFromMemory(bitmap.width, bitmap.height, GUID_WICPixelFormat32bppPBGRA,
                                                      bitmap.width * 4, bitmap.width * bitmap.height * 4, bitmap.bits,
                                                      picture.put()));
    return picture.query<IWICBitmapSource>();
}

// The renderer consumes the mesh it is given, so it gets a copy.
Result<Bitmap> drawMesh(const Scene& scene, UINT side) {
    if (scene.mesh.faces.empty()) return fail("No triangles in model");
    geom::Mesh mesh = scene.mesh;
    return geom::renderMesh(mesh, side);
}

class SceneGraphHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "SceneGraphHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::sceneGraph; }

    bool probe(std::string_view ext, Bytes prefix) const override {
        const Kind kind = kindOf(prefix);
        if (ext == ".fbx") return kind == Kind::fbx;
        if (ext == ".usda") return kind == Kind::usda;
        if (ext == ".usdc") return kind == Kind::usdc;
        if (ext == ".usd") return kind == Kind::usdc || kind == Kind::usda;
        return ext == ".usdz" && kind == Kind::usdz;
    }

    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override try {
        auto loaded = load(doc);
        if (!loaded) return std::unexpected(loaded.error());
        const Scene& info = **loaded;
        if (auto bitmap = drawMesh(info, side)) {
            stampBadge(*bitmap, doc);
            return bitmap;
        }
        return drawCard(doc, side, false, {.title = archive::decodeName(info.format), .rows = rows(doc, info, false)});
    } catch (const wil::ResultException& e) {
        return fail("Cannot draw the scene", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while reading the scene", E_OUTOFMEMORY);
    }

    Result<Bitmap> render_preview(const Document& doc, UINT side) const override try {
        auto loaded = load(doc);
        if (!loaded) return std::unexpected(loaded.error());
        const Scene& info = **loaded;
        CardSpec card{.title = archive::decodeName(info.format), .rows = rows(doc, info, false)};
        if (auto bitmap = drawMesh(info, std::max<UINT>(32, static_cast<UINT>(static_cast<float>(side) * .6f))))
            card.image = pictureOf(*bitmap);
        return drawCard(doc, side, true, card);
    } catch (const wil::ResultException& e) {
        return fail("Cannot draw the scene", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while reading the scene", E_OUTOFMEMORY);
    }

    Result<Properties> read_properties(const Document& doc) const override try {
        auto loaded = load(doc);
        if (!loaded) return std::unexpected(loaded.error());
        const Scene& info = **loaded;
        Properties p;
        p.vertices = static_cast<size_t>(info.vertices);
        p.triangles = static_cast<size_t>(info.triangles);
        auto facts = rows(doc, info, true);
        if (info.triangles && info.bounds.valid()) {
            p.comment = std::format(L"{} {} | {} | {} {}", info.vertices, doc.language.text(L"vertices"),
                                    triangleText(info.triangles), doc.language.text(L"bbox"), boundsText(info.bounds));
        } else if (!facts.empty()) {
            p.comment = facts.front().value;
        }
        for (auto& [label, value] : facts) p.details.emplace_back(std::move(label), std::move(value));
        return p;
    } catch (const wil::ResultException& e) {
        return fail("Cannot read the scene", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while reading the scene", E_OUTOFMEMORY);
    }

    // Parses once per Document; the thumbnail, the preview and the properties share the result.
    static Result<std::shared_ptr<const Scene>> load(const Document& doc) {
        if (doc.cache) return std::static_pointer_cast<const Scene>(doc.cache);
        const Kind kind = kindOf(doc.data);
        if (kind == Kind::none || !doc.stream) return fail("Unrecognized scene file");
        const scene::Limits limits;
        const scene::Deadline deadline(limits.time);
        Scene built;
        built.format = kindName(kind);
        if (doc.stream->size() > limits.input) {
            built.notes |= scene::noteTooLarge;
        } else {
            (void)scene::usd::guarded(built, [&] {
                if (kind == Kind::usdz) {
                    built = scene::readUsdz(doc.stream, limits, deadline);
                    return;
                }
                const scene::Source source(*doc.stream, doc.data);
                built = kind == Kind::fbx ? scene::readFbx(source, limits, deadline)
                      : kind == Kind::usdc ? scene::readCrate(source, limits, deadline)
                                           : scene::readUsda(source, limits, deadline);
            });
        }
        if (!built.triangles) built.notes |= scene::noteNoGeometry;
        auto shared = std::make_shared<Scene>(std::move(built));
        doc.cache = shared;
        return shared;
    }
};
}
const IFormatHandler& sceneGraph() { static SceneGraphHandler h; return h; }
}
#endif
