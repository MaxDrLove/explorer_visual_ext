#include "rich_parse_md_blocks.h"

#include <array>

namespace eve::rich::detail {
namespace {
constexpr size_t kBlockMargin = 256;  // more blocks than one line can open

constexpr uint32_t u32(size_t value) noexcept { return static_cast<uint32_t>(value); }

constexpr bool isTagSpace(wchar_t c) noexcept {
    return c == L' ' || c == L'\t' || c == L'\n' || c == L'\r' || c == L'\f' || c == L'\v';
}

[[nodiscard]] bool isBlankText(std::wstring_view s) noexcept { return std::ranges::all_of(s, isTagSpace); }

constexpr bool maybeSpecial(wchar_t c) noexcept {
    switch (c) {
    case L'#':
    case L'`':
    case L'~':
    case L'*':
    case L'+':
    case L'_':
    case L'=':
    case L'<':
    case L'>':
    case L'|':
    case L':':
    case L'-': return true;
    default: return isAsciiDigit(c);
    }
}

constexpr auto kBlockTags = std::to_array<std::wstring_view>(
    {L"address", L"article", L"aside",   L"base",    L"basefont", L"blockquote", L"body",    L"caption",
     L"center",  L"col",     L"colgroup", L"dd",      L"details",  L"dialog",     L"dir",     L"div",
     L"dl",      L"dt",      L"fieldset", L"figcaption", L"figure", L"footer",     L"form",    L"frame",
     L"frameset", L"h1",     L"h2",       L"h3",      L"h4",       L"h5",         L"h6",      L"head",
     L"header",  L"hr",      L"html",     L"iframe",  L"legend",   L"li",         L"link",    L"main",
     L"menu",    L"menuitem", L"nav",     L"noframes", L"ol",      L"optgroup",   L"option",  L"p",
     L"param",   L"search",  L"section",  L"summary", L"table",    L"tbody",      L"td",      L"tfoot",
     L"th",      L"thead",   L"title",    L"tr",      L"track",    L"ul"});

// Lower-cases a tag name into `buffer`; names that cannot be a known one give an empty view.
std::wstring_view lowered(std::wstring_view name, std::array<wchar_t, 16>& buffer) noexcept {
    if (name.size() > buffer.size()) return {};
    for (size_t i = 0; i < name.size(); ++i) buffer[i] = asciiLower(name[i]);
    return {buffer.data(), name.size()};
}

// The HTML block start condition (1..7) that `s`, which starts with '<', meets, or 0.
int htmlBlockType(std::wstring_view s, bool allowType7) noexcept {
    const size_t n = s.size();
    if (n < 2 || s[0] != L'<') return 0;
    size_t k = 1;
    const bool closing = s[k] == L'/';
    if (closing) ++k;
    size_t nameEnd = k;
    while (nameEnd < n && isAsciiAlnum(s[nameEnd])) ++nameEnd;
    std::array<wchar_t, 16> buffer{};
    const std::wstring_view name = lowered(s.substr(k, nameEnd - k), buffer);
    const auto terminated = [&](bool slash) {
        if (nameEnd >= n) return true;
        const wchar_t c = s[nameEnd];
        return isTagSpace(c) || c == L'>' || (slash && c == L'/' && nameEnd + 1 < n && s[nameEnd + 1] == L'>');
    };
    if (!closing && (name == L"script" || name == L"pre" || name == L"textarea" || name == L"style") &&
        terminated(false))
        return 1;
    if (s.starts_with(L"<!--")) return 2;
    if (s.starts_with(L"<?")) return 3;
    if (n > 2 && s[1] == L'!' && isAsciiAlpha(s[2])) return 4;
    if (s.starts_with(L"<![CDATA[")) return 5;
    if (!name.empty() && std::ranges::binary_search(kBlockTags, name) && terminated(true)) return 6;
    if (allowType7) {
        const size_t end = matchHtmlTag(s, 0);
        if (end != npos && isBlankText(s.substr(end))) return 7;
    }
    return 0;
}

// Whether `s` holds the end condition of an HTML block of start condition 1..5.
bool htmlBlockEnds(int type, std::wstring_view s) noexcept {
    switch (type) {
    case 1:
        for (size_t i = s.find(L"</"); i != npos; i = s.find(L"</", i + 2)) {
            size_t e = i + 2;
            while (e < s.size() && isAsciiAlpha(s[e])) ++e;
            if (e >= s.size() || s[e] != L'>') continue;
            std::array<wchar_t, 16> buffer{};
            const std::wstring_view name = lowered(s.substr(i + 2, e - i - 2), buffer);
            if (name == L"script" || name == L"pre" || name == L"textarea" || name == L"style") return true;
        }
        return false;
    case 2: return s.find(L"-->") != npos;
    case 3: return s.find(L"?>") != npos;
    case 4: return s.find(L'>') != npos;
    default: return s.find(L"]]>") != npos;
    }
}

constexpr bool acceptsLines(BlockKind kind) noexcept {
    return kind == BlockKind::paragraph || kind == BlockKind::codeBlock || kind == BlockKind::htmlBlock ||
           kind == BlockKind::table;
}

constexpr bool canContain(BlockKind parent, BlockKind child) noexcept {
    switch (parent) {
    case BlockKind::document:
    case BlockKind::blockQuote:
    case BlockKind::item: return child != BlockKind::item;
    case BlockKind::list: return child == BlockKind::item;
    default: return false;
    }
}

// The alignments of a table delimiter row ("| :--- | ---: |"), or false when `row` is not one. A delimiter row needs a
// pipe so that it cannot be taken for a setext underline or a thematic break.
bool parseDelimiterRow(std::wstring_view row, std::vector<Align>& aligns) {
    aligns.clear();
    const size_t n = row.size();
    size_t i = 0;
    const auto skipSpaces = [&] {
        while (i < n && isSpaceOrTab(row[i])) ++i;
    };
    bool pipe = false;
    skipSpaces();
    if (i < n && row[i] == L'|') {
        pipe = true;
        ++i;
    }
    for (;;) {
        skipSpaces();
        const bool left = i < n && row[i] == L':';
        if (left) ++i;
        size_t dashes = 0;
        while (i < n && row[i] == L'-') {
            ++i;
            ++dashes;
        }
        if (dashes == 0) return false;
        const bool right = i < n && row[i] == L':';
        if (right) ++i;
        skipSpaces();
        aligns.push_back(left && right ? Align::center : left ? Align::left : right ? Align::right : Align::none);
        if (aligns.size() > kMaxTableColumns) return false;
        if (i >= n) break;
        if (row[i] != L'|') return false;
        pipe = true;
        ++i;
        skipSpaces();
        if (i >= n) break;
    }
    return pipe;
}

struct ListData {
    bool ordered{};
    wchar_t marker{};
    uint32_t start{};
    uint32_t markerOffset{};
    uint32_t padding{};
};

class BlockParser {
public:
    BlockParser(std::wstring_view input, MdDocument& doc)
        : input_(input), doc_(doc), blocks_(doc.blocks), pool_(doc.pool) {}

