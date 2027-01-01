#include "arc_formats.h"

namespace eve::arc {
namespace {
constexpr uint64_t kMaxExtended = 1 << 20;
constexpr int kMaxExtendedCount = 256;
constexpr UINT kShiftJis = 932;

constexpr auto kCrcTable = [] {
    std::array<uint16_t, 256> table{};
    for (unsigned i = 0; i < 256; ++i) {
        unsigned value = i;
        for (int bit = 0; bit < 8; ++bit) value = value & 1 ? (value >> 1) ^ 0xa001 : value >> 1;
        table[i] = static_cast<uint16_t>(value);
    }
    return table;
}();

// "-lh5-", "-lhd-", "-lzs-", "-pm2-": the method id that starts every header at offset 2.
bool signature(View v) noexcept {
    if (v.u8(2) != '-' || v.u8(6) != '-') return false;
    const auto a = v.u8(3), b = v.u8(4), c = v.u8(5);
    const bool family = (a == 'l' && (b == 'h' || b == 'z')) || (a == 'p' && b == 'm');
    return family && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z'));
}

struct Item {
    std::string dir, name;
    uint64_t packed{}, original{}, length{};   // length: header bytes including the extended headers
    unsigned attributes{}, mode{};
    bool directoryMethod{}, sizes64{};
    std::optional<std::pair<size_t, unsigned>> crc;   // offset and value of the header CRC field
};
enum class Read { ok, end, bad };
enum class Walk { done, invalid, more };
struct Walked {
    Walk state;
    uint64_t end{}, need{};
};

// Amiga archivers append a comment to the file name after a NUL.
std::string cutAtNul(std::string_view text) { return std::string(text.substr(0, text.find('\0'))); }

// Extended headers: [type][data][size of the next one], each size counting its own type byte and trailer.
template<class Visit>
Walked walk(View v, uint64_t at, uint64_t size, unsigned word, Visit&& visit) {
    for (int count = 0; size != 0; ++count) {
        if (count >= kMaxExtendedCount || size < 1 + word || size > kMaxExtended) return {Walk::invalid};
        if (!v.has(at, size)) return {Walk::more, 0, at + size};
        visit(at, v.u8(at), v.sub(at + 1, size - 1 - word));
        const uint64_t next = word == 2 ? v.le16(at + size - 2) : v.le32(at + size - 4);
        at += size;
        size = next;
    }
    return {Walk::done, at, 0};
}

void extended(Item& item, uint64_t at, unsigned type, View data) {
    switch (type) {
    case 0x00: item.crc = {static_cast<size_t>(at + 1), data.le16(0)}; break;
    case 0x01: item.name = cutAtNul(data.text(0)); break;
    case 0x02: item.dir = cutAtNul(data.text(0)); break;
    case 0x40: item.attributes = data.le16(0); break;
    case 0x42:
        if (data.size() >= 16) {
            item.packed = data.le64(0);
            item.original = data.le64(8);
            item.sizes64 = true;
        }
        break;
    case 0x50: item.mode = data.le16(0); break;
    default: break;
    }
}

Read readItem(Source& src, uint64_t position, Item& item) {
    auto first = src.readUpTo(position, 1024);
    if (!first) return Read::bad;
    const View h(*first);
    if (h.size() == 0 || h.u8(0) == 0) return Read::end;
    if (!h.has(0, 24) || !signature(h)) return Read::bad;
    item.directoryMethod = h.text(2, 5) == "-lhd-"sv;
    item.original = h.le32(11);
    const unsigned level = h.u8(20);

    if (level <= 1) {
        const uint64_t size = h.u8(0), total = size + 2;
        const unsigned nameLength = h.u8(21);
        if (size < (level == 0 ? 20u : 25u) + nameLength) return Read::bad;
        unsigned sum = 0;
        for (uint64_t i = 2; i < total; ++i) sum += h.u8(i);
        if ((sum & 0xff) != h.u8(1)) return Read::bad;
        item.name = cutAtNul(h.text(22, nameLength));
        item.length = total;
        const uint64_t skip = h.le32(7);
        if (level == 0) {
            item.packed = skip;
            item.attributes = h.u8(19);
            // Unix archivers append [OS 'U'][minor][mtime u4][mode u2][uid u2][gid u2] after the CRC.
            const uint64_t extra = 22 + uint64_t(nameLength) + 2;
            if (total >= extra + 12 && h.u8(extra) == 'U') item.mode = h.le16(extra + 6);
            return Read::ok;
        }
        // Level 1: the extended headers are counted in the skip size; read them with a window that grows to fit.
        uint64_t window = 1024;
        for (;;) {
            auto bytes = src.readUpTo(position, total + window);
            if (!bytes) return Read::bad;
            Item attempt = item;
            const View v(*bytes);
            const auto walked = walk(v, total, v.le16(25 + uint64_t(nameLength)), 2,
                                     [&](uint64_t at, unsigned type, View data) { extended(attempt, at, type, data); });
            if (walked.state == Walk::invalid) return Read::bad;
            if (walked.state == Walk::done) {
                const uint64_t covered = walked.end - total;
                if (skip < covered) return Read::bad;
                item = std::move(attempt);
                if (!item.sizes64) item.packed = skip - covered;
                item.length = walked.end;
                return Read::ok;
            }
            if (bytes->size() < total + window || walked.need - total > kMaxExtended) return Read::bad;
            window = walked.need - total;
        }
    }

    uint64_t total, firstSize, start;
    unsigned word;
    if (level == 2) {
        total = h.le16(0);
        firstSize = h.le16(24);
        start = 26;
        word = 2;
    } else if (level == 3 && h.le16(0) == 4) {
        total = h.le32(24);
        firstSize = h.le32(28);
        start = 32;
        word = 4;
    } else {
        return Read::bad;
    }
    if (total < start || total > kMaxExtended) return Read::bad;
    Buffer whole;
    if (total <= first->size()) {
        whole.assign(first->begin(), first->begin() + static_cast<ptrdiff_t>(total));
    } else {
        auto bytes = src.read(position, static_cast<size_t>(total));
        if (!bytes) return Read::bad;
        whole = std::move(*bytes);
    }
    item.packed = h.le32(7);
    const auto walked = walk(View(whole), start, firstSize, word,
                             [&](uint64_t at, unsigned type, View data) { extended(item, at, type, data); });
    if (walked.state != Walk::done || walked.end > total) return Read::bad;
    if (item.crc && item.crc->first + 2 <= whole.size()) {
        whole[item.crc->first] = whole[item.crc->first + 1] = std::byte{0};
        if (lzhCrc16(whole) != item.crc->second) return Read::bad;
    }
    item.length = total;
    return Read::ok;
}

// Separators are 0xFF in directory names, "\" or "/" in file names; symbolic links are stored as "name|target".
bool symlink(const Item& item) noexcept { return (item.mode & 0xf000) == 0xa000; }
std::string fullPath(const Item& item) {
    std::string path;
    if (!item.dir.empty()) {
        path = item.dir;
        if (path.back() != '\xff' && path.back() != '/' && path.back() != '\\' && !item.name.empty()) path += '/';
    }
    path += item.name;
    std::ranges::replace(path, '\xff', '/');
    if (symlink(item)) path.resize(std::min(path.size(), path.find('|')));
    return path;
}
}

uint16_t lzhCrc16(Bytes data, uint16_t crc) noexcept {
    for (const auto byte : data) crc = static_cast<uint16_t>((crc >> 8) ^ kCrcTable[(crc ^ std::to_integer<unsigned>(byte)) & 0xff]);
    return crc;
}

bool looksLikeLzh(Bytes prefix) noexcept {
    const View v(prefix);
    return prefix.size() >= 22 && signature(v) && v.u8(20) <= 3;
}

Result<void> listLzh(archive::Listing& listing, const IByteStream& stream, Language language,
                     const Limits& limits) try {
    Source src(stream, limits);
    uint64_t position = 0;
    size_t listed = 0;
    std::optional<Partial> reason;
    while (position < src.size()) {
        Item item;
        const auto state = readItem(src, position, item);
        if (state == Read::end) break;
        if (state == Read::bad) {
            if (src.spent()) reason = Partial::scanLimit;
            else if (listed > 0) reason = Partial::damaged;
            break;
        }
        if (listed >= limits.entries || listing.nodes >= archive::maxNodes) {
            reason = Partial::tooMany;
            break;
        }
        const auto path = archive::decodeName(fullPath(item), kShiftJis);   // before the separator test: 0x5C can trail a double-byte character
        const bool directory = !symlink(item) &&
                               (item.directoryMethod || (item.attributes & 0x10) || (item.mode & 0xf000) == 0x4000 ||
                                (!path.empty() && (path.back() == L'/' || path.back() == L'\\')));
        if (!archive::add(listing, path, directory, directory || symlink(item) ? 0 : item.original))
            return fail("Archive is too complex");
        ++listed;
        if (item.packed > src.size() || position + item.length + item.packed > src.size()) {
            reason = Partial::damaged;   // the data of this entry is cut off
            break;
        }
        position += item.length + item.packed;
    }
    if (listed == 0) return fail("Invalid or unsupported LZH archive");
    listing.format = L"LZH";
    if (reason) notePartial(listing, language, *reason);
    return {};
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported LZH archive", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
}
}
