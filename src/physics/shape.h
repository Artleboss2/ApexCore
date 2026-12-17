#pragma once

// Collision shapes: box, sphere, capsule (Y axis), static triangle mesh and
// compound (ordered list of local convex sub-shapes).
// Primitive shapes are centred on their body position and rotated by the body
// quaternion; compound parts carry their own local offset and rotation.

#include <vector>

#include "core/math.h"
#include "core/types.h"

namespace apex::physics {

struct Triangle {
    Vec3 a{0.0f, 0.0f, 0.0f};
    Vec3 b{0.0f, 0.0f, 0.0f};
    Vec3 c{0.0f, 0.0f, 0.0f};
};

struct Aabb {
    Vec3 min{0.0f, 0.0f, 0.0f};
    Vec3 max{0.0f, 0.0f, 0.0f};

    [[nodiscard]] bool overlaps(const Aabb &other) const noexcept
    {
        return min.x <= other.max.x && max.x >= other.min.x &&
               min.y <= other.max.y && max.y >= other.min.y &&
               min.z <= other.max.z && max.z >= other.min.z;
    }

    [[nodiscard]] bool contains(Vec3 p) const noexcept
    {
        return p.x >= min.x && p.x <= max.x && p.y >= min.y && p.y <= max.y &&
               p.z >= min.z && p.z <= max.z;
    }

    [[nodiscard]] Vec3 center() const noexcept
    {
        return Vec3((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f, (min.z + max.z) * 0.5f);
    }

    [[nodiscard]] Vec3 extents() const noexcept
    {
        return Vec3((max.x - min.x) * 0.5f, (max.y - min.y) * 0.5f, (max.z - min.z) * 0.5f);
    }

    void expand(Vec3 p) noexcept
    {
        min.x = std::fmin(min.x, p.x);
        min.y = std::fmin(min.y, p.y);
        min.z = std::fmin(min.z, p.z);
        max.x = std::fmax(max.x, p.x);
        max.y = std::fmax(max.y, p.y);
        max.z = std::fmax(max.z, p.z);
    }
};

enum class ShapeType : u32 {
    Box = 0,
    Sphere = 1,
    Capsule = 2,
    Mesh = 3,
    Compound = 4,
    Heightfield = 5,
};

// One local primitive of a compound shape. Only convex primitives are valid
// sub-shapes; the parent body frame carries localPosition/localRotation.
struct CompoundPart {
    ShapeType type = ShapeType::Box;
    Vec3 boxHalfExtents{0.5f, 0.5f, 0.5f};
    f32 sphereRadius = 0.5f;
    f32 capsuleRadius = 0.5f;
    f32 capsuleHalfHeight = 0.5f;
    Vec3 localPosition{0.0f, 0.0f, 0.0f};
    Quat localRotation{0.0f, 0.0f, 0.0f, 1.0f};
};

struct Shape {
    ShapeType type = ShapeType::Box;
    Vec3 boxHalfExtents{0.5f, 0.5f, 0.5f};
    f32 sphereRadius = 0.5f;
    f32 capsuleRadius = 0.5f;
    f32 capsuleHalfHeight = 0.5f; // half length of the inner segment, Y axis
    std::vector<Triangle> triangles;
    std::vector<CompoundPart> parts;
    // Heightfield: square grid centred on the body position, heights along Y.
    std::vector<f32> heights;
    u32 heightResolution = 0u;
    f32 heightSize = 0.0f;
    Aabb localAabb{};

    [[nodiscard]] static Shape box(Vec3 halfExtents) noexcept;
    [[nodiscard]] static Shape sphere(f32 radius) noexcept;
    [[nodiscard]] static Shape capsule(f32 radius, f32 halfHeight) noexcept;
    [[nodiscard]] static Shape mesh(const std::vector<Triangle> &triangles) noexcept;
    [[nodiscard]] static Shape compound(std::vector<CompoundPart> parts) noexcept;
    [[nodiscard]] static Shape heightfield(u32 resolution, f32 size,
                                           const std::vector<f32> &heights) noexcept;

    // Height and normal at a local XZ position (bilinear interpolation).
    [[nodiscard]] f32 heightAtLocal(f32 x, f32 z) const noexcept;
    [[nodiscard]] Vec3 heightNormalLocal(f32 x, f32 z) const noexcept;

    void updateAabb() noexcept;
    [[nodiscard]] Aabb worldAabb(Vec3 position, Quat rotation) const noexcept;
    [[nodiscard]] Vec3 support(Vec3 position, Quat rotation, Vec3 direction) const noexcept;
    [[nodiscard]] f32 minExtent() const noexcept;
    void massProperties(f32 density, f32 &mass, Vec3 &inertia) const noexcept;
};

// Builds a primitive Shape from one compound part. No heap allocation: the
// returned shape contains no triangles or sub-parts.
[[nodiscard]] Shape shapeFromPart(const CompoundPart &part) noexcept;

// Precomputed fracture template: cooked pieces in the parent body local frame.
struct FracturePieceDesc {
    Shape shape;
    Vec3 localPosition{0.0f, 0.0f, 0.0f};
    Quat localRotation{0.0f, 0.0f, 0.0f, 1.0f};
    f32 density = 1.0f;
};

struct FractureTemplate {
    std::vector<FracturePieceDesc> pieces;
};

// Cooks a regular box grid into a reusable fracture template. Each piece is a
// box centred on its grid cell in the parent local frame.
[[nodiscard]] FractureTemplate cookFractureBox(Vec3 halfExtents, u32 divisionsX,
                                               u32 divisionsY, u32 divisionsZ,
                                               f32 density = 1.0f) noexcept;

} // namespace apex::physics
