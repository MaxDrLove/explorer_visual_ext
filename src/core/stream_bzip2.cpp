#include "stream_bzip2.h"
#include <bit>
#include <cstring>

namespace eve::stream {
namespace {
constexpr uint64_t blockMagic = 0x314159265359, endMagic = 0x177245385090;
constexpr unsigned maxGroups = 6, maxAlpha = 258, maxCodeLen = 20, groupSize = 50, maxSelectors = 18002;
constexpr unsigned fastBits = 10;
constexpr size_t chunkSize = 64 * 1024;

// Table of the legacy "randomised block" mode (bzip2 0.9.0): the decoder flips one bit at these intervals.
constexpr std::array<uint16_t, 512> randomTable{
    619, 720, 127, 481, 931, 816, 813, 233, 566, 247, 985, 724, 205, 454, 863, 491,
    741, 242, 949, 214, 733, 859, 335, 708, 621, 574, 73, 654, 730, 472, 419, 436,
    278, 496, 867, 210, 399, 680, 480, 51, 878, 465, 811, 169, 869, 675, 611, 697,
    867, 561, 862, 687, 507, 283, 482, 129, 807, 591, 733, 623, 150, 238, 59, 379,
    684, 877, 625, 169, 643, 105, 170, 607, 520, 932, 727, 476, 693, 425, 174, 647,
    73, 122, 335, 530, 442, 853, 695, 249, 445, 515, 909, 545, 703, 919, 874, 474,
    882, 500, 594, 612, 641, 801, 220, 162, 819, 984, 589, 513, 495, 799, 161, 604,
    958, 533, 221, 400, 386, 867, 600, 782, 382, 596, 414, 171, 516, 375, 682, 485,
    911, 276, 98, 553, 163, 354, 666, 933, 424, 341, 533, 870, 227, 730, 475, 186,
    263, 647, 537, 686, 600, 224, 469, 68, 770, 919, 190, 373, 294, 822, 808, 206,
    184, 943, 795, 384, 383, 461, 404, 758, 839, 887, 715, 67, 618, 276, 204, 918,
    873, 777, 604, 560, 951, 160, 578, 722, 79, 804, 96, 409, 713, 940, 652, 934,
    970, 447, 318, 353, 859, 672, 112, 785, 645, 863, 803, 350, 139, 93, 354, 99,
    820, 908, 609, 772, 154, 274, 580, 184, 79, 626, 630, 742, 653, 282, 762, 623,
    680, 81, 927, 626, 789, 125, 411, 521, 938, 300, 821, 78, 343, 175, 128, 250,
    170, 774, 972, 275, 999, 639, 495, 78, 352, 126, 857, 956, 358, 619, 580, 124,
    737, 594, 701, 612, 669, 112, 134, 694, 363, 992, 809, 743, 168, 974, 944, 375,
    748, 52, 600, 747, 642, 182, 862, 81, 344, 805, 988, 739, 511, 655, 814, 334,
    249, 515, 897, 955, 664, 981, 649, 113, 974, 459, 893, 228, 433, 837, 553, 268,
    926, 240, 102, 654, 459, 51, 686, 754, 806, 760, 493, 403, 415, 394, 687, 700,
    946, 670, 656, 610, 738, 392, 760, 799, 887, 653, 978, 321, 576, 617, 626, 502,
    894, 679, 243, 440, 680, 879, 194, 572, 640, 724, 926, 56, 204, 700, 707, 151,
    457, 449, 797, 195, 791, 558, 945, 679, 297, 59, 87, 824, 713, 663, 412, 693,
    342, 606, 134, 108, 571, 364, 631, 212, 174, 643, 304, 329, 343, 97, 430, 751,
    497, 314, 983, 374, 822, 928, 140, 206, 73, 263, 980, 736, 876, 478, 430, 305,
    170, 514, 364, 692, 829, 82, 855, 953, 676, 246, 369, 970, 294, 750, 807, 827,
    150, 790, 288, 923, 804, 378, 215, 828, 592, 281, 565, 555, 710, 82, 896, 831,
    547, 261, 524, 462, 293, 465, 502, 56, 661, 821, 976, 991, 658, 869, 905, 758,
    745, 193, 768, 550, 608, 933, 378, 286, 215, 979, 792, 961, 61, 688, 793, 644,
    986, 403, 106, 366, 905, 644, 372, 567, 466, 434, 645, 210, 389, 550, 919, 135,
    780, 773, 635, 389, 707, 100, 626, 958, 165, 504, 920, 176, 193, 713, 857, 265,
    203, 50, 668, 108, 645, 990, 626, 197, 510, 357, 358, 850, 858, 364, 936, 638,
};

// CRC-32 with the polynomial 0x04c11db7, most significant bit first (not the zlib variant).
constexpr auto crcTable = [] {
    std::array<uint32_t, 256> table{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i << 24;
        for (int k = 0; k < 8; ++k) c = (c & 0x80000000u) ? (c << 1) ^ 0x04c11db7u : c << 1;
        table[i] = c;
    }
    return table;
}();

// Reads bits most significant first. Past the end of the input it supplies zero bits and remembers how many, so a
// truncated stream is detected with overrun() instead of being trusted.
class BitReader {
public:
    explicit BitReader(const BzipSource& source) : source_(source) {}
    uint32_t bits(unsigned n) {     // 1..32
        if (count_ < n) refill();
        count_ -= n;
        return static_cast<uint32_t>((acc_ >> count_) & ((uint64_t{1} << n) - 1));
    }
    uint32_t bit() { return bits(1); }
    void ensure() {                 // at least 32 bits are then available to peek()
        if (count_ < 32) refill();
    }
    uint32_t peek(unsigned n) const { return static_cast<uint32_t>((acc_ >> (count_ - n)) & ((uint64_t{1} << n) - 1)); }
    void skip(unsigned n) { count_ -= n; }
    void alignByte() { count_ -= count_ % 8; }
    [[nodiscard]] bool overrun() const { return count_ < padded_; }
    [[nodiscard]] uint64_t realBits() {
        ensure();
        return count_ > padded_ ? count_ - padded_ : 0;
    }

private:
    void refill() {
        while (count_ <= 56) {
            if (next_ == chunk_.size() && !fetch()) {
                acc_ <<= 8;
                count_ += 8;
                padded_ += 8;
                continue;
            }
            acc_ = (acc_ << 8) | std::to_integer<uint8_t>(chunk_[next_++]);
            count_ += 8;
        }
    }
    bool fetch() {
        if (ended_) return false;
        chunk_ = source_();
        next_ = 0;
        ended_ = chunk_.empty();
        return !ended_;
    }

