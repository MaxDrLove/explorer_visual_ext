#include "t_archive_disc.h"
#include <atomic>

// Hostile and broken archives of every kind: sweeps over truncations and damaged header bytes, declared sizes that must
// not be believed, work budgets, I/O errors, and the guarantee that scrolling never reads the archive again.
namespace {
using namespace tests;
using namespace tests::fx;

using Shared = std::shared_ptr<IByteStream>;
using Run = std::function<Result<archive::Listing>(Shared)>;
Run through(Lister lister) {
    return [lister](Shared stream) { return tryList(lister, *stream); };
}
Run throughZip() {
    return [](Shared stream) -> Result<archive::Listing> {
        archive::Listing listing;
        if (auto done = arc::listZip(listing, std::move(stream), english()); !done) return std::unexpected(done.error());
        return listing;
    };
}
Result<archive::Listing> listBytes(const Run& run, const Buffer& data) {
    auto stream = IByteStream::fromMemory(data);
    if (!stream) return std::unexpected(stream.error());
    return run(*stream);
}

// Whatever a reader was fed, the listing it hands to the renderer is consistent.
void wellFormed(const archive::Listing& listing) {
    size_t count = 0;
    std::function<void(const archive::Node&)> walk = [&](const archive::Node& node) {
        for (const auto& [name, kid] : node.kids) {
            ++count;
            CHECK(!name.empty() && name == kid->name);
            CHECK(std::ranges::none_of(name, [](wchar_t c) { return c < L' '; }));
            CHECK(kid->folder || kid->kids.empty());
            walk(*kid);
        }
    };
    walk(listing.root);
    CHECK(count <= listing.nodes && listing.nodes <= archive::maxNodes + 1);
    CHECK(listing.files <= archive::maxEntries && listing.folders <= count);
}

struct Kind {
    std::string name;
    Run run;
    Buffer data;
    // Cuts that leave a well-formed shorter archive: no "partial" note is owed there.
    std::vector<size_t> seams = {};
    size_t block = 0;   // every multiple of this is a seam too (tar)
    Paths fallback = {};   // what a cut that loses the format's signature content degrades to
    bool cutsList = true;   // false when the index is at the end and every cut loses it (ZIP)
    [[nodiscard]] bool seam(size_t length) const {
        return (block && length % block == 0) || std::ranges::find(seams, length) != seams.end();
    }
};
// One small archive of every kind, small enough for byte-exact sweeps.
std::vector<Kind> tiny() {
    const auto tarFile = tarArchive({{"docs/", "", '5'}, {"docs/readme.txt", "hello"}, {"src/main.cpp", "int main(){}"},
                                     {std::string(120, 'n') + ".txt", "x"}});
    const auto first = gzMember("alpha alpha alpha alpha", {.name = "a.txt"});
    auto members = first;
    pushData(members, gzMember("beta beta beta beta", {.name = "b.txt"}));
    std::vector<Buffer> entries{lzhEntry({.name = "readme.txt", .dir = "docs", .level = 1}),
                                lzhEntry({.name = "main.cpp", .dir = "src", .level = 2}),
                                lzhEntry({.name = "top.txt", .level = 0}),
                                lzhEntry({.name = "empty", .level = 2, .directory = true})};
    std::vector<size_t> ends{0};
    for (const auto& entry : entries) ends.push_back(ends.back() + entry.size());
    return {{"tar", through(arc::listTarFile), tarFile, {}, 512},
            {"tgz", through(arc::listGzip), gzMember(tarFile, {.name = "x.tar", .mtime = 1700000000}), {}, 0, {L"x.tar"}},
            {"gz", through(arc::listGzip), gzMember("hello hello hello hello", {.name = "note.txt", .mtime = 1700000000})},
            {"gz members", through(arc::listGzip), members, {first.size()}},
            {"cab", through(arc::listCab),
             cabinet({{"docs\\readme.txt", 5, 0}, {"docs\\img\\a.png", 1000, 0}, {"src\\main.cpp", 531, 1}})},
            {"lzh", through(arc::listLzh), lzhArchive(entries), ends},
            {"zip", throughZip(), packZip({{"docs/readme.txt", "hello"}, {"src/main.cpp", "int main(){}"}, {"empty/", ""}}), {}, 0, {}, false}};
}

// Cut points of a sweep: every length below `dense`, then every 11th one and the neighbours of each 512-byte boundary.
std::vector<size_t> cutPoints(size_t size, size_t dense = 72) {
    std::vector<size_t> out;
    for (size_t length = 1; length < size; ++length)
        if (length < dense || length % 11 == 0 || length % 512 <= 1 || length % 512 == 511 || length + 2 >= size)
            out.push_back(length);
    return out;
}
// Offsets of a damage sweep: the headers at the start, a thinner sample of the body, and the trailers at the end.
std::vector<size_t> damagePoints(size_t size) {
    std::vector<size_t> out;
    for (size_t at = 0; at < size; ++at)
        if (at < 128 || (at < 1024 && at % 7 == 0) || at + 48 >= size) out.push_back(at);
    return out;
}

// Fails every read after the first `healthy` ones.
struct FlakyStream final : IByteStream {
    Buffer data;
    size_t healthy;
    mutable size_t reads{};
    FlakyStream(Buffer content, size_t good) : data(std::move(content)), healthy(good) {}
    uint64_t size() const override { return data.size(); }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (reads++ >= healthy) return fail("Simulated I/O error");
        if (offset > data.size() || length > data.size() - offset) return fail("Read outside the stream");
        return Buffer(data.begin() + static_cast<ptrdiff_t>(offset), data.begin() + static_cast<ptrdiff_t>(offset + length));
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};
}

