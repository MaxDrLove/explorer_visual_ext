#pragma once
#include "t_scene.h"
#include <array>
#include <map>
#include <optional>

// A writer for USD crate files: it lays out the six structural sections and the value encodings the reader decodes, with an
// LZ4 encoder and the integer coder behind them. The tests describe a scene, write it, and damage exactly the table they want.
namespace tests::scene::crate {

inline constexpr uint64_t crateHead = 88;       // the bootstrap; the data area starts right after it
inline constexpr uint64_t arrayBit = uint64_t{1} << 63, inlineBit = uint64_t{1} << 62, packedBit = uint64_t{1} << 61,
                          editBit = uint64_t{1} << 60;

// The value types of the ValueReps.
namespace vt {
inline constexpr unsigned Bool = 1, Int = 3, UInt = 4, Float = 8, Double = 9, String = 10, Token = 11, Asset = 12,
                          Matrix4d = 15, Quatd = 16, Quatf = 17, Quath = 18, Vec3d = 23, Vec3f = 24, Vec3h = 25,
                          Dictionary = 31, TokenVector = 41, Specifier = 42, TimeSamples = 46, Blocked = 51;
}

// A ValueRep: flags, type, and either the value itself (inlined) or the offset of its data.
inline uint64_t repOf(unsigned type, uint64_t payload = 0, uint64_t flags = 0) {
    return flags | (uint64_t{type} << 48) | (payload & 0xFFFFFFFFFFFFull);
}

inline void addBytes(Buffer& out, Bytes more) { out.insert(out.end(), more.begin(), more.end()); }
inline void addNumber(Buffer& out, uint64_t value, size_t width) {
    for (size_t i = 0; i < width; ++i) out.push_back(static_cast<std::byte>((value >> (8 * i)) & 255));
}
inline uint64_t numberAt(Bytes data, size_t at, size_t width) {
    uint64_t value = 0;
    for (size_t i = 0; i < width && at + i < data.size(); ++i) value |= uint64_t{std::to_integer<uint8_t>(data[at + i])} << (8 * i);
    return value;
}

// The bits of a half-precision float; normal values and zero only.
inline uint16_t halfBits(float value) {
    if (value == 0) return 0;
    const auto bits = std::bit_cast<uint32_t>(value);
    const auto exponent = static_cast<uint32_t>(static_cast<int>((bits >> 23) & 255) - 127 + 15);
    return static_cast<uint16_t>(((bits >> 16) & 0x8000) | (exponent << 10) | ((bits >> 13) & 0x3FF));
}

// ---- LZ4 and the integer coder ---------------------------------------------------------------------------------
// The bytes that follow a token nibble of 15: the rest of the length in steps of 255.
inline void lz4Extension(Buffer& out, size_t length) {
    for (length -= 15; length >= 255; length -= 255) out.push_back(std::byte{255});
    out.push_back(static_cast<std::byte>(length));
}
// One LZ4 sequence: literals, then a match of `matchLength` bytes (4 or more) `offset` bytes back. Without a match it is the
// closing sequence of a block.
inline void lz4Sequence(Buffer& out, Bytes literals, size_t matchLength = 0, size_t offset = 0) {
    const size_t extra = matchLength ? matchLength - 4 : 0;
    out.push_back(static_cast<std::byte>((std::min<size_t>(literals.size(), 15) << 4) | std::min<size_t>(extra, 15)));
    if (literals.size() >= 15) lz4Extension(out, literals.size());
    addBytes(out, literals);
    if (!matchLength) return;
    addNumber(out, offset, 2);
    if (extra >= 15) lz4Extension(out, extra);
}
// A greedy LZ4 block encoder that follows the end-of-block rules of the format; `matches` false writes literals only.
inline Buffer lz4Encode(Bytes in, bool matches = true) {
    Buffer out;
    size_t anchor = 0;
    if (matches && in.size() >= 13) {
        const auto word = [&](size_t i) {
            uint32_t w;
            std::memcpy(&w, in.data() + i, sizeof w);
            return w;
        };
        std::vector<uint32_t> last(4096, UINT32_MAX);
        for (size_t i = 0; i + 12 <= in.size();) {
            const uint32_t here = word(i);
            uint32_t& slot = last[(here * 2654435761u) >> 20];
            const uint32_t candidate = slot;
            slot = static_cast<uint32_t>(i);
            if (candidate == UINT32_MAX || i - candidate > 65535 || word(candidate) != here) {
                ++i;
                continue;
            }
            size_t length = 4;
            while (i + length < in.size() - 5 && in[candidate + length] == in[i + length]) ++length;
            lz4Sequence(out, in.subspan(anchor, i - anchor), length, i - candidate);
            i += length;
            anchor = i;
        }
    }
    lz4Sequence(out, in.subspan(anchor));
    return out;
}
// TfFastCompression: a chunk count (0 for a single block), then every chunk as an int32 size and its own LZ4 block.
inline Buffer fastEncode(Bytes in, bool matches = true, unsigned chunks = 0) {
    Buffer out;
    if (!chunks) {
        out.push_back(std::byte{0});
        addBytes(out, lz4Encode(in, matches));
        return out;
    }
    out.push_back(static_cast<std::byte>(chunks));
    const size_t each = (in.size() + chunks - 1) / chunks;
    for (unsigned c = 0; c < chunks; ++c) {
        const size_t begin = std::min(in.size(), size_t{c} * each), end = std::min(in.size(), begin + each);
        const Buffer block = lz4Encode(in.subspan(begin, end - begin), matches);
        addNumber(out, block.size(), 4);
        addBytes(out, block);
    }
    return out;
}

struct IntPacking {
    int width = 1;                      // the narrowest delta code a value may use: 1 = int8, 2 = int16, 3 = int32
    std::optional<int32_t> common;      // the delta that needs no payload; the most frequent one by default
    bool matches = true;                // LZ4 matches, or literals only
    unsigned chunks = 0;                // fast-compression chunks; 0 is a single block
};

// Usd_IntegerCompression: the common delta, two bits per value that say how its delta is stored, then the stored deltas.
inline Buffer packInts(const std::vector<uint32_t>& values, const IntPacking& packing = {}) {
    std::vector<uint32_t> deltas;
    uint32_t previous = 0;
    for (const uint32_t value : values) {
        deltas.push_back(value - previous);
        previous = value;
    }
    uint32_t common = 0;
    if (packing.common) {
        common = static_cast<uint32_t>(*packing.common);
    } else {
        std::map<uint32_t, size_t> seen;
        size_t best = 0;
        for (const uint32_t delta : deltas)
            if (const size_t n = ++seen[delta]; n > best) {
                best = n;
                common = delta;
            }
    }
    Buffer codes((values.size() * 2 + 7) / 8), payload;
    for (size_t i = 0; i < deltas.size(); ++i) {
        unsigned code = 0;
        if (deltas[i] != common) {
            const auto delta = static_cast<int32_t>(deltas[i]);
            code = delta >= -128 && delta <= 127 ? 1u : delta >= -32768 && delta <= 32767 ? 2u : 3u;
            code = std::max(code, static_cast<unsigned>(packing.width));
            addNumber(payload, deltas[i], code == 1 ? 1 : code == 2 ? 2 : 4);
        }
        codes[i / 4] |= static_cast<std::byte>(code << (2 * (i % 4)));
    }
    Buffer out;
    addNumber(out, common, 4);
    addBytes(out, codes);
    addBytes(out, payload);
    return out;
}
// A column of integers as the sections store it: the size of the packed block, then the block; nothing at all when empty.
inline Buffer intColumn(const std::vector<uint32_t>& values, const IntPacking& packing = {}) {
    Buffer out;
    if (values.empty()) {
        addNumber(out, 0, 8);
        return out;
    }
    const Buffer block = fastEncode(packInts(values, packing), packing.matches, packing.chunks);
    addNumber(out, block.size(), 8);
    addBytes(out, block);
    return out;
}

// ---- The file --------------------------------------------------------------------------------------------------
struct CrateField {
    std::string name;
    uint64_t rep = 0;
};
// A spec in a tree: a prim (spec 6), an attribute (1), the pseudo-root (7), a variant (10) or a variant set (11).
struct CrateNode {
    std::string name;                   // empty for the pseudo-root
    bool property = false;
    uint32_t spec = 6;
    std::vector<CrateField> fields;
    std::vector<CrateNode> kids;
};
// A node after flattening: the path jump says how the next entries relate (-2 leaf, -1 child only, 0 sibling only,
// otherwise the child follows and the sibling comes `jump` entries later).
struct CrateEntry {
    std::string name;
    bool property = false;
    int32_t jump = -2;
    uint32_t kind = 6;
    std::vector<CrateField> fields;
};
// The decoded form of the six structural sections, so that a test can damage one table and write the file again.
struct CrateTables {
    std::vector<std::string> tokens;
    std::vector<uint32_t> strings, fieldTokens, fieldSets, pathIds, pathElements, pathJumps, specPaths, specSets, specKinds;
    std::vector<uint64_t> fieldReps;
    uint64_t pathTotal = 0;
};
using CrateSections = std::vector<std::pair<std::string, Buffer>>;

class CrateWriter {
public:
    IntPacking packing;
    unsigned patch = 0;

