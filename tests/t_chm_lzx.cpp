#include "t_chm_fixtures.h"

// The LZX decoder of CHM files: streams made by a test encoder (every block type, repeated offsets, match lengths,
// far offsets, E8 translation) and by makecab, and streams damaged in every way the decoder has to survive.
using namespace tests;
using namespace tests::chmfx;
using namespace eve::chm;

namespace {
std::chrono::steady_clock::time_point later() { return std::chrono::steady_clock::now() + std::chrono::hours(1); }

std::string text(const Buffer& data) { return std::string(reinterpret_cast<const char*>(data.data()), data.size()); }

LzxStatus decode(Bytes stream, unsigned window, size_t total, Buffer& out, uint64_t firstFrame = 0) {
    return lzxDecode(stream, window, firstFrame, total, later(), out);
}

// Text, noise and machine code.
Buffer sample(size_t n, uint32_t seed = 1) {
    Buffer out = words(n * 2 / 5, seed);
    const auto random = noise(n / 10, seed);
    out.insert(out.end(), random.begin(), random.end());
    const auto code = machineCode(n * 3 / 10);
    out.insert(out.end(), code.begin(), code.end());
    const auto more = words(n - out.size(), seed + 1);
    out.insert(out.end(), more.begin(), more.end());
    return out;
}

void literals(Block& block, std::string_view chars) {
    for (const char c : chars) block.tokens.push_back(lit(static_cast<uint8_t>(c)));
}

// Encodes the blocks, checks that they decode to what the tokens describe, and returns it.
Buffer decodeBlocks(const std::vector<Block>& blocks, unsigned window, Stats* stats = nullptr) {
    const auto expected = expand(blocks);
    Plan plan;
    plan.windowBits = window;
    const auto stream = writeStream(blocks, plan, nullptr, stats);
    Buffer out;
    CHECK(decode(stream, window, expected.size(), out) == LzxStatus::ok);
    CHECK(same(out, expected));
    return out;
}

struct Call {
    size_t at;
    int32_t operand;
};
Buffer frameWith(size_t size, std::initializer_list<Call> calls) {
    Buffer out(size, std::byte{0x90});
    for (const auto& call : calls) {
        out.at(call.at) = std::byte{0xE8};
        put(out, call.at + 1, static_cast<uint32_t>(call.operand));
    }
    return out;
}
int32_t operandAt(const Buffer& data, size_t at) {
    uint32_t value = 0;
    for (size_t i = 0; i < 4; ++i) value |= std::to_integer<uint32_t>(data.at(at + i)) << (8 * i);
    return static_cast<int32_t>(value);
}
}

EVE_TEST(chm_lzx_roundtrip_windows) {
    const auto plain = sample(70000);
    Stats stats;
    for (unsigned window = kLzxMinWindowBits; window <= kLzxMaxWindowBits; ++window) {
        Options options;
        options.windowBits = window;
        options.stats = &stats;
        Buffer out;
        const auto stream = compress(plain, options);
        const auto context = std::format("window {}", window);
        expect(decode(stream, window, plain.size(), out) == LzxStatus::ok, context);
        expect(same(out, plain), context);
    }
    // the samples use what they are meant to: literals, matches, the length tree and every kind of tree-length run
    CHECK(stats.literals > 0 && stats.explicitMatches > 0 && stats.longMatches > 0);
    CHECK(stats.runs[0] > 0 && stats.runs[1] > 0 && stats.runs[2] > 0);
}

EVE_TEST(chm_lzx_block_kinds) {
    struct Case {
        std::string kinds;
        std::vector<size_t> sizes;
    };
    const Case cases[] = {
        {"v", {}},
        {"a", {}},
        {"u", {}},
        {"vau", {20000, 25001}},   // the raw block has an odd size and spans a frame edge
        {"uvu", {4001, 60000}},
        {"uv", {kFrame}},          // raw data ends exactly where a frame ends
        {"vuv", {10000, 70001}},   // raw data spans two frame edges
        {"vv", {kFrame}},          // a block ends exactly where a frame ends
        {"av", {kFrame}},
        {"avau", {33000, 1, 30000}},
    };
    const auto plain = sample(100000);
    Stats stats;
    for (const auto& c : cases) {
        for (const unsigned window : {15u, 21u}) {
            Options options;
            options.windowBits = window;
            options.kinds = c.kinds;
            options.sizes = c.sizes;
            options.stats = &stats;
            std::vector<uint64_t> frames;
            const auto stream = compress(plain, options, &frames);
            const auto context = std::format("{} window {}", c.kinds, window);
            Buffer out;
            expect(decode(stream, window, plain.size(), out) == LzxStatus::ok, context);
            expect(same(out, plain), context);

            // the offsets of the frames are the places where a decoder may stop: the reset table of a CHM points there
            expect(frames.size() == (plain.size() + kFrame - 1) / kFrame && frames[0] == 0, context + " frames");
            for (size_t k = 1; k < frames.size(); ++k) {
                Buffer prefix;
                const auto status = decode(Bytes(stream).first(static_cast<size_t>(frames[k])), window, k * kFrame, prefix);
                expect(status == LzxStatus::ok && same(prefix, Bytes(plain).first(k * kFrame)), std::format("{} frame {}", context, k));
            }
        }
    }
    CHECK(stats.blocks[0] > 0 && stats.blocks[1] > 0 && stats.blocks[2] > 0 && stats.alignedOffsets > 0);
}

