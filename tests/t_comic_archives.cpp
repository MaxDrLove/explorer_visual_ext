#include "t_comic_fixtures.h"

// The comic containers other than ZIP: .cbt (tar), .cbr (RAR4 and RAR5) and .cb7 (7z). No tool here can create RAR, so
// those archives are assembled byte by byte; the 7z ones are real archives (t_packed_blobs.h) or streams of stored
// LZMA2 chunks built below. Every test first asks the registry whether the comic handler exists (ENABLE_EBOOK).
namespace {
using namespace tests;
using namespace tests::packedfx;
using namespace tests::packedblobs;
using namespace tests::comicfx;

constexpr Colour yellow{240, 220, 20};
constexpr std::wstring_view compressedReason = L"Not available: the first page is compressed",
    encryptedReason = L"Not available: the first page is encrypted",
    undecodableReason = L"Not available: the first page cannot be decoded";

// ---- tar ---------------------------------------------------------------------------------------------------------
// A tar of the entries; a name ending in '/' is a folder. Names over 100 bytes get `longName` records.
Buffer cbt(const Entries& entries, TarItem::Long longName = TarItem::Long::gnu) {
    Buffer out;
    for (const auto& [name, data] : entries) {
        const bool folder = name.ends_with('/');
        const auto item = tarArchive({TarItem{.name = name, .data = asText(data), .type = folder ? '5' : '0',
                                              .longName = longName}}, false);
        out.insert(out.end(), item.begin(), item.end());
    }
    out.resize(out.size() + 1024);
    return out;
}
// Where the header of an entry starts, for entries with short names.
size_t headerAt(const Entries& entries, size_t index) {
    size_t at = 0;
    for (size_t i = 0; i < index; ++i) at += 512 + (entries[i].second.size() + 511) / 512 * 512;
    return at;
}
// Rewrites the checksum of the header at `at` after a test changed one of its fields.
void seal(Buffer& tar, size_t at) {
    std::fill_n(tar.begin() + static_cast<ptrdiff_t>(at) + 148, 8, std::byte{' '});
    unsigned sum = 0;
    for (size_t i = 0; i < 512; ++i) sum += std::to_integer<unsigned>(tar[at + i]);
    const auto digits = std::format("{:06o}", sum);
    std::memcpy(tar.data() + at + 148, digits.data(), digits.size());
    tar[at + 154] = std::byte{0};
    tar[at + 155] = std::byte{' '};
}
// A GNU base-256 size: the only way a header can declare more than an octal field holds.
void declareSize(Buffer& tar, size_t at, uint64_t size) {
    tar[at + 124] = std::byte{0x80};
    std::fill_n(tar.begin() + static_cast<ptrdiff_t>(at) + 125, 3, std::byte{0});
    for (size_t i = 0; i < 8; ++i) tar[at + 128 + i] = static_cast<std::byte>(size >> (56 - 8 * i));
    seal(tar, at);
}
// "<length> <key>=<value>\n", the length counting its own digits.
std::string paxRecord(std::string_view key, std::string_view value) {
    const std::string body = std::format("{}={}\n", key, value);
    size_t length = body.size() + 2;
    while (std::to_string(length).size() + 1 + body.size() != length)
        length = std::to_string(length).size() + 1 + body.size();
    return std::to_string(length) + ' ' + body;
}

// ---- RAR ---------------------------------------------------------------------------------------------------------
std::vector<RarItem> rarPages(const Entries& entries) {
    std::vector<RarItem> items;
    for (const auto& [name, data] : entries) items.push_back({.name = name, .data = asText(data)});
    return items;
}
Built rarOf(bool v5, const std::vector<RarItem>& items, RarOptions options = {}) {
    return v5 ? rar5(items, options) : rar4(items, options);
}
std::wstring rarFormat(bool v5) { return v5 ? L"RAR5" : L"RAR4"; }

// ---- 7z ----------------------------------------------------------------------------------------------------------
// A 7z with one solid LZMA2 folder of stored chunks holding the files back to back: the archive is as large as its
// content, so a reader that decodes more than it needs shows in the bytes it asks for. `sizes` are the sizes the
// header declares, which a test can make differ from the content.
Buffer storedSeven(const Entries& files, std::vector<uint64_t> sizes = {}) {
    Buffer content;
    for (const auto& [name, data] : files) content.insert(content.end(), data.begin(), data.end());
    if (sizes.empty())
        for (const auto& [name, data] : files) sizes.push_back(data.size());
    Sink packed;
    for (size_t at = 0; at < content.size(); at += 0x10000) {
        const size_t n = std::min<size_t>(0x10000, content.size() - at);
        packed.u8(at ? 2 : 1).u8((n - 1) >> 8).u8(n - 1).raw(Bytes(content).subspan(at, n));
    }
    packed.u8(0);
    uint64_t declared = 0;
    for (const uint64_t size : sizes) declared += size;
    Sink header;
    header.u8(0x01).u8(0x04);   // header, main streams
    header.u8(0x06).raw(sevenNumber(0)).raw(sevenNumber(1)).u8(0x09).raw(sevenNumber(packed.data.size())).u8(0);
    header.u8(0x07).u8(0x0B).raw(sevenNumber(1)).u8(0);
    header.raw(sevenNumber(1)).u8(0x21).u8(0x21).raw(sevenNumber(1)).u8(0x18);   // one coder: LZMA2, 16 MiB dictionary
    header.u8(0x0C).raw(sevenNumber(declared)).u8(0);
    header.u8(0x08).u8(0x0D).raw(sevenNumber(files.size()));
    if (files.size() > 1) {
        header.u8(0x09);
        for (size_t i = 0; i + 1 < files.size(); ++i) header.raw(sevenNumber(sizes[i]));
    }
    header.u8(0).u8(0);
    Sink names;
    names.u8(0);
    for (const auto& [name, data] : files) {
        for (const wchar_t c : widen(name)) names.u16(c);
        names.u16(0);
    }
    header.u8(0x05).raw(sevenNumber(files.size())).u8(0x11).raw(sevenNumber(names.data.size())).raw(names.data).u8(0).u8(0);
    return sevenArchive(header.data, packed.data);
}
}

