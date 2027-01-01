#pragma once
#include "chm_file.h"
#include "chm_lzx.h"
#include "chm_toc.h"
#include "harness.h"
#include <array>
#include <functional>
#include <map>
#include <optional>
#include <queue>

// Fixtures of the CHM tests. The product only decodes LZX; this header holds a small encoder so that a test can build
// the streams it needs (every block type, repeated offsets, long matches, far offsets, E8 translation, frames that end
// inside raw data), a writer of ITSF containers around it, and deterministic data. Nothing here is shared with the
// decoder: the tables and the bit order were written down again from the format description.
namespace tests::chmfx {
inline constexpr size_t kFrame = 0x8000;

// A check that names the case it belongs to (CHECK only reports the expression).
inline void expect(bool condition, const std::string& what) {
    if (!condition) throw std::runtime_error(what);
}
inline bool same(const Buffer& a, Bytes b) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size()) == 0);
}

// ---- bit writer: 16-bit little-endian words, most significant bit first ------------------------------------------------
class BitWriter {
public:
    // The `count` low bits of `value`, most significant first.
    void put(uint32_t value, unsigned count) {
        while (count) {
            const unsigned take = std::min(count, 16u - used_);
            word_ = (word_ << take) | ((value >> (count - take)) & ((1u << take) - 1));
            used_ += take;
            count -= take;
            if (used_ == 16) {
                out_.push_back(static_cast<std::byte>(word_ & 255));
                out_.push_back(static_cast<std::byte>(word_ >> 8));
                word_ = used_ = 0;
            }
        }
    }
    // Pads to the next 16-bit boundary; `whole` adds a full zero word when already there (uncompressed block header).
    void align(bool whole = false) {
        if (used_) put(0, 16 - used_);
        else if (whole) put(0, 16);
    }
    void raw(Bytes data) {
        CHECK(!used_);
        out_.insert(out_.end(), data.begin(), data.end());
    }
    void pad() { raw(std::array{std::byte{0}}); }
    [[nodiscard]] size_t size() const { return out_.size(); }   // whole bytes written so far
    Buffer finish() {
        align();
        return std::move(out_);
    }

private:
    Buffer out_;
    uint32_t word_ = 0, used_ = 0;
};

// Overwrites `count` bits of a finished stream, the first at bit `at` (bit 0 is the first bit of the first word).
inline void setBits(Buffer& stream, size_t at, unsigned count, uint32_t value) {
    for (unsigned i = 0; i < count; ++i) {
        const size_t bit = at + i;
        const unsigned shift = 15 - static_cast<unsigned>(bit % 16);   // position within the little-endian 16-bit word
        auto& target = stream.at(bit / 16 * 2 + (shift >= 8 ? 1 : 0));
        const unsigned mask = 1u << (shift & 7);
        const unsigned before = std::to_integer<unsigned>(target);
        target = static_cast<std::byte>(((value >> (count - 1 - i)) & 1) ? before | mask : before & ~mask);
    }
}

// ---- canonical Huffman codes -------------------------------------------------------------------------------------------
// Code lengths of at most `limit` bits for the given weights; unused symbols get 0.
inline std::vector<uint8_t> codeLengths(const std::vector<uint64_t>& weights, unsigned limit) {
    std::vector<uint8_t> lengths(weights.size(), 0);
    std::vector<size_t> used;
    for (size_t i = 0; i < weights.size(); ++i)
        if (weights[i]) used.push_back(i);
    if (used.empty()) return lengths;
    if (used.size() == 1) {   // a lone symbol still needs a code: it shares the first bit with a neighbour that never occurs
        lengths[used[0]] = 1;
        lengths[used[0] == 0 ? 1 : used[0] - 1] = 1;
        return lengths;
    }
    auto weight = weights;
    for (;;) {
        struct Node {
            uint64_t weight;
            size_t left, right;
        };
        std::vector<Node> nodes;
        using Entry = std::pair<uint64_t, size_t>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<>> heap;
        for (const size_t symbol : used) {
            nodes.push_back({weight[symbol], SIZE_MAX, SIZE_MAX});
            heap.push({weight[symbol], nodes.size() - 1});
        }
        while (heap.size() > 1) {
            const auto a = heap.top();
            heap.pop();
            const auto b = heap.top();
            heap.pop();
            nodes.push_back({a.first + b.first, a.second, b.second});
            heap.push({a.first + b.first, nodes.size() - 1});
        }
        std::vector<unsigned> depth(nodes.size(), 0);
        for (size_t i = nodes.size(); i-- > 0;)   // children come before their parent
            if (nodes[i].left != SIZE_MAX) depth[nodes[i].left] = depth[nodes[i].right] = depth[i] + 1;
        bool fits = true;
        for (size_t k = 0; k < used.size(); ++k) fits &= depth[k] <= limit;
        if (fits) {
            for (size_t k = 0; k < used.size(); ++k) lengths[used[k]] = static_cast<uint8_t>(depth[k]);
            return lengths;
        }
        for (const size_t symbol : used) weight[symbol] = (weight[symbol] + 1) / 2;   // flatter tree: shorter longest code
    }
}

struct Code {
    uint32_t value{};
    unsigned length{};
};
// Codes are assigned by increasing length, then by symbol.
inline std::vector<Code> codesFor(const std::vector<uint8_t>& lengths) {
    unsigned count[17]{};
    for (const auto l : lengths) ++count[l];
    count[0] = 0;
    uint32_t next[17]{}, first = 0;
    for (unsigned l = 1; l <= 16; ++l) {
        next[l] = first;
        first = (first + count[l]) << 1;
    }
    std::vector<Code> out(lengths.size());
    for (size_t symbol = 0; symbol < lengths.size(); ++symbol)
        if (lengths[symbol]) out[symbol] = {next[lengths[symbol]]++, lengths[symbol]};
    return out;
}

