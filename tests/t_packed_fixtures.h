#pragma once
#include "archive_tree.h"
#include "harness.h"
#include "lzma_xz.h"
#include "rar_reader.h"
#include "sevenzip_archive.h"
#include <optional>
#include <set>

// Shared by the packed and comic tests. No tool available here can create RAR, so those archives are assembled byte
// by byte; 7z and xz headers are built the same way for the cases a real archiver would never produce (absurd
// counts, huge declared sizes, thousands of entries). Real archives live in t_packed_blobs.h.
namespace tests::packedfx {
using namespace eve;

inline uint32_t crc32(Bytes data) {
    return static_cast<uint32_t>(mz_crc32(0, reinterpret_cast<const unsigned char*>(data.data()), data.size()));
}
inline uint32_t crc32(std::string_view text) { return crc32(bytes(text)); }

template<size_t N> Bytes blob(const unsigned char (&data)[N]) {
    return std::as_bytes(std::span<const unsigned char>(data, N));
}
// "00 A0 e5" -> bytes.
inline Buffer hex(std::string_view text) {
    Buffer out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == ' ') continue;
        out.push_back(static_cast<std::byte>(std::stoi(std::string(text.substr(i, 2)), nullptr, 16)));
        ++i;
    }
    return out;
}

// Little-endian byte sink.
struct Sink {
    Buffer data;
    Sink& u8(uint64_t v) {
        data.push_back(static_cast<std::byte>(v & 255));
        return *this;
    }
    Sink& u16(uint64_t v) { return u8(v).u8(v >> 8); }
    Sink& u32(uint64_t v) { return u16(v).u16(v >> 16); }
    Sink& u64(uint64_t v) { return u32(v).u32(v >> 32); }
    Sink& raw(Bytes b) {
        data.insert(data.end(), b.begin(), b.end());
        return *this;
    }
    Sink& raw(std::string_view s) { return raw(bytes(s)); }
    Sink& zeros(size_t n) {
        data.insert(data.end(), n, std::byte{});
        return *this;
    }
    Sink& vint(uint64_t v) {   // RAR5 variable-length integer
        for (; v >= 0x80; v >>= 7) u8(v | 0x80);
        return u8(v);
    }
};

// ---- Listings read back through the handler ------------------------------------------------------------------------
struct Listed {
    Properties properties;
    std::shared_ptr<const archive::Listing> listing;
    std::set<std::wstring> paths;   // folders end with '/'
    std::wstring note, format;
};
inline void collect(const archive::Node& node, const std::wstring& prefix, std::set<std::wstring>& out) {
    for (const auto& [name, kid] : node.kids) {
        const auto path = prefix + name + (kid->folder ? L"/" : L"");
        out.insert(path);
        collect(*kid, path, out);
    }
}
inline Listed describe(const Document& doc, Properties properties) {
    Listed listed{.properties = std::move(properties),
                  .listing = std::static_pointer_cast<const archive::Listing>(doc.cache)};
    CHECK(listed.listing);
    collect(listed.listing->root, L"", listed.paths);
    listed.note = listed.listing->note;
    listed.format = listed.listing->format;
    return listed;
}
inline Listed list(std::string ext, Bytes data) {
    auto doc = openEnglish(std::move(ext), data);
    auto properties = take(doc.handler->read_properties(doc));
    return describe(doc, std::move(properties));
}
inline Listed list(std::string ext, std::shared_ptr<IByteStream> stream) {
    auto doc = take(HandlerRegistry{}.open(std::move(ext), std::move(stream)));
    doc.language = take(Language::parse("en"));
    auto properties = take(doc.handler->read_properties(doc));
    return describe(doc, std::move(properties));
}
inline Listed listFrench(std::string ext, Bytes data) {
    auto doc = openFrench(std::move(ext), data);
    auto properties = take(doc.handler->read_properties(doc));
    return describe(doc, std::move(properties));
}
// The value of a label in Properties::details, or "<missing>".
inline std::wstring detail(const Properties& properties, std::wstring_view label) {
    for (const auto& [name, value] : properties.details)
        if (name == label) return value;
    return L"<missing>";
}
// The error message of a failing read_properties (the handler must fail cleanly, never throw).
inline std::string failure(std::string ext, Bytes data) {
    auto doc = openEnglish(std::move(ext), data);
    const auto result = doc.handler->read_properties(doc);
    CHECK(!result);
    return result.error().message;
}
// The error message when the registry refuses the content for this extension (the probe failed).
inline std::string refusal(std::string ext, Bytes data) {
    const auto result = HandlerRegistry{}.open(std::move(ext), take(IByteStream::fromMemory(data)));
    CHECK(!result);
    return result.error().message;
}

