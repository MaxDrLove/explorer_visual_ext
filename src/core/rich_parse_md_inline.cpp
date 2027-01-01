#include "rich_parse_md.h"

#include <map>
#include <tuple>
#include <utility>

// Inline Markdown: the commonmark.js algorithm (delimiter stack and bracket stack) over an arena of small nodes, plus the
// GFM extensions. A block is parsed into that arena first and emitted as DOM nodes afterwards, iteratively.
namespace eve::rich::detail {
namespace {
constexpr size_t kMaxInlineNodes = 300'000;     // per block; the rest of a longer block becomes one text node
constexpr size_t kReferenceBudget = 8'000'000;  // characters of reference destinations and titles copied per document
constexpr size_t kMaxOpenElements = 64;         // inline HTML elements tracked as open at once
constexpr size_t kMaxDomain = 255;
constexpr size_t kMaxLocalPart = 256;
constexpr size_t kMaxEmailLabel = 63;
constexpr size_t kMaxScheme = 32;

constexpr uint32_t u32(size_t value) noexcept { return static_cast<uint32_t>(value); }

enum class Kind : uint8_t { text, delim, bracket, softBreak, hardBreak, code, html, em, strong, del, link, image };

struct Inline {
    Kind kind{Kind::text};
    bool hasTitle{};
    uint32_t prev{};
    uint32_t next{};
    uint32_t first{};  // em, strong, del, link and image: the children
    uint32_t last{};
    uint32_t a{};  // the text, the code content or the tag, as a range of the buffer
    uint32_t b{};
    uint32_t dest{};  // link and image: destination and title ranges
    uint32_t destEnd{};
    uint32_t title{};
    uint32_t titleEnd{};
};

struct Delim {
    uint32_t node{};
    uint32_t prev{};
    uint32_t next{};
    uint32_t count{};  // delimiter characters not used yet
    uint32_t orig{};
    wchar_t ch{};
    bool canOpen{};
    bool canClose{};
};

struct Bracket {
    uint32_t node{};
    uint32_t delimBottom{};  // the delimiter stack when the bracket opened
    uint32_t index{};        // the position of the '[' in the source
    bool image{};
    bool bracketAfter{};  // another bracket opened after this one
};

constexpr std::array<bool, 128> kSpecial = [] {
    std::array<bool, 128> table{};
    for (const wchar_t c : std::wstring_view(L"\n\\`*_~[]!<&")) table[static_cast<size_t>(c)] = true;
    return table;
}();
constexpr bool isSpecial(wchar_t c) noexcept { return c < 128 && kSpecial[static_cast<size_t>(c)]; }

constexpr char32_t joinSurrogates(wchar_t high, wchar_t low) noexcept {
    return 0x10000 + ((static_cast<char32_t>(high) - 0xD800) << 10) + (static_cast<char32_t>(low) - 0xDC00);
}
char32_t codePointAt(std::wstring_view s, size_t i) noexcept {
    const wchar_t c = s[i];
    if (isHighSurrogate(c) && i + 1 < s.size() && isLowSurrogate(s[i + 1])) return joinSurrogates(c, s[i + 1]);
    return c;
}
char32_t codePointBefore(std::wstring_view s, size_t i) noexcept {
    const wchar_t c = s[i - 1];
    if (isLowSurrogate(c) && i >= 2 && isHighSurrogate(s[i - 2])) return joinSurrogates(s[i - 2], c);
    return c;
}

// --- links and raw HTML in the source ------------------------------------------------------------------------------

// At s[pos] == '(': an inline link tail "(destination "title")". Returns the position after ')' or npos.
size_t scanInlineLink(std::wstring_view s, size_t pos, size_t& destBegin, size_t& destEnd, bool& hasTitle,
                      size_t& titleBegin, size_t& titleEnd) noexcept {
    const size_t afterDestination =
        scanLinkDestination(s, skipSpacesAndNewline(s, pos + 1), destBegin, destEnd, true);
    if (afterDestination == npos) return npos;
    size_t i = skipSpacesAndNewline(s, afterDestination);
    hasTitle = false;
    if (i > afterDestination) {  // a title needs whitespace before it
        const size_t afterTitle = scanLinkTitle(s, i, titleBegin, titleEnd);
        if (afterTitle != npos) {
            hasTitle = true;
            i = skipSpacesAndNewline(s, afterTitle);
        }
    }
    return i < s.size() && s[i] == L')' ? i + 1 : npos;
}

constexpr bool isEmailLocal(wchar_t c) noexcept {
    return isAsciiAlnum(c) || std::wstring_view(L".!#$%&'*+/=?^_`{|}~-").find(c) != npos;
}

// "<scheme:address>": the end of the URI autolink that starts at s[pos] == '<', or npos.
size_t matchUriAutolink(std::wstring_view s, size_t pos) noexcept {
    const size_t n = s.size();
    size_t i = pos + 1;
    if (i >= n || !isAsciiAlpha(s[i])) return npos;
    const size_t schemeBegin = i;
    while (i < n && i - schemeBegin <= kMaxScheme && (isAsciiAlnum(s[i]) || s[i] == L'+' || s[i] == L'.' || s[i] == L'-')) ++i;
    const size_t length = i - schemeBegin;
    if (length < 2 || length > kMaxScheme || i >= n || s[i] != L':') return npos;
    for (++i; i < n; ++i) {
        const wchar_t c = s[i];
        if (c == L'>') return i + 1;
        if (c <= L' ' || c == L'<') return npos;
    }
    return npos;
}

// "<name@domain>": the end of the email autolink that starts at s[pos] == '<', or npos.
size_t matchEmailAutolink(std::wstring_view s, size_t pos) noexcept {
    const size_t n = s.size();
    size_t i = pos + 1;
    const size_t localBegin = i;
    while (i < n && isEmailLocal(s[i])) ++i;
    if (i == localBegin || i >= n || s[i] != L'@') return npos;
    for (++i;;) {
        if (i >= n || !isAsciiAlnum(s[i])) return npos;
        const size_t labelBegin = i;
        while (i < n && (isAsciiAlnum(s[i]) || s[i] == L'-')) ++i;
        if (i - labelBegin > kMaxEmailLabel || s[i - 1] == L'-') return npos;
        if (i < n && s[i] == L'.') {
            ++i;
            continue;
        }
        return i < n && s[i] == L'>' ? i + 1 : npos;
    }
}

// --- GFM extended autolinks (on the text of a run, after the emphasis was resolved) ---------------------------------

struct AutoLink {
    size_t begin{};
    size_t end{};
    std::wstring href;
    size_t stretchEnd{};  // where the run of characters that may belong to a link ends, for the stretch last scanned
};

bool equalsLower(std::wstring_view s, std::wstring_view lower) noexcept {
    if (s.size() != lower.size()) return false;
    for (size_t i = 0; i < s.size(); ++i)
        if (asciiLower(s[i]) != lower[i]) return false;
    return true;
}

bool isDomainCodePoint(char32_t cp) noexcept {
    if (cp < 0x21 || (cp >= 0x7F && cp < 0xA0)) return false;
    return !isUnicodeWhitespace(cp) && !isUnicodePunctuation(cp);
}

// The end of the domain that starts at s[from], or npos when it has an underscore in one of its last two segments (or,
// with `needDot`, no period).
size_t scanDomain(std::wstring_view s, size_t from, bool needDot) noexcept {
    size_t periods = 0;
    size_t lastSegment = 0;    // underscores in the last segment
    size_t beforeSegment = 0;  // underscores in the one before it
    size_t i = from;
    const size_t limit = std::min(s.size(), from + kMaxDomain);
    while (i < limit) {
        const wchar_t c = s[i];
        if (c == L'_') {
            ++lastSegment;
        } else if (c == L'.') {
            beforeSegment = lastSegment;
            lastSegment = 0;
            ++periods;
        } else if (c != L'-') {
            const char32_t cp = codePointAt(s, i);
            if (!isDomainCodePoint(cp)) break;
            i += cp > 0xFFFF ? 2 : 1;
            continue;
        }
        ++i;
    }
    if (beforeSegment > 0 || lastSegment > 0 || (needDot && periods == 0)) return npos;
    return i;
}

// The end of the run of characters that may belong to a link, from s[from]. `stretchEnd` remembers the end found last, so
// that many candidates in one long run do not each scan all of it.
size_t extendAutolink(std::wstring_view s, size_t from, size_t& stretchEnd) noexcept {
    if (from < stretchEnd) return stretchEnd;
    while (from < s.size() && s[from] != L'<' && !isUnicodeWhitespace(s[from])) ++from;
    stretchEnd = from;
    return from;
}

constexpr bool isTrailingPunctuation(wchar_t c) noexcept {
    return c == L'?' || c == L'!' || c == L'.' || c == L',' || c == L':' || c == L'*' || c == L'_' || c == L'~' ||
           c == L'\'' || c == L'"';
}

// Drops the trailing punctuation, entity-like tail and unbalanced closing parenthesis of an autolink.
size_t trimAutolinkEnd(std::wstring_view s, size_t begin, size_t end) noexcept {
    size_t opening = 0;
    size_t closing = 0;
    for (size_t i = begin; i < end; ++i) {
        if (s[i] == L'(') ++opening;
        else if (s[i] == L')') ++closing;
    }
    while (end > begin) {
        const wchar_t c = s[end - 1];
        if (isTrailingPunctuation(c)) {
            --end;
        } else if (c == L';') {
            size_t k = end - 1;
            while (k > begin && isAsciiAlpha(s[k - 1])) --k;
            if (k < end - 1 && k > begin && s[k - 1] == L'&') end = k - 1;
            else --end;
        } else if (c == L')') {
            if (closing <= opening) break;
            --closing;
            --end;
        } else {
            break;
        }
    }
    return end;
}

bool matchUrl(std::wstring_view s, size_t colon, size_t lower, AutoLink& out) {
    if (colon + 3 >= s.size() || s[colon + 1] != L'/' || s[colon + 2] != L'/') return false;
    size_t begin = colon;
    while (begin > lower && colon - begin < 6 && isAsciiAlpha(s[begin - 1])) --begin;
    const std::wstring_view scheme = s.substr(begin, colon - begin);
    if (!equalsLower(scheme, L"http") && !equalsLower(scheme, L"https") && !equalsLower(scheme, L"ftp")) return false;
    const size_t host = colon + 3;
    if (!isDomainCodePoint(codePointAt(s, host))) return false;
    const size_t domainEnd = scanDomain(s, host, false);
    if (domainEnd == npos) return false;
    const size_t stretch = extendAutolink(s, domainEnd, out.stretchEnd);
    if (stretch - begin > kMaxAttributeValue) return false;
    const size_t end = trimAutolinkEnd(s, begin, stretch);
    if (end <= host || end - begin > kMaxAttributeValue) return false;
    out.begin = begin;
    out.end = end;
    out.href.assign(s.substr(begin, end - begin));
    return true;
}

bool matchWww(std::wstring_view s, size_t at, AutoLink& out) {
    if (at + 5 > s.size() || !equalsLower(s.substr(at, 4), L"www.")) return false;
    if (at > 0) {
        const wchar_t before = s[at - 1];
        if (!isUnicodeWhitespace(before) && before != L'*' && before != L'_' && before != L'~' && before != L'(')
            return false;
    }
    const size_t domainEnd = scanDomain(s, at, true);
    if (domainEnd == npos || domainEnd <= at + 4) return false;
    const size_t stretch = extendAutolink(s, domainEnd, out.stretchEnd);
    if (stretch - at > kMaxAttributeValue) return false;
    const size_t end = trimAutolinkEnd(s, at, stretch);
    if (end <= at + 4 || end - at > kMaxAttributeValue) return false;
    out.begin = at;
    out.end = end;
    out.href.assign(L"http://");
    out.href.append(s.substr(at, end - at));
    return true;
}

bool matchEmail(std::wstring_view s, size_t at, size_t lower, AutoLink& out) {
    size_t begin = at;
    while (begin > lower && at - begin < kMaxLocalPart && isEmailLocal(s[begin - 1])) --begin;
    if (begin == at) return false;
    if (begin > lower && at - begin < kMaxLocalPart && s[begin - 1] == L'/') return false;
    if (at + 1 >= s.size() || !isAsciiAlnum(s[at + 1])) return false;
    size_t periods = 0;
    size_t end = at + 1;
    const size_t limit = std::min(s.size(), at + 1 + kMaxDomain);
    for (; end < limit; ++end) {
        const wchar_t c = s[end];
        if (isAsciiAlnum(c) || c == L'-' || c == L'_') continue;
        if (c == L'.' && end + 1 < s.size() && isAsciiAlnum(s[end + 1])) {
            ++periods;
            continue;
        }
        if (c == L'@') return false;
        break;
    }
    if (periods == 0 || s[end - 1] == L'-' || s[end - 1] == L'_') return false;
    out.begin = begin;
    out.end = end;
    out.href.assign(L"mailto:");
    out.href.append(s.substr(begin, end - begin));
    return true;
}

struct OpenTag {
    std::string name;
    size_t depth{};  // the builder depth before the element was opened
    bool noAutolink{};
};

struct Frame {
    uint32_t next{};
    size_t depth{};     // the builder depth before the frame's element was opened
    size_t openBase{};  // the first entry of the open inline HTML elements that belongs to the frame
    bool link{};
};
}

struct InlineEmitter::Impl {
    Impl(TreeBuilder& builder, const ReferenceMap& references) : builder_(builder), refs_(references) {}

