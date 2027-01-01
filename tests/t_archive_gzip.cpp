#include "t_archive_fixtures.h"

// gzip listings: tar.gz/.tgz trees, single-file .gz, multi-member streams, truncated and corrupt input, and the
// work budget that keeps a decompression bomb from stalling Explorer.
namespace {
using namespace tests;
using namespace tests::fx;

// docs/readme.txt (5 bytes), docs/img/a.png (700), src/main.cpp (14) and an empty folder.
Buffer sampleTar() {
    return tarArchive({{"docs/", "", '5'},
                       {"docs/readme.txt", "hello"},
                       {"docs/img/a.png", noise(700)},
                       {"src/main.cpp", "int main() {}\n"},
                       {"empty/", "", '5'}});
}
const Paths kSampleTree{L"docs/", L"docs/readme.txt", L"docs/img/", L"docs/img/a.png",
                        L"src/",  L"src/main.cpp",     L"empty/"};

// `count` files of `size` incompressible bytes each: the archive stays large after compression.
Buffer bigTar(size_t count, size_t size) {
    Buffer out;
    for (size_t i = 0; i < count; ++i) {
        pushData(out, tarBlock(std::format("data/file{:03}.bin", i), size, '0'));
        pushText(out, noise(size, static_cast<uint32_t>(i + 1)));
        out.resize((out.size() + 511) / 512 * 512);
    }
    out.resize(out.size() + 1024);
    return out;
}

Buffer flatTar(size_t count) {
    Buffer out;
    for (size_t i = 0; i < count; ++i) pushData(out, tarBlock(std::format("f{:05}.txt", i), 0, '0'));
    out.resize(out.size() + 1024);
    return out;
}

// 16 MiB of zeros in one member: about 16 KB packed.
const Buffer& zeroMember() {
    static const Buffer member = gzMember(Buffer(16 * MiB));
    return member;
}
Buffer zeroBomb(size_t members) {
    Buffer out;
    for (size_t i = 0; i < members; ++i) pushData(out, zeroMember());
    return out;
}
}

EVE_TEST(archive_gzip_tar_inside_gz_tgz_and_tar_extensions) {
    const auto packed = gzMember(sampleTar(), {.name = "backup.tar", .mtime = 1700000000});
    const auto direct = list(arc::listGzip, packed);
    CHECK(direct.format == L"TAR.GZ");
    CHECK(paths(direct) == kSampleTree);
    CHECK(direct.files == 3 && direct.folders == 4 && direct.bytes == 5 + 700 + 14);
    CHECK(direct.note.empty());   // the stored time only describes single-file streams

    for (const char* ext : {".gz", ".tgz", ".tar"}) {
        auto doc = openEnglish(ext, packed);
        CHECK(doc.handler == &archiveList());
        const auto& listing = listingOf(doc);
        CHECK(listing.format == L"TAR.GZ" && paths(listing) == kSampleTree);
        const auto page = pageOf(doc, 320);
        validate(page.bitmap, 320);
        CHECK(page.total == 0 && page.visible == 7 && shows(page.bitmap, kFileGlyph));
    }

    // Whatever the member boundaries, the tar reader sees one continuous stream.
    const Buffer tar = sampleTar();
    for (const size_t cut : {size_t{1}, size_t{100}, size_t{511}, size_t{512}, size_t{513}, size_t{700}, tar.size() - 1}) {
        const Bytes whole = tar;
        auto split = gzMember(whole.first(cut));
        pushData(split, gzMember(whole.subspan(cut)));
        const auto listing = list(arc::listGzip, split);
        CHECK(listing.format == L"TAR.GZ" && paths(listing) == kSampleTree && listing.note.empty());
    }

    // Padding after the last member (tape blocking) is not an error.
    auto padded = packed;
    padded.resize(padded.size() + 64);
    CHECK(paths(list(arc::listGzip, padded)) == kSampleTree);
}

