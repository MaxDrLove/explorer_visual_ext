#pragma once
#include "txt_page.h"

// Diff view of .diff and .patch files: one row per source line with old/new line numbers and coloured bands.
namespace eve::txt {
enum class RowKind : uint8_t { plain, mail, file, meta, hunk, context, added, removed, note, trailer };

struct DiffRow {
    RowKind kind{};
    uint8_t marks{};         // marker columns before the code: 1, or one per parent in a combined diff
    uint32_t oldNumber{};    // 0 when the row has none
    uint32_t newNumber{};
};
struct DiffFile {
    uint32_t row{};          // row that names the file
    uint32_t added{}, removed{};
    const syntax::Grammar* grammar{};
    std::wstring name;
};
struct Diff {
    std::vector<DiffRow> rows;   // same indexes as Model::lines
    std::vector<DiffFile> files;
    uint32_t additions{}, deletions{}, hunks{};
    uint32_t largest{};          // largest line number, for the gutter width
    bool combined{};
};

// Parsed diff of the model, or null when the extension is not .diff/.patch or the text holds no hunk.
[[nodiscard]] std::shared_ptr<const Diff> diffOf(const Model& model);
[[nodiscard]] Result<PreviewPage> diffPage(const Document& doc, const Model& model, const Diff& diff, UINT side,
                                           size_t first, bool preview);
// "3 files changed, +40 -12"
[[nodiscard]] std::wstring diffSummary(const Document& doc, const Diff& diff);
void diffDetails(const Document& doc, const Diff& diff, Properties& properties);
}
