#include "scene_lz4.h"
#include "scene_usd.h"

#include <unordered_set>

// USD crate files (.usdc): the bootstrap, the table of contents and the six structural sections (tokens, strings, fields,
// field sets, paths, specs) are decoded into flat tables; values are read on demand from the offsets their ValueReps hold.
#if ENABLE_EXTRA_3D
namespace eve::scene {
namespace {
constexpr std::string_view magic = "PXR-USDC";
constexpr uint64_t bootstrapSize = 88;
constexpr uint32_t none = UINT32_MAX;
constexpr uint32_t propertyBit = 0x80000000u;
constexpr unsigned oldestMinor = 4, newestMinor = 15;
constexpr size_t maxSections = 64, maxList = 256, maxEntries = 64;
constexpr size_t minCompressed = 16;    // arrays below this many elements are stored as they are

static_assert(sizeof(geom::Point) == 3 * sizeof(float) && std::is_trivially_copyable_v<geom::Point>);

enum Type : unsigned {
    tInt = 3, tUInt = 4, tString = 10, tToken = 11, tAssetPath = 12, tVec3d = 23, tVec3f = 24, tVec3h = 25,
    tDictionary = 31, tTokenVector = 41, tTimeSamples = 46, tValueBlock = 51,
};
enum SpecType : uint32_t { specAttribute = 1, specPrim = 6, specPseudoRoot = 7, specVariant = 10, specVariantSet = 11 };

// The fields and properties this reader looks at; everything else is `other`.
enum class Name : uint8_t {
    other, specifier, typeName, active, value, samples, references, payload, variantSets, upAxis, metersPerUnit,
    layerData, subLayers, documentation, points, counts, indices, opOrder, op, size, radius, height, axis,
    orientation, visibility, purpose, file, unknown = 0xFF,
};

Name classify(std::string_view text) {
    static constexpr std::pair<std::string_view, Name> known[] = {
        {"specifier", Name::specifier}, {"typeName", Name::typeName}, {"active", Name::active},
        {"default", Name::value}, {"timeSamples", Name::samples}, {"references", Name::references},
        {"payload", Name::payload}, {"variantSetNames", Name::variantSets}, {"upAxis", Name::upAxis},
        {"metersPerUnit", Name::metersPerUnit}, {"customLayerData", Name::layerData}, {"subLayers", Name::subLayers},
        {"documentation", Name::documentation}, {"points", Name::points}, {"faceVertexCounts", Name::counts},
        {"faceVertexIndices", Name::indices}, {"xformOpOrder", Name::opOrder}, {"size", Name::size},
        {"radius", Name::radius}, {"height", Name::height}, {"axis", Name::axis}, {"orientation", Name::orientation},
        {"visibility", Name::visibility}, {"purpose", Name::purpose}, {"inputs:file", Name::file},
    };
    if (text.starts_with("xformOp:")) return Name::op;
    for (const auto& [key, name] : known)
        if (text == key) return name;
    return Name::other;
}

// A ValueRep: type, flags and either the value itself (inlined) or the offset of its data.
struct Rep {
    uint64_t bits = 0;
    [[nodiscard]] bool array() const noexcept { return (bits >> 63) & 1; }
    [[nodiscard]] bool inlined() const noexcept { return (bits >> 62) & 1; }
    [[nodiscard]] bool compressed() const noexcept { return (bits >> 61) & 1; }
    [[nodiscard]] bool edit() const noexcept { return (bits >> 60) & 1; }
    [[nodiscard]] unsigned type() const noexcept { return static_cast<unsigned>((bits >> 48) & 0xFF); }
    [[nodiscard]] uint64_t payload() const noexcept { return bits & 0xFFFFFFFFFFFFull; }
    [[nodiscard]] uint32_t low() const noexcept { return static_cast<uint32_t>(bits); }
    [[nodiscard]] explicit operator bool() const noexcept { return bits != 0; }
};

// Layout of the fixed-size value types: components, bytes per component, and the scalar kind
// (u: unsigned byte, i/I: int32/uint32, l/L: int64/uint64, h: half, f: float, d: double).
struct Layout {
    uint8_t components = 0, bytes = 0;
    char kind = 0;
};

constexpr Layout layoutOf(unsigned type) {
    switch (type) {
    case 1: case 2: return {1, 1, 'u'};
    case 3: return {1, 4, 'i'};
    case 4: return {1, 4, 'I'};
    case 5: return {1, 8, 'l'};
    case 6: return {1, 8, 'L'};
    case 7: return {1, 2, 'h'};
    case 8: return {1, 4, 'f'};
    case 9: return {1, 8, 'd'};
    case 13: return {4, 8, 'd'};
    case 14: return {9, 8, 'd'};
    case 15: return {16, 8, 'd'};
    case 16: return {4, 8, 'd'};
    case 17: return {4, 4, 'f'};
    case 18: return {4, 2, 'h'};
    case 19: return {2, 8, 'd'};
    case 20: return {2, 4, 'f'};
    case 21: return {2, 2, 'h'};
    case 22: return {2, 4, 'i'};
    case 23: return {3, 8, 'd'};
    case 24: return {3, 4, 'f'};
    case 25: return {3, 2, 'h'};
    case 26: return {3, 4, 'i'};
    case 27: return {4, 8, 'd'};
    case 28: return {4, 4, 'f'};
    case 29: return {4, 2, 'h'};
    case 30: return {4, 4, 'i'};
    default: return {};
    }
}

double half(uint16_t h) {
    const int exponent = (h >> 10) & 0x1F, fraction = h & 0x3FF;
    double value;
    if (exponent == 0) value = std::ldexp(static_cast<double>(fraction), -24);
    else if (exponent == 31) value = fraction ? std::numeric_limits<double>::quiet_NaN() : std::numeric_limits<double>::infinity();
    else value = std::ldexp(static_cast<double>(1024 + fraction), exponent - 25);
    return h & 0x8000 ? -value : value;
}

template<class T> T load(const std::byte* p) {
    T value;
    std::memcpy(&value, p, sizeof value);
    return value;
}

double scalar(const std::byte* p, char kind) {
    switch (kind) {
    case 'u': return std::to_integer<unsigned>(*p);
    case 'i': return load<int32_t>(p);
    case 'I': return load<uint32_t>(p);
    case 'l': return static_cast<double>(load<int64_t>(p));
    case 'L': return static_cast<double>(load<uint64_t>(p));
    case 'h': return half(load<uint16_t>(p));
    case 'f': return load<float>(p);
    case 'd': return load<double>(p);
    default: return 0;
    }
}

// Sequential reads inside one section.
class Cursor {
public:
    Cursor(const Source& source, uint64_t begin, uint64_t end) : source_(source), at_(begin), end_(end) {}
    template<class T> T get() {
        if (end_ - at_ < sizeof(T)) corrupt("Section ends early");
        const T value = source_.get<T>(at_);
        at_ += sizeof(T);
        return value;
    }
    Buffer bytes(uint64_t count) {
        if (count > end_ - at_) corrupt("Section ends early");
        Buffer out = source_.bytes(at_, static_cast<size_t>(count));
        at_ += count;
        return out;
    }
    [[nodiscard]] uint64_t left() const noexcept { return end_ - at_; }
private:
    const Source& source_;
    uint64_t at_, end_;
};

struct Section {
    uint64_t begin = 0, end = 0;
    bool present = false;
};

class Layer {
public:
    Layer(const Source& source, const Limits& limits, const Deadline& deadline, Scene& scene)
        : source_(source), limits_(limits), deadline_(deadline), scene_(scene) {}

