#include "chm_file.h"
#include "arc_io.h"
#include "chm_lzx.h"
#include <bit>

namespace eve::chm {
namespace {
constexpr size_t kHeaderMin = 0x58, kHeaderV3 = 0x60, kHeaderMax = 0x100;
constexpr size_t kDirectoryHeader = 0x54, kChunkHeader = 0x14, kMinChunk = 0x40, kMaxChunk = MiB, kMaxName = 1024;
constexpr uint64_t kMaxDirectory = 32 * MiB;   // bytes of directory chunks read
constexpr uint64_t kMaxSlice = 16 * MiB;       // compressed bytes handed to one decoder run
constexpr size_t kTableLimit = 4 * MiB;        // bytes of the reset table read: 512 Ki frames, far more than a book has
constexpr std::string_view kStorage = "::DataSpace/Storage/MSCompressed/";
constexpr std::string_view kResetTable =
    "::DataSpace/Storage/MSCompressed/Transform/{7FC28940-9D31-11D0-9B27-00A0C91E9C7C}/InstanceData/ResetTable";

// 7 bits per byte, the most significant group first; the high bit says that another byte follows. At most 9 bytes
// (63 bits), so a value always fits.
bool encint(const arc::View& view, size_t& pos, size_t end, uint64_t& value) noexcept {
    value = 0;
    for (int i = 0; i < 9; ++i) {
        if (pos >= end) return false;
        const unsigned byte = view.u8(pos++);
        value = value << 7 | (byte & 0x7f);
        if (!(byte & 0x80)) return true;
    }
    return false;
}

std::string objectName(std::string_view leaf) { return std::string(kStorage) + std::string(leaf); }
}

bool looksLikeChm(Bytes prefix) noexcept {
    const arc::View h(prefix);
    if (prefix.size() < kHeaderMin || h.text(0, 4) != "ITSF") return false;
    const uint32_t version = h.le32(4), length = h.le32(8);
    return (version == 2 && length >= kHeaderMin && length <= kHeaderMax) ||
           (version == 3 && length >= kHeaderV3 && length <= kHeaderMax);
}

bool iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        unsigned char x = static_cast<unsigned char>(a[i]), y = static_cast<unsigned char>(b[i]);
        if (x >= 'A' && x <= 'Z') x = static_cast<unsigned char>(x + 32);
        if (y >= 'A' && y <= 'Z') y = static_cast<unsigned char>(y + 32);
        if (x != y) return false;
    }
    return true;
}

Result<File> File::open(const IByteStream& stream, Clock::time_point deadline) {
    File file(stream, deadline);
    if (auto loaded = file.load(); !loaded) return std::unexpected(loaded.error());
    return file;
}

Result<void> File::load() {
    size_ = stream_->size();
    auto head = stream_->read(0, static_cast<size_t>(std::min<uint64_t>(size_, kHeaderMax)));
    if (!head) return std::unexpected(head.error());
    if (!looksLikeChm(*head)) return fail("Content does not match extension", WINCODEC_ERR_UNKNOWNIMAGEFORMAT);
    const arc::View h(*head);
    version_ = h.le32(4);
    language_ = h.le32(0x14);

    const uint64_t dirOffset = h.le64(0x48), declaredLength = h.le64(0x50);
    if (dirOffset < kHeaderMin || dirOffset >= size_) return fail("Invalid CHM directory");
    const uint64_t dirEnd = declaredLength > UINT64_MAX - dirOffset ? UINT64_MAX : dirOffset + declaredLength;
    uint64_t dirLength = declaredLength;
    if (dirLength > size_ - dirOffset) {   // the file is cut short
        dirLength = size_ - dirOffset;
        damaged_ = true;
    }
    contentStart_ = version_ == 3 ? h.le64(0x58) : dirEnd;
    if (contentStart_ > size_) damaged_ = true;   // objects cannot be reached; reads fail one by one
    if (dirLength < kDirectoryHeader) return fail("Invalid CHM directory");

    auto itsp = stream_->read(dirOffset, kDirectoryHeader);
    if (!itsp) return std::unexpected(itsp.error());
    const arc::View d(*itsp);
    if (d.text(0, 4) != "ITSP") return fail("Invalid CHM directory");
    const uint64_t headerLength = d.le32(8), chunkSize = d.le32(0x10), declared = d.le32(0x2C);
    if (headerLength < kDirectoryHeader || headerLength > dirLength || chunkSize < kMinChunk || chunkSize > kMaxChunk)
        return fail("Invalid CHM directory");
    const uint64_t available = (dirLength - headerLength) / chunkSize;
    uint64_t count = declared ? std::min(declared, available) : available;
    if (declared > available) damaged_ = true;
    if (count > kMaxDirectory / chunkSize) {
        count = kMaxDirectory / chunkSize;
        damaged_ = true;
    }

    const uint64_t first = dirOffset + headerLength;
    const uint64_t perBatch = std::max<uint64_t>(1, MiB / chunkSize);
    for (uint64_t chunk = 0; chunk < count; chunk += perBatch) {
        if (Clock::now() >= deadline_) {
            damaged_ = true;
            break;
        }
        const uint64_t n = std::min(perBatch, count - chunk);
        auto bytes = stream_->read(first + chunk * chunkSize, static_cast<size_t>(n * chunkSize));
        if (!bytes) {
            damaged_ = true;
            break;
        }
        for (uint64_t i = 0; i < n && entries_.size() < kMaxEntries; ++i)
            parseChunk(std::span(*bytes).subspan(static_cast<size_t>(i * chunkSize), static_cast<size_t>(chunkSize)));
        if (entries_.size() >= kMaxEntries) {
            damaged_ = true;
            break;
        }
    }
    if (entries_.empty()) return fail("The directory of this help file is empty or damaged");
    return {};
}

