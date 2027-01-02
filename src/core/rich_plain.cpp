#include "rich_doc.h"

// Plain text of a parsed document, for the preview's Ctrl+C: what a reader sees with the styling removed.
namespace eve::rich {
namespace {
constexpr int kDepthLimit = 320;   // the parsers stop at kMaxDepth (256); this only guards hand-built trees

[[nodiscard]] bool blank(wchar_t c) noexcept {
    return c == L' ' || (c >= L'\t' && c <= L'\r') || c == 0x00A0 || (c >= 0x2000 && c <= 0x200B) || c == 0x3000;
}

[[nodiscard]] bool skipped(std::string_view tag) noexcept {
    return tag == "head" || tag == "script" || tag == "style" || tag == "template" || tag == "noscript" || tag == "title" ||
           tag == "svg";
}

// Line ends a block element puts around itself: 2 (a blank line) for a paragraph-like one, 1 for a plain line, 0 for an
// inline one.
[[nodiscard]] int lineEnds(std::string_view tag) noexcept {
    static constexpr std::string_view paragraphs[]{"p", "h1", "h2", "h3", "h4", "h5", "h6", "blockquote", "pre", "ul", "ol", "dl",
                                                   "table", "figure", "hr", "details", "center", "address"};
    static constexpr std::string_view rows[]{"div", "section", "article", "header", "footer", "nav", "aside", "main", "li", "tr", "dt",
                                             "dd", "summary", "figcaption", "form", "fieldset", "caption", "textarea"};
    if (std::ranges::find(paragraphs, tag) != std::end(paragraphs)) return 2;
    return std::ranges::find(rows, tag) != std::end(rows) ? 1 : 0;
}

class Writer {
public:
    explicit Writer(size_t limit) : limit_(limit) {}

    void walk(const Node& node, bool pre, int depth, int listDepth) {
        if (cut_ || depth > kDepthLimit) return;
        if (node.isText()) {
            text(node.text, pre);
            return;
        }
        const std::string& tag = node.tag;
        if (skipped(tag) || node.attribute("hidden")) return;
        if (tag == "br") {
            if (cellDepth_ > 0) space_ = true;   // a cell stays on its row
            else newline();
            return;
        }
        if (tag == "img") {
            if (const auto* alt = node.attribute("alt")) text(*alt, false);
            return;
        }
        if (tag == "input") {
            if (const auto* type = node.attribute("type"); type && *type == L"checkbox")
                text(node.attribute("checked") ? L"[x] " : L"[ ] ", false);
            return;
        }
        const bool list = tag == "ul" || tag == "ol";
        const int around = list && listDepth > 0 ? 1 : lineEnds(tag);   // a nested list follows its item's line directly
        const bool verbatim = pre || tag == "pre" || tag == "textarea";
        if (around) gap(around);
        if (list) {
            ++listDepth;
            long first = 1;
            if (tag == "ol")
                if (const auto* start = node.attribute("start")) first = std::clamp(wcstol(start->c_str(), nullptr, 10), 1L, 1'000'000'000L);
            counters_.push_back(first);
            ordered_.push_back(tag == "ol");
        }
        if (tag == "li") {
            const bool numbered = !ordered_.empty() && ordered_.back();
            marker(numbered ? std::format(L"{}. ", counters_.back()++) : std::wstring(L"\u2022 "), std::max(0, listDepth - 1) * 2);
        }
        if (tag == "tr") cells_ = 0;
        const bool cell = tag == "td" || tag == "th";
        if (cell) {
            if (cells_++ > 0) raw(L'\t');
            atLineStart_ = true;
            space_ = false;
            ++cellDepth_;
        }
        for (const auto& child : node.children)
            if (child) walk(*child, verbatim, depth + 1, listDepth);
        if (cell) --cellDepth_;
        if (list) {
            counters_.pop_back();
            ordered_.pop_back();
        }
        if (around) gap(around);
    }

    // The text without trailing blanks; `cut` says whether the limit stopped the walk.
    std::wstring finish(bool& cut) {
        cut = cut_;
        while (!out_.empty() && blank(out_.back())) out_.pop_back();
        return std::move(out_);
    }

private:
    // Line ends already closing the output, at most 2 (CR LF pairs).
    [[nodiscard]] int trailing() const noexcept {
        int count = 0;
        for (size_t at = out_.size(); at >= 2 && count < 2 && out_[at - 1] == L'\n' && out_[at - 2] == L'\r'; at -= 2) ++count;
        return count;
    }
    void append(std::wstring_view s) {
        if (out_.size() + s.size() > limit_) {
            cut_ = true;
            return;
        }
        out_ += s;
    }
    // Asks for `n` line ends before the next character; nothing is written at the very top or twice over, and a block
    // that opens right after a list marker ("<li><p>") stays on the marker's line. Inside a table cell the paragraphs
    // of the cell only follow each other with a space, so that a copied table keeps one row per line.
    void gap(int n) {
        if (cellDepth_ > 0) {
            space_ = true;
            return;
        }
        if (!afterMarker_) pending_ = std::max(pending_, n);
    }
    void flush() {
        if (pending_ == 0) return;
        if (!out_.empty())
            for (int i = trailing(); i < pending_; ++i) append(L"\r\n");
        pending_ = 0;
        atLineStart_ = true;
        space_ = false;
    }
    void raw(wchar_t c) {
        flush();
        append(std::wstring_view(&c, 1));
        atLineStart_ = false;
        afterMarker_ = false;
    }
    void newline() {
        flush();
        append(L"\r\n");
        atLineStart_ = true;
        space_ = false;
        afterMarker_ = false;
    }
    void marker(const std::wstring& label, int indent) {
        afterMarker_ = false;
        gap(1);
        flush();
        if (cellDepth_ > 0 && space_ && !atLineStart_) append(L" ");   // items of a list in a cell share the cell's line
        append(std::wstring(static_cast<size_t>(indent), L' '));
        append(label);
        atLineStart_ = true;   // the text after a marker starts flush, like a line
        space_ = false;
        afterMarker_ = true;
    }
    // Text as a reader sees it: runs of blanks collapse to one space, none at the start of a line; `pre` keeps everything.
    void text(std::wstring_view s, bool pre) {
        for (const wchar_t c : s) {
            if (cut_) return;
            if (pre) {
                if (c == L'\r') continue;
                if (c == L'\n') newline(); else raw(c);
                continue;
            }
            if (blank(c)) {
                space_ = true;
                continue;
            }
            flush();
            if (space_ && !atLineStart_) append(L" ");
            space_ = false;
            raw(c);
        }
    }

    std::wstring out_;
    size_t limit_;
    int pending_{};
    int cells_{};
    int cellDepth_{};
    bool cut_{}, atLineStart_{true}, space_{}, afterMarker_{};
    std::vector<long> counters_;
    std::vector<bool> ordered_;
};
}

std::wstring plainText(const Node& root, size_t limit, bool& cut) {
    Writer writer(limit);
    writer.walk(root, false, 0, 0);
    return writer.finish(cut);
}
}
