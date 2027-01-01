#include "binfo_fixtures.h"

// What the PE report says about images built byte by byte (tests/binfo_fixtures.h): summary, kind, security features,
// .NET, version information, sections, debug data, resources, overlay and signature.
namespace {
using namespace tests;
using namespace tests::bfx;

template<class Tweak> Report make(bool pe64, bool dll, Tweak&& tweak, std::string_view name = "en", Where where = Where::current()) {
    Image image(pe64, dll);
    tweak(image);
    return reportOf(image.build(), name, where);
}
template<class Tweak> std::wstring kindOf(bool pe64, bool dll, Tweak&& tweak, Where where = Where::current()) {
    return make(pe64, dll, std::forward<Tweak>(tweak), "en", where).kind;
}
// Bytes that start with `head` and go on with 'x'.
Buffer starting(std::initializer_list<int> head, size_t total = 64) {
    Buffer out(total, std::byte{'x'});
    size_t at = 0;
    for (const int b : head) out[at++] = static_cast<std::byte>(b);
    return out;
}

// ---- The whole report ----------------------------------------------------------------------------------------------
EVE_TEST(binfo_pe_rich_dll_shows_every_block_in_display_order) {
    for (const bool pe64 : {true, false}) {
        const auto report = reportOf(richImage(pe64));
        expectText(titlesOf(report),
                   L"Summary | Version information | Exports | Imported libraries | Functions imported from KERNEL32.dll | "
                   L"Functions imported from mscoree.dll | Functions imported from ADVAPI32.dll (delay-load) | Signature | "
                   L"Security features | .NET | Sections | Debug | Resources | Overlay");
        CHECK(!report.partial);
    }
}

EVE_TEST(binfo_pe_summary_of_a_plain_dll) {
    const auto report = make(true, true, [](Image&) {});
    CHECK(!report.partial);
    expectText(report.kind, L"PE32+ DLL, x64");
    expectText(titlesOf(report), L"Summary | Signature | Security features | Sections");
    expectText(fieldsText(blockOf(report, L"Summary")),
               L"File type: Library (DLL)\n"
               L"Architecture: x64 (AMD64)\n"
               L"Subsystem: Windows GUI\n"
               L"Timestamp: 2023-11-14 22:13:20 UTC\n"
               L"Entry point: 0x00001000 (.text)\n"
               L"Image base: 0x0000000140000000\n"
               L"Size of image: 8,192 bytes\n"
               L"Checksum: Not set\n"
               L"Linker version: 14.38\n"
               L"Operating system version: 10.0\n"
               L"Subsystem version: 10.0\n"
               L"File size: 1,536 bytes\n");
    expectText(valueOf(report, L"Signature", L"Status"), L"Not signed");
}

EVE_TEST(binfo_pe_summary_leaves_out_what_the_file_does_not_say) {
    const auto report = make(false, false, [](Image& i) {
        i.checksum = 0x1234abcd;
        i.entry = 0;
        i.timestamp = 0;
        i.linker = {0, 0};
        i.imageVersion = {6, 1};
        i.osVersion = {6, 3};
        i.subsystem = 0x55;
    });
    const auto& summary = blockOf(report, L"Summary");
    CHECK(!fieldOf(summary, L"Entry point"));
    CHECK(!fieldOf(summary, L"Linker version"));
    expectText(valueOf(report, L"Summary", L"Timestamp"), L"Not set");
    expectText(valueOf(report, L"Summary", L"Checksum"), L"0x1234ABCD");
    expectText(valueOf(report, L"Summary", L"Image version"), L"6.1");
    expectText(valueOf(report, L"Summary", L"Operating system version"), L"6.3");
    expectText(valueOf(report, L"Summary", L"Subsystem"), L"0x0055");
    expectText(valueOf(report, L"Summary", L"Image base"), L"0x00400000");
    // An entry point outside every section has no section to name.
    expectText(valueOf(make(true, false, [](Image& i) { i.entry = 0x00900000; }), L"Summary", L"Entry point"), L"0x00900000");
}

// ---- What kind of file it is ---------------------------------------------------------------------------------------
EVE_TEST(binfo_pe_kind_follows_subsystem_and_machine) {
    struct Case {
        bool pe64, dll;
        const wchar_t *kind, *type;
        void (*tweak)(Image&);
    };
    const Case cases[] = {
        {true, true, L"PE32+ DLL, x64", L"Library (DLL)", [](Image&) {}},
        {false, true, L"PE32 DLL, x86", L"Library (DLL)", [](Image&) {}},
        {false, false, L"PE32 executable (GUI), x86", L"Executable (GUI)", [](Image&) {}},
        {true, false, L"PE32+ executable (console), x64", L"Executable (console)", [](Image& i) { i.subsystem = 3; }},
        {true, false, L"PE32+ native executable, x64", L"Native executable", [](Image& i) { i.subsystem = 1; }},
        {true, false, L"PE32+ executable, x64", L"Executable", [](Image& i) { i.subsystem = 9; }},
        {true, false, L"PE32+ executable, x64", L"Executable", [](Image& i) { i.subsystem = 16; }},   // a boot application is not EFI
        {true, false, L"EFI application, x64", L"EFI application", [](Image& i) { i.subsystem = 10; }},
        {true, false, L"EFI boot service driver, x64", L"EFI boot service driver", [](Image& i) { i.subsystem = 11; }},
        {true, false, L"EFI runtime driver, x64", L"EFI runtime driver", [](Image& i) { i.subsystem = 12; }},
        {true, false, L"EFI ROM image, x64", L"EFI ROM image", [](Image& i) { i.subsystem = 13; }},
        {true, true, L"PE32+ DLL, ARM64", L"Library (DLL)", [](Image& i) { i.machine = 0xaa64; }},
        {false, true, L"PE32 DLL, ARM Thumb-2", L"Library (DLL)", [](Image& i) { i.machine = 0x1c4; }},
        {true, true, L"PE32+ DLL, IA-64", L"Library (DLL)", [](Image& i) { i.machine = 0x200; }},
        {true, true, L"PE32+ DLL, 0x1234", L"Library (DLL)", [](Image& i) { i.machine = 0x1234; }},
    };
    for (const auto& c : cases) {
        const auto report = make(c.pe64, c.dll, c.tweak);
        expectText(report.kind, c.kind);
        expectText(valueOf(report, L"Summary", L"File type"), c.type);
    }
    expectText(valueOf(make(true, false, [](Image& i) { i.subsystem = 16; }), L"Summary", L"Subsystem"), L"Windows boot application");
    expectText(valueOf(make(true, true, [](Image& i) { i.machine = 0xaa64; }), L"Summary", L"Architecture"), L"ARM64");
    expectText(valueOf(make(true, true, [](Image& i) { i.machine = 0x1234; }), L"Summary", L"Architecture"), L"0x1234");
}

EVE_TEST(binfo_pe_native_images_with_driver_marks_are_kernel_drivers) {
    auto driver = [](auto&& tweak) { return kindOf(true, false, [&](Image& i) { i.subsystem = 1; tweak(i); }); };
    const auto imports = [](Image& i, std::string_view library) {
        addImports(i, i.section(".idata"), {{std::string(library), {{"SomeRoutine", 1}}}});
    };
    expectText(driver([](Image& i) { i.dllCharacteristics |= 0x2000; }), L"Kernel driver, x64");   // WDM driver
    expectText(driver([](Image& i) { i.characteristics |= 0x1000; }), L"Kernel driver, x64");       // system file
    expectText(driver([](Image& i) { i.section("INIT", codeFlags).out.zeros(16); }), L"Kernel driver, x64");
    expectText(driver([](Image& i) { i.section("PAGEABLE", codeFlags).out.zeros(16); }), L"Kernel driver, x64");
    expectText(driver([&](Image& i) { imports(i, "ntoskrnl.exe"); }), L"Kernel driver, x64");
    expectText(driver([&](Image& i) { imports(i, "HAL.dll"); }), L"Kernel driver, x64");
    expectText(driver([&](Image& i) { imports(i, "dxgkrnl.sys"); }), L"Kernel driver, x64");
    expectText(driver([&](Image& i) { imports(i, "kernel32.dll"); }), L"PE32+ native executable, x64");
    expectText(driver([](Image&) {}), L"PE32+ native executable, x64");
    // Only the native subsystem makes a driver.
    expectText(kindOf(true, false, [](Image& i) { i.section("INIT", codeFlags).out.zeros(16); }), L"PE32+ executable (GUI), x64");

    const auto report = make(true, false, [](Image& i) { i.subsystem = 1; i.dllCharacteristics |= 0x2000; });
    expectText(valueOf(report, L"Summary", L"File type"), L"Kernel driver");
    expectText(valueOf(report, L"Summary", L"Subsystem"), L"Native");
}

EVE_TEST(binfo_pe_dotnet_assemblies_are_told_by_their_metadata_root) {
    auto kind = [](bool pe64, uint32_t flags, uint16_t machine = 0, bool dll = false) {
        Image image(pe64, dll);
        if (machine) image.machine = machine;
        addClr(image, image.section(".cor"), flags);
        return reportOf(image.build()).kind;
    };
    expectText(kind(false, 1), L".NET assembly (AnyCPU), PE32");
    expectText(kind(false, 1 | 0x20000), L".NET assembly (AnyCPU, 32-bit preferred), PE32");
    expectText(kind(false, 1 | 2), L".NET assembly (x86), PE32");
    expectText(kind(false, 0), L".NET assembly (x86), PE32");
    expectText(kind(false, 1, 0, true), L".NET assembly (AnyCPU), PE32");
    expectText(kind(true, 1), L".NET assembly (x64), PE32+");
    expectText(kind(true, 1, 0xaa64), L".NET assembly (ARM64), PE32+");

    // A CLR header without the "BSJB" metadata root is no .NET assembly.
    Image image(false, false);
    auto& cor = image.section(".cor");
    addClr(image, cor);
    cor.out.patch(72, 0);
    const auto report = reportOf(image.build());
    expectText(report.kind, L"PE32 executable (GUI), x86");
    CHECK(!findBlock(report, L".NET"));
}

EVE_TEST(binfo_pe_dotnet_block_reads_the_clr_header) {
    auto dotnet = [](uint32_t flags, uint32_t token = 0x06000001, std::string_view runtime = "v4.0.30319") {
        Image image(false, false);
        addClr(image, image.section(".cor"), flags, token, runtime);
        return fieldsText(blockOf(reportOf(image.build()), L".NET"));
    };
    expectText(dotnet(1), L"Runtime version: v4.0.30319\nFlags: IL only\nEntry point token: 0x06000001\nMixed mode (managed and native code): No\n");
    expectText(dotnet(0), L"Runtime version: v4.0.30319\nFlags: None\nEntry point token: 0x06000001\nMixed mode (managed and native code): Yes\n");
    expectText(dotnet(1 | 2 | 8, 0, "v2.0.50727"),
               L"Runtime version: v2.0.50727\nFlags: IL only, 32-bit required, Strong-name signed\nMixed mode (managed and native code): No\n");
    expectText(dotnet(0x10, 0x1234), L"Runtime version: v4.0.30319\nFlags: Native entry point\nNative entry point: 0x00001234\nMixed mode (managed and native code): Yes\n");
    expectText(dotnet(1 | 0x20000 | 0x10000 | 4),
               L"Runtime version: v4.0.30319\nFlags: IL only, 32-bit preferred, Track debug data, IL library\nEntry point token: 0x06000001\n"
               L"Mixed mode (managed and native code): No\n");
}

EVE_TEST(binfo_pe_arm64ec_and_arm64x_are_told_by_the_load_configuration) {
    auto kind = [](uint16_t machine, LoadConfig config, bool pe64 = true) {
        Image image(pe64, true);
        image.machine = machine;
        addLoadConfig(image, image.section(".rdata"), config);
        return reportOf(image.build());
    };
    const auto ec = kind(0x8664, {.chpe = 0x140002000});
    expectText(ec.kind, L"PE32+ DLL, ARM64EC");
    expectText(valueOf(ec, L"Summary", L"Architecture"), L"ARM64EC");
    expectText(kind(0x8664, {}).kind, L"PE32+ DLL, x64");   // no hybrid metadata: plain x64
    expectText(kind(0xaa64, {}).kind, L"PE32+ DLL, ARM64");
    expectText(kind(0xaa64, {.arm64x = true}).kind, L"PE32+ DLL, ARM64X");
    expectText(valueOf(kind(0xaa64, {.arm64x = true}), L"Summary", L"Architecture"), L"ARM64X");
}

// ---- Version information -------------------------------------------------------------------------------------------
Buffer withVersion(const Buffer& info) {
    Image image(true, true);
    addResources(image, image.section(".rsrc"), {{.type = 16, .data = info}});
    return image.build();
}

EVE_TEST(binfo_pe_version_information_lists_the_string_table) {
    const auto info = versionInfo({{.strings = {{L"CompanyName", L"Eve Tests"},
                                                {L"FileDescription", L"Sample"},
                                                {L"FileVersion", L"1.2.3.4 (build)"},
                                                {L"InternalName", L"sample"},
                                                {L"LegalCopyright", L"(c) Eve"},
                                                {L"OriginalFilename", L"sample.dll"},
                                                {L"ProductName", L"Eve"},
                                                {L"ProductVersion", L"5.6.7.8 beta"},
                                                {L"Comments", L"Hello"},
                                                {L"SomethingElse", L"not listed"}}}});
    const auto report = reportOf(withVersion(info));
    expectText(titlesOf(report), L"Summary | Version information | Signature | Security features | Sections | Resources");
    expectText(fieldsText(blockOf(report, L"Version information")),
               L"Company: Eve Tests\nDescription: Sample\nFile version: 1.2.3.4 (build)\nInternal name: sample\nCopyright: (c) Eve\n"
               L"Original filename: sample.dll\nProduct: Eve\nProduct version: 5.6.7.8 beta\nComments: Hello\n");
    expectText(fieldsText(blockOf(report, L"Resources")), L"Version info: 1\n");
}

EVE_TEST(binfo_pe_version_numbers_fall_back_to_the_fixed_info) {
    const auto report = reportOf(withVersion(versionInfo({{.strings = {{L"CompanyName", L"Eve Tests"}}}}, {9, 8, 7, 6}, {1, 2, 3, 4})));
    expectText(fieldsText(blockOf(report, L"Version information")), L"Company: Eve Tests\nFile version: 9.8.7.6\nProduct version: 1.2.3.4\n");
}

EVE_TEST(binfo_pe_version_information_picks_the_table_of_the_language) {
    const auto info = versionInfo({{.language = L"040C04B0", .strings = {{L"FileDescription", L"Description française"}}},
                                   {.language = L"040904B0", .strings = {{L"FileDescription", L"English description"}}}});
    expectText(valueOf(reportOf(withVersion(info), "en"), L"Version information", L"Description"), L"English description");
    const auto french = reportOf(withVersion(info), "fr");
    expectText(french.blocks.at(1).fields.at(0).value, L"Description française");
    // Only a language nobody asked for: still better than nothing.
    const auto german = versionInfo({{.language = L"040704B0", .strings = {{L"FileDescription", L"Beschreibung"}}}});
    expectText(valueOf(reportOf(withVersion(german), "en"), L"Version information", L"Description"), L"Beschreibung");
}

EVE_TEST(binfo_pe_broken_version_resources_give_no_fields) {
    CHECK(!findBlock(reportOf(withVersion(Buffer(16))), L"Version information"));
    Buffer info = versionInfo({{.strings = {{L"CompanyName", L"Eve Tests"}}}});
    put(info, 0, 0xffff, 2);   // a root node longer than the resource
    put(info, 2, 0xffff, 2);
    const auto clipped = reportOf(withVersion(info));
    expectText(clipped.kind, L"PE32+ DLL, x64");
    put(info, 6, 0x4141, 2);   // a root key that is not VS_VERSION_INFO
    CHECK(!findBlock(reportOf(withVersion(info)), L"Version information"));
}

// ---- Security features ---------------------------------------------------------------------------------------------
EVE_TEST(binfo_pe_security_features_follow_the_dll_characteristics) {
    auto security = [](bool pe64, auto&& tweak) {
        Image image(pe64, false);
        tweak(image);
        return fieldsText(blockOf(reportOf(image.build()), L"Security features"));
    };
    expectText(security(true, [](Image&) {}),
               L"ASLR (dynamic base): Yes\nHigh-entropy ASLR: Yes\nDEP (NX compatible): Yes\nControl Flow Guard: No\nStack cookie (GS): No\n"
               L"Shadow stack (CET): No\nForce integrity: No\nAppContainer: No\nTerminal Server aware: Yes\nNo SEH: No\n");
    expectText(security(true, [](Image& i) { i.dllCharacteristics = 0; }),
               L"ASLR (dynamic base): No\nHigh-entropy ASLR: No\nDEP (NX compatible): No\nControl Flow Guard: No\nStack cookie (GS): No\n"
               L"Shadow stack (CET): No\nForce integrity: No\nAppContainer: No\nTerminal Server aware: No\nNo SEH: No\n");
    expectText(security(true, [](Image& i) { i.dllCharacteristics = 0x4000 | 0x80 | 0x1000 | 0x400; }),
               L"ASLR (dynamic base): No\nHigh-entropy ASLR: No\nDEP (NX compatible): No\nControl Flow Guard: Yes\nStack cookie (GS): No\n"
               L"Shadow stack (CET): No\nForce integrity: Yes\nAppContainer: Yes\nTerminal Server aware: No\nNo SEH: Yes\n");
    // A 32-bit image has no high-entropy ASLR, but SafeSEH and the large-address flag.
    expectText(security(false, [](Image&) {}),
               L"ASLR (dynamic base): Yes\nDEP (NX compatible): Yes\nControl Flow Guard: No\nStack cookie (GS): No\nSafe exception handlers: No\n"
               L"Shadow stack (CET): No\nForce integrity: No\nAppContainer: No\nTerminal Server aware: Yes\nLarge address aware: No\nNo SEH: No\n");
    CHECK(security(false, [](Image& i) { i.characteristics |= 0x20; }).contains(L"Large address aware: Yes\n"));
    // SafeSEH is an x86 matter.
    CHECK(!security(false, [](Image& i) { i.machine = 0x1c4; }).contains(L"Safe exception handlers"));
}

EVE_TEST(binfo_pe_load_configuration_tells_stack_cookie_and_safe_seh) {
    auto fields = [](bool pe64, LoadConfig config, bool shortConfig = false) {
        Image image(pe64, false);
        auto& rdata = image.section(".rdata");
        addLoadConfig(image, rdata, config);
        if (shortConfig) rdata.out.patch(offsetOf(image, rdata, loadConfigTable), 0x38);   // its Size field stops before the cookie
        return fieldsText(blockOf(reportOf(image.build()), L"Security features"));
    };
    CHECK(fields(true, {}).contains(L"Stack cookie (GS): Yes\n"));
    CHECK(fields(true, {.cookie = false}).contains(L"Stack cookie (GS): No\n"));
    CHECK(fields(true, {}, true).contains(L"Stack cookie (GS): No\n"));
    CHECK(fields(false, {.safeSeh = true}).contains(L"Stack cookie (GS): Yes\n"));
    CHECK(fields(false, {.safeSeh = true}).contains(L"Safe exception handlers: Yes\n"));
    CHECK(fields(false, {.cookie = false, .safeSeh = true}).contains(L"Stack cookie (GS): No\nSafe exception handlers: Yes\n"));
    CHECK(fields(false, {}).contains(L"Safe exception handlers: No\n"));
}

EVE_TEST(binfo_pe_shadow_stack_comes_from_the_extended_dll_characteristics) {
    auto security = [](bool cet, bool bitSet = true) {
        Image image(true, false);
        auto& rdata = image.section(".rdata");
        addDebug(image, rdata, {.codeView = false, .cet = cet});
        if (cet && !bitSet) rdata.out.patch(offsetOf(image, rdata, debugTable) + 28, 0);
        return valueOf(reportOf(image.build()), L"Security features", L"Shadow stack (CET)");
    };
    expectText(security(true), L"Yes");
    expectText(security(true, false), L"No");
    expectText(security(false), L"No");
}

EVE_TEST(binfo_pe_manifest_tells_the_requested_execution_level) {
    auto level = [](const Buffer& manifest) {
        Image image(true, false);
        addResources(image, image.section(".rsrc"), {{.type = 24, .data = manifest}});
        return reportOf(image.build());
    };
    const std::wstring label = L"Manifest: requested execution level";
    expectText(valueOf(level(manifestXml("asInvoker")), L"Security features", label), L"asInvoker");
    expectText(valueOf(level(manifestXml("requireAdministrator")), L"Security features", label), L"requireAdministrator");
    expectText(valueOf(level(manifestXml("highestAvailable", true)), L"Security features", label), L"highestAvailable, uiAccess");
    expectText(valueOf(level(buffer("<assembly><trustInfo/></assembly>")), L"Security features", label), L"Not set");
    expectText(valueOf(level(buffer("<requestedExecutionLevel  level = 'requireAdministrator' />")), L"Security features", label), L"requireAdministrator");
    expectText(valueOf(level(buffer("<requestedExecutionLevel uiAccess=\"true\"/>")), L"Security features", label), L"Not set");

    Out utf16;   // a manifest saved as UTF-16 with a byte order mark
    utf16.u16(0xfeff);
    for (const std::byte b : manifestXml("requireAdministrator")) utf16.u16(std::to_integer<uint8_t>(b));
    expectText(valueOf(level(utf16.data), L"Security features", label), L"requireAdministrator");

    CHECK(!fieldOf(blockOf(make(true, false, [](Image&) {}), L"Security features"), label));   // no manifest, no field
}

// ---- Sections ------------------------------------------------------------------------------------------------------
EVE_TEST(binfo_pe_sections_table_lists_every_section) {
    const auto report = reportOf(richImage());
    const auto& sections = blockOf(report, L"Sections");
    const std::wstring text = tableText(sections);
    const std::wstring start = L"Section | Virtual address | Virtual size | Raw size | Raw offset | Flags | Entropy\n"
                               L".text | 0x00001000 | 0x00000200 | 0x00000200 | 0x00000400 | R-X | 0.00\n";
    expectText(std::wstring_view(text).substr(0, start.size()), start);
    CHECK(sections.table.right == (std::vector<bool>{false, true, true, true, true, false, true}));
    expectText(std::format(L"{}", column(sections, L"Section").size()), L"4");
    const auto flags = column(sections, L"Flags");
    expectText(flags[0] + L" " + flags[1] + L" " + flags[2] + L" " + flags[3], L"R-X R-- RW- R--");
    const double entropy = std::stod(utf8(cellOf(sections, rowWhere(sections, L"Section", L".rdata"), L"Entropy")));
    CHECK(entropy > 1.0 && entropy < 6.0);
    CHECK(!fieldOf(sections, L"Hints"));
}

EVE_TEST(binfo_pe_sections_without_data_have_no_entropy) {
    const auto report = make(true, false, [](Image& i) { i.section(".bss", dataFlags).virtualSize = 0x1000; });
    const auto& sections = blockOf(report, L"Sections");
    expectText(cellOf(sections, rowWhere(sections, L"Section", L".bss"), L"Entropy"), L"-");
    expectText(cellOf(sections, rowWhere(sections, L"Section", L".bss"), L"Virtual size"), L"0x00001000");
    expectText(cellOf(sections, rowWhere(sections, L"Section", L".bss"), L"Raw size"), L"0x00000000");
}

EVE_TEST(binfo_pe_section_hints_point_at_packers_and_writable_code) {
    auto hints = [](auto&& tweak) {
        Image image(true, false);
        tweak(image);
        return fieldOf(blockOf(reportOf(image.build()), L"Sections"), L"Hints").value_or(L"(none)");
    };
    expectText(hints([](Image&) {}), L"(none)");
    expectText(hints([](Image& i) { i.sections[0].out.data = randomBytes(0x2000, 3); }), L"Packed or encrypted data in .text");
    expectText(hints([](Image& i) { i.section(".data", dataFlags).out.data = randomBytes(0x2000, 4); }), L"(none)");   // noise in data is normal
    expectText(hints([](Image& i) { i.section(".wx", codeFlags | 0x80000000).out.zeros(16); }), L"Writable and executable section: .wx");
    expectText(hints([](Image& i) { i.section("UPX0", dataFlags).out.zeros(16); }), L"Section names of the UPX packer");
    expectText(hints([](Image& i) {
                   i.section("UPX0", codeFlags | 0x80000000).out.zeros(16);
                   i.section("UPX1", codeFlags).out.data = randomBytes(0x2000, 5);
               }),
               L"Section names of the UPX packer; Packed or encrypted data in UPX1; Writable and executable section: UPX0");
    const auto report = make(true, false, [](Image& i) { i.sections[0].out.data = randomBytes(0x2000, 3); });
    const auto& sections = blockOf(report, L"Sections");
    CHECK(cellOf(sections, rowWhere(sections, L"Section", L".text"), L"Entropy").starts_with(L"7.9"));
}

// ---- Debug directory -----------------------------------------------------------------------------------------------
EVE_TEST(binfo_pe_debug_block_names_the_pdb) {
    const auto report = make(true, true, [](Image& i) { addDebug(i, i.section(".rdata")); });
    expectText(fieldsText(blockOf(report, L"Debug")),
               L"PDB path: C:\\build\\app.pdb\nGUID: {01234567-89AB-CDEF-0123-456789ABCDEF}\nAge: 7\nEntry types: CODEVIEW\n");
    expectText(valueOf(report, L"Summary", L"Timestamp"), L"2023-11-14 22:13:20 UTC");
}

EVE_TEST(binfo_pe_reproducible_builds_have_no_real_timestamp) {
    const auto report = make(true, true, [](Image& i) { addDebug(i, i.section(".rdata"), {.codeView = false, .repro = true}); });
    expectText(fieldsText(blockOf(report, L"Debug")), L"Entry types: REPRO\n");
    expectText(valueOf(report, L"Summary", L"Timestamp"), L"Reproducible build");
}

EVE_TEST(binfo_pe_debug_entries_of_unknown_type_are_numbered) {
    Image image(true, true);
    auto& rdata = image.section(".rdata");
    addDebug(image, rdata, {.codeView = false, .repro = true});
    rdata.out.patch(offsetOf(image, rdata, debugTable) + 12, 99);
    expectText(valueOf(reportOf(image.build()), L"Debug", L"Entry types"), L"TYPE_99");
}

// ---- Resources -----------------------------------------------------------------------------------------------------
EVE_TEST(binfo_pe_resources_are_counted_by_type) {
    const auto report = make(true, true, [](Image& i) {
        addResources(i, i.section(".rsrc"),
                     {{.type = 14, .id = 1}, {.type = 14, .id = 2}, {.type = 3, .id = 1},   // two icon groups and an icon image (not counted)
                      {.type = 12, .id = 1}, {.type = 1, .id = 1},                           // a cursor group and its image
                      {.type = 2, .id = 1},
                      {.type = 5, .id = 1}, {.type = 5, .id = 2}, {.type = 5, .id = 3},
                      {.type = 6, .id = 1}, {.type = 4, .id = 1}, {.type = 10, .id = 5},
                      {.type = 9, .id = 1}, {.id = 1, .typeName = L"TYPELIB"},               // other kinds
                      {.type = 24, .id = 1, .data = manifestXml("asInvoker")}});
    });
    expectText(fieldsText(blockOf(report, L"Resources")),
               L"Icons: 2\nCursors: 1\nBitmaps: 1\nDialogs: 3\nString tables: 1\nMenus: 1\nManifest: 1\nRCDATA: 1\nOther: 2\n");
    CHECK(!report.partial);
    CHECK(!findBlock(make(true, true, [](Image&) {}), L"Resources"));
}

// ---- The overlay ---------------------------------------------------------------------------------------------------
EVE_TEST(binfo_pe_overlay_is_named_after_its_first_bytes) {
    auto overlay = [](Buffer data) {
        Image image(true, false);
        image.overlay = std::move(data);
        return fieldsText(blockOf(reportOf(image.build()), L"Overlay"));
    };
    auto expected = [](std::wstring_view kind) { return std::format(L"File offset: 0x00000600\nSize: 64 bytes\nStarts with: {}\n", kind); };
    expectText(overlay(starting({'P', 'K', 3, 4})), expected(L"ZIP archive"));
    expectText(overlay(starting({'7', 'z', 0xbc, 0xaf, 0x27, 0x1c})), expected(L"7-Zip archive"));
    expectText(overlay(starting({'R', 'a', 'r', '!', 0x1a, 7})), expected(L"RAR archive"));
    expectText(overlay(starting({'M', 'S', 'C', 'F'})), expected(L"Cabinet archive"));
    expectText(overlay(starting({0xd0, 0xcf, 0x11, 0xe0})), expected(L"OLE compound file"));
    expectText(overlay(starting({0x1f, 0x8b})), expected(L"GZIP archive"));
    expectText(overlay(starting({0xfd, '7', 'z', 'X', 'Z'})), expected(L"XZ archive"));
    expectText(overlay(starting({'M', 'Z'})), expected(L"Windows executable"));
    expectText(overlay(starting({})), expected(L"Unknown data"));
    expectText(overlay(Buffer(64)), expected(L"Zero padding"));
    CHECK(!findBlock(make(true, false, [](Image&) {}), L"Overlay"));
}

EVE_TEST(binfo_pe_overlay_recognises_installers) {
    // NSIS: the first header (flags, 0xDEADBEEF, "NullsoftInst") sits at a 512-byte boundary inside the overlay.
    Buffer nsis = starting({'x'}, 2048);
    std::ranges::fill(nsis, std::byte{0});
    nsis[0] = std::byte{'x'};
    const std::string_view signature = "\xef\xbe\xad\xde" "NullsoftInst";
    std::ranges::copy(bytes(signature), nsis.begin() + 0x200 + 4);
    Image nsisImage(true, false);
    nsisImage.overlay = nsis;
    expectText(valueOf(reportOf(nsisImage.build()), L"Overlay", L"Starts with"), L"NSIS installer data");
    Buffer almost = nsis;
    almost[0x200 + 4 + 4] = std::byte{'X'};   // "XullsoftInst"
    nsisImage.overlay = almost;
    expectText(valueOf(reportOf(nsisImage.build()), L"Overlay", L"Starts with"), L"Unknown data");

    // Inno Setup: the RCDATA resource 11111 holds the table that finds the installer data.
    auto inno = [](uint32_t id) {
        Image image(true, false);
        addResources(image, image.section(".rsrc"), {{.type = 10, .id = id, .data = Buffer(8)}});
        image.overlay = randomBytes(600, 5);
        return valueOf(reportOf(image.build()), L"Overlay", L"Starts with");
    };
    expectText(inno(11111), L"Inno Setup installer data");
    expectText(inno(1), L"Unknown data");
}

EVE_TEST(binfo_pe_overlay_leaves_out_the_certificate_table) {
    Image image(true, false);
    image.certificate = winCertificate(pkcs7Sample());
    CHECK(!findBlock(reportOf(image.build()), L"Overlay"));
    // An overlay ahead of the table counts with its alignment padding: 100 bytes are 104 up to the 8-byte boundary.
    image.overlay = starting({'P', 'K', 3, 4}, 100);
    expectText(fieldsText(blockOf(reportOf(image.build()), L"Overlay")), L"File offset: 0x00000600\nSize: 104 bytes\nStarts with: ZIP archive\n");
    // Data after the table is an overlay too.
    image.overlay.clear();
    auto file = image.build();
    const auto tableEnd = file.size();
    const auto tail = starting({'M', 'S', 'C', 'F'}, 40);
    file.insert(file.end(), tail.begin(), tail.end());
    expectText(fieldsText(blockOf(reportOf(file), L"Overlay")), std::format(L"File offset: 0x{:08X}\nSize: 40 bytes\nStarts with: Cabinet archive\n", tableEnd));
}

// ---- The signature -------------------------------------------------------------------------------------------------
EVE_TEST(binfo_pe_signature_names_the_signer_without_verifying) {
    Image image(true, false);
    image.certificate = winCertificate(pkcs7Sample());
    const auto report = reportOf(image.build());
    CHECK(!report.partial);
    expectText(fieldsText(blockOf(report, L"Signature")),
               L"Status: Signed (signature not verified)\nSigner: Eve Test Signer\nIssuer: Eve Test Signer\n"
               L"Certificate valid from: 2024-01-02 03:04:05 UTC\nCertificate valid until: 2034-01-02 03:04:05 UTC\n");
}

EVE_TEST(binfo_pe_signature_that_cannot_be_decoded_is_only_reported) {
    auto status = [](Image& image) { return valueOf(reportOf(image.build()), L"Signature", L"Status"); };
    Image noise(true, false);
    noise.certificate = winCertificate(randomBytes(300, 9));
    expectText(status(noise), L"Certificate table present (312 bytes), not decoded");
    Image x509(true, false);
    x509.certificate = winCertificate(pkcs7Sample(), 1);   // a bare certificate, not PKCS #7 signed data
    expectText(status(x509), L"Certificate table present (616 bytes), not decoded");

    Image cut(true, false);
    cut.certificate = winCertificate(pkcs7Sample());
    auto file = cut.build();
    file.resize(file.size() - 100);
    const auto truncated = reportOf(file);
    CHECK(truncated.partial);
    CHECK(valueOf(truncated, L"Signature", L"Status").starts_with(L"Certificate table present"));

    auto beyond = cut.build();
    put(beyond, cut.directoryOffset(securityTable), 0x7fff0000);
    const auto lost = reportOf(beyond);
    CHECK(lost.partial);
    CHECK(valueOf(lost, L"Signature", L"Status").starts_with(L"Certificate table present"));
}
}
