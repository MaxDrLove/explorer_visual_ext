#include "rich_parse_md_blocks.h"

#include <optional>

// The Markdown parser: front matter, then the block structure (rich_parse_md_blocks.cpp), then one pass over the blocks
// that builds the tree, with the inline content of each leaf handled by rich_parse_md_inline.cpp.
namespace eve::rich::detail {
namespace {
constexpr bool isLineSpace(wchar_t c) noexcept { return c == L' ' || c == L'\t' || c == L'\n'; }

std::wstring_view trimBlank(std::wstring_view s) noexcept {
    while (!s.empty() && isLineSpace(s.front())) s.remove_prefix(1);
    while (!s.empty() && isLineSpace(s.back())) s.remove_suffix(1);
    return s;
}

// --- front matter ---------------------------------------------------------------------------------------------------

struct FrontMatter {
    std::wstring_view yaml;  // the lines between the delimiters, without the last line end
    size_t end{};            // where the Markdown starts
};

bool isDelimiter(std::wstring_view line, bool closing) noexcept {
    if (line.size() < 3) return false;
    const std::wstring_view mark = line.substr(0, 3);
    if (mark != L"---" && !(closing && mark == L"...")) return false;
    return line.find_first_not_of(L" \t", 3) == npos;
}

// "key:" or "key: value" with a plain or quoted key. Requiring a key keeps "---", a paragraph and "---" from being
// taken for front matter.
bool looksLikeKey(std::wstring_view line) noexcept {
    size_t i = 0;
    if (!line.empty() && (line[0] == L'"' || line[0] == L'\'')) {
        const size_t close = line.find(line[0], 1);
        if (close == npos) return false;
        i = close + 1;
    } else {
        while (i < line.size() && (isAsciiAlnum(line[i]) || line[i] == L'_' || line[i] == L'-' || line[i] == L'.' ||
                                   line[i] == L' ' || line[i] >= 0x80))
            ++i;
        if (i == 0 || line[0] == L' ') return false;
    }
    while (i < line.size() && isSpaceOrTab(line[i])) ++i;
    return i < line.size() && line[i] == L':' && (i + 1 == line.size() || isSpaceOrTab(line[i + 1]));
}

std::optional<FrontMatter> findFrontMatter(std::wstring_view text) {
    const size_t first = text.find(L'\n');
    if (first == npos || !isDelimiter(text.substr(0, first), false)) return std::nullopt;
    const size_t start = first + 1;
    for (size_t pos = start; pos < text.size();) {
        size_t end = text.find(L'\n', pos);
        if (end == npos) end = text.size();
        const std::wstring_view line = text.substr(pos, end - pos);
        if (pos == start && !looksLikeKey(line)) return std::nullopt;
        if (pos > start && isDelimiter(line, true))
            return FrontMatter{text.substr(start, pos - start - 1), std::min(end + 1, text.size())};
        pos = end + 1;
    }
    return std::nullopt;
}

// The value of the top-level "title:" key, unquoted, or an empty string.
std::wstring frontMatterTitle(std::wstring_view yaml) {
    for (size_t pos = 0; pos < yaml.size();) {
        size_t end = yaml.find(L'\n', pos);
        if (end == npos) end = yaml.size();
        std::wstring_view line = yaml.substr(pos, end - pos);
        pos = end + 1;
        if (!line.starts_with(L"title")) continue;
        line.remove_prefix(5);
        while (!line.empty() && isSpaceOrTab(line.front())) line.remove_prefix(1);
        if (line.empty() || line.front() != L':') continue;
        line.remove_prefix(1);
        line = trimBlank(line);
        if (line.size() >= 2 && (line.front() == L'"' || line.front() == L'\'') && line.back() == line.front())
            line = line.substr(1, line.size() - 2);
        if (line.empty() || line.front() == L'|' || line.front() == L'>') return {};
        return collapseSpace(line);
    }
    return {};
}

// --- the tree -------------------------------------------------------------------------------------------------------

// The GitHub anchor of a heading: lower case, letters, digits, '_' and '-' kept, spaces become '-', the rest dropped.
std::wstring headingSlug(std::wstring_view plain) {
    const std::wstring lower = toLowerInvariant(plain);
    std::wstring slug;
    for (size_t i = 0; i < lower.size(); ++i) {
        const wchar_t c = lower[i];
        if (isAsciiAlnum(c) || c == L'_' || c == L'-') {
            slug.push_back(c);
        } else if (c == L' ' || c == L'\t' || c == L'\n') {
            slug.push_back(L'-');
        } else if (c >= 0x80) {
            char32_t cp = c;
            size_t units = 1;
            if (isHighSurrogate(c) && i + 1 < lower.size() && isLowSurrogate(lower[i + 1])) {
                cp = 0x10000 + ((static_cast<char32_t>(c) - 0xD800) << 10) + (static_cast<char32_t>(lower[i + 1]) - 0xDC00);
                units = 2;
            }
            const bool format = (cp >= 0x80 && cp <= 0xA0) || cp == 0xAD || (cp >= 0x200B && cp <= 0x200F) ||
                                (cp >= 0x2028 && cp <= 0x202F) || (cp >= 0x2060 && cp <= 0x206F) || cp == 0xFEFF;
            if (!format && !isUnicodeWhitespace(cp) && !isUnicodePunctuation(cp)) slug.append(lower, i, units);
            i += units - 1;
        }
    }
    return slug;
}

class Emitter {
public:
    Emitter(const MdDocument& doc, TreeBuilder& builder) : doc_(doc), builder_(builder), inlines_(builder, doc.refs) {}

