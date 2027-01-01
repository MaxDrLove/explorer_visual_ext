#pragma once
#include "rich_parse_md.h"

#include <utility>

// The block structure of a Markdown document (CommonMark 0.31 plus GFM tables). It is built line by line the way
// commonmark.js does: the open containers are matched against the start of each line, new blocks are started, and what
// remains of the line is added to the open leaf block.
namespace eve::rich::detail {
enum class BlockKind : uint8_t {
    document,
    blockQuote,
    list,
    item,
    paragraph,
    heading,
    codeBlock,
    htmlBlock,
    thematicBreak,
    table,
};
enum class Align : uint8_t { none, left, center, right };

inline constexpr size_t kMaxBlocks = 200'000;
inline constexpr uint32_t kMaxQuoteDepth = 64;  // deeper '>' stay text
inline constexpr uint32_t kMaxListDepth = 32;   // deeper list markers stay text
inline constexpr size_t kMaxTableColumns = 1024;

// Blocks form a tree through indices into MdDocument::blocks. Index 0 is the document, which is never a child, so 0
// also means "none" in the links.
struct Block {
    BlockKind kind{BlockKind::document};
    bool open{true};
    bool lastLineBlank{};
    bool lastLineChecked{};
    bool fenced{};
    bool ordered{};
    bool tight{true};
    uint8_t level{};     // heading level
    uint8_t htmlType{};  // the start condition 1..7 of an HTML block
    wchar_t marker{};    // bullet character, ordered delimiter or fence character
    uint32_t parent{};
    uint32_t prev{};
    uint32_t next{};
    uint32_t firstChild{};
    uint32_t lastChild{};
    uint32_t begin{};  // the text of a leaf block: a range of MdDocument::pool
    uint32_t end{};
    uint32_t infoBegin{};  // the info string of a fenced code block
    uint32_t infoEnd{};
    uint32_t number{};  // the start number of an ordered list
    uint32_t markerOffset{};
    uint32_t padding{};
    uint32_t fenceLength{};
    uint32_t fenceOffset{};
    uint32_t tableIndex{};
    uint32_t line{};
    uint16_t quoteDepth{};
    uint16_t listDepth{};
};

struct MdDocument {
    std::vector<Block> blocks;  // blocks[0] is the document
    std::wstring pool;          // the lines of the leaf blocks, each ended by '\n'
    std::vector<std::vector<Align>> tables;
    ReferenceMap refs;
    bool truncated{};  // blocks beyond kMaxBlocks were dropped

    [[nodiscard]] std::wstring_view text(const Block& block) const noexcept {
        return std::wstring_view(pool).substr(block.begin, block.end - block.begin);
    }
    [[nodiscard]] std::wstring_view info(const Block& block) const noexcept {
        return std::wstring_view(pool).substr(block.infoBegin, block.infoEnd - block.infoBegin);
    }
};

// Never throws except std::bad_alloc.
void parseBlocks(std::wstring_view text, MdDocument& doc);

// The cells of a table row as trimmed [begin, end) ranges of `row`: an optional leading pipe is dropped, a pipe that a
// backslash escapes does not separate, and at most `limit` cells are returned.
using CellRange = std::pair<size_t, size_t>;
void splitTableRow(std::wstring_view row, size_t limit, std::vector<CellRange>& cells);
}
