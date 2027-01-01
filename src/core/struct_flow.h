#pragma once
#include "struct_common.h"
#include <functional>
#include <span>

// A document that reads top to bottom (a notebook) is laid out once per preview size as a list of rows of the same
// height: wrapped prose, code, output lines and strips of images. Scrolling only draws the rows that are visible.
namespace eve::structured::flow {
inline constexpr size_t kMaxRows = 150000;        // rows kept per layout
inline constexpr size_t kPoolChars = 6'000'000;   // text kept per layout
inline constexpr size_t kCodeLines = 1500, kOutputLines = 400, kTraceLines = 150, kProseLines = 3000;

enum class Kind : uint8_t { gap, rule, prose, heading, code, fence, out, err, error, image, note };
enum Flag : uint8_t { fBold = 1, fQuote = 2, fUnderline = 4, fFaint = 8 };
enum class Marker : uint8_t { none, in, out, list };

struct Row {
    Kind kind{};
    uint8_t flags{};
    uint8_t indent{};   // quarter ems
    Marker marker{};
    uint16_t part{}, parts{1};
    int32_t number{-1};   // execution count, list number (0 = bullet) or heading level
    uint32_t line{};      // Layout::lines; the box of an image strip
    uint32_t from{}, to{};   // slice of the line
};
struct Line {
    uint32_t at{}, length{}, runAt{}, runCount{}, spanAt{}, spanCount{};
};
// An image output shown at its final size (never larger than the source).
struct Box {
    uint32_t item{};
    UINT width{}, height{};
};

struct Layout {
    UINT side{};
    bool light{};
    float font{}, step{}, margin{}, gutter{}, x0{}, width{}, head{}, top{};
    size_t capacity{};
    std::vector<Row> rows;
    std::vector<Line> lines;
    std::wstring pool;
    std::vector<Run> runs;
    std::vector<syntax::Span> spans;
    std::vector<Box> boxes;
    bool truncated{};
};
void geometry(Layout& layout, UINT side);

// Appends rows to a layout.
class Builder {
public:
    Builder(Layout& layout, Language language, std::string_view codeExtension);
    [[nodiscard]] bool full() const noexcept { return L.rows.size() >= kMaxRows || L.pool.size() >= kPoolChars; }
    void blank() { push({.kind = Kind::gap}); }
    // Source code of a cell; `count` is the execution count shown as In [n] (-1 = never run).
    void code(std::string_view source, int32_t count);
    // One row per line: raw cells, stream outputs, plain results.
    void lines(std::string_view text, Kind kind, Marker marker, int32_t number, size_t cap, uint8_t flags = 0);
    void error(std::string_view headline, std::string_view traceback);
    void image(uint32_t item, UINT width, UINT height, Marker marker, int32_t number);
    void placeholder(std::string_view text, Marker marker, int32_t number);
    void markdown(std::string_view source);
    void heading(std::string_view text, int level);
    // "… n more items" after the last row of a list that was cut.
    void note(size_t hidden);

private:
    Layout& L;
    Language language_;
    std::string extension_;
    void push(Row row);
    uint32_t addLine(std::wstring_view text, std::span<const Run> runs = {}, std::span<const syntax::Span> spans = {});
    void fenceLine(std::wstring_view text, std::span<const syntax::Span> spans);
    void wrapped(std::string_view utf8, uint8_t level, Marker marker, int32_t number, bool quote, int heading, uint8_t flags);
};

// Draws one row whose top edge is `y`. `bitmap` supplies the scaled picture of an image box (null = not drawable).
using BitmapSource = std::function<ID2D1Bitmap*(uint32_t box)>;
void drawRow(Painter& painter, const Layout& layout, const Row& row, float y, const BitmapSource& bitmap);
// Draws a thin scroll thumb on the right edge.
void drawScrollThumb(Painter& painter, const Layout& layout, size_t first, size_t visible, size_t total);

// Markdown inline syntax (emphasis, code, links, tags) reduced to plain text and styled runs.
void inlineStyle(std::wstring_view in, std::wstring& out, std::vector<Run>& runs);
// The grammar extension (".py") of a language name such as "python" or "C++"; empty when unknown.
[[nodiscard]] std::string extensionForLanguage(std::string_view language);
}
