#pragma once

#include <type_traits>

#include "core/math.h"
#include "core/types.h"
#include "renderer/renderer.h"
#include "scene/components.h"
#include "terrain/terrain.h"

namespace apex::memory {
class ArenaAllocator;
}

namespace apex {

// Generational entity handle. The index is a slot in the World arrays and the
// generation changes when the slot is reused, so a stale handle is rejected.
struct Entity {
    static constexpr u32 kInvalidIndex = 0xFFFFFFFFu;

    u32 index = kInvalidIndex;
    u32 generation = 0;

    [[nodiscard]] constexpr bool valid() const noexcept
    {
        return index != kInvalidIndex && generation != 0;
    }
    [[nodiscard]] static constexpr Entity invalid() noexcept { return Entity{}; }
    constexpr bool operator==(Entity other) const noexcept
    {
        return index == other.index && generation == other.generation;
    }
    constexpr bool operator!=(Entity other) const noexcept { return !(*this == other); }
};

// Bounded serialized entity state used by network snapshots. Floats are stored
// as little-endian IEEE-754 bit patterns; rotations are Euler YXZ radians.
inline constexpr u32 kWorldStateMagic = 0x53575041u; // bytes A P W S
inline constexpr u16 kWorldStateVersion = 1u;
inline constexpr u32 kWorldStateHeaderBytes = 16u;
inline constexpr u32 kWorldStateEntityBytes = 40u;

struct WorldEntityState {
    u32 slot = 0u;
    u32 generation = 0u;
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 rotation{0.0f, 0.0f, 0.0f};
    u32 animationClip = 0u;
    f32 animationTime = 0.0f;
};

// Scene storage: structure of arrays for the hot data, plus a hierarchy,
// typed components and prefab metadata. All arrays are carved once from the
// arena; create and destroy never allocate.
class World {
public:
    static constexpr u32 kMaxEntities = 16384;
    static constexpr u32 kInvalidEntity = Entity::kInvalidIndex;

    World() = default;
    World(const World &) = delete;
    World &operator=(const World &) = delete;

    [[nodiscard]] bool init(memory::ArenaAllocator &arena, u32 capacity) noexcept;

    [[nodiscard]] u32 capacity() const noexcept { return capacity_; }
    // High-water slot count, kept for the legacy index-based API. Use
    // aliveCount() for the number of live entities.
    [[nodiscard]] u32 count() const noexcept { return slotCount_; }
    [[nodiscard]] u32 aliveCount() const noexcept { return aliveCount_; }
    [[nodiscard]] usize byteSize() const noexcept;
    [[nodiscard]] bool isFull() const noexcept { return aliveCount_ >= capacity_; }

    // ---- Entities ---------------------------------------------------------
    [[nodiscard]] Entity createEntity() noexcept;
    [[nodiscard]] Entity spawnEntity(renderer::MeshId mesh, Vec3 position, Vec3 size) noexcept;
    // Spawns an entity that references a cooked model asset (assetToken is a
    // runtime registry handle token, 0 when the scene only stores the path).
    [[nodiscard]] Entity spawnModelAsset(const char *path, u32 assetToken, Vec3 position,
                                         Vec3 size) noexcept;
    // Legacy index API: returns the slot index, or kInvalidEntity when full.
    u32 spawn(renderer::MeshId mesh, Vec3 position, Vec3 size) noexcept;
    // Destroys the entity and all of its descendants.
    void destroyEntity(Entity entity) noexcept;
    [[nodiscard]] bool isValid(Entity entity) const noexcept;
    [[nodiscard]] bool isAlive(u32 slot) const noexcept;
    [[nodiscard]] Entity entityAt(u32 slot) const noexcept;
    void clear() noexcept;

    // Simple per-entity animation state carried by network snapshots.
    void setSimpleAnimation(Entity entity, u32 clip, f32 time) noexcept;
    [[nodiscard]] u32 simpleAnimationClip(Entity entity) const noexcept;
    [[nodiscard]] f32 simpleAnimationTime(Entity entity) const noexcept;

