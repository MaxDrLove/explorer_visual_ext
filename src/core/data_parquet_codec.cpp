#include "data_parquet.h"
#include "tools.h"
#include <miniz.h>
#include <zstd.h>

// Page decompressors for the Parquet codecs that can be decoded without a dependency: SNAPPY and LZ4 are written
// here (both are tiny block formats), GZIP goes through the shared inflater and ZSTD through the linked zstd decoder.
// All of them are bounded by the output size the page header declares.
namespace eve::data::parquet {
namespace {
// Appends `length` bytes copied from `distance` bytes back; the regions may overlap, as in LZ77.
bool copyBack(Buffer& out, size_t distance, size_t length, size_t limit) {
    if (distance == 0 || distance > out.size() || length > limit - out.size()) return false;
    const size_t from = out.size() - distance, at = out.size();
    out.resize(at + length);
    for (size_t i = 0; i < length; ++i) out[at + i] = out[from + i];
    return true;
}

// Some writers chain several gzip members in one page, which the shared single-member `gunzip` stops after.
Result<Buffer> gunzipMembers(Bytes in, size_t expected) {
    if (expected == 0) return Buffer{};
    Buffer out(expected);
    size_t pos = 0, produced = 0;
    while (pos < in.size() && produced <= expected) {
        const auto rest = in.subspan(pos);
        if (rest.size() < 18 || octet(rest, 0) != 0x1f || octet(rest, 1) != 0x8b || octet(rest, 2) != 8 || (octet(rest, 3) & 0xe0))
            return fail("Invalid gzip header");
        const unsigned flags = octet(rest, 3);
        size_t at = 10;
        if (flags & 4) {
            if (rest.size() < at + 2) return fail("Invalid gzip header");
            at += 2 + (octet(rest, at) | (octet(rest, at + 1) << 8));
        }
        for (const unsigned bit : {8u, 16u}) {
            if (!(flags & bit)) continue;
            while (at < rest.size() && octet(rest, at) != 0) ++at;
            ++at;
        }
        if (flags & 2) at += 2;
        if (at >= rest.size()) return fail("Invalid gzip header");
        tinfl_decompressor state;
        tinfl_init(&state);
        size_t inSize = rest.size() - at, outSize = expected - produced;
        const auto status = tinfl_decompress(&state, reinterpret_cast<const mz_uint8*>(rest.data()) + at, &inSize,
                                             reinterpret_cast<mz_uint8*>(out.data()),
                                             reinterpret_cast<mz_uint8*>(out.data()) + produced, &outSize,
                                             TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        if (status != TINFL_STATUS_DONE) return fail("Corrupt compressed data");
        at += inSize;
        if (rest.size() - at < 8) return fail("Corrupt compressed data");
        const uint32_t crc = octet(rest, at) | (octet(rest, at + 1) << 8) | (octet(rest, at + 2) << 16) |
                             (static_cast<uint32_t>(octet(rest, at + 3)) << 24);
        if (crc != mz_crc32(0, reinterpret_cast<const mz_uint8*>(out.data()) + produced, outSize))
            return fail("Corrupt compressed data");
        produced += outSize;
        pos += at + 8;
    }
    if (produced != expected || pos != in.size()) return fail("GZIP page has an unexpected size");
    return out;
}

uint32_t bigEndian(Bytes b, size_t at) noexcept {
    return (static_cast<uint32_t>(octet(b, at)) << 24) | (static_cast<uint32_t>(octet(b, at + 1)) << 16) |
           (static_cast<uint32_t>(octet(b, at + 2)) << 8) | octet(b, at + 3);
}
}

Result<Buffer> snappyDecompress(Bytes in, size_t limit) try {
    size_t pos = 0;
    uint64_t length = 0;
    for (unsigned shift = 0;; shift += 7) {
        if (pos >= in.size() || shift > 28) return fail("Invalid Snappy data");
        const auto b = octet(in, pos++);
        length |= static_cast<uint64_t>(b & 0x7f) << shift;
        if (!(b & 0x80)) break;
    }
    if (length > limit) return fail("Snappy data exceeds the size limit", E_INVALIDARG);
    Buffer out;
    out.reserve(static_cast<size_t>(std::min<uint64_t>(length, in.size() * 64 + 64)));
    while (pos < in.size()) {
        const auto tag = octet(in, pos++);
        size_t run = 0, distance = 0;
        if ((tag & 3) == 0) {
            run = tag >> 2;
            if (run >= 60) {
                const size_t extra = run - 59;
                if (extra > in.size() - pos) return fail("Invalid Snappy data");
                run = 0;
                for (size_t i = 0; i < extra; ++i) run |= static_cast<size_t>(octet(in, pos + i)) << (8 * i);
                pos += extra;
            }
            ++run;
            if (run > in.size() - pos || run > length - out.size()) return fail("Invalid Snappy data");
            out.insert(out.end(), in.begin() + static_cast<ptrdiff_t>(pos), in.begin() + static_cast<ptrdiff_t>(pos + run));
            pos += run;
            continue;
        }
        const size_t offsetBytes = (tag & 3) == 1 ? 1 : (tag & 3) == 2 ? 2 : 4;
        if (offsetBytes > in.size() - pos) return fail("Invalid Snappy data");
        if ((tag & 3) == 1) {
            run = 4 + ((tag >> 2) & 7);
            distance = (static_cast<size_t>(tag >> 5) << 8) | octet(in, pos);
        } else {
            run = 1 + (tag >> 2);
            for (size_t i = 0; i < offsetBytes; ++i) distance |= static_cast<size_t>(octet(in, pos + i)) << (8 * i);
        }
        pos += offsetBytes;
        if (!copyBack(out, distance, run, static_cast<size_t>(length))) return fail("Invalid Snappy data");
    }
    if (out.size() != length) return fail("Snappy data is truncated");
    return out;
} catch (const std::bad_alloc&) {
    return fail("Out of memory while decompressing", E_OUTOFMEMORY);
}

Result<Buffer> lz4Decompress(Bytes in, size_t expected) try {
    Buffer out;
    out.reserve(std::min(expected, in.size() * 255 + 255));
    size_t pos = 0;
    // A length continues through 255-valued bytes; the sum stays bounded by the output size.
    const auto extended = [&](size_t base, size_t& value) {
        value = base;
        if (base != 15) return true;
        for (;;) {
            if (pos >= in.size()) return false;
            const auto b = octet(in, pos++);
            value += b;
            if (value > expected) return false;
            if (b != 255) return true;
        }
    };
    while (pos < in.size()) {
        const auto token = octet(in, pos++);
        size_t literals = 0;
        if (!extended(token >> 4, literals) || literals > in.size() - pos || literals > expected - out.size())
            return fail("Invalid LZ4 data");
        out.insert(out.end(), in.begin() + static_cast<ptrdiff_t>(pos), in.begin() + static_cast<ptrdiff_t>(pos + literals));
        pos += literals;
        if (pos == in.size()) break;    // the last sequence carries only literals
        if (in.size() - pos < 2) return fail("Invalid LZ4 data");
        const size_t distance = octet(in, pos) | (octet(in, pos + 1) << 8);
        pos += 2;
        size_t match = 0;
        if (!extended(token & 15, match) || !copyBack(out, distance, match + 4, expected)) return fail("Invalid LZ4 data");
    }
    if (out.size() != expected) return fail("LZ4 data is truncated");
    return out;
} catch (const std::bad_alloc&) {
    return fail("Out of memory while decompressing", E_OUTOFMEMORY);
}

Result<Buffer> decompress(int32_t method, Bytes in, size_t expected, size_t limit) try {
    if (expected > limit) return fail("Parquet page is too large", E_INVALIDARG);
    switch (method) {
    case codec::uncompressed: return Buffer(in.begin(), in.end());
    case codec::snappy: {
        auto out = snappyDecompress(in, expected);
        if (out && out->size() != expected) return fail("Snappy page has an unexpected size");
        return out;
    }
    case codec::gzip: {
        auto out = gunzip(in, expected);
        // Some writers emit a zlib stream under the GZIP name.
        if (!out && !in.empty() && octet(in, 0) == 0x78) out = inflateZlib(in, expected);
        if (out && out->size() == expected) return out;
        if (!in.empty() && octet(in, 0) == 0x1f) return gunzipMembers(in, expected);
        if (!out) return out;
        return fail("GZIP page has an unexpected size");
    }
    case codec::zstd: {
        const auto declared = ZSTD_getFrameContentSize(in.data(), in.size());
        if (declared == ZSTD_CONTENTSIZE_ERROR || (declared != ZSTD_CONTENTSIZE_UNKNOWN && declared > expected))
            return fail("Invalid ZSTD data", E_INVALIDARG);
        Buffer out(expected);
        const auto n = ZSTD_decompress(out.data(), out.size(), in.data(), in.size());
        if (ZSTD_isError(n) || n != expected) return fail("Invalid ZSTD data");
        return out;
    }
    case codec::lz4Raw: return lz4Decompress(in, expected);
    case codec::lz4: {
        // The legacy LZ4 codec is Hadoop's framing: repeated (decompressed size, compressed size, block), both sizes
        // big endian; some writers store a bare block instead.
        Buffer framed;
        size_t pos = 0;
        bool hadoop = in.size() >= 8;
        while (hadoop && pos < in.size()) {
            if (in.size() - pos < 8) { hadoop = false; break; }
            const size_t raw = bigEndian(in, pos), packed = bigEndian(in, pos + 4);
            pos += 8;
            if (packed > in.size() - pos || raw > expected - framed.size()) { hadoop = false; break; }
            auto block = lz4Decompress(in.subspan(pos, packed), raw);
            if (!block) { hadoop = false; break; }
            framed.insert(framed.end(), block->begin(), block->end());
            pos += packed;
        }
        if (hadoop && framed.size() == expected) return framed;
        return lz4Decompress(in, expected);
    }
    default: return fail("Unsupported Parquet codec", E_NOTIMPL);
    }
} catch (const std::bad_alloc&) {
    return fail("Out of memory while decompressing", E_OUTOFMEMORY);
}
}
