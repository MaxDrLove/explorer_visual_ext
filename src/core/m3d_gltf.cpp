#include "m3d.h"
#include "tools.h"
#include <nlohmann/json.hpp>
#include <charconv>
#include <cmath>
#include <cstring>
#include <map>
#include <optional>
#include <set>

// glTF 2.0: .glb (binary container), .gltf (JSON with data URIs) and .vrm (glTF with avatar metadata).
#if ENABLE_EXTRA_3D
namespace eve::m3d {
namespace {
using json = nlohmann::json;

constexpr uint32_t kChunkJson = 0x4E4F534A, kChunkBin = 0x004E4942;
constexpr uint64_t kMaxJson = 32 * MiB;             // JSON text of a GLB
constexpr size_t kJsonDepth = 64, kJsonValues = 3'000'000;
constexpr uint64_t kMaxDecoded = 64 * MiB;          // all base64 buffers together
constexpr uint64_t kWindow = 4 * MiB;               // bytes per ranged read while decoding accessors
constexpr size_t kMaxInstances = 100'000, kMaxWork = 2'000'000;
constexpr size_t kMaxSkins = 64;                    // skins whose bind pose is resolved (each reads its inverse bind matrices)

const json* child(const json& o, std::string_view key) {
    if (!o.is_object()) return nullptr;
    const auto it = o.find(key);
    return it == o.end() ? nullptr : &*it;
}
const json* entry(const json* array, int64_t index) {
    if (!array || !array->is_array() || index < 0 || static_cast<uint64_t>(index) >= array->size()) return nullptr;
    return &(*array)[static_cast<size_t>(index)];
}
int64_t integer(const json* j, int64_t fallback) {
    if (!j) return fallback;
    if (j->is_number_unsigned()) return static_cast<int64_t>(std::min<uint64_t>(j->get<uint64_t>(), INT64_MAX));
    if (j->is_number_integer()) return j->get<int64_t>();
    if (j->is_number_float()) {
        const double v = j->get<double>();
        if (std::isfinite(v) && v == std::floor(v) && std::abs(v) < 9e15) return static_cast<int64_t>(v);
    }
    return fallback;
}
double real(const json* j, double fallback) {
    return j && j->is_number() ? j->get<double>() : fallback;
}
std::string_view string(const json* j) {
    return j && j->is_string() ? std::string_view(j->get_ref<const std::string&>()) : std::string_view{};
}
size_t count(const json* array) { return array && array->is_array() ? array->size() : 0; }

struct Blob {
    size_t offset, length;      // payload of a data URI inside the JSON text
};
struct Prepared {
    std::string json;
    std::vector<Blob> blobs;
};

// One pass over the JSON text: checks nesting and size, and cuts long "data:" strings out so that the parsed
// document does not hold a second copy of the embedded buffers. The cut strings become "@<blob index>".
Prepared prepare(std::string_view text) {
    Prepared out;
    out.json.reserve(std::min<size_t>(text.size(), 1 * MiB));
    size_t depth = 0, values = 0, copied = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '{' || c == '[') {
            THROW_HR_IF(WINCODEC_ERR_BADIMAGE, ++depth > kJsonDepth);
            ++values;
        } else if (c == '}' || c == ']') {
            if (depth) --depth;
        } else if (c == ',') {
            THROW_HR_IF(WINCODEC_ERR_BADIMAGE, ++values > kJsonValues);
        } else if (c == '"') {
            const size_t start = i + 1;
            i = start;
            while (i < text.size() && text[i] != '"') i += text[i] == '\\' ? 2 : 1;
            THROW_HR_IF(WINCODEC_ERR_BADIMAGE, i >= text.size());
            if (i - start > 4096 && text.compare(start, 5, "data:") == 0) {
                out.json.append(text.substr(copied, start - copied));
                out.json.append(std::format("@{}", out.blobs.size()));
                out.blobs.push_back({start, i - start});
                copied = i;
            }
        }
    }
    out.json.append(text.substr(copied));
    return out;
}