// ==== .cbt ================================================================================================

EVE_TEST(comic_cbt_cover_and_metadata) {
    if (!available()) return;
    const auto shown = show(".cbt", cbt(withInfo(comicInfo(standardInfo()))));
    CHECK(detail(shown.properties, L"Format") == L"TAR" && shown.properties.files == 3);
    CHECK(shown.properties.width == 40 && shown.properties.height == 60 && coverIs(shown, red));
    CHECK(shown.properties.bytes == sizeOf(threePages()));
    expectStandardInfo(shown.properties);
    CHECK(countColour(shown.preview, red) > 4000);
}

EVE_TEST(comic_cbt_folders_and_long_names) {
    if (!available()) return;
    // Without its long-name record the path is cut at 100 bytes, loses ".png" and the page disappears.
    const std::string deep = "Chapter/" + std::string(150, 'x') + "/1.png";
    for (const auto style : {TarItem::Long::gnu, TarItem::Long::pax}) {
        const auto shown = show(".cbt", cbt({{"Chapter/", {}}, {deep, page(red)}, {"Cover.png", page(green)}, {"notes/", {}}}, style));
        CHECK(shown.properties.files == 2 && coverIs(shown, red));
    }
}

EVE_TEST(comic_cbt_uses_the_ustar_prefix) {
    if (!available()) return;
    auto tar = cbt({{"Page 0.png", page(yellow)}, {"Page 1.png", page(red)}, {"Page 2.png", page(green)}});
    constexpr std::string_view prefix = "__MACOSX";
    std::memcpy(tar.data() + 345, prefix.data(), prefix.size());
    seal(tar, 0);
    const auto shown = show(".cbt", tar);
    CHECK(shown.properties.files == 2 && coverIs(shown, red));   // "__MACOSX/Page 0.png" is clutter, not the cover
}

EVE_TEST(comic_cbt_pax_size_overrides_the_header) {
    if (!available()) return;
    const auto cover = page(red);
    const auto record = paxRecord("size", std::to_string(cover.size()));
    Buffer tar;
    const auto add = [&](Bytes block) { tar.insert(tar.end(), block.begin(), block.end()); };
    const auto pad = [&] { tar.resize((tar.size() + 511) / 512 * 512); };
    add(tarBlock("PaxHeader", record.size(), 'x'));
    add(bytes(record));
    pad();
    add(tarBlock("1.png", 0, '0'));   // the header says nothing; the extended record knows
    add(cover);
    pad();
    tar.resize(tar.size() + 1024);
    const auto shown = show(".cbt", tar);
    CHECK(shown.properties.files == 1 && shown.properties.width == 40 && coverIs(shown, red));
    CHECK(detail(shown.properties, L"Note") == L"<missing>");
}