// A PMGL chunk: entries from the header to the quick-reference area at the end of the chunk. Index chunks (PMGI) and
// free chunks hold nothing to list.
void File::parseChunk(Bytes chunk) {
    const arc::View view(chunk);
    if (view.text(0, 4) != "PMGL") return;
    const size_t size = chunk.size();
    const uint32_t reserved = view.le32(4);
    if (reserved > size - kChunkHeader) {
        damaged_ = true;
        return;
    }
    const size_t end = size - reserved;
    size_t pos = kChunkHeader;
    while (pos < end) {
        uint64_t nameLength = 0, section = 0, offset = 0, length = 0;
        if (!encint(view, pos, end, nameLength) || nameLength == 0 || nameLength > kMaxName || nameLength > end - pos) {
            damaged_ = true;
            return;
        }
        const std::string_view name = view.text(pos, nameLength);
        pos += static_cast<size_t>(nameLength);
        if (!encint(view, pos, end, section) || !encint(view, pos, end, offset) || !encint(view, pos, end, length)) {
            damaged_ = true;
            return;
        }
        if (entries_.size() >= kMaxEntries) return;
        entries_.push_back({std::string(name), offset, length, static_cast<uint32_t>(std::min<uint64_t>(section, 255))});
    }
}

const Entry* File::find(std::string_view name) const noexcept {
    for (const Entry& entry : entries_)
        if (iequals(entry.name, name)) return &entry;
    return nullptr;
}

const Packing& File::packing() {
    if (!packingLoaded_) loadPacking();
    return packing_;
}

// The compressed section is described by three small stored objects: its data, the control data (window and reset
// interval) and the table with the compressed offset of every 32 KiB frame.
void File::loadPacking() {
    packingLoaded_ = true;
    const Entry* content = find(objectName("Content"));
    const Entry* control = find(objectName("ControlData"));
    const Entry* table = find(kResetTable);
    packing_.present = content || control || table;
    if (!content || !control || !table || content->section != 0 || control->section != 0 || table->section != 0) return;

    auto ctl = readStored(*control, 0x40);
    if (!ctl || ctl->data.size() < 0x18) return;
    const arc::View c(ctl->data);
    const uint32_t version = c.le32(8), interval = c.le32(0xC), window = c.le32(0x10);
    if (c.text(4, 4) != "LZXC" || (version != 1 && version != 2)) return;
    // Version 2 counts in 32 KiB units, version 1 in bytes.
    const uint64_t windowBytes = version == 2 ? uint64_t(window) * chm::kLzxFrame : window;
    const uint64_t intervalBytes = version == 2 ? uint64_t(interval) * chm::kLzxFrame : interval;
    if (!std::has_single_bit(windowBytes) || windowBytes < (uint64_t{1} << kLzxMinWindowBits) ||
        windowBytes > (uint64_t{1} << kLzxMaxWindowBits) || intervalBytes % kLzxFrame)
        return;

    auto raw = readStored(*table, kTableLimit + 0x28);
    if (!raw || raw->data.size() < 0x28) return;
    const arc::View t(raw->data);
    const uint64_t blocks = t.le32(4), entrySize = t.le32(8), start = t.le32(12);
    if ((entrySize != 4 && entrySize != 8) || start < 0x28 || start > raw->data.size() || t.le64(0x20) != kLzxFrame)
        return;
    const uint64_t stored = std::min<uint64_t>(blocks, (raw->data.size() - start) / entrySize);
    uint64_t previous = 0;
    std::vector<uint64_t> offsets;
    offsets.reserve(static_cast<size_t>(stored));
    const uint64_t packed = std::min<uint64_t>(t.le64(0x18) ? t.le64(0x18) : content->length, content->length);
    for (uint64_t i = 0; i < stored; ++i) {
        const uint64_t at = start + i * entrySize;
        const uint64_t offset = entrySize == 8 ? t.le64(at) : t.le32(at);
        if (offset < previous || offset > packed) return;   // the table must grow inside the stream
        offsets.push_back(offset);
        previous = offset;
    }
    if (content->offset > UINT64_MAX - contentStart_) return;
    packedStart_ = contentStart_ + content->offset;
    table_ = std::move(offsets);
    packing_.windowBits = static_cast<unsigned>(std::countr_zero(windowBytes));
    packing_.resetFrames = intervalBytes / kLzxFrame;
    packing_.length = t.le64(0x10);
    packing_.packed = packed;
    packing_.usable = true;
}

