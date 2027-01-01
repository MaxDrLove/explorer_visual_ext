#pragma once
#include "rich_dom.h"

// Private helpers shared by the HTML and Markdown parsers (rich_html.cpp, rich_md.cpp, rich_parse_*.cpp). Nothing here
// is part of the contract with the renderer; that lives in rich_dom.h.
namespace eve::rich::detail {
inline constexpr size_t kMaxAttributes = 128;            // per element; further attributes are ignored
inline constexpr size_t kMaxAttributeValue = 64 * 1024;  // characters; longer values are cut
inline constexpr size_t kMaxNameLength = 64;             // tag and attribute names
inline constexpr size_t kMaxTextNode = 1024 * 1024;      // UTF-16 units; a longer run is split (script and style stay whole)
inline constexpr size_t npos = std::wstring_view::npos;

[[nodiscard]] constexpr bool isAsciiAlpha(wchar_t c) noexcept { return (c | 0x20) >= L'a' && (c | 0x20) <= L'z'; }
[[nodiscard]] constexpr bool isAsciiDigit(wchar_t c) noexcept { return c >= L'0' && c <= L'9'; }
[[nodiscard]] constexpr bool isAsciiAlnum(wchar_t c) noexcept { return isAsciiAlpha(c) || isAsciiDigit(c); }
[[nodiscard]] constexpr wchar_t asciiLower(wchar_t c) noexcept { return c >= L'A' && c <= L'Z' ? c + 32 : c; }
// The HTML whitespace set: space, tab, line feed, form feed, carriage return.
[[nodiscard]] constexpr bool isHtmlSpace(wchar_t c) noexcept {
    return c == L' ' || c == L'\t' || c == L'\n' || c == L'\f' || c == L'\r';
}
[[nodiscard]] constexpr bool isHighSurrogate(wchar_t c) noexcept { return c >= 0xD800 && c <= 0xDBFF; }
[[nodiscard]] constexpr bool isLowSurrogate(wchar_t c) noexcept { return c >= 0xDC00 && c <= 0xDFFF; }

// Lower-cases ASCII letters and narrows to UTF-8 (tag and attribute names).
[[nodiscard]] std::string toNarrowLower(std::wstring_view text);
// Collapses runs of whitespace into single spaces and trims both ends.
[[nodiscard]] std::wstring collapseSpace(std::wstring_view text);

// The Windows-1252 characters for the bytes 0x80..0x9F; the five undefined ones map to the C1 controls as in browsers.
inline constexpr char16_t kWindows1252[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
    0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};

// --- character references (rich_parse_entities.cpp) ----------------------------------------------------------------
enum class RefMode : uint8_t {
    text,       // HTML text: legacy names without a semicolon (&amp &copy) are decoded
    attribute,  // HTML attribute value: such a name followed by '=' or an alphanumeric stays literal
    strict,     // Markdown: only semicolon-terminated references, with the CommonMark digit limits
};
void appendCodePoint(std::wstring& out, char32_t cp);
// s[pos] must be '&'. On success appends the decoded text to `out` and returns the characters consumed, else 0.
size_t matchReference(std::wstring_view s, size_t pos, RefMode mode, std::wstring& out);
[[nodiscard]] std::wstring decodeReferences(std::wstring_view text, RefMode mode);

// --- input decoding (rich_html.cpp) ---------------------------------------------------------------------------------
// Bytes -> UTF-16 with LF line ends and without NUL or lone surrogates. Input longer than kMaxInput is cut and
// `truncated` is set. `html` enables the detection of BOM-less UTF-16 and of <meta charset>.
[[nodiscard]] std::wstring decodeInput(Bytes bytes, bool html, bool& truncated);

// --- HTML tokenizer and tree builder (rich_html.cpp, rich_parse_builder.cpp) -----------------------------------------
struct TagToken {
    std::string name;  // lower-case
    std::vector<Attribute> attributes;
    bool end{};
    bool selfClosing{};
    bool eof{};  // the input ended inside the tag, so the tag is dropped
};
// Scans the tag that starts at s[pos] == '<'. Returns the position after its '>' (s.size() with `eof` set when the
// input ends inside the tag) or npos when the '<' does not start a tag. Attributes are collected only when
// `keepAttributes`; at most kMaxAttributes are kept and the first of duplicate names wins.
size_t scanTag(std::wstring_view s, size_t pos, TagToken& tag, bool keepAttributes = true);
[[nodiscard]] bool isVoidTag(std::string_view name) noexcept;
struct TagInfo;  // the element table of rich_parse_builder.cpp

// What the tokenizer must read after a start tag.
enum class Raw : uint8_t {
    none,
    rawText,    // <script> <style> <xmp>: verbatim until the end tag
    charData,   // <textarea> <title>: character references decoded, no child elements
    plaintext,  // <plaintext>: the rest of the input
};

// Builds the tree from HTML tokens the way browsers repair markup, and offers plain push/pop primitives that the
// Markdown emitter uses. `floor` protects everything below it: HTML end tags and implied end tags never close an
// element that sits under the floor (a Markdown container).
class TreeBuilder {
public:
    explicit TreeBuilder(Tree& tree);
    TreeBuilder(const TreeBuilder&) = delete;
    TreeBuilder& operator=(const TreeBuilder&) = delete;

