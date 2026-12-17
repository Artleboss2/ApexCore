#pragma once

// Scene <-> physics bridge.
//
// ColliderComponent entities own one body in a PhysicsWorld: the bridge creates
// bodies in entity-slot order, recreates them when the collider definition or
// scale changes, removes them when the entity/component disappears, pushes
// static/kinematic transform edits and copies dynamic body poses back to the
// entity local transform. Trigger events map body ids back to entities and are
// delivered in the deterministic order produced by PhysicsWorld.

#include <vector>

#include "core/world.h"
#include "physics/physics_world.h"
#include "scene/components.h"

namespace apex::physics {

struct SceneTriggerEvent {
    Entity trigger = Entity::invalid();
    Entity other = Entity::invalid();
    TriggerEvent::Type type = TriggerEvent::Type::Enter;
};

using SceneTriggerCallback = void (*)(void *user, const SceneTriggerEvent &event);

struct SceneBridgeStats {
    u32 bodies = 0;
    u32 created = 0;
    u32 removed = 0;
    u32 triggers = 0;
};

class SceneBridge {
public:
    SceneBridge() = default;
    SceneBridge(const SceneBridge &) = delete;
    SceneBridge &operator=(const SceneBridge &) = delete;

    // Reserves the bridge link table and the physics storage for at most
    // entityCapacity colliders. Call once before the first sync.
    [[nodiscard]] bool init(PhysicsWorld &physics, u32 entityCapacity) noexcept;
    void shutdown() noexcept;

    // Phase 2 (before PhysicsWorld::step): creates/removes bodies, rebuilds
    // changed shapes and pushes static/kinematic entity transforms.
    void syncBodies(World &world, PhysicsWorld &physics) noexcept;

    // Phase 3 (after PhysicsWorld::step): writes dynamic body poses back to
    // their entity local transforms.
    void syncDynamicTransforms(World &world, PhysicsWorld &physics) noexcept;

    // Phase 4: maps physics trigger events to entities and calls callback once
    // per event, in PhysicsWorld order.
    u32 dispatchTriggers(const World &world, const PhysicsWorld &physics,
                         SceneTriggerCallback callback, void *user) noexcept;

    [[nodiscard]] BodyId bodyForEntity(Entity entity) const noexcept;
    [[nodiscard]] Entity entityForBody(BodyId body) const noexcept;
    [[nodiscard]] const SceneBridgeStats &stats() const noexcept { return stats_; }
    [[nodiscard]] u32 activeLinks() const noexcept { return activeLinks_; }

private:
    struct Link {
        BodyId body = kInvalidBody;
        u32 entityGeneration = 0u;
        scene::ColliderComponent cached{};
        Vec3 cachedScale{1.0f, 1.0f, 1.0f};
        Vec3 cachedPosition{0.0f, 0.0f, 0.0f};
        Quat cachedRotation{0.0f, 0.0f, 0.0f, 1.0f};
        bool active = false;
    };

    void removeLink(World &world, PhysicsWorld &physics, u32 slot) noexcept;
    void rebuildLink(World &world, PhysicsWorld &physics, u32 slot, Entity entity,
                     const scene::ColliderComponent &collider,
                     const Mat4 &worldMatrix) noexcept;

    std::vector<Link> links_;
    std::vector<Entity> bodyToEntity_;
    SceneBridgeStats stats_{};
    u32 activeLinks_ = 0u;
};

} // namespace apex::physics
