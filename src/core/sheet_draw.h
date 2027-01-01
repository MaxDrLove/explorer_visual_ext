#pragma once
#include "graphics.h"
#include "sheet_format.h"
#include "sheet_model.h"
#include <map>
#include <tuple>
#include <unordered_map>

// Drawing helpers shared by the page and the card: the palette, DirectWrite text and what a cell shows.
namespace eve::sheet {
struct Palette {
    bool light{};
    uint32_t page{}, panel{}, rule{}, grid{}, text{}, muted{}, faint{}, green{}, tint{}, danger{};
};
[[nodiscard]] Palette paletteOf(bool light) noexcept;

[[nodiscard]] double luminance(uint32_t rgb) noexcept;
// `ink` when it contrasts enough with `background`, otherwise black or white, whichever reads better.
[[nodiscard]] uint32_t readable(uint32_t ink, uint32_t background) noexcept;
// `from` moved `amount` (0..1) of the way towards `to`.
[[nodiscard]] uint32_t mix(uint32_t from, uint32_t to, double amount) noexcept;

enum class Align : uint8_t { left, center, right };
enum class Place : uint8_t { top, middle, bottom };
struct Face {
    std::wstring family;   // empty = the interface font
    float px = 12;
    DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL;
    bool italic{}, wrap{};
};

// Text on a canvas. Every position is in pixels of the canvas (it is drawn at 96 dpi).
class Pen {
public:
    explicit Pen(Canvas& canvas);
    Canvas& canvas;
    void rect(float left, float top, float right, float bottom, uint32_t rgb, float alpha = 1.f) const;
    void rounded(float left, float top, float right, float bottom, float radius, uint32_t rgb, float alpha = 1.f) const;
    void clip(float left, float top, float right, float bottom) const;
    void unclip() const;
    // A layout of `text` in a box, not yet drawn. The family falls back to the interface font when not installed.
    [[nodiscard]] wil::com_ptr<IDWriteTextLayout> layout(std::wstring_view text, const Face& face, float width,
                                                         float height, Align align = Align::left,
                                                         Place place = Place::top);
    void draw(IDWriteTextLayout& layout, float x, float y, uint32_t rgb) const;
    // One line of text in a box, trimmed with an ellipsis when too long; returns the width it used.
    float label(std::wstring_view text, D2D1_RECT_F box, const Face& face, uint32_t rgb, Align align = Align::left);
    [[nodiscard]] float measure(std::wstring_view text, const Face& face);
private:
    const std::wstring& resolve(const std::wstring& family);
    IDWriteTextFormat& format(const Face& face);
    wil::com_ptr<IDWriteFactory> factory_;
    wil::com_ptr<IDWriteFontCollection> fonts_;
    std::unordered_map<std::wstring, bool> installed_;
    std::map<std::tuple<std::wstring, int, int, int>, wil::com_ptr<IDWriteTextFormat>> formats_;
};

// What a cell shows: the text of its value under its number format.
struct Shown {
    std::wstring text;
    std::optional<uint32_t> color;   // from a [Red]-style tag
    Align align = Align::left;       // the alignment of "General" for this kind of value
    bool number{};
};
[[nodiscard]] Shown shownOf(const Workbook& book, const Sheet& sheet, const Cell& cell, const Language& language);
// The General format of a number squeezed into `chars` characters; used when the number does not fit its column.
[[nodiscard]] std::wstring squeezed(const Workbook& book, const Cell& cell, size_t chars, const Language& language);
[[nodiscard]] bool isGeneral(const Workbook& book, const Cell& cell);
// Controls become spaces (line breaks stay when `wrap`), bidirectional overrides disappear.
[[nodiscard]] std::wstring cleaned(std::wstring text, bool wrap);
// 1234567 -> "1,234,567" (non-breaking spaces in French).
[[nodiscard]] std::wstring grouped(uint64_t value, const Language& language);
// The Excel-green type badge in the bottom-right corner of a thumbnail (same look as stampBadge).
void stampGreenBadge(Bitmap& base, const Document& doc);
inline constexpr uint32_t excelGreen = 0x217346;
}
