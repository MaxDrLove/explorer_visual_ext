#include "scene_usd.h"

#include <unordered_set>

#if ENABLE_EXTRA_3D
namespace eve::scene {
namespace {
constexpr Dialect usd = Dialect::usd;
constexpr size_t maxNames = 256;

bool startsWith(Bytes bytes, size_t at, std::string_view text) {
    return bytes.size() >= at + text.size() && std::memcmp(bytes.data() + at, text.data(), text.size()) == 0;
}

size_t headerAt(Bytes bytes) { return startsWith(bytes, 0, "\xEF\xBB\xBF") ? 3 : 0; }

// The parser starts after a byte order mark, or the mark would be read as a statement swallowing the layer metadata.
size_t bomLength(const Source& source) {
    return headerAt(source.bytes(0, static_cast<size_t>(std::min<uint64_t>(source.size(), 3))));
}

bool oneOf(std::string_view word, std::initializer_list<std::string_view> words) {
    return std::find(words.begin(), words.end(), word) != words.end();
}

// A text layer read in two passes: the first records the prims, their transforms and where their arrays are written
// (whatever the order of the statements); the second reads the arrays of the prims that are drawn.
class Parser {
public:
    Parser(const Source& source, const Limits& limits, const Deadline& deadline, Scene& scene)
        : source_(source), limits_(limits), scene_(scene), in_(source, deadline, bomLength(source)) {}

    void run() {
        text::skipSpace(in_, usd);
        if (in_.peek() == '(') layerMetadata();
        for (;;) {
            text::skipSpace(in_, usd);
            if (in_.peek() < 0) break;
            const std::string word = text::word(in_, usd);
            if (word == "def" || word == "over" || word == "class") {
                prim(word, -1, 0);
            } else if (word.empty()) {
                in_.get();
            } else {
                statement();
            }
        }
        scene_.textures = std::max<uint64_t>(scene_.textures, textures_.size());
    }

    [[nodiscard]] std::span<const usd::Prim> prims() const noexcept { return prims_; }

    void load(const usd::Prim& prim, usd::MeshData& mesh, const Deadline& deadline) const {
        if (prim.at[0]) {
            std::vector<float> flat;
            values(deadline, prim, 0, flat);
            if (flat.size() % 3) corrupt("Points are not triples");
            mesh.points.resize(flat.size() / 3);
            for (size_t i = 0; i < mesh.points.size(); ++i) mesh.points[i] = {flat[3 * i], flat[3 * i + 1], flat[3 * i + 2]};
        }
        if (prim.at[1]) values(deadline, prim, 1, mesh.counts);
        if (prim.at[2]) values(deadline, prim, 2, mesh.indices);
    }

private:
    struct Frame {
        usd::Prim prim;
        usd::XformStack xform;
        std::array<bool, 3> direct{};   // slot i has a plain value, which wins over time samples
        std::vector<std::string> directOps;
    };

    // Statements the grammar allows that this reader has no use for: skip a name, "=" and a value.
    void statement() {
        text::skipSpace(in_, usd);
        text::skipValue(in_, usd);
        text::skipSpace(in_, usd);
        if (in_.peek() != '=') return;
        in_.get();
        text::skipValue(in_, usd);
    }

    std::string token() {
        text::skipSpace(in_, usd);
        const int c = in_.peek();
        if (c == '"' || c == '\'') return text::quoted(in_, 256);
        if (text::wordChar(c, usd)) return text::word(in_, usd, 256);
        text::skipValue(in_, usd);
        return {};
    }

    void strings(std::vector<std::string>& out) {
        text::skipSpace(in_, usd);
        if (in_.peek() != '[') {
            text::skipValue(in_, usd);
            return;
        }
        in_.get();
        for (;;) {
            text::skipSpace(in_, usd);
            const int c = in_.peek();
            if (c < 0) return;
            if (c == ']') {
                in_.get();
                return;
            }
            if (c == '"' || c == '\'') {
                auto name = text::quoted(in_, 256);
                if (out.size() < maxNames) out.push_back(std::move(name));
            } else if (c == ',') {
                in_.get();
            } else {
                text::skipValue(in_, usd);
            }
        }
    }

