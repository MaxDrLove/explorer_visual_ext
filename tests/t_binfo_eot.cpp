#include "binfo_fixtures.h"

// Embedded OpenType fonts: the fields of the header, permissions and flags in words, and the sfnt font inside.
namespace {
using namespace tests;
using namespace tests::bfx;

constexpr uint32_t version10 = 0x00010000, version21 = 0x00020001;
constexpr uint64_t MiB = 1024 * 1024;

// One record of an sfnt name table: platform, language, name id and the raw bytes of the string.
struct Record {
    uint16_t platform, language, id;
    Buffer text;
};
Buffer namesOf(const std::vector<Record>& records) {
    Out table, strings;
    table.b16(0).b16(records.size()).b16(6 + 12 * records.size());
    for (const auto& r : records) {
        table.b16(r.platform).b16(r.platform == 0 ? 3 : 1).b16(r.language).b16(r.id).b16(r.text.size()).b16(strings.here());
        strings.raw(r.text);
    }
    return table.raw(strings.data).data;
}
Buffer utf16be(std::wstring_view text) {
    Out out;
    for (const wchar_t c : text) out.b16(c);
    return out.data;
}
EotFont withFont(Buffer font) {
    EotFont spec;
    spec.font = std::move(font);
    return spec;
}
std::wstring textOf(const Block& block) { return fieldsText(block) + tableText(block); }

EVE_TEST(binfo_eot_reports_the_header_and_the_font_inside) {
    const auto report = reportOf(eotFile());
    CHECK(!report.partial);
    expectText(report.kind, L"Embedded OpenType font, version 2.2");
    expectText(titlesOf(report), L"Summary | Font data");
    expectText(fieldsText(blockOf(report, L"Summary")),
               L"Format version: 2.2\n"
               L"Family: Test Sans\n"
               L"Style: Regular\n"
               L"Version: Version 1.000\n"
               L"Full name: Test Sans Regular\n"
               L"Weight: 400\n"
               L"Italic: No\n"
               L"Charset: 1\n"
               L"Embedding permissions: Installable\n"
               L"Flags: None\n"
               L"Font data size: 336 bytes\n"
               L"Total size: 590 bytes\n"
               L"Root string: https://example.test/\n"
               L"PANOSE: 01 02 03 04 05 06 07 08 09 0A\n"
               L"Unicode ranges: 0x11111111 0x22222222 0x33333333 0x44444444\n");
    const auto& font = blockOf(report, L"Font data");
    expectText(fieldsText(font),
               L"Format: TrueType\n"
               L"Tables: 3\n"
               L"Copyright: (c) Test Foundry\n"
               L"Designer: Ada Lovelace\n"
               L"License URL: https://license.example.test/\n");
    expectHead(font, {L"Tag", L"Offset", L"Length"});
    expectRows(font, {{L"cmap", L"0x0000003C", L"32"}, {L"head", L"0x0000005C", L"54"}, {L"name", L"0x00000094", L"186"}});
    CHECK(font.table.right == (std::vector<bool>{false, true, true}));
    CHECK(font.table.omitted == 0);
}

EVE_TEST(binfo_eot_older_versions_have_fewer_fields) {
    EotFont spec;
    spec.version = version21;
    const auto v21 = reportOf(eotFile(spec));
    CHECK(!v21.partial);
    expectText(v21.kind, L"Embedded OpenType font, version 2.1");
    expectText(valueOf(v21, L"Summary", L"Format version"), L"2.1");
    expectText(valueOf(v21, L"Summary", L"Root string"), L"https://example.test/");

    spec.version = version10;
    const auto v10 = reportOf(eotFile(spec));
    CHECK(!v10.partial);
    expectText(v10.kind, L"Embedded OpenType font, version 1.0");
    expectText(valueOf(v10, L"Summary", L"Format version"), L"1.0");
    CHECK(!fieldOf(blockOf(v10, L"Summary"), L"Root string"));
    expectText(valueOf(v10, L"Summary", L"Full name"), L"Test Sans Regular");
    expectRows(blockOf(v10, L"Font data"), {{L"cmap", L"0x0000003C", L"32"}, {L"head", L"0x0000005C", L"54"}, {L"name", L"0x00000094", L"186"}});
}

EVE_TEST(binfo_eot_leaves_out_what_the_file_does_not_say) {
    EotFont spec;
    spec.family = spec.style = spec.versionName = spec.fullName = spec.root = L"";
    const auto report = reportOf(eotFile(spec));
    CHECK(!report.partial);
    const auto& summary = blockOf(report, L"Summary");
    for (const auto* label : {L"Family", L"Style", L"Version", L"Full name", L"Root string"}) CHECK(!fieldOf(summary, label));
    CHECK(fieldOf(summary, L"Weight") && fieldOf(summary, L"PANOSE"));
}

EVE_TEST(binfo_eot_spells_out_permissions) {
    const std::vector<std::pair<uint16_t, std::wstring>> expected = {
        {0x0000, L"Installable"},
        {0x0002, L"Restricted license"},
        {0x0004, L"Preview and print"},
        {0x0008, L"Editable"},
        {0x000e, L"Restricted license"},   // the strictest bit wins
        {0x000c, L"Preview and print"},
        {0x0100, L"Installable, no subsetting"},
        {0x0200, L"Installable, bitmaps only"},
        {0x0304, L"Preview and print, no subsetting, bitmaps only"},
    };
    for (const auto& [fsType, text] : expected) {
        EotFont spec;
        spec.fsType = fsType;
        expectText(valueOf(reportOf(eotFile(spec)), L"Summary", L"Embedding permissions"), text);
    }
}

EVE_TEST(binfo_eot_names_the_flags_and_the_kind_of_the_file) {
    struct Case {
        uint32_t flags;
        std::wstring names, kind;
    };
    const std::vector<Case> cases = {
        {0x0, L"None", L"Embedded OpenType font, version 2.2"},
        {0x1, L"Subset", L"Embedded OpenType font, version 2.2"},
        {0x4, L"MicroType Express compression", L"Embedded OpenType font, version 2.2, compressed"},
        {0x10000000, L"XOR encrypted", L"Embedded OpenType font, version 2.2, encrypted"},
        {0x10000004, L"MicroType Express compression, XOR encrypted", L"Embedded OpenType font, version 2.2, compressed and encrypted"},
        {0xf1, L"Subset, Fail if variation simulated, EUDC embedded, Validation tests, Web object", L"Embedded OpenType font, version 2.2"},
    };
    for (const auto& c : cases) {
        EotFont spec;
        spec.flags = c.flags;
        const auto report = reportOf(eotFile(spec));
        expectText(valueOf(report, L"Summary", L"Flags"), c.names);
        expectText(report.kind, c.kind);
    }
}

EVE_TEST(binfo_eot_gives_the_weight_style_and_character_set) {
    EotFont spec;
    spec.weight = 700;
    spec.italic = 1;
    spec.charset = 128;
    const auto report = reportOf(eotFile(spec));
    expectText(valueOf(report, L"Summary", L"Weight"), L"700");
    expectText(valueOf(report, L"Summary", L"Italic"), L"Yes");
    expectText(valueOf(report, L"Summary", L"Charset"), L"128");
}

EVE_TEST(binfo_eot_does_not_decode_compressed_font_data) {
    EotFont spec;
    spec.flags = 0x4;
    spec.font = randomBytes(300, 5);
    const auto report = reportOf(eotFile(spec));
    CHECK(!report.partial);
    const auto& font = blockOf(report, L"Font data");
    expectText(fieldsText(font), L"Format: Compressed with MicroType Express (not decoded)\n");
    CHECK(font.table.rows.empty() && font.table.head.empty());
    expectText(valueOf(report, L"Summary", L"Font data size"), L"300 bytes");
}

EVE_TEST(binfo_eot_reads_xor_encrypted_font_data) {
    const auto plain = reportOf(eotFile());
    EotFont spec;
    spec.flags = 0x10000000;
    const auto encrypted = reportOf(eotFile(spec));
    CHECK(!encrypted.partial);
    expectText(textOf(blockOf(encrypted, L"Font data")), textOf(blockOf(plain, L"Font data")));
    expectText(valueOf(encrypted, L"Summary", L"Flags"), L"XOR encrypted");
}

EVE_TEST(binfo_eot_tells_the_sfnt_formats_apart) {
    auto formatOf = [](uint32_t version) {
        EotFont spec;
        spec.font = sfnt({{"head", Buffer(54)}}, version);
        const auto report = reportOf(eotFile(spec));
        const auto& font = blockOf(report, L"Font data");
        return fieldOf(font, L"Format").value_or(L"-") + (fieldOf(font, L"Tables") ? L" (tables listed)" : L"");
    };
    expectText(formatOf(0x00010000), L"TrueType (tables listed)");
    expectText(formatOf(0x74727565), L"TrueType (tables listed)");
    expectText(formatOf(0x4f54544f), L"OpenType (CFF) (tables listed)");
    // A collection or anything else is named but its tables are not walked.
    expectText(formatOf(0x74746366), L"TrueType collection");
    expectText(formatOf(0x12345678), L"Unknown");
}

EVE_TEST(binfo_eot_font_names_prefer_windows_english) {
    auto copyright = [](const std::vector<Record>& records) {
        const auto report = reportOf(eotFile(withFont(sfnt({{"name", namesOf(records)}}))));
        return fieldOf(blockOf(report, L"Font data"), L"Copyright").value_or(L"-");
    };
    expectText(copyright({{3, 0x407, 0, utf16be(L"Deutsch")}, {3, 0x409, 0, utf16be(L"English")}}), L"English");
    expectText(copyright({{1, 0, 0, buffer("Mac Roman")}, {3, 0x407, 0, utf16be(L"Deutsch")}}), L"Deutsch");
    expectText(copyright({{1, 0, 0, buffer("Mac Roman")}, {0, 0, 0, utf16be(L"Unicode")}}), L"Unicode");
    expectText(copyright({{1, 0, 0, buffer("Mac Roman")}}), L"Mac Roman");
    // Another name, or an empty string, is no copyright.
    expectText(copyright({{3, 0x409, 1, utf16be(L"Family")}}), L"-");
    expectText(copyright({{3, 0x409, 0, {}}}), L"-");
    expectText(copyright({{3, 0x409, 0, {}}, {1, 0, 0, buffer("Mac")}}), L"Mac");
}

EVE_TEST(binfo_eot_lists_sixty_four_tables_at_most) {
    std::vector<std::pair<std::string, Buffer>> tables;
    for (size_t i = 0; i < 100; ++i) tables.emplace_back(numbered("t", i, 3), Buffer(4));
    const auto report = reportOf(eotFile(withFont(sfnt(tables))));
    const auto& font = blockOf(report, L"Font data");
    expectText(fieldOf(font, L"Tables").value_or(L"-"), L"100");
    CHECK(font.table.rows.size() == 64);
    CHECK(font.table.omitted == 36);
    expectText(font.table.rows.front().at(0), L"t000");
    expectText(font.table.rows.back().at(0), L"t063");
    CHECK(report.partial);
}

EVE_TEST(binfo_eot_shows_an_unprintable_table_tag_as_question_marks) {
    const auto report = reportOf(eotFile(withFont(sfnt({{"a\x01" "b\xff", Buffer(4)}}))));
    expectRows(blockOf(report, L"Font data"), {{L"a?b?", L"0x0000001C", L"4"}});
}

// ---- What is not an EOT file, and damaged ones --------------------------------------------------------------------
EVE_TEST(binfo_eot_is_recognised_by_its_content_only) {
    const auto good = eotFile();
    CHECK(inspectBytes(good));
    auto patched = [&](size_t at, uint64_t value, size_t count) {
        auto copy = good;
        put(copy, at, value, count);
        return copy;
    };
    CHECK(!inspectBytes(patched(34, 0x1234, 2)));         // the magic number
    CHECK(!inspectBytes(patched(8, 0x00030000, 4)));      // the version
    CHECK(!inspectBytes(patched(8, 0x00020000, 4)));
    CHECK(!inspectBytes(patched(0, 81, 4)));              // a total smaller than the fixed part
    CHECK(!inspectBytes(patched(0, good.size() + 1, 4)));   // a total beyond the file
    CHECK(!inspectBytes(Buffer(good.begin(), good.begin() + 81)));
    CHECK(!inspectBytes(Buffer(400)));

    // Bytes after the total belong to something else and are left alone.
    auto longer = good;
    longer.resize(good.size() + 100, std::byte{0x7a});
    const auto report = reportOf(longer);
    CHECK(!report.partial);
    expectText(valueOf(report, L"Summary", L"Total size"), L"590 bytes");
}

EVE_TEST(binfo_eot_reports_names_that_do_not_fit_as_partial) {
    auto damaged = eotFile();
    put(damaged, 82, 0xfff0, 2);   // the family name claims 65,520 bytes
    const auto report = reportOf(damaged);
    CHECK(report.partial);
    const auto& summary = blockOf(report, L"Summary");
    CHECK(!fieldOf(summary, L"Family") && !fieldOf(summary, L"Style"));
    CHECK(fieldOf(summary, L"Weight"));   // the fixed part still shows
}

EVE_TEST(binfo_eot_reports_a_font_data_size_it_cannot_honour_as_partial) {
    auto tooBig = eotFile();
    put(tooBig, 4, 0x7fffffff, 4);
    const auto big = reportOf(tooBig);
    CHECK(big.partial);
    CHECK(!findBlock(big, L"Font data"));
    expectText(valueOf(big, L"Summary", L"Family"), L"Test Sans");

    auto none = eotFile();
    put(none, 4, 0, 4);
    const auto empty = reportOf(none);
    CHECK(empty.partial);
    CHECK(!findBlock(empty, L"Font data"));
}

EVE_TEST(binfo_eot_reports_a_table_directory_that_is_cut_short_as_partial) {
    auto font = sampleFont();
    putBE(font, 4, 5000, 2);   // 5,000 tables where the data holds three
    const auto report = reportOf(eotFile(withFont(font)));
    CHECK(report.partial);
    const auto& block = blockOf(report, L"Font data");
    expectText(fieldOf(block, L"Tables").value_or(L"-"), L"5,000");
    CHECK(block.table.rows.size() <= 64);

    // A font too short for its own header.
    const auto stub = reportOf(eotFile(withFont(Buffer(8))));
    CHECK(stub.partial);
    CHECK(blockOf(stub, L"Font data").fields.empty());
}

EVE_TEST(binfo_eot_survives_a_name_table_that_points_outside_itself) {
    auto names = namesOf({{3, 0x409, 0, utf16be(L"Copyright text")}});
    putBE(names, 14, 0xffff, 2);   // the length of the string
    putBE(names, 16, 0xffff, 2);   // and its offset
    const auto report = reportOf(eotFile(withFont(sfnt({{"name", names}}))));
    CHECK(!fieldOf(blockOf(report, L"Font data"), L"Copyright"));

    auto records = namesOf({{3, 0x409, 0, utf16be(L"Copyright text")}});
    putBE(records, 2, 0xffff, 2);   // far more records than the table holds
    const auto many = reportOf(eotFile(withFont(sfnt({{"name", records}}))));
    expectText(fieldOf(blockOf(many, L"Font data"), L"Copyright").value_or(L"-"), L"Copyright text");
}

EVE_TEST(binfo_eot_strips_control_and_bidirectional_characters_from_names) {
    EotFont spec;
    spec.family = std::wstring(L"Ev") + L'\x01' + L"il" + L'\u202e' + L"Sans";
    expectText(valueOf(reportOf(eotFile(spec)), L"Summary", L"Family"), L"Ev ilSans");
}

EVE_TEST(binfo_eot_reads_only_a_bounded_part_of_a_huge_file) {
    // A header that claims 3 GB of font data in a 3 GB stream, the font starting at the real one: the header, the names
    // and one table directory are read, not the font.
    const uint64_t total = 3ull << 30, fontAt = 254;
    auto eot = eotFile();
    put(eot, 0, total, 4);
    put(eot, 4, total - fontAt, 4);
    Probe stream(eot, total);
    const auto report = inspectWithin(stream, stream.size(), stream.head(), unlimited);
    CHECK(report);
    CHECK(!report->partial);
    expectText(valueOf(*report, L"Summary", L"Total size"), L"3,221,225,472 bytes");
    expectText(valueOf(*report, L"Font data", L"Tables"), L"3");
    CHECK(stream.total <= 4 * MiB && stream.longest <= MiB);
}
}