int componentSize(int type) {
    switch (type) {
    case 5120: case 5121: return 1;
    case 5122: case 5123: return 2;
    case 5125: case 5126: return 4;
    default: return 0;
    }
}
int typeWidth(std::string_view type) {
    if (type == "SCALAR") return 1;
    if (type == "VEC2") return 2;
    if (type == "VEC3") return 3;
    if (type == "VEC4" || type == "MAT2") return 4;
    if (type == "MAT3") return 9;
    if (type == "MAT4") return 16;
    return 0;
}
float component(int type, bool normalized, const std::byte* p) {
    switch (type) {
    case 5120: { const auto v = static_cast<int8_t>(p[0]); return normalized ? std::max(v / 127.0f, -1.0f) : v; }
    case 5121: { const auto v = std::to_integer<uint8_t>(p[0]); return normalized ? v / 255.0f : v; }
    case 5122: { int16_t v; std::memcpy(&v, p, 2); return normalized ? std::max(v / 32767.0f, -1.0f) : v; }
    case 5123: { uint16_t v; std::memcpy(&v, p, 2); return normalized ? v / 65535.0f : v; }
    case 5125: { uint32_t v; std::memcpy(&v, p, 4); return normalized ? static_cast<float>(v / 4294967295.0) : static_cast<float>(v); }
    default: { float v; std::memcpy(&v, p, 4); return v; }
    }
}
UINT srgb(const json* color) {
    if (!color || !color->is_array() || color->size() < 3) return Mesh::clay;
    float c[3];
    for (size_t i = 0; i < 3; ++i) c[i] = std::clamp(static_cast<float>(real(&(*color)[i], 1.0)), 0.0f, 1.0f);
    if (c[0] > 0.97f && c[1] > 0.97f && c[2] > 0.97f) return Mesh::clay;     // white: the texture decides, and we draw none
    UINT rgb = 0;
    for (int i = 0; i < 3; ++i) {
        const float s = c[i] <= 0.0031308f ? 12.92f * c[i] : 1.055f * std::pow(c[i], 1 / 2.4f) - 0.055f;
        rgb = (rgb << 8) | static_cast<UINT>(std::clamp(s * 255.0f + 0.5f, 40.0f, 255.0f));
    }
    return rgb;
}

// The points that `list` refers to, in their order, with `list` renumbered to match; empty when every point is used.
std::optional<std::vector<Point>> pack(std::span<const Point> points, std::vector<UINT>& list) {
    constexpr UINT unused = UINT_MAX;
    std::vector<UINT> renumber(points.size(), unused);
    size_t kept = 0;
    for (const UINT i : list) {
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, i >= points.size());
        kept += renumber[i] == unused;
        renumber[i] = 0;
    }
    if (kept == points.size()) return std::nullopt;
    std::vector<Point> out;
    out.reserve(kept);
    for (size_t i = 0; i < points.size(); ++i)
        if (renumber[i] != unused) {
            renumber[i] = static_cast<UINT>(out.size());
            out.push_back(points[i]);
        }
    for (UINT& i : list) i = renumber[i];
    return out;
}

struct Access {
    int64_t view = -1;
    uint64_t offset = 0, count = 0;
    int component = 0, width = 0;
    bool normalized = false, sparse = false, box = false;
    Point lo{}, hi{};
};
struct View {
    int64_t buffer = -1;
    uint64_t offset = 0, length = 0, stride = 0;
    bool compressed = false;
};
struct Source {
    enum class Kind { unresolved, missing, chunk, data } kind = Kind::unresolved;
    uint64_t length = 0;
    Buffer bytes;
};

class Gltf {
public:
    explicit Gltf(const Document& doc) : doc_(doc) {}
    Result<Model> load();

private:
    const Document& doc_;
    Buffer text_;                       // the JSON text; blobs point into it
    std::vector<Blob> blobs_;
    json root_;
    uint64_t chunkBase_ = 0, chunkLength_ = 0;
    bool hasChunk_ = false, vrm0_ = false;
    std::vector<Source> sources_;
    std::vector<View> views_;
    uint64_t decoded_ = 0;
    Buffer window_;
    uint64_t windowAt_ = 0;
    size_t work_ = 0, decodedPoints_ = 0, poseWork_ = 0;
    bool compressed_ = false, external_ = false;
    std::vector<int32_t> parents_;      // parent of every node (-1 for a root), built with the first skin
    std::map<int64_t, std::optional<Mat>> poses_;
    int64_t sharedAt_ = -1;             // the primitives of a mesh often share one POSITION accessor: it is decoded once
    std::vector<Point> shared_;

