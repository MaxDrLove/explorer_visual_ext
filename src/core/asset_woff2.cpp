#include "asset_font.h"
#include <brotli/decode.h>
#include <woff2/decode.h>
#include <woff2/output.h>
#include <atomic>
#include <cstring>

// The only file that touches Google's woff2/brotli decoders. They are fuzzed, but they parse hostile input in
// native code inside the shell host: sizes are bounded before they run and memory faults are absorbed.
namespace eve::asset {
namespace {
constexpr uint32_t woff2Signature = tag('w', 'O', 'F', '2'), flavorCollection = tag('t', 't', 'c', 'f');
constexpr size_t woff2Header = 48;
std::atomic<uint32_t> faults{0};

int absorb(unsigned long code) noexcept {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
        return EXCEPTION_EXECUTE_HANDLER;
    default:
        return EXCEPTION_CONTINUE_SEARCH;  // C++ exceptions (bad_alloc) travel on to the caller's catch
    }
}
// No C++ objects with destructors may live in these two frames (structured exception handling).
bool convert(const uint8_t* data, size_t size, woff2::WOFF2Out* out, bool* faulted) {
    __try {
        return woff2::ConvertWOFF2ToTTF(data, size, out);
    } __except (absorb(GetExceptionCode())) {
        *faulted = true;
        faults.fetch_add(1);
        return false;
    }
}
bool inflateBrotli(const uint8_t* data, size_t size, uint8_t* out, size_t* outSize) {
    __try {
        return BrotliDecoderDecompress(size, data, outSize, out) == BROTLI_DECODER_RESULT_SUCCESS;
    } __except (absorb(GetExceptionCode())) {
        faults.fetch_add(1);
        return false;
    }
}

// UIntBase128 as the reference decoder reads it: at most 5 bytes, no leading zero, no overflow.
bool base128(Bytes b, size_t& at, uint32_t& value) noexcept {
    uint32_t result = 0;
    for (int i = 0; i < 5; ++i) {
        if (at >= b.size()) return false;
        const uint32_t code = std::to_integer<uint32_t>(b[at++]);
        if ((i == 0 && code == 0x80) || (result & 0xfe000000)) return false;
        result = (result << 7) | (code & 0x7f);
        if (!(code & 0x80)) {
            value = result;
            return true;
        }
    }
    return false;
}

// The decoder sizes its buffers from the table directory (a hostile file can ask for gigabytes), so the
// directory is read first with the same rules and the declared sizes are capped before the decoder runs.
Result<void> checkDirectory(Bytes file) {
    const uint32_t count = peek(file, 12, 2);
    if (!count || count > maxTables) return fail("Invalid WOFF2 table count", E_INVALIDARG);
    size_t at = woff2Header;
    uint64_t transformed = 0, original = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (at >= file.size()) return fail("Truncated WOFF2 table directory");
        const uint32_t flags = std::to_integer<uint32_t>(file[at++]), known = flags & 0x3f;
        uint32_t name = 0;
        if (known == 0x3f) {
            if (at + 4 > file.size()) return fail("Truncated WOFF2 table directory");
            name = peek(file, at, 4);
            at += 4;
        }
        // Known-tag indices 10 and 11 are glyf and loca: transformed by default (version 0), all others the reverse.
        const bool outline = known == 10 || known == 11 || name == tag('g', 'l', 'y', 'f') ||
                             name == tag('l', 'o', 'c', 'a');
        const bool transform = outline ? (flags >> 6) == 0 : (flags >> 6) != 0;
        uint32_t length = 0, stored = 0;
        if (!base128(file, at, length)) return fail("Invalid WOFF2 table directory");
        stored = length;
        if (transform && !base128(file, at, stored)) return fail("Invalid WOFF2 table directory");
        original += length;
        transformed += stored;
        if (original > fontLimit || transformed > fontLimit) return fail("Font exceeds the size limit", E_INVALIDARG);
    }
    return {};
}
}

uint32_t decoderFaults() noexcept { return faults.load(); }

Result<Unpacked> unpackWoff2(Bytes file) try {
    if (file.size() < woff2Header || peek(file, 0, 4) != woff2Signature) return fail("Not a WOFF2 font");
    Unpacked out;
    out.flavor = peek(file, 4, 4);
    if (out.flavor != 0x00010000 && out.flavor != tag('t', 'r', 'u', 'e') && out.flavor != tag('O', 'T', 'T', 'O') &&
        out.flavor != flavorCollection)
        return fail("Unsupported font flavor", WINCODEC_ERR_UNSUPPORTEDOPERATION);
    const uint32_t declaredLength = peek(file, 8, 4);
    if (declaredLength > file.size() || declaredLength < woff2Header) return fail("Truncated WOFF2 font");
    const Bytes whole = file.first(declaredLength);
    out.major = static_cast<uint16_t>(peek(whole, 24, 2));
    out.minor = static_cast<uint16_t>(peek(whole, 26, 2));
    if (auto ok = checkDirectory(whole); !ok) return std::unexpected(ok.error());

    std::string sfnt;
    woff2::WOFF2StringOut sink(&sfnt);
    sink.SetMaxSize(fontLimit);
    bool faulted = false;
    if (!convert(reinterpret_cast<const uint8_t*>(whole.data()), whole.size(), &sink, &faulted) || !sink.Size() ||
        sink.Size() > sfnt.size())
        return fail(faulted ? "The WOFF2 decoder failed on this font" : "Cannot decode the WOFF2 font");
    out.sfnt.resize(sink.Size());
    std::memcpy(out.sfnt.data(), sfnt.data(), out.sfnt.size());
    sfnt = {};

    const uint32_t metaOffset = peek(whole, 28, 4), metaLength = peek(whole, 32, 4), metaOriginal = peek(whole, 36, 4);
    if (metaOffset && metaLength && metaOriginal && metaOriginal <= metaLimit &&
        uint64_t(metaOffset) + metaLength <= whole.size()) {
        Buffer xml(metaOriginal);
        size_t size = xml.size();
        if (inflateBrotli(reinterpret_cast<const uint8_t*>(whole.data()) + metaOffset, metaLength,
                          reinterpret_cast<uint8_t*>(xml.data()), &size)) {
            xml.resize(size);
            out.metadata = std::move(xml);
        }
    }
    return out;
} catch (const std::bad_alloc&) {
    return fail("Out of memory while decoding", E_OUTOFMEMORY);
} catch (const std::length_error&) {
    return fail("Font exceeds the size limit", E_INVALIDARG);
}
}