EVE_TEST(comic_cbt_reads_only_the_headers_the_cover_and_the_info) {
    if (!available()) return;
    const Buffer junk(3 * MiB, std::byte{0x5a});
    const auto tar = cbt(withInfo(comicInfo(standardInfo()), {{"Page 1.png", page(red)}, {"Page 2.png", junk}, {"Page 3.png", junk}}));
    const auto stream = std::make_shared<CountingStream>(tar);
    const auto shown = show(".cbt", stream);
    CHECK(shown.properties.files == 3 && coverIs(shown, red));
    expectStandardInfo(shown.properties);
    CHECK(stream->requested < 256 * 1024);
}

EVE_TEST(comic_cbt_skips_a_first_page_that_is_too_large) {
    if (!available()) return;
    const auto tar = cbt({{"1.png", Buffer(25 * MiB, std::byte{0})}, {"2.png", page(green)}});   // above the 24 MiB read for a cover
    const auto stream = std::make_shared<CountingStream>(tar);
    const auto shown = show(".cbt", stream);
    CHECK(shown.properties.files == 2 && shown.properties.width == 40 && coverIs(shown, green));
    CHECK(stream->requested < MiB);
}

EVE_TEST(comic_cbt_hostile_headers_keep_the_earlier_pages) {
    if (!available()) return;
    const Entries pages{{"1.png", page(red)}, {"2.png", page(green)}, {"3.png", page(blue)}};
    const auto whole = cbt(pages);
    const size_t second = headerAt(pages, 1);
    const auto expectPartial = [&](const Buffer& damaged) {
        const auto p = props(".cbt", damaged);
        CHECK(p.files == 1 && p.width == 40 && detail(p, L"Note") == notePartial);
    };
    CHECK(props(".cbt", whole).files == 3 && detail(props(".cbt", whole), L"Note") == L"<missing>");
    // A size no octal field could hold, one that only a base-256 field can, and one that is just larger than the file.
    for (const uint64_t size : {uint64_t(1) << 40, uint64_t(1) << 62, ~uint64_t(0)}) {
        auto bad = whole;
        declareSize(bad, second, size);
        expectPartial(bad);
    }
    auto changed = whole;
    changed[second + 3] ^= std::byte{1};   // the checksum no longer matches
    expectPartial(changed);
    auto longRecord = whole;   // a long-name record claiming a gigabyte
    longRecord[second + 156] = std::byte{'L'};
    declareSize(longRecord, second, 1u << 30);
    expectPartial(longRecord);
    expectPartial(Buffer(whole.begin(), whole.begin() + static_cast<ptrdiff_t>(second + 512 + 100)));   // cut in page 2
    auto noise = whole;
    std::fill_n(noise.begin() + static_cast<ptrdiff_t>(second), 512, std::byte{0xFF});
    expectPartial(noise);
}

EVE_TEST(comic_cbt_without_pages_says_so) {
    if (!available()) return;
    CHECK(refusal(".cbt", Buffer(2048, std::byte{0})) == "Content does not match extension");   // not even a header
    for (const auto& entries : {Entries{{"readme.txt", buffer("hello")}}, Entries{{"a/", {}}, {"b/", {}}}}) {
        const auto shown = show(".cbt", cbt(entries));
        CHECK(shown.properties.files == 0 && shown.properties.width == 0);
        CHECK(detail(shown.properties, L"Note") == L"No pages found" && detail(shown.properties, L"Cover") == L"<missing>");
    }
}

// ==== .cbr ================================================================================================

EVE_TEST(comic_cbr_stored_pages_cover_and_metadata) {
    if (!available()) return;
    for (const bool v5 : {true, false}) {
        const auto shown = show(".cbr", rarOf(v5, rarPages(withInfo(comicInfo(standardInfo())))).data);
        CHECK(detail(shown.properties, L"Format") == rarFormat(v5) && shown.properties.files == 3);
        CHECK(shown.properties.width == 40 && shown.properties.height == 60 && coverIs(shown, red));
        CHECK(shown.properties.bytes == sizeOf(threePages()));
        expectStandardInfo(shown.properties);
        CHECK(detail(shown.properties, L"Note") == L"<missing>" && detail(shown.properties, L"Cover") == L"<missing>");
    }
}

