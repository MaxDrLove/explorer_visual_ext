#include "harness.h"
#include "asset_font.h"
#include "asset_specimen.h"
#include "t_asset_data.h"
#include <filesystem>
#include <fstream>
#include <optional>

// Web fonts (.woff, .woff2): the rebuilt sfnt, the reference WOFF2 decoder behind its guards, name-table decoding,
// DirectWrite specimens and hostile containers. The fixtures are generated offline (see t_asset_data.h).
namespace {
using namespace tests;
using namespace eve;
using namespace std::literals;

constexpr uint32_t trueType = 0x00010000;

// ---- Fixtures ---------------------------------------------------------------------------------------------------
Buffer fixture(std::string_view base64) { return take(base64Decode(base64, 4 * MiB)); }
const Buffer& sansWoff() { static const Buffer data = fixture(tests::assetdata::woffBase64); return data; }
const Buffer& sansWoff2() { static const Buffer data = fixture(tests::assetdata::woff2Base64); return data; }
const Buffer& cffWoff() { static const Buffer data = fixture(tests::assetdata::cffWoffBase64); return data; }
const Buffer& symbolWoff() { static const Buffer data = fixture(tests::assetdata::symbolWoffBase64); return data; }
const Buffer& brotliBomb() { static const Buffer data = fixture(tests::assetdata::brotliBombBase64); return data; }

// ---- Binary helpers ---------------------------------------------------------------------------------------------
uint32_t fourcc(std::string_view s) {
    CHECK(s.size() == 4);
    uint32_t v = 0;
    for (const char c : s) v = v << 8 | static_cast<unsigned char>(c);
    return v;
}
uint32_t be(Bytes b, size_t at, size_t n) {
    CHECK(at + n <= b.size());
    uint32_t v = 0;
    for (size_t i = 0; i < n; ++i) v = v << 8 | std::to_integer<uint32_t>(b[at + i]);
    return v;
}
size_t pad4(size_t n) { return (n + 3) & ~size_t(3); }

struct Be {
    Buffer data;
    Be& u16(unsigned v) { data.push_back(static_cast<std::byte>(v >> 8 & 255)); data.push_back(static_cast<std::byte>(v & 255)); return *this; }
    Be& u32(uint32_t v) { return u16(v >> 16).u16(v & 0xffff); }
    Be& raw(const Buffer& b) { data.insert(data.end(), b.begin(), b.end()); return *this; }
};
Buffer utf16be(std::u16string_view s) {
    Be out;
    for (const char16_t c : s) out.u16(c);
    return std::move(out.data);
}

Buffer deflated(Bytes data) {
    mz_ulong size = mz_compressBound(static_cast<mz_ulong>(data.size()));
    Buffer out(size);
    CHECK(mz_compress2(reinterpret_cast<unsigned char*>(out.data()), &size, reinterpret_cast<const unsigned char*>(data.data()),
                       static_cast<mz_ulong>(data.size()), MZ_BEST_SPEED) == MZ_OK);
    out.resize(size);
    return out;
}
Buffer inflated(Bytes packed, size_t original) {
    Buffer out(original);
    mz_ulong size = static_cast<mz_ulong>(original);
    CHECK(mz_uncompress(reinterpret_cast<unsigned char*>(out.data()), &size, reinterpret_cast<const unsigned char*>(packed.data()),
                        static_cast<mz_ulong>(packed.size())) == MZ_OK);
    CHECK(size == original);
    return out;
}

// One sfnt table, as read from a WOFF or an sfnt image, or as given to the builders below.
struct Table {
    uint32_t tag{};
    Buffer data;
    uint32_t checksum{};
    uint32_t offset{};   // position inside an sfnt image that was read
    bool stored{};       // kept uncompressed inside a WOFF
};
const Table* tableWith(const std::vector<Table>& tables, uint32_t tag) {
    for (const auto& t : tables) if (t.tag == tag) return &t;
    return nullptr;
}

std::vector<Table> tablesOfSfnt(Bytes sfnt) {
    CHECK(sfnt.size() >= 12);
    const auto count = be(sfnt, 4, 2);
    CHECK(sfnt.size() >= 12 + 16 * size_t(count));
    std::vector<Table> tables;
    for (size_t i = 0; i < count; ++i) {
        const size_t at = 12 + 16 * i;
        const auto offset = be(sfnt, at + 8, 4), length = be(sfnt, at + 12, 4);
        CHECK(size_t(offset) + length <= sfnt.size());
        tables.push_back({be(sfnt, at, 4), Buffer(sfnt.begin() + offset, sfnt.begin() + offset + length), be(sfnt, at + 4, 4), offset});
    }
    return tables;
}
// An independent reader of the WOFF 1.0 directory (the production code is not used to judge itself).
std::vector<Table> tablesOfWoff(Bytes file) {
    CHECK(be(file, 0, 4) == fourcc("wOFF"));
    std::vector<Table> tables;
    for (size_t i = 0; i < be(file, 12, 2); ++i) {
        const size_t at = 44 + 20 * i;
        const auto offset = be(file, at + 4, 4), packed = be(file, at + 8, 4), original = be(file, at + 12, 4);
        CHECK(size_t(offset) + packed <= file.size());
        const auto payload = file.subspan(offset, packed);
        Table table{be(file, at, 4), packed == original ? Buffer(payload.begin(), payload.end()) : inflated(payload, original),
                    be(file, at + 16, 4)};
        table.stored = packed == original;
        tables.push_back(std::move(table));
    }
    return tables;
}

struct WoffOptions {
    uint32_t flavor = trueType;
    Bytes meta{};   // extended-metadata XML, compressed by the builder
};
// A WOFF 1.0 file: directory in the order given, tables 4-byte aligned, consistent sizes.
Buffer makeWoff(const std::vector<Table>& tables, const WoffOptions& options = {}) {
    const size_t count = tables.size();
    Buffer file(44 + 20 * count);
    size_t sfnt = 12 + 16 * count;
    for (size_t i = 0; i < count; ++i) {
        const auto& t = tables[i];
        auto packed = t.stored || t.data.empty() ? t.data : deflated(t.data);
        if (packed.size() >= t.data.size()) packed = t.data;
        const size_t at = 44 + 20 * i;
        putBE(file, at, t.tag);
        putBE(file, at + 4, file.size());
        putBE(file, at + 8, packed.size());
        putBE(file, at + 12, t.data.size());
        putBE(file, at + 16, t.checksum);
        file.insert(file.end(), packed.begin(), packed.end());
        file.resize(pad4(file.size()));
        sfnt += pad4(t.data.size());
    }
    size_t metaOffset = 0, metaLength = 0;
    if (!options.meta.empty()) {
        const auto packed = deflated(options.meta);
        metaOffset = file.size();
        metaLength = packed.size();
        file.insert(file.end(), packed.begin(), packed.end());
        file.resize(pad4(file.size()));
    }
    putBE(file, 0, fourcc("wOFF"));
    putBE(file, 4, options.flavor);
    putBE(file, 8, file.size());
    putBE(file, 12, count, 2);
    putBE(file, 16, sfnt);
    putBE(file, 20, 1, 2);
    putBE(file, 22, 7, 2);
    putBE(file, 24, metaOffset);
    putBE(file, 28, metaLength);
    putBE(file, 32, options.meta.size());
    return file;
}
// Directory sorted by tag, tables 4-byte aligned; `base` is where the image starts inside a collection.
Buffer makeSfnt(std::vector<Table> tables, size_t base = 0, uint32_t flavor = trueType) {
    std::ranges::sort(tables, {}, &Table::tag);
    const size_t count = tables.size();
    Buffer out(12 + 16 * count);
    size_t offset = out.size() + base;
    unsigned power = 0;
    while ((2u << power) <= count) ++power;
    putBE(out, 0, flavor);
    putBE(out, 4, count, 2);
    putBE(out, 6, 16u << power, 2);
    putBE(out, 8, power, 2);
    putBE(out, 10, count * 16 - (16u << power), 2);
    for (size_t i = 0; i < count; ++i) {
        const size_t at = 12 + 16 * i;
        putBE(out, at, tables[i].tag);
        putBE(out, at + 4, tables[i].checksum);
        putBE(out, at + 8, offset);
        putBE(out, at + 12, tables[i].data.size());
        offset += pad4(tables[i].data.size());
    }
    for (const auto& t : tables) {
        out.insert(out.end(), t.data.begin(), t.data.end());
        out.resize(pad4(out.size()));
    }
    return out;
}
uint32_t checksum(Bytes data) {
    uint32_t sum = 0;
    for (size_t i = 0; i < data.size(); i += 4) {
        uint32_t word = 0;
        for (size_t j = 0; j < 4; ++j) word = word << 8 | (i + j < data.size() ? std::to_integer<uint32_t>(data[i + j]) : 0);
        sum += word;
    }
    return sum;
}
// Structural invariants of every image the decoders hand out: a sorted directory and aligned tables that stay inside the
// image without overlapping (the order of the data itself is free: the WOFF2 decoder writes glyf and loca first).
void wellFormed(Bytes sfnt) {
    const auto tables = tablesOfSfnt(sfnt);
    const size_t first = 12 + 16 * tables.size();
    std::vector<std::pair<size_t, size_t>> spans;
    for (size_t i = 0; i < tables.size(); ++i) {
        if (i) CHECK(tables[i - 1].tag <= tables[i].tag);
        CHECK(tables[i].offset % 4 == 0 && tables[i].offset >= first);
        spans.emplace_back(tables[i].offset, tables[i].offset + pad4(tables[i].data.size()));
    }
    std::ranges::sort(spans);
    for (size_t i = 1; i < spans.size(); ++i) CHECK(spans[i - 1].second <= spans[i].first);
    CHECK(spans.empty() || spans.back().second <= sfnt.size() + 3);
}

// Glyph boundaries inside glyf, from the loca table (short or long format, as head declares).
std::vector<size_t> glyphStarts(const std::vector<Table>& tables) {
    const auto* head = tableWith(tables, fourcc("head"));
    const auto* loca = tableWith(tables, fourcc("loca"));
    CHECK(head && loca && head->data.size() >= 52);
    const size_t width = be(head->data, 50, 2) ? 4 : 2;
    std::vector<size_t> starts;
    for (size_t at = 0; at + width <= loca->data.size(); at += width)
        starts.push_back(width == 4 ? be(loca->data, at, 4) : size_t(be(loca->data, at, 2)) * 2);
    return starts;
}

// One glyph of a glyf table in a representation that does not depend on how flags and coordinates were packed.
struct Outline {
    std::vector<int> bounds, ends;
    Buffer instructions, composite;   // composite glyphs are compared byte for byte, padding aside
    std::vector<std::array<int, 3>> points;   // x, y, on-curve
    bool operator==(const Outline&) const = default;
};
Outline outlineOf(Bytes glyph) {
    Outline o;
    if (glyph.empty()) return o;
    CHECK(glyph.size() >= 10);
    size_t at = 0;
    const auto u8 = [&] {
        CHECK(at < glyph.size());
        return std::to_integer<unsigned>(glyph[at++]);
    };
    const auto s16 = [&] {
        CHECK(at + 2 <= glyph.size());
        const int value = static_cast<int16_t>(be(glyph, at, 2));
        at += 2;
        return value;
    };
    const int contours = s16();
    if (contours < 0) {
        o.composite.assign(glyph.begin(), glyph.end());
        while (!o.composite.empty() && o.composite.back() == std::byte{0}) o.composite.pop_back();
        return o;
    }
    for (int i = 0; i < 4; ++i) o.bounds.push_back(s16());
    for (int i = 0; i < contours; ++i) o.ends.push_back(s16());
    const size_t count = contours ? size_t(o.ends.back()) + 1 : 0;
    const size_t length = static_cast<uint16_t>(s16());
    CHECK(at + length <= glyph.size());
    o.instructions.assign(glyph.begin() + at, glyph.begin() + at + length);
    at += length;
    std::vector<unsigned> flags;
    while (flags.size() < count) {
        const unsigned flag = u8();
        flags.push_back(flag);
        for (unsigned repeat = flag & 8 ? u8() : 0; repeat; --repeat) flags.push_back(flag);
    }
    CHECK(flags.size() == count);
    std::vector<int> xs, ys;
    int x = 0, y = 0;
    for (const unsigned flag : flags) {
        if (flag & 2) x += (flag & 16 ? 1 : -1) * static_cast<int>(u8());
        else if (!(flag & 16)) x += s16();
        xs.push_back(x);
    }
    for (const unsigned flag : flags) {
        if (flag & 4) y += (flag & 32 ? 1 : -1) * static_cast<int>(u8());
        else if (!(flag & 32)) y += s16();
        ys.push_back(y);
    }
    for (size_t i = 0; i < count; ++i) o.points.push_back({xs[i], ys[i], static_cast<int>(flags[i] & 1)});
    return o;
}

std::vector<Table> sampleTables() {
    return {{fourcc("cmap"), Buffer(200, std::byte{'c'})}, {fourcc("head"), Buffer(54, std::byte{'h'})},
            {fourcc("maxp"), Buffer(32, std::byte{'m'})}, {fourcc("name"), Buffer(100, std::byte{'n'})}};
}

// WOFF2: header, table directory entries and the compressed payload, in the layout of the specification.
Buffer base128(uint32_t value) {
    std::vector<unsigned> groups;
    do {
        groups.push_back(value & 0x7f);
        value >>= 7;
    } while (value);
    Buffer out;
    for (size_t i = groups.size(); i-- > 0;) out.push_back(static_cast<std::byte>(groups[i] | (i ? 0x80 : 0)));
    return out;
}
Buffer directoryEntry(unsigned flags, uint32_t length, std::optional<uint32_t> transformed = {}) {
    Buffer out{static_cast<std::byte>(flags)};
    for (const auto value : {std::optional(length), transformed}) {
        if (!value) continue;
        const auto encoded = base128(*value);
        out.insert(out.end(), encoded.begin(), encoded.end());
    }
    return out;
}
Buffer makeWoff2(unsigned count, const Buffer& directory, const Buffer& payload = {}, uint32_t flavor = trueType) {
    Buffer file(48);
    file.insert(file.end(), directory.begin(), directory.end());
    file.insert(file.end(), payload.begin(), payload.end());
    file.resize(pad4(file.size()));
    putBE(file, 0, fourcc("wOF2"));
    putBE(file, 4, flavor);
    putBE(file, 8, file.size());
    putBE(file, 12, count, 2);
    putBE(file, 16, 0x1000);
    putBE(file, 20, payload.size());
    putBE(file, 24, 1, 2);
    return file;
}

// ---- Harness helpers --------------------------------------------------------------------------------------------
std::wstring detail(const Properties& properties, std::wstring_view label) {
    for (const auto& [name, value] : properties.details)
        if (name == label) return value;
    return L"<missing>";
}
Properties propertiesOf(std::string ext, const Buffer& data, bool french = false) {
    const auto doc = french ? openFrench(std::move(ext), data) : openEnglish(std::move(ext), data);
    return take(doc.handler->read_properties(doc));
}
Bitmap thumb(const Document& doc, UINT side) { return take(doc.handler->render_thumbnail(doc, side)); }
Bitmap preview(const Document& doc, UINT side) { return take(doc.handler->render_preview(doc, side)); }
bool identical(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height && std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}
// Pixels of the rectangle [x0,x1) x [y0,y1) that differ clearly from the page background (read in the bottom-left corner).
size_t inkIn(const Bitmap& image, UINT x0, UINT y0, UINT x1, UINT y1) {
    const auto background = pixel(image, 1, image.height - 2);
    size_t n = 0;
    for (UINT y = y0; y < std::min(y1, image.height); ++y)
        for (UINT x = x0; x < std::min(x1, image.width); ++x) {
            const auto p = pixel(image, x, y);
            int delta = 0;
            for (size_t c = 0; c < 3; ++c) delta = std::max(delta, std::abs(int(p[c]) - int(background[c])));
            n += delta > 40;
        }
    return n;
}
void translated(std::string_view message) {
    const auto french = take(Language::parse("fr"));
    const auto key = widen(message);
    CHECK(french.text(key) != key);
}

struct Hostile {
    std::string name;
    Buffer file;
    std::string message;
    HRESULT hr = WINCODEC_ERR_BADIMAGE;
};
// Every hostile file must be refused with the documented message and HRESULT, quickly, by the decoder and by the handler.
void expectRefused(const std::vector<Hostile>& list) {
    for (const auto& h : list) {
        const auto start = std::chrono::steady_clock::now();
        const auto result = asset::loadWebFont(h.file, L"en");
        const auto elapsed = std::chrono::steady_clock::now() - start;
        if (result || result.error().message != h.message || result.error().hr != h.hr)
            throw std::runtime_error("hostile case '" + h.name + "': " + (result ? std::string("accepted") : result.error().message));
        CHECK(elapsed < std::chrono::seconds(2));
        auto doc = HandlerRegistry{}.open(".woff", take(IByteStream::fromMemory(h.file)));
        CHECK(doc);   // the probe only reads the signature; the structure is judged when the font is read
        const auto properties = doc->handler->read_properties(*doc);
        CHECK(!properties && properties.error().message == h.message);
        CHECK(!doc->handler->render_thumbnail(*doc, 64) && !doc->handler->render_preview(*doc, 64));
    }
}

std::vector<Hostile> hostileWoff() {
    const auto base = makeWoff(sampleTables());
    const auto entry = [](size_t i) { return 44 + 20 * i; };
    std::vector<Hostile> list;
    const auto add = [&](std::string name, auto&& damage, std::string message, HRESULT hr = WINCODEC_ERR_BADIMAGE) {
        auto file = base;
        damage(file);
        list.push_back({std::move(name), std::move(file), std::move(message), hr});
    };
    add("total size lies low", [](Buffer& f) { putBE(f, 16, 100); }, "WOFF sizes are inconsistent", E_INVALIDARG);
    add("total size is zero", [](Buffer& f) { putBE(f, 16, 0); }, "WOFF sizes are inconsistent", E_INVALIDARG);
    add("length beyond the file", [](Buffer& f) { putBE(f, 8, f.size() + 1); }, "Truncated WOFF font");
    add("length below the header", [](Buffer& f) { putBE(f, 8, 43); }, "Truncated WOFF font");
    add("header only", [](Buffer& f) { f.resize(30); }, "Not a WOFF font");
    add("no tables", [](Buffer& f) { putBE(f, 12, 0, 2); }, "Invalid WOFF table count", E_INVALIDARG);
    add("1025 tables", [](Buffer& f) { putBE(f, 12, 1025, 2); }, "Invalid WOFF table count", E_INVALIDARG);
    add("65535 tables", [](Buffer& f) { putBE(f, 12, 0xffff, 2); }, "Invalid WOFF table count", E_INVALIDARG);
    add("directory beyond the file", [](Buffer& f) { putBE(f, 12, 1000, 2); }, "Truncated WOFF table directory");
    add("table inside the directory", [&](Buffer& f) { putBE(f, entry(0) + 4, 44); }, "WOFF table lies outside the file");
    add("table past the end", [&](Buffer& f) { putBE(f, entry(2) + 4, f.size()); }, "WOFF table lies outside the file");
    add("offset overflows 32 bits", [&](Buffer& f) { putBE(f, entry(2) + 4, 0xfffffff0); }, "WOFF table lies outside the file");
    add("overlapping tables", [&](Buffer& f) { putBE(f, entry(1) + 4, be(f, entry(0) + 4, 4)); }, "WOFF tables overlap");
    add("duplicate tag", [&](Buffer& f) { putBE(f, entry(1), be(f, entry(0), 4)); }, "Duplicate WOFF table");
    add("2^31 original length", [&](Buffer& f) { putBE(f, entry(0) + 12, 0x80000000); }, "Invalid WOFF table size", E_INVALIDARG);
    add("4 GiB original length", [&](Buffer& f) { putBE(f, entry(0) + 12, 0xffffffff); }, "Invalid WOFF table size", E_INVALIDARG);
    add("compressed larger than original", [&](Buffer& f) { putBE(f, entry(0) + 8, 0x100); }, "Invalid WOFF table size", E_INVALIDARG);
    add("empty payload for a non-empty table", [&](Buffer& f) { putBE(f, entry(0) + 8, 0); }, "Invalid WOFF table size", E_INVALIDARG);
    add("tables beyond 64 MiB", [&](Buffer& f) {
        for (size_t i = 0; i < 4; ++i) {
            putBE(f, entry(i) + 8, 4);
            putBE(f, entry(i) + 12, 17 * MiB);
        }
    }, "Font exceeds the size limit", E_INVALIDARG);
    add("font collection", [](Buffer& f) { putBE(f, 4, fourcc("ttcf")); }, "Font collections are not supported in WOFF",
        WINCODEC_ERR_UNSUPPORTEDOPERATION);
    add("unknown flavor", [](Buffer& f) { putBE(f, 4, 0x12345678); }, "Unsupported font flavor", WINCODEC_ERR_UNSUPPORTEDOPERATION);
    add("broken zlib header", [&](Buffer& f) {
        const auto at = be(f, entry(0) + 4, 4);
        f[at] = f[at + 1] = std::byte{0xff};
    }, "Corrupt compressed data");
    add("decompresses to another size", [&](Buffer& f) {
        putBE(f, entry(0) + 12, 300);
        putBE(f, 16, 1 << 20);
    }, "WOFF table has the wrong decompressed size");

    // A zlib bomb: 8 MiB of zeros packed into a few KiB, declared as a 64 KiB table.
    auto bomb = makeWoff({{fourcc("glyf"), Buffer(8 * MiB)}, {fourcc("head"), Buffer(54, std::byte{'h'})}});
    putBE(bomb, 44 + 12, 65536);
    list.push_back({"zlib bomb", std::move(bomb), "Decompressed data exceeds the size limit", E_INVALIDARG});
    list.push_back({"not a font at all", buffer("wOFFxxxxxxxx"), "Not a WOFF font", WINCODEC_ERR_BADIMAGE});
    return list;
}

std::vector<Hostile> hostileWoff2() {
    std::vector<Hostile> list;
    const auto add = [&](std::string name, Buffer file, std::string message, HRESULT hr = WINCODEC_ERR_BADIMAGE) {
        list.push_back({std::move(name), std::move(file), std::move(message), hr});
    };
    const auto cmap = [](uint32_t length) { return directoryEntry(0, length); };
    add("no tables", makeWoff2(0, {}), "Invalid WOFF2 table count", E_INVALIDARG);
    add("1025 tables", makeWoff2(1025, cmap(10)), "Invalid WOFF2 table count", E_INVALIDARG);
    add("directory cut short", makeWoff2(3, cmap(10)), "Truncated WOFF2 table directory");
    add("custom tag cut short", makeWoff2(1, Buffer{std::byte{0x3f}, std::byte{'a'}, std::byte{'b'}}), "Truncated WOFF2 table directory");
    add("2^31-1 byte table", makeWoff2(1, cmap(0x7fffffff)), "Font exceeds the size limit", E_INVALIDARG);
    add("huge transformed glyf", makeWoff2(1, directoryEntry(10, 100, 1u << 28)), "Font exceeds the size limit", E_INVALIDARG);
    Buffer many;
    for (unsigned i = 0; i < 5; ++i) {
        const auto one = directoryEntry(i, 16 * MiB);
        many.insert(many.end(), one.begin(), one.end());
    }
    add("five 16 MiB tables", makeWoff2(5, many), "Font exceeds the size limit", E_INVALIDARG);
    add("overlong base-128 length", makeWoff2(1, Buffer{std::byte{0}, std::byte{0x80}, std::byte{0x01}}), "Invalid WOFF2 table directory");
    add("six-byte base-128 length", makeWoff2(1, Buffer{std::byte{0}, std::byte{0xff}, std::byte{0xff}, std::byte{0xff},
                                                        std::byte{0xff}, std::byte{0xff}, std::byte{0x7f}}),
        "Invalid WOFF2 table directory");
    add("unknown flavor", makeWoff2(1, cmap(10), {}, 0x12345678), "Unsupported font flavor", WINCODEC_ERR_UNSUPPORTEDOPERATION);
    auto cut = makeWoff2(1, cmap(10), Buffer(16, std::byte{1}));
    putBE(cut, 8, cut.size() + 4);
    add("length beyond the file", std::move(cut), "Truncated WOFF2 font");
    add("header only", buffer("wOF2\0\1\0\0\0\0\0\x20"sv), "Not a WOFF2 font");
    add("brotli bomb", makeWoff2(1, cmap(16 * MiB), brotliBomb()), "Cannot decode the WOFF2 font");
    add("payload is noise", makeWoff2(1, cmap(100), Buffer(64, std::byte{0xaa})), "Cannot decode the WOFF2 font");
    auto lying = makeWoff2(1, cmap(100), brotliBomb());
    putBE(lying, 20, 0x7fffffff);
    add("compressed size beyond the file", std::move(lying), "Cannot decode the WOFF2 font");
    return list;
}

// ---- System font (read at run time; the test is skipped on machines without it) ---------------------------------------
std::optional<Buffer> systemFont(const wchar_t* file) {
    wchar_t directory[MAX_PATH]{};
    if (!GetWindowsDirectoryW(directory, MAX_PATH)) return std::nullopt;
    std::ifstream in(std::filesystem::path(directory) / L"Fonts" / file, std::ios::binary);
    if (!in) return std::nullopt;
    in.seekg(0, std::ios::end);
    const auto size = static_cast<size_t>(in.tellg());
    in.seekg(0);
    std::string text(size, '\0');
    in.read(text.data(), static_cast<std::streamsize>(size));
    if (!in || size < 1024) return std::nullopt;
    return buffer(text);
}

// ---- name-table images ---------------------------------------------------------------------------------------------
struct NameRecord {
    unsigned platform, encoding, language, id;
    Buffer text;
};
Buffer nameTable(const std::vector<NameRecord>& records) {
    Be header, strings;
    header.u16(0).u16(static_cast<unsigned>(records.size())).u16(static_cast<unsigned>(6 + 12 * records.size()));
    for (const auto& r : records) {
        header.u16(r.platform).u16(r.encoding).u16(r.language).u16(r.id).u16(static_cast<unsigned>(r.text.size()))
            .u16(static_cast<unsigned>(strings.data.size()));
        strings.raw(r.text);
    }
    header.raw(strings.data);
    return std::move(header.data);
}
// A head table with the magic number and a revision, maxp with 77 glyphs, and the given name table.
Buffer fontImage(const Buffer& name, size_t base = 0) {
    Buffer head(54), maxp(6);
    putBE(head, 4, 0x00018000);
    putBE(head, 12, 0x5f0f3cf5);
    putBE(head, 18, 2048, 2);
    putBE(maxp, 0, 0x00005000);
    putBE(maxp, 4, 77, 2);
    return makeSfnt({{fourcc("head"), head}, {fourcc("maxp"), maxp}, {fourcc("name"), name}}, base);
}
asset::FontInfo infoOf(const std::vector<NameRecord>& records) { return asset::readFontInfo(fontImage(nameTable(records))); }
NameRecord windows(unsigned id, std::u16string_view text, unsigned language = 0x0409) { return {3, 1, language, id, utf16be(text)}; }
}

