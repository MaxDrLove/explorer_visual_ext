#pragma once
#include "archive_tree.h"
#include <chrono>
#include <optional>
#include <unordered_map>

// Internals shared by the archive listing readers (tar, gzip, cab, iso/udf, lzh, zip extras). Nothing here is
// exported from the DLL: archive.cpp is the only public entry point.
namespace eve::arc {
using Clock = std::chrono::steady_clock;

// Work budget of one listing. Hostile or huge inputs end in a partial listing with a note, never in a hang.
struct Limits {
    std::chrono::milliseconds time{2000};   // wall clock
    uint64_t inflated{512 * MiB};           // gzip: decompressed bytes scanned
    uint64_t fetched{1024 * MiB};           // bytes pulled from the stream
    size_t entries{archive::maxEntries};
};

// Bounds-checked little/big endian access: bytes beyond the end read as 0, so a short buffer never faults.
class View {
public:
    View() = default;
    explicit View(Bytes bytes) noexcept : bytes_(bytes) {}
    [[nodiscard]] Bytes bytes() const noexcept { return bytes_; }
    [[nodiscard]] size_t size() const noexcept { return bytes_.size(); }
    [[nodiscard]] bool has(uint64_t at, uint64_t length) const noexcept {
        return at <= bytes_.size() && length <= bytes_.size() - at;
    }
    [[nodiscard]] unsigned u8(uint64_t at) const noexcept {
        return at < bytes_.size() ? std::to_integer<unsigned>(bytes_[static_cast<size_t>(at)]) : 0u;
    }
    [[nodiscard]] unsigned le16(uint64_t at) const noexcept { return u8(at) | u8(at + 1) << 8; }
    [[nodiscard]] uint32_t le32(uint64_t at) const noexcept { return le16(at) | uint32_t(le16(at + 2)) << 16; }
    [[nodiscard]] uint64_t le64(uint64_t at) const noexcept { return le32(at) | uint64_t(le32(at + 4)) << 32; }
    [[nodiscard]] unsigned be16(uint64_t at) const noexcept { return u8(at) << 8 | u8(at + 1); }
    [[nodiscard]] uint32_t be32(uint64_t at) const noexcept { return uint32_t(be16(at)) << 16 | be16(at + 2); }
    // Clamped to what is available.
    [[nodiscard]] View sub(uint64_t at, uint64_t length = UINT64_MAX) const noexcept {
        if (at >= bytes_.size()) return {};
        return View(bytes_.subspan(static_cast<size_t>(at),
                                   static_cast<size_t>(std::min<uint64_t>(length, bytes_.size() - at))));
    }
    [[nodiscard]] std::string_view text(uint64_t at, uint64_t length = UINT64_MAX) const noexcept {
        return chars(sub(at, length).bytes());
    }

private:
    Bytes bytes_;
};

// Ranged reads over an IByteStream with a small chunk cache, an I/O budget and a wall-clock deadline.
class Source {
public:
    Source(const IByteStream& stream, const Limits& limits);
    [[nodiscard]] uint64_t size() const noexcept { return size_; }
    [[nodiscard]] const Limits& limits() const noexcept { return limits_; }
    // True once the time or I/O budget is spent; readers then stop and report a partial listing.
    [[nodiscard]] bool spent();
    // Exactly `length` bytes at `offset`; fails when the range leaves the stream or the budget is spent.
    [[nodiscard]] Result<Buffer> read(uint64_t offset, size_t length);
    // Up to `length` bytes: shorter (or empty) at the end of the stream.
    [[nodiscard]] Result<Buffer> readUpTo(uint64_t offset, size_t length);

private:
    [[nodiscard]] Result<Buffer> fetch(uint64_t offset, size_t length);

    const IByteStream& stream_;
    Limits limits_;
    uint64_t size_, fetched_{};
    Clock::time_point start_;
    bool spent_{};
    std::unordered_map<uint64_t, Buffer> chunks_;   // chunk index -> bytes, bounded
};

enum class Partial { scanLimit, damaged, tooMany };
// Adds a line to Listing::note (lines are joined with " | ").
void appendNote(archive::Listing& listing, std::wstring_view text);
void notePartial(archive::Listing& listing, Language language, Partial reason);
// Names decoded from UTF-16/UCS-2: unpaired surrogates, controls and bidi overrides become harmless characters.
[[nodiscard]] std::wstring tidyName(std::wstring name);
// Trailing spaces and NULs removed.
[[nodiscard]] std::string_view trimmed(std::string_view text) noexcept;
}
