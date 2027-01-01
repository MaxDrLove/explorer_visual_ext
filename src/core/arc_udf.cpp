#include "arc_disc.h"
#include <map>
#include <unordered_set>

namespace eve::arc {
namespace {
constexpr uint64_t kMaxDirectory = 32 * MiB;
constexpr unsigned kMaxDepth = 32, kMaxIndirect = 8, kMaxContinuations = 64, kMaxRedirects = 8;
constexpr size_t kMaxExtents = 1 << 16, kMaxSequence = 256;

// Descriptor tag: the id is checked together with the byte sum of the 16-byte tag (byte 4 excluded).
bool tagValid(View v) noexcept {
    if (v.size() < 16) return false;
    unsigned sum = 0;
    for (unsigned i = 0; i < 16; ++i)
        if (i != 4) sum += v.u8(i);
    return (sum & 0xff) == v.u8(4);
}
bool tagIs(View v, unsigned id) noexcept { return v.le16(0) == id && tagValid(v); }

class Udf {
public:
    Udf(Disc& disc, archive::Listing& listing, const Limits& limits) : disc_(disc), listing_(listing), limits_(limits) {}

    Tree run() {
        Tree tree;
        if (!structures()) return tree;
        const auto root = fileSet();
        if (!root) return tree;
        tree.found = true;
        const View lvd(lvd_);
        const unsigned revision = lvd.le16(240);
        tree.format = lvd.text(217, 19) == "*OSTA UDF Compliant"sv ? std::format(L"UDF {}.{:02x}", revision >> 8, revision & 0xff)
                                                                     : L"UDF"s;
        tree.label = decodeDString(lvd.sub(84), 128);
        if (tree.label.empty()) tree.label = label_;
        seen_.insert(key(*root));
        stack_.push_back({*root, {}, 0});
        while (!stack_.empty() && !halt_) {
            if (disc_.source().spent()) {
                note(Partial::scanLimit);
                break;
            }
            auto frame = std::move(stack_.back());
            stack_.pop_back();
            directory(frame);
        }
        tree.entries = entries_;
        tree.reason = reason_;
        return tree;
    }

private:
    enum class Kind { physical, metadata, unsupported };
    struct Run {
        uint64_t logical, sector, blocks;
    };
    struct Map {
        Kind kind{Kind::unsupported};
        uint16_t partition{};
        uint32_t file{}, mirror{};
        std::vector<Run> runs;
    };
    struct Partition {
        uint32_t start{}, length{}, sequence{};
    };
    struct Address {
        uint32_t block{};
        uint16_t partition{};
    };
    struct Extent {
        uint64_t length{};
        Address where;
        unsigned kind{};   // 0 recorded, 1 allocated but not recorded, 2 not allocated, 3 continuation pointer
    };
    struct Entry {
        unsigned type{}, allocation{};
        uint64_t length{};
        std::vector<Extent> extents;
        Buffer embedded;
    };
    struct Frame {
        Address icb;
        std::wstring path;
        unsigned depth;
    };

    void note(Partial reason) noexcept {
        if (!reason_ || (*reason_ == Partial::damaged && reason != Partial::damaged)) reason_ = reason;
    }

    static Address longAddress(View v, uint64_t at) noexcept {
        return {v.le32(at + 4), static_cast<uint16_t>(v.le16(at + 8))};
    }
    static uint64_t key(Address a) noexcept { return (uint64_t{a.partition} << 32) | a.block; }

    std::optional<uint64_t> locate(Address a) const {
        if (a.partition >= maps_.size()) return std::nullopt;
        const Map& map = maps_[a.partition];
        if (map.kind == Kind::physical) {
            const auto found = partitions_.find(map.partition);
            if (found == partitions_.end()) return std::nullopt;
            return uint64_t{found->second.start} + a.block;
        }
        if (map.kind == Kind::metadata) {
            for (const auto& run : map.runs)
                if (a.block >= run.logical && a.block - run.logical < run.blocks) return run.sector + (a.block - run.logical);
        }
        return std::nullopt;
    }