// ---- LZX: tables, blocks and the stream writer -------------------------------------------------------------------------
inline unsigned slotsFor(unsigned windowBits) {
    constexpr unsigned table[] = {30, 32, 34, 36, 38, 42, 50};   // windows of 2^15 .. 2^21 bytes
    CHECK(windowBits >= 15 && windowBits <= 21);
    return table[windowBits - 15];
}
inline uint32_t slotBase(unsigned slot) {
    return slot < 4 ? slot : slot < 36 ? uint32_t(2 + (slot & 1)) << ((slot >> 1) - 1) : 262144 + (slot - 36) * 131072;
}
inline unsigned footerBits(unsigned slot) { return slot < 4 ? 0 : slot < 36 ? (slot >> 1) - 1 : 17; }

struct Token {
    unsigned length{};    // 0: a literal byte
    uint8_t literal{};
    int repeat{-1};       // 0..2: reuse that repeated offset; -1: the explicit `offset`
    uint32_t offset{};
};
inline Token lit(uint8_t value) { return {0, value, -1, 0}; }
inline Token rep(int rank, unsigned length) { return {length, 0, rank, 0}; }
inline Token back(uint32_t offset, unsigned length) { return {length, 0, -1, offset}; }

// 'v' verbatim, 'a' aligned offset, 'u' uncompressed (`raw` holds its bytes; `repeats` overrides the offsets it carries).
struct Block {
    char type = 'v';
    std::vector<Token> tokens;
    Buffer raw;
    std::optional<std::array<uint32_t, 3>> repeats;
};
inline size_t sizeOf(const Block& block) {
    if (block.type == 'u') return block.raw.size();
    size_t n = 0;
    for (const auto& token : block.tokens) n += token.length ? token.length : 1;
    return n;
}

// What a stream contains, so that tests can check that they exercise what they claim to.
struct Stats {
    size_t literals{}, explicitMatches{}, longMatches{}, alignedOffsets{};
    size_t repeats[3]{};   // matches through the first, second and third repeated offset
    size_t blocks[3]{};    // verbatim, aligned, uncompressed
    size_t runs[3]{};      // pretree symbols 17, 18 and 19
    unsigned maxSlot{};
    uint64_t slots{};      // bit n: an explicit match used position slot n
};

// The lengths of symbols [first, last) of a tree, as deltas against the previous block's lengths, run-length coded.
inline void writeLengths(BitWriter& w, std::vector<uint8_t>& previous, const std::vector<uint8_t>& now, size_t first,
                         size_t last, Stats* stats) {
    struct Step {
        unsigned symbol, extraBits, extra, delta;
    };
    const auto deltaAt = [&](size_t x) { return static_cast<unsigned>((previous[x] + 17 - now[x]) % 17); };
    std::vector<Step> steps;
    for (size_t x = first; x < last;) {
        size_t run = 1;
        while (x + run < last && now[x + run] == now[x]) ++run;
        if (now[x] == 0 && run >= 20) {
            run = std::min<size_t>(run, 51);
            steps.push_back({18, 5, static_cast<unsigned>(run - 20), 0});
        } else if (now[x] == 0 && run >= 4) {
            run = std::min<size_t>(run, 19);
            steps.push_back({17, 4, static_cast<unsigned>(run - 4), 0});
        } else if (run >= 4) {
            run = std::min<size_t>(run, 5);
            steps.push_back({19, 1, static_cast<unsigned>(run - 4), deltaAt(x)});
        } else {
            run = 1;
            steps.push_back({deltaAt(x), 0, 0, 0});
        }
        x += run;
    }
    std::vector<uint64_t> weight(20);
    for (const auto& step : steps) {
        ++weight[step.symbol];
        if (step.symbol == 19) ++weight[step.delta];
    }
    const auto lengths = codeLengths(weight, 15);
    const auto codes = codesFor(lengths);
    for (const auto l : lengths) w.put(l, 4);
    for (const auto& step : steps) {
        w.put(codes[step.symbol].value, codes[step.symbol].length);
        if (step.extraBits) w.put(step.extra, step.extraBits);
        if (step.symbol == 19) w.put(codes[step.delta].value, codes[step.delta].length);
        if (stats && step.symbol >= 17) ++stats->runs[step.symbol - 17];
    }
    std::copy(now.begin() + static_cast<ptrdiff_t>(first), now.begin() + static_cast<ptrdiff_t>(last),
              previous.begin() + static_cast<ptrdiff_t>(first));
}

// What the decoder should produce for blocks made of tokens (and raw data).
inline Buffer expand(const std::vector<Block>& blocks) {
    Buffer out;
    std::array<uint32_t, 3> r{1, 1, 1};
    for (const auto& block : blocks) {
        if (block.type == 'u') {
            out.insert(out.end(), block.raw.begin(), block.raw.end());
            if (block.repeats) r = *block.repeats;
            continue;
        }
        for (const auto& token : block.tokens) {
            if (!token.length) {
                out.push_back(static_cast<std::byte>(token.literal));
                continue;
            }
            uint32_t offset;
            if (token.repeat >= 0) {
                offset = r[static_cast<size_t>(token.repeat)];
                if (token.repeat == 1) std::swap(r[0], r[1]);
                else if (token.repeat == 2) std::swap(r[0], r[2]);
            } else {
                offset = token.offset;
                r = {offset, r[0], r[1]};
            }
            CHECK(offset >= 1 && offset <= out.size());
            for (unsigned i = 0; i < token.length; ++i) out.push_back(out[out.size() - offset]);
        }
    }
    return out;
}

struct Plan {
    unsigned windowBits = 16;
    bool translate = false;
    int32_t translationSize = 0;
    bool strict = true;   // false: matches may cross frames and reach beyond the data, to forge damaged streams
};

