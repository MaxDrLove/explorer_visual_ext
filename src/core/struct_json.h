#pragma once
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>

// A validate-then-walk JSON reader. `validate` checks the whole text once (iteratively, with a depth limit) and
// `Value` cursors then walk it in place, so a 64 MiB notebook never becomes a tree of millions of nodes and nothing
// here recurses on the nesting of the input.
namespace eve::structured::json {
enum class Type : uint8_t { invalid, null, boolean, number, string, array, object };

struct Status {
    bool valid{}, tooDeep{};
    size_t begin{};   // offset of the root value (after an optional BOM and whitespace)
    size_t depth{};   // deepest nesting seen
};
// Strict structure (NaN, Infinity and raw control characters inside strings are tolerated).
[[nodiscard]] Status validate(std::string_view text, size_t maxDepth = 128);
// Decodes the escapes of a string body to UTF-8; lone surrogates become U+FFFD. Stops after `limit` bytes.
[[nodiscard]] std::string unescape(std::string_view raw, size_t limit = std::string::npos);

namespace detail {
[[nodiscard]] inline bool space(char c) noexcept { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }
[[nodiscard]] inline const char* skipSpace(const char* p, const char* end) noexcept {
    while (p < end && space(*p)) ++p;
    return p;
}
// `p` is at the opening quote; returns the position after the closing quote.
[[nodiscard]] inline const char* skipString(const char* p, const char* end) noexcept {
    ++p;
    while (p < end) {
        const char c = *p;
        if (c == '"') return p + 1;
        p += c == '\\' ? 2 : 1;
    }
    return end;
}
[[nodiscard]] inline const char* skipScalar(const char* p, const char* end) noexcept {
    while (p < end && !space(*p) && *p != ',' && *p != ']' && *p != '}') ++p;
    return p;
}
[[nodiscard]] inline const char* skipValue(const char* p, const char* end) noexcept {
    p = skipSpace(p, end);
    if (p >= end) return end;
    if (*p == '"') return skipString(p, end);
    if (*p != '{' && *p != '[') return skipScalar(p, end);
    size_t depth = 0;
    while (p < end) {
        const char c = *p;
        if (c == '"') {
            p = skipString(p, end);
            continue;
        }
        if (c == '{' || c == '[') ++depth;
        else if ((c == '}' || c == ']') && --depth == 0) return p + 1;
        ++p;
    }
    return end;
}
template<class F, class... A> bool keepGoing(F& f, A&&... args) {
    if constexpr (std::is_same_v<std::invoke_result_t<F&, A...>, bool>) return f(std::forward<A>(args)...);
    else {
        f(std::forward<A>(args)...);
        return true;
    }
}
}

class Value {
    const char* p_{};
    const char* end_{};
public:
    Value() = default;
    Value(const char* p, const char* end) noexcept : p_(p), end_(end) {}
    [[nodiscard]] bool valid() const noexcept { return p_ && p_ < end_; }
    explicit operator bool() const noexcept { return valid(); }
    [[nodiscard]] Type type() const noexcept {
        if (!valid()) return Type::invalid;
        switch (*p_) {
        case '{': return Type::object;
        case '[': return Type::array;
        case '"': return Type::string;
        case 't': case 'f': return Type::boolean;
        case 'n': return Type::null;
        default: return Type::number;
        }
    }
    [[nodiscard]] bool is(Type t) const noexcept { return type() == t; }
    [[nodiscard]] bool isString() const noexcept { return type() == Type::string; }
    [[nodiscard]] bool isArray() const noexcept { return type() == Type::array; }
    [[nodiscard]] bool isObject() const noexcept { return type() == Type::object; }
    [[nodiscard]] bool isNumber() const noexcept { return type() == Type::number; }
    [[nodiscard]] bool isTrue() const noexcept { return valid() && *p_ == 't'; }