EVE_TEST(comic_cbr_reads_unicode_names) {
    if (!available()) return;
    const Entries pages{{"第10話/001.png", page(blue)}, {"第2話/002.png", page(green)}, {"第1話/001.png", page(red)}};
    const auto shown = show(".cbr", rar5(rarPages(pages)).data);
    CHECK(shown.properties.files == 3 && coverIs(shown, red));
}

EVE_TEST(comic_cbr_compressed_first_page_says_so) {
    if (!available()) return;
    for (const bool v5 : {true, false}) {
        auto items = rarPages(withInfo(comicInfo(standardInfo())));
        items[2].compressed = true;   // "Page 1.png", the first in reading order
        items[2].data = "packed";
        items[2].unpacked = 4000;
        const auto shown = show(".cbr", rarOf(v5, items).data);
        CHECK(shown.properties.files == 3 && shown.properties.width == 0 && !coverIs(shown, red));
        CHECK(detail(shown.properties, L"Cover") == compressedReason);
        expectStandardInfo(shown.properties);   // ComicInfo.xml itself is stored
    }
}

EVE_TEST(comic_cbr_compressed_later_pages_do_not_matter) {
    if (!available()) return;
    for (const bool v5 : {true, false}) {
        auto items = rarPages(threePages());
        for (const size_t later : {0u, 1u}) {
            items[later].compressed = true;
            items[later].data = "packed";
        }
        const auto shown = show(".cbr", rarOf(v5, items).data);
        CHECK(shown.properties.files == 3 && coverIs(shown, red));
        CHECK(detail(shown.properties, L"Cover") == L"<missing>");
    }
}

EVE_TEST(comic_cbr_compressed_metadata_is_skipped) {
    if (!available()) return;
    for (const bool v5 : {true, false}) {
        auto items = rarPages(withInfo(comicInfo(standardInfo())));
        items[3].compressed = true;
        items[3].data = "packed";
        items[3].unpacked = 400;
        const auto shown = show(".cbr", rarOf(v5, items).data);
        CHECK(shown.properties.files == 3 && coverIs(shown, red));
        CHECK(detail(shown.properties, L"Series") == L"<missing>" && detail(shown.properties, L"Pages") == L"3");
    }
}

EVE_TEST(comic_cbr_encrypted_first_page_says_so) {
    if (!available()) return;
    for (const bool v5 : {true, false}) {
        auto items = rarPages(threePages());
        items[2].encrypted = true;
        const auto shown = show(".cbr", rarOf(v5, items).data);
        CHECK(shown.properties.files == 3 && shown.properties.width == 0);
        CHECK(detail(shown.properties, L"Cover") == encryptedReason);
    }
}

EVE_TEST(comic_cbr_damaged_first_page_gives_way_to_the_next) {
    if (!available()) return;
    for (const bool v5 : {true, false}) {
        auto built = rarOf(v5, rarPages(threePages()));
        built.data[built.blocks[4] - 20] ^= std::byte{0xFF};   // inside "Page 1.png", which the CRC then rejects
        const auto shown = show(".cbr", built.data);
        CHECK(shown.properties.files == 3 && coverIs(shown, green));
    }
}

EVE_TEST(comic_cbr_multi_volume_is_noted) {
    if (!available()) return;
    for (const bool v5 : {true, false}) {
        for (const RarOptions options : {RarOptions{.volume = true}, RarOptions{.moreVolumes = true}}) {
            const auto p = props(".cbr", rarOf(v5, rarPages(threePages()), options).data);
            CHECK(p.files == 3 && p.width == 40 && detail(p, L"Note") == noteVolume);
        }
        auto items = rarPages(threePages());
        items[1].split = 2;   // continued in the next volume
        CHECK(detail(props(".cbr", rarOf(v5, items).data), L"Note") == noteVolume);
    }
}

EVE_TEST(comic_cbr_encrypted_headers_hide_the_pages) {
    if (!available()) return;
    for (const bool v5 : {true, false}) {
        const auto shown = show(".cbr", rarOf(v5, rarPages(threePages()), {.encryptedHeaders = true}).data);
        CHECK(shown.properties.files == 0 && shown.properties.width == 0);
        CHECK(detail(shown.properties, L"Note") == noteEncryptedNames && detail(shown.properties, L"Cover") == L"<missing>");
    }
}

