#include "harness.h"
#include <algorithm>

// Shared decoders and helpers (tools.h): inflate/gzip, base64, text helpers, WIC decoding and the ZIP reader.
namespace {
using namespace tests;
using namespace eve;

Buffer deflate(std::string_view s, int flags = 0) {
    size_t n{};
    void* p = tdefl_compress_mem_to_heap(s.data(), s.size(), &n, flags);
    CHECK(p);
    auto release = wil::scope_exit([&] { mz_free(p); });
    auto start = static_cast<std::byte*>(p);
    return {start, start + n};
}
std::string text(const Buffer& b) { return std::string(reinterpret_cast<const char*>(b.data()), b.size()); }
std::string sample(int lines = 2000) {
    std::string s;
    for (int i = 0; i < lines; ++i) s += std::format("line {} of the sample text\n", i);
    return s;
}
void insertAt(Buffer& b, size_t at, std::string_view s) { b.insert(b.begin() + static_cast<ptrdiff_t>(at), bytes(s).begin(), bytes(s).end()); }

// ---- inflate, zlib, gzip ----------------------------------------------------------------------------------------
EVE_TEST(tools_inflate_raw_and_zlib) {
    const auto original = sample();
    const auto raw = deflate(original);
    CHECK(raw.size() < original.size());
    CHECK(text(take(inflateRaw(raw, original.size()))) == original);
    CHECK(text(take(inflateZlib(deflate(original, TDEFL_WRITE_ZLIB_HEADER | 128), original.size()))) == original);
    CHECK(take(inflateRaw(deflate(""), 10)).empty());
    // The limit is exact: one byte less fails, and so does the wrong framing.
    CHECK(!inflateRaw(raw, original.size() - 1));
    CHECK(!inflateZlib(raw, original.size()));
    CHECK(!inflateRaw(deflate(original, TDEFL_WRITE_ZLIB_HEADER), original.size()));
}
EVE_TEST(tools_inflate_rejects_damage) {
    const auto original = sample();
    const auto raw = deflate(original);
    CHECK(!inflateRaw(Bytes(raw).first(raw.size() / 2), 1 * MiB));   // truncated
    CHECK(!inflateRaw(Bytes{}, 1 * MiB));
    const Buffer reservedBlockType{std::byte{0x07}, std::byte{0x00}};
    CHECK(!inflateRaw(reservedBlockType, 1 * MiB));
    // A compression bomb: 16 MiB of zeros must be cut at the limit, and is complete when the limit allows it.
    const auto bomb = deflate(std::string(16 * MiB, '\0'));
    CHECK(!inflateRaw(bomb, 1 * MiB));
    CHECK(take(inflateRaw(bomb, 16 * MiB)).size() == 16 * MiB);
}
EVE_TEST(tools_gunzip_header_fields) {
    const auto original = sample(50);
    auto plain = gzip(original);
    GzipInfo info;
    CHECK(text(take(gunzip(plain, 1 * MiB, false, &info))) == original);
    CHECK(info.name.empty() && info.modified == 0 && info.size == original.size() && !info.truncated);

    auto named = plain;
    named[3] = std::byte{8};   // FNAME
    insertAt(named, 10, "report.txt\0"sv);
    put(named, 4, 1700000000);
    CHECK(text(take(gunzip(named, 1 * MiB, false, &info))) == original);
    CHECK(info.name == "report.txt" && info.modified == 1700000000 && info.size == original.size());

    // FEXTRA + FCOMMENT + FHCRC, in the order the format defines them.
    auto full = plain;
    full[3] = std::byte{4 | 16 | 2};
    insertAt(full, 10, "\x03\x00"sv "abc"sv "a comment\0"sv "\x12\x34"sv);
    CHECK(text(take(gunzip(full, 1 * MiB))) == original);
}
EVE_TEST(tools_gunzip_truncation_and_limits) {
    const auto original = sample();
    const auto packed = gzip(original);
    GzipInfo info;
    // Cut in the middle of the deflate stream.
    const Bytes cut = Bytes(packed).first(packed.size() * 6 / 10);
    CHECK(!gunzip(cut, 1 * MiB));
    const auto partial = take(gunzip(cut, 1 * MiB, true, &info));
    CHECK(info.truncated && !partial.empty() && partial.size() < original.size());
    CHECK(original.starts_with(text(partial)));
    // The limit cuts the output exactly, and is an error unless a prefix is acceptable.
    CHECK(!gunzip(packed, 100));
    const auto head = take(gunzip(packed, 100, true, &info));
    CHECK(head.size() == 100 && info.truncated && original.starts_with(text(head)));
    // A flipped CRC in the trailer is detected.
    auto damaged = packed;
    damaged[damaged.size() - 8] ^= std::byte{0xff};
    CHECK(!gunzip(damaged, 1 * MiB));
    CHECK(take(gunzip(packed, 1 * MiB, true, &info)).size() == original.size() && !info.truncated);
}
EVE_TEST(tools_gunzip_rejects_bad_headers) {
    const auto packed = gzip(sample(10));
    CHECK(!gunzip(Bytes{}, 1024));
    CHECK(!gunzip(Bytes(packed).first(9), 1024));
    auto magic = packed;
    magic[1] = std::byte{0x8c};
    CHECK(!gunzip(magic, 1024));
    auto method = packed;
    method[2] = std::byte{7};
    CHECK(!gunzip(method, 1024));
    auto reserved = packed;
    reserved[3] = std::byte{0x20};
    CHECK(!gunzip(reserved, 1024));
    auto unterminated = packed;   // FNAME without the terminating zero anywhere in the input
    unterminated[3] = std::byte{8};
    unterminated.resize(10);
    unterminated.insert(unterminated.end(), 20, std::byte{'a'});
    CHECK(!gunzip(unterminated, 1024));
}

// ---- base64 -----------------------------------------------------------------------------------------------------
std::string encode(Bytes data) {
    static constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < data.size(); i += 3) {
        const auto n = std::min<size_t>(3, data.size() - i);
        uint32_t v = 0;
        for (size_t j = 0; j < 3; ++j) v = (v << 8) | (j < n ? std::to_integer<uint32_t>(data[i + j]) : 0u);
        for (size_t j = 0; j < 4; ++j) out += j <= n ? alphabet[(v >> (18 - 6 * j)) & 63] : '=';
    }
    return out;
}
EVE_TEST(tools_base64_alphabets_and_framing) {
    const auto decode = [](std::string_view s, size_t limit = 1024) { return text(take(base64Decode(s, limit))); };
    CHECK(decode("TWFu") == "Man");
    CHECK(decode("TWE=") == "Ma");
    CHECK(decode("TQ==") == "M");
    CHECK(decode("TWE") == "Ma" && decode("TQ") == "M");   // padding is optional
    CHECK(decode("TW\r\nFu\n\t ") == "Man");                // whitespace is ignored
    CHECK(decode("").empty());
    const auto standard = take(base64Decode("+/+/", 16));
    CHECK(standard.size() == 3 && standard[0] == std::byte{0xfb} && standard[1] == std::byte{0xff} && standard[2] == std::byte{0xbf});
    CHECK(take(base64Decode("-_-_", 16)) == standard);       // URL-safe alphabet
}
EVE_TEST(tools_base64_rejects_and_limits) {
    CHECK(!base64Decode("TW*u", 1024));
    CHECK(!base64Decode("TWFu\x01", 1024));
    CHECK(base64Decode("TWFuTWFu", 6));
    CHECK(!base64Decode("TWFuTWFu", 5));
    Buffer all(70000);
    for (size_t i = 0; i < all.size(); ++i) all[i] = static_cast<std::byte>(i * 131 + i / 7);
    CHECK(take(base64Decode(encode(all), all.size())) == all);
}