    void bootstrap() {
        if (source_.size() < bootstrapSize) corrupt("File too small");
        std::array<std::byte, bootstrapSize> head;
        source_.read(0, head.data(), head.size());
        major_ = std::to_integer<unsigned>(head[8]);
        minor_ = std::to_integer<unsigned>(head[9]);
        patch_ = std::to_integer<unsigned>(head[10]);
        toc_ = load<int64_t>(head.data() + 16);
        scene_.format = std::format("USDC {}.{}.{}", major_, minor_, patch_);
    }

    [[nodiscard]] bool readable() const noexcept { return major_ == 0 && minor_ >= oldestMinor && minor_ <= newestMinor; }

    void tables() {
        const uint64_t size = source_.size();
        if (toc_ < static_cast<int64_t>(bootstrapSize) || static_cast<uint64_t>(toc_) > size - 8) corrupt("Bad table of contents");
        Cursor toc(source_, static_cast<uint64_t>(toc_), size);
        const auto count = toc.get<uint64_t>();
        if (count > maxSections) corrupt("Too many sections");
        Section tokens, strings, fields, fieldSets, paths, specs;
        for (uint64_t i = 0; i < count; ++i) {
            const auto name = toc.get<std::array<char, 16>>();
            const auto start = toc.get<int64_t>();
            const auto length = toc.get<int64_t>();
            if (start < static_cast<int64_t>(bootstrapSize) || length < 0 || static_cast<uint64_t>(start) > size ||
                static_cast<uint64_t>(length) > size - static_cast<uint64_t>(start))
                corrupt("Section outside the file");
            const std::string_view text(name.data(), strnlen(name.data(), name.size()));
            Section* target = text == "TOKENS" ? &tokens : text == "STRINGS" ? &strings : text == "FIELDS" ? &fields
                            : text == "FIELDSETS" ? &fieldSets : text == "PATHS" ? &paths : text == "SPECS" ? &specs : nullptr;
            if (target) *target = {static_cast<uint64_t>(start), static_cast<uint64_t>(start + length), true};
        }
        for (const Section* section : {&tokens, &strings, &fields, &fieldSets, &paths, &specs})
            if (!section->present) corrupt("Missing section");
        readTokens(cursor(tokens));
        deadline_.now();
        readStrings(cursor(strings));
        readFields(cursor(fields));
        readFieldSets(cursor(fieldSets));
        deadline_.now();
        readPaths(cursor(paths));
        deadline_.now();
        readSpecs(cursor(specs));
    }

