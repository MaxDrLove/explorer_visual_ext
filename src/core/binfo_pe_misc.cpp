#include "binfo_pe.h"

namespace eve::binfo::detail {
namespace {
constexpr size_t maxDebugEntries = 64, debugEntrySize = 28, maxDebugData = 24 + 1024;
constexpr size_t maxDynamicEntries = 64;
constexpr uint32_t codeView = 2, reproducible = 16, extendedCharacteristics = 20;

std::wstring debugTypeName(uint32_t type) {
    static constexpr const wchar_t* names[] = {L"",           L"COFF",   L"CODEVIEW",   L"FPO",          L"MISC",         L"EXCEPTION",
                                               L"FIXUP",      L"OMAP_TO_SRC", L"OMAP_FROM_SRC", L"BORLAND", L"RESERVED10", L"CLSID",
                                               L"VC_FEATURE", L"POGO",   L"ILTCG",      L"MPX",          L"REPRO",        L"EMBEDDED_PORTABLE_PDB",
                                               L"SPGO",       L"PDBCHECKSUM", L"EX_DLLCHARACTERISTICS"};
    if (type >= 1 && type < std::size(names)) return names[type];
    return std::format(L"TYPE_{}", type);
}

std::wstring guid(const Blob& blob, size_t at) {
    return std::format(L"{{{:08X}-{:04X}-{:04X}-{:02X}{:02X}-{:02X}{:02X}{:02X}{:02X}{:02X}{:02X}}}", blob.u32(at), blob.u16(at + 4), blob.u16(at + 6),
                       blob.u8(at + 8), blob.u8(at + 9), blob.u8(at + 10), blob.u8(at + 11), blob.u8(at + 12), blob.u8(at + 13), blob.u8(at + 14),
                       blob.u8(at + 15));
}

struct Magic {
    std::string_view bytes;
    const wchar_t* name;
};
constexpr Magic overlayMagics[] = {
    {"PK\x03\x04", L"ZIP archive"},       {"7z\xbc\xaf\x27\x1c", L"7-Zip archive"},
    {"Rar!\x1a\x07", L"RAR archive"},     {"MSCF", L"Cabinet archive"},
    {"\xd0\xcf\x11\xe0", L"OLE compound file"}, {"\x1f\x8b", L"GZIP archive"},
    {"\xfd" "7zXZ", L"XZ archive"},       {"MZ", L"Windows executable"},
};

bool startsWith(const Blob& blob, std::string_view magic) {
    return blob.size() >= magic.size() && chars(blob.slice(0, magic.size())) == magic;
}

// The first header of an NSIS installer (flags, 0xDEADBEEF, "NullsoftInst") sits at a 512-byte boundary a little after the
// stub, which is where the NSIS loader itself looks for it.
constexpr size_t nsisWindow = 32 * 1024, nsisStride = 512;
bool hasNsisHeader(const Blob& window) {
    constexpr std::string_view signature = "\xef\xbe\xad\xde" "NullsoftInst";
    for (size_t at = 0; at + 4 + signature.size() <= window.size(); at += nsisStride)
        if (chars(window.slice(at + 4, signature.size())) == signature) return true;
    return false;
}

// Where the loader-ready data of the image ends in the file: the end of the last section's raw data (or the headers).
uint64_t imageEnd(const Pe& pe) {
    uint64_t end = std::min<uint64_t>(pe.headersSize, pe.fileSize);
    for (const auto& s : pe.sections)
        if (s.rawSize) end = std::max(end, uint64_t{s.rawOffset} + s.rawSize);
    return end;
}

// Where the table of dynamic value relocations is, if the load configuration names one: in the section it says (1-based),
// else at the virtual address it gives.
std::optional<uint64_t> dynamicRelocationTable(const Pe& pe, uint64_t address, uint32_t offset, uint32_t section) {
    if (section >= 1 && section <= pe.sections.size()) return uint64_t{pe.sections[section - 1].virtualAddress} + offset;
    if (address > pe.imageBase && address - pe.imageBase < 0x100000000ull) return address - pe.imageBase;
    return std::nullopt;
}
}

void readLoadConfig(Context& ctx) {
    const auto& pe = ctx.pe;
    const auto& dir = pe.dir(dirLoadConfig);
    if (!dir.address) return;
    const Blob config = ctx.at(dir.address, 0x100);
    if (config.size() < 4) {
        ctx.partial = true;
        return;
    }
    // A field exists only when the structure's own Size field says the linker wrote it.
    const uint32_t size = config.u32(0);
    auto covers = [&](uint64_t offset, uint64_t width) { return size >= offset + width && config.has(offset, width); };

    uint64_t chpe = 0, dynamicAddress = 0;
    uint32_t dynamicOffset = 0, dynamicSection = 0;
    bool dynamicCovered = false;
    if (pe.pe64) {
        ctx.stackCookie = covers(0x58, 8) && config.u64(0x58) != 0;
        chpe = covers(0xc8, 8) ? config.u64(0xc8) : 0;
        dynamicCovered = covers(0xc0, 8) && covers(0xe0, 6);
        dynamicAddress = config.u64(0xc0);
        dynamicOffset = config.u32(0xe0);
        dynamicSection = config.u32(0xe4) & 0xffff;
    } else {
        ctx.stackCookie = covers(0x3c, 4) && config.u32(0x3c) != 0;
        ctx.safeSeh = covers(0x40, 8) && config.u32(0x40) != 0 && config.u32(0x44) != 0;
        chpe = covers(0x7c, 4) ? config.u32(0x7c) : 0;
        dynamicCovered = covers(0x78, 4) && covers(0x88, 6);
        dynamicAddress = config.u32(0x78);
        dynamicOffset = config.u32(0x88);
        dynamicSection = config.u32(0x8c) & 0xffff;
    }

    // ARM64EC code is in an image that says AMD64 but carries the hybrid metadata.
    if (pe.pe64 && pe.machine == 0x8664 && chpe) ctx.armEc = true;
    if (pe.machine == 0xaa64 && dynamicCovered && dynamicAddress) {
        // ARM64X images mutate into their ARM64EC form through dynamic relocations of kind 6.
        const auto table = dynamicRelocationTable(pe, dynamicAddress, dynamicOffset, dynamicSection);
        if (!table) return;
        const Blob header = ctx.at(*table, 8);
        if (header.size() < 8 || header.u32(0) != 1) return;
        const uint64_t total = header.u32(4), step = pe.pe64 ? 12 : 8;
        const Blob entries = ctx.at(*table + 8, std::min<uint64_t>(total, 64 * 1024));
        uint64_t at = 0;
        for (size_t n = 0; n < maxDynamicEntries && at + step <= total && entries.has(at, step); ++n) {
            const uint64_t symbol = pe.pe64 ? entries.u64(at) : entries.u32(at);
            if (symbol == 6) {
                ctx.armX = true;
                return;
            }
            at += step + entries.u32(at + (pe.pe64 ? 8 : 4));
        }
    }
}

std::optional<Block> debugBlock(Context& ctx) {
    const auto& w = ctx.words;
    const auto& dir = ctx.pe.dir(dirDebug);
    if (!dir.address || dir.size < debugEntrySize) return std::nullopt;
    const uint64_t claimed = dir.size / debugEntrySize, count = std::min<uint64_t>(claimed, maxDebugEntries);
    if (claimed > maxDebugEntries) ctx.partial = true;
    const Blob table = ctx.at(dir.address, count * debugEntrySize);
    if (table.size() < debugEntrySize) {
        ctx.partial = true;
        return std::nullopt;
    }

    std::wstring pdb, id, age;
    std::vector<std::wstring> types;
    for (size_t i = 0; table.has(i * debugEntrySize, debugEntrySize); ++i) {
        const size_t at = i * debugEntrySize;
        const uint32_t type = table.u32(at + 12), size = table.u32(at + 16), pointer = table.u32(at + 24);
        if (const auto name = debugTypeName(type); std::ranges::find(types, name) == types.end()) types.push_back(name);
        if (type == reproducible) ctx.reproducible = true;
        if (!pointer) continue;
        if (type == extendedCharacteristics && size >= 4) {
            if (const Blob data = ctx.reader.read(pointer, 4); data.size() == 4) ctx.shadowStack = data.u32(0) & 1;
        } else if (type == codeView && pdb.empty() && size >= 16) {
            const Blob data = ctx.reader.read(pointer, std::min<uint64_t>(size, maxDebugData));
            if (startsWith(data, "RSDS") && data.size() >= 24) {
                id = guid(data, 4);
                age = std::to_wstring(data.u32(20));
                pdb = ansi(data.cstring(24, textLimit));
            } else if (startsWith(data, "NB10") && data.size() >= 16) {
                age = std::to_wstring(data.u32(12));
                pdb = ansi(data.cstring(16, textLimit));
            }
        }
    }

    Block block;
    block.title = w.t(L"Debug");
    if (!pdb.empty()) block.fields.push_back({w.t(L"PDB path"), pdb});
    if (!id.empty()) block.fields.push_back({w.t(L"GUID"), id});
    if (!age.empty()) block.fields.push_back({w.t(L"Age"), age});
    block.fields.push_back({w.t(L"Entry types"), join(types, L", ")});
    return block;
}

std::optional<Block> clrBlock(Context& ctx) {
    const auto& w = ctx.words;
    const auto& dir = ctx.pe.dir(dirClr);
    if (!dir.address) return std::nullopt;
    const Blob header = ctx.at(dir.address, 72);
    if (header.size() < 72 || header.u32(0) < 72) return std::nullopt;
    const uint32_t flags = header.u32(16), entry = header.u32(20), metadata = header.u32(8);

    // The metadata root names the runtime the assembly was built for: "BSJB", versions, a length, the version string.
    const Blob root = ctx.at(metadata, 16);
    if (root.u32(0) != 0x424a5342) return std::nullopt;
    const uint32_t length = std::min<uint32_t>(root.u32(12), 255);
    const Blob version = ctx.at(uint64_t{metadata} + 16, length);

    ctx.managed = true;
    ctx.managedOnly = flags & 0x1;
    ctx.required32 = flags & 0x2;
    ctx.preferred32 = flags & 0x20000;

    Block block;
    block.title = L".NET";
    if (const auto text = version.cstring(0, length); !text.empty()) block.fields.push_back({w.t(L"Runtime version"), ansi(text, 64)});
    std::vector<std::wstring> names;
    const std::pair<uint32_t, const wchar_t*> kinds[] = {{0x1, L"IL only"},           {0x2, L"32-bit required"},     {0x20000, L"32-bit preferred"},
                                                         {0x8, L"Strong-name signed"}, {0x10, L"Native entry point"}, {0x10000, L"Track debug data"},
                                                         {0x4, L"IL library"}};
    for (const auto& [bit, name] : kinds)
        if (flags & bit) names.push_back(w.t(name));
    block.fields.push_back({w.t(L"Flags"), names.empty() ? w.t(L"None") : join(names, L", ")});
    if (entry) block.fields.push_back({w.t(flags & 0x10 ? L"Native entry point" : L"Entry point token"), hex(entry, 8)});
    block.fields.push_back({w.t(L"Mixed mode (managed and native code)"), w.yesNo(!(flags & 0x1))});
    return block;
}

std::optional<Block> overlayBlock(Context& ctx) {
    const auto& w = ctx.words;
    const auto& pe = ctx.pe;
    const uint64_t end = imageEnd(pe);
    if (end >= pe.fileSize) return std::nullopt;

    // The certificate table sits after the image and is not part of what the overlay is; what is on either side is.
    uint64_t first = end, size = pe.fileSize - end;
    const auto& certificate = pe.dir(dirSecurity);
    if (certificate.address && certificate.size && certificate.address >= end && certificate.address < pe.fileSize) {
        const uint64_t after = std::min<uint64_t>(pe.fileSize, uint64_t{certificate.address} + certificate.size);
        uint64_t before = certificate.address - end;
        if (before < 8) before = 0;   // alignment padding of the table
        size = before + (pe.fileSize - after);
        if (!before) first = after;
    }
    if (!size) return std::nullopt;

    const Blob start = ctx.reader.read(first, 512);
    std::wstring kind;
    if (start.size() >= 16 && std::ranges::all_of(start.bytes().first(16), [](std::byte b) { return b == std::byte{0}; })) {
        kind = w.t(L"Zero padding");
    } else if (hasNsisHeader(ctx.reader.read(first, static_cast<size_t>(std::min<uint64_t>(size, nsisWindow))))) {
        kind = w.fill(L"{} installer data", {L"NSIS"});
    } else if (!ctx.installer.empty()) {
        kind = w.fill(L"{} installer data", {ctx.installer});
    } else {
        for (const auto& magic : overlayMagics)
            if (startsWith(start, magic.bytes)) {
                kind = w.t(magic.name);
                break;
            }
        if (kind.empty()) kind = w.t(L"Unknown data");
    }

    Block block;
    block.title = w.t(L"Overlay");
    block.fields.push_back({w.t(L"File offset"), hex(first, 8)});
    block.fields.push_back({w.t(L"Size"), w.size(size)});
    block.fields.push_back({w.t(L"Starts with"), std::move(kind)});
    return block;
}
}
