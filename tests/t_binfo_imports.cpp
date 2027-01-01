#include "binfo_fixtures.h"

// The functions a PE file exports and the libraries (and functions in them) it imports, built byte by byte.
namespace {
using namespace tests;
using namespace tests::bfx;

template<class Fill> Report reportFrom(bool pe64, bool dll, Fill&& fill, std::string_view lang = "en", ULONGLONG budget = 0) {
    Image image(pe64, dll);
    fill(image, image.section(".idata"));
    return budget ? reportWithin(image.build(), budget, lang) : reportOf(image.build(), lang);
}
Report exportsOf(const std::vector<Export>& exports, uint32_t base = 1, ULONGLONG budget = 0) {
    return reportFrom(true, true, [&](Image& image, Section& s) { addExports(image, s, "sample.dll", exports, base); }, "en", budget);
}
Report importsOf(bool pe64, const std::vector<ImportedDll>& dlls, ULONGLONG budget = 0) {
    return reportFrom(pe64, false, [&](Image& image, Section& s) { addImports(image, s, dlls); }, "en", budget);
}
std::vector<Export> namedExports(size_t count, std::string_view prefix = "Export") {
    std::vector<Export> out;
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) out.push_back({numbered(prefix, i + 1), static_cast<uint32_t>(i + 1)});
    return out;
}
std::vector<Import> namedImports(size_t count) {
    std::vector<Import> out;
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) out.push_back({numbered("Function", i + 1, 4), static_cast<uint16_t>(i)});
    return out;
}
bool dbghelpIsThere() {
    static const bool there = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) != nullptr;
    return there;
}
// Every "Functions imported from ..." block.
std::vector<const Block*> functionBlocks(const Report& report) {
    std::vector<const Block*> out;
    for (const auto& block : report.blocks)
        if (block.title.starts_with(L"Functions imported from")) out.push_back(&block);
    return out;
}

// ---- Exports -------------------------------------------------------------------------------------------------------
EVE_TEST(binfo_exports_list_the_functions_of_a_dll) {
    const auto report = exportsOf({{"Alpha", 1}, {"Beta", 2}, {"Gamma", 3}});
    CHECK(!report.partial);
    expectText(titlesOf(report), L"Summary | Exports | Signature | Security features | Sections");
    const auto& exports = blockOf(report, L"Exports");
    expectText(fieldsText(exports), L"Export name: sample.dll\nOrdinal base: 1\nFunctions: 3\nNames: 3\n");
    expectHead(exports, {L"Ordinal", L"RVA", L"Name"});
    expectRows(exports, {{L"1", L"0x00001000", L"Alpha"}, {L"2", L"0x00001010", L"Beta"}, {L"3", L"0x00001020", L"Gamma"}});
    CHECK(exports.table.right == (std::vector<bool>{true, true, false}));
    CHECK(exports.table.omitted == 0);
}

EVE_TEST(binfo_exports_show_forwarders_functions_without_names_and_gaps) {
    // Ordinals from 10 on; 12 is not exported at all.
    const auto report = exportsOf({{"First", 10}, {"", 11}, {"Jump", 13, "NTDLL.RtlJump"}, {"", 14, "NTDLL.#5"}}, 10);
    CHECK(!report.partial);
    const auto& exports = blockOf(report, L"Exports");
    expectText(fieldsText(exports), L"Export name: sample.dll\nOrdinal base: 10\nFunctions: 4\nNames: 2\n");
    expectHead(exports, {L"Ordinal", L"RVA", L"Name", L"Forwarded to"});
    expectRows(exports, {{L"10", L"0x00001000", L"First", L""},
                         {L"11", L"0x00001010", L"", L""},
                         {L"13", L"", L"Jump", L"NTDLL.RtlJump"},
                         {L"14", L"", L"", L"NTDLL.#5"}});
}

