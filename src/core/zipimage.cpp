#include "doc_books.h"
#include "groups.h"
#include <charconv>
#include <cmath>
#include <nlohmann/json.hpp>

// Krita (.kra), OpenRaster (.ora) and Figma (.fig) files: a ZIP that carries a ready-made preview image and a little
// metadata. Old Figma files (`fig-kiwi`) and MATLAB figures (MAT-files) share the .fig extension and get a plain card.
// The same goes for the work files listed in `packaged`: iWork, Sketch, Adobe XD, Procreate, XMind, MuseScore, FreeCAD.
namespace eve::doc {
namespace {
constexpr uint64_t maxDimension = 1'000'000;
constexpr size_t maxLayers = 100000, maxFigmaMeta = 64 * 1024, maxFigmaDepth = 16;

std::optional<UINT> dimension(std::string_view text) {
    const auto n = count(text);
    if (!n || !*n || *n > maxDimension) return std::nullopt;
    return static_cast<UINT>(*n);
}
std::optional<double> real(std::string_view text) {
    text = trim(text);
    double value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value)) return std::nullopt;
    return value;
}
// "300 dpi", or "300 × 72 dpi" when the axes differ.
std::wstring resolution(std::string_view x, std::string_view y, Language language) {
    const auto horizontal = real(x), vertical = real(y.empty() ? x : y);
    const auto sane = [](const std::optional<double>& v) { return v && *v >= 1 && *v <= 100000; };
    if (!sane(horizontal) || !sane(vertical)) return {};
    const auto show = [&](double v) { return decimal(v, std::abs(v - std::round(v)) < .05 ? 0 : 1, language); };
    if (std::abs(*horizontal - *vertical) < .05) return show(*horizontal) + L" dpi";
    return show(*horizontal) + L" \u00d7 " + show(*vertical) + L" dpi";
}

struct Space {
    std::wstring_view model, depth;
    UINT channels;
};
// Krita names its colour spaces <model>[A] plus an optional depth: RGBA, RGBAF16, GRAYA16, CMYK, CMYKAU16, LABA, LABAU8,
// XYZA8, XYZAF32, YCBCRA8... A bare model or "<model>A" is the model's default depth.
std::optional<Space> colourSpace(std::string_view name) {
    struct Model { std::string_view prefix; std::wstring_view model; UINT channels; std::wstring_view plain; };
    static constexpr Model models[]{{"rgb", L"RGB", 4, L"8-bit"}, {"gray", L"Grayscale", 2, L"8-bit"},
        {"cmyk", L"CMYK", 5, L"8-bit"}, {"lab", L"Lab", 4, L"16-bit"}, {"xyz", L"XYZ", 4, L"16-bit"},
        {"ycbcr", L"YCbCr", 4, L"8-bit"}};
    const auto lowered = lower(name);
    for (const auto& model : models) {
        if (!lowered.starts_with(model.prefix)) continue;
        std::string_view suffix = std::string_view(lowered).substr(model.prefix.size());
        if (suffix.starts_with('a')) suffix.remove_prefix(1);
        std::wstring_view depth;
        if (suffix.empty()) depth = model.plain;
        else if (suffix == "8" || suffix == "u8") depth = L"8-bit";
        else if (suffix == "16" || suffix == "u16") depth = L"16-bit";
        else if (suffix == "f16") depth = L"16-bit float";
        else if (suffix == "f32") depth = L"32-bit float";
        else if (suffix == "f64") depth = L"64-bit float";
        else return std::nullopt;
        return Space{model.model, depth, model.channels};
    }
    return std::nullopt;
}

std::string textOf(const Node* parent, std::string_view name) {
    if (!parent) return {};
    const Node* node = parent->child(name);
    return node ? node->content() : std::string();
}
bool placeholder(std::string_view s) {
    return s.empty() || iequals(s, "Unknown") || iequals(s, "Unnamed");
}

