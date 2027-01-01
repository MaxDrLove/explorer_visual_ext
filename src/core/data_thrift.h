#pragma once
#include "core.h"
#include <bit>
// Bounded reader of the Thrift Compact Protocol, enough to walk Parquet metadata and page headers. Every failure
// (truncation, bad type, nesting bomb, oversized length) sets a sticky flag and makes all later reads return zeros,
// so callers parse straight through and test good() once at the end.
namespace eve::data::thrift {
enum Type : uint8_t { stop, boolTrue, boolFalse, byte, i16, i32, i64, real, binary, list, set, map, record };

struct Field {
    uint8_t type{};
    int16_t id{};
    [[nodiscard]] bool flag() const noexcept { return type == boolTrue; }
};
struct Sequence {
    uint8_t type{};
    size_t size{};
};

class Reader {
public:
    static constexpr size_t maxDepth = 24;

    explicit Reader(Bytes data) noexcept : data_(data) {}
    [[nodiscard]] bool good() const noexcept { return !bad_; }
    [[nodiscard]] size_t position() const noexcept { return pos_; }
    [[nodiscard]] size_t remaining() const noexcept { return data_.size() - pos_; }
    void fault() noexcept { bad_ = true; }

    [[nodiscard]] uint8_t octet() noexcept {
        if (pos_ >= data_.size()) {
            bad_ = true;
            return 0;
        }
        return std::to_integer<uint8_t>(data_[pos_++]);
    }
    [[nodiscard]] uint64_t varint() noexcept {
        uint64_t value = 0;
        for (unsigned shift = 0; shift < 64; shift += 7) {
            const auto b = octet();
            if (bad_) return 0;
            value |= static_cast<uint64_t>(b & 0x7f) << shift;
            if (!(b & 0x80)) return value;
        }
        bad_ = true;
        return 0;
    }
    [[nodiscard]] int64_t zigzag() noexcept {
        const auto v = varint();
        return static_cast<int64_t>(v >> 1) ^ -static_cast<int64_t>(v & 1);
    }
    [[nodiscard]] std::string_view text() noexcept {
        const auto length = varint();
        if (bad_ || length > remaining()) {
            bad_ = true;
            return {};
        }
        const auto out = chars(data_.subspan(pos_, static_cast<size_t>(length)));
        pos_ += static_cast<size_t>(length);
        return out;
    }
    [[nodiscard]] double real64() noexcept {
        if (remaining() < 8) {
            bad_ = true;
            return 0;
        }
        uint64_t bits = 0;
        for (size_t i = 0; i < 8; ++i) bits |= static_cast<uint64_t>(std::to_integer<uint8_t>(data_[pos_ + i])) << (8 * i);
        pos_ += 8;
        return std::bit_cast<double>(bits);
    }

    // Typed reads: a value of another type is skipped and reported as false.
    bool read(const Field& f, int64_t& out) noexcept {
        if (f.type == byte) out = static_cast<int8_t>(octet());
        else if (f.type == i16 || f.type == i32 || f.type == i64) out = zigzag();
        else return skip(f), false;
        return !bad_;
    }
    bool read(const Field& f, std::string& out) {
        if (f.type != binary) return skip(f), false;
        const auto v = text();
        if (!bad_) out.assign(v);
        return !bad_;
    }
    bool read(const Field& f, bool& out) noexcept {
        if (f.type != boolTrue && f.type != boolFalse) return skip(f), false;
        out = f.flag();
        return true;
    }

    // Visits the fields of the struct that starts here; the body must consume (or skip) each field's value.
    template<class Body> void each(Body&& body) {
        if (bad_ || depth_ >= maxDepth) {
            bad_ = true;
            return;
        }
        ++depth_;
        int16_t last = 0;
        for (;;) {
            const auto header = octet();
            if (bad_ || header == stop) break;
            const auto type = static_cast<uint8_t>(header & 0x0f);
            const auto delta = static_cast<unsigned>(header >> 4);
            Field f{type, 0};
            f.id = delta ? static_cast<int16_t>(last + delta) : static_cast<int16_t>(zigzag());
            if (bad_ || type > record) {
                bad_ = true;
                break;
            }
            last = f.id;
            body(f);
            if (bad_) break;
        }
        --depth_;
    }
    // Header of a list or set. A list cannot hold more elements than there are bytes left (each takes at least one).
    [[nodiscard]] Sequence sequence() noexcept {
        const auto head = octet();
        Sequence s{static_cast<uint8_t>(head & 0x0f), static_cast<size_t>(head >> 4)};
        if (s.size == 15) {
            const auto n = varint();
            s.size = n > remaining() ? remaining() + 1 : static_cast<size_t>(n);
        }
        if (bad_ || s.size > remaining()) {
            bad_ = true;
            s.size = 0;
        }
        return s;
    }
    // Elements of a list: booleans take one byte there, unlike in a field header.
    [[nodiscard]] int64_t element(uint8_t type) noexcept {
        if (type == boolTrue || type == boolFalse) return octet() == 1;
        if (type == byte) return static_cast<int8_t>(octet());
        if (type == i16 || type == i32 || type == i64) return zigzag();
        bad_ = true;
        return 0;
    }

    void skip(const Field& f) noexcept { skip(f.type, false); }
    void skip(uint8_t type, bool inSequence) noexcept {
        if (bad_) return;
        if (depth_ >= maxDepth) {
            bad_ = true;
            return;
        }
        switch (type) {
        case boolTrue:
        case boolFalse:
            if (inSequence) (void)octet();
            break;
        case byte: (void)octet(); break;
        case i16:
        case i32:
        case i64: (void)varint(); break;
        case real:
            if (remaining() < 8) bad_ = true;
            else pos_ += 8;
            break;
        case binary: (void)text(); break;
        case list:
        case set: {
            const auto s = sequence();
            ++depth_;
            for (size_t i = 0; i < s.size && !bad_; ++i) skip(s.type, true);
            --depth_;
            break;
        }
        case map: {
            const auto n = varint();
            if (bad_ || n == 0) break;
            if (n > remaining()) {
                bad_ = true;
                break;
            }
            const auto types = octet();
            ++depth_;
            for (uint64_t i = 0; i < n && !bad_; ++i) {
                skip(static_cast<uint8_t>(types >> 4), true);
                skip(static_cast<uint8_t>(types & 0x0f), true);
            }
            --depth_;
            break;
        }
        case record: each([&](const Field& f) { skip(f.type, false); }); break;
        default: bad_ = true;
        }
    }

private:
    Bytes data_;
    size_t pos_{}, depth_{};
    bool bad_{};
};
}
