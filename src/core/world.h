#pragma once

#include "core/math.h"
#include "core/types.h"
#include "renderer/renderer.h"

namespace apex::memory {
class ArenaAllocator;
}

namespace apex {

// Scene storage, data-oriented.
//
// No Entity class: an entity is one slot in parallel arrays (mesh, texture,
// colour, PBR material, transform and previous transform). The renderer walks
// those arrays in order, so the whole scene is a straight memory pass. All
// arrays are carved once from the arena; spawn never allocates.
class World {
public:
    static constexpr u32 kMaxEntities = 4096;
    static constexpr u32 kInvalidEntity = 0xFFFFFFFFu;

    World() = default;
    World(const World &) = delete;
    World &operator=(const World &) = delete;

    [[nodiscard]] bool init(memory::ArenaAllocator &arena, u32 capacity) noexcept;

    [[nodiscard]] u32 capacity() const noexcept { return capacity_; }
    [[nodiscard]] u32 count() const noexcept { return count_; }
    [[nodiscard]] usize byteSize() const noexcept;
    [[nodiscard]] bool isFull() const noexcept { return count_ >= capacity_; }

    // Appends one box/sphere/cylinder/quad. position is the centre, size the
    // full extent per axis. Returns the index, or kInvalidEntity when full.
    u32 spawn(renderer::MeshId mesh, Vec3 position, Vec3 size) noexcept;

    void clear() noexcept { count_ = 0; }

    // Out-of-range indices are ignored, never fatal.
    void setPosition(u32 index, Vec3 position) noexcept;
    void setScale(u32 index, Vec3 size) noexcept;
    void setRotationX(u32 index, f32 radians) noexcept;
    void setRotationY(u32 index, f32 radians) noexcept;
    void setRotationZ(u32 index, f32 radians) noexcept;
    void setColor(u32 index, Vec3 rgb) noexcept;
    // Albedo tint (sRGB bytes, multiplied with the linear texture).
    void setAlbedo(u32 index, Vec3 rgb) noexcept { setColor(index, rgb); }
    void setTexture(u32 index, renderer::TextureId texture) noexcept;
    // PBR material override: roughness 0.05..1, metallic 0..1, linear emission.
    void setMaterial(u32 index, f32 roughness, f32 metallic, Vec3 emissive) noexcept;
    void setRoughness(u32 index, f32 roughness) noexcept;
    void setMetallic(u32 index, f32 metallic) noexcept;
    void setEmissive(u32 index, Vec3 emissive) noexcept;

    [[nodiscard]] renderer::MeshId meshAt(u32 index) const noexcept;
    [[nodiscard]] u32 colorAt(u32 index) const noexcept;
    [[nodiscard]] renderer::TextureId textureAt(u32 index) const noexcept;
    [[nodiscard]] f32 roughnessAt(u32 index) const noexcept;
    [[nodiscard]] f32 metallicAt(u32 index) const noexcept;
    [[nodiscard]] Vec3 emissiveAt(u32 index) const noexcept;
    [[nodiscard]] Vec3 positionAt(u32 index) const noexcept;
    [[nodiscard]] Vec3 scaleAt(u32 index) const noexcept;
    [[nodiscard]] Vec3 rotationAt(u32 index) const noexcept;

    // Lights: direction is the way the light travels. Spot angles are in
    // radians. The World keeps up to kMaxWorldLights lights.
    void clearLights() noexcept;
    u32 addDirectionalLight(Vec3 direction, Vec3 color, f32 intensity) noexcept;
    u32 addPointLight(Vec3 position, Vec3 color, f32 intensity, f32 range) noexcept;
    u32 addSpotLight(Vec3 position, Vec3 direction, Vec3 color, f32 intensity, f32 range,
                     f32 innerAngle, f32 outerAngle) noexcept;
    [[nodiscard]] u32 lightCount() const noexcept { return lightCount_; }
    [[nodiscard]] const renderer::Light &lightAt(u32 index) const noexcept;
    // Sorts lights by influence for the view position, keeps the best
    // kMaxLights and adds the default key light when the scene has none.
    void buildLightBuffer(Vec3 viewPosition, renderer::LightBuffer &out) const noexcept;

    // Called by the engine once per fixed step, before the game writes.
    void beginStep() noexcept;

    // Render state, interpolated between the previous and the current step.
    void renderState(u32 index, f32 alpha, Vec3 &position, Vec3 &rotation) const noexcept;

private:
    u32 *mesh_ = nullptr;
    u32 *texture_ = nullptr;
    u32 *color_ = nullptr;
    f32 *roughness_ = nullptr;
    f32 *metallic_ = nullptr;
    f32 *emissiveR_ = nullptr;
    f32 *emissiveG_ = nullptr;
    f32 *emissiveB_ = nullptr;
    f32 *positionX_ = nullptr;
    f32 *positionY_ = nullptr;
    f32 *positionZ_ = nullptr;
    f32 *scaleX_ = nullptr;
    f32 *scaleY_ = nullptr;
    f32 *scaleZ_ = nullptr;
    f32 *rotationX_ = nullptr;
    f32 *rotationY_ = nullptr;
    f32 *rotationZ_ = nullptr;

    // Previous state, used by the renderer to interpolate between steps.
    f32 *previousX_ = nullptr;
    f32 *previousY_ = nullptr;
    f32 *previousZ_ = nullptr;
    f32 *previousRotationX_ = nullptr;
    f32 *previousRotationY_ = nullptr;
    f32 *previousRotationZ_ = nullptr;

    renderer::Light *lights_ = nullptr;
    u32 lightCount_ = 0;

    u32 capacity_ = 0;
    u32 count_ = 0;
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