Result<Card> readKrita(const Document& doc, const Package& package) {
    const auto maindoc = readXml(package, "maindoc.xml");
    const Node* image = maindoc ? maindoc->find("IMAGE") : nullptr;
    std::string mime;
    if (auto bytes = package.read("mimetype", 256)) mime = std::string(trim(chars(*bytes)));
    if (!image && !istarts(mime, "application/x-krita") && !istarts(mime, "application/vnd.krita"))
        return fail("Content does not match extension");

    Card card;
    const auto info = readXml(package, "documentinfo.xml", MiB);
    const Node* about = info ? info->find("about") : nullptr;
    const Node* person = info ? info->find("author") : nullptr;
    std::string title = textOf(about, "title");
    if (title.empty() && image && !placeholder(image->attr("name"))) title = std::string(image->attr("name"));
    std::string author = textOf(person, "full-name");
    if (placeholder(author)) author = textOf(about, "initial-creator");
    if (placeholder(author)) author.clear();

    card.title = tidy(title, 160);
    card.heading = tr(doc, L"Krita document");
    if (image) {
        const auto w = dimension(image->attr("width")), h = dimension(image->attr("height"));
        if (w && h) {
            card.width = *w;
            card.height = *h;
            card.add(L"Dimensions", dimensions(*w, *h));
        }
        const auto layers = image->all("layer", maxLayers).size();
        if (layers) card.add(L"Layers", whole(layers));
        if (const auto space = colourSpace(image->attr("colorspacename"))) {
            card.channels = space->channels;
            card.add(L"Colour space", tr(doc, space->model) + L" \u00b7 " + tr(doc, space->depth));
        } else {
            card.add(L"Colour space", image->attr("colorspacename"), 40);
        }
        card.add(L"Resolution", resolution(image->attr("x-res"), image->attr("y-res"), doc.language));
    }
    card.add(L"Author", author, 120);
    card.add(L"Description", textOf(about, "description"), 300);
    if (const auto created = textOf(about, "creation-date"); !created.empty())
        card.add(L"Created", dateText(created, true));
    if (const auto modified = textOf(about, "date"); !modified.empty()) card.add(L"Modified", dateText(modified, true));
    if (maindoc)
        if (const Node* root = maindoc->find("DOC"); root && !root->attr("kritaVersion").empty())
            card.add(L"Application", "Krita " + std::string(root->attr("kritaVersion")), 40);
    card.summary = summary(card.title, tidy(author, 120), card.heading);
    card.picture = firstPicture(package, std::vector<std::string>{"preview.png", "mergedimage.png"}, 2);
    return card;
}

Result<Card> readOpenRaster(const Document& doc, const Package& package) {
    const auto stack = readXml(package, "stack.xml");
    const Node* image = stack ? stack->find("image") : nullptr;
    std::string mime;
    if (auto bytes = package.read("mimetype", 256)) mime = std::string(trim(chars(*bytes)));
    if (!image && !iequals(mime, "image/openraster")) return fail("Content does not match extension");

    Card card;
    card.heading = tr(doc, L"OpenRaster image");
    if (image) {
        const auto w = dimension(image->attr("w")), h = dimension(image->attr("h"));
        if (w && h) {
            card.width = *w;
            card.height = *h;
            card.add(L"Dimensions", dimensions(*w, *h));
        }
        const auto layers = image->all("layer", maxLayers);
        if (!layers.empty()) {
            card.add(L"Layers", whole(layers.size()));
            std::string names;
            for (size_t i = 0; i < layers.size() && i < 6; ++i) {
                const auto name = trim(layers[i]->attr("name"));
                if (name.empty()) continue;
                if (!names.empty()) names += ", ";
                names += name.substr(0, 40);
            }
            if (layers.size() > 6 && !names.empty()) names += ", \xe2\x80\xa6";
            card.add(L"Layer names", names, 160);
        }
        card.add(L"Resolution", resolution(image->attr("xres"), image->attr("yres"), doc.language));
        card.channels = 4;
    }
    card.summary = card.heading;
    card.picture = firstPicture(package, std::vector<std::string>{"Thumbnails/thumbnail.png", "mergedimage.png"}, 2);
    return card;
}

std::string jsonString(const nlohmann::json& object, std::string_view key) {
    if (!object.is_object()) return {};
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}
// Figma nests its metadata three levels deep at most. A document that goes far deeper is hostile or foreign, and a
// parser should not be asked to walk it: brackets outside strings are counted first.
bool nestsDeeperThan(std::string_view json, size_t limit) {
    size_t depth = 0;
    bool inString = false;
    for (size_t i = 0; i < json.size(); ++i) {
        const char c = json[i];
        if (inString) {
            if (c == '\\') ++i;
            else if (c == '"') inString = false;
        } else if (c == '"') {
            inString = true;
        } else if (c == '[' || c == '{') {
            if (++depth > limit) return true;
        } else if ((c == ']' || c == '}') && depth) {
            --depth;
        }
    }
    return false;
}

