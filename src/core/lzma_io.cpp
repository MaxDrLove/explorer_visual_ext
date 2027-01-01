#include "lzma_io.h"
#include <7zCrc.h>
#include <XzCrc64.h>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>

namespace eve::lzma {
namespace {
constexpr size_t blockHeader = 16;   // remembers the block size and keeps user blocks 16-byte aligned
}

void* Allocator::allocate(ISzAllocPtr self, size_t size) {
    auto& a = *const_cast<Allocator*>(reinterpret_cast<const Allocator*>(self));
    if (size == 0 || size > a.perBlock_ || a.used_ + blockHeader > a.budget_ || size > a.budget_ - a.used_ - blockHeader)
        return nullptr;
    auto* raw = static_cast<unsigned char*>(std::malloc(size + blockHeader));
    if (!raw) return nullptr;
    std::memcpy(raw, &size, sizeof size);
    a.used_ += size + blockHeader;
    return raw + blockHeader;
}

void Allocator::release(ISzAllocPtr self, void* address) {
    if (!address) return;
    auto& a = *const_cast<Allocator*>(reinterpret_cast<const Allocator*>(self));
    auto* raw = static_cast<unsigned char*>(address) - blockHeader;
    size_t size;
    std::memcpy(&size, raw, sizeof size);
    a.used_ -= size + blockHeader;
    std::free(raw);
}

Input::Input(const IByteStream& stream, uint64_t deadline)
    : source_{{&read, &seek}, &stream, stream.size(), 0, deadline, false}, look_{}, buffer_(1 << 18) {
    LookToRead2_CreateVTable(&look_, 0);
    look_.realStream = &source_.vt;
    look_.buf = reinterpret_cast<Byte*>(buffer_.data());
    look_.bufSize = buffer_.size();
    look_.pos = look_.size = 0;
}

SRes Input::read(ISeekInStreamPtr self, void* buffer, size_t* size) try {
    auto& s = *const_cast<Source*>(reinterpret_cast<const Source*>(self));
    if (GetTickCount64() > s.deadline) {
        s.expired = true;
        return SZ_ERROR_READ;
    }
    const uint64_t available = s.position < s.size ? s.size - s.position : 0;
    const size_t count = static_cast<size_t>(std::min<uint64_t>({*size, available, maxInput}));
    if (count == 0) {
        *size = 0;
        return SZ_OK;
    }
    const auto data = s.stream->read(s.position, count);
    if (!data || data->size() != count) return SZ_ERROR_READ;
    std::memcpy(buffer, data->data(), count);
    s.position += count;
    *size = count;
    return SZ_OK;
} catch (...) {
    return SZ_ERROR_READ;   // never let an exception unwind through the C frames of the SDK
}

SRes Input::seek(ISeekInStreamPtr self, Int64* position, ESzSeek origin) {
    auto& s = *const_cast<Source*>(reinterpret_cast<const Source*>(self));
    Int64 base = 0;
    switch (origin) {
    case SZ_SEEK_SET: break;
    case SZ_SEEK_CUR: base = static_cast<Int64>(s.position); break;
    case SZ_SEEK_END: base = static_cast<Int64>(s.size); break;
    default: return SZ_ERROR_PARAM;
    }
    if (*position < -base || *position > std::numeric_limits<Int64>::max() - base) return SZ_ERROR_PARAM;
    s.position = static_cast<uint64_t>(base + *position);
    *position = static_cast<Int64>(s.position);
    return SZ_OK;
}

void initTables() {
    static std::once_flag once;
    std::call_once(once, [] {
        CrcGenerateTable();
        Crc64GenerateTable();
    });
}
}
