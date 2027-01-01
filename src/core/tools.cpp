#include "graphics.h"
#include "tools.h"
#include <miniz.h>
#include <cwctype>

namespace eve {
namespace {
struct Inflated {
    Buffer data;
    size_t consumed{};
    bool finished{};
};
Result<Inflated> inflateCore(Bytes in, size_t limit, bool zlibHeader, bool prefix) {
    auto state = std::make_unique<tinfl_decompressor>();
    tinfl_init(state.get());
    std::vector<mz_uint8> window(TINFL_LZ_DICT_SIZE);
    Inflated result;
    size_t at = 0;
    const int flags = zlibHeader ? TINFL_FLAG_PARSE_ZLIB_HEADER : 0;
    for (;;) {
        size_t inSize = in.size() - result.consumed;
        size_t outSize = window.size() - at;
        const auto status = tinfl_decompress(state.get(),
            reinterpret_cast<const mz_uint8*>(in.data()) + result.consumed, &inSize, window.data(),
            window.data() + at, &outSize, flags);
        result.consumed += inSize;
        if (outSize) {
            const bool over = result.data.size() + outSize > limit;
            const size_t take = over ? limit - result.data.size() : outSize;
            const auto* p = reinterpret_cast<const std::byte*>(window.data() + at);
            result.data.insert(result.data.end(), p, p + take);
            if (over) {
                if (!prefix) return fail("Decompressed data exceeds the size limit", E_INVALIDARG);
                return result;
            }
            at = (at + outSize) & (window.size() - 1);
        }
        if (status == TINFL_STATUS_DONE) {
            result.finished = true;
            return result;
        }
        if (status < 0) {
            if (prefix && status == TINFL_STATUS_FAILED_CANNOT_MAKE_PROGRESS) return result;
            return fail("Corrupt compressed data");
        }
    }
}
unsigned byteAt(Bytes b, size_t i) { return std::to_integer<unsigned>(b[i]); }
}

Result<Buffer> inflateRaw(Bytes deflated, size_t limit) try {
    auto r = inflateCore(deflated, limit, false, false);
    if (!r) return std::unexpected(r.error());
    return std::move(r->data);
} catch (const std::bad_alloc&) {
    return fail("Out of memory while decompressing", E_OUTOFMEMORY);
}
Result<Buffer> inflateZlib(Bytes zlib, size_t limit) try {
    auto r = inflateCore(zlib, limit, true, false);
    if (!r) return std::unexpected(r.error());
    return std::move(r->data);
} catch (const std::bad_alloc&) {
    return fail("Out of memory while decompressing", E_OUTOFMEMORY);
}
Result<Buffer> gunzip(Bytes gzip, size_t limit, bool prefix, GzipInfo* info) try {
    if (gzip.size() < 10 || byteAt(gzip, 0) != 0x1f || byteAt(gzip, 1) != 0x8b || byteAt(gzip, 2) != 8)
        return fail("Invalid gzip header");
    const unsigned flags = byteAt(gzip, 3);
    if (flags & 0xe0) return fail("Reserved gzip flags");
    GzipInfo local;
    local.modified = byteAt(gzip, 4) | byteAt(gzip, 5) << 8 | byteAt(gzip, 6) << 16 | byteAt(gzip, 7) << 24;
    size_t pos = 10;
    if (flags & 4) {
        if (gzip.size() < pos + 2) return fail("Invalid gzip header");
        pos += 2 + (byteAt(gzip, pos) | byteAt(gzip, pos + 1) << 8);
    }
    for (const unsigned bit : {8u, 16u}) {
        if (!(flags & bit)) continue;
        const auto start = pos;
        while (pos < gzip.size() && gzip[pos] != std::byte{0}) ++pos;
        if (pos >= gzip.size()) return fail("Invalid gzip header");
        if (bit == 8) local.name.assign(reinterpret_cast<const char*>(gzip.data()) + start, std::min<size_t>(pos - start, 512));
        ++pos;
    }
    if (flags & 2) pos += 2;
    if (pos > gzip.size()) return fail("Invalid gzip header");
    auto body = inflateCore(gzip.subspan(pos), limit, false, prefix);
    if (!body) return std::unexpected(body.error());
    local.truncated = !body->finished;
    if (body->finished && gzip.size() - pos - body->consumed >= 8) {
        const auto t = gzip.subspan(pos + body->consumed);
        const uint32_t crc = byteAt(t, 0) | byteAt(t, 1) << 8 | byteAt(t, 2) << 16 | uint32_t(byteAt(t, 3)) << 24;
        local.size = byteAt(t, 4) | byteAt(t, 5) << 8 | byteAt(t, 6) << 16 | uint32_t(byteAt(t, 7)) << 24;
        if (crc != mz_crc32(0, reinterpret_cast<const mz_uint8*>(body->data.data()), body->data.size()))
            return fail("Corrupt compressed data");
    }
    if (info) *info = std::move(local);
    return std::move(body->data);
} catch (const std::bad_alloc&) {
    return fail("Out of memory while decompressing", E_OUTOFMEMORY);
}

Result<Buffer> base64Decode(std::string_view text, size_t limit) try {
    Buffer out;
    uint32_t accumulator = 0;
    int bits = 0;
    for (const char c : text) {
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+' || c == '-') v = 62;
        else if (c == '/' || c == '_') v = 63;
        else if (c == '=') break;
        else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        else return fail("Invalid base64 data");
        accumulator = (accumulator << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (out.size() >= limit) return fail("Decoded data exceeds the size limit", E_INVALIDARG);
            out.push_back(static_cast<std::byte>((accumulator >> bits) & 0xff));
        }
    }
    return out;
} catch (const std::bad_alloc&) {
    return fail("Out of memory while decoding", E_OUTOFMEMORY);
}

std::wstring widen(std::string_view utf8) {
    if (utf8.empty()) return {};
    const auto n = static_cast<int>(std::min<size_t>(utf8.size(), INT_MAX));
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), n, nullptr, 0);
    if (length <= 0) return {};
    std::wstring out(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), n, out.data(), length);
    return out;
}
std::string narrow(std::wstring_view text) {
    if (text.empty()) return {};
    const auto n = static_cast<int>(std::min<size_t>(text.size(), INT_MAX));
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), n, nullptr, 0, nullptr, nullptr);
    if (length <= 0) return {};
    std::string out(static_cast<size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), n, out.data(), length, nullptr, nullptr);
    return out;
}
bool naturalLess(std::wstring_view a, std::wstring_view b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (iswdigit(a[i]) && iswdigit(b[j])) {
            size_t ei = i, ej = j;
            while (ei < a.size() && iswdigit(a[ei])) ++ei;
            while (ej < b.size() && iswdigit(b[ej])) ++ej;
            auto da = a.substr(i, ei - i), db = b.substr(j, ej - j);
            while (da.size() > 1 && da.front() == L'0') da.remove_prefix(1);
            while (db.size() > 1 && db.front() == L'0') db.remove_prefix(1);
            if (da.size() != db.size()) return da.size() < db.size();
            if (const int c = da.compare(db)) return c < 0;
            i = ei;
            j = ej;
            continue;
        }
        const auto x = towlower(a[i]), y = towlower(b[j]);
        if (x != y) return x < y;
        ++i;
        ++j;
    }
    return a.size() - i < b.size() - j;
}
std::wstring sizeText(uint64_t bytes, Language language) {
    if (bytes < 1024) return std::format(L"{} {}", bytes, language.text(L"B"));
    static constexpr std::wstring_view units[]{L"KiB", L"MiB", L"GiB", L"TiB"};
    double value = static_cast<double>(bytes) / 1024;
    size_t unit = 0;
    // Judge the rounded value, so 1023.96 KiB reads "1.0 MiB" rather than "1024.0 KiB".
    while (std::round(value * 10) >= 10240 && unit + 1 < std::size(units)) {
        value /= 1024;
        ++unit;
    }
    auto digits = std::format(L"{:.1f}", value);
    if (language.french()) std::ranges::replace(digits, L'.', L',');
    return digits + L' ' + std::wstring(language.text(units[unit]));
}
bool isImageName(std::string_view name) {
    const auto dot = name.rfind('.');
    if (dot == name.npos || name.size() - dot > 8) return false;
    std::string ext(name.substr(dot));
    for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    static constexpr std::string_view known[]{".png", ".jpg", ".jpeg", ".jpe", ".jfif", ".gif", ".bmp", ".webp",
                                              ".tif", ".tiff", ".avif", ".heic", ".jxl", ".ico"};
    return std::ranges::contains(known, ext);
}