Result<Card> readFigma(const Document& doc, const Package& package) {
    if (!package.find("canvas.fig") && !package.find("meta.json") && !package.find("thumbnail.png"))
        return fail("Content does not match extension");
    Card card;
    card.heading = tr(doc, L"Figma document");
    std::string name, exported;
    if (auto bytes = package.read("meta.json", maxFigmaMeta); bytes && !nestsDeeperThan(chars(*bytes), maxFigmaDepth)) {
        const auto meta = nlohmann::json::parse(chars(*bytes), nullptr, false);
        name = jsonString(meta, "file_name");
        exported = jsonString(meta, "exported_at");
    }
    card.title = tidy(name, 160);
    card.add(L"Exported", exported.empty() ? std::wstring() : dateText(exported, true));
    if (const auto images = package.filesUnder("images/")) card.add(L"Images", whole(images));
    card.summary = summary(card.title, {}, card.heading);
    card.picture = firstPicture(package, std::vector<std::string>{"thumbnail.png"}, 1);
    return card;
}

// Work files that are a ZIP with a picture of the work inside: the first listed entry that decodes is the thumbnail.
// iWork's "QuickLook" folder, Sketch's "previews", Adobe XD's "preview.png", XMind, MuseScore and FreeCAD's thumbnails.
struct Packaged {
    std::string_view extension;
    std::wstring_view kind;   // English, translated on display
    Artwork::Kind art;
    std::array<std::string_view, 4> pictures;
};
constexpr Packaged packaged[]{
    {".pages", L"Apple Pages document", Artwork::Kind::text,
     {"QuickLook/Thumbnail.jpg", "QuickLook/Thumbnail.png", "preview.jpg", "preview.png"}},
    {".numbers", L"Apple Numbers spreadsheet", Artwork::Kind::sheet,
     {"QuickLook/Thumbnail.jpg", "QuickLook/Thumbnail.png", "preview.jpg", "preview.png"}},
    {".key", L"Apple Keynote presentation", Artwork::Kind::slides,
     {"QuickLook/Thumbnail.jpg", "QuickLook/Thumbnail.png", "preview.jpg", "preview.png"}},
    {".sketch", L"Sketch document", Artwork::Kind::drawing, {"previews/preview.png", "previews/preview.jpg", "", ""}},
    {".xd", L"Adobe XD document", Artwork::Kind::drawing,
     {"preview.png", "thumbnail.png", "renditions/preview.png", "renditions/thumbnail.png"}},
    {".procreate", L"Procreate artwork", Artwork::Kind::drawing, {"QuickLook/Thumbnail.png", "QuickLook/Thumbnail.jpg", "", ""}},
    {".xmind", L"XMind mind map", Artwork::Kind::drawing, {"Thumbnails/thumbnail.png", "", "", ""}},
    {".mscz", L"MuseScore score", Artwork::Kind::text, {"Thumbnails/thumbnail.png", "", "", ""}},
    {".fcstd", L"FreeCAD document", Artwork::Kind::drawing, {"thumbnails/Thumbnail.png", "", "", ""}},
    {".lxf", L"LEGO Digital Designer model", Artwork::Kind::drawing, {"IMAGE100.LIF", "", "", ""}},
};
const Packaged* packagedFormat(std::string_view extension) {
    const auto ext = lower(extension);
    const auto found = std::ranges::find(packaged, ext, &Packaged::extension);
    return found == std::end(packaged) ? nullptr : &*found;
}
Result<Card> readPackaged(const Document& doc, const Package& package, const Packaged& format) {
    std::vector<std::string> names;
    for (const auto name : format.pictures)
        if (!name.empty()) names.emplace_back(name);
    Card card;
    card.heading = tr(doc, format.kind);
    card.picture = firstPicture(package, names, 2);
    size_t files = 0;
    for (const auto& entry : package.entries()) files += !entry.directory;
    if (!files) return fail("Content does not match extension");
    card.add(L"Format", card.heading);
    card.add(L"Files", whole(files));
    card.addPictureSize(L"Resolution");
    card.summary = card.heading;
    card.art = {format.art, iconLabel(doc.extension), {}, 0, 0};
    return card;
}