EVE_TEST(comic_cbr_truncated_archives_keep_the_pages_before_the_damage) {
    if (!available()) return;
    for (const bool v5 : {true, false}) {
        const auto built = rarOf(v5, rarPages(threePages()));
        const auto cut = [&](size_t length) { return props(".cbr", Bytes(built.data).first(length)); };
        // Inside the header of the third entry ("Page 1.png"): two pages remain, and the note says so.
        const auto inHeader = cut(built.blocks[3] + 5);
        CHECK(inHeader.files == 2 && detail(inHeader, L"Note") == notePartial);
        // Inside its data: the entry is listed but cannot be read, so the next page is the cover.
        const auto inData = show(".cbr", Bytes(built.data).first(built.blocks[4] - 10));
        CHECK(inData.properties.files == 3 && detail(inData.properties, L"Note") == notePartial && coverIs(inData, green));
        // Between two blocks nothing is missing as far as the file can tell.
        const auto between = cut(built.blocks[3]);
        CHECK(between.files == 2 && detail(between, L"Note") == L"<missing>");
    }
}

EVE_TEST(comic_cbr_absurd_sizes_are_harmless) {
    if (!available()) return;
    for (const bool v5 : {true, false}) {
        // A packed size of a petabyte runs past the end: the archive stops there, its entry still listed.
        auto runsPast = rarPages(threePages());
        runsPast[2].packed = uint64_t(1) << 50;
        const auto past = show(".cbr", rarOf(v5, runsPast).data);
        CHECK(past.properties.files == 3 && detail(past.properties, L"Note") == notePartial && coverIs(past, green));
        // An unpacked size that disagrees with the stored data cannot be a picture.
        auto disagrees = rarPages(threePages());
        disagrees[2].unpacked = uint64_t(1) << 40;
        const auto wrong = show(".cbr", rarOf(v5, disagrees).data);
        CHECK(wrong.properties.files == 3 && coverIs(wrong, green) && wrong.properties.bytes > (uint64_t(1) << 40));
        CHECK(detail(wrong.properties, L"Note") == L"<missing>");
    }
}

EVE_TEST(comic_cbr_reads_only_the_headers_the_cover_and_the_info) {
    if (!available()) return;
    const std::string junk(3 * MiB, 'z');
    for (const bool v5 : {true, false}) {
        auto items = rarPages(withInfo(comicInfo(standardInfo()), {{"Page 1.png", page(red)}}));
        items.insert(items.begin() + 1, {RarItem{.name = "Page 2.png", .data = junk}, RarItem{.name = "Page 3.png", .data = junk}});
        const auto built = rarOf(v5, items);
        const auto stream = std::make_shared<CountingStream>(built.data);
        const auto shown = show(".cbr", stream);
        CHECK(shown.properties.files == 3 && coverIs(shown, red));
        expectStandardInfo(shown.properties);
        CHECK(stream->requested < 256 * 1024);
    }
}

EVE_TEST(comic_cbr_fifty_thousand_pages_within_the_budget) {
    if (!available()) return;
    for (const bool v5 : {true, false}) {
        std::vector<RarItem> items;
        for (size_t i = 0; i < 50000; ++i) items.push_back({.name = std::format("Chapter {}/p{:05}.png", i / 1000, i), .data = "x"});
        const auto built = rarOf(v5, items);
        const Stopwatch watch{};
        const auto p = props(".cbr", built.data);
        CHECK(watch.ms() < 5000);
        CHECK(p.files > 0 && (p.files == 50000 || detail(p, L"Note") != L"<missing>"));
        CHECK(detail(p, L"Cover") == undecodableReason);
    }
}

EVE_TEST(comic_rar_reasons_and_notes_are_translated) {
    if (!available()) return;
    auto compressed = rarPages(threePages());
    compressed[2].compressed = true;
    compressed[2].data = "packed";
    auto encrypted = rarPages(threePages());
    encrypted[2].encrypted = true;
    const auto firstOf = [](const std::vector<RarItem>& items) { return props(".cbr", rar5(items).data, true); };
    CHECK(detail(firstOf(compressed), L"Couverture") == L"Non disponible : la première page est compressée");
    CHECK(detail(firstOf(encrypted), L"Couverture") == L"Non disponible : la première page est chiffrée");
    const auto names = props(".cbr", rar5(rarPages(threePages()), {.encryptedHeaders = true}).data, true);
    CHECK(detail(names, L"Remarque") == L"Noms de fichiers chiffrés" && detail(names, L"Note") == L"<missing>");
    const auto volume = props(".cbr", rar4(rarPages(threePages()), {.volume = true}).data, true);
    CHECK(detail(volume, L"Remarque") == L"Archive multivolume : seule cette partie est listée");
    const auto none = props(".cbr", rar5(rarPages({{"readme.txt", buffer("hello")}})).data, true);
    CHECK(detail(none, L"Remarque") == L"Aucune page trouvée");
}