EVE_TEST(chm_lzx_repeated_offsets) {
    Block first, second, raw, fourth;
    literals(first, "abcdefghijklmnop");
    for (const auto& token : {back(10, 4), back(5, 3), rep(1, 4), back(14, 3), rep(2, 5), rep(0, 3), rep(1, 6), back(9, 4), rep(2, 3), rep(1, 3)})
        first.tokens.push_back(token);
    second.type = 'a';   // the repeated offsets survive from one block to the next
    for (const auto& token : {rep(1, 4), back(20, 5), rep(2, 6), rep(0, 3), rep(1, 7), rep(2, 2), lit('Z'), back(3, 3), rep(1, 2)})
        second.tokens.push_back(token);
    raw.type = 'u';      // ... and an uncompressed block carries them
    raw.raw = buffer("0123456789ABCDEFGHIJ");
    raw.repeats = std::array<uint32_t, 3>{4, 11, 7};
    for (const auto& token : {rep(0, 3), rep(1, 4), rep(2, 5), back(2, 2)}) fourth.tokens.push_back(token);

    Stats stats;
    const auto out = decodeBlocks({first, second, raw, fourth}, 16, &stats);
    // worked out by hand: the first rank leaves the order alone, the others swap with the first
    CHECK(text(out) ==
          "abcdefghijklmnopghijpghnopgnoppgnoppgnoppgnopgnoopggnopggnoppgnopggnoppgnoppgnoppZppZgg0123456789ABCDEFGHIJGHICDEFGHICDCD");
    CHECK(stats.repeats[0] > 0 && stats.repeats[1] > 0 && stats.repeats[2] > 0);
    CHECK(stats.blocks[0] == 2 && stats.blocks[1] == 1 && stats.blocks[2] == 1);
}

EVE_TEST(chm_lzx_match_lengths) {
    // the short lengths live in the main tree, from length 9 on a second tree adds the rest
    Block block;
    literals(block, "abc");
    for (unsigned length = 2; length <= 20; ++length) block.tokens.push_back(back(3, length));
    for (const unsigned length : {31u, 32u, 100u, 255u, 256u, 257u}) block.tokens.push_back(length % 2 ? back(3, length) : rep(0, length));
    Stats stats;
    const auto out = decodeBlocks({block}, 16, &stats);
    size_t expected = 3;
    for (unsigned length = 2; length <= 20; ++length) expected += length;
    expected += 31 + 32 + 100 + 255 + 256 + 257;
    CHECK(out.size() == expected);
    for (size_t i = 0; i < out.size(); ++i) CHECK(static_cast<char>(out[i]) == "abc"[i % 3]);
    CHECK(stats.longMatches == 12 + 6);
}

EVE_TEST(chm_lzx_offsets_in_every_slot) {
    // 66000 bytes without matches, then matches at the first, a middle and the last offset of every position slot of a
    // 64 KiB window (an offset is 2 less than the formatted one the slots divide up); the third block repeats them in
    // aligned form
    std::vector<uint32_t> offsets;
    for (unsigned slot = 3; slot < slotsFor(16); ++slot) {
        const uint32_t first = slotBase(slot) - 2, last = slotBase(slot + 1) - 3;
        for (const uint32_t offset : {first, first + (last - first) / 2, last})
            if (offsets.empty() || offsets.back() != offset) offsets.push_back(offset);
    }
    Block prefix;
    for (const auto value : noise(66000, 5)) prefix.tokens.push_back(lit(static_cast<uint8_t>(value)));
    std::vector<Block> blocks{prefix};
    for (const char kind : {'a', 'v', 'a'}) {
        Block block;
        block.type = kind;
        for (const auto offset : offsets) block.tokens.push_back(back(offset, 3));
        blocks.push_back(block);
    }
    Stats stats;
    decodeBlocks(blocks, 16, &stats);
    for (unsigned slot = 3; slot < 32; ++slot) expect(((stats.slots >> slot) & 1) != 0, std::format("slot {}", slot));
    CHECK(stats.maxSlot == 31);
    size_t withAligned = 0;   // from 3 footer bits on (formatted offset 16) the aligned tree takes the low bits
    for (const auto offset : offsets) withAligned += offset + 2 >= 16;
    CHECK(stats.alignedOffsets == 2 * withAligned);
}