    void open();
    void describe(Model& model);
    void meta(Model& model);
    std::vector<std::pair<int64_t, Mat>> instances();
    void findParents();
    std::optional<Mat> globalOf(int64_t node);
    std::optional<Mat> skinPose(int64_t skin);
    std::optional<Mat> bindPose(int64_t skin);
    void drawMesh(int64_t meshIndex, std::span<const Mat> mats, Sink& sink, Model& model);
    std::optional<Access> accessor(int64_t index, bool position);
    Source& source(int64_t buffer);
    bool readable(const Access& a);
    Bytes bytes(int64_t buffer, uint64_t offset, uint64_t length);
    template<class F> void forEach(const Access& a, uint64_t elementSize, F&& f);
    std::vector<Point> positions(const Access& a);
    std::vector<UINT> indices(const Access& a);
    UINT color(int64_t material);
    static Mat nodeMatrix(const json& node);
};

void Gltf::open() {
    const uint64_t size = doc_.stream->size();
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, size > 256 * MiB);
    if (doc_.data.size() >= 4 && std::memcmp(doc_.data.data(), "glTF", 4) == 0) {
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, doc_.data.size() < 20 || number(doc_.data, 4, 4, true) != 2);
        const uint64_t jsonLength = number(doc_.data, 12, 4, true);
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, number(doc_.data, 16, 4, true) != kChunkJson || jsonLength > kMaxJson ||
                                              20 + jsonLength > size);
        auto chunk = doc_.stream->read(20, static_cast<size_t>(jsonLength));
        if (!chunk) THROW_HR(chunk.error().hr);
        text_ = std::move(*chunk);
        const uint64_t next = 20 + ((jsonLength + 3) & ~uint64_t{3});
        if (next + 8 <= size) {
            auto head = doc_.stream->read(next, 8);
            if (!head) THROW_HR(head.error().hr);
            if (number(*head, 4, 4, true) == kChunkBin) {
                hasChunk_ = true;
                chunkBase_ = next + 8;
                chunkLength_ = std::min<uint64_t>(number(*head, 0, 4, true), size - chunkBase_);
            }
        }
    } else {
        auto all = readAll(doc_, kMaxText);
        if (!all) THROW_HR(all.error().hr);
        text_ = std::move(*all);
    }
    std::string_view view = chars(text_);
    if (view.starts_with("\xEF\xBB\xBF")) view.remove_prefix(3);
    const auto prepared = prepare(view);
    blobs_ = prepared.blobs;
    // Blob offsets refer to `view`; keep the text alive and shift them past a BOM.
    if (view.data() != chars(text_).data())
        for (auto& b : blobs_) b.offset += 3;
    root_ = json::parse(prepared.json.begin(), prepared.json.end());
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, !root_.is_object() || !child(root_, "asset"));
}

Source& Gltf::source(int64_t buffer) {
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, buffer < 0 || static_cast<uint64_t>(buffer) >= sources_.size());
    auto& s = sources_[static_cast<size_t>(buffer)];
    if (s.kind != Source::Kind::unresolved) return s;
    s.kind = Source::Kind::missing;
    const json* b = entry(child(root_, "buffers"), buffer);
    const auto declared = static_cast<uint64_t>(std::max<int64_t>(integer(child(*b, "byteLength"), 0), 0));
    const auto uri = string(child(*b, "uri"));
    if (uri.empty()) {
        if (buffer == 0 && hasChunk_) {
            s.kind = Source::Kind::chunk;
            s.length = std::min(declared, chunkLength_);
        }
        return s;
    }
    std::string_view payload;
    if (uri.size() > 1 && uri[0] == '@' && uri.find_first_not_of("0123456789", 1) == std::string_view::npos) {
        size_t index = 0;
        std::from_chars(uri.data() + 1, uri.data() + uri.size(), index);
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, index >= blobs_.size());
        std::string_view text = chars(text_);
        payload = text.substr(blobs_[index].offset, blobs_[index].length);
    } else if (uri.starts_with("data:")) {
        payload = uri;
    } else {
        external_ = true;
        return s;
    }
    const auto comma = payload.find(',');
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, comma == std::string_view::npos || comma > 200);
    if (payload.substr(0, comma).find(";base64") == std::string_view::npos) return s;
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, decoded_ >= kMaxDecoded);
    auto data = base64Decode(payload.substr(comma + 1), static_cast<size_t>(kMaxDecoded - decoded_));
    if (!data) THROW_HR(data.error().hr);
    decoded_ += data->size();
    s.kind = Source::Kind::data;
    s.length = std::min<uint64_t>(declared, data->size());
    s.bytes = std::move(*data);
    return s;
}