EVE_TEST(archive_gzip_single_file_named_from_the_header) {
    const std::string text(2000, 't');
    const auto one = list(arc::listGzip, gzMember(text, {.name = "notes/report.txt"}));
    CHECK(one.format == L"GZIP" && paths(one) == Paths{L"report.txt"});
    CHECK(one.files == 1 && one.folders == 0 && one.bytes == text.size() && one.note.empty());

    CHECK(paths(list(arc::listGzip, gzMember(text))) == Paths{L"data"});
    CHECK(paths(list(arc::listGzip, gzMember(text, {.name = "C:\\temp\\old.txt"}))) == Paths{L"old.txt"});
    CHECK(paths(list(arc::listGzip, gzMember(text, {.name = "caf\xe9.txt"}))) == Paths{L"caf\u00e9.txt"});
    CHECK(paths(list(arc::listGzip, gzMember(text, {.name = "caf\xc3\xa9.txt"}))) == Paths{L"caf\u00e9.txt"});
    const Gz decorated{.name = "x.bin", .comment = "made by a test", .extra = std::string(10, 'e'), .headerCrc = true};
    CHECK(paths(list(arc::listGzip, gzMember(text, decorated))) == Paths{L"x.bin"});
    const std::string longName(5000, 'n');   // the header is read in growing windows
    CHECK(paths(list(arc::listGzip, gzMember(text, {.name = longName + ".txt"}))) ==
          Paths{std::wstring(5000, L'n') + L".txt"});

    const auto empty = list(arc::listGzip, gzMember(std::string_view{}));
    CHECK(empty.files == 1 && empty.bytes == 0 && paths(empty) == Paths{L"data"});

    const auto stamped = list(arc::listGzip, gzMember(text, {.name = "a.txt", .mtime = 1700000000}));
    CHECK(stamped.note == L"Stored modification time: 2023-11-14 22:13 UTC");

    // Through the handler: properties, note line and one file row in the preview.
    auto doc = openEnglish(".gz", gzMember(text, {.name = "notes/report.txt", .mtime = 1700000000}));
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.files == 1 && properties.folders == 0 && properties.bytes == text.size());
    CHECK(hasDetail(properties, L"Format", L"GZIP"));
    CHECK(hasDetail(properties, L"Note", L"Stored modification time: 2023-11-14 22:13 UTC"));
    const auto page = pageOf(doc, 320);
    validate(page.bitmap, 320);
    CHECK(page.total == 0 && page.visible == 1 && shows(page.bitmap, kFileGlyph));
    auto french = openFrench(".tgz", gzMember(text, {.name = "a.txt", .mtime = 1700000000}));
    CHECK(hasDetail(take(french.handler->read_properties(french)), L"Remarque",
                    L"Date de modification enregistrée: 2023-11-14 22:13 UTC"));
}

EVE_TEST(archive_gzip_multi_member_streams) {
    const std::string first = "first part, ", second = "second part";
    auto pair = gzMember(first, {.name = "joined.txt"});
    pushData(pair, gzMember(second, {.name = "ignored.txt"}));
    const auto joined = list(arc::listGzip, pair);
    CHECK(paths(joined) == Paths{L"joined.txt"} && joined.bytes == first.size() + second.size());
    CHECK(joined.note.empty());

    // Members larger than the 64 KiB read chunks: the end of each deflate stream must be located exactly.
    Buffer noisy;
    for (uint32_t i = 0; i < 5; ++i) pushData(noisy, gzMember(noise(50000, i + 1), {.name = "blob.bin"}));
    const auto blob = list(arc::listGzip, noisy);
    CHECK(paths(blob) == Paths{L"blob.bin"} && blob.bytes == 5 * 50000 && blob.note.empty());

    const auto bomb = zeroBomb(16);
    CHECK(bomb.size() < 512 * 1024);
    const auto zeros = list(arc::listGzip, bomb);
    CHECK(zeros.bytes == 256 * MiB && zeros.note.empty());   // 16 members, each checked for its own end

    // Junk after the last member is ignored.
    auto junk = pair;
    pushText(junk, "not a gzip member");
    CHECK(list(arc::listGzip, junk).bytes == first.size() + second.size());

    // A damaged second member keeps what the first one gave.
    auto damaged = gzMember(first, {.name = "joined.txt"});
    auto tail = gzMember(second);
    tail[10] = std::byte{0xff};
    pushData(damaged, tail);
    const auto partial = list(arc::listGzip, damaged);
    CHECK(paths(partial) == Paths{L"joined.txt"} && partial.bytes == first.size());
    CHECK(noted(partial, L"Partial listing: damaged or truncated"));
}

