#pragma once
#include "arc_formats.h"

// Disc image internals shared by the ISO 9660 and UDF readers.
namespace eve::arc {
constexpr size_t kSector = 2048;

// Logical 2048-byte sectors over a plain image or a raw 2352-byte-per-sector one (user data after a 16 or 24 byte prefix).
class Disc {
public:
    explicit Disc(Source& src);
    [[nodiscard]] Source& source() noexcept { return src_; }
    [[nodiscard]] uint64_t sectorCount() const noexcept { return src_.size() / (raw_ ? 2352 : kSector); }
    // Up to `count` sectors starting at `first`: shorter at the end of the image, empty beyond it.
    [[nodiscard]] Result<Buffer> sectors(uint64_t first, uint64_t count);

private:
    Source& src_;
    bool raw_{};
    uint64_t prefix_{};
};

// What a tree reader found. `found` is true once a volume was recognised, even when it holds no entries.
struct Tree {
    bool found{};
    size_t entries{};
    std::optional<Partial> reason;
    std::wstring format, label;
};
// UDF 1.02 - 2.60 (physical, sparable and metadata partitions; virtual partitions are not supported).
[[nodiscard]] Tree readUdf(Disc& disc, archive::Listing& listing, const Limits& limits);

// Characters of an OSTA "CS0" string (compression id 8 = bytes, 16 = UTF-16BE), made safe for display.
[[nodiscard]] std::wstring decodeCs0(View text);
// A "dstring" field of `size` bytes: the used length is stored in its last byte.
[[nodiscard]] std::wstring decodeDString(View field, size_t size);
}