// ---- text helpers -----------------------------------------------------------------------------------------------
EVE_TEST(tools_utf_conversion) {
    const std::wstring mixed = L"héllo wörld — 日本語 😀";
    CHECK(widen(narrow(mixed)) == mixed);
    CHECK(narrow(L"é") == "\xc3\xa9");
    CHECK(widen("\xc3\xa9") == L"é");
    CHECK(widen("").empty() && narrow(L"").empty());
    CHECK(widen("a\xff" "b") == L"a\xfffd" L"b");   // invalid bytes are replaced, not dropped
}
EVE_TEST(tools_natural_order) {
    CHECK(naturalLess(L"page2", L"page10") && !naturalLess(L"page10", L"page2"));
    CHECK(naturalLess(L"img9.png", L"img10.png"));
    CHECK(naturalLess(L"File", L"gile"));
    CHECK(!naturalLess(L"file", L"FILE") && !naturalLess(L"FILE", L"file"));   // case-insensitive
    CHECK(!naturalLess(L"a007", L"a7") && !naturalLess(L"a7", L"a007"));       // leading zeros are equal
    CHECK(naturalLess(L"a", L"ab") && !naturalLess(L"ab", L"a"));
    CHECK(naturalLess(L"", L"a") && !naturalLess(L"", L"") && !naturalLess(L"a", L""));
    CHECK(naturalLess(L"v" + std::wstring(40, L'9'), L"v1" + std::wstring(40, L'0')));   // no integer overflow
    std::vector<std::wstring> names{L"f10", L"f2", L"F1", L"f20", L"f3", L"f100", L"e9"};
    std::ranges::sort(names, naturalLess);
    CHECK((names == std::vector<std::wstring>{L"e9", L"F1", L"f2", L"f3", L"f10", L"f20", L"f100"}));
}
EVE_TEST(tools_size_text) {
    const auto en = take(Language::parse("en")), fr = take(Language::parse("fr"));
    CHECK(sizeText(0, en) == L"0 B" && sizeText(1023, en) == L"1023 B");
    CHECK(sizeText(1024, en) == L"1.0 KiB" && sizeText(1536, en) == L"1.5 KiB");
    CHECK(sizeText(5 * MiB, en) == L"5.0 MiB" && sizeText(uint64_t(3) << 30, en) == L"3.0 GiB");
    CHECK(sizeText(uint64_t(3) << 40, en) == L"3.0 TiB" && sizeText(uint64_t(5000) << 40, en) == L"5000.0 TiB");
    CHECK(sizeText(~uint64_t{}, en).ends_with(L"TiB"));
    CHECK(sizeText(1023, fr) == L"1023 o" && sizeText(1536, fr) == L"1,5 Kio" && sizeText(5 * MiB, fr) == L"5,0 Mio");
    // Rounding must not print a value that belongs to the next unit.
    CHECK(sizeText(1024 * 1024 - 1, en) == L"1.0 MiB");
    CHECK(sizeText(1047500, en) == L"1022.9 KiB");
}
EVE_TEST(tools_image_names) {
    for (const auto name : {"a.png", "dir/B.JPG", "x.jpeg", "thumb.webp", "icon.ICO", "a.b.tiff", "cover.avif", "p.jxl"})
        CHECK(isImageName(name));
    for (const auto name : {"a.txt", "png", "a.", "", "archive.png.zip", "a.pngx", "readme", "a.verylongext"})
        CHECK(!isImageName(name));
}