EVE_TEST(chm_lzx_maximum_offsets) {
    // a copy at the largest distance each window allows, which uses the last position slot (the far ones of the
    // large windows have 17 footer bits)
    Stats stats;
    for (unsigned window = kLzxMinWindowBits; window <= kLzxMaxWindowBits; ++window) {
        const auto plain = farRepeat((size_t(1) << window) - 3 + 600);
        Options options;
        options.windowBits = window;
        options.stats = &stats;
        Buffer out;
        const auto stream = compress(plain, options);
        const auto context = std::format("window {}", window);
        expect(decode(stream, window, plain.size(), out) == LzxStatus::ok, context);
        expect(same(out, plain), context);
    }
    CHECK(stats.maxSlot == 49);
}

EVE_TEST(chm_lzx_e8_translation) {
    const auto plain = machineCode(100000);
    Buffer translated = plain;
    translate(translated, 0, 0x100000);
    CHECK(!same(translated, plain));   // the sample does contain calls the translation changes

    for (const int32_t size : {0x100000, 5000, 0x7fffffff}) {
        for (const uint64_t first : {uint64_t(0), uint64_t(3)}) {
            Options options;
            options.translate = true;
            options.translationSize = size;
            options.firstFrame = first;
            const auto stream = compress(plain, options);
            const auto context = std::format("size {} first frame {}", size, first);
            Buffer out;
            expect(decode(stream, 16, plain.size(), out, first) == LzxStatus::ok, context);
            expect(same(out, plain), context);
            if (size == 0x100000) {   // the positions matter: the same stream placed elsewhere in its section decodes differently
                Buffer other;
                expect(decode(stream, 16, plain.size(), other, first + 1) == LzxStatus::ok, context);
                expect(!same(other, plain), context);
            }
        }
    }
}

EVE_TEST(chm_lzx_undo_e8_rules) {
    const auto run = [](size_t length, std::initializer_list<Call> calls, uint64_t position, int32_t fileSize = 1000) {
        auto data = frameWith(length, calls);
        lzxUndoE8(data, position, fileSize);
        return data;
    };
    // an absolute address inside the file becomes relative to the call
    CHECK(operandAt(run(16, {{0, 150}}, 100), 1) == 50);
    CHECK(operandAt(run(16, {{0, 100}}, 100), 1) == 0);
    CHECK(operandAt(run(16, {{0, 999}}, 100), 1) == 899);
    // a negative one (a call backwards that was made absolute) is moved by the size of the file
    CHECK(operandAt(run(16, {{0, -30}}, 100), 1) == 970);
    CHECK(operandAt(run(16, {{0, -100}}, 100), 1) == 900);
    // anything else is not an address and stays
    CHECK(operandAt(run(16, {{0, 1000}}, 100), 1) == 1000);
    CHECK(operandAt(run(16, {{0, -101}}, 100), 1) == -101);
    CHECK(operandAt(run(16, {{0, 0x7fffffff}}, 100), 1) == 0x7fffffff);
    // the call counts from its own position in the section
    CHECK(operandAt(run(32, {{7, 0x8010}}, 0x8000, 0x100000), 8) == 9);
    // the last ten bytes of a frame are never looked at: the last call that is translated starts 11 bytes from the end
    CHECK(operandAt(run(32, {{21, 150}}, 100), 22) == 29);
    CHECK(operandAt(run(32, {{22, 150}}, 100), 23) == 150);
    CHECK(operandAt(run(11, {{0, 150}}, 100), 1) == 50);
    CHECK(operandAt(run(10, {{0, 150}}, 100), 1) == 150);
    // the four bytes after a call belong to it: a call byte among them is not a call
    const auto nested = run(20, {{0, 0xE8}, {5, 150}}, 100);
    CHECK(operandAt(nested, 1) == 132 && operandAt(nested, 6) == 45);
    // the translation stops after 32768 frames (1 GiB) of the section
    CHECK(operandAt(run(16, {{0, 150}}, uint64_t(32768) * kFrame), 1) == 150);
    CHECK(operandAt(run(16, {{0, 150}}, uint64_t(32767) * kFrame), 1) == static_cast<int32_t>(150 - int64_t(32767) * kFrame));
}