    // Binary state serialization: header (magic, version, flags, tick, count)
    // followed by alive entities in slot order. Every operation is bounded by
    // the caller capacity or maxEntities; invalid data is rejected.
    [[nodiscard]] u32 serializeState(u8 *out, u32 capacity, u32 tick) const noexcept;
    bool deserializeState(const u8 *data, u32 size, u32 *outTick = nullptr) noexcept;
    [[nodiscard]] static bool parseState(const u8 *data, u32 size, u32 &outTick,
                                         WorldEntityState *outEntities, u32 maxEntities,
                                         u32 &outCount) noexcept;
    [[nodiscard]] bool applyState(const WorldEntityState *entities, u32 count) noexcept;

    // ---- Hierarchy --------------------------------------------------------
    // parent == Entity::invalid() detaches the child to the root.
    [[nodiscard]] bool setParent(Entity child, Entity parent) noexcept;
    [[nodiscard]] Entity parentOf(Entity entity) const noexcept;
    [[nodiscard]] Entity firstChild(Entity entity) const noexcept;
    [[nodiscard]] Entity nextSibling(Entity entity) const noexcept;
    [[nodiscard]] bool isDescendantOf(Entity child, Entity ancestor) const noexcept;

    // ---- Local and world transforms --------------------------------------
    void setPosition(u32 index, Vec3 position) noexcept;
    void setScale(u32 index, Vec3 size) noexcept;
    void setRotationX(u32 index, f32 radians) noexcept;
    void setRotationY(u32 index, f32 radians) noexcept;
    void setRotationZ(u32 index, f32 radians) noexcept;

    void setPosition(Entity entity, Vec3 position) noexcept;
    void setScale(Entity entity, Vec3 size) noexcept;
    void setRotationX(Entity entity, f32 radians) noexcept;
    void setRotationY(Entity entity, f32 radians) noexcept;
    void setRotationZ(Entity entity, f32 radians) noexcept;
    void setLocalPosition(Entity entity, Vec3 position) noexcept { setPosition(entity, position); }
    void setLocalScale(Entity entity, Vec3 scale) noexcept { setScale(entity, scale); }
    void setLocalRotation(Entity entity, Quat rotation) noexcept;
    [[nodiscard]] Vec3 localPosition(Entity entity) const noexcept;
    [[nodiscard]] Vec3 localScale(Entity entity) const noexcept;
    [[nodiscard]] Vec3 localRotation(Entity entity) const noexcept;
    [[nodiscard]] Quat localRotationQuat(Entity entity) const noexcept;
    [[nodiscard]] const scene::TransformComponent &localTransform(Entity entity) const noexcept;

    // Recomputes the world matrices from the current local transforms.
    void updateTransforms() noexcept;
    // Recomputes current and interpolated world matrices for the renderer.
    void updateRenderTransforms(f32 alpha) noexcept;
    [[nodiscard]] Vec3 worldPosition(Entity entity) const noexcept;
    [[nodiscard]] const Mat4 &worldMatrix(Entity entity) const noexcept;
    [[nodiscard]] const Mat4 &renderMatrixAt(u32 slot) const noexcept;
    [[nodiscard]] Vec3 positionAt(u32 index) const noexcept;
    [[nodiscard]] Vec3 scaleAt(u32 index) const noexcept;
    [[nodiscard]] Vec3 rotationAt(u32 index) const noexcept;
    void renderState(u32 index, f32 alpha, Vec3 &position, Vec3 &rotation) const noexcept;

    // ---- Components -------------------------------------------------------
    void setColor(u32 index, Vec3 rgb) noexcept;
    void setAlbedo(u32 index, Vec3 rgb) noexcept { setColor(index, rgb); }
    void setTexture(u32 index, renderer::TextureId texture) noexcept;
    void setMaterial(u32 index, f32 roughness, f32 metallic, Vec3 emissive) noexcept;
    void setRoughness(u32 index, f32 roughness) noexcept;
    void setMetallic(u32 index, f32 metallic) noexcept;
    void setEmissive(u32 index, Vec3 emissive) noexcept;

