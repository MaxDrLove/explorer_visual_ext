#pragma once
#include "core.h"
#include <functional>

// Streaming bzip2 decoder with no dependency. Compressed bytes are pulled through `BzipSource`, decompressed bytes are
// pushed to `BzipSink` in chunks of at most 64 KiB, and a hard output budget stops a decompression bomb. Every block
// CRC and the stream CRC are verified, concatenated streams (pbzip2) are decoded one after the other, and memory stays
// bounded by one block (at most 900 kB of 32-bit entries) whatever the input claims.
namespace eve::stream {
enum class BzipOutcome {
    finished,    // every stream was decoded and verified
    stopped,     // the sink asked to stop
    budget,      // more output exists than `maxOutput` allows
    truncated,   // the input ended inside a stream
    corrupt      // invalid structure or CRC mismatch
};
struct BzipInfo {
    unsigned level{};       // block size of the first stream in units of 100 kB (1..9); 0 when no header was read
    size_t streams{};       // complete streams
    size_t blocks{};        // decoded blocks
    uint64_t output{};      // bytes handed to the sink
    bool trailing{};        // bytes after the last stream are not bzip2 and were ignored
};
// Returns the next chunk of compressed input, valid until the next call; an empty chunk means the end of the input.
using BzipSource = std::function<Bytes()>;
// Receives decompressed bytes; returning false stops the decoder. Called at least once per block.
using BzipSink = std::function<bool(Bytes)>;

// Never throws for malformed input; allocation failures surface as std::bad_alloc.
[[nodiscard]] BzipOutcome bzip2Decode(const BzipSource& source, const BzipSink& sink, uint64_t maxOutput,
                                      BzipInfo* info = nullptr);
// `BZh[1-9]` followed by the first block magic (or the end-of-stream magic of an empty stream).
[[nodiscard]] bool looksLikeBzip2(Bytes prefix) noexcept;
}
