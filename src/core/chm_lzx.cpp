#include "chm_lzx.h"
#include <bit>
#include <cstring>

namespace eve::chm {
namespace {
static_assert(std::endian::native == std::endian::little);

constexpr unsigned kMaxCode = 16;        // longest Huffman code
constexpr unsigned kFastBits = 10;       // codes up to this length are resolved by one table lookup
constexpr unsigned kMaxMain = 256 + 8 * 50;   // window 2^21 has 50 position slots
constexpr unsigned kLengthSymbols = 249;
constexpr unsigned kPretreeSymbols = 20;
constexpr unsigned kAlignedSymbols = 8;

constexpr unsigned positionSlots(unsigned windowBits) noexcept {
    switch (windowBits) {
    case 15: return 30;
    case 16: return 32;
    case 17: return 34;
    case 18: return 36;
    case 19: return 38;
    case 20: return 42;
    default: return 50;
    }
}
constexpr unsigned footerBits(unsigned slot) noexcept {
    return slot < 4 ? 0 : slot < 36 ? (slot >> 1) - 1 : 17;
}
constexpr uint32_t slotBase(unsigned slot) noexcept {
    return slot < 4 ? slot : slot < 36 ? uint32_t(2 + (slot & 1)) << ((slot >> 1) - 1) : 262144 + (slot - 36) * 131072;
}

// Canonical Huffman code (codes are assigned by increasing length, then by symbol; the first bit read is the top bit).
// Incomplete codes are accepted and fail only when an unassigned code shows up in the data.
class Huffman {
public:
    // False when the lengths over-subscribe the code space.
    bool build(const uint8_t* lengths, unsigned symbols) noexcept {
        unsigned count[kMaxCode + 1]{};
        for (unsigned i = 0; i < symbols; ++i) ++count[lengths[i]];
        count[0] = 0;
        uint32_t used = 0;
        for (unsigned l = 1; l <= kMaxCode; ++l) used += count[l] << (kMaxCode - l);
        if (used > (1u << kMaxCode)) return false;
        uint32_t next[kMaxCode + 1]{};
        uint32_t code = 0;
        unsigned index = 0;
        for (unsigned l = 1; l <= kMaxCode; ++l) {
            first_[l] = code;
            start_[l] = index;
            count_[l] = count[l];
            next[l] = code;
            code = (code + count[l]) << 1;
            index += count[l];
        }
        std::memset(fast_, 0, sizeof fast_);
        for (unsigned sym = 0; sym < symbols; ++sym) {
            const unsigned l = lengths[sym];
            if (!l) continue;
            const uint32_t c = next[l]++;
            symbols_[start_[l] + (c - first_[l])] = static_cast<uint16_t>(sym);
            if (l <= kFastBits) {
                const uint32_t span = 1u << (kFastBits - l), at = c << (kFastBits - l);
                for (uint32_t k = 0; k < span; ++k) fast_[at + k] = static_cast<uint16_t>(l << 11 | sym);
            }
        }
        return true;
    }
    // `peek` holds the next 16 bits of the stream. Returns the symbol (and its code length) or -1 for an unassigned code.
    [[nodiscard]] int decode(uint32_t peek, unsigned& length) const noexcept {
        if (const unsigned e = fast_[peek >> (16 - kFastBits)]) {
            length = e >> 11;
            return e & 0x7ff;
        }
        for (unsigned l = kFastBits + 1; l <= kMaxCode; ++l) {
            const uint32_t offset = (peek >> (16 - l)) - first_[l];
            if (offset < count_[l]) {
                length = l;
                return symbols_[start_[l] + offset];
            }
        }
        return -1;
    }

private:
    uint16_t fast_[1 << kFastBits]{};
    uint16_t symbols_[kMaxMain]{};
    uint32_t first_[kMaxCode + 1]{};
    uint32_t count_[kMaxCode + 1]{};
    uint32_t start_[kMaxCode + 1]{};
};

class Decoder {
public:
    Decoder(Bytes input, unsigned windowBits, std::chrono::steady_clock::time_point deadline) noexcept
        : in_(reinterpret_cast<const uint8_t*>(input.data())), size_(input.size()),
          windowSize_(size_t(1) << windowBits), slots_(positionSlots(windowBits)), deadline_(deadline) {}