    void run() {
        blocks_.clear();
        blocks_.emplace_back();
        size_t pos = 0;
        while (pos < input_.size()) {
            if (blocks_.size() + kBlockMargin > kMaxBlocks) {
                doc_.truncated = true;
                break;
            }
            size_t end = input_.find(L'\n', pos);
            if (end == npos) end = input_.size();
            incorporateLine(input_.substr(pos, end - pos));
            pos = end + 1;
        }
        while (tip_ != 0) finalize(tip_);
    }

private:
    enum class Match : uint8_t { matched, failed, closed };
    enum class Start : uint8_t { none, container, leaf };

    [[nodiscard]] wchar_t at(size_t i) const noexcept { return i < line_.size() ? line_[i] : L'\0'; }
    [[nodiscard]] std::wstring_view contentOf(const Block& block) const noexcept {
        return std::wstring_view(pool_).substr(block.begin, block.end - block.begin);
    }

    // --- the cursor on the current line ------------------------------------------------------------------------------

    void findNextNonspace() {
        size_t i = offset_;
        size_t columns = column_;
        if (i >= wsBegin_ && i < wsEnd_) {
            // inside a run of spaces and tabs that an earlier scan of this line measured
            i = wsEnd_;
            columns = wsEndColumn_;
        } else {
            while (i < line_.size()) {
                const wchar_t c = line_[i];
                if (c == L' ') {
                    ++columns;
                } else if (c == L'\t') {
                    columns += 4 - columns % 4;
                } else {
                    break;
                }
                ++i;
            }
            if (i - offset_ > 16) {
                wsBegin_ = offset_;
                wsEnd_ = i;
                wsEndColumn_ = columns;
            }
        }
        blank_ = i >= line_.size();
        nextNonspace_ = i;
        nextNonspaceColumn_ = columns;
        indent_ = columns - column_;
        indented_ = indent_ >= 4;
    }

