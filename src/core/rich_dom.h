#pragma once
#include "core.h"

// Shared vocabulary of the rich document viewer (RichDocumentHandler: .html .htm .md .markdown).
//
//   parsers   rich_html.cpp, rich_md.cpp       bytes        -> Tree
//   renderer  rich_*.cpp (style, layout, paint) Tree        -> PreviewPage / Bitmap, in rich_doc.cpp
//
// The tree uses HTML element names and attributes for both formats, so the renderer only knows HTML.
// Nothing here ever runs script, loads a URL or touches the file system.
namespace eve::rich {
struct Attribute {
    std::string name;     // lower-case
    std::wstring value;   // character references already decoded
};
struct Node;
using NodePtr = std::unique_ptr<Node>;
struct Node {
    enum class Kind : uint8_t { element, text };
    Kind kind{Kind::element};
    std::string tag;                    // elements: lower-case name; the document node is "#document"
    std::wstring text;                  // text nodes: decoded character data, whitespace NOT collapsed
    std::vector<Attribute> attributes;  // elements only
    std::vector<NodePtr> children;

    [[nodiscard]] bool isText() const noexcept { return kind == Kind::text; }
    [[nodiscard]] const std::wstring* attribute(std::string_view name) const noexcept {
        for (const auto& a : attributes)
            if (a.name == name) return &a.value;
        return nullptr;
    }
    // Appends a child and returns it, so a tree can be built by chaining.
    Node& add(NodePtr child) {
        children.push_back(std::move(child));
        return *children.back();
    }
};
[[nodiscard]] inline NodePtr makeText(std::wstring text) {
    auto node = std::make_unique<Node>();
    node->kind = Node::Kind::text;
    node->text = std::move(text);
    return node;
}
[[nodiscard]] inline NodePtr makeElement(std::string tag, std::vector<Attribute> attributes = {}) {
    auto node = std::make_unique<Node>();
    node->tag = std::move(tag);
    node->attributes = std::move(attributes);
    return node;
}

struct Tree {
    NodePtr root;          // tag "#document"; its children are the top-level nodes
    std::wstring title;    // <title> for HTML, the first heading for Markdown; empty when there is none
    bool truncated{};      // the input was longer than kMaxInput and the tail was ignored
};

// Limits every parser obeys, so a hostile or huge file can only cost bounded time and memory.
inline constexpr size_t kMaxInput = 2 * MiB;      // bytes parsed; the rest is ignored and Tree::truncated is set
inline constexpr size_t kMaxNodes = 200'000;      // elements + text nodes; extra input is dropped
inline constexpr size_t kMaxDepth = 256;          // nesting deeper than this is flattened into the deepest element

// Tolerant HTML parser (rich_html.cpp). Input is UTF-8 (BOM allowed), UTF-16 with a BOM, or a legacy 8-bit text
// announced by <meta charset>/<meta http-equiv>; undecodable bytes fall back to Windows-1252. Unclosed and stray tags
// are repaired the way browsers do it (implied end tags for p, li, dt, dd, tr, td, th, option; void elements such as
// br, hr, img, input, meta, link). Comments, doctypes and processing instructions are dropped. The content of
// <script> and <style> is kept as ONE text child (the renderer reads <style> and ignores <script>); <textarea> and
// <title> keep their text verbatim. Character references (&amp; &#169; &#x1F600; and the common named ones) are decoded.
[[nodiscard]] Result<Tree> parseHtml(Bytes bytes);

// GitHub-flavoured Markdown (rich_md.cpp): CommonMark plus tables, task lists, strikethrough, autolinks and fenced
// code. Emitted elements: h1-h6, p, blockquote, ul, ol (attribute start), li, pre > code (attribute class
// "language-<info>"), hr, table > thead/tbody > tr > th/td (attribute align = left|center|right), a (href, title),
// img (src, alt, title), em, strong, del, code, br, input (type=checkbox, checked, disabled; first child of a task
// list's li, whose class is "task-list-item"). A leading YAML front matter block becomes a pre > code with class
// "language-yaml". Raw HTML in the Markdown (block or inline, for example <div align="center">, <img>, <details>, <br>,
// <kbd>, <sup>, comments) becomes the corresponding elements, and the Markdown between an opening and its closing
// block tag ends up inside that element, as on GitHub.
[[nodiscard]] Result<Tree> parseMarkdown(Bytes bytes);

// Decodes character references in `text`; an unknown or malformed reference is kept as written.
[[nodiscard]] std::wstring decodeEntities(std::wstring_view text);
}