    const BzipSource& source_;
    Bytes chunk_{};
    size_t next_{};
    uint64_t acc_{}, padded_{};
    unsigned count_{};
    bool ended_{};
};

// Canonical prefix code: `fast` resolves codes of up to fastBits bits in one lookup, limit/base/perm the longer ones.
struct Huffman {
    int32_t limit[maxCodeLen + 1], base[maxCodeLen + 1];
    uint16_t perm[maxAlpha];
    uint16_t fast[1 << fastBits];   // symbol << 5 | length; 0 when the code is longer or unassigned
    uint8_t maxLen;
    bool valid;

    void build(const uint8_t* lengths, unsigned alphaSize) {
        unsigned count[maxCodeLen + 1]{}, start[maxCodeLen + 1]{};
        maxLen = 0;
        for (unsigned i = 0; i < alphaSize; ++i) {
            ++count[lengths[i]];
            maxLen = std::max(maxLen, lengths[i]);
        }
        valid = true;
        int32_t first = 0, offset = 0;
        for (unsigned n = 1; n <= maxCodeLen; ++n) {
            if (first + static_cast<int32_t>(count[n]) > (int32_t{1} << n)) {   // more codes than the length can hold
                valid = false;
                return;
            }
            limit[n] = first + static_cast<int32_t>(count[n]) - 1;
            base[n] = first - offset;
            start[n] = static_cast<unsigned>(offset);
            offset += static_cast<int32_t>(count[n]);
            first = (first + static_cast<int32_t>(count[n])) << 1;
        }
        for (unsigned symbol = 0; symbol < alphaSize; ++symbol)
            perm[start[lengths[symbol]]++] = static_cast<uint16_t>(symbol);
        std::memset(fast, 0, sizeof fast);
        for (unsigned p = 0; p < alphaSize; ++p) {
            const unsigned symbol = perm[p], length = lengths[symbol];
            if (length > fastBits) break;   // perm is sorted by length
            const auto code = static_cast<unsigned>(static_cast<int32_t>(p) + base[length]);
            const unsigned shift = fastBits - length;
            const auto entry = static_cast<uint16_t>(symbol << 5 | length);
            for (unsigned k = code << shift; k < (code + 1) << shift; ++k) fast[k] = entry;
        }
    }
    // The next symbol, or -1 when the bits do not form a code.
    int decode(BitReader& in, unsigned alphaSize) const {
        in.ensure();
        if (const auto entry = fast[in.peek(fastBits)]) {
            in.skip(entry & 31u);
            return entry >> 5;
        }
        for (unsigned length = fastBits + 1; length <= maxLen; ++length) {
            const auto code = static_cast<int32_t>(in.peek(length));
            if (code > limit[length]) continue;
            const int32_t index = code - base[length];
            if (index < 0 || index >= static_cast<int32_t>(alphaSize)) return -1;
            in.skip(length);
            return perm[index];
        }
        return -1;
    }
};

class Engine {
public:
    Engine(const BzipSource& source, const BzipSink& sink, uint64_t maxOutput, BzipInfo& info)
        : in_(source), sink_(sink), budget_(maxOutput), info_(info),
          capacity_(static_cast<size_t>(std::min<uint64_t>(maxOutput, chunkSize))) {}

