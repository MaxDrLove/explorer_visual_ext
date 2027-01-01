#include "t_chm_fixtures.h"
#include <thread>

// The reader of the ITSF container: the directory, stored and compressed objects, and what it does with cut, damaged
// and hostile files.
using namespace tests;
using namespace tests::chmfx;

namespace {
chm::Clock::time_point later() { return chm::Clock::now() + std::chrono::hours(1); }

struct Opened {
    Buffer bytes;
    std::shared_ptr<IByteStream> stream;
    std::optional<chm::File> file;
    std::string error;
    chm::File* operator->() { return &*file; }
};
Opened openBytes(Buffer bytes, chm::Clock::time_point deadline = later()) {
    Opened out;
    out.bytes = std::move(bytes);
    if (out.bytes.empty()) {   // a stream needs at least a byte
        out.error = "empty";
        return out;
    }
    out.stream = take(IByteStream::fromMemory(out.bytes));
    auto file = chm::File::open(*out.stream, deadline);
    if (file) out.file.emplace(std::move(*file));
    else out.error = file.error().message;
    return out;
}

struct Read {
    bool ok{}, complete{};
    Buffer data;
    std::string error;
};
Read readOf(Opened& book, const chm::Entry& entry, size_t limit = size_t(1) << 26) {
    Read out;
    auto content = book->read(entry, limit);
    if (!content) {
        out.error = content.error().message;
        return out;
    }
    out.ok = true;
    out.complete = content->complete;
    out.data = std::move(content->data);
    return out;
}
Read readOf(Opened& book, std::string_view name, size_t limit = size_t(1) << 26) {
    const auto* entry = book->find(name);
    expect(entry != nullptr, std::format("{} is not listed", name));
    return readOf(book, *entry, limit);
}
bool mentions(const std::string& message, std::string_view part) { return message.find(part) != message.npos; }

// What a help compiler makes of a small book: some files stored, most compressed, across several frames.
std::vector<Item> sampleItems() {
    Meta meta;
    meta.title = "Sample book";
    meta.contents = "toc.hhc";
    meta.topic = "index.htm";
    return {
        {"/", {}, false},
        {"/#SYSTEM", systemFile(meta), false},
        {"/index.htm", words(30000, 1), true},
        {"/topics/", {}, false},
        {"/topics/One.htm", words(45000, 2), true},
        {"/topics/deep/two.htm", noise(9000, 3), true},
        {"/code.bin", machineCode(40000), true},
        {"/empty.htm", {}, true},
        {"/readme.txt", words(1500, 4), false},
        {narrow(L"/\u00fcn\u00ef/\u00e7a.htm"), words(800, 5), true},
        {narrow(L"/\u65e5\u672c\u8a9e.htm"), words(700, 6), true},
    };
}

struct Case {
    std::string name;
    Layout layout;
};
std::vector<Case> layouts() {
    std::vector<Case> out;
    out.push_back({"what the help compiler writes", {}});
    Layout v2;
    v2.version = 2;
    v2.chunkSize = 0x200;
    v2.indexChunk = true;
    v2.windowBits = 15;
    v2.resetFrames = 1;
    v2.kinds = "vau";
    out.push_back({"version 2, index chunk, 32 KiB window, a reset every frame", v2});
    Layout inBytes;
    inBytes.controlInBytes = true;
    inBytes.narrowTable = true;
    inBytes.windowBits = 17;
    inBytes.resetFrames = 4;
    inBytes.language = 0x40c;
    inBytes.translate = false;
    out.push_back({"sizes in bytes, 4-byte table, 128 KiB window, one interval", inBytes});
    Layout endless;
    endless.windowBits = 21;
    endless.resetFrames = 0;
    endless.kinds = "av";
    out.push_back({"2 MiB window, never reset", endless});
    Layout third;
    third.windowBits = 18;
    third.resetFrames = 3;
    third.chunkSize = 0x400;
    third.kinds = "uv";
    out.push_back({"256 KiB window, a reset every three frames", third});
    return out;
}

std::vector<uint64_t> frameOffsets(const Built& built, size_t count) {
    std::vector<uint64_t> out;
    for (size_t i = 0; i < count; ++i) {
        const size_t at = static_cast<size_t>(built.at(kTableName)) + 0x28 + i * 8;
        uint64_t value = 0;
        for (size_t k = 0; k < 8; ++k) value |= std::to_integer<uint64_t>(built.bytes.at(at + k)) << (8 * k);
        out.push_back(value);
    }
    return out;
}

// A literal, then copies of it in matches that stay inside their frame: `total` bytes of 'x'.
std::vector<Token> xs(size_t total) {
    std::vector<Token> tokens{lit('x')};
    for (size_t here = 1; here < total;) {
        const size_t length = std::min<size_t>({257, total - here, kFrame - here % kFrame});
        if (length < 2) {
            tokens.push_back(lit('x'));
            ++here;
        } else {
            tokens.push_back(back(1, static_cast<unsigned>(length)));
            here += length;
        }
    }
    return tokens;
}
// `frames` frames of 'x' in blocks of 64 frames (the size of a block has 24 bits).
std::vector<Block> xBlocks(size_t frames) {
    std::vector<Block> blocks;
    for (size_t done = 0; done < frames; done += 64) {
        Block block;
        block.tokens = xs(std::min<size_t>(64, frames - done) * kFrame);
        blocks.push_back(std::move(block));
    }
    return blocks;
}
// `intervals` copies of a stream that decodes to `frames` frames of 'x': a compressed section of 32 KiB * frames * intervals
// that costs almost nothing to build.
Section repeated(unsigned frames, size_t intervals) {
    Plan plan;
    plan.translate = false;
    std::vector<uint64_t> starts;
    const auto stream = writeStream(xBlocks(frames), plan, &starts);
    Section out;
    for (size_t k = 0; k < intervals; ++k) {
        for (const auto start : starts) out.table.push_back(out.data.size() + start);
        out.data.insert(out.data.end(), stream.begin(), stream.end());
    }
    return out;
}
bool allX(const Buffer& data) {
    return std::ranges::all_of(data, [](std::byte b) { return b == std::byte{'x'}; });
}
}

