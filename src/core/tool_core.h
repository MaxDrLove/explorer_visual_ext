#pragma once
#if ENABLE_EXTRA_3D
#include "core.h"
#include <charconv>
#include <chrono>
#include <cmath>
#include <limits>
#include <optional>

// Shared pieces of the G-code, DXF, STEP and IGES readers: a polyline container, bounded ranged reads and the
// small text helpers they all need. Everything here is bounded by caller-supplied limits.
namespace eve::tool {
using Clock = std::chrono::steady_clock;
using Text = std::string_view;

struct Vec {
    double x{}, y{}, z{};
};
struct Point {
    float x{}, y{}, z{};
};
// A polyline of `count` points starting at `first`. `height` makes the colour follow z instead of `color`.
struct Strand {
    uint32_t first{}, count{}, color{};
    bool height{};
};

// Polylines in one point pool. Points are kept relative to the first point so that large CAD coordinates keep
// their precision in 32-bit floats; `lo`/`hi` are the exact bounds in world units.
class Wire {
public:
    std::vector<Point> points;
    std::vector<Strand> strands;
    Vec origin{}, lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
    size_t maxPoints = 2'000'000;
    bool full = false;      // the point cap was reached and geometry was dropped
    bool rejected = false;  // a non-finite or absurd coordinate was refused

    void begin(uint32_t color = 0, bool height = false) noexcept {
        start_ = points.size();
        color_ = color;
        height_ = height;
    }
    bool add(double x, double y, double z = 0) {
        if (!(std::abs(x) < 1e15 && std::abs(y) < 1e15 && std::abs(z) < 1e15)) {
            rejected = true;
            return false;
        }
        if (points.size() >= maxPoints) {
            full = true;
            return false;
        }
        if (points.empty()) origin = {x, y, z};
        points.push_back({static_cast<float>(x - origin.x), static_cast<float>(y - origin.y),
                          static_cast<float>(z - origin.z)});
        lo = {std::min(lo.x, x), std::min(lo.y, y), std::min(lo.z, z)};
        hi = {std::max(hi.x, x), std::max(hi.y, y), std::max(hi.z, z)};
        return true;
    }
    void end() {
        if (points.size() > start_) {
            strands.push_back({static_cast<uint32_t>(start_), static_cast<uint32_t>(points.size() - start_), color_, height_});
            start_ = points.size();
        }
    }
    [[nodiscard]] bool empty() const noexcept { return strands.empty(); }
    [[nodiscard]] Vec at(const Point& p) const noexcept {
        return {origin.x + p.x, origin.y + p.y, origin.z + p.z};
    }

private:
    size_t start_ = 0;
    uint32_t color_ = 0;
    bool height_ = false;
};

// Ranged access to a stream that remembers how much was asked for, so that callers can honour a byte budget.
class Reader {
public:
    Reader(const IByteStream& stream, uint64_t limit) : stream_(stream), limit_(limit) {}
    [[nodiscard]] uint64_t size() const { return stream_.size(); }
    [[nodiscard]] uint64_t requested() const noexcept { return requested_; }
    [[nodiscard]] uint64_t remaining() const noexcept { return limit_ > requested_ ? limit_ - requested_ : 0; }
    // Clamped to the file and to the remaining budget; a failing read yields no bytes and sets `failed`.
    [[nodiscard]] Buffer read(uint64_t offset, size_t length) {
        const auto total = stream_.size();
        if (offset >= total) return {};
        length = static_cast<size_t>(std::min<uint64_t>({length, total - offset, remaining(), maxInput}));
        if (!length) return {};
        requested_ += length;
        auto data = stream_.read(offset, length);
        if (!data) {
            failed = true;
            return {};
        }
        return std::move(*data);
    }
    bool failed = false;

private:
    const IByteStream& stream_;
    uint64_t limit_, requested_ = 0;
};

struct Deadline {
    Clock::time_point end;
    explicit Deadline(std::chrono::milliseconds budget) : end(Clock::now() + budget) {}
    [[nodiscard]] bool expired() const { return Clock::now() >= end; }
};

[[nodiscard]] inline Text trim(Text s) noexcept {
    while (!s.empty() && (static_cast<unsigned char>(s.front()) <= ' ')) s.remove_prefix(1);
    while (!s.empty() && (static_cast<unsigned char>(s.back()) <= ' ')) s.remove_suffix(1);
    return s;
}
[[nodiscard]] inline char lowerChar(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
[[nodiscard]] inline bool iequals(Text a, Text b) noexcept {
    return a.size() == b.size() && std::ranges::equal(a, b, [](char x, char y) { return lowerChar(x) == lowerChar(y); });
}
[[nodiscard]] inline bool istarts(Text a, Text prefix) noexcept {
    return a.size() >= prefix.size() && iequals(a.substr(0, prefix.size()), prefix);
}
[[nodiscard]] inline std::string lowered(Text s) {
    std::string out(s);
    for (auto& c : out) c = lowerChar(c);
    return out;
}
[[nodiscard]] inline bool digit(char c) noexcept { return c >= '0' && c <= '9'; }

// Whole-token decimal number ("1.5", "-.5e3", "+2."); std::from_chars rejects a leading '+'.
[[nodiscard]] inline std::optional<double> parseNumber(Text s) noexcept {
    s = trim(s);
    if (s.empty()) return std::nullopt;
    if (s.front() == '+') s.remove_prefix(1);
    if (s.empty() || s.front() == '+') return std::nullopt;
    double value{};
    const auto [end, rc] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (rc != std::errc{} || end != s.data() + s.size() || !std::isfinite(value)) return std::nullopt;
    return value;
}
// Leading number of a token ("12.5mm" -> 12.5); `used` receives the characters consumed.
[[nodiscard]] inline std::optional<double> prefixNumber(Text s, size_t* used = nullptr) noexcept {
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    const size_t begin = i;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
    const size_t digits = i;
    while (i < s.size() && digit(s[i])) ++i;
    if (i < s.size() && s[i] == '.') {
        ++i;
        while (i < s.size() && digit(s[i])) ++i;
    }
    if (i == digits || (i == digits + 1 && s[digits] == '.')) return std::nullopt;
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        size_t j = i + 1;
        if (j < s.size() && (s[j] == '+' || s[j] == '-')) ++j;
        if (j < s.size() && digit(s[j])) {
            while (j < s.size() && digit(s[j])) ++j;
            i = j;
        }
    }
    const auto value = parseNumber(s.substr(begin, i - begin));
    if (value && used) *used = i;
    return value;
}

// Palette shared by the renderers: an ordinary blue-to-red ramp, darker on light backgrounds.
[[nodiscard]] inline UINT ramp(double t, bool light) noexcept {
    static constexpr UINT dark[]{0x2f6bff, 0x1fc8e6, 0x3ddc84, 0xf5d020, 0xff5a36};
    static constexpr UINT pale[]{0x2a55d0, 0x0f8fb0, 0x1a9a5a, 0xc99a00, 0xd9381e};
    const auto& stops = light ? pale : dark;
    t = std::isfinite(t) ? std::clamp(t, 0., 1.) : 0.;
    const double position = t * 4;
    const auto i = std::min<size_t>(static_cast<size_t>(position), 3);
    const double f = position - static_cast<double>(i);
    auto mix = [&](unsigned shift) {
        const double a = (stops[i] >> shift) & 255, b = (stops[i + 1] >> shift) & 255;
        return static_cast<UINT>(std::lround(a + (b - a) * f)) & 255;
    };
    return mix(16) << 16 | mix(8) << 8 | mix(0);
}
}
#endif