    // Walks the prim hierarchy; parents come before their children.
    void stage(std::vector<usd::Prim>& prims) {
        if (root_ == none) corrupt("No root path");
        if (specOf_[root_] != none) layerFields(specOf_[root_]);
        struct Item {
            uint32_t path;
            int32_t parent;
            size_t depth;
        };
        std::vector<Item> todo;
        std::vector<uint32_t> kids;
        const auto schedule = [&](uint32_t path, int32_t parent, size_t depth) {
            kids.clear();
            for (uint32_t c = child_[path]; c != none; c = sibling_[c])
                if (!(element_[c] & propertyBit)) kids.push_back(c);
            for (auto it = kids.rbegin(); it != kids.rend(); ++it) todo.push_back({*it, parent, depth});
        };
        schedule(root_, -1, 0);
        while (!todo.empty()) {
            deadline_.tick();
            const Item item = todo.back();
            todo.pop_back();
            const uint32_t spec = specOf_[item.path];
            if (spec == none) continue;
            if (specKind_[spec] == specVariant || specKind_[spec] == specVariantSet) {
                scene_.notes |= noteReferences;
                continue;
            }
            if (specKind_[spec] != specPrim) continue;
            uint32_t specifier = 0;
            bool active = true;
            std::string_view type;
            eachField(spec, [&](Name name, Rep rep) {
                switch (name) {
                case Name::specifier: specifier = rep.low(); break;
                case Name::active: active = rep.low() != 0; break;
                case Name::typeName:
                    if (rep.type() == tToken && rep.inlined()) type = token(rep.low());
                    break;
                case Name::references:
                case Name::payload:
                case Name::variantSets: scene_.notes |= noteReferences; break;
                default: break;
                }
            });
            if (specifier != 0) continue;   // over and class prims add nothing on their own
            if (item.depth > limits_.depth || prims.size() >= usd::maxPrims) {
                scene_.notes |= notePartial;
                continue;
            }
            usd::Prim prim;
            prim.parent = item.parent;
            prim.shape = usd::shapeOf(type);
            prim.hidden = !active;
            ++scene_.objects;
            if (type == "Material") ++scene_.materials;
            usd::XformStack stack;
            for (uint32_t c = child_[item.path]; c != none; c = sibling_[c])
                if (element_[c] & propertyBit) attribute(c, prim, stack);
            bool reset = false;
            prim.local = stack.local(reset);
            prim.resetStack = reset;
            const auto index = static_cast<int32_t>(prims.size());
            prims.push_back(prim);
            schedule(item.path, index, item.depth + 1);
        }
        scene_.textures = std::max<uint64_t>(scene_.textures, files_.size());
    }

