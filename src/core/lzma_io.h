#pragma once
#include "core.h"
#include <7zTypes.h>

// Glue between the LZMA SDK's C interfaces and the extension: an allocator that refuses hostile sizes and a
// look-ahead input over IByteStream with a deadline. Only the 7z and xz readers include this header.
namespace eve::lzma {
// malloc with a per-block cap and a total budget. A header asking for gigabytes gets NULL, which the SDK reports as
// SZ_ERROR_MEM. Free memory through the same instance that allocated it.
class Allocator {
public:
    Allocator(size_t perBlock, size_t budget) noexcept : vt_{&allocate, &release}, perBlock_(perBlock), budget_(budget) {}
    Allocator(const Allocator&) = delete;
    Allocator& operator=(const Allocator&) = delete;
    [[nodiscard]] ISzAllocPtr get() const noexcept { return &vt_; }
    [[nodiscard]] size_t used() const noexcept { return used_; }
private:
    static void* allocate(ISzAllocPtr self, size_t size);
    static void release(ISzAllocPtr self, void* address);
    ISzAlloc vt_;   // first member: the SDK hands the interface pointer back to the callbacks
    size_t perBlock_, budget_, used_{};
};

// ILookInStream over a ranged-read stream. Reads fail with SZ_ERROR_READ once the deadline passes, which bounds every
// SDK loop that pulls input (header parsing, xz index walking, block decoding).
class Input {
public:
    Input(const IByteStream& stream, uint64_t deadline);
    Input(const Input&) = delete;
    Input& operator=(const Input&) = delete;
    [[nodiscard]] ILookInStreamPtr look() noexcept { return &look_.vt; }
    void setDeadline(uint64_t tick) noexcept { source_.deadline = tick; source_.expired = false; }
    [[nodiscard]] bool timedOut() const noexcept { return source_.expired; }
private:
    struct Source {
        ISeekInStream vt;
        const IByteStream* stream;
        uint64_t size, position, deadline;
        bool expired;
    };
    static SRes read(ISeekInStreamPtr self, void* buffer, size_t* size);
    static SRes seek(ISeekInStreamPtr self, Int64* position, ESzSeek origin);
    Source source_;
    CLookToRead2 look_;
    Buffer buffer_;
};

// CRC tables the decoders need; safe to call repeatedly and from several threads.
void initTables();
}
