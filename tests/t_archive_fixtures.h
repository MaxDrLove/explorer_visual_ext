#pragma once
#include "harness.h"
#include "arc_formats.h"
#include <functional>
#include <map>
#include <set>
#include <thread>

// Fixtures of the archive tests (t_archive*.cpp): hand-assembled gzip, cabinet, LZH and ZIP files, streams that
// synthesize huge inputs on demand, and the helpers that read a listing back. ISO 9660 and UDF builders live in
// t_archive_disc.h.
namespace tests::fx {
using arc::Limits;
using namespace std::chrono_literals;

// ---- Appenders ------------------------------------------------------------------------------------------------
inline void push(Buffer& b, uint64_t value, size_t n = 4) {   // little endian
    for (size_t i = 0; i < n; ++i) b.push_back(static_cast<std::byte>((value >> (8 * i)) & 255));
}
inline void pushBE(Buffer& b, uint64_t value, size_t n = 4) {
    for (size_t i = n; i-- > 0;) b.push_back(static_cast<std::byte>((value >> (8 * i)) & 255));
}
inline void pushText(Buffer& b, std::string_view s) {
    const auto raw = bytes(s);
    b.insert(b.end(), raw.begin(), raw.end());
}
inline void pushData(Buffer& b, const Buffer& more) { b.insert(b.end(), more.begin(), more.end()); }

// ---- Reading a listing back -----------------------------------------------------------------------------------
using Paths = std::set<std::wstring>;
inline void collect(const archive::Node& node, const std::wstring& prefix, Paths& out) {
    for (const auto& [name, kid] : node.kids) {
        const auto path = prefix + name + (kid->folder ? L"/" : L"");
        out.insert(path);
        collect(*kid, path, out);
    }
}
// Every path of the listing; folders end with '/'.
inline Paths paths(const archive::Listing& listing) {
    Paths out;
    collect(listing.root, {}, out);
    return out;
}
inline bool noted(const archive::Listing& listing, std::wstring_view needle) {
    return listing.note.find(needle) != std::wstring::npos;
}
// The listing a handler keeps in Document::cache after the first render or properties call.
inline const archive::Listing& listingOf(const Document& doc) {
    (void)take(doc.handler->read_properties(doc));
    CHECK(doc.cache);
    return *static_cast<const archive::Listing*>(doc.cache.get());
}
// Number of opaque pixels of exactly this 0xRRGGBB colour (glyphs and the badge are flat fills).
inline size_t glyphs(const Bitmap& image, uint32_t rgb) {
    const auto b = static_cast<BYTE>(rgb & 255), g = static_cast<BYTE>((rgb >> 8) & 255), r = static_cast<BYTE>(rgb >> 16);
    size_t count = 0;
    for (size_t i = 0; i < size_t(image.width) * image.height; ++i) {
        const BYTE* p = image.bits + 4 * i;
        count += p[0] == b && p[1] == g && p[2] == r && p[3] == 255;
    }
    return count;
}
inline bool shows(const Bitmap& image, uint32_t rgb) { return glyphs(image, rgb) > 0; }
inline bool same(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height &&
           std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}
// Flat fills of the listing renderer, found again in the bitmaps. The header draws a folder glyph too, so folder rows
// are recognised by counting pixels; only file rows draw the file glyph.
inline constexpr uint32_t kFolderGlyph = 0xe8b64a, kFileGlyph = 0x8aa4c8, kBadge = 0x1968bc;

inline Result<Document> tryOpen(std::string ext, const Buffer& data) {
    return HandlerRegistry{}.open(std::move(ext), take(IByteStream::fromMemory(data)));
}
inline PreviewPage pageOf(const Document& doc, UINT side, size_t first = 0) {
    return take(doc.handler->render_preview_page(doc, side, first));
}
inline bool hasDetail(const Properties& properties, std::wstring_view label, std::wstring_view value) {
    return std::ranges::find(properties.details, std::pair<std::wstring, std::wstring>{label, value}) !=
           properties.details.end();
}
// Incompressible bytes (a linear congruential generator), so that compressed samples stay large.
inline std::string noise(size_t count, uint32_t seed = 1) {
    std::string out(count, '\0');
    for (auto& c : out) {
        seed = seed * 1664525u + 1013904223u;
        c = static_cast<char>(seed >> 24);
    }
    return out;
}

using Lister = Result<void> (*)(archive::Listing&, const IByteStream&, Language, const Limits&);
inline Language english() { return take(Language::parse("en")); }
inline std::chrono::steady_clock::time_point now() { return std::chrono::steady_clock::now(); }
// Runs `body`; a failure then names `context`, which tells the iterations of a loop over variants apart.
template<class Body> void given(const std::string& context, Body&& body) {
    try {
        body();
    } catch (const std::exception& e) {
        throw std::runtime_error(std::format("{} [{}]", e.what(), context));
    }
}
inline Result<archive::Listing> tryList(Lister lister, const IByteStream& stream, const Limits& limits = {}) {
    archive::Listing listing;
    if (auto done = lister(listing, stream, english(), limits); !done) return std::unexpected(done.error());
    return listing;
}
inline Result<archive::Listing> tryList(Lister lister, Bytes data, const Limits& limits = {}) {
    auto stream = take(IByteStream::fromMemory(data));
    return tryList(lister, *stream, limits);
}
inline archive::Listing list(Lister lister, Bytes data, const Limits& limits = {}) {
    return take(tryList(lister, data, limits));
}
inline std::string failure(const Result<archive::Listing>& result) {
    return result ? std::string{} : result.error().message;
}

// ---- gzip -----------------------------------------------------------------------------------------------------
struct Gz {
    std::string name, comment, extra;
    uint32_t mtime{};
    bool headerCrc{};
};
inline Buffer deflated(Bytes data, int probes = 128) {
    size_t n{};
    void* p = tdefl_compress_mem_to_heap(data.data(), data.size(), &n, probes);
    CHECK(p);
    auto release = wil::scope_exit([&] { mz_free(p); });
    return {static_cast<std::byte*>(p), static_cast<std::byte*>(p) + n};
}
// One gzip member: the header (optional FEXTRA, FNAME, FCOMMENT, FHCRC), the deflate stream, CRC-32 and ISIZE.
inline Buffer gzMember(Bytes data, const Gz& o = {}) {
    Buffer out{std::byte{0x1f}, std::byte{0x8b}, std::byte{8}};
    const unsigned flags = (o.headerCrc ? 2u : 0u) | (o.extra.empty() ? 0u : 4u) | (o.name.empty() ? 0u : 8u) |
                           (o.comment.empty() ? 0u : 16u);
    out.push_back(static_cast<std::byte>(flags));
    push(out, o.mtime);
    out.push_back(std::byte{0});
    out.push_back(std::byte{255});
    if (!o.extra.empty()) {
        push(out, o.extra.size(), 2);
        pushText(out, o.extra);
    }
    if (!o.name.empty()) {
        pushText(out, o.name);
        out.push_back(std::byte{0});
    }
    if (!o.comment.empty()) {
        pushText(out, o.comment);
        out.push_back(std::byte{0});
    }
    if (o.headerCrc) push(out, mz_crc32(0, reinterpret_cast<const BYTE*>(out.data()), out.size()) & 0xffff, 2);
    pushData(out, deflated(data));
    push(out, mz_crc32(0, reinterpret_cast<const BYTE*>(data.data()), data.size()));
    push(out, data.size());
    return out;
}
inline Buffer gzMember(std::string_view data, const Gz& o = {}) { return gzMember(bytes(data), o); }

// ---- Cabinet --------------------------------------------------------------------------------------------------
struct CabFile {
    std::string name;
    uint32_t size{};
    unsigned folder{};
    unsigned attributes = 0x20;
};
struct Cab {
    unsigned folders = 2;
    std::vector<unsigned> methods;   // compression type per folder; stored when missing
    unsigned flags{};                // 1 previous cabinet, 2 next cabinet, 4 reserve fields
    unsigned headerReserve{}, folderReserve{}, dataReserve{};
    std::string previous, previousDisk, next, nextDisk;
    unsigned index{};
    std::optional<uint32_t> cabinetSize;     // overrides the CFHEADER field
    std::optional<unsigned> declaredFiles;   // overrides the CFHEADER file count
};
inline Buffer cabinet(const std::vector<CabFile>& files, const Cab& o = {}) {
    Buffer b;
    pushText(b, "MSCF");
    push(b, 0);
    push(b, 0);   // cbCabinet, patched below
    push(b, 0);
    push(b, 0);   // coffFiles, patched below
    push(b, 0);
    b.push_back(std::byte{3});
    b.push_back(std::byte{1});
    push(b, o.folders, 2);
    push(b, o.declaredFiles.value_or(static_cast<unsigned>(files.size())), 2);
    push(b, o.flags, 2);
    push(b, 1234, 2);
    push(b, o.index, 2);
    if (o.flags & 4) {
        push(b, o.headerReserve, 2);
        b.push_back(static_cast<std::byte>(o.folderReserve));
        b.push_back(static_cast<std::byte>(o.dataReserve));
        b.resize(b.size() + o.headerReserve, std::byte{0xEE});
    }
    const auto zeroTerminated = [&](const std::string& s) {
        pushText(b, s);
        b.push_back(std::byte{0});
    };
    if (o.flags & 1) {
        zeroTerminated(o.previous);
        zeroTerminated(o.previousDisk);
    }
    if (o.flags & 2) {
        zeroTerminated(o.next);
        zeroTerminated(o.nextDisk);
    }
    std::vector<size_t> folderAt;
    for (unsigned i = 0; i < o.folders; ++i) {
        folderAt.push_back(b.size());
        push(b, 0);   // coffCabStart, patched below
        push(b, 1, 2);
        push(b, i < o.methods.size() ? o.methods[i] : 0, 2);
        if (o.flags & 4) b.resize(b.size() + o.folderReserve, std::byte{0xDD});
    }
    put(b, 16, b.size());
    for (const auto& file : files) {
        push(b, file.size);
        push(b, 0);
        push(b, file.folder, 2);
        push(b, 0x5821, 2);   // 2024-01-01
        push(b, 0x6000, 2);   // 12:00:00
        push(b, file.attributes, 2);
        pushText(b, file.name);
        b.push_back(std::byte{0});
    }
    for (unsigned i = 0; i < o.folders; ++i) {
        put(b, folderAt[i], b.size());
        push(b, 0);
        push(b, 4, 2);
        push(b, 4, 2);
        if (o.flags & 4) b.resize(b.size() + o.dataReserve, std::byte{0xCC});
        b.resize(b.size() + 4, std::byte{0});
    }
    put(b, 8, o.cabinetSize.value_or(static_cast<uint32_t>(b.size())));
    return b;
}

// ---- LZH ------------------------------------------------------------------------------------------------------
struct Lzh {
    std::string name, dir;   // `dir` uses '/' and is converted to the separator of the header level
    std::string method = "-lh5-";
    unsigned level{};
    bool directory{};
    uint32_t packed = 10, original = 20;
    uint32_t dosTime = 0x58216000;
    unsigned mode{};         // Unix mode (level 0: the 'U' extension, level 1 and 2: extended header 0x50); 0 = none
};
struct Extra {
    unsigned type;
    std::string data;
};
// Extended headers: [type][data][size of the next one], each size counting the type byte and the size field.
inline Buffer chain(const std::vector<Extra>& extras) {
    Buffer out;
    for (size_t i = 0; i < extras.size(); ++i) {
        out.push_back(static_cast<std::byte>(extras[i].type));
        pushText(out, extras[i].data);
        push(out, i + 1 < extras.size() ? 3 + extras[i + 1].data.size() : 0, 2);
    }
    return out;
}
inline size_t firstSize(const std::vector<Extra>& extras) { return extras.empty() ? 0 : 3 + extras[0].data.size(); }
// Directory name (0xFF separators) and Unix mode as extended headers.
inline std::vector<Extra> unixExtras(const Lzh& e) {
    std::vector<Extra> extras;
    std::string dir = e.dir;
    std::ranges::replace(dir, '/', '\xff');
    if (!dir.empty()) extras.push_back({0x02, dir + '\xff'});
    if (e.mode) extras.push_back({0x50, std::string{static_cast<char>(e.mode & 255), static_cast<char>(e.mode >> 8)}});
    return extras;
}
inline Buffer lzhEntry(const Lzh& e) {
    const auto method = e.directory ? std::string("-lhd-") : e.method;
    const uint32_t packed = e.directory ? 0 : e.packed, original = e.directory ? 0 : e.original;
    Buffer h;
    const auto common = [&](uint32_t skip) {
        pushText(h, method);
        push(h, skip);
        push(h, original);
        push(h, e.dosTime);
    };
    const auto seal = [&] {   // [size][checksum] in front of the fields
        Buffer header;
        unsigned sum = 0;
        for (auto c : h) sum += std::to_integer<unsigned>(c);
        header.push_back(static_cast<std::byte>(h.size()));
        header.push_back(static_cast<std::byte>(sum & 255));
        pushData(header, h);
        return header;
    };
    Buffer out;
    if (e.level == 0) {
        std::string full = e.dir;
        std::ranges::replace(full, '/', '\\');
        if (!full.empty() && !e.name.empty()) full += '\\';
        full += e.name;
        common(packed);
        h.push_back(std::byte{0x20});
        h.push_back(std::byte{0});
        h.push_back(static_cast<std::byte>(full.size()));
        pushText(h, full);
        push(h, 0, 2);
        if (e.mode) {   // the Unix extension: [OS][minor][time][mode][uid][gid]
            h.push_back(std::byte{'U'});
            h.push_back(std::byte{0});
            push(h, 0x65920000);
            push(h, e.mode, 2);
            push(h, 1000, 2);
            push(h, 1000, 2);
        }
        out = seal();
    } else if (e.level == 1) {
        const auto extras = unixExtras(e);
        const auto tail = chain(extras);
        common(packed + static_cast<uint32_t>(tail.size()));
        h.push_back(std::byte{0x20});
        h.push_back(std::byte{1});
        h.push_back(static_cast<std::byte>(e.name.size()));
        pushText(h, e.name);
        push(h, 0, 2);
        h.push_back(std::byte{'M'});
        push(h, firstSize(extras), 2);
        out = seal();
        pushData(out, tail);
    } else {
        auto extras = unixExtras(e);
        extras.insert(extras.begin(), {{0x00, std::string(2, '\0')}, {0x01, e.name}});   // header CRC, file name
        push(out, 0, 2);   // total size, patched below
        pushText(out, method);
        push(out, packed);
        push(out, original);
        push(out, 0x65920000);   // Unix time
        out.push_back(std::byte{0x20});
        out.push_back(std::byte{2});
        push(out, 0, 2);   // file CRC
        out.push_back(std::byte{'U'});
        push(out, firstSize(extras), 2);
        pushData(out, chain(extras));
        put(out, 0, out.size(), 2);
        // The header CRC covers the whole header with its own field zeroed.
        put(out, 27, arc::lzhCrc16(out), 2);
    }
    if (packed) out.resize(out.size() + packed, std::byte{0x55});
    return out;
}
inline Buffer lzhArchive(const std::vector<Buffer>& entries, bool terminate = true) {
    Buffer out;
    for (const auto& entry : entries) pushData(out, entry);
    if (terminate) out.push_back(std::byte{0});
    return out;
}

// ---- ZIP ------------------------------------------------------------------------------------------------------
// `files` one-byte stored entries named dirNNN/fileNNNNNN.txt, `perFolder` per folder. Written by hand because the
// miniz writer is slow in a Debug build: every entry is a copy of one template with its digits patched. The end of the
// central directory switches to ZIP64 records past 65534 entries, or whenever `zip64` asks for them.
inline Buffer manyZip(size_t files, size_t perFolder = 100, bool zip64 = false) {
    constexpr std::string_view pattern = "dir000/file000000.txt";
    if (files > 1'000'000 || (files + perFolder - 1) / perFolder > 1000) throw std::invalid_argument("manyZip: too many names");
    const auto crc = static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const unsigned char*>("x"), 1));
    constexpr uint64_t stamp = 0x5821;   // 2024-01-01

    Buffer local, listed;   // the two records of one entry
    push(local, 0x04034b50);
    for (const uint64_t field : {20ull, 0ull, 0ull, 0ull, stamp}) push(local, field, 2);   // version, flags, method, time, date
    push(local, crc);
    push(local, 1);
    push(local, 1);
    push(local, pattern.size(), 2);
    push(local, 0, 2);
    const size_t localName = local.size();
    pushText(local, pattern);
    pushText(local, "x");
    push(listed, 0x02014b50);
    for (const uint64_t field : {20ull, 20ull, 0ull, 0ull, 0ull, stamp}) push(listed, field, 2);
    push(listed, crc);
    push(listed, 1);
    push(listed, 1);
    push(listed, pattern.size(), 2);
    for (int zero = 0; zero < 4; ++zero) push(listed, 0, 2);   // extra, comment, disk, internal attributes
    push(listed, 0);
    const size_t offsetField = listed.size(), listedName = offsetField + 4;
    push(listed, 0);
    pushText(listed, pattern);

    const bool big = zip64 || files >= 0xffff;
    Buffer tail;
    const uint64_t directoryAt = files * local.size(), directorySize = files * listed.size();
    if (big) {
        push(tail, 0x06064b50);
        push(tail, 44, 8);
        push(tail, 45, 2);
        push(tail, 45, 2);
        push(tail, 0);
        push(tail, 0);
        push(tail, files, 8);
        push(tail, files, 8);
        push(tail, directorySize, 8);
        push(tail, directoryAt, 8);
        push(tail, 0x07064b50);
        push(tail, 0);
        push(tail, directoryAt + directorySize, 8);
        push(tail, 1);
    }
    push(tail, 0x06054b50);
    push(tail, 0, 2);
    push(tail, 0, 2);
    push(tail, big ? 0xffff : files, 2);
    push(tail, big ? 0xffff : files, 2);
    push(tail, directorySize);
    push(tail, directoryAt);
    push(tail, 0, 2);

    Buffer out(directoryAt + directorySize + tail.size());
    const auto digits = [](std::byte* at, size_t value, size_t count) {
        for (size_t k = count; k-- > 0; value /= 10) at[k] = static_cast<std::byte>('0' + value % 10);
    };
    for (size_t i = 0; i < files; ++i) {
        std::byte* const entry = out.data() + i * local.size();
        std::byte* const record = out.data() + directoryAt + i * listed.size();
        std::memcpy(entry, local.data(), local.size());
        std::memcpy(record, listed.data(), listed.size());
        const auto offset = static_cast<uint32_t>(i * local.size());
        std::memcpy(record + offsetField, &offset, 4);
        for (std::byte* const name : {entry + localName, record + listedName}) {
            digits(name + 3, i / perFolder, 3);
            digits(name + 11, i, 6);
        }
    }
    std::memcpy(out.data() + directoryAt + directorySize, tail.data(), tail.size());
    return out;
}