EVE_TEST(chm_lzx_makecab_streams) {
    // two streams compressed by makecab (LZX, window 2^16 and 2^21); both have the translation header
    const auto callStream = fromHex(kCallsVector);
    const auto callsPlain = callRecords(36000);
    CHECK(callStream.size() == 846);
    Buffer out;
    CHECK(decode(callStream, 16, callsPlain.size(), out) == LzxStatus::ok);
    CHECK(same(out, callsPlain));
    CHECK(decode(callStream, 16, kFrame, out) == LzxStatus::ok);   // the first frame alone
    CHECK(same(out, Bytes(callsPlain).first(kFrame)));
    CHECK(decode(callStream, 16, callsPlain.size(), out, 1) == LzxStatus::ok);   // calls translated for another position
    CHECK(!same(out, callsPlain));
    const auto other = decode(callStream, 15, callsPlain.size(), out);   // another window is another stream
    CHECK(other != LzxStatus::ok || !same(out, callsPlain));

    const auto farStream = fromHex(kFarVector);
    const auto farPlain = farRepeat(270000);
    CHECK(farStream.size() == 1068);
    CHECK(decode(farStream, 21, farPlain.size(), out) == LzxStatus::ok);
    CHECK(same(out, farPlain));
    CHECK(decode(farStream, 21, 3 * kFrame, out) == LzxStatus::ok);
    CHECK(same(out, Bytes(farPlain).first(3 * kFrame)));
}

EVE_TEST(chm_lzx_invalid_parameters) {
    const auto stream = compress(sample(5000));
    Buffer out(10);
    CHECK(decode(stream, 14, 5000, out) == LzxStatus::corrupt && out.empty());
    out.resize(10);
    CHECK(decode(stream, 22, 5000, out) == LzxStatus::corrupt && out.empty());
    out.resize(10);
    CHECK(decode(stream, 16, 0, out) == LzxStatus::ok && out.empty());
    CHECK(decode(Bytes{}, 16, 1000, out) != LzxStatus::ok);
    CHECK(decode(Bytes{}, 16, 1000, out) != LzxStatus::timeout);

    // a deadline that has passed stops the decoder before it starts
    Buffer late;
    CHECK(lzxDecode(stream, 16, 0, 5000, std::chrono::steady_clock::now() - std::chrono::seconds(1), late) == LzxStatus::timeout);
    CHECK(late.empty());
}

EVE_TEST(chm_lzx_truncated_input) {
    const auto plain = sample(70000);
    Options options;
    options.kinds = "vau";
    std::vector<uint64_t> frames;
    const auto stream = compress(plain, options, &frames);
    CHECK(stream.size() > 1024 && frames.size() == 3);
    for (size_t k = 1; k < 16; ++k) {
        Buffer out;
        const auto context = std::format("cut at {}/16", k);
        const auto status = decode(Bytes(stream).first(stream.size() * k / 16), 16, plain.size(), out);
        expect(status != LzxStatus::ok && status != LzxStatus::timeout, context);
        // what was decoded before the cut is right, and only whole frames are kept
        expect(out.size() % kFrame == 0 && out.size() < plain.size() && same(out, Bytes(plain).first(out.size())), context);
    }
    Buffer out;
    CHECK(decode(Bytes(stream).first(static_cast<size_t>(frames[2]) + 3), 16, plain.size(), out) == LzxStatus::truncated);
    CHECK(out.size() == 2 * kFrame && same(out, Bytes(plain).first(2 * kFrame)));

    // more data asked for than the stream holds
    const auto shortStream = compress(Bytes(plain).first(40000));
    CHECK(decode(shortStream, 16, plain.size(), out) != LzxStatus::ok);
    CHECK(out.size() <= kFrame && same(out, Bytes(plain).first(out.size())));
}

