#pragma once
#include "scene_source.h"

#include <functional>

// USD layers (text, crate, package) and the part they share: a list of prims that is turned into triangles.
#if ENABLE_EXTRA_3D
namespace eve::scene {
[[nodiscard]] bool isUsda(Bytes prefix);
[[nodiscard]] bool isCrate(Bytes prefix);
// Each throws Corrupt only when the header is not the expected one; later damage and limits end up in Scene::notes.
[[nodiscard]] Scene readUsda(const Source& source, const Limits& limits, const Deadline& deadline);
[[nodiscard]] Scene readCrate(const Source& source, const Limits& limits, const Deadline& deadline);
// A layer of either kind, found by its header.
[[nodiscard]] Scene readUsd(const Source& source, const Limits& limits, const Deadline& deadline);
// A package: its first layer is read with readUsd(); `files` and `textures` describe the whole archive.
[[nodiscard]] Scene readUsdz(std::shared_ptr<IByteStream> stream, const Limits& limits, const Deadline& deadline);

namespace usd {
inline constexpr size_t maxPrims = 200'000;

enum class Shape : uint8_t { none, mesh, cube, sphere, cylinder, cone, capsule };
[[nodiscard]] Shape shapeOf(std::string_view typeName);

// A prim that draws something, or only carries a transform for its children. Readers add parents before children.
struct Prim {
    int32_t parent = -1;
    Shape shape = Shape::none;
    bool hidden = false;        // invisible, inactive, guide or proxy: neither the prim nor its children are drawn
    bool leftHanded = false;
    bool resetStack = false;    // the parent's transform does not apply
    char axis = 'Z';
    std::optional<double> size, radius, height;
    Affine local;
    // Where a reader finds the points, the face vertex counts and the face vertex indices (0: none).
    std::array<uint64_t, 3> at{};
    uint8_t sampled = 0;        // bit i: at[i] is a time-sampled attribute
};

struct MeshData {
    std::vector<geom::Point> points;
    std::vector<int32_t> counts, indices;
};
// Fills one mesh prim; throws Corrupt, TooLarge or Unsupported. The deadline is the one the drawing runs under.
using Loader = std::function<void(const Prim&, MeshData&, const Deadline&)>;

// Runs one step of a reader: damage and limits become notes. True when the step ran out of time.
template<class Step> [[nodiscard]] bool guarded(Scene& scene, Step&& step) {
    try {
        step();
    } catch (const Corrupt&) {
        scene.notes |= noteDamaged;
    } catch (const Timeout&) {
        scene.notes |= notePartial;
        return true;
    } catch (const TooLarge&) {
        scene.notes |= noteTooLarge;
    } catch (const Unsupported&) {
        scene.notes |= noteEncoding;
    } catch (const std::bad_alloc&) {
        scene.notes |= noteTooLarge;
    }
    return false;
}

// "xformOp:translate", "xformOp:rotateXYZ:offset", ... with the attribute's numbers (a matrix is 16 numbers, row by row;
// a quaternion is w, x, y, z).
[[nodiscard]] std::optional<Affine> xformOp(std::string_view attribute, std::span<const double> values);

// The transform operators of one prim and the order they apply in (xformOpOrder).
class XformStack {
public:
    void set(std::string_view attribute, std::span<const double> values);
    void order(std::vector<std::string> names);
    [[nodiscard]] Affine local(bool& resetStack) const;
private:
    std::vector<std::pair<std::string, Affine>> ops_;
    std::vector<std::string> order_;
};

// Places every visible mesh and shape and hands it to the collector.
void draw(Collector& out, std::span<const Prim> prims, const Loader& load);

// Draws the prims into scene.mesh and fills the totals. A reader that ran out of time (`late`) gets a short grace
// period to draw what it did find.
void render(Scene& scene, const Limits& limits, const Deadline& deadline, bool late, std::span<const Prim> prims,
            const Loader& load);
}
}
#endif
