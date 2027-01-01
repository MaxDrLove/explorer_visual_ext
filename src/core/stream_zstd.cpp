#define ZSTD_STATIC_LINKING_ONLY
#include "stream_zstd.h"
#include <zstd.h>
#include <zstd_errors.h>

namespace eve::stream {
namespace {
using Clock = std::chrono::steady_clock;
constexpr uint32_t seekableMagic = 0x8F92EAB1, seekTableMagic = 0x184D2A5E;

uint32_t le32(const Buffer& b, size_t at) {
    return octet(b, at) | octet(b, at + 1) << 8 | octet(b, at + 2) << 16 | uint32_t(octet(b, at + 3)) << 24;
}
using Context = std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)>;
}

bool looksLikeZstd(Bytes prefix) noexcept {
    if (prefix.size() < 4) return false;
    const auto b = [&](size_t i) { return octet(prefix, i); };
    const bool regular = b(0) == 0x28 && b(1) == 0xb5 && b(2) == 0x2f && b(3) == 0xfd;
    const bool skippable = (b(0) & 0xf0) == 0x50 && b(1) == 0x2a && b(2) == 0x4d && b(3) == 0x18;
    return regular || skippable;
}

ZstdHeader zstdHeader(Bytes prefix) noexcept {
    ZstdHeader result;
    ZSTD_FrameHeader header{};
    const size_t wanted = ZSTD_getFrameHeader(&header, prefix.data(), prefix.size());
    if (ZSTD_isError(wanted)) {
        if (ZSTD_getErrorCode(wanted) == ZSTD_error_frameParameter_windowTooLarge) result.status = ZstdHeaderStatus::window;
        return result;
    }
    if (wanted) {
        result.status = ZstdHeaderStatus::needMore;
        result.wanted = wanted;
        return result;
    }
    result.status = ZstdHeaderStatus::ok;
    auto& frame = result.frame;
    if (header.frameType == ZSTD_skippableFrame) {
        frame.skippable = true;
        frame.headerSize = ZSTD_SKIPPABLEHEADERSIZE;
        frame.payload = header.frameContentSize;
        return result;
    }
    frame.headerSize = header.headerSize;
    frame.hasContentSize = header.frameContentSize != ZSTD_CONTENTSIZE_UNKNOWN;
    frame.contentSize = frame.hasContentSize ? header.frameContentSize : 0;
    frame.windowSize = header.windowSize;
    frame.dictionary = header.dictID;
    frame.checksum = header.checksumFlag != 0;
    if (frame.windowSize > zstdWindowLimit) result.status = ZstdHeaderStatus::window;
    return result;
}

ZstdHeader zstdFirstFrame(const IByteStream& stream) {
    uint64_t at = 0;
    for (int hops = 0; hops < 64 && at < stream.size(); ++hops) {
        const auto head = stream.read(at, static_cast<size_t>(std::min<uint64_t>(32, stream.size() - at)));
        if (!head || head->empty()) return {};
        auto parsed = zstdHeader(*head);
        if (parsed.status == ZstdHeaderStatus::needMore) return {};
        if (parsed.status != ZstdHeaderStatus::ok || !parsed.frame.skippable) return parsed;
        at += parsed.frame.headerSize + parsed.frame.payload;
    }
    return {};
}

ZstdOutcome zstdDecode(const ZstdSource& source, const ZstdSink& sink, uint64_t maxOutput, ZstdInfo* info) {
    ZstdInfo local;
    ZstdInfo& stats = info ? *info : local;
    stats = {};
    Context context(ZSTD_createDCtx(), &ZSTD_freeDCtx);
    if (!context) throw std::bad_alloc();
    (void)ZSTD_DCtx_setParameter(context.get(), ZSTD_d_windowLogMax, static_cast<int>(zstdWindowLogMax));
    const auto out = std::make_unique_for_overwrite<std::byte[]>(ZSTD_DStreamOutSize());
    const size_t outSize = ZSTD_DStreamOutSize();

    bool open = false;        // a frame was started and has not ended
    uint64_t since = 0;       // input bytes received after the end of the last frame
    for (;;) {
        const Bytes chunk = source();
        if (chunk.empty()) {
            if (!open) return ZstdOutcome::finished;
            // One to three stray bytes after the last frame are not the start of another frame.
            if (stats.frames && since < 4) {
                stats.trailing = true;
                return ZstdOutcome::finished;
            }
            return ZstdOutcome::truncated;
        }
        if (stats.frames) since += chunk.size();
        ZSTD_inBuffer in{chunk.data(), chunk.size(), 0};
        int idle = 0;
        for (;;) {
            const size_t before = in.pos;
            ZSTD_outBuffer produced{out.get(), outSize, 0};
            const size_t hint = ZSTD_decompressStream(context.get(), &produced, &in);
            if (produced.pos) {
                const uint64_t room = maxOutput - stats.output;
                const bool over = produced.pos > room;
                const size_t n = over ? static_cast<size_t>(room) : produced.pos;
                stats.output += n;
                if (n && !sink(Bytes(out.get(), n))) return ZstdOutcome::stopped;
                if (over) return ZstdOutcome::budget;
            }
            if (ZSTD_isError(hint)) {
                switch (ZSTD_getErrorCode(hint)) {
                case ZSTD_error_prefix_unknown:
                    if (stats.frames && !open) {
                        stats.trailing = true;
                        return ZstdOutcome::finished;
                    }
                    return ZstdOutcome::corrupt;
                case ZSTD_error_dictionary_wrong:
                case ZSTD_error_dictionary_corrupted:
                case ZSTD_error_dictionaryCreation_failed:
                    return ZstdOutcome::dictionary;
                case ZSTD_error_frameParameter_windowTooLarge:
                case ZSTD_error_frameParameter_unsupported:
                    return ZstdOutcome::window;
                case ZSTD_error_memory_allocation:
                    throw std::bad_alloc();
                default:
                    return ZstdOutcome::corrupt;
                }
            }
            open = hint != 0;
            if (!open) {
                ++stats.frames;
                since = in.size - in.pos;
            }
            if (produced.pos || in.pos != before) idle = 0;
            else if (++idle > 2) return ZstdOutcome::corrupt;   // a decoder that neither reads nor writes would spin
            if (in.pos < in.size) continue;
            // The output buffer was filled: the decoder may still hold bytes it could not flush.
            if (open && produced.pos == produced.size) continue;
            break;
        }
    }
}