    void run(std::wstring_view text, std::wstring* plain) {
        buf_.assign(text);
        n_ = buf_.size();
        nodes_.clear();
        nodes_.emplace_back();
        delims_.clear();
        delims_.emplace_back();
        brackets_.clear();
        ticks_.clear();
        scannedAllTicks_ = false;
        htmlFail_ = {};
        head_ = tail_ = delimTop_ = 0;
        activeFloor_ = 0;
        pos_ = 0;
        parse();
        processEmphasis(0);
        emitTree(plain);
    }

private:
    [[nodiscard]] std::wstring_view source() const noexcept { return {buf_.data(), n_}; }

    // --- the node list -----------------------------------------------------------------------------------------------

    uint32_t newNode(Kind kind, size_t a, size_t b) {
        Inline node;
        node.kind = kind;
        node.a = u32(a);
        node.b = u32(b);
        nodes_.push_back(node);
        return u32(nodes_.size() - 1);
    }

    void append(uint32_t id) {
        nodes_[id].prev = tail_;
        nodes_[id].next = 0;
        if (tail_ != 0) nodes_[tail_].next = id;
        else head_ = id;
        tail_ = id;
    }

    void unlink(uint32_t id) {
        const uint32_t before = nodes_[id].prev;
        const uint32_t after = nodes_[id].next;
        if (before != 0) nodes_[before].next = after;
        else head_ = after;
        if (after != 0) nodes_[after].prev = before;
        else tail_ = before;
    }