EVE_TEST(chm_file_layouts) {
    const auto items = sampleItems();
    size_t packedBytes = 0;
    for (const auto& item : items) packedBytes += item.packed ? item.data.size() : 0;

    for (const auto& c : layouts()) {
        const auto built = build(items, c.layout);
        auto book = openBytes(built.bytes);
        expect(book.file.has_value(), c.name + ": " + book.error);
        expect(book->version() == c.layout.version && book->language() == c.layout.language && !book->damaged(), c.name + ": header");

        // the files of the book, then the three objects of the compressed section, in the order written
        const auto& entries = book->entries();
        expect(entries.size() == items.size() + 3, c.name + ": number of entries");
        size_t packedAt = 0;
        for (size_t i = 0; i < items.size(); ++i) {
            const auto& item = items[i];
            expect(entries[i].name == item.name && entries[i].length == item.data.size() && entries[i].section == (item.packed ? 1u : 0u),
                   std::format("{}: entry {}", c.name, item.name));
            if (item.packed) {
                expect(entries[i].offset == packedAt, std::format("{}: offset of {}", c.name, item.name));
                packedAt += item.data.size();
            }
        }
        for (const auto name : {kControlName, kTableName, kContentName}) {
            const auto* entry = book->find(name);
            expect(entry && entry->section == 0, std::format("{}: {}", c.name, name));
        }

        const auto& pack = book->packing();
        expect(pack.present && pack.usable && pack.windowBits == c.layout.windowBits && pack.resetFrames == c.layout.resetFrames &&
                   pack.length == packedBytes && pack.packed > 0,
               c.name + ": packing");

        for (const auto& item : items) {
            if (item.name.ends_with('/')) continue;
            const auto result = readOf(book, item.name);
            expect(result.ok && result.complete && same(result.data, item.data), std::format("{}: {}", c.name, item.name));
        }
        // a limit cuts a read short without making it incomplete, whichever interval the object lies in
        const auto& code = std::ranges::find(items, "/code.bin", &Item::name)->data;
        const auto part = readOf(book, "/code.bin", 100);
        expect(part.ok && part.complete && same(part.data, Bytes(code).first(100)), c.name + ": limit");
        // names do not depend on case
        expect(book->find("/INDEX.HTM") == book->find("/index.htm") && book->find("/topics/ONE.htm") != nullptr &&
                   book->find("/missing.htm") == nullptr,
               c.name + ": find");
    }
}