    void run() {
        std::vector<Frame> frames;
        frames.push_back({0, doc_.blocks[0].firstChild, builder_.depth(), builder_.floor(), false});
        while (!frames.empty()) {
            Frame& top = frames.back();
            if (top.next == 0 || builder_.full()) {
                if (top.next != 0) builder_.markTruncated();
                builder_.popTo(top.depth);
                builder_.setFloor(top.floor);
                frames.pop_back();
                continue;
            }
            const uint32_t index = top.next;
            const Block& block = doc_.blocks[index];
            top.next = block.next;
            const bool tight = top.tight;
            switch (block.kind) {
            case BlockKind::blockQuote: enter(frames, index, "blockquote", {}, false); break;
            case BlockKind::list: enterList(frames, index); break;
            case BlockKind::item: enterItem(frames, index, tight); break;
            case BlockKind::paragraph: paragraph(index, tight); break;
            case BlockKind::heading: heading(block); break;
            case BlockKind::codeBlock: codeBlock(block); break;
            case BlockKind::htmlBlock: htmlBlock(block); break;
            case BlockKind::thematicBreak: builder_.leaf("hr"); break;
            case BlockKind::table: table(block); break;
            case BlockKind::document: break;
            }
        }
    }

private:
    struct Frame {
        uint32_t block;
        uint32_t next;  // the next child to emit
        size_t depth;   // the builder's depth and floor before the container was opened
        size_t floor;
        bool tight;  // paragraphs of the children lose their <p>: the children of a tight list
    };

    void enter(std::vector<Frame>& frames, uint32_t index, std::string tag, std::vector<Attribute> attributes,
               bool tight) {
        const size_t depth = builder_.depth();
        const size_t floor = builder_.floor();
        builder_.push(std::move(tag), std::move(attributes));
        builder_.setFloor(builder_.depth());  // HTML end tags must not close Markdown containers
        frames.push_back({index, doc_.blocks[index].firstChild, depth, floor, tight});
    }

    void enterList(std::vector<Frame>& frames, uint32_t index) {
        const Block& list = doc_.blocks[index];
        std::vector<Attribute> attributes;
        if (list.ordered && list.number != 1) attributes.push_back({"start", std::to_wstring(list.number)});
        enter(frames, index, list.ordered ? "ol" : "ul", std::move(attributes), list.tight);
    }

    // A task list item starts with "[ ]" or "[x]", a space and more text; returns how much of the first paragraph the
    // marker takes.
    [[nodiscard]] size_t taskMarker(const Block& item, bool& checked) const noexcept {
        if (item.firstChild == 0 || doc_.blocks[item.firstChild].kind != BlockKind::paragraph) return 0;
        const std::wstring_view text = doc_.text(doc_.blocks[item.firstChild]);
        if (text.size() < 4 || text[0] != L'[' || text[2] != L']' || !isLineSpace(text[3])) return 0;
        const wchar_t mark = text[1];
        if (mark != L' ' && mark != L'x' && mark != L'X') return 0;
        size_t i = 3;
        while (i < text.size() && isLineSpace(text[i])) ++i;
        if (i >= text.size()) return 0;
        checked = mark != L' ';
        return i;
    }