    // Literal text that is a range of the buffer; contiguous ranges share one node.
    void addText(size_t a, size_t b) {
        if (a >= b) return;
        if (tail_ != 0) {
            Inline& last = nodes_[tail_];
            if (last.kind == Kind::text && last.b == a) {
                last.b = u32(b);
                return;
            }
        }
        append(newNode(Kind::text, a, b));
    }

    // Text that does not exist in the source (decoded references, unescaped destinations) goes to the end of the buffer.
    std::pair<uint32_t, uint32_t> synthesize(std::wstring_view text) {
        const size_t begin = buf_.size();
        buf_.append(text);
        return {u32(begin), u32(buf_.size())};
    }

    // --- parsing -----------------------------------------------------------------------------------------------------

    void parse() {
        while (pos_ < n_) {
            if (nodes_.size() > kMaxInlineNodes) {
                addText(pos_, n_);
                pos_ = n_;
                break;
            }
            const wchar_t c = buf_[pos_];
            if (!isSpecial(c)) {
                size_t end = pos_ + 1;
                while (end < n_ && !isSpecial(buf_[end])) ++end;
                addText(pos_, end);
                pos_ = end;
                continue;
            }
            switch (c) {
            case L'\n': parseNewline(); break;
            case L'\\': parseBackslash(); break;
            case L'`': parseBackticks(); break;
            case L'*':
            case L'_':
            case L'~': parseDelimiters(c); break;
            case L'[': parseOpenBracket(); break;
            case L']': parseCloseBracket(); break;
            case L'!': parseBang(); break;
            case L'<': parseLess(); break;
            default: parseEntity(); break;  // '&'
            }
        }
    }