    explicit CrateWriter(unsigned minor = 8, unsigned major = 0) : major_(major), minor_(minor) { tokenIndex(""); }

    [[nodiscard]] const Buffer& data() const noexcept { return data_; }

    uint32_t tokenIndex(std::string_view text) {
        if (const auto found = tokenIds_.find(text); found != tokenIds_.end()) return found->second;
        tokens_.emplace_back(text);
        return tokenIds_.emplace(std::string(text), static_cast<uint32_t>(tokens_.size() - 1)).first->second;
    }
    uint32_t stringIndex(std::string_view text) {
        const uint32_t token = tokenIndex(text);
        if (const auto found = std::ranges::find(strings_, token); found != strings_.end())
            return static_cast<uint32_t>(found - strings_.begin());
        strings_.push_back(token);
        return static_cast<uint32_t>(strings_.size() - 1);
    }

    // Raw bytes in the data area; returns their offset in the file.
    uint64_t place(Bytes raw) {
        const uint64_t at = crateHead + data_.size();
        addBytes(data_, raw);
        return at;
    }

    // ---- ValueReps
    uint64_t tokenValue(std::string_view text) { return repOf(vt::Token, tokenIndex(text), inlineBit); }
    uint64_t stringValue(std::string_view text) { return repOf(vt::String, stringIndex(text), inlineBit); }
    uint64_t assetValue(std::string_view text) { return repOf(vt::Asset, tokenIndex(text), inlineBit); }
    static uint64_t specifier(unsigned kind) { return repOf(vt::Specifier, kind, inlineBit); }
    static uint64_t boolean(bool on) { return repOf(vt::Bool, on ? 1 : 0, inlineBit); }
    static uint64_t blocked() { return repOf(vt::Blocked, 0, inlineBit); }
    // Floats and doubles are inlined as float bits.
    static uint64_t inlineFloat(unsigned type, float value) { return repOf(type, std::bit_cast<uint32_t>(value), inlineBit); }
    static uint64_t inlineInt(unsigned type, int32_t value) { return repOf(type, static_cast<uint32_t>(value), inlineBit); }
    // Vectors and matrices are inlined as int8 components (a matrix as its diagonal).
    static uint64_t inlineComponents(unsigned type, std::initializer_list<int> parts) {
        uint64_t payload = 0;
        unsigned shift = 0;
        for (const int part : parts) {
            payload |= uint64_t{static_cast<uint8_t>(part)} << shift;
            shift += 8;
        }
        return repOf(type, payload, inlineBit);
    }
    // A scalar, vector, matrix or quaternion stored in the data area (quaternions as x, y, z, w).
    uint64_t stored(unsigned type, const std::vector<double>& parts) {
        Buffer raw;
        for (const double part : parts) {
            if (type == vt::Float || type == vt::Vec3f || type == vt::Quatf) addNumber(raw, std::bit_cast<uint32_t>(static_cast<float>(part)), 4);
            else if (type == vt::Vec3h || type == vt::Quath) addNumber(raw, halfBits(static_cast<float>(part)), 2);
            else addNumber(raw, std::bit_cast<uint64_t>(part), 8);
        }
        return repOf(type, place(raw));
    }
    // An array: the rank (before 0.5), the count (32 bits before 0.7, else 64), then the elements. `count` is what the header
    // declares; it may differ from the elements that follow.
    uint64_t array(unsigned type, Bytes elements, uint64_t count, uint64_t flags = 0) {
        Buffer raw;
        if (minor_ < 5) addNumber(raw, 1, 4);
        addNumber(raw, count, minor_ < 7 ? 4 : 8);
        addBytes(raw, elements);
        return repOf(type, place(raw), arrayBit | flags);
    }
    uint64_t points(const std::vector<double>& xyz, unsigned type = vt::Vec3f, uint64_t flags = 0) {
        Buffer raw;
        for (const double v : xyz) {
            if (type == vt::Vec3d) addNumber(raw, std::bit_cast<uint64_t>(v), 8);
            else if (type == vt::Vec3h) addNumber(raw, halfBits(static_cast<float>(v)), 2);
            else addNumber(raw, std::bit_cast<uint32_t>(static_cast<float>(v)), 4);
        }
        return array(type, raw, xyz.size() / 3, flags);
    }
    // An int array; `packed` compresses it the way the writer of 0.5 and later does for 16 elements or more.
    uint64_t ints(const std::vector<int32_t>& values, bool packed = false, uint64_t flags = 0, unsigned type = vt::Int) {
        if (packed && minor_ >= 5 && values.size() >= 16) {
            std::vector<uint32_t> words;
            for (const int32_t v : values) words.push_back(static_cast<uint32_t>(v));
            return array(type, intColumn(words, packing), values.size(), packedBit | flags);
        }
        Buffer raw;
        for (const int32_t v : values) addNumber(raw, static_cast<uint32_t>(v), 4);
        return array(type, raw, values.size(), flags);
    }
    // An int array flagged as compressed whose payload is whatever the caller made of it.
    uint64_t packedInts(uint64_t count, Bytes payload, unsigned type = vt::Int) { return array(type, payload, count, packedBit); }
    uint64_t tokenArray(const std::vector<std::string>& names) {
        Buffer raw;
        for (const auto& name : names) addNumber(raw, tokenIndex(name), 4);
        return array(vt::Token, raw, names.size());
    }
    uint64_t tokenVector(const std::vector<std::string>& names) {
        Buffer raw;
        addNumber(raw, names.size(), 8);
        for (const auto& name : names) addNumber(raw, tokenIndex(name), 4);
        return repOf(vt::TokenVector, place(raw));
    }
    // A time-sampled value: the times, then one ValueRep per sample.
    uint64_t timeSamples(const std::vector<uint64_t>& samples) {
        Buffer times;
        for (size_t i = 0; i < samples.size(); ++i) addNumber(times, std::bit_cast<uint64_t>(static_cast<double>(i)), 8);
        const uint64_t timesRep = array(vt::Double, times, samples.size());
        Buffer raw;
        addNumber(raw, 8, 8);
        addNumber(raw, timesRep, 8);
        addNumber(raw, 8, 8);
        addNumber(raw, samples.size(), 8);
        for (const uint64_t sample : samples) addNumber(raw, sample, 8);
        return repOf(vt::TimeSamples, place(raw));
    }
    // A dictionary of values that are already ValueReps.
    uint64_t dictionary(const std::vector<std::pair<std::string, uint64_t>>& entries) {
        Buffer raw;
        addNumber(raw, entries.size(), 8);
        for (const auto& [key, rep] : entries) {
            addNumber(raw, stringIndex(key), 4);
            addNumber(raw, 8, 8);
            addNumber(raw, rep, 8);
        }
        return repOf(vt::Dictionary, place(raw));
    }