EVE_TEST(binfo_exports_block_is_left_out_when_there_is_nothing_to_list) {
    CHECK(!findBlock(reportFrom(true, true, [](Image&, Section&) {}), L"Exports"));

    Image none(true, true);
    auto& s = none.section(".edata");
    addExports(none, s, "empty.dll", {{"Alpha", 1}});
    s.out.patch(offsetOf(none, s, exportTable) + 20, 0);   // NumberOfFunctions
    const auto report = reportOf(none.build());
    CHECK(!findBlock(report, L"Exports"));
    CHECK(!report.partial);

    Image holes(true, true);
    auto& h = holes.section(".edata");
    addExports(holes, h, "holes.dll", {{"Alpha", 1}, {"Beta", 2}});
    h.out.patch(offsetOf(holes, h, exportTable) + 40, 0).patch(offsetOf(holes, h, exportTable) + 44, 0);   // both function entries
    CHECK(!findBlock(reportOf(holes.build()), L"Exports"));
}

EVE_TEST(binfo_exports_of_an_exe_are_listed_too) {
    Image image(true, false);
    addExports(image, image.section(".edata"), "tool.exe", {{"Plugin", 1}});
    const auto report = reportOf(image.build());
    expectText(titlesOf(report), L"Summary | Exports | Signature | Security features | Sections");
    expectRows(blockOf(report, L"Exports"), {{L"1", L"0x00001000", L"Plugin"}});
}

EVE_TEST(binfo_exports_stop_at_twenty_thousand_rows) {
    const auto report = exportsOf(namedExports(20001), 1, unlimited);
    const auto& exports = blockOf(report, L"Exports");
    expectText(valueOf(report, L"Exports", L"Functions"), L"20,001");
    expectText(valueOf(report, L"Exports", L"Names"), L"20,001");
    CHECK(exports.table.rows.size() == 20000);
    CHECK(exports.table.omitted == 1);
    CHECK(report.partial);
    expectRows(Block{.table = {.rows = {exports.table.rows.front()}}}, {{L"1", L"0x00001000", L"Export00001"}});
    expectText(exports.table.rows.back().at(0), L"20000");
    expectText(exports.table.rows.back().at(2), L"Export20000");
}

// ---- Imports -------------------------------------------------------------------------------------------------------
EVE_TEST(binfo_imports_list_libraries_and_the_functions_taken_from_each) {
    for (const bool pe64 : {true, false}) {
        const auto report = importsOf(pe64, {{"KERNEL32.dll", {{"CreateFileW", 0x1a2}, {"", 0, 17}, {"ExitProcess", 0x8c}}}, {"USER32.dll", {{"MessageBoxW", 5}}}});
        CHECK(!report.partial);
        expectText(titlesOf(report),
                   L"Summary | Imported libraries | Functions imported from KERNEL32.dll | Functions imported from USER32.dll | Signature | "
                   L"Security features | Sections");
        const auto& libraries = blockOf(report, L"Imported libraries");
        expectText(fieldsText(libraries), L"Libraries: 2\nFunctions: 4\n");
        expectHead(libraries, {L"Library", L"Functions", L"Kind"});
        expectRows(libraries, {{L"KERNEL32.dll", L"3", L"Normal"}, {L"USER32.dll", L"1", L"Normal"}});
        CHECK(libraries.table.right == (std::vector<bool>{false, true, false}));
        const auto& kernel = blockOf(report, L"Functions imported from KERNEL32.dll");
        expectHead(kernel, {L"Hint", L"Name"});
        expectRows(kernel, {{L"418", L"CreateFileW"}, {L"", L"#17"}, {L"140", L"ExitProcess"}});
        CHECK(kernel.table.right == (std::vector<bool>{true, false}));
        CHECK(kernel.fields.empty());
        expectRows(blockOf(report, L"Functions imported from USER32.dll"), {{L"5", L"MessageBoxW"}});
    }
}

EVE_TEST(binfo_imports_of_a_dll_come_after_its_exports) {
    const auto report = reportFrom(true, true, [](Image& image, Section& s) {
        addExports(image, s, "both.dll", {{"Alpha", 1}});
        addImports(image, s, {{"KERNEL32.dll", {{"ExitProcess", 1}}}});
    });
    expectText(titlesOf(report), L"Summary | Exports | Imported libraries | Functions imported from KERNEL32.dll | Signature | Security features | Sections");
}