EVE_TEST(archive_gzip_truncated_streams_list_what_was_read) {
    // A tar.gz cut at 60%: the entries decoded so far are listed and the note says the rest is missing.
    const auto whole = gzMember(bigTar(40, 20000));
    const Buffer cut(whole.begin(), whole.begin() + static_cast<ptrdiff_t>(whole.size() * 6 / 10));
    const auto tarPart = list(arc::listGzip, cut);
    CHECK(tarPart.format == L"TAR.GZ" && tarPart.files >= 15 && tarPart.files <= 30);
    CHECK(noted(tarPart, L"Partial listing: damaged or truncated"));

    // The same with a plain file: the size is what could be decoded.
    const auto plain = gzMember(noise(100000), {.name = "blob.bin"});
    const auto half = list(arc::listGzip, Buffer(plain.begin(), plain.begin() + static_cast<ptrdiff_t>(plain.size() / 2)));
    CHECK(paths(half) == Paths{L"blob.bin"} && half.bytes > 20000 && half.bytes < 100000);
    CHECK(noted(half, L"Partial listing: damaged or truncated"));

    // The trailer alone is missing: all the data is there, but the stream is incomplete.
    const std::string text(3000, 't');
    const auto complete = gzMember(text, {.name = "t.txt"});
    for (const size_t missing : {size_t{8}, size_t{5}, size_t{1}}) {
        const auto noTrailer = list(arc::listGzip, Buffer(complete.begin(), complete.end() - static_cast<ptrdiff_t>(missing)));
        CHECK(noTrailer.bytes == text.size() && noted(noTrailer, L"Partial listing: damaged or truncated"));
    }
    // A tar that reached its end marker is complete even when the gzip trailer is gone.
    const auto packedTar = gzMember(sampleTar());
    CHECK(list(arc::listGzip, Buffer(packedTar.begin(), packedTar.end() - 8)).note.empty());

    // Nothing usable before the cut.
    const auto nameless = gzMember(text);
    CHECK(failure(tryList(arc::listGzip, Buffer(nameless.begin(), nameless.begin() + 10))) == "Corrupt compressed data");
    const auto named = gzMember(text, {.name = "long_file_name.txt"});
    CHECK(failure(tryList(arc::listGzip, Buffer(named.begin(), named.begin() + 15))) == "Invalid gzip header");
    CHECK(failure(tryList(arc::listGzip, Buffer(named.begin(), named.begin() + 5))) == "Invalid gzip header");
}

EVE_TEST(archive_gzip_corrupt_streams) {
    const std::string text(2000, 'x');
    const auto good = gzMember(text);

    auto badBlock = good;
    badBlock[10] = std::byte{0xff};   // reserved deflate block type
    CHECK(failure(tryList(arc::listGzip, badBlock)) == "Corrupt compressed data");

    auto reserved = good;
    reserved[3] |= std::byte{0x20};
    CHECK(arc::looksLikeGzip(reserved) && failure(tryList(arc::listGzip, reserved)) == "Reserved gzip flags");

    auto otherMethod = good;
    otherMethod[2] = std::byte{7};
    CHECK(!arc::looksLikeGzip(otherMethod) && failure(tryList(arc::listGzip, otherMethod)) == "Invalid gzip header");
    CHECK(!tryOpen(".gz", otherMethod));

    auto hugeExtra = gzMember(text, {.extra = "ab"});
    put(hugeExtra, 10, 60000, 2);   // the extra field claims more than the file holds
    CHECK(failure(tryList(arc::listGzip, hugeExtra)) == "Invalid gzip header");
    CHECK(failure(tryList(arc::listGzip, gzMember(text, {.name = std::string(300000, 'n')}))) == "Invalid gzip header");

    // The listing never verifies the CRC: a wrong trailer changes nothing.
    auto wrongCrc = good;
    put(wrongCrc, wrongCrc.size() - 8, 0xdeadbeef);
    CHECK(list(arc::listGzip, wrongCrc).bytes == text.size() && list(arc::listGzip, wrongCrc).note.empty());

    // Not a gzip file at all, and a tar under a .gz name.
    CHECK(failure(tryList(arc::listGzip, Buffer(200, std::byte{'z'}))) == "Invalid gzip header");
    CHECK(!tryOpen(".gz", tarArchive({{"a.txt", "1"}})) && !tryOpen(".tgz", buffer("plain text, no magic at all")));
}