    void skipLeadingSpaces() {
        while (pos_ < n_ && isSpaceOrTab(buf_[pos_])) ++pos_;
    }

    void parseNewline() {
        ++pos_;
        bool hard = false;
        if (tail_ != 0 && nodes_[tail_].kind == Kind::text) {
            Inline& last = nodes_[tail_];
            size_t end = last.b;
            while (end > last.a && buf_[end - 1] == L' ') --end;
            hard = last.b - end >= 2;
            last.b = u32(end);
            if (last.a == last.b) unlink(tail_);
        }
        append(newNode(hard ? Kind::hardBreak : Kind::softBreak, 0, 0));
        skipLeadingSpaces();
    }

    void parseBackslash() {
        const size_t start = pos_++;
        if (pos_ < n_ && buf_[pos_] == L'\n') {
            ++pos_;
            append(newNode(Kind::hardBreak, 0, 0));
            skipLeadingSpaces();
        } else if (pos_ < n_ && isAsciiPunctuation(buf_[pos_])) {
            addText(pos_, pos_ + 1);
            ++pos_;
        } else {
            addText(start, start + 1);
        }
    }

    void parseEntity() {
        tmp_.clear();
        const size_t used = matchReference(source(), pos_, RefMode::strict, tmp_);
        if (used == 0) {
            addText(pos_, pos_ + 1);
            ++pos_;
            return;
        }
        const auto [a, b] = synthesize(tmp_);
        append(newNode(Kind::text, a, b));
        pos_ += used;
    }

    // The start of the first backtick run of exactly `length` characters at or after `from`, or npos. The first search
    // that reaches the end of the text records where runs of every length last occurred, so that later searches for a
    // length that does not occur again fail at once.
    size_t findClosingTicks(size_t from, size_t length) {
        if (scannedAllTicks_) {
            const auto it = ticks_.find(length);
            if (it == ticks_.end() || it->second < from) return npos;
        }
        const std::wstring_view s = source();
        for (size_t i = from; i < n_;) {
            const size_t start = s.find(L'`', i);
            if (start == npos) break;
            size_t end = start;
            while (end < n_ && s[end] == L'`') ++end;
            if (!scannedAllTicks_) ticks_[end - start] = start;
            if (end - start == length) return start;
            i = end;
        }
        scannedAllTicks_ = true;
        return npos;
    }

    void parseBackticks() {
        const size_t start = pos_;
        size_t end = start;
        while (end < n_ && buf_[end] == L'`') ++end;
        pos_ = end;
        const size_t closer = findClosingTicks(end, end - start);
        if (closer == npos) {
            addText(start, end);
            return;
        }
        addCode(end, closer);
        pos_ = closer + (end - start);
    }

    void addCode(size_t a, size_t b) {
        if (std::wstring_view(buf_).substr(a, b - a).find(L'\n') != npos) {
            tmp_.assign(buf_, a, b - a);
            std::ranges::replace(tmp_, L'\n', L' ');
            const auto [from, to] = synthesize(tmp_);
            a = from;
            b = to;
        }
        if (b - a >= 2 && buf_[a] == L' ' && buf_[b - 1] == L' ' && buf_.find_first_not_of(L' ', a) < b) {
            ++a;
            --b;
        }
        append(newNode(Kind::code, a, b));
    }