// One LZX stream (one reset interval). `frames` receives the offset of every frame in the stream.
inline Buffer writeStream(const std::vector<Block>& blocks, const Plan& plan, std::vector<uint64_t>* frames = nullptr,
                          Stats* stats = nullptr) {
    const unsigned slots = slotsFor(plan.windowBits);
    const size_t windowSize = size_t(1) << plan.windowBits;
    size_t total = 0;
    for (const auto& block : blocks) total += sizeOf(block);

    BitWriter w;
    if (plan.translate) {
        const auto size = static_cast<uint32_t>(plan.translationSize);
        w.put(1, 1);
        w.put(size >> 16, 16);
        w.put(size & 0xffff, 16);
    } else {
        w.put(0, 1);
    }
    if (frames) {
        frames->clear();
        if (total) frames->push_back(0);
    }
    std::vector<uint8_t> mainPrevious(256 + 8 * slots), lengthPrevious(249);
    std::array<uint32_t, 3> r{1, 1, 1};
    size_t pos = 0;
    const auto boundary = [&] {
        if (pos % kFrame == 0 && pos < total) {
            w.align();
            if (frames) frames->push_back(w.size());
        }
    };

    for (const auto& block : blocks) {
        const size_t size = sizeOf(block);
        CHECK(size > 0 && size < (size_t(1) << 24));
        if (block.type == 'u') {
            w.put(3, 3);
            w.put(static_cast<uint32_t>(size), 24);
            w.align(true);
            if (block.repeats) r = *block.repeats;
            for (const auto value : r) {
                Buffer word(4);
                put(word, 0, value);
                w.raw(word);
            }
            const size_t start = w.size();
            w.raw(block.raw);
            if (size & 1) w.pad();
            for (size_t edge = (pos / kFrame + 1) * kFrame; edge <= pos + size && edge < total; edge += kFrame)
                if (frames) frames->push_back(edge == pos + size ? w.size() : start + (edge - pos));
            pos += size;
            if (stats) ++stats->blocks[2];
            continue;
        }
        CHECK(block.type == 'v' || block.type == 'a');
        const bool aligned = block.type == 'a';

        struct Step {
            unsigned symbol{}, slot{}, bits{};
            int lengthSymbol = -1;
            uint32_t footer{};
        };
        std::vector<Step> steps;
        std::vector<uint64_t> mainWeight(256 + 8 * slots), lengthWeight(249), alignedWeight(8);
        auto trial = r;
        size_t here = pos;
        for (const auto& token : block.tokens) {
            Step step;
            if (!token.length) {
                step.symbol = token.literal;
                ++here;
            } else {
                CHECK(token.length >= 2 && token.length <= 257);
                uint32_t offset;
                if (token.repeat >= 0) {
                    step.slot = static_cast<unsigned>(token.repeat);
                    offset = trial[step.slot];
                    if (step.slot == 1) std::swap(trial[0], trial[1]);
                    else if (step.slot == 2) std::swap(trial[0], trial[2]);
                } else {
                    offset = token.offset;
                    const uint32_t formatted = offset + 2;
                    CHECK(offset >= 1 && formatted < slotBase(slots));
                    step.slot = slots - 1;
                    while (slotBase(step.slot) > formatted) --step.slot;
                    step.bits = footerBits(step.slot);
                    step.footer = formatted - slotBase(step.slot);
                    trial = {offset, trial[0], trial[1]};
                    if (aligned && step.bits >= 3) ++alignedWeight[step.footer & 7];
                }
                if (plan.strict) {
                    CHECK(offset >= 1 && offset <= here && offset <= windowSize);
                    CHECK(here % kFrame + token.length <= kFrame);
                }
                step.symbol = 256 + step.slot * 8 + std::min(token.length - 2, 7u);
                if (token.length - 2 >= 7) {
                    step.lengthSymbol = static_cast<int>(token.length - 9);
                    ++lengthWeight[static_cast<size_t>(step.lengthSymbol)];
                }
                here += token.length;
            }
            ++mainWeight[step.symbol];
            steps.push_back(step);
        }
        const auto mainLengths = codeLengths(mainWeight, 16), lengthLengths = codeLengths(lengthWeight, 16),
                   alignedLengths = codeLengths(alignedWeight, 7);
        const auto mainCodes = codesFor(mainLengths), lengthCodes = codesFor(lengthLengths),
                   alignedCodes = codesFor(alignedLengths);

        w.put(aligned ? 2 : 1, 3);
        w.put(static_cast<uint32_t>(size), 24);
        if (aligned)
            for (const auto l : alignedLengths) w.put(l, 3);
        writeLengths(w, mainPrevious, mainLengths, 0, 256, stats);
        writeLengths(w, mainPrevious, mainLengths, 256, mainLengths.size(), stats);
        writeLengths(w, lengthPrevious, lengthLengths, 0, 249, stats);

        for (size_t i = 0; i < steps.size(); ++i) {
            const Step& step = steps[i];
            const Token& token = block.tokens[i];
            w.put(mainCodes[step.symbol].value, mainCodes[step.symbol].length);
            if (step.lengthSymbol >= 0) {
                const auto& code = lengthCodes[static_cast<size_t>(step.lengthSymbol)];
                w.put(code.value, code.length);
            }
            if (token.length && token.repeat < 0) {
                if (aligned && step.bits >= 3) {
                    if (step.bits > 3) w.put(step.footer >> 3, step.bits - 3);
                    w.put(alignedCodes[step.footer & 7].value, alignedCodes[step.footer & 7].length);
                } else if (step.bits) {
                    w.put(step.footer, step.bits);
                }
            }
            if (stats) {
                if (!token.length) ++stats->literals;
                else if (token.repeat >= 0) ++stats->repeats[static_cast<size_t>(token.repeat)];
                else ++stats->explicitMatches;
                if (step.lengthSymbol >= 0) ++stats->longMatches;
                if (token.length && token.repeat < 0) {
                    stats->maxSlot = std::max(stats->maxSlot, step.slot);
                    stats->slots |= uint64_t(1) << step.slot;
                }
                if (aligned && token.length && token.repeat < 0 && step.bits >= 3) ++stats->alignedOffsets;
            }
            pos += token.length ? token.length : 1;
            boundary();
        }
        r = trial;
        if (stats) ++stats->blocks[aligned ? 1 : 0];
    }
    return w.finish();
}

// ---- a greedy tokenizer -----------------------------------------------------------------------------------------------
class Matcher {
public:
    Matcher(const Buffer& data, unsigned windowBits)
        : data_(data.size()), window_(size_t(1) << windowBits), head_(size_t(1) << 16, -1), prev_(data.size(), -1) {
        if (!data.empty()) std::memcpy(data_.data(), data.data(), data.size());
    }