    void setColor(Entity entity, Vec3 rgb) noexcept;
    void setAlbedo(Entity entity, Vec3 rgb) noexcept { setColor(entity, rgb); }
    void setTexture(Entity entity, renderer::TextureId texture) noexcept;
    void setMaterial(Entity entity, f32 roughness, f32 metallic, Vec3 emissive) noexcept;
    void setRoughness(Entity entity, f32 roughness) noexcept;
    void setMetallic(Entity entity, f32 metallic) noexcept;
    void setEmissive(Entity entity, Vec3 emissive) noexcept;

    [[nodiscard]] renderer::MeshId meshAt(u32 index) const noexcept;
    [[nodiscard]] u32 colorAt(u32 index) const noexcept;
    [[nodiscard]] renderer::TextureId textureAt(u32 index) const noexcept;
    [[nodiscard]] f32 roughnessAt(u32 index) const noexcept;
    [[nodiscard]] f32 metallicAt(u32 index) const noexcept;
    [[nodiscard]] Vec3 emissiveAt(u32 index) const noexcept;
    [[nodiscard]] bool hasRenderAt(u32 slot) const noexcept;

    // Cooked model reference stored in the render component.
    void setModelAsset(Entity entity, const char *path, u32 assetToken = 0u) noexcept;
    void setModelAssetRaw(Entity entity, const char *path, u32 assetToken) noexcept;
    void setAssetTokenRaw(Entity entity, u32 assetToken) noexcept;
    [[nodiscard]] u32 assetTokenAt(u32 slot) const noexcept;
    [[nodiscard]] u32 assetTokenAt(Entity entity) const noexcept;
    [[nodiscard]] const char *assetPathAt(u32 slot) const noexcept;
    [[nodiscard]] const char *assetPathAt(Entity entity) const noexcept;
    [[nodiscard]] bool hasAssetAt(u32 slot) const noexcept;

    void setName(Entity entity, const char *name) noexcept;
    [[nodiscard]] const char *nameOf(Entity entity) const noexcept;
    [[nodiscard]] const char *nameAt(u32 slot) const noexcept;

    void setScript(Entity entity, const char *name) noexcept;
    [[nodiscard]] const char *scriptAt(Entity entity) const noexcept;

    void setCollider(Entity entity, const scene::ColliderComponent &collider) noexcept;
    [[nodiscard]] scene::ColliderComponent *colliderAt(Entity entity) noexcept;
    [[nodiscard]] const scene::ColliderComponent *colliderAt(Entity entity) const noexcept;

    void setLightComponent(Entity entity, const scene::LightComponent &light) noexcept;
    [[nodiscard]] scene::LightComponent *lightComponentAt(Entity entity) noexcept;
    [[nodiscard]] const scene::LightComponent *lightComponentAt(Entity entity) const noexcept;

    void setAnimation(Entity entity, const scene::AnimationComponent &animation) noexcept;
    [[nodiscard]] scene::AnimationComponent *animationAt(Entity entity) noexcept;
    [[nodiscard]] const scene::AnimationComponent *animationAt(Entity entity) const noexcept;
    void setSkinnedAnimation(Entity entity,
                             const scene::SkinnedAnimationComponent &animation) noexcept;
    [[nodiscard]] scene::SkinnedAnimationComponent *skinnedAnimationAt(Entity entity) noexcept;
    [[nodiscard]] const scene::SkinnedAnimationComponent *skinnedAnimationAt(
        Entity entity) const noexcept;
    [[nodiscard]] bool hasSkinnedAnimation(Entity entity) const noexcept;

    // Raw setters used by prefab refresh and scene loading: they do not mark a
    // prefab override.
    void setLocalTransformRaw(Entity entity, const scene::TransformComponent &transform) noexcept;
    void setRenderRaw(Entity entity, const scene::RenderComponent &render) noexcept;
    void setColliderRaw(Entity entity, const scene::ColliderComponent &collider) noexcept;
    void setLightRaw(Entity entity, const scene::LightComponent &light) noexcept;
    void setAnimationRaw(Entity entity, const scene::AnimationComponent &animation) noexcept;
    void setSkinnedAnimationRaw(Entity entity,
                                const scene::SkinnedAnimationComponent &animation) noexcept;
    void setNameRaw(Entity entity, const char *name) noexcept;
    void setScriptRaw(Entity entity, const char *name) noexcept;

