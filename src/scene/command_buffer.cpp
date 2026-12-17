#include "scene/command_buffer.h"

#include <cstring>

namespace apex::scene {

namespace {

void copyText(char *dst, usize capacity, const char *src) noexcept
{
    if (dst == nullptr || capacity == 0) {
        return;
    }
    usize i = 0;
    if (src != nullptr) {
        for (; src[i] != '\0' && i + 1u < capacity; ++i) {
            dst[i] = src[i];
        }
    }
    dst[i] = '\0';
}

void addByBit(World &world, Entity entity, u32 bit) noexcept
{
    switch (bit) {
    case kComponentRender:
        (void)world.addComponent<RenderComponent>(entity);
        break;
    case kComponentCollider:
        (void)world.addComponent<ColliderComponent>(entity);
        break;
    case kComponentLight:
        (void)world.addComponent<LightComponent>(entity);
        break;
    case kComponentScript:
        (void)world.addComponent<ScriptComponent>(entity);
        break;
    default:
        break;
    }
}

void removeByBit(World &world, Entity entity, u32 bit) noexcept
{
    switch (bit) {
    case kComponentRender:
        (void)world.removeComponent<RenderComponent>(entity);
        break;
    case kComponentCollider:
        (void)world.removeComponent<ColliderComponent>(entity);
        break;
    case kComponentLight:
        (void)world.removeComponent<LightComponent>(entity);
        break;
    case kComponentScript:
        (void)world.removeComponent<ScriptComponent>(entity);
        break;
    default:
        break;
    }
}

} // namespace

bool CommandBuffer::push(const Command &command) noexcept
{
    if (count_ >= kMaxCommands) {
        return false;
    }
    commands_[count_++] = command;
    return true;
}

bool CommandBuffer::destroy(Entity entity) noexcept
{
    Command c;
    c.type = Type::Destroy;
    c.entity = entity;
    return push(c);
}

bool CommandBuffer::setParent(Entity child, Entity parent) noexcept
{
    Command c;
    c.type = Type::SetParent;
    c.entity = child;
    c.parent = parent;
    return push(c);
}

bool CommandBuffer::addComponent(Entity entity, u32 componentBit) noexcept
{
    Command c;
    c.type = Type::AddComponent;
    c.entity = entity;
    c.component = componentBit;
    return push(c);
}

bool CommandBuffer::removeComponent(Entity entity, u32 componentBit) noexcept
{
    Command c;
    c.type = Type::RemoveComponent;
    c.entity = entity;
    c.component = componentBit;
    return push(c);
}

bool CommandBuffer::setLocalTransform(Entity entity, const TransformComponent &transform) noexcept
{
    Command c;
    c.type = Type::SetLocalTransform;
    c.entity = entity;
    c.transform = transform;
    return push(c);
}

bool CommandBuffer::setRender(Entity entity, const RenderComponent &render) noexcept
{
    Command c;
    c.type = Type::SetRender;
    c.entity = entity;
    c.render = render;
    return push(c);
}

bool CommandBuffer::setName(Entity entity, const char *name) noexcept
{
    Command c;
    c.type = Type::SetName;
    c.entity = entity;
    copyText(c.name, sizeof(c.name), name);
    return push(c);
}

bool CommandBuffer::spawn(renderer::MeshId mesh, Vec3 position, Vec3 size) noexcept
{
    Command c;
    c.type = Type::Spawn;
    c.mesh = mesh;
    c.position = position;
    c.size = size;
    return push(c);
}

u32 CommandBuffer::flush(World &world) noexcept
{
    u32 applied = 0;
    for (u32 i = 0; i < count_; ++i) {
        const Command &c = commands_[i];
        switch (c.type) {
        case Type::Destroy:
            world.destroyEntity(c.entity);
            break;
        case Type::SetParent:
            (void)world.setParent(c.entity, c.parent);
            break;
        case Type::AddComponent:
            addByBit(world, c.entity, c.component);
            break;
        case Type::RemoveComponent:
            removeByBit(world, c.entity, c.component);
            break;
        case Type::SetLocalTransform:
            world.setLocalTransformRaw(c.entity, c.transform);
            break;
        case Type::SetRender:
            world.setRenderRaw(c.entity, c.render);
            break;
        case Type::SetName:
            world.setNameRaw(c.entity, c.name);
            break;
        case Type::Spawn:
            lastSpawned_ = world.spawnEntity(c.mesh, c.position, c.size);
            break;
        }
        ++applied;
    }
    count_ = 0;
    return applied;
}

} // namespace apex::scene
