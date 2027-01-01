#include "archive_tree.h"
#include "card.h"
#include "groups.h"
#include "tool_gcode.h"
#include "tool_scene.h"
#include "tools.h"
#include <mutex>

// Owner: CAD/toolpath agent. G-code toolpaths, DXF drawings, STEP and IGES: line/point based previews.
#if ENABLE_EXTRA_3D
namespace eve {
namespace {
enum class Kind { gcode, dxf, step, iges };
using Facts = std::vector<tool::Fact>;

constexpr uint64_t headBudget = 6 * MiB;
constexpr tool::Limits dxfLimits{48 * MiB, 450ms}, stepLimits{72 * MiB, 600ms}, igesLimits{48 * MiB, 500ms};

// Parsed once per document and shared by the thumbnail, the preview and the properties.
struct State {
    std::mutex lock;
    std::optional<tool::GcodeHead> head;
    std::optional<tool::GcodePath> path;
    std::optional<tool::Scene> scene;
};
std::shared_ptr<State> stateOf(const Document& doc) {
    static std::mutex gate;
    std::scoped_lock hold(gate);
    if (!doc.cache) doc.cache = std::make_shared<State>();
    return std::static_pointer_cast<State>(doc.cache);
}

Kind kindOf(std::string_view extension) noexcept {
    if (extension == ".dxf") return Kind::dxf;
    if (extension == ".step" || extension == ".stp") return Kind::step;
    if (extension == ".iges" || extension == ".igs") return Kind::iges;
    return Kind::gcode;
}
std::wstring_view kindName(Kind kind) noexcept {
    switch (kind) {
    case Kind::dxf: return L"DXF drawing";
    case Kind::step: return L"STEP model";
    case Kind::iges: return L"IGES model";
    default: return L"G-code file";
    }
}

const tool::GcodeHead& headOf(const Document& doc, State& state) {
    if (!state.head) {
        tool::Reader reader(*doc.stream, headBudget);
        state.head = tool::scanGcodeHead(reader);
    }
    return *state.head;
}
const tool::GcodePath& pathOf(const Document& doc, State& state) {
    if (!state.path) {
        const tool::PathLimits limits;
        tool::Reader reader(*doc.stream, limits.bytes + MiB);
        state.path = tool::scanGcodePath(reader, headOf(doc, state), limits);
    }
    return *state.path;
}
const tool::Scene& sceneOf(const Document& doc, State& state, Kind kind) {
    if (!state.scene) {
        const auto& limits = kind == Kind::dxf ? dxfLimits : kind == Kind::step ? stepLimits : igesLimits;
        tool::Reader reader(*doc.stream, limits.bytes);
        state.scene = kind == Kind::dxf    ? tool::readDxf(reader, limits)
                      : kind == Kind::step ? tool::readStep(reader, limits)
                                           : tool::readIges(reader, limits);
    }
    return *state.scene;
}

// ---- Presentation ----
std::wstring decimal(double value, int digits, const Language& language) {
    auto text = std::format(L"{:.{}f}", value, digits);
    if (text.contains(L'.')) {
        while (text.back() == L'0') text.pop_back();
        if (text.back() == L'.') text.pop_back();
    }
    if (language.french()) std::ranges::replace(text, L'.', L',');
    return text;
}
std::wstring fileText(const std::string& raw) { return raw.empty() ? std::wstring{} : archive::decodeName(raw, 1252); }

std::wstring imageList(const tool::GcodeHead& head) {
    std::wstring out;
    size_t shown = 0;
    for (const auto& image : head.images) {
        if (shown == 4) {
            out += L", ...";
            break;
        }
        if (shown++) out += L", ";
        out += std::format(L"{}\u00d7{}", image.width, image.height);
    }
    return out;
}

Facts gcodeFacts(const Document& doc, const tool::GcodeHead& head, const tool::GcodePath* path, bool empty) {
    using tool::Fact;
    const auto& language = doc.language;
    const auto& m = head.meta;
    Facts facts;
    auto add = [&](std::wstring_view label, std::wstring value, unsigned flags = Fact::plain) {
        if (!value.empty()) facts.push_back({label, std::move(value), flags});
    };
    auto millimetres = [&](double value) { return decimal(value, 2, language) + L" mm"; };
    if (empty) add(L"Note", L"The file is empty", Fact::localize);
    add(L"Slicer", fileText(m.slicer), Fact::summary);
    add(L"Printer model", fileText(m.printer));
    if (m.seconds) add(L"Estimated print time", widen(tool::formatDuration(*m.seconds)), Fact::summary);
    std::wstring filament;
    auto part = [&](std::wstring piece) {
        if (!filament.empty()) filament += L", ";
        filament += piece;
    };
    if (m.filamentMm) {
        part(*m.filamentMm >= 1000 ? decimal(*m.filamentMm / 1000, 2, language) + L" m"
                                   : decimal(*m.filamentMm, 0, language) + L" mm");
    }
    if (m.filamentGrams) part(decimal(*m.filamentGrams, 1, language) + L" g");
    if (m.filamentCm3) part(decimal(*m.filamentCm3, 1, language) + L" cm\u00b3");
    add(L"Filament used", filament);
    add(L"Filament type", fileText(m.material));
    if (m.layerHeight) add(L"Layer height", millimetres(*m.layerHeight), Fact::summary);
    std::optional<uint64_t> layers = m.layers;
    if (!layers && path && path->layers) layers = path->layers;
    if (layers) add(L"Layer count", std::to_wstring(*layers), Fact::summary);
    if (m.nozzle) add(L"Nozzle diameter", millimetres(*m.nozzle));
    if (m.nozzleTemp) add(L"Nozzle temperature", decimal(*m.nozzleTemp, 0, language) + L" \u00b0C");
    if (m.bedTemp) add(L"Bed temperature", decimal(*m.bedTemp, 0, language) + L" \u00b0C");
    std::optional<tool::Vec> lo = m.lo, hi = m.hi;
    if (!lo && path && !path->wire.empty()) lo = path->wire.lo, hi = path->wire.hi;
    if (lo && hi) {
        // A print stands on the bed: its height is the top layer, not the distance from the first layer.
        const double height = lo->z >= 0 && lo->z <= 1 ? hi->z : hi->z - lo->z;
        add(L"Toolpath size", std::format(L"{} \u00d7 {} \u00d7 {} mm", decimal(hi->x - lo->x, 1, language),
                                         decimal(hi->y - lo->y, 1, language), decimal(height, 1, language)));
    }
    add(L"G-code flavor", fileText(m.flavor));
    add(L"Embedded thumbnails", imageList(head));
    if (path && path->partial && !path->wire.empty()) add(L"Note", L"Only a sample of the toolpath was read", Fact::localize);
    else if (path && path->wire.empty() && !empty) add(L"Note", L"No toolpath found in the scanned part of the file", Fact::localize);
    return facts;
}

Facts sceneFacts(const tool::Scene& scene, bool empty) {
    using tool::Fact;
    Facts facts;
    if (empty) facts.push_back({L"Note", L"The file is empty", Fact::localize});
    facts.insert(facts.end(), scene.facts.begin(), scene.facts.end());
    if (scene.partial) facts.push_back({L"Note", L"Only part of the file was read", Fact::localize});
    if (scene.wire.empty() && !empty) facts.push_back({L"Note", L"Nothing drawable was found in the file", Fact::localize});
    return facts;
}

std::wstring valueOf(const Document& doc, const tool::Fact& fact) {
    if (fact.flags & tool::Fact::localize) return std::wstring(doc.language.text(fact.value));
    auto value = fact.value;
    if ((fact.flags & tool::Fact::numeric) && doc.language.french()) std::ranges::replace(value, L'.', L',');
    return value;
}
std::vector<CardRow> rowsOf(const Document& doc, const Facts& facts) {
    std::vector<CardRow> rows;
    rows.reserve(facts.size());
    for (const auto& fact : facts) rows.push_back({std::wstring(doc.language.text(fact.label)), valueOf(doc, fact)});
    return rows;
}
Properties describe(const Document& doc, const Facts& facts, Kind kind) {
    Properties p;
    std::wstring comment;
    for (const auto& fact : facts) {
        auto label = std::wstring(doc.language.text(fact.label));
        auto value = valueOf(doc, fact);
        if (fact.flags & tool::Fact::summary) {
            if (!comment.empty()) comment += L" | ";
            comment += label + L": " + value;
        }
        p.details.emplace_back(std::move(label), std::move(value));
    }
    p.comment = comment.empty() ? std::wstring(doc.language.text(kindName(kind))) : std::move(comment);
    p.bytes = doc.stream ? doc.stream->size() : doc.data.size();
    return p;
}

struct Area {
    UINT width, height;
};
// The picture area that drawCard() leaves between the header and the rows.
Area pictureArea(UINT side, size_t rows) {
    const auto edge = static_cast<float>(side);
    const float font = std::clamp(edge / 38, 10.f, 19.f), step = font * 1.42f, margin = font * .7f;
    const float top = step * 1.6f + margin, available = edge - top - margin;
    const auto fit = static_cast<size_t>(std::max(0.f, std::floor(available * .36f / step)));
    const float rowsTop = edge - margin - static_cast<float>(std::min(rows, fit)) * step;
    const float areaH = rowsTop - margin - top, areaW = edge - margin * 2;
    return {static_cast<UINT>(std::max(1.f, std::floor(areaW))), static_cast<UINT>(std::max(1.f, std::floor(areaH)))};
}

// A wireframe thumbnail with the file-type badge, or a preview card whose picture is the wireframe.
Result<Bitmap> paint(const Document& doc, const tool::Wire& wire, const tool::Style& style, CardSpec card, UINT side,
                     bool preview) {
    if (wire.empty()) return drawCard(doc, side, preview, card);
    if (!preview) {
        auto bitmap = tool::renderWire(wire, side, style);
        stampBadge(bitmap, doc);
        return bitmap;
    }
    const auto area = pictureArea(side, card.rows.size());
    tool::Raster raster(area.width, area.height);
    tool::drawWire(raster, wire, style);
    card.image = raster.source();
    return drawCard(doc, side, true, card);
}

Result<Bitmap> drawGcode(const Document& doc, State& state, UINT side, bool preview) {
    const auto& head = headOf(doc, state);
    const bool empty = doc.stream->size() == 0;
    wil::com_ptr<IWICBitmapSource> picture;
    if (const auto* embedded = tool::pickImage(head, preview ? 0 : side)) {
        if (auto decoded = tool::decodeGcodeImage(*embedded)) picture = std::move(*decoded);
    }
    const tool::GcodePath* path = picture || empty ? nullptr : &pathOf(doc, state);
    const auto facts = gcodeFacts(doc, head, path, empty);
    CardSpec card;
    card.title = head.meta.slicer.empty() ? std::wstring(doc.language.text(kindName(Kind::gcode))) : fileText(head.meta.slicer);
    if (preview) card.rows = rowsOf(doc, facts);
    if (picture) {
        card.image = std::move(picture);
        return drawCard(doc, side, preview, card);
    }
    tool::Style style;
    style.light = lightTheme();
    style.plate = true;
    style.worldWidth = .45;
    style.maxWidth = 2.5;
    static const tool::Wire none;
    return paint(doc, path ? path->wire : none, style, std::move(card), side, preview);
}

Result<Bitmap> drawScene(const Document& doc, State& state, Kind kind, UINT side, bool preview) {
    const auto& scene = sceneOf(doc, state, kind);
    CardSpec card;
    card.title = scene.title.empty() ? std::wstring(doc.language.text(kindName(kind))) : scene.title;
    if (preview) card.rows = rowsOf(doc, sceneFacts(scene, doc.stream->size() == 0));
    tool::Style style;
    style.view = scene.view;
    style.light = lightTheme();
    return paint(doc, scene.wire, style, std::move(card), side, preview);
}

class CadToolpathHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "CadToolpathHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::cadToolpath; }
    bool probe(std::string_view extension, Bytes prefix) const override {
        switch (kindOf(extension)) {
        case Kind::dxf: return tool::probeDxf(prefix);
        case Kind::step: return tool::probeStep(prefix);
        case Kind::iges: return tool::probeIges(prefix);
        default: return tool::probeGcode(prefix);
        }
    }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override { return render(doc, side, false); }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override { return render(doc, side, true); }
    Result<Properties> read_properties(const Document& doc) const override try {
        if (!doc.stream) return fail("No data stream", E_INVALIDARG);
        const auto state = stateOf(doc);
        std::scoped_lock hold(state->lock);
        const auto kind = kindOf(doc.extension);
        const bool empty = doc.stream->size() == 0;
        if (kind != Kind::gcode) return describe(doc, sceneFacts(sceneOf(doc, *state, kind), empty), kind);
        const auto& head = headOf(doc, *state);
        auto p = describe(doc, gcodeFacts(doc, head, state->path ? &*state->path : nullptr, empty), kind);
        if (const auto* largest = tool::pickImage(head, 0)) p.width = largest->width, p.height = largest->height;
        return p;
    } catch (const wil::ResultException& e) {
        return fail("Cannot read the file properties", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while decoding", E_OUTOFMEMORY);
    } catch (const std::exception&) {
        return fail("Cannot read the file properties", E_FAIL);
    }

    static Result<Bitmap> render(const Document& doc, UINT side, bool preview) try {
        if (!doc.stream) return fail("No data stream", E_INVALIDARG);
        const auto state = stateOf(doc);
        std::scoped_lock hold(state->lock);
        const auto kind = kindOf(doc.extension);
        return kind == Kind::gcode ? drawGcode(doc, *state, side, preview) : drawScene(doc, *state, kind, side, preview);
    } catch (const wil::ResultException& e) {
        return fail("Cannot draw the document card", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while drawing", E_OUTOFMEMORY);
    } catch (const std::exception&) {
        return fail("Cannot draw the document card", E_FAIL);
    }
};
}
const IFormatHandler& cadToolpath() { static CadToolpathHandler h; return h; }
}
#endif
