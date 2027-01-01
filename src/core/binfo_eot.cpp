#include "binfo_eot.h"

namespace eve::binfo::detail {
namespace {
constexpr uint64_t fixedSize = 82;
constexpr uint32_t flagSubset = 0x1, flagCompressed = 0x4, flagFailIfVariation = 0x10, flagEudc = 0x20, flagValidation = 0x40, flagWebObject = 0x80,
                   flagXor = 0x10000000;
constexpr size_t maxListedTables = 64, maxScannedTables = 256, maxNameBytes = 64 * 1024, maxNameRecords = 512;

// The font data of an EOT file is an sfnt: big-endian, unlike the header in front of it.
uint32_t be16(const Blob& blob, uint64_t at) noexcept { return (blob.u8(at) << 8) | blob.u8(at + 1); }
uint32_t be32(const Blob& blob, uint64_t at) noexcept { return (be16(blob, at) << 16) | be16(blob, at + 2); }

Blob decrypted(Blob blob, bool encrypted) {
    if (!encrypted) return blob;
    Buffer copy(blob.bytes().begin(), blob.bytes().end());
    for (auto& byte : copy) byte ^= std::byte{0x50};
    return Blob(std::move(copy));
}

std::wstring versionText(uint32_t version) {
    return version == 0x00020002 ? L"2.2" : version == 0x00020001 ? L"2.1" : L"1.0";
}

std::wstring permissions(const Words& w, uint32_t fsType) {
    std::vector<std::wstring> parts;
    // The most restrictive usage bit decides what the font may be used for.
    if (fsType & 0x2) parts.push_back(w.t(L"Restricted license"));
    else if (fsType & 0x4) parts.push_back(w.t(L"Preview and print"));
    else if (fsType & 0x8) parts.push_back(w.t(L"Editable"));
    else parts.push_back(w.t(L"Installable"));
    if (fsType & 0x100) parts.push_back(w.t(L"no subsetting"));
    if (fsType & 0x200) parts.push_back(w.t(L"bitmaps only"));
    return join(parts, L", ");
}

std::wstring flagNames(const Words& w, uint32_t flags) {
    static constexpr std::pair<uint32_t, const wchar_t*> kinds[] = {
        {flagSubset, L"Subset"},          {flagCompressed, L"MicroType Express compression"}, {flagFailIfVariation, L"Fail if variation simulated"},
        {flagEudc, L"EUDC embedded"},     {flagValidation, L"Validation tests"},              {flagWebObject, L"Web object"},
        {flagXor, L"XOR encrypted"},
    };
    std::vector<std::wstring> names;
    for (const auto& [bit, name] : kinds)
        if (flags & bit) names.push_back(w.t(name));
    return names.empty() ? w.t(L"None") : join(names, L", ");
}

std::wstring hexBytes(const Blob& blob, size_t at, size_t count) {
    std::wstring out;
    for (size_t i = 0; i < count; ++i) out += std::format(L"{}{:02X}", i ? L" " : L"", blob.u8(at + i));
    return out;
}

std::wstring tagText(const Blob& blob, uint64_t at) {
    std::wstring out;
    for (uint64_t i = 0; i < 4; ++i) {
        const uint32_t c = blob.u8(at + i);
        out += c >= 0x20 && c < 0x7f ? static_cast<wchar_t>(c) : L'?';
    }
    return out;
}

// The string of a name-table entry: the best language of the best platform for `id`, or empty.
std::wstring nameString(const Blob& table, uint32_t id) {
    const size_t records = std::min<size_t>(be16(table, 2), maxNameRecords);
    const uint64_t storage = be16(table, 4);
    int bestRank = 100;
    uint32_t bestPlatform = 0;
    Bytes best;
    for (size_t i = 0; i < records; ++i) {
        const uint64_t at = 6 + i * 12;
        if (!table.has(at, 12) || be16(table, at + 6) != id) continue;
        const uint32_t platform = be16(table, at), language = be16(table, at + 4);
        const int rank = platform == 3 ? (language == 0x409 ? 0 : 1) : platform == 0 ? 2 : platform == 1 ? 3 : 9;
        if (rank >= bestRank) continue;
        const Bytes raw = table.slice(storage + be16(table, at + 10), be16(table, at + 8));
        if (raw.empty()) continue;
        bestRank = rank;
        bestPlatform = platform;
        best = raw;
    }
    if (best.empty()) return {};
    return bestPlatform == 3 || bestPlatform == 0 ? utf16(best, true) : ansi(chars(best));
}

std::wstring sfntFormat(const Words& w, uint32_t version) {
    switch (version) {
    case 0x00010000:
    case 0x74727565: return w.t(L"TrueType");
    case 0x4f54544f: return w.t(L"OpenType (CFF)");
    case 0x74746366: return w.t(L"TrueType collection");
    default: return w.t(L"Unknown");
    }
}

Block fontDataBlock(Reader& reader, const Words& w, uint64_t fontOffset, uint64_t fontSize, uint32_t flags, bool& partial) {
    Block block;
    block.title = w.t(L"Font data");
    if (flags & flagCompressed) {
        block.fields.push_back({w.t(L"Format"), w.t(L"Compressed with MicroType Express (not decoded)")});
        return block;
    }
    const bool encrypted = flags & flagXor;
    const Blob sfnt = decrypted(reader.read(fontOffset, std::min<uint64_t>(fontSize, 12 + maxScannedTables * 16)), encrypted);
    if (sfnt.size() < 12) {
        partial = true;
        return block;
    }
    const uint32_t version = be32(sfnt, 0);
    block.fields.push_back({w.t(L"Format"), sfntFormat(w, version)});
    if (version != 0x00010000 && version != 0x4f54544f && version != 0x74727565) return block;

    const uint64_t claimed = be16(sfnt, 4), readable = std::min<uint64_t>(claimed, (sfnt.size() - 12) / 16);
    if (readable < claimed) partial = true;
    block.fields.push_back({w.t(L"Tables"), w.number(claimed)});

    const size_t listed = static_cast<size_t>(std::min<uint64_t>(readable, maxListedTables));
    block.table.head = {w.t(L"Tag"), w.t(L"Offset"), w.t(L"Length")};
    block.table.right = {false, true, true};
    uint64_t nameOffset = 0, nameLength = 0;
    for (uint64_t i = 0; i < readable; ++i) {
        const uint64_t at = 12 + i * 16;
        if (i < listed) block.table.rows.push_back({tagText(sfnt, at), hex(be32(sfnt, at + 8), 8), w.number(be32(sfnt, at + 12))});
        if (be32(sfnt, at) == 0x6e616d65 && !nameLength) {   // "name"
            nameOffset = be32(sfnt, at + 8);
            nameLength = be32(sfnt, at + 12);
        }
    }
    block.table.omitted = static_cast<size_t>(claimed - listed);
    if (block.table.omitted) partial = true;

    if (nameLength && nameOffset < fontSize) {
        const uint64_t length = std::min<uint64_t>({nameLength, fontSize - nameOffset, maxNameBytes});
        const Blob names = decrypted(reader.read(fontOffset + nameOffset, static_cast<size_t>(length)), encrypted);
        auto add = [&](std::wstring_view label, uint32_t id) {
            if (auto text = nameString(names, id); !text.empty()) block.fields.push_back({w.t(label), std::move(text)});
        };
        add(L"Copyright", 0);
        add(L"Designer", 9);
        add(L"License URL", 14);
    }
    return block;
}
}

std::optional<Report> inspectEot(const IByteStream& stream, uint64_t size, Bytes head, const Language& language, ULONGLONG budget) {
    if (size < fixedSize) return std::nullopt;
    Reader reader(stream, size, head, budget);
    const Blob fixed = reader.read(0, fixedSize);
    if (fixed.size() < fixedSize || fixed.u16(34) != 0x504c) return std::nullopt;
    const uint32_t version = fixed.u32(8);
    if (version != 0x00010000 && version != 0x00020001 && version != 0x00020002) return std::nullopt;
    const uint64_t total = fixed.u32(0);
    if (total < fixedSize || total > size) return std::nullopt;

    const Words w(language);
    const uint32_t flags = fixed.u32(12);
    const uint64_t fontSize = fixed.u32(4);
    bool partial = false;

    // After the fixed part come the names (each with a size in front, and a padding word before all but the first).
    uint64_t at = fixedSize;
    bool bad = false;
    auto take = [&](uint64_t count) -> Blob {
        if (bad || count > total - at) {
            bad = true;
            return {};
        }
        Blob part = reader.read(at, count);
        if (part.size() < count) bad = true;
        at += count;
        return part;
    };
    auto text = [&](bool padded) -> std::wstring {
        if (padded) take(2);
        const uint64_t length = take(2).u16(0);
        return utf16(take(length).bytes(), false);
    };
    const std::wstring family = text(false), style = text(true), versionName = text(true), fullName = text(true);
    const std::wstring root = version >= 0x00020001 ? text(true) : std::wstring();
    partial = bad;

    Report report;
    const bool compressed = flags & flagCompressed, encrypted = flags & flagXor;
    report.kind = w.fill(compressed && encrypted ? L"Embedded OpenType font, version {}, compressed and encrypted"
                         : compressed            ? L"Embedded OpenType font, version {}, compressed"
                         : encrypted             ? L"Embedded OpenType font, version {}, encrypted"
                                                 : L"Embedded OpenType font, version {}",
                         {versionText(version)});

    Block summary;
    summary.title = w.t(L"Summary");
    auto add = [&](std::wstring_view label, std::wstring value) {
        if (!value.empty()) summary.fields.push_back({w.t(label), std::move(value)});
    };
    add(L"Format version", versionText(version));
    add(L"Family", family);
    add(L"Style", style);
    add(L"Version", versionName);
    add(L"Full name", fullName);
    add(L"Weight", std::to_wstring(fixed.u32(28)));
    add(L"Italic", w.yesNo(fixed.u8(27) != 0));
    add(L"Charset", std::to_wstring(fixed.u8(26)));
    add(L"Embedding permissions", permissions(w, fixed.u16(32)));
    add(L"Flags", flagNames(w, flags));
    add(L"Font data size", w.size(fontSize));
    add(L"Total size", w.size(total));
    add(L"Root string", root);
    add(L"PANOSE", hexBytes(fixed, 16, 10));
    add(L"Unicode ranges", std::format(L"{} {} {} {}", hex(fixed.u32(36), 8), hex(fixed.u32(40), 8), hex(fixed.u32(44), 8), hex(fixed.u32(48), 8)));
    report.blocks.push_back(std::move(summary));

    // The font data is the last FontDataSize bytes of the file.
    if (fontSize && fontSize <= total - fixedSize) {
        report.blocks.push_back(fontDataBlock(reader, w, total - fontSize, fontSize, flags, partial));
    } else {
        partial = true;
    }
    report.partial = partial || reader.cut();
    return report;
}
}
