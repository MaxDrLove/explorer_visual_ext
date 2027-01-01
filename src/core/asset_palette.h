#pragma once
#include "core.h"

// Colour swatch palettes (GIMP .gpl, Photoshop .aco, Adobe .ase): parsing, colour conversion, and the swatch layouts
// used by the thumbnail and the scrollable preview.
namespace eve::asset {
inline constexpr size_t maxSwatches = 100000, maxPaletteGroups = 20000, maxGroupDepth = 32;

enum class Format : uint8_t { gpl, aco, ase };
// Colour models found in the files. `book` is a named colour system (Pantone, Toyo, ...) whose values are not stored.
enum class Model : uint8_t { rgb, hsb, cmyk, lab, gray, book };

struct Swatch {
    uint32_t rgb{};                 // 0xRRGGBB (sRGB); meaningless when !resolved
    Model model{Model::rgb};
    bool resolved{true};
    uint32_t group{};               // 1-based index into Palette::groups, 0 = not in a group
    std::wstring name;
};
struct Palette {
    Format format{Format::gpl};
    std::wstring name;
    size_t columns{};               // "Columns:" of a GIMP palette (0 = not given)
    std::vector<Swatch> swatches;
    std::vector<std::wstring> groups;
    unsigned models{};              // bit mask of Model values in use
    bool truncated{};               // more than maxSwatches colours: the rest is ignored
};

[[nodiscard]] bool looksLikePalette(std::string_view ext, Bytes data) noexcept;
[[nodiscard]] Result<Palette> parsePalette(std::string_view ext, Bytes data);

// Naive conversions to sRGB (0xRRGGBB). Inks, saturation and brightness are 0..1, hue is in degrees, Lab is D50
// with L in 0..100.
[[nodiscard]] uint32_t rgbFromCmyk(double c, double m, double y, double k) noexcept;
[[nodiscard]] uint32_t rgbFromHsb(double hue, double saturation, double brightness) noexcept;
[[nodiscard]] uint32_t rgbFromLab(double l, double a, double b) noexcept;

// Thumbnail grid: the first `shown` swatches in `columns` x `rows` cells of cellWidth x cellHeight pixels starting at
// (left, top). Cells fill the whole square when that keeps them close to square, otherwise they are square and centred.
struct ThumbLayout {
    size_t columns{}, rows{}, shown{};
    float cellWidth{}, cellHeight{}, left{}, top{};
};
[[nodiscard]] ThumbLayout thumbnailLayout(size_t count, size_t columnsHint, UINT side) noexcept;
// Swatches per row of the preview: balanced, never more than `limit`; a GIMP "Columns:" hint wins when it fits.
[[nodiscard]] size_t previewColumns(size_t count, size_t columnsHint, size_t limit) noexcept;

[[nodiscard]] Result<Bitmap> paletteThumbnail(const Palette& palette, const Document& doc, UINT side);
// `first` is the first row of the preview list (a row holds swatches of one group; an ASE group adds a title row).
[[nodiscard]] Result<PreviewPage> palettePage(const Palette& palette, const Document& doc, UINT side, size_t first);
[[nodiscard]] std::wstring paletteSummary(const Palette& palette, Language language);
[[nodiscard]] Properties paletteProperties(const Palette& palette, Language language);
}