// ---- WIC decoding -----------------------------------------------------------------------------------------------
EVE_TEST(tools_decode_image) {
    const auto png = solidPng(40, 30, 0x336699);
    UINT w{}, h{};
    THROW_IF_FAILED(take(decodeImage(png))->GetSize(&w, &h));
    CHECK(w == 40 && h == 30);
    THROW_IF_FAILED(take(decodeImage(solidJpeg(24, 16)))->GetSize(&w, &h));
    CHECK(w == 24 && h == 16);
    CHECK(!decodeImage(Bytes{}));
    CHECK(!decodeImage(bytes("definitely not an image")));
    CHECK(!decodeImage(Bytes(png).first(20)));
    // The dimensions are judged from the header, before any pixel is decoded: 4000 x 4000 fits the 16 Mi pixel
    // budget (the pixel data are invalid but never read), 5000 x 5000 does not.
    const auto resized = [&](uint32_t side) {
        auto patched = png;
        putBE(patched, 16, side);
        putBE(patched, 20, side);
        putBE(patched, 29, mz_crc32(0, reinterpret_cast<const mz_uint8*>(patched.data()) + 12, 17));
        return patched;
    };
    THROW_IF_FAILED(take(decodeImage(resized(4000)))->GetSize(&w, &h));
    CHECK(w == 4000 && h == 4000);
    CHECK(!decodeImage(resized(5000)));
}

// ---- ZIP reader -------------------------------------------------------------------------------------------------
std::shared_ptr<IByteStream> stream(const Buffer& b) { return take(IByteStream::fromMemory(b)); }