    // ---- Typed component API ---------------------------------------------
    template <typename T>
    [[nodiscard]] static constexpr u32 componentBit() noexcept
    {
        if constexpr (std::is_same_v<T, scene::TransformComponent>) {
            return scene::kComponentTransform;
        } else if constexpr (std::is_same_v<T, scene::RenderComponent>) {
            return scene::kComponentRender;
        } else if constexpr (std::is_same_v<T, scene::ColliderComponent>) {
            return scene::kComponentCollider;
        } else if constexpr (std::is_same_v<T, scene::LightComponent>) {
            return scene::kComponentLight;
        } else if constexpr (std::is_same_v<T, scene::ScriptComponent>) {
            return scene::kComponentScript;
        } else if constexpr (std::is_same_v<T, scene::NameComponent>) {
            return scene::kComponentName;
        } else if constexpr (std::is_same_v<T, scene::AnimationComponent>) {
            return scene::kComponentAnimation;
        } else if constexpr (std::is_same_v<T, scene::SkinnedAnimationComponent>) {
            return scene::kComponentSkinnedAnimation;
        } else {
            return 0u;
        }
    }

    template <typename T>
    [[nodiscard]] bool hasComponent(Entity entity) const noexcept
    {
        if (!isValid(entity)) {
            return false;
        }
        return (mask_[entity.index] & componentBit<T>()) != 0u;
    }

    template <typename T>
    [[nodiscard]] T *getComponent(Entity entity) noexcept
    {
        if (!hasComponent<T>(entity)) {
            return nullptr;
        }
        return &componentRef<T>(entity.index);
    }

    template <typename T>
    [[nodiscard]] const T *getComponent(Entity entity) const noexcept
    {
        if (!hasComponent<T>(entity)) {
            return nullptr;
        }
        return &componentRefConst<T>(entity.index);
    }

    template <typename T>
    bool addComponent(Entity entity) noexcept
    {
        if (!isValid(entity)) {
            return false;
        }
        const u32 slot = entity.index;
        if constexpr (std::is_same_v<T, scene::TransformComponent> ||
                      std::is_same_v<T, scene::NameComponent>) {
            return true;
        } else if constexpr (std::is_same_v<T, scene::RenderComponent>) {
            if ((mask_[slot] & scene::kComponentRender) == 0u) {
                render_[slot] = scene::RenderComponent{};
                mask_[slot] |= scene::kComponentRender;
            }
            return true;
        } else if constexpr (std::is_same_v<T, scene::ColliderComponent>) {
            if ((mask_[slot] & scene::kComponentCollider) == 0u) {
                collider_[slot] = scene::ColliderComponent{};
                mask_[slot] |= scene::kComponentCollider;
            }
            return true;
        } else if constexpr (std::is_same_v<T, scene::LightComponent>) {
            if ((mask_[slot] & scene::kComponentLight) == 0u) {
                lightComp_[slot] = scene::LightComponent{};
                mask_[slot] |= scene::kComponentLight;
            }
            return true;
        } else if constexpr (std::is_same_v<T, scene::ScriptComponent>) {
            if ((mask_[slot] & scene::kComponentScript) == 0u) {
                script_[slot] = scene::ScriptComponent{};
                mask_[slot] |= scene::kComponentScript;
            }
            return true;
        } else if constexpr (std::is_same_v<T, scene::AnimationComponent>) {
            if ((mask_[slot] & scene::kComponentAnimation) == 0u) {
                animation_[slot] = scene::AnimationComponent{};
                mask_[slot] |= scene::kComponentAnimation;
            }
            return true;
        } else if constexpr (std::is_same_v<T, scene::SkinnedAnimationComponent>) {
            if ((mask_[slot] & scene::kComponentSkinnedAnimation) == 0u) {
                skinnedAnimation_[slot] = scene::SkinnedAnimationComponent{};
                mask_[slot] |= scene::kComponentSkinnedAnimation;
            }
            return true;
        } else {
            return false;
        }
    }