EVE_TEST(archive_robust_every_truncation_lists_a_subset_or_fails) {
    for (const auto& kind : tiny()) {
        const auto full = paths(take(listBytes(kind.run, kind.data)));
        CHECK(!full.empty());
        size_t listed = 0;
        for (const auto length : cutPoints(kind.data.size()))
            given(std::format("{} cut to {} of {} bytes", kind.name, length, kind.data.size()), [&] {
                const auto result = listBytes(kind.run, Buffer(kind.data.begin(), kind.data.begin() + static_cast<ptrdiff_t>(length)));
                if (!result) {
                    CHECK(!result.error().message.empty());
                    return;
                }
                ++listed;
                wellFormed(*result);
                const auto found = paths(*result);
                CHECK(found == kind.fallback || std::ranges::includes(full, found));   // a cut never invents entries
                if (found != full) CHECK(kind.seam(length) || noted(*result, L"Partial listing"));   // nor looks complete
            });
        given(kind.name, [&] { CHECK(!kind.cutsList || listed > 0); });
    }
}

EVE_TEST(archive_robust_every_damaged_header_byte_is_survived) {
    for (const auto& kind : tiny())
        for (const auto at : damagePoints(kind.data.size()))
            for (const auto value : {std::byte{0x00}, std::byte{0xff}})
                given(std::format("{} byte {} = {:#x}", kind.name, at, std::to_integer<unsigned>(value)), [&] {
                    auto damaged = kind.data;
                    damaged[at] = value;
                    if (const auto result = listBytes(kind.run, damaged)) wellFormed(*result);
                });
}

