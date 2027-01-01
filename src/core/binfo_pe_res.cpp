#include "binfo_pe.h"

namespace eve::binfo::detail {
namespace {
constexpr size_t maxTypes = 256, maxNames = 64, maxTables = 32, maxStrings = 256, maxResourceData = 64 * 1024;

struct Entry {
    uint32_t name, offset;
    [[nodiscard]] bool named() const noexcept { return name & 0x80000000; }
    [[nodiscard]] bool directory() const noexcept { return offset & 0x80000000; }
    [[nodiscard]] uint32_t target() const noexcept { return offset & 0x7fffffff; }
};

// The entries of the resource directory `offset` bytes into the resource section (at most `cap` of them); `total` is
// how many it claims.
std::vector<Entry> directoryAt(Context& ctx, uint32_t root, uint32_t offset, size_t cap, size_t* total = nullptr) {
    const Blob header = ctx.at(uint64_t{root} + offset, 16);
    if (header.size() < 16) {
        ctx.partial = true;
        return {};
    }
    const size_t count = header.u16(12) + header.u16(14);
    if (total) *total = count;
    const Blob entries = ctx.at(uint64_t{root} + offset + 16, std::min(count, cap) * 8);
    std::vector<Entry> out;
    for (size_t i = 0; entries.has(i * 8, 8); ++i) out.push_back({entries.u32(i * 8), entries.u32(i * 8 + 4)});
    return out;
}

size_t countAt(Context& ctx, uint32_t root, uint32_t offset) {
    const Blob header = ctx.at(uint64_t{root} + offset, 16);
    if (header.size() < 16) {
        ctx.partial = true;
        return 0;
    }
    return header.u16(12) + header.u16(14);
}

// The entry whose language suits the reader best: the UI language, its primary language, US English, neutral, any.
size_t bestLanguage(const std::vector<uint32_t>& ids, LANGID ui) {
    size_t best = 0, bestScore = 5;
    for (size_t i = 0; i < ids.size(); ++i) {
        const auto id = static_cast<LANGID>(ids[i]);
        const size_t score = id == ui ? 0 : PRIMARYLANGID(id) == PRIMARYLANGID(ui) && id != 0 ? 1 : id == 0x0409 ? 2 : id == 0 ? 3 : 4;
        if (score < bestScore) {
            best = i;
            bestScore = score;
        }
    }
    return best;
}

// The bytes of the first resource of a type, in the best language (at most maxResourceData of them).
Blob firstResource(Context& ctx, uint32_t root, const Entry& type) {
    if (!type.directory()) return {};
    const auto names = directoryAt(ctx, root, type.target(), maxNames);
    if (names.empty()) return {};
    uint32_t data = names[0].target();
    if (names[0].directory()) {
        const auto languages = directoryAt(ctx, root, names[0].target(), maxNames);
        if (languages.empty()) return {};
        std::vector<uint32_t> ids;
        for (const auto& l : languages) ids.push_back(l.named() ? 0xffff : l.name);
        const auto& chosen = languages[bestLanguage(ids, ctx.words.language().id)];
        if (chosen.directory()) return {};
        data = chosen.target();
    }
    const Blob leaf = ctx.at(uint64_t{root} + data, 16);
    if (leaf.size() < 16) {
        ctx.partial = true;
        return {};
    }
    const uint64_t size = leaf.u32(4);
    const Blob bytes = ctx.at(leaf.u32(0), std::min<uint64_t>(size, maxResourceData));
    if (bytes.size() < std::min<uint64_t>(size, maxResourceData)) ctx.partial = true;
    return bytes;
}

// A node of VS_VERSIONINFO: length, value length, type, a UTF-16 key, then a DWORD-aligned value and children.
struct Node {
    size_t end{}, valueAt{}, childrenAt{};
    bool text{};
    std::wstring key;
};

std::optional<Node> readNode(const Blob& blob, size_t at, size_t limit) {
    if (at > limit || limit - at < 6 || !blob.has(at, 6)) return std::nullopt;
    const size_t length = blob.u16(at), valueLength = blob.u16(at + 2);
    if (length < 6) return std::nullopt;
    Node node;
    node.end = std::min(at + length, limit);
    node.text = blob.u16(at + 4) == 1;
    size_t p = at + 6;
    while (p + 2 <= node.end && blob.u16(p) && node.key.size() < 64) {
        node.key += static_cast<wchar_t>(blob.u16(p));
        p += 2;
    }
    if (p + 2 > node.end || blob.u16(p)) return std::nullopt;
    node.valueAt = (p + 2 + 3) & ~size_t{3};
    node.childrenAt = std::min(node.end, (node.valueAt + (node.text ? valueLength * 2 : valueLength) + 3) & ~size_t{3});
    return node;
}

std::wstring dotted(uint32_t high, uint32_t low) {
    return std::format(L"{}.{}.{}.{}", high >> 16, high & 0xffff, low >> 16, low & 0xffff);
}

void readVersion(Context& ctx, const Blob& blob) {
    const auto& w = ctx.words;
    const auto root = readNode(blob, 0, blob.size());
    if (!root || root->key != L"VS_VERSION_INFO") return;

    std::wstring fileVersion, productVersion;
    if (blob.u32(root->valueAt) == 0xfeef04bd && blob.has(root->valueAt, 52)) {
        fileVersion = dotted(blob.u32(root->valueAt + 8), blob.u32(root->valueAt + 12));
        productVersion = dotted(blob.u32(root->valueAt + 16), blob.u32(root->valueAt + 20));
    }

    std::vector<Node> tables;
    std::vector<uint32_t> languages;
    for (size_t at = root->childrenAt, guard = 0; at < root->end && guard < 8; ++guard) {
        const auto info = readNode(blob, at, root->end);
        if (!info) break;
        if (info->key == L"StringFileInfo") {
            for (size_t inner = info->childrenAt; inner < info->end && tables.size() < maxTables;) {
                const auto table = readNode(blob, inner, info->end);
                if (!table) break;
                // The key is the language and code page in hexadecimal: "040904B0".
                languages.push_back(table->key.size() >= 4 ? static_cast<uint32_t>(std::wcstoul(table->key.substr(0, 4).c_str(), nullptr, 16)) : 0xffff);
                tables.push_back(*table);
                inner = (table->end + 3) & ~size_t{3};
            }
        }
        at = (info->end + 3) & ~size_t{3};
    }

    std::vector<std::pair<std::wstring, std::wstring>> strings;
    if (!tables.empty()) {
        const auto& table = tables[bestLanguage(languages, ctx.words.language().id)];
        for (size_t at = table.childrenAt, n = 0; at < table.end && n < maxStrings; ++n) {
            const auto item = readNode(blob, at, table.end);
            if (!item) break;
            if (item->valueAt < item->end) strings.emplace_back(item->key, utf16(blob.slice(item->valueAt, item->end - item->valueAt), false));
            at = (item->end + 3) & ~size_t{3};
        }
    }
    auto value = [&](std::wstring_view key) -> std::wstring {
        for (const auto& [k, v] : strings)
            if (k == key) return v;
        return {};
    };
    auto add = [&](std::wstring_view label, std::wstring text) {
        if (!text.empty()) ctx.versionFields.push_back({w.t(label), std::move(text)});
    };
    auto pick = [&](std::wstring_view key, const std::wstring& fallback) {
        auto text = value(key);
        return text.empty() ? fallback : text;
    };
    add(L"Company", value(L"CompanyName"));
    add(L"Description", value(L"FileDescription"));
    add(L"File version", pick(L"FileVersion", fileVersion));
    add(L"Internal name", value(L"InternalName"));
    add(L"Copyright", value(L"LegalCopyright"));
    add(L"Original filename", value(L"OriginalFilename"));
    add(L"Product", value(L"ProductName"));
    add(L"Product version", pick(L"ProductVersion", productVersion));
    add(L"Comments", value(L"Comments"));
}

// The value of attribute `name` in the XML tag that starts at `from`, found by a plain search (manifests are trusted
// no further than that).
std::string attribute(std::string_view xml, size_t from, std::string_view name) {
    const size_t close = xml.find('>', from);
    const auto tag = xml.substr(from, close == std::string_view::npos ? std::string_view::npos : close - from);
    for (size_t at = tag.find(name); at != std::string_view::npos; at = tag.find(name, at + 1)) {
        size_t p = at + name.size();
        while (p < tag.size() && (tag[p] == ' ' || tag[p] == '\t' || tag[p] == '\r' || tag[p] == '\n')) ++p;
        if (p >= tag.size() || tag[p] != '=') continue;
        ++p;
        while (p < tag.size() && (tag[p] == ' ' || tag[p] == '\t' || tag[p] == '\r' || tag[p] == '\n')) ++p;
        if (p >= tag.size() || (tag[p] != '"' && tag[p] != '\'')) continue;
        const char quote = tag[p];
        const size_t end = tag.find(quote, p + 1);
        if (end == std::string_view::npos) break;
        return std::string(tag.substr(p + 1, end - p - 1));
    }
    return {};
}

void readManifest(Context& ctx, const Blob& blob) {
    std::string xml;
    const auto bytes = blob.bytes();
    if (blob.u16(0) == 0xfeff) {
        for (size_t i = 2; i + 1 < bytes.size(); i += 2) xml += blob.u8(i + 1) == 0 ? static_cast<char>(blob.u8(i)) : '?';
    } else {
        xml.assign(chars(bytes));
    }
    ctx.hasManifest = true;
    const size_t at = xml.find("requestedExecutionLevel");
    if (at == std::string::npos) return;
    const auto level = attribute(xml, at, "level");
    if (level.empty()) return;
    ctx.executionLevel = ansi(level, 64);
    if (attribute(xml, at, "uiAccess") == "true") ctx.executionLevel += L", uiAccess";
}
}

void readResources(Context& ctx) {
    const auto& dir = ctx.pe.dir(dirResource);
    if (!dir.address) return;
    const uint32_t root = dir.address;
    size_t total = 0;
    const auto types = directoryAt(ctx, root, 0, maxTypes, &total);
    if (total > maxTypes) ctx.partial = true;

    struct Kind {
        uint32_t id;
        const wchar_t* label;
    };
    static constexpr Kind kinds[] = {{14, L"Icons"},  {12, L"Cursors"}, {2, L"Bitmaps"}, {5, L"Dialogs"},      {6, L"String tables"},
                                     {4, L"Menus"},   {24, L"Manifest"}, {16, L"Version info"}, {10, L"RCDATA"}};
    std::array<uint64_t, std::size(kinds)> counts{};
    uint64_t other = 0;
    const Entry* version = nullptr;
    const Entry* manifest = nullptr;
    const Entry* rcdata = nullptr;
    for (const auto& type : types) {
        if (ctx.reader.expired()) {
            ctx.partial = true;
            break;
        }
        const uint64_t count = type.directory() ? countAt(ctx, root, type.target()) : 1;
        if (type.named()) {
            other += count;
            continue;
        }
        const auto kind = std::ranges::find(kinds, type.name, &Kind::id);
        if (kind != std::end(kinds)) counts[static_cast<size_t>(kind - std::begin(kinds))] += count;
        else if (type.name != 1 && type.name != 3) other += count;   // the images of icons and cursors belong to their groups
        if (type.name == 16 && !version) version = &type;
        if (type.name == 24 && !manifest) manifest = &type;
        if (type.name == 10 && !rcdata) rcdata = &type;
    }
    for (size_t i = 0; i < counts.size(); ++i)
        if (counts[i]) ctx.resourceFields.push_back({ctx.words.t(kinds[i].label), ctx.words.number(counts[i])});
    if (other) ctx.resourceFields.push_back({ctx.words.t(L"Other"), ctx.words.number(other)});

    if (version) {
        if (const Blob data = firstResource(ctx, root, *version); !data.empty()) readVersion(ctx, data);
    }
    if (manifest) {
        if (const Blob data = firstResource(ctx, root, *manifest); !data.empty()) readManifest(ctx, data);
    }
    if (rcdata && rcdata->directory()) {
        // Inno Setup keeps the table that locates its installer data in the RCDATA resource 11111.
        const auto ids = directoryAt(ctx, root, rcdata->target(), maxTypes);
        if (std::ranges::any_of(ids, [](const Entry& e) { return !e.named() && e.name == 11111; })) ctx.installer = L"Inno Setup";
    }
}
}