    template <typename T>
    bool removeComponent(Entity entity) noexcept
    {
        if (!isValid(entity)) {
            return false;
        }
        if constexpr (std::is_same_v<T, scene::TransformComponent> ||
                      std::is_same_v<T, scene::NameComponent>) {
            return false;
        } else {
            const u32 bit = componentBit<T>();
            if (bit == 0u) {
                return false;
            }
            mask_[entity.index] &= ~bit;
            return true;
        }
    }

    template <typename... Ts, typename Fn>
    void forEach(Fn &&fn) noexcept
    {
        for (u32 slot = 0; slot < slotCount_; ++slot) {
            if (!alive_[slot] || !hasAll<Ts...>(slot)) {
                continue;
            }
            fn(Entity{slot, generation_[slot]}, componentRef<Ts>(slot)...);
        }
    }

    template <typename... Ts>
    [[nodiscard]] u32 countWith() const noexcept
    {
        u32 total = 0;
        for (u32 slot = 0; slot < slotCount_; ++slot) {
            if (alive_[slot] && hasAll<Ts...>(slot)) {
                ++total;
            }
        }
        return total;
    }

    // ---- Prefab instance metadata ----------------------------------------
    void setPrefabInstance(Entity entity, u32 prefabId, u32 nodeIndex,
                           u32 overrideMask) noexcept;
    [[nodiscard]] u32 prefabIdAt(u32 slot) const noexcept;
    [[nodiscard]] u32 prefabNodeAt(u32 slot) const noexcept;
    [[nodiscard]] u32 overrideMaskAt(u32 slot) const noexcept;
    [[nodiscard]] u32 componentMask(Entity entity) const noexcept;
    void markOverride(u32 slot, u32 bits) noexcept;
    void markTransformsDirty() noexcept { transformsDirty_ = true; }

    // ---- Lights -----------------------------------------------------------
    void clearLights() noexcept;
    u32 addDirectionalLight(Vec3 direction, Vec3 color, f32 intensity) noexcept;
    u32 addPointLight(Vec3 position, Vec3 color, f32 intensity, f32 range) noexcept;
    u32 addSpotLight(Vec3 position, Vec3 direction, Vec3 color, f32 intensity, f32 range,
                     f32 innerAngle, f32 outerAngle) noexcept;
    [[nodiscard]] u32 lightCount() const noexcept { return lightCount_; }
    [[nodiscard]] const renderer::Light &lightAt(u32 index) const noexcept;
    void buildLightBuffer(Vec3 viewPosition, renderer::LightBuffer &out) const noexcept;

    // Optional scene heightmap terrain (one per scene).
    [[nodiscard]] bool hasTerrain() const noexcept { return terrain_.valid(); }
    [[nodiscard]] terrain::Terrain &terrain() noexcept { return terrain_; }
    [[nodiscard]] const terrain::Terrain &terrain() const noexcept { return terrain_; }
    void setTerrain(const terrain::Terrain &terrain) noexcept { terrain_ = terrain; }
    void clearTerrain() noexcept { terrain_.clear(); }

    // Called by the engine once per fixed step, before the game writes.
    void beginStep() noexcept;

private:
    template <typename T>
    [[nodiscard]] bool hasComponentSlot(u32 slot) const noexcept
    {
        return (mask_[slot] & componentBit<T>()) != 0u;
    }

    template <typename... Ts>
    [[nodiscard]] bool hasAll(u32 slot) const noexcept
    {
        return (hasComponentSlot<Ts>(slot) && ...);
    }