    BzipOutcome run() {
        for (bool first = true;; first = false) {
            const uint64_t real = in_.realBits();
            if (!first && real == 0) return BzipOutcome::finished;
            const uint32_t header = in_.peek(32);
            const unsigned digit = header & 255u;
            if (real < 32 || header >> 8 != 0x425a68 || digit < '1' || digit > '9') {
                if (first) return real < 32 ? BzipOutcome::truncated : BzipOutcome::corrupt;
                info_.trailing = true;   // tape images and uploads may pad the last stream
                return BzipOutcome::finished;
            }
            in_.skip(32);
            level_ = digit - '0';
            if (first) info_.level = level_;
            if (const auto outcome = stream(); outcome != BzipOutcome::finished) return outcome;
            ++info_.streams;
        }
    }

private:
    BzipOutcome bad() const { return in_.overrun() ? BzipOutcome::truncated : BzipOutcome::corrupt; }

    BzipOutcome stream() {
        const size_t need = size_t{level_} * 100000;
        if (ttSize_ < need) {
            tt_ = std::make_unique_for_overwrite<uint32_t[]>(need);
            ttSize_ = need;
        }
        uint32_t combined = 0;
        for (;;) {
            const uint64_t high = in_.bits(24), low = in_.bits(24);
            const uint64_t magic = high << 24 | low;
            if (in_.overrun()) return BzipOutcome::truncated;
            if (magic == blockMagic) {
                const uint32_t crc = in_.bits(32);
                if (const auto outcome = block(crc); outcome != BzipOutcome::finished) return outcome;
                combined = std::rotl(combined, 1) ^ crc;
            } else if (magic == endMagic) {
                const uint32_t stored = in_.bits(32);
                if (in_.overrun()) return BzipOutcome::truncated;
                if (stored != combined) return BzipOutcome::corrupt;
                in_.alignByte();
                return BzipOutcome::finished;
            } else {
                return BzipOutcome::corrupt;
            }
        }
    }

