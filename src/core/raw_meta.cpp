#include "raw_meta.h"
#include "archive_tree.h"
#include "tools.h"
#include <cmath>

namespace eve::raw {
namespace {
// EXIF text is nominally ASCII but often holds UTF-8 or Latin-1; controls and bidi overrides are neutralised.
std::wstring text(std::string_view s) { return archive::decodeName(s, 1252); }

std::wstring number(double value, int decimals = 1) {
    const double scale = std::pow(10.0, decimals);
    return std::format(L"{:g}", std::round(value * scale) / scale);
}

std::wstring exposure(double seconds) {
    if (seconds <= 0) return {};
    if (seconds < 0.5) return std::format(L"1/{} s", std::max<long>(1, std::lround(1.0 / seconds)));
    return number(seconds) + L" s";
}

std::wstring_view orientationLabel(int orientation) {
    switch (orientation) {
    case 1: return L"Horizontal (normal)";
    case 2: return L"Mirror horizontal";
    case 3: return L"Rotate 180";
    case 4: return L"Mirror vertical";
    case 5: return L"Mirror horizontal and rotate 270 CW";
    case 6: return L"Rotate 90 CW";
    case 7: return L"Mirror horizontal and rotate 90 CW";
    case 8: return L"Rotate 270 CW";
    default: return {};
    }
}
}

Bitmap orient(Bitmap bitmap, int orientation) {
    if (orientation < 2 || orientation > 8 || !bitmap.bits) return bitmap;
    const UINT w = bitmap.width, h = bitmap.height;
    const bool swap = orientation >= 5;
    Bitmap out = dib(swap ? h : w, swap ? w : h);
    const auto* in = reinterpret_cast<const uint32_t*>(bitmap.bits);
    auto* dst = reinterpret_cast<uint32_t*>(out.bits);
    const UINT ow = out.width, oh = out.height;
    for (UINT y = 0; y < oh; ++y) {
        for (UINT x = 0; x < ow; ++x) {
            UINT sx = 0, sy = 0;   // the source pixel that lands on (x, y)
            switch (orientation) {
            case 2: sx = w - 1 - x; sy = y; break;
            case 3: sx = w - 1 - x; sy = h - 1 - y; break;
            case 4: sx = x; sy = h - 1 - y; break;
            case 5: sx = y; sy = x; break;
            case 6: sx = y; sy = h - 1 - x; break;
            case 7: sx = w - 1 - y; sy = h - 1 - x; break;
            default: sx = w - 1 - y; sy = x; break;
            }
            dst[size_t(y) * ow + x] = in[size_t(sy) * w + sx];
        }
    }
    return out;
}

std::pair<UINT, UINT> orientedSize(UINT width, UINT height, int orientation) {
    return orientation >= 5 && orientation <= 8 ? std::pair{height, width} : std::pair{width, height};
}

std::wstring camera(const Meta& meta) {
    const auto make = text(meta.make), model = text(meta.model);
    if (make.empty()) return model;
    if (model.empty()) return make;
    // "NIKON CORPORATION" + "NIKON D850": a model that already starts with the brand is enough on its own.
    const auto brand = make.substr(0, make.find_first_of(L" ,"));
    const bool repeated = model.size() >= brand.size() &&
                          std::ranges::equal(model.substr(0, brand.size()), brand, [](wchar_t a, wchar_t b) { return towlower(a) == towlower(b); }) &&
                          (model.size() == brand.size() || !iswalnum(model[brand.size()]));
    return repeated ? model : make + L" " + model;
}

std::vector<std::pair<std::wstring, std::wstring>> describe(const Meta& meta, UINT width, UINT height, int orientation,
                                                            const Language& language) {
    std::vector<std::pair<std::wstring, std::wstring>> out;
    const auto add = [&](std::wstring_view label, std::wstring value) {
        if (!value.empty()) out.emplace_back(std::wstring(language.text(label)), std::move(value));
    };
    add(L"Make", text(meta.make));
    add(L"Model", text(meta.model));
    add(L"Lens", text(meta.lens));
    if (meta.iso) add(L"ISO", std::to_wstring(meta.iso));
    add(L"Exposure time", exposure(meta.exposure));
    if (meta.aperture > 0) add(L"F-number", L"f/" + number(meta.aperture));
    if (meta.focal > 0) add(L"Focal length", number(meta.focal) + L" mm");
    add(L"Date taken", text(meta.date));
    if (width && height) add(L"Image size", std::format(L"{} x {}", width, height));
    add(L"Software", text(meta.software));
    if (const auto label = orientationLabel(orientation); !label.empty()) add(L"Orientation", std::wstring(language.text(label)));
    return out;
}
}