// ---- WOFF 1.0: properties ----------------------------------------------------------------------------------------------
EVE_TEST(asset_woff_and_woff2_report_the_same_font) {
    const std::pair<const char*, const Buffer*> files[]{{".woff", &sansWoff()}, {".woff2", &sansWoff2()}};
    for (const auto& [ext, file] : files) {
        const bool first = file == &sansWoff();
        const auto unpacked = take(first ? asset::unpackWoff(*file) : asset::unpackWoff2(*file));
        check(ext, *file);   // the generic contract: opens, reads properties, draws a thumbnail and a preview
        const auto p = propertiesOf(ext, *file);
        const std::wstring format = first ? L"WOFF 1.0" : L"WOFF2";
        CHECK(p.comment == L"EVE Test Sans Regular | Version 1.000 | 96 glyphs | " + format);
        CHECK(detail(p, L"Family") == L"EVE Test Sans" && detail(p, L"Style") == L"Regular");
        CHECK(detail(p, L"Full name") == L"EVE Test Sans Regular" && detail(p, L"PostScript name") == L"EVETestSans-Regular");
        CHECK(detail(p, L"Version") == L"Version 1.000" && detail(p, L"Glyphs") == L"96" && detail(p, L"Units per em") == L"1000");
        CHECK(detail(p, L"Format") == format && detail(p, L"Outlines") == L"TrueType");
        CHECK(detail(p, L"Designer") == L"EVE Test Designer" && detail(p, L"Manufacturer") == L"EVE Test Foundry");
        CHECK(detail(p, L"License") == L"Test license: free for testing" && detail(p, L"License URL") == L"https://example.test/license");
        CHECK(detail(p, L"Copyright") == L"Copyright (c) EVE test fixtures" && detail(p, L"Description") == L"A font made only for tests.");
        CHECK(detail(p, L"Fonts in collection") == L"<missing>" && detail(p, L"Licensee") == L"<missing>");
        CHECK(p.bytes == unpacked.sfnt.size());
    }
}
EVE_TEST(asset_cff_and_symbol_fonts_are_described) {
    check(".woff", cffWoff());
    const auto cff = propertiesOf(".woff", cffWoff());
    CHECK(cff.comment == L"EVE Test CFF Regular | Version 2.000 | 4 glyphs | WOFF 1.0");
    CHECK(detail(cff, L"Outlines") == L"PostScript (CFF)" && detail(cff, L"Glyphs") == L"4");
    CHECK(detail(cff, L"Designer") == L"<missing>" && detail(cff, L"License") == L"<missing>");
    check(".woff", symbolWoff());
    const auto symbols = propertiesOf(".woff", symbolWoff());
    CHECK(detail(symbols, L"Family") == L"EVE Test Symbols" && detail(symbols, L"Glyphs") == L"33");
    CHECK(detail(symbols, L"Outlines") == L"TrueType");
}
EVE_TEST(asset_font_properties_in_french) {
    const auto p = propertiesOf(".woff", sansWoff(), true);
    CHECK(p.comment == L"EVE Test Sans Regular | Version 1.000 | 96 glyphes | WOFF 1.0");
    CHECK(detail(p, L"Famille") == L"EVE Test Sans" && detail(p, L"Nom complet") == L"EVE Test Sans Regular");
    CHECK(detail(p, L"Nom PostScript") == L"EVETestSans-Regular" && detail(p, L"Glyphes") == L"96");
    CHECK(detail(p, L"Unit\u00e9s par em") == L"1000" && detail(p, L"Contours") == L"TrueType");
    CHECK(detail(p, L"Concepteur") == L"EVE Test Designer" && detail(p, L"Fabricant") == L"EVE Test Foundry");
    CHECK(detail(p, L"Licence") == L"Test license: free for testing" && detail(p, L"URL de la licence") == L"https://example.test/license");
    CHECK(detail(p, L"Version") == L"Version 1.000" && detail(p, L"Style") == L"Regular" && detail(p, L"Family") == L"<missing>");
    CHECK(propertiesOf(".woff2", sansWoff2(), true).comment.ends_with(L"| WOFF2"));
    const auto d = openFrench(".woff", cffWoff());
    CHECK(detail(take(d.handler->read_properties(d)), L"Contours") == L"PostScript (CFF)");
    validate(preview(d, 384), 384);
}
EVE_TEST(asset_woff_extended_metadata_fills_the_gaps_in_the_name_table) {
    auto tables = tablesOfWoff(cffWoff());
    for (auto& t : tables)
        if (t.tag == fourcc("maxp")) putBE(t.data, 4, 1, 2);   // a single glyph
    const std::string xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?><metadata version=\"1.0\"><uniqueid id=\"com.example.evetest\"/>"
        "<vendor name=\"EVE Test Vendor\" url=\"https://example.test\"/>"
        "<credits><credit name=\"Ada Lovelace\" role=\"Designer\"/><credit name=\"Grace Hopper\" role=\"Engineer\"/></credits>"
        "<description><text lang=\"en\">A font made only for tests.</text><text lang=\"fr\">Une police faite pour les tests.</text></description>"
        "<license url=\"https://example.test/license\" id=\"eve-test\"><text lang=\"en\">Free for testing.</text>"
        "<text lang=\"fr\">Libre pour les tests.</text></license>"
        "<copyright><text>Copyright EVE test fixtures</text></copyright><licensee name=\"Jane Doe\"/></metadata>";
    const auto file = makeWoff(tables, {.flavor = fourcc("OTTO"), .meta = bytes(xml)});

    const auto english = propertiesOf(".woff", file);
    CHECK(english.comment == L"EVE Test CFF Regular | Version 2.000 | 1 glyph | WOFF 1.0");
    CHECK(detail(english, L"Designer") == L"Ada Lovelace (Designer), Grace Hopper (Engineer)");
    CHECK(detail(english, L"Manufacturer") == L"EVE Test Vendor" && detail(english, L"Licensee") == L"Jane Doe");
    CHECK(detail(english, L"License") == L"Free for testing." && detail(english, L"License URL") == L"https://example.test/license");
    CHECK(detail(english, L"Copyright") == L"Copyright EVE test fixtures");
    CHECK(detail(english, L"Description") == L"A font made only for tests.");

    const auto french = propertiesOf(".woff", file, true);
    CHECK(french.comment == L"EVE Test CFF Regular | Version 2.000 | 1 glyphe | WOFF 1.0");
    CHECK(detail(french, L"Description") == L"Une police faite pour les tests.");
    CHECK(detail(french, L"Licence") == L"Libre pour les tests." && detail(french, L"Titulaire de la licence") == L"Jane Doe");
    check(".woff", file);
}