EVE_TEST(tools_zip_entries_and_lookup) {
    for (const bool store : {false, true}) {
        const auto zip = packZip({{"readme.txt", "hello"}, {"docs/", ""}, {"docs/guide.md", "# Guide"},
                                  {"docs\\win.txt", "backslash"}}, store);
        auto archive = take(ZipArchive::open(stream(zip)));
        CHECK(archive.entries().size() == 4);
        const auto* readme = archive.find("readme.txt");
        CHECK(readme && !readme->directory && !readme->encrypted && readme->size == 5);
        CHECK(archive.find("docs/") && archive.find("docs/")->directory);
        CHECK(!archive.find("README.TXT") && archive.find("README.TXT", true));
        CHECK(archive.find("docs/win.txt") && archive.find("docs\\guide.md"));   // separators are normalised
        CHECK(!archive.find("missing") && !archive.find(""));
        CHECK(text(take(archive.extract(*archive.find("docs/guide.md"), 1024))) == "# Guide");
        CHECK(text(take(archive.extract(*readme, 5))) == "hello");
        CHECK(!archive.extract(*readme, 4));                               // larger than the limit
        CHECK(!archive.extract(*archive.find("docs/"), 1024));             // folders carry no data
    }
}
EVE_TEST(tools_zip_detects_corruption_and_encryption) {
    auto zip = packZip({{"a.txt", "hello world, this is stored"}}, true);
    {
        auto damaged = zip;
        const auto at = chars(damaged).find("hello world");
        CHECK(at != std::string_view::npos);
        damaged[at + 3] ^= std::byte{0x20};
        auto archive = take(ZipArchive::open(stream(damaged)));
        CHECK(!archive.extract(archive.entries()[0], 1024));      // CRC mismatch
    }
    {
        auto locked = zip;
        const auto central = chars(locked).find("PK\x01\x02"sv);
        CHECK(central != std::string_view::npos);
        locked[central + 8] |= std::byte{1};                      // general purpose flag: encrypted
        auto archive = take(ZipArchive::open(stream(locked)));
        CHECK(archive.entries()[0].encrypted);
        CHECK(!archive.extract(archive.entries()[0], 1024));
    }
}
EVE_TEST(tools_zip_open_limits) {
    const auto zip = packZip({{"a", "1"}, {"b", "2"}, {"c", "3"}});
    CHECK(ZipArchive::open(stream(zip), 3));
    CHECK(!ZipArchive::open(stream(zip), 2));
    CHECK(!ZipArchive::open(nullptr));
    CHECK(!ZipArchive::open(stream(Buffer(10))));
    CHECK(!ZipArchive::open(stream(buffer("This is text, not an archive, but it is longer than a ZIP end record."))));
    // A comment after the end record is legal.
    auto commented = zip;
    put(commented, commented.size() - 2, 5, 2);
    commented.insert(commented.end(), {std::byte{'h'}, std::byte{'e'}, std::byte{'l'}, std::byte{'l'}, std::byte{'o'}});
    CHECK(take(ZipArchive::open(stream(commented))).entries().size() == 3);
    // Moving the central directory out of range must fail cleanly.
    auto moved = zip;
    const auto end = chars(moved).rfind("PK\x05\x06"sv);
    put(moved, end + 16, 0x7fffffff);
    CHECK(!ZipArchive::open(stream(moved)));
}