    void advanceNextNonspace() noexcept {
        offset_ = nextNonspace_;
        column_ = nextNonspaceColumn_;
        partialTab_ = false;
    }

    // Moves `count` characters or, when `columns` is set, `count` columns, which may end inside a tab.
    void advanceOffset(size_t count, bool columns) noexcept {
        while (count > 0 && offset_ < line_.size()) {
            if (line_[offset_] == L'\t') {
                const size_t toStop = 4 - column_ % 4;
                if (columns) {
                    partialTab_ = toStop > count;
                    const size_t advance = partialTab_ ? count : toStop;
                    column_ += advance;
                    if (!partialTab_) ++offset_;
                    count -= advance;
                } else {
                    partialTab_ = false;
                    column_ += toStop;
                    ++offset_;
                    --count;
                }
            } else {
                partialTab_ = false;
                ++offset_;
                ++column_;
                --count;
            }
        }
    }

    void addLine() {
        lineStart_ = u32(pool_.size());
        if (partialTab_) {
            ++offset_;
            pool_.append(4 - column_ % 4, L' ');
        }
        if (offset_ < line_.size()) pool_.append(line_, offset_, npos);
        pool_.push_back(L'\n');
    }

    // --- the tree ----------------------------------------------------------------------------------------------------

    void unlink(uint32_t index) noexcept {
        Block& block = blocks_[index];
        Block& parent = blocks_[block.parent];
        if (block.prev != 0) blocks_[block.prev].next = block.next;
        else parent.firstChild = block.next;
        if (block.next != 0) blocks_[block.next].prev = block.prev;
        else parent.lastChild = block.prev;
        block.prev = block.next = 0;
    }

    uint32_t addChild(BlockKind kind) {
        while (tip_ != 0 && !canContain(blocks_[tip_].kind, kind)) finalize(tip_);
        Block block;
        block.kind = kind;
        block.parent = tip_;
        block.line = lineNumber_;
        block.begin = block.end = u32(pool_.size());
        block.quoteDepth = static_cast<uint16_t>(blocks_[tip_].quoteDepth + (kind == BlockKind::blockQuote ? 1 : 0));
        block.listDepth = static_cast<uint16_t>(blocks_[tip_].listDepth + (kind == BlockKind::list ? 1 : 0));
        block.prev = blocks_[tip_].lastChild;
        const uint32_t index = u32(blocks_.size());
        blocks_.push_back(block);
        Block& parent = blocks_[tip_];
        if (parent.lastChild != 0) blocks_[parent.lastChild].next = index;
        else parent.firstChild = index;
        parent.lastChild = index;
        tip_ = index;
        return index;
    }

    void closeUnmatchedBlocks() {
        if (allClosed_) return;
        while (oldTip_ != lastMatched_) {
            const uint32_t parent = blocks_[oldTip_].parent;
            finalize(oldTip_);
            oldTip_ = parent;
        }
        allClosed_ = true;
    }

    // --- finishing blocks --------------------------------------------------------------------------------------------

