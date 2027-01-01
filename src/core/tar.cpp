#include "tar.h"

namespace eve::archive {
namespace {
constexpr size_t kBlock = 512, kLongName = 65536, kPax = 1 << 20, kSparseBlocks = 1 << 16;
constexpr uint64_t kMaxSize = uint64_t(1) << 62;

std::string_view text(Bytes block, size_t at, size_t length) {
    const auto all = chars(block).substr(at, length);
    return all.substr(0, all.find('\0'));
}
// Octal padded with spaces or NULs, or GNU base-256 (high bit set); false for anything else.
bool tarNumber(Bytes block, size_t at, size_t length, uint64_t& value) {
    value = 0;
    if (octet(block, at) & 0x80) {
        if (octet(block, at) & 0x40) return false;   // negative
        value = octet(block, at) & 0x3f;
        for (size_t i = 1; i < length; ++i) {
            if (value >> 55) return false;
            value = (value << 8) | octet(block, at + i);
        }
        return true;
    }
    size_t i = 0;
    while (i < length && block[at + i] == std::byte{' '}) ++i;
    for (; i < length; ++i) {
        const auto c = octet(block, at + i);
        if (c == ' ' || c == 0) break;
        if (c < '0' || c > '7' || value >> 60) return false;
        value = value * 8 + (c - '0');
    }
    return true;
}
bool allZero(Bytes block) {
    return std::ranges::all_of(block, [](std::byte b) { return b == std::byte{0}; });
}
bool checksumOk(Bytes block) {
    uint64_t stored{};
    if (!tarNumber(block, 148, 8, stored)) return false;
    uint32_t unsignedSum = 0;
    int32_t signedSum = 0;
    for (size_t i = 0; i < kBlock; ++i) {
        const auto byte = static_cast<uint8_t>(i >= 148 && i < 156 ? ' ' : octet(block, i));
        unsignedSum += byte;
        signedSum += static_cast<int8_t>(byte);
    }
    return stored == unsignedSum || (signedSum >= 0 && stored == static_cast<uint32_t>(signedSum));
}
bool decimal(std::string_view digits, uint64_t& value) {
    value = 0;
    if (digits.empty() || digits.size() > 19) return false;
    for (const char c : digits) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<uint64_t>(c - '0');
    }
    return true;
}
}

bool TarReader::looksLikeHeader(Bytes block) noexcept {
    try {
        return block.size() >= kBlock && !allZero(block.first(kBlock)) && checksumOk(block.first(kBlock));
    } catch (...) {
        return false;
    }
}

uint64_t TarReader::skippable() const noexcept {
    return !done_ && capture_ == Capture::none ? remaining_ : 0;
}
size_t TarReader::wanted() const noexcept {
    if (remaining_ == 0) return kBlock - have_;
    return static_cast<size_t>(std::min<uint64_t>(remaining_, kPax));
}
void TarReader::skip(uint64_t count) {
    if (capture_ != Capture::none || done_) return;
    remaining_ -= std::min(count, remaining_);
    if (remaining_ == 0) complete();
}

bool TarReader::feed(Bytes chunk) {
    while (!chunk.empty() && !done_) {
        if (remaining_ > 0) {
            const auto n = static_cast<size_t>(std::min<uint64_t>(remaining_, chunk.size()));
            if (capture_ != Capture::none && captureLeft_ > 0) {
                const auto take = static_cast<size_t>(std::min<uint64_t>(captureLeft_, n));
                payload_.append(chars(chunk.first(take)));
                captureLeft_ -= take;
            }
            remaining_ -= n;
            chunk = chunk.subspan(n);
            if (remaining_ == 0) complete();
        } else {
            const auto n = std::min(kBlock - have_, chunk.size());
            std::memcpy(block_.data() + have_, chunk.data(), n);
            have_ += n;
            chunk = chunk.subspan(n);
            if (have_ == kBlock) {
                have_ = 0;
                header();
            }
        }
    }
    return !done_;
}

void TarReader::begin(uint64_t stored) {
    remaining_ = stored / kBlock * kBlock + (stored % kBlock ? kBlock : 0);
    if (remaining_ == 0) complete();
}

void TarReader::complete() {
    if (capture_ == Capture::longName) pendingPath_ = payload_.substr(0, payload_.find('\0'));
    else if (capture_ == Capture::pax) parsePax(payload_);
    capture_ = Capture::none;
    payload_.clear();
    captureLeft_ = 0;
}