// Counts the bytes that are really requested, to prove that opening an archive does not read its contents.
struct CountingStream final : IByteStream {
    Bytes data;
    mutable uint64_t requested = 0;
    explicit CountingStream(Bytes d) : data(d) {}
    uint64_t size() const override { return data.size(); }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (offset > data.size()) return Buffer{};
        length = static_cast<size_t>(std::min<uint64_t>(length, data.size() - offset));
        requested += length;
        return Buffer(data.begin() + static_cast<ptrdiff_t>(offset), data.begin() + static_cast<ptrdiff_t>(offset + length));
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};
EVE_TEST(tools_zip_reads_only_the_index) {
    const auto zip = packZip({{"big.bin", std::string(8 * MiB, 'x')}, {"a.txt", "a"}, {"b.txt", "b"}}, true);
    CHECK(zip.size() > 8 * MiB);
    auto counting = std::make_shared<CountingStream>(zip);
    auto archive = take(ZipArchive::open(counting));
    CHECK(archive.entries().size() == 3);
    CHECK(counting->requested < 256 * 1024);
    counting->requested = 0;
    CHECK(text(take(archive.extract(*archive.find("b.txt"), 16))) == "b");
    CHECK(counting->requested < 4096);   // one small entry is fetched without touching the 8 MiB one
}
// miniz fetches a stored entry with a single read, and streams refuse reads above maxInput.
struct StoredZipStream final : IByteStream {
    static constexpr size_t entrySize = maxInput + MiB;
    static constexpr std::string_view name = "big.bin";
    Buffer head, tail;
    StoredZipStream() {
        const auto length = static_cast<uint32_t>(entrySize), nameLength = static_cast<unsigned>(name.size());
        uint32_t crc = 0;
        const std::string block(MiB, 'x');
        for (size_t done = 0; done < entrySize; done += MiB)
            crc = static_cast<uint32_t>(mz_crc32(crc, reinterpret_cast<const mz_uint8*>(block.data()), block.size()));
        const auto u16 = [](Buffer& b, unsigned v) { b.push_back(std::byte(v & 255)); b.push_back(std::byte(v >> 8 & 255)); };
        const auto u32 = [&](Buffer& b, uint32_t v) { u16(b, v & 0xffff); u16(b, v >> 16); };
        const auto str = [](Buffer& b, std::string_view s) { for (char c : s) b.push_back(std::byte(c)); };
        str(head, "PK\x03\x04"sv);
        for (unsigned v : {20u, 0u, 0u, 0u, 0x21u}) u16(head, v);
        u32(head, crc); u32(head, length); u32(head, length);
        u16(head, nameLength); u16(head, 0);
        str(head, name);
        str(tail, "PK\x01\x02"sv);
        for (unsigned v : {20u, 20u, 0u, 0u, 0u, 0x21u}) u16(tail, v);
        u32(tail, crc); u32(tail, length); u32(tail, length);
        u16(tail, nameLength);
        for (int i = 0; i < 4; ++i) u16(tail, 0);   // extra, comment, disk, internal attributes
        u32(tail, 0); u32(tail, 0);                 // external attributes, local header offset
        str(tail, name);
        str(tail, "PK\x05\x06"sv);
        for (unsigned v : {0u, 0u, 1u, 1u}) u16(tail, v);
        u32(tail, 46 + nameLength); u32(tail, static_cast<uint32_t>(head.size() + entrySize));
        u16(tail, 0);
    }
    uint64_t size() const override { return head.size() + entrySize + tail.size(); }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (length > maxInput) return fail("Stream range exceeds limit", E_INVALIDARG);
        Buffer out(length);
        for (size_t i = 0; i < length; ++i) {
            const uint64_t at = offset + i;
            out[i] = at < head.size() ? head[at]
                   : at < head.size() + entrySize ? std::byte{'x'}
                   : tail[at - head.size() - entrySize];
        }
        return out;
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};
EVE_TEST(tools_zip_extracts_a_stored_entry_larger_than_one_stream_read) {
    auto archive = take(ZipArchive::open(std::make_shared<StoredZipStream>()));
    const auto* entry = archive.find(StoredZipStream::name);
    CHECK(entry && entry->size == StoredZipStream::entrySize);
    const auto data = take(archive.extract(*entry, StoredZipStream::entrySize));
    CHECK(data.size() == StoredZipStream::entrySize);
    CHECK(std::ranges::all_of(data, [](std::byte b) { return b == std::byte{'x'}; }));
}
EVE_TEST(tools_zip_survives_fuzzing) {
    const auto zip = packZip({{"a.txt", sample(30)}, {"dir/b.bin", std::string(5000, 'b')}, {"dir/", ""}, {"c", "c"}});
    std::mt19937 rng(11);
    size_t opened = 0;
    for (int i = 0; i < 160; ++i) {
        auto mutated = zip;
        switch (i % 4) {
        case 0: mutated.resize(rng() % mutated.size() + 1); break;
        case 1: for (auto k = 1 + rng() % 6; k--;) mutated[rng() % mutated.size()] = static_cast<std::byte>(rng()); break;
        case 2: for (auto k = 1 + rng() % 4; k--;) mutated[mutated.size() - 1 - rng() % std::min<size_t>(mutated.size(), 120)] = static_cast<std::byte>(rng()); break;
        default: for (auto k = 1 + rng() % 3; k--;) mutated[rng() % std::min<size_t>(mutated.size(), 96)] ^= static_cast<std::byte>(1 + rng() % 255);
        }
        auto archive = ZipArchive::open(stream(mutated));
        if (!archive) continue;
        ++opened;
        for (const auto& entry : archive->entries()) (void)archive->extract(entry, 64 * 1024);
    }
    CHECK(opened > 0);   // some mutations only touch payload bytes, so the listing still opens
}
}