    void parseDelimiters(wchar_t c) {
        const size_t start = pos_;
        size_t end = start;
        while (end < n_ && buf_[end] == c) ++end;
        pos_ = end;
        if (c == L'~' && end - start > 2) {
            addText(start, end);
            return;
        }
        const std::wstring_view s = source();
        const char32_t before = start == 0 ? U'\n' : codePointBefore(s, start);
        const char32_t after = end >= n_ ? U'\n' : codePointAt(s, end);
        const bool afterSpace = isUnicodeWhitespace(after);
        const bool afterPunctuation = isUnicodePunctuation(after);
        const bool beforeSpace = isUnicodeWhitespace(before);
        const bool beforePunctuation = isUnicodePunctuation(before);
        const bool leftFlanking = !afterSpace && (!afterPunctuation || beforeSpace || beforePunctuation);
        const bool rightFlanking = !beforeSpace && (!beforePunctuation || afterSpace || afterPunctuation);
        bool canOpen = leftFlanking;
        bool canClose = rightFlanking;
        if (c == L'_') {
            canOpen = leftFlanking && (!rightFlanking || beforePunctuation);
            canClose = rightFlanking && (!leftFlanking || afterPunctuation);
        }
        const uint32_t node = newNode(Kind::delim, start, end);
        append(node);
        if (!canOpen && !canClose) return;
        Delim delim;
        delim.node = node;
        delim.prev = delimTop_;
        delim.count = delim.orig = u32(end - start);
        delim.ch = c;
        delim.canOpen = canOpen;
        delim.canClose = canClose;
        delims_.push_back(delim);
        const uint32_t id = u32(delims_.size() - 1);
        if (delimTop_ != 0) delims_[delimTop_].next = id;
        delimTop_ = id;
    }

    void removeDelimiter(uint32_t id) {
        const Delim& delim = delims_[id];
        if (delim.next != 0) delims_[delim.next].prev = delim.prev;
        else delimTop_ = delim.prev;
        if (delim.prev != 0) delims_[delim.prev].next = delim.next;
    }

    // Turns the delimiters above `bottom` into emphasis, strong emphasis and strikethrough where they pair up, and
    // removes all of them from the stack.
    void processEmphasis(uint32_t bottom) {
        if (delimTop_ == bottom) return;
        uint32_t openersBottom[14];
        std::ranges::fill(openersBottom, bottom);

        uint32_t closer = delimTop_;
        while (closer != 0 && delims_[closer].prev != bottom) closer = delims_[closer].prev;

        while (closer != 0 && nodes_.size() <= 2 * kMaxInlineNodes) {
            const Delim c = delims_[closer];
            if (!c.canClose) {
                closer = c.next;
                continue;
            }
            const size_t slot =
                c.ch == L'~' ? 12 + (c.orig - 1) : (c.ch == L'_' ? 0 : 6) + (c.canOpen ? 3 : 0) + c.orig % 3;
            uint32_t opener = c.prev;
            bool found = false;
            while (opener != 0 && opener != bottom && opener != openersBottom[slot]) {
                const Delim& o = delims_[opener];
                if (o.ch == c.ch && o.canOpen) {
                    const bool oddMatch = (c.canOpen || o.canClose) && c.orig % 3 != 0 && (o.orig + c.orig) % 3 == 0;
                    if (!oddMatch && (c.ch != L'~' || o.count == c.count)) {
                        found = true;
                        break;
                    }
                }
                opener = o.prev;
            }
            if (!found) {
                const uint32_t failed = closer;
                openersBottom[slot] = c.prev;
                closer = c.next;
                if (!c.canOpen) removeDelimiter(failed);
                continue;
            }
            closer = pairDelimiters(opener, closer);
        }
        while (delimTop_ != 0 && delimTop_ != bottom) removeDelimiter(delimTop_);
    }

    // Wraps what lies between two paired delimiters in a new node. Returns the closer to continue with.
    uint32_t pairDelimiters(uint32_t opener, uint32_t closer) {
        Delim& op = delims_[opener];
        Delim& cl = delims_[closer];
        const uint32_t use = cl.ch == L'~' ? cl.count : (cl.count >= 2 && op.count >= 2 ? 2u : 1u);
        const uint32_t openNode = op.node;
        const uint32_t closeNode = cl.node;
        nodes_[openNode].b -= use;
        nodes_[closeNode].b -= use;
        op.count -= use;
        cl.count -= use;

        const uint32_t wrapper = newNode(cl.ch == L'~' ? Kind::del : (use == 1 ? Kind::em : Kind::strong), 0, 0);
        const uint32_t first = nodes_[openNode].next;
        if (first != closeNode) {
            const uint32_t last = nodes_[closeNode].prev;
            nodes_[first].prev = 0;
            nodes_[last].next = 0;
            nodes_[wrapper].first = first;
            nodes_[wrapper].last = last;
        }
        nodes_[wrapper].prev = openNode;
        nodes_[wrapper].next = closeNode;
        nodes_[openNode].next = wrapper;
        nodes_[closeNode].prev = wrapper;

        op.next = closer;  // the delimiters in between are dropped
        cl.prev = opener;
        if (op.count == 0) {
            unlink(openNode);
            removeDelimiter(opener);
        }
        if (cl.count != 0) return closer;
        unlink(closeNode);
        const uint32_t after = cl.next;
        removeDelimiter(closer);
        return after;
    }