Bytes Gltf::bytes(int64_t buffer, uint64_t offset, uint64_t length) {
    auto& s = source(buffer);
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, s.kind != Source::Kind::chunk && s.kind != Source::Kind::data);
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, offset > s.length || length > s.length - offset);
    if (s.kind == Source::Kind::data) return Bytes(s.bytes).subspan(static_cast<size_t>(offset), static_cast<size_t>(length));
    if (offset < windowAt_ || offset + length > windowAt_ + window_.size()) {
        const uint64_t want = std::min<uint64_t>(std::max(length, kWindow), s.length - offset);
        auto part = doc_.stream->read(chunkBase_ + offset, static_cast<size_t>(want));
        if (!part) THROW_HR(part.error().hr);
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, part->size() < length);
        window_ = std::move(*part);
        windowAt_ = offset;
    }
    return Bytes(window_).subspan(static_cast<size_t>(offset - windowAt_), static_cast<size_t>(length));
}

std::optional<Access> Gltf::accessor(int64_t index, bool position) {
    const json* a = entry(child(root_, "accessors"), index);
    if (!a) return std::nullopt;
    Access r;
    r.component = static_cast<int>(integer(child(*a, "componentType"), 0));
    r.width = typeWidth(string(child(*a, "type")));
    const int64_t n = integer(child(*a, "count"), -1);
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, !componentSize(r.component) || !r.width || n < 0 || n > 0xffffffffLL);
    r.count = static_cast<uint64_t>(n);
    r.view = integer(child(*a, "bufferView"), -1);
    r.offset = static_cast<uint64_t>(std::max<int64_t>(integer(child(*a, "byteOffset"), 0), 0));
    r.normalized = child(*a, "normalized") && child(*a, "normalized")->is_boolean() && child(*a, "normalized")->get<bool>();
    r.sparse = child(*a, "sparse") != nullptr;
    if (position) {
        const json* lo = child(*a, "min");
        const json* hi = child(*a, "max");
        if (lo && hi && lo->is_array() && hi->is_array() && lo->size() >= 3 && hi->size() >= 3) {
            float v[6];
            for (size_t i = 0; i < 3; ++i) {
                v[i] = static_cast<float>(real(&(*lo)[i], NAN));
                v[3 + i] = static_cast<float>(real(&(*hi)[i], NAN));
            }
            r.box = std::ranges::all_of(v, [](float f) { return std::isfinite(f) && std::abs(f) < 1e12f; });
            r.lo = {v[0], v[1], v[2]};
            r.hi = {v[3], v[4], v[5]};
        }
    }
    return r;
}

bool Gltf::readable(const Access& a) {
    if (a.view < 0 || a.sparse) return false;
    const json* v = entry(child(root_, "bufferViews"), a.view);
    if (!v) return false;
    const json* ext = child(*v, "extensions");
    if (ext && child(*ext, "EXT_meshopt_compression")) { compressed_ = true; return false; }
    const auto kind = source(integer(child(*v, "buffer"), -1)).kind;
    return kind == Source::Kind::chunk || kind == Source::Kind::data;
}

template<class F> void Gltf::forEach(const Access& a, uint64_t elementSize, F&& f) {
    const json* v = entry(child(root_, "bufferViews"), a.view);
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, !v);
    const int64_t buffer = integer(child(*v, "buffer"), -1);
    const auto viewOffset = static_cast<uint64_t>(std::max<int64_t>(integer(child(*v, "byteOffset"), 0), 0));
    const auto viewLength = static_cast<uint64_t>(std::max<int64_t>(integer(child(*v, "byteLength"), 0), 0));
    const auto declared = static_cast<uint64_t>(std::max<int64_t>(integer(child(*v, "byteStride"), 0), 0));
    const uint64_t stride = declared ? declared : elementSize;
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, stride < elementSize || stride > 65536 || a.offset > viewLength ||
                                           elementSize > viewLength - a.offset);
    if (!a.count) return;
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, (a.count - 1) > (viewLength - a.offset - elementSize) / stride);
    const uint64_t perWindow = std::max<uint64_t>(1, kWindow / stride);
    for (uint64_t first = 0; first < a.count; first += perWindow) {
        const uint64_t n = std::min(perWindow, a.count - first);
        const auto window = bytes(buffer, viewOffset + a.offset + first * stride, (n - 1) * stride + elementSize);
        for (uint64_t i = 0; i < n; ++i) f(first + i, window.data() + i * stride);
    }
}

