#include "lzma_xz.h"
#include "lzma_io.h"
#include <Xz.h>

namespace eve::xz {
namespace {
constexpr std::string_view signature{"\xFD" "7zXZ\0", 6};
constexpr size_t step = 64 * 1024;
constexpr size_t infoPerBlock = 64 * MiB, infoBudget = 128 * MiB;      // index records of a hostile file
constexpr size_t decodePerBlock = 128 * MiB, decodeBudget = 192 * MiB; // LZMA2 dictionary and coder buffers

struct Unpacker {
    std::unique_ptr<CXzUnpacker> state = std::make_unique<CXzUnpacker>();
    explicit Unpacker(ISzAllocPtr allocator) { XzUnpacker_Construct(state.get(), allocator); }
    ~Unpacker() { XzUnpacker_Free(state.get()); }
    Unpacker(const Unpacker&) = delete;
    Unpacker& operator=(const Unpacker&) = delete;
};
}

bool looksLikeXz(Bytes prefix) noexcept { return chars(prefix).starts_with(signature); }

Info inspect(const IByteStream& stream, unsigned budgetMs) try {
    Info info{.packed = stream.size()};
    if (const auto head = stream.read(0, static_cast<size_t>(std::min<uint64_t>(stream.size(), 12)));
        head && head->size() >= 8 && chars(*head).starts_with(signature))
        info.check = std::to_integer<unsigned>((*head)[7]) & 0x0F;
    lzma::initTables();
    lzma::Allocator allocator(infoPerBlock, infoBudget);
    lzma::Input input(stream, GetTickCount64() + budgetMs);
    CXzs streams;
    Xzs_CONSTRUCT(&streams)
    Int64 start = 0;
    const SRes res = Xzs_ReadBackward(&streams, input.look(), &start, nullptr, allocator.get());
    if (res == SZ_OK && streams.num != 0) {
        const UInt64 total = Xzs_GetUnpackSize(&streams);
        info.indexed = total != XZ_SIZE_OVERFLOW;
        info.unpacked = info.indexed ? total : 0;
        info.streams = streams.num;
        info.blocks = Xzs_GetNumBlocks(&streams);
    }
    Xzs_Free(&streams, allocator.get());
    return info;
} catch (...) {
    return Info{.packed = stream.size()};
}

End decode(const IByteStream& stream, uint64_t maxOutput, unsigned budgetMs, const Sink& sink) try {
    lzma::initTables();
    lzma::Allocator allocator(decodePerBlock, decodeBudget);
    Unpacker unpacker(allocator.get());
    CXzUnpacker& decoder = *unpacker.state;
    XzUnpacker_Init(&decoder);
    const uint64_t deadline = GetTickCount64() + budgetMs, size = stream.size();
    Buffer output(step);
    uint64_t offset = 0, produced = 0;
    for (;;) {
        const auto count = static_cast<size_t>(std::min<uint64_t>(step, size - offset));
        Buffer input;
        if (count) {
            auto chunk = stream.read(offset, count);
            if (!chunk) return End::damaged;
            input = std::move(*chunk);
        }
        offset += count;
        const bool last = offset >= size;
        const auto* source = reinterpret_cast<const Byte*>(input.data());
        SizeT left = count;
        for (;;) {
            if (GetTickCount64() > deadline) return End::time;
            SizeT produce = output.size(), consume = left;
            ECoderStatus status = CODER_STATUS_NOT_SPECIFIED;
            const SRes res = XzUnpacker_Code(&decoder, reinterpret_cast<Byte*>(output.data()), &produce, source,
                                             &consume, last ? 1 : 0, CODER_FINISH_ANY, &status);
            source += consume;
            left -= consume;
            if (produce) {
                produced += produce;
                if (!sink(Bytes(output.data(), produce))) return End::stopped;
                if (produced >= maxOutput) return End::limit;
            }
            if (res == SZ_ERROR_MEM) return End::memory;
            if (res == SZ_ERROR_NO_ARCHIVE && XzUnpacker_IsStreamWasFinished(&decoder)) return End::finished;
            if (res != SZ_OK) return End::damaged;
            if (consume == 0 && produce == 0) break;   // the decoder wants the next input chunk
        }
        if (last) return XzUnpacker_IsStreamWasFinished(&decoder) ? End::finished : End::damaged;
    }
} catch (const std::bad_alloc&) {
    return End::memory;
} catch (...) {
    return End::damaged;
}
}