Result<wil::com_ptr<IWICBitmapSource>> decodeImage(Bytes encoded) try {
    if (encoded.size() < 8) return fail("Unsupported or corrupt embedded image");
    wil::com_ptr<IWICBitmapDecoder> decoder;
    auto hr = imaging()->CreateDecoderFromStream(memoryStream(encoded).get(), nullptr,
                                                  WICDecodeMetadataCacheOnDemand, decoder.put());
    if (FAILED(hr)) return fail("Unsupported or corrupt embedded image", hr);
    wil::com_ptr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, frame.put());
    if (FAILED(hr)) return fail("Unsupported or corrupt embedded image", hr);
    UINT w{}, h{};
    hr = frame->GetSize(&w, &h);
    if (FAILED(hr) || !validImage(w, h)) return fail("Unsupported or corrupt embedded image", FAILED(hr) ? hr : WINCODEC_ERR_BADIMAGE);
    return frame.query<IWICBitmapSource>();
} catch (const wil::ResultException& e) {
    return fail("Unsupported or corrupt embedded image", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory while decoding", E_OUTOFMEMORY);
}

struct ZipArchive::Impl {
    mz_zip_archive zip{};
    std::shared_ptr<IByteStream> stream;
    std::vector<Entry> entries;
    ~Impl() { mz_zip_reader_end(&zip); }
};
namespace {
uint64_t le64(Bytes b, size_t at) {
    return number(b, at, 4, true) | (uint64_t(number(b, at + 4, 4, true)) << 32);
}
// miniz reads the whole central directory, so bound its size and entry count before it sees the file.
Result<size_t> guardIndex(const IByteStream& stream, size_t maxEntries) try {
    constexpr uint64_t maxIndex = 32 * MiB;
    const uint64_t total = stream.size();
    if (total < 22) return fail("Invalid ZIP archive");
    const auto window = static_cast<size_t>(std::min<uint64_t>(total, 22 + 65535 + 20));
    auto tail = stream.read(total - window, window);
    if (!tail) return std::unexpected(tail.error());
    const Bytes b = *tail;
    const auto at = chars(b).rfind("PK\x05\x06"sv);
    if (at == std::string_view::npos || b.size() - at < 22) return fail("Invalid ZIP archive");
    uint64_t entries = number(b, at + 10, 2, true), index = number(b, at + 12, 4, true);
    if (entries == 0xffff || index == 0xffffffff) {
        if (at < 20 || !chars(b).substr(at - 20).starts_with("PK\x06\x07"sv)) return fail("Invalid ZIP64 locator");
        const uint64_t record = le64(b, at - 12);
        if (record > total || total - record < 56) return fail("Invalid ZIP64 record");
        auto head = stream.read(record, 56);
        if (!head) return std::unexpected(head.error());
        const Bytes z = *head;
        if (!chars(z).starts_with("PK\x06\x06"sv)) return fail("Invalid ZIP64 record");
        entries = le64(z, 32);
        index = le64(z, 40);
    }
    if (entries > maxEntries || index > maxIndex) return fail("Archive index too large");
    return static_cast<size_t>(entries);
} catch (const wil::ResultException& e) {
    return fail("Invalid ZIP archive", e.GetErrorCode());
}
size_t readAt(void* opaque, mz_uint64 offset, void* out, size_t n) noexcept try {
    const auto& stream = *static_cast<const IByteStream*>(opaque);
    if (offset >= stream.size()) return 0;
    // miniz asks for a stored entry in one piece, but a stream refuses reads above maxInput.
    const auto want = static_cast<size_t>(std::min<uint64_t>(n, stream.size() - offset));
    constexpr size_t chunk = 8 * MiB;
    size_t done = 0;
    while (done < want) {
        auto bytes = stream.read(offset + done, std::min(chunk, want - done));
        if (!bytes || bytes->empty()) break;
        std::memcpy(static_cast<std::byte*>(out) + done, bytes->data(), bytes->size());
        done += bytes->size();
    }
    return done;
} catch (...) {
    return 0;
}
std::string slashes(std::string_view name, bool lower) {
    std::string out(name);
    for (auto& c : out) {
        if (c == '\\') c = '/';
        else if (lower && c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return out;
}
}

ZipArchive::ZipArchive(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
ZipArchive::ZipArchive(ZipArchive&&) noexcept = default;
ZipArchive& ZipArchive::operator=(ZipArchive&&) noexcept = default;
ZipArchive::~ZipArchive() = default;

Result<ZipArchive> ZipArchive::open(std::shared_ptr<IByteStream> stream, size_t maxEntries) try {
    if (!stream) return fail("Missing stream", E_POINTER);
    auto expected = guardIndex(*stream, maxEntries);
    if (!expected) return std::unexpected(expected.error());
    auto impl = std::make_unique<Impl>();
    impl->stream = std::move(stream);
    impl->zip.m_pRead = readAt;
    impl->zip.m_pIO_opaque = impl->stream.get();
    if (!mz_zip_reader_init(&impl->zip, impl->stream->size(), MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY))
        return fail("Invalid or unsupported ZIP archive");
    const auto count = mz_zip_reader_get_num_files(&impl->zip);
    if (count > maxEntries) return fail("Archive index too large");
    impl->entries.reserve(count);
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&impl->zip, i, &stat)) return fail("Invalid ZIP entry");
        Entry entry;
        entry.name = stat.m_filename;
        entry.size = stat.m_uncomp_size;
        entry.packed = stat.m_comp_size;
        entry.method = stat.m_method;
        entry.crc = stat.m_crc32;
        entry.directory = mz_zip_reader_is_file_a_directory(&impl->zip, i) != 0;
        entry.encrypted = stat.m_is_encrypted != 0;
        entry.utf8 = (stat.m_bit_flag & 0x800) != 0;
        entry.index = i;
        impl->entries.push_back(std::move(entry));
    }
    return ZipArchive(std::move(impl));
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
}
std::span<const ZipArchive::Entry> ZipArchive::entries() const noexcept {
    return impl_ ? std::span<const Entry>(impl_->entries) : std::span<const Entry>{};
}
const ZipArchive::Entry* ZipArchive::find(std::string_view name, bool ignoreCase) const noexcept try {
    if (!impl_) return nullptr;
    const auto wanted = slashes(name, ignoreCase);
    for (const auto& entry : impl_->entries)
        if (slashes(entry.name, ignoreCase) == wanted) return &entry;
    return nullptr;
} catch (...) {
    return nullptr;
}
Result<Buffer> ZipArchive::extract(const Entry& entry, size_t limit) const try {
    if (!impl_) return fail("Missing stream", E_POINTER);
    if (entry.encrypted) return fail("Encrypted archive entry", E_ACCESSDENIED);
    if (entry.directory || entry.size > limit) return fail("Archive entry too large", E_INVALIDARG);
    Buffer out(static_cast<size_t>(entry.size));
    if (!out.empty() && !mz_zip_reader_extract_to_mem(&impl_->zip, static_cast<mz_uint>(entry.index), out.data(),
                                                      out.size(), 0))
        return fail("Corrupt archive entry");
    return out;
} catch (const std::bad_alloc&) {
    return fail("Out of memory while decompressing", E_OUTOFMEMORY);
}
}