    void points(uint64_t bits, std::vector<geom::Point>& out, const Deadline& deadline) const {
        const Rep rep{bits};
        if (!rep.array() || rep.inlined() || rep.edit() || rep.compressed()) throw Unsupported{};
        size_t bytes;
        switch (rep.type()) {
        case tVec3f: bytes = 12; break;
        case tVec3d: bytes = 24; break;
        case tVec3h: bytes = 6; break;
        default: throw Unsupported{};
        }
        const auto [at, count] = arrayAt(rep, sizeof(geom::Point));
        if (count * bytes > source_.size() - at) corrupt("Array past the end of the file");
        out.resize(static_cast<size_t>(count));
        if (bytes == 12) {
            source_.read(at, out.data(), out.size() * bytes);
            return;
        }
        constexpr size_t chunk = 4096;
        Buffer raw(chunk * bytes);
        for (size_t done = 0; done < out.size(); done += chunk) {
            deadline.now();
            const size_t n = std::min(chunk, out.size() - done);
            source_.read(at + done * bytes, raw.data(), n * bytes);
            const char kind = bytes == 24 ? 'd' : 'h';
            const size_t each = bytes / 3;
            for (size_t i = 0; i < n; ++i) {
                const std::byte* p = raw.data() + i * bytes;
                out[done + i] = {static_cast<float>(scalar(p, kind)), static_cast<float>(scalar(p + each, kind)),
                                 static_cast<float>(scalar(p + 2 * each, kind))};
            }
        }
    }

    void ints(uint64_t bits, std::vector<int32_t>& out) const {
        const Rep rep{bits};
        if (!rep.array() || rep.inlined() || rep.edit() || (rep.type() != tInt && rep.type() != tUInt)) throw Unsupported{};
        const auto [at, count] = arrayAt(rep, 4);
        if (minor_ >= 5 && rep.compressed() && count >= minCompressed) {
            if (source_.size() - at < 8) corrupt("Bad integer block");
            const uint64_t size = source_.get<uint64_t>(at);
            if (size > count * 9 + 1024 || size > source_.size() - at - 8) corrupt("Bad integer block");
            const Buffer in = source_.bytes(at + 8, static_cast<size_t>(size));
            const auto values = decodeInts32(in, static_cast<size_t>(count));
            if (!values) corrupt("Bad integer block");
            out.resize(values->size());
            std::memcpy(out.data(), values->data(), out.size() * 4);
            return;
        }
        if (count * 4 > source_.size() - at) corrupt("Array past the end of the file");
        out.resize(static_cast<size_t>(count));
        source_.read(at, out.data(), out.size() * 4);
    }

private:
    struct ArrayAt {
        uint64_t at = 0, count = 0;
    };

    [[nodiscard]] Cursor cursor(const Section& section) const { return {source_, section.begin, section.end}; }

    [[nodiscard]] std::string_view token(uint32_t index) const {
        if (index >= tokenAt_.size()) corrupt("Token index out of range");
        const auto* p = reinterpret_cast<const char*>(text_.data()) + tokenAt_[index];
        return {p, std::strlen(p)};
    }

    [[nodiscard]] std::string_view string(uint32_t index) const {
        if (index >= strings_.size()) corrupt("String index out of range");
        return token(strings_[index]);
    }

    [[nodiscard]] Name nameOf(uint32_t index) const {
        if (index >= names_.size()) corrupt("Token index out of range");
        if (names_[index] == Name::unknown) names_[index] = classify(token(index));
        return names_[index];
    }

    std::vector<uint32_t> readInts(Cursor& in, uint64_t count) {
        if (count > limits_.nodes) throw TooLarge{};
        const uint64_t size = in.get<uint64_t>();
        if (size > count * 9 + 1024) corrupt("Bad integer block");
        const Buffer packed = in.bytes(size);
        auto values = decodeInts32(packed, static_cast<size_t>(count));
        if (!values) corrupt("Bad integer block");
        return std::move(*values);
    }

