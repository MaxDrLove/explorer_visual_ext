#include "struct_xml.h"
#include <algorithm>
#include <chrono>
#include <cstring>

namespace eve::structured::xml {
namespace {
constexpr size_t kChunk = MiB;
constexpr size_t kTagLimit = 64 * 1024;   // a longer "tag" is plain text
constexpr size_t kNameLimit = 256;
constexpr size_t kAttributeLimit = 16;
constexpr size_t kReference = 12;          // "&#x10FFFF;" is the longest reference that is decoded

enum class Coding : uint8_t { utf8, utf16le, utf16be, page };

bool blank(char c) noexcept { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
bool nameStart(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == ':' || static_cast<unsigned char>(c) >= 0x80;
}

// The code page named by `encoding="..."` in the XML declaration; 0 = UTF-8 (or anything unknown).
UINT declaredPage(std::string_view head) {
    if (!head.starts_with("<?xml")) return 0;
    head = head.substr(0, head.find("?>"));
    const auto at = head.find("encoding");
    if (at == head.npos) return 0;
    auto rest = head.substr(at + 8);
    while (!rest.empty() && (blank(rest.front()) || rest.front() == '=')) rest.remove_prefix(1);
    if (rest.empty() || (rest.front() != '"' && rest.front() != '\'')) return 0;
    const char quote = rest.front();
    rest.remove_prefix(1);
    std::string name(rest.substr(0, rest.find(quote)));
    for (auto& c : name)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    const auto digits = [&](std::string_view prefix) -> int {
        if (!name.starts_with(prefix)) return -1;
        int n = 0;
        for (const char c : std::string_view(name).substr(prefix.size())) {
            if (c < '0' || c > '9') break;
            n = n * 10 + (c - '0');
        }
        return n;
    };
    if (const int n = digits("iso-8859-"); n >= 0) return n >= 1 && n <= 9 ? 28590u + n : n == 13 ? 28603u : n == 15 ? 28605u : 28591u;
    if (const int n = digits("windows-125"); n >= 0 && n <= 8) return 1250u + n;
    if (const int n = digits("cp125"); n >= 0 && n <= 8) return 1250u + n;
    if (name == "latin1" || name == "latin-1" || name == "l1") return 28591;
    if (name == "us-ascii" || name == "ascii") return 20127;
    if (name == "koi8-r") return 20866;
    if (name == "koi8-u") return 21866;
    if (name == "ibm437" || name == "cp437") return 437;
    return 0;
}

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) out.push_back(static_cast<char>(cp));
    else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else {
        out.push_back(static_cast<char>(0xf0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    }
}

// The five predefined entities and numeric references; anything else stays as written.
void decodeReferences(std::string_view raw, std::string& out) {
    out.clear();
    out.reserve(raw.size());
    size_t i = 0;
    while (i < raw.size()) {
        const auto* amp = static_cast<const char*>(std::memchr(raw.data() + i, '&', raw.size() - i));
        if (!amp) {
            out.append(raw.substr(i));
            return;
        }
        const size_t at = static_cast<size_t>(amp - raw.data());
        out.append(raw.substr(i, at - i));
        i = at + 1;
        const auto semicolon = raw.substr(at, kReference).find(';');
        if (semicolon == raw.npos) {
            out.push_back('&');
            continue;
        }
        const auto name = raw.substr(at + 1, semicolon - 1);
        uint32_t cp = 0;
        if (name == "amp") cp = '&';
        else if (name == "lt") cp = '<';
        else if (name == "gt") cp = '>';
        else if (name == "quot") cp = '"';
        else if (name == "apos") cp = '\'';
        else if (name.size() >= 2 && name.front() == '#') {
            const bool hex = name[1] == 'x' || name[1] == 'X';
            for (const char c : name.substr(hex ? 2 : 1)) {
                const int digit = c >= '0' && c <= '9' ? c - '0' : hex && c >= 'a' && c <= 'f' ? c - 'a' + 10 : hex && c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                if (digit < 0) {
                    cp = 0;
                    break;
                }
                cp = cp * (hex ? 16 : 10) + static_cast<uint32_t>(digit);
                if (cp > 0x10ffff) {
                    cp = 0;
                    break;
                }
            }
            if (cp >= 0xd800 && cp < 0xe000) cp = 0;
        }
        if (!cp) {
            out.push_back('&');
            continue;
        }
        appendUtf8(out, cp);
        i = at + semicolon + 1;
    }
}

size_t parseAttributes(std::string_view s, Attribute (&out)[kAttributeLimit]) {
    size_t count = 0, i = 0;
    while (count < kAttributeLimit) {
        while (i < s.size() && (blank(s[i]) || s[i] == '/')) ++i;
        if (i >= s.size()) break;
        const size_t from = i;
        while (i < s.size() && !blank(s[i]) && s[i] != '=' && s[i] != '/') ++i;
        const auto name = s.substr(from, i - from);
        while (i < s.size() && blank(s[i])) ++i;
        std::string_view value;
        if (i < s.size() && s[i] == '=') {
            ++i;
            while (i < s.size() && blank(s[i])) ++i;
            if (i < s.size() && (s[i] == '"' || s[i] == '\'')) {
                const char quote = s[i++];
                const size_t stop = s.find(quote, i);
                value = s.substr(i, (stop == s.npos ? s.size() : stop) - i);
                i = stop == s.npos ? s.size() : stop + 1;
            } else {
                const size_t start = i;
                while (i < s.size() && !blank(s[i])) ++i;
                value = s.substr(start, i - start);
            }
        }
        if (!name.empty()) out[count++] = {name, value};
        else ++i;
    }
    return count;
}

class Scanner {
public:
    Scanner(const IByteStream& stream, Sink& sink, const Limits& limits)
        : stream_(stream), sink_(sink), limits_(limits), total_(std::min(stream.size(), limits.bytes)),
          clipped_(stream.size() > limits.bytes), started_(Clock::now()) {
        stack_.resize(std::min<size_t>(limits.depth, 64));
    }
    Outcome run();

private:
    using Clock = std::chrono::steady_clock;
    static constexpr auto npos = std::string_view::npos;

    const IByteStream& stream_;
    Sink& sink_;
    Limits limits_;
    uint64_t total_, offset_ = 0;
    bool clipped_;
    Clock::time_point started_;
    bool detected_ = false, done_ = false, halt_ = false;
    End end_ = End::complete;
    Coding coding_ = Coding::utf8;
    UINT page_ = 0;
    std::string window_, scratch_;
    std::wstring wide_;
    size_t pos_ = 0, depth_ = 0, events_ = 0;
    std::vector<std::string> stack_;

    [[nodiscard]] bool expired() const {
        return std::chrono::duration<double>(Clock::now() - started_).count() > limits_.seconds;
    }
    [[nodiscard]] std::string_view rest() const noexcept { return std::string_view(window_).substr(pos_); }
    bool fill();
    bool ensure(size_t bytes);
    size_t decode(const char* p, size_t n);
    void appendWide(const wchar_t* w, size_t count);
    void text(const char* p, size_t n, bool literal = false);
    void textUntilEnd();
    void markup();
    void tag();
    void skipUntil(std::string_view terminator, size_t from);
    void skipDeclaration();
    void cdata();
    [[nodiscard]] size_t findTagEnd(size_t from);
    void literalBracket();
    void closeTo(size_t index);
    void stop(End why) {
        end_ = why;
        halt_ = true;
    }
};

// Appends the next chunk, as UTF-8, to the window. False at the end of the data (end_ says why when it is not the
// document's own end).
bool Scanner::fill() {
    if (pos_) {
        window_.erase(0, pos_);
        pos_ = 0;
    }
    while (!done_) {
        if (offset_ >= total_) {
            if (clipped_) end_ = End::truncated;
            done_ = true;
            break;
        }
        if (expired()) {
            end_ = End::truncated;
            done_ = true;
            break;
        }
        const auto want = static_cast<size_t>(std::min<uint64_t>(kChunk, total_ - offset_));
        const auto chunk = stream_.read(offset_, want);
        if (!chunk || chunk->empty()) {
            end_ = End::unreadable;
            done_ = true;
            break;
        }
        const size_t before = window_.size();
        const size_t used = decode(reinterpret_cast<const char*>(chunk->data()), chunk->size());
        if (!used) {
            done_ = true;   // a lone trailing byte of a UTF-16 stream
            break;
        }
        offset_ += used;
        if (window_.size() > before) return true;
    }
    return false;
}

// Makes `bytes` bytes available from pos_ when the data has them; false at the end.
bool Scanner::ensure(size_t bytes) {
    while (window_.size() - pos_ < bytes)
        if (!fill()) return false;
    return true;
}

void Scanner::appendWide(const wchar_t* w, size_t count) {
    if (!count) return;
    const size_t old = window_.size();
    window_.resize(old + count * 3);
    const int written = WideCharToMultiByte(CP_UTF8, 0, w, static_cast<int>(count), window_.data() + old, static_cast<int>(count * 3), nullptr, nullptr);
    window_.resize(old + (written > 0 ? static_cast<size_t>(written) : 0));
}

// Converts the chunk to UTF-8 onto the window; returns how many of its bytes were used (a UTF-16 chunk stops before a
// split character, which is read again with the next one).
size_t Scanner::decode(const char* p, size_t n) {
    size_t skipped = 0;
    if (!detected_) {
        detected_ = true;
        const auto at = [&](size_t i) { return static_cast<unsigned char>(p[i]); };
        if (n >= 3 && at(0) == 0xef && at(1) == 0xbb && at(2) == 0xbf) skipped = 3;
        else if (n >= 2 && at(0) == 0xff && at(1) == 0xfe) coding_ = Coding::utf16le, skipped = 2;
        else if (n >= 2 && at(0) == 0xfe && at(1) == 0xff) coding_ = Coding::utf16be, skipped = 2;
        else if (n >= 4 && at(0) == '<' && at(1) == 0 && at(3) == 0) coding_ = Coding::utf16le;
        else if (n >= 4 && at(0) == 0 && at(1) == '<' && at(2) == 0) coding_ = Coding::utf16be;
        else if ((page_ = declaredPage(std::string_view(p, std::min<size_t>(n, 256)))) != 0) coding_ = Coding::page;
    }
    const char* data = p + skipped;
    size_t count = n - skipped;
    const bool last = offset_ + n >= total_;
    switch (coding_) {
    case Coding::utf8:
        window_.append(data, count);
        break;
    case Coding::page: {
        wide_.resize(count);
        const int converted = MultiByteToWideChar(page_, 0, data, static_cast<int>(count), wide_.data(), static_cast<int>(count));
        appendWide(wide_.data(), converted > 0 ? static_cast<size_t>(converted) : 0);
        break;
    }
    default: {
        const bool little = coding_ == Coding::utf16le;
        size_t units = count / 2;
        wide_.resize(units);
        for (size_t i = 0; i < units; ++i) {
            const auto a = static_cast<unsigned char>(data[2 * i]), b = static_cast<unsigned char>(data[2 * i + 1]);
            wide_[i] = static_cast<wchar_t>(little ? a | (b << 8) : (a << 8) | b);
        }
        if (!last && units && wide_[units - 1] >= 0xd800 && wide_[units - 1] < 0xdc00) --units;
        appendWide(wide_.data(), units);
        return skipped + units * 2;
    }
    }
    return skipped + count;
}

// `literal` text (CDATA) is delivered as it is, without resolving references.
void Scanner::text(const char* p, size_t n, bool literal) {
    if (!n || !depth_ || !sink_.wantsText()) return;
    if (literal || !std::memchr(p, '&', n)) {
        sink_.text(std::string_view(p, n));
        return;
    }
    decodeReferences(std::string_view(p, n), scratch_);
    sink_.text(scratch_);
}

// Character data up to the end of the window; a reference cut by the window end waits for the next one.
void Scanner::textUntilEnd() {
    const char* base = window_.data() + pos_;
    const size_t left = window_.size() - pos_;
    size_t n = left;
    if (!done_) {
        const size_t reach = std::min(left, kReference);
        for (size_t k = left; k > left - reach; --k)
            if (base[k - 1] == '&') {
                if (!std::memchr(base + k - 1, ';', left - (k - 1))) n = k - 1;
                break;
            }
    }
    text(base, n);
    pos_ += n;
    if (n < left) fill();
}

void Scanner::literalBracket() {
    text("<", 1);
    ++pos_;
}

void Scanner::skipUntil(std::string_view terminator, size_t from) {
    for (;;) {
        const auto tail = rest();
        const auto at = tail.find(terminator, std::min(from, tail.size()));
        if (at != npos) {
            pos_ += at + terminator.size();
            return;
        }
        // the terminator may straddle two windows: keep its possible beginning
        const size_t keep = terminator.size() - 1;
        pos_ += tail.size() > keep ? tail.size() - keep : 0;
        from = 0;
        if (!fill()) {
            pos_ = window_.size();
            return;
        }
    }
}

// <!DOCTYPE ...> and its internal subset: skipped, never interpreted (no entity is ever defined).
void Scanner::skipDeclaration() {
    int brackets = 0;
    char quote = 0;
    size_t i = 2;
    for (;;) {
        const auto tail = rest();
        for (; i < tail.size(); ++i) {
            const char c = tail[i];
            if (quote) {
                if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') quote = c;
            else if (c == '[') ++brackets;
            else if (c == ']') brackets = std::max(0, brackets - 1);
            else if (c == '>' && !brackets) {
                pos_ += i + 1;
                return;
            }
        }
        pos_ += tail.size();
        i = 0;
        if (!fill()) {
            pos_ = window_.size();
            return;
        }
    }
}

void Scanner::cdata() {
    pos_ += 9;
    for (;;) {
        const auto tail = rest();
        const auto at = tail.find("]]>");
        if (at != npos) {
            text(tail.data(), at, true);
            pos_ += at + 3;
            return;
        }
        const size_t take = tail.size() > 2 ? tail.size() - 2 : 0;
        text(tail.data(), take, true);
        pos_ += take;
        if (!fill()) {
            text(window_.data() + pos_, window_.size() - pos_, true);
            pos_ = window_.size();
            return;
        }
    }
}

// Offset (from pos_) of the '>' closing the tag that starts at pos_, ignoring the ones inside quotes.
size_t Scanner::findTagEnd(size_t from) {
    size_t i = from;
    char quote = 0;
    for (;;) {
        const auto tail = rest();
        for (; i < tail.size(); ++i) {
            const char c = tail[i];
            if (quote) {
                if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') quote = c;
            else if (c == '>') return i;
            else if (c == '<') return npos;
            if (i > kTagLimit) return npos;
        }
        if (!fill()) return npos;
    }
}

void Scanner::closeTo(size_t index) {
    while (depth_ > index) sink_.close(stack_[--depth_]);
}

void Scanner::tag() {
    const bool closing = window_[pos_ + 1] == '/';
    const size_t nameAt = closing ? 2 : 1;
    if (!ensure(nameAt + 1) || !nameStart(window_[pos_ + nameAt])) return literalBracket();
    const size_t gt = findTagEnd(nameAt);
    if (gt == npos) return literalBracket();

    auto inner = std::string_view(window_).substr(pos_ + nameAt, gt - nameAt);
    const auto consume = [&] { pos_ += gt + 1; };
    if (closing) {
        while (!inner.empty() && blank(inner.back())) inner.remove_suffix(1);
        const auto stop = inner.find_first_of(" \t\r\n");
        const auto name = inner.substr(0, stop);
        for (size_t k = depth_; k > 0; --k)
            if (stack_[k - 1] == name) {
                closeTo(k - 1);
                break;
            }
        return consume();
    }
    const bool selfClosing = inner.ends_with('/');
    if (selfClosing) inner.remove_suffix(1);
    size_t n = 0;
    while (n < inner.size() && !blank(inner[n]) && inner[n] != '/') ++n;
    const auto name = inner.substr(0, n);
    if (name.size() > kNameLimit) return consume();
    Attribute attributes[kAttributeLimit];
    const size_t count = parseAttributes(inner.substr(n), attributes);
    if (depth_ >= limits_.depth) {
        stop(End::tooDeep);
        return;
    }
    if (depth_ == stack_.size()) stack_.emplace_back();
    stack_[depth_++].assign(name);
    const bool go = sink_.open(name, std::span<const Attribute>(attributes, count));
    consume();
    if (!go) {
        stop(End::stopped);
        return;
    }
    if (selfClosing) closeTo(depth_ - 1);
}

void Scanner::markup() {
    ensure(9);
    const auto tail = rest();
    if (tail.starts_with("<!--")) return skipUntil("-->", 4);
    if (tail.starts_with("<![CDATA[")) return cdata();
    if (tail.starts_with("<?")) return skipUntil("?>", 2);
    if (tail.starts_with("<!")) return skipDeclaration();
    if (tail.size() < 2) return literalBracket();
    tag();
}

Outcome Scanner::run() {
    while (!halt_) {
        if (pos_ >= window_.size() && !fill()) break;
        const char* base = window_.data() + pos_;
        const size_t left = window_.size() - pos_;
        const auto* lt = static_cast<const char*>(std::memchr(base, '<', left));
        if (!lt) {
            textUntilEnd();
            continue;
        }
        if (lt != base) {
            text(base, static_cast<size_t>(lt - base));
            pos_ += static_cast<size_t>(lt - base);
        }
        markup();
        if ((++events_ & 0xfff) == 0 && expired()) stop(End::truncated);
    }
    if (end_ != End::stopped) closeTo(0);
    return {end_, offset_};
}
}

Outcome scan(const IByteStream& stream, Sink& sink, const Limits& limits) {
    try {
        Scanner scanner(stream, sink, limits);
        return scanner.run();
    } catch (const std::bad_alloc&) {
        return {End::unreadable, 0};
    }
}
}
