#pragma once
#include "img_common.h"

namespace eve::img {
// Random access to a whole document for the range-read decoders (OpenEXR, KTX): the registry hands over only a
// prefix in Document::data, the rest is pulled from Document::stream. One window is kept in memory, so the view
// returned by at() stays valid only until the next call.
class Reader {
public:
    static constexpr size_t kWindow = 256 * 1024;
    static constexpr size_t kLimit = 128 * MiB;      // largest single read

    explicit Reader(const Document& doc) : doc_(doc), size_(doc.stream ? doc.stream->size() : doc.data.size()) {}
    [[nodiscard]] uint64_t size() const noexcept { return size_; }

    [[nodiscard]] Bytes at(uint64_t offset, size_t length) {
        if (offset > size_ || length > size_ - offset) truncated();
        if (length > kLimit) reject("Image dimensions are out of range");
        if (offset + length <= doc_.data.size())
            return Bytes(doc_.data).subspan(static_cast<size_t>(offset), length);
        if (offset >= start_ && offset - start_ + length <= window_.size())
            return Bytes(window_).subspan(static_cast<size_t>(offset - start_), length);
        if (!doc_.stream) truncated();
        const auto want = static_cast<size_t>(std::min<uint64_t>(std::max(length, kWindow), size_ - offset));
        Buffer fresh;
        fresh.reserve(want);
        for (size_t done = 0; done < want;) {
            const size_t part = std::min(want - done, maxInput);
            auto chunk = doc_.stream->read(offset + done, part);
            if (!chunk || chunk->size() != part) truncated();
            fresh.insert(fresh.end(), chunk->begin(), chunk->end());
            done += part;
        }
        window_ = std::move(fresh);
        start_ = offset;
        return Bytes(window_).subspan(0, length);
    }

private:
    const Document& doc_;
    uint64_t size_;
    uint64_t start_{};
    Buffer window_;
};
}