    LzxStatus run(uint64_t firstFrame, size_t total, Buffer& out);

private:
    // ---- bit reader: 16-bit little-endian words, most significant bit first; past the end it supplies zeros -----
    void refill() noexcept {   // adds 32 bits; only called while at most 32 bits are buffered
        uint32_t v = 0;
        if (pos_ + 4 <= size_) {
            std::memcpy(&v, in_ + pos_, 4);
        } else {
            for (size_t i = 0; i < 4; ++i)
                if (pos_ + i < size_) v |= uint32_t(in_[pos_ + i]) << (8 * i);
        }
        bits_ = bits_ << 32 | std::rotl(v, 16);
        pos_ += 4;
        count_ += 32;
    }
    void ensure(unsigned n) noexcept {   // n <= 32
        if (count_ < n) refill();
    }
    [[nodiscard]] uint32_t peek(unsigned n) const noexcept {
        return static_cast<uint32_t>(bits_ >> (count_ - n) & ((uint64_t(1) << n) - 1));
    }
    uint32_t read(unsigned n) noexcept {
        ensure(n);
        const uint32_t v = peek(n);
        count_ -= n;
        return v;
    }
    // True once more bits were consumed than the input holds.
    [[nodiscard]] bool overran() const noexcept { return uint64_t(pos_) * 8 - count_ > uint64_t(size_) * 8; }
    int symbol(const Huffman& tree) noexcept {
        ensure(16);
        unsigned length = 0;
        const int s = tree.decode(peek(16), length);
        if (s >= 0) count_ -= length;
        return s;
    }

    bool readLengths(uint8_t* lengths, unsigned first, unsigned last) noexcept;
    LzxStatus blockHeader() noexcept;
    LzxStatus decodeFrame(std::byte* base, size_t pos, size_t end) noexcept;
    LzxStatus decodeRun(std::byte* base, size_t pos, size_t run) noexcept;

    const uint8_t* in_;
    size_t size_;
    size_t pos_ = 0;
    uint64_t bits_ = 0;
    unsigned count_ = 0;
    size_t windowSize_;
    unsigned slots_;
    std::chrono::steady_clock::time_point deadline_;

