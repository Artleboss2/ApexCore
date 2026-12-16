#include "core/world.h"

#include "core/arena.h"

namespace apex {

bool World::init(memory::ArenaAllocator &arena, u32 capacity) noexcept
{
    if (capacity > kMaxEntities) {
        capacity = kMaxEntities;
    }
    if (capacity == 0) {
        return false;
    }

    // Twenty-three words per entity: 92 bytes per slot, allocated once, never
    // resized.
    mesh_ = arena.allocateArray<u32>(capacity);
    texture_ = arena.allocateArray<u32>(capacity);
    color_ = arena.allocateArray<u32>(capacity);
    roughness_ = arena.allocateArray<f32>(capacity);
    metallic_ = arena.allocateArray<f32>(capacity);
    emissiveR_ = arena.allocateArray<f32>(capacity);
    emissiveG_ = arena.allocateArray<f32>(capacity);
    emissiveB_ = arena.allocateArray<f32>(capacity);
    positionX_ = arena.allocateArray<f32>(capacity);
    positionY_ = arena.allocateArray<f32>(capacity);
    positionZ_ = arena.allocateArray<f32>(capacity);
    scaleX_ = arena.allocateArray<f32>(capacity);
    scaleY_ = arena.allocateArray<f32>(capacity);
    scaleZ_ = arena.allocateArray<f32>(capacity);
    rotationX_ = arena.allocateArray<f32>(capacity);
    rotationY_ = arena.allocateArray<f32>(capacity);
    rotationZ_ = arena.allocateArray<f32>(capacity);
    previousX_ = arena.allocateArray<f32>(capacity);
    previousY_ = arena.allocateArray<f32>(capacity);
    previousZ_ = arena.allocateArray<f32>(capacity);
    previousRotationX_ = arena.allocateArray<f32>(capacity);
    previousRotationY_ = arena.allocateArray<f32>(capacity);
    previousRotationZ_ = arena.allocateArray<f32>(capacity);
    lights_ = arena.allocateArray<renderer::Light>(renderer::kMaxWorldLights);

    const bool ok = mesh_ != nullptr && texture_ != nullptr && color_ != nullptr &&
                    roughness_ != nullptr && metallic_ != nullptr &&
                    emissiveR_ != nullptr && emissiveG_ != nullptr &&
                    emissiveB_ != nullptr &&
                    positionX_ != nullptr && positionY_ != nullptr && positionZ_ != nullptr &&
                    scaleX_ != nullptr && scaleY_ != nullptr && scaleZ_ != nullptr &&
                    rotationX_ != nullptr && rotationY_ != nullptr && rotationZ_ != nullptr &&
                    previousX_ != nullptr && previousY_ != nullptr && previousZ_ != nullptr &&
                    previousRotationX_ != nullptr && previousRotationY_ != nullptr &&
                    previousRotationZ_ != nullptr && lights_ != nullptr;
    if (!ok) {
        return false;
    }

    capacity_ = capacity;
    count_ = 0;
    lightCount_ = 0;
    return true;
}

usize World::byteSize() const noexcept
{
    return static_cast<usize>(capacity_) * 23u * sizeof(u32) +
           static_cast<usize>(renderer::kMaxWorldLights) * sizeof(renderer::Light);
}

u32 World::spawn(renderer::MeshId mesh, Vec3 position, Vec3 size) noexcept
{
    if (count_ >= capacity_) {
        return kInvalidEntity;
    }

    const u32 index = count_;
    mesh_[index] = static_cast<u32>(mesh);
    texture_[index] = static_cast<u32>(renderer::TextureId::White);
    color_[index] = packColor(Vec3(0.8f, 0.8f, 0.8f));
    roughness_[index] = renderer::materialRoughness(renderer::TextureId::White);
    metallic_[index] = renderer::materialMetallic(renderer::TextureId::White);
    emissiveR_[index] = 0.0f;
    emissiveG_[index] = 0.0f;
    emissiveB_[index] = 0.0f;
    positionX_[index] = position.x;
    positionY_[index] = position.y;
    positionZ_[index] = position.z;
    scaleX_[index] = size.x;
    scaleY_[index] = size.y;
    scaleZ_[index] = size.z;
    rotationX_[index] = 0.0f;
    rotationY_[index] = 0.0f;
    rotationZ_[index] = 0.0f;
    previousX_[index] = position.x;
    previousY_[index] = position.y;
    previousZ_[index] = position.z;
    previousRotationX_[index] = 0.0f;
    previousRotationY_[index] = 0.0f;
    previousRotationZ_[index] = 0.0f;

    ++count_;
    return index;
}

void World::setPosition(u32 index, Vec3 position) noexcept
{
    if (index >= count_) {
        return;
    }
    positionX_[index] = position.x;
    positionY_[index] = position.y;
    positionZ_[index] = position.z;
}

void World::setScale(u32 index, Vec3 size) noexcept
{
    if (index >= count_) {
        return;
    }
    scaleX_[index] = size.x;
    scaleY_[index] = size.y;
    scaleZ_[index] = size.z;
}

void World::setRotationX(u32 index, f32 radians) noexcept
{
    if (index >= count_) {
        return;
    }
    rotationX_[index] = radians;
}

void World::setRotationY(u32 index, f32 radians) noexcept
{
    if (index >= count_) {
        return;
    }
    rotationY_[index] = radians;
}

void World::setRotationZ(u32 index, f32 radians) noexcept
{
    if (index >= count_) {
        return;
    }
    rotationZ_[index] = radians;
}

void World::setColor(u32 index, Vec3 rgb) noexcept
{
    if (index >= count_) {
        return;
    }
    color_[index] = packColor(rgb);
}

void World::setTexture(u32 index, renderer::TextureId texture) noexcept
{
    if (index >= count_) {
        return;
    }
    texture_[index] = static_cast<u32>(texture);
    // A new texture brings its default PBR response; setMaterial() after
    // setTexture() overrides it for this entity.
    roughness_[index] = renderer::materialRoughness(texture);
    metallic_[index] = renderer::materialMetallic(texture);
}

void World::setMaterial(u32 index, f32 roughness, f32 metallic, Vec3 emissive) noexcept
{
    if (index >= count_) {
        return;
    }
    roughness_[index] = clampf(roughness, 0.045f, 1.0f);
    metallic_[index] = clampf(metallic, 0.0f, 1.0f);
    setEmissive(index, emissive);
}

void World::setRoughness(u32 index, f32 roughness) noexcept
{
    if (index >= count_) {
        return;
    }
    roughness_[index] = clampf(roughness, 0.045f, 1.0f);
}

void World::setMetallic(u32 index, f32 metallic) noexcept
{
    if (index >= count_) {
        return;
    }
    metallic_[index] = clampf(metallic, 0.0f, 1.0f);
}

void World::setEmissive(u32 index, Vec3 emissive) noexcept
{
    if (index >= count_) {
        return;
    }
    emissiveR_[index] = emissive.x > 0.0f ? emissive.x : 0.0f;
    emissiveG_[index] = emissive.y > 0.0f ? emissive.y : 0.0f;
    emissiveB_[index] = emissive.z > 0.0f ? emissive.z : 0.0f;
}

renderer::MeshId World::meshAt(u32 index) const noexcept
{
    return static_cast<renderer::MeshId>(mesh_[index < count_ ? index : 0]);
}

u32 World::colorAt(u32 index) const noexcept
{
    return color_[index < count_ ? index : 0];
}

renderer::TextureId World::textureAt(u32 index) const noexcept
{
    return static_cast<renderer::TextureId>(texture_[index < count_ ? index : 0]);
}

f32 World::roughnessAt(u32 index) const noexcept
{
    return roughness_[index < count_ ? index : 0];
}

f32 World::metallicAt(u32 index) const noexcept
{
    return metallic_[index < count_ ? index : 0];
}

Vec3 World::emissiveAt(u32 index) const noexcept
{
    const u32 i = index < count_ ? index : 0;
    return Vec3(emissiveR_[i], emissiveG_[i], emissiveB_[i]);
}

void World::clearLights() noexcept
{
    lightCount_ = 0;
}

u32 World::addDirectionalLight(Vec3 direction, Vec3 color, f32 intensity) noexcept
{
    if (lightCount_ >= renderer::kMaxWorldLights) {
        return kInvalidEntity;
    }
    const u32 index = lightCount_++;
    renderer::Light &light = lights_[index];
    light = renderer::Light{};
    light.type = renderer::LightType::Directional;
    light.direction = normalize(direction);
    light.color = color;
    light.intensity = intensity > 0.0f ? intensity : 0.0f;
    return index;
}

u32 World::addPointLight(Vec3 position, Vec3 color, f32 intensity, f32 range) noexcept
{
    if (lightCount_ >= renderer::kMaxWorldLights) {
        return kInvalidEntity;
    }
    const u32 index = lightCount_++;
    renderer::Light &light = lights_[index];
    light = renderer::Light{};
    light.type = renderer::LightType::Point;
    light.position = position;
    light.color = color;
    light.intensity = intensity > 0.0f ? intensity : 0.0f;
    light.range = range > 0.01f ? range : 0.01f;
    return index;
}

u32 World::addSpotLight(Vec3 position, Vec3 direction, Vec3 color, f32 intensity,
                        f32 range, f32 innerAngle, f32 outerAngle) noexcept
{
    if (lightCount_ >= renderer::kMaxWorldLights) {
        return kInvalidEntity;
    }
    const f32 limit = kPi * 0.5f;
    const f32 outer = clampf(outerAngle, 0.0f, limit);
    const f32 inner = clampf(innerAngle, 0.0f, outer);
    const u32 index = lightCount_++;
    renderer::Light &light = lights_[index];
    light = renderer::Light{};
    light.type = renderer::LightType::Spot;
    light.position = position;
    light.direction = normalize(direction);
    light.color = color;
    light.intensity = intensity > 0.0f ? intensity : 0.0f;
    light.range = range > 0.01f ? range : 0.01f;
    light.innerCos = std::cos(inner);
    light.outerCos = std::cos(outer);
    return index;
}

const renderer::Light &World::lightAt(u32 index) const noexcept
{
    return lights_[index < lightCount_ ? index : 0];
}

void World::buildLightBuffer(Vec3 viewPosition, renderer::LightBuffer &out) const noexcept
{
    out.count = 0;
    if (lightCount_ == 0) {
        // Scenes that never declared a light keep a default warm key light
        // from the upper right, matching the historical look.
        renderer::Light &key = out.lights[0];
        key = renderer::Light{};
        key.type = renderer::LightType::Directional;
        key.direction = normalize(Vec3(-0.40f, -0.82f, -0.41f));
        key.color = Vec3(1.0f, 0.97f, 0.93f);
        key.intensity = 2.2f;
        out.count = 1;
        return;
    }

    struct Scored {
        renderer::Light light;
        f32 score;
    };
    Scored scored[renderer::kMaxWorldLights];
    u32 scoredCount = 0;
    for (u32 i = 0; i < lightCount_; ++i) {
        const renderer::Light &light = lights_[i];
        const f32 luma = 0.2126f * light.color.x + 0.7152f * light.color.y +
                         0.0722f * light.color.z;
        f32 score = light.intensity * luma;
        if (light.type != renderer::LightType::Directional) {
            const Vec3 delta = light.position - viewPosition;
            const f32 dist2 = dot(delta, delta);
            const f32 ratio2 = dist2 / (light.range * light.range);
            score *= 1.0f / (1.0f + ratio2);
            if (light.type == renderer::LightType::Spot) {
                const f32 dist = std::sqrt(dist2);
                f32 cone = 0.0f;
                if (dist > 1e-5f) {
                    const f32 cosAngle = dot(light.direction, delta / dist);
                    const f32 denom = light.innerCos - light.outerCos;
                    const f32 t = denom > 1e-5f
                                      ? clampf((cosAngle - light.outerCos) / denom, 0.0f, 1.0f)
                                      : (cosAngle >= light.innerCos ? 1.0f : 0.0f);
                    cone = t * t * (3.0f - 2.0f * t);
                }
                score *= 0.05f + 0.95f * cone;
            }
        }
        scored[scoredCount].light = light;
        scored[scoredCount].score = score;
        ++scoredCount;
    }
    // Insertion sort: the buffer is small (<= 64) and already nearly ordered in
    // most frames. Highest influence first, then keep the first kMaxLights.
    for (u32 i = 1; i < scoredCount; ++i) {
        Scored current = scored[i];
        u32 j = i;
        while (j > 0 && scored[j - 1].score < current.score) {
            scored[j] = scored[j - 1];
            --j;
        }
        scored[j] = current;
    }
    const u32 keep = scoredCount < renderer::kMaxLights ? scoredCount : renderer::kMaxLights;
    for (u32 i = 0; i < keep; ++i) {
        out.lights[i] = scored[i].light;
    }
    out.count = keep;
}

Vec3 World::positionAt(u32 index) const noexcept
{
    const u32 i = index < count_ ? index : 0;
    return Vec3(positionX_[i], positionY_[i], positionZ_[i]);
}

Vec3 World::scaleAt(u32 index) const noexcept
{
    const u32 i = index < count_ ? index : 0;
    return Vec3(scaleX_[i], scaleY_[i], scaleZ_[i]);
}

Vec3 World::rotationAt(u32 index) const noexcept
{
    const u32 i = index < count_ ? index : 0;
    return Vec3(rotationX_[i], rotationY_[i], rotationZ_[i]);
}

void World::renderState(u32 index, f32 alpha, Vec3 &position, Vec3 &rotation) const noexcept
{
    if (index >= count_) {
        position = Vec3(0.0f);
        rotation = Vec3(0.0f);
        return;
    }
    const f32 t = clampf(alpha, 0.0f, 1.0f);
    position = Vec3(lerp(previousX_[index], positionX_[index], t),
                    lerp(previousY_[index], positionY_[index], t),
                    lerp(previousZ_[index], positionZ_[index], t));
    rotation = Vec3(lerp(previousRotationX_[index], rotationX_[index], t),
                    lerp(previousRotationY_[index], rotationY_[index], t),
                    lerp(previousRotationZ_[index], rotationZ_[index], t));
}

void World::beginStep() noexcept
{
    for (u32 i = 0; i < count_; ++i) {
        previousX_[i] = positionX_[i];
        previousY_[i] = positionY_[i];
        previousZ_[i] = positionZ_[i];
        previousRotationX_[i] = rotationX_[i];
        previousRotationY_[i] = rotationY_[i];
        previousRotationZ_[i] = rotationZ_[i];
    }
}

} // namespace apex