    Block block(char type, size_t begin, size_t end) {
        Block out{.type = type};
        const uint8_t* d = data_.data();
        if (type == 'u') {
            const auto* raw = reinterpret_cast<const std::byte*>(d);
            out.raw.assign(raw + begin, raw + end);
            for (size_t p = begin; p < end; ++p) insert(p);
            return out;
        }
        size_t p = begin;
        while (p < end) {
            const size_t limit = std::min<size_t>({257, end - p, kFrame - p % kFrame});
            unsigned repLength = 0;
            int repRank = -1;
            for (int k = 0; k < 3; ++k) {
                const size_t offset = repeats_[static_cast<size_t>(k)];
                if (offset > p || offset > window_) continue;
                const unsigned length = common(p, p - offset, limit);
                if (length >= 2 && length > repLength) {
                    repLength = length;
                    repRank = k;
                }
            }
            unsigned bestLength = 0;
            size_t bestOffset = 0;
            if (limit >= 3 && p + 2 < data_.size()) {
                int32_t candidate = head_[hash(p)];
                for (int tries = 0; candidate >= 0 && tries < 32; ++tries, candidate = prev_[static_cast<size_t>(candidate)]) {
                    const size_t offset = p - static_cast<size_t>(candidate);
                    if (offset > window_ - 3) break;
                    const unsigned length = common(p, static_cast<size_t>(candidate), limit);
                    if (length > bestLength) {
                        bestLength = length;
                        bestOffset = offset;
                    }
                }
            }
            size_t used = 1;
            if (repLength >= 2 && repLength + 2 >= bestLength) {
                out.tokens.push_back(rep(repRank, repLength));
                used = repLength;
                if (repRank == 1) std::swap(repeats_[0], repeats_[1]);
                else if (repRank == 2) std::swap(repeats_[0], repeats_[2]);
            } else if (bestLength >= 3) {
                out.tokens.push_back(back(static_cast<uint32_t>(bestOffset), bestLength));
                used = bestLength;
                repeats_ = {static_cast<uint32_t>(bestOffset), repeats_[0], repeats_[1]};
            } else {
                out.tokens.push_back(lit(d[p]));
            }
            if (used <= 32) {
                for (size_t i = 0; i < used; ++i) insert(p + i);
            } else {   // long runs would make every later search walk the same chain: index only their ends
                for (size_t i = 0; i < 8; ++i) insert(p + i);
                for (size_t i = used - 8; i < used; ++i) insert(p + i);
            }
            p += used;
        }
        return out;
    }

private:
    size_t hash(size_t p) const {
        const uint32_t v = uint32_t(data_[p]) << 16 | uint32_t(data_[p + 1]) << 8 | data_[p + 2];
        return static_cast<size_t>((v * 2654435761u) >> 16);
    }
    void insert(size_t p) {
        if (p + 2 >= data_.size()) return;
        const size_t h = hash(p);
        prev_[p] = head_[h];
        head_[h] = static_cast<int32_t>(p);
    }
    unsigned common(size_t a, size_t b, size_t limit) const {
        const uint8_t* d = data_.data();
        size_t k = 0;
        while (k < limit && d[a + k] == d[b + k]) ++k;
        return static_cast<unsigned>(k);
    }

    std::vector<uint8_t> data_;
    size_t window_;
    std::vector<int32_t> head_, prev_;
    std::array<uint32_t, 3> repeats_{1, 1, 1};
};

// Forward x86 (E8) translation, frame by frame; the decoder undoes it (`lzxUndoE8`).
inline void translate(Buffer& data, uint64_t firstFrame, int32_t fileSize) {
    for (size_t at = 0; at < data.size(); at += kFrame) {
        const size_t size = std::min(kFrame, data.size() - at);
        if (size <= 10) continue;
        int64_t current = static_cast<int64_t>((firstFrame + at / kFrame) * kFrame);
        auto* p = reinterpret_cast<uint8_t*>(data.data()) + at;
        for (size_t i = 0; i < size - 10;) {
            if (p[i++] != 0xE8) {
                ++current;
                continue;
            }
            int32_t relative;
            std::memcpy(&relative, p + i, 4);
            if (relative >= -current && relative < fileSize) {
                const auto absolute = static_cast<int32_t>(relative < fileSize - current ? relative + current : relative - fileSize);
                std::memcpy(p + i, &absolute, 4);
            }
            i += 4;
            current += 5;
        }
    }
}

struct Options {
    unsigned windowBits = 16;
    std::string kinds = "v";          // block types in order: v verbatim, a aligned, u uncompressed
    std::vector<size_t> sizes;        // uncompressed bytes of the blocks but the last; empty: equal parts
    bool translate = false;
    int32_t translationSize = 0x100000;
    uint64_t firstFrame = 0;          // where the stream starts in its section, for the translation
    Stats* stats = nullptr;
};

// `plain` compressed as one stream with fresh state.
inline Buffer compress(Bytes plain, const Options& options = {}, std::vector<uint64_t>* frames = nullptr) {
    Buffer data(plain.begin(), plain.end());
    if (options.translate) translate(data, options.firstFrame, options.translationSize);
    Matcher matcher(data, options.windowBits);
    std::vector<Block> blocks;
    const size_t count = options.kinds.size();
    size_t begin = 0;
    for (size_t k = 0; k < count; ++k) {
        const size_t size = k + 1 == count ? data.size() - begin : k < options.sizes.size() ? options.sizes[k] : data.size() / count;
        CHECK(size > 0 && begin + size <= data.size());
        blocks.push_back(matcher.block(options.kinds[k], begin, begin + size));
        begin += size;
    }
    const Plan plan{options.windowBits, options.translate, options.translationSize, true};
    return writeStream(blocks, plan, frames, options.stats);
}

struct Section {
    Buffer data;
    std::vector<uint64_t> table;   // compressed offset of every 32 KiB frame
};
// The compressed section of a file: `resetFrames` frames per reset interval, each with fresh state (0: one interval).
inline Section packSection(Bytes logical, Options options, uint64_t resetFrames) {
    Section out;
    const size_t interval = resetFrames ? static_cast<size_t>(resetFrames) * kFrame : std::max<size_t>(logical.size(), 1);
    for (size_t at = 0; at < logical.size(); at += interval) {
        std::vector<uint64_t> frames;
        options.firstFrame = at / kFrame;
        const auto stream = compress(logical.subspan(at, std::min(interval, logical.size() - at)), options, &frames);
        for (const auto frame : frames) out.table.push_back(out.data.size() + frame);
        out.data.insert(out.data.end(), stream.begin(), stream.end());
    }
    return out;
}

