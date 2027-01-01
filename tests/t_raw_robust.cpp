#include "t_raw_fixtures.h"

// RAW handler against hostile input: the signature check of every extension, directory structures that loop, nest or lie,
// JPEG streams that are cut or claim absurd sizes, the last-resort scanner with its windows and budgets, and truncated or
// mutated camera files. Everything is built in memory; nothing here reads the disk.
namespace {
using namespace rawfx;
using namespace std::chrono_literals;

constexpr BYTE bigGray = 200, smallGray = 60;

// Hostile files must never make the Shell wait: the work has to finish within `limit`.
template<class Work> void timed(std::chrono::milliseconds limit, Work&& work) {
    const auto start = std::chrono::steady_clock::now();
    work();
    CHECK(std::chrono::steady_clock::now() - start < limit);
}

// A TIFF with a single directory.
Buffer block(bool little, std::vector<Tag> tags) {
    TiffWriter w(little);
    return w.finish(w.ifd(std::move(tags)));
}

// What the whole pipeline (containers, validation, scanner) makes of a file, without the handler in between.
struct Scanned {
    raw::Layout layout;
    [[nodiscard]] bool has(uint64_t offset) const {
        return std::ranges::any_of(layout.candidates, [&](const raw::Candidate& c) { return c.offset == offset; });
    }
};
Scanned scanned(const Buffer& file) {
    raw::Source src{Bytes(file)};
    return {raw::analyze(src, Bytes(file).first(std::min<size_t>(file.size(), 64 * 1024)))};
}

// A file of `size` bytes: a TIFF header with an empty directory (no structure), filler without any JPEG start, and the
// given JPEGs copied in. Larger than 32 MiB it can only go through `raw::Source`, not through a document.
Buffer bigFile(size_t size, std::initializer_list<std::pair<size_t, const Buffer*>> parts = {}) {
    TiffWriter w;
    const auto header = w.finish(w.ifd({}));
    Buffer file(size, std::byte{0x55});
    std::ranges::copy(header, file.begin());
    for (const auto& [at, jpeg] : parts) {
        CHECK(at + jpeg->size() <= size);
        std::ranges::copy(*jpeg, file.begin() + static_cast<ptrdiff_t>(at));
    }
    return file;
}
void plant(Buffer& file, size_t at, std::string_view text) {
    CHECK(at + text.size() <= file.size());
    std::memcpy(file.data() + at, text.data(), text.size());
}

// The walker finishes quickly, reports the JPEG at `offset`, and the handler still shows it.
void expectPreview(const Buffer& file, uint64_t offset, const char* ext = ".nef") {
    timed(3000ms, [&] {
        CHECK(walk(file).has(offset));
        auto doc = openEnglish(ext, file);
        CHECK(shows(doc, 256, 256, bigGray));
    });
}

// ---- Signatures ------------------------------------------------------------------------------------------------------
using Named = std::pair<std::string, Buffer>;

std::vector<Named> notCameraFiles() {
    std::vector<Named> all;
    const auto add = [&](const char* name, Buffer data) { all.emplace_back(name, std::move(data)); };
    add("text", buffer("Dear reader, this is only a long line of plain text; it is no camera file at all.\r\n"sv));
    add("cut RAF signature", padded(buffer("FUJIFILMCCD-RA"sv), 256));
    add("directory inside the header", padded(buffer("II*\0\x04\0\0\0"sv), 256));
    add("no directory", padded(buffer("MM\0*\0\0\0\0"sv), 256));
    add("TIFF header alone", buffer("II*\0\x08\0\0\0"sv));
    add("BigTIFF with 4-byte offsets", padded(buffer("II+\0\x04\0\0\0"sv), 256));
    add("unknown TIFF magic", padded(buffer("IIRX\x08\0\0\0"sv), 256));
    add("zero magic", padded(buffer("MM\0\0\0\0\0\x08"sv), 256));
    add("PNG", solidPng(16, 16, 0x336699));
    add("JPEG", gray(64, 48));
    add("ZIP", packZip({{"a.txt", "hello"}}));
    add("gzip", gzip("hello world"));
    add("zeros", Buffer(4096));
    add("ones", Buffer(4096, std::byte{0xFF}));
    add("PDF", buffer("%PDF-1.7\n1 0 obj\n<< /Type /Catalog >>\nendobj\n"sv));
    add("BMP", padded(buffer("BM"sv), 64));
    add("GIF", padded(buffer("GIF89a"sv), 64));
    add("HEIC", buffer("\0\0\0\x18" "ftypheic" "\0\0\0\0" "mif1heic"sv));
    return all;
}

std::vector<Named> cameraSignatures() {
    std::vector<Named> all;
    const auto tiff = [&](const char* name, bool little, std::string_view magic = {}) {
        TiffWriter w(little, magic);
        all.emplace_back(name, padded(w.finish(w.ifd({})), 64));
    };
    tiff("TIFF little endian", true);
    tiff("TIFF big endian", false);
    tiff("Olympus IIRO", true, "IIRO"sv);
    tiff("Olympus IIRS", true, "IIRS"sv);
    tiff("Olympus MMOR", false, "MMOR"sv);
    tiff("Panasonic IIU", true, "IIU\0"sv);
    Buffer bigTiff = buffer("II+\0\x08\0\0\0"sv);
    pushNumber(bigTiff, 16, 8, true);
    all.emplace_back("BigTIFF", padded(std::move(bigTiff), 64));
    all.emplace_back("Fujifilm RAF", rafFile(gray(64, 48)));
    all.emplace_back("Canon CR3", cr3File({.thumbnail = gray(64, 48)}));
    all.emplace_back("Canon CRW", crwFile({{0x2008, gray(64, 48)}}));
    all.emplace_back("Minolta MRW", mrwFile(100, 100, {}));
    all.emplace_back("Sigma X3F", x3fFile(100, 100, 0, {}));
    return all;
}

EVE_TEST(raw_probe_rejects_non_camera_content_for_every_extension) {
    const auto junk = notCameraFiles();
    const HandlerRegistry registry;
    const auto extensions = rawExtensions();
    CHECK(extensions.size() >= 10);
    for (const auto& ext : extensions) {
        const auto* handler = registry.lookup(ext);
        CHECK(handler && handler->name() == "RawExifHandler");
        CHECK(!handler->probe(ext, {}));
        for (const auto& [name, data] : junk) {
            if (handler->probe(ext, data)) throw std::runtime_error(ext + " accepts " + name);
            if (registry.open(ext, take(IByteStream::fromMemory(data)))) throw std::runtime_error(ext + " opens " + name);
        }
    }
}

EVE_TEST(raw_probe_accepts_every_container_signature_for_every_extension) {
    // The extension is only a hint: a camera file renamed by its owner is still a camera file.
    const auto signatures = cameraSignatures();
    const HandlerRegistry registry;
    for (const auto& ext : rawExtensions()) {
        const auto* handler = registry.lookup(ext);
        CHECK(handler);
        for (const auto& [name, data] : signatures)
            if (!handler->probe(ext, data)) throw std::runtime_error(ext + " refuses " + name);
    }
}

// ---- Directory structures that loop, nest or lie ------------------------------------------------------------------------
EVE_TEST(raw_cyclic_directory_chains_terminate) {
    NoWic noWic;
    const auto& jpeg = gray(800, 600, bigGray);
    {   // the chain points back at its own directory
        TiffWriter w;
        const auto at = w.blob(jpeg);
        const uint32_t self = (w.here() + 1) & ~1u;
        const auto ifd0 = w.ifd({longs(0x201, {at}), longs(0x202, {jpeg.size()})}, self);
        CHECK(ifd0 == self);
        expectPreview(w.finish(ifd0), at);
    }
    {   // two directories that follow each other for ever
        const auto& thumbnail = gray(200, 150, smallGray);
        TiffWriter w;
        const auto thumbnailAt = w.blob(thumbnail), previewAt = w.blob(jpeg);
        const auto ifd1 = w.ifd({longs(0x201, {thumbnailAt}), longs(0x202, {thumbnail.size()})});
        const auto ifd0 = w.ifd({longs(0x201, {previewAt}), longs(0x202, {jpeg.size()})}, ifd1);
        auto file = w.finish(ifd0);
        put(file, ifd1 + 2 + 12 * 2, ifd0);
        expectPreview(file, previewAt);
        CHECK(walk(file).has(thumbnailAt) && walk(file).found.size() == 2);
    }
    {   // SubIFD and EXIF pointers that lead back to the directory they are in
        TiffWriter w;
        const auto at = w.blob(jpeg);
        const uint32_t self = (w.here() + 1) & ~1u;
        const auto ifd0 = w.ifd({longs(0x201, {at}), longs(0x202, {jpeg.size()}), longs(0x14A, {self, self}), longs(0x8769, {self})});
        CHECK(ifd0 == self);
        expectPreview(w.finish(ifd0), at);
    }
}

EVE_TEST(raw_directory_nesting_chains_and_fan_out_are_capped) {
    NoWic noWic;
    const auto& jpeg = gray(320, 240, bigGray);
    {   // 200 SubIFD levels, each carrying a copy of the JPEG: the first six are read
        constexpr size_t levels = 200;
        TiffWriter w;
        std::vector<uint32_t> copies;
        for (size_t k = 0; k < levels; ++k) copies.push_back(w.blob(jpeg));
        uint32_t child = 0;
        for (size_t k = levels; k-- > 0;) {
            std::vector<Tag> tags{longs(0x201, {copies[k]}), longs(0x202, {jpeg.size()})};
            if (child) tags.push_back(longs(0x14A, {child}));
            child = w.ifd(std::move(tags));
        }
        const auto file = w.finish(child);
        const auto walked = walk(file);
        for (const size_t k : {size_t{0}, size_t{1}, size_t{5}}) CHECK(walked.has(copies[k]));
        for (const size_t k : {size_t{6}, size_t{7}, size_t{50}, size_t{199}}) CHECK(!walked.has(copies[k]));
        timed(3000ms, [&] { CHECK(shows(openEnglish(".nef", file), 200, 200, bigGray)); });
    }
    {   // a chain of 100 directories: the first 64 are read
        TiffWriter w;
        std::map<size_t, uint32_t> at;
        for (const size_t k : {size_t{10}, size_t{63}, size_t{64}, size_t{99}}) at[k] = w.blob(jpeg);
        uint32_t next = 0;
        for (size_t k = 100; k-- > 0;) {
            std::vector<Tag> tags{shorts(0x100, {k + 1})};
            if (at.contains(k)) {
                tags.push_back(longs(0x201, {at[k]}));
                tags.push_back(longs(0x202, {jpeg.size()}));
            }
            next = w.ifd(std::move(tags), next);
        }
        const auto walked = walk(w.finish(next));
        CHECK(walked.has(at[10]) && walked.has(at[63]));
        CHECK(!walked.has(at[64]) && !walked.has(at[99]));
    }
    {   // every directory lists 16 SubIFDs, two levels deep (273 directories): the walk stops at 64
        TiffWriter w;
        const auto first = w.blob(jpeg), last = w.blob(jpeg);
        std::vector<uint64_t> mids;
        for (size_t m = 0; m < 16; ++m) {
            std::vector<uint64_t> leaves;
            for (size_t l = 0; l < 16; ++l) {
                std::vector<Tag> tags{shorts(0x100, {1})};
                const bool firstLeaf = m == 0 && l == 0, lastLeaf = m == 15 && l == 15;
                if (firstLeaf || lastLeaf) {
                    tags.push_back(longs(0x201, {firstLeaf ? first : last}));
                    tags.push_back(longs(0x202, {jpeg.size()}));
                }
                leaves.push_back(w.ifd(std::move(tags)));
            }
            mids.push_back(w.ifd({shorts(0x100, {2}), longs(0x14A, leaves)}));
        }
        timed(2000ms, [&] {
            const auto walked = walk(w.finish(w.ifd({shorts(0x100, {3}), longs(0x14A, mids)})));
            CHECK(walked.has(first) && !walked.has(last));
        });
    }
}

EVE_TEST(raw_huge_counts_and_garbage_entries_are_bounded) {
    NoWic noWic;
    const auto& jpeg = gray(800, 600, bigGray);
    TiffWriter w;
    const auto at = w.blob(jpeg);
    // Every entry claims four billion values, stored in the file header or inside the JPEG.
    const auto exif = w.ifd({remote(0x829A, 5, 0xFFFFFFFF, 8), remote(0x829D, 5, 0xFFFFFFFF, 8), remote(0x920A, 5, 0xFFFFFFFF, 8),
                             remote(0xA432, 5, 0xFFFFFFFF, 8), remote(0xA434, 2, 0xFFFFFFFF, 8), remote(0x927C, 7, 0xFFFFFFFF, 8),
                             remote(0x9003, 2, 0xFFFFFFFF, 0), remote(0x8827, 3, 0xFFFFFFFF, 8), remote(0xA002, 4, 0xFFFFFFFF, 8)});
    const auto ifd0 = w.ifd({ascii(0x10F, "Sony"), longs(0x201, {at}), longs(0x202, {jpeg.size()}), shorts(0x103, {6}),
                             remote(0x110, 2, 0xFFFFFFFF, 8), remote(0x111, 4, 0xFFFFFFFF, 0), remote(0x117, 4, 0xFFFFFFFF, 0),
                             remote(0x131, 2, 0xFFFFFFFF, 0), remote(0x132, 2, 0xFFFFFFFF, 8), remote(0x14A, 4, 0xFFFFFFFF, 8),
                             remote(0xC630, 5, 0xFFFFFFFF, 8), longs(0x8769, {exif})});
    const auto file = w.finish(ifd0);
    timed(3000ms, [&] {
        CHECK(walk(file).has(at));
        auto doc = openEnglish(".arw", file);
        CHECK(shows(doc, 256, 256, bigGray));
        CHECK(props(doc).comment.starts_with(L"RAW preview | 800 x 600"));
    });
}

EVE_TEST(raw_directory_entry_counts_are_limited) {
    NoWic noWic;
    const auto& jpeg = gray(800, 600, bigGray);
    const auto file = tiffWithPreview(jpeg);
    const uint32_t ifd0 = raw::rd32(file, 4, true);
    const auto withCount = [&](uint64_t count) {
        auto patched = file;
        put(patched, ifd0, count, 2);
        return patched;
    };
    // More than 2048 entries is no directory; up to that, the entries that really are in the file are read.
    CHECK(walk(withCount(2)).found.size() == 1);
    CHECK(walk(withCount(2048)).found.size() == 1);
    for (const uint64_t count : {uint64_t{2049}, uint64_t{4000}, uint64_t{0xFFFF}}) {
        const auto damaged = withCount(count);
        CHECK(walk(damaged).found.empty());
        // nothing structural is left, the scanner still finds the JPEG
        timed(2000ms, [&] { CHECK(shows(openEnglish(".nef", damaged), 256, 256, bigGray)); });
    }
    CHECK(walk(withCount(0)).found.empty());
}

// A directory at offset 8 with two inline entries, and the JPEG right behind it (offset 38).
struct Fixed {
    Buffer file;
    size_t offsetField = 18, lengthField = 30;   // where the values of 0x201 and 0x202 are stored
};
Fixed fixed(const Buffer& jpeg, bool little = true) {
    TiffWriter w(little);
    const auto ifd = w.ifd({longs(0x201, {38}), longs(0x202, {jpeg.size()})});
    CHECK(ifd == 8 && w.here() == 38);
    CHECK(w.blob(jpeg) == 38);
    return {w.finish(ifd)};
}

EVE_TEST(raw_bogus_jpeg_offsets_and_lengths_fall_back_to_the_scanner) {
    NoWic noWic;
    const auto& jpeg = gray(800, 600, bigGray);
    for (const bool little : {true, false}) {
        const auto base = fixed(jpeg, little);
        const uint64_t size = jpeg.size(), total = base.file.size();
        const auto store = little ? &put : &putBE;
        const std::pair<uint64_t, uint64_t> values[]{
            {38, size},        {38, 0},           {38, 1},          {38, 2},           {38, size + 5000}, {38, size - 20},
            {38, 0xFFFFFFF0}, {38, 0xFFFFFFFF}, {total, size},    {total - 1, size}, {total + 1000, size}, {0, size},
            {1, size},         {10, size},        {37, size},       {39, size},        {0xFFFFFFFF, 1},   {0xFFFFFFF0, 0xFFFFFFF0}};
        for (const auto& [offset, length] : values) {
            auto file = base.file;
            store(file, base.offsetField, offset, 4);
            store(file, base.lengthField, length, 4);
            const auto where = std::format("{} endian, offset {} length {}", little ? "little" : "big", offset, length);
            timed(2000ms, [&] {
                auto doc = openEnglish(".cr2", file);
                if (!shows(doc, 256, 256, bigGray)) throw std::runtime_error(where);
                if (props(doc).comment != L"RAW preview | 800 x 600") throw std::runtime_error(where);
            });
        }
    }
}

EVE_TEST(raw_duplicate_and_overlapping_previews_count_once) {
    NoWic noWic;
    const auto& jpeg = gray(800, 600, bigGray);
    {   // the same JPEG through JPEGInterchangeFormat, strips, a SubIFD listed twice and a chained directory
        TiffWriter w;
        const auto at = w.blob(jpeg);
        const auto sub = w.ifd({longs(0x201, {at}), longs(0x202, {jpeg.size()})});
        const auto ifd1 = w.ifd({longs(0x111, {at}), longs(0x117, {jpeg.size()}), shorts(0x103, {7})});
        const auto ifd0 = w.ifd({longs(0x201, {at}), longs(0x202, {jpeg.size()}), shorts(0x103, {6}), longs(0x111, {at}),
                                 longs(0x117, {jpeg.size()}), longs(0x14A, {sub, sub, ifd1})}, ifd1);
        const auto file = w.finish(ifd0);
        CHECK(walk(file).found.size() == 1);
        const auto result = scanned(file);
        CHECK(result.layout.candidates.size() == 1 && result.has(at));
        CHECK(shows(openEnglish(".dng", file), 256, 256, bigGray));
    }
    {   // a JPEG that carries a thumbnail JPEG in its own EXIF: both are usable, the right one for each size
        const auto& thumbnail = gray(160, 120, smallGray);
        const auto inner = withExif(jpeg, tiffWithPreview(thumbnail));
        auto file = bigFile(2048);
        file.resize(1000);
        pushBytes(file, inner);
        file.resize(file.size() + 1000, std::byte{0x55});
        const auto result = scanned(file);
        CHECK(result.layout.candidates.size() == 2 && result.layout.candidates[0].longest() == 800);
        auto doc = openEnglish(".nef", file);
        CHECK(shows(doc, 100, 100, smallGray));
        CHECK(shows(doc, 500, 500, bigGray));
    }
}

// ---- JPEG streams ------------------------------------------------------------------------------------------------------
// Index of the 0xFF of the first segment with this marker (before the scan data).
size_t segment(const Buffer& jpeg, unsigned marker) {
    for (size_t i = 2; i + 3 < jpeg.size();) {
        CHECK(jpeg[i] == std::byte{0xFF});
        const auto found = std::to_integer<unsigned>(jpeg[i + 1]);
        if (found == marker) return i;
        if (found == 0xDA) break;
        i += 2 + ((std::to_integer<size_t>(jpeg[i + 2]) << 8) | std::to_integer<size_t>(jpeg[i + 3]));
    }
    throw std::runtime_error("marker not found");
}
raw::JpegInfo inspect(const Buffer& b, bool more = false, bool headerOnly = false) { return raw::inspectJpeg(b, more, headerOnly); }

EVE_TEST(raw_jpeg_inspection_handles_cut_and_damaged_streams) {
    using State = raw::JpegInfo::State;
    const auto& jpeg = quadrants(128, 64);
    const size_t sof = segment(jpeg, 0xC0), sos = segment(jpeg, 0xDA);
    CHECK(jpeg.size() - sos > 40);
    const auto cut = [&](size_t n) { return Buffer(jpeg.begin(), jpeg.begin() + static_cast<ptrdiff_t>(n)); };

    const auto whole = inspect(jpeg);
    CHECK(whole.state == State::ok && whole.terminated && whole.length == jpeg.size());
    CHECK(whole.width == 128 && whole.height == 64);
    // whatever follows the EOI is not part of the stream
    for (const auto tail : {std::byte{0}, std::byte{0xFF}, std::byte{0x55}}) {
        auto extended = jpeg;
        extended.resize(jpeg.size() + 100, tail);
        const auto info = inspect(extended);
        CHECK(info.state == State::ok && info.terminated && info.length == jpeg.size());
    }
    // cut before the frame header: more data may follow, or the stream is unusable
    CHECK(inspect(cut(sof), true).state == State::needMore);
    CHECK(inspect(cut(sof), false).state == State::invalid);
    CHECK(inspect(cut(sof + 6), true).state == State::needMore);
    CHECK(inspect(cut(sof + 6), false).state == State::invalid);
    CHECK(inspect(cut(0), true).state == State::needMore && inspect(cut(2), false).state == State::invalid);
    // cut inside the scan: usable when nothing more is expected, though not terminated
    const auto halfScan = cut(sos + (jpeg.size() - sos) / 2);
    const auto partial = inspect(halfScan);
    CHECK(partial.state == State::ok && !partial.terminated && partial.length == halfScan.size());
    CHECK(inspect(halfScan, true).state == State::needMore);
    const auto withoutEoi = cut(jpeg.size() - 2);
    CHECK(inspect(withoutEoi).state == State::ok && !inspect(withoutEoi).terminated);
    // the header is enough for the dimensions
    const auto header = inspect(cut(sof + 10), false, true);
    CHECK(header.state == State::ok && header.width == 128 && header.height == 64 && !header.terminated);
    CHECK(inspect(cut(sof + 9), false, true).state == State::invalid);

    const auto sized = [&](UINT w, UINT h) { return inspect(withSize(jpeg, w, h)).state; };
    CHECK(sized(128, 64) == State::ok);
    CHECK(sized(4096, 4096) == State::ok && sized(32768, 512) == State::ok);
    for (const auto [w, h] : {std::pair{65535u, 65535u}, {0u, 64u}, {128u, 0u}, {0u, 0u}, {4097u, 4096u}, {5000u, 5000u}, {32769u, 1u}})
        if (sized(w, h) != State::invalid) throw std::runtime_error(std::format("{} x {} is accepted", w, h));

    const auto patched = [&](size_t at, unsigned value) {
        auto b = jpeg;
        b[at] = static_cast<std::byte>(value);
        return inspect(b).state;
    };
    CHECK(patched(sof + 4, 12) == State::invalid);    // 12-bit samples
    CHECK(patched(sof + 9, 4) == State::invalid);     // four components
    CHECK(patched(sof + 9, 2) == State::invalid);
    CHECK(patched(sof + 9, 1) == State::ok);
    CHECK(patched(sof + 1, 0xC3) == State::invalid);  // lossless
    CHECK(patched(sof + 1, 0xC7) == State::invalid);  // differential
    CHECK(patched(sof + 1, 0xC9) == State::invalid);  // arithmetic coding
    CHECK(patched(sof + 1, 0xC1) == State::ok && patched(sof + 1, 0xC2) == State::ok);
    {
        auto tiny = jpeg;   // a segment shorter than its own length field
        putBE(tiny, 4, 1, 2);
        CHECK(inspect(tiny).state == State::invalid);
    }
    const auto crowded = [&](size_t count) {
        Buffer b(jpeg.begin(), jpeg.begin() + 2);
        for (size_t k = 0; k < count; ++k) pushBytes(b, bytes("\xFF\xE2\x00\x02"sv));
        b.insert(b.end(), jpeg.begin() + 2, jpeg.end());
        return inspect(b).state;
    };
    CHECK(crowded(4000) == State::ok && crowded(5000) == State::invalid);
    // structure errors: EOI before the scan, a second frame header, a scan without a frame header
    CHECK(inspect(buffer("\xFF\xD8\xFF\xD9"sv)).state == State::invalid);
    CHECK(inspect(buffer("\xFF\xD8\xFF\xE0\x00\x02\xFF\xD9"sv)).state == State::invalid);
    const size_t frameLength = (std::to_integer<size_t>(jpeg[sof + 2]) << 8) | std::to_integer<size_t>(jpeg[sof + 3]);
    {
        Buffer twice(jpeg.begin(), jpeg.begin() + static_cast<ptrdiff_t>(sof + 2 + frameLength));
        twice.insert(twice.end(), jpeg.begin() + static_cast<ptrdiff_t>(sof), jpeg.end());
        CHECK(inspect(twice).state == State::invalid);
        Buffer noFrame(jpeg.begin(), jpeg.begin() + static_cast<ptrdiff_t>(sof));
        noFrame.insert(noFrame.end(), jpeg.begin() + static_cast<ptrdiff_t>(sof + 2 + frameLength), jpeg.end());
        CHECK(inspect(noFrame).state == State::invalid);
    }
    // not a JPEG at all
    CHECK(inspect(buffer("\xFF\xD8\x00\x00"sv)).state == State::invalid);
    CHECK(inspect(buffer("\x89PNG\r\n\x1a\n"sv)).state == State::invalid);
}

EVE_TEST(raw_absurd_jpeg_dimensions_are_refused_or_cheap) {
    NoWic noWic;
    const auto& base = gray(800, 600, bigGray);
    // Sizes that no decoder should be asked for: the preview is refused and there is nothing else to show.
    for (const auto [w, h] : {std::pair{65535u, 65535u}, {0u, 0u}, {32769u, 1u}, {5000u, 5000u}, {4097u, 4096u}}) {
        auto doc = openEnglish(".cr2", tiffWithPreview(withSize(base, w, h)));
        const auto image = doc.handler->render_thumbnail(doc, 128);
        if (image) throw std::runtime_error(std::format("{} x {} is decoded", w, h));
        CHECK(image.error().message == "No embedded EXIF JPEG");
        CHECK(!doc.handler->read_properties(doc));
    }
    // Accepted sizes whose data is far smaller than the header says: whatever the decoder makes of it, it stays bounded.
    for (const auto [w, h] : {std::pair{4096u, 4096u}, {32768u, 512u}, {4000u, 3000u}}) {
        const auto file = tiffWithPreview(withSize(base, w, h));
        timed(6000ms, [&] {
            auto doc = openEnglish(".cr2", file);
            if (auto image = doc.handler->render_thumbnail(doc, 128)) validate(*image, 128);
            CHECK(props(doc).comment.starts_with(L"RAW preview | "));
        });
    }
}

EVE_TEST(raw_jpeg_without_end_marker_or_cut_in_the_scan) {
    NoWic noWic;
    const auto& jpeg = gray(800, 600, bigGray);
    {   // all the image data, but no EOI: the decoder is not bothered by it
        const auto file = tiffWithPreview(withoutEnd(jpeg));
        auto doc = openEnglish(".nef", file);
        CHECK(shows(doc, 256, 256, bigGray));
    }
    // A cut anywhere in the stream (and in the file) gives a picture or a clean failure, never more than a moment.
    const auto whole = fixed(jpeg).file;
    const size_t sos = 38 + segment(jpeg, 0xDA);
    for (const size_t keep : {whole.size() - 1, whole.size() - 2, whole.size() - 3, whole.size() - 50, (sos + whole.size()) / 2,
                              sos + 30, sos + 3, sos, size_t{38} + 100, size_t{38} + 3, size_t{38}}) {
        auto file = whole;
        file.resize(keep);
        timed(3000ms, [&] {
            auto doc = openEnglish(".nef", file);
            if (auto image = doc.handler->render_thumbnail(doc, 200)) validate(*image, 200);
            (void)doc.handler->read_properties(doc);
            (void)doc.handler->render_preview(doc, 400);
        });
    }
}

// ---- The last-resort scanner -------------------------------------------------------------------------------------------
EVE_TEST(raw_scanner_finds_jpegs_in_files_without_structure) {
    NoWic noWic;
    const auto& thumbnail = gray(160, 120, smallGray);
    const auto& preview = gray(800, 600, bigGray);
    Buffer file = bigFile(1000);
    pushBytes(file, bytes("\xFF\xD8\xFF\x00"sv));   // a false start
    file.resize(3000, std::byte{0x55});
    pushBytes(file, thumbnail);
    file.resize(file.size() + 5000, std::byte{0x55});
    pushBytes(file, bytes("\xFF\xD8\xFF\xE0\x00\x01"sv));   // another one, with an impossible segment length
    pushBytes(file, preview);
    file.resize(file.size() + 20000, std::byte{0x55});
    auto doc = openEnglish(".nef", file);
    CHECK(shows(doc, 100, 100, smallGray));   // the smallest preview that is large enough
    CHECK(shows(doc, 500, 500, bigGray));
    CHECK(shows(doc, 2000, 800, bigGray));    // nothing larger exists: the biggest one, never enlarged
    const auto p = props(doc);
    CHECK(p.comment == L"RAW preview | 800 x 600" && p.width == 800 && p.height == 600);
}

EVE_TEST(raw_scanner_windows_cover_the_head_and_tail_of_large_files) {
    const auto& jpeg = gray(800, 600, bigGray);
    const auto found = [&](size_t size, size_t at) {
        const auto file = bigFile(size, {{at, &jpeg}});
        return scanned(file).has(at);
    };
    // Nothing is known about the file: the first and last 16 MiB are scanned, the middle of a huge file is not.
    CHECK(found(20 * MiB, 5 * MiB));
    CHECK(found(20 * MiB, 19 * MiB));
    CHECK(found(40 * MiB, 16 * MiB - 100));
    CHECK(found(40 * MiB, 35 * MiB));
    CHECK(found(40 * MiB, 24 * MiB + 100));
    CHECK(!found(40 * MiB, 16 * MiB + 100));
    CHECK(!found(40 * MiB, 20 * MiB));
    CHECK(!found(40 * MiB, 24 * MiB - 100));
    // Files up to 32 MiB have no gap, and go through the handler like any other (streams are limited to 32 MiB).
    NoWic noWic;
    for (const size_t at : {size_t{5} * MiB, size_t{25} * MiB}) {
        const auto file = bigFile(30 * MiB, {{at, &jpeg}});
        timed(8000ms, [&] {
            auto doc = openEnglish(".arw", file);
            CHECK(shows(doc, 256, 256, bigGray));
            CHECK(props(doc).comment == L"RAW preview | 800 x 600");
        });
    }
}

EVE_TEST(raw_scanner_looks_only_near_the_start_when_a_small_preview_is_known) {
    const auto& thumbnail = gray(160, 120, smallGray);
    const auto& strong = gray(800, 600, bigGray);
    const auto& other = gray(1000, 750, 120);
    const auto place = [&](const Buffer& structure, size_t at) {
        auto file = structure;
        file.resize(16 * MiB, std::byte{0x55});
        std::ranges::copy(other, file.begin() + static_cast<ptrdiff_t>(at));
        return scanned(file);
    };
    const auto weak = tiffWithPreview(thumbnail);   // all the structure knows is a 160 px thumbnail
    const auto nearby = place(weak, MiB);
    CHECK(nearby.layout.candidates.size() == 2 && nearby.layout.candidates[0].longest() == 1000);
    CHECK(place(weak, 12 * MiB).layout.candidates.size() == 1);
    // a preview of 640 px or more ends the search
    CHECK(place(tiffWithPreview(strong), MiB).layout.candidates.size() == 1);
}

EVE_TEST(raw_scanner_examines_a_bounded_number_of_starts) {
    const auto& jpeg = gray(800, 600, bigGray);
    const size_t at = 8192;
    const auto withFakes = [&](size_t count) {
        auto file = bigFile(at + jpeg.size() + 1024, {{at, &jpeg}});
        for (size_t k = 0; k < count; ++k) plant(file, 64 + 16 * k, "\xFF\xD8\xFF\x00"sv);
        return scanned(file);
    };
    CHECK(withFakes(30).has(at));
    CHECK(!withFakes(100).has(at));   // the budget of 64 starts is spent on the false ones
    const auto& tiny = gray(64, 48, smallGray);
    CHECK(tiny.size() < 2048);
    auto many = bigFile(128 * 1024);
    for (size_t k = 0; k < 40; ++k) std::ranges::copy(tiny, many.begin() + static_cast<ptrdiff_t>(4096 + 2048 * k));
    const auto result = scanned(many);
    CHECK(result.layout.candidates.size() == 32);
}

EVE_TEST(raw_find_jpeg_starts_reports_each_start_once_across_chunk_borders) {
    for (const size_t at : {MiB - 4, MiB - 3, MiB - 2, MiB - 1, MiB, MiB + 1, 2 * MiB - 1, 2 * MiB, 3 * MiB - 3}) {
        Buffer file(3 * MiB, std::byte{0x55});
        plant(file, at, "\xFF\xD8\xFF"sv);
        raw::Source src{Bytes(file)};
        const auto hits = raw::findJpegStarts(src, 0, file.size(), 10);
        if (hits != std::vector<uint64_t>{at}) throw std::runtime_error(std::format("start at {}: {} hits", at, hits.size()));
    }
    Buffer file(4096, std::byte{0x55});
    for (const size_t at : {100, 200, 300, 400, 500}) plant(file, at, "\xFF\xD8\xFF"sv);
    raw::Source src{Bytes(file)};
    CHECK(raw::findJpegStarts(src, 0, file.size(), 3) == std::vector<uint64_t>({100, 200, 300}));
    CHECK(raw::findJpegStarts(src, 150, 400, 10) == std::vector<uint64_t>({200, 300}));
    CHECK(raw::findJpegStarts(src, 150, 202, 10).empty());   // the start at 200 needs three bytes
    CHECK(raw::findJpegStarts(src, 150, 203, 10) == std::vector<uint64_t>({200}));
    CHECK(raw::findJpegStarts(src, 5000, 9000, 10).empty() && raw::findJpegStarts(src, 300, 100, 10).empty());
    CHECK(raw::findJpegStarts(src, 0, file.size(), 0).empty());
    CHECK(raw::findJpegStarts(src, 0, UINT64_MAX, 10).size() == 5);
}

EVE_TEST(raw_bigtiff_is_recognised_and_its_preview_is_found_by_scanning) {
    NoWic noWic;
    const auto& jpeg = gray(800, 600, bigGray);
    Buffer file = buffer("II+\0\x08\0\0\0"sv);
    pushNumber(file, 16, 8, true);
    file.resize(1000, std::byte{0});
    pushBytes(file, jpeg);
    file.resize(file.size() + 1000);
    const auto walked = walk(file);
    CHECK(walked.format == raw::Format::bigTiff && walked.found.empty());
    auto doc = openEnglish(".dng", file);
    CHECK(shows(doc, 256, 256, bigGray));
    CHECK(props(doc).comment == L"RAW preview | 800 x 600");
}

// ---- Ordering and the byte source --------------------------------------------------------------------------------------------
EVE_TEST(raw_previews_are_tried_in_order_of_fitness) {
    const auto result = scanned(ladderTiff(true));
    const auto& found = result.layout.candidates;
    CHECK(found.size() == 4 && found[0].longest() == 1200 && found[3].longest() == 160);
    const auto order = [](const raw::Layout& layout, UINT side) {
        std::vector<UINT> sizes;
        for (const auto i : raw::tryOrder(layout, side)) sizes.push_back(layout.candidates[i].longest());
        return sizes;
    };
    using Sizes = std::vector<UINT>;
    CHECK(order(result.layout, 100) == Sizes({160, 480, 1000, 1200}));
    CHECK(order(result.layout, 160) == Sizes({160, 480, 1000, 1200}));
    CHECK(order(result.layout, 300) == Sizes({480, 1000, 1200, 160}));
    CHECK(order(result.layout, 1000) == Sizes({1000, 1200, 480, 160}));
    CHECK(order(result.layout, 2000) == Sizes({1200, 1000, 480, 160}));
    // a truncated stream is the last resort, whatever its size
    auto layout = result.layout;
    layout.candidates[2].truncated = true;   // the 480 px one
    CHECK(order(layout, 300) == Sizes({1000, 1200, 160, 480}));
    CHECK(order(layout, 100) == Sizes({160, 1000, 1200, 480}));
    CHECK(raw::tryOrder(raw::Layout{}, 100).empty());
}

EVE_TEST(raw_source_reads_are_clamped_and_budgeted) {
    Buffer file(MiB, std::byte{0x11});
    {
        raw::Source memory{Bytes(file)};
        CHECK(memory.size() == MiB);
        const auto tail = memory.read(MiB - 10, 100);
        CHECK(tail && tail->size() == 10);
        const auto end = memory.read(MiB, 5);
        CHECK(end && end->empty());
        CHECK(!memory.read(MiB + 1, 1) && !memory.read(UINT64_MAX, 1));
        CHECK(memory.read(0, 0));
    }
    raw::Source greedy{Bytes(file)};
    for (int i = 0; i < 192; ++i) CHECK(greedy.read(0, MiB));   // 192 MiB per document
    CHECK(greedy.read(0, 0));
    const auto refused = greedy.read(0, 1);
    CHECK(!refused && refused.error().hr == E_FAIL);
    // through a document: the 64 KiB prefix is in memory, the rest comes from the stream, and both read alike
    auto bytesOfFile = bigFile(200000);
    for (size_t i = 0; i < bytesOfFile.size(); i += 251) bytesOfFile[i] = static_cast<std::byte>(i / 251);
    TiffWriter w;
    const auto header = w.finish(w.ifd({}));
    std::ranges::copy(header, bytesOfFile.begin());
    auto doc = open(".nef", bytesOfFile);
    raw::Source src(doc);
    CHECK(src.size() == bytesOfFile.size());
    for (const auto [at, length] : {std::pair{size_t{0}, size_t{100}}, {size_t{60000}, size_t{10000}}, {size_t{65500}, size_t{100}},
                                    {size_t{100000}, size_t{50000}}, {size_t{199000}, size_t{5000}}}) {
        const auto part = take(src.read(at, length));
        const auto expected = std::min(length, bytesOfFile.size() - at);
        CHECK(part.size() == expected && std::equal(part.begin(), part.end(), bytesOfFile.begin() + static_cast<ptrdiff_t>(at)));
    }
}

// ---- Truncated and mutated camera files ---------------------------------------------------------------------------------------
// A little camera TIFF: preview in a SubIFD, thumbnail in IFD1, an EXIF directory and the identity tags.
Buffer compactTiff(bool little, std::string_view magic = {}) {
    const auto& preview = gray(320, 240, bigGray);
    const auto& thumbnail = gray(128, 96, smallGray);
    TiffWriter w(little, magic);
    const auto thumbnailAt = w.blob(thumbnail), previewAt = w.blob(preview);
    const auto exif = w.ifd({shorts(0x8827, {400}), rational(0x829A, 1, 250), rational(0x829D, 28, 10),
                             ascii(0x9003, "2020:01:02 03:04:05"), longs(0xA002, {4000}), longs(0xA003, {3000})});
    const auto ifd1 = w.ifd({longs(0x201, {thumbnailAt}), longs(0x202, {thumbnail.size()})});
    const auto sub = w.ifd({longs(0xFE, {1}), shorts(0x103, {7}), longs(0x111, {previewAt}), longs(0x117, {preview.size()})});
    const auto ifd0 = w.ifd({ascii(0x10F, "NIKON"), ascii(0x110, "D70"), shorts(0x112, {6}), longs(0x14A, {sub}), longs(0x8769, {exif})}, ifd1);
    return w.finish(ifd0);
}

struct Sample {
    std::string ext;
    Buffer file;
};
std::vector<Sample> samples() {
    const auto& preview = gray(320, 240, bigGray);
    const auto& thumbnail = gray(128, 96, smallGray);
    std::vector<Sample> all;
    all.push_back({".nef", compactTiff(true)});
    all.push_back({".cr2", compactTiff(false)});
    all.push_back({".orf", compactTiff(true, "IIRO"sv)});
    all.push_back({".rw2", compactTiff(true, "IIU\0"sv)});
    all.push_back({".raf", rafFile(preview, "X-T4")});
    all.push_back({".cr3", cr3File({.thumbnail = thumbnail, .preview = preview,
                                    .cmt1 = block(true, {ascii(0x10F, "Canon"), ascii(0x110, "Canon EOS R5")}),
                                    .cmt2 = block(true, {shorts(0x8827, {400}), rational(0x829A, 1, 250)})})});
    if (registered(".crw"))
        all.push_back({".crw", crwFile({{0x2007, padded(preview, 2048)}, {0x2008, thumbnail}, {0x300A, ciffBlock({{0x1810, Buffer(28)}})}})});
    if (registered(".mrw")) all.push_back({".mrw", mrwFile(320, 240, compactTiff(false))});
    if (registered(".x3f"))
        all.push_back({".x3f", x3fFile(3000, 2000, 0, {{.format = 18, .cols = 320, .rows = 240, .rowSize = 0, .data = preview},
                                                        {.format = 3, .cols = 8, .rows = 6, .rowSize = 24, .data = Buffer(8 * 6 * 3, std::byte{90})}})});
    return all;
}

EVE_TEST(raw_truncated_files_never_throw_or_hang) {
    NoWic noWic;
    const HandlerRegistry registry;
    for (const auto& sample : samples()) {
        const auto& ext = sample.ext;
        const auto& file = sample.file;
        const std::vector<size_t> cuts{1, 3, 7, 8, 11, 12, 13, 16, 20, 24, 28, 64, 100, 500, file.size() / 2, file.size() - 100,
                                       file.size() - 1};
        timed(8000ms, [&] {
            for (const auto keep : cuts) {
                if (keep >= file.size()) continue;
                const Buffer prefix(file.begin(), file.begin() + static_cast<ptrdiff_t>(keep));
                auto opened = registry.open(ext, take(IByteStream::fromMemory(prefix)));
                if (!opened) continue;
                (void)opened->handler->read_properties(*opened);
                (void)opened->handler->render_thumbnail(*opened, 96);
                (void)opened->handler->render_preview(*opened, 160);
            }
        });
    }
}

EVE_TEST(raw_mutated_files_never_crash_or_hang) {
    NoWic noWic;
    for (const auto& [ext, file] : samples()) {
        std::cout << "Fuzzing " << ext << std::endl;
        fuzz(ext, file, 64, 11);
    }
    // the structures that carry the most pointers, again with another seed
    fuzz(".nef", ladderTiff(true), 48, 23);
    fuzz(".arw", ladderTiff(false), 48, 29);
}

EVE_TEST(raw_nothing_to_show_fails_cleanly) {
    NoWic noWic;
    TiffWriter w;
    const auto file = w.finish(w.ifd({}));   // a valid header and an empty directory
    auto doc = openEnglish(".nef", file);
    const auto image = doc.handler->render_thumbnail(doc, 128);
    CHECK(!image && image.error().message == "No embedded EXIF JPEG");
    CHECK(!doc.handler->render_preview(doc, 512));
    CHECK(!doc.handler->read_properties(doc));
    // identity without a picture: the properties say so, the thumbnail still fails
    auto named = openEnglish(".nef", block(true, {ascii(0x10F, "Leica"), ascii(0x110, "M10")}));
    const auto p = props(named);
    CHECK(detail(p, L"Make") == L"Leica" && detail(p, L"Note") == L"No embedded preview");
    CHECK(!named.handler->render_thumbnail(named, 128));
}
}