ZstdSize zstdUnpackedSize(const IByteStream& stream, Clock::time_point deadline) {
    const uint64_t size = stream.size();
    const auto read = [&](uint64_t at, size_t count) {
        if (at >= size) return Buffer{};
        auto got = stream.read(at, static_cast<size_t>(std::min<uint64_t>(count, size - at)));
        return got ? std::move(*got) : Buffer{};
    };

    // Seekable format: a skippable frame at the very end lists every frame and its decompressed size.
    if (size >= 17) {
        const auto footer = read(size - 9, 9);
        if (footer.size() == 9 && le32(footer, 5) == seekableMagic) {
            const uint32_t frames = le32(footer, 0);
            const size_t entry = octet(footer, 4) & 0x80 ? 12 : 8;
            const uint64_t tableBytes = uint64_t(frames) * entry;
            if (tableBytes <= 16 * MiB && tableBytes + 17 <= size) {
                const uint64_t start = size - 17 - tableBytes;
                const auto table = read(start, static_cast<size_t>(tableBytes) + 8);
                if (table.size() == tableBytes + 8 && le32(table, 0) == seekTableMagic &&
                    le32(table, 4) == tableBytes + 9) {
                    uint64_t packed = 0, unpacked = 0;
                    for (uint32_t i = 0; i < frames; ++i) {
                        packed += le32(table, 8 + size_t(i) * entry);
                        unpacked += le32(table, 12 + size_t(i) * entry);
                    }
                    if (packed == start) return {unpacked, true};
                }
            }
        }
    }

    uint64_t at = 0, total = 0;
    size_t blocks = 0;
    // Headers are read through a small window: thousands of tiny blocks then cost a handful of reads.
    Buffer window;
    uint64_t windowAt = 0;
    const auto look = [&](uint64_t from, size_t count) -> Bytes {
        const uint64_t end = windowAt + window.size();
        const bool covered = from >= windowAt && from < end;
        if (!covered || (from + count > end && end < size)) {
            window = read(from, std::max<size_t>(count, 4096));
            windowAt = from;
        }
        if (from < windowAt || from - windowAt >= window.size()) return {};
        const auto offset = static_cast<size_t>(from - windowAt);
        return Bytes(window).subspan(offset, std::min(count, window.size() - offset));
    };
    while (at < size) {
        if (Clock::now() >= deadline) return {total, false};
        const auto parsed = zstdHeader(look(at, 32));
        if (parsed.status != ZstdHeaderStatus::ok) return {total, false};
        const auto& frame = parsed.frame;
        if (frame.skippable) {
            at += frame.headerSize + frame.payload;
            continue;
        }
        if (!frame.hasContentSize) return {total, false};
        total += frame.contentSize;
        at += frame.headerSize;
        for (;;) {
            if ((++blocks & 63) == 0 && Clock::now() >= deadline) return {total, false};
            const auto block = look(at, 3);
            if (block.size() != 3) return {total, false};
            const uint32_t header = octet(block, 0) | octet(block, 1) << 8 | octet(block, 2) << 16;
            const unsigned type = (header >> 1) & 3;
            if (type == 3) return {total, false};
            at += 3 + (type == 1 ? 1 : header >> 3);
            if (header & 1) break;
        }
        if (frame.checksum) at += 4;
    }
    return {total, at == size};
}
}