// ---- WOFF 1.0: the rebuilt sfnt --------------------------------------------------------------------------------------
EVE_TEST(asset_woff_rebuilds_a_valid_sfnt) {
    const auto original = tablesOfWoff(sansWoff());
    const auto unpacked = take(asset::unpackWoff(sansWoff()));
    const Bytes sfnt = unpacked.sfnt;
    CHECK(unpacked.flavor == trueType && be(sfnt, 0, 4) == trueType && unpacked.major == 1 && unpacked.minor == 7);
    CHECK(!unpacked.metadata.empty());
    const size_t count = original.size();
    CHECK(count >= 9 && be(sfnt, 4, 2) == count);
    unsigned power = 0;
    while ((2u << power) <= count) ++power;
    CHECK(be(sfnt, 6, 2) == 16u << power && be(sfnt, 8, 2) == power && be(sfnt, 10, 2) == count * 16 - (16u << power));
    wellFormed(sfnt);
    const auto rebuilt = tablesOfSfnt(sfnt);
    CHECK(rebuilt.size() == count && rebuilt.front().offset == 12 + 16 * count);
    for (size_t i = 1; i < rebuilt.size(); ++i)
        CHECK(rebuilt[i].offset == rebuilt[i - 1].offset + pad4(rebuilt[i - 1].data.size()));   // packed in tag order, no gaps
    for (const auto& table : rebuilt) {
        const auto* source = tableWith(original, table.tag);
        CHECK(source && source->data == table.data);
        if (table.tag != fourcc("head")) CHECK(checksum(table.data) == table.checksum);   // head carries the whole-file adjustment
        const size_t end = table.offset + table.data.size();
        CHECK(pad4(end) <= sfnt.size());
        for (size_t i = end; i < pad4(end); ++i) CHECK(sfnt[i] == std::byte{0});          // padding is zero
    }
    CHECK(sfnt.size() == be(sansWoff(), 16, 4));   // exactly the totalSfntSize the encoder declared
}
EVE_TEST(asset_woff_sorts_aligns_and_inflates_odd_directories) {
    // Reverse directory order, lengths that are not multiples of 4, one stored and the others deflated.
    std::vector<Table> tables{{fourcc("name"), Buffer(101, std::byte{'n'})}, {fourcc("maxp"), Buffer(33, std::byte{'m'}), 0, 0, true},
                              {fourcc("head"), Buffer(54, std::byte{'h'})}, {fourcc("cmap"), Buffer(7, std::byte{'c'})}};
    const auto unpacked = take(asset::unpackWoff(makeWoff(tables)));
    wellFormed(unpacked.sfnt);
    const auto rebuilt = tablesOfSfnt(unpacked.sfnt);
    CHECK(rebuilt.size() == 4);
    const uint32_t order[]{fourcc("cmap"), fourcc("head"), fourcc("maxp"), fourcc("name")};
    for (size_t i = 0; i < 4; ++i) {
        CHECK(rebuilt[i].tag == order[i]);
        const auto* source = tableWith(tables, order[i]);
        CHECK(source && source->data == rebuilt[i].data);   // lengths stay unpadded, contents intact
    }
    CHECK(unpacked.sfnt.size() == 12 + 16 * 4 + 8 + 56 + 36 + 104);
    // Trailing bytes after the declared length are ignored.
    auto padded = makeWoff(tables);
    padded.insert(padded.end(), 100, std::byte{0xaa});
    CHECK(take(asset::unpackWoff(padded)).sfnt == unpacked.sfnt);
    // An over-reported totalSfntSize is tolerated; the allocation follows the validated directory, not the header.
    auto generous = makeWoff(tables);
    putBE(generous, 16, 0xffffffff);
    CHECK(take(asset::unpackWoff(generous)).sfnt == unpacked.sfnt);
    // Tables that are entirely empty are legal.
    tables.push_back({fourcc("zzzz"), {}});
    CHECK(tablesOfSfnt(take(asset::unpackWoff(makeWoff(tables))).sfnt).size() == 5);
}
EVE_TEST(asset_woff_refuses_hostile_containers) {
    expectRefused(hostileWoff());
}
EVE_TEST(asset_woff_metadata_problems_never_reject_the_font) {
    auto tables = tablesOfWoff(sansWoff());
    const auto honest = take(asset::unpackWoff(makeWoff(tables, {.meta = bytes("<metadata/>")})));
    const auto base = makeWoff(tables, {.meta = bytes("<metadata><vendor name=\"V\"/></metadata>")});
    const auto metaOffset = be(base, 24, 4);
    CHECK(metaOffset && be(base, 28, 4));
    // Damaged zlib stream, oversized claim, offset past the end, declared size that the stream does not match.
    auto broken = base;
    broken[metaOffset] = broken[metaOffset + 1] = std::byte{0xff};
    auto oversized = base;
    putBE(oversized, 32, 2 * MiB);
    auto outside = base;
    putBE(outside, 24, outside.size() + 100);
    auto wrongSize = base;
    putBE(wrongSize, 32, 3);
    for (const auto* file : {&broken, &oversized, &outside, &wrongSize}) {
        const auto unpacked = take(asset::unpackWoff(*file));
        CHECK(unpacked.metadata.empty() && unpacked.sfnt == honest.sfnt);
        CHECK(take(asset::loadWebFont(*file, L"en")).meta.vendor.empty());
    }
    CHECK(take(asset::loadWebFont(base, L"en")).meta.vendor == L"V");
    // A metadata block that would inflate far beyond its declared size is cut at the declared size.
    auto bomb = makeWoff(tables, {.meta = Buffer(4 * MiB, std::byte{' '})});
    putBE(bomb, 32, 1000);
    const auto cut = take(asset::unpackWoff(bomb));
    CHECK(cut.metadata.empty() || cut.metadata.size() <= 1000);
}
EVE_TEST(asset_woff_truncations_fail_cleanly) {
    for (const Buffer* file : {&sansWoff(), &sansWoff2()}) {
        CHECK(be(*file, 8, 4) == file->size());
        for (size_t n = 0; n < file->size(); ++n) {
            const auto result = asset::loadWebFont(Bytes(*file).first(n), L"en");
            CHECK(!result);   // the declared length no longer fits the file
        }
        CHECK(asset::loadWebFont(*file, L"en"));
        // Truncated with a consistent length field: the tables or the decoder have to notice.
        const size_t fieldAt = 8;
        for (size_t n = 48; n < file->size(); n += 5) {
            Buffer cut(file->begin(), file->begin() + n);
            putBE(cut, fieldAt, n);
            if (const auto result = asset::loadWebFont(cut, L"en")) {
                CHECK(result->sfnt);
                if (result->sfnt) wellFormed(*result->sfnt);
            }
        }
    }
}