    void enterItem(std::vector<Frame>& frames, uint32_t index, bool tight) {
        const Block& item = doc_.blocks[index];
        bool checked = false;
        const size_t marker = taskMarker(item, checked);
        std::vector<Attribute> attributes;
        if (marker != 0) attributes.push_back({"class", L"task-list-item"});
        enter(frames, index, "li", std::move(attributes), tight);
        if (marker == 0) return;
        std::vector<Attribute> box{{"type", L"checkbox"}};
        if (checked) box.push_back({"checked", L""});
        box.push_back({"disabled", L""});
        builder_.leaf("input", std::move(box));
        taskParagraph_ = item.firstChild;
        taskMarker_ = marker;
    }

    void paragraph(uint32_t index, bool tight) {
        std::wstring_view text = doc_.text(doc_.blocks[index]);
        if (index == taskParagraph_) text.remove_prefix(taskMarker_);
        text = trimBlank(text);
        if (tight) {
            inlines_.emit(text);
            return;
        }
        builder_.push("p");
        inlines_.emit(text);
        builder_.pop();
    }

    // A heading gets the id that GitHub gives it, unique within the document.
    std::wstring uniqueSlug(std::wstring slug) {
        const std::wstring base = slug;
        const auto found = slugs_.find(slug);
        if (found != slugs_.end()) {
            uint32_t& count = found->second;
            do {
                slug = base + L'-' + std::to_wstring(++count);
            } while (slugs_.contains(slug));
        }
        slugs_.emplace(slug, 0);
        return slug;
    }

    void heading(const Block& block) {
        Node* node = builder_.push(std::format("h{}", static_cast<int>(block.level)));
        plain_.clear();
        inlines_.emit(trimBlank(doc_.text(block)), &plain_);
        builder_.pop();
        if (node == nullptr) return;
        std::wstring slug = headingSlug(plain_);
        if (!slug.empty()) node->attributes.push_back({"id", uniqueSlug(std::move(slug))});
    }

    void codeBlock(const Block& block) {
        std::wstring_view text = doc_.text(block);
        if (block.fenced) {
            if (text.ends_with(L'\n')) text.remove_suffix(1);
        } else {
            // indented code ends with its last line that has content
            const size_t last = text.find_last_not_of(L" \t\n");
            if (last == npos) {
                text = {};
            } else {
                const size_t lineEnd = text.find(L'\n', last);
                text = text.substr(0, lineEnd == npos ? text.size() : lineEnd);
            }
        }
        std::vector<Attribute> attributes;
        if (block.fenced) {
            std::wstring info = unescapeString(trimBlank(doc_.info(block)));
            const size_t word = info.find_first_of(L" \t\n");
            if (word != npos) info.resize(word);
            if (info.size() > kMaxNameLength) info.resize(kMaxNameLength);
            if (!info.empty()) attributes.push_back({"class", L"language-" + info});
        }
        builder_.push("pre");
        builder_.push("code", std::move(attributes));
        builder_.addText(text);
        builder_.pop();
        builder_.pop();
    }

    void htmlBlock(const Block& block) {
        const std::wstring_view text = trimBlank(doc_.text(block));
        if (!text.empty()) runHtml(text, builder_);
    }

    void table(const Block& block) {
        const std::vector<Align>& aligns = doc_.tables[block.tableIndex];
        const std::wstring_view text = doc_.text(block);
        const size_t depth = builder_.depth();
        builder_.push("table");
        bool header = true;
        bool body = false;
        for (size_t pos = 0; pos < text.size() && !builder_.full();) {
            size_t end = text.find(L'\n', pos);
            if (end == npos) end = text.size();
            const std::wstring_view row = text.substr(pos, end - pos);
            pos = end + 1;
            if (header) {
                builder_.push("thead");
            } else if (!body) {
                builder_.push("tbody");
                body = true;
            }
            tableRow(row, aligns, header);
            if (header) {
                builder_.pop();
                header = false;
            }
        }
        builder_.popTo(depth);
    }