// ---- the container ----------------------------------------------------------------------------------------------------
inline constexpr std::string_view kContentName = "::DataSpace/Storage/MSCompressed/Content";
inline constexpr std::string_view kControlName = "::DataSpace/Storage/MSCompressed/ControlData";
inline constexpr std::string_view kTableName =
    "::DataSpace/Storage/MSCompressed/Transform/{7FC28940-9D31-11D0-9B27-00A0C91E9C7C}/InstanceData/ResetTable";

struct Item {
    std::string name;   // as stored: "/index.htm", "/#SYSTEM", "/images/"
    Buffer data;
    bool packed = false;   // goes into the compressed section
    std::optional<std::array<uint64_t, 3>> claim;   // {section, offset, length}: listed as given, nothing is stored
};
struct Layout {
    unsigned version = 3;
    uint32_t language = 0x409;
    size_t chunkSize = 0x1000;
    unsigned windowBits = 16;
    uint64_t resetFrames = 2;
    bool translate = true;
    bool indexChunk = false;      // a PMGI chunk in front of the listing chunks
    bool controlInBytes = false;  // control data version 1: sizes in bytes instead of 32 KiB units
    bool narrowTable = false;     // 4-byte entries in the reset table
    std::string kinds = "v";
    const Section* prebuilt = nullptr;   // a compressed section made elsewhere, `prebuiltLength` bytes long once decoded
    uint64_t prebuiltLength = 0;
};
struct Built {
    Buffer bytes;
    uint64_t directory{}, content{};   // file offsets of the directory (ITSP header) and of the stored objects
    size_t chunkSize{}, chunks{};
    std::map<std::string, uint64_t, std::less<>> objects;   // file offset of every stored object
    [[nodiscard]] uint64_t at(std::string_view name) const {
        const auto found = objects.find(name);
        CHECK(found != objects.end());
        return found->second;
    }
    [[nodiscard]] uint64_t chunk(size_t index) const { return directory + 0x54 + index * chunkSize; }
};

inline void encint(Buffer& out, uint64_t value) {
    std::byte groups[10];
    size_t n = 0;
    do {
        groups[n++] = static_cast<std::byte>(value & 0x7f);
        value >>= 7;
    } while (value);
    while (n) {
        const std::byte group = groups[--n];
        out.push_back(n ? group | std::byte{0x80} : group);
    }
}