    // --- brackets: links and images ----------------------------------------------------------------------------------

    void addBracket(uint32_t node, size_t index, bool image) {
        if (!brackets_.empty()) brackets_.back().bracketAfter = true;
        brackets_.push_back({node, delimTop_, u32(index), image, false});
    }

    void popBracket() {
        brackets_.pop_back();
        activeFloor_ = std::min(activeFloor_, brackets_.size());
    }

    void parseOpenBracket() {
        const uint32_t node = newNode(Kind::bracket, pos_, pos_ + 1);
        append(node);
        addBracket(node, pos_, false);
        ++pos_;
    }

    void parseBang() {
        if (pos_ + 1 < n_ && buf_[pos_ + 1] == L'[') {
            const uint32_t node = newNode(Kind::bracket, pos_, pos_ + 2);
            append(node);
            addBracket(node, pos_ + 1, true);
            pos_ += 2;
        } else {
            addText(pos_, pos_ + 1);
            ++pos_;
        }
    }

    // A destination or title: the source range itself, or an unescaped copy when it has escapes or references.
    std::pair<uint32_t, uint32_t> unescapedRange(size_t a, size_t b) {
        const std::wstring_view part = std::wstring_view(buf_).substr(a, b - a);
        if (part.find_first_of(L"\\&") == npos) return {u32(a), u32(b)};
        const std::wstring text = unescapeString(part);
        return synthesize(text);
    }

    bool lookupReference(const Bracket& opener, size_t closePos, Inline& link, size_t& next) {
        const std::wstring_view s = source();
        size_t labelEnd = npos;
        if (closePos + 1 < n_ && s[closePos + 1] == L'[') labelEnd = scanLinkLabel(s, closePos + 1);
        std::wstring_view label;
        if (labelEnd != npos && labelEnd - (closePos + 1) > 2) label = s.substr(closePos + 2, labelEnd - closePos - 3);
        else if (!opener.bracketAfter) label = s.substr(opener.index + 1, closePos - opener.index - 1);
        if (label.empty() || label.size() > kMaxLinkLabel) return false;
        const LinkTarget* target = refs_.find(normalizeLabel(label));
        if (target == nullptr) return false;
        const size_t cost = target->destination.size() + target->title.size();
        if (cost > refBudget_) return false;
        refBudget_ -= cost;
        next = labelEnd != npos ? labelEnd : closePos + 1;
        std::tie(link.dest, link.destEnd) = synthesize(target->destination);
        link.hasTitle = target->hasTitle;
        if (target->hasTitle) std::tie(link.title, link.titleEnd) = synthesize(target->title);
        return true;
    }

    void parseCloseBracket() {
        const size_t closePos = pos_++;
        if (brackets_.empty()) {
            addText(closePos, pos_);
            return;
        }
        const Bracket opener = brackets_.back();
        if (!opener.image && brackets_.size() - 1 < activeFloor_) {  // no links inside links
            addText(closePos, pos_);
            popBracket();
            return;
        }

        Inline link;
        bool matched = false;
        size_t next = pos_;
        if (pos_ < n_ && buf_[pos_] == L'(') {
            size_t destBegin = 0;
            size_t destEnd = 0;
            size_t titleBegin = 0;
            size_t titleEnd = 0;
            bool hasTitle = false;
            const size_t end = scanInlineLink(source(), pos_, destBegin, destEnd, hasTitle, titleBegin, titleEnd);
            if (end != npos) {
                matched = true;
                next = end;
                std::tie(link.dest, link.destEnd) = unescapedRange(destBegin, destEnd);
                link.hasTitle = hasTitle;
                if (hasTitle) std::tie(link.title, link.titleEnd) = unescapedRange(titleBegin, titleEnd);
            }
        }
        if (!matched && !refs_.empty()) matched = lookupReference(opener, closePos, link, next);
        if (!matched) {
            popBracket();
            addText(closePos, closePos + 1);
            return;
        }

        processEmphasis(opener.delimBottom);
        const uint32_t firstChild = nodes_[opener.node].next;
        const uint32_t lastChild = firstChild != 0 ? tail_ : 0;
        const uint32_t before = nodes_[opener.node].prev;
        if (firstChild != 0) nodes_[firstChild].prev = 0;
        tail_ = before;
        if (before != 0) nodes_[before].next = 0;
        else head_ = 0;
        link.kind = opener.image ? Kind::image : Kind::link;
        link.first = firstChild;
        link.last = lastChild;
        nodes_.push_back(link);
        append(u32(nodes_.size() - 1));
        popBracket();
        if (!opener.image) activeFloor_ = brackets_.size();
        pos_ = next;
    }