// ---- WOFF2 --------------------------------------------------------------------------------------------------------
EVE_TEST(asset_woff2_decodes_to_the_tables_of_the_original_font) {
    const auto reference = take(asset::unpackWoff(sansWoff()));
    const auto decoded = take(asset::unpackWoff2(sansWoff2()));
    CHECK(decoded.flavor == trueType && reference.major == 1 && reference.minor == 7);
    CHECK(decoded.major == 1 && decoded.minor == 0);   // each container carries its own version fields
    CHECK(decoded.metadata == reference.metadata && !decoded.metadata.empty());
    wellFormed(decoded.sfnt);
    const auto a = tablesOfSfnt(reference.sfnt), b = tablesOfSfnt(decoded.sfnt);
    CHECK(a.size() == b.size());
    for (size_t i = 0; i < a.size(); ++i) {
        CHECK(a[i].tag == b[i].tag);
        if (a[i].tag == fourcc("glyf") || a[i].tag == fourcc("loca")) continue;   // compared glyph by glyph below
        CHECK(a[i].data.size() == b[i].data.size());
        auto left = a[i].data, right = b[i].data;
        if (a[i].tag == fourcc("head")) {   // the encoder sets the "lossless transform" flag and the adjustment is recomputed
            for (const size_t at : {8, 9, 10, 11, 16, 17}) left[at] = right[at] = std::byte{0};
        }
        CHECK(left == right);
    }
    // The decoder rewrites every glyph (4-byte padding, its own flag packing), so the outlines are compared point by point.
    const auto startsA = glyphStarts(a), startsB = glyphStarts(b);
    const auto &glyfA = tableWith(a, fourcc("glyf"))->data, &glyfB = tableWith(b, fourcc("glyf"))->data;
    CHECK(startsA.size() == 97 && startsB.size() == 97);
    size_t drawn = 0;
    for (size_t g = 0; g + 1 < startsA.size(); ++g) {
        CHECK(startsA[g] <= startsA[g + 1] && startsA[g + 1] <= glyfA.size() && startsB[g] <= startsB[g + 1] && startsB[g + 1] <= glyfB.size());
        const auto left = outlineOf(Bytes(glyfA).subspan(startsA[g], startsA[g + 1] - startsA[g]));
        const auto right = outlineOf(Bytes(glyfB).subspan(startsB[g], startsB[g + 1] - startsB[g]));
        CHECK(left == right);
        drawn += !left.points.empty();
    }
    CHECK(drawn > 90);   // the comparison is not vacuous: almost every glyph has an outline
    // Only the tables matter: a lying totalSfntSize, trailing bytes or a bogus reserved field change nothing.
    const std::array<std::pair<size_t, uint64_t>, 3> damages{{{16, 0xffffffff}, {16, 0}, {14, 0xffff}}};
    for (const auto& damage : damages) {
        auto file = sansWoff2();
        putBE(file, damage.first, damage.second, damage.first == 14 ? 2 : 4);
        const auto same = asset::unpackWoff2(file);
        CHECK(same && same->sfnt == decoded.sfnt);
    }
    auto trailing = sansWoff2();
    trailing.insert(trailing.end(), 64, std::byte{0x55});
    CHECK(take(asset::unpackWoff2(trailing)).sfnt == decoded.sfnt);
}
EVE_TEST(asset_woff2_refuses_hostile_containers_without_running_the_decoder_out_of_bounds) {
    const auto faults = asset::decoderFaults();
    expectRefused(hostileWoff2());
    CHECK(asset::decoderFaults() == faults);   // no access violation had to be absorbed
}
EVE_TEST(asset_woff2_brotli_bomb_is_bounded_by_the_declared_sizes) {
    // 256 MiB of zeros in 405 bytes, declared as one 1 MiB table: the decoder must stop at the declared size.
    const auto start = std::chrono::steady_clock::now();
    const auto result = asset::unpackWoff2(makeWoff2(1, directoryEntry(0, MiB), brotliBomb()));
    CHECK(!result && result.error().message == "Cannot decode the WOFF2 font");
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    CHECK(brotliBomb().size() < 1024);
}
EVE_TEST(asset_woff2_decoder_survives_a_thousand_mutations) {
    const auto faults = asset::decoderFaults();
    std::mt19937 rng(20240229);
    size_t refused = 0;
    const auto start = std::chrono::steady_clock::now();
    for (int round = 0; round < 1000; ++round) {
        Buffer data = sansWoff2();
        switch (round % 6) {
        case 0: data.resize(1 + rng() % data.size()); break;
        case 1: for (auto k = 1 + rng() % 8; k--;) data[rng() % data.size()] = static_cast<std::byte>(rng()); break;
        case 2: for (auto k = 1 + rng() % 6; k--;) data[rng() % 200] = static_cast<std::byte>(rng()); break;
        case 3:
            for (auto k = 1 + rng() % 3; k--;) {
                const auto at = rng() % 200;
                for (size_t j = 0; j < 4 && at + j < data.size(); ++j) data[at + j] = (rng() & 1) ? std::byte{0xff} : std::byte{0};
            }
            break;
        case 4: {
            const auto at = rng() % data.size();
            data.erase(data.begin() + at, data.begin() + std::min<size_t>(data.size(), at + 1 + rng() % 16));
            break;
        }
        default: data.insert(data.begin() + rng() % data.size(), 1 + rng() % 16, static_cast<std::byte>(rng())); break;
        }
        if (data.size() >= 12 && (round & 1)) putBE(data, 8, data.size());   // let the decoder see a consistent length
        const auto result = asset::unpackWoff2(data);
        if (result) {
            wellFormed(result->sfnt);
            CHECK(result->sfnt.size() <= asset::fontLimit);
        } else {
            ++refused;
        }
    }
    CHECK(refused > 100);
    CHECK(asset::decoderFaults() == faults);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(60));
}
EVE_TEST(asset_woff_container_survives_a_thousand_mutations) {
    std::mt19937 rng(77);
    for (int round = 0; round < 1000; ++round) {
        Buffer data = sansWoff();
        switch (round % 4) {
        case 0: data.resize(1 + rng() % data.size()); break;
        case 1: for (auto k = 1 + rng() % 8; k--;) data[rng() % data.size()] = static_cast<std::byte>(rng()); break;
        case 2: for (auto k = 1 + rng() % 6; k--;) data[rng() % 300] = static_cast<std::byte>(rng()); break;
        default:
            for (auto k = 1 + rng() % 3; k--;) {
                const auto at = rng() % 300;
                for (size_t j = 0; j < 4 && at + j < data.size(); ++j) data[at + j] = (rng() & 1) ? std::byte{0xff} : std::byte{0};
            }
        }
        if (data.size() >= 12 && (round & 1)) putBE(data, 8, data.size());
        const auto start = std::chrono::steady_clock::now();
        if (const auto result = asset::unpackWoff(data)) {
            wellFormed(result->sfnt);
            CHECK(result->sfnt.size() <= asset::fontLimit);
        }
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    }
}

