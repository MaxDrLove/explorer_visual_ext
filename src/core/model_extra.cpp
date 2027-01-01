#include "card.h"
#include "groups.h"
#include "m3d.h"
#include "tools.h"

// glTF/GLB/VRM, AMF, Collada, VRML and X3D: the loaders in m3d_*.cpp build a geom::Mesh, geom::renderMesh draws it.
#if ENABLE_EXTRA_3D
namespace eve {
namespace {
using m3d::Model;

bool glbContainer(Bytes b) {
    return b.size() >= 20 && chars(b).starts_with("glTF") && number(b, 4, 4, true) == 2 && chars(b).substr(16, 4) == "JSON";
}

bool gltfJson(std::string_view text) {
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    const auto at = text.find_first_not_of(" \t\r\n");
    if (at == std::string_view::npos || text[at] != '{') return false;
    for (const std::string_view key : {"\"asset\"", "\"meshes\"", "\"accessors\"", "\"bufferViews\"", "\"scenes\""})
        if (text.contains(key)) return true;
    return false;
}

// Local name of the XML root element (after the declaration, comments and DOCTYPE); empty when the text is not XML.
std::string_view xmlRoot(std::string_view s) {
    if (s.starts_with("\xEF\xBB\xBF")) s.remove_prefix(3);
    for (;;) {
        const auto at = s.find_first_not_of(" \t\r\n");
        if (at == std::string_view::npos) return {};
        s.remove_prefix(at);
        if (s.front() != '<') return {};
        if (s.starts_with("<?") || s.starts_with("<!--")) {
            const auto stop = s.find(s[1] == '?' ? "?>" : "-->");
            if (stop == std::string_view::npos) return {};
            s.remove_prefix(stop + (s[1] == '?' ? 2 : 3));
        } else if (s.starts_with("<!")) {
            size_t nest = 0, i = 2;
            for (; i < s.size(); ++i) {
                if (s[i] == '[') ++nest;
                else if (s[i] == ']' && nest) --nest;
                else if (s[i] == '>' && !nest) break;
            }
            if (i >= s.size()) return {};
            s.remove_prefix(i + 1);
        } else {
            size_t i = 1;
            while (i < s.size() && s[i] != '>' && s[i] != '/' && s[i] != ' ' && s[i] != '\t' && s[i] != '\r' && s[i] != '\n') ++i;
            const auto name = s.substr(1, i - 1);
            const auto colon = name.rfind(':');
            return colon == std::string_view::npos ? name : name.substr(colon + 1);
        }
    }
}

bool vrmlHeader(std::string_view text) {
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    return text.starts_with("#VRML") || text.starts_with("#X3D");
}

// A ZIP-compressed AMF holds the .amf document as its first entry.
bool zippedAmf(Bytes b) {
    if (b.size() < 30 || !chars(b).starts_with("PK\x03\x04")) return false;
    const size_t length = number(b, 26, 2, true);
    if (b.size() < 30 + length || length < 4) return false;
    const auto name = chars(b).substr(30 + length - 4, 4);
    return std::ranges::equal(name, std::string_view(".amf"), [](char a, char c) { return std::tolower(static_cast<unsigned char>(a)) == c; });
}

bool gzippedVrml(Bytes b) {
    if (b.size() < 18 || octet(b, 0) != 0x1f || octet(b, 1) != 0x8b || octet(b, 2) != 8) return false;
    auto head = gunzip(b, 4096, true);
    return head && head->size() >= 5 && (vrmlHeader(chars(*head)) || xmlRoot(chars(*head)) == "X3D");
}

bool recognised(std::string_view ext, Bytes prefix) {
    const auto text = chars(prefix);
    if (ext == ".glb" || ext == ".vrm" || ext == ".gltf") return glbContainer(prefix) || gltfJson(text);
    if (ext == ".amf") return xmlRoot(text) == "amf" || zippedAmf(prefix);
    if (ext == ".dae") return xmlRoot(text) == "COLLADA";
    if (ext == ".x3d" || ext == ".wrl") return vrmlHeader(text) || xmlRoot(text) == "X3D" || gzippedVrml(prefix);
    return false;
}

wil::com_ptr<IWICBitmapSource> pictureOf(const Bitmap& bitmap) {
    wil::com_ptr<IWICBitmap> wic;
    THROW_IF_FAILED(imaging()->CreateBitmapFromMemory(bitmap.width, bitmap.height, GUID_WICPixelFormat32bppPBGRA,
        bitmap.width * 4, bitmap.width * bitmap.height * 4, bitmap.bits, wic.put()));
    return wic.query<IWICBitmapSource>();
}

class Model3DExtraHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "Model3DExtraHandler"; }
    bool range_read() const noexcept override { return true; }
    uint64_t max_size() const noexcept override { return 256 * MiB; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::model3DExtra; }
    bool probe(std::string_view ext, Bytes prefix) const override {
        try { return recognised(ext, prefix); } catch (...) { return false; }
    }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override { return draw(doc, side, false); }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override { return draw(doc, side, true); }
    Result<Properties> read_properties(const Document& doc) const override try {
        auto loaded = load(doc);
        if (!loaded) return std::unexpected(loaded.error());
        const Model& m = *loaded;
        Properties p{.comment = std::format(L"{} {} | {} {} | {} ({}, {}, {}) - ({}, {}, {})", m.vertices,
            doc.language.text(L"vertices"), m.triangles, m.triangles == 1 ? L"triangle" : L"triangles",
            doc.language.text(L"bbox"), m.lo.x, m.lo.y, m.lo.z, m.hi.x, m.hi.y, m.hi.z),
            .vertices = m.vertices, .triangles = m.triangles};
        for (const auto& d : m.details) p.details.emplace_back(std::wstring(doc.language.text(d.label)), d.value);
        for (const auto note : m.notes)
            p.details.emplace_back(std::wstring(doc.language.text(L"Note")), std::wstring(doc.language.text(note)));
        return p;
    } catch (const std::bad_alloc&) {
        return fail("Format size limit exceeded", E_OUTOFMEMORY);
    }