EVE_TEST(binfo_imports_include_delay_load_libraries_after_the_normal_ones) {
    const auto report = reportFrom(true, false, [](Image& image, Section& s) {
        addDelayImports(image, s, {{"ADVAPI32.dll", {{"RegOpenKeyExW", 0x31}, {"", 0, 9}}}, {"KERNEL32.dll", {{"Sleep", 2}}}});
        addImports(image, s, {{"KERNEL32.dll", {{"ExitProcess", 1}}}});
    });
    CHECK(!report.partial);
    expectText(titlesOf(report),
               L"Summary | Imported libraries | Functions imported from KERNEL32.dll | Functions imported from ADVAPI32.dll (delay-load) | "
               L"Functions imported from KERNEL32.dll (delay-load) | Signature | Security features | Sections");
    expectText(fieldsText(blockOf(report, L"Imported libraries")), L"Libraries: 3\nFunctions: 4\n");
    expectRows(blockOf(report, L"Imported libraries"),
               {{L"KERNEL32.dll", L"1", L"Normal"}, {L"ADVAPI32.dll", L"2", L"Delay-load"}, {L"KERNEL32.dll", L"1", L"Delay-load"}});
    expectRows(blockOf(report, L"Functions imported from ADVAPI32.dll (delay-load)"), {{L"49", L"RegOpenKeyExW"}, {L"", L"#9"}});
    expectRows(blockOf(report, L"Functions imported from KERNEL32.dll (delay-load)"), {{L"2", L"Sleep"}});
}

EVE_TEST(binfo_imports_read_the_delay_load_tables_old_linkers_wrote) {
    // They hold virtual addresses, not RVAs.
    const auto report = reportFrom(false, false, [](Image& image, Section& s) {
        addDelayImports(image, s, {{"OLD.dll", {{"OldFunction", 3}, {"", 0, 9}}}}, true);
    });
    CHECK(!report.partial);
    expectRows(blockOf(report, L"Imported libraries"), {{L"OLD.dll", L"2", L"Delay-load"}});
    expectRows(blockOf(report, L"Functions imported from OLD.dll (delay-load)"), {{L"3", L"OldFunction"}, {L"", L"#9"}});
}

EVE_TEST(binfo_imports_mark_the_libraries_an_image_is_bound_to) {
    const auto report = reportFrom(false, false, [](Image& image, Section& s) {
        addImports(image, s, {{"KERNEL32.dll", {{"ExitProcess", 1}}}, {"USER32.dll", {{"MessageBoxW", 2}}}});
        image.bound = {"kernel32.DLL", "bound-only.dll"};
    });
    CHECK(!report.partial);
    expectText(fieldsText(blockOf(report, L"Imported libraries")), L"Libraries: 3\nFunctions: 2\n");
    expectRows(blockOf(report, L"Imported libraries"), {{L"KERNEL32.dll", L"1", L"Normal (bound)"}, {L"USER32.dll", L"1", L"Normal"}, {L"bound-only.dll", L"", L"Bound"}});
    // A name only the bound import table gives has no functions to list.
    CHECK(functionBlocks(report).size() == 2);
}

EVE_TEST(binfo_imports_fall_back_to_the_address_table_without_a_name_table) {
    Image image(true, false);
    auto& s = image.section(".idata");
    addImports(image, s, {{"KERNEL32.dll", {{"ExitProcess", 5}, {"", 0, 3}}}});
    s.out.patch(offsetOf(image, s, importTable), 0);   // OriginalFirstThunk of the first descriptor
    const auto report = reportOf(image.build());
    CHECK(!report.partial);
    expectRows(blockOf(report, L"Functions imported from KERNEL32.dll"), {{L"5", L"ExitProcess"}, {L"", L"#3"}});
}

