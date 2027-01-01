#include "harness.h"
#include "tar.h"
#include <set>

namespace {
using namespace tests;
using namespace eve;

void collect(const archive::Node& node, const std::wstring& prefix, std::set<std::wstring>& out) {
    for (const auto& [name, kid] : node.kids) {
        const auto path = prefix + name + (kid->folder ? L"/" : L"");
        out.insert(path);
        collect(*kid, path, out);
    }
}
std::set<std::wstring> paths(const archive::Listing& listing) {
    std::set<std::wstring> out;
    collect(listing.root, L"", out);
    return out;
}
archive::Listing list(const Buffer& tar) {
    archive::Listing listing;
    auto stream = take(IByteStream::fromMemory(tar));
    take(archive::listTar(listing, *stream));
    return listing;
}
// Counts the bytes actually requested, to prove that file contents are skipped rather than read.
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
// Recomputes the checksum of the header at the start of `block` after one of its fields was patched.
void reseal(Buffer& block) {
    unsigned sum = 0;
    for (size_t i = 0; i < 512; ++i) sum += i >= 148 && i < 156 ? unsigned(' ') : std::to_integer<unsigned>(block[i]);
    const auto digits = std::format("{:06o}", sum);
    for (size_t i = 0; i < 6; ++i) block[148 + i] = static_cast<std::byte>(digits[i]);
    block[154] = std::byte{0};
    block[155] = std::byte{' '};
}
void append(Buffer& out, const Buffer& part) { out.insert(out.end(), part.begin(), part.end()); }
Buffer padded(std::string_view data) {
    auto out = buffer(data);
    out.resize((out.size() + 511) / 512 * 512);
    return out;
}
std::string paxRecord(std::string_view key, std::string_view value) {
    const auto body = std::format(" {}={}\n", key, value);
    auto length = body.size() + 1;
    while (std::to_string(length).size() + body.size() != length) ++length;   // the length counts its own digits
    return std::to_string(length) + body;
}
}