EVE_TEST(chm_file_directory_spans_chunks) {
    // 1500 files in chunks of 512 bytes: the listing follows the chain and keeps its order
    std::vector<Item> items;
    for (int i = 0; i < 1500; ++i)
        items.push_back({std::format("/dir{}/file{:05}.htm", i % 7, i), buffer(std::format("file {}", i)), false});
    for (const bool index : {false, true}) {
        Layout layout;
        layout.chunkSize = 0x200;
        layout.indexChunk = index;
        const auto built = build(items, layout);
        CHECK(built.chunks > 60);
        auto book = openBytes(built.bytes);
        expect(book.file.has_value() && !book->damaged() && book->entries().size() == items.size(), book.error);
        for (size_t i = 0; i < items.size(); ++i) {
            const auto& entry = book->entries()[i];
            expect(entry.name == items[i].name, std::format("entry {}", i));
            if (i % 50 == 0) expect(same(readOf(book, entry).data, items[i].data), std::format("content {}", i));
        }
    }
}

EVE_TEST(chm_file_names) {
    const std::string longest = "/" + std::string(1023, 'a'), tooLong = "/" + std::string(1024, 'b');
    const auto built = build({{"/before.htm", buffer("1"), false},
                              {longest, buffer("2"), false},
                              {tooLong, buffer("3"), false},
                              {"/after.htm", buffer("4"), false}});
    auto book = openBytes(built.bytes);
    // a name of 1024 bytes is listed; one of 1025 ends the chunk, which is flagged
    expect(book.file.has_value(), book.error);
    CHECK(book->damaged());
    CHECK(book->entries().size() == 2 && book->entries()[1].name == longest);
    CHECK(book->find("/after.htm") == nullptr);
    CHECK(same(readOf(book, longest).data, buffer("2")));
}

EVE_TEST(chm_file_stored_reads) {
    const auto text = words(5000, 9), tail = words(100, 3);
    const auto built = build({{"/a.txt", text, false}, {"/b.txt", tail, false}, {"/zero.txt", {}, false}});
    {
        auto book = openBytes(built.bytes);
        CHECK(book.file.has_value() && !book->packing().present && !book->packing().usable);
        const auto whole = readOf(book, "/a.txt");
        CHECK(whole.ok && whole.complete && same(whole.data, text));
        const auto part = readOf(book, "/a.txt", 100);
        CHECK(part.ok && part.complete && same(part.data, Bytes(text).first(100)));
        CHECK(readOf(book, "/a.txt", 1 << 20).data.size() == text.size());
        const auto none = readOf(book, "/zero.txt");
        CHECK(none.ok && none.complete && none.data.empty());
    }
    // a file cut inside its last object gives what is there; one that no longer contains the object fails
    {
        auto cut = built.bytes;
        cut.resize(cut.size() - 30);
        auto book = openBytes(cut);
        CHECK(book.file.has_value());
        const auto read = readOf(book, "/b.txt");
        CHECK(read.ok && !read.complete && same(read.data, Bytes(tail).first(70)));
    }
    {
        auto cut = built.bytes;
        cut.resize(cut.size() - 120);
        auto book = openBytes(cut);
        CHECK(book.file.has_value());
        const auto read = readOf(book, "/b.txt");
        CHECK(!read.ok && mentions(read.error, "outside the file"));
    }
}