inline constexpr std::wstring_view noteEncryptedNames = L"Encrypted file names",
    noteVolume = L"Multi-volume archive: only this part is listed",
    notePartial = L"Truncated or damaged archive: the listing is partial",
    noteMany = L"Too many entries: the listing is partial", noteBig = L"Archive is too large: the listing is partial",
    noteComplex = L"Archive is too complex", noteSlow = L"Time limit reached: the listing is partial";

// Counts the bytes actually requested, to prove that file contents are skipped rather than read.
struct CountingStream final : IByteStream {
    Bytes data;
    mutable uint64_t requested = 0;
    explicit CountingStream(Bytes d) : data(d) {}
    uint64_t size() const override { return data.size(); }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (offset > data.size()) return Buffer{};
        length = static_cast<size_t>(std::min<uint64_t>(length, data.size() - offset));
        requested += length;
        return Buffer(data.begin() + static_cast<ptrdiff_t>(offset),
                      data.begin() + static_cast<ptrdiff_t>(offset + length));
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};

struct Stopwatch {
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    [[nodiscard]] long long ms() const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    }
};

// ---- RAR --------------------------------------------------------------------------------------------------------
struct RarItem {
    std::string name, data;             // UTF-8 (RAR5) or OEM (RAR4) name; stored bytes, or the packed bytes when compressed
    bool directory = false, encrypted = false, compressed = false;
    std::optional<uint64_t> unpacked;   // declared size, defaults to data.size()
    std::optional<uint64_t> packed;     // declared packed size, defaults to data.size()
    int split = 0;                      // bit 0: continued from the previous volume, bit 1: continues in the next one
    Buffer wideName;                    // RAR4 only: the Unicode name extension that follows the OEM name
    bool mtime = false;                 // RAR5 only: carry the optional modification time field
    bool legacy = false;                // RAR4 only: a directory marked by its attribute alone, as RAR 1.5 wrote it
};
struct RarOptions {
    bool volume = false, solid = false, moreVolumes = false, end = true, encryptedHeaders = false;
};
struct Built {
    Buffer data;
    std::vector<size_t> blocks;   // offset of every block, then the end of the archive
    [[nodiscard]] bool boundary(size_t at) const { return std::ranges::find(blocks, at) != blocks.end(); }
};
inline constexpr std::string_view rar4Signature{"Rar!\x1A\x07\x00", 7}, rar5Signature{"Rar!\x1A\x07\x01\x00", 8};

// A block around an already assembled body (type, flags, ...): size and CRC32 are added.
inline Buffer rar5Wrap(Bytes body) {
    Sink sized;
    sized.vint(body.size()).raw(body);
    Sink block;
    block.u32(crc32(sized.data)).raw(sized.data);
    return block.data;
}
inline Buffer rar5Block(uint64_t type, uint64_t flags, Bytes fields, Bytes extra = {}, uint64_t dataSize = 0) {
    Sink body;
    body.vint(type).vint(flags | (extra.empty() ? 0 : 1) | (dataSize ? 2 : 0));
    if (!extra.empty()) body.vint(extra.size());
    if (dataSize) body.vint(dataSize);
    body.raw(fields).raw(extra);
    return rar5Wrap(body.data);
}
inline Buffer rar5File(const RarItem& item, uint64_t type = 2) {
    const uint64_t size = item.unpacked.value_or(item.data.size());
    Sink fields;
    fields.vint((item.directory ? 0x01 : 0x04) | (item.mtime ? 0x02 : 0)).vint(item.directory ? 0 : size)
        .vint(item.directory ? 0x10 : 0x20);
    if (item.mtime) fields.u32(0x5A8E0000);
    if (!item.directory) fields.u32(crc32(item.data));
    fields.vint(item.compressed ? 3 << 7 : 0).vint(1).vint(item.name.size()).raw(item.name);
    Sink extra;
    if (item.encrypted) {
        Sink record;
        record.vint(1).vint(0).vint(0).u8(15).zeros(32);   // file encryption record: version, flags, KDF count, salt, IV
        extra.vint(record.data.size()).raw(record.data);
    }
    const uint64_t flags = (item.split & 1 ? 0x08 : 0) | (item.split & 2 ? 0x10 : 0);
    const uint64_t dataSize = item.directory ? 0 : item.packed.value_or(item.data.size());
    Sink out;
    out.raw(rar5Block(type, flags, fields.data, extra.data, dataSize));
    out.raw(item.data);
    return out.data;
}
inline Built rar5(const std::vector<RarItem>& items, RarOptions options = {}) {
    Built built;
    Sink out;
    out.raw(rar5Signature);
    const auto add = [&](const Buffer& block) {
        built.blocks.push_back(out.data.size());
        out.raw(block);
    };
    if (options.encryptedHeaders) {
        add(rar5Block(4, 0, Sink().vint(0).vint(0).u8(15).zeros(16).data));   // archive encryption header
        out.zeros(64);
    } else {
        add(rar5Block(1, 0, Sink().vint((options.volume ? 1 : 0) | (options.solid ? 4 : 0)).data));
        for (const auto& item : items) add(rar5File(item));
        if (options.end) add(rar5Block(5, 0, Sink().vint(options.moreVolumes ? 1 : 0).data));
    }
    built.blocks.push_back(out.data.size());
    built.data = std::move(out.data);
    return built;
}