std::vector<Point> Gltf::positions(const Access& a) {
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, a.width != 3 || a.count > Mesh::maxPoints);
    const auto size = static_cast<uint64_t>(componentSize(a.component));
    std::vector<Point> out;
    out.reserve(static_cast<size_t>(a.count));
    if (a.component == 5126) {
        forEach(a, 3 * size, [&](uint64_t, const std::byte* p) {
            float v[3];
            std::memcpy(v, p, 12);
            out.push_back({v[0], v[1], v[2]});
        });
    } else {
        forEach(a, 3 * size, [&](uint64_t, const std::byte* p) {
            out.push_back({component(a.component, a.normalized, p), component(a.component, a.normalized, p + size),
                           component(a.component, a.normalized, p + 2 * size)});
        });
    }
    return out;
}

std::vector<UINT> Gltf::indices(const Access& a) {
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, a.width != 1 || a.component == 5120 || a.component == 5122 || a.component == 5126 ||
                                           a.count > 3 * Mesh::maxFaces);
    const auto size = static_cast<uint64_t>(componentSize(a.component));
    std::vector<UINT> out;
    out.reserve(static_cast<size_t>(a.count));
    forEach(a, size, [&](uint64_t, const std::byte* p) {
        if (size == 1) out.push_back(std::to_integer<UINT>(p[0]));
        else if (size == 2) { uint16_t v; std::memcpy(&v, p, 2); out.push_back(v); }
        else { uint32_t v; std::memcpy(&v, p, 4); out.push_back(v); }
    });
    return out;
}

UINT Gltf::color(int64_t material) {
    const json* m = entry(child(root_, "materials"), material);
    if (!m) return Mesh::clay;
    if (const json* pbr = child(*m, "pbrMetallicRoughness"))
        if (const json* factor = child(*pbr, "baseColorFactor")) return srgb(factor);
    if (const json* ext = child(*m, "extensions"))
        if (const json* sg = child(*ext, "KHR_materials_pbrSpecularGlossiness"))
            if (const json* factor = child(*sg, "diffuseFactor")) return srgb(factor);
    return Mesh::clay;
}

Mat Gltf::nodeMatrix(const json& node) {
    if (const json* m = child(node, "matrix"); m && m->is_array() && m->size() == 16) {
        float v[16];
        for (size_t i = 0; i < 16; ++i) v[i] = static_cast<float>(real(&(*m)[i], i % 5 == 0 ? 1.0 : 0.0));
        return fromColumnMajor(v);
    }
    const auto vec = [&](std::string_view key, size_t n, const double* fallback, float* out) {
        const json* a = child(node, key);
        for (size_t i = 0; i < n; ++i) out[i] = static_cast<float>(a && a->is_array() && a->size() == n ? real(&(*a)[i], fallback[i]) : fallback[i]);
    };
    float t[3], r[4], s[3];
    vec("translation", 3, std::array{0.0, 0.0, 0.0}.data(), t);
    vec("rotation", 4, std::array{0.0, 0.0, 0.0, 1.0}.data(), r);
    vec("scale", 3, std::array{1.0, 1.0, 1.0}.data(), s);
    return translation(t[0], t[1], t[2]) * fromQuaternion(r[0], r[1], r[2], r[3]) * scaling(s[0], s[1], s[2]);
}

void Gltf::findParents() {
    const json* nodes = child(root_, "nodes");
    parents_.assign(count(nodes), -1);
    for (size_t i = 0; i < parents_.size(); ++i)
        if (const json* kids = child((*nodes)[i], "children"); kids && kids->is_array())
            for (const json& k : *kids) {
                const int64_t c = integer(&k, -1);
                if (c >= 0 && static_cast<size_t>(c) < parents_.size() && parents_[static_cast<size_t>(c)] < 0)
                    parents_[static_cast<size_t>(c)] = static_cast<int32_t>(i);
            }
}

