#pragma once
#include "graphics.h"
#include <unordered_map>

// A ZIP reader made for workbooks: it lists the central directory once and then inflates a part piece by piece, so a
// worksheet of hundreds of megabytes can be read as far as the preview needs without ever holding it in memory.
namespace eve::sheet {
// What every part read for one render may inflate in total, and the time after which parts stop delivering data.
struct Budget {
    uint64_t inflated = 0, limit = 256 * MiB;
    ULONGLONG deadline = 0;   // GetTickCount64() value; 0 = none
    [[nodiscard]] bool spent() const noexcept { return inflated >= limit || (deadline && GetTickCount64() >= deadline); }
};
struct Member {
    std::string name;   // '/' separated, without a leading '/'
    uint64_t header{}, packed{}, size{};   // local header offset, compressed and declared uncompressed size
    uint16_t method{};
    bool encrypted{};
};
class Zip {
public:
    [[nodiscard]] static Result<Zip> open(std::shared_ptr<IByteStream> stream);
    // '\' and a leading "./" or '/' are ignored; ASCII case-insensitive.
    [[nodiscard]] const Member* find(std::string_view name) const;
    [[nodiscard]] std::span<const Member> members() const noexcept { return members_; }
    // The inflated part as a stream that ends early (no error) when `limit` bytes, the budget or an absurd compression
    // ratio stop it. The budget must outlive the stream.
    [[nodiscard]] Result<wil::com_ptr<ISequentialStream>> stream(const Member& member, size_t limit,
                                                                  Budget& budget) const;
    // The whole part; fails when it is larger than `limit`.
    [[nodiscard]] Result<Buffer> read(const Member& member, size_t limit, Budget& budget) const;
    // An XML reader over the streamed part (no DTD, bounded depth).
    [[nodiscard]] Result<wil::com_ptr<IXmlReader>> xml(const Member& member, size_t limit, Budget& budget) const;
private:
    std::shared_ptr<IByteStream> source_;
    std::vector<Member> members_;
    std::unordered_map<std::string, size_t> index_;
};
}