// "<length> <key>=<value>\n" records; only the keys that change how the next entry is listed are kept.
void TarReader::parsePax(std::string_view records) {
    while (!records.empty()) {
        const auto space = records.find(' ');
        uint64_t length{};
        if (space == records.npos || !decimal(records.substr(0, space), length)) return;
        if (length <= space + 1 || length > records.size()) return;
        auto record = records.substr(space + 1, length - space - 1);
        if (record.ends_with('\n')) record.remove_suffix(1);
        records.remove_prefix(length);
        const auto equals = record.find('=');
        if (equals == record.npos) continue;
        const auto key = record.substr(0, equals), value = record.substr(equals + 1);
        uint64_t number{};
        if (key == "path") pendingPath_ = value;
        else if (key == "GNU.sparse.name") sparseName_ = value;   // the real name; "path" is GNUSparseFile.<pid>/...
        else if (key == "size" && decimal(value, number) && number <= kMaxSize) paxSize_ = number;
        else if ((key == "GNU.sparse.realsize" || key == "GNU.sparse.size") && decimal(value, number) &&
                 number <= kMaxSize) paxReal_ = number;
    }
}

void TarReader::header() {
    const Bytes b{block_};
    if (extension_) {   // old-GNU sparse extension block: segment descriptors, then the "another block follows" flag
        extension_ = octet(b, 504) != 0;
        if (extension_ && ++extensions_ > kSparseBlocks) done_ = damaged_ = true;
        else if (!extension_) begin(sparseStored_);
        return;
    }
    if (allZero(b)) {
        done_ = true;   // end-of-archive marker
        return;
    }
    uint64_t size{};
    if (!checksumOk(b) || !tarNumber(b, 124, 12, size) || size > kMaxSize) {
        done_ = damaged_ = true;
        return;
    }
    const char type = static_cast<char>(octet(b, 156));
    if (type == 'L' || type == 'x' || type == 'X') {   // 'X' is the Solaris spelling of a pax extended header
        if (size > (type == 'L' ? kLongName : kPax)) {
            done_ = damaged_ = true;
            return;
        }
        capture_ = type == 'L' ? Capture::longName : Capture::pax;
        payload_.clear();
        captureLeft_ = size;
        begin(size);
        return;
    }
    // Global pax headers, long link names, volume labels and the like describe no entry of their own.
    if (type == 'g' || type == 'K' || type == 'V' || type == 'M' || type == 'N') {
        begin(type == 'V' ? 0 : size);
        return;
    }
    std::string name(text(b, 0, 100));
    if (chars(b).substr(257, 6) == "ustar\0"sv)
        if (const auto prefix = text(b, 345, 155); !prefix.empty()) name = std::string(prefix) + '/' + name;
    if (!pendingPath_.empty()) name = std::move(pendingPath_);
    pendingPath_.clear();
    if (!sparseName_.empty()) name = std::move(sparseName_);
    sparseName_.clear();

    const uint64_t stored = paxSize_.value_or(size);
    uint64_t shown = stored;
    if (paxReal_) shown = *paxReal_;
    else if (type == 'S') {
        uint64_t real{};
        if (tarNumber(b, 483, 12, real) && real <= kMaxSize) shown = real;
    }
    paxSize_.reset();
    paxReal_.reset();
    // Links, devices and FIFOs carry no data even when an old writer filled in a size.
    const bool noData = type == '1' || type == '2' || type == '3' || type == '4' || type == '5' || type == '6';
    const bool directory = type == '5' || (!noData && name.ends_with('/'));
    if (!add(listing_, decodeName(name, 1252), directory, noData ? 0 : shown) || ++entries_ >= maxEntries_)
        done_ = true;
    if (type == 'S' && octet(b, 482) != 0 && !done_) {   // extension blocks sit between the header and the content
        extension_ = true;
        extensions_ = 0;
        sparseStored_ = stored;
        return;
    }
    begin(noData ? 0 : stored);
}

Result<void> listTar(Listing& listing, const IByteStream& stream, uint64_t offset) try {
    TarReader reader(listing);
    const auto total = stream.size();
    auto position = offset;
    while (!reader.finished() && position < total) {
        if (const auto jump = reader.skippable()) {
            const auto n = std::min<uint64_t>(jump, total - position);
            reader.skip(n);
            position += n;
            continue;
        }
        const auto n = static_cast<size_t>(std::min<uint64_t>(reader.wanted(), total - position));
        auto chunk = stream.read(position, n);
        if (!chunk) return std::unexpected(chunk.error());
        if (chunk->empty()) break;
        position += chunk->size();
        (void)reader.feed(*chunk);
    }
    if (reader.entries() == 0 && reader.damaged()) return fail("Invalid or unsupported tar archive");
    listing.format = L"TAR";
    return {};
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported tar archive", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
}
}