    uint32_t repeat_[3]{1, 1, 1};
    unsigned type_ = 0;
    uint32_t blockSize_ = 0, blockRemaining_ = 0;
    uint8_t mainLen_[kMaxMain]{}, lengthLen_[kLengthSymbols]{}, alignedLen_[kAlignedSymbols]{};
    Huffman main_, length_, aligned_;
};

// The lengths of a tree are sent as deltas against the previous block's lengths, run-length coded through a small
// 20-symbol tree (itself sent as twenty 4-bit lengths).
bool Decoder::readLengths(uint8_t* lengths, unsigned first, unsigned last) noexcept {
    uint8_t pretree[kPretreeSymbols];
    for (auto& l : pretree) l = static_cast<uint8_t>(read(4));
    Huffman codes;
    if (!codes.build(pretree, kPretreeSymbols)) return false;
    for (unsigned x = first; x < last;) {
        const int z = symbol(codes);
        if (z < 0) return false;
        unsigned run;
        uint8_t value;
        if (z == 17) {
            run = 4 + read(4);
            value = 0;
        } else if (z == 18) {
            run = 20 + read(5);
            value = 0;
        } else if (z == 19) {
            run = 4 + read(1);
            const int delta = symbol(codes);
            if (delta < 0 || delta > 16) return false;
            value = static_cast<uint8_t>((lengths[x] + 17 - delta) % 17);
        } else {
            lengths[x] = static_cast<uint8_t>((lengths[x] + 17 - z) % 17);
            ++x;
            continue;
        }
        run = std::min(run, last - x);
        std::memset(lengths + x, value, run);
        x += run;
    }
    return !overran();
}

LzxStatus Decoder::blockHeader() noexcept {
    type_ = read(3);
    blockSize_ = read(24);
    if (!blockSize_) return LzxStatus::corrupt;
    blockRemaining_ = blockSize_;
    switch (type_) {
    case 2:
        for (auto& l : alignedLen_) l = static_cast<uint8_t>(read(3));
        if (!aligned_.build(alignedLen_, kAlignedSymbols)) return LzxStatus::corrupt;
        [[fallthrough]];
    case 1: {
        const unsigned mainSymbols = 256 + 8 * slots_;
        if (!readLengths(mainLen_, 0, 256) || !readLengths(mainLen_, 256, mainSymbols) ||
            !main_.build(mainLen_, mainSymbols) || !readLengths(lengthLen_, 0, kLengthSymbols) ||
            !length_.build(lengthLen_, kLengthSymbols))
            return overran() ? LzxStatus::truncated : LzxStatus::corrupt;
        return LzxStatus::ok;
    }
    case 3: {
        // Padding up to the next 16-bit boundary (a whole word when already there), then the three repeat offsets
        // and the raw bytes, read straight from the input.
        ensure(16);
        unsigned pad = count_ % 16;
        if (!pad) pad = 16;
        count_ -= pad;
        pos_ -= size_t(count_ / 16) * 2;
        bits_ = 0;
        count_ = 0;
        if (pos_ > size_ || size_ - pos_ < 12) return LzxStatus::truncated;
        for (auto& r : repeat_) {
            std::memcpy(&r, in_ + pos_, 4);
            pos_ += 4;
        }
        return LzxStatus::ok;
    }
    default:
        return LzxStatus::corrupt;
    }
}

LzxStatus Decoder::decodeRun(std::byte* base, size_t pos, size_t run) noexcept {
    auto* const origin = reinterpret_cast<uint8_t*>(base);
    uint8_t* dst = origin + pos;
    size_t left = run;
    const bool alignedBlock = type_ == 2;
    while (left) {
        const int sym = symbol(main_);
        if (sym < 0) return LzxStatus::corrupt;
        if (sym < 256) {
            *dst++ = static_cast<uint8_t>(sym);
            --left;
            continue;
        }
        const unsigned element = static_cast<unsigned>(sym) - 256, slot = element >> 3;
        unsigned length = (element & 7) + 2;
        if ((element & 7) == 7) {
            const int extra = symbol(length_);
            if (extra < 0) return LzxStatus::corrupt;
            length += static_cast<unsigned>(extra);
        }
        uint32_t offset;
        if (slot == 0) {
            offset = repeat_[0];
        } else if (slot < 3) {
            offset = repeat_[slot];
            repeat_[slot] = repeat_[0];
            repeat_[0] = offset;
        } else {
            const unsigned bits = footerBits(slot);
            uint32_t formatted = slotBase(slot);
            if (alignedBlock && bits >= 3) {
                formatted += read(bits - 3) << 3;
                const int low = symbol(aligned_);
                if (low < 0) return LzxStatus::corrupt;
                formatted += static_cast<uint32_t>(low);
            } else if (bits) {
                formatted += read(bits);
            }
            offset = formatted - 2;
            repeat_[2] = repeat_[1];
            repeat_[1] = repeat_[0];
            repeat_[0] = offset;
        }
        // Matches never leave the frame or the block, and only reach back into what this stream has produced.
        if (length > left || !offset || offset > size_t(dst - origin) || offset > windowSize_)
            return LzxStatus::corrupt;
        const uint8_t* from = dst - offset;
        if (offset >= length) {
            std::memcpy(dst, from, length);
        } else {
            for (unsigned i = 0; i < length; ++i) dst[i] = from[i];
        }
        dst += length;
        left -= length;
    }
    return LzxStatus::ok;
}

LzxStatus Decoder::decodeFrame(std::byte* base, size_t pos, size_t end) noexcept {
    while (pos < end) {
        if (!blockRemaining_) {
            if (const auto status = blockHeader(); status != LzxStatus::ok) return status;
            if (overran()) return LzxStatus::truncated;
        }
        const size_t run = std::min<size_t>(blockRemaining_, end - pos);
        if (type_ == 3) {
            if (pos_ > size_ || size_ - pos_ < run) return LzxStatus::truncated;
            std::memcpy(base + pos, in_ + pos_, run);
            pos_ += run;
        } else if (const auto status = decodeRun(base, pos, run); status != LzxStatus::ok) {
            return status;
        }
        pos += run;
        blockRemaining_ -= static_cast<uint32_t>(run);
        if (!blockRemaining_ && type_ == 3 && (blockSize_ & 1)) ++pos_;   // raw blocks end on a 16-bit boundary
    }
    count_ -= count_ % 16;   // every frame starts on a 16-bit boundary of the stream
    return overran() ? LzxStatus::truncated : LzxStatus::ok;
}

LzxStatus Decoder::run(uint64_t firstFrame, size_t total, Buffer& out) {
    out.clear();
    out.reserve(total);
    int32_t translation = 0;
    if (read(1)) {
        const uint32_t high = read(16), low = read(16);
        translation = static_cast<int32_t>(high << 16 | low);
    }
    size_t done = 0;
    auto status = LzxStatus::ok;
    while (done < total && status == LzxStatus::ok) {
        if (std::chrono::steady_clock::now() > deadline_) {
            status = LzxStatus::timeout;
            break;
        }
        const size_t frame = std::min(kLzxFrame, total - done);
        out.resize(done + frame);
        status = decodeFrame(out.data(), done, done + frame);
        if (status == LzxStatus::ok) done += frame;
    }
    out.resize(done);
    if (translation)
        for (size_t at = 0; at < done; at += kLzxFrame)
            lzxUndoE8(std::span(out).subspan(at, std::min(kLzxFrame, done - at)), (firstFrame + at / kLzxFrame) * kLzxFrame,
                      translation);
    return status;
}
}

void lzxUndoE8(std::span<std::byte> frame, uint64_t position, int32_t fileSize) noexcept {
    // Only the first 32768 frames are preprocessed, and never the last ten bytes of a frame.
    if (position >= uint64_t(32768) * kLzxFrame || frame.size() <= 10) return;
    auto* const p = reinterpret_cast<uint8_t*>(frame.data());
    const size_t end = frame.size() - 10;
    int64_t current = static_cast<int64_t>(position);
    size_t i = 0;
    while (i < end) {
        const size_t at = i++;
        if (p[at] != 0xE8) {
            ++current;
            continue;
        }
        int32_t value;
        std::memcpy(&value, p + i, 4);
        if (value >= -current && value < fileSize) {
            const int32_t relative = static_cast<int32_t>(value >= 0 ? value - current : value + int64_t(fileSize));
            std::memcpy(p + i, &relative, 4);
        }
        i += 4;
        current += 5;
    }
}

LzxStatus lzxDecode(Bytes input, unsigned windowBits, uint64_t firstFrame, size_t total,
                    std::chrono::steady_clock::time_point deadline, Buffer& out) {
    out.clear();
    if (windowBits < kLzxMinWindowBits || windowBits > kLzxMaxWindowBits) return LzxStatus::corrupt;
    try {
        return Decoder(input, windowBits, deadline).run(firstFrame, total, out);
    } catch (const std::bad_alloc&) {
        out.clear();
        return LzxStatus::corrupt;
    }
}
}