Result<Content> File::read(const Entry& entry, size_t limit) {
    if (entry.section == 0) return readStored(entry, limit);
    if (entry.section == 1) return readPacked(entry, limit);
    return fail("Unsupported CHM section");
}

Result<Content> File::readStored(const Entry& entry, size_t limit) {
    Content out{.complete = true};
    const uint64_t want = std::min<uint64_t>({entry.length, limit, maxInput});
    if (want == 0) return out;
    if (entry.offset > size_ || contentStart_ > size_ - entry.offset) return fail("The object lies outside the file");
    const uint64_t start = contentStart_ + entry.offset;
    const uint64_t take = std::min(want, size_ - start);
    if (take == 0) return fail("The object lies outside the file");
    auto bytes = stream_->read(start, static_cast<size_t>(take));
    if (!bytes) return std::unexpected(bytes.error());
    out.data = std::move(*bytes);
    out.complete = take == want;
    return out;
}

// One reset interval at a time: the decoder starts empty at the first frame of an interval, so only the intervals that
// cover the object are decoded, each from its own slice of the stream (located through the reset table).
Result<Content> File::readPacked(const Entry& entry, size_t limit) {
    const Packing& pack = packing();
    if (!pack.usable) return fail("This help file uses an unsupported or damaged compressed section");
    Content out{.complete = true};
    const uint64_t want = std::min<uint64_t>({entry.length, limit, maxInput});
    if (want == 0) return out;
    if (entry.offset >= pack.length) return fail("The object lies outside the compressed section");
    const uint64_t take = std::min(want, pack.length - entry.offset);
    if (take < want) out.complete = false;
    const uint64_t end = entry.offset + take, lastFrame = (end - 1) / kLzxFrame;
    const bool endless = pack.resetFrames == 0;   // never reset: the whole section is a single interval

    out.data.reserve(static_cast<size_t>(take));
    uint64_t cursor = entry.offset;
    while (cursor < end) {
        const uint64_t frame = cursor / kLzxFrame;
        const uint64_t start = endless ? 0 : frame - frame % pack.resetFrames;
        const uint64_t stop = endless ? lastFrame + 1 : std::min(start + pack.resetFrames, lastFrame + 1);
        if (stop > table_.size() || stop - start > kMaxFrames - decoded_ || Clock::now() >= deadline_) {
            out.complete = false;
            break;
        }
        const uint64_t from = table_[static_cast<size_t>(start)];
        const uint64_t to = stop < table_.size() ? table_[static_cast<size_t>(stop)] : pack.packed;
        if (to < from || to - from > kMaxSlice || packedStart_ > size_ || from > size_ - packedStart_) {
            out.complete = false;
            break;
        }
        const uint64_t at = packedStart_ + from;
        auto slice = stream_->read(at, static_cast<size_t>(std::min(to - from, size_ - at)));
        if (!slice) {
            out.complete = false;
            break;
        }
        const uint64_t base = start * kLzxFrame;
        const size_t total = static_cast<size_t>(std::min<uint64_t>(stop * kLzxFrame, pack.length) - base);
        Buffer block;
        const LzxStatus status = lzxDecode(*slice, pack.windowBits, start, total, deadline_, block);
        decoded_ += static_cast<size_t>(stop - start);
        const uint64_t upto = std::min(end, base + block.size());
        if (upto > cursor) {
            out.data.insert(out.data.end(), block.begin() + static_cast<ptrdiff_t>(cursor - base),
                            block.begin() + static_cast<ptrdiff_t>(upto - base));
            cursor = upto;
        }
        if (status != LzxStatus::ok || cursor < std::min(end, base + total)) {
            out.complete = false;
            break;
        }
    }
    if (out.data.empty() && !out.complete) return fail("The compressed data of this help file is damaged");
    return out;
}
}