// ==== .cb7 ================================================================================================

EVE_TEST(comic_cb7_covers_from_lzma_lzma2_and_copy) {
    if (!available()) return;
    // LZMA2 solid, stored, and one LZMA folder per page: three ways to reach the first page.
    for (const Bytes data : {blob(comicSeven), blob(comicSevenCopy), blob(comicSevenSplit)}) {
        const auto shown = show(".cb7", data);
        CHECK(detail(shown.properties, L"Format") == L"7z" && shown.properties.files == 3);
        CHECK(shown.properties.width == 40 && shown.properties.height == 60 && coverIs(shown, red));
        CHECK(detail(shown.properties, L"Series") == L"Seven" && detail(shown.properties, L"Number") == L"7");
        CHECK(detail(shown.properties, L"Writer") == L"Igor" && detail(shown.properties, L"Note") == L"<missing>");
        CHECK(countColour(shown.preview, red) > 4000);
    }
}

EVE_TEST(comic_cb7_encrypted_pages_say_so) {
    if (!available()) return;
    const auto shown = show(".cb7", blob(comicSevenData));
    CHECK(shown.properties.files == 3 && shown.properties.width == 0);
    CHECK(detail(shown.properties, L"Cover") == encryptedReason && detail(shown.properties, L"Series") == L"<missing>");
}

EVE_TEST(comic_cb7_encrypted_names_hide_the_pages) {
    if (!available()) return;
    const auto shown = show(".cb7", blob(comicSevenHeader));
    CHECK(shown.properties.files == 0 && shown.properties.width == 0);
    CHECK(detail(shown.properties, L"Note") == noteEncryptedNames && detail(shown.properties, L"Cover") == L"<missing>");
}

EVE_TEST(comic_cb7_unsupported_methods_are_listed_not_read) {
    if (!available()) return;
    const auto shown = show(".cb7", blob(comicSevenPpmd));   // PPMd: no decoder, so no cover and no metadata
    CHECK(shown.properties.files == 3 && shown.properties.width == 0);
    CHECK(detail(shown.properties, L"Cover") == undecodableReason && detail(shown.properties, L"Series") == L"<missing>");
    for (const Bytes data : {blob(sevenPpmd), blob(sevenSolid), blob(sevenPlain)}) {
        const auto none = show(".cb7", data);
        CHECK(none.properties.files == 0 && detail(none.properties, L"Note") == L"No pages found");
    }
}

EVE_TEST(comic_cb7_solid_block_is_decoded_only_up_to_the_first_page) {
    if (!available()) return;
    const Buffer filler(12 * MiB, std::byte{0x5a});
    const auto xml = comicInfo(standardInfo());
    // The metadata right behind the cover is read; behind 12 MiB of other pages it is out of reach and ignored.
    const auto early = storedSeven({{"Page 1.png", page(red)}, {"ComicInfo.xml", buffer(xml)}, {"Page 2.png", filler}});
    const auto late = storedSeven({{"Page 1.png", page(red)}, {"Page 2.png", filler}, {"ComicInfo.xml", buffer(xml)}});
    for (const auto* data : {&early, &late}) {
        const auto stream = std::make_shared<CountingStream>(*data);
        const auto shown = show(".cb7", stream);
        CHECK(shown.properties.files == 2 && shown.properties.width == 40 && coverIs(shown, red));
        CHECK(stream->requested < MiB);
    }
    CHECK(detail(props(".cb7", early), L"Series") == L"Space Rangers");
    CHECK(detail(props(".cb7", late), L"Series") == L"<missing>");
}

EVE_TEST(comic_cb7_hostile_declared_sizes_are_refused) {
    if (!available()) return;
    constexpr uint64_t terabyte = uint64_t(1) << 40;
    const Entries two{{"1.png", page(red)}, {"2.png", page(green)}};
    // A cover larger than any the handler reads, one sitting behind it, a page too short to be a picture, and both.
    for (const auto& sizes : {std::vector<uint64_t>{terabyte, 1000}, std::vector<uint64_t>{16, terabyte},
                              std::vector<uint64_t>{terabyte, terabyte}}) {
        const Stopwatch watch{};
        const auto shown = show(".cb7", storedSeven(two, sizes));
        CHECK(shown.properties.files == 2 && shown.properties.width == 0 && watch.ms() < 3000);
        CHECK(detail(shown.properties, L"Cover") == undecodableReason);
    }
}