    // ---- Tables
    // Flattens a tree into path entries, parents before children.
    static void flatten(const CrateNode& node, bool sibling, std::vector<CrateEntry>& out) {
        const size_t at = out.size();
        out.push_back({node.name, node.property, 0, node.spec, node.fields});
        for (size_t i = 0; i < node.kids.size(); ++i) flatten(node.kids[i], i + 1 < node.kids.size(), out);
        const bool child = !node.kids.empty();
        const auto span = static_cast<int32_t>(out.size() - at);
        out[at].jump = child && sibling ? span : child ? -1 : sibling ? 0 : -2;
    }
    // The tables for a list of entries: one path and one spec per entry, fields and field sets shared.
    CrateTables build(const std::vector<CrateEntry>& entries) {
        CrateTables t;
        std::map<std::pair<std::string, uint64_t>, uint32_t> fieldIds;
        std::map<std::vector<uint32_t>, uint32_t> setIds;
        for (size_t i = 0; i < entries.size(); ++i) {
            const CrateEntry& entry = entries[i];
            std::vector<uint32_t> set;
            for (const CrateField& field : entry.fields) {
                const auto [found, fresh] = fieldIds.try_emplace({field.name, field.rep}, static_cast<uint32_t>(t.fieldTokens.size()));
                if (fresh) {
                    t.fieldTokens.push_back(tokenIndex(field.name));
                    t.fieldReps.push_back(field.rep);
                }
                set.push_back(found->second);
            }
            const auto [known, added] = setIds.try_emplace(set, static_cast<uint32_t>(t.fieldSets.size()));
            if (added) {
                t.fieldSets.insert(t.fieldSets.end(), set.begin(), set.end());
                t.fieldSets.push_back(UINT32_MAX);
            }
            const auto token = static_cast<int32_t>(tokenIndex(entry.name));
            t.pathIds.push_back(static_cast<uint32_t>(i));
            t.pathElements.push_back(static_cast<uint32_t>(entry.property ? -token : token));
            t.pathJumps.push_back(static_cast<uint32_t>(entry.jump));
            t.specPaths.push_back(static_cast<uint32_t>(i));
            t.specSets.push_back(known->second);
            t.specKinds.push_back(entry.kind);
        }
        t.pathTotal = entries.size();
        t.tokens = tokens_;
        t.strings = strings_;
        return t;
    }
    CrateTables tables(const CrateNode& root) {
        std::vector<CrateEntry> entries;
        flatten(root, false, entries);
        return build(entries);
    }

