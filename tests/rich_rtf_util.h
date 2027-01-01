#pragma once
#include "harness.h"
#include "rich_rtf.h"

// Helpers of the RTF reader tests (t_rich_rtf*.cpp): the tree as HTML text, so that expectations are plain strings, and
// a few lookups. Non-ASCII characters are written as &#xHEX; and the no-break space as &nbsp;.
namespace rtftest {
using eve::rich::Node;
using eve::rich::Tree;

inline std::string escape(std::wstring_view text, bool attribute = false) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        unsigned c = text[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (text[i + 1] - 0xDC00u);
            ++i;
        }
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += attribute ? "&quot;" : "\""; break;
        case 0xA0: out += "&nbsp;"; break;
        default:
            if (c < 0x20 || c >= 0x7F) out += std::format("&#x{:X};", c);
            else out += static_cast<char>(c);
        }
    }
    return out;
}

inline void write(const Node& node, std::string& out) {
    if (node.isText()) {
        out += escape(node.text);
        return;
    }
    if (node.tag == "#document") {
        for (const auto& child : node.children) write(*child, out);
        return;
    }
    out += '<' + node.tag;
    for (const auto& attribute : node.attributes) out += std::format(" {}=\"{}\"", attribute.name, escape(attribute.value, true));
    out += '>';
    if (node.tag == "br" || node.tag == "hr" || node.tag == "img") return;
    for (const auto& child : node.children) write(*child, out);
    out += "</" + node.tag + '>';
}
inline std::string html(const Node& node) {
    std::string out;
    write(node, out);
    return out;
}
inline std::string html(const Tree& tree) { return html(*tree.root); }

inline Tree parse(std::string_view rtf) { return tests::take(eve::rich::parseRtf(tests::bytes(rtf))); }
inline std::string render(std::string_view rtf) { return html(parse(rtf)); }

inline bool has(std::string_view haystack, std::string_view needle) { return haystack.contains(needle); }

// Compares two strings and reports both when they differ (CHECK only shows the expression).
inline void same(std::string_view actual, std::string_view expected, int line) {
    if (actual != expected) throw std::runtime_error(std::format("line {}:\n  got:      {}\n  expected: {}", line, actual, expected));
}
#define SAME(actual, expected) ::rtftest::same((actual), (expected), __LINE__)
// The same for a substring that must be there.
inline void contains(std::string_view actual, std::string_view needle, int line) {
    if (!actual.contains(needle)) throw std::runtime_error(std::format("line {}:\n  missing:  {}\n  in:       {}", line, needle, actual));
}
#define CONTAINS(actual, needle) ::rtftest::contains((actual), (needle), __LINE__)
inline void lacks(std::string_view actual, std::string_view needle, int line) {
    if (actual.contains(needle)) throw std::runtime_error(std::format("line {}:\n  unexpected: {}\n  in:         {}", line, needle, actual));
}
#define LACKS(actual, needle) ::rtftest::lacks((actual), (needle), __LINE__)

// The elements called `tag`, in document order.
inline std::vector<const Node*> find(const Node& root, std::string_view tag) {
    std::vector<const Node*> found, stack{&root};
    while (!stack.empty()) {
        const Node* node = stack.back();
        stack.pop_back();
        if (!node->isText() && node->tag == tag) found.push_back(node);
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it) stack.push_back(it->get());
    }
    return found;
}
inline std::vector<const Node*> find(const Tree& tree, std::string_view tag) { return find(*tree.root, tag); }

// All the text of the node: a newline ends a paragraph, a line break and a row, a tab ends a cell, an <hr> is "---".
inline void collect(const Node& node, std::wstring& out) {
    if (node.isText()) {
        out += node.text;
        return;
    }
    if (node.tag == "br") {
        out += L'\n';
        return;
    }
    if (node.tag == "hr") {
        out += L"---\n";
        return;
    }
    if (node.tag == "p" && node.children.size() == 1 && !node.children[0]->isText() && node.children[0]->tag == "br") {
        out += L'\n';   // an empty paragraph
        return;
    }
    for (const auto& child : node.children) collect(*child, out);
    if (node.tag == "p" || node.tag == "tr") out += L'\n';
    else if (node.tag == "td" || node.tag == "th") out += L'\t';
}
inline std::wstring plain(const Node& node) {
    std::wstring out;
    collect(node, out);
    return out;
}
inline std::wstring plain(const Tree& tree) { return plain(*tree.root); }
// The text of the tree on one line: "|" ends a paragraph, a line break, a row; non-ASCII characters are &#xHEX;.
inline std::string text(const Tree& tree) {
    std::wstring all = plain(tree);
    std::ranges::replace(all, L'\n', L'|');
    return escape(all);
}
inline std::string text(std::string_view rtf) { return text(parse(rtf)); }

// The number of nodes (elements and text) under the node, itself included.
inline size_t count(const Node& root) {
    size_t total = 0;
    std::vector<const Node*> stack{&root};
    while (!stack.empty()) {
        const Node* node = stack.back();
        stack.pop_back();
        ++total;
        for (const auto& child : node->children) stack.push_back(child.get());
    }
    return total;
}
inline size_t depth(const Node& root) {
    size_t deepest = 0;
    std::vector<std::pair<const Node*, size_t>> stack{{&root, 1}};
    while (!stack.empty()) {
        const auto [node, level] = stack.back();
        stack.pop_back();
        deepest = std::max(deepest, level);
        for (const auto& child : node->children) stack.emplace_back(child.get(), level + 1);
    }
    return deepest;
}

// A minimal document around `body`: the header most writers emit.
inline std::string doc(std::string_view body, std::string_view header = "") {
    return std::format("{{\\rtf1\\ansi\\ansicpg1252\\deff0{{\\fonttbl{{\\f0\\fnil Arial;}}}}{}\n{}}}", header, body);
}
}