    std::optional<Buffer> block(Address a) {
        const auto sector = locate(a);
        if (!sector) return std::nullopt;
        auto bytes = disc_.sectors(*sector, 1);
        if (!bytes || bytes->size() < kSector) return std::nullopt;
        return std::move(*bytes);
    }

    // Volume descriptor sequence: partitions, the logical volume and the volume label.
    bool sequence(uint64_t location, uint64_t length) {
        unsigned redirects = 0;
        for (uint64_t i = 0, count = std::min<uint64_t>(length / kSector, kMaxSequence); i < count; ++i) {
            auto bytes = disc_.sectors(location + i, 1);
            if (!bytes || bytes->size() < kSector) break;
            const View v(*bytes);
            if (!tagValid(v)) break;
            const uint32_t number = v.le32(16);
            switch (v.le16(0)) {
            case 1:
                if (label_.empty()) label_ = decodeDString(v.sub(24), 32);
                break;
            case 3:   // pointer to a continuation of the sequence
                if (++redirects > kMaxRedirects) return !lvd_.empty() && !partitions_.empty();
                location = v.le32(24);
                count = std::min<uint64_t>(v.le32(20) / kSector, kMaxSequence);
                i = UINT64_MAX;
                break;
            case 5: {
                auto& partition = partitions_[static_cast<uint16_t>(v.le16(22))];
                if (partition.length == 0 || number >= partition.sequence) partition = {v.le32(188), v.le32(192), number};
                break;
            }
            case 6:
                if (lvd_.empty() || number >= lvdSequence_) {
                    lvd_ = *bytes;
                    lvdSequence_ = number;
                }
                break;
            case 8: return !lvd_.empty() && !partitions_.empty();
            default: break;
            }
        }
        return !lvd_.empty() && !partitions_.empty();
    }

    void parseMaps() {
        const View lvd(lvd_);
        maps_.clear();
        uint64_t at = 440;
        for (uint32_t i = 0, count = std::min<uint32_t>(lvd.le32(268), 16); i < count; ++i) {
            const unsigned type = lvd.u8(at), length = lvd.u8(at + 1);
            if (length < 2 || !lvd.has(at, length)) break;
            Map map;
            if (type == 1) {
                map.kind = Kind::physical;
                map.partition = static_cast<uint16_t>(lvd.le16(at + 4));
            } else if (type == 2) {
                const auto id = lvd.text(at + 5, 23);
                map.partition = static_cast<uint16_t>(lvd.le16(at + 38));
                if (id.starts_with("*UDF Sparable Partition"sv)) {
                    map.kind = Kind::physical;   // defect remapping only matters for rewritable media
                } else if (id.starts_with("*UDF Metadata Partition"sv)) {
                    map.kind = Kind::metadata;
                    map.file = lvd.le32(at + 40);
                    map.mirror = lvd.le32(at + 44);
                }
            }
            maps_.push_back(std::move(map));
            at += length;
        }
        for (auto& map : maps_)
            if (map.kind == Kind::metadata && !loadMetadata(map)) map.kind = Kind::unsupported;
    }

    // The metadata partition is a file (or its mirror) in the underlying physical partition.
    bool loadMetadata(Map& map) {
        size_t physical = maps_.size();
        for (size_t i = 0; i < maps_.size(); ++i)
            if (maps_[i].kind == Kind::physical && maps_[i].partition == map.partition) {
                physical = i;
                break;
            }
        if (physical == maps_.size()) return false;
        for (const uint32_t file : {map.file, map.mirror}) {
            if (file == UINT32_MAX) continue;
            const auto found = entry({file, static_cast<uint16_t>(physical)});
            if (!found || found->allocation == 3) continue;
            std::vector<Run> runs;
            uint64_t logical = 0;
            bool usable = true;
            for (const auto& extent : found->extents) {
                const uint64_t blocks = (extent.length + kSector - 1) / kSector;
                if (extent.kind <= 1) {
                    const auto sector = locate(extent.where);
                    if (!sector) {
                        usable = false;
                        break;
                    }
                    runs.push_back({logical, *sector, blocks});
                }
                logical += blocks;
            }
            if (usable && !runs.empty()) {
                map.runs = std::move(runs);
                return true;
            }
        }
        return false;
    }

