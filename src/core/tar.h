#pragma once
#include "archive_tree.h"
#include <optional>

// Incremental tar parser shared by every tar-based listing (.tar, .tgz, .gz, .tbz2, .txz, .tzst, .cbt, ...).
// It never stores file contents: the caller feeds the (already decompressed) stream and the reader adds one node per
// entry to a Listing. Understands ustar, GNU long names ('L'), pax headers ('x'/'X', 'path'/'size'/'GNU.sparse.*'),
// GNU sparse entries (including their extension blocks) and base-256 sizes.
namespace eve::archive {
class TarReader {
public:
    explicit TarReader(Listing& listing, size_t budget = archive::maxEntries) noexcept
        : listing_(listing), maxEntries_(budget) {}
    // Consumes the next chunk (any size). Returns false once reading can stop: end-of-archive block, damaged header
    // or the entry budget is spent.
    [[nodiscard]] bool feed(Bytes chunk);
    // File content the parser will ignore next. A seekable source may jump over it with skip() instead of feeding it.
    [[nodiscard]] uint64_t skippable() const noexcept;
    void skip(uint64_t count);
    // How many bytes feed() would like next (a header block, or the payload of a long-name/pax record).
    [[nodiscard]] size_t wanted() const noexcept;
    [[nodiscard]] bool finished() const noexcept { return done_; }
    // Stopped on an invalid header rather than on the end-of-archive block.
    [[nodiscard]] bool damaged() const noexcept { return damaged_; }
    [[nodiscard]] size_t entries() const noexcept { return entries_; }
    // True when the first 512 bytes look like a tar header (valid checksum, not all zero): content sniffing.
    [[nodiscard]] static bool looksLikeHeader(Bytes block) noexcept;

private:
    enum class Capture : uint8_t { none, longName, pax };
    void header();
    void begin(uint64_t stored);
    void complete();
    void parsePax(std::string_view records);

    Listing& listing_;
    size_t maxEntries_, entries_{};
    std::array<std::byte, 512> block_{};
    size_t have_{};
    uint64_t remaining_{};      // content plus padding still to consume
    uint64_t captureLeft_{};    // leading part of the content that is payload (long name or pax records)
    uint64_t sparseStored_{};   // content that follows the old-GNU sparse extension blocks
    size_t extensions_{};
    Capture capture_{Capture::none};
    std::string payload_, pendingPath_, sparseName_;
    std::optional<uint64_t> paxSize_, paxReal_;
    bool done_{}, damaged_{}, extension_{};   // extension_: the next block continues an old-GNU sparse header
};

// Lists a seekable, uncompressed tar stream beginning at `offset`, jumping over file contents.
[[nodiscard]] Result<void> listTar(Listing& listing, const IByteStream& stream, uint64_t offset = 0);
}