EVE_TEST(chm_file_entries_out_of_range) {
    using Claim = std::array<uint64_t, 3>;   // section, offset, length
    const auto built = build({{"/ok.txt", words(300, 1), false},
                              {"/past_the_end.txt", {}, false, Claim{0, 1'000'000, 50}},
                              {"/offset_2_62.txt", {}, false, Claim{0, uint64_t(1) << 62, 10}},
                              {"/offset_max.txt", {}, false, Claim{0, (uint64_t(1) << 63) - 1, 10}},   // the largest an ENCINT holds
                              {"/long.txt", {}, false, Claim{0, 0, uint64_t(1) << 62}},
                              {"/section_7.txt", {}, false, Claim{7, 0, 10}},
                              {"/section_2_40.txt", {}, false, Claim{uint64_t(1) << 40, 0, 10}},
                              {"/packed_without_section.txt", {}, false, Claim{1, 0, 10}},
                              {"/zero.txt", {}, false, Claim{0, 5, 0}}});
    auto book = openBytes(built.bytes);
    expect(book.file.has_value() && !book->damaged() && book->entries().size() == 9, book.error);
    CHECK(readOf(book, "/ok.txt").ok);
    for (const auto name : {"/past_the_end.txt", "/offset_2_62.txt", "/offset_max.txt"}) {
        const auto read = readOf(book, name);
        expect(!read.ok && mentions(read.error, "outside the file"), name);
    }
    // a length beyond the file gives what is there
    const auto rest = readOf(book, "/long.txt");
    CHECK(rest.ok && !rest.complete && rest.data.size() == built.bytes.size() - built.content);
    for (const auto name : {"/section_7.txt", "/section_2_40.txt"}) {
        const auto read = readOf(book, name);
        expect(!read.ok && mentions(read.error, "Unsupported"), name);
    }
    const auto packed = readOf(book, "/packed_without_section.txt");
    CHECK(!packed.ok && mentions(packed.error, "unsupported or damaged"));
    const auto zero = readOf(book, "/zero.txt");
    CHECK(zero.ok && zero.complete && zero.data.empty());

    // a number of more than nine bytes is not an ENCINT: the chunk stops there and is flagged
    const auto wide = build({{"/a.txt", buffer("a"), false},
                             {"/wide.txt", {}, false, Claim{0, ~uint64_t(0), 1}},
                             {"/c.txt", buffer("c"), false}});
    auto cut = openBytes(wide.bytes);
    CHECK(cut.file.has_value() && cut->damaged() && cut->entries().size() == 1 && cut->entries()[0].name == "/a.txt");
}