// ---- name table, collections, metadata --------------------------------------------------------------------------------
EVE_TEST(asset_name_table_prefers_english_and_typographic_names) {
    auto info = infoOf({windows(1, u"Famille", 0x040c), windows(1, u"Family"), windows(2, u"Bold"), windows(16, u"Family Display"),
                        windows(17, u"Display Bold"), windows(4, u"Family Display Bold"), windows(5, u"Version 9.9")});
    CHECK(info.valid && info.names.family == L"Family Display" && info.names.style == L"Display Bold");
    CHECK(info.names.fullName == L"Family Display Bold" && info.names.version == L"Version 9.9");
    // Without an English record the first one wins; English-language variants (en-GB) still beat other languages.
    info = infoOf({windows(1, u"Seulement", 0x040c), windows(2, u"Gras", 0x0407)});
    CHECK(info.names.family == L"Seulement" && info.names.style == L"Gras");
    info = infoOf({windows(1, u"Deutsch", 0x0407), windows(1, u"British", 0x0809), windows(1, u"Francais", 0x040c)});
    CHECK(info.names.family == L"British");
    info = infoOf({{1, 0, 0, 1, buffer("Mac name")}, windows(1, u"Windows name")});
    CHECK(info.names.family == L"Windows name");   // the Windows English record outranks Macintosh Roman
    info = infoOf({{0, 3, 0, 1, utf16be(u"Unicode platform")}});
    CHECK(info.names.family == L"Unicode platform");
    info = infoOf({{1, 0, 0, 1, buffer("Caf\x8e\xd2quoted\xd3")}});   // 0x8e = e acute, 0xd2/0xd3 = curly quotes in Mac Roman
    CHECK(info.names.family == L"Caf\u00e9\u201cquoted\u201d");
    // The revision in `head` stands in for a missing version string; maxp and head give glyphs and units.
    info = infoOf({windows(1, u"Only")});
    CHECK(info.names.version == L"1.500" && info.glyphs == 77 && info.unitsPerEm == 2048 && !info.cff);
}
EVE_TEST(asset_name_table_strings_are_sanitised_and_bounded) {
    auto info = infoOf({windows(1, u"Evil\u202Efont\u0001 name\r\n  here"), windows(13, std::u16string(3000, u'x')),
                        windows(0, u"Lone \xd800 surrogate")});
    CHECK(info.names.family == L"Evil?font? name here");
    CHECK(info.names.license.size() == 301 && info.names.license.back() == L'\u2026');   // long texts are cut
    CHECK(info.names.copyright == L"Lone \ufffd surrogate");
    // Records that point outside the table are skipped without disturbing the others.
    auto name = nameTable({windows(1, u"Lost"), windows(2, u"Found")});
    putBE(name, 6 + 10, 0xffff, 2);
    info = asset::readFontInfo(fontImage(name));
    CHECK(info.valid && info.names.family.empty() && info.names.style == L"Found");
    putBE(name, 2, 0xffff, 2);   // and an absurd record count stops at the end of the table
    info = asset::readFontInfo(fontImage(name));
    CHECK(info.valid && info.names.style == L"Found");
    putBE(name, 6 + 8, 0xffff, 2);   // a length past the end of the table
    CHECK(asset::readFontInfo(fontImage(name)).valid);
}
EVE_TEST(asset_font_info_survives_damaged_and_collection_images) {
    CHECK(!asset::readFontInfo({}).valid && !asset::readFontInfo(buffer("this is not a font"sv)).valid);
    CHECK(!asset::readFontInfo(buffer("\0\1\0\0\0\0"sv)).valid);
    auto image = fontImage(nameTable({windows(1, u"Truncated")}));
    for (size_t n = 0; n < image.size(); n += 3) (void)asset::readFontInfo(Bytes(image).first(n));   // never throws
    auto many = image;
    putBE(many, 4, 0xffff, 2);
    CHECK(!asset::readFontInfo(many).valid);   // more tables than a font can have
    // A collection reports the number of fonts and describes the first one.
    Be header;
    header.u32(fourcc("ttcf")).u32(0x00010000).u32(2).u32(20).u32(20);
    const auto member = fontImage(nameTable({windows(1, u"In collection")}), 20);
    auto collection = header.data;
    collection.insert(collection.end(), member.begin(), member.end());
    auto info = asset::readFontInfo(collection);
    CHECK(info.valid && info.fonts == 2 && info.names.family == L"In collection" && info.glyphs == 77);
    putBE(collection, 8, 0xffffffff);
    CHECK(asset::readFontInfo(collection).fonts == 65535);
    putBE(collection, 12, 0xfffffff0);   // the offset of the first font points past the file
    CHECK(!asset::readFontInfo(collection).valid);
}
EVE_TEST(asset_woff_metadata_xml_is_read_defensively) {
    const auto xml = [](std::string_view body) {
        return "<?xml version=\"1.0\" encoding=\"UTF-8\"?><metadata version=\"1.0\">" + std::string(body) + "</metadata>";
    };
    const auto metaOf = [](const std::string& text, std::wstring_view language = L"en") {
        return asset::readWebMeta(bytes(text), language);
    };
    // The preferred language wins, then English, then whatever exists; untagged text is the last resort.
    const auto texts = xml("<description><text lang=\"en\">English</text><text xml:lang=\"fr\">Fran&#xE7;ais</text>"
                           "<text lang=\"de\">Deutsch</text></description>");
    CHECK(metaOf(texts, L"fr").description == L"Fran\u00e7ais" && metaOf(texts, L"FR").description == L"Fran\u00e7ais");
    CHECK(metaOf(texts, L"fr-CA").description == L"Fran\u00e7ais" && metaOf(texts, L"de").description == L"Deutsch");
    CHECK(metaOf(texts, L"ja").description == L"English" && metaOf(texts).description == L"English");
    CHECK(metaOf(xml("<license><text>Untagged</text></license>")).license == L"Untagged");
    CHECK(metaOf(xml("<license><text lang=\"de\">Nur Deutsch</text></license>"), L"ja").license == L"Nur Deutsch");

    const auto all = metaOf(xml("<vendor name=\"Vendor\" url=\"https://v.example\"/><credits><credit name=\"A\" role=\"Designer\"/>"
                                "<credit name=\"B\"/><credit role=\"Nameless\"/></credits><license url=\"https://l.example\"><text>Lic</text></license>"
                                "<copyright><text>Copy</text></copyright><trademark><text>TM</text></trademark><licensee name=\"Lee\"/>"));
    CHECK(all.vendor == L"Vendor" && all.vendorUrl == L"https://v.example" && all.credits == L"A (Designer), B");
    CHECK(all.license == L"Lic" && all.licenseUrl == L"https://l.example" && all.copyright == L"Copy");
    CHECK(all.trademark == L"TM" && all.licensee == L"Lee");

    // Display text is sanitised and bounded.
    CHECK(metaOf(xml("<vendor name=\"Ev&#x202E;il&#xA;  x\"/>")).vendor == L"Ev?il x");
    const auto longText = metaOf(xml("<description><text>" + std::string(2000, 'y') + "</text></description>")).description;
    CHECK(longText.size() == 401 && longText.back() == L'\u2026');

    // Malformed or hostile documents yield what was read before the problem, or nothing, and never throw.
    CHECK(metaOf("<metadata><vendor name=\"Half\"/><descr").vendor == L"Half");
    CHECK(metaOf("").vendor.empty() && asset::readWebMeta({}, L"en").vendor.empty());
    CHECK(metaOf(xml("<vendor name=\"\xff\xfe\"/>")).vendor.empty());
    CHECK(metaOf("<!DOCTYPE metadata [<!ENTITY a \"boom\">]><metadata><vendor name=\"&a;\"/></metadata>").vendor.empty());   // no DTDs
    std::string deep = "<metadata><vendor name=\"deep\"/>";
    for (int i = 0; i < 200; ++i) deep += "<a>";
    CHECK(metaOf(deep).vendor == L"deep");   // too deep to read on, but nothing hangs and what came first is kept
    // Documents above the limit are not parsed at all.
    auto huge = xml("<vendor name=\"V\"/><!--" + std::string(asset::metaLimit / 2, 'x') + "-->");
    CHECK(metaOf(huge).vendor == L"V");
    huge = xml("<vendor name=\"V\"/><!--" + std::string(asset::metaLimit, 'x') + "-->");
    CHECK(metaOf(huge).vendor.empty());
}