    void finalize(uint32_t index) {
        Block& block = blocks_[index];
        block.open = false;
        tip_ = block.parent;
        switch (block.kind) {
        case BlockKind::list: finalizeList(index); break;
        case BlockKind::paragraph: finalizeParagraph(index); break;
        case BlockKind::codeBlock: finalizeCode(index); break;
        case BlockKind::htmlBlock:
        case BlockKind::table: block.end = u32(pool_.size()); break;
        default: break;
        }
    }

    // Link reference definitions at the start of a paragraph are consumed.
    void stripReferences(Block& block) {
        while (block.begin < block.end && pool_[block.begin] == L'[') {
            const size_t used = parseReferenceDefinition(contentOf(block), doc_.refs);
            if (used == 0) break;
            block.begin += u32(used);
        }
    }

    void finalizeParagraph(uint32_t index) {
        Block& block = blocks_[index];
        block.end = u32(pool_.size());
        const uint32_t first = block.begin;
        stripReferences(block);
        if (isBlankText(contentOf(block))) {
            unlink(index);
            pool_.resize(first);
        }
    }

    void finalizeCode(uint32_t index) {
        Block& block = blocks_[index];
        block.end = u32(pool_.size());
        if (!block.fenced) return;
        // the first line is the info string
        const size_t newline = contentOf(block).find(L'\n');
        block.infoBegin = block.begin;
        block.infoEnd = newline == npos ? block.end : block.begin + u32(newline);
        block.begin = newline == npos ? block.end : block.infoEnd + 1;
    }

    // Whether the block, or the last block inside it, ends with a blank line.
    bool endsWithBlankLine(uint32_t index) noexcept {
        while (index != 0) {
            Block& block = blocks_[index];
            if (block.lastLineBlank) return true;
            const bool descend = !block.lastLineChecked && (block.kind == BlockKind::list || block.kind == BlockKind::item);
            block.lastLineChecked = true;
            if (!descend) break;
            index = block.lastChild;
        }
        return false;
    }

    void finalizeList(uint32_t index) {
        bool tight = true;
        for (uint32_t item = blocks_[index].firstChild; item != 0; item = blocks_[item].next) {
            const bool hasNextItem = blocks_[item].next != 0;
            // endsWithBlankLine is called first on purpose: its memo must be set the way commonmark.js sets it
            if (endsWithBlankLine(item) && hasNextItem) {
                tight = false;
                break;
            }
            for (uint32_t sub = blocks_[item].firstChild; sub != 0; sub = blocks_[sub].next) {
                if (endsWithBlankLine(sub) && (hasNextItem || blocks_[sub].next != 0)) {
                    tight = false;
                    break;
                }
            }
        }
        blocks_[index].tight = tight;
    }

    // --- matching the open containers --------------------------------------------------------------------------------

    Match continueBlock(uint32_t index) {
        Block& block = blocks_[index];
        switch (block.kind) {
        case BlockKind::blockQuote:
            if (indented_ || at(nextNonspace_) != L'>') return Match::failed;
            advanceNextNonspace();
            advanceOffset(1, false);
            if (isSpaceOrTab(at(offset_))) advanceOffset(1, true);
            return Match::matched;
        case BlockKind::item:
            if (blank_) {
                if (block.firstChild == 0) return Match::failed;  // a blank line ends an item that is still empty
                advanceNextNonspace();
            } else if (indent_ >= block.markerOffset + block.padding) {
                advanceOffset(block.markerOffset + block.padding, true);
            } else {
                return Match::failed;
            }
            return Match::matched;
        case BlockKind::codeBlock: return continueCode(index);
        case BlockKind::htmlBlock:
            return blank_ && (block.htmlType == 6 || block.htmlType == 7) ? Match::failed : Match::matched;
        case BlockKind::paragraph:
        case BlockKind::table: return blank_ ? Match::failed : Match::matched;
        case BlockKind::heading:
        case BlockKind::thematicBreak: return Match::failed;
        default: return Match::matched;  // the document and lists
        }
    }

