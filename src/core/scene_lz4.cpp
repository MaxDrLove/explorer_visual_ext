#include "scene_lz4.h"

#if ENABLE_EXTRA_3D
namespace eve::scene {
namespace {
// LZ4 cannot expand more than about 255 times, so a tiny input never justifies a huge scratch buffer.
size_t scratchFor(size_t wanted, size_t inputSize) {
    return std::min(wanted, inputSize > (SIZE_MAX - 1024) / 256 ? wanted : inputSize * 256 + 1024);
}

template<class Int> std::optional<std::vector<Int>> decodeInts(Bytes in, size_t count) {
    using Signed = std::make_signed_t<Int>;
    using Small = std::conditional_t<sizeof(Int) == 4, int8_t, int16_t>;
    using Medium = std::conditional_t<sizeof(Int) == 4, int16_t, int32_t>;
    std::vector<Int> out;
    if (!count) return out;
    if (count > (SIZE_MAX / 2 - 64) / sizeof(Int)) return std::nullopt;
    const size_t codes = (count * 2 + 7) / 8;
    Buffer work(scratchFor(sizeof(Int) + codes + count * sizeof(Int), in.size()));
    const auto size = fastDecompress(in, work);
    if (!size || *size < sizeof(Int) + codes) return std::nullopt;
    const std::byte* const end = work.data() + *size;
    Signed common;
    std::memcpy(&common, work.data(), sizeof common);
    const std::byte* code = work.data() + sizeof(Int);
    const std::byte* data = code + codes;
    const auto take = [&](auto tag) -> std::optional<Int> {
        using T = decltype(tag);
        if (static_cast<size_t>(end - data) < sizeof(T)) return std::nullopt;
        T value;
        std::memcpy(&value, data, sizeof value);
        data += sizeof value;
        return static_cast<Int>(static_cast<Signed>(value));
    };
    out.reserve(count);
    Int previous = 0;
    for (size_t i = 0; i < count; ++i) {
        std::optional<Int> delta;
        switch ((std::to_integer<unsigned>(code[i / 4]) >> (2 * (i % 4))) & 3) {
        case 0: delta = static_cast<Int>(common); break;
        case 1: delta = take(Small{}); break;
        case 2: delta = take(Medium{}); break;
        default: delta = take(Signed{}); break;
        }
        if (!delta) return std::nullopt;
        previous = static_cast<Int>(previous + *delta);
        out.push_back(previous);
    }
    return out;
}
}

std::optional<size_t> lz4Block(Bytes in, std::span<std::byte> out) {
    if (in.empty()) return std::nullopt;
    const std::byte* ip = in.data();
    const std::byte* const iend = ip + in.size();
    std::byte* const begin = out.data();
    std::byte* op = begin;
    std::byte* const oend = begin + out.size();
    const auto extend = [&](size_t& length) {
        for (;;) {
            if (ip >= iend) return false;
            const auto b = std::to_integer<unsigned>(*ip++);
            length += b;
            if (b != 255) return true;
        }
    };
    while (ip < iend) {
        const auto token = std::to_integer<unsigned>(*ip++);
        size_t literals = token >> 4;
        if (literals == 15 && !extend(literals)) return std::nullopt;
        if (literals > static_cast<size_t>(iend - ip) || literals > static_cast<size_t>(oend - op)) return std::nullopt;
        if (literals) std::memcpy(op, ip, literals);
        ip += literals;
        op += literals;
        if (ip == iend) break;
        if (iend - ip < 2) return std::nullopt;
        const size_t offset = std::to_integer<size_t>(ip[0]) | (std::to_integer<size_t>(ip[1]) << 8);
        ip += 2;
        if (!offset || offset > static_cast<size_t>(op - begin)) return std::nullopt;
        size_t length = token & 15;
        if (length == 15 && !extend(length)) return std::nullopt;
        length += 4;
        if (length > static_cast<size_t>(oend - op)) return std::nullopt;
        const std::byte* from = op - offset;
        if (offset >= length) {
            std::memcpy(op, from, length);
            op += length;
        } else if (offset == 1) {
            std::memset(op, std::to_integer<int>(*from), length);
            op += length;
        } else {
            for (size_t i = 0; i < length; ++i) *op++ = *from++;
        }
    }
    return static_cast<size_t>(op - begin);
}

std::optional<size_t> fastDecompress(Bytes in, std::span<std::byte> out) {
    if (in.empty()) return std::nullopt;
    const auto chunks = std::to_integer<unsigned>(in[0]);
    in = in.subspan(1);
    if (!chunks) return lz4Block(in, out);
    size_t total = 0;
    for (unsigned i = 0; i < chunks; ++i) {
        int32_t size;
        if (in.size() < sizeof size) return std::nullopt;
        std::memcpy(&size, in.data(), sizeof size);
        in = in.subspan(sizeof size);
        if (size < 0 || static_cast<size_t>(size) > in.size()) return std::nullopt;
        const auto decoded = lz4Block(in.first(static_cast<size_t>(size)), out.subspan(total));
        if (!decoded) return std::nullopt;
        total += *decoded;
        in = in.subspan(static_cast<size_t>(size));
    }
    return total;
}

std::optional<Buffer> fastDecompressed(Bytes in, size_t size) {
    Buffer out(scratchFor(size, in.size()));
    const auto got = fastDecompress(in, out);
    if (!got || *got != size) return std::nullopt;
    out.resize(size);
    return out;
}

std::optional<std::vector<uint32_t>> decodeInts32(Bytes in, size_t count) { return decodeInts<uint32_t>(in, count); }

std::optional<std::vector<uint64_t>> decodeInts64(Bytes in, size_t count) { return decodeInts<uint64_t>(in, count); }
}
#endif