EVE_TEST(archive_robust_every_read_error_ends_in_a_failure_or_a_partial_listing) {
    auto cases = tiny();
    const auto iso = isoImage(sampleIso(), {.joliet = true}).image;
    const auto udf = udfImage(sampleUdf()).image;
    const auto tarData = cases[0].data;
    cases.push_back({"iso", through(arc::listDisc), iso});
    cases.push_back({"udf", through(arc::listDisc), udf});
    for (const auto& kind : cases) {
        const auto full = paths(take(listBytes(kind.run, kind.data)));
        for (size_t healthy = 0; healthy < 14; ++healthy)
            given(std::format("{} fails after {} reads", kind.name, healthy), [&] {
                const auto result = kind.run(std::make_shared<FlakyStream>(kind.data, healthy));
                if (!result) {
                    CHECK(!result.error().message.empty());
                    return;
                }
                wellFormed(*result);
                CHECK(std::ranges::includes(full, paths(*result)));
            });
    }

    // The same through the registry: the open already used one read, so the listing is what fails.
    struct Route {
        std::string ext;
        const Buffer* data;
    };
    for (const auto& route : {Route{".tar", &tarData}, Route{".iso", &iso}})
        for (size_t healthy = 1; healthy < 8; ++healthy)
            given(std::format("{} via the registry, {} reads", route.ext, healthy), [&] {
                auto doc = HandlerRegistry{}.open(route.ext, std::make_shared<FlakyStream>(*route.data, healthy));
                if (!doc) return;
                if (const auto properties = doc->handler->read_properties(*doc)) CHECK(properties->files + properties->folders > 0);
            });
}

EVE_TEST(archive_robust_probe_decides_from_every_prefix_without_throwing) {
    for (const auto& s : samples()) {
        const auto whole = std::min<size_t>(s.data.size(), 64 * 1024);
        given(s.ext, [&] {
            CHECK(archiveList().probe(s.ext, Bytes(s.data).first(whole)));
            for (size_t length = 0; length < std::min<size_t>(whole, 700); ++length)
                (void)archiveList().probe(s.ext, Bytes(s.data).first(length));
            for (size_t length = 1024; length < whole; length += 1024) (void)archiveList().probe(s.ext, Bytes(s.data).first(length));
        });
    }
}

EVE_TEST(archive_robust_sector_cuts_of_discs_list_a_subset_or_fail) {
    const auto iso = isoImage(sampleIso(), {.joliet = true});
    const auto udf = udfImage(sampleUdf());
    for (const auto* image : {&iso.image, &udf.image}) {
        const auto full = paths(list(arc::listDisc, *image));
        size_t listed = 0, rejected = 0;
        for (size_t sectors = 1; sectors * kSector <= image->size(); ++sectors)
            for (const size_t extra : {size_t{0}, size_t{1}, kSector - 1}) {
                const auto length = std::min(sectors * kSector + extra, image->size());
                given(std::format("{} bytes of {}", length, image->size()), [&] {
                    const auto result = tryList(arc::listDisc, Bytes(*image).first(length));
                    if (!result) {
                        ++rejected;
                        return;
                    }
                    ++listed;
                    wellFormed(*result);
                    const auto found = paths(*result);
                    CHECK(std::ranges::includes(full, found));
                    if (found != full) CHECK(noted(*result, L"Partial listing"));
                });
            }
        CHECK(listed > 0 && rejected > 0);
    }
}

