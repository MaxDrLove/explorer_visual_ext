#include "rar_reader.h"
#include "archive_tree.h"
#include "tools.h"
#include <miniz.h>

namespace eve::rar {
namespace {
constexpr std::string_view signature4{"Rar!\x1a\x07\x00", 7}, signature5{"Rar!\x1a\x07\x01\x00", 8};
constexpr uint64_t maxHeader5 = 2 * MiB;   // RAR5 header size limit
constexpr size_t windowMin = 4096, windowMax = 256 * 1024;

uint32_t crc32(Bytes data) {
    return static_cast<uint32_t>(mz_crc32(0, reinterpret_cast<const unsigned char*>(data.data()), data.size()));
}

// Little-endian reader over a header. Reading past the end sets a sticky flag and yields zeros, so the field parsers
// check ok() once at the end instead of after every read.
class Cursor {
public:
    explicit Cursor(Bytes data) noexcept : data_(data) {}
    [[nodiscard]] bool ok() const noexcept { return !bad_; }
    [[nodiscard]] size_t pos() const noexcept { return pos_; }
    [[nodiscard]] size_t left() const noexcept { return data_.size() - pos_; }
    uint32_t u8() noexcept {
        if (pos_ >= data_.size()) {
            bad_ = true;
            return 0;
        }
        return std::to_integer<uint32_t>(data_[pos_++]);
    }
    uint32_t u16() noexcept {
        const uint32_t low = u8();
        return low | u8() << 8;
    }
    uint32_t u32() noexcept {
        const uint32_t low = u16();
        return low | u16() << 16;
    }
    // RAR5 variable-length integer: 7 bits per byte, low group first, at most 10 bytes.
    uint64_t vint() noexcept {
        uint64_t value = 0;
        for (unsigned shift = 0; shift < 70; shift += 7) {
            const uint32_t byte = u8();
            if (bad_) return 0;
            if (shift < 64) value |= static_cast<uint64_t>(byte & 0x7F) << shift;
            if (!(byte & 0x80)) return value;
        }
        bad_ = true;
        return 0;
    }
    Bytes take(uint64_t count) noexcept {
        if (count > left()) {
            bad_ = true;
            return {};
        }
        const Bytes part = data_.subspan(pos_, static_cast<size_t>(count));
        pos_ += static_cast<size_t>(count);
        return part;
    }
private:
    Bytes data_;
    size_t pos_{};
    bool bad_{};
};

// Ranged reads with a small read-ahead: consecutive headers share one read, headers separated by file data each cost
// one read of a few KiB, and the file data itself is never requested.
class Window {
public:
    explicit Window(const IByteStream& stream) : stream_(stream), size_(stream.size()) {}
    [[nodiscard]] uint64_t size() const noexcept { return size_; }
    // [offset, offset + length) until the next call; empty when the range is outside the file or unreadable.
    [[nodiscard]] Bytes at(uint64_t offset, uint64_t length) {
        if (length == 0 || offset > size_ || length > size_ - offset) return {};
        const uint64_t end = base_ + buffer_.size();
        if (offset >= base_ && offset + length <= end)
            return Bytes(buffer_).subspan(static_cast<size_t>(offset - base_), static_cast<size_t>(length));
        chunk_ = offset >= end && offset - end <= 1024 ? std::min(chunk_ * 2, windowMax) : windowMin;
        const uint64_t want = std::min<uint64_t>(std::max<uint64_t>(length, chunk_), size_ - offset);
        auto read = stream_.read(offset, static_cast<size_t>(want));
        if (!read || read->size() < length) return {};
        buffer_ = std::move(*read);
        base_ = offset;
        return Bytes(buffer_).first(static_cast<size_t>(length));
    }
private:
    const IByteStream& stream_;
    uint64_t size_, base_{};
    size_t chunk_{windowMin};
    Buffer buffer_;
};

struct Walk {
    Window& window;
    Archive& out;
    size_t maxEntries;
    uint64_t deadline;
    [[nodiscard]] bool expired() const noexcept { return GetTickCount64() > deadline; }
};

// RAR 1.5-4.x Unicode names: the OEM name, a NUL, then the delta encoding of the wide name against the OEM bytes.
std::wstring decodeUnicode(std::string_view oem, Bytes encoded) {
    std::wstring name;
    size_t pos = 0;
    const auto next = [&] { return std::to_integer<unsigned>(encoded[pos++]); };
    if (encoded.empty()) return {};
    const unsigned high = next();
    unsigned flags = 0, bits = 0;
    while (pos < encoded.size() && name.size() < 32768) {
        if (bits == 0) {
            flags = next();
            bits = 8;
            if (pos >= encoded.size()) break;
        }
        switch ((flags >> 6) & 3) {
        case 0:
            name.push_back(static_cast<wchar_t>(next()));
            break;
        case 1:
            name.push_back(static_cast<wchar_t>(next() | high << 8));
            break;
        case 2: {
            if (encoded.size() - pos < 2) return {};
            const unsigned low = next();
            name.push_back(static_cast<wchar_t>(low | next() << 8));
            break;
        }
        default: {
            const unsigned length = next();
            unsigned correction = 0, count = length + 2;
            const bool corrected = (length & 0x80) != 0;
            if (corrected) {
                if (pos >= encoded.size()) return {};
                correction = next();
                count = (length & 0x7F) + 2;
            }
            for (; count; --count) {
                if (name.size() >= oem.size()) return {};
                const unsigned byte = static_cast<unsigned char>(oem[name.size()]);
                name.push_back(static_cast<wchar_t>(corrected ? ((byte + correction) & 0xFF) + (high << 8) : byte));
            }
            break;
        }
        }
        flags = (flags << 2) & 0xFF;
        bits -= 2;
    }
    return name;
}

std::wstring displayName4(Bytes raw, bool unicode) {
    std::string_view oem = chars(raw);
    if (unicode) {
        if (const size_t nul = oem.find('\0'); nul != std::string_view::npos) {
            const std::wstring wide = decodeUnicode(oem.substr(0, nul), raw.subspan(nul + 1));
            if (!wide.empty())
                if (const std::string utf8 = narrow(wide); !utf8.empty()) return archive::decodeName(utf8);
            oem = oem.substr(0, nul);
        }
    }
    return archive::decodeName(oem);
}

struct Parsed {
    Entry entry;
    uint64_t data{};
    bool ok{};
};

Parsed file4(Bytes block, uint32_t flags, uint32_t headCrc, uint64_t dataOffset) {
    Parsed parsed;
    Entry& e = parsed.entry;
    Cursor c(block.subspan(7));
    const uint64_t pack = c.u32(), unpacked = c.u32();
    const uint32_t hostOs = c.u8();
    e.crc = c.u32();
    (void)c.u32();   // DOS time
    const uint32_t version = c.u8(), method = c.u8(), nameSize = c.u16(), attributes = c.u32();
    uint64_t highPack = 0, highUnpacked = 0;
    if (flags & 0x0100) {
        highPack = c.u32();
        highUnpacked = c.u32();
    }
    const Bytes name = c.take(nameSize);
    if (!c.ok()) return parsed;
    // The header checksum covers the whole header; tolerate writers that stop it after the name.
    const size_t nameEnd = 7 + c.pos();
    if ((crc32(block.subspan(2)) & 0xFFFF) != headCrc && (crc32(block.subspan(2, nameEnd - 2)) & 0xFFFF) != headCrc)
        return parsed;
    parsed.data = pack | highPack << 32;
    e.packed = parsed.data;
    e.size = (flags & 0x0100) ? unpacked | highUnpacked << 32 : unpacked == 0xFFFFFFFF ? 0 : unpacked;
    e.directory = (flags & 0xE0) == 0xE0 || (version < 20 && hostOs <= 2 && (attributes & 0x10) != 0);
    e.encrypted = (flags & 0x0004) != 0;
    e.hasCrc = !e.encrypted;
    e.split = (flags & 0x0003) != 0;
    e.stored = !e.directory && !e.encrypted && !e.split && method == 0x30;
    e.dataOffset = dataOffset;
    e.name = displayName4(name, (flags & 0x0200) != 0);
    parsed.ok = true;
    return parsed;
}

void walk4(Walk& w) {
    Archive& out = w.out;
    const uint64_t size = w.window.size();
    uint64_t pos = signature4.size();
    bool main = false;   // the main header always comes first
    for (;;) {
        if (pos == size) return;
        if (pos > size || size - pos < 7) {
            out.stop = Stop::truncated;
            return;
        }
        if (w.expired()) {
            out.stop = Stop::time;
            return;
        }
        const Bytes lead = w.window.at(pos, 7);
        if (lead.size() != 7) {
            out.stop = Stop::damaged;
            return;
        }
        Cursor base(lead);
        const uint32_t headCrc = base.u16(), type = base.u8(), flags = base.u16(), headSize = base.u16();
        if (headSize < 7 || (!main && type != 0x73)) {
            out.stop = Stop::damaged;
            return;
        }
        if (headSize > size - pos) {
            out.stop = Stop::truncated;
            return;
        }
        const Bytes block = w.window.at(pos, headSize);
        if (block.size() != headSize) {
            out.stop = Stop::damaged;
            return;
        }
        uint64_t data = 0;
        if (type == 0x73) {
            if ((crc32(block.subspan(2)) & 0xFFFF) != headCrc) {
                out.stop = Stop::damaged;
                return;
            }
            main = true;
            out.volume = (flags & 0x0001) != 0;
            out.solid = (flags & 0x0008) != 0;
            if (flags & 0x0080) {
                out.stop = Stop::encryptedNames;
                return;
            }
        } else if (type == 0x74 || type == 0x7A) {
            Parsed parsed = file4(block, flags, headCrc, pos + headSize);
            if (!parsed.ok) {
                out.stop = Stop::damaged;
                return;
            }
            data = parsed.data;
            if (type == 0x74) {
                if (out.entries.size() >= w.maxEntries) {
                    out.stop = Stop::limit;
                    return;
                }
                out.entries.push_back(std::move(parsed.entry));
            }
        } else if (type == 0x7B) {
            out.moreVolumes = (flags & 0x0001) != 0;
            return;
        } else if (flags & 0x8000) {
            if (headSize < 11) {
                out.stop = Stop::damaged;
                return;
            }
            Cursor add(block.subspan(7));
            data = add.u32();
        }
        if (data > size - pos - headSize) {
            out.stop = Stop::truncated;
            return;
        }
        pos += headSize + data;
    }
}

bool file5(Cursor fields, Bytes extra, uint64_t headerFlags, uint64_t dataOffset, uint64_t data, Archive& out) {
    Entry e;
    const uint64_t fileFlags = fields.vint(), unpacked = fields.vint();
    fields.vint();   // attributes
    if (fileFlags & 0x02) fields.u32();   // modification time
    if (fileFlags & 0x04) {
        e.crc = fields.u32();
        e.hasCrc = true;
    }
    const uint64_t compression = fields.vint();
    fields.vint();   // host OS
    const Bytes name = fields.take(fields.vint());
    if (!fields.ok()) return false;
    for (Cursor records(extra); records.left();) {
        const Bytes record = records.take(records.vint());
        if (!records.ok()) break;
        Cursor type(record);
        if (type.vint() == 1) e.encrypted = true;   // file encryption record
    }
    e.directory = (fileFlags & 0x01) != 0;
    e.size = (fileFlags & 0x08) ? 0 : unpacked;
    e.packed = data;
    e.dataOffset = dataOffset;
    e.split = (headerFlags & 0x18) != 0;
    if (e.encrypted) e.hasCrc = false;
    e.stored = !e.directory && !e.encrypted && !e.split && ((compression >> 7) & 7) == 0;
    e.name = archive::decodeName(chars(name));
    out.entries.push_back(std::move(e));
    return true;
}

void walk5(Walk& w) {
    Archive& out = w.out;
    const uint64_t size = w.window.size();
    uint64_t pos = signature5.size();
    for (;;) {
        if (pos == size) return;
        if (pos > size) {
            out.stop = Stop::truncated;
            return;
        }
        if (w.expired()) {
            out.stop = Stop::time;
            return;
        }
        const uint64_t lead = std::min<uint64_t>(size - pos, 7);   // CRC32 + header size (at most 3 bytes)
        if (lead < 5) {
            out.stop = Stop::truncated;
            return;
        }
        const Bytes start = w.window.at(pos, lead);
        if (start.size() != lead) {
            out.stop = Stop::damaged;
            return;
        }
        Cursor sizeField(start.subspan(4));
        const uint64_t headerSize = sizeField.vint();
        const size_t sizeLength = sizeField.pos();
        if (!sizeField.ok() || sizeLength > 3 || headerSize < 2 || headerSize > maxHeader5) {
            out.stop = Stop::damaged;
            return;
        }
        const uint64_t total = 4 + sizeLength + headerSize;
        if (total > size - pos) {
            out.stop = Stop::truncated;
            return;
        }
        const Bytes block = w.window.at(pos, total);
        if (block.size() != total) {
            out.stop = Stop::damaged;
            return;
        }
        if (crc32(block.subspan(4)) != Cursor(block).u32()) {
            out.stop = Stop::damaged;
            return;
        }
        Cursor common(block.subspan(4 + sizeLength));
        const uint64_t type = common.vint(), flags = common.vint();
        const uint64_t extra = (flags & 0x01) ? common.vint() : 0;
        const uint64_t data = (flags & 0x02) ? common.vint() : 0;
        if (!common.ok() || extra > common.left()) {
            out.stop = Stop::damaged;
            return;
        }
        const Bytes rest = block.subspan(4 + sizeLength + common.pos());
        Cursor fields(rest.first(rest.size() - static_cast<size_t>(extra)));
        const uint64_t dataStart = pos + total;
        switch (type) {
        case 1: {   // main archive header
            const uint64_t archiveFlags = fields.vint();
            out.volume = (archiveFlags & 0x01) != 0;
            out.solid = (archiveFlags & 0x04) != 0;
            break;
        }
        case 4:   // archive encryption header: every following header is encrypted
            out.stop = Stop::encryptedNames;
            return;
        case 5:   // end of archive
            out.moreVolumes = (fields.vint() & 0x01) != 0;
            return;
        case 2:
            if (out.entries.size() >= w.maxEntries) {
                out.stop = Stop::limit;
                return;
            }
            if (!file5(fields, rest.last(static_cast<size_t>(extra)), flags, dataStart, data, out)) {
                out.stop = Stop::damaged;
                return;
            }
            break;
        default:   // service headers (comments, recovery records, ...) and unknown blocks are skipped
            break;
        }
        if (data > size - dataStart) {
            out.stop = Stop::truncated;
            return;
        }
        pos = dataStart + data;
    }
}
}

bool looksLikeRar(Bytes prefix) noexcept {
    const std::string_view head = chars(prefix);
    return head.starts_with(signature4) || head.starts_with(signature5);
}

Result<Archive> read(const IByteStream& stream, size_t maxEntries, unsigned budgetMs) try {
    Window window(stream);
    const std::string_view head = chars(window.at(0, std::min<uint64_t>(window.size(), signature5.size())));
    Archive archive;
    if (!head.starts_with(signature4) && !head.starts_with(signature5)) return fail("Not a RAR archive");
    archive.version = head.starts_with(signature5) ? 5 : 4;
    Walk walk{window, archive, maxEntries, GetTickCount64() + budgetMs};
    if (archive.version == 5) walk5(walk);
    else walk4(walk);
    return archive;
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
} catch (const std::exception&) {
    return fail("Invalid or unsupported RAR archive");
}
}
