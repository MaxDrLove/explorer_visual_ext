#pragma once
#include "core.h"

// .7z reader on the LZMA SDK. open() reads only the archive header through ranged reads (names, sizes, solid folders,
// encryption); extract() decodes file data and is used for comic covers.
namespace eve::sevenzip {
struct Entry {
    std::wstring name;      // sanitised for display; separators as stored
    uint64_t size{};
    bool directory{}, encrypted{};
};
[[nodiscard]] bool looksLike7z(Bytes prefix) noexcept;

class Archive {
public:
    // Fails for non-7z, hostile or unsupported headers. A damaged header, an AES-encrypted header and the time or
    // entry limits still open (with fewer or no entries) and are reported through the flags.
    [[nodiscard]] static Result<Archive> open(std::shared_ptr<IByteStream> stream, size_t maxEntries,
                                              unsigned budgetMs = 1500);
    Archive(Archive&&) noexcept;
    Archive& operator=(Archive&&) noexcept;
    ~Archive();
    [[nodiscard]] std::span<const Entry> entries() const noexcept;
    [[nodiscard]] bool encryptedNames() const noexcept;
    [[nodiscard]] bool damaged() const noexcept;
    [[nodiscard]] bool timedOut() const noexcept;
    [[nodiscard]] bool limited() const noexcept;    // the archive holds more entries than maxEntries
    // CRC-checked content of an entry of at most `limit` bytes. Copy/LZMA/LZMA2 folders are decoded only up to the end
    // of the entry (so the first files of a solid block are cheap) and never beyond `reach` bytes of the folder; other
    // supported filter chains decode the whole folder when it is no larger than `reach` and 48 MiB.
    [[nodiscard]] Result<Buffer> extract(size_t index, size_t limit, uint64_t reach = 64 * MiB,
                                         unsigned budgetMs = 2000) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    explicit Archive(std::unique_ptr<Impl> impl) noexcept;
};
}
