#pragma once

// Deferred structural mutations. Systems queue commands while iterating a
// query and flush them once the iteration is over, so adding or removing an
// entity never invalidates the current loop.

#include "core/world.h"

namespace apex::scene {

class CommandBuffer {
public:
    static constexpr u32 kMaxCommands = 8192;

    void clear() noexcept { count_ = 0; lastSpawned_ = Entity::invalid(); }
    [[nodiscard]] u32 count() const noexcept { return count_; }
    [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
    [[nodiscard]] Entity lastSpawned() const noexcept { return lastSpawned_; }

    bool destroy(Entity entity) noexcept;
    bool setParent(Entity child, Entity parent) noexcept;
    bool addComponent(Entity entity, u32 componentBit) noexcept;
    bool removeComponent(Entity entity, u32 componentBit) noexcept;
    bool setLocalTransform(Entity entity, const TransformComponent &transform) noexcept;
    bool setRender(Entity entity, const RenderComponent &render) noexcept;
    bool setName(Entity entity, const char *name) noexcept;
    bool spawn(renderer::MeshId mesh, Vec3 position, Vec3 size) noexcept;

    // Applies every queued command in order and clears the buffer.
    u32 flush(World &world) noexcept;

private:
    enum class Type : u32 {
        Destroy = 0,
        SetParent,
        AddComponent,
        RemoveComponent,
        SetLocalTransform,
        SetRender,
        SetName,
        Spawn,
    };

    struct Command {
        Type type = Type::Destroy;
        Entity entity{};
        Entity parent{};
        u32 component = 0;
        TransformComponent transform;
        RenderComponent render;
        char name[32]{};
        renderer::MeshId mesh = renderer::MeshId::Box;
        Vec3 position{0.0f};
        Vec3 size{1.0f};
    };

    bool push(const Command &command) noexcept;

    Command commands_[kMaxCommands]{};
    u32 count_ = 0;
    Entity lastSpawned_ = Entity::invalid();
};

} // namespace apex::scene
