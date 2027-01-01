#pragma once
#include "core.h"
#include <chrono>
#include <functional>

// Bounded Zstandard decoding on top of the linked decoder (<zstd.h>). Compressed bytes are pulled through
// `ZstdSource`, decompressed bytes are pushed to `ZstdSink` in chunks of about 128 KiB, a hard output budget stops a
// decompression bomb and windows larger than 128 MiB are refused before any buffer is allocated. Skippable frames,
// concatenated frames (pzstd, seekable zstd) and content checksums are handled.
namespace eve::stream {
inline constexpr unsigned zstdWindowLogMax = 27;   // 128 MiB
inline constexpr uint64_t zstdWindowLimit = uint64_t(1) << zstdWindowLogMax;

enum class ZstdOutcome {
    finished,     // every frame was decoded and verified
    stopped,      // the sink asked to stop
    budget,       // more output exists than `maxOutput` allows
    truncated,    // the input ended inside a frame
    corrupt,      // invalid structure or checksum mismatch
    dictionary,   // a frame needs a dictionary
    window        // a frame declares a window larger than the limit
};
struct ZstdInfo {
    uint64_t output{};   // bytes handed to the sink
    size_t frames{};     // complete frames, skippable ones included
    bool trailing{};     // bytes after the last frame are not Zstandard and were ignored
};
// Returns the next chunk of compressed input, valid until the next call; an empty chunk means the end of the input.
using ZstdSource = std::function<Bytes()>;
// Receives decompressed bytes; returning false stops the decoder.
using ZstdSink = std::function<bool(Bytes)>;

// Never throws for malformed input; allocation failures surface as std::bad_alloc.
[[nodiscard]] ZstdOutcome zstdDecode(const ZstdSource& source, const ZstdSink& sink, uint64_t maxOutput,
                                     ZstdInfo* info = nullptr);

struct ZstdFrame {
    bool skippable{};
    uint64_t headerSize{};    // bytes before the first block (skippable frames: 8)
    uint64_t payload{};       // skippable frames: bytes after the 8-byte header
    uint64_t contentSize{};   // declared decompressed size, when hasContentSize
    bool hasContentSize{};
    uint64_t windowSize{};
    uint32_t dictionary{};    // dictionary id, 0 when the frame names none
    bool checksum{};
};
enum class ZstdHeaderStatus {
    ok,
    needMore,   // `wanted` bytes are needed in total
    invalid,
    window      // the declared window is beyond what any decoder accepts
};
struct ZstdHeader {
    ZstdHeaderStatus status{ZstdHeaderStatus::invalid};
    ZstdFrame frame;
    size_t wanted{};
};
// Parses the frame header at the start of `prefix`.
[[nodiscard]] ZstdHeader zstdHeader(Bytes prefix) noexcept;
// The first regular frame of the stream, found by hopping over skippable frames with small ranged reads.
[[nodiscard]] ZstdHeader zstdFirstFrame(const IByteStream& stream);
// Zstandard magic number, or the magic of a skippable frame.
[[nodiscard]] bool looksLikeZstd(Bytes prefix) noexcept;

struct ZstdSize {
    uint64_t value{};    // decompressed bytes; a lower bound unless `exact`
    bool exact{};
};
// Decompressed size without decompressing: the seekable-format table when present, otherwise the content sizes
// declared by the frame headers, reached by hopping from block header to block header. Gives up at `deadline`
// (value then is what was counted so far) or at the first frame that does not declare its size.
[[nodiscard]] ZstdSize zstdUnpackedSize(const IByteStream& stream, std::chrono::steady_clock::time_point deadline);
}
