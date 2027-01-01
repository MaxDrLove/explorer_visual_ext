#pragma once
#include "graphics.h"
#include "tools.h"
#include "typesetter.h"
#include <cmath>
#include <limits>
#include <map>
#include <optional>

// Shared building blocks of the structured-document previews (notebooks, HTTP archives, maps): whole-document
// loading for range readers, text cleaning, ISO-8601 parsing, number formatting and the drawing helpers.
namespace eve::structured {
inline constexpr uint64_t kJsonLimit = 64 * MiB;   // ipynb, har, geojson
inline constexpr uint64_t kXmlLimit = 256 * MiB;   // gpx, kml (streamed, never held in memory)
inline constexpr double kNan = std::numeric_limits<double>::quiet_NaN();

// Reads the whole stream (the registry only hands range readers a 64 KiB prefix). Nothing is read when the declared
// length exceeds `limit`.
[[nodiscard]] Result<Buffer> load(const Document& doc, uint64_t limit);

// ---- text ----------------------------------------------------------------------------------------------------
// Controls, bidirectional overrides and zero-width characters become '?' so that text cannot disguise itself.
[[nodiscard]] std::wstring tidy(std::wstring_view text);
// UTF-8 -> tidy UTF-16, cut at `maxChars` with an ellipsis.
[[nodiscard]] std::wstring tidyUtf8(std::string_view utf8, size_t maxChars = 1024);
[[nodiscard]] std::wstring clip(std::wstring_view text, size_t maxChars);
// Removes ANSI escape sequences (colours, cursor moves, OSC titles).
[[nodiscard]] std::string stripAnsi(std::string_view text);
// Tags, scripts and styles removed; block ends become line breaks and cells tabs; common entities decoded.
[[nodiscard]] std::string htmlToText(std::string_view html, size_t limit);
// Splits on \n, \r\n and \r (a progress bar's carriage returns keep only the last rewrite of the line).
[[nodiscard]] std::vector<std::string_view> splitLines(std::string_view text, size_t maxLines);
// "2024-05-01T12:34:56.789+02:00", "...Z", a date alone or "YYYY-MM-DD hh:mm" -> seconds since 1970-01-01 UTC.
[[nodiscard]] std::optional<double> parseIso8601(std::string_view text);
[[nodiscard]] std::string lowered(std::string_view text);

// ---- numbers -------------------------------------------------------------------------------------------------
[[nodiscard]] std::wstring decimal(double value, int digits, Language language);
[[nodiscard]] std::wstring distanceText(double meters, Language language);
[[nodiscard]] std::wstring durationText(double seconds, Language language);
[[nodiscard]] std::wstring millisText(double milliseconds, Language language);
[[nodiscard]] std::wstring countText(uint64_t count, Language language);   // 12 345 (thin grouping)
// "1 request", "12 requests": the singular for one (and for zero in French); both words are translated keys.
[[nodiscard]] std::wstring countNoun(uint64_t count, Language language, std::wstring_view singular, std::wstring_view plural);

// ---- drawing -------------------------------------------------------------------------------------------------
struct Palette {
    bool light;
    UINT background, band, rule, panel, text, faint, accent, link;
    UINT ok, info, warn, bad, neutral, stderrTint, errorTint, prompt, output;
};
[[nodiscard]] const Palette& paletteFor(bool light);

// Inline style of a run of prose.
enum RunStyle : uint8_t { bold = 1, italic = 2, code = 4, link = 8, strike = 16 };
struct Run {
    uint32_t start, length;
    uint8_t style;
};
enum class Align : uint8_t { left, right, center };

class Painter {
public:
    Canvas& canvas;
    Typesetter mono;   // Consolas with the syntax colours
    const Palette& pal;
    float font;        // base size in pixels
    Painter(Canvas& c, float size, bool light, Language language);
    [[nodiscard]] float step() const noexcept { return font * 1.42f; }
    void fill(float l, float t, float r, float b, UINT rgb, float alpha = 1.f);
    void frame(float l, float t, float r, float b, UINT rgb, float width = 1.f, float alpha = 1.f);
    void rounded(float l, float t, float r, float b, float radius, UINT rgb, float alpha = 1.f);
    void line(float x0, float y0, float x1, float y1, UINT rgb, float width = 1.f, float alpha = 1.f);
    void clipTo(float l, float t, float r, float b);
    void unclip();
    // Proportional text (Segoe UI). `size` 0 = base size. Trimmed with an ellipsis when it does not fit.
    void text(std::wstring_view s, float x, float y, float w, float h, UINT rgb, Align align = Align::left,
              float size = 0, bool boldFace = false, bool trim = true, std::span<const Run> runs = {});
    // Fixed-pitch text in the given colour; `spans` (syntax colours) take precedence where present.
    void fixed(std::wstring_view s, float x, float y, float w, float h, UINT rgb, float size = 0,
               std::span<const syntax::Span> spans = {}, bool trim = true);
    // Rounded label with centred text; returns its width.
    float chip(std::wstring_view s, float x, float y, float h, UINT background, UINT foreground, float size = 0);
    // Advance widths in pixels (an estimate from the font's metrics, good enough to wrap and to size chips).
    [[nodiscard]] static float proportional(std::wstring_view s, float size, bool boldFace = false);
    [[nodiscard]] static float fixedAdvance(float size) noexcept { return size * 0.5498f; }
    [[nodiscard]] ID2D1SolidColorBrush* brush(UINT rgb, float alpha = 1.f);
private:
    wil::com_ptr<IDWriteTextFormat> ui_;
    wil::com_ptr<IDWriteInlineObject> uiEllipsis_;
    std::map<UINT, wil::com_ptr<ID2D1SolidColorBrush>> brushes_;
    std::wstring locale_;
};

// Greedy word wrap using the estimated widths; returns [start, end) pairs of `text`.
[[nodiscard]] std::vector<std::pair<size_t, size_t>> wrapProportional(std::wstring_view text, float width, float size,
                                                                     bool boldFace, size_t maxLines);
// Hard wrap of fixed-pitch text at `columns`.
[[nodiscard]] std::vector<std::pair<size_t, size_t>> wrapFixed(std::wstring_view text, size_t columns, size_t maxLines);

// Scales any WIC source to exactly width x height (premultiplied BGRA).
[[nodiscard]] Bitmap scaleTo(IWICBitmapSource* source, UINT width, UINT height);
// Width and height read from the header of a PNG, JPEG or GIF without decoding; {0,0} when unknown.
[[nodiscard]] std::pair<UINT, UINT> peekImageSize(Bytes encoded);
// Maps a 0..1 value onto the blue -> green -> yellow -> red ramp used for tracks and waterfalls.
[[nodiscard]] UINT ramp(double t);
[[nodiscard]] UINT blend(UINT from, UINT to, double t);
}