    void dictionary() {
        in_.get();
        for (;;) {
            text::skipSpace(in_, usd);
            const int c = in_.peek();
            if (c < 0) return;
            if (c == '}') {
                in_.get();
                return;
            }
            const std::string type = text::word(in_, usd, 64);
            if (type.empty()) {
                text::skipValue(in_, usd);
                continue;
            }
            text::skipSpace(in_, usd);
            if (in_.peek() == '[') {
                in_.get();
                text::skipSpace(in_, usd);
                if (in_.peek() == ']') in_.get();
                text::skipSpace(in_, usd);
            }
            const std::string key = token();
            text::skipSpace(in_, usd);
            if (in_.peek() != '=') continue;
            in_.get();
            text::skipSpace(in_, usd);
            const int v = in_.peek();
            if (type == "string" && key == "creator" && (v == '"' || v == '\'')) scene_.generator = text::quoted(in_, 128);
            else text::skipValue(in_, usd);
        }
    }

    void layerMetadata() {
        in_.get();
        for (;;) {
            text::skipSpace(in_, usd);
            const int c = in_.peek();
            if (c < 0) return;
            if (c == ')') {
                in_.get();
                return;
            }
            std::string key = text::word(in_, usd, 64);
            if (oneOf(key, {"prepend", "append", "delete", "add", "reorder"})) {
                text::skipSpace(in_, usd);
                key = text::word(in_, usd, 64);
            }
            text::skipSpace(in_, usd);
            if (key.empty() || in_.peek() != '=') {
                text::skipValue(in_, usd);     // a bare documentation string, or something unexpected
                continue;
            }
            in_.get();
            text::skipSpace(in_, usd);
            if (key == "upAxis") {
                const std::string axis = token();
                if (axis == "X" || axis == "Y" || axis == "Z") {
                    scene_.up = axis[0];
                    scene_.upStated = true;
                }
            } else if (key == "metersPerUnit") {
                std::vector<double> v;
                (void)text::numbers(in_, v, 1, usd);
                if (!v.empty() && v[0] > 0 && std::isfinite(v[0])) scene_.metersPerUnit = v[0];
            } else if (key == "customLayerData" && in_.peek() == '{') {
                dictionary();
            } else if (key == "doc") {
                const std::string doc = token();
                if (scene_.generator.empty() && doc.starts_with("Blender")) scene_.generator = doc.substr(0, 128);
            } else {
                if (key == "subLayers") scene_.notes |= noteReferences;
                text::skipValue(in_, usd);
            }
        }
    }

    void primMetadata(Frame* frame) {
        in_.get();
        for (;;) {
            text::skipSpace(in_, usd);
            const int c = in_.peek();
            if (c < 0) return;
            if (c == ')') {
                in_.get();
                return;
            }
            std::string key = text::word(in_, usd, 64);
            if (oneOf(key, {"prepend", "append", "delete", "add", "reorder"})) {
                text::skipSpace(in_, usd);
                key = text::word(in_, usd, 64);
            }
            text::skipSpace(in_, usd);
            if (key.empty() || in_.peek() != '=') {
                text::skipValue(in_, usd);
                continue;
            }
            in_.get();
            text::skipSpace(in_, usd);
            if (oneOf(key, {"references", "payload", "variantSets"})) scene_.notes |= noteReferences;
            if (key == "active" && frame) {
                if (token() == "false") frame->prim.hidden = true;
            } else {
                text::skipValue(in_, usd);
            }
        }
    }

    void prim(const std::string& keyword, int32_t parent, size_t depth) {
        text::skipSpace(in_, usd);
        std::string type;
        if (text::wordChar(in_.peek(), usd)) type = text::word(in_, usd, 64);
        text::skipSpace(in_, usd);
        if (in_.peek() == '"' || in_.peek() == '\'') (void)text::quoted(in_, 256);
        text::skipSpace(in_, usd);
        const bool keep = keyword == "def" && depth <= limits_.depth && prims_.size() < usd::maxPrims;
        if (keyword == "def" && !keep) scene_.notes |= notePartial;
        Frame frame;
        if (keep) {
            ++scene_.objects;
            if (type == "Material") ++scene_.materials;
            frame.prim.parent = parent;
            frame.prim.shape = usd::shapeOf(type);
        }
        if (in_.peek() == '(') primMetadata(keep ? &frame : nullptr);
        text::skipSpace(in_, usd);
        if (in_.peek() != '{') return;
        if (!keep) {
            text::skipValue(in_, usd);
            return;
        }
        in_.get();
        const size_t index = prims_.size();
        prims_.push_back(frame.prim);
        body(frame, static_cast<int32_t>(index), depth);
        bool reset = false;
        frame.prim.local = frame.xform.local(reset);
        frame.prim.resetStack = reset;
        prims_[index] = frame.prim;
    }