// ---- Streams that produce their content on demand -------------------------------------------------------------
struct GeneratedStream final : IByteStream {
    using Fill = std::function<void(uint64_t offset, std::span<std::byte> out)>;   // `out` arrives zeroed
    uint64_t total;
    Fill fill;
    std::chrono::milliseconds delay;   // simulated latency of every read
    mutable uint64_t requested{}, calls{};
    GeneratedStream(uint64_t size, Fill generator, std::chrono::milliseconds pause = {})
        : total(size), fill(std::move(generator)), delay(pause) {}
    uint64_t size() const override { return total; }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (offset > total || length > total - offset) return fail("Read outside the stream");
        if (delay.count()) std::this_thread::sleep_for(delay);
        Buffer out(length);
        fill(offset, out);
        requested += length;
        ++calls;
        return out;
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};
// A stream that serves `image` followed by zeros up to `claimed` bytes: what a multi-gigabyte file looks like to a
// reader that trusts the sizes declared in the headers. `image` may change between reads but must outlive the stream.
inline std::shared_ptr<GeneratedStream> claiming(const Buffer& image, uint64_t claimed) {
    return std::make_shared<GeneratedStream>(claimed, [&image](uint64_t offset, std::span<std::byte> out) {
        if (offset < image.size())
            std::memcpy(out.data(), image.data() + offset, static_cast<size_t>(std::min<uint64_t>(out.size(), image.size() - offset)));
    });
}
// A tar of `count` empty files spread over 100 folders, plus the end-of-archive marker.
inline std::shared_ptr<GeneratedStream> manyTar(size_t count, std::chrono::milliseconds delay = {}) {
    // The header of the first file: only its name and the checksum change from one entry to the next.
    static const Buffer first = tarBlock("d00/file000000.txt", 0, '0');
    static const auto firstSum = [] {
        unsigned sum = 0;
        for (size_t i = 148; i < 154; ++i) sum = sum * 8 + (std::to_integer<unsigned>(first[i]) - '0');
        return sum;
    }();
    return std::make_shared<GeneratedStream>(
        (count + 2) * 512,
        [count](uint64_t offset, std::span<std::byte> out) {
            std::array<std::byte, 512> block;
            for (uint64_t at = offset / 512 * 512; at < offset + out.size(); at += 512) {
                const uint64_t index = at / 512;
                if (index >= count) break;
                std::memcpy(block.data(), first.data(), 512);
                unsigned sum = firstSum;
                const auto digit = [&](size_t position, uint64_t value) {
                    block[position] = static_cast<std::byte>('0' + value);
                    sum += static_cast<unsigned>(value);
                };
                digit(1, index % 100 / 10);
                digit(2, index % 10);
                for (size_t k = 0, rest = index; k < 6; ++k, rest /= 10) digit(13 - k, rest % 10);
                for (size_t k = 0; k < 6; ++k) block[153 - k] = static_cast<std::byte>('0' + ((sum >> (3 * k)) & 7));
                const auto from = std::max(at, offset), to = std::min(at + 512, offset + out.size());
                std::memcpy(out.data() + (from - offset), block.data() + (from - at), static_cast<size_t>(to - from));
            }
        },
        delay);
}