    static Result<Model> load(const Document& doc) {
        const auto& ext = doc.extension;
        if (ext == ".glb" || ext == ".gltf" || ext == ".vrm") return m3d::loadGltf(doc);
        if (ext == ".amf") return m3d::loadAmf(doc);
        if (ext == ".dae") return m3d::loadCollada(doc);
        return m3d::loadVrml(doc);
    }

    // Thumbnails carry the file-type badge. Previews are the plain render, except for models that have descriptive
    // metadata (VRM) or that could only be shown as a bounding box: a card then adds the rows that explain them.
    static Result<Bitmap> draw(const Document& doc, UINT side, bool preview) try {
        auto loaded = load(doc);
        if (!loaded) return std::unexpected(loaded.error());
        Model& m = *loaded;
        const bool card = preview && (m.meta || m.boxOnly);
        auto bitmap = geom::renderMesh(m.mesh, side, {.backdrop = preview && !card});
        if (!bitmap) return bitmap;
        if (!preview) stampBadge(*bitmap, doc);
        if (!card) return bitmap;
        CardSpec spec{.title = m.title, .image = pictureOf(*bitmap)};
        for (const auto& d : m.details)
            if (d.label != L"Title") spec.rows.push_back({std::wstring(doc.language.text(d.label)), d.value});
        spec.rows.push_back({std::wstring(doc.language.text(L"Geometry")),
            std::format(L"{} {} | {} {}", m.vertices, doc.language.text(L"vertices"), m.triangles,
                        m.triangles == 1 ? L"triangle" : L"triangles")});
        for (const auto note : m.notes)
            spec.rows.push_back({std::wstring(doc.language.text(L"Note")), std::wstring(doc.language.text(note))});
        return drawCard(doc, side, true, spec);
    } catch (const wil::ResultException& e) {
        return fail("Cannot draw the document card", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Format size limit exceeded", E_OUTOFMEMORY);
    }
};
}
const IFormatHandler& model3DExtra() { static Model3DExtraHandler h; return h; }
}
#endif