// Figma's own container: "fig-kiwi" (or "fig-jam." for FigJam), a little-endian version, then compressed chunks.
Card readKiwi(const Document& doc) {
    const auto head = chars(doc.data);
    const bool jam = head.starts_with("fig-jam.");
    Card card;
    card.heading = tr(doc, jam ? L"FigJam document" : L"Figma document");
    card.add(L"Format", tr(doc, jam ? L"FigJam binary file" : L"Figma binary file"));
    if (doc.data.size() >= 12) card.add(L"Version", whole(number(doc.data, 8, 4, true)));
    card.add(L"Note", tr(doc, L"No preview image is stored in this file"));
    card.summary = card.heading;
    return card;
}

// A MATLAB figure is a MAT-file whose text header reads "MATLAB 5.0 MAT-file, Platform: PCWIN64, Created on: ...".
Card readMatlab(const Document& doc) {
    auto head = std::string(chars(doc.data).substr(0, 116));
    head.resize(std::min(head.size(), head.find('\0')));
    Card card;
    card.heading = tr(doc, L"MATLAB figure");
    const auto field = [&](std::string_view key, std::string_view end) {
        const auto at = head.find(key);
        if (at == head.npos) return std::string();
        const auto from = at + key.size();
        return std::string(trim(std::string_view(head).substr(from, std::min(head.size(), head.find(end, from)) - from)));
    };
    card.add(L"Format", head.starts_with("MATLAB ") ? "MATLAB " + field("MATLAB ", " ") : std::string(), 40);
    card.add(L"Platform", field("Platform:", ","), 40);
    auto created = field("Created on:", ",");
    created.resize(std::min(created.size(), created.find(" HDF5")));   // v7.3 files append "HDF5 schema 1.00 ."
    card.add(L"Created", created, 40);
    card.add(L"Note", tr(doc, L"No preview image is stored in this file"));
    card.summary = card.heading;
    return card;
}

Result<Card> readZipImage(const Document& doc) {
    return guarded([&]() -> Result<Card> {
        const auto ext = lower(doc.extension);
        if (ext == ".fig" && !zipSignature(doc.data)) {
            const auto head = chars(doc.data);
            if (head.starts_with("fig-kiwi") || head.starts_with("fig-jam.")) return readKiwi(doc);
            if (head.starts_with("MATLAB ")) return readMatlab(doc);
            return fail("Content does not match extension");
        }
        auto opened = Package::open(doc.stream);
        if (!opened) return std::unexpected(opened.error());
        if (ext == ".kra") return readKrita(doc, *opened);
        if (ext == ".ora") return readOpenRaster(doc, *opened);
        if (ext == ".fig") return readFigma(doc, *opened);
        if (const auto* format = packagedFormat(ext)) return readPackaged(doc, *opened, *format);
        return fail("Content does not match extension");
    });
}
}
}

namespace eve {
namespace {
class ZipImageHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "ZipImageHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::zipImage; }
    bool probe(std::string_view ext, Bytes prefix) const override {
        const auto e = doc::lower(ext);
        const auto head = chars(prefix);
        if (e == ".fig" && (head.starts_with("fig-kiwi") || head.starts_with("fig-jam.") || head.starts_with("MATLAB ")))
            return true;
        const auto first = doc::firstEntry(prefix);
        if (!first) return false;
        if (e == ".fig") return first->name != "mimetype";   // Figma exports never start with one; EPUB, ODF and Krita do
        if (first->name != "mimetype" || !first->text) return true;
        const auto mime = doc::trim(*first->text);
        if (doc::iequals(mime, "application/zip")) return true;   // some Krita templates ship a generic one; the reader decides
        if (e == ".kra") return doc::istarts(mime, "application/x-krita") || doc::istarts(mime, "application/vnd.krita");
        if (e == ".ora") return doc::iequals(mime, "image/openraster");
        return true;
    }
    Result<std::shared_ptr<const doc::Card>> card(const Document& d) const {
        return doc::cachedCard(d, [&] { return doc::readZipImage(d); });
    }
    Result<Bitmap> render_thumbnail(const Document& d, UINT side) const override {
        auto c = card(d);
        if (!c) return std::unexpected(c.error());
        return doc::render(d, side, false, **c);
    }
    Result<Bitmap> render_preview(const Document& d, UINT side) const override {
        auto c = card(d);
        if (!c) return std::unexpected(c.error());
        return doc::render(d, side, true, **c);
    }
    Result<Properties> read_properties(const Document& d) const override {
        auto c = card(d);
        if (!c) return std::unexpected(c.error());
        return doc::properties(d, **c);
    }
};
}
const IFormatHandler& zipImage() { static ZipImageHandler h; return h; }
}