EVE_TEST(binfo_imports_show_a_question_mark_for_names_that_cannot_be_read) {
    const auto report = importsOf(true, {{"KERNEL32.dll", {{"CreateFileW", 0x1a2}, {"", 0, 0, 0x7ffff000}}}});
    expectRows(blockOf(report, L"Functions imported from KERNEL32.dll"), {{L"418", L"CreateFileW"}, {L"", L"?"}});
    CHECK(report.partial);
}

EVE_TEST(binfo_imports_of_a_dotnet_assembly_are_the_native_ones) {
    Image image(false, false);
    addImports(image, image.section(".idata"), {{"mscoree.dll", {{"_CorExeMain", 0}}}});
    addClr(image, image.section(".cor"));
    const auto report = reportOf(image.build());
    expectText(report.kind, L".NET assembly (AnyCPU), PE32");
    expectText(titlesOf(report),
               L"Summary | Imported libraries | Functions imported from mscoree.dll | Signature | Security features | .NET | Sections");
    expectRows(blockOf(report, L"Functions imported from mscoree.dll"), {{L"0", L"_CorExeMain"}});
}

// ---- The caps ------------------------------------------------------------------------------------------------------
EVE_TEST(binfo_imports_list_at_most_a_thousand_functions_of_a_library) {
    const auto report = importsOf(true, {{"BIG.dll", namedImports(1500)}, {"SMALL.dll", namedImports(2)}});
    CHECK(report.partial);
    expectText(fieldsText(blockOf(report, L"Imported libraries")), L"Libraries: 2\nFunctions: 1,502\n");
    expectRows(blockOf(report, L"Imported libraries"), {{L"BIG.dll", L"1,500", L"Normal"}, {L"SMALL.dll", L"2", L"Normal"}});
    const auto& big = blockOf(report, L"Functions imported from BIG.dll");
    CHECK(big.table.rows.size() == 1000);
    CHECK(big.table.omitted == 500);
    expectText(big.table.rows.front().at(1), L"Function0001");
    expectText(big.table.rows.back().at(1), L"Function1000");
    const auto& few = blockOf(report, L"Functions imported from SMALL.dll");
    CHECK(few.table.rows.size() == 2 && few.table.omitted == 0);
}

EVE_TEST(binfo_imports_list_at_most_twenty_thousand_functions_in_all) {
    // Twenty libraries of a thousand functions use the allowance up; the function of the twenty-first is counted only.
    std::vector<ImportedDll> dlls;
    for (size_t i = 0; i < 20; ++i) dlls.push_back({numbered("LIB", i, 2) + ".dll", namedImports(1000)});
    dlls.push_back({"LIB20.dll", namedImports(1)});
    const auto report = importsOf(true, dlls, unlimited);
    CHECK(report.partial);
    expectText(fieldsText(blockOf(report, L"Imported libraries")), L"Libraries: 21\nFunctions: 20,001\n");
    size_t rows = 0, omitted = 0;
    const auto blocks = functionBlocks(report);
    for (const auto* block : blocks) {
        rows += block->table.rows.size();
        omitted += block->table.omitted;
    }
    CHECK(blocks.size() == 21);
    CHECK(rows == 20000);
    CHECK(omitted == 1);
    // The library after the cap is listed, without rows.
    const auto& last = blockOf(report, L"Functions imported from LIB20.dll");
    CHECK(last.table.rows.empty());
    CHECK(last.table.omitted == 1);
    CHECK(blockOf(report, L"Functions imported from LIB19.dll").table.omitted == 0);
}

EVE_TEST(binfo_imports_list_at_most_two_hundred_libraries) {
    std::vector<ImportedDll> dlls;
    for (size_t i = 0; i < 250; ++i) dlls.push_back({numbered("LIB", i, 3) + ".dll", {{"Function", 1}}});
    const auto report = importsOf(true, dlls, unlimited);
    CHECK(report.partial);
    const auto& libraries = blockOf(report, L"Imported libraries");
    expectText(fieldsText(libraries), L"Libraries: 250\nFunctions: 250\n");
    CHECK(libraries.table.rows.size() == 200);
    CHECK(libraries.table.omitted == 50);
    CHECK(functionBlocks(report).size() == 200);
}

