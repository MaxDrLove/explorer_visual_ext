#pragma once
#include "t_archive_fixtures.h"

// ISO 9660 (primary, Joliet, Rock Ridge, multi-extent, raw sectors) and UDF (File Entries and Extended File Entries,
// short/long/embedded allocation, metadata partition) image builders for the archive tests, and one small sample of
// every supported file type.
namespace tests::fx {
constexpr size_t kSector = 2048;

// ---- ISO 9660 -------------------------------------------------------------------------------------------------
struct IsoItem {
    std::string name;          // identifier on the primary volume: "README.TXT;1" for files, "DOCS" for folders
    std::wstring joliet;       // identifier on the Joliet volume (empty: the same as `name`)
    std::string rockRidge;     // Rock Ridge NM name (empty: none)
    bool directory{};
    uint32_t size{};           // file length in bytes
    unsigned parts = 1;        // directory records of a multi-extent file
    std::optional<std::string> linkTo;   // a folder record pointing at another folder's extent ("" = the root)
    std::optional<std::string> childLink;   // Rock Ridge CL: a placeholder record standing for the relocated folder at this path
    bool relocated{};          // Rock Ridge RE: the folder was moved away from the place it belongs to
    std::vector<IsoItem> kids;
};
struct IsoOptions {
    bool joliet{}, rockRidge{}, raw{};   // raw: 2352-byte MODE 1 sectors
    std::string label = "TESTDISC";
    size_t padding{};                    // zero sectors appended
};
struct IsoVolume {
    Buffer image;
    std::map<std::string, uint32_t> extents;   // folder path on the primary volume ("" = root) -> first sector
};

namespace iso {
struct Laid {
    const IsoItem* item{};
    std::string path;
    uint32_t extent{}, length{};
    std::vector<Laid> kids;
};
using Dirs = std::map<std::string, const Laid*>;

inline Laid shape(const IsoItem& item, const std::string& path) {
    Laid node{&item, path, 0, 0, {}};
    for (const auto& kid : item.kids) node.kids.push_back(shape(kid, path.empty() ? kid.name : path + '/' + kid.name));
    return node;
}
inline bool own(const Laid& kid) { return kid.item->directory && !kid.item->linkTo; }   // has a directory of its own
inline void index(const Laid& node, Dirs& dirs) {
    dirs[node.path] = &node;
    for (const auto& kid : node.kids)
        if (own(kid)) index(kid, dirs);
}
inline Buffer identifier(const IsoItem& item, bool joliet) {
    Buffer id;
    if (!joliet) {
        pushText(id, item.name);
        return id;
    }
    const std::wstring wide = item.joliet.empty() ? std::wstring(item.name.begin(), item.name.end()) : item.joliet;
    for (const wchar_t c : wide) pushBE(id, static_cast<uint16_t>(c), 2);
    return id;
}
inline Buffer record(const Buffer& id, uint32_t extent, uint32_t length, unsigned flags, const Buffer& systemUse = {}) {
    Buffer r(33, std::byte{0});
    put(r, 2, extent, 4);
    putBE(r, 6, extent, 4);
    put(r, 10, length, 4);
    putBE(r, 14, length, 4);
    r[18] = std::byte{124};   // 2024-01-01
    r[19] = r[20] = std::byte{1};
    r[25] = static_cast<std::byte>(flags);
    put(r, 28, 1, 2);
    putBE(r, 30, 1, 2);
    r[32] = static_cast<std::byte>(id.size());
    pushData(r, id);
    if (id.size() % 2 == 0) r.push_back(std::byte{0});
    pushData(r, systemUse);
    if (r.size() % 2) r.push_back(std::byte{0});
    r[0] = static_cast<std::byte>(r.size());
    return r;
}
inline Buffer nm(std::string_view name) {   // Rock Ridge alternate name
    Buffer su;
    pushText(su, "NM");
    su.push_back(static_cast<std::byte>(5 + name.size()));
    su.push_back(std::byte{1});
    su.push_back(std::byte{0});
    pushText(su, name);
    return su;
}
inline Buffer cl(uint32_t extent) {   // Rock Ridge child link
    Buffer su;
    pushText(su, "CL");
    su.push_back(std::byte{12});
    su.push_back(std::byte{1});
    su.resize(12);
    put(su, 4, extent, 4);
    putBE(su, 8, extent, 4);
    return su;
}
inline std::vector<Buffer> records(const Laid& dir, const Laid& parent, bool joliet, bool rockRidge, const Dirs& dirs) {
    std::vector<Buffer> out;
    out.push_back(record(Buffer{std::byte{0}}, dir.extent, dir.length, 2));
    out.push_back(record(Buffer{std::byte{1}}, parent.extent, parent.length, 2));
    uint32_t fake = 90000;   // files keep no data in these images
    for (const auto& kid : dir.kids) {
        const IsoItem& item = *kid.item;
        const Buffer id = identifier(item, joliet);
        Buffer su = rockRidge && !joliet && !item.rockRidge.empty() ? nm(item.rockRidge) : Buffer{};
        if (rockRidge && !joliet && item.relocated) pushText(su, std::string("RE\x04\x01", 4));
        if (rockRidge && !joliet && item.childLink) pushData(su, cl(dirs.at(*item.childLink)->extent));
        if (item.directory) {
            const Laid* target = item.linkTo ? dirs.at(*item.linkTo) : &kid;
            out.push_back(record(id, target->extent, target->length, 2, su));
            continue;
        }
        const unsigned parts = std::max(item.parts, 1u);
        for (unsigned part = 0; part < parts; ++part) {
            const uint32_t share = item.size / parts;
            out.push_back(record(id, fake += 1000, part + 1 == parts ? item.size - share * (parts - 1) : share,
                                 part + 1 < parts ? 0x80 : 0, su));
        }
    }
    return out;
}
// Records never cross a sector: what does not fit moves to the next one.
inline Buffer pack(const std::vector<Buffer>& list) {
    Buffer out;
    for (const auto& r : list) {
        if (out.size() % kSector + r.size() > kSector) out.resize((out.size() / kSector + 1) * kSector);
        pushData(out, r);
    }
    out.resize(std::max<size_t>(kSector, (out.size() + kSector - 1) / kSector * kSector));
    return out;
}
inline void measure(Laid& node, const Laid& parent, bool joliet, bool rr, const Dirs& dirs) {
    node.length = static_cast<uint32_t>(pack(records(node, parent, joliet, rr, dirs)).size());
    for (auto& kid : node.kids)
        if (own(kid)) measure(kid, node, joliet, rr, dirs);
}
inline void assign(Laid& node, uint32_t& next) {
    node.extent = next;
    next += node.length / kSector;
    for (auto& kid : node.kids)
        if (own(kid)) assign(kid, next);
}
inline void emit(const Laid& node, const Laid& parent, bool joliet, bool rr, const Dirs& dirs, Buffer& image) {
    const auto data = pack(records(node, parent, joliet, rr, dirs));
    CHECK(data.size() == node.length);
    const size_t at = size_t(node.extent) * kSector;
    if (image.size() < at + data.size()) image.resize(at + data.size());
    std::ranges::copy(data, image.begin() + static_cast<ptrdiff_t>(at));
    for (const auto& kid : node.kids)
        if (own(kid)) emit(kid, node, joliet, rr, dirs, image);
}
inline void place(Laid& root, bool joliet, bool rr, uint32_t& next, Buffer& image) {
    Dirs dirs;
    index(root, dirs);
    measure(root, root, joliet, rr, dirs);
    assign(root, next);
    emit(root, root, joliet, rr, dirs, image);
}
inline Buffer descriptor(unsigned type, const Laid& root, size_t sectors, std::string_view label, bool joliet) {
    Buffer d(kSector, std::byte{0});
    d[0] = static_cast<std::byte>(type);
    std::memcpy(d.data() + 1, "CD001", 5);
    d[6] = std::byte{1};
    if (joliet) {
        for (size_t i = 0; i < 16; ++i)   // 32 bytes of UCS-2BE
            putBE(d, 40 + 2 * i, i < label.size() ? static_cast<unsigned char>(label[i]) : ' ', 2);
        std::memcpy(d.data() + 88, "%/E", 3);
    } else {
        std::fill(d.begin() + 8, d.begin() + 72, std::byte{' '});
        std::memcpy(d.data() + 40, label.data(), std::min<size_t>(label.size(), 32));
    }
    put(d, 80, sectors, 4);
    putBE(d, 84, sectors, 4);
    put(d, 120, 1, 2);
    putBE(d, 122, 1, 2);
    put(d, 124, 1, 2);
    putBE(d, 126, 1, 2);
    put(d, 128, kSector, 2);
    putBE(d, 130, kSector, 2);
    const auto rootRecord = record(Buffer{std::byte{0}}, root.extent, root.length, 2);
    std::ranges::copy(rootRecord, d.begin() + 156);
    d[881] = std::byte{1};
    return d;
}
inline Buffer rawSectors(const Buffer& cooked) {
    Buffer raw;
    for (size_t i = 0; i * kSector < cooked.size(); ++i) {
        Buffer sector(2352, std::byte{0});
        for (size_t k = 1; k <= 10; ++k) sector[k] = std::byte{0xff};
        const size_t frame = i + 150;
        const auto bcd = [](size_t v) { return static_cast<std::byte>(v / 10 * 16 + v % 10); };
        sector[12] = bcd(frame / 75 / 60);
        sector[13] = bcd(frame / 75 % 60);
        sector[14] = bcd(frame % 75);
        sector[15] = std::byte{1};
        std::copy_n(cooked.begin() + static_cast<ptrdiff_t>(i * kSector), kSector, sector.begin() + 16);
        pushData(raw, sector);
    }
    return raw;
}
}

inline IsoVolume isoImage(const IsoItem& root, const IsoOptions& options = {}) {
    using namespace iso;
    Buffer image(24 * kSector);
    uint32_t next = 24;
    Laid primary = shape(root, {});
    place(primary, false, options.rockRidge, next, image);
    Laid wide = shape(root, {});
    if (options.joliet) place(wide, true, false, next, image);
    const size_t sectors = std::max<size_t>(next, image.size() / kSector) + options.padding;
    image.resize(sectors * kSector);
    const auto write = [&](size_t sector, const Buffer& block) {
        std::ranges::copy(block, image.begin() + static_cast<ptrdiff_t>(sector * kSector));
    };
    write(16, descriptor(1, primary, sectors, options.label, false));
    size_t end = 17;
    if (options.joliet) write(end++, descriptor(2, wide, sectors, options.label, true));
    Buffer terminator(kSector, std::byte{0});
    terminator[0] = std::byte{255};
    std::memcpy(terminator.data() + 1, "CD001", 5);
    terminator[6] = std::byte{1};
    write(end, terminator);
    IsoVolume volume;
    Dirs dirs;
    index(primary, dirs);
    for (const auto& [path, laid] : dirs) volume.extents[path] = laid->extent;
    volume.image = options.raw ? rawSectors(image) : std::move(image);
    return volume;
}

// A folder tree that exercises names, depth and sizes: README, docs/{guide.txt, img/logo.png}, src/main.c.
inline IsoItem sampleIso() {
    return {.directory = true,
            .kids = {{.name = "README.TXT;1", .joliet = L"Read Me.txt", .rockRidge = "Read Me.txt", .size = 1536},
                     {.name = "DOCS", .joliet = L"docs", .rockRidge = "docs", .directory = true,
                      .kids = {{.name = "GUIDE.TXT;1", .joliet = L"guide.txt", .rockRidge = "guide.txt", .size = 100},
                               {.name = "IMG", .joliet = L"img", .rockRidge = "img", .directory = true,
                                .kids = {{.name = "LOGO.PNG;1", .joliet = L"logo.png", .rockRidge = "logo.png",
                                          .size = 2048}}}}},
                     {.name = "SRC", .joliet = L"src", .rockRidge = "src", .directory = true,
                      .kids = {{.name = "MAIN.C;1", .joliet = L"main.c", .rockRidge = "main.c", .size = 531}}}}};
}

// ---- UDF ------------------------------------------------------------------------------------------------------
struct UdfItem {
    std::string name;
    std::wstring wide;     // explicit UTF-16 name (empty: `name` widened)
    bool directory{};
    uint64_t size{};
    bool loop{};           // a folder entry whose identifier points back at the root folder
    std::vector<UdfItem> kids;
};
enum class UdfData { shortAd, longAd, embedded };
struct UdfOptions {
    UdfData data = UdfData::shortAd;   // how folder contents (and small files) are recorded
    bool extended{};                   // Extended File Entries (tag 266)
    bool metadata{};                   // UDF 2.50 metadata partition
    bool wideNames{};                  // 16-bit OSTA names even for ASCII
    unsigned revision = 0x0201;
    std::string label = "UDFDISC";
    const Buffer* iso{};               // an ISO 9660 image to bridge: its descriptors stay at sector 16
    size_t vrs = 16;                   // sector of the BEA01 volume recognition descriptor
    uint32_t partitionStart = 264;
};
struct UdfVolume {
    Buffer image;
    std::vector<Region> regions;       // where the structures live, for the fuzz tests
};

namespace udf {
struct Placed {
    const UdfItem* item{};
    uint32_t icb{}, content{}, blocks{};
    uint64_t fidBytes{};
    std::vector<Placed> kids;
};
inline Placed shape(const UdfItem& item) {
    Placed node{&item, 0, 0, 0, 0, {}};
    for (const auto& kid : item.kids) node.kids.push_back(shape(kid));
    return node;
}
inline void tag(Buffer& b, unsigned id) {
    put(b, 0, id, 2);
    put(b, 2, 3, 2);   // descriptor version
}
inline void seal(Buffer& b) {   // tag checksum: byte sum of the 16-byte tag, byte 4 excluded
    unsigned sum = 0;
    for (size_t i = 0; i < 16; ++i)
        if (i != 4) sum += std::to_integer<unsigned>(b[i]);
    b[4] = static_cast<std::byte>(sum & 255);
}
inline Buffer descriptor(unsigned id) {
    Buffer b(kSector, std::byte{0});
    tag(b, id);
    return b;
}
inline Buffer cs0(const UdfItem& item, bool wide) {
    const std::wstring name = item.wide.empty() ? std::wstring(item.name.begin(), item.name.end()) : item.wide;
    const bool sixteen = wide || std::ranges::any_of(name, [](wchar_t c) { return c > 0xff; });
    Buffer out{static_cast<std::byte>(sixteen ? 16 : 8)};
    for (const wchar_t c : name) {
        if (sixteen) pushBE(out, static_cast<uint16_t>(c), 2);
        else out.push_back(static_cast<std::byte>(c));
    }
    return out;
}
inline Buffer dstring(std::string_view text, size_t size) {
    Buffer out(size, std::byte{0});
    out[0] = std::byte{8};
    std::memcpy(out.data() + 1, text.data(), std::min(text.size(), size - 2));
    out[size - 1] = static_cast<std::byte>(std::min(text.size(), size - 2) + 1);
    return out;
}
inline Buffer fid(const Buffer& name, unsigned characteristics, uint32_t block, unsigned partition) {
    Buffer f(38, std::byte{0});
    tag(f, 257);
    put(f, 16, 1, 2);
    f[18] = static_cast<std::byte>(characteristics);
    f[19] = static_cast<std::byte>(name.size());
    put(f, 20, kSector, 4);
    put(f, 24, block, 4);
    put(f, 28, partition, 2);
    pushData(f, name);
    f.resize((f.size() + 3) & ~size_t{3});
    seal(f);
    return f;
}
inline Buffer fids(const Placed& dir, const Placed& parent, bool wide, unsigned partition) {
    Buffer out = fid({}, 0x0a, parent.icb, partition);   // the parent folder comes first
    for (const auto& kid : dir.kids) {
        const uint32_t target = kid.item->loop ? 1u : kid.icb;   // the root folder's ICB is always block 1
        pushData(out, fid(cs0(*kid.item, wide), kid.item->directory ? 2 : 0, target, partition));
    }
    return out;
}
inline void place(Placed& node, uint32_t& next, bool wide, UdfData data) {
    node.icb = next++;
    if (node.item->directory) {
        node.fidBytes = fids(node, node, wide, 0).size();
        if (data != UdfData::embedded) {
            node.blocks = static_cast<uint32_t>((node.fidBytes + kSector - 1) / kSector);
            node.content = next;
            next += node.blocks;
        }
    }
    for (auto& kid : node.kids) place(kid, next, wide, data);
}
inline Buffer entry(const Placed& node, const UdfOptions& o, unsigned partition, const Buffer& fidData) {
    const bool directory = node.item->directory;
    Buffer e(o.extended ? 216 : 176, std::byte{0});
    tag(e, o.extended ? 266 : 261);
    put(e, 20, 4, 2);   // ICB strategy
    put(e, 24, 1, 2);
    e[27] = static_cast<std::byte>(directory ? 4 : 5);
    put(e, 34, o.data == UdfData::shortAd ? 0 : o.data == UdfData::longAd ? 1 : 3, 2);
    put(e, 48, 1, 2);
    const uint64_t length = directory ? node.fidBytes : node.item->size;
    put(e, 56, length, 8);
    Buffer ads;
    const auto extent = [&](uint64_t bytes, uint32_t block) {
        push(ads, bytes, 4);
        push(ads, block, 4);
        if (o.data == UdfData::longAd) {
            push(ads, partition, 2);
            ads.resize(ads.size() + 6);
        }
    };
    if (o.data == UdfData::embedded) {
        ads = directory ? fidData : Buffer(static_cast<size_t>(length), std::byte{0x5a});
    } else if (directory) {
        extent(node.fidBytes, node.content);
    } else {
        uint32_t where = 50000;   // file data is never read
        for (uint64_t left = length; left > 0;) {
            const uint64_t part = std::min<uint64_t>(left, 0x3ffff800);
            extent(part, where);
            where += static_cast<uint32_t>((part + kSector - 1) / kSector);
            left -= part;
        }
    }
    put(e, o.extended ? 212 : 172, ads.size(), 4);
    pushData(e, ads);
    CHECK(e.size() <= kSector);
    seal(e);
    e.resize(kSector);
    return e;
}
}

inline UdfVolume udfImage(const UdfItem& rootItem, const UdfOptions& o = {}) {
    using namespace udf;
    udf::Placed root = udf::shape(rootItem);
    uint32_t next = 1;   // block 0 holds the file set descriptor
    place(root, next, o.wideNames, o.data);
    const uint32_t blocks = next;
    const unsigned partition = o.metadata ? 1 : 0;
    const uint32_t base = o.metadata ? 1 : 0;   // the metadata file entry takes block 0 of the physical partition
    const size_t total = std::max<size_t>(size_t(o.partitionStart) + base + blocks, 261);
    Buffer image(total * kSector);
    if (o.iso) {
        CHECK(o.iso->size() <= size_t(o.partitionStart) * kSector);
        std::ranges::copy(*o.iso, image.begin());
    }
    const auto write = [&](size_t sector, const Buffer& data) {
        CHECK((sector * kSector) + data.size() <= image.size());
        std::ranges::copy(data, image.begin() + static_cast<ptrdiff_t>(sector * kSector));
    };
    const auto physical = [&](uint32_t block) { return size_t(o.partitionStart) + base + block; };

    size_t recognition = o.vrs;
    for (const std::string_view id : {"BEA01", o.revision >= 0x200 ? "NSR03" : "NSR02", "TEA01"}) {
        Buffer sector(kSector, std::byte{0});
        std::memcpy(sector.data() + 1, id.data(), 5);
        sector[6] = std::byte{1};
        write(recognition++, sector);
    }

    auto anchor = descriptor(2);
    put(anchor, 16, 4 * kSector, 4);   // main volume descriptor sequence: 4 sectors at 257
    put(anchor, 20, 257, 4);
    put(anchor, 24, 4 * kSector, 4);   // the reserve sequence is the same
    put(anchor, 28, 257, 4);
    seal(anchor);
    write(256, anchor);

    auto primary = descriptor(1);
    put(primary, 16, 1, 4);
    std::ranges::copy(dstring(o.label, 32), primary.begin() + 24);
    seal(primary);
    write(257, primary);

    auto partitionDescriptor = descriptor(5);
    put(partitionDescriptor, 16, 2, 4);
    put(partitionDescriptor, 20, 1, 2);
    put(partitionDescriptor, 22, 0, 2);
    put(partitionDescriptor, 188, o.partitionStart, 4);
    put(partitionDescriptor, 192, base + blocks, 4);
    seal(partitionDescriptor);
    write(258, partitionDescriptor);

    auto volume = descriptor(6);
    put(volume, 16, 3, 4);
    std::ranges::copy(dstring(o.label, 128), volume.begin() + 84);
    put(volume, 212, kSector, 4);
    std::memcpy(volume.data() + 217, "*OSTA UDF Compliant", 19);
    put(volume, 240, o.revision, 2);
    put(volume, 248, kSector, 4);   // file set descriptor: block 0 of the logical volume
    put(volume, 252, 0, 4);
    put(volume, 256, partition, 2);
    Buffer maps;
    push(maps, 1, 1);   // type 1: the physical partition
    push(maps, 6, 1);
    push(maps, 1, 2);
    push(maps, 0, 2);
    if (o.metadata) {
        Buffer map(64, std::byte{0});
        map[0] = std::byte{2};
        map[1] = std::byte{64};
        std::memcpy(map.data() + 5, "*UDF Metadata Partition", 23);
        put(map, 36, 1, 2);
        put(map, 38, 0, 2);
        put(map, 40, 0, 4);             // metadata file: block 0 of the physical partition
        put(map, 44, 0xffffffff, 4);    // no mirror
        put(map, 48, 0xffffffff, 4);    // no bitmap
        put(map, 52, 1, 4);
        pushData(maps, map);
    }
    put(volume, 264, maps.size(), 4);
    put(volume, 268, o.metadata ? 2 : 1, 4);
    std::ranges::copy(maps, volume.begin() + 440);
    seal(volume);
    write(259, volume);

    auto terminator = descriptor(8);
    put(terminator, 16, 4, 4);
    seal(terminator);
    write(260, terminator);

    auto fileSet = descriptor(256);
    put(fileSet, 400, kSector, 4);   // root folder ICB
    put(fileSet, 404, root.icb, 4);
    put(fileSet, 408, partition, 2);
    seal(fileSet);
    write(physical(0), fileSet);

    if (o.metadata) {
        Buffer file(176, std::byte{0});
        tag(file, 261);
        put(file, 20, 4, 2);
        put(file, 24, 1, 2);
        file[27] = std::byte{250};   // metadata file
        put(file, 48, 1, 2);
        put(file, 56, uint64_t(blocks) * kSector, 8);
        put(file, 172, 8, 4);
        push(file, uint64_t(blocks) * kSector, 4);   // one short allocation descriptor over the structure blocks
        push(file, 1, 4);
        seal(file);
        file.resize(kSector);
        write(o.partitionStart, file);
    }

    const std::function<void(const Placed&, const Placed&)> emit = [&](const Placed& node, const Placed& parent) {
        Buffer contents;
        if (node.item->directory) contents = fids(node, parent, o.wideNames, partition);
        write(physical(node.icb), entry(node, o, partition, contents));
        if (node.item->directory && o.data != UdfData::embedded) {
            CHECK(contents.size() == node.fidBytes);
            write(physical(node.content), contents);
        }
        for (const auto& kid : node.kids) emit(kid, node);
    };
    emit(root, root);
    return {std::move(image),
            {{256 * kSector, 261 * kSector},
             {size_t(o.partitionStart) * kSector, (size_t(o.partitionStart) + std::min<size_t>(base + blocks, 8)) * kSector}}};
}

inline UdfItem sampleUdf() {
    return {.directory = true,
            .kids = {{.name = "README.TXT", .size = 1536},
                     {.name = "docs", .directory = true,
                      .kids = {{.name = "guide.txt", .size = 100},
                               {.name = "img", .directory = true, .kids = {{.name = "logo.png", .size = 2048}}}}},
                     {.name = "src", .directory = true, .kids = {{.name = "main.c", .size = 531}}}}};
}

// ---- One sample of every supported file type ------------------------------------------------------------------
struct Sample {
    std::string ext;
    Buffer data;
    std::vector<Region> regions;   // header areas worth damaging
};
inline std::vector<Sample> samples() {
    const auto tarFile = tarArchive({{"docs/", "", '5'}, {"docs/readme.txt", "hello"}, {"src/main.cpp", "int main(){}"},
                                     {"logo.png", std::string(100, 'p')}});
    const auto cabFile = cabinet({{"docs\\readme.txt", 5, 0}, {"docs\\img\\a.png", 1000, 0}, {"src\\main.cpp", 531, 1}});
    const auto lzhFile = lzhArchive({lzhEntry({.name = "readme.txt", .dir = "docs", .level = 1}),
                                     lzhEntry({.name = "main.cpp", .dir = "src", .level = 2}),
                                     lzhEntry({.name = "top.txt", .level = 0}),
                                     lzhEntry({.name = "empty", .level = 2, .directory = true})});
    const auto zipFile = packZip({{"docs/readme.txt", "hello"}, {"docs/img/a.png", std::string(1000, 'p')},
                                  {"src/main.cpp", "int main(){}"}, {"empty/", ""}});
    const auto disc = isoImage(sampleIso(), {.joliet = true});
    const auto udfDisc = udfImage(sampleUdf());
    return {{".zip", zipFile, {{0, 64}, {zipFile.size() - 200, zipFile.size()}}},
            {".jar", zipFile, {{0, 64}, {zipFile.size() - 200, zipFile.size()}}},
            {".tar", tarFile, {{0, 1024}}},
            {".tgz", gzMember(tarFile, {.name = "x.tar", .mtime = 1700000000}), {{0, 64}}},
            {".gz", gzMember(tarFile), {{0, 64}}},
            {".cab", cabFile, {{0, 160}}},
            {".iso", disc.image, {{16 * kSector, 19 * kSector}, {24 * kSector, 27 * kSector}}},
            {".iso", udfDisc.image, udfDisc.regions},
            {".lzh", lzhFile, {{0, 160}}},
            {".lha", lzhFile, {{0, 160}}}};
}
}
