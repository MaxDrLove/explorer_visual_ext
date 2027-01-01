#include "scene_source.h"

#include <charconv>

#if ENABLE_EXTRA_3D
namespace eve::scene {
Source::Source(const IByteStream& stream, Bytes prefix) : stream_(&stream), size_(stream.size()) {
    const size_t first = static_cast<size_t>(std::min<uint64_t>(block, size_));
    if (first && prefix.size() >= first) {
        slots_[0].index = 0;
        slots_[0].used = ++tick_;
        slots_[0].data.assign(prefix.begin(), prefix.begin() + first);
    }
}

Source::Source(Buffer memory) : memory_(std::move(memory)), size_(memory_.size()) {}

const Source::Slot& Source::load(uint64_t index) const {
    Slot* victim = &slots_[0];
    for (auto& slot : slots_) {
        if (slot.index == index) {
            slot.used = ++tick_;
            return slot;
        }
        if (slot.used < victim->used) victim = &slot;
    }
    const uint64_t start = index * block;
    const auto length = static_cast<size_t>(std::min<uint64_t>(block, size_ - start));
    auto got = stream_->read(start, length);
    if (!got || got->size() != length) corrupt("Read failed");
    victim->index = index;
    victim->used = ++tick_;
    victim->data = std::move(*got);
    return *victim;
}

void Source::read(uint64_t offset, void* out, size_t length) const {
    if (offset > size_ || length > size_ - offset) corrupt("Read past the end");
    auto* dst = static_cast<std::byte*>(out);
    if (!length) return;
    if (!stream_) {
        std::memcpy(dst, memory_.data() + offset, length);
        return;
    }
    if (length >= 4 * block) {
        constexpr size_t part = 8 * MiB;
        while (length) {
            const size_t n = std::min(length, part);
            auto got = stream_->read(offset, n);
            if (!got || got->size() != n) corrupt("Read failed");
            std::memcpy(dst, got->data(), n);
            dst += n;
            offset += n;
            length -= n;
        }
        return;
    }
    while (length) {
        const Slot& slot = load(offset / block);
        const auto inside = static_cast<size_t>(offset % block);
        const size_t n = std::min(length, slot.data.size() - inside);
        if (!n) corrupt("Read failed");
        std::memcpy(dst, slot.data.data() + inside, n);
        dst += n;
        offset += n;
        length -= n;
    }
}

Buffer Source::bytes(uint64_t offset, size_t length) const {
    if (offset > size_ || length > size_ - offset) corrupt("Read past the end");
    Buffer out(length);
    read(offset, out.data(), length);
    return out;
}

TextReader::TextReader(const Source& source, const Deadline& deadline, uint64_t offset)
    : source_(source), deadline_(deadline), buf_(chunk), next_(offset) {}

bool TextReader::fill() {
    deadline_.now();
    pos_ = len_ = 0;
    if (next_ >= source_.size()) return false;
    const auto n = static_cast<size_t>(std::min<uint64_t>(chunk, source_.size() - next_));
    source_.read(next_, buf_.data(), n);
    next_ += n;
    len_ = n;
    return true;
}

namespace text {
namespace {
constexpr bool letter(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
constexpr int commentOf(Dialect dialect) { return dialect == Dialect::usd ? '#' : ';'; }

template<class T> T convert(double value) {
    if constexpr (std::is_floating_point_v<T>) {
        return static_cast<T>(value);
    } else {
        if (!(value == value)) return 0;
        constexpr auto lo = std::max(static_cast<double>(std::numeric_limits<T>::min()), -9.2e18);
        constexpr auto hi = std::min(static_cast<double>(std::numeric_limits<T>::max()), 9.2e18);
        return static_cast<T>(std::clamp(value, lo, hi));
    }
}

void skipQuoted(TextReader& in) { (void)quoted(in, 0); }

// At '@': @path@ or @@@path@@@.
void skipAsset(TextReader& in) {
    in.get();
    int run = 0;
    if (in.peek() == '@') {
        in.get();
        if (in.peek() != '@') return;
        in.get();
        for (int c; (c = in.get()) >= 0;) {
            run = c == '@' ? run + 1 : 0;
            if (run == 3) return;
        }
        return;
    }
    for (int c; (c = in.peek()) >= 0 && c != '@' && c != '\n'; in.get()) {}
    if (in.peek() == '@') in.get();
}

// At '<': <path>.
void skipPath(TextReader& in) {
    in.get();
    for (int c; (c = in.peek()) >= 0 && c != '>' && c != '\n'; in.get()) {}
    if (in.peek() == '>') in.get();
}
}

bool wordChar(int c, Dialect dialect) {
    return digit(c) || letter(c) || c == '_' || c == '.' || c == '-' || c == '+' || c == '|' || c == '$' || c >= 0x80 ||
           (dialect == Dialect::usd && c == ':');
}

void skipLine(TextReader& in) {
    for (int c; (c = in.get()) >= 0 && c != '\n';) {}
}

void skipSpace(TextReader& in, Dialect dialect) {
    const int comment = commentOf(dialect);
    for (int c; (c = in.peek()) >= 0;) {
        if (space(c)) in.get();
        else if (c == comment) skipLine(in);
        else break;
    }
}

void skipBlanks(TextReader& in) {
    for (int c; (c = in.peek()) == ' ' || c == '\t' || c == '\r';) in.get();
}

std::string word(TextReader& in, Dialect dialect, size_t cap) {
    std::string out;
    for (int c; (c = in.peek()) >= 0 && wordChar(c, dialect); in.get())
        if (out.size() < cap) out.push_back(static_cast<char>(c));
    return out;
}

std::string quoted(TextReader& in, size_t cap) {
    std::string out;
    const int q = in.get();
    if (q != '"' && q != '\'') return out;
    const auto put = [&](int c) {
        if (out.size() < cap) out.push_back(static_cast<char>(c));
    };
    const auto escape = [&] {
        const int e = in.get();
        switch (e) {
        case 'n': put('\n'); break;
        case 't': put('\t'); break;
        case 'r': put('\r'); break;
        case -1: break;
        default: put(e);
        }
    };
    if (in.peek() == q) {
        in.get();
        if (in.peek() != q) return out;     // ""
        in.get();
        int run = 0;
        for (int c; (c = in.get()) >= 0;) {
            if (c == q) {
                if (++run == 3) break;
                continue;
            }
            for (; run; --run) put(q);
            if (c == '\\') escape();
            else put(c);
        }
        return out;
    }
    for (int c; (c = in.get()) >= 0 && c != q && c != '\n';) {
        if (c == '\\') escape();
        else put(c);
    }
    return out;
}

bool number(TextReader& in, double& out, Dialect dialect) {
    char token[64];
    size_t n = 0;
    bool overlong = false;
    if (in.peek() == '+') in.get();
    for (int c; (c = in.peek()) >= 0 && (digit(c) || letter(c) || c == '.' || c == '-' || c == '+' || c == '_'); in.get()) {
        if (n < sizeof token) token[n++] = static_cast<char>(c);
        else overlong = true;
    }
    if (n && dialect == Dialect::fbx && in.peek() == '#') {     // 1.#QNAN and -1.#INF, printed by old Windows runtimes
        for (int c; (c = in.peek()) == '#' || letter(c); in.get()) {}
        out = std::numeric_limits<double>::quiet_NaN();
        return true;
    }
    if (!n || overlong) return false;
    const size_t sign = token[0] == '-';
    bool plain = n > sign && n - sign <= 18;
    for (size_t i = sign; i < n && plain; ++i) plain = digit(static_cast<unsigned char>(token[i]));
    if (plain) {
        int64_t v = 0;
        for (size_t i = sign; i < n; ++i) v = v * 10 + (token[i] - '0');
        out = sign ? -static_cast<double>(v) : static_cast<double>(v);
        return true;
    }
    const auto [end, error] = std::from_chars(token, token + n, out);
    return error == std::errc{} && end == token + n;
}

void skipValue(TextReader& in, Dialect dialect) {
    skipSpace(in, dialect);
    const int first = in.peek();
    if (first < 0) return;
    const auto single = [&](int c) {
        if (c == '"' || c == '\'') skipQuoted(in);
        else if (c == '@' && dialect == Dialect::usd) skipAsset(in);
        else if (c == '<' && dialect == Dialect::usd) skipPath(in);
        else if (wordChar(c, dialect)) (void)word(in, dialect, 0);
        else in.get();
    };
    if (first != '[' && first != '(' && first != '{') {
        single(first);
        return;
    }
    size_t depth = 0;
    for (int c; (c = in.peek()) >= 0;) {
        if (c == '[' || c == '(' || c == '{') {
            in.get();
            ++depth;
        } else if (c == ']' || c == ')' || c == '}') {
            in.get();
            if (--depth == 0) return;
        } else if (c == commentOf(dialect)) {
            skipLine(in);
        } else {
            single(c);
        }
    }
}

template<class T> bool numbers(TextReader& in, std::vector<T>& out, size_t cap, Dialect dialect) {
    bool whole = true;
    const auto take = [&] {
        double v;
        if (!number(in, v, dialect)) return;
        if (out.size() < cap) out.push_back(convert<T>(v));
        else whole = false;
    };
    skipSpace(in, dialect);
    int c = in.peek();
    if (c != '[' && c != '(') {
        if (numberStart(c)) take();
        else skipValue(in, dialect);
        return whole;
    }
    size_t depth = 0;
    for (; (c = in.peek()) >= 0; skipSpace(in, dialect)) {
        if (c == '[' || c == '(') {
            in.get();
            ++depth;
        } else if (c == ']' || c == ')') {
            in.get();
            if (--depth == 0) break;
        } else if (c == ',') {
            in.get();
        } else if (numberStart(c)) {
            take();
        } else {
            skipValue(in, dialect);
        }
    }
    return whole;
}

template<class T> bool list(TextReader& in, std::vector<T>& out, size_t cap, Dialect dialect) {
    bool whole = true;
    for (;;) {
        skipSpace(in, dialect);
        const int c = in.peek();
        if (c == ',') {
            in.get();
            continue;
        }
        if (!numberStart(c)) break;
        double v;
        if (!number(in, v, dialect)) continue;
        if (out.size() < cap) out.push_back(convert<T>(v));
        else whole = false;
    }
    return whole;
}

template bool numbers<float>(TextReader&, std::vector<float>&, size_t, Dialect);
template bool numbers<double>(TextReader&, std::vector<double>&, size_t, Dialect);
template bool numbers<int32_t>(TextReader&, std::vector<int32_t>&, size_t, Dialect);
template bool numbers<int64_t>(TextReader&, std::vector<int64_t>&, size_t, Dialect);
template bool list<float>(TextReader&, std::vector<float>&, size_t, Dialect);
template bool list<double>(TextReader&, std::vector<double>&, size_t, Dialect);
template bool list<int32_t>(TextReader&, std::vector<int32_t>&, size_t, Dialect);
template bool list<int64_t>(TextReader&, std::vector<int64_t>&, size_t, Dialect);
}
}
#endif