inline Buffer rar4Block(uint8_t type, uint16_t flags, Bytes fields) {
    Sink head;
    head.u8(type).u16(flags).u16(7 + fields.size()).raw(fields);
    Sink block;
    block.u16(crc32(head.data) & 0xFFFF).raw(head.data);
    return block.data;
}
inline Buffer rar4File(const RarItem& item, uint8_t type = 0x74) {
    const uint64_t size = item.unpacked.value_or(item.data.size()),
                   pack = item.directory ? 0 : item.packed.value_or(item.data.size());
    const bool large = pack > 0xFFFFFFFF || size > 0xFFFFFFFF, flagged = item.directory && !item.legacy;
    Sink name;
    name.raw(item.name);
    if (!item.wideName.empty()) name.u8(0).raw(item.wideName);
    const uint32_t flags = 0x8000 | (flagged ? 0xE0 : 0) | (item.encrypted ? 0x0004 : 0) | (large ? 0x0100 : 0) |
                           (item.wideName.empty() ? 0 : 0x0200) | (item.split & 3);
    Sink fields;
    fields.u32(pack).u32(size).u8(2).u32(item.directory ? 0 : crc32(item.data)).u32(0x5A8E0000).u8(item.legacy ? 15 : 29)
        .u8(item.compressed ? 0x33 : 0x30).u16(name.data.size()).u32(item.directory ? 0x10 : 0x20);
    if (large) fields.u32(pack >> 32).u32(size >> 32);
    fields.raw(name.data);
    Sink out;
    out.raw(rar4Block(type, static_cast<uint16_t>(flags), fields.data));
    out.raw(item.data);
    return out.data;
}
inline Built rar4(const std::vector<RarItem>& items, RarOptions options = {}) {
    Built built;
    Sink out;
    out.raw(rar4Signature);
    const auto add = [&](const Buffer& block) {
        built.blocks.push_back(out.data.size());
        out.raw(block);
    };
    const auto flags = static_cast<uint16_t>((options.volume ? 0x0001 : 0) | (options.solid ? 0x0008 : 0) |
                                             (options.encryptedHeaders ? 0x0080 : 0));
    add(rar4Block(0x73, flags, Sink().u16(0).u32(0).data));
    if (options.encryptedHeaders) {
        out.zeros(64);
    } else {
        for (const auto& item : items) add(rar4File(item));
        if (options.end) add(rar4Block(0x7B, options.moreVolumes ? 0x0001 : 0, {}));
    }
    built.blocks.push_back(out.data.size());
    built.data = std::move(out.data);
    return built;
}