// ---- Rendering --------------------------------------------------------------------------------------------------------
EVE_TEST(asset_specimens_show_the_font_itself) {
    const auto area = [](UINT w, UINT h) { return size_t(w) * h; };
    for (const Buffer* file : {&sansWoff(), &sansWoff2(), &cffWoff(), &symbolWoff()}) {
        const auto d = openEnglish(".woff", *file);
        for (const UINT side : {16u, 32u, 96u, 256u}) {
            const auto image = thumb(d, side);
            validate(image, side);
            CHECK(colors(image) > 4);   // anti-aliased glyphs, not a flat tile
        }
        const auto big = thumb(d, 256);
        CHECK(inkIn(big, 51, 38, 205, 154) * 100 > area(154, 116));   // the big "Aa" sits in the upper middle
        for (const UINT side : {96u, 256u, 512u}) {
            const auto image = preview(d, side);
            validate(image, side);
            CHECK(colors(image) > 6);
            CHECK(inkIn(image, 0, 0, side, side) * 100 > area(side, side));
        }
    }
    for (const Buffer* file : {&sansWoff(), &sansWoff2()}) {
        const auto page = preview(openEnglish(".woff", *file), 512);
        CHECK(inkIn(page, 0, 256, 512, 512) * 50 > area(512, 256));   // specimen lines and the glyph grid fill the lower half
    }
}
EVE_TEST(asset_specimens_differ_between_fonts_and_agree_between_containers) {
    const auto woff = openEnglish(".woff", sansWoff()), woff2 = openEnglish(".woff", sansWoff2());
    const auto cff = openEnglish(".woff", cffWoff()), symbols = openEnglish(".woff", symbolWoff());
    CHECK(identical(thumb(woff, 96), thumb(woff2, 96)));          // same outlines, same pixels
    CHECK(identical(preview(woff, 384), preview(woff2, 384)));
    CHECK(!identical(thumb(woff, 96), thumb(cff, 96)) && !identical(thumb(woff, 96), thumb(symbols, 96)));
    CHECK(!identical(thumb(cff, 96), thumb(symbols, 96)));
    CHECK(!identical(preview(woff, 384), preview(cff, 384)));
    // The two languages label the same specimen differently.
    const auto french = openFrench(".woff", sansWoff());
    CHECK(!identical(preview(woff, 384), preview(french, 384)));
}
EVE_TEST(asset_specimens_survive_extreme_sizes) {
    const auto d = openEnglish(".woff", sansWoff());
    for (const UINT side : {1u, 2u, 3u, 7u, 15u, 47u, 48u, 49u, 511u}) validate(thumb(d, side), side);
    for (const UINT side : {1u, 2u, 9u, 33u, 127u, 1024u}) validate(preview(d, side), side);
}
EVE_TEST(asset_symbol_fonts_fall_back_to_their_own_glyphs) {
    const auto font = take(asset::loadWebFont(symbolWoff(), L"en"));
    const auto face = take(asset::probeFace(font, 100));
    CHECK(face.family == L"EVE Test Symbols" && !face.latin);
    CHECK(face.mapped.size() == 32 && face.mapped.front() == 0xe000 && face.mapped.back() == 0xe01f);
    CHECK(take(asset::probeFace(font, 5)).mapped.size() == 5);   // the limit is honoured

    const auto sans = take(asset::probeFace(take(asset::loadWebFont(sansWoff(), L"en")), 500));
    CHECK(sans.family == L"EVE Test Sans" && sans.latin && sans.mapped.size() == 94);
    CHECK(sans.mapped.front() == U'!' && sans.mapped.back() == U'~');
    const auto cff = take(asset::probeFace(take(asset::loadWebFont(cffWoff(), L"en")), 500));
    CHECK(cff.family == L"EVE Test CFF" && cff.latin && cff.mapped == std::vector<char32_t>({U'A', U'a'}));
    // The specimen of a font without Latin letters still shows its glyphs, with no system font drawn in their place.
    const auto d = openEnglish(".woff", symbolWoff());
    const auto image = thumb(d, 256);
    CHECK(inkIn(image, 51, 38, 205, 154) * 20 > size_t(154 * 116));
    CHECK(inkIn(preview(d, 512), 0, 256, 512, 512) * 100 > size_t(512 * 256));
}
EVE_TEST(asset_fonts_that_directwrite_refuses_get_an_information_card) {
    // A well-formed container whose tables are not a font: the properties still come from the directory.
    const auto file = makeWoff({{fourcc("head"), Buffer(54, std::byte{1})}, {fourcc("maxp"), Buffer(6, std::byte{2})}});
    const auto d = openEnglish(".woff", file);
    const auto p = take(d.handler->read_properties(d));
    CHECK(p.comment.contains(L"514 glyphs") && p.comment.ends_with(L" | WOFF 1.0") && detail(p, L"Units per em") == L"257");
    CHECK(detail(p, L"Family") == L"<missing>" && detail(p, L"Glyphs") == L"514");
    CHECK(!asset::probeFace(take(asset::loadWebFont(file, L"en")), 10));
    for (const UINT side : {48u, 96u, 256u}) {
        validate(thumb(d, side), side);
        validate(preview(d, side), side);
    }
    CHECK(colors(thumb(d, 256)) > 4 && colors(preview(d, 256)) > 4);   // a card with text, not a blank tile
    CHECK(identical(thumb(d, 96), thumb(openEnglish(".woff", file), 96)));
}
EVE_TEST(asset_real_system_fonts_survive_the_woff_round_trip) {
    for (const auto& [file, family] : {std::pair{L"arial.ttf", L"Arial"}, std::pair{L"segoeui.ttf", L"Segoe UI"}}) {
        const auto ttf = systemFont(file);
        if (!ttf || be(*ttf, 0, 4) != trueType) continue;   // nothing to check on a machine without the font
        const auto original = tablesOfSfnt(*ttf);
        const auto woff = makeWoff(original);
        const auto rebuilt = tablesOfSfnt(take(asset::unpackWoff(woff)).sfnt);
        CHECK(rebuilt.size() == original.size());
        for (const auto& table : original) {
            const auto* same = tableWith(rebuilt, table.tag);
            CHECK(same && same->data == table.data);   // every table, head included, is byte-identical after the round trip
        }
        const auto d = openEnglish(".woff", woff);
        const auto p = take(d.handler->read_properties(d));
        CHECK(detail(p, L"Family") == family && std::stoul(detail(p, L"Glyphs")) > 1000);
        const auto start = std::chrono::steady_clock::now();
        const auto image = thumb(d, 256);
        validate(image, 256);
        validate(preview(d, 512), 512);
        CHECK(inkIn(image, 51, 38, 205, 154) * 20 > size_t(154 * 116));
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
    }
}