    void body(Frame& frame, int32_t index, size_t depth) {
        for (;;) {
            text::skipSpace(in_, usd);
            const int c = in_.peek();
            if (c < 0) {
                scene_.notes |= noteDamaged;
                return;
            }
            if (c == '}') {
                in_.get();
                return;
            }
            const std::string word = text::word(in_, usd, 64);
            if (word.empty()) {
                in_.get();
            } else if (word == "def" || word == "over" || word == "class") {
                prim(word, index, depth + 1);
            } else if (word == "variantSet") {
                scene_.notes |= noteReferences;
                statement();
            } else {
                property(word, frame);
            }
        }
    }

    void property(std::string word, Frame& frame) {
        while (oneOf(word, {"custom", "uniform", "varying", "config", "prepend", "append", "delete", "add", "reorder"})) {
            text::skipSpace(in_, usd);
            const std::string next = text::word(in_, usd, 64);
            if (word == "reorder" && (next == "nameChildren" || next == "properties")) {
                text::skipSpace(in_, usd);
                if (in_.peek() == '=') {
                    in_.get();
                    text::skipValue(in_, usd);
                }
                return;
            }
            word = next;
        }
        if (word.empty()) return;
        text::skipSpace(in_, usd);
        if (word == "rel") {
            (void)text::word(in_, usd, 256);
            text::skipSpace(in_, usd);
            if (in_.peek() == '=') {
                in_.get();
                text::skipValue(in_, usd);
            }
        } else if (in_.peek() == '=') {     // a list edit without a type: prepend apiSchemas = [...]
            attribute(std::move(word), frame);
        } else {
            if (in_.peek() == '[') {    // the type is an array: point3f[]
                in_.get();
                text::skipSpace(in_, usd);
                if (in_.peek() == ']') in_.get();
                text::skipSpace(in_, usd);
            }
            std::string name = text::word(in_, usd, 256);
            if (!name.empty()) attribute(std::move(name), frame);
        }
        text::skipSpace(in_, usd);
        if (in_.peek() == '(') text::skipValue(in_, usd);   // property metadata
    }