// ---- Robustness -----------------------------------------------------------------------------------------------
struct Region {
    size_t begin, end;
};
// Opens `data` as `ext` and renders it the way the Shell does; failing is fine, crashing or hanging is not.
inline void exercise(std::string_view ext, const Buffer& data, std::chrono::seconds limit = 8s) {
    const auto start = std::chrono::steady_clock::now();
    try {
        if (auto stream = IByteStream::fromMemory(data)) {
            auto doc = HandlerRegistry{}.open(std::string(ext), *stream);
            if (doc) {
                (void)doc->handler->read_properties(*doc);
                (void)doc->handler->render_thumbnail(*doc, 64);
                (void)doc->handler->render_preview(*doc, 128);
            }
        }
    } catch (const std::exception&) {
        // Handlers may surface wil::ResultException; the Shell server converts it into an HRESULT.
    }
    CHECK(std::chrono::steady_clock::now() - start < limit);
}
// Damages `sample` inside the given regions (random bytes, 0x00/0xFF runs, truncation) and exercises every result.
inline void fuzzRegions(std::string_view ext, const Buffer& sample, std::vector<Region> regions, int rounds = 40,
                        uint32_t seed = 11) {
    std::mt19937 rng(seed);
    for (int i = 0; i < rounds; ++i) {
        Buffer mutated = sample;
        const auto region = regions[rng() % regions.size()];
        const auto width = std::max<size_t>(1, std::min(region.end, mutated.size()) - std::min(region.begin, mutated.size()));
        const auto anywhere = [&] { return std::min(region.begin + rng() % width, mutated.size() - 1); };
        switch (i % 3) {
        case 0:
            for (auto k = 1 + rng() % 6; k--;) mutated[anywhere()] = static_cast<std::byte>(rng());
            break;
        case 1:
            for (auto k = 1 + rng() % 3; k--;) {
                const auto at = anywhere();
                for (size_t j = 0; j < 4 && at + j < mutated.size(); ++j) mutated[at + j] = (rng() & 1) ? std::byte{0xff} : std::byte{0};
            }
            break;
        default: mutated.resize(anywhere() + 1);
        }
        exercise(ext, mutated);
    }
}
}
