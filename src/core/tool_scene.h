#pragma once
#if ENABLE_EXTRA_3D
#include "tool_wire.h"
#include <array>

// What the DXF, STEP and IGES readers hand to the handler: wireframe geometry plus metadata, independent of the
// UI language (labels are English keys that the handler translates).
namespace eve::tool {
struct Fact {
    // `numeric`: the value holds decimal points that the UI may turn into the language's separator.
    enum Flag : unsigned { plain = 0, summary = 1, localize = 2, numeric = 4 };
    std::wstring_view label;    // English UI key
    std::wstring value;         // file data, or with `localize` an English message to translate
    unsigned flags = plain;
};

// A number with about four significant digits and no trailing zeros ("841", "0.0254", "12345.7").
[[nodiscard]] inline std::wstring compact(double value) {
    if (!std::isfinite(value)) return L"?";
    const double magnitude = std::abs(value);
    const int digits = magnitude >= 10000 ? 0 : magnitude >= 1000 ? 1 : magnitude >= 100 ? 2 : magnitude >= 1 ? 3 : 4;
    auto text = std::format(L"{:.{}f}", value, digits);
    if (text.contains(L'.')) {
        while (text.back() == L'0') text.pop_back();
        if (text.back() == L'.') text.pop_back();
    }
    return text == L"-0" ? L"0" : text;
}

// Exporters fill unknown header fields with "none", "-", "unknown"...: such a value becomes empty.
[[nodiscard]] inline std::wstring meaningful(std::wstring value) {
    std::string key;
    for (const wchar_t c : value) {
        if (c >= 128) return value;
        if (std::isalnum(static_cast<unsigned char>(c))) key += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    constexpr std::array<std::string_view, 9> known{"none", "na", "null", "unknown", "unspecified", "undefined", "nobody", "notspecified", "noauthor"};
    if (key.empty() || std::ranges::find(known, key) != known.end()) value.clear();
    return value;
}

struct Limits {
    uint64_t bytes = 48 * MiB;
    std::chrono::milliseconds time{450};
};

struct Scene {
    Wire wire;
    View view = View::plan;
    bool partial = false;       // only part of the file was read
    std::wstring title;         // headline of the preview card (drawing or product name)
    std::vector<Fact> facts;    // most important first
};

[[nodiscard]] bool probeDxf(Bytes prefix);
[[nodiscard]] bool probeStep(Bytes prefix);
[[nodiscard]] bool probeIges(Bytes prefix);
// Readers never fail: they return whatever metadata was found and an empty wire when nothing could be drawn.
[[nodiscard]] Scene readDxf(Reader& reader, const Limits& limits);
[[nodiscard]] Scene readStep(Reader& reader, const Limits& limits);
[[nodiscard]] Scene readIges(Reader& reader, const Limits& limits);
}
#endif