    Match continueCode(uint32_t index) {
        const Block& block = blocks_[index];
        if (!block.fenced) {
            if (indented_) advanceOffset(4, true);
            else if (blank_) advanceNextNonspace();
            else return Match::failed;
            return Match::matched;
        }
        if (indent_ <= 3 && at(nextNonspace_) == block.marker) {
            size_t end = nextNonspace_;
            while (at(end) == block.marker && end < line_.size()) ++end;
            const size_t run = end - nextNonspace_;
            while (end < line_.size() && isSpaceOrTab(line_[end])) ++end;
            if (run >= block.fenceLength && end >= line_.size()) {
                finalize(index);
                return Match::closed;
            }
        }
        for (size_t skip = block.fenceOffset; skip > 0 && isSpaceOrTab(at(offset_)); --skip) advanceOffset(1, true);
        return Match::matched;
    }

    // --- starting blocks ---------------------------------------------------------------------------------------------

    Start tryStarts(uint32_t container) {
        Start start = startBlockQuote(container);
        if (start == Start::none) start = startAtxHeading();
        if (start == Start::none) start = startFencedCode();
        if (start == Start::none) start = startHtmlBlock(container);
        if (start == Start::none) start = startSetextHeading(container);
        if (start == Start::none) start = startThematicBreak();
        if (start == Start::none) start = startListItem(container);
        if (start == Start::none) start = startIndentedCode();
        if (start == Start::none) start = startTable(container);
        return start;
    }

    Start startBlockQuote(uint32_t container) {
        if (indented_ || at(nextNonspace_) != L'>' || blocks_[container].quoteDepth >= kMaxQuoteDepth)
            return Start::none;
        advanceNextNonspace();
        advanceOffset(1, false);
        if (isSpaceOrTab(at(offset_))) advanceOffset(1, true);
        closeUnmatchedBlocks();
        addChild(BlockKind::blockQuote);
        return Start::container;
    }

    Start startAtxHeading() {
        if (indented_ || at(nextNonspace_) != L'#') return Start::none;
        size_t level = 0;
        while (level < 7 && at(nextNonspace_ + level) == L'#') ++level;
        if (level > 6) return Start::none;
        const size_t after = nextNonspace_ + level;
        if (after < line_.size() && !isSpaceOrTab(line_[after])) return Start::none;
        size_t from = after;
        while (from < line_.size() && isSpaceOrTab(line_[from])) ++from;
        // the optional closing sequence of '#' must follow a space or be all there is
        std::wstring_view text = line_.substr(from);
        size_t end = text.size();
        while (end > 0 && isSpaceOrTab(text[end - 1])) --end;
        size_t hashes = end;
        while (hashes > 0 && text[hashes - 1] == L'#') --hashes;
        if (hashes < end && (hashes == 0 || isSpaceOrTab(text[hashes - 1]))) {
            end = hashes;
            while (end > 0 && isSpaceOrTab(text[end - 1])) --end;
        }
        text = text.substr(0, end);

        closeUnmatchedBlocks();
        const uint32_t index = addChild(BlockKind::heading);
        const uint32_t begin = u32(pool_.size());
        pool_.append(text);
        Block& block = blocks_[index];
        block.level = static_cast<uint8_t>(level);
        block.begin = begin;
        block.end = u32(pool_.size());
        consumeLine();
        return Start::leaf;
    }

    void consumeLine() noexcept {
        offset_ = line_.size();
        partialTab_ = false;
    }

    Start startFencedCode() {
        if (indented_) return Start::none;
        const wchar_t fence = at(nextNonspace_);
        if (fence != L'`' && fence != L'~') return Start::none;
        size_t end = nextNonspace_;
        while (end < line_.size() && line_[end] == fence) ++end;
        const size_t length = end - nextNonspace_;
        if (length < 3) return Start::none;
        if (fence == L'`' && line_.find(L'`', end) != npos) return Start::none;  // the info string has no backtick
        closeUnmatchedBlocks();
        const uint32_t index = addChild(BlockKind::codeBlock);
        Block& block = blocks_[index];
        block.fenced = true;
        block.marker = fence;
        block.fenceLength = u32(length);
        block.fenceOffset = u32(indent_);
        advanceNextNonspace();
        advanceOffset(length, false);
        return Start::leaf;
    }