EVE_TEST(chm_file_damaged_directories) {
    std::vector<Item> items;
    for (int i = 0; i < 60; ++i)
        items.push_back({std::format("/pages/chapter{:02}/topic{:02}.htm", i / 4, i), buffer(std::format("topic {}", i)), false});
    Layout layout;
    layout.chunkSize = 0x200;
    const auto built = build(items, layout);
    CHECK(built.chunks >= 4);
    auto reference = openBytes(built.bytes);
    CHECK(reference.file.has_value() && !reference->damaged() && reference->entries().size() == items.size());
    const auto original = reference->entries();

    enum class Listing { none, some, all, any };   // nothing opens, part of the entries, every entry, whatever is left
    struct Hostile {
        std::string name;
        std::function<void(Buffer&)> patch;
        Listing listing;
        bool damaged;
    };
    const uint64_t itsp = built.directory;
    const auto chunk = [&](size_t index) { return static_cast<size_t>(built.chunk(index)); };
    const std::vector<Hostile> cases = {
        {"no magic", [](Buffer& b) { put(b, 0, 0); }, Listing::none, false},
        {"version 4", [](Buffer& b) { put(b, 4, 4); }, Listing::none, false},
        {"header length 0x30", [](Buffer& b) { put(b, 8, 0x30); }, Listing::none, false},
        {"directory inside the header", [](Buffer& b) { put(b, 0x48, 0x10, 8); }, Listing::none, false},
        {"directory at the end of the file", [](Buffer& b) { put(b, 0x48, b.size(), 8); }, Listing::none, false},
        {"directory at 2^64 - 1", [](Buffer& b) { put(b, 0x48, ~uint64_t(0), 8); }, Listing::none, false},
        {"directory of 0x10 bytes", [](Buffer& b) { put(b, 0x50, 0x10, 8); }, Listing::none, false},
        {"directory of 2^63 bytes", [](Buffer& b) { put(b, 0x50, uint64_t(1) << 63, 8); }, Listing::all, true},
        {"directory of 2^64 - 1 bytes", [](Buffer& b) { put(b, 0x50, ~uint64_t(0), 8); }, Listing::all, true},
        {"content beyond the file", [](Buffer& b) { put(b, 0x58, ~uint64_t(0), 8); }, Listing::all, true},
        {"no ITSP", [&](Buffer& b) { put(b, itsp, 0); }, Listing::none, false},
        {"ITSP header of 0x50 bytes", [&](Buffer& b) { put(b, itsp + 8, 0x50); }, Listing::none, false},
        {"ITSP header longer than the directory", [&](Buffer& b) { put(b, itsp + 8, 0x7fffffff); }, Listing::none, false},
        {"chunks of 0 bytes", [&](Buffer& b) { put(b, itsp + 0x10, 0); }, Listing::none, false},
        {"chunks of 0x3f bytes", [&](Buffer& b) { put(b, itsp + 0x10, 0x3f); }, Listing::none, false},
        {"chunks of 1 MiB + 1", [&](Buffer& b) { put(b, itsp + 0x10, 0x100001); }, Listing::none, false},
        {"chunks of 4 GiB - 1", [&](Buffer& b) { put(b, itsp + 0x10, 0xffffffffu); }, Listing::none, false},
        {"chunks of half the size", [&](Buffer& b) { put(b, itsp + 0x10, 0x100); }, Listing::any, true},
        {"chunks of twice the size", [&](Buffer& b) { put(b, itsp + 0x10, 0x400); }, Listing::any, true},
        {"no chunk count", [&](Buffer& b) { put(b, itsp + 0x2C, 0); }, Listing::all, false},
        {"two chunks counted", [&](Buffer& b) { put(b, itsp + 0x2C, 2); }, Listing::some, false},
        {"100000 chunks counted", [&](Buffer& b) { put(b, itsp + 0x2C, 100000); }, Listing::all, true},
        {"first chunk without magic", [&](Buffer& b) { put(b, chunk(0), 0); }, Listing::some, false},
        {"free space of 4 GiB - 1", [&](Buffer& b) { put(b, chunk(1) + 4, 0xffffffffu); }, Listing::some, true},
        {"name of 0 bytes", [&](Buffer& b) { put(b, chunk(1) + 0x14, 0, 1); }, Listing::some, true},
        {"endless number", [&](Buffer& b) { for (size_t i = 0; i < 12; ++i) put(b, chunk(1) + 0x14 + i, 0xff, 1); }, Listing::some, true},
        {"free space leaves 8 bytes for an entry", [&](Buffer& b) { put(b, chunk(1) + 4, 0x200 - 0x14 - 8); }, Listing::some, true},
        {"free space cuts the numbers of an entry", [&](Buffer& b) { put(b, chunk(1) + 4, 0x200 - 0x14 - 30); }, Listing::some, true},
    };
    for (const auto& c : cases) {
        auto bytes = built.bytes;
        c.patch(bytes);
        auto book = openBytes(std::move(bytes));
        if (c.listing == Listing::none) {
            expect(!book.file.has_value() && !book.error.empty(), c.name + ": opens");
            continue;
        }
        expect(book.file.has_value(), c.name + ": " + book.error);
        const size_t count = book->entries().size();
        expect(c.listing != Listing::all || count == items.size(), c.name + ": all entries");
        expect(c.listing != Listing::some || (count > 0 && count < items.size()), c.name + ": some entries");
        if (c.listing != Listing::any) {
            expect(book->damaged() == c.damaged, c.name + ": damaged flag");
            for (const auto& entry : book->entries()) {   // nothing is invented
                const bool known = std::ranges::any_of(original, [&](const chm::Entry& o) {
                    return o.name == entry.name && o.offset == entry.offset && o.length == entry.length && o.section == entry.section;
                });
                expect(known, c.name + ": entry " + entry.name);
            }
        }
        for (const auto& entry : book->entries()) (void)readOf(book, entry, 1 << 20);
    }
}

