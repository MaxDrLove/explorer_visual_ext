#include "t_dump_fixtures.h"
#include <set>

// DataDumpHandler, part 1: what it recognises (signatures, text, statistics) and how it writes numbers and hex rows.
// The pages and the handler contract are in t_dump_page.cpp, the reports of programs and fonts in t_dump_report.cpp.
namespace {
using namespace tests;
namespace fx = tests::dumpfx;
using namespace std::literals;

// `total` zero bytes with the given texts written at the given offsets.
Buffer marked(size_t total, std::initializer_list<std::pair<size_t, std::string_view>> marks) {
    Buffer out(total);
    for (const auto& [at, text] : marks) {
        CHECK(at + text.size() <= total);
        std::memcpy(out.data() + at, text.data(), text.size());
    }
    return out;
}
std::string describe(const dump::Kind* kind) { return kind ? narrow(kind->name) : "nothing"; }
// `content` is the head sniff() is given; `size` is the length of the whole file (the head's when 0).
void expectKind(std::wstring_view expected, Bytes content, uint64_t size = 0, Bytes tail = {}) {
    const auto* kind = dump::sniff(content, size ? size : content.size(), tail);
    if (!kind || kind->name != expected)
        throw std::runtime_error(std::format("sniffed {} where {} was expected", describe(kind), narrow(expected)));
}
void expectNothing(std::string_view what, Bytes content, uint64_t size = 0, Bytes tail = {}) {
    const auto* kind = dump::sniff(content, size ? size : content.size(), tail);
    if (kind) throw std::runtime_error(std::format("{} was taken for {}", what, describe(kind)));
}
// A font file header: the tag and the search fields an sfnt keeps for `tables` tables.
Buffer sfnt(std::string_view tag, unsigned tables) {
    unsigned power = 1, exponent = 0;
    while (power * 2 <= tables) {
        power *= 2;
        ++exponent;
    }
    auto out = marked(12 + 16 * tables + 32, {{0, tag}});
    putBE(out, 4, tables, 2);
    putBE(out, 6, power * 16, 2);
    putBE(out, 8, exponent, 2);
    putBE(out, 10, tables * 16 - power * 16, 2);
    return out;
}
Buffer utf16(std::wstring_view text, bool little, bool bom) {
    Buffer out;
    const auto unit = [&](unsigned value) {
        const auto low = static_cast<std::byte>(value & 255), high = static_cast<std::byte>(value >> 8);
        out.push_back(little ? low : high);
        out.push_back(little ? high : low);
    };
    if (bom) unit(0xfeff);
    for (const wchar_t c : text) unit(c);
    return out;
}
dump::TextInfo textOf(Bytes sample, bool whole = true) { return dump::classifyText(sample, whole); }
dump::Flavor flavorOf(std::string_view text) { return textOf(bytes(text)).flavor; }

// ---- Signatures ---------------------------------------------------------------------------------------------------
EVE_TEST(dump_sniff_names_images) {
    expectKind(L"PNG image", fx::stamped("\x89PNG\r\n\x1a\n"sv, 0, 64));
    expectKind(L"PNG image", solidPng(4, 4, 0x336699));
    expectKind(L"JPEG image", solidJpeg(8, 8));
    expectKind(L"GIF image", marked(32, {{0, "GIF89a"sv}}));
    expectKind(L"GIF image", marked(32, {{0, "GIF87a"sv}}));
    auto bitmap = marked(80, {{0, "BM"sv}});
    put(bitmap, 2, 80);
    put(bitmap, 10, 54);
    put(bitmap, 14, 40);
    expectKind(L"BMP image", bitmap);
    expectKind(L"WebP image", marked(32, {{0, "RIFF"sv}, {8, "WEBP"sv}}));
    expectKind(L"TIFF image", marked(32, {{0, "II*\0"sv}}));
    expectKind(L"TIFF image", marked(32, {{0, "MM\0*"sv}}));
    auto icon = marked(64, {});
    put(icon, 2, 1, 2);
    put(icon, 4, 1, 2);
    put(icon, 14, 40);
    put(icon, 18, 22);
    expectKind(L"Windows icon", icon);
    put(icon, 2, 2, 2);
    expectKind(L"Windows cursor", icon);
    auto photoshop = marked(64, {{0, "8BPS"sv}});
    putBE(photoshop, 4, 1, 2);
    expectKind(L"Photoshop document", photoshop);
    auto heic = marked(32, {{4, "ftypheic"sv}});
    putBE(heic, 0, 24);
    expectKind(L"HEIC image", heic);
    auto avif = marked(32, {{4, "ftypavif"sv}});
    putBE(avif, 0, 24);
    expectKind(L"AVIF image", avif);
}

EVE_TEST(dump_sniff_names_documents_and_archives) {
    expectKind(L"PDF document", marked(64, {{0, "%PDF-1.7"sv}}));
    expectKind(L"ZIP archive", packZip({{"a.txt", "hello"}}));
    expectKind(L"ZIP archive", marked(64, {{0, "PK\x05\x06"sv}}));
    expectKind(L"EPUB book", packZip({{"mimetype", "application/epub+zip"}, {"OEBPS/c.xhtml", "<p/>"}}, true));
    expectKind(L"OpenDocument file",
               packZip({{"mimetype", "application/vnd.oasis.opendocument.text"}, {"content.xml", "<x/>"}}, true));
    expectKind(L"Word document", packZip({{"[Content_Types].xml", "<Types/>"}, {"word/document.xml", "<w/>"}}));
    expectKind(L"Excel workbook", packZip({{"[Content_Types].xml", "<Types/>"}, {"xl/workbook.xml", "<w/>"}}));
    expectKind(L"PowerPoint presentation",
               packZip({{"[Content_Types].xml", "<Types/>"}, {"ppt/presentation.xml", "<p/>"}}));
    expectKind(L"Java archive", packZip({{"META-INF/MANIFEST.MF", "Manifest-Version: 1.0\r\n"}, {"A.class", "x"}}));
    expectKind(L"7-Zip archive", marked(64, {{0, "7z\xbc\xaf\x27\x1c"sv}}));
    expectKind(L"RAR archive", marked(64, {{0, "Rar!\x1a\x07\x00"sv}}));
    expectKind(L"RAR archive", marked(64, {{0, "Rar!\x1a\x07\x01\x00"sv}}));
    expectKind(L"gzip data", gzip("hello hello hello"));
    expectKind(L"bzip2 data", marked(64, {{0, "BZh91AY&SY"sv}}));
    expectKind(L"XZ data", marked(64, {{0, "\xfd""7zXZ\x00"sv}}));
    expectKind(L"Zstandard data", marked(64, {{0, "\x28\xb5\x2f\xfd"sv}}));
    expectKind(L"LZ4 data", marked(64, {{0, "\x04\x22\x4d\x18"sv}}));
    expectKind(L"Cabinet archive", marked(64, {{0, "MSCF\0\0\0\0"sv}}));
    expectKind(L"ISO disc image", marked(34000, {{32769, "CD001"sv}}));
    expectKind(L"tar archive", tarArchive({{"a.txt", "hello"}}));
    expectKind(L"Git pack file", marked(64, {{0, "PACK\0\0\0\2"sv}}));
    expectKind(L"SQLite database", marked(100, {{0, "SQLite format 3\0"sv}}));
    expectKind(L"OLE compound file", marked(64, {{0, "\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1"sv}}));
    expectKind(L"Apple property list", marked(64, {{0, "bplist00"sv}}));
    expectKind(L"NumPy array", marked(64, {{0, "\x93NUMPY\x01\x00"sv}}));
    expectKind(L"HDF5 file", marked(64, {{0, "\x89HDF\r\n\x1a\n"sv}}));
    // zlib streams start with two bytes that plain text can also start with
    auto zlib = fx::noise(200);
    zlib[0] = std::byte{0x78};
    zlib[1] = std::byte{0x9c};
    expectKind(L"zlib data", zlib);
}

EVE_TEST(dump_sniff_reads_signatures_kept_at_the_end) {
    const auto parquetTail = marked(8, {{4, "PAR1"sv}});
    const auto head = marked(64, {{0, "PAR1"sv}});
    expectKind(L"Parquet file", head, 5000, parquetTail);
    expectNothing("a PAR1 head without the tail", head, 5000, marked(8, {}));
    constexpr auto magic = "\x57\xfb\x80\x8b\x24\x75\x47\xdb"sv;
    expectKind(L"LevelDB table", Buffer(64), 4096, marked(8, {{0, magic}}));
    expectKind(L"LevelDB table", marked(64, {{56, magic}}));   // a small file is its own tail
    expectNothing("a file too small for a table footer", marked(40, {{32, magic}}));
}

EVE_TEST(dump_sniff_names_programs_libraries_and_media) {
    expectKind(L"Windows executable", fx::peImage(false));
    expectKind(L"Windows DLL", fx::peImage(true));
    auto dos = marked(128, {{0, "MZ"sv}});
    put(dos, 0x18, 0x40, 2);
    expectKind(L"DOS executable", dos);
    auto elf = marked(64, {{0, "\x7f""ELF"sv}});
    put(elf, 4, 2, 1);
    put(elf, 5, 1, 1);
    put(elf, 16, 2, 2);
    expectKind(L"ELF executable", elf);
    put(elf, 16, 1, 2);
    expectKind(L"ELF object file", elf);
    put(elf, 16, 4, 2);
    expectKind(L"ELF core dump", elf);
    expectKind(L"Mach-O binary", marked(64, {{0, "\xcf\xfa\xed\xfe"sv}}));
    auto javaClass = marked(64, {{0, "\xca\xfe\xba\xbe"sv}});
    putBE(javaClass, 4, 52);
    expectKind(L"Java class file", javaClass);
    putBE(javaClass, 4, 2);   // a universal binary holds a small number of architectures there
    expectKind(L"Mach-O binary", javaClass);
    expectKind(L"WebAssembly module", marked(64, {{0, "\0asm\1\0\0\0"sv}}));

    auto mp3 = marked(64, {{0, "ID3"sv}});
    put(mp3, 3, 4, 1);
    expectKind(L"MP3 audio", mp3);
    const auto box = [](std::string_view brand) {
        auto out = marked(32, {{4, brand}});
        putBE(out, 0, 24);
        return out;
    };
    expectKind(L"MP4 video", box("ftypisom"sv));
    expectKind(L"MP4 audio", box("ftypM4A "sv));
    expectKind(L"QuickTime movie", box("ftypqt  "sv));
    expectKind(L"QuickTime movie", marked(32, {{4, "moov"sv}}));
    expectKind(L"WAV audio", marked(32, {{0, "RIFF"sv}, {8, "WAVE"sv}}));
    expectKind(L"AVI video", marked(32, {{0, "RIFF"sv}, {8, "AVI "sv}}));
    expectKind(L"Ogg media", marked(32, {{0, "OggS\0"sv}}));
    expectKind(L"FLAC audio", marked(32, {{0, "fLaC"sv}}));
    expectKind(L"Matroska video", marked(64, {{0, "\x1a\x45\xdf\xa3"sv}}));
    expectKind(L"WebM video", marked(64, {{0, "\x1a\x45\xdf\xa3"sv}, {24, "webm"sv}}));
    expectKind(L"Windows Media file", marked(64, {{0, "\x30\x26\xb2\x75\x8e\x66\xcf\x11"sv}}));
    expectKind(L"MIDI file", marked(64, {{0, "MThd\0\0\0\6"sv}}));
    expectKind(L"Packet capture", marked(64, {{0, "\xd4\xc3\xb2\xa1"sv}}));
}

EVE_TEST(dump_sniff_names_windows_data_and_fonts) {
    expectKind(L"Windows shortcut", marked(80, {{0, "L\0\0\0\x01\x14\x02\0\0\0\0\0\xc0\0\0\0\0\0\0F"sv}}));
    auto hive = marked(64, {{0, "regf"sv}});
    put(hive, 20, 1);
    expectKind(L"Windows registry hive", hive);
    auto minidump = marked(64, {{0, "MDMP"sv}});
    put(minidump, 4, 0xa793, 2);
    expectKind(L"Windows minidump", minidump);
    expectKind(L"TrueType font", sfnt("\0\1\0\0"sv, 1));
    expectKind(L"TrueType font", sfnt("true"sv, 10));
    expectKind(L"OpenType font", sfnt("OTTO"sv, 17));
    auto collection = marked(64, {{0, "ttcf"sv}});
    putBE(collection, 4, 0x00010000);
    expectKind(L"TrueType font", collection);
    expectKind(L"Embedded OpenType font", fx::eotFont());
    expectKind(L"Embedded OpenType font", fx::eotFont(64));
    expectKind(L"WOFF font", marked(64, {{0, "wOFF"sv}, {4, "OTTO"sv}}));
    expectKind(L"WOFF2 font", marked(64, {{0, "wOF2"sv}}));
}

EVE_TEST(dump_sniff_rejects_look_alikes) {
    const auto sentence = [](std::string_view start) {
        auto out = fx::prose(300);
        std::memcpy(out.data(), start.data(), start.size());
        return out;
    };
    expectNothing("prose that starts with MZ", sentence("MZ is a prefix "));
    expectNothing("prose that starts with BM", sentence("BM is a prefix "));
    expectNothing("prose that starts with PK", sentence("PK is a prefix "));
    expectNothing("prose that starts with ID3", sentence("ID3 is a prefix "));
    expectNothing("prose that starts with GIF8", sentence("GIF8 is a prefix "));
    expectNothing("prose that starts with x^", buffer("x^2 + y^2 = z^2 is a famous equation that every pupil learns."));
    expectNothing("RIFF of an unknown form", marked(32, {{0, "RIFF"sv}, {8, "ABCD"sv}}));
    expectNothing("an ELF header without a class", marked(64, {{0, "\x7f""ELF"sv}}));
    expectNothing("three bytes", fx::raw({'P', 'N', 'G'}));
    expectNothing("zeros", Buffer(256));
    expectNothing("a CAFEBABE prefix", marked(7, {{0, "\xca\xfe\xba\xbe"sv}}));
    expectNothing("an MZ file too short for a header", marked(0x30, {{0, "MZ"sv}}));
    expectNothing("a Git pack of version 5", marked(64, {{0, "PACK\0\0\0\5"sv}}));
    expectNothing("bzip2 without its block magic", marked(64, {{0, "BZh9"sv}}));
    expectNothing("a WebAssembly module of version 2", marked(64, {{0, "\0asm\2\0\0\0"sv}}));
    expectNothing("II* followed by a digit", marked(32, {{0, "II*\1"sv}}));

    auto bitmap = marked(80, {{0, "BM"sv}});
    put(bitmap, 10, 54);
    put(bitmap, 14, 15);   // not a DIB header size
    expectNothing("BM with a DIB header of 15 bytes", bitmap);
    auto icon = marked(64, {});
    put(icon, 2, 1, 2);
    put(icon, 4, 1, 2);
    put(icon, 14, 400);   // the image would end beyond the file
    put(icon, 18, 22);
    expectNothing("an icon directory pointing outside the file", icon);
    auto notPe = fx::peImage(false);
    put(notPe, 0x80, 0x00014550);   // "PE\1\0"
    expectNothing("MZ with a bad PE signature", notPe);
    auto lost = fx::peImage(false);
    put(lost, 0x3c, 0x7fffffff);
    expectNothing("MZ whose PE header lies outside the file", lost);
    auto oldVersion = fx::eotFont();
    put(oldVersion, 8, 0x00030000);
    expectNothing("an EOT header of version 3", oldVersion);
    auto noMagic = fx::eotFont();
    put(noMagic, 34, 0, 2);
    expectNothing("an EOT header without its magic number", noMagic);
    auto badFont = sfnt("\0\1\0\0"sv, 10);
    putBE(badFont, 6, 100, 2);
    expectNothing("an sfnt header with wrong search fields", badFont);
}

EVE_TEST(dump_sniff_survives_every_truncation) {
    const Buffer samples[]{solidPng(4, 4, 0xff0000), solidJpeg(8, 8), fx::peImage(true, 300), fx::eotFont(300),
                           packZip({{"a.txt", "hello"}}), gzip("hello"), tarArchive({{"a.txt", "hello"}}),
                           marked(300, {{0, "RIFF"sv}, {8, "WAVE"sv}}), marked(300, {{0, "PAR1"sv}, {292, "PAR1"sv}}),
                           utf16(L"Hello world", true, true)};
    for (const auto& sample : samples) {
        const Bytes all = sample;
        for (size_t n = 0; n <= sample.size(); ++n) {
            const auto head = all.first(n);
            (void)dump::sniff(head, n);
            (void)dump::sniff(head, sample.size() + 1000, all.last(std::min<size_t>(8, sample.size())));
            (void)dump::classifyText(head, true);
            (void)dump::classifyText(head, false);
            (void)dump::measure(head);
        }
    }
}

EVE_TEST(dump_sniff_kinds_are_consistent) {
    std::set<std::wstring_view> names;
    for (const auto& kind : dump::kinds()) {
        CHECK(!kind.name.empty());
        CHECK(names.insert(kind.name).second);
        CHECK(kind.extension.empty() || (kind.extension.size() > 1 && kind.extension.front() == '.'));
    }
    const auto listed = dump::kindNames();
    CHECK(std::ranges::all_of(dump::kinds(), [&](const dump::Kind& kind) { return std::ranges::contains(listed, kind.name); }));
    // Every flavor of text has a name as well
    for (const auto flavor : {dump::Flavor::plain, dump::Flavor::json, dump::Flavor::xml, dump::Flavor::html,
                              dump::Flavor::comma, dump::Flavor::semicolon, dump::Flavor::tab, dump::Flavor::pipe})
        CHECK(std::ranges::contains(listed, dump::flavorName(flavor)));
}

// ---- Text ---------------------------------------------------------------------------------------------------------
EVE_TEST(dump_text_recognises_the_codings) {
    auto info = textOf(buffer("Hello, world\r\nSecond line\r\n"));
    CHECK(info.coding == dump::Coding::ascii && !info.bom && info.flavor == dump::Flavor::plain && info.text());

    info = textOf(buffer("caf\xc3\xa9 cr\xc3\xa8me"));
    CHECK(info.coding == dump::Coding::utf8 && !info.bom);
    info = textOf(buffer("\xef\xbb\xbf" "hello"));
    CHECK(info.coding == dump::Coding::utf8 && info.bom);
    info = textOf(buffer("caf\xe9 cr\xe8me"));
    CHECK(info.coding == dump::Coding::latin1);

    info = textOf(utf16(L"Hello, world", true, true));
    CHECK(info.coding == dump::Coding::utf16le && info.bom && info.utf16());
    info = textOf(utf16(L"Hello, world", false, true));
    CHECK(info.coding == dump::Coding::utf16be && info.bom);
    info = textOf(utf16(L"Hello, this is plain text", true, false));
    CHECK(info.coding == dump::Coding::utf16le && !info.bom);
    info = textOf(utf16(L"Hello, this is plain text", false, false));
    CHECK(info.coding == dump::Coding::utf16be && !info.bom);
    info = textOf(utf16(L"\u041f\u0440\u0438\u0432\u0435\u0442, \u043c\u0438\u0440", true, true));
    CHECK(info.coding == dump::Coding::utf16le);   // with a mark any script will do

    // A cut in the middle of a 16-bit unit is damage for a whole file and a truncated read for a sample
    auto odd = utf16(L"Hello", true, true);
    odd.push_back(std::byte{'x'});
    CHECK(textOf(odd, true).coding == dump::Coding::binary);
    CHECK(textOf(odd, false).coding == dump::Coding::utf16le);
}

EVE_TEST(dump_text_refuses_binary_data) {
    CHECK(!textOf(fx::noise(1000)).text());
    CHECK(!textOf(Buffer(100)).text());
    CHECK(!textOf(fx::peImage(false, 512)).text());
    CHECK(!textOf(buffer("text with a NUL\0 in it"sv)).text());
    auto longer = fx::prose(2000);
    longer[1000] = std::byte{0};
    CHECK(!textOf(longer).text());   // one NUL is enough: text files have none
    const auto marked16 = utf16(L"Hello", true, true);
    CHECK(!textOf(Bytes(marked16).first(2)).text());
    CHECK(!textOf({}).text());
    CHECK(!textOf(buffer("\xef\xbb\xbf")).text());
    // UTF-32 is not UTF-16 with extra zeros
    CHECK(!textOf(fx::raw({0xff, 0xfe, 0, 0, 'h', 0, 0, 0, 'i', 0, 0, 0})).text());
}

EVE_TEST(dump_text_tolerates_a_few_control_characters) {
    for (const auto [controls, text] : {std::pair{29, true}, std::pair{30, false}}) {
        auto sample = fx::prose(1000);
        for (int i = 0; i < controls; ++i) sample[static_cast<size_t>(i) * 30 + 5] = std::byte{1};
        CHECK(textOf(sample).text() == text);
    }
    // Tabs, line breaks, form feeds and escape characters are text
    auto sample = fx::prose(1000);
    for (size_t i = 0; i < 100; ++i) sample[i * 9] = static_cast<std::byte>(i % 2 ? '\t' : '\f');
    CHECK(textOf(sample).text());
}

EVE_TEST(dump_text_cut_sequences_depend_on_the_sample) {
    auto sample = buffer("a\xc3\xa9 and some more ordinary text around it");
    sample.push_back(std::byte{0xe2});   // the first two bytes of a three-byte sequence
    sample.push_back(std::byte{0x82});
    CHECK(textOf(sample, false).coding == dump::Coding::utf8);   // the file goes on: the read stopped here
    CHECK(textOf(sample, true).coding == dump::Coding::latin1);  // the file ends here: the bytes are damage
}

EVE_TEST(dump_text_flavors) {
    CHECK(flavorOf(R"({"name": "value", "list": [1, 2, 3]})") == dump::Flavor::json);
    CHECK(flavorOf("<?xml version=\"1.0\"?>\n<root><item id=\"1\"/></root>\n") == dump::Flavor::xml);
    CHECK(flavorOf("<!DOCTYPE html>\n<html><head><title>t</title></head><body><p>hi</p></body></html>\n") == dump::Flavor::html);
    CHECK(flavorOf("id,name,city\n1,Ann,Paris\n2,Bob,Rome\n3,Eve,Oslo\n") == dump::Flavor::comma);
    CHECK(flavorOf("id;name;city\r\n1;Ann;Paris\r\n2;Bob;Rome\r\n3;Eve;Oslo\r\n") == dump::Flavor::semicolon);
    CHECK(flavorOf("id\tname\tcity\n1\tAnn\tNew York\n2\tBob\tRome\n3\tEve\tOslo\n") == dump::Flavor::tab);
    CHECK(flavorOf("id|name|city\n1|Ann|Paris\n2|Bob|Rome\n3|Eve|Oslo\n") == dump::Flavor::pipe);
    // Decimal commas do not make a semicolon table a comma table
    CHECK(flavorOf("id;price;city\n1;2,50;Paris\n2;3,75;Rome\n3;1,20;Oslo\n4;9,99;Lyon\n") == dump::Flavor::semicolon);
    // Sentences with a comma each are prose, and two lines are not a table
    CHECK(flavorOf("Hello, world. How are you, my friend?\nFine, thanks. And you, sir?\nVery well, indeed. Good, good.\n") ==
          dump::Flavor::plain);
    CHECK(flavorOf("a,b,c\n1,2,3\n") == dump::Flavor::plain);
    CHECK(flavorOf("just one line") == dump::Flavor::plain);
    // A table in UTF-16 is recognised, but pipes are not a separator the code viewer knows there
    CHECK(textOf(utf16(L"id,name\n1,Ann\n2,Bob\n3,Eve\n", true, true)).flavor == dump::Flavor::comma);
    CHECK(textOf(utf16(L"id|name\n1|Ann\n2|Bob\n3|Eve\n", true, true)).flavor == dump::Flavor::plain);
    // Binary data has no flavor
    CHECK(textOf(fx::noise(500)).flavor == dump::Flavor::plain);

    CHECK(dump::separatorOf(dump::Flavor::comma) == L',' && dump::separatorOf(dump::Flavor::semicolon) == L';');
    CHECK(dump::separatorOf(dump::Flavor::tab) == L'\t' && dump::separatorOf(dump::Flavor::pipe) == L'|');
    CHECK(dump::separatorOf(dump::Flavor::json) == 0 && dump::separatorOf(dump::Flavor::plain) == 0);
    CHECK(dump::flavorName(dump::Flavor::comma) == L"Comma-separated values");
    CHECK(dump::flavorName(dump::Flavor::plain) == L"Plain text");
    const dump::TextInfo tabbed{.coding = dump::Coding::utf8, .flavor = dump::Flavor::tab};
    const dump::TextInfo structured{.coding = dump::Coding::utf8, .flavor = dump::Flavor::json};
    CHECK(tabbed.table() && !structured.table());
}

// ---- Statistics ---------------------------------------------------------------------------------------------------
EVE_TEST(dump_stats_entropy_and_printable_share) {
    auto stats = dump::measure(Buffer(4096));
    CHECK(stats.entropy == 0 && stats.printable == 0);
    stats = dump::measure({});
    CHECK(stats.entropy == 0 && stats.printable == 0);

    stats = dump::measure(fx::noise(65536));
    CHECK(stats.entropy > 7.95 && stats.entropy <= 8.0);
    CHECK(stats.printable > 0.3 && stats.printable < 0.45);   // 95 + 3 of 256 values

    stats = dump::measure(fx::prose(4096));
    CHECK(stats.entropy > 3.5 && stats.entropy < 5.2);
    CHECK(stats.printable == 1.0);

    Buffer alternating(1000);
    for (size_t i = 0; i < alternating.size(); i += 2) alternating[i] = std::byte{0xff};
    stats = dump::measure(alternating);
    CHECK(std::abs(stats.entropy - 1.0) < 1e-9 && stats.printable == 0);

    stats = dump::measure(fx::ramp(1024));   // every value equally often
    CHECK(std::abs(stats.entropy - 8.0) < 1e-9);

    stats = dump::measure(buffer("Tab\there\r\nand a line\n"));
    CHECK(stats.printable == 1.0);
    stats = dump::measure(fx::raw({0x41, 0x7f, 0x01, 0x42}));   // DEL and SOH are not printable
    CHECK(std::abs(stats.printable - 0.5) < 1e-9);
}

// ---- Numbers as text ----------------------------------------------------------------------------------------------
EVE_TEST(dump_numbers_in_english_and_french) {
    const auto en = take(Language::parse("en")), fr = take(Language::parse("fr"));
    CHECK(dump::groupedNumber(0, en) == L"0" && dump::groupedNumber(999, en) == L"999");
    CHECK(dump::groupedNumber(1000, en) == L"1,000" && dump::groupedNumber(1234567, en) == L"1,234,567");
    CHECK(dump::groupedNumber(1234567, fr) == L"1\u00a0234\u00a0567");
    CHECK(dump::groupedNumber(UINT64_MAX, en) == L"18,446,744,073,709,551,615");

    CHECK(dump::bytesLine(0, en) == L"0 bytes" && dump::bytesLine(1, en) == L"1 byte");
    CHECK(dump::bytesLine(1234, en) == L"1,234 bytes");
    CHECK(dump::bytesLine(0, fr) == L"0\u00a0octet" && dump::bytesLine(1, fr) == L"1\u00a0octet");
    CHECK(dump::bytesLine(2, fr) == L"2\u00a0octets" && dump::bytesLine(1234, fr) == L"1\u00a0234\u00a0octets");

    CHECK(dump::decimalText(4.257, 2, en) == L"4.26" && dump::decimalText(4.257, 2, fr) == L"4,26");
    CHECK(dump::decimalText(8.0, 1, en) == L"8.0" && dump::decimalText(0, 2, fr) == L"0,00");
    CHECK(dump::percentText(0.123, en) == L"12%" && dump::percentText(0.123, fr) == L"12\u00a0%");
    CHECK(dump::percentText(1.0, en) == L"100%" && dump::percentText(0, en) == L"0%");
}

// ---- Hex rows -----------------------------------------------------------------------------------------------------
EVE_TEST(dump_hex_text_groups_bytes) {
    const auto ramp = fx::ramp(40);
    const Bytes all = ramp;
    CHECK(dump::hexText(all.first(16), 16) == L"00 01 02 03  04 05 06 07  08 09 0A 0B  0C 0D 0E 0F");
    CHECK(dump::hexText(all.first(8), 8) == L"00 01 02 03  04 05 06 07");
    CHECK(dump::hexText(all.first(16), 32) == L"00 01 02 03 04 05 06 07  08 09 0A 0B 0C 0D 0E 0F");   // groups of 8 at 32 per row
    CHECK(dump::hexText(all.subspan(32, 8), 16) == L"20 21 22 23  24 25 26 27");
    CHECK(dump::hexText(all.first(5), 16) == L"00 01 02 03  04");   // a short last row has no padding
    CHECK(dump::hexText({}, 16).empty());
    CHECK(dump::hexText(fx::raw({0xde, 0xad, 0xbe, 0xef}), 16) == L"DE AD BE EF");
    CHECK(dump::groupSize(8) == 4 && dump::groupSize(16) == 4 && dump::groupSize(32) == 8);

    CHECK(dump::glyphText({}).empty());
    CHECK(dump::glyphText(buffer("Hi\x01\x7f\xe9\xa0\xad")) == L"Hi..\u00e9..");
    CHECK(dump::glyphOf(std::byte{'A'}) == L'A' && dump::glyphOf(std::byte{0}) == L'.');
    CHECK(dump::glyphOf(std::byte{0x7f}) == L'.' && dump::glyphOf(std::byte{0x80}) == L'.');
    CHECK(dump::glyphOf(std::byte{0xa0}) == L'.' && dump::glyphOf(std::byte{0xad}) == L'.');
    CHECK(dump::glyphOf(std::byte{0xa1}) == L'\u00a1' && dump::glyphOf(std::byte{0xff}) == L'\u00ff');
}

EVE_TEST(dump_hex_ink_classes) {
    CHECK(dump::inkOf(std::byte{0}) == dump::Ink::zero);
    CHECK(dump::inkOf(std::byte{'A'}) == dump::Ink::text && dump::inkOf(std::byte{0x20}) == dump::Ink::text);
    CHECK(dump::inkOf(std::byte{0x0a}) == dump::Ink::control && dump::inkOf(std::byte{0x7f}) == dump::Ink::control);
    CHECK(dump::inkOf(std::byte{0x80}) == dump::Ink::high && dump::inkOf(std::byte{0xff}) == dump::Ink::high);
}

EVE_TEST(dump_hex_offsets) {
    CHECK(dump::offsetDigits(0) == 8 && dump::offsetDigits(0xffffffffull) == 8 && dump::offsetDigits(0x100000000ull) == 12);
    CHECK(dump::offsetText(0x1a2b, 8) == L"00001A2B");
    CHECK(dump::offsetText(0x123456789a, 12) == L"00123456789A");
    CHECK(dump::offsetText(0xffff, 4) == L"FFFF");
    CHECK(dump::rowCount(0, 16) == 0 && dump::rowCount(1, 16) == 1 && dump::rowCount(16, 16) == 1);
    CHECK(dump::rowCount(17, 16) == 2 && dump::rowCount(5ull << 30, 16) == (5ull << 30) / 16);
}

// ---- Layout -------------------------------------------------------------------------------------------------------
EVE_TEST(dump_layout_always_fits_the_pane) {
    const auto fonts = dump::draw::probeFonts();
    for (const UINT dpi : {96u, 144u, 192u})
        for (const uint64_t size : {uint64_t{1}, uint64_t{1} << 20, uint64_t{5} << 30}) {
            unsigned before = 0;
            for (UINT width = 240; width <= 1700; width += 20) {
                const auto l = dump::layoutOf({width, 900, dpi}, size, fonts.ratio);
                CHECK(l.perRow == 4 || l.perRow == 8 || l.perRow == 16 || l.perRow == 32);
                CHECK(l.xEnd() <= float(width) + 1.f);   // nothing is drawn beyond the right edge
                CHECK(l.capacity >= 1 && l.reportCapacity >= l.capacity);
                CHECK(l.digits == (size > 0xffffffffull ? 12u : 8u));
                CHECK(l.bodyTop == l.bandHeight + l.headHeight && l.step >= 1.f);
                CHECK(l.perRow >= before);   // a wider pane never shows fewer bytes per row
                before = l.perRow;
            }
        }
}

EVE_TEST(dump_layout_shows_sixteen_bytes_in_a_typical_pane) {
    const auto l = fx::layoutFor({760, 900, 96}, 1 << 20);
    CHECK(l.perRow == 16 && l.group == 4 && l.digits == 8);
    CHECK(l.xHex() > l.xOffset() && l.xGlyph() > l.xHex() && l.xEnd() > l.xGlyph());
    CHECK(fx::layoutFor({1400, 900, 96}, 1 << 20).perRow == 32);
    CHECK(fx::layoutFor({240, 900, 96}, 1 << 20).perRow <= 8);
    // The same pane at 150% holds fewer bytes per row, in a larger font
    const auto scaled = fx::layoutFor({760, 900, 144}, 1 << 20);
    CHECK(scaled.perRow <= l.perRow && scaled.font > l.font && scaled.scale == 1.5f);
    // A page too small for the header and one row still shows a row
    CHECK(dump::layoutOf({760, 10, 96}, 100, dump::consolasRatio).capacity == 1);
}
}