    Start startHtmlBlock(uint32_t container) {
        if (indented_ || at(nextNonspace_) != L'<') return Start::none;
        // an HTML block of the last kind cannot interrupt a paragraph
        const bool inParagraph = blocks_[container].kind == BlockKind::paragraph ||
                                 (!allClosed_ && !blank_ && blocks_[tip_].kind == BlockKind::paragraph);
        const int type = htmlBlockType(line_.substr(nextNonspace_), !inParagraph);
        if (type == 0) return Start::none;
        closeUnmatchedBlocks();
        const uint32_t index = addChild(BlockKind::htmlBlock);  // the offset stays: leading spaces are part of the block
        blocks_[index].htmlType = static_cast<uint8_t>(type);
        return Start::leaf;
    }

    Start startSetextHeading(uint32_t container) {
        if (indented_ || blocks_[container].kind != BlockKind::paragraph) return Start::none;
        const wchar_t underline = at(nextNonspace_);
        if (underline != L'=' && underline != L'-') return Start::none;
        size_t end = nextNonspace_;
        while (end < line_.size() && line_[end] == underline) ++end;
        while (end < line_.size() && isSpaceOrTab(line_[end])) ++end;
        if (end < line_.size()) return Start::none;

        closeUnmatchedBlocks();
        Block& paragraph = blocks_[container];
        paragraph.end = u32(pool_.size());
        stripReferences(paragraph);
        if (paragraph.begin >= paragraph.end) return Start::none;

        // the heading takes the place and the text of the paragraph
        Block heading;
        heading.kind = BlockKind::heading;
        heading.level = underline == L'=' ? 1 : 2;
        heading.open = true;
        heading.parent = paragraph.parent;
        heading.line = paragraph.line;
        heading.quoteDepth = paragraph.quoteDepth;
        heading.listDepth = paragraph.listDepth;
        heading.begin = paragraph.begin;
        heading.end = paragraph.end;
        const uint32_t index = u32(blocks_.size());
        blocks_.push_back(heading);
        unlink(container);
        Block& parent = blocks_[heading.parent];
        if (parent.lastChild != 0) blocks_[parent.lastChild].next = index;
        else parent.firstChild = index;
        blocks_[index].prev = parent.lastChild;
        parent.lastChild = index;
        blocks_[container].open = false;
        tip_ = index;
        consumeLine();
        return Start::leaf;
    }

    Start startThematicBreak() {
        if (indented_) return Start::none;
        const wchar_t mark = at(nextNonspace_);
        if (mark != L'*' && mark != L'_' && mark != L'-') return Start::none;
        size_t count = 0;
        for (size_t i = nextNonspace_; i < line_.size(); ++i) {
            if (line_[i] == mark) ++count;
            else if (!isSpaceOrTab(line_[i])) return Start::none;
        }
        if (count < 3) return Start::none;
        closeUnmatchedBlocks();
        addChild(BlockKind::thematicBreak);
        consumeLine();
        return Start::leaf;
    }

    bool parseListMarker(bool interruptsParagraph, ListData& data) {
        if (indent_ >= 4) return false;
        const size_t first = nextNonspace_;
        const wchar_t c = at(first);
        size_t length = 0;
        if (c == L'*' || c == L'+' || c == L'-') {
            data.ordered = false;
            data.marker = c;
            data.start = 0;
            length = 1;
        } else if (isAsciiDigit(c)) {
            size_t digits = 0;
            uint32_t value = 0;
            while (digits < 10 && isAsciiDigit(at(first + digits))) {
                if (digits < 9) value = value * 10 + static_cast<uint32_t>(at(first + digits) - L'0');
                ++digits;
            }
            if (digits > 9) return false;
            const wchar_t delimiter = at(first + digits);
            if ((delimiter != L'.' && delimiter != L')') || (interruptsParagraph && value != 1)) return false;
            data.ordered = true;
            data.marker = delimiter;
            data.start = value;
            length = digits + 1;
        } else {
            return false;
        }
        const size_t after = first + length;
        if (after < line_.size() && !isSpaceOrTab(line_[after])) return false;
        if (interruptsParagraph && line_.find_first_not_of(L" \t", after) == npos) return false;

        data.markerOffset = u32(indent_);
        advanceNextNonspace();
        advanceOffset(length, true);
        const size_t spacesColumn = column_;
        const size_t spacesOffset = offset_;
        do {
            advanceOffset(1, true);
        } while (column_ - spacesColumn < 5 && isSpaceOrTab(at(offset_)));
        const size_t spaces = column_ - spacesColumn;
        if (spaces >= 5 || spaces < 1 || offset_ >= line_.size()) {
            // an item that is blank or starts with indented code: one space belongs to the marker
            data.padding = u32(length + 1);
            column_ = spacesColumn;
            offset_ = spacesOffset;
            partialTab_ = false;
            if (isSpaceOrTab(at(offset_))) advanceOffset(1, true);
        } else {
            data.padding = u32(length + spaces);
        }
        return true;
    }

