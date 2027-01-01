#include "arc_io.h"

namespace eve::arc {
namespace {
constexpr size_t kChunk = 8192, kSlots = 128, kDirectFrom = 64 * 1024, kOneRead = 16 * MiB;
}

Source::Source(const IByteStream& stream, const Limits& limits)
    : stream_(stream), limits_(limits), size_(stream.size()), start_(Clock::now()) {}

bool Source::spent() {
    if (!spent_) spent_ = fetched_ > limits_.fetched || Clock::now() - start_ > limits_.time;
    return spent_;
}

Result<Buffer> Source::fetch(uint64_t offset, size_t length) {
    Buffer out;
    while (out.size() < length) {
        const size_t part = std::min(length - out.size(), kOneRead);
        auto piece = stream_.read(offset + out.size(), part);
        if (!piece) return piece;
        if (piece->size() != part) return fail("Truncated or damaged archive");
        fetched_ += part;
        if (out.empty() && part == length) return piece;
        out.insert(out.end(), piece->begin(), piece->end());
    }
    return out;
}

Result<Buffer> Source::read(uint64_t offset, size_t length) {
    if (offset > size_ || length > size_ - offset) return fail("Truncated or damaged archive");
    return readUpTo(offset, length);
}

Result<Buffer> Source::readUpTo(uint64_t offset, size_t length) {
    if (offset >= size_ || length == 0) return Buffer{};
    length = static_cast<size_t>(std::min<uint64_t>(length, size_ - offset));
    if (spent()) return fail("Partial listing: scan limit reached", HRESULT_FROM_WIN32(ERROR_TIMEOUT));
    if (length >= kDirectFrom) return fetch(offset, length);
    Buffer out(length);
    const uint64_t end = offset + length;
    for (uint64_t at = offset; at < end;) {
        const uint64_t index = at / kChunk;
        auto cached = chunks_.find(index);
        if (cached == chunks_.end()) {
            const uint64_t base = index * kChunk;
            auto chunk = fetch(base, static_cast<size_t>(std::min<uint64_t>(kChunk, size_ - base)));
            if (!chunk) return chunk;
            if (chunks_.size() >= kSlots) chunks_.clear();
            cached = chunks_.emplace(index, std::move(*chunk)).first;
        }
        const auto& data = cached->second;
        const auto from = static_cast<size_t>(at - index * kChunk);
        const auto take = static_cast<size_t>(std::min<uint64_t>(data.size() - from, end - at));
        std::memcpy(out.data() + (at - offset), data.data() + from, take);
        at += take;
    }
    return out;
}

void appendNote(archive::Listing& listing, std::wstring_view text) {
    if (text.empty()) return;
    if (!listing.note.empty()) listing.note += L" | ";
    listing.note += text;
}

void notePartial(archive::Listing& listing, Language language, Partial reason) {
    switch (reason) {
    case Partial::scanLimit: appendNote(listing, language.text(L"Partial listing: scan limit reached")); break;
    case Partial::damaged: appendNote(listing, language.text(L"Partial listing: damaged or truncated")); break;
    case Partial::tooMany: appendNote(listing, language.text(L"Partial listing: too many entries")); break;
    }
}

std::wstring tidyName(std::wstring name) {
    for (size_t i = 0; i < name.size(); ++i) {
        auto& c = name[i];
        if (c >= 0xd800 && c <= 0xdbff && i + 1 < name.size() && name[i + 1] >= 0xdc00 && name[i + 1] <= 0xdfff) {
            ++i;
        } else if (c >= 0xd800 && c <= 0xdfff) {
            c = 0xfffd;
        } else if (c < 0x20 || c == 0x7f || c == 0x061c || c == 0x200e || c == 0x200f ||
                   (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069)) {
            c = L'?';
        }
    }
    return name;
}

std::string_view trimmed(std::string_view text) noexcept {
    while (!text.empty() && (text.back() == ' ' || text.back() == '\0')) text.remove_suffix(1);
    return text;
}
}