    // Anchor volume descriptor pointers live at sector 256 and near the end of the medium.
    bool structures() {
        const uint64_t count = disc_.sectorCount();
        std::vector<uint64_t> anchors{256};
        if (count > 257) anchors.push_back(count - 257);
        if (count > 1) anchors.push_back(count - 1);
        for (const auto anchor : anchors) {
            auto bytes = disc_.sectors(anchor, 1);
            if (!bytes || bytes->size() < kSector) continue;
            const View v(*bytes);
            if (!tagIs(v, 2)) continue;
            for (const auto [length, location] : {std::pair<uint64_t, uint64_t>{v.le32(16), v.le32(20)},
                                                  std::pair<uint64_t, uint64_t>{v.le32(24), v.le32(28)}}) {
                partitions_.clear();
                lvd_.clear();
                lvdSequence_ = 0;
                if (!sequence(location, length)) continue;
                if (View(lvd_).le32(212) != kSector) continue;   // only 2048-byte logical blocks
                parseMaps();
                return !maps_.empty();
            }
        }
        return false;
    }

    std::optional<Address> fileSet() {
        const View lvd(lvd_);
        const Address first = longAddress(lvd, 248);
        const uint64_t blocks = std::clamp<uint64_t>((lvd.le32(248) & 0x3fffffff) / kSector, 1, 16);
        for (uint64_t i = 0; i < blocks; ++i) {
            auto bytes = block({static_cast<uint32_t>(first.block + i), first.partition});
            if (!bytes) break;
            const View v(*bytes);
            if (tagIs(v, 256)) return longAddress(v, 400);
        }
        return std::nullopt;
    }

    void descriptors(View region, bool wide, uint16_t partition, std::vector<Extent>& out) {
        const uint64_t step = wide ? 16 : 8;
        for (uint64_t at = 0; at + step <= region.size() && out.size() < kMaxExtents; at += step) {
            const uint32_t raw = region.le32(at);
            const unsigned kind = raw >> 30;
            const uint64_t length = raw & 0x3fffffff;
            if (length == 0 && kind != 3) break;
            out.push_back({length, wide ? longAddress(region, at) : Address{region.le32(at + 4), partition}, kind});
        }
    }

    // File Entry / Extended File Entry, following Indirect Entries and allocation extent continuations.
    std::optional<Entry> entry(Address icb) {
        for (unsigned hop = 0; hop < kMaxIndirect; ++hop) {
            const auto bytes = block(icb);
            if (!bytes) return std::nullopt;
            const View v(*bytes);
            if (!tagValid(v)) return std::nullopt;
            const unsigned tag = v.le16(0);
            if (tag == 259) {
                icb = longAddress(v, 36);
                continue;
            }
            if (tag != 261 && tag != 266) return std::nullopt;
            const bool extended = tag == 266;
            Entry out;
            out.type = v.u8(27);
            out.length = v.le64(56);
            out.allocation = v.le16(34) & 7;
            const uint64_t extra = v.le32(extended ? 208 : 168), size = v.le32(extended ? 212 : 172);
            const View region = v.sub((extended ? 216 : 176) + extra, size);
            if (out.allocation == 3) {
                out.embedded.assign(region.bytes().begin(), region.bytes().end());
                return out;
            }
            if (out.allocation > 1) return std::nullopt;
            descriptors(region, out.allocation == 1, icb.partition, out.extents);
            for (unsigned follow = 0; follow < kMaxContinuations && !out.extents.empty() && out.extents.back().kind == 3;
                 ++follow) {
                const Extent next = out.extents.back();
                out.extents.pop_back();
                const auto more = block(next.where);
                if (!more) break;
                const View a(*more);
                if (!tagIs(a, 258)) break;
                descriptors(a.sub(24, std::min<uint64_t>({a.le32(20), next.length, kSector - 24})), out.allocation == 1,
                            icb.partition, out.extents);
            }
            return out;
        }
        return std::nullopt;
    }

