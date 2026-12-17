#include "animation/ragdoll.h"

#include <cmath>

namespace apex::animation {

namespace {

Quat conjugateQuat(Quat q) noexcept
{
    return Quat(-q.x, -q.y, -q.z, q.w);
}

Vec3 worldPosition(const Mat4 &m) noexcept
{
    return Vec3(m.m[12], m.m[13], m.m[14]);
}

Quat worldRotation(const Mat4 &m) noexcept
{
    return quatNormalize(quatFromMat4(m));
}

} // namespace

Ragdoll buildRagdoll(physics::PhysicsWorld &world, const Skeleton &skeleton, const Mat4 &model,
                     const RagdollConfig &config) noexcept
{
    Ragdoll ragdoll;
    const usize count = skeleton.joints.size();
    ragdoll.boneBodies.assign(count, physics::kInvalidBody);
    ragdoll.jointConstraints.assign(count, physics::kInvalidConstraint);
    if (count == 0) {
        return ragdoll;
    }

    const Pose bind = skeleton.bindPose();
    std::vector<Mat4> bindWorld;
    skeleton.computeWorld(bind, bindWorld);

    std::vector<Vec3> positions(count, Vec3(0.0f, 0.0f, 0.0f));
    std::vector<Quat> rotations(count, Quat(0.0f, 0.0f, 0.0f, 1.0f));
    for (usize i = 0; i < count; ++i) {
        const Mat4 worldMat = model * bindWorld[i];
        positions[i] = worldPosition(worldMat);
        rotations[i] = worldRotation(worldMat);
    }

    const f32 radiusFactor = std::fmax(0.0f, config.radiusFactor);
    const f32 minRadius = std::fmax(0.001f, config.minRadius);
    const f32 maxRadius = std::fmax(minRadius, config.maxRadius);
    for (usize i = 0; i < count; ++i) {
        f32 nearest = 1.0e9f;
        for (usize j = 0; j < count; ++j) {
            if (i == j) {
                continue;
            }
            nearest = std::fmin(nearest, length(positions[j] - positions[i]));
        }
        if (nearest > 1.0e8f) {
            nearest = maxRadius / std::fmax(radiusFactor, 1e-6f);
        }
        const f32 radius = clampf(nearest * radiusFactor, minRadius, maxRadius);
        physics::BodyDesc desc;
        desc.type = physics::BodyType::Dynamic;
        desc.shape = physics::Shape::sphere(radius);
        desc.position = positions[i];
        desc.rotation = rotations[i];
        desc.density = config.density > 0.0f ? config.density : 1.0f;
        desc.friction = std::fmax(0.0f, config.friction);
        desc.restitution = clampf(config.restitution, 0.0f, 1.0f);
        desc.linearDamping = std::fmax(0.0f, config.linearDamping);
        desc.angularDamping = std::fmax(0.0f, config.angularDamping);
        desc.layer = config.layer;
        desc.mask = config.mask;
        ragdoll.boneBodies[i] = world.addBody(desc);
    }

    // One hinge constraint per articulation, anchored at the child joint. The
    // hinge axis is the parent local X axis expressed in both bodies.
    for (usize i = 0; i < count; ++i) {
        const i32 parentIndex = skeleton.joints[i].parent;
        if (parentIndex < 0 || static_cast<usize>(parentIndex) >= count) {
            continue;
        }
        const usize parent = static_cast<usize>(parentIndex);
        const physics::Body *childBody = world.body(ragdoll.boneBodies[i]);
        const physics::Body *parentBody = world.body(ragdoll.boneBodies[parent]);
        if (childBody == nullptr || parentBody == nullptr) {
            continue;
        }
        physics::ConstraintDesc constraint;
        constraint.type = physics::ConstraintType::Hinge;
        constraint.bodyA = ragdoll.boneBodies[parent];
        constraint.bodyB = ragdoll.boneBodies[i];
        constraint.localAnchorA = physics::rotateInverse(parentBody->rotation,
                                                          childBody->position - parentBody->position);
        constraint.localAnchorB = Vec3(0.0f, 0.0f, 0.0f);
        constraint.localAxisA = Vec3(1.0f, 0.0f, 0.0f);
        const Vec3 worldAxis = physics::rotate(parentBody->rotation, constraint.localAxisA);
        constraint.localAxisB = physics::rotateInverse(childBody->rotation, worldAxis);
        ragdoll.jointConstraints[i] = world.addConstraint(constraint);
    }
    return ragdoll;
}

bool applyRagdollImpulse(physics::PhysicsWorld &world, const Ragdoll &ragdoll, u32 jointIndex,
                         Vec3 impulse, Vec3 worldPoint) noexcept
{
    if (jointIndex >= ragdoll.boneBodies.size()) {
        return false;
    }
    const physics::BodyId id = ragdoll.boneBodies[jointIndex];
    if (world.body(id) == nullptr) {
        return false;
    }
    world.applyImpulse(id, impulse, worldPoint);
    return true;
}

bool applyRagdollImpulse(physics::PhysicsWorld &world, const Ragdoll &ragdoll, Vec3 impulse,
                         Vec3 worldPoint) noexcept
{
    bool applied = false;
    for (physics::BodyId id : ragdoll.boneBodies) {
        if (id == physics::kInvalidBody || world.body(id) == nullptr) {
            continue;
        }
        world.applyImpulse(id, impulse, worldPoint);
        applied = true;
    }
    return applied;
}

bool readRagdollPose(const physics::PhysicsWorld &world, const Skeleton &skeleton,
                     const Ragdoll &ragdoll, Pose &outPose) noexcept
{
    const usize count = skeleton.joints.size();
    if (count == 0 || ragdoll.boneBodies.size() != count) {
        return false;
    }
    outPose.joints.resize(count);
    for (usize i = 0; i < count; ++i) {
        const physics::Body *body = world.body(ragdoll.boneBodies[i]);
        if (body == nullptr) {
            return false;
        }
        JointTransform transform;
        transform.scale = skeleton.joints[i].bindScale;
        const i32 parentIndex = skeleton.joints[i].parent;
        if (parentIndex < 0 || static_cast<usize>(parentIndex) >= count) {
            transform.translation = body->position;
            transform.rotation = body->rotation;
        } else {
            const physics::Body *parentBody =
                world.body(ragdoll.boneBodies[static_cast<usize>(parentIndex)]);
            if (parentBody == nullptr) {
                return false;
            }
            transform.translation = physics::rotateInverse(parentBody->rotation,
                                                            body->position - parentBody->position);
            transform.rotation =
                quatNormalize(quatMultiply(conjugateQuat(parentBody->rotation), body->rotation));
        }
        outPose.joints[i] = transform;
    }
    return true;
}

} // namespace apex::animation