    void readTokens(Cursor in) {
        const auto count = in.get<uint64_t>();
        const auto raw = in.get<uint64_t>();
        const auto packed = in.get<uint64_t>();
        if (count > limits_.nodes || raw > limits_.array) throw TooLarge{};
        if (count > raw || packed > raw + raw / 100 + 4096) corrupt("Bad token section");
        auto chars = raw ? fastDecompressed(in.bytes(packed), static_cast<size_t>(raw)) : std::optional<Buffer>(Buffer{});
        if (!chars) corrupt("Bad token block");
        text_ = std::move(*chars);
        text_.push_back(std::byte{0});      // terminates the last token, and stands for any that are missing
        if (text_.size() > 1) text_[text_.size() - 2] = std::byte{0};
        tokenAt_.resize(static_cast<size_t>(count));
        uint64_t at = 0;
        for (auto& slot : tokenAt_) {
            slot = static_cast<uint32_t>(at);
            if (at + 1 < text_.size()) {
                const auto* end = static_cast<const std::byte*>(std::memchr(text_.data() + at, 0, text_.size() - at));
                at = static_cast<uint64_t>(end - text_.data()) + 1;
            } else {
                slot = static_cast<uint32_t>(text_.size() - 1);
            }
        }
        names_.assign(tokenAt_.size(), Name::unknown);
    }

    void readStrings(Cursor in) {
        const auto count = in.get<uint64_t>();
        if (count > limits_.nodes) throw TooLarge{};
        if (count * 4 > in.left()) corrupt("Bad string section");
        strings_.resize(static_cast<size_t>(count));
        for (auto& index : strings_) index = in.get<uint32_t>();
    }

    void readFields(Cursor in) {
        const auto count = in.get<uint64_t>();
        if (count > limits_.nodes) throw TooLarge{};
        fieldToken_ = readInts(in, count);
        for (const uint32_t index : fieldToken_)
            if (index >= tokenAt_.size()) corrupt("Field token out of range");
        const auto size = in.get<uint64_t>();
        if (size > count * 8 + count * 8 / 100 + 4096) corrupt("Bad field values");
        const auto reps = fastDecompressed(in.bytes(size), static_cast<size_t>(count * 8));
        if (!reps) corrupt("Bad field values");
        fieldRep_.resize(static_cast<size_t>(count));
        if (count) std::memcpy(fieldRep_.data(), reps->data(), static_cast<size_t>(count * 8));
    }

    void readFieldSets(Cursor in) {
        const auto count = in.get<uint64_t>();
        fieldSets_ = readInts(in, count);
        if (!fieldSets_.empty()) fieldSets_.back() = none;
    }

    void readPaths(Cursor in) {
        const auto total = in.get<uint64_t>();
        const auto encoded = in.get<uint64_t>();
        if (total > limits_.nodes) throw TooLarge{};
        if (encoded > total) corrupt("Bad path section");
        const auto ids = readInts(in, encoded);
        const auto elements = readInts(in, encoded);
        const auto jumps = readInts(in, encoded);
        element_.assign(static_cast<size_t>(total), 0);
        child_.assign(element_.size(), none);
        sibling_.assign(element_.size(), none);
        std::vector<uint32_t> last(element_.size(), none);
        std::vector<uint8_t> seen(element_.size());
        struct Todo {
            uint64_t entry;
            uint32_t parent;
        };
        std::vector<Todo> todo;
        if (encoded) todo.push_back({0, none});
        while (!todo.empty()) {
            auto [entry, parent] = todo.back();
            todo.pop_back();
            for (bool more = true; more; ++entry) {
                deadline_.tick();
                if (entry >= encoded) corrupt("Path table overrun");
                const uint32_t id = ids[static_cast<size_t>(entry)];
                if (id >= total || seen[id]) corrupt("Bad path index");
                seen[id] = 1;
                const auto element = static_cast<int64_t>(static_cast<int32_t>(elements[static_cast<size_t>(entry)]));
                const auto jump = static_cast<int32_t>(jumps[static_cast<size_t>(entry)]);
                if (parent == none) {
                    root_ = id;
                } else {
                    const uint64_t index = static_cast<uint64_t>(element < 0 ? -element : element);
                    if (index >= tokenAt_.size()) corrupt("Path token out of range");
                    element_[id] = static_cast<uint32_t>(index) | (element < 0 ? propertyBit : 0);
                    if (last[parent] == none) child_[parent] = id;
                    else sibling_[last[parent]] = id;
                    last[parent] = id;
                }
                const bool hasChild = jump > 0 || jump == -1, hasSibling = jump >= 0;
                if (hasChild && hasSibling) {
                    const uint64_t next = entry + static_cast<uint64_t>(jump);
                    if (next >= encoded) corrupt("Bad path jump");
                    todo.push_back({next, parent});
                }
                if (hasChild) parent = id;
                more = hasChild || hasSibling;
            }
        }
    }

