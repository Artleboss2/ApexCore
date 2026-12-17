#pragma once

// Skeleton-driven ragdoll utility. Each skeleton joint gets one dynamic sphere
// body at its bind-pose world position, and each parent/child articulation gets
// one hinge constraint anchored at the child joint. The mapping joint <-> body
// and joint <-> constraint is stored in Ragdoll. All iteration is in joint
// order so creation, impulses and pose readback are deterministic.

#include <vector>

#include "animation/skeleton.h"
#include "physics/physics_world.h"

namespace apex::animation {

struct RagdollConfig {
    f32 density = 1.0f;
    f32 friction = 0.6f;
    f32 restitution = 0.0f;
    f32 linearDamping = 0.05f;
    f32 angularDamping = 0.1f;
    f32 radiusFactor = 0.32f;
    f32 minRadius = 0.08f;
    f32 maxRadius = 0.22f;
    u32 layer = 1u;
    u32 mask = 0xFFFFFFFFu;
};

struct Ragdoll {
    std::vector<physics::BodyId> boneBodies;           // one entry per joint
    std::vector<physics::ConstraintId> jointConstraints; // root entry is invalid

    [[nodiscard]] bool valid() const noexcept
    {
        if (boneBodies.empty() || boneBodies.size() != jointConstraints.size()) {
            return false;
        }
        for (physics::BodyId id : boneBodies) {
            if (id == physics::kInvalidBody) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] physics::BodyId bodyForBone(u32 jointIndex) const noexcept
    {
        return jointIndex < boneBodies.size() ? boneBodies[jointIndex]
                                              : physics::kInvalidBody;
    }
};

// Creates bodies and hinge constraints from the skeleton bind pose transformed
// by model. Returns a Ragdoll whose arrays are aligned with skeleton.joints.
[[nodiscard]] Ragdoll buildRagdoll(physics::PhysicsWorld &world, const Skeleton &skeleton,
                                   const Mat4 &model = Mat4::identity(),
                                   const RagdollConfig &config = RagdollConfig{}) noexcept;

// Applies an impulse to one bone body (through world.applyImpulse).
[[nodiscard]] bool applyRagdollImpulse(physics::PhysicsWorld &world, const Ragdoll &ragdoll,
                                       u32 jointIndex, Vec3 impulse,
                                       Vec3 worldPoint) noexcept;

// Applies the same impulse to every bone body, in joint order.
[[nodiscard]] bool applyRagdollImpulse(physics::PhysicsWorld &world, const Ragdoll &ragdoll,
                                       Vec3 impulse, Vec3 worldPoint) noexcept;

// Reads the current body transforms back into a local Pose aligned with the
// skeleton: translation/rotation are relative to the parent body (world for the
// root), scale keeps the skeleton bind scale.
[[nodiscard]] bool readRagdollPose(const physics::PhysicsWorld &world, const Skeleton &skeleton,
                                   const Ragdoll &ragdoll, Pose &outPose) noexcept;

} // namespace apex::animation
