#pragma once
#include "rich_parse.h"

#include <unordered_map>

// Markdown internals shared by rich_md.cpp (block structure) and rich_parse_md_inline.cpp (inline content).
namespace eve::rich::detail {
[[nodiscard]] constexpr bool isAsciiPunctuation(wchar_t c) noexcept {
    return (c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40) || (c >= 0x5B && c <= 0x60) || (c >= 0x7B && c <= 0x7E);
}
// CommonMark 0.31: Unicode whitespace is Zs plus tab, line feed, form feed and carriage return; Unicode punctuation is
// every character of the general categories P and S.
[[nodiscard]] bool isUnicodeWhitespace(char32_t c) noexcept;
[[nodiscard]] bool isUnicodePunctuation(char32_t c) noexcept;

[[nodiscard]] constexpr bool isSpaceOrTab(wchar_t c) noexcept { return c == L' ' || c == L'\t'; }

// Lower-cases with the invariant locale (ASCII takes a fast path).
[[nodiscard]] std::wstring toLowerInvariant(std::wstring_view s);
// Case-folds a link label (without its brackets) and collapses its whitespace, so that labels compare as they must.
[[nodiscard]] std::wstring normalizeLabel(std::wstring_view label);
// Removes backslash escapes and decodes character references (link destinations, titles, the info string).
[[nodiscard]] std::wstring unescapeString(std::wstring_view text);

inline constexpr size_t kMaxLinkLabel = 999;  // characters between the brackets of a link label

// Scanners for the parts of links. Each starts at s[pos] and returns the position after the construct or npos; the
// scanned content (without its delimiters) is s.substr(begin, end - begin).
// A link label: '[' up to ']' with at most kMaxLinkLabel characters and no unescaped bracket.
[[nodiscard]] size_t scanLinkLabel(std::wstring_view s, size_t pos) noexcept;
// A link destination: '<...>' or a run of characters without spaces and controls and with balanced parentheses.
[[nodiscard]] size_t scanLinkDestination(std::wstring_view s, size_t pos, size_t& begin, size_t& end,
                                         bool allowEmpty) noexcept;
// A link title in double quotes, single quotes or parentheses.
[[nodiscard]] size_t scanLinkTitle(std::wstring_view s, size_t pos, size_t& begin, size_t& end) noexcept;
// Skips spaces and tabs, at most one line end and the spaces and tabs after it.
[[nodiscard]] size_t skipSpacesAndNewline(std::wstring_view s, size_t pos) noexcept;

struct LinkTarget {
    std::wstring destination;
    std::wstring title;
    bool hasTitle{};
};

class ReferenceMap {
public:
    // The first definition of a label wins; definitions beyond the limit are ignored.
    void add(std::wstring_view label, LinkTarget target);
    [[nodiscard]] const LinkTarget* find(std::wstring_view label) const;
    [[nodiscard]] bool empty() const noexcept { return map_.empty(); }

private:
    std::unordered_map<std::wstring, LinkTarget> map_;
};

// Parses a link reference definition at the start of `text` and records it. Returns the number of characters consumed,
// including the line end, or 0 when `text` does not start with a definition.
size_t parseReferenceDefinition(std::wstring_view text, ReferenceMap& refs);

// What an inline scan learned about constructs that cannot end, so that a hostile input cannot make each failure cost
// a scan of the rest of the text.
struct HtmlFailCache {
    bool noCommentEnd{};
    bool noInstructionEnd{};
    bool noCdataEnd{};
    bool noDeclarationEnd{};
};
// The end of the CommonMark open or closing tag that starts at s[pos] == '<', or npos.
[[nodiscard]] size_t matchHtmlTag(std::wstring_view s, size_t pos) noexcept;
// The end of the comment, processing instruction, declaration or CDATA section that starts at s[pos] == '<', or npos.
[[nodiscard]] size_t matchHtmlSpecial(std::wstring_view s, size_t pos, HtmlFailCache* cache = nullptr) noexcept;

// Parses the inline content of one block (emphasis, links, code spans, raw HTML, ...) and emits it as children of the
// builder's current element. Everything that is not closed stays text; every loop is linear or bounded.
class InlineEmitter {
public:
    InlineEmitter(TreeBuilder& builder, const ReferenceMap& references);
    ~InlineEmitter();
    InlineEmitter(const InlineEmitter&) = delete;
    InlineEmitter& operator=(const InlineEmitter&) = delete;

    // `text` is trimmed and has LF line ends. `plain`, when given, receives the text content without markup.
    void emit(std::wstring_view text, std::wstring* plain = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