EVE_TEST(chm_lzx_invalid_streams) {
    const auto status = [](const std::function<void(BitWriter&)>& body, size_t padding = 64, unsigned window = 16) {
        BitWriter w;
        w.put(0, 1);   // no translation
        body(w);
        auto stream = w.finish();
        stream.resize(stream.size() + padding);
        Buffer out;
        return decode(stream, window, 1000, out);
    };
    const auto header = [](BitWriter& w, unsigned type, uint32_t size = 1000) {
        w.put(type, 3);
        w.put(size, 24);
    };

    CHECK(status([&](BitWriter& w) { header(w, 1, 0); }) == LzxStatus::corrupt);   // an empty block
    for (const unsigned type : {0u, 4u, 5u, 6u, 7u})
        CHECK(status([&](BitWriter& w) { header(w, type); }) == LzxStatus::corrupt);
    CHECK(status([&](BitWriter& w) {   // eight codes of one bit: more than a tree can hold
        header(w, 2);
        for (int i = 0; i < 8; ++i) w.put(1, 3);
    }) == LzxStatus::corrupt);
    CHECK(status([&](BitWriter& w) {   // the same for the code that describes the lengths
        header(w, 1);
        for (int i = 0; i < 20; ++i) w.put(1, 4);
    }) == LzxStatus::corrupt);
    CHECK(status([&](BitWriter& w) {   // one code of one bit leaves the other half of the codes unassigned
        header(w, 1);
        w.put(1, 4);
        for (int i = 0; i < 19; ++i) w.put(0, 4);
        w.put(1, 1);
    }) == LzxStatus::corrupt);

    // an uncompressed block that the data ends inside of
    CHECK(status([&](BitWriter& w) {
        header(w, 3);
        w.align(true);
        w.put(0, 16);
    }, 0) == LzxStatus::truncated);
    CHECK(status([&](BitWriter& w) {
        header(w, 3);
        w.align(true);
        Buffer repeats(12);
        put(repeats, 0, 1);
        put(repeats, 4, 1);
        put(repeats, 8, 1);
        w.raw(repeats);
        w.raw(noise(50));
    }, 0) == LzxStatus::truncated);

    // matches that reach before the start of the data or across the end of a frame (the encoder is told not to care)
    Plan plan;
    plan.strict = false;
    const auto total = [&](std::vector<Block> blocks, unsigned window = 16) {
        plan.windowBits = window;
        const auto stream = writeStream(blocks, plan);
        size_t size = 0;
        for (const auto& block : blocks) size += sizeOf(block);
        Buffer out;
        return decode(stream, window, size, out);
    };
    Block before;
    before.tokens = {back(5, 3), lit('a')};
    CHECK(total({before}) == LzxStatus::corrupt);
    Block crossing;
    crossing.tokens.assign(kFrame - 1, lit('a'));
    crossing.tokens.push_back(back(1, 3));
    CHECK(total({crossing}) == LzxStatus::corrupt);

    // an uncompressed block hands over three offsets for the repeated matches after it
    const auto afterRaw = [&](uint32_t first, size_t rawSize, unsigned window) {
        Block raw;
        raw.type = 'u';
        raw.raw = noise(rawSize, 3);
        raw.repeats = std::array<uint32_t, 3>{first, 1, 1};
        Block match;
        match.tokens = {rep(0, 3)};
        return total({raw, match}, window);
    };
    CHECK(afterRaw(5, 10, 16) == LzxStatus::ok);
    CHECK(afterRaw(0, 10, 16) == LzxStatus::corrupt);       // no distance
    CHECK(afterRaw(1000, 10, 16) == LzxStatus::corrupt);    // further back than the data goes
    CHECK(afterRaw(40000, 70000, 15) == LzxStatus::corrupt);   // further back than the window reaches
    CHECK(afterRaw(40000, 70000, 16) == LzxStatus::ok);

    // the size of a block is checked against what the block decodes to
    Block exact;
    for (int i = 0; i < 97; ++i) exact.tokens.push_back(lit(static_cast<uint8_t>('a' + i % 20)));
    exact.tokens.push_back(back(1, 3));
    Plan strict;
    auto stream = writeStream({exact}, strict);
    Buffer out;
    CHECK(decode(stream, 16, 100, out) == LzxStatus::ok);
    setBits(stream, 4, 24, 99);    // a match across the end of the block
    CHECK(decode(stream, 16, 99, out) == LzxStatus::corrupt);
    setBits(stream, 4, 24, 101);   // a block that wants more than is there
    CHECK(decode(stream, 16, 101, out) != LzxStatus::ok);
}

EVE_TEST(chm_lzx_corrupted_streams_never_crash) {
    const auto plain = sample(40000);
    Options options;
    options.kinds = "vau";
    const auto stream = compress(plain, options);
    std::mt19937 rng(11);
    for (int round = 0; round < 120; ++round) {
        Buffer damaged = stream;
        for (auto k = 1 + rng() % 4; k--;) damaged[rng() % damaged.size()] = static_cast<std::byte>(rng());
        if (round % 5 == 4) damaged.resize(rng() % damaged.size());
        Buffer out;
        const auto status = decode(damaged, 16, plain.size(), out);
        const auto context = std::format("round {}", round);
        if (status == LzxStatus::ok) expect(out.size() == plain.size(), context);
        else expect(out.size() % kFrame == 0 && out.size() < plain.size(), context);
    }
}