// Fields of the disc structures are overwritten with 0xffffffff and 0 while the stream claims to be a gigabyte long, so
// that an oversized length or extent is in range and only the reader's own limits stop it.
EVE_TEST(archive_robust_disc_fields_cannot_force_huge_reads) {
    struct Case {
        const char* name;
        Buffer image;
        std::vector<size_t> at;   // the first byte of every 4-byte field that gets overwritten
    };
    const auto sweep = [](Case& c, size_t sector, size_t begin, size_t end, size_t stride) {
        for (size_t offset = begin; offset < end; offset += stride) c.at.push_back(sector * kSector + offset);
    };

    Case iso{"iso", isoImage(sampleIso(), {.joliet = true}).image, {}};
    for (const size_t sector : {16, 17}) {   // the primary and the Joliet volume descriptor
        sweep(iso, sector, 76, 156, 4);
        sweep(iso, sector, 156, 190, 2);   // the root directory record is not 4-aligned
    }
    for (size_t sector = 24; sector < 32; ++sector)   // directory records: extent and size, in both byte orders
        for (size_t record = 0; record < kSector && iso.image[sector * kSector + record] != std::byte{0};
             record += std::to_integer<size_t>(iso.image[sector * kSector + record]))
            for (const size_t field : {2, 6, 10, 14}) iso.at.push_back(sector * kSector + record + field);

    Case udfCase{"udf", udfImage(sampleUdf()).image, {}};
    sweep(udfCase, 256, 16, 32, 4);     // anchor: where the descriptors are
    sweep(udfCase, 258, 16, 24, 4);     // partition: number, start, length
    sweep(udfCase, 258, 188, 196, 4);
    sweep(udfCase, 259, 212, 216, 4);   // logical volume: block size, file set, partition maps
    sweep(udfCase, 259, 240, 272, 4);
    sweep(udfCase, 259, 440, 456, 4);
    sweep(udfCase, 264, 400, 416, 4);   // file set: the root directory
    for (size_t sector = 265; sector < 272; ++sector) {   // file entries and identifiers
        sweep(udfCase, sector, 16, 72, 4);
        sweep(udfCase, sector, 160, 200, 4);
    }

    size_t worst = 0;
    for (auto* c : {&iso, &udfCase}) {
        const auto stream = claiming(c->image, 1024 * MiB);
        for (const auto at : c->at)
            for (const uint32_t value : {0xffffffffu, 0u})
                if (value != 0 || at / 4 % 3 == 0)   // the huge value is the dangerous one: zero only on every third field
                    given(std::format("{} byte {} = {:#x}", c->name, at, value), [&] {
                        const Buffer saved(c->image.begin() + static_cast<ptrdiff_t>(at), c->image.begin() + static_cast<ptrdiff_t>(at + 4));
                        put(c->image, at, value);
                        stream->requested = 0;
                        const auto started = now();
                        const auto result = tryList(arc::listDisc, *stream);
                        CHECK(now() - started < 5s);
                        worst = std::max<size_t>(worst, static_cast<size_t>(stream->requested));
                        if (result) wellFormed(*result);
                        std::memcpy(c->image.data() + at, saved.data(), 4);
                    });
    }
    CHECK(worst <= 128 * MiB);   // far below the 1 GiB fetch budget: directories are capped at 32 MiB
}

EVE_TEST(archive_robust_hostile_tar_sizes_are_skipped_never_read) {
    constexpr uint64_t huge = 0xffffffffull;   // 4 GiB - 1 declared by a single header
    const auto header = tarBlock("big/archive.bin", huge, '0');
    const auto stream = claiming(header, 512 + (huge + 511) / 512 * 512 + 1024);
    const auto listing = take(tryList(arc::listTarFile, *stream));
    CHECK(listing.files == 1 && listing.folders == 1 && listing.bytes == huge && listing.note.empty());
    CHECK(stream->requested < 2 * MiB && stream->calls < 16);

    // Eight gigabytes declared in a file of one block: the entry is listed, the rest is reported as damage.
    const auto cut = take(tryList(arc::listTarFile, tarBlock("cut.bin", 077777777777ull, '0')));
    CHECK(cut.files == 1 && noted(cut, L"Partial listing"));
    wellFormed(cut);

    // A long name that promises more bytes than the archive holds.
    auto lie = tarBlock("././@LongLink", 60000, 'L');
    pushData(lie, tarBlock("ignored.txt", 0, '0'));
    const auto lied = tryList(arc::listTarFile, lie);
    if (lied) wellFormed(*lied);
}

