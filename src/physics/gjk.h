#pragma once

// Narrowphase for convex shapes: GJK finds whether two shapes overlap and EPA
// returns the penetration normal, depth and contact point. A triangle can be
// passed as a convex shape for convex-versus-mesh tests.

#include "physics/shape.h"

namespace apex::physics {

struct SupportShape {
    const Shape *shape = nullptr;
    const Triangle *triangle = nullptr;
    Vec3 position{0.0f, 0.0f, 0.0f};
    Quat rotation{0.0f, 0.0f, 0.0f, 1.0f};
};

struct ContactManifold {
    bool hit = false;
    Vec3 normal{0.0f, 1.0f, 0.0f}; // from A to B
    f32 penetration = 0.0f;
    Vec3 point{0.0f, 0.0f, 0.0f};
    Vec3 pointA{0.0f, 0.0f, 0.0f};
    Vec3 pointB{0.0f, 0.0f, 0.0f};
};

[[nodiscard]] bool gjkIntersect(const SupportShape &a, const SupportShape &b) noexcept;
[[nodiscard]] bool gjkEpa(const SupportShape &a, const SupportShape &b,
                          ContactManifold &out) noexcept;

} // namespace apex::physics