    void readSpecs(Cursor in) {
        const auto count = in.get<uint64_t>();
        if (count > limits_.nodes) throw TooLarge{};
        const auto paths = readInts(in, count);
        specSet_ = readInts(in, count);
        const auto kinds = readInts(in, count);
        specKind_.resize(paths.size());
        specOf_.assign(element_.size(), none);
        for (size_t i = 0; i < paths.size(); ++i) {
            if (paths[i] >= specOf_.size() || specSet_[i] >= fieldSets_.size()) corrupt("Spec out of range");
            specKind_[i] = kinds[i];
            if (specOf_[paths[i]] == none) specOf_[paths[i]] = static_cast<uint32_t>(i);
        }
    }

    template<class Fn> void eachField(uint32_t spec, Fn&& fn) const {
        for (size_t i = specSet_[spec]; i < fieldSets_.size(); ++i) {
            const uint32_t field = fieldSets_[i];
            if (field == none) return;
            if (field >= fieldToken_.size()) corrupt("Field out of range");
            fn(nameOf(fieldToken_[field]), Rep{fieldRep_[field]});
        }
    }

    [[nodiscard]] ArrayAt arrayAt(Rep rep, size_t elementSize) const {
        uint64_t at = rep.payload();
        if (!at) return {};
        if (minor_ < 5) at += 4;        // the rank, which is always 1
        uint64_t count;
        if (minor_ < 7) {
            count = source_.get<uint32_t>(at);
            at += 4;
        } else {
            count = source_.get<uint64_t>(at);
            at += 8;
        }
        if (count > limits_.array / elementSize) throw TooLarge{};
        return {at, count};
    }

    // The first sample of a time-sampled value: two relative offsets lead to the times and then to the value reps.
    [[nodiscard]] Rep firstSample(Rep samples) const {
        if (samples.type() != tTimeSamples || samples.inlined() || samples.array()) return {};
        const uint64_t size = source_.size();
        const uint64_t start = samples.payload();
        const auto first = source_.get<int64_t>(start);
        if (first < 8 || static_cast<uint64_t>(first) > size) return {};
        const uint64_t middle = start + static_cast<uint64_t>(first) + 8;
        const auto second = source_.get<int64_t>(middle);
        if (second < 8 || static_cast<uint64_t>(second) > size) return {};
        const uint64_t values = middle + static_cast<uint64_t>(second);
        if (values > size - 8) return {};
        const auto count = source_.get<uint64_t>(values);
        if (!count || count > (size - values - 8) / 8) return {};
        return Rep{source_.get<uint64_t>(values + 8)};
    }

    // The plain value of an attribute, or else its first time sample; none for a blocked value.
    [[nodiscard]] Rep valueOf(uint32_t spec) const {
        Rep plain, sampled;
        eachField(spec, [&](Name name, Rep rep) {
            if (name == Name::value) plain = rep;
            else if (name == Name::samples) sampled = rep;
        });
        if (!plain && sampled) plain = firstSample(sampled);
        return plain.type() == tValueBlock ? Rep{} : plain;
    }