EVE_TEST(archive_robust_hostile_zip_trailers) {
    const auto zip = packZip({{"docs/readme.txt", "hello"}, {"src/main.cpp", "int main(){}"}, {"empty/", ""}});
    const auto eocd = zip.size() - 22;
    CHECK(std::to_integer<unsigned>(zip[eocd]) == 'P' && std::to_integer<unsigned>(zip[eocd + 1]) == 'K');
    struct Patch {
        size_t at, width;
    };
    const auto kind = tiny().back();
    for (const auto patch : {Patch{8, 2}, Patch{10, 2}, Patch{12, 4}, Patch{16, 4}, Patch{20, 2}})   // counts, sizes, offset, comment
        for (const uint64_t value : {0xffffull, 0xffffffffull, 0x7fffffffull, 0ull, 1ull})
            given(std::format("EOCD field {} = {:#x}", patch.at, value), [&] {
                auto damaged = zip;
                put(damaged, eocd + patch.at, value, patch.width);
                const auto started = now();
                if (const auto result = listBytes(kind.run, damaged)) wellFormed(*result);
                CHECK(now() - started < 3s);
            });
    for (const uint64_t value : {0xffffull, 0xffffffffull, 0ull}) {   // the same through the Shell's whole path
        auto damaged = zip;
        put(damaged, eocd + 10, value, 2);
        exercise(".zip", damaged);
        damaged = zip;
        put(damaged, eocd + 16, value, 4);
        exercise(".zip", damaged);
    }
    // A central directory that declares far more names than it holds, and a name length that leaves the archive.
    for (const size_t at : {28u, 30u, 32u}) {   // first central record: name, extra and comment lengths
        const auto directory = std::to_integer<size_t>(zip[eocd + 16]) | (std::to_integer<size_t>(zip[eocd + 17]) << 8);
        auto damaged = zip;
        put(damaged, directory + at, 0xffff, 2);
        exercise(".zip", damaged);
    }
}

EVE_TEST(archive_robust_deep_and_enormous_names) {
    std::string deep;
    for (int i = 0; i < 5000; ++i) deep += "d/";
    deep += "leaf.txt";

    const auto tar = tarArchive({{deep, "x", '0', TarItem::Long::pax}});
    const auto fromTar = take(tryList(arc::listTarFile, tar));
    CHECK(fromTar.files == 1 && fromTar.folders == archive::maxDepth - 1);   // the rest of the path is folded into the last name
    wellFormed(fromTar);
    exercise(".tar", tar);

    const auto zip = packZip({{deep.c_str(), "x"}, {"ok/file.txt", "y"}});
    const auto fromZip = take(listBytes(throughZip(), zip));
    CHECK(fromZip.files == 2);
    wellFormed(fromZip);
    exercise(".zip", zip);

    const std::string wide(20000, 'w');
    const auto longZip = packZip({{wide.c_str(), "x"}});
    exercise(".zip", longZip);
    exercise(".tar", tarArchive({{wide, "x", '0', TarItem::Long::pax}}));
    exercise(".tar", tarArchive({{wide, "x", '0', TarItem::Long::gnu}}));
}

EVE_TEST(archive_robust_hundred_thousand_tar_entries_and_work_budgets) {
    const auto complete = take(tryList(arc::listTarFile, *manyTar(3000), Limits{.time = 120s}));
    CHECK(complete.files == 3000 && complete.folders == 100 && complete.note.empty());

    // The default budget (2 s, Debug build included) ends in a complete or a partial listing, never in a hang.
    const auto started = now();
    const auto defaults = take(tryList(arc::listTarFile, *manyTar(100000)));
    CHECK(now() - started < 10s);
    CHECK((defaults.files == 100000 && defaults.note.empty()) || noted(defaults, L"Partial listing: scan limit reached"));
    wellFormed(defaults);

    const auto capped = take(tryList(arc::listTarFile, *manyTar(100000), Limits{.entries = 1000}));
    CHECK(capped.files == 1000 && noted(capped, L"Partial listing: too many entries"));

    // A slow network share: the time budget applies to the waiting, not only to the computing.
    const auto slow = manyTar(100000, 5ms);
    const auto began = now();
    const auto waited = take(tryList(arc::listTarFile, *slow, Limits{.time = 200ms}));
    CHECK(now() - began < 2s);
    CHECK(noted(waited, L"Partial listing: scan limit reached") && slow->calls < 200 && waited.files > 0);

    // The I/O budget: no more than asked is fetched.
    const auto metered = manyTar(100000);
    const auto thin = take(tryList(arc::listTarFile, *metered, Limits{.fetched = 256 * 1024}));
    CHECK(metered->requested <= 256 * 1024 + 64 * 1024 && noted(thin, L"Partial listing: scan limit reached"));
}

