#pragma once
#include "scene_model.h"

// Bounded random access to a file and the small lexer both text formats (USDA, ASCII FBX) are read with.
#if ENABLE_EXTRA_3D
namespace eve::scene {
// A range-read stream (or a buffer) with a small block cache. Every failure is reported as `Corrupt`.
class Source {
public:
    static constexpr size_t block = 64 * 1024;
    // `prefix` is the already-read start of the stream (may be empty).
    explicit Source(const IByteStream& stream, Bytes prefix = {});
    explicit Source(Buffer memory);
    Source(const Source&) = delete;
    Source& operator=(const Source&) = delete;
    [[nodiscard]] uint64_t size() const noexcept { return size_; }
    void read(uint64_t offset, void* out, size_t length) const;
    [[nodiscard]] Buffer bytes(uint64_t offset, size_t length) const;
    template<class T> [[nodiscard]] T get(uint64_t offset) const {
        T value;
        read(offset, &value, sizeof value);
        return value;
    }
private:
    struct Slot {
        uint64_t index = UINT64_MAX, used = 0;
        Buffer data;
    };
    const Slot& load(uint64_t index) const;
    const IByteStream* stream_ = nullptr;
    Buffer memory_;
    uint64_t size_ = 0;
    mutable std::array<Slot, 16> slots_;
    mutable uint64_t tick_ = 0;
};

// Sequential characters from a Source; the deadline is checked on every refill.
class TextReader {
public:
    static constexpr size_t chunk = 256 * 1024;
    TextReader(const Source& source, const Deadline& deadline, uint64_t offset = 0);
    [[nodiscard]] int peek() {
        if (pos_ == len_ && !fill()) return -1;
        return static_cast<unsigned char>(buf_[pos_]);
    }
    int get() {
        const int c = peek();
        if (c >= 0) ++pos_;
        return c;
    }
    [[nodiscard]] uint64_t position() const noexcept { return next_ - (len_ - pos_); }
private:
    bool fill();
    const Source& source_;
    const Deadline& deadline_;
    std::vector<char> buf_;
    size_t pos_ = 0, len_ = 0;
    uint64_t next_ = 0;
};

enum class Dialect { usd, fbx };

namespace text {
[[nodiscard]] inline bool space(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
[[nodiscard]] inline bool digit(int c) { return c >= '0' && c <= '9'; }
[[nodiscard]] bool wordChar(int c, Dialect dialect);    // letters, digits and _ . + - | $ (plus : in USD)
void skipSpace(TextReader& in, Dialect dialect);        // blanks, newlines and comment lines
void skipBlanks(TextReader& in);                        // spaces, tabs and carriage returns only
void skipLine(TextReader& in);
[[nodiscard]] std::string word(TextReader& in, Dialect dialect, size_t cap = 256);
// At the opening quote: "text", 'text' or triple-quoted; returns the unescaped start of the content (at most `cap`).
[[nodiscard]] std::string quoted(TextReader& in, size_t cap = 1 << 16);
// Consumes a number (or inf/nan); false when the token is not one.
[[nodiscard]] bool number(TextReader& in, double& out, Dialect dialect = Dialect::usd);
[[nodiscard]] inline bool numberStart(int c) { return digit(c) || c == '-' || c == '+' || c == '.' || c == 'i' || c == 'n'; }
// Skips one value: a bracketed group, a string, a path, an asset, or a single word, number or symbol.
void skipValue(TextReader& in, Dialect dialect);
// Reads one value (a bare number, or brackets nested to any depth) as a flat list; anything else is skipped.
// False when more than `cap` numbers were present (the rest is dropped).
template<class T> [[nodiscard]] bool numbers(TextReader& in, std::vector<T>& out, size_t cap, Dialect dialect);
// FBX ASCII: numbers separated by commas up to the next character that is not part of the list.
template<class T> [[nodiscard]] bool list(TextReader& in, std::vector<T>& out, size_t cap, Dialect dialect);
}
}
#endif