EVE_TEST(chm_file_entry_cap) {
    std::vector<Item> items;
    items.reserve(200'050);
    for (size_t i = 0; i < 200'050; ++i) items.push_back({std::format("/f{}", i), {}, false, std::array<uint64_t, 3>{0, 0, 0}});
    Layout layout;
    layout.chunkSize = 0x4000;
    const auto built = build(items, layout);
    auto book = openBytes(built.bytes);
    expect(book.file.has_value(), book.error);
    CHECK(book->entries().size() == chm::kMaxEntries && book->damaged());
    CHECK(book->entries().back().name == std::format("/f{}", chm::kMaxEntries - 1));
}

EVE_TEST(chm_file_compressed_section_claims) {
    std::vector<Item> items = {{"/one.htm", words(30000, 1), true},
                               {"/two.htm", words(30000, 2), true},
                               {"/three.htm", words(30000, 3), true},
                               {"/readme.txt", words(100, 4), false}};
    Layout layout;
    layout.resetFrames = 1;
    const auto built = build(items, layout);
    const size_t control = static_cast<size_t>(built.at(kControlName)), table = static_cast<size_t>(built.at(kTableName));
    const auto offsets = frameOffsets(built, 3);
    CHECK(offsets[0] == 0 && offsets[1] > 0 && offsets[2] > offsets[1]);

    enum class Outcome { unusable, exact, prefix, last, any };   // reads of the compressed files: refused, correct, partial, the end lost, whatever
    struct Claim {
        std::string name;
        std::function<void(Buffer&)> patch;
        Outcome outcome;
    };
    const std::vector<Claim> claims = {
        {"no magic", [&](Buffer& b) { put(b, control + 4, 0); }, Outcome::unusable},
        {"control version 3", [&](Buffer& b) { put(b, control + 8, 3); }, Outcome::unusable},
        {"control version 0", [&](Buffer& b) { put(b, control + 8, 0); }, Outcome::unusable},
        {"window of 0", [&](Buffer& b) { put(b, control + 0x10, 0); }, Outcome::unusable},
        {"window of 96 KiB", [&](Buffer& b) { put(b, control + 0x10, 3); }, Outcome::unusable},
        {"window of 256 MiB", [&](Buffer& b) { put(b, control + 0x10, 0x2000); }, Outcome::unusable},
        {"window of 16 KiB in bytes", [&](Buffer& b) { put(b, control + 8, 1); put(b, control + 0xC, 0x8000); put(b, control + 0x10, 0x4000); }, Outcome::unusable},
        {"reset interval that is not a frame multiple",
         [&](Buffer& b) { put(b, control + 8, 1); put(b, control + 0xC, 0x8001); put(b, control + 0x10, 0x10000); }, Outcome::unusable},
        {"table entries of 3 bytes", [&](Buffer& b) { put(b, table + 8, 3); }, Outcome::unusable},
        {"table entries of 16 bytes", [&](Buffer& b) { put(b, table + 8, 16); }, Outcome::unusable},
        {"table header of 0x27 bytes", [&](Buffer& b) { put(b, table + 0xC, 0x27); }, Outcome::unusable},
        {"table header beyond the table", [&](Buffer& b) { put(b, table + 0xC, 0x100000); }, Outcome::unusable},
        {"blocks of 16 KiB", [&](Buffer& b) { put(b, table + 0x20, 0x4000, 8); }, Outcome::unusable},
        {"offset beyond the stream", [&](Buffer& b) { put(b, table + 0x28 + 8, 0xffffffffull, 8); }, Outcome::unusable},
        {"offsets going backwards", [&](Buffer& b) { put(b, table + 0x28 + 16, 1, 8); }, Outcome::unusable},
        {"a compressed length of 1 byte", [&](Buffer& b) { put(b, table + 0x18, 1, 8); }, Outcome::unusable},
        {"more blocks than entries", [&](Buffer& b) { put(b, table + 4, 0xffffffffu); }, Outcome::exact},
        {"no compressed length", [&](Buffer& b) { put(b, table + 0x18, 0, 8); }, Outcome::exact},
        {"an uncompressed length of 2^63", [&](Buffer& b) { put(b, table + 0x10, uint64_t(1) << 63, 8); }, Outcome::last},
        {"only the first block listed", [&](Buffer& b) { put(b, table + 4, 1); }, Outcome::prefix},
        {"a window that does not match the stream", [&](Buffer& b) { put(b, control + 0x10, 0x10); }, Outcome::any},
        {"an interval that does not match the stream", [&](Buffer& b) { put(b, control + 0xC, 2); }, Outcome::any},
        {"an uncompressed length of 0", [&](Buffer& b) { put(b, table + 0x10, 0, 8); }, Outcome::any},
    };
    for (const auto& c : claims) {
        auto bytes = built.bytes;
        c.patch(bytes);
        auto book = openBytes(std::move(bytes));
        expect(book.file.has_value(), c.name + ": " + book.error);
        CHECK(book->packing().present);
        expect(same(readOf(book, "/readme.txt").data, items[3].data), c.name + ": stored file");   // never affected
        for (size_t i = 0; i < 3; ++i) {
            const auto result = readOf(book, items[i].name);
            const auto context = c.name + ": " + items[i].name;
            switch (c.outcome) {
            case Outcome::unusable:
                expect(!book->packing().usable && !result.ok && mentions(result.error, "unsupported or damaged"), context);
                break;
            case Outcome::exact: expect(book->packing().usable && result.ok && result.complete && same(result.data, items[i].data), context); break;
            case Outcome::prefix: {
                // the first object lies in the first frame; the others need frames that the table does not list
                const bool first = i == 0;
                expect(first ? result.ok && result.complete && same(result.data, items[0].data) : !result.complete, context);
                if (result.ok) expect(same(result.data, Bytes(items[i].data).first(result.data.size())), context);
                break;
            }
            case Outcome::last: {
                // the length sets the size of the last frame: the stream holds less, so the object that ends there is cut
                const bool cut = i == 2;
                expect(book->packing().usable && (cut ? !result.complete : result.ok && result.complete && same(result.data, items[i].data)), context);
                if (result.ok) expect(same(result.data, Bytes(items[i].data).first(result.data.size())), context);
                break;
            }
            case Outcome::any: break;
            }
        }
    }
}

EVE_TEST(chm_file_random_access_survives_damage) {
    // the decoder restarts every frame: damage in one frame cannot reach objects that lie in other frames
    std::vector<Item> items = {{"/a.htm", words(40000, 1), true},      // frames 0 and 1
                               {"/b.htm", words(25536, 2), true},      // frame 1
                               {"/c.htm", words(30000, 3), true},      // frame 2
                               {"/d.htm", words(30000, 4), true}};     // frames 2 and 3
    const std::vector<std::pair<size_t, size_t>> frames = {{0, 1}, {1, 1}, {2, 2}, {2, 3}};
    Layout layout;
    layout.resetFrames = 1;
    const auto built = build(items, layout);
    const auto offsets = frameOffsets(built, 4);
    const size_t packed = static_cast<size_t>(built.at(kContentName));

    std::mt19937 random(11);
    for (const size_t damaged : {size_t(0), size_t(2)}) {
        const size_t begin = packed + static_cast<size_t>(offsets[damaged]), end = packed + static_cast<size_t>(offsets[damaged + 1]);
        CHECK(end > begin + 16);
        for (int round = 0; round < 8; ++round) {
            auto bytes = built.bytes;
            for (int k = 0; k < 1 + round % 4; ++k) bytes.at(begin + random() % (end - begin)) = static_cast<std::byte>(random());
            auto book = openBytes(std::move(bytes));
            expect(book.file.has_value(), book.error);
            for (size_t i = 0; i < items.size(); ++i) {
                const auto result = readOf(book, items[i].name);   // may fail or differ when it uses the damaged frame
                const bool affected = frames[i].first <= damaged && damaged <= frames[i].second;
                const auto context = std::format("frame {} round {} {}", damaged, round, items[i].name);
                if (!affected) expect(result.ok && result.complete && same(result.data, items[i].data), context);
                else if (result.ok && result.complete) expect(result.data.size() == items[i].data.size(), context);
            }
        }
    }
}

EVE_TEST(chm_file_cut_files_yield_prefixes) {
    std::vector<Item> items = sampleItems();
    items.resize(8);   // the compressed files of the sample without the non-ASCII ones
    Layout layout;
    layout.resetFrames = 1;
    const auto built = build(items, layout);
    std::map<std::string, const Buffer*> truth;
    for (const auto& item : items) truth[item.name] = &item.data;

    for (size_t part = 0; part <= 16; ++part) {
        auto bytes = built.bytes;
        bytes.resize(bytes.size() * part / 16);
        auto book = openBytes(std::move(bytes));
        if (!book.file) continue;
        for (const auto& entry : book->entries()) {
            const auto found = truth.find(entry.name);
            if (found == truth.end() || entry.name.ends_with('/')) continue;
            const auto result = readOf(book, entry);
            const auto context = std::format("cut at {}/16: {}", part, entry.name);
            if (!result.ok) continue;
            expect(same(result.data, Bytes(*found->second).first(result.data.size())), context);   // never something else than the start
            if (result.complete) expect(result.data.size() == found->second->size(), context);
        }
    }
}

EVE_TEST(chm_file_decoding_limits) {
    using Claim = std::array<uint64_t, 3>;
    // 800 frames in intervals of two: a read that asks for all of them gets the 768 the reader allows itself
    {
        const auto section = repeated(2, 400);
        Layout layout;
        layout.resetFrames = 2;
        layout.prebuilt = &section;
        layout.prebuiltLength = 800 * kFrame;
        const auto built = build({{"/big.bin", {}, true, Claim{1, 0, 800 * kFrame}}, {"/small.bin", {}, true, Claim{1, 0, 100}}}, layout);
        auto book = openBytes(built.bytes);
        expect(book.file.has_value() && book->packing().usable && book->packing().length == 800 * kFrame, book.error);
        const auto big = readOf(book, "/big.bin");
        CHECK(big.ok && !big.complete && big.data.size() == chm::kMaxFrames * kFrame && allX(big.data));
        // what this File has decoded counts for all its reads
        const auto little = readOf(book, "/small.bin");
        CHECK(!little.ok && mentions(little.error, "damaged"));
        auto fresh = openBytes(built.bytes);
        const auto again = readOf(fresh, "/small.bin");
        CHECK(again.ok && again.complete && again.data.size() == 100 && allX(again.data));
    }
    // a stream that is never reset has to be decoded from its start: early objects are cheap, those behind 768 frames out of reach
    {
        Plan plan;
        plan.translate = false;
        Section section;
        section.data = writeStream(xBlocks(800), plan, &section.table);
        CHECK(section.table.size() == 800);
        Layout layout;
        layout.resetFrames = 0;
        layout.prebuilt = &section;
        layout.prebuiltLength = 800 * kFrame;
        const auto built = build({{"/early.bin", {}, true, Claim{1, 0, 100}},
                                  {"/middle.bin", {}, true, Claim{1, 100 * kFrame + 5, 1000}},
                                  {"/late.bin", {}, true, Claim{1, 799 * kFrame, 1000}}},
                                 layout);
        auto book = openBytes(built.bytes);
        expect(book.file.has_value() && book->packing().usable && book->packing().resetFrames == 0, book.error);
        for (const auto name : {"/early.bin", "/middle.bin"}) {
            const auto result = readOf(book, name);
            expect(result.ok && result.complete && allX(result.data), name);
        }
        const auto late = readOf(book, "/late.bin");
        CHECK(!late.ok && mentions(late.error, "damaged"));
    }
}

EVE_TEST(chm_file_deadlines) {
    const auto built = build(sampleItems());
    // a deadline that has passed leaves nothing to list
    {
        auto book = openBytes(built.bytes, chm::Clock::now() - std::chrono::seconds(1));
        CHECK(!book.file.has_value() && mentions(book.error, "empty or damaged"));
    }
    // one that passes later stops the decoding, not the reading of stored objects
    {
        auto book = openBytes(built.bytes, chm::Clock::now() + std::chrono::milliseconds(700));
        expect(book.file.has_value(), book.error);
        CHECK(readOf(book, "/index.htm").ok);
        std::this_thread::sleep_for(std::chrono::milliseconds(750));
        CHECK(readOf(book, "/readme.txt").complete);
        const auto late = readOf(book, "/topics/One.htm");
        CHECK(!late.ok && mentions(late.error, "damaged"));
    }
}

EVE_TEST(chm_file_probe_header) {
    const auto v3 = build({{"/a.htm", buffer("a"), false}});
    Layout old;
    old.version = 2;
    const auto v2 = build({{"/a.htm", buffer("a"), false}}, old);
    CHECK(chm::looksLikeChm(v3.bytes) && chm::looksLikeChm(v2.bytes));
    CHECK(chm::looksLikeChm(Bytes(v3.bytes).first(0x58)));   // only the header is looked at
    CHECK(!chm::looksLikeChm(Bytes(v3.bytes).first(0x57)) && !chm::looksLikeChm({}));

    const auto changed = [&](const Buffer& base, size_t at, uint64_t value) {
        auto bytes = base;
        put(bytes, at, value);
        return chm::looksLikeChm(bytes);
    };
    CHECK(!changed(v3.bytes, 0, 0x47475449));          // "ITGG"
    CHECK(!changed(v3.bytes, 4, 1) && !changed(v3.bytes, 4, 4) && !changed(v2.bytes, 4, 0));
    CHECK(!changed(v2.bytes, 8, 0x57) && changed(v2.bytes, 8, 0x58) && changed(v2.bytes, 8, 0x100) && !changed(v2.bytes, 8, 0x101));
    CHECK(!changed(v3.bytes, 8, 0x5f) && changed(v3.bytes, 8, 0x60) && changed(v3.bytes, 8, 0x100) && !changed(v3.bytes, 8, 0x101));

    CHECK(chm::iequals("/Index.HTM", "/index.htm") && !chm::iequals("/index.htm", "/index.htm2") && !chm::iequals("/a", "/b"));
    CHECK(!chm::iequals("\xC3\x89", "\xC3\xA9"));   // only ASCII letters fold: "É" and "é" are different names
}