    [[nodiscard]] const char* next() const noexcept { return detail::skipValue(p_, end_); }
    // The exact source text of this value.
    [[nodiscard]] std::string_view source() const noexcept {
        return valid() ? std::string_view(p_, static_cast<size_t>(next() - p_)) : std::string_view{};
    }
    [[nodiscard]] std::optional<double> number() const noexcept {
        if (type() != Type::number) return std::nullopt;
        const char* stop = detail::skipScalar(p_, end_);
        if (*p_ == 'N') return std::numeric_limits<double>::quiet_NaN();
        if (*p_ == 'I') return std::numeric_limits<double>::infinity();
        if (*p_ == '-' && p_ + 1 < stop && p_[1] == 'I') return -std::numeric_limits<double>::infinity();
        double v{};
        const auto [ptr, ec] = std::from_chars(p_, stop, v);
        if (ec == std::errc::result_out_of_range) return std::signbit(v) ? -std::numeric_limits<double>::max()
                                                                           : std::numeric_limits<double>::max();
        if (ec != std::errc{} || ptr == p_) return std::nullopt;
        return v;
    }
    [[nodiscard]] std::optional<int64_t> integer() const noexcept {
        const auto v = number();
        if (!v || !std::isfinite(*v) || std::fabs(*v) > 9.0e15) return std::nullopt;
        return static_cast<int64_t>(*v);
    }
    // String body as written (escapes not decoded); empty for other types.
    [[nodiscard]] std::string_view raw() const noexcept {
        if (type() != Type::string) return {};
        const char* stop = detail::skipString(p_, end_);
        if (stop <= p_ + 1) return {};
        return std::string_view(p_ + 1, static_cast<size_t>(stop - p_) - (stop[-1] == '"' ? 2 : 1));
    }
    [[nodiscard]] std::string string(size_t limit = std::string::npos) const { return unescape(raw(), limit); }

    // Array elements, in order. The callback may return bool (false stops) or nothing.
    template<class F> void elements(F&& f) const {
        if (type() != Type::array) return;
        const char* p = detail::skipSpace(p_ + 1, end_);
        while (p < end_ && *p != ']') {
            const Value v(p, end_);
            if (!detail::keepGoing(f, v)) return;
            p = detail::skipSpace(v.next(), end_);
            if (p < end_ && *p == ',') p = detail::skipSpace(p + 1, end_);
        }
    }
    // Object members in order: f(key, value). Keys with escapes are decoded before the call.
    template<class F> void members(F&& f) const {
        if (type() != Type::object) return;
        const char* p = detail::skipSpace(p_ + 1, end_);
        while (p < end_ && *p == '"') {
            const char* stop = detail::skipString(p, end_);
            const std::string_view raw(p + 1, static_cast<size_t>(stop - p) - (stop[-1] == '"' ? 2 : 1));
            p = detail::skipSpace(stop, end_);
            if (p >= end_ || *p != ':') return;
            p = detail::skipSpace(p + 1, end_);
            const Value v(p, end_);
            const bool more = raw.find('\\') == raw.npos ? detail::keepGoing(f, raw, v)
                                                         : detail::keepGoing(f, std::string_view(unescape(raw, 256)), v);
            if (!more) return;
            p = detail::skipSpace(v.next(), end_);
            if (p < end_ && *p == ',') p = detail::skipSpace(p + 1, end_);
        }
    }
    [[nodiscard]] Value member(std::string_view key) const {
        Value found;
        members([&](std::string_view k, Value v) {
            if (k != key) return true;
            found = v;
            return false;
        });
        return found;
    }
    [[nodiscard]] size_t count() const {
        size_t n = 0;
        if (type() == Type::array) elements([&](Value) { ++n; });
        else members([&](std::string_view, Value) { ++n; });
        return n;
    }
};

// Validates `text` and returns a cursor at the root value.
struct Parsed {
    Status status;
    Value root;
};
[[nodiscard]] inline Parsed parse(std::string_view text, size_t maxDepth = 128) {
    Parsed parsed{validate(text, maxDepth), {}};
    if (parsed.status.valid) parsed.root = Value(text.data() + parsed.status.begin, text.data() + text.size());
    return parsed;
}
}