    Start startListItem(uint32_t container) {
        const Block& parent = blocks_[container];
        if (indented_ && parent.kind != BlockKind::list) return Start::none;
        if (parent.kind != BlockKind::list && parent.listDepth >= kMaxListDepth) return Start::none;
        ListData data;
        if (!parseListMarker(parent.kind == BlockKind::paragraph, data)) return Start::none;
        closeUnmatchedBlocks();
        const Block& tip = blocks_[tip_];
        if (tip.kind != BlockKind::list || tip.ordered != data.ordered || tip.marker != data.marker) {
            const uint32_t list = addChild(BlockKind::list);
            setListData(list, data);
        }
        const uint32_t item = addChild(BlockKind::item);
        setListData(item, data);
        return Start::container;
    }

    void setListData(uint32_t index, const ListData& data) noexcept {
        Block& block = blocks_[index];
        block.ordered = data.ordered;
        block.marker = data.marker;
        block.number = data.start;
        block.markerOffset = data.markerOffset;
        block.padding = data.padding;
    }

    Start startIndentedCode() {
        if (!indented_ || blank_ || blocks_[tip_].kind == BlockKind::paragraph) return Start::none;
        advanceOffset(4, true);
        closeUnmatchedBlocks();
        addChild(BlockKind::codeBlock);
        return Start::leaf;
    }

    // A delimiter row below a paragraph turns the paragraph's last line into the header of a table.
    Start startTable(uint32_t container) {
        if (indented_ || blocks_[container].kind != BlockKind::paragraph) return Start::none;
        const wchar_t c = at(nextNonspace_);
        if (c != L'|' && c != L':' && c != L'-') return Start::none;
        if (!parseDelimiterRow(line_.substr(nextNonspace_), aligns_)) return Start::none;
        if (lineStart_ < blocks_[container].begin || lineStart_ >= pool_.size()) return Start::none;
        std::wstring_view header = std::wstring_view(pool_).substr(lineStart_);
        header.remove_suffix(1);
        splitTableRow(header, kMaxTableColumns + 1, cells_);
        if (cells_.size() != aligns_.size()) return Start::none;

        const std::wstring headerLine = pool_.substr(lineStart_);
        pool_.resize(lineStart_);
        closeUnmatchedBlocks();
        const uint32_t index = addChild(BlockKind::table);  // finishes the paragraph, which keeps the lines before the header
        pool_.append(headerLine);
        blocks_[index].tableIndex = u32(doc_.tables.size());
        doc_.tables.push_back(aligns_);
        skipAdd_ = true;
        consumeLine();
        return Start::leaf;
    }

    // --- one line ----------------------------------------------------------------------------------------------------

