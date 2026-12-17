#include "scene/prefab.h"

#include <cstring>

namespace apex::scene {

namespace {

void applyOverride(World &world, Entity entity, const PrefabOverride &ov) noexcept
{
    if ((ov.fields & (kOverridePosition | kOverrideRotation | kOverrideScale)) != 0u) {
        TransformComponent t = world.localTransform(entity);
        if ((ov.fields & kOverridePosition) != 0u) {
            t.position = ov.transform.position;
        }
        if ((ov.fields & kOverrideRotation) != 0u) {
            t.rotation = ov.transform.rotation;
        }
        if ((ov.fields & kOverrideScale) != 0u) {
            t.scale = ov.transform.scale;
        }
        world.setLocalTransformRaw(entity, t);
    }
    if ((ov.fields & (kOverrideColor | kOverrideTexture | kOverrideMaterial)) != 0u) {
        RenderComponent *render = world.getComponent<RenderComponent>(entity);
        if (render == nullptr) {
            world.addComponent<RenderComponent>(entity);
            render = world.getComponent<RenderComponent>(entity);
        }
        if (render != nullptr) {
            if ((ov.fields & kOverrideColor) != 0u) {
                render->color = ov.render.color;
            }
            if ((ov.fields & kOverrideTexture) != 0u) {
                render->texture = ov.render.texture;
            }
            if ((ov.fields & kOverrideMaterial) != 0u) {
                render->roughness = ov.render.roughness;
                render->metallic = ov.render.metallic;
                render->emissive = ov.render.emissive;
            }
            world.setRenderRaw(entity, *render);
        }
    }
    if ((ov.fields & kOverrideName) != 0u) {
        world.setNameRaw(entity, ov.name);
    }
}

} // namespace

bool PrefabLibrary::add(const Prefab &prefab) noexcept
{
    if (count_ >= kMaxPrefabs || prefab.name[0] == '\0' || prefab.nodeCount == 0u ||
        prefab.nodeCount > kMaxPrefabNodes) {
        return false;
    }
    if (find(prefab.name) != nullptr) {
        return false;
    }
    prefabs_[count_] = prefab;
    ++count_;
    return true;
}

const Prefab *PrefabLibrary::find(const char *name) const noexcept
{
    if (name == nullptr) {
        return nullptr;
    }
    for (u32 i = 0; i < count_; ++i) {
        if (std::strcmp(prefabs_[i].name, name) == 0) {
            return &prefabs_[i];
        }
    }
    return nullptr;
}

Prefab *PrefabLibrary::findMutable(const char *name) noexcept
{
    if (name == nullptr) {
        return nullptr;
    }
    for (u32 i = 0; i < count_; ++i) {
        if (std::strcmp(prefabs_[i].name, name) == 0) {
            return &prefabs_[i];
        }
    }
    return nullptr;
}

u32 PrefabLibrary::indexOf(const char *name) const noexcept
{
    if (name == nullptr) {
        return kInvalidPrefabId;
    }
    for (u32 i = 0; i < count_; ++i) {
        if (std::strcmp(prefabs_[i].name, name) == 0) {
            return i;
        }
    }
    return kInvalidPrefabId;
}

Entity PrefabLibrary::instantiate(World &world, const Prefab &prefab, Entity parent,
                                  const PrefabOverride *overrides, u32 overrideCount,
                                  Entity *outNodes, u32 outNodeCapacity) const noexcept
{
    if (prefab.nodeCount == 0u || prefab.nodeCount > kMaxPrefabNodes) {
        return Entity::invalid();
    }
    if (parent.valid() && !world.isValid(parent)) {
        return Entity::invalid();
    }

    const u32 prefabId = indexOf(prefab.name);
    Entity created[kMaxPrefabNodes]{};
    for (u32 i = 0; i < prefab.nodeCount; ++i) {
        const PrefabNode &node = prefab.nodes[i];
        const Entity entity = world.createEntity();
        if (!entity.valid()) {
            for (u32 j = 0; j < i; ++j) {
                world.destroyEntity(created[j]);
            }
            return Entity::invalid();
        }
        created[i] = entity;
        world.setNameRaw(entity, node.name);
        world.setLocalTransformRaw(entity, node.transform);
        if (node.hasRender) {
            world.setRenderRaw(entity, node.render);
        }
        if (node.hasCollider) {
            world.setColliderRaw(entity, node.collider);
        }
        if (outNodes != nullptr && i < outNodeCapacity) {
            outNodes[i] = entity;
        }
    }

    // Link the prefab tree. Roots attach to the requested parent.
    Entity root = created[0];
    bool rootFound = false;
    for (u32 i = 0; i < prefab.nodeCount; ++i) {
        const PrefabNode &node = prefab.nodes[i];
        if (node.parent >= 0 && static_cast<u32>(node.parent) < prefab.nodeCount) {
            (void)world.setParent(created[i], created[static_cast<u32>(node.parent)]);
        } else {
            if (!rootFound) {
                root = created[i];
                rootFound = true;
            }
            if (parent.valid()) {
                (void)world.setParent(created[i], parent);
            }
        }
    }

    // Apply overrides and record the prefab metadata after the fields are set,
    // so the raw setters above do not mark overrides by themselves.
    for (u32 i = 0; i < prefab.nodeCount; ++i) {
        u32 mask = 0;
        if (overrides != nullptr) {
            for (u32 o = 0; o < overrideCount; ++o) {
                if (overrides[o].node == i) {
                    applyOverride(world, created[i], overrides[o]);
                    mask |= overrides[o].fields;
                }
            }
        }
        if (prefabId != kInvalidPrefabId) {
            world.setPrefabInstance(created[i], prefabId, i, mask);
        }
    }

    // Nested prefabs: instantiate them as children of their node entity.
    for (u32 i = 0; i < prefab.nodeCount; ++i) {
        const PrefabNode &node = prefab.nodes[i];
        if (node.nestedPrefab[0] == '\0') {
            continue;
        }
        const Prefab *nested = find(node.nestedPrefab);
        if (nested != nullptr) {
            (void)instantiate(world, *nested, created[i], nullptr, 0, nullptr, 0);
        }
    }

    return root;
}

Entity PrefabLibrary::instantiate(World &world, const char *name, Entity parent,
                                  const PrefabOverride *overrides, u32 overrideCount,
                                  Entity *outNodes, u32 outNodeCapacity) const noexcept
{
    const Prefab *prefab = find(name);
    if (prefab == nullptr) {
        return Entity::invalid();
    }
    return instantiate(world, *prefab, parent, overrides, overrideCount, outNodes,
                       outNodeCapacity);
}

u32 PrefabLibrary::refreshInstances(World &world) const noexcept
{
    u32 updated = 0;
    for (u32 slot = 0; slot < world.count(); ++slot) {
        if (!world.isAlive(slot)) {
            continue;
        }
        const u32 prefabId = world.prefabIdAt(slot);
        if (prefabId >= count_) {
            continue;
        }
        const Prefab &prefab = prefabs_[prefabId];
        const u32 nodeIndex = world.prefabNodeAt(slot);
        if (nodeIndex >= prefab.nodeCount) {
            continue;
        }
        const PrefabNode &node = prefab.nodes[nodeIndex];
        const Entity entity = world.entityAt(slot);
        const u32 mask = world.overrideMaskAt(slot);

        TransformComponent t = world.localTransform(entity);
        if ((mask & kOverridePosition) == 0u) {
            t.position = node.transform.position;
        }
        if ((mask & kOverrideRotation) == 0u) {
            t.rotation = node.transform.rotation;
        }
        if ((mask & kOverrideScale) == 0u) {
            t.scale = node.transform.scale;
        }
        world.setLocalTransformRaw(entity, t);

        if (node.hasRender) {
            RenderComponent *render = world.getComponent<RenderComponent>(entity);
            if (render == nullptr) {
                world.addComponent<RenderComponent>(entity);
                render = world.getComponent<RenderComponent>(entity);
            }
            if (render != nullptr) {
                if ((mask & kOverrideColor) == 0u) {
                    render->color = node.render.color;
                }
                if ((mask & kOverrideTexture) == 0u) {
                    render->texture = node.render.texture;
                }
                if ((mask & kOverrideMaterial) == 0u) {
                    render->roughness = node.render.roughness;
                    render->metallic = node.render.metallic;
                    render->emissive = node.render.emissive;
                }
                world.setRenderRaw(entity, *render);
            }
        }
        if (node.hasCollider) {
            world.setColliderRaw(entity, node.collider);
        }
        if ((mask & kOverrideName) == 0u) {
            world.setNameRaw(entity, node.name);
        }
        ++updated;
    }
    return updated;
}

} // namespace apex::scene