inline Built build(const std::vector<Item>& items, const Layout& layout = {}) {
    struct Placed {
        std::string name;
        uint64_t section, offset, length;
    };
    std::vector<Placed> placed;
    Buffer logical, stored;
    std::map<std::string, uint64_t, std::less<>> storedAt;
    const auto store = [&](const std::string& name, const Buffer& data) {
        placed.push_back({name, 0, stored.size(), data.size()});
        storedAt[name] = stored.size();
        stored.insert(stored.end(), data.begin(), data.end());
    };
    bool anyPacked = layout.prebuilt != nullptr;
    for (const auto& item : items) {
        if (item.claim) {
            placed.push_back({item.name, (*item.claim)[0], (*item.claim)[1], (*item.claim)[2]});
        } else if (item.packed) {
            anyPacked = true;
            placed.push_back({item.name, 1, logical.size(), item.data.size()});
            logical.insert(logical.end(), item.data.begin(), item.data.end());
        } else {
            store(item.name, item.data);
        }
    }
    if (anyPacked) {
        Section made;
        if (!layout.prebuilt) {
            Options options;
            options.windowBits = layout.windowBits;
            options.kinds = layout.kinds;
            options.translate = layout.translate;
            made = packSection(logical, options, layout.resetFrames);
        }
        const Section& section = layout.prebuilt ? *layout.prebuilt : made;
        const uint64_t windowBytes = uint64_t(1) << layout.windowBits, length = layout.prebuilt ? layout.prebuiltLength : logical.size();

        Buffer control(28);
        put(control, 0, 6);
        std::memcpy(control.data() + 4, "LZXC", 4);
        put(control, 8, layout.controlInBytes ? 1 : 2);
        put(control, 0xC, layout.controlInBytes ? layout.resetFrames * kFrame : layout.resetFrames);
        put(control, 0x10, layout.controlInBytes ? windowBytes : windowBytes / kFrame);

        const size_t entry = layout.narrowTable ? 4 : 8;
        Buffer table(0x28 + section.table.size() * entry);
        put(table, 0, 2);
        put(table, 4, section.table.size());
        put(table, 8, entry);
        put(table, 0xC, 0x28);
        put(table, 0x10, length, 8);
        put(table, 0x18, section.data.size(), 8);
        put(table, 0x20, kFrame, 8);
        for (size_t i = 0; i < section.table.size(); ++i) put(table, 0x28 + i * entry, section.table[i], entry);

        store(std::string(kControlName), control);
        store(std::string(kTableName), table);
        store(std::string(kContentName), section.data);
    }

    // PMGL chunks: entries from the header on, then free space and the count of entries at the very end.
    const size_t body = layout.chunkSize - 0x14 - 2;
    std::vector<Buffer> listing;
    Buffer entries;
    size_t count = 0;
    const auto seal = [&] {
        Buffer chunk(layout.chunkSize);
        std::memcpy(chunk.data(), "PMGL", 4);
        put(chunk, 4, layout.chunkSize - 0x14 - entries.size());
        std::memcpy(chunk.data() + 0x14, entries.data(), entries.size());
        put(chunk, layout.chunkSize - 2, count, 2);
        listing.push_back(std::move(chunk));
        entries.clear();
        count = 0;
    };
    for (const auto& p : placed) {
        Buffer entry;
        encint(entry, p.name.size());
        const auto name = buffer(p.name);
        entry.insert(entry.end(), name.begin(), name.end());
        encint(entry, p.section);
        encint(entry, p.offset);
        encint(entry, p.length);
        CHECK(entry.size() <= body);
        if (entries.size() + entry.size() > body) seal();
        entries.insert(entries.end(), entry.begin(), entry.end());
        ++count;
    }
    seal();

    const size_t total = listing.size() + (layout.indexChunk ? 1 : 0), firstListing = layout.indexChunk ? 1 : 0;
    for (size_t i = 0; i < listing.size(); ++i) {
        put(listing[i], 0xC, i ? firstListing + i - 1 : 0xffffffffu);
        put(listing[i], 0x10, i + 1 < listing.size() ? firstListing + i + 1 : 0xffffffffu);
    }
    Buffer directory(0x54);
    std::memcpy(directory.data(), "ITSP", 4);
    put(directory, 4, 1);
    put(directory, 8, 0x54);
    put(directory, 0xC, 10);
    put(directory, 0x10, layout.chunkSize);
    put(directory, 0x14, 2);
    put(directory, 0x18, layout.indexChunk ? 2 : 1);
    put(directory, 0x1C, layout.indexChunk ? 0 : 0xffffffffu);
    put(directory, 0x20, firstListing);
    put(directory, 0x24, firstListing + listing.size() - 1);
    put(directory, 0x28, 0xffffffffu);
    put(directory, 0x2C, total);
    put(directory, 0x30, layout.language);
    const uint8_t guid[16]{0x6A, 0x92, 0x02, 0x5D, 0x2E, 0x21, 0xD0, 0x11, 0x9D, 0xF9, 0x00, 0xA0, 0xC9, 0x22, 0xE6, 0xEC};
    for (size_t i = 0; i < 16; ++i) directory[0x34 + i] = static_cast<std::byte>(guid[i]);
    put(directory, 0x44, 0x54);
    put(directory, 0x48, 0xffffffffu);
    put(directory, 0x4C, 0xffffffffu);
    put(directory, 0x50, 0xffffffffu);
    if (layout.indexChunk) {
        Buffer chunk(layout.chunkSize);
        std::memcpy(chunk.data(), "PMGI", 4);
        Buffer entry;
        encint(entry, placed[0].name.size());
        const auto name = buffer(placed[0].name);
        entry.insert(entry.end(), name.begin(), name.end());
        encint(entry, 1);
        put(chunk, 4, layout.chunkSize - 8 - entry.size());
        std::memcpy(chunk.data() + 8, entry.data(), entry.size());
        put(chunk, layout.chunkSize - 2, 1, 2);
        directory.insert(directory.end(), chunk.begin(), chunk.end());
    }
    for (const auto& chunk : listing) directory.insert(directory.end(), chunk.begin(), chunk.end());

    const size_t headerSize = layout.version == 3 ? 0x60 : 0x58;
    const uint64_t directoryAt = headerSize + (layout.version == 3 ? 0x18 : 0), contentAt = directoryAt + directory.size();
    Buffer header(headerSize);
    std::memcpy(header.data(), "ITSF", 4);
    put(header, 4, layout.version);
    put(header, 8, headerSize);
    put(header, 0xC, 1);
    put(header, 0x10, 0x5E0B12A9);
    put(header, 0x14, layout.language);
    const uint8_t first[16]{0x10, 0xFD, 0x01, 0x7C, 0xAA, 0x7B, 0xD0, 0x11, 0x9E, 0x0C, 0x00, 0xA0, 0xC9, 0x22, 0xE6, 0xEC};
    for (size_t i = 0; i < 16; ++i) {
        header[0x18 + i] = static_cast<std::byte>(first[i]);
        header[0x28 + i] = static_cast<std::byte>(i == 0 ? 0x11 : first[i]);
    }
    put(header, 0x38, headerSize, 8);
    put(header, 0x40, layout.version == 3 ? 0x18 : 0, 8);
    put(header, 0x48, directoryAt, 8);
    put(header, 0x50, directory.size(), 8);
    if (layout.version == 3) put(header, 0x58, contentAt, 8);

    Built out;
    out.bytes = header;
    if (layout.version == 3) {
        Buffer section0(0x18);
        put(section0, 0, 0x1FE);
        put(section0, 8, contentAt + stored.size(), 8);
        out.bytes.insert(out.bytes.end(), section0.begin(), section0.end());
    }
    out.bytes.insert(out.bytes.end(), directory.begin(), directory.end());
    out.bytes.insert(out.bytes.end(), stored.begin(), stored.end());
    out.directory = directoryAt;
    out.content = contentAt;
    out.chunkSize = layout.chunkSize;
    out.chunks = total;
    for (const auto& [name, offset] : storedAt) out.objects[name] = contentAt + offset;
    return out;
}

// ---- the text files of a book -------------------------------------------------------------------------------------------
struct Meta {
    std::string contents, index, topic, title, compiled, compiler, window;
    uint32_t lcid = 0x409;
    bool fullText = false;
    int64_t built = 0;   // seconds since 1970; 0: none
};
// "/#SYSTEM": a version, then records of {code, length, data}.
inline Buffer systemFile(const Meta& meta) {
    Buffer out(4);
    put(out, 0, 3);
    const auto record = [&](unsigned code, const Buffer& data) {
        Buffer head(4);
        put(head, 0, code, 2);
        put(head, 2, data.size(), 2);
        out.insert(out.end(), head.begin(), head.end());
        out.insert(out.end(), data.begin(), data.end());
    };
    const auto text = [&](unsigned code, const std::string& value) {
        if (value.empty()) return;
        auto data = buffer(value);
        data.push_back(std::byte{0});
        record(code, data);
    };
    text(0, meta.contents);
    text(1, meta.index);
    text(2, meta.topic);
    text(3, meta.title);
    Buffer info(28);
    put(info, 0, meta.lcid);
    put(info, 8, meta.fullText ? 1 : 0);
    if (meta.built) put(info, 20, (static_cast<uint64_t>(meta.built) + 11644473600ull) * 10'000'000ull, 8);
    record(4, info);
    text(5, meta.window);
    text(6, meta.compiled);
    text(9, meta.compiler);
    return out;
}

