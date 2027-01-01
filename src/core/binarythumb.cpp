#include "cont_bgcode.h"
#include "cont_blend.h"
#include "groups.h"
#include <charconv>

// Owner: containers agent. Blender scenes and Prusa/Bambu binary G-code: the embedded thumbnail plus the file's facts.
namespace eve {
namespace {
using namespace cont;

struct State {
    bool bgcode = false;
    Info info;          // Blender: everything including the picture; bgcode: the properties view
    BgcodeFile file;    // bgcode: the picture and its row depend on the requested size
};

std::wstring text(const Document& doc, std::wstring_view english) { return std::wstring(doc.language.text(english)); }

std::optional<double> parseDouble(std::string_view value) {
    value = value.substr(0, value.find_first_of(",;"));
    double parsed{};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (error != std::errc() || end == value.data() || !std::isfinite(parsed)) return std::nullopt;
    return parsed;
}

Info describeBlend(const Document& doc, const BlendFile& file) {
    Info info;
    info.title = file.version ? L"Blender " + blendVersion(file.version) : L"Blender";
    info.add(L"Scene", file.scene);
    if (file.frames) info.add(L"Frames", std::format(L"{} - {}", file.firstFrame, file.lastFrame));
    if (file.width) info.add(L"Thumbnail", dimensions(file.width, file.height));
    info.add(L"Compression", file.packing == BlendFile::Packing::none ? text(doc, L"None")
                             : file.packing == BlendFile::Packing::gzip ? L"gzip" : L"Zstandard");
    if (file.known) {
        info.add(L"Pointer size", text(doc, file.pointerBytes == 8 ? L"64-bit" : L"32-bit"));
        info.add(L"Byte order", text(doc, file.little ? L"Little-endian" : L"Big-endian"));
    }
    if (!file.known) info.add(L"Note", text(doc, L"Newer Blender file format; the thumbnail cannot be read"));
    else if (!file.width) info.add(L"Note", text(doc, L"Saved without a thumbnail"));
    if (file.version) info.addMore(L"Version", blendVersion(file.version));
    info.width = file.width;
    info.height = file.height;
    info.channels = file.width ? 4 : 0;
    if (file.width) info.image = rgbaBitmap(file.rgba, file.width, file.height);
    return info;
}

std::wstring withUnit(std::string_view value, std::wstring_view unit) {
    auto shown = clean(value, 80);
    return shown.empty() ? shown : shown + L' ' + std::wstring(unit);
}

// Layer count: stated by the slicer, or estimated from the height of the print (variable layer heights make it approximate).
std::wstring layerCount(const BgcodeFile& file) {
    if (const auto exact = parseDouble(file.find("total_layer_number")); exact && *exact >= 1)
        return std::to_wstring(static_cast<long long>(*exact));
    const auto top = parseDouble(file.find("max_layer_z")), height = parseDouble(file.find("layer_height"));
    const auto first = parseDouble(file.find("first_layer_height")).value_or(height.value_or(0));
    if (!top || !height || *height <= 0 || *top < first) return {};
    const double layers = std::round((*top - first) / *height) + 1;
    return layers >= 1 && layers < 1e6 ? L"~" + std::to_wstring(static_cast<long long>(layers)) : std::wstring();
}

Info describeBgcode(const Document& doc, const BgcodeFile& file, const BgcodeThumbnail* shown, bool unreadable) {
    Info info;
    info.title = L"Binary G-code";
    info.add(L"Printing time", clean(file.find("estimated printing time (normal mode)"), 80));
    auto filament = withUnit(file.find("filament used [mm]"), L"mm");
    const auto grams = withUnit(file.find("filament used [g]").empty() ? file.find("total filament used [g]")
                                                                       : file.find("filament used [g]"), L"g");
    if (!filament.empty() && !grams.empty()) filament += L" | ";
    info.add(L"Filament used", filament + grams);
    info.add(L"Layer height", withUnit(file.find("layer_height"), L"mm"));
    info.add(L"Printer", clean(file.find("printer_model"), 80));
    info.add(L"Slicer", clean(file.find("Producer"), 80));
    info.add(L"Nozzle", withUnit(file.find("nozzle_diameter"), L"mm"));
    info.add(L"Filament", clean(file.find("filament_type"), 80));
    info.add(L"Print layers", layerCount(file));
    if (shown) {
        constexpr std::array<std::wstring_view, 3> names{L"PNG", L"JPG", L"QOI"};
        info.add(L"Thumbnail", std::format(L"{} x {} ({})", shown->width, shown->height,
                                           names[static_cast<size_t>(shown->format)]));
    }
    if (!file.supported) info.add(L"Note", text(doc, L"Unsupported binary G-code version"));
    else if (!shown) info.add(L"Note", text(doc, L"Saved without a thumbnail"));
    else if (unreadable) info.add(L"Note", text(doc, L"The thumbnail cannot be read"));
    info.addMore(L"Version", std::to_wstring(file.version));
    if (file.supported) info.addMore(L"Checksum", file.checksum == 1 ? L"CRC32" : text(doc, L"None"));
    if (shown) {
        info.width = shown->width;
        info.height = shown->height;
        info.channels = shown->format == BgcodeThumbnail::Format::jpg ? 3 : 4;
    }
    return info;
}

Result<State> load(const Document& doc) {
    State state;
    if (doc.extension == ".bgcode") {
        auto file = readBgcode(doc);
        if (!file) return std::unexpected(file.error());
        state.bgcode = true;
        state.file = std::move(*file);
        state.info = describeBgcode(doc, state.file, pickThumbnail(state.file, UINT_MAX), false);
        return state;
    }
    auto file = readBlend(doc);
    if (!file) return std::unexpected(file.error());
    state.info = describeBlend(doc, *file);
    return state;
}

class BinaryThumbHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "BinaryThumbHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::binaryThumb; }
    bool probe(std::string_view ext, Bytes prefix) const override {
        if (ext == ".blend") return blendProbe(prefix);
        return ext == ".bgcode" && startsWith(prefix, "GCDE");
    }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override { return draw(doc, side, false); }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override { return draw(doc, side, true); }
    Result<Properties> read_properties(const Document& doc) const override {
        auto state = cached<State>(doc, [&] { return load(doc); });
        if (!state) return std::unexpected(state.error());
        return properties(doc, (*state)->info);
    }

    static Result<Bitmap> draw(const Document& doc, UINT side, bool preview) {
        auto state = cached<State>(doc, [&] { return load(doc); });
        if (!state) return std::unexpected(state.error());
        const State& known = **state;
        if (!known.bgcode) return render(doc, side, preview, known.info, known.info.image);
        const auto* chosen = pickThumbnail(known.file, side);
        wil::com_ptr<IWICBitmapSource> image;
        bool unreadable = false;
        if (chosen) {
            auto loaded = loadBgcodeThumbnail(doc, known.file, *chosen);
            if (loaded) image = std::move(*loaded);
            else unreadable = true;
        }
        return render(doc, side, preview, describeBgcode(doc, known.file, chosen, unreadable), image);
    }
};
}
const IFormatHandler& binaryThumb() { static BinaryThumbHandler h; return h; }
}
