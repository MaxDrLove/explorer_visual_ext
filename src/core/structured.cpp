#include "graphics.h"
#include "groups.h"
#include "struct_model.h"
#include <algorithm>
#include <mutex>
#include <new>
#include <optional>

// Jupyter notebooks, HTTP archives and geographic files (GPX, KML, GeoJSON) drawn as documents: the parsing and the
// rendering live in struct_*.cpp; this file routes a Document to its model and keeps the parsed model between renders.
namespace eve {
namespace structured {
Result<json::Value> parseJson(std::string_view text) {
    const auto parsed = json::parse(text);
    if (parsed.status.tooDeep) return fail("JSON document is nested too deeply", E_INVALIDARG);
    if (!parsed.status.valid) return fail("Invalid JSON document");
    return parsed.root;
}
}

namespace {
using namespace structured;

enum class Format { notebook, har, geoJson, gpx, kml };
constexpr size_t kProbeWindow = 64 * 1024;

std::optional<Format> formatOf(std::string_view extension) {
    const auto ext = lowered(extension);
    if (ext == ".ipynb") return Format::notebook;
    if (ext == ".har") return Format::har;
    if (ext == ".geojson") return Format::geoJson;
    if (ext == ".gpx") return Format::gpx;
    if (ext == ".kml") return Format::kml;
    return std::nullopt;
}

// ---- probes ----------------------------------------------------------------------------------------------------
// The registry hands range readers 64 KiB: a value may be cut, so the checks only look at the keys that are visible.
json::Value rootObject(std::string_view text) {
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    const char* end = text.data() + text.size();
    const json::Value value(json::detail::skipSpace(text.data(), end), end);
    return value.isObject() ? value : json::Value{};
}
bool notebookProbe(std::string_view text, bool truncated) {
    const auto root = rootObject(text);
    if (!root) return false;
    bool format = false, cells = false;
    root.members([&](std::string_view key, json::Value v) {
        if (key == "nbformat") format = v.isNumber();
        else if ((key == "cells" || key == "worksheets") && v.isArray()) cells = true;
    });
    // Jupyter writes nbformat last: in a long notebook it lies beyond the window, but a cell already gives it away.
    return format || (truncated && cells && text.find("\"cell_type\"") != text.npos);
}
bool harProbe(std::string_view text) {
    const auto log = rootObject(text).member("log");
    if (!log.isObject()) return false;
    bool known = false;
    log.members([&](std::string_view key, json::Value) {
        if (key == "entries" || key == "creator" || key == "pages" || key == "version" || key == "browser") known = true;
    });
    return known;
}
bool geoJsonProbe(std::string_view text, bool truncated) {
    static constexpr std::string_view types[]{"FeatureCollection", "Feature", "Point", "MultiPoint", "LineString",
                                              "MultiLineString", "Polygon", "MultiPolygon", "GeometryCollection"};
    const auto root = rootObject(text);
    if (!root) return false;
    bool typed = false, hint = false;
    root.members([&](std::string_view key, json::Value v) {
        if (key == "type" && v.isString()) typed = std::find(std::begin(types), std::end(types), v.raw()) != std::end(types);
        else if ((key == "features" || key == "coordinates" || key == "geometries") && v.isArray()) hint = true;
    });
    return typed || (truncated && hint);
}
// Root element of an XML document after the BOM, the declaration, comments and processing instructions.
bool xmlRootIs(Bytes prefix, std::string_view name) {
    const auto at = [&](size_t i) { return std::to_integer<unsigned>(prefix[i]); };
    size_t start = 0, step = 1;
    if (prefix.size() >= 2 && at(0) == 0xff && at(1) == 0xfe) start = 2, step = 2;         // UTF-16LE: keep the low bytes
    else if (prefix.size() >= 2 && at(0) == 0xfe && at(1) == 0xff) start = 3, step = 2;    // UTF-16BE
    else if (prefix.size() >= 3 && at(0) == 0xef && at(1) == 0xbb && at(2) == 0xbf) start = 3;
    std::string text;
    for (size_t i = start; i < prefix.size() && text.size() < 4096; i += step) text += static_cast<char>(at(i));
    std::string_view s = text;
    const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    for (;;) {
        while (!s.empty() && blank(s.front())) s.remove_prefix(1);
        if (s.starts_with("<?")) {
            const auto stop = s.find("?>");
            if (stop == s.npos) return false;
            s.remove_prefix(stop + 2);
        } else if (s.starts_with("<!--")) {
            const auto stop = s.find("-->");
            if (stop == s.npos) return false;
            s.remove_prefix(stop + 3);
        } else break;
    }
    if (!s.starts_with('<') || !s.substr(1).starts_with(name)) return false;
    s.remove_prefix(1 + name.size());
    return s.empty() || s.front() == '>' || s.front() == '/' || blank(s.front());
}

// ---- parsed models ---------------------------------------------------------------------------------------------
struct Slot {
    std::mutex mutex;
    std::optional<Result<ModelPtr>> model;
};

std::shared_ptr<Slot> slotOf(const Document& doc) {
    static std::mutex guard;
    std::lock_guard lock(guard);
    if (!doc.cache) doc.cache = std::make_shared<Slot>();
    return std::static_pointer_cast<Slot>(doc.cache);
}

Result<ModelPtr> openModel(const Document& doc) {
    const auto format = formatOf(doc.extension);
    if (!format) return fail("Unsupported structured document", E_INVALIDARG);
    if (*format == Format::gpx) return openGpx(doc);
    if (*format == Format::kml) return openKml(doc);
    auto text = load(doc, kJsonLimit);
    if (!text) return std::unexpected(text.error());
    switch (*format) {
    case Format::notebook: return openNotebook(std::move(*text));
    case Format::har: return openHar(std::move(*text));
    default: return openGeoJson(std::move(*text));
    }
}

Result<ModelPtr> modelOf(const Document& doc) {
    const auto slot = slotOf(doc);
    std::lock_guard lock(slot->mutex);
    if (!slot->model) slot->model = openModel(doc);
    return *slot->model;
}

template<class F> auto guarded(F&& draw, const char* failure) -> decltype(draw()) {
    try {
        return draw();
    } catch (const wil::ResultException& e) {
        return fail(failure, e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while drawing", E_OUTOFMEMORY);
    } catch (const std::exception&) {
        return fail(failure, E_FAIL);
    }
}

class StructuredDocHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "StructuredDocHandler"; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::structuredDoc; }
    bool probe(std::string_view ext, Bytes prefix) const override {
        try {
            const auto format = formatOf(ext);
            if (!format || prefix.empty()) return false;
            const bool truncated = prefix.size() >= kProbeWindow;
            switch (*format) {
            case Format::gpx: return xmlRootIs(prefix, "gpx");
            case Format::kml: return xmlRootIs(prefix, "kml");
            case Format::notebook: return notebookProbe(chars(prefix), truncated);
            case Format::har: return harProbe(chars(prefix));
            case Format::geoJson: return geoJsonProbe(chars(prefix), truncated);
            }
        } catch (...) {
        }
        return false;
    }
    bool range_read() const noexcept override { return true; }
    uint64_t max_size() const noexcept override { return kJsonLimit; }

    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        return guarded([&]() -> Result<Bitmap> {
            auto model = modelOf(doc);
            if (!model) return std::unexpected(model.error());
            return (*model)->thumbnail(doc, side);
        }, "Cannot draw the document card");
    }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override {
        auto page = render_preview_page(doc, side, 0);
        if (!page) return std::unexpected(page.error());
        return std::move(page->bitmap);
    }
    Result<PreviewPage> render_preview_page(const Document& doc, UINT side, size_t first) const override {
        return guarded([&]() -> Result<PreviewPage> {
            auto model = modelOf(doc);
            if (!model) return std::unexpected(model.error());
            return (*model)->page(doc, side, first);
        }, "Cannot draw the document card");
    }
    Result<Properties> read_properties(const Document& doc) const override {
        return guarded([&]() -> Result<Properties> {
            auto model = modelOf(doc);
            if (!model) return std::unexpected(model.error());
            return (*model)->properties(doc);
        }, "Cannot read the document properties");
    }
};
}
const IFormatHandler& structuredDoc() { static StructuredDocHandler h; return h; }
}