    // Numbers of a scalar, vector, matrix or quaternion (a quaternion comes out as w, x, y, z).
    [[nodiscard]] bool numbers(Rep rep, std::vector<double>& out) const {
        const Layout layout = layoutOf(rep.type());
        if (!layout.components || rep.array() || rep.edit()) return false;
        const bool matrix = rep.type() >= 13 && rep.type() <= 15, quaternion = rep.type() >= 16 && rep.type() <= 18;
        std::array<double, 16> v{};
        if (rep.inlined()) {
            if (quaternion) return false;
            std::array<std::byte, 8> raw;
            std::memcpy(raw.data(), &rep.bits, raw.size());
            if (matrix) {
                const size_t n = rep.type() - 11;
                for (size_t i = 0; i < n; ++i) v[i * n + i] = static_cast<int8_t>(std::to_integer<uint8_t>(raw[i]));
            } else if (layout.components > 1) {
                for (size_t i = 0; i < layout.components; ++i) v[i] = static_cast<int8_t>(std::to_integer<uint8_t>(raw[i]));
            } else {
                const char kind = layout.kind == 'l' ? 'i' : layout.kind == 'L' ? 'I' : layout.kind == 'd' ? 'f' : layout.kind;
                v[0] = scalar(raw.data(), kind);
            }
        } else {
            std::array<std::byte, 128> raw;
            source_.read(rep.payload(), raw.data(), static_cast<size_t>(layout.components) * layout.bytes);
            for (size_t i = 0; i < layout.components; ++i) v[i] = scalar(raw.data() + i * layout.bytes, layout.kind);
            if (quaternion) std::rotate(v.begin(), v.begin() + 3, v.begin() + 4);
        }
        out.assign(v.begin(), v.begin() + layout.components);
        return true;
    }

    [[nodiscard]] std::string_view word(Rep rep) const {
        if (!rep.inlined() || rep.array()) return {};
        if (rep.type() == tToken || rep.type() == tAssetPath) return token(rep.low());
        if (rep.type() == tString) return string(rep.low());
        return {};
    }

    [[nodiscard]] std::vector<std::string> words(Rep rep) const {
        std::vector<std::string> out;
        uint64_t at = 0, count = 0;
        if (rep.type() == tToken && rep.array() && !rep.edit()) {
            std::tie(at, count) = [&] {
                const auto [a, c] = arrayAt(rep, 4);
                return std::pair{a, c};
            }();
        } else if (rep.type() == tTokenVector && !rep.array() && !rep.inlined() && rep.payload()) {
            count = source_.get<uint64_t>(rep.payload());
            at = rep.payload() + 8;
        } else {
            return out;
        }
        if (count * 4 > source_.size() - at) corrupt("Array past the end of the file");
        for (uint64_t i = 0; i < std::min<uint64_t>(count, maxList); ++i)
            out.emplace_back(token(source_.get<uint32_t>(at + i * 4)));
        return out;
    }

