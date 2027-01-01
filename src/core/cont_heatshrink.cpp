#include "cont_heatshrink.h"

namespace eve::cont {
Result<Buffer> heatshrinkDecode(Bytes packed, size_t size, unsigned windowBits, unsigned lookaheadBits) {
    if (windowBits < 4 || windowBits > 15 || lookaheadBits < 3 || lookaheadBits >= windowBits)
        return fail("Corrupt compressed data");
    Buffer out;
    out.reserve(std::min<size_t>(size, 1 << 20));
    // Like the reference decoder the window starts zeroed, so a reference before the first byte reads zeros.
    std::vector<std::byte> window(size_t(1) << windowBits);
    const size_t mask = window.size() - 1;
    size_t head = 0, next = 0, have = 0;
    uint64_t pending = 0;
    const auto take = [&](unsigned count, uint32_t& value) {
        while (have < count) {
            if (next == packed.size()) return false;
            pending = (pending << 8) | std::to_integer<uint8_t>(packed[next++]);
            have += 8;
        }
        have -= count;
        value = static_cast<uint32_t>((pending >> have) & ((uint64_t(1) << count) - 1));
        return true;
    };
    const auto put = [&](std::byte value) {
        out.push_back(value);
        window[head++ & mask] = value;
    };
    while (out.size() < size) {
        uint32_t tag{}, first{}, count{};
        if (!take(1, tag)) return fail("Corrupt compressed data");
        if (tag) {
            if (!take(8, first)) return fail("Corrupt compressed data");
            put(static_cast<std::byte>(first));
            continue;
        }
        if (!take(windowBits, first) || !take(lookaheadBits, count)) return fail("Corrupt compressed data");
        const size_t back = size_t(first) + 1;
        for (size_t i = 0, n = size_t(count) + 1; i < n && out.size() < size; ++i) put(window[(head - back) & mask]);
    }
    return out;
}
}
