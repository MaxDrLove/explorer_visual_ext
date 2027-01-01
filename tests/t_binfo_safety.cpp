#include "binfo_fixtures.h"
#include <thread>

// Files that lie about themselves: cut short, damaged at random, with tables that loop or point far away, in streams that
// fail, stall or are gigabytes long. Whatever the file says, the inspection reads little, ends, and reports what it drew.
namespace {
using namespace tests;
using namespace tests::bfx;

constexpr uint64_t GiB = 1024 * MiB;
constexpr size_t sectionVirtualSize = 8, sectionRawSize = 16;   // where they lie in a section header

uint64_t peek(const Buffer& data, size_t at, size_t count) {
    uint64_t value = 0;
    for (size_t i = 0; i < count; ++i) value |= uint64_t{std::to_integer<uint8_t>(data.at(at + i))} << (8 * i);
    return value;
}
size_t fileOffsetOf(const Buffer& pe, uint32_t rva) {
    const size_t table = 0x98 + peek(pe, 0x94, 2), count = peek(pe, 0x86, 2);
    for (size_t i = 0; i < count; ++i) {
        const size_t at = table + 40 * i;
        const uint64_t address = peek(pe, at + 12, 4), size = peek(pe, at + 16, 4), raw = peek(pe, at + 20, 4);
        if (rva >= address && rva - address < size) return static_cast<size_t>(raw + (rva - address));
    }
    throw std::runtime_error("RVA outside the sections");
}
// Where the data of directory `slot` of a built image is in the file.
size_t directoryAt(const Buffer& pe, Slot slot) {
    const size_t first = 0x98 + (peek(pe, 0x98, 2) == 0x20b ? 112 : 96);
    return fileOffsetOf(pe, static_cast<uint32_t>(peek(pe, first + 8 * slot, 4)));
}

const eve::Language& english() {
    static const eve::Language words = language("en");
    return words;
}
// What the hex view does: the public entry point, with the head of the stream.
std::optional<Report> inspectStream(const Probe& stream, bool withHead = true) {
    return eve::binfo::inspect(stream, stream.size(), withHead ? stream.head() : Bytes{}, english());
}
void checkReads(const Probe& stream, Where where = Where::current()) {
    if (stream.total > 4 * MiB || stream.longest > MiB || stream.beyond)
        throw complaint(where, std::format("{} bytes read in {} reads, the longest {}, {} past the end", stream.total, stream.reads, stream.longest, stream.beyond));
}
// Inspects `data` however the test says, and checks what came of it.
std::optional<Report> inspectChecked(const Buffer& data, bool withHead = true, Where where = Where::current()) {
    Probe stream(data);
    auto report = inspectStream(stream, withHead);
    checkReads(stream, where);
    if (report) checkReport(*report, L"Summary", where);
    return report;
}

// Values that break sizes, counts and RVAs: zero, one, alignment, the edges of 16, 31 and 32 bits.
constexpr uint32_t extremes[] = {0, 1, 0x10, 0x10000, 0x7fffffff, 0x80000000, 0xfffffff0, 0xffffffff};
constexpr uint32_t fewExtremes[] = {0, 0x80000000, 0xffffffff};
constexpr uint32_t oneExtreme[] = {0xffffffff};

// Each 4-byte field of [from, from + length) of `image` in turn set to each of `values`, and the result inspected.
template<size_t N> void sweep(const Buffer& image, size_t from, size_t length, const uint32_t (&values)[N], bool withHead = true) {
    for (size_t at = from; at + 4 <= from + length && at + 4 <= image.size(); at += 4)
        for (const uint32_t value : values) {
            if (peek(image, at, 4) == value) continue;
            Buffer data = image;
            put(data, at, value, 4);
            try {
                inspectChecked(data, withHead);
            } catch (const std::exception& e) {
                throw std::runtime_error(std::format("field at {:#x} set to {:#x}: {}", at, value, e.what()));
            }
        }
}

Buffer damaged(const Buffer& original, std::mt19937& rng) {
    Buffer data = original;
    for (size_t edits = 1 + rng() % 6; edits; --edits) {
        const size_t reach = (rng() & 1) ? std::min<size_t>(data.size(), 0x400) : data.size();   // half of the edits are in the headers
        const size_t at = rng() % (reach - 4);
        switch (rng() % 3) {
        case 0: data[at] ^= static_cast<std::byte>(1u << (rng() % 8)); break;
        case 1: data[at] = static_cast<std::byte>(rng()); break;
        default: put(data, at, extremes[rng() % std::size(extremes)], (rng() & 1) ? 4 : 2); break;
        }
    }
    return data;
}
void hammer(const Buffer& original, uint32_t seed, int rounds) {
    std::mt19937 rng(seed);
    for (int round = 0; round < rounds; ++round) {
        const Buffer data = damaged(original, rng);
        try {
            inspectChecked(data, round % 2 == 0);
        } catch (const std::exception& e) {
            throw std::runtime_error(std::format("seed {}, round {}: {}", seed, round, e.what()));
        }
    }
}

// An import table of `functions` names that lie 16 KiB apart in a section that claims `span` bytes: each name costs a
// read of its own, and the file holds none of them (a Probe over it supplies zeros).
Buffer scattered(bool pe64, size_t functions, uint64_t span) {
    Image image(pe64, false);
    auto& idata = image.section(".idata");
    auto& remote = image.section(".remote");
    remote.out.zeros(0x200);
    std::vector<Import> imports;
    imports.reserve(functions);
    for (size_t i = 0; i < functions; ++i) imports.push_back({"", 0, 0, remote.rva + static_cast<uint32_t>(i) * 0x4000});
    addImports(image, idata, {{"FAR.dll", imports}});
    Buffer file = image.build();
    put(file, image.headerOffset(2) + sectionVirtualSize, span, 4);
    put(file, image.headerOffset(2) + sectionRawSize, span, 4);
    return file;
}

// Small files that hold one kind of table each: sweeping a table costs an inspection per value, and a debug build
// spends about a millisecond on each even for the smallest file.
Buffer exportsImage(bool pe64) {
    Image image(pe64, true);
    addExports(image, image.section(".edata"), "lie.dll", {{"Alpha", 1}, {"Beta", 2}, {"", 3}, {"Fwd", 4, "NTDLL.RtlFwd"}});
    return image.build();
}
Buffer importsImage(bool pe64) {
    Image image(pe64, false);
    auto& idata = image.section(".idata");
    addImports(image, idata, {{"KERNEL32.dll", {{"CreateFileW", 0x1a2}, {"", 0, 17}}}, {"USER32.dll", {{"MessageBoxW", 5}}}});
    addDelayImports(image, idata, {{"ADVAPI32.dll", {{"RegOpenKeyExW", 0x31}}}});
    image.bound = {"KERNEL32.dll"};
    return image.build();
}
// The debug directory, the load configuration and the .NET header with its metadata root.
Buffer managedImage() {
    Image image(true, false);
    auto& rdata = image.section(".rdata");
    addDebug(image, rdata, {.repro = true, .cet = true});
    addLoadConfig(image, rdata);
    addClr(image, rdata);
    return image.build();
}
Buffer resourcesImage(const Buffer& version) {
    Image image(true, false);
    addResources(image, image.section(".rsrc"),
                 {{.type = 16, .data = version}, {.type = 24, .id = 2, .data = manifestXml("asInvoker")}, {.type = 14, .id = 1, .data = Buffer(16)}, {.type = 3, .id = 1, .data = Buffer(16)}});
    return image.build();
}

// ---- What is recognised ---------------------------------------------------------------------------------------------
EVE_TEST(binfo_safety_content_that_is_no_pe_or_eot_is_not_recognised) {
    CHECK(!inspectBytes(buffer("MZ")));
    CHECK(!inspectBytes(buffer(std::string(0x3f, 'M'))));
    CHECK(!inspectBytes(Buffer(4096)));
    CHECK(!inspectBytes(randomBytes(70000, 3)));
    CHECK(!inspectBytes(buffer("PK\x03\x04 this is a zip file and no program")));

    // A DOS header that points nowhere useful.
    const Buffer image = richImage();
    for (const uint32_t pointer : {0u, 3u, 4u, 0x7fu, 0x81u, 0x400u, 0x4000u, 0x7ffffff8u, 0xffffffffu}) {
        auto data = image;
        put(data, 0x3c, pointer, 4);
        CHECK(!inspectBytes(data));
    }
    auto noSignature = image;
    put(noSignature, 0x80, 0x00014550, 4);   // "PE\0\1"
    CHECK(!inspectBytes(noSignature));
    auto noDos = image;
    noDos[0] = std::byte{'Z'};
    CHECK(!inspectBytes(noDos));
}

EVE_TEST(binfo_safety_a_file_that_is_nothing_is_rejected_without_reading) {
    Probe empty(Bytes{});
    CHECK(!inspectStream(empty));
    CHECK(empty.reads == 0);

    // Five gigabytes of zeros: the head settles it.
    Probe zeros(Bytes{}, 5 * GiB);
    CHECK(!inspectStream(zeros));
    CHECK(zeros.reads == 0);
    // Without the head it costs one chunk.
    Probe again(Bytes{}, 5 * GiB);
    CHECK(!inspectStream(again, false));
    CHECK(again.reads <= 2 && again.total <= 16 * 1024);
}

EVE_TEST(binfo_safety_a_damaged_header_gives_a_partial_summary) {
    struct Damage {
        size_t at;
        uint64_t value;
        size_t bytes;
    };
    const std::vector<Damage> damages = {
        {0x98, 0x1234, 2},   // the optional header's magic number
        {0x98, 0, 2},
        {0x94, 0x10, 2},     // an optional header too short to hold anything
        {0x94, 0xffff, 2},   // and one that runs past the file
        {0x86, 0xffff, 2},   // 65,535 sections
        {0x86, 97, 2},       // more than the table holds
    };
    for (const bool pe64 : {true, false}) {
        const Buffer image = richImage(pe64);
        for (const auto& d : damages) {
            auto data = image;
            put(data, d.at, d.value, d.bytes);
            const auto report = inspectChecked(data);
            CHECK(report);
            CHECK(report->partial);
        }
        // Without sections nothing can be mapped, but the headers still speak.
        auto none = image;
        put(none, 0x86, 0, 2);
        const auto report = inspectChecked(none);
        CHECK(report);
        expectText(valueOf(*report, L"Summary", L"File type"), L"Library (DLL)");
    }
}

EVE_TEST(binfo_safety_sections_are_capped_and_a_table_beyond_the_file_is_ignored) {
    auto many = richImage();
    put(many, 0x86, 0xffff, 2);
    const auto report = inspectChecked(many);
    CHECK(report && report->partial);
    CHECK(blockOf(*report, L"Sections").table.rows.size() <= 96);

    auto beyond = richImage();
    put(beyond, 0x94, 0xffff, 2);   // the section table starts 64 KiB into a file of a few KiB
    const auto lost = inspectChecked(beyond);
    CHECK(lost && lost->partial);
    CHECK(!findBlock(*lost, L"Sections") || blockOf(*lost, L"Sections").table.rows.empty());
}

// ---- Cut short ---------------------------------------------------------------------------------------------------
EVE_TEST(binfo_safety_every_truncation_of_a_pe_gives_a_sound_report_or_none) {
    for (const bool pe64 : {true, false}) {
        const Buffer image = richImage(pe64);
        const size_t tableEnd = 0x98 + static_cast<size_t>(peek(image, 0x94, 2)) + 40 * static_cast<size_t>(peek(image, 0x86, 2));
        // Every length through the headers, then every 13th.
        for (size_t length = 0; length < image.size(); length += length < 0x1a0 ? 1 : 13) {
            Probe stream(Bytes(image).first(length), length);
            const auto report = inspectStream(stream, length % 2 == 0);   // the head for half of them, the stream for the others
            checkReads(stream);
            CHECK(bool(report) == (length >= 0x98));   // the DOS and PE headers decide it
            if (!report) continue;
            checkReport(*report);
            if (length < tableEnd) CHECK(report->partial);
        }
        CHECK(!inspectChecked(image)->partial);
    }
}

EVE_TEST(binfo_safety_a_truncated_font_is_not_recognised_but_a_longer_file_is) {
    const Buffer font = eotFile();
    for (size_t length = 0; length < font.size(); ++length) CHECK(!inspectChecked(Buffer(font.begin(), font.begin() + length)));
    CHECK(inspectChecked(font));
}

// ---- Damaged ------------------------------------------------------------------------------------------------------
EVE_TEST(binfo_safety_random_damage_never_breaks_a_report) {
    hammer(richImage(true), 11, 150);
    hammer(richImage(false), 12, 150);
    hammer(richImage(true, 20000), 13, 100);
    hammer(eotFile(), 14, 150);
}

EVE_TEST(binfo_safety_headers_with_any_field_set_to_an_extreme_still_report) {
    const Buffer image = richImage(true);
    sweep(image, 0x3c, 4, extremes);                      // where the PE header is
    sweep(image, 0x80, 0x240 - 0x80, fewExtremes);        // the PE header, the optional header and the section table
    sweep(richImage(false), 0x80, 0x240 - 0x80, oneExtreme);   // the same fields in the 32-bit layout
}

EVE_TEST(binfo_safety_export_and_import_directories_with_extreme_fields_still_report) {
    const Buffer exports = exportsImage(true), imports = importsImage(true);
    sweep(exports, directoryAt(exports, exportTable), 40, extremes);
    sweep(exports, directoryAt(exports, exportTable) + 40, 40, fewExtremes);   // the arrays after it
    const size_t importAt = directoryAt(imports, importTable), delayAt = directoryAt(imports, delayTable);
    sweep(imports, importAt, 60, extremes);
    sweep(imports, importAt + 60, 0x60, fewExtremes);   // the name and address tables
    sweep(imports, delayAt, 64, extremes);
    sweep(imports, delayAt + 64, 0x60, fewExtremes);
    sweep(imports, 0x300, 24, extremes);   // the bound import directory

    // Thunks are 4 bytes wide in 32-bit files.
    const Buffer exports32 = exportsImage(false), imports32 = importsImage(false);
    sweep(exports32, directoryAt(exports32, exportTable), 80, oneExtreme);
    sweep(imports32, directoryAt(imports32, importTable), 0xc0, oneExtreme);
    sweep(imports32, directoryAt(imports32, delayTable), 0xa0, oneExtreme);
    sweep(imports32, 0x300, 24, oneExtreme);
}

EVE_TEST(binfo_safety_debug_clr_and_load_configuration_with_extreme_fields_still_report) {
    const Buffer image = managedImage();
    sweep(image, directoryAt(image, debugTable), 28, extremes);
    sweep(image, directoryAt(image, clrTable), 72, extremes);
    sweep(image, directoryAt(image, clrTable) + 72, 24, extremes);   // the metadata root
    sweep(image, directoryAt(image, loadConfigTable), 0x100, fewExtremes);
}

EVE_TEST(binfo_safety_resource_directories_with_extreme_fields_still_report) {
    const Buffer image = resourcesImage(versionInfo({{.strings = {{L"CompanyName", L"Eve Tests"}}}}));
    const size_t root = directoryAt(image, resourceTable);
    sweep(image, root, 0x100, fewExtremes);
    // Entries that point back at the root loop if anything follows them blindly.
    auto loop = image;
    for (size_t at = root + 20; at < root + 16 + 8 * 4; at += 8) put(loop, at, 0x80000000u, 4);
    CHECK(inspectChecked(loop));
}

EVE_TEST(binfo_safety_version_information_with_extreme_lengths_still_reports) {
    const Buffer version = versionInfo({{.strings = {{L"CompanyName", L"Eve Tests"}, {L"FileVersion", L"1.2.3.4"}}}});
    for (size_t at = 0; at + 2 <= std::min<size_t>(version.size(), 0xe0); at += 2)
        for (const uint16_t value : {uint16_t{0}, uint16_t{1}, uint16_t{0x7fff}, uint16_t{0xffff}}) {
            auto data = version;
            put(data, at, value, 2);
            try {
                inspectChecked(resourcesImage(data));
            } catch (const std::exception& e) {
                throw std::runtime_error(std::format("length at {:#x} set to {:#x}: {}", at, value, e.what()));
            }
        }
}

EVE_TEST(binfo_safety_export_counts_and_rvas_are_not_trusted) {
    Image image(true, true);
    auto& s = image.section(".edata");
    addExports(image, s, "lie.dll", {{"Alpha", 1}, {"Beta", 2}, {"Gamma", 3}});
    const Buffer valid = image.build();
    const size_t at = directoryAt(valid, exportTable);

    for (const uint32_t count : {0u, 0xffffffffu, 0x10000u, 0x10001u, 0x7fffffffu})
        for (const size_t field : {20, 24}) {   // NumberOfFunctions, NumberOfNames
            auto data = valid;
            put(data, at + field, count, 4);
            Probe stream(data);
            const auto report = inspectStream(stream);
            checkReads(stream);
            CHECK(report);
            checkReport(*report);
            if (count > 0x10000) CHECK(report->partial);
            if (findBlock(*report, L"Exports")) CHECK(blockOf(*report, L"Exports").table.rows.size() <= 20000);
        }
    for (const uint32_t rva : {0xfffffff0u, 0xffffffffu, 0x7fffffffu, 0x80000000u, 0xfffu, 0x10000000u})
        for (const size_t field : {12, 28, 32, 36}) {   // the name, the three tables
            auto data = valid;
            put(data, at + field, rva, 4);
            CHECK(inspectChecked(data));
        }
}

EVE_TEST(binfo_safety_an_export_table_that_is_all_ones_reads_a_bounded_amount) {
    Image image(true, true);
    auto& s = image.section(".edata");
    addExports(image, s, "ones.dll", {{"Alpha", 1}});
    Buffer data = image.build();
    const size_t at = directoryAt(data, exportTable);
    put(data, at + 20, 0xffffffffu, 4);
    put(data, at + 24, 0xffffffffu, 4);
    Probe stream(data, 64 * MiB);
    const auto report = inspectStream(stream);
    checkReads(stream);
    CHECK(report && report->partial);
}

// ---- Tables that never end -----------------------------------------------------------------------------------------
EVE_TEST(binfo_safety_descriptor_tables_without_an_end_are_cut_short) {
    // The import directory is a section of 0x01 bytes: every descriptor has a name (0x01010101), none ends the table.
    Image image(true, false);
    auto& junk = image.section(".junk");
    junk.out.data.assign(200000, std::byte{1});
    image.dir[importTable] = {junk.rva, 0x1000};
    image.dir[delayTable] = {junk.rva + 64, 0x1000};
    const auto report = inspectChecked(image.build());
    CHECK(report && report->partial);
    const auto* libraries = findBlock(*report, L"Imported libraries");
    CHECK(!libraries || libraries->table.rows.size() <= 200);
}

EVE_TEST(binfo_safety_thunk_arrays_without_an_end_are_cut_short) {
    // One descriptor whose thunks are 0x01 bytes from the start of a 1 MiB section to its end.
    for (const bool pe64 : {true, false}) {
        Image image(pe64, false);
        auto& idata = image.section(".idata");
        auto& junk = image.section(".junk");
        junk.out.data.assign(MiB, std::byte{1});
        addImports(image, idata, {{"ENDLESS.dll", {{"One", 1}}}});
        Buffer data = image.build();
        const size_t descriptor = directoryAt(data, importTable);
        put(data, descriptor, junk.rva, 4);        // OriginalFirstThunk
        put(data, descriptor + 16, junk.rva, 4);   // FirstThunk
        const auto report = inspectChecked(data);
        CHECK(report && report->partial);
        const auto& functions = blockOf(*report, L"Functions imported from ENDLESS.dll");
        CHECK(functions.table.rows.size() <= 1000);
    }
}

EVE_TEST(binfo_safety_thousands_of_identical_delay_descriptors_list_two_hundred_libraries) {
    Image image(true, false);
    auto& s = image.section(".delay");
    addDelayImports(image, s, {{"SAME.dll", {{"Function", 1}}}});
    const Buffer descriptor(s.out.data.begin() + offsetOf(image, s, delayTable), s.out.data.begin() + offsetOf(image, s, delayTable) + 32);
    s.out.align(8);
    const uint32_t start = s.here();
    for (int i = 0; i < 2500; ++i) s.out.raw(descriptor);
    s.out.zeros(32);
    image.dir[delayTable] = {start, 2501 * 32};
    const auto report = inspectChecked(image.build());
    CHECK(report && report->partial);
    const auto& libraries = blockOf(*report, L"Imported libraries");
    CHECK(libraries.table.rows.size() == 200);
    CHECK(libraries.table.omitted >= 1800);
    size_t blocks = 0;
    for (const auto& block : report->blocks) blocks += block.title.starts_with(L"Functions imported from");
    CHECK(blocks <= 200);
}

// ---- How much is read ----------------------------------------------------------------------------------------------
EVE_TEST(binfo_safety_names_scattered_over_half_a_gigabyte_cost_at_most_four_megabytes) {
    for (const bool pe64 : {true, false}) {
        const Buffer image = scattered(pe64, 3000, 512 * MiB);
        Probe stream(image, 600 * MiB);
        const auto report = inspectWithin(stream, stream.size(), stream.head(), unlimited);
        CHECK(report);
        checkReads(stream);
        checkReport(*report);
        CHECK(report->partial);
        CHECK(stream.total >= 3 * MiB);   // the budget was what ended it, not the table
        const auto& functions = blockOf(*report, L"Functions imported from FAR.dll");
        CHECK(functions.table.rows.size() == 1000);
    }
}

EVE_TEST(binfo_safety_a_five_gigabyte_file_is_inspected_from_its_headers) {
    Image image(true, false);
    image.section(".big").out.zeros(0x200);
    Buffer file = image.build();
    put(file, image.headerOffset(1) + sectionVirtualSize, 0xf0000000u, 4);
    put(file, image.headerOffset(1) + sectionRawSize, 0xf0000000u, 4);
    Probe stream(file, 5 * GiB);
    const ULONGLONG start = GetTickCount64();
    const auto report = inspectWithin(stream, stream.size(), stream.head(), unlimited);
    CHECK(report);
    checkReads(stream);
    checkReport(*report);
    CHECK(GetTickCount64() - start < 5000);
    CHECK(stream.reads <= 64);
    expectText(valueOf(*report, L"Summary", L"File size"), L"5,368,709,120 bytes");
    const auto& overlay = blockOf(*report, L"Overlay");
    CHECK(!overlay.fields.empty());
}

EVE_TEST(binfo_safety_a_slow_stream_is_given_up_on) {
    const Buffer image = scattered(true, 3000, 512 * MiB);
    Probe stream(image, 600 * MiB);
    stream.pause = 40;
    const ULONGLONG start = GetTickCount64();
    const auto report = inspectWithin(stream, stream.size(), stream.head(), 150);
    const ULONGLONG took = GetTickCount64() - start;
    CHECK(report);
    checkReport(*report);
    CHECK(report->partial);
    CHECK(stream.reads < 60);   // three thousand names would take two minutes
    CHECK(took < 10000);
}

// ---- Streams that fail ---------------------------------------------------------------------------------------------
EVE_TEST(binfo_safety_a_stream_that_fails_gives_what_was_read) {
    const Buffer image = richImage(true, 40000);
    Probe whole(image);
    const auto full = inspectWithin(whole, whole.size(), Bytes{}, unlimited);
    CHECK(full && !full->partial);
    const size_t reads = whole.reads;
    if (reads < 6) throw std::runtime_error(std::format("a whole inspection took only {} reads", reads));
    const std::wstring expected = render(*full);
    for (size_t k = 0; k <= reads + 1; ++k) {
        Probe stream(image);
        stream.failAfter = k;
        const auto report = inspectWithin(stream, stream.size(), Bytes{}, unlimited);
        CHECK(stream.beyond == 0);
        if (!report) {
            CHECK(k == 0);   // not even the DOS header
            continue;
        }
        checkReport(*report);
        if (stream.reads > k) CHECK(report->partial);   // a read that failed is never silent
        else expectText(render(*report), expected);
    }
}

EVE_TEST(binfo_safety_a_stream_that_throws_does_not_escape) {
    const Buffer image = richImage(true, 40000);
    for (size_t k = 0; k <= 12; ++k) {
        Probe stream(image);
        stream.throwAfter = k;
        const auto report = inspectStream(stream, false);   // noexcept: an exception that got out would end the process
        if (report) checkReport(*report);
    }
}

// ---- The head is a shortcut, not a second source ----------------------------------------------------------------------
EVE_TEST(binfo_safety_the_head_changes_nothing_but_the_reads) {
    for (const Buffer& file : {richImage(true), richImage(false), richImage(true, 20000), eotFile()}) {
        Probe whole(file);
        const auto full = inspectWithin(whole, whole.size(), whole.head(), unlimited);
        CHECK(full);
        const std::wstring expected = render(*full);
        for (const size_t length : {size_t{0}, size_t{1}, size_t{0x3f}, size_t{0x40}, size_t{100}, size_t{8191}, size_t{8192}, size_t{8193}, size_t{20000}}) {
            Probe stream(file);
            const auto report = inspectWithin(stream, stream.size(), stream.head().first(std::min(length, stream.head().size())), unlimited);
            CHECK(report);
            expectText(render(*report), expected);
        }
    }
}

EVE_TEST(binfo_safety_inspecting_from_several_threads_gives_the_same_report) {
    Image image(true, true);
    auto& s = image.section(".edata");
    addExports(image, s, "threads.dll", {{"?Foo@Bar@@QEAAHH@Z", 1}, {"?Func@@YAXH@Z", 2}, {"Plain", 3}});
    addImports(image, s, {{"MSVCP140.dll", {{"?Size@Thing@@QEBAHXZ", 1}, {"Other", 2}}}});
    const Buffer file = image.build();
    const std::wstring expected = render(reportOf(file));
    std::vector<std::string> errors(4);
    std::vector<std::thread> threads;
    for (size_t t = 0; t < errors.size(); ++t)
        threads.emplace_back([&, t] {
            try {
                for (int i = 0; i < 3; ++i) expectText(render(reportOf(file)), expected);
            } catch (const std::exception& e) {
                errors[t] = e.what();
            }
        });
    for (auto& thread : threads) thread.join();
    for (const auto& error : errors)
        if (!error.empty()) throw std::runtime_error(error);
}

// ---- Text from the file ----------------------------------------------------------------------------------------------
EVE_TEST(binfo_safety_names_lose_control_and_bidirectional_characters) {
    Image image(true, true);
    auto& s = image.section(".edata");
    addExports(image, s, "a\x01" "b.dll", {{"a\x01" "b\xE2\x80\xAE" "c", 1}});
    addImports(image, s, {{"x\x02" "y.dll", {{"f\x03" "g\xE2\x80\xAE" "h", 1}}}});
    const Buffer file = image.build();
    const auto report = reportOf(file);
    expectText(valueOf(report, L"Exports", L"Export name"), L"a b.dll");
    expectRows(blockOf(report, L"Exports"), {{L"1", L"0x00001000", L"a bc"}});
    expectRows(blockOf(report, L"Functions imported from x y.dll"), {{L"1", L"f gh"}});
}

EVE_TEST(binfo_safety_version_strings_lose_control_and_bidirectional_characters) {
    Image image(true, false);
    const std::wstring company = std::wstring(L"Ev\u202eil") + L'\x01' + L"Corp";
    addResources(image, image.section(".rsrc"), {{.type = 16, .data = versionInfo({{.strings = {{L"CompanyName", company}}}})}});
    expectText(valueOf(reportOf(image.build()), L"Version information", L"Company"), L"Evil Corp");
}

EVE_TEST(binfo_safety_a_megabyte_long_name_is_clipped) {
    Image image(true, true);
    auto& s = image.section(".edata");
    addExports(image, s, "long.dll", {{std::string(MiB, 'n'), 1}});
    addImports(image, s, {{"LONG.dll", {{std::string(MiB, 'f'), 1}}}});
    const Buffer file = image.build();
    const auto report = reportOf(file);
    const auto& exported = blockOf(report, L"Exports").table.rows.at(0).at(2);
    CHECK(exported.size() == 1024 && exported.back() == L'\u2026');
    const auto& imported = blockOf(report, L"Functions imported from LONG.dll").table.rows.at(0).at(1);
    CHECK(imported.size() == 1024 && imported.back() == L'\u2026');
}
}