// The matrix of a node times those of its ancestors; empty for a broken or endless chain.
std::optional<Mat> Gltf::globalOf(int64_t node) {
    const json* nodes = child(root_, "nodes");
    Mat world;
    for (size_t steps = 0; node >= 0; ++steps) {
        const json* n = entry(nodes, node);
        if (!n || steps >= kMaxVisits || ++poseWork_ > kMaxWork) return std::nullopt;
        world = nodeMatrix(*n) * world;
        node = parents_[static_cast<size_t>(node)];
    }
    return world;
}

// Where a skinned mesh stands when nothing animates it. The specification places it by its joints, whatever the
// node that carries the mesh says: a joint's world matrix times its inverse bind matrix.
std::optional<Mat> Gltf::skinPose(int64_t skin) {
    if (const auto known = poses_.find(skin); known != poses_.end()) return known->second;
    if (poses_.size() >= kMaxSkins) return std::nullopt;
    return poses_.emplace(skin, bindPose(skin)).first->second;
}

std::optional<Mat> Gltf::bindPose(int64_t skin) {
    const json* s = entry(child(root_, "skins"), skin);
    const json* joints = s ? child(*s, "joints") : nullptr;
    if (!count(joints)) return std::nullopt;
    constexpr size_t kTries = 8;
    std::vector<Mat> inverse;
    const bool hasInverse = child(*s, "inverseBindMatrices") != nullptr;
    if (hasInverse) {
        try {
            const auto a = accessor(integer(child(*s, "inverseBindMatrices"), -1), false);
            // Matrices that cannot be read leave the rest pose standing for the bind pose.
            if (!a || a->width != 16 || a->component != 5126 || !a->count || !readable(*a)) return Mat{};
            Access first = *a;
            first.count = std::min<uint64_t>(a->count, kTries);
            forEach(first, 64, [&](uint64_t, const std::byte* p) {
                float v[16];
                std::memcpy(v, p, sizeof v);
                inverse.push_back(fromColumnMajor(v));
            });
        } catch (const wil::ResultException&) {
            return Mat{};
        }
    }
    if (parents_.empty()) findParents();
    for (size_t k = 0; k < std::min(joints->size(), kTries) && (!hasInverse || k < inverse.size()); ++k) {
        const auto world = globalOf(integer(&(*joints)[k], -1));
        if (!world) continue;
        const Mat m = hasInverse ? *world * inverse[k] : *world;
        const float det = determinant(m);
        if (std::isfinite(det) && std::abs(det) > 1e-18f && std::ranges::all_of(m.m, [](float f) { return std::isfinite(f); })) return m;
    }
    return std::nullopt;
}

std::vector<std::pair<int64_t, Mat>> Gltf::instances() {
    std::vector<std::pair<int64_t, Mat>> out;
    const json* nodes = child(root_, "nodes");
    const size_t nodeCount = count(nodes);
    if (!nodeCount) {
        for (size_t i = 0; i < count(child(root_, "meshes")) && out.size() < kMaxInstances; ++i) out.emplace_back(static_cast<int64_t>(i), Mat{});
        return out;
    }
    std::vector<int64_t> roots;
    const json* scenes = child(root_, "scenes");
    if (count(scenes)) {
        const json* scene = entry(scenes, integer(child(root_, "scene"), 0));
        if (!scene) scene = entry(scenes, 0);
        if (const json* list = child(*scene, "nodes"); list && list->is_array())
            for (const json& n : *list) roots.push_back(integer(&n, -1));
    } else {
        std::vector<bool> referenced(nodeCount);
        for (const json& n : *nodes)
            if (const json* kids = child(n, "children"); kids && kids->is_array())
                for (const json& k : *kids) {
                    const int64_t i = integer(&k, -1);
                    if (i >= 0 && static_cast<size_t>(i) < nodeCount) referenced[static_cast<size_t>(i)] = true;
                }
        for (size_t i = 0; i < nodeCount; ++i) if (!referenced[i]) roots.push_back(static_cast<int64_t>(i));
    }
    struct Item {
        int64_t node;
        Mat world;
        bool leave = false;     // marks the end of a subtree: the node is no longer an ancestor
    };
    std::vector<Item> stack;
    for (auto it = roots.rbegin(); it != roots.rend(); ++it) stack.push_back({*it, Mat{}});
    std::vector<uint8_t> ancestor(nodeCount);
    size_t visits = 0;
    while (!stack.empty() && visits < kMaxVisits && out.size() < kMaxInstances) {
        const Item item = stack.back();
        stack.pop_back();
        const json* node = entry(nodes, item.node);
        if (!node) continue;
        auto& open = ancestor[static_cast<size_t>(item.node)];
        if (item.leave) {
            open = 0;
            continue;
        }
        if (open) continue;     // a node inside its own subtree: the loop is cut
        ++visits;
        open = 1;
        stack.push_back({item.node, Mat{}, true});
        const Mat world = item.world * nodeMatrix(*node);
        const int64_t mesh = integer(child(*node, "mesh"), -1);
        if (mesh >= 0) {
            const auto pose = child(*node, "skin") ? skinPose(integer(child(*node, "skin"), -1)) : std::nullopt;
            out.emplace_back(mesh, pose ? *pose : world);
        }
        if (const json* kids = child(*node, "children"); kids && kids->is_array() && stack.size() + kids->size() <= kMaxVisits)
            for (auto it = kids->rbegin(); it != kids->rend(); ++it) stack.push_back({integer(&*it, -1), world});
    }
    return out;
}