// ---- 7z ---------------------------------------------------------------------------------------------------------
// 7-Zip's NUMBER encoding: the leading one bits of the first byte count the extra bytes.
inline Buffer sevenNumber(uint64_t value) {
    Sink out;
    uint8_t first = 0, mask = 0x80;
    int extra = 0;
    for (; extra < 8; ++extra) {
        if (value < (uint64_t(1) << (7 * (extra + 1)))) {
            first |= static_cast<uint8_t>(value >> (8 * extra));
            break;
        }
        first |= mask;
        mask >>= 1;
    }
    out.u8(first);
    for (int i = 0; i < extra; ++i) out.u8(value >> (8 * i));
    return out.data;
}
// Signature header (valid CRCs) followed by `packed` bytes and the next header.
inline Buffer sevenArchive(Bytes header, Bytes packed = {}) {
    Sink tail;
    tail.u64(packed.size()).u64(header.size()).u32(crc32(header));
    Sink out;
    out.u8('7').u8('z').u8(0xBC).u8(0xAF).u8(0x27).u8(0x1C).u8(0).u8(4).u32(crc32(tail.data)).raw(tail.data).raw(packed)
        .raw(header);
    return out.data;
}
struct SevenEntry {
    std::string name;       // UTF-8
    bool directory = false;
};
// A plain header that holds only empty files and folders (no streams): enough for listings of any size.
inline Buffer sevenEmptyEntries(const std::vector<SevenEntry>& entries, uint64_t declaredCount = 0) {
    Sink names;
    names.u8(0);   // not external
    for (const auto& entry : entries) {
        for (const wchar_t c : widen(entry.name)) names.u16(c);
        names.u16(0);
    }
    const size_t vector = (entries.size() + 7) / 8;
    Sink emptyStream, emptyFile;
    for (size_t i = 0; i < vector; ++i) {
        uint8_t stream = 0, file = 0;
        for (size_t bit = 0; bit < 8; ++bit) {
            const size_t index = i * 8 + bit;
            if (index >= entries.size()) break;
            stream |= static_cast<uint8_t>(0x80 >> bit);
            if (!entries[index].directory) file |= static_cast<uint8_t>(0x80 >> bit);
        }
        emptyStream.u8(stream);
        emptyFile.u8(file);
    }
    Sink header;
    header.u8(0x01).u8(0x05).raw(sevenNumber(declaredCount ? declaredCount : entries.size()));
    header.u8(0x0E).raw(sevenNumber(emptyStream.data.size())).raw(emptyStream.data);
    header.u8(0x0F).raw(sevenNumber(emptyFile.data.size())).raw(emptyFile.data);
    header.u8(0x11).raw(sevenNumber(names.data.size())).raw(names.data);
    header.u8(0).u8(0);
    return header.data;
}
// An encoded header (0x17) whose only folder is one LZMA coder declaring `unpackSize` bytes of output: the decoder
// must refuse to allocate it rather than try.
inline Buffer sevenHugeEncodedHeader(uint64_t unpackSize) {
    Sink header;
    header.u8(0x17);
    header.u8(0x06).raw(sevenNumber(0)).raw(sevenNumber(1)).u8(0x09).raw(sevenNumber(16)).u8(0);
    header.u8(0x07).u8(0x0B).raw(sevenNumber(1)).u8(0);
    header.raw(sevenNumber(1)).u8(0x23).u8(3).u8(1).u8(1).u8(5).u8(0x5D).u32(1 << 24);   // one coder: LZMA, 5 property bytes
    header.u8(0x0C).raw(sevenNumber(unpackSize)).u8(0);
    header.u8(0);
    return header.data;
}
inline Buffer sevenEmptyArchive() {
    Sink tail;
    tail.u64(0).u64(0).u32(0);
    Sink out;
    out.u8('7').u8('z').u8(0xBC).u8(0xAF).u8(0x27).u8(0x1C).u8(0).u8(4).u32(crc32(tail.data)).raw(tail.data);
    return out.data;
}