EVE_TEST(comic_cb7_fifty_thousand_pages_within_the_budget) {
    if (!available()) return;
    std::vector<SevenEntry> entries;
    for (size_t i = 0; i < 50000; ++i) entries.push_back({std::format("Chapter {}/p{:05}.png", i / 1000, i)});
    const auto data = sevenArchive(sevenEmptyEntries(entries));
    const Stopwatch watch{};
    const auto p = props(".cb7", data);
    CHECK(watch.ms() < 5000);
    CHECK(p.files > 0 && (p.files == 50000 || detail(p, L"Note") != L"<missing>"));
}

EVE_TEST(comic_cb7_absurd_counts_stop_cleanly) {
    if (!available()) return;
    // Counts the header cannot possibly hold are damage; the largest ones are refused outright.
    for (const uint64_t count : {uint64_t(1) << 20, uint64_t(1) << 30, uint64_t(1) << 40, ~uint64_t(0)}) {
        const auto data = sevenArchive(sevenEmptyEntries({{.name = "1.png"}}, count));
        const Stopwatch watch{};
        if (count < (uint64_t(1) << 31)) {
            const auto p = props(".cb7", data);
            CHECK(p.files == 0 && detail(p, L"Note") == notePartial);
        } else {
            CHECK(failure(".cb7", data) == "Invalid or unsupported 7z archive");
        }
        CHECK(watch.ms() < 3000);
    }
}

// ==== damaged and hostile archives ==============================================================================

EVE_TEST(comic_cbt_survives_truncation_and_fuzzing) {
    if (!available()) return;
    const auto slim = cbt(withInfo(comicInfo(standardInfo()), {{"1.png", page(red, 8, 8)}, {"2.png", page(green, 8, 8)}}));
    exerciseCuts(".cbt", slim, 300, 7);
    fuzz(".cbt", slim, 32);
    fuzz(".cbt", cbt(withInfo(comicInfo(standardInfo()))), 32, 11);
    size_t before = 0;   // a longer prefix never shows fewer pages
    for (size_t length = 1; length <= slim.size(); length += 11) {
        const auto pages = pageCount(".cbt", Bytes(slim).first(length));
        CHECK(pages >= before);
        before = pages;
    }
    CHECK(before == 2);
}

EVE_TEST(comic_cbr_survives_truncation_and_fuzzing) {
    if (!available()) return;
    for (const bool v5 : {true, false}) {
        const auto slim = rarOf(v5, rarPages(withInfo(comicInfo(standardInfo()), {{"1.png", page(red, 8, 8)}, {"2.png", page(green, 8, 8)}})));
        for (const size_t block : slim.blocks)   // around every header boundary, where parsers slip
            for (size_t length = block > 3 ? block - 3 : 1; length <= std::min(block + 3, slim.data.size()); ++length)
                exercise(".cbr", Bytes(slim.data).first(length));
        exerciseCuts(".cbr", slim.data, 200, 11);
        fuzz(".cbr", slim.data, 32, v5 ? 7 : 5);
        size_t before = 0;
        for (size_t length = 1; length <= slim.data.size(); length += 5) {
            const auto pages = pageCount(".cbr", Bytes(slim.data).first(length));
            CHECK(pages >= before);
            before = pages;
        }
        CHECK(before == 2);
    }
}

EVE_TEST(comic_cb7_survives_truncation_and_fuzzing) {
    if (!available()) return;
    for (const Bytes data : {blob(comicSeven), blob(comicSevenCopy), blob(comicSevenSplit), blob(comicSevenData),
                             blob(comicSevenHeader), blob(comicSevenPpmd)}) {
        exerciseCuts(".cb7", data, 160, 9);
        fuzz(".cb7", data, 24);
    }
    const auto stored = storedSeven({{"1.png", page(red, 8, 8)}, {"ComicInfo.xml", buffer(comicInfo(standardInfo()))}});
    exerciseCuts(".cb7", stored, 160, 9);
    fuzz(".cb7", stored, 32);
}