    void attribute(uint32_t path, usd::Prim& prim, usd::XformStack& stack) {
        const uint32_t spec = specOf_[path];
        if (spec == none || specKind_[spec] != specAttribute) return;
        const uint32_t tokenIndex = element_[path] & ~propertyBit;
        const Name name = nameOf(tokenIndex);
        if (name == Name::other) return;
        const Rep value = valueOf(spec);
        if (!value) return;
        std::vector<double> v;
        switch (name) {
        case Name::points: prim.at[0] = value.bits; break;
        case Name::counts: prim.at[1] = value.bits; break;
        case Name::indices: prim.at[2] = value.bits; break;
        case Name::opOrder: stack.order(words(value)); break;
        case Name::op:
            if (numbers(value, v)) stack.set(token(tokenIndex), v);
            break;
        case Name::size:
        case Name::radius:
        case Name::height:
            if (numbers(value, v) && !v.empty() && std::isfinite(v[0]))
                (name == Name::size ? prim.size : name == Name::radius ? prim.radius : prim.height) = v[0];
            break;
        case Name::axis: {
            const auto axis = word(value);
            if (axis == "X" || axis == "Y" || axis == "Z") prim.axis = axis[0];
            break;
        }
        case Name::orientation: prim.leftHanded = word(value) == "leftHanded"; break;
        case Name::visibility:
            if (word(value) == "invisible") prim.hidden = true;
            break;
        case Name::purpose:
            if (const auto purpose = word(value); purpose == "guide" || purpose == "proxy") prim.hidden = true;
            break;
        case Name::file:
            if (value.type() == tAssetPath && value.inlined() && !value.array() && files_.size() < 100'000)
                files_.insert(value.low());
            break;
        default: break;
        }
    }

    void layerFields(uint32_t spec) {
        eachField(spec, [&](Name name, Rep rep) {
            switch (name) {
            case Name::upAxis: {
                const auto axis = word(rep);
                if (axis == "X" || axis == "Y" || axis == "Z") {
                    scene_.up = axis[0];
                    scene_.upStated = true;
                }
                break;
            }
            case Name::metersPerUnit: {
                std::vector<double> v;
                if (numbers(rep, v) && !v.empty() && v[0] > 0 && std::isfinite(v[0])) scene_.metersPerUnit = v[0];
                break;
            }
            case Name::layerData: dictionary(rep); break;
            case Name::subLayers: scene_.notes |= noteReferences; break;
            case Name::documentation:
                if (const auto doc = word(rep); scene_.generator.empty() && doc.starts_with("Blender"))
                    scene_.generator = std::string(doc.substr(0, 128));
                break;
            default: break;
            }
        });
    }

    // customLayerData: only the "creator" string is of interest.
    void dictionary(Rep rep) {
        if (rep.type() != tDictionary || rep.inlined() || rep.array() || !rep.payload()) return;
        const uint64_t size = source_.size();
        uint64_t at = rep.payload();
        const auto count = source_.get<uint64_t>(at);
        at += 8;
        for (uint64_t i = 0; i < std::min<uint64_t>(count, maxEntries); ++i) {
            const auto key = source_.get<uint32_t>(at);
            const auto offset = source_.get<int64_t>(at + 4);
            if (offset < 8 || static_cast<uint64_t>(offset) > size) return;
            const uint64_t where = at + 4 + static_cast<uint64_t>(offset);
            if (where > size - 8) return;
            const Rep value{source_.get<uint64_t>(where)};
            if (string(key) == "creator" && value.type() == tString) scene_.generator = std::string(word(value).substr(0, 128));
            at = where + 8;
        }
    }

    const Source& source_;
    const Limits& limits_;
    const Deadline& deadline_;
    Scene& scene_;
    unsigned major_ = 0, minor_ = 0, patch_ = 0;
    int64_t toc_ = 0;
    Buffer text_;
    std::vector<uint32_t> tokenAt_, strings_, fieldToken_, fieldSets_, specSet_, specKind_, specOf_, element_, child_, sibling_;
    std::vector<uint64_t> fieldRep_;
    mutable std::vector<Name> names_;
    uint32_t root_ = none;
    std::unordered_set<uint32_t> files_;
};
}

bool isCrate(Bytes prefix) {
    return prefix.size() >= magic.size() && std::memcmp(prefix.data(), magic.data(), magic.size()) == 0;
}

Scene readCrate(const Source& source, const Limits& limits, const Deadline& deadline) {
    Scene scene;
    const Buffer head = source.bytes(0, static_cast<size_t>(std::min<uint64_t>(source.size(), magic.size())));
    if (!isCrate(head)) corrupt("Not a USD crate file");
    scene.format = "USDC";
    Layer layer(source, limits, deadline, scene);
    std::vector<usd::Prim> prims;
    const bool late = usd::guarded(scene, [&] {
        layer.bootstrap();
        if (!layer.readable()) {
            scene.notes |= noteVersion;
            return;
        }
        layer.tables();
        layer.stage(prims);
    });
    usd::render(scene, limits, deadline, late, prims, [&](const usd::Prim& prim, usd::MeshData& mesh, const Deadline& drawing) {
        if (prim.at[0]) layer.points(prim.at[0], mesh.points, drawing);
        if (prim.at[1]) layer.ints(prim.at[1], mesh.counts);
        if (prim.at[2]) layer.ints(prim.at[2], mesh.indices);
    });
    return scene;
}
}
#endif