    BzipOutcome block(uint32_t storedCrc) {
        const bool randomised = in_.bit() != 0;
        const uint32_t origPtr = in_.bits(24);

        const uint32_t used16 = in_.bits(16);
        unsigned inUse = 0;
        for (unsigned i = 0; i < 16; ++i) {
            if (!(used16 & (0x8000u >> i))) continue;
            const uint32_t map = in_.bits(16);
            for (unsigned j = 0; j < 16; ++j)
                if (map & (0x8000u >> j)) seqToUnseq_[inUse++] = static_cast<uint8_t>(i * 16 + j);
        }
        if (inUse == 0 || in_.overrun()) return bad();
        const unsigned alphaSize = inUse + 2, endOfBlock = inUse + 1;

        const unsigned groups = in_.bits(3), selectorCount = in_.bits(15);
        if (groups < 2 || groups > maxGroups || selectorCount == 0) return bad();
        for (unsigned i = 0; i < selectorCount; ++i) {
            unsigned j = 0;
            while (in_.bit())
                if (++j >= groups) return bad();
            if (i < maxSelectors) selectorMtf_[i] = static_cast<uint8_t>(j);
        }
        if (in_.overrun()) return BzipOutcome::truncated;
        // Like libbz2 1.0.8, extra selectors beyond the most a block can use are read and ignored.
        const unsigned selectors = std::min(selectorCount, maxSelectors);
        uint8_t order[maxGroups] = {0, 1, 2, 3, 4, 5};
        for (unsigned i = 0; i < selectors; ++i) {
            unsigned v = selectorMtf_[i];
            const uint8_t chosen = order[v];
            for (; v > 0; --v) order[v] = order[v - 1];
            order[0] = chosen;
            selector_[i] = chosen;
        }

        uint8_t lengths[maxAlpha];
        for (unsigned t = 0; t < groups; ++t) {
            unsigned length = in_.bits(5);
            for (unsigned i = 0; i < alphaSize; ++i) {
                for (;;) {
                    if (length < 1 || length > maxCodeLen) return bad();
                    if (!in_.bit()) break;
                    if (!in_.bit()) ++length; else --length;
                }
                lengths[i] = static_cast<uint8_t>(length);
            }
            tables_[t].build(lengths, alphaSize);
        }
        if (in_.overrun()) return BzipOutcome::truncated;

        // Huffman, then RUNA/RUNB run lengths and move-to-front, straight into the block buffer.
        uint8_t mtf[256];
        for (unsigned i = 0; i < inUse; ++i) mtf[i] = static_cast<uint8_t>(i);
        std::memset(count_, 0, sizeof count_);
        const uint32_t limit = static_cast<uint32_t>(level_) * 100000;
        uint32_t size = 0;
        unsigned selectorAt = 0, left = 0;
        const Huffman* table = nullptr;
        const auto next = [&]() -> int {
            if (left == 0) {
                if (selectorAt >= selectors || in_.overrun()) return -1;
                table = &tables_[selector_[selectorAt++]];
                if (!table->valid) return -1;
                left = groupSize;
            }
            --left;
            return table->decode(in_, alphaSize);
        };
        uint32_t* tt = tt_.get();
        int symbol = next();
        for (;;) {
            if (symbol < 0) return bad();
            if (static_cast<unsigned>(symbol) == endOfBlock) break;
            if (symbol <= 1) {
                uint32_t run = 0, weight = 1;
                do {
                    if (weight >= 2 * 1024 * 1024) return bad();
                    run += static_cast<uint32_t>(symbol + 1) * weight;
                    weight <<= 1;
                    symbol = next();
                    if (symbol < 0) return bad();
                } while (symbol <= 1);
                if (run > limit - size) return bad();
                const uint8_t value = seqToUnseq_[mtf[0]];
                count_[value] += run;
                std::fill_n(tt + size, run, uint32_t{value});
                size += run;
                continue;
            }
            if (size >= limit) return bad();
            const unsigned index = static_cast<unsigned>(symbol) - 1;
            const uint8_t entry = mtf[index];
            std::memmove(mtf + 1, mtf, index);
            mtf[0] = entry;
            const uint8_t value = seqToUnseq_[entry];
            ++count_[value];
            tt[size++] = value;
            symbol = next();
        }
        if (origPtr >= size) return bad();

        // Inverse Burrows-Wheeler transform: link every position to its successor in the upper 24 bits.
        uint32_t cumulative[256], sum = 0;
        for (unsigned i = 0; i < 256; ++i) {
            cumulative[i] = sum;
            sum += count_[i];
        }
        for (uint32_t i = 0; i < size; ++i) tt[cumulative[tt[i] & 255]++] |= i << 8;
        return emit(size, origPtr, randomised, storedCrc);
    }