    // --- '<' -----------------------------------------------------------------------------------------------------------

    void parseLess() {
        if (parseAutolink() || parseRawHtml()) return;
        addText(pos_, pos_ + 1);
        ++pos_;
    }

    bool parseAutolink() {
        const std::wstring_view s = source();
        size_t end = matchUriAutolink(s, pos_);
        bool email = false;
        if (end == npos) {
            end = matchEmailAutolink(s, pos_);
            email = end != npos;
        }
        if (end == npos) return false;
        const size_t a = pos_ + 1;
        const size_t b = end - 1;
        const uint32_t child = newNode(Kind::text, a, b);
        std::pair<uint32_t, uint32_t> dest{u32(a), u32(b)};
        if (email) {
            tmp_.assign(L"mailto:");
            tmp_.append(buf_, a, b - a);
            dest = synthesize(tmp_);
        }
        Inline link;
        link.kind = Kind::link;
        link.first = link.last = child;
        link.dest = dest.first;
        link.destEnd = dest.second;
        nodes_.push_back(link);
        append(u32(nodes_.size() - 1));
        pos_ = end;
        return true;
    }

    bool parseRawHtml() {
        const std::wstring_view s = source();
        size_t end = matchHtmlTag(s, pos_);
        if (end != npos) {
            append(newNode(Kind::html, pos_, end));
            pos_ = end;
            return true;
        }
        end = matchHtmlSpecial(s, pos_, &htmlFail_);  // comments, instructions and declarations leave no trace
        if (end == npos) return false;
        pos_ = end;
        return true;
    }

    // --- emission ----------------------------------------------------------------------------------------------------

    [[nodiscard]] std::wstring attributeText(size_t a, size_t b) const {
        std::wstring text(buf_, a, std::min<size_t>(b - a, kMaxAttributeValue));
        if (b - a > kMaxAttributeValue && !text.empty() && isHighSurrogate(text.back())) text.pop_back();
        return text;
    }

    void emitText(size_t a, size_t b) {
        run_.append(buf_, a, b - a);
        if (plain_ != nullptr) plain_->append(buf_, a, b - a);
    }

    // The text content of a subtree, for the alt text of an image.
    void collectPlain(uint32_t first, std::wstring& out) const {
        std::vector<uint32_t> pending;
        uint32_t id = first;
        for (;;) {
            if (id == 0) {
                if (pending.empty()) return;
                id = pending.back();
                pending.pop_back();
                continue;
            }
            const Inline& node = nodes_[id];
            id = node.next;
            switch (node.kind) {
            case Kind::text:
            case Kind::delim:
            case Kind::bracket:
            case Kind::code: out.append(buf_, node.a, node.b - node.a); break;
            case Kind::softBreak:
            case Kind::hardBreak: out.push_back(L' '); break;
            case Kind::html: break;
            default:
                if (node.first != 0) {
                    pending.push_back(id);
                    id = node.first;
                }
                break;
            }
        }
    }

    [[nodiscard]] bool inNoAutolink() const noexcept {
        return linkDepth_ > 0 || std::ranges::any_of(open_, &OpenTag::noAutolink);
    }

    // Writes the accumulated text, turning the extended autolinks in it into links.
    void flushRun() {
        if (run_.empty()) return;
        const std::wstring_view s = run_;
        if (s.find_first_of(L"@:wW") == npos || inNoAutolink()) {
            builder_.addText(s);
            run_.clear();
            return;
        }
        size_t emitted = 0;
        size_t i = 0;
        AutoLink link;
        while (i < s.size()) {
            const size_t at = s.find_first_of(L"@:wW", i);
            if (at == npos) break;
            bool found = false;
            if (s[at] == L'@') found = matchEmail(s, at, emitted, link);
            else if (s[at] == L':') found = matchUrl(s, at, emitted, link);
            else found = matchWww(s, at, link);
            if (!found) {
                i = at + 1;
                continue;
            }
            builder_.addText(s.substr(emitted, link.begin - emitted));
            std::vector<Attribute> attributes;
            attributes.push_back({"href", std::move(link.href)});
            builder_.push("a", std::move(attributes));
            builder_.addText(s.substr(link.begin, link.end - link.begin));
            builder_.pop();
            emitted = i = link.end;
        }
        builder_.addText(s.substr(emitted));
        run_.clear();
    }

    // An inline HTML tag becomes an element. Start tags stay open until their end tag, the end of the enclosing
    // Markdown element or the end of the block; end tags without a start tag are dropped.
    void emitTag(const Inline& node, size_t openBase) {
        TagToken tag;
        const size_t end = scanTag(std::wstring_view(buf_).substr(0, node.b), node.a, tag, true);
        if (end == npos || tag.eof) return;
        if (tag.end) {
            for (size_t i = open_.size(); i-- > openBase;) {
                if (open_[i].name != tag.name) continue;
                builder_.popTo(open_[i].depth);
                open_.erase(open_.begin() + static_cast<std::ptrdiff_t>(i), open_.end());
                return;
            }
            return;
        }
        if (tag.name == "image") tag.name = "img";
        if (tag.selfClosing || isVoidTag(tag.name)) {
            builder_.leaf(std::move(tag.name), std::move(tag.attributes));
            return;
        }
        OpenTag entry{tag.name, builder_.depth(), tag.name == "a" || tag.name == "code" || tag.name == "pre"};
        builder_.push(std::move(tag.name), std::move(tag.attributes));
        if (open_.size() < kMaxOpenElements) open_.push_back(std::move(entry));
    }