// ---- xz ---------------------------------------------------------------------------------------------------------
inline Buffer xzVli(uint64_t value) {
    Sink out;
    for (; value >= 0x80; value >>= 7) out.u8(value | 0x80);
    return out.u8(value).data;
}
struct XzOptions {
    unsigned check = 1;         // 0 none, 1 CRC32 (computed), 4 CRC64 and 10 SHA-256 (zero-filled: not verified by inspect)
    size_t blockSize = 0;       // 0: one block
    uint8_t dictionary = 16;    // LZMA2 dictionary size code (16 is 1 MiB, 28 is 64 MiB)
};
// A valid .xz stream whose blocks hold the payload as LZMA2 "uncompressed" chunks.
inline Buffer xzStream(Bytes payload, XzOptions options = {}) {
    Sink flags;
    flags.u8(0).u8(options.check);
    Sink out;
    out.u8(0xFD).u8('7').u8('z').u8('X').u8('Z').u8(0).raw(flags.data).u32(crc32(flags.data));
    std::vector<std::pair<uint64_t, uint64_t>> records;   // unpadded size, uncompressed size
    size_t at = 0;
    do {
        const size_t count = options.blockSize ? std::min(options.blockSize, payload.size() - at) : payload.size();
        const Bytes part = payload.subspan(at, count);
        Sink header;
        header.u8(2).u8(0).u8(0x21).u8(1).u8(options.dictionary).zeros(3);
        header.u32(crc32(header.data));
        Sink data;
        for (size_t done = 0; done < part.size(); done += 65536) {
            const size_t chunk = std::min<size_t>(65536, part.size() - done);
            data.u8(done == 0 ? 1 : 2).u8((chunk - 1) >> 8).u8(chunk - 1).raw(part.subspan(done, chunk));
        }
        data.u8(0);
        const uint64_t compressed = data.data.size();
        while (data.data.size() % 4) data.u8(0);
        Sink check;
        if (options.check == 1) check.u32(crc32(part));
        else if (options.check == 4) check.zeros(8);
        else if (options.check == 10) check.zeros(32);
        out.raw(header.data).raw(data.data).raw(check.data);
        records.emplace_back(header.data.size() + compressed + check.data.size(), count);
        at += count;
    } while (at < payload.size());
    Sink index;
    index.u8(0).raw(xzVli(records.size()));
    for (const auto& [unpadded, uncompressed] : records) index.raw(xzVli(unpadded)).raw(xzVli(uncompressed));
    while (index.data.size() % 4) index.u8(0);
    index.u32(crc32(index.data));
    out.raw(index.data);
    Sink back;
    back.u32(index.data.size() / 4 - 1).raw(flags.data);
    out.u32(crc32(back.data)).raw(back.data).u8('Y').u8('Z');
    return out.data;
}
inline Buffer xzStreams(std::initializer_list<Buffer> streams, bool padding = true) {
    Sink out;
    for (const auto& stream : streams) {
        if (!out.data.empty() && padding) out.zeros(4);
        out.raw(stream);
    }
    return out.data;
}

// A .tar.xz that claims 2 GiB in one tar entry and then streams zeros: the bytes are produced on demand, so the
// "archive" weighs hundreds of megabytes without the test allocating them.
class BombStream final : public IByteStream {
public:
    explicit BombStream(size_t chunks) {
        Sink flags;
        flags.u8(0).u8(0);
        head_.u8(0xFD).u8('7').u8('z').u8('X').u8('Z').u8(0).raw(flags.data).u32(crc32(flags.data));
        Sink header;
        header.u8(2).u8(0).u8(0x21).u8(1).u8(16).zeros(3);
        header.u32(crc32(header.data));
        head_.raw(header.data).u8(1).u8(0xFF).u8(0xFF).raw(tarBlock("huge.bin", uint64_t(2) << 30, '0')).zeros(65536 - 512);
        chunk_.assign(chunkLength, std::byte{});
        chunk_[0] = std::byte{2};
        chunk_[1] = chunk_[2] = std::byte{0xFF};
        const uint64_t compressed = (1 + chunks) * chunkLength + 1, padded = (compressed + 3) / 4 * 4;
        tail_.u8(0).zeros(padded - compressed);
        Sink index;
        index.u8(0).raw(xzVli(1)).raw(xzVli(header.data.size() + compressed)).raw(xzVli((1 + chunks) * 65536));
        while (index.data.size() % 4) index.u8(0);
        index.u32(crc32(index.data));
        tail_.raw(index.data);
        Sink back;
        back.u32(index.data.size() / 4 - 1).raw(flags.data);
        tail_.u32(crc32(back.data)).raw(back.data).u8('Y').u8('Z');
        body_ = head_.data.size() + chunks * chunkLength;
        size_ = body_ + tail_.data.size();
    }
    uint64_t size() const override { return size_; }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        Buffer out;
        if (offset >= size_) return out;
        length = static_cast<size_t>(std::min<uint64_t>(length, size_ - offset));
        out.reserve(length);
        while (out.size() < length) {
            const uint64_t at = offset + out.size(), left = length - out.size();
            const Buffer* source = &tail_.data;
            uint64_t from = at - body_, available = tail_.data.size() - from;
            if (at < head_.data.size()) {
                source = &head_.data;
                from = at;
                available = head_.data.size() - at;
            } else if (at < body_) {
                source = &chunk_;
                from = (at - head_.data.size()) % chunkLength;
                available = chunkLength - from;
            }
            const auto n = static_cast<size_t>(std::min(left, available));
            out.insert(out.end(), source->begin() + static_cast<ptrdiff_t>(from),
                       source->begin() + static_cast<ptrdiff_t>(from + n));
        }
        return out;
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
private:
    static constexpr uint64_t chunkLength = 3 + 65536;
    Sink head_, tail_;
    Buffer chunk_;
    uint64_t body_{}, size_{};
};
}