    template <typename T>
    [[nodiscard]] T &componentRef(u32 slot) noexcept
    {
        if constexpr (std::is_same_v<T, scene::TransformComponent>) {
            return local_[slot];
        } else if constexpr (std::is_same_v<T, scene::RenderComponent>) {
            return render_[slot];
        } else if constexpr (std::is_same_v<T, scene::ColliderComponent>) {
            return collider_[slot];
        } else if constexpr (std::is_same_v<T, scene::LightComponent>) {
            return lightComp_[slot];
        } else if constexpr (std::is_same_v<T, scene::ScriptComponent>) {
            return script_[slot];
        } else if constexpr (std::is_same_v<T, scene::AnimationComponent>) {
            return animation_[slot];
        } else if constexpr (std::is_same_v<T, scene::SkinnedAnimationComponent>) {
            return skinnedAnimation_[slot];
        } else {
            return name_[slot];
        }
    }

    template <typename T>
    [[nodiscard]] const T &componentRefConst(u32 slot) const noexcept
    {
        if constexpr (std::is_same_v<T, scene::TransformComponent>) {
            return local_[slot];
        } else if constexpr (std::is_same_v<T, scene::RenderComponent>) {
            return render_[slot];
        } else if constexpr (std::is_same_v<T, scene::ColliderComponent>) {
            return collider_[slot];
        } else if constexpr (std::is_same_v<T, scene::LightComponent>) {
            return lightComp_[slot];
        } else if constexpr (std::is_same_v<T, scene::ScriptComponent>) {
            return script_[slot];
        } else if constexpr (std::is_same_v<T, scene::AnimationComponent>) {
            return animation_[slot];
        } else if constexpr (std::is_same_v<T, scene::SkinnedAnimationComponent>) {
            return skinnedAnimation_[slot];
        } else {
            return name_[slot];
        }
    }

    void unlinkFromParent(u32 slot) noexcept;
    void buildOrder() noexcept;
    void markDirtySlot(u32 slot) noexcept;
    [[nodiscard]] bool validSlot(u32 slot) const noexcept
    {
        return slot < slotCount_ && alive_[slot] != 0u;
    }

    scene::TransformComponent *local_ = nullptr;
    scene::TransformComponent *previous_ = nullptr;
    scene::RenderComponent *render_ = nullptr;
    scene::ColliderComponent *collider_ = nullptr;
    scene::LightComponent *lightComp_ = nullptr;
    scene::ScriptComponent *script_ = nullptr;
    scene::AnimationComponent *animation_ = nullptr;
    scene::SkinnedAnimationComponent *skinnedAnimation_ = nullptr;
    scene::NameComponent *name_ = nullptr;
    u32 *animClip_ = nullptr;
    f32 *animTime_ = nullptr;

    u32 *mask_ = nullptr;
    u32 *generation_ = nullptr;
    u8 *alive_ = nullptr;

    u32 *parent_ = nullptr;
    u32 *firstChild_ = nullptr;
    u32 *nextSibling_ = nullptr;
    u32 *prevSibling_ = nullptr;

    Mat4 *world_ = nullptr;
    Mat4 *renderWorld_ = nullptr;
    u32 *order_ = nullptr;
    u32 *stack_ = nullptr;
    u8 *visited_ = nullptr;

    u32 *prefabId_ = nullptr;
    u32 *prefabNode_ = nullptr;
    u32 *overrideMask_ = nullptr;

    renderer::Light *lights_ = nullptr;
    u32 lightCount_ = 0;

    terrain::Terrain terrain_;
    u32 capacity_ = 0;
    u32 slotCount_ = 0;
    u32 aliveCount_ = 0;
    u32 orderCount_ = 0;
    u32 freeHead_ = kInvalidEntity;
    bool transformsDirty_ = true;
};

// Packs a linear colour into the 0x00RRGGBB word the rasterizer writes.
[[nodiscard]] inline u32 packColor(Vec3 rgb) noexcept
{
    const auto toByte = [](f32 v) noexcept -> u32 {
        return static_cast<u32>(clampf(v, 0.0f, 1.0f) * 255.0f + 0.5f);
    };
    return (toByte(rgb.x) << 16) | (toByte(rgb.y) << 8) | toByte(rgb.z);
}

} // namespace apex
