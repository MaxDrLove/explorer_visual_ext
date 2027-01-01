#include "scene_usd.h"

#if ENABLE_EXTRA_3D
namespace eve::scene {
namespace usd {
namespace {
constexpr double pi = 3.14159265358979323846;
constexpr size_t maxOps = 64, maxOrder = 256;

Affine quaternion(double w, double x, double y, double z) {
    const double length = std::sqrt(w * w + x * x + y * y + z * z);
    if (!(length > 1e-12)) return {};
    w /= length;
    x /= length;
    y /= length;
    z /= length;
    Affine a;
    a.r = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w),
           2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
           2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)};
    return a;
}

bool isAxisOrder(std::string_view axes) {
    return axes.size() == 3 && axes.find('X') != std::string_view::npos && axes.find('Y') != std::string_view::npos &&
           axes.find('Z') != std::string_view::npos;
}

struct Solid {
    std::vector<geom::Point> points;
    std::vector<std::array<uint32_t, 3>> faces;
    void point(double x, double y, double z) {
        points.push_back({static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)});
    }
    void face(size_t a, size_t b, size_t c) {
        faces.push_back({static_cast<uint32_t>(a), static_cast<uint32_t>(b), static_cast<uint32_t>(c)});
    }
    void quad(size_t a, size_t b, size_t c, size_t d) {
        face(a, b, c);
        face(a, c, d);
    }
};

void cube(double size, Solid& solid) {
    const double h = size / 2;
    for (unsigned i = 0; i < 8; ++i) solid.point(i & 1 ? h : -h, i & 2 ? h : -h, i & 4 ? h : -h);
    constexpr std::array<std::array<size_t, 4>, 6> quads{{{1, 3, 7, 5}, {0, 4, 6, 2}, {2, 6, 7, 3}, {0, 1, 5, 4},
                                                           {4, 5, 7, 6}, {0, 2, 3, 1}}};
    for (const auto& q : quads) solid.quad(q[0], q[1], q[2], q[3]);
}

using Profile = std::vector<std::pair<double, double>>;   // (radius, height) from the bottom up

// Turns a profile around the Z axis; a ring of radius 0 is a single point.
void revolve(const Profile& profile, unsigned slices, Solid& solid) {
    std::vector<size_t> first(profile.size());
    for (size_t k = 0; k < profile.size(); ++k) {
        first[k] = solid.points.size();
        const auto [radius, height] = profile[k];
        if (radius == 0) {
            solid.point(0, 0, height);
            continue;
        }
        for (unsigned j = 0; j < slices; ++j) {
            const double angle = 2 * pi * j / slices;
            solid.point(radius * std::cos(angle), radius * std::sin(angle), height);
        }
    }
    for (size_t k = 0; k + 1 < profile.size(); ++k) {
        const bool lowPole = profile[k].first == 0, highPole = profile[k + 1].first == 0;
        if (lowPole && highPole) continue;
        for (unsigned j = 0; j < slices; ++j) {
            const unsigned next = (j + 1) % slices;
            if (lowPole) solid.face(first[k], first[k + 1] + next, first[k + 1] + j);
            else if (highPole) solid.face(first[k] + j, first[k] + next, first[k + 1]);
            else solid.quad(first[k] + j, first[k] + next, first[k + 1] + next, first[k + 1] + j);
        }
    }
}

// Axis of the solid: it is built around Z, a cyclic permutation of the coordinates keeps it a rotation.
void orient(Solid& solid, char axis) {
    if (axis == 'Z') return;
    for (auto& p : solid.points) p = axis == 'X' ? geom::Point{p.z, p.x, p.y} : geom::Point{p.y, p.z, p.x};
}

