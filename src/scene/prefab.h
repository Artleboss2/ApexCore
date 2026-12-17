#pragma once

// Prefabs: a small tree of entities with components, instantiated into a World
// with remapped handles. Overrides are per node and per field; a prefab refresh
// updates every instance field that was not overridden.

#include "core/world.h"
#include "scene/components.h"

namespace apex::scene {

inline constexpr u32 kMaxPrefabNodes = 32;
inline constexpr u32 kMaxPrefabs = 32;

struct PrefabNode {
    char name[32]{};
    i32 parent = -1; // index in the prefab, -1 for a root
    TransformComponent transform;
    RenderComponent render;
    bool hasRender = true;
    ColliderComponent collider;
    bool hasCollider = false;
    char nestedPrefab[32]{};
};

struct Prefab {
    char name[32]{};
    PrefabNode nodes[kMaxPrefabNodes]{};
    u32 nodeCount = 0;
};

struct PrefabOverride {
    u32 node = 0;
    u32 fields = 0;
    TransformComponent transform;
    RenderComponent render;
    char name[32]{};
};

class PrefabLibrary {
public:
    PrefabLibrary() = default;

    bool add(const Prefab &prefab) noexcept;
    [[nodiscard]] const Prefab *find(const char *name) const noexcept;
    [[nodiscard]] Prefab *findMutable(const char *name) noexcept;
    [[nodiscard]] u32 indexOf(const char *name) const noexcept;
    [[nodiscard]] u32 count() const noexcept { return count_; }
    [[nodiscard]] const Prefab &at(u32 index) const noexcept { return prefabs_[index]; }
    void clear() noexcept { count_ = 0; }

    [[nodiscard]] Entity instantiate(World &world, const Prefab &prefab, Entity parent,
                                     const PrefabOverride *overrides = nullptr,
                                     u32 overrideCount = 0, Entity *outNodes = nullptr,
                                     u32 outNodeCapacity = 0) const noexcept;
    [[nodiscard]] Entity instantiate(World &world, const char *name, Entity parent,
                                     const PrefabOverride *overrides = nullptr,
                                     u32 overrideCount = 0, Entity *outNodes = nullptr,
                                     u32 outNodeCapacity = 0) const noexcept;

    // Propagates prefab edits to instances, keeping overridden fields.
    u32 refreshInstances(World &world) const noexcept;

private:
    Prefab prefabs_[kMaxPrefabs]{};
    u32 count_ = 0;
};

} // namespace apex::scene