    std::optional<Buffer> content(const Entry& file, uint64_t limit) {
        if (file.allocation == 3) {
            auto data = file.embedded;
            data.resize(static_cast<size_t>(std::min<uint64_t>(data.size(), std::min(file.length, limit))));
            return data;
        }
        const uint64_t wanted = std::min(file.length, limit);
        Buffer out;
        for (const auto& extent : file.extents) {
            if (out.size() >= wanted) break;
            const uint64_t take = std::min<uint64_t>(extent.length, wanted - out.size());
            if (extent.kind != 0) {   // holes read as zeros
                out.resize(out.size() + static_cast<size_t>(take));
                continue;
            }
            const auto sector = locate(extent.where);
            if (!sector) return std::nullopt;
            auto data = disc_.sectors(*sector, (take + kSector - 1) / kSector);
            if (!data) return std::nullopt;
            const auto got = static_cast<size_t>(std::min<uint64_t>(take, data->size()));
            out.insert(out.end(), data->begin(), data->begin() + static_cast<ptrdiff_t>(got));
            if (got < take) break;
        }
        return out;
    }

    void directory(const Frame& frame) {
        const auto found = entry(frame.icb);
        if (!found) {
            note(disc_.source().spent() ? Partial::scanLimit : Partial::damaged);
            return;
        }
        if (found->length > kMaxDirectory) note(Partial::damaged);
        const auto bytes = content(*found, kMaxDirectory);
        if (!bytes) {
            note(disc_.source().spent() ? Partial::scanLimit : Partial::damaged);
            return;
        }
        if (bytes->size() < std::min(found->length, kMaxDirectory)) note(Partial::damaged);   // image cut short
        const View v(*bytes);
        for (uint64_t at = 0; at + 38 <= v.size() && !halt_;) {
            const View fid = v.sub(at);
            if (!tagIs(fid, 257)) {
                if (fid.le16(0) != 0) note(Partial::damaged);
                return;
            }
            const unsigned characteristics = fid.u8(18), nameLength = fid.u8(19), implementation = fid.le16(36);
            const uint64_t total = (38 + uint64_t(implementation) + nameLength + 3) & ~uint64_t{3};
            if (at + total > v.size()) {
                note(Partial::damaged);
                return;
            }
            at += total;
            if (characteristics & 0x0c) continue;   // deleted, or the parent directory
            auto name = decodeCs0(fid.sub(38 + implementation, nameLength));
            if (name.empty()) continue;
            const Address target = longAddress(fid, 20);
            const bool folder = characteristics & 2;
            if (entries_ >= limits_.entries || listing_.nodes >= archive::maxNodes) {
                note(Partial::tooMany);
                halt_ = true;
                return;
            }
            uint64_t size = 0;
            if (!folder) {
                if (const auto file = entry(target)) {
                    size = file->length;
                } else if (disc_.source().spent()) {
                    note(Partial::scanLimit);
                    halt_ = true;
                    return;
                } else {
                    note(Partial::damaged);   // the name is known, the size is not
                }
            }
            std::wstring path = frame.path.empty() ? name : frame.path + L'/' + name;
            if (!archive::add(listing_, path, folder, size)) {
                note(Partial::tooMany);
                halt_ = true;
                return;
            }
            ++entries_;
            if (!folder || !seen_.insert(key(target)).second) continue;
            if (frame.depth + 1 >= kMaxDepth) note(Partial::damaged);
            else stack_.push_back({target, std::move(path), frame.depth + 1});
        }
    }

    Disc& disc_;
    archive::Listing& listing_;
    const Limits& limits_;
    std::map<uint16_t, Partition> partitions_;
    std::vector<Map> maps_;
    Buffer lvd_;
    uint32_t lvdSequence_{};
    std::wstring label_;
    bool halt_{};
    size_t entries_{};
    std::optional<Partial> reason_;
    std::unordered_set<uint64_t> seen_;
    std::vector<Frame> stack_;
};
}

Tree readUdf(Disc& disc, archive::Listing& listing, const Limits& limits) {
    return Udf(disc, listing, limits).run();
}
}