void tessellate(const Prim& prim, Solid& solid) {
    constexpr unsigned slices = 24, rings = 12, caps = 4;
    switch (prim.shape) {
    case Shape::cube:
        cube(prim.size.value_or(2), solid);
        return;
    case Shape::sphere: {
        const double r = prim.radius.value_or(1);
        Profile profile;
        for (unsigned i = 0; i <= rings; ++i) {
            const double angle = -pi / 2 + pi * i / rings;
            profile.emplace_back(i == 0 || i == rings ? 0 : r * std::cos(angle), r * std::sin(angle));
        }
        revolve(profile, slices, solid);
        return;
    }
    case Shape::cylinder:
    case Shape::cone: {
        const double r = prim.radius.value_or(1), h = prim.height.value_or(2) / 2;
        Profile profile{{0, -h}, {r, -h}};
        if (prim.shape == Shape::cylinder) profile.insert(profile.end(), {{r, h}, {0, h}});
        else profile.emplace_back(0, h);
        revolve(profile, slices, solid);
        orient(solid, prim.axis);
        return;
    }
    case Shape::capsule: {
        const double r = prim.radius.value_or(0.5), h = prim.height.value_or(1) / 2;
        Profile profile;
        for (unsigned i = 0; i <= caps; ++i) {
            const double angle = -pi / 2 + pi / 2 * i / caps;
            profile.emplace_back(i == 0 ? 0 : r * std::cos(angle), -h + r * std::sin(angle));
        }
        for (unsigned i = 0; i <= caps; ++i) {
            const double angle = pi / 2 * i / caps;
            profile.emplace_back(i == caps ? 0 : r * std::cos(angle), h + r * std::sin(angle));
        }
        revolve(profile, slices, solid);
        orient(solid, prim.axis);
        return;
    }
    default:
        return;
    }
}

void triangulate(Collector& out, const MeshData& mesh) {
    size_t at = 0;
    const auto index = [&](size_t i) { return static_cast<uint32_t>(mesh.indices[i]); };
    for (const int32_t count : mesh.counts) {
        if (count < 0 || static_cast<size_t>(count) > mesh.indices.size() - at) {
            out.scene().notes |= noteDamaged;
            return;
        }
        const auto n = static_cast<size_t>(count);
        for (size_t k = 1; k + 1 < n; ++k) out.triangle(index(at), index(at + k), index(at + k + 1));
        out.deadline().tick();
        at += n;
    }
}
}

Shape shapeOf(std::string_view type) {
    if (type == "Mesh") return Shape::mesh;
    if (type == "Cube") return Shape::cube;
    if (type == "Sphere") return Shape::sphere;
    if (type == "Cylinder") return Shape::cylinder;
    if (type == "Cone") return Shape::cone;
    if (type == "Capsule") return Shape::capsule;
    return Shape::none;
}

std::optional<Affine> xformOp(std::string_view attribute, std::span<const double> v) {
    constexpr std::string_view prefix = "xformOp:";
    if (!attribute.starts_with(prefix)) return std::nullopt;
    std::string_view kind = attribute.substr(prefix.size());
    kind = kind.substr(0, kind.find(':'));
    if (kind == "translate" && v.size() >= 3) return Affine::translation({v[0], v[1], v[2]});
    if (kind == "scale" && v.size() >= 3) return Affine::scaling({v[0], v[1], v[2]});
    if (kind == "orient" && v.size() >= 4) return quaternion(v[0], v[1], v[2], v[3]);
    if (kind == "transform" && v.size() >= 16) {
        // Row vectors times a matrix whose last row is the translation.
        Affine a;
        for (size_t i = 0; i < 3; ++i)
            for (size_t j = 0; j < 3; ++j) a.r[3 * j + i] = v[4 * i + j];
        a.t = {v[12], v[13], v[14]};
        return a;
    }
    if (kind.starts_with("rotate") && !v.empty()) {
        const auto axes = kind.substr(6);
        if (axes.size() == 1 && (axes[0] == 'X' || axes[0] == 'Y' || axes[0] == 'Z')) return Affine::rotation(axes[0], v[0]);
        if (isAxisOrder(axes) && v.size() >= 3) return Affine::euler({v[0], v[1], v[2]}, axes);
    }
    return std::nullopt;
}

