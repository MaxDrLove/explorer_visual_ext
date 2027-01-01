#include "arc_formats.h"
#include "tar.h"
#include <miniz.h>
#include <chrono>
#include <optional>

namespace eve::arc {
bool looksLikeGzip(Bytes prefix) noexcept {
    const View v(prefix);
    return prefix.size() >= 10 && v.u8(0) == 0x1f && v.u8(1) == 0x8b && v.u8(2) == 8;
}

namespace {
constexpr size_t kInput = 64 * 1024, kWindow = 32768, kHeaderCap = 200 * 1024, kBlock = 512;

struct Member {
    size_t header{};
    std::string name;
    uint32_t mtime{};
};
enum class Head { ok, bad, reserved, cut };

Head parseHeader(View v, Member& m) {
    if (v.size() >= 3 && !(v.u8(0) == 0x1f && v.u8(1) == 0x8b && v.u8(2) == 8)) return Head::bad;
    if (v.size() < 10) return Head::cut;
    const unsigned flags = v.u8(3);
    if (flags & 0xe0) return Head::reserved;
    m.mtime = v.le32(4);
    uint64_t at = 10;
    if (flags & 4) {
        if (!v.has(at, 2)) return Head::cut;
        at += 2 + v.le16(at);
    }
    const auto terminated = [&](std::string* keep) {
        const auto rest = v.text(at);
        const auto end = rest.find('\0');
        if (end == rest.npos) return false;
        if (keep) keep->assign(rest.substr(0, end));
        at += end + 1;
        return true;
    };
    if ((flags & 8) && !terminated(&m.name)) return Head::cut;
    if ((flags & 16) && !terminated(nullptr)) return Head::cut;
    if (flags & 2) at += 2;
    if (at > v.size()) return Head::cut;
    m.header = static_cast<size_t>(at);
    return Head::ok;
}

// The header has a variable length (extra field, name, comment): grow the window until it parses or the file ends.
Head readHeader(Source& src, uint64_t position, Member& member) {
    for (size_t window = 1024;; window *= 8) {
        const size_t asked = std::min(window, kHeaderCap);
        auto bytes = src.readUpTo(position, asked);
        if (!bytes) return Head::bad;
        Member parsed;
        const auto result = parseHeader(View(*bytes), parsed);
        if (result == Head::ok) member = std::move(parsed);
        if (result != Head::cut) return result;
        if (bytes->size() < asked || asked >= kHeaderCap) return Head::bad;
    }
}

// Receives the decompressed stream: the first tar block decides between a tar listing and a single data file.
class Output {
public:
    Output(archive::Listing& listing, const Limits& limits) : listing_(listing), limits_(limits) {}
    // False once no further output is needed.
    bool write(Bytes data) {
        if (stop || data.empty()) return !stop;
        total += data.size();
        if (!decided_) {
            const auto take = std::min(data.size(), kBlock - head_.size());
            head_.insert(head_.end(), data.begin(), data.begin() + static_cast<ptrdiff_t>(take));
            data = data.subspan(take);
            if (head_.size() < kBlock) return true;
            decided_ = true;
            if (archive::TarReader::looksLikeHeader(head_)) {
                tar.emplace(listing_, limits_.entries);
                stop = !tar->feed(head_);
            }
            head_ = {};
        }
        if (tar && !stop) stop = !tar->feed(data);
        return !stop;
    }
    uint64_t total{};
    bool stop{};
    std::optional<archive::TarReader> tar;

private:
    archive::Listing& listing_;
    const Limits& limits_;
    Buffer head_;
    bool decided_{};
};

struct Inflater {
    tinfl_decompressor state{};
    std::array<mz_uint8, kWindow> dict{};
    size_t at{};
};
enum class End { done, truncated, corrupt, budget };

// Inflates one member starting at `position` (deflate data); on End::done `position` is the first byte after it.
End inflateMember(Source& src, Inflater& z, Output& out, uint64_t& position) {
    tinfl_init(&z.state);
    Buffer in;
    size_t used = 0;
    uint64_t next = position;
    bool hungry = true;
    for (;;) {
        if (out.total >= src.limits().inflated || src.spent()) return End::budget;
        if (hungry && used == in.size()) {
            auto chunk = src.readUpTo(next, kInput);
            if (!chunk) return src.spent() ? End::budget : End::truncated;
            if (chunk->empty()) return End::truncated;
            next += chunk->size();
            in = std::move(*chunk);
            used = 0;
        }
        size_t inSize = in.size() - used, outSize = kWindow - z.at;
        const auto status = tinfl_decompress(&z.state, reinterpret_cast<const mz_uint8*>(in.data()) + used, &inSize,
                                             z.dict.data(), z.dict.data() + z.at, &outSize, TINFL_FLAG_HAS_MORE_INPUT);
        used += inSize;
        (void)out.write(Bytes(reinterpret_cast<const std::byte*>(z.dict.data() + z.at), outSize));
        z.at = (z.at + outSize) & (kWindow - 1);
        if (status == TINFL_STATUS_DONE) {
            // Whole bytes still in the bit buffer were read ahead and belong to what follows the stream.
            position = next - (in.size() - used) - z.state.m_num_bits / 8;
            return End::done;
        }
        if (status < 0) return End::corrupt;
        if (out.stop) return End::done;
        hungry = status == TINFL_STATUS_NEEDS_MORE_INPUT;
    }
}

std::wstring baseName(const std::string& raw) {
    auto name = archive::decodeName(raw, 1252);
    if (const auto cut = name.find_last_of(L"/\\"); cut != name.npos) name.erase(0, cut + 1);
    return name.empty() ? L"data"s : name;
}
}

Result<void> listGzip(archive::Listing& listing, const IByteStream& stream, Language language,
                      const Limits& limits) try {
    Source src(stream, limits);
    Member first;
    switch (readHeader(src, 0, first)) {
    case Head::ok: break;
    case Head::reserved: return fail("Reserved gzip flags");
    default: return fail("Invalid gzip header");
    }
    Output out(listing, limits);
    auto z = std::make_unique<Inflater>();
    uint64_t position = first.header;
    auto end = End::done;
    for (;;) {
        end = inflateMember(src, *z, out, position);
        if (end != End::done || out.stop) break;
        if (src.size() - position < 8) {   // the CRC-32 and size trailer is missing
            end = End::truncated;
            break;
        }
        position += 8;
        Member next;
        if (position >= src.size()) break;
        if (readHeader(src, position, next) != Head::ok) {   // padding or garbage after the last member
            if (src.spent()) end = End::budget;
            break;
        }
        position += next.header;
    }

    if (out.tar) {
        auto& reader = *out.tar;
        if (reader.entries() == 0)
            return fail(end == End::corrupt || end == End::truncated ? "Corrupt compressed data"
                                                                      : "Invalid or unsupported tar archive");
        listing.format = L"TAR.GZ";
        if (reader.finished()) {
            if (reader.damaged()) notePartial(listing, language, Partial::damaged);
            else if (listing.nodes >= archive::maxNodes || reader.entries() >= limits.entries)
                notePartial(listing, language, Partial::tooMany);
        } else if (end == End::budget) {
            notePartial(listing, language, Partial::scanLimit);
        } else if (end != End::done || reader.skippable() > 0 || reader.wanted() != kBlock) {
            notePartial(listing, language, Partial::damaged);
        }
        return {};
    }

    const bool broken = end == End::corrupt || end == End::truncated;
    if (broken && out.total == 0) return fail("Corrupt compressed data");
    uint64_t size = out.total;
    if (end == End::budget) {
        // ISIZE is the last member's size modulo 2^32: only a hint, never trusted for anything but this display.
        if (auto tail = stream.read(stream.size() - 4, 4); tail && tail->size() == 4)
            size = std::max<uint64_t>(size, View(*tail).le32(0));
        appendNote(listing, language.text(L"Size shown is a minimum"));
    } else if (broken) {
        notePartial(listing, language, Partial::damaged);
    }
    listing.format = L"GZIP";
    if (!archive::add(listing, baseName(first.name), false, size)) return fail("Archive is too complex");
    if (first.mtime != 0) {
        appendNote(listing, std::format(L"{}: {:%Y-%m-%d %H:%M} UTC", language.text(L"Stored modification time"),
                                        std::chrono::sys_seconds{std::chrono::seconds{first.mtime}}));
    }
    return {};
} catch (const wil::ResultException& e) {
    return fail("Corrupt compressed data", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
}
}