EVE_TEST(archive_robust_zip_past_the_16_bit_entry_count) {
    // The counts of the classic end record have 16 bits: bigger archives keep them in the ZIP64 record.
    const auto big = manyZip(65540, 1000);
    auto doc = openEnglish(".zip", big);
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.files == 65540 && properties.folders == 66 && properties.bytes == 65540);
    const auto page = pageOf(doc, 320, 65600);
    validate(page.bitmap, 320);
    CHECK(page.total == 65606 && page.first + page.visible == page.total);

    // The same records forced on a small archive.
    auto forced = openEnglish(".zip", manyZip(250, 100, true));
    const auto forcedProperties = take(forced.handler->read_properties(forced));
    CHECK(forcedProperties.files == 250 && forcedProperties.folders == 3 && forcedProperties.bytes == 250);
}

EVE_TEST(archive_robust_scrolling_and_renders_never_read_the_archive_again) {
    const auto stream = manyTar(1200);
    auto opened = HandlerRegistry{}.open(".tar", stream);
    CHECK(opened.has_value());
    auto& doc = *opened;
    doc.language = english();
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.files == 1200 && properties.folders == 100);
    const auto calls = stream->calls, requested = stream->requested;
    CHECK(calls > 0);

    validate(take(doc.handler->render_thumbnail(doc, 96)), 96);
    validate(take(doc.handler->render_preview(doc, 200)), 200);
    auto previous = pageOf(doc, 320, 0);
    for (const size_t first : {size_t{1}, size_t{19}, size_t{650}, size_t{1000}}) {
        auto page = pageOf(doc, 320, first);
        validate(page.bitmap, 320);
        CHECK(page.total == 1300 && page.first + page.visible <= page.total && !same(page.bitmap, previous.bitmap));
        previous = std::move(page);
    }
    const auto last = pageOf(doc, 320, 1299), beyond = pageOf(doc, 320, 1000000);   // both clamp to the last page
    CHECK(last.first == beyond.first && last.first + last.visible == last.total && same(last.bitmap, beyond.bitmap));
    CHECK(stream->calls == calls && stream->requested == requested);
}

EVE_TEST(archive_robust_parallel_requests_share_no_state) {
    const auto all = samples();
    struct Expected {
        size_t files, folders;
        uint64_t bytes;
        std::wstring comment;
    };
    std::vector<Expected> expected;
    for (const auto& s : all) {
        auto doc = openEnglish(s.ext, s.data);
        const auto p = take(doc.handler->read_properties(doc));
        expected.push_back({p.files, p.folders, p.bytes, p.comment});
    }
    std::atomic<int> errors{0}, mismatches{0};
    {
        std::vector<std::jthread> workers;
        for (size_t w = 0; w < 4; ++w)
            workers.emplace_back([&, w] {
                try {
                    const auto com = wil::CoInitializeEx(COINIT_MULTITHREADED);
                    for (size_t i = 0; i < all.size(); ++i) {
                        const auto index = (i + w) % all.size();
                        auto doc = openEnglish(all[index].ext, all[index].data);
                        const auto p = take(doc.handler->read_properties(doc));
                        const auto& want = expected[index];
                        if (p.files != want.files || p.folders != want.folders || p.bytes != want.bytes || p.comment != want.comment)
                            ++mismatches;
                        (void)take(doc.handler->render_thumbnail(doc, 64));
                        (void)take(doc.handler->render_preview_page(doc, 128, 1));
                    }
                } catch (...) {
                    ++errors;
                }
            });
    }
    CHECK(errors == 0 && mismatches == 0);
}

EVE_TEST(archive_robust_every_sample_survives_fuzzing) {
    for (const auto& s : samples())
        given(std::format("{} sample of {} bytes", s.ext, s.data.size()), [&] {
            fuzz(s.ext, s.data, 6);
            fuzzRegions(s.ext, s.data, s.regions, 10);
        });
}
