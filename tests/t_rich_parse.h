#pragma once
#include "harness.h"
#include "rich_dom.h"

// Helpers of the rich parser tests (t_rich_parse_*.cpp): the parsed tree is serialized as compact markup, so that an
// expectation reads like the document it describes.
namespace tests::richparse {
using eve::rich::Node;
using eve::rich::Tree;

inline std::string utf8(std::wstring_view text) {
    if (text.empty()) return {};
    std::string out(text.size() * 3, '\0');
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(),
                                      static_cast<int>(out.size()), nullptr, nullptr);
    out.resize(static_cast<size_t>(std::max(n, 0)));
    return out;
}

inline bool isVoidName(std::string_view name) {
    static constexpr std::string_view names[] = {"area", "base", "br",   "col",   "embed", "hr",    "img",
                                                 "input", "link", "meta", "param", "source", "track", "wbr"};
    return std::ranges::find(names, name) != std::end(names);
}

inline void escape(std::string& out, std::string_view text, bool attribute) {
    for (const char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"' && attribute) out += "&quot;";
        else out += c;
    }
}

inline void write(std::string& out, const Node& node) {
    if (node.isText()) {
        escape(out, utf8(node.text), false);
        return;
    }
    out += '<' + node.tag;
    for (const auto& a : node.attributes) {
        out += ' ' + a.name + "=\"";
        escape(out, utf8(a.value), true);
        out += '"';
    }
    out += '>';
    if (isVoidName(node.tag)) return;
    for (const auto& child : node.children) write(out, *child);
    out += "</" + node.tag + '>';
}

// The children of the document node as markup; void elements have no end tag.
inline std::string toHtml(const Tree& tree) {
    CHECK(tree.root && tree.root->tag == "#document");
    std::string out;
    for (const auto& child : tree.root->children) write(out, *child);
    return out;
}

inline Tree parseHtmlTree(std::string_view source) { return take(eve::rich::parseHtml(bytes(source))); }
inline Tree parseMarkdownTree(std::string_view source) { return take(eve::rich::parseMarkdown(bytes(source))); }
inline std::string html(std::string_view source) { return toHtml(parseHtmlTree(source)); }
inline std::string md(std::string_view source) { return toHtml(parseMarkdownTree(source)); }

inline void appendText(std::wstring& out, const Node& node) {
    if (node.isText()) out += node.text;
    for (const auto& child : node.children) appendText(out, *child);
}
// All text of the tree in document order.
inline std::wstring textOf(const Tree& tree) {
    std::wstring out;
    appendText(out, *tree.root);
    return out;
}

// What every parse result must satisfy, whatever the input was.
struct Shape {
    size_t nodes{};
    size_t depth{};
    bool valid = true;
};
inline void measure(const Node& node, size_t depth, Shape& shape) {
    ++shape.nodes;
    shape.depth = std::max(shape.depth, depth);
    if (node.isText()) {
        if (!node.children.empty() || node.text.empty()) shape.valid = false;
        const wchar_t* text = node.text.data();
        const size_t size = node.text.size();
        for (size_t i = 0; i < size; ++i) {
            const wchar_t c = text[i];
            if (c == L'\0') shape.valid = false;
            if (c >= 0xD800 && c <= 0xDBFF && !(i + 1 < size && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF))
                shape.valid = false;
            if (c >= 0xDC00 && c <= 0xDFFF && !(i > 0 && text[i - 1] >= 0xD800 && text[i - 1] <= 0xDBFF))
                shape.valid = false;
        }
        return;
    }
    if (node.tag.empty()) shape.valid = false;
    for (const auto& a : node.attributes)
        if (a.name.empty()) shape.valid = false;
    for (const auto& child : node.children) {
        if (!child) {
            shape.valid = false;
            continue;
        }
        measure(*child, depth + 1, shape);
    }
}
inline Shape shapeOf(const Tree& tree) {
    Shape shape;
    CHECK(tree.root && tree.root->tag == "#document");
    for (const auto& child : tree.root->children) measure(*child, 1, shape);
    return shape;
}

// Runs `parse` and fails when it takes longer than `limit`, which catches quadratic behaviour without being flaky on a
// loaded machine or in a Debug build. Only the parse is timed, not the validation of its result.
template <class Fn>
Tree within(std::chrono::milliseconds limit, Fn&& parse) {
    const auto start = std::chrono::steady_clock::now();
    Tree tree = parse();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed < limit);
    return tree;
}
}