    BzipOutcome emit(uint32_t size, uint32_t origPtr, bool randomised, uint32_t storedCrc) {
        const uint32_t* tt = tt_.get();
        uint32_t position = tt[origPtr] >> 8, toGo = 0;
        unsigned randomAt = 0, run = 0;
        uint8_t previous = 0;
        crc_ = 0xffffffff;
        for (uint32_t i = 0; i < size; ++i) {
            position = tt[position];
            auto value = static_cast<uint8_t>(position);
            position >>= 8;
            if (randomised) {
                if (toGo == 0) {
                    toGo = randomTable[randomAt];
                    randomAt = (randomAt + 1) & 511;
                }
                --toGo;
                value = static_cast<uint8_t>(value ^ (toGo == 1 ? 1 : 0));
            }
            bool more;
            if (run == 4) {     // after four equal bytes comes a repeat count, then a fresh run starts
                more = value == 0 || putRun(previous, value);
                run = 0;
            } else {
                if (run && value == previous) ++run; else { previous = value; run = 1; }
                more = putRun(value, 1);
            }
            if (!more) return stopped_ ? BzipOutcome::stopped : BzipOutcome::budget;
        }
        if (!flush()) return BzipOutcome::stopped;
        if (run == 4 || ~crc_ != storedCrc) return BzipOutcome::corrupt;
        ++info_.blocks;
        return BzipOutcome::finished;
    }

    // Appends `count` copies of `value` to the chunk being filled and to the block CRC.
    bool putRun(uint8_t value, uint32_t count) {
        while (count) {
            if (fill_ == capacity_ && !makeRoom()) return false;
            const auto n = static_cast<uint32_t>(std::min<size_t>(count, capacity_ - fill_));
            std::memset(out_ + fill_, value, n);
            fill_ += n;
            count -= n;
            for (uint32_t k = 0; k < n; ++k) crc_ = (crc_ << 8) ^ crcTable[((crc_ >> 24) ^ value) & 255];
        }
        return true;
    }
    bool makeRoom() {
        if (!flush()) return false;
        const uint64_t left = budget_ - info_.output;
        if (left == 0) return false;
        capacity_ = static_cast<size_t>(std::min<uint64_t>(left, chunkSize));
        return true;
    }
    bool flush() {
        if (fill_ == 0) return true;
        const bool more = sink_(Bytes(reinterpret_cast<const std::byte*>(out_), fill_));
        info_.output += fill_;
        fill_ = 0;
        stopped_ = !more;
        return more;
    }

    BitReader in_;
    const BzipSink& sink_;
    uint64_t budget_;
    BzipInfo& info_;
    size_t capacity_;
    size_t fill_{};
    bool stopped_{};
    unsigned level_{};
    std::unique_ptr<uint32_t[]> tt_;
    size_t ttSize_{};
    uint32_t crc_{};
    uint32_t count_[256]{};
    uint8_t seqToUnseq_[256]{};
    uint8_t selectorMtf_[maxSelectors]{}, selector_[maxSelectors]{};
    Huffman tables_[maxGroups]{};
    uint8_t out_[chunkSize]{};
};
}

BzipOutcome bzip2Decode(const BzipSource& source, const BzipSink& sink, uint64_t maxOutput, BzipInfo* info) {
    BzipInfo local;
    BzipInfo& target = info ? *info : local;
    target = {};
    return std::make_unique<Engine>(source, sink, maxOutput, target)->run();
}

bool looksLikeBzip2(Bytes prefix) noexcept {
    if (prefix.size() < 10 || chars(prefix).substr(0, 3) != "BZh") return false;
    const unsigned level = octet(prefix, 3);
    if (level < '1' || level > '9') return false;
    uint64_t magic = 0;
    for (size_t i = 4; i < 10; ++i) magic = magic << 8 | octet(prefix, i);
    return magic == blockMagic || magic == endMagic;
}
}
