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

    // Nine arrays per entity, plus the mesh, texture and colour words: 64 bytes
    // per slot, allocated once, never resized.
    mesh_ = arena.allocateArray<u32>(capacity);
    texture_ = arena.allocateArray<u32>(capacity);
    color_ = arena.allocateArray<u32>(capacity);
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
    previousRotationY_ = arena.allocateArray<f32>(capacity);

    const bool ok = mesh_ != nullptr && texture_ != nullptr && color_ != nullptr &&
                    positionX_ != nullptr && positionY_ != nullptr && positionZ_ != nullptr &&
                    scaleX_ != nullptr && scaleY_ != nullptr && scaleZ_ != nullptr &&
                    rotationX_ != nullptr && rotationY_ != nullptr && rotationZ_ != nullptr &&
                    previousX_ != nullptr && previousY_ != nullptr && previousZ_ != nullptr &&
                    previousRotationY_ != nullptr;
    if (!ok) {
        return false;
    }

    capacity_ = capacity;
    count_ = 0;
    return true;
}

usize World::byteSize() const noexcept
{
    return static_cast<usize>(capacity_) * 16u * sizeof(u32);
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
    previousRotationY_[index] = 0.0f;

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
    rotation = Vec3(rotationX_[index],
                    lerp(previousRotationY_[index], rotationY_[index], t),
                    rotationZ_[index]);
}

void World::beginStep() noexcept
{
    for (u32 i = 0; i < count_; ++i) {
        previousX_[i] = positionX_[i];
        previousY_[i] = positionY_[i];
        previousZ_[i] = positionZ_[i];
        previousRotationY_[i] = rotationY_[i];
    }
}

} // namespace apex