EVE_TEST(archive_gzip_tar_partial_listings) {
    // The inflated-bytes budget stops a big tar.gz after a few entries.
    const auto big = gzMember(bigTar(40, 20000));
    const auto capped = list(arc::listGzip, big, Limits{.inflated = 100 * 1024});
    CHECK(capped.format == L"TAR.GZ" && capped.files >= 3 && capped.files < 40);
    CHECK(noted(capped, L"Partial listing: scan limit reached"));

    // A terabyte-scale entry is listed from its header; the scan budget ends the walk over its content.
    auto first = tarBlock("huge.bin", 1024 * MiB, '0');
    first.resize(16 * MiB);
    auto stream = gzMember(first);
    for (int i = 0; i < 63; ++i) pushData(stream, zeroMember());
    const auto started = now();
    const auto huge = list(arc::listGzip, stream);
    CHECK(now() - started < 30s);
    CHECK(huge.format == L"TAR.GZ" && paths(huge) == Paths{L"huge.bin"} && huge.bytes == 1024 * MiB);
    CHECK(noted(huge, L"Partial listing: scan limit reached"));

    // The entry cap.
    const auto crowded = list(arc::listGzip, gzMember(flatTar(1000)), Limits{.entries = 10});
    CHECK(crowded.files == 10 && noted(crowded, L"Partial listing: too many entries"));

    // A damaged header in the middle of the tar.
    auto broken = tarArchive({{"a.txt", "1"}, {"b.txt", "22"}}, false);
    pushData(broken, Buffer(512, std::byte{0x55}));
    const auto damaged = list(arc::listGzip, gzMember(broken));
    CHECK(damaged.files == 2 && noted(damaged, L"Partial listing: damaged or truncated"));

    // A data file that merely looks like noise is still a plain file.
    CHECK(paths(list(arc::listGzip, gzMember(Buffer(1024, std::byte{0x55})))) == Paths{L"data"});
}

EVE_TEST(archive_gzip_scan_budget_and_untrusted_isize) {
    // 256 MiB of zeros in 16 members: the inflated-bytes budget ends the scan, and the note says the size is a minimum.
    const auto bomb = zeroBomb(16);
    const auto capped = list(arc::listGzip, bomb, Limits{.inflated = 64 * MiB});
    CHECK(noted(capped, L"Size shown is a minimum"));
    CHECK(capped.bytes >= 64 * MiB && capped.bytes < 65 * MiB);

    // A gigabyte with the default budget (512 MiB, 2 s): bounded in time, flagged as a minimum.
    const auto gigabyte = zeroBomb(64);
    auto started = now();
    const auto limited = list(arc::listGzip, gigabyte);
    CHECK(now() - started < 20s);
    CHECK(noted(limited, L"Size shown is a minimum") && limited.bytes >= 16 * MiB && limited.bytes <= 1024 * MiB);

    // The wall-clock budget alone.
    started = now();
    const auto rushed = list(arc::listGzip, gigabyte, Limits{.time = 100ms});
    CHECK(now() - started < 10s);
    CHECK(noted(rushed, L"Size shown is a minimum") && rushed.bytes >= 16 * MiB && rushed.bytes < 1024 * MiB);

    // The I/O budget: the decoded part is shorter than the file, so the size comes from the stored ISIZE.
    const auto rough = gzMember(noise(1000000));
    const auto fetched = list(arc::listGzip, rough, Limits{.fetched = 128 * 1024});
    CHECK(noted(fetched, L"Size shown is a minimum") && fetched.bytes == 1000000);

    // ISIZE is a hint for that note only: it never sizes a buffer nor overrides what was decoded.
    auto lying = gzMember(std::string_view{"hello"});
    put(lying, lying.size() - 4, 0xffffffff);
    const auto small5 = list(arc::listGzip, lying);
    CHECK(small5.bytes == 5 && small5.note.empty());
    put(lying, lying.size() - 4, 0);
    CHECK(list(arc::listGzip, lying).bytes == 5);

    // Through the handler, one file row of 64 MiB.
    auto member = gzMember(Buffer(16 * MiB), {.name = "disk.img"});
    for (int i = 0; i < 3; ++i) pushData(member, zeroMember());
    auto doc = openEnglish(".gz", member);
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.files == 1 && properties.bytes == 64 * MiB);
    CHECK(paths(listingOf(doc)) == Paths{L"disk.img"});
}