    void emitTree(std::wstring* plain) {
        plain_ = plain;
        run_.clear();
        open_.clear();
        frames_.clear();
        linkDepth_ = 0;
        frames_.push_back({head_, builder_.depth(), 0, false});
        while (!frames_.empty()) {
            Frame& frame = frames_.back();
            if (frame.next == 0 || builder_.full()) {
                flushRun();
                builder_.popTo(frame.depth);
                if (open_.size() > frame.openBase) open_.erase(open_.begin() + static_cast<std::ptrdiff_t>(frame.openBase), open_.end());
                if (frame.link) --linkDepth_;
                frames_.pop_back();
                continue;
            }
            const Inline& node = nodes_[frame.next];
            frame.next = node.next;
            switch (node.kind) {
            case Kind::text:
            case Kind::delim:
            case Kind::bracket: emitText(node.a, node.b); break;
            case Kind::softBreak:
                run_.push_back(L'\n');
                if (plain_ != nullptr) plain_->push_back(L' ');
                break;
            case Kind::hardBreak:
                flushRun();
                builder_.leaf("br");
                if (plain_ != nullptr) plain_->push_back(L' ');
                break;
            case Kind::code:
                flushRun();
                builder_.push("code");
                builder_.addText(std::wstring_view(buf_).substr(node.a, node.b - node.a));
                builder_.pop();
                if (plain_ != nullptr) plain_->append(buf_, node.a, node.b - node.a);
                break;
            case Kind::html:
                flushRun();
                emitTag(node, frame.openBase);
                break;
            case Kind::em:
            case Kind::strong:
            case Kind::del: {
                flushRun();
                const size_t depth = builder_.depth();
                builder_.push(node.kind == Kind::em ? "em" : (node.kind == Kind::strong ? "strong" : "del"));
                frames_.push_back({node.first, depth, open_.size(), false});
                break;
            }
            case Kind::link: {
                flushRun();
                std::vector<Attribute> attributes;
                attributes.push_back({"href", attributeText(node.dest, node.destEnd)});
                if (node.hasTitle && node.titleEnd > node.title)
                    attributes.push_back({"title", attributeText(node.title, node.titleEnd)});
                const size_t depth = builder_.depth();
                builder_.push("a", std::move(attributes));
                ++linkDepth_;
                frames_.push_back({node.first, depth, open_.size(), true});
                break;
            }
            case Kind::image: {
                flushRun();
                std::wstring alt;
                collectPlain(node.first, alt);
                if (plain_ != nullptr) plain_->append(alt);
                if (alt.size() > kMaxAttributeValue) alt.resize(kMaxAttributeValue - (isHighSurrogate(alt[kMaxAttributeValue - 1]) ? 1 : 0));
                std::vector<Attribute> attributes;
                attributes.push_back({"src", attributeText(node.dest, node.destEnd)});
                attributes.push_back({"alt", std::move(alt)});
                if (node.hasTitle && node.titleEnd > node.title)
                    attributes.push_back({"title", attributeText(node.title, node.titleEnd)});
                builder_.leaf("img", std::move(attributes));
                break;
            }
            }
        }
        plain_ = nullptr;
    }

    TreeBuilder& builder_;
    const ReferenceMap& refs_;
    size_t refBudget_ = kReferenceBudget;

    std::wstring buf_;  // the block's text, then the text that was synthesized while parsing it
    size_t n_ = 0;      // the length of the block's own text
    size_t pos_ = 0;
    std::vector<Inline> nodes_;
    uint32_t head_ = 0;
    uint32_t tail_ = 0;
    std::vector<Delim> delims_;
    uint32_t delimTop_ = 0;
    std::vector<Bracket> brackets_;
    size_t activeFloor_ = 0;  // brackets below this index are links that may not open links any more
    std::map<size_t, size_t> ticks_;
    bool scannedAllTicks_ = false;
    HtmlFailCache htmlFail_;
    std::wstring tmp_;

    std::wstring* plain_ = nullptr;
    std::wstring run_;
    std::vector<OpenTag> open_;
    std::vector<Frame> frames_;
    size_t linkDepth_ = 0;
};

InlineEmitter::InlineEmitter(TreeBuilder& builder, const ReferenceMap& references)
    : impl_(std::make_unique<Impl>(builder, references)) {}

InlineEmitter::~InlineEmitter() = default;

void InlineEmitter::emit(std::wstring_view text, std::wstring* plain) { impl_->run(text, plain); }
}
