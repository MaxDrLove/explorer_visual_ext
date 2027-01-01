#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace eve::syntax {
using View = std::wstring_view;
// link: URLs and e-mail addresses of plain text. muted: punctuation that only structures the text (path separators,
// line continuations).
enum class Kind : uint8_t {
    plain, keyword, type, string, number, comment, function, property, heading, added, removed, link, muted
};
struct Span {
    uint32_t start, length;
    Kind kind;
};
struct Grammar;
// Unknown extensions map to a grammar that leaves the text uncoloured.
const Grammar& grammarFor(std::string_view extension);
[[nodiscard]] bool highlighted(std::string_view extension);
// True for the formats whose lines are prose or settings (text, ini, registry and batch files): a page wraps their long
// lines instead of clipping them, and the lexer reads more of each line.
[[nodiscard]] bool wraps(const Grammar& grammar);

// Lines must be fed in order: block comments, triple-quoted strings, code fences, here-documents and
// multi-line tags are carried from one line to the next. A Lexer can be copied to checkpoint that state.
class Lexer {
    enum class Mode : uint8_t { none, block, triple, fence, tag, text, heredoc };
    const Grammar* grammar_;
    Mode mode_ = Mode::none;
    wchar_t quote_ = 0;
    uint16_t depth_ = 0;
    uint8_t aux_ = 0;
    bool started_ = false;
    std::wstring tag_;
    std::unique_ptr<Lexer> inner_;
    void code(View s, size_t from, std::vector<Span>& out);
    void assembly(View s, std::vector<Span>& out);
    void yaml(View s, std::vector<Span>& out);
    void ini(View s, std::vector<Span>& out);
    void rdp(View s, std::vector<Span>& out);
    void reg(View s, bool more, std::vector<Span>& out);
    void prose(View s, View next, std::vector<Span>& out);
    void markdown(View s, View next, std::vector<Span>& out);
    void markup(View s, std::vector<Span>& out);
    void css(View s, std::vector<Span>& out);
    void batch(View s, std::vector<Span>& out);
    void org(View s, std::vector<Span>& out);
    void rst(View s, View next, std::vector<Span>& out);
    void adoc(View s, std::vector<Span>& out);
    void latex(View s, std::vector<Span>& out);
    void bibtex(View s, std::vector<Span>& out);
    size_t blockEnd(View s, size_t from);
    size_t textEnd(View s, size_t from) const;
    size_t heredocStart(View s, size_t at, std::vector<Span>& out);
    bool opens(View s, View next) const;
public:
    explicit Lexer(const Grammar& grammar) : grammar_(&grammar) {}
    Lexer(const Lexer& other);
    Lexer& operator=(const Lexer& other);
    Lexer(Lexer&&) noexcept = default;
    Lexer& operator=(Lexer&&) noexcept = default;
    void line(View text, std::vector<Span>& out);
    // `next` is the line that follows `text` (or empty); it lets underlined headings colour their title line.
    void line(View text, View next, std::vector<Span>& out);
    // False when the line cannot change what the following lines look like, so skim() may skip lexing it.
    [[nodiscard]] bool carries(View text, View next = {}) const;
    // Advances the carried state past a line without collecting spans (cheap for lines that carry nothing).
    void skim(View text, View next = {});
};
}