EVE_TEST(binfo_names_of_any_length_are_clipped_with_an_ellipsis) {
    const std::string longName(5000, 'n');
    const auto report = exportsOf({{longName, 1}, {"Short", 2}});
    const auto& exports = blockOf(report, L"Exports");
    const std::wstring cell = exports.table.rows.at(0).at(2);
    CHECK(cell.size() == 1024);
    CHECK(cell.back() == L'…');
    CHECK(std::ranges::all_of(cell.substr(0, 1023), [](wchar_t c) { return c == L'n'; }));
    expectText(exports.table.rows.at(1).at(2), L"Short");

    const auto imports = importsOf(true, {{std::string(5000, 'd') + ".dll", {{longName, 1}}}});
    const std::wstring library = blockOf(imports, L"Imported libraries").table.rows.at(0).at(0);
    CHECK(library.size() == 260 && library.back() == L'…');   // a library name is clipped like a path
    CHECK(imports.blocks.at(2).title == L"Functions imported from " + library);
    const std::wstring function = imports.blocks.at(2).table.rows.at(0).at(1);
    CHECK(function.size() == 1024 && function.back() == L'…');
}

// ---- C++ names -----------------------------------------------------------------------------------------------------
EVE_TEST(binfo_exports_show_the_readable_form_of_decorated_names) {
    if (!dbghelpIsThere()) return;
    const auto report = exportsOf({{"Plain", 1}, {"?Foo@Bar@@QEAAHH@Z", 2}, {"?garbage@@", 3}, {"?", 4}});
    const auto& exports = blockOf(report, L"Exports");
    expectHead(exports, {L"Ordinal", L"RVA", L"Name", L"Decorated"});
    const auto& readable = exports.table.rows.at(1);
    expectText(readable.at(3), L"?Foo@Bar@@QEAAHH@Z");
    CHECK(readable.at(2).contains(L"Bar::Foo") && readable.at(2).contains(L"(int)") && !readable.at(2).contains(L'?'));
    // A name that stays as it is needs no second column.
    expectRows(Block{.table = {.rows = {exports.table.rows.at(0), exports.table.rows.at(2), exports.table.rows.at(3)}}},
               {{L"1", L"0x00001000", L"Plain", L""}, {L"3", L"0x00001020", L"?garbage@@", L""}, {L"4", L"0x00001030", L"?", L""}});
}

EVE_TEST(binfo_imports_show_the_readable_form_of_decorated_names) {
    if (!dbghelpIsThere()) return;
    const auto report = importsOf(true, {{"msvcp140.dll", {{"?Func@@YAXH@Z", 1}, {"plain", 2}}}});
    const auto& functions = blockOf(report, L"Functions imported from msvcp140.dll");
    expectHead(functions, {L"Hint", L"Name", L"Decorated"});
    expectRows(functions, {{L"1", L"Func(int)", L"?Func@@YAXH@Z"}, {L"2", L"plain", L""}});
    // Names that need no undecorating leave the table as it is.
    expectHead(blockOf(importsOf(true, {{"msvcp140.dll", {{"plain", 2}}}}), L"Functions imported from msvcp140.dll"), {L"Hint", L"Name"});
}

EVE_TEST(binfo_undecorating_stops_after_a_number_of_names) {
    if (!dbghelpIsThere()) return;
    std::vector<Export> exports;
    for (uint32_t i = 1; i <= 4100; ++i) exports.push_back({"?Func" + std::to_string(i) + "@@YAXH@Z", i});
    const auto report = exportsOf(exports, 1, unlimited);
    const auto& rows = blockOf(report, L"Exports").table.rows;
    CHECK(rows.size() == 4100);
    CHECK(rows.front().at(2) == L"Func1(int)" && rows.front().at(3) == L"?Func1@@YAXH@Z");
    // Past the cap (or the time limit) the raw name stays, without a second form.
    CHECK(rows.back().at(2) == L"?Func4100@@YAXH@Z" && rows.back().at(3).empty());
    CHECK(std::ranges::count_if(rows, [](const Row& row) { return !row.at(3).empty(); }) <= 4000);
}
}