struct Topic {
    std::string title, local;
    int depth = 0;
};
// A table of contents (.hhc) or index (.hhk) in the style of the help compiler.
inline std::string sitemap(const std::vector<Topic>& topics) {
    std::string out =
        "<!DOCTYPE HTML PUBLIC \"-//IETF//DTD HTML//EN\">\r\n<HTML>\r\n<HEAD>\r\n"
        "<meta name=\"GENERATOR\" content=\"Microsoft&reg; HTML Help Workshop 4.1\">\r\n<!-- Sitemap 1.0 -->\r\n</HEAD><BODY>\r\n"
        "<OBJECT type=\"text/site properties\">\r\n\t<param name=\"ImageType\" value=\"Folder\">\r\n</OBJECT>\r\n";
    int open = 0;
    for (const auto& topic : topics) {
        while (open < topic.depth + 1) {
            out += "<UL>\r\n";
            ++open;
        }
        while (open > topic.depth + 1) {
            out += "</UL>\r\n";
            --open;
        }
        out += "\t<LI> <OBJECT type=\"text/sitemap\">\r\n\t\t<param name=\"Name\" value=\"" + topic.title + "\">\r\n";
        if (!topic.local.empty()) out += "\t\t<param name=\"Local\" value=\"" + topic.local + "\">\r\n";
        out += "\t\t</OBJECT>\r\n";
    }
    while (open-- > 0) out += "</UL>\r\n";
    return out + "</BODY></HTML>\r\n";
}

// ---- data ---------------------------------------------------------------------------------------------------------------
// HTML-like text made of a small vocabulary.
inline Buffer words(size_t n, uint32_t seed = 1) {
    static constexpr std::string_view vocabulary[] = {
        "help", "topic", "window", "menu", "select", "option", "file", "dialog", "click", "button", "the", "of", "and",
        "to", "a", "in", "is", "that", "for", "with", "on", "as", "by", "this", "from", "or", "an", "be", "settings",
        "<p>", "</p>", "<b>", "</b>", "<a href=\"topic.htm\">", "</a>", "<li>", "</li>", "<br>", "\r\n"};
    std::string text;
    uint32_t state = seed;
    while (text.size() < n) {
        state = state * 1103515245u + 12345u;
        text += vocabulary[(state >> 16) % std::size(vocabulary)];
        text += ' ';
    }
    text.resize(n);
    return buffer(text);
}
inline Buffer noise(size_t n, uint32_t seed = 1) {
    Buffer out(n);
    uint32_t state = seed;
    for (auto& b : out) {
        state = state * 1103515245u + 12345u;
        b = static_cast<std::byte>(state >> 16);
    }
    return out;
}
// Bytes with E8 "calls" of the kinds the translation treats differently (target inside the file, an address just below
// the file size, far outside) and calls near the end of every frame.
inline Buffer machineCode(size_t n, int32_t fileSize = 0x100000) {
    Buffer out;
    uint32_t state = 7;
    const auto next = [&] {
        state = state * 1103515245u + 12345u;
        return state >> 16;
    };
    const auto call = [&](size_t at, int32_t relative) {
        out[at] = std::byte{0xE8};
        for (size_t i = 0; i < 4; ++i) out[at + 1 + i] = static_cast<std::byte>(static_cast<uint32_t>(relative) >> (8 * i));
    };
    while (out.size() < n) {
        const unsigned r = next();
        if (r % 9 == 0 && out.size() + 5 <= n) {
            const int64_t here = static_cast<int64_t>(out.size());
            int32_t relative;
            switch (next() % 3) {
            case 0: relative = static_cast<int32_t>(static_cast<int64_t>(next()) % fileSize - here); break;   // lands inside the file
            case 1: relative = static_cast<int32_t>(fileSize - 1 - static_cast<int64_t>(next() % 4096)); break;   // an address just below
            default: relative = static_cast<int32_t>(fileSize + 1 + next() % 1000); break;   // far outside: left alone
            }
            out.resize(out.size() + 5);
            call(out.size() - 5, relative);
        } else {
            out.push_back(static_cast<std::byte>(r % 7 == 0 ? 0x8B : r));
        }
    }
    out.resize(n);
    for (size_t edge = kFrame; edge + 4 <= n; edge += kFrame) {
        call(edge - 11, 5);    // the last position the translation looks at
        call(edge - 6, -3);    // too close to the end of the frame: left alone
        call(edge - 1, 7);     // its operand lies in the next frame
    }
    return out;
}
// 38 NOPs, then records of a call and 35 filler bytes: what the makecab vector was made of (see `kCallsVector`).
inline Buffer callRecords(size_t n) {
    Buffer out(38, std::byte{0x90});
    uint64_t state = 1;
    while (out.size() < n) {
        state = (state * 1103515245ull + 12345ull) & 0x7fffffffull;
        const int64_t target = static_cast<int64_t>((state >> 16) & 7) * 4096 + 4096;
        const auto relative = static_cast<uint32_t>(static_cast<int32_t>(target - static_cast<int64_t>(out.size() + 5)));
        out.push_back(std::byte{0xE8});
        for (size_t i = 0; i < 4; ++i) out.push_back(static_cast<std::byte>(relative >> (8 * i)));
        for (unsigned i = 0; i < 35; ++i) out.push_back(static_cast<std::byte>((i * 7 + 3) & 255));
    }
    out.resize(n);
    return out;
}
// `noise` random bytes, a long stretch of a 7-byte pattern, then the same random bytes again: the last copy lies
// further back than 262144 bytes when n is large enough, which needs the far position slots of a large window.
inline Buffer farRepeat(size_t n, size_t noiseSize = 600) {
    Buffer head;
    uint64_t state = 99;
    for (size_t i = 0; i < noiseSize; ++i) {
        state = (state * 1103515245ull + 12345ull) & 0x7fffffffull;
        head.push_back(static_cast<std::byte>((state >> 16) & 255));
    }
    Buffer out = head;
    while (out.size() + noiseSize < n) out.push_back(static_cast<std::byte>(0x30 + out.size() % 7));
    out.insert(out.end(), head.begin(), head.end());
    return out;
}
inline Buffer fromHex(std::string_view hex) {
    Buffer out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2)
        out.push_back(static_cast<std::byte>(std::stoi(std::string(hex.substr(i, 2)), nullptr, 16)));
    return out;
}