    void incorporateLine(std::wstring_view line) {
        line_ = line;
        ++lineNumber_;
        offset_ = 0;
        column_ = 0;
        blank_ = false;
        partialTab_ = false;
        skipAdd_ = false;
        wsBegin_ = wsEnd_ = 0;
        oldTip_ = tip_;

        uint32_t container = 0;
        for (;;) {
            const uint32_t child = blocks_[container].lastChild;
            if (child == 0 || !blocks_[child].open) break;
            container = child;
            findNextNonspace();
            const Match match = continueBlock(container);
            if (match == Match::closed) return;
            if (match == Match::failed) {
                container = blocks_[container].parent;
                break;
            }
        }
        allClosed_ = container == oldTip_;
        lastMatched_ = container;

        // a code or HTML block takes the line as it is; otherwise the line may start new blocks
        bool matchedLeaf = blocks_[container].kind == BlockKind::codeBlock || blocks_[container].kind == BlockKind::htmlBlock;
        while (!matchedLeaf) {
            findNextNonspace();
            if (!indented_ && !maybeSpecial(at(nextNonspace_))) {
                advanceNextNonspace();
                break;
            }
            const Start start = tryStarts(container);
            if (start == Start::none) {
                advanceNextNonspace();
                break;
            }
            container = tip_;
            matchedLeaf = start == Start::leaf;
        }

        if (!allClosed_ && !blank_ && blocks_[tip_].kind == BlockKind::paragraph) {
            addLine();  // lazy continuation
            return;
        }
        closeUnmatchedBlocks();
        Block& last = blocks_[container];
        if (blank_ && last.lastChild != 0) blocks_[last.lastChild].lastLineBlank = true;
        const BlockKind kind = last.kind;
        // blank lines in block quotes and fenced code do not loosen lists, nor does the empty item that they end
        const bool lastLineBlank =
            blank_ && !(kind == BlockKind::blockQuote || (kind == BlockKind::codeBlock && last.fenced) ||
                        (kind == BlockKind::item && last.firstChild == 0 && last.line == lineNumber_));
        for (uint32_t p = container;; p = blocks_[p].parent) {
            blocks_[p].lastLineBlank = lastLineBlank;
            if (p == 0) break;
        }
        if (acceptsLines(kind)) {
            if (!skipAdd_) addLine();
            const int type = blocks_[container].htmlType;
            if (kind == BlockKind::htmlBlock && type <= 5 &&
                htmlBlockEnds(type, line_.substr(std::min(offset_, line_.size()))))
                finalize(container);
        } else if (offset_ < line_.size() && !blank_) {
            addChild(BlockKind::paragraph);
            advanceNextNonspace();
            addLine();
        }
    }

    std::wstring_view input_;
    MdDocument& doc_;
    std::vector<Block>& blocks_;
    std::wstring& pool_;
    std::vector<Align> aligns_;
    std::vector<CellRange> cells_;

    std::wstring_view line_;
    size_t offset_{};
    size_t column_{};
    size_t nextNonspace_{};
    size_t nextNonspaceColumn_{};
    size_t indent_{};
    size_t wsBegin_{};
    size_t wsEnd_{};
    size_t wsEndColumn_{};
    bool indented_{};
    bool blank_{};
    bool partialTab_{};
    bool skipAdd_{};
    bool allClosed_{};

    uint32_t tip_{};
    uint32_t oldTip_{};
    uint32_t lastMatched_{};
    uint32_t lineNumber_{};
    uint32_t lineStart_{};  // where the last line that was added starts in the pool
};
}  // namespace

void splitTableRow(std::wstring_view row, size_t limit, std::vector<CellRange>& cells) {
    cells.clear();
    size_t begin = 0;
    size_t end = row.size();
    while (begin < end && isSpaceOrTab(row[begin])) ++begin;
    while (end > begin && isSpaceOrTab(row[end - 1])) --end;
    if (begin < end && row[begin] == L'|') ++begin;
    size_t i = begin;
    while (i < end && cells.size() < limit) {
        size_t cut = i;
        while (cut < end && row[cut] != L'|') {
            cut += row[cut] == L'\\' && cut + 1 < end && isAsciiPunctuation(row[cut + 1]) ? 2 : 1;
        }
        size_t from = i;
        size_t to = cut;
        while (from < to && isSpaceOrTab(row[from])) ++from;
        while (to > from && isSpaceOrTab(row[to - 1])) --to;
        cells.emplace_back(from, to);
        i = cut + 1;
    }
}

void parseBlocks(std::wstring_view text, MdDocument& doc) {
    BlockParser parser(text, doc);
    parser.run();
}
}  // namespace eve::rich::detail