    void attribute(std::string name, Frame& frame) {
        constexpr std::string_view samples = ".timeSamples";
        const bool sampled = name.size() > samples.size() && name.ends_with(samples);
        if (sampled) name.resize(name.size() - samples.size());
        text::skipSpace(in_, usd);
        if (in_.peek() != '=') return;
        in_.get();
        text::skipSpace(in_, usd);
        const uint64_t where = in_.position() + 1;
        const auto slot = [&](size_t i) {
            if (sampled && frame.direct[i]) return;
            frame.prim.at[i] = where;
            frame.direct[i] = !sampled;
            frame.prim.sampled = static_cast<uint8_t>(sampled ? frame.prim.sampled | (1u << i) : frame.prim.sampled & ~(1u << i));
        };
        if (name == "points") {
            slot(0);
        } else if (name == "faceVertexCounts") {
            slot(1);
        } else if (name == "faceVertexIndices") {
            slot(2);
        } else if (name == "xformOpOrder" && !sampled) {
            std::vector<std::string> order;
            strings(order);
            frame.xform.order(std::move(order));
            return;
        } else if (name.starts_with("xformOp:") && name.find('.') == std::string::npos) {
            std::vector<double> v;
            if (sampled) (void)first(v, 16);
            else (void)text::numbers(in_, v, 16, usd);
            const auto known = std::find(frame.directOps.begin(), frame.directOps.end(), name) != frame.directOps.end();
            if (!sampled && frame.directOps.size() < 64) frame.directOps.push_back(name);
            if (!sampled || !known) frame.xform.set(name, v);
            return;
        } else if ((name == "size" || name == "radius" || name == "height") && !sampled) {
            std::vector<double> v;
            (void)text::numbers(in_, v, 1, usd);
            if (!v.empty() && std::isfinite(v[0])) (name == "size" ? frame.prim.size : name == "radius" ? frame.prim.radius : frame.prim.height) = v[0];
            return;
        } else if (!sampled && oneOf(name, {"axis", "orientation", "visibility", "purpose"})) {
            const std::string value = token();
            if (name == "axis" && (value == "X" || value == "Y" || value == "Z")) frame.prim.axis = value[0];
            else if (name == "orientation") frame.prim.leftHanded = value == "leftHanded";
            else if (name == "visibility" && value == "invisible") frame.prim.hidden = true;
            else if (name == "purpose" && (value == "guide" || value == "proxy")) frame.prim.hidden = true;
            return;
        } else if (name == "inputs:file" && !sampled && in_.peek() == '@') {
            in_.get();
            std::string path;
            for (int c; (c = in_.get()) >= 0 && c != '@' && c != '\n';)
                if (path.size() < 512) path.push_back(static_cast<char>(c));
            if (textures_.size() < 100'000) textures_.insert(std::move(path));
            return;
        }
        text::skipValue(in_, usd);
    }

    // The first sample of a time-sampled attribute: { time: value, ... }.
    bool first(std::vector<double>& out, size_t cap) {
        if (in_.peek() != '{') {
            text::skipValue(in_, usd);
            return true;
        }
        in_.get();
        text::skipSpace(in_, usd);
        double time;
        bool whole = false;
        if (text::number(in_, time)) {
            text::skipSpace(in_, usd);
            if (in_.peek() == ':') {
                in_.get();
                whole = text::numbers(in_, out, cap, usd);
            }
        }
        for (;;) {
            text::skipSpace(in_, usd);
            const int c = in_.peek();
            if (c < 0) return whole;
            if (c == '}') {
                in_.get();
                return whole;
            }
            text::skipValue(in_, usd);
        }
    }

    template<class T> void values(const Deadline& deadline, const usd::Prim& prim, size_t slot, std::vector<T>& out) const {
        TextReader reader(source_, deadline, prim.at[slot] - 1);
        if (prim.sampled >> slot & 1) {
            if (reader.peek() != '{') return;
            reader.get();
            text::skipSpace(reader, usd);
            double time;
            if (!text::number(reader, time)) return;
            text::skipSpace(reader, usd);
            if (reader.get() != ':') return;
        }
        if (!text::numbers(reader, out, limits_.array / sizeof(T), usd)) throw TooLarge{};
    }

    const Source& source_;
    const Limits& limits_;
    Scene& scene_;
    TextReader in_;
    std::vector<usd::Prim> prims_;
    std::unordered_set<std::string> textures_;
};
}

bool isUsda(Bytes prefix) { return startsWith(prefix, headerAt(prefix), "#usda"); }

Scene readUsda(const Source& source, const Limits& limits, const Deadline& deadline) {
    Scene scene;
    const Buffer head = source.bytes(0, static_cast<size_t>(std::min<uint64_t>(source.size(), 256)));
    if (!isUsda(head)) corrupt("Not a USD text file");
    const std::string_view line(reinterpret_cast<const char*>(head.data()) + headerAt(head) + 5,
                                head.size() - headerAt(head) - 5);
    std::string version;
    for (const char c : line.substr(0, line.find('\n'))) {
        if (std::isdigit(static_cast<unsigned char>(c)) || c == '.') version.push_back(c);
        else if (!version.empty()) break;
    }
    scene.format = version.empty() ? "USDA" : "USDA " + version;
    Parser parser(source, limits, deadline, scene);
    const bool late = usd::guarded(scene, [&] { parser.run(); });
    usd::render(scene, limits, deadline, late, parser.prims(),
                [&](const usd::Prim& prim, usd::MeshData& mesh, const Deadline& drawing) { parser.load(prim, mesh, drawing); });
    return scene;
}
}
#endif