// Streams made by makecab (/CompressionType=LZX): callRecords(36000) with a 2^16 window, farRepeat(270000) with 2^21.
inline constexpr std::string_view kCallsVector =
    "5b80808d082002ca000800010000450200503000240e79105861c25ea7b0c2c28b87c00a85f557602cf0e12841610acb"
    "eec2b0c02bacc20aacb00a2bb0c22bac090a5961e110000005005460004503269181133bfc3fd4ee4fec76a2442699c8"
    "62134f6cd844899e36b144264fec72a22b270010000019002aa010a221272842092762edd8671997ff11d1099f2fe79f"
    "272f6327dbb56feef7eefebb0f0fc78bf3e4fd799f1eaf57cfd9f7edfe7b1f1fcf97f5e97dfb1fffdeaf7d7ff3f2b984"
    "9a86aef1328e9bf33c5db36da7cd1fb54ce1be79355d5cdfc97df0ca88aee3967b5cc60bd6981b273873da4b34347683"
    "cd2f1ed597097ac60b76d5939b2cb28c0835a53b1a81d19da67784afa1b3657749b5ab4a98b93a1db01bcb787d54e052"
    "0a3bb368a10451773cf5f01ea7b2037fda247651939f833b20b49ea899a7f281967020aa983d4843b1553fee76049515"
    "f7dcc551447d928129093a55bbc99da5ce1eedaae095697f097ca2a7ca65ebc5b14e4b2cbe0726a9a1d65580e6623673"
    "1993877704d3b7aba1294670b0c4b23a55b83708761aa056f53cd0dd19b9e55e2c29d482a97e7bec91352d3c80f06d93"
    "30db540b98540e2d4f641bb1e80bd68533f303aac4d8ceb17ccde69dee47d5538528dc95d3f6699d6e5773e98f8de977"
    "ac7c9e4bfdd1b2c470e53a6c56715bd1b830c7ac1e75359d0b763960bc614595901a5e49bbe8db19ac80a2364d75818f"
    "493556bb628d3b55d673b715b915059e6a74e017ab7f8468b83e86859bc3ee99dd57b01d5fac6c725c870a1b5cdfd886"
    "9f52187545693c60a42fc56c046719e821d5c77ee5b42ac4102695120deb6fafafdc6aab0cc4aed1aaa3e93032e4bf7b"
    "3a6850b6ea2ce144cc2e8b91af0dcd496499dd5c4b831b4160587757174cda645888c76e23c01c337883dd1fe21e8019"
    "2b7a1028a732674dc29293c3c056f82f63a6eefabba8a554f8512c41c27b25d622b97f01d3e48e4171df510d7b6519ce"
    "c1ce5129470571fd75b7a31697a8c301414370aae2aa8db9a503d25dd517213ad02654d3be411cc9c2a2d15dbcd7d4e8"
    "a96a88d5664131182f4f3d7b3d1ddd3f00e0e7b7388248090c4c0fec89d5ba4aa2b5403307c32a6cc624a857070e13f2"
    "3451db8c5e6c5188485ec2470f5897b5c8ad6027a27f78b16655c1b828bf";
inline constexpr std::string_view kFarVector =
    "5b80808d412000eb001100240000302100000000714b66676bab733643b1c4906ccb5a6cb0cd5677f1b5530a8e7233f8"
    "6abacdd21715ec2a742b5b344ae4a55de120dfb7ca0d32dfeac2b7dd2d635ed010330000a80100002a0071086a5ff0cf"
    "7d5ec8f7efb300d10000000022000022b6806007a996ef737d8be71657598605baf4357e5236216fd897745b7ff46627"
    "8cf7a19bf4fdf253125495d23cfb472eab3769efb67adb134d6e43e3ddae77f79a9363df419973fda66b54ef11d51173"
    "dbb0ee9b275bc271d47c3b371ecd9f7be79cd5c127f7bd7f0287f9bebed46a4254b3511271d32c56034e4b43a42b7dd3"
    "5f30375fc80f2bfb7163fd9db3d7c34955bf33613af79ede2b5e9bb95ac735eaeefc1ade5a9ae14f74f4e71e598f7d5d"
    "6ab6642ada7a7ecd15773b355923e1a3f24d38217c3ed5ff741dfc9cdd7dd606994f814bc4b41cf90c5c9577b2abd87b"
    "ae7c891f490df9f795b38f9627ca2711752759dcf9e039504f1907eaf7c479e7f9dcab39d7441d03dbbf3e59eb8aba15"
    "e976d971eccb55eed334c81b8ebf3ff5075715113d43fb9eddacce3ecb56939ca78888a6fed60b9d6ed44ee26366616f"
    "d364afef36d36effff8282b2ca895a5872253876e8c9e8aa959e4d65f6546a0afd92d25f6ac92020daf419180c58a794"
    "07db85c2cecfb3dcbb526c497a374a9229d3bf672cedfaf1e24f55cd9691c18473e19dda2ebcd7ffb589785df8d88f58"
    "8632a78e3fafc70d66ec7175d45eab6dca63e0c26b3d7f656d8f989060e860e9f7228ab7077d8d0ff20de4f2793edc1a"
    "0f6ec5559897bcfdb119eeddfab8ab9ad60c4b2bf1feb6388bfa860c27cbe5a265f276adf2bfe746f5c4a72016f5da98"
    "3a7f038b850bf4973c35dc2efa8e7366ddcaeb693a3dc57c7f8ebcc19b4545b511119d0fc4a2f7ee5812c72cf097b076"
    "ffdd49e72935b7d6dcd2593ffd9ed0c3efb23d7f8577ca1fdec53378cd387667f35eab75e8adf2e2f8b05dfe13da8d05"
    "f0c650357f310f17ebe56fe71e10f7add16be7eafb27481b747c2f3e47317b39cc8161d935ae4e1eb55b8035ea821c7e"
    "286abe6bc38f78b7f2b19111d7b1bf6b40fc000000000000000000000000000000000000000000000000000000000000"
    "181d00000000000000000000000000000000000000000000000000000000000001008046000000000000000000000000"
    "000000000000000000000000000000000000010000470000000000000000000000000000000000000000000000000000"
    "000000000100805d0000000000000000000000000000000000000000000000000000000000000100c05d000000000000"
    "000000000000000000000000000000000000000000000000010080470000000000000000000000000000000000000000"
    "000000000000000000000100004800000000000000000000000000000000000000000000000000000000000001000046"
    "0000000000007f000efe182e";

inline bool sameBits(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height && std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}
}