    // HTML tree construction.
    Raw startTag(TagToken&& tag);
    void endTag(std::string_view name);
    void text(std::wstring&& s);
    void rawContent(std::wstring&& s);  // the text of the raw element that startTag() just returned a Raw for
    [[nodiscard]] std::string_view rawName() const noexcept { return rawName_; }  // the name of that element

    // Primitives for the Markdown emitter, independent of the HTML rules. push() always opens an entry so that push()
    // and pop() stay balanced; beyond the depth or node limit the entry is virtual (push() returns nullptr) and its
    // content flattens into the deepest real element.
    Node* push(std::string tag, std::vector<Attribute> attributes = {});
    void leaf(std::string tag, std::vector<Attribute> attributes = {});
    void addText(std::wstring_view s);
    void pop();
    void popTo(size_t depth);

    [[nodiscard]] size_t depth() const noexcept { return stack_.size(); }
    [[nodiscard]] size_t floor() const noexcept { return floor_; }
    void setFloor(size_t floor) noexcept { floor_ = std::max<size_t>(floor, 1); }
    [[nodiscard]] Node& current() const noexcept { return *stack_.back().node; }
    [[nodiscard]] bool full() const noexcept { return nodes_ >= kMaxNodes; }
    [[nodiscard]] bool inForeign() const noexcept;
    void setTitleOnce(std::wstring title);
    void markTruncated() noexcept { tree_.truncated = true; }

private:
    enum class Mode : uint8_t {
        html,         // an HTML element: the repair rules apply to its content
        foreign,      // inside <svg> or <math>: content is taken as written
        integration,  // <foreignObject> and the like: foreign element, HTML content
    };
    struct Open {
        Node* node;
        const TagInfo* info;
        uint32_t ctx;  // stack index of the nearest table, section, row, cell, caption or colgroup; 0 for none
        Mode mode;
        bool virt;  // stands for a flattened element: `node` is the deepest real one
    };
    enum class Scope : uint8_t { normal, button, listItem, table };

    Node* addElement(std::string&& tag, std::vector<Attribute>&& attributes, Node& parent, size_t index = npos);
    void pushEntry(Node* node, const TagInfo& info, Mode mode, bool virt);
    void popEntry() noexcept;
    void popThrough(size_t index) noexcept;
    [[nodiscard]] size_t findScoped(const TagInfo& target, Scope scope) const noexcept;
    [[nodiscard]] size_t findByName(const TagInfo& info, std::string_view name) const noexcept;
    [[nodiscard]] bool isBarrier(const Open& open, Scope scope) const noexcept;
    [[nodiscard]] bool fosterTarget(Node*& parent, size_t& index) const noexcept;
    void closeParagraph();
    void closeHead();
    void closeListItem(bool definition);
    bool impliedEnds(const TagInfo& tag);
    bool fixTable(const TagInfo& tag, bool& foster);
    Raw insertElement(TagToken&& tag, const TagInfo& info, bool foster);
    Raw insertForeign(TagToken&& tag, const TagInfo& info);
    void insertText(Node& parent, std::wstring&& s, size_t index = npos, bool whole = false);

    Tree& tree_;
    std::vector<Open> stack_;
    std::vector<uint32_t> open_;  // open real elements per TagInfo::id
    size_t floor_{1};
    size_t nodes_{};
    bool skipNewline_{};
    bool titleSet_{};
    Node* rawOwner_{};
    bool rawPushed_{};
    std::string rawName_;
};

// Feeds `src` (decoded, LF line ends) through the tokenizer into `builder`.
void runHtml(std::wstring_view src, TreeBuilder& builder);
}
