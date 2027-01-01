#pragma once
#include "binary_info.h"
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <unordered_map>

// Shared by the PE and Embedded OpenType inspectors: a bounded, cached reader over an IByteStream, bounds-checked
// little-endian access to what it returns, and the text and number formatting of the reports. Every offset, size and
// count the inspectors meet comes from a hostile file; nothing here trusts one.
namespace eve::binfo::detail {
inline constexpr uint64_t readBudget = 4 * MiB;   // bytes one inspection may fetch from the stream
inline constexpr size_t oneRead = MiB;            // the longest range one stream read may ask for
inline constexpr ULONGLONG timeBudget = 2000;     // milliseconds one inspection may keep waiting on the stream
inline constexpr size_t chunkSize = 8 * 1024;
inline constexpr size_t textLimit = 1024;         // characters of any string taken from a file

// A copied byte range. Reads outside it give zero instead of failing, so a truncated structure parses as empty fields.
class Blob {
public:
    Blob() = default;
    explicit Blob(Buffer data) noexcept : data_(std::move(data)) {}
    [[nodiscard]] size_t size() const noexcept { return data_.size(); }
    [[nodiscard]] bool empty() const noexcept { return data_.empty(); }
    [[nodiscard]] Bytes bytes() const noexcept { return data_; }
    [[nodiscard]] bool has(uint64_t at, uint64_t count) const noexcept {
        return at <= data_.size() && count <= data_.size() - at;
    }
    [[nodiscard]] uint32_t u8(uint64_t at) const noexcept { return has(at, 1) ? std::to_integer<uint32_t>(data_[at]) : 0; }
    [[nodiscard]] uint32_t u16(uint64_t at) const noexcept { return number<uint16_t>(at); }
    [[nodiscard]] uint32_t u32(uint64_t at) const noexcept { return number<uint32_t>(at); }
    [[nodiscard]] uint64_t u64(uint64_t at) const noexcept { return number<uint64_t>(at); }
    [[nodiscard]] Bytes slice(uint64_t at, uint64_t count) const noexcept {
        if (at >= data_.size()) return {};
        return Bytes(data_).subspan(static_cast<size_t>(at), static_cast<size_t>(std::min<uint64_t>(count, data_.size() - at)));
    }
    // The bytes from `at` up to the first NUL, at most `limit` of them.
    [[nodiscard]] std::string_view cstring(uint64_t at, size_t limit) const noexcept;
    // Like cstring, but copied, and a string that goes on beyond `limit` bytes ends in "…" (UTF-8) so that the clipping shows.
    [[nodiscard]] std::string clipped(uint64_t at, size_t limit) const;
private:
    template<class T> T number(uint64_t at) const noexcept {
        T value{};
        if (has(at, sizeof(T))) std::memcpy(&value, data_.data() + at, sizeof(T));
        return value;
    }
    Buffer data_;
};

// Reads a stream in small cached chunks and keeps count: one inspection fetches at most readBudget bytes and spends at
// most `budget` milliseconds (timeBudget unless a test asks for another), whatever the file claims. `head` (the file's
// first bytes) is served without a fetch.
class Reader {
public:
    Reader(const IByteStream& stream, uint64_t size, Bytes head, ULONGLONG budget = timeBudget);
    [[nodiscard]] uint64_t size() const noexcept { return size_; }
    // Up to `length` bytes at `offset`: shorter where the file ends, or where the stream, the budget or the clock gave out.
    [[nodiscard]] Blob read(uint64_t offset, size_t length);
    // For one-off ranges (samples for an entropy figure): what is not cached comes straight from the stream, uncached.
    [[nodiscard]] Blob sample(uint64_t offset, size_t length);
    // True once a read was cut short by the stream, the budget or the clock (the end of the file does not count).
    [[nodiscard]] bool cut() const noexcept { return cut_; }
    [[nodiscard]] uint64_t fetched() const noexcept { return fetched_; }
    // Long loops over cached data ask this now and then: true (and cut() from then on) once the time budget is used up.
    [[nodiscard]] bool expired() noexcept;
private:
    const Buffer* chunk(uint64_t index);
    bool spend(uint64_t bytes) noexcept;
    [[nodiscard]] bool cached(uint64_t offset, uint64_t length) const noexcept;

    const IByteStream& stream_;
    uint64_t size_, fetched_{};
    ULONGLONG started_, budget_;
    bool cut_{};
    std::unordered_map<uint64_t, Buffer> chunks_;
};

// The language of one report: translated labels, numbers and sizes the way the language writes them.
class Words {
public:
    explicit Words(const Language& language) noexcept : language_(language) {}
    [[nodiscard]] const Language& language() const noexcept { return language_; }
    [[nodiscard]] std::wstring t(std::wstring_view english) const { return std::wstring(language_.text(english)); }
    // Translates `english` and replaces its "{}" marks, in order, with `values` (a missing value leaves the mark out).
    [[nodiscard]] std::wstring fill(std::wstring_view english, std::initializer_list<std::wstring_view> values) const;
    [[nodiscard]] std::wstring yesNo(bool value) const { return t(value ? L"Yes" : L"No"); }
    [[nodiscard]] std::wstring number(uint64_t value) const;               // 12,345 or 12 345
    [[nodiscard]] std::wstring size(uint64_t bytes) const;                 // 12,345 bytes or 12 345 octets
    [[nodiscard]] std::wstring decimal(double value, int places) const;    // 6.42 or 6,42
private:
    const Language& language_;
};

[[nodiscard]] std::wstring hex(uint64_t value, int digits);              // 0x00401000 (upper case)
[[nodiscard]] std::wstring hexRaw(uint64_t value, int digits);           // 00401000
[[nodiscard]] std::wstring utc(int64_t secondsSince1970);                // 2026-03-14 10:22:41 UTC
// Display text from file bytes: printable, without bidirectional overrides, clipped to `max` characters with an ellipsis.
[[nodiscard]] std::wstring clean(std::wstring_view text, size_t max = textLimit);
[[nodiscard]] std::wstring ansi(std::string_view bytes, size_t max = textLimit);   // UTF-8 when valid, else Latin-1
[[nodiscard]] std::wstring utf16(Bytes bytes, bool bigEndian, size_t max = textLimit);
// Shannon entropy of the bytes in bits per byte (0..8).
[[nodiscard]] double entropy(Bytes data) noexcept;
[[nodiscard]] std::wstring join(const std::vector<std::wstring>& parts, std::wstring_view separator);
}
