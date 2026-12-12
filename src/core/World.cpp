#include "core/World.h"

#include "memory/ArenaAllocator.h"
#include "renderer/InstanceData.h"

namespace apex::core {

bool World::init(memory::ArenaAllocator &arena, u32 capacity) noexcept
{
    if (capacity > kMaxEntities) {
        capacity = kMaxEntities;
    }
    if (capacity == 0) {
        return false;
    }

    // Twelve arrays (11 floats + 1 packed colour) carved once, at start-up.
    positionX_ = arena.allocateArray<f32>(capacity);
    positionY_ = arena.allocateArray<f32>(capacity);
    positionZ_ = arena.allocateArray<f32>(capacity);
    scaleX_ = arena.allocateArray<f32>(capacity);
    scaleY_ = arena.allocateArray<f32>(capacity);
    scaleZ_ = arena.allocateArray<f32>(capacity);
    rotationY_ = arena.allocateArray<f32>(capacity);
    color_ = arena.allocateArray<u32>(capacity);
    previousX_ = arena.allocateArray<f32>(capacity);
    previousY_ = arena.allocateArray<f32>(capacity);
    previousZ_ = arena.allocateArray<f32>(capacity);
    previousRotationY_ = arena.allocateArray<f32>(capacity);

    if (positionX_ == nullptr || positionY_ == nullptr || positionZ_ == nullptr ||
        scaleX_ == nullptr || scaleY_ == nullptr || scaleZ_ == nullptr ||
        rotationY_ == nullptr || color_ == nullptr || previousX_ == nullptr ||
        previousY_ == nullptr || previousZ_ == nullptr || previousRotationY_ == nullptr) {
        return false;
    }

    capacity_ = capacity;
    count_ = 0;
    return true;
}

usize World::byteSize() const noexcept
{
    return static_cast<usize>(capacity_) * 12u * sizeof(f32);
}

u32 World::spawn(glm::vec3 position, glm::vec3 size) noexcept
{
    if (count_ >= capacity_) {
        return kInvalidEntity;
    }

    const u32 index = count_;
    positionX_[index] = position.x;
    positionY_[index] = position.y;
    positionZ_[index] = position.z;
    scaleX_[index] = size.x;
    scaleY_[index] = size.y;
    scaleZ_[index] = size.z;
    rotationY_[index] = 0.0f;
    color_[index] = renderer::packColor(0.8f, 0.8f, 0.8f);

    // The previous state starts equal to the current one, so the first frame
    // does not interpolate from the origin.
    previousX_[index] = position.x;
    previousY_[index] = position.y;
    previousZ_[index] = position.z;
    previousRotationY_[index] = 0.0f;

    ++count_;
    return index;
}

void World::setPosition(u32 index, glm::vec3 position) noexcept
{
    if (index >= count_) {
        return;
    }
    positionX_[index] = position.x;
    positionY_[index] = position.y;
    positionZ_[index] = position.z;
}

void World::setScale(u32 index, glm::vec3 size) noexcept
{
    if (index >= count_) {
        return;
    }
    scaleX_[index] = size.x;
    scaleY_[index] = size.y;
    scaleZ_[index] = size.z;
}

void World::setRotationY(u32 index, f32 radians) noexcept
{
    if (index >= count_) {
        return;
    }
    rotationY_[index] = radians;
}

void World::setColor(u32 index, glm::vec3 rgb) noexcept
{
    if (index >= count_) {
        return;
    }
    color_[index] = renderer::packColor(rgb.r, rgb.g, rgb.b);
}

void World::beginStep() noexcept
{
    // One sequential pass, no branch: the previous state is a memory copy the
    // hardware does at full bandwidth.
    for (u32 i = 0; i < count_; ++i) {
        previousX_[i] = positionX_[i];
        previousY_[i] = positionY_[i];
        previousZ_[i] = positionZ_[i];
        previousRotationY_[i] = rotationY_[i];
    }
}

void World::writeInstances(renderer::InstanceData *out, f32 alpha) const noexcept
{
    const f32 t = alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha);
    const u32 n = count_;

    for (u32 i = 0; i < n; ++i) {
        // 32 bytes per instance, written in place into the renderer staging
        // array: no temporary container, no allocation.
        out[i] = renderer::InstanceData{
            previousX_[i] + (positionX_[i] - previousX_[i]) * t,
            previousY_[i] + (positionY_[i] - previousY_[i]) * t,
            previousZ_[i] + (positionZ_[i] - previousZ_[i]) * t,
            previousRotationY_[i] + (rotationY_[i] - previousRotationY_[i]) * t,
            scaleX_[i],
            scaleY_[i],
            scaleZ_[i],
            color_[i],
        };
    }
}

} // namespace apex::core