void XformStack::order(std::vector<std::string> names) {
    if (names.size() > maxOrder) names.resize(maxOrder);
    order_ = std::move(names);
}

void XformStack::set(std::string_view attribute, std::span<const double> values) {
    const auto op = xformOp(attribute, values);
    if (!op) return;
    for (auto& [name, value] : ops_) {
        if (name == attribute) {
            value = *op;
            return;
        }
    }
    if (ops_.size() < maxOps) ops_.emplace_back(std::string(attribute), *op);
}

Affine XformStack::local(bool& resetStack) const {
    Affine result;
    resetStack = false;
    for (const auto& name : order_) {
        if (name == "!resetXformStack!") {
            resetStack = true;
            continue;
        }
        std::string_view key = name;
        const bool invert = key.starts_with("!invert!");
        if (invert) key.remove_prefix(8);
        for (const auto& [attribute, value] : ops_) {
            if (attribute != key) continue;
            result = result * (invert ? value.inverse() : value);
            break;
        }
    }
    return result;
}

void draw(Collector& out, std::span<const Prim> prims, const Loader& load) {
    Scene& scene = out.scene();
    std::vector<Affine> world(prims.size());
    std::vector<char> hidden(prims.size());
    for (size_t i = 0; i < prims.size(); ++i) {
        const Prim& prim = prims[i];
        const bool nested = prim.parent >= 0 && static_cast<size_t>(prim.parent) < i;
        world[i] = nested && !prim.resetStack ? world[static_cast<size_t>(prim.parent)] * prim.local : prim.local;
        hidden[i] = prim.hidden || (nested && hidden[static_cast<size_t>(prim.parent)]);
        out.deadline().tick();
    }
    MeshData mesh;
    Solid solid;
    for (size_t i = 0; i < prims.size(); ++i) {
        const Prim& prim = prims[i];
        if (prim.shape == Shape::none || hidden[i]) continue;
        out.deadline().now();
        const bool flip = prim.leftHanded != (world[i].determinant() < 0);
        try {
            if (prim.shape == Shape::mesh) {
                mesh = {};
                load(prim, mesh, out.deadline());
                if (mesh.points.empty() || mesh.counts.empty() || mesh.indices.empty()) continue;
                if (!out.begin(world[i], mesh.points, flip)) break;
                triangulate(out, mesh);
            } else {
                solid = {};
                tessellate(prim, solid);
                if (solid.points.empty() || !out.begin(world[i], solid.points, flip)) break;
                for (const auto& f : solid.faces) out.triangle(f[0], f[1], f[2]);
            }
            ++scene.meshes;
        } catch (const Corrupt&) {
            scene.notes |= noteDamaged;
        } catch (const TooLarge&) {
            scene.notes |= noteTooLarge;
        } catch (const Unsupported&) {
            scene.notes |= noteEncoding;
        }
    }
}

void render(Scene& scene, const Limits& limits, const Deadline& deadline, bool late, std::span<const Prim> prims,
            const Loader& load) {
    std::optional<Deadline> grace;
    if (late) grace.emplace(limits.time / 4);
    Collector out(scene, limits, grace ? *grace : deadline);
    (void)guarded(scene, [&] { draw(out, prims, load); });
    out.finish();
    if (!scene.triangles) scene.notes |= noteNoGeometry;
}
}

Scene readUsd(const Source& source, const Limits& limits, const Deadline& deadline) {
    const Buffer head = source.bytes(0, static_cast<size_t>(std::min<uint64_t>(source.size(), 64)));
    if (isCrate(head)) return readCrate(source, limits, deadline);
    if (isUsda(head)) return readUsda(source, limits, deadline);
    corrupt("Not a USD file");
}
}
#endif
