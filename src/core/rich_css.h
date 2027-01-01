#pragma once
#include "rich_dom.h"
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// CSS subset shared by the rich document renderer: values (colours, lengths, calc()), the style sheet parser
// (rules, selectors, @media) and selector matching. Pure text in, plain data out: no DirectWrite, no I/O.
namespace eve::rich::css {
using Argb = uint32_t;   // 0xAARRGGBB, alpha not premultiplied

struct Length {
    float px{};
    float pct{};         // percent, resolved by the caller against the containing block
    bool valid{};
};
struct UnitContext {
    float fontSize{13};
    float rootFontSize{13};
    float viewportWidth{800}, viewportHeight{600};
    float percentBase{};   // px that 100% stands for inside min()/max()/clamp(); 0 keeps mixed arguments symbolic
};

[[nodiscard]] std::wstring_view trim(std::wstring_view text) noexcept;
[[nodiscard]] std::wstring lower(std::wstring_view text);
[[nodiscard]] std::string lowerAscii(std::wstring_view text);
[[nodiscard]] bool equalsNoCase(std::wstring_view a, std::string_view b) noexcept;
[[nodiscard]] bool startsWithNoCase(std::wstring_view a, std::string_view b) noexcept;
// Top-level tokens: outside parentheses, brackets and strings.
[[nodiscard]] std::vector<std::wstring_view> splitTop(std::wstring_view text, wchar_t separator, size_t limit = 256);
[[nodiscard]] std::vector<std::wstring_view> splitSpace(std::wstring_view text, size_t limit = 256);

// `dark` resolves light-dark(); currentcolor and unknown text give nullopt.
[[nodiscard]] std::optional<Argb> parseColor(std::wstring_view text, bool dark = false);
[[nodiscard]] Length parseLength(std::wstring_view text, const UnitContext& context);
[[nodiscard]] std::optional<float> parseNumber(std::wstring_view text) noexcept;
// Parses a leading number and reports how many characters it used.
[[nodiscard]] std::optional<float> scanNumber(std::wstring_view text, size_t& used) noexcept;

struct Declaration {
    std::string property;    // lower-case (custom properties keep their case)
    std::wstring value;      // trimmed, without !important
    bool important{};
};
[[nodiscard]] std::vector<Declaration> parseDeclarations(std::wstring_view text);

struct Media {
    float width{800}, height{600};   // CSS px
    bool dark{};
};
[[nodiscard]] bool mediaMatches(std::wstring_view query, const Media& media);

struct Selector;
struct AttributeTest {
    std::string name;
    wchar_t op{};            // 0 = exists, '=', '~', '|', '^', '$', '*'
    std::wstring value;
    bool insensitive{};
};
struct Pseudo {
    enum class Kind : uint8_t {
        firstChild, lastChild, onlyChild, nthChild, nthLastChild, firstOfType, lastOfType, onlyOfType, nthOfType,
        nthLastOfType, root, empty, checked, disabled, enabled, anyLink, negation, matchesAny, never
    } kind{Kind::never};
    int a{}, b{};            // an+b of the nth-* forms
    std::vector<Selector> list;
};
struct Compound {
    std::string tag;                        // empty or "*" matches any element
    std::wstring id;
    std::vector<std::wstring> classes;
    std::vector<AttributeTest> attributes;
    std::vector<Pseudo> pseudos;
    char combinator{};                      // relation to the compound on the left: ' ' '>' '+' '~'; 0 for the first
};
struct Selector {
    std::vector<Compound> compounds;        // left to right
    uint32_t specificity{};                 // a << 16 | b << 8 | c
};

// One element of the document, flattened so selectors can walk to parents and previous siblings.
struct ElementView {
    const Node* node{};
    int32_t parent{-1}, prev{-1}, next{-1}, firstChild{-1};
    uint32_t position{1};    // 1-based among the parent's elements
    uint32_t ofType{1};      // 1-based among the parent's elements with the same tag
    uint32_t siblings{1};    // number of elements in the parent
    bool hasContent{};       // any child element or non-empty text
};
[[nodiscard]] bool matches(const Selector& selector, int32_t element, const std::vector<ElementView>& views);
[[nodiscard]] std::vector<ElementView> flatten(const Node& root, size_t limit);

enum class Origin : uint8_t { agent, hint, author, inlineStyle };
struct Rule {
    std::vector<Declaration> declarations;
};
struct IndexedSelector {
    Selector selector;
    uint32_t rule{};
    uint32_t order{};
    Origin origin{};
};
struct Match {
    const Declaration* declaration{};
    uint64_t key{};          // important | origin | specificity | source order: sort ascending to cascade
};

class Sheet {
public:
    // Parses `text` and appends its rules. `origin` orders the cascade; at most 256 KiB-ish of rules per sheet.
    void parse(std::wstring_view text, const Media& media, Origin origin);
    // Appends the declarations of every rule that matches `element`, stopping once `out` holds `limit` entries (rules are
    // taken whole) or the element has used up its selector-matching allowance.
    void collect(int32_t element, const std::vector<ElementView>& views, std::vector<Match>& out, size_t limit = SIZE_MAX) const;
    [[nodiscard]] size_t rules() const noexcept { return rules_.size(); }
private:
    void parseBlock(std::wstring_view text, const Media& media, Origin origin, int depth);
    void addRule(std::wstring_view selectors, std::wstring_view body, Origin origin);
    std::vector<Rule> rules_;
    std::vector<IndexedSelector> selectors_;
    std::unordered_map<std::string, std::vector<uint32_t>> byTag_, byClass_, byId_;
    std::vector<uint32_t> any_;
    uint32_t order_{};
};

// var(--name[, fallback]) substitution; nullopt when a variable is missing without fallback or the text is too deep/long.
using VarMap = std::unordered_map<std::string, std::wstring>;
[[nodiscard]] std::optional<std::wstring> substituteVars(std::wstring_view value, const VarMap& vars);
[[nodiscard]] bool hasVar(std::wstring_view value) noexcept;

inline constexpr size_t kMaxSheetChars = 512 * 1024;
inline constexpr size_t kMaxSelectors = 40'000;
inline constexpr size_t kMaxMatches = 2048;   // declarations the author rules may apply to one element
}
