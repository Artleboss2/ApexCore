#include "physics/scene_bridge.h"

#include <cmath>

namespace apex::physics {

namespace {

Vec3 matrixScale(const Mat4 &m) noexcept
{
    return Vec3(length(Vec3(m.m[0], m.m[1], m.m[2])), length(Vec3(m.m[4], m.m[5], m.m[6])),
                length(Vec3(m.m[8], m.m[9], m.m[10])));
}

Quat matrixRotation(const Mat4 &m) noexcept
{
    // Normalize the 3x3 basis, then convert it to a quaternion.
    Vec3 c0(m.m[0], m.m[1], m.m[2]);
    Vec3 c1(m.m[4], m.m[5], m.m[6]);
    Vec3 c2(m.m[8], m.m[9], m.m[10]);
    const f32 l0 = length(c0);
    const f32 l1 = length(c1);
    const f32 l2 = length(c2);
    if (l0 > 1e-8f) c0 = c0 / l0;
    if (l1 > 1e-8f) c1 = c1 / l1;
    if (l2 > 1e-8f) c2 = c2 / l2;
    const f32 r00 = c0.x, r01 = c1.x, r02 = c2.x;
    const f32 r10 = c0.y, r11 = c1.y, r12 = c2.y;
    const f32 r20 = c0.z, r21 = c1.z, r22 = c2.z;
    const f32 trace = r00 + r11 + r22;
    Quat q;
    if (trace > 0.0f) {
        const f32 s = std::sqrt(trace + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (r21 - r12) / s;
        q.y = (r02 - r20) / s;
        q.z = (r10 - r01) / s;
    } else if (r00 > r11 && r00 > r22) {
        const f32 s = std::sqrt(1.0f + r00 - r11 - r22) * 2.0f;
        q.w = (r21 - r12) / s;
        q.x = 0.25f * s;
        q.y = (r01 + r10) / s;
        q.z = (r02 + r20) / s;
    } else if (r11 > r22) {
        const f32 s = std::sqrt(1.0f + r11 - r00 - r22) * 2.0f;
        q.w = (r02 - r20) / s;
        q.x = (r01 + r10) / s;
        q.y = 0.25f * s;
        q.z = (r12 + r21) / s;
    } else {
        const f32 s = std::sqrt(1.0f + r22 - r00 - r11) * 2.0f;
        q.w = (r10 - r01) / s;
        q.x = (r02 + r20) / s;
        q.y = (r12 + r21) / s;
        q.z = 0.25f * s;
    }
    return quatNormalize(q);
}

bool nearVec3(Vec3 a, Vec3 b) noexcept
{
    return std::fabs(a.x - b.x) <= 1e-5f && std::fabs(a.y - b.y) <= 1e-5f &&
           std::fabs(a.z - b.z) <= 1e-5f;
}

bool nearQuat(Quat a, Quat b) noexcept
{
    const f32 d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    return std::fabs(std::fabs(d) - 1.0f) <= 1e-4f;
}

bool sameCollider(const scene::ColliderComponent &a,
                  const scene::ColliderComponent &b) noexcept
{
    return a.shape == b.shape && nearVec3(a.halfExtents, b.halfExtents) &&
           std::fabs(a.radius - b.radius) <= 1e-6f &&
           std::fabs(a.height - b.height) <= 1e-6f && a.trigger == b.trigger &&
           a.motion == b.motion && std::fabs(a.mass - b.mass) <= 1e-6f &&
           std::fabs(a.friction - b.friction) <= 1e-6f &&
           std::fabs(a.restitution - b.restitution) <= 1e-6f && a.layer == b.layer &&
           a.mask == b.mask;
}

Shape shapeFromCollider(const scene::ColliderComponent &collider, Vec3 scale) noexcept
{
    const f32 sx = std::fmax(std::fabs(scale.x), 1e-4f);
    const f32 sy = std::fmax(std::fabs(scale.y), 1e-4f);
    const f32 sz = std::fmax(std::fabs(scale.z), 1e-4f);
    switch (collider.shape) {
    case scene::ColliderComponent::Shape::Box:
        return Shape::box(Vec3(std::fmax(collider.halfExtents.x * sx, 1e-4f),
                               std::fmax(collider.halfExtents.y * sy, 1e-4f),
                               std::fmax(collider.halfExtents.z * sz, 1e-4f)));
    case scene::ColliderComponent::Shape::Sphere:
        return Shape::sphere(std::fmax(collider.radius * std::fmax(sx, std::fmax(sy, sz)),
                                       1e-4f));
    case scene::ColliderComponent::Shape::Capsule:
        return Shape::capsule(
            std::fmax(collider.radius * std::fmax(sx, sz), 1e-4f),
            std::fmax(collider.height * 0.5f * sy, 1e-4f));
    }
    return Shape::box(Vec3(0.5f, 0.5f, 0.5f));
}

BodyType bodyTypeFromMotion(scene::ColliderMotion motion) noexcept
{
    switch (motion) {
    case scene::ColliderMotion::Dynamic:
        return BodyType::Dynamic;
    case scene::ColliderMotion::Kinematic:
        return BodyType::Kinematic;
    case scene::ColliderMotion::Static:
    default:
        return BodyType::Static;
    }
}

} // namespace

bool SceneBridge::init(PhysicsWorld &physics, u32 entityCapacity) noexcept
{
    shutdown();
    if (entityCapacity == 0u) {
        return false;
    }
    physics.reserve(entityCapacity + 16u);
    links_.assign(entityCapacity, Link{});
    bodyToEntity_.assign(static_cast<usize>(entityCapacity) * 2u + 64u, Entity::invalid());
    stats_ = SceneBridgeStats{};
    activeLinks_ = 0u;
    return true;
}

void SceneBridge::shutdown() noexcept
{
    links_.clear();
    links_.shrink_to_fit();
    bodyToEntity_.clear();
    bodyToEntity_.shrink_to_fit();
    stats_ = SceneBridgeStats{};
    activeLinks_ = 0u;
}

void SceneBridge::removeLink(World &world, PhysicsWorld &physics, u32 slot) noexcept
{
    if (slot >= links_.size()) {
        return;
    }
    Link &link = links_[slot];
    if (!link.active && link.body == kInvalidBody) {
        return;
    }
    if (link.body != kInvalidBody) {
        const Entity entity = world.entityAt(slot);
        if (entity.valid() && entity.generation == link.entityGeneration) {
            if (scene::ColliderComponent *collider = world.colliderAt(entity)) {
                collider->physicsBody = kInvalidBody;
            }
        }
        if (link.body < bodyToEntity_.size()) {
            bodyToEntity_[link.body] = Entity::invalid();
        }
        physics.removeBody(link.body);
        ++stats_.removed;
    }
    if (link.active && activeLinks_ > 0u) {
        --activeLinks_;
    }
    link = Link{};
}

void SceneBridge::rebuildLink(World &world, PhysicsWorld &physics, u32 slot, Entity entity,
                              const scene::ColliderComponent &collider,
                              const Mat4 &worldMatrix) noexcept
{
    removeLink(world, physics, slot);
    Link &link = links_[slot];
    const Vec3 scale = matrixScale(worldMatrix);
    const Vec3 position(worldMatrix.m[12], worldMatrix.m[13], worldMatrix.m[14]);
    const Quat rotation = matrixRotation(worldMatrix);

    BodyDesc desc;
    desc.type = bodyTypeFromMotion(collider.motion);
    desc.shape = shapeFromCollider(collider, scale);
    desc.position = position;
    desc.rotation = rotation;
    desc.mass = collider.mass;
    desc.friction = collider.friction;
    desc.restitution = collider.restitution;
    desc.layer = collider.layer;
    desc.mask = collider.mask;
    desc.trigger = collider.trigger;

    const BodyId body = physics.addBody(desc);
    if (body == kInvalidBody) {
        return;
    }
    link.body = body;
    link.entityGeneration = entity.generation;
    link.cached = collider;
    link.cachedScale = scale;
    link.cachedPosition = position;
    link.cachedRotation = rotation;
    link.active = true;
    if (body >= bodyToEntity_.size()) {
        bodyToEntity_.resize(static_cast<usize>(body) + 1u, Entity::invalid());
    }
    bodyToEntity_[body] = entity;
    if (scene::ColliderComponent *mutableCollider = world.colliderAt(entity)) {
        mutableCollider->physicsBody = body;
    }
    ++activeLinks_;
    ++stats_.created;
}

void SceneBridge::syncBodies(World &world, PhysicsWorld &physics) noexcept
{
    world.updateTransforms();
    const u32 slots = world.count();
    if (slots > links_.size()) {
        links_.resize(slots);
    }
    for (u32 slot = 0u; slot < slots; ++slot) {
        const Entity entity = world.entityAt(slot);
        scene::ColliderComponent *collider =
            entity.valid() ? world.colliderAt(entity) : nullptr;
        Link &link = links_[slot];
        if (collider == nullptr) {
            removeLink(world, physics, slot);
            continue;
        }
        if (link.active &&
            (link.entityGeneration != entity.generation ||
             physics.body(link.body) == nullptr)) {
            removeLink(world, physics, slot);
        }
        const Mat4 &worldMatrix = world.worldMatrix(entity);
        const Vec3 scale = matrixScale(worldMatrix);
        if (!link.active || !sameCollider(link.cached, *collider) ||
            !nearVec3(link.cachedScale, scale)) {
            rebuildLink(world, physics, slot, entity, *collider, worldMatrix);
            continue;
        }
        if (collider->motion == scene::ColliderMotion::Dynamic) {
            continue;
        }
        const Vec3 position(worldMatrix.m[12], worldMatrix.m[13], worldMatrix.m[14]);
        const Quat rotation = matrixRotation(worldMatrix);
        if (!nearVec3(link.cachedPosition, position) || !nearQuat(link.cachedRotation, rotation)) {
            physics.setBodyTransform(link.body, position, rotation);
            link.cachedPosition = position;
            link.cachedRotation = rotation;
        }
    }
    // Slots above the high-water mark cannot hold live entities, but their
    // links are cleared defensively if the world was cleared/reused.
    for (u32 slot = slots; slot < links_.size(); ++slot) {
        removeLink(world, physics, slot);
    }
    stats_.bodies = activeLinks_;
}

void SceneBridge::syncDynamicTransforms(World &world, PhysicsWorld &physics) noexcept
{
    const u32 slots = world.count() < links_.size() ? world.count()
                                                    : static_cast<u32>(links_.size());
    for (u32 slot = 0u; slot < slots; ++slot) {
        Link &link = links_[slot];
        if (!link.active) {
            continue;
        }
        const Entity entity = world.entityAt(slot);
        if (!entity.valid() || entity.generation != link.entityGeneration) {
            continue;
        }
        const scene::ColliderComponent *collider = world.colliderAt(entity);
        if (collider == nullptr || collider->motion != scene::ColliderMotion::Dynamic ||
            collider->physicsBody != link.body) {
            continue;
        }
        const Body *body = physics.body(link.body);
        if (body == nullptr) {
            continue;
        }
        if (!nearVec3(world.localPosition(entity), body->position)) {
            world.setPosition(entity, body->position);
        }
        if (!nearQuat(world.localRotationQuat(entity), body->rotation)) {
            world.setLocalRotation(entity, body->rotation);
        }
    }
}

u32 SceneBridge::dispatchTriggers(const World &world, const PhysicsWorld &physics,
                                  SceneTriggerCallback callback, void *user) noexcept
{
    u32 delivered = 0u;
    for (const TriggerEvent &event : physics.triggerEvents()) {
        const Entity trigger = entityForBody(event.trigger);
        const Entity other = entityForBody(event.other);
        if (!trigger.valid() || !other.valid() || !world.isValid(trigger) ||
            !world.isValid(other)) {
            continue;
        }
        SceneTriggerEvent mapped;
        mapped.trigger = trigger;
        mapped.other = other;
        mapped.type = event.type;
        ++delivered;
        ++stats_.triggers;
        if (callback != nullptr) {
            callback(user, mapped);
        }
    }
    return delivered;
}

BodyId SceneBridge::bodyForEntity(Entity entity) const noexcept
{
    if (!entity.valid() || entity.index >= links_.size()) {
        return kInvalidBody;
    }
    const Link &link = links_[entity.index];
    if (!link.active || link.entityGeneration != entity.generation) {
        return kInvalidBody;
    }
    return link.body;
}

Entity SceneBridge::entityForBody(BodyId body) const noexcept
{
    if (body >= bodyToEntity_.size()) {
        return Entity::invalid();
    }
    return bodyToEntity_[body];
}

} // namespace apex::physics