    // Cells beyond the header width are dropped and missing ones are empty.
    void tableRow(std::wstring_view row, const std::vector<Align>& aligns, bool header) {
        splitTableRow(row, aligns.size(), cells_);
        builder_.push("tr");
        for (size_t column = 0; column < aligns.size() && !builder_.full(); ++column) {
            std::vector<Attribute> attributes;
            switch (aligns[column]) {
            case Align::left: attributes.push_back({"align", L"left"}); break;
            case Align::center: attributes.push_back({"align", L"center"}); break;
            case Align::right: attributes.push_back({"align", L"right"}); break;
            case Align::none: break;
            }
            builder_.push(header ? "th" : "td", std::move(attributes));
            if (column < cells_.size()) {
                cellText(row.substr(cells_[column].first, cells_[column].second - cells_[column].first));
                inlines_.emit(cellText_);
            }
            builder_.pop();
        }
        builder_.pop();
    }

    // An escaped pipe is a pipe inside the cell; other escapes are left to the inline parser.
    void cellText(std::wstring_view cell) {
        cellText_.clear();
        for (size_t i = 0; i < cell.size(); ++i) {
            if (cell[i] == L'\\' && i + 1 < cell.size() && isAsciiPunctuation(cell[i + 1])) {
                if (cell[i + 1] != L'|') cellText_.push_back(L'\\');
                cellText_.push_back(cell[i + 1]);
                ++i;
            } else {
                cellText_.push_back(cell[i]);
            }
        }
    }

    const MdDocument& doc_;
    TreeBuilder& builder_;
    InlineEmitter inlines_;
    std::wstring plain_;
    std::wstring cellText_;
    std::vector<CellRange> cells_;
    std::unordered_map<std::wstring, uint32_t> slugs_;
    uint32_t taskParagraph_{};  // the paragraph whose leading "[ ]" or "[x]" became a checkbox
    size_t taskMarker_{};
};

// The title of a Markdown document without front matter title: the first h1, else the first heading, that has text.
void chooseTitle(Tree& tree) {
    if (!tree.title.empty() || !tree.root) return;
    struct Step {
        const Node* node;
        size_t next;
    };
    std::wstring fallback;
    std::vector<Step> stack{{tree.root.get(), 0}};
    while (!stack.empty()) {
        Step& top = stack.back();
        if (top.next >= top.node->children.size()) {
            stack.pop_back();
            continue;
        }
        const Node* child = top.node->children[top.next++].get();
        if (child->isText()) continue;
        if (child->tag.size() == 2 && child->tag[0] == 'h' && child->tag[1] >= '1' && child->tag[1] <= '6') {
            std::wstring text;
            std::vector<const Node*> pending{child};
            while (!pending.empty()) {
                const Node* node = pending.back();
                pending.pop_back();
                if (node->isText()) {
                    text += node->text;
                    continue;
                }
                for (size_t i = node->children.size(); i-- > 0;) pending.push_back(node->children[i].get());
            }
            text = collapseSpace(text);
            if (text.empty()) continue;
            if (child->tag[1] == '1') {
                tree.title = std::move(text);
                return;
            }
            if (fallback.empty()) fallback = std::move(text);
            continue;
        }
        stack.push_back({child, 0});
    }
    tree.title = std::move(fallback);
}

void buildMarkdown(std::wstring_view source, TreeBuilder& builder) {
    if (const auto front = findFrontMatter(source)) {
        builder.push("pre");
        builder.push("code", {Attribute{"class", L"language-yaml"}});
        builder.addText(front->yaml);
        builder.pop();
        builder.pop();
        if (std::wstring title = frontMatterTitle(front->yaml); !title.empty()) builder.setTitleOnce(std::move(title));
        source.remove_prefix(front->end);
    }
    MdDocument doc;
    parseBlocks(source, doc);
    if (doc.truncated) builder.markTruncated();
    Emitter(doc, builder).run();
}
}  // namespace
}  // namespace eve::rich::detail

namespace eve::rich {
Result<Tree> parseMarkdown(Bytes bytes) {
    try {
        Tree tree;
        tree.root = makeElement("#document");
        bool truncated = false;
        const std::wstring source = detail::decodeInput(bytes, false, truncated);
        tree.truncated = truncated;
        {
            detail::TreeBuilder builder(tree);
            detail::buildMarkdown(source, builder);
        }
        detail::chooseTitle(tree);
        return tree;
    } catch (const std::bad_alloc&) {
        return fail("Markdown parser: out of memory");
    } catch (const std::exception& e) {
        return fail(std::format("Markdown parser: {}", e.what()));
    }
}
}  // namespace eve::rich