// ---- Dispatch, registry, errors ---------------------------------------------------------------------------------------
EVE_TEST(asset_font_probe_rejects_foreign_content_and_dispatches_on_the_signature) {
    const auto* handler = HandlerRegistry{}.lookup(".woff");
    CHECK(handler && handler->probe(".woff", bytes("wOFF\0\0\0\0"sv)) && handler->probe(".woff2", bytes("wOF2\0\0\0\0"sv)));
    for (const std::string_view other : {"wOFf"sv, "WOFF"sv, "wOF"sv, ""sv, "\0\1\0\0"sv, "OTTO"sv, "true"sv, "ttcf"sv, "<svg/>"sv,
                                         "PK\3\4"sv, "\x89PNG\r\n\x1a\n"sv})
        CHECK(!handler->probe(".woff", bytes(other)));
    const Buffer foreign[]{solidPng(4, 4, 0x336699), buffer("\0\1\0\0\0\x10\0\x80\0\x03\0\x30"sv), buffer(std::string(200, 'x'))};
    for (const std::string ext : {".woff", ".woff2"}) {
        for (const Buffer& other : foreign) {
            const auto refused = HandlerRegistry{}.open(ext, take(IByteStream::fromMemory(other)));
            CHECK(!refused && refused.error().message == "Content does not match extension" &&
                  refused.error().hr == WINCODEC_ERR_UNKNOWNIMAGEFORMAT);
        }
    }
    // The container is recognised by its signature, whichever extension the file carries.
    const auto woff2AsWoff = openEnglish(".woff", sansWoff2()), woffAsWoff2 = openEnglish(".woff2", sansWoff());
    CHECK(detail(take(woff2AsWoff.handler->read_properties(woff2AsWoff)), L"Format") == L"WOFF2");
    CHECK(detail(take(woffAsWoff2.handler->read_properties(woffAsWoff2)), L"Format") == L"WOFF 1.0");
}
EVE_TEST(asset_font_handler_is_registered_keeps_native_fonts_out_and_caches_the_parse) {
    const auto* handler = HandlerRegistry{}.lookup(".woff");
    CHECK(handler && handler->name() == "FontFileHandler" && HandlerRegistry{}.lookup(".woff2") == handler);
    CHECK(HandlerRegistry{}.lookup(".WOFF2") == handler);
    CHECK(handler->extensions().size() == 2 && std::ranges::contains(handler->extensions(), std::string_view(".woff")) &&
          std::ranges::contains(handler->extensions(), std::string_view(".woff2")));
    for (const char* native : {".ttf", ".otf", ".ttc", ".fon"}) {
        CHECK(HandlerRegistry::blocked(native) && !HandlerRegistry{}.lookup(native));
        CHECK(!std::ranges::contains(handler->extensions(), std::string_view(native)));
        const auto refused = HandlerRegistry{}.open(native, take(IByteStream::fromMemory(sansWoff())));
        CHECK(!refused && refused.error().hr == WINCODEC_ERR_UNKNOWNIMAGEFORMAT);
    }
    const auto d = openEnglish(".woff", sansWoff());
    CHECK(!d.cache);
    take(d.handler->read_properties(d));
    const auto cached = d.cache;
    CHECK(cached);
    validate(thumb(d, 64), 64);
    validate(preview(d, 128), 128);
    CHECK(d.cache == cached);   // one decode serves the properties, the thumbnail and the preview
    CHECK(handler->max_size() <= maxInput);
}
EVE_TEST(asset_font_errors_have_french_translations) {
    for (const auto& list : {hostileWoff(), hostileWoff2()})
        for (const auto& h : list) translated(h.message);
    for (const std::string_view message :
         {"Not a WOFF font", "Not a WOFF2 font", "Not a WOFF or WOFF2 font", "Cannot unpack the WOFF font",
          "The WOFF2 decoder failed on this font", "Cannot decode the WOFF2 font", "Cannot draw the font specimen",
          "Cannot load the font in DirectWrite", "Out of memory while loading the font", "Out of memory while decompressing",
          "Out of memory while decoding", "Out of memory while drawing", "Corrupt compressed data",
          "Decompressed data exceeds the size limit"})
        translated(message);
    const auto d = openFrench(".woff", buffer("wOFFxxxxxxxx"));
    const auto refused = d.handler->read_properties(d);
    CHECK(!refused && refused.error().message == "Not a WOFF font");
}
EVE_TEST(asset_fuzzed_fonts_never_crash) {
    const auto faults = asset::decoderFaults();
    fuzz(".woff", sansWoff(), 96);
    fuzz(".woff2", sansWoff2(), 96);
    fuzz(".woff", sansWoff2(), 48, 99);   // the same decoder behind the other extension
    fuzz(".woff", cffWoff(), 48, 11);
    fuzz(".woff", symbolWoff(), 48, 13);
    CHECK(asset::decoderFaults() == faults);
}
