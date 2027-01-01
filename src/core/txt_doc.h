#pragma once
#include "core.h"
#include "syntax.h"
#include <mutex>

// Decoded text of one document, shared by the code, table, diff and subtitle views of CodeTextHandler.
namespace eve::txt {
using View = std::wstring_view;

inline constexpr size_t previewBytes = 2 * MiB;   // a larger file is decoded up to this prefix only
inline constexpr size_t checkpointEvery = 256;    // lines between two saved lexer states
inline constexpr size_t columnLimit = 320;        // columns drawn for one line

struct Diff;
struct Subs;

struct Line {
    uint32_t begin, end;   // [begin, end) in Model::text, line terminator excluded
};
struct Table {
    wchar_t delimiter{};
    size_t columns{};
};

struct Model {
    std::string extension;
    std::wstring text;
    std::wstring encoding;
    std::vector<Line> lines;
    uint64_t fileBytes{};
    bool truncated{};
    Table table;
    const syntax::Grammar* grammar{};
    // Built on demand by the code view, the diff view and the subtitle view.
    mutable std::mutex guard;
    mutable std::vector<syntax::Lexer> marks;
    mutable std::shared_ptr<const Diff> diff;
    mutable std::shared_ptr<const Subs> subs;
    mutable bool diffParsed{}, subsParsed{};

    [[nodiscard]] View line(size_t index) const noexcept {
        if (index >= lines.size()) return {};
        const auto [begin, end] = lines[index];
        return View(text).substr(begin, end - begin);
    }
    // Lexer state just before line `index`: the nearest saved state plus the few lines after it.
    [[nodiscard]] syntax::Lexer lexerBefore(size_t index) const;
};

// Decides from the first bytes whether the file is text this handler should take over.
[[nodiscard]] bool acceptable(std::string_view extension, Bytes prefix);
// Decoded text of a document. `whole` also reads the rest of the first previewBytes from the stream; without it
// only the bytes already in doc.data are decoded (thumbnails). Whole models are kept in doc.cache.
[[nodiscard]] Result<std::shared_ptr<const Model>> load(const Document& doc, bool whole);
[[nodiscard]] Table detectTable(std::string_view extension, View text);
// One cell of a delimited row; consumes the cell and its delimiter from `row`.
[[nodiscard]] std::wstring cell(View& row, wchar_t delimiter);

// Text of one source line as drawn: tabs expanded and control characters masked.
struct Shown {
    std::wstring text;
    std::vector<uint32_t> map;
    View view;
};
// Prepares `raw` for drawing and moves the offsets of `spans` accordingly; a line longer than `limit` characters is cut.
void show(View raw, std::vector<syntax::Span>& spans, Shown& out, size_t limit = columnLimit);
}
