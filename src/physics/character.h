#pragma once

// Character controller: a box or capsule that moves against static and
// kinematic bodies, slides on walkable slopes, climbs small steps, keeps
// gravity and jumps. It is deterministic and uses the same GJK/EPA narrowphase
// as the rigid body solver.

#include "physics/shape.h"

namespace apex::physics {

class PhysicsWorld;

struct CharacterController {
    Shape shape = Shape::capsule(0.4f, 0.6f);
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    Vec3 groundNormal{0.0f, 1.0f, 0.0f};
    bool onGround = false;
    f32 stepHeight = 0.3f;
    f32 slopeLimitDegrees = 45.0f;
    f32 gravity = 9.81f;
    f32 jumpSpeed = 5.0f;
    f32 skinWidth = 0.001f;

    void setBox(Vec3 halfExtents) noexcept { shape = Shape::box(halfExtents); }
    void setCapsule(f32 radius, f32 halfHeight) noexcept
    {
        shape = Shape::capsule(radius, halfHeight);
    }
    void setPosition(Vec3 p) noexcept
    {
        position = p;
        velocity = Vec3(0.0f, 0.0f, 0.0f);
        onGround = false;
        groundNormal = Vec3(0.0f, 1.0f, 0.0f);
    }

    // Resolves a displacement against the world. The caller owns gravity and
    // jump logic; onGround and groundNormal are updated.
    void move(PhysicsWorld &world, Vec3 displacement) noexcept;
    // Full 3D helper: applies gravity, jump and horizontal velocity, then moves.
    void step(PhysicsWorld &world, Vec3 desiredHorizontalVelocity, bool jump, f32 dt) noexcept;
};

} // namespace apex::physics
