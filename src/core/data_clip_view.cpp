#include "data_present.h"
#include "tools.h"
#include <format>

#if ENABLE_EXTRA_CODECS
namespace eve::data {
namespace {
std::wstring decimal(double value) {
    auto text = std::format(L"{:.2f}", value);
    while (text.ends_with(L'0')) text.pop_back();
    if (text.ends_with(L'.')) text.pop_back();
    return text;
}
std::wstring_view unitName(int64_t unit) noexcept {
    switch (unit) {
    case 0: return L"px";
    case 1: return L"cm";
    case 2: return L"mm";
    case 3: return L"in";
    case 5: return L"pt";
    default: return {};
    }
}
// "2894 × 4093 px"; the canvas in its own unit when the pixels cannot be derived.
std::wstring canvasText(const clip::Info& info) {
    if (info.pixelWidth && info.pixelHeight) return std::format(L"{} × {} px", info.pixelWidth, info.pixelHeight);
    if (!info.canvas) return {};
    const auto unit = unitName(info.unit);
    return std::format(L"{} × {}{}{}", decimal(info.width), decimal(info.height), unit.empty() ? L"" : L" ", unit);
}
// "210 × 297 mm" for a canvas defined in a physical unit.
std::wstring printText(const clip::Info& info) {
    const auto unit = unitName(info.unit);
    if (!info.canvas || unit.empty() || info.unit == 0) return {};
    return std::format(L"{} × {} {}", decimal(info.width), decimal(info.height), unit);
}
std::wstring dpiText(const clip::Info& info) {
    return info.resolution > 0 ? std::format(L"{} dpi", decimal(info.resolution)) : std::wstring{};
}
std::wstring layerCount(const clip::Info& info, const Language& language) {
    return (info.layersExact ? L"" : L"~") + view::grouped(info.layers, language);
}
std::wstring_view statusText(const clip::Info& info, const Language& language) {
    if (info.truncated) return language.text(L"Truncated file");
    if (info.damaged || !info.databaseSize) return language.text(L"Damaged file");
    return {};
}
}

CardSpec clipCard(const clip::Info& info, const Language& language) {
    CardSpec card;
    card.title = std::wstring(language.text(L"Clip Studio Paint document"));
    const auto add = [&](std::wstring_view label, std::wstring value) {
        if (!value.empty()) card.rows.push_back({std::wstring(language.text(label)), std::move(value)});
    };
    add(L"Status", std::wstring(statusText(info, language)));
    add(L"Canvas", canvasText(info));
    add(L"Print size", printText(info));
    add(L"Resolution", dpiText(info));
    if (info.layersKnown) add(L"Layers", layerCount(info, language));
    if (info.channelBits) add(L"Bits per channel", std::to_wstring(info.channelBits));
    if (!info.preview.empty())
        if (auto image = decodeImage(info.preview)) card.image = std::move(*image);
    return card;
}

Properties clipProperties(const clip::Info& info, const Language& language) {
    Properties p;
    p.bytes = info.fileSize;
    p.width = info.pixelWidth;
    p.height = info.pixelHeight;
    std::vector<std::wstring> facts;
    if (auto canvas = canvasText(info); !canvas.empty()) facts.push_back(std::move(canvas));
    if (auto dpi = dpiText(info); !dpi.empty()) facts.push_back(std::move(dpi));
    if (info.layersKnown)
        facts.push_back(std::format(L"{}{}", info.layersExact ? L"" : L"~",
                                    view::counted(info.layers, L"layer", L"layers", language)));
    p.comment = std::wstring(language.text(L"Clip Studio Paint document"));
    for (size_t i = 0; i < facts.size(); ++i) p.comment += (i ? L" · " : L" — ") + facts[i];

    const auto add = [&](std::wstring_view label, std::wstring value) {
        if (!value.empty()) p.details.emplace_back(std::wstring(language.text(label)), std::move(value));
    };
    add(L"Status", std::wstring(statusText(info, language)));
    add(L"Resolution", dpiText(info));
    add(L"Print size", printText(info));
    if (info.layersKnown) add(L"Layers", layerCount(info, language));
    if (info.channelBits) add(L"Bits per channel", std::to_wstring(info.channelBits));
    add(L"Format version", info.version);
    if (info.previewWidth && info.previewHeight)
        add(L"Preview image", std::format(L"{} × {} px", info.previewWidth, info.previewHeight));
    return p;
}
}
#endif