void Gltf::drawMesh(int64_t meshIndex, std::span<const Mat> mats, Sink& sink, Model& model) {
    const json* mesh = entry(child(root_, "meshes"), meshIndex);
    const json* prims = mesh ? child(*mesh, "primitives") : nullptr;
    if (!prims || !prims->is_array()) return;
    std::set<int64_t> counted;      // accessors whose vertices an earlier skipped primitive of this mesh already counted
    for (const json& prim : *prims) {
        const int64_t mode = integer(child(prim, "mode"), 4);
        if (mode < 4 || mode > 6) continue;     // points and lines have no surface
        const json* attributes = child(prim, "attributes");
        const int64_t positionAt = attributes ? integer(child(*attributes, "POSITION"), -1) : -1;
        const auto position = accessor(positionAt, true);
        if (!position || position->width != 3) continue;
        std::optional<Access> index;
        if (const json* i = child(prim, "indices")) {
            index = accessor(integer(i, -1), false);
            THROW_HR_IF(WINCODEC_ERR_BADIMAGE, !index);
        }
        const uint64_t n = index ? index->count : position->count;
        const uint64_t triangles = mode == 4 ? n / 3 : n >= 3 ? n - 2 : 0;
        const UINT rgb = color(integer(child(prim, "material"), -1));
        const json* ext = child(prim, "extensions");
        const bool draco = ext && child(*ext, "KHR_draco_mesh_compression");
        if (draco) compressed_ = true;
        const bool usable = !draco && !sink.full() && decodedPoints_ <= 8 * Mesh::maxPoints && readable(*position) &&
                            (!index || readable(*index)) && position->count <= Mesh::maxPoints && n <= 3 * Mesh::maxFaces;
        std::span<const Point> points;
        std::optional<std::vector<Point>> packed;
        std::vector<UINT> list;
        if (usable) {
            if (sharedAt_ != positionAt) {
                auto fresh = positions(*position);
                decodedPoints_ += position->count;
                shared_ = std::move(fresh);
                sharedAt_ = positionAt;
            }
            points = shared_;
            if (index) list = indices(*index);
            else {
                list.resize(static_cast<size_t>(n));
                for (size_t i = 0; i < list.size(); ++i) list[i] = static_cast<UINT>(i);
            }
            std::vector<UINT> tris;
            tris.reserve(static_cast<size_t>(triangles) * 3);
            if (mode == 4) tris.assign(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(triangles * 3));
            else
                for (size_t k = 0; k < triangles; ++k) {
                    if (mode == 5) {
                        const bool odd = k & 1;
                        tris.insert(tris.end(), {list[k + (odd ? 1 : 0)], list[k + (odd ? 0 : 1)], list[k + 2]});
                    } else tris.insert(tris.end(), {list[0], list[k + 1], list[k + 2]});
                }
            list = std::move(tris);
            if (index) {        // a shared accessor serves several primitives: keep the points this one uses
                packed = pack(points, list);
                if (packed) points = *packed;
            }
        }
        const size_t vertices = counted.insert(positionAt).second ? static_cast<size_t>(position->count) : 0;
        for (const Mat& m : mats) {
            if (++work_ > kMaxWork) {
                sink.forget();
                model.truncated = true;
                return;
            }
            if (usable) {
                sink.add(points, list, m, rgb);
                continue;
            }
            if (position->box) {
                const Bounds b = boxOf(m, position->lo, position->hi);
                sink.skip(vertices, triangles, &b);
            } else sink.skip(vertices, triangles, nullptr);
        }
        sink.forget();
    }
}

