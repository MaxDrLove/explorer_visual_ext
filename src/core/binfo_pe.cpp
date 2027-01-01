#include "binfo_pe.h"

namespace eve::binfo::detail {
namespace {
constexpr uint32_t executable = 0x20000000, readable = 0x40000000, writable = 0x80000000, codeSection = 0x20;
constexpr uint64_t entropySample = 64 * 1024, entropyBudget = MiB;
constexpr size_t entropyBlock = 8 * 1024;
constexpr double packedEntropy = 7.2;

struct Machine {
    uint16_t id;
    const wchar_t* brief;
    const wchar_t* full;
};
constexpr Machine machines[] = {
    {0x014c, L"x86", L"x86"},
    {0x8664, L"x64", L"x64 (AMD64)"},
    {0x01c0, L"ARM", L"ARM"},
    {0x01c2, L"ARM Thumb", L"ARM Thumb"},
    {0x01c4, L"ARM Thumb-2", L"ARM Thumb-2"},
    {0xaa64, L"ARM64", L"ARM64"},
    {0xa641, L"ARM64EC", L"ARM64EC"},
    {0xa64e, L"ARM64X", L"ARM64X"},
    {0x0200, L"IA-64", L"IA-64"},
    {0x5032, L"RISC-V", L"RISC-V (32-bit)"},
    {0x5064, L"RISC-V", L"RISC-V (64-bit)"},
    {0x5128, L"RISC-V", L"RISC-V (128-bit)"},
    {0x6232, L"LoongArch", L"LoongArch (32-bit)"},
    {0x6264, L"LoongArch", L"LoongArch (64-bit)"},
    {0x0ebc, L"EBC", L"EBC"},
    {0x0166, L"MIPS", L"MIPS"},
    {0x0266, L"MIPS", L"MIPS16"},
    {0x0366, L"MIPS", L"MIPS with FPU"},
    {0x0466, L"MIPS", L"MIPS16 with FPU"},
    {0x01f0, L"PowerPC", L"PowerPC"},
    {0x01f1, L"PowerPC", L"PowerPC with FPU"},
    {0x0184, L"Alpha", L"Alpha"},
    {0x0284, L"Alpha", L"Alpha 64"},
    {0x01a2, L"SuperH", L"SuperH SH3"},
    {0x01a3, L"SuperH", L"SuperH SH3-DSP"},
    {0x01a6, L"SuperH", L"SuperH SH4"},
    {0x01a8, L"SuperH", L"SuperH SH5"},
    {0x9041, L"M32R", L"M32R"},
    {0x01d3, L"AM33", L"AM33"},
};

std::wstring machineName(const Context& ctx, bool brief) {
    if (ctx.armX) return L"ARM64X";
    if (ctx.armEc) return L"ARM64EC";
    const auto id = ctx.pe.machine;
    for (const auto& m : machines)
        if (m.id == id) return brief ? m.brief : m.full;
    return id ? hex(id, 4) : L"0x0000";
}

std::wstring version(uint64_t major, uint64_t minor) { return std::format(L"{}.{}", major, minor); }

std::wstring flagText(uint32_t flags) {
    std::wstring out = L"---";
    if (flags & readable) out[0] = L'R';
    if (flags & writable) out[1] = L'W';
    if (flags & executable) out[2] = L'X';
    return out;
}

bool startsWithNoCase(std::wstring_view text, std::wstring_view prefix) {
    return text.size() >= prefix.size() &&
           std::ranges::equal(text.substr(0, prefix.size()), prefix,
                              [](wchar_t a, wchar_t b) { return std::towupper(a) == std::towupper(b); });
}

const wchar_t* subsystemName(uint16_t subsystem) {
    switch (subsystem) {
    case 0: return L"Unknown";
    case 1: return L"Native";
    case 2: return L"Windows GUI";
    case 3: return L"Windows console";
    case 5: return L"OS/2 console";
    case 7: return L"POSIX console";
    case 8: return L"Native Windows 9x driver";
    case 9: return L"Windows CE GUI";
    case 10: return L"EFI application";
    case 11: return L"EFI boot service driver";
    case 12: return L"EFI runtime driver";
    case 13: return L"EFI ROM image";
    case 14: return L"Xbox";
    case 16: return L"Windows boot application";
    default: return nullptr;
    }
}

bool isEfi(uint16_t subsystem) noexcept { return subsystem >= 10 && subsystem <= 13; }

bool isDriver(const Context& ctx) {
    const auto& pe = ctx.pe;
    if (pe.subsystem != 1) return false;
    if ((pe.dllCharacteristics & 0x2000) || (pe.characteristics & 0x1000) || ctx.driverImports) return true;
    return std::ranges::any_of(pe.sections, [](const Section& s) { return s.name == L"INIT" || startsWithNoCase(s.name, L"PAGE"); });
}

struct Identity {
    std::wstring kind, type;
};

Identity identify(const Context& ctx) {
    const auto& w = ctx.words;
    const auto& pe = ctx.pe;
    const std::wstring format = pe.pe64 ? L"PE32+" : L"PE32";
    const std::wstring brief = machineName(ctx, true);
    Identity out;
    if (isEfi(pe.subsystem)) {
        out.type = w.t(subsystemName(pe.subsystem));
        out.kind = out.type + L", " + brief;
    } else if (isDriver(ctx)) {
        out.type = w.t(L"Kernel driver");
        out.kind = out.type + L", " + brief;
    } else {
        if (pe.isDll()) {
            out.type = w.t(L"Library (DLL)");
            out.kind = w.fill(L"{} DLL", {format}) + L", " + brief;
        } else if (pe.subsystem == 2) {
            out.type = w.t(L"Executable (GUI)");
            out.kind = w.fill(L"{} executable (GUI)", {format}) + L", " + brief;
        } else if (pe.subsystem == 3) {
            out.type = w.t(L"Executable (console)");
            out.kind = w.fill(L"{} executable (console)", {format}) + L", " + brief;
        } else if (pe.subsystem == 1) {
            out.type = w.t(L"Native executable");
            out.kind = w.fill(L"{} native executable", {format}) + L", " + brief;
        } else {
            out.type = w.t(L"Executable");
            out.kind = w.fill(L"{} executable", {format}) + L", " + brief;
        }
        if (ctx.managed) {
            const bool anyCpu = !pe.pe64 && pe.machine == 0x14c && ctx.managedOnly && !ctx.required32;
            if (anyCpu) out.kind = w.fill(ctx.preferred32 ? L".NET assembly (AnyCPU, 32-bit preferred), {}" : L".NET assembly (AnyCPU), {}", {format});
            else out.kind = w.fill(L".NET assembly ({}), {}", {brief, format});
        }
    }
    return out;
}

std::wstring entryPoint(const Context& ctx) {
    const auto& pe = ctx.pe;
    std::wstring out = hex(pe.entry, 8);
    for (const auto& s : pe.sections) {
        const uint64_t extent = std::max<uint64_t>(s.virtualSize, s.rawSize);
        if (pe.entry >= s.virtualAddress && pe.entry - s.virtualAddress < extent) {
            out += L" (" + s.name + L")";
            break;
        }
    }
    return out;
}

Block summaryBlock(Context& ctx, const Identity& identity) {
    const auto& w = ctx.words;
    const auto& pe = ctx.pe;
    Block block;
    block.title = w.t(L"Summary");
    auto add = [&](std::wstring_view label, std::wstring value) { block.fields.push_back({w.t(label), std::move(value)}); };
    add(L"File type", identity.type);
    add(L"Architecture", machineName(ctx, false));
    const auto* subsystem = subsystemName(pe.subsystem);
    add(L"Subsystem", subsystem ? w.t(subsystem) : hex(pe.subsystem, 4));
    add(L"Timestamp", ctx.reproducible ? w.t(L"Reproducible build") : pe.timestamp ? utc(pe.timestamp) : w.t(L"Not set"));
    if (pe.entry) add(L"Entry point", entryPoint(ctx));
    add(L"Image base", hex(pe.imageBase, pe.pe64 ? 16 : 8));
    add(L"Size of image", w.size(pe.imageSize));
    add(L"Checksum", pe.checksum ? hex(pe.checksum, 8) : w.t(L"Not set"));
    if (pe.linkerMajor || pe.linkerMinor) add(L"Linker version", version(pe.linkerMajor, pe.linkerMinor));
    add(L"Operating system version", version(pe.osVersion[0], pe.osVersion[1]));
    add(L"Subsystem version", version(pe.subsystemVersion[0], pe.subsystemVersion[1]));
    if (pe.imageVersion[0] || pe.imageVersion[1]) add(L"Image version", version(pe.imageVersion[0], pe.imageVersion[1]));
    add(L"File size", w.size(pe.fileSize));
    return block;
}

Block securityBlock(const Context& ctx) {
    const auto& w = ctx.words;
    const auto& pe = ctx.pe;
    Block block;
    block.title = w.t(L"Security features");
    auto add = [&](std::wstring_view label, bool value) { block.fields.push_back({w.t(label), w.yesNo(value)}); };
    const uint32_t dll = pe.dllCharacteristics;
    add(L"ASLR (dynamic base)", dll & 0x40);
    if (pe.pe64) add(L"High-entropy ASLR", dll & 0x20);
    add(L"DEP (NX compatible)", dll & 0x100);
    add(L"Control Flow Guard", dll & 0x4000);
    add(L"Stack cookie (GS)", ctx.stackCookie);
    if (pe.machine == 0x14c) add(L"Safe exception handlers", ctx.safeSeh);
    add(L"Shadow stack (CET)", ctx.shadowStack);
    add(L"Force integrity", dll & 0x80);
    add(L"AppContainer", dll & 0x1000);
    add(L"Terminal Server aware", dll & 0x8000);
    if (!pe.pe64) add(L"Large address aware", pe.characteristics & 0x20);
    add(L"No SEH", dll & 0x400);
    if (ctx.hasManifest)
        block.fields.push_back({w.t(L"Manifest: requested execution level"), ctx.executionLevel.empty() ? w.t(L"Not set") : ctx.executionLevel});
    return block;
}

// Shannon entropy of what a section holds: all of it when small, else eight evenly spaced blocks.
std::optional<double> sectionEntropy(Context& ctx, const Section& s, uint64_t& budget) {
    const auto& pe = ctx.pe;
    if (!s.rawSize || s.mapOffset >= pe.fileSize) return std::nullopt;
    const uint64_t length = std::min<uint64_t>(s.rawSize, pe.fileSize - s.mapOffset);
    const uint64_t take = std::min(length, entropySample);
    if (take > budget) return std::nullopt;
    budget -= take;
    if (length <= entropySample) {
        const Blob all = ctx.reader.sample(s.mapOffset, static_cast<size_t>(length));
        return all.size() == length ? std::optional(entropy(all.bytes())) : std::nullopt;
    }
    Buffer data;
    data.reserve(static_cast<size_t>(take));
    for (uint64_t k = 0; k < 8; ++k) {
        const Blob part = ctx.reader.sample(s.mapOffset + k * ((length - entropyBlock) / 7), entropyBlock);
        if (part.size() != entropyBlock) return std::nullopt;
        data.insert(data.end(), part.bytes().begin(), part.bytes().end());
    }
    return entropy(data);
}

std::optional<Block> sectionsBlock(Context& ctx) {
    const auto& w = ctx.words;
    const auto& pe = ctx.pe;
    if (pe.sections.empty()) return std::nullopt;
    Block block;
    block.title = w.t(L"Sections");
    block.table.head = {w.t(L"Section"), w.t(L"Virtual address"), w.t(L"Virtual size"), w.t(L"Raw size"),
                        w.t(L"Raw offset"), w.t(L"Flags"), w.t(L"Entropy")};
    block.table.right = {false, true, true, true, true, false, true};
    uint64_t budget = entropyBudget;
    std::vector<std::wstring> packed, both;
    bool upx = false;
    size_t index = 0;
    for (const auto& s : pe.sections) {
        if ((++index & 15) == 0 && ctx.reader.expired()) break;
        const auto bits = sectionEntropy(ctx, s, budget);
        block.table.rows.push_back({s.name, hex(s.virtualAddress, 8), hex(s.virtualSize, 8), hex(s.rawSize, 8), hex(s.rawOffset, 8),
                                    flagText(s.flags), bits ? w.decimal(*bits, 2) : L"-"});
        const bool code = s.flags & (executable | codeSection);
        if (bits && *bits > packedEntropy && code) packed.push_back(s.name);
        if ((s.flags & executable) && (s.flags & writable)) both.push_back(s.name);
        upx = upx || startsWithNoCase(s.name, L"UPX");
    }
    std::vector<std::wstring> hints;
    if (upx) hints.push_back(w.t(L"Section names of the UPX packer"));
    if (!packed.empty()) hints.push_back(w.fill(L"Packed or encrypted data in {}", {join(packed, L", ")}));
    if (!both.empty()) hints.push_back(w.fill(L"Writable and executable section: {}", {join(both, L", ")}));
    if (!hints.empty()) block.fields.push_back({w.t(L"Hints"), join(hints, L"; ")});
    return block;
}

template<class Step> void guarded(Context& ctx, Step&& step) noexcept {
    try {
        step();
    } catch (...) {
        ctx.partial = true;
    }
}
}

std::optional<Place> Pe::place(uint64_t rva) const noexcept {
    for (const auto& s : sections) {
        if (rva < s.virtualAddress) continue;
        const uint64_t delta = rva - s.virtualAddress;
        if (delta >= s.rawSize) continue;
        const uint64_t offset = s.mapOffset + delta;
        if (offset >= fileSize) continue;
        return Place{offset, std::min<uint64_t>(s.rawSize - delta, fileSize - offset)};
    }
    const uint64_t headers = std::min<uint64_t>(headersSize, fileSize);
    if (rva < headers) return Place{rva, headers - rva};
    return std::nullopt;
}

Blob Context::at(uint64_t rva, uint64_t length) {
    const auto place = pe.place(rva);
    if (!place) return {};
    return reader.read(place->offset, static_cast<size_t>(std::min<uint64_t>({length, place->available, oneRead})));
}

std::string Context::text(uint64_t rva, size_t limit) {
    const Blob blob = at(rva, limit + 1);
    return blob.clipped(0, limit);
}

std::optional<Pe> readPe(Reader& reader) {
    Pe pe;
    pe.fileSize = reader.size();
    const Blob dos = reader.read(0, 0x40);
    if (dos.size() < 0x40 || dos.u16(0) != 0x5a4d) return std::nullopt;
    const uint64_t offset = dos.u32(0x3c);
    if (offset < 4 || offset > pe.fileSize || pe.fileSize - offset < 24) return std::nullopt;
    const Blob nt = reader.read(offset, 24);
    if (nt.size() < 24 || nt.u32(0) != 0x4550) return std::nullopt;
    pe.headerOffset = offset;
    pe.machine = static_cast<uint16_t>(nt.u16(4));
    pe.claimedSections = nt.u16(6);
    pe.timestamp = nt.u32(8);
    pe.symbolTable = nt.u32(12);
    pe.symbolCount = nt.u32(16);
    const uint64_t optionalSize = nt.u16(20);
    pe.characteristics = static_cast<uint16_t>(nt.u16(22));

    const uint64_t optionalAt = offset + 24;
    const Blob optional = reader.read(optionalAt, static_cast<size_t>(std::min(optionalSize, pe.fileSize - optionalAt)));
    const uint32_t magic = optional.u16(0);
    pe.pe64 = magic == 0x20b;
    if ((magic != 0x10b && magic != 0x20b) || optional.size() < (pe.pe64 ? 112u : 96u)) pe.damaged = true;
    if (magic == 0x10b || magic == 0x20b) {
        pe.linkerMajor = static_cast<uint8_t>(optional.u8(2));
        pe.linkerMinor = static_cast<uint8_t>(optional.u8(3));
        pe.entry = optional.u32(16);
        pe.imageBase = pe.pe64 ? optional.u64(24) : optional.u32(28);
        pe.sectionAlignment = optional.u32(32);
        pe.fileAlignment = optional.u32(36);
        pe.osVersion = {static_cast<uint16_t>(optional.u16(40)), static_cast<uint16_t>(optional.u16(42))};
        pe.imageVersion = {static_cast<uint16_t>(optional.u16(44)), static_cast<uint16_t>(optional.u16(46))};
        pe.subsystemVersion = {static_cast<uint16_t>(optional.u16(48)), static_cast<uint16_t>(optional.u16(50))};
        pe.imageSize = optional.u32(56);
        pe.headersSize = optional.u32(60);
        pe.checksum = optional.u32(64);
        pe.subsystem = static_cast<uint16_t>(optional.u16(68));
        pe.dllCharacteristics = static_cast<uint16_t>(optional.u16(70));
        const uint64_t first = pe.pe64 ? 112 : 96;
        const uint64_t declared = optional.u32(pe.pe64 ? 108 : 92);
        for (uint64_t i = 0; i < std::min<uint64_t>(declared, pe.directory.size()); ++i) {
            if (!optional.has(first + i * 8, 8)) {
                pe.damaged = true;
                break;
            }
            pe.directory[i] = {optional.u32(first + i * 8), optional.u32(first + i * 8 + 4)};
        }
    }

    const uint64_t count = std::min<uint64_t>(pe.claimedSections, maxSections);
    if (pe.claimedSections > maxSections) pe.damaged = true;
    const uint64_t tableAt = optionalAt + optionalSize;
    const uint64_t tableBytes = tableAt < pe.fileSize ? std::min(count * 40, pe.fileSize - tableAt) : 0;
    const Blob table = reader.read(tableAt, static_cast<size_t>(tableBytes));
    const bool aligned = pe.fileAlignment >= 0x200;
    for (uint64_t i = 0; i < count; ++i) {
        if (!table.has(i * 40, 40)) {
            pe.damaged = true;
            break;
        }
        Section s;
        s.virtualSize = table.u32(i * 40 + 8);
        s.virtualAddress = table.u32(i * 40 + 12);
        s.rawSize = table.u32(i * 40 + 16);
        s.rawOffset = table.u32(i * 40 + 20);
        s.flags = table.u32(i * 40 + 36);
        s.mapOffset = aligned ? (s.rawOffset & ~0x1ffull) : s.rawOffset;
        std::string name(chars(table.slice(i * 40, 8)));
        name.resize(name.find('\0') == std::string::npos ? name.size() : name.find('\0'));
        // "/123" names a string of the COFF string table that follows the symbols (MinGW puts long names there).
        if (name.size() > 1 && name[0] == '/' && std::ranges::all_of(name.substr(1), [](char c) { return c >= '0' && c <= '9'; })) {
            const uint64_t at = uint64_t{pe.symbolTable} + uint64_t{pe.symbolCount} * 18 + std::strtoull(name.c_str() + 1, nullptr, 10);
            if (pe.symbolTable && at < pe.fileSize) {
                const Blob full = reader.read(at, 256);
                if (const auto text = full.cstring(0, 255); !text.empty()) name = std::string(text);
            }
        }
        s.name = ansi(name, 64);
        pe.sections.push_back(std::move(s));
    }
    return pe;
}

std::optional<Report> inspectPe(const IByteStream& stream, uint64_t size, Bytes head, const Language& language, ULONGLONG budget) {
    Reader reader(stream, size, head, budget);
    auto parsed = readPe(reader);
    if (!parsed) return std::nullopt;
    const Words words(language);
    Context ctx{reader, *parsed, words};
    ctx.partial = parsed->damaged;

    std::optional<Block> exports, debug, clr, overlay, sections;
    std::vector<Block> imports;
    std::optional<Block> signature;
    guarded(ctx, [&] { readLoadConfig(ctx); });
    guarded(ctx, [&] { debug = debugBlock(ctx); });
    guarded(ctx, [&] { readResources(ctx); });
    guarded(ctx, [&] { clr = clrBlock(ctx); });
    guarded(ctx, [&] { exports = exportsBlock(ctx); });
    guarded(ctx, [&] { importBlocks(ctx, imports); });
    guarded(ctx, [&] { signature = signatureBlock(ctx); });
    guarded(ctx, [&] { overlay = overlayBlock(ctx); });
    guarded(ctx, [&] { sections = sectionsBlock(ctx); });

    Report report;
    const Identity identity = identify(ctx);
    report.kind = identity.kind;
    report.blocks.push_back(summaryBlock(ctx, identity));
    if (!ctx.versionFields.empty()) report.blocks.push_back({words.t(L"Version information"), std::move(ctx.versionFields), {}});
    if (exports) report.blocks.push_back(std::move(*exports));
    std::ranges::move(imports, std::back_inserter(report.blocks));
    if (signature) report.blocks.push_back(std::move(*signature));
    report.blocks.push_back(securityBlock(ctx));
    if (clr) report.blocks.push_back(std::move(*clr));
    if (sections) report.blocks.push_back(std::move(*sections));
    if (debug) report.blocks.push_back(std::move(*debug));
    if (!ctx.resourceFields.empty()) report.blocks.push_back({words.t(L"Resources"), std::move(ctx.resourceFields), {}});
    if (overlay) report.blocks.push_back(std::move(*overlay));
    report.partial = ctx.partial || reader.cut();
    return report;
}
}