EVE_TEST(tar_lists_a_folder_tree) {
    const auto tar = tarArchive({{"src/", "", '5'}, {"src/main.cpp", "int main(){}"}, {"src/util/a.h", "#pragma"},
                                 {"README.md", "hello"}});
    const auto listing = list(tar);
    CHECK(listing.files == 3 && listing.folders == 2);
    CHECK(listing.bytes == 12 + 7 + 5);
    CHECK((paths(listing) == std::set<std::wstring>{L"src/", L"src/main.cpp", L"src/util/", L"src/util/a.h", L"README.md"}));
    CHECK(listing.format == L"TAR");
}
EVE_TEST(tar_long_names_gnu_and_pax) {
    const std::string longName = "deep/" + std::string(60, 'd') + "/" + std::string(70, 'f') + ".txt";
    const auto tar = tarArchive({{longName, "x"},
                                 {"accents/é à ü.txt", "y", '0', TarItem::Long::pax},
                                 {"short.txt", "z"}});
    const auto listing = list(tar);
    const auto all = paths(listing);
    CHECK(all.contains(L"deep/" + std::wstring(60, L'd') + L"/" + std::wstring(70, L'f') + L".txt"));
    CHECK(all.contains(L"accents/é à ü.txt"));
    CHECK(all.contains(L"short.txt"));
    CHECK(listing.files == 3);
}
EVE_TEST(tar_result_does_not_depend_on_chunk_size) {
    const auto tar = tarArchive({{"a/", "", '5'}, {"a/b.txt", std::string(1300, 'b')}, {"c.bin", std::string(512, 'c')},
                                 {std::string(120, 'n') + ".md", "n"}});
    const auto expected = paths(list(tar));
    for (const size_t chunk : {size_t(1), size_t(7), size_t(511), size_t(512), size_t(513), size_t(4096)}) {
        archive::Listing listing;
        archive::TarReader reader(listing);
        for (size_t at = 0; at < tar.size() && !reader.finished(); at += chunk)
            (void)reader.feed(Bytes(tar).subspan(at, std::min(chunk, tar.size() - at)));
        CHECK(reader.finished() && !reader.damaged());
        CHECK(paths(listing) == expected);
        CHECK(listing.files == 3 && listing.bytes == 1300 + 512 + 1);
    }
}
EVE_TEST(tar_skips_file_contents_when_seekable) {
    const std::string big(6 * MiB, 'x');
    const auto tar = tarArchive({{"big.bin", big}, {"dir/", "", '5'}, {"dir/small.txt", "tiny"}, {"big2.bin", big}});
    CountingStream stream(tar);
    archive::Listing listing;
    take(archive::listTar(listing, stream));
    CHECK(listing.files == 3 && listing.folders == 1);
    CHECK(listing.bytes == 2 * big.size() + 4);
    CHECK(stream.requested < 8 * 512);
}
EVE_TEST(tar_directory_with_trailing_slash_and_links) {
    // Old writers mark folders with a trailing slash; links and devices carry no data even with a bogus size.
    auto tar = tarArchive({{"old/", "", '0'}, {"link", "", '2'}, {"real.txt", "12345"}});
    const auto listing = list(tar);
    CHECK(listing.folders == 1 && listing.files == 2);
    CHECK(listing.bytes == 5);
}
EVE_TEST(tar_solaris_extended_header_renames_the_next_entry) {
    const auto pax = paxRecord("path", "solaris/renamed.txt");
    Buffer tar;
    append(tar, tarBlock("tmp/PaxHeaders.9/plain.txt", pax.size(), 'X'));
    append(tar, padded(pax));
    append(tar, tarBlock("plain.txt", 4, '0'));
    append(tar, padded("data"));
    append(tar, Buffer(1024));
    const auto listing = list(tar);
    CHECK((paths(listing) == std::set<std::wstring>{L"solaris/", L"solaris/renamed.txt"}));
    CHECK(listing.files == 1 && listing.bytes == 4);
}
EVE_TEST(tar_gnu_sparse_extension_blocks_and_real_names) {
    Buffer tar;
    // Old GNU sparse entry: two extension blocks sit between the header and its 1 KiB of stored content.
    auto sparse = tarBlock("holes.bin", 1024, 'S');
    sparse[482] = std::byte{1};
    std::memcpy(sparse.data() + 483, "00000200000", 11);   // real size: 64 KiB
    reseal(sparse);
    append(tar, sparse);
    Buffer extension(512);
    extension[504] = std::byte{1};
    append(tar, extension);
    extension[504] = std::byte{0};
    append(tar, extension);
    append(tar, padded(std::string(1024, 's')));
    // pax sparse entry: the real name is in GNU.sparse.name, the header only carries GNUSparseFile.<pid>/...
    const auto pax = paxRecord("path", "GNUSparseFile.7/named.bin") + paxRecord("GNU.sparse.name", "real/named.bin") +
                     paxRecord("GNU.sparse.realsize", "5000");
    append(tar, tarBlock("PaxHeaders/named.bin", pax.size(), 'x'));
    append(tar, padded(pax));
    append(tar, tarBlock("GNUSparseFile.7/named.bin", 512, '0'));
    append(tar, padded(std::string(512, 'n')));
    append(tar, tarBlock("after.txt", 5, '0'));
    append(tar, padded("after"));
    append(tar, Buffer(1024));

    const std::set<std::wstring> expected{L"holes.bin", L"real/", L"real/named.bin", L"after.txt"};
    const auto seekable = list(tar);
    CHECK(paths(seekable) == expected);
    CHECK(seekable.files == 3 && seekable.bytes == 65536 + 5000 + 5);
    for (const size_t chunk : {size_t(1), size_t(100), size_t(512), size_t(4096)}) {
        archive::Listing streamed;
        archive::TarReader reader(streamed);
        for (size_t at = 0; at < tar.size() && !reader.finished(); at += chunk)
            (void)reader.feed(Bytes(tar).subspan(at, std::min(chunk, tar.size() - at)));
        CHECK(reader.finished() && !reader.damaged());
        CHECK(paths(streamed) == expected && streamed.bytes == seekable.bytes);
    }

    // A chain of extension blocks that never ends is cut off instead of being followed forever.
    archive::Listing endless;
    archive::TarReader reader(endless);
    (void)reader.feed(sparse);
    extension[504] = std::byte{1};
    for (int i = 0; i < 70000 && !reader.finished(); ++i) (void)reader.feed(extension);
    CHECK(reader.finished() && reader.damaged() && endless.files == 1);
}
EVE_TEST(tar_rejects_garbage_and_accepts_truncation) {
    const auto tar = tarArchive({{"a.txt", std::string(2000, 'a')}, {"b.txt", "bb"}, {"c.txt", "cc"}});
    CHECK(archive::TarReader::looksLikeHeader(tar));
    CHECK(!archive::TarReader::looksLikeHeader(buffer("not a tar")));
    CHECK(!archive::TarReader::looksLikeHeader(Buffer(512)));

    archive::Listing garbage;
    Buffer noise(4096);
    for (size_t i = 0; i < noise.size(); ++i) noise[i] = static_cast<std::byte>(i * 37 + 11);
    auto stream = take(IByteStream::fromMemory(noise));
    CHECK(!archive::listTar(garbage, *stream));

    // Cut in the middle of the first file's content: the listing keeps what it could read.
    const auto listing = list(Buffer(tar.begin(), tar.begin() + 1024));
    CHECK(listing.files == 1);
    // Cut in the middle of a header block: only the complete entries count; with the whole header there, it counts.
    CHECK(list(Buffer(tar.begin(), tar.begin() + 2560 + 100)).files == 1);
    CHECK(list(Buffer(tar.begin(), tar.begin() + 2560 + 512)).files == 2);
}
EVE_TEST(tar_sizes_are_bounded) {
    // A base-256 size of 2^30 is accepted and simply skipped (the stream ends long before that).
    auto tar = tarArchive({{"a.txt", "a"}});
    tar[124] = std::byte{0x80};
    for (size_t i = 125; i < 136; ++i) tar[i] = std::byte{0};
    tar[132] = std::byte{0x40};
    reseal(tar);
    const auto listing = list(tar);
    CHECK(listing.files == 1 && listing.bytes == (uint64_t(1) << 30));

    // A size far beyond 2^62 is refused as a damaged header.
    tar[125] = std::byte{0x7f};
    reseal(tar);
    archive::Listing bad;
    auto stream = take(IByteStream::fromMemory(tar));
    CHECK(!archive::listTar(bad, *stream));
}
EVE_TEST(tar_entry_budget_stops_the_reader) {
    const auto tar = tarArchive({{"1", "a"}, {"2", "b"}, {"3", "c"}, {"4", "d"}, {"5", "e"}});
    archive::Listing listing;
    archive::TarReader reader(listing, 3);
    (void)reader.feed(tar);
    CHECK(reader.finished() && !reader.damaged() && reader.entries() == 3 && listing.files == 3);
}
EVE_TEST(tar_survives_random_damage) {
    const auto tar = tarArchive({{"a/", "", '5'}, {"a/x.txt", std::string(700, 'x')}, {std::string(130, 'L') + ".c", "c"},
                                 {"ü/pax.txt", "p", '0', TarItem::Long::pax}});
    std::mt19937 rng(5);
    for (int round = 0; round < 400; ++round) {
        auto damaged = tar;
        for (auto n = 1 + rng() % 6; n--;) damaged[rng() % damaged.size()] = static_cast<std::byte>(rng());
        if (round % 3 == 0) damaged.resize(rng() % damaged.size() + 1);
        archive::Listing listing;
        archive::TarReader reader(listing);
        const auto start = std::chrono::steady_clock::now();
        for (size_t at = 0; at < damaged.size() && !reader.finished();) {
            const auto n = std::min<size_t>(1 + rng() % 900, damaged.size() - at);
            (void)reader.feed(Bytes(damaged).subspan(at, n));
            at += n;
        }
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    }
}