void Gltf::meta(Model& model) {
    const json* extensions = child(root_, "extensions");
    if (!extensions) return;
    std::wstring title, author, version, contact, license;
    if (const json* v0 = child(*extensions, "VRM")) {
        vrm0_ = true;
        if (const json* m = child(*v0, "meta")) {
            title = clean(string(child(*m, "title")));
            author = clean(string(child(*m, "author")));
            version = clean(string(child(*m, "version")));
            contact = clean(string(child(*m, "contactInformation")));
            license = clean(string(child(*m, "licenseName")));
            if (license.empty()) license = clean(string(child(*m, "otherLicenseUrl")));
        }
    } else if (const json* v1 = child(*extensions, "VRMC_vrm")) {
        if (const json* m = child(*v1, "meta")) {
            title = clean(string(child(*m, "name")));
            if (const json* authors = child(*m, "authors"); authors && authors->is_array())
                for (const json& a : *authors) {
                    const auto name = clean(string(&a));
                    if (!name.empty()) author += (author.empty() ? L"" : L", ") + name;
                }
            version = clean(string(child(*m, "version")));
            contact = clean(string(child(*m, "contactInformation")));
            license = clean(string(child(*m, "licenseUrl")));
        }
    } else return;
    model.meta = true;
    model.title = title;
    const std::pair<std::wstring_view, const std::wstring*> rows[] = {
        {L"Title", &title}, {L"Author", &author}, {L"Version", &version}, {L"Contact", &contact}, {L"License", &license}};
    for (const auto& [label, value] : rows)
        if (!value->empty()) model.details.push_back({label, *value});
}

void Gltf::describe(Model& model) {
    meta(model);
    if (const json* asset = child(root_, "asset")) {
        if (const auto generator = clean(string(child(*asset, "generator"))); !generator.empty())
            model.details.push_back({L"Generator", generator});
    }
    const std::pair<std::wstring_view, const char*> counts[] = {{L"Nodes", "nodes"}, {L"Meshes", "meshes"},
        {L"Materials", "materials"}, {L"Textures", "textures"}, {L"Animations", "animations"}};
    for (const auto& [label, key] : counts)
        if (const auto n = count(child(root_, key))) model.details.push_back({label, std::to_wstring(n)});
    if (const json* used = child(root_, "extensionsUsed"); used && used->is_array() && !used->empty()) {
        std::string joined;
        for (const json& e : *used) {
            if (joined.size() > 400) break;
            joined += (joined.empty() ? "" : ", ") + std::string(string(&e));
        }
        model.details.push_back({L"Extensions", clean(joined, 200)});
    }
}

Result<Model> Gltf::load() {
    open();
    sources_.resize(count(child(root_, "buffers")));
    Model model;
    Sink sink(model);
    describe(model);
    const auto list = instances();
    std::vector<int64_t> order;
    std::map<int64_t, std::vector<Mat>> perMesh;
    for (const auto& [mesh, m] : list) {
        auto [it, fresh] = perMesh.try_emplace(mesh);
        if (fresh) order.push_back(mesh);
        it->second.push_back(m);
    }
    for (const int64_t mesh : order) drawMesh(mesh, perMesh[mesh], sink, model);
    sink.finish();
    if (model.boxOnly && compressed_) model.notes.push_back(L"Compressed geometry (Draco or meshopt): bounding box shown");
    else if (model.boxOnly && external_) model.notes.push_back(L"External buffer not loaded: bounding box shown");
    else if (model.truncated) model.notes.push_back(L"Some geometry is too large or unsupported and is not drawn");
    if (model.mesh.faces.empty()) return fail("No triangles in model");
    orient(model, Up::y, !vrm0_);
    return model;
}
}

Result<Model> loadGltf(const Document& doc) try {
    return Gltf(doc).load();
} catch (const wil::ResultException& e) {
    return fail("Invalid glTF or GLB file", e.GetErrorCode());
} catch (const nlohmann::json::exception&) {
    return fail("Invalid glTF or GLB file");
} catch (const std::bad_alloc&) {
    return fail("Format size limit exceeded", E_OUTOFMEMORY);
}
}
#endif