    // ---- Sections and file
    [[nodiscard]] static CrateSections encode(const CrateTables& t, const IntPacking& how = {}) {
        CrateSections out;
        {
            Buffer chars, body;
            for (const auto& token : t.tokens) {
                addBytes(chars, bytes(token));
                chars.push_back(std::byte{0});
            }
            const Buffer packed = fastEncode(chars, how.matches, how.chunks);
            addNumber(body, t.tokens.size(), 8);
            addNumber(body, chars.size(), 8);
            addNumber(body, packed.size(), 8);
            addBytes(body, packed);
            out.emplace_back("TOKENS", std::move(body));
        }
        {
            Buffer body;
            addNumber(body, t.strings.size(), 8);
            for (const uint32_t index : t.strings) addNumber(body, index, 4);
            out.emplace_back("STRINGS", std::move(body));
        }
        {
            Buffer body, reps;
            addNumber(body, t.fieldTokens.size(), 8);
            addBytes(body, intColumn(t.fieldTokens, how));
            for (const uint64_t rep : t.fieldReps) addNumber(reps, rep, 8);
            const Buffer packed = fastEncode(reps, how.matches, how.chunks);
            addNumber(body, packed.size(), 8);
            addBytes(body, packed);
            out.emplace_back("FIELDS", std::move(body));
        }
        {
            Buffer body;
            addNumber(body, t.fieldSets.size(), 8);
            addBytes(body, intColumn(t.fieldSets, how));
            out.emplace_back("FIELDSETS", std::move(body));
        }
        {
            Buffer body;
            addNumber(body, t.pathTotal, 8);
            addNumber(body, t.pathIds.size(), 8);
            addBytes(body, intColumn(t.pathIds, how));
            addBytes(body, intColumn(t.pathElements, how));
            addBytes(body, intColumn(t.pathJumps, how));
            out.emplace_back("PATHS", std::move(body));
        }
        {
            Buffer body;
            addNumber(body, t.specPaths.size(), 8);
            addBytes(body, intColumn(t.specPaths, how));
            addBytes(body, intColumn(t.specSets, how));
            addBytes(body, intColumn(t.specKinds, how));
            out.emplace_back("SPECS", std::move(body));
        }
        return out;
    }
    // The bootstrap, the data area, the sections and the table of contents; `tocOffset` replaces the offset the bootstrap holds.
    [[nodiscard]] Buffer assemble(const CrateSections& sections, std::optional<uint64_t> tocOffset = {}) const {
        Buffer image(crateHead);
        std::memcpy(image.data(), "PXR-USDC", 8);
        image[8] = static_cast<std::byte>(major_);
        image[9] = static_cast<std::byte>(minor_);
        image[10] = static_cast<std::byte>(patch);
        addBytes(image, data_);
        std::vector<std::array<uint64_t, 2>> ranges;
        for (const auto& [name, body] : sections) {
            ranges.push_back({image.size(), body.size()});
            addBytes(image, body);
        }
        const uint64_t toc = image.size();
        addNumber(image, sections.size(), 8);
        for (size_t i = 0; i < sections.size(); ++i) {
            Buffer name(16);
            std::memcpy(name.data(), sections[i].first.data(), std::min<size_t>(sections[i].first.size(), 16));
            addBytes(image, name);
            addNumber(image, ranges[i][0], 8);
            addNumber(image, ranges[i][1], 8);
        }
        put(image, 16, tocOffset.value_or(toc), 8);
        return image;
    }
    Buffer file(const CrateNode& root) { return assemble(encode(tables(root), packing)); }

private:
    unsigned major_, minor_;
    std::vector<std::string> tokens_;
    std::map<std::string, uint32_t, std::less<>> tokenIds_;
    std::vector<uint32_t> strings_;
    Buffer data_;
};

// A file together with the writer and tables it came from, so that a test can damage a table and write the file again.
struct BuiltCrate {
    CrateWriter writer;
    CrateTables tables;
    [[nodiscard]] CrateSections sections(const IntPacking& packing = {}) const { return CrateWriter::encode(tables, packing); }
    [[nodiscard]] Buffer file(const IntPacking& packing = {}) const { return writer.assemble(sections(packing)); }
};

inline Buffer& sectionBody(CrateSections& sections, std::string_view name) {
    for (auto& [title, body] : sections)
        if (title == name) return body;
    throw std::runtime_error("no section " + std::string(name));
}

// A section of an assembled file.
struct CrateRange {
    std::string name;
    uint64_t start = 0, size = 0;
    size_t entry = 0;                   // where its table-of-contents entry begins
};
inline std::vector<CrateRange> crateToc(Bytes file) {
    std::vector<CrateRange> out;
    if (file.size() < crateHead + 8) return out;
    const uint64_t toc = numberAt(file, 16, 8);
    if (toc > file.size() - 8) return out;
    const uint64_t count = std::min<uint64_t>(numberAt(file, static_cast<size_t>(toc), 8), 64);
    for (uint64_t i = 0; i < count; ++i) {
        const auto entry = static_cast<size_t>(toc + 8 + i * 32);
        if (entry + 32 > file.size()) break;
        std::string name(reinterpret_cast<const char*>(file.data() + entry), 16);
        name.resize(name.find('\0') == std::string::npos ? name.size() : name.find('\0'));
        out.push_back({name, numberAt(file, entry + 16, 8), numberAt(file, entry + 24, 8), entry});
    }
    return out;
}

// ---- Nodes -----------------------------------------------------------------------------------------------------
// A `def` prim of the given type (none when empty); `kids` holds its attributes and child prims.
inline CrateNode def(CrateWriter& c, std::string name, std::string_view type, std::vector<CrateNode> kids = {},
                     std::vector<CrateField> fields = {}, unsigned specifier = 0) {
    std::vector<CrateField> all{{"specifier", CrateWriter::specifier(specifier)}};
    if (!type.empty()) all.push_back({"typeName", c.tokenValue(type)});
    all.insert(all.end(), fields.begin(), fields.end());
    return {.name = std::move(name), .spec = 6, .fields = std::move(all), .kids = std::move(kids)};
}
inline CrateNode attribute(std::string name, uint64_t value, std::string_view field = "default") {
    return {.name = std::move(name), .property = true, .spec = 1, .fields = {{std::string(field), value}}};
}
inline CrateNode attributeOf(std::string name, std::vector<CrateField> fields) {
    return {.name = std::move(name), .property = true, .spec = 1, .fields = std::move(fields)};
}
// The pseudo-root: the layer metadata and the top-level prims.
inline CrateNode layerRoot(std::vector<CrateNode> prims, std::vector<CrateField> fields = {}) {
    return {.name = "", .spec = 7, .fields = std::move(fields), .kids = std::move(prims)};
}
// A Mesh prim; `extra` adds attributes or children.
inline CrateNode meshPrim(CrateWriter& c, std::string name, const Poly& shape, bool packed = false,
                          std::vector<CrateNode> extra = {}, unsigned pointType = vt::Vec3f) {
    std::vector<int32_t> counts, indices;
    for (const auto& face : shape.faces) {
        counts.push_back(static_cast<int32_t>(face.size()));
        for (const int i : face) indices.push_back(i);
    }
    std::vector<CrateNode> kids;
    kids.push_back(attribute("points", c.points(shape.points, pointType)));
    kids.push_back(attribute("faceVertexCounts", c.ints(counts, packed)));
    kids.push_back(attribute("faceVertexIndices", c.ints(indices, packed)));
    for (auto& kid : extra) kids.push_back(std::move(kid));
    return def(c, std::move(name), "Mesh", std::move(kids));
}

// A Z-up layer: /Root (an Xform) holding /Root/Box, a quad box of 2 x 4 x 6 (8 vertices, 12 triangles). Its entries are, in
// order: 0 the pseudo-root, 1 Root, 2 Box, 3 points, 4 faceVertexCounts, 5 faceVertexIndices.
inline BuiltCrate builtBox(unsigned minor = 8, bool packed = false) {
    CrateWriter c(minor);
    CrateNode mesh = meshPrim(c, "Box", box(2, 4, 6), packed);
    CrateNode root = layerRoot({def(c, "Root", "Xform", {std::move(mesh)})}, {{"upAxis", c.tokenValue("Z")}});
    CrateTables tables = c.tables(root);
    return {std::move(c), std::move(tables)};
}
inline Buffer boxFile(unsigned minor = 8, bool packed = false) { return builtBox(minor, packed).file(); }

// `xforms` Xforms inside each other around one mesh, written as a flat list of entries (no deep trees to destroy).
inline Buffer deepFile(size_t xforms) {
    CrateWriter c;
    const Poly shape = box(2, 2, 2);
    std::vector<int32_t> counts, indices;
    for (const auto& face : shape.faces) {
        counts.push_back(static_cast<int32_t>(face.size()));
        for (const int i : face) indices.push_back(i);
    }
    const std::vector<CrateField> xform{{"specifier", CrateWriter::specifier(0)}, {"typeName", c.tokenValue("Xform")}};
    const std::vector<CrateField> mesh{{"specifier", CrateWriter::specifier(0)}, {"typeName", c.tokenValue("Mesh")}};
    std::vector<CrateEntry> entries;
    entries.push_back({"", false, -1, 7, {}});
    for (size_t i = 0; i < xforms; ++i) entries.push_back({"X", false, -1, 6, xform});
    entries.push_back({"Deep", false, -1, 6, mesh});
    entries.push_back({"points", true, 0, 1, {{"default", c.points(shape.points)}}});
    entries.push_back({"faceVertexCounts", true, 0, 1, {{"default", c.ints(counts)}}});
    entries.push_back({"faceVertexIndices", true, -2, 1, {{"default", c.ints(indices)}}});
    return c.assemble(CrateWriter::encode(c.build(entries), c.packing));
}

}
