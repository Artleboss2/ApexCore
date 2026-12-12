#include "core/World.h"

#include <cmath>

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

    // Nine arrays * 4 bytes = 36 bytes per entity, carved once. Nothing is
    // allocated afterwards, whatever the game does.
    positionX_ = arena.allocateArray<f32>(capacity);
    positionY_ = arena.allocateArray<f32>(capacity);
    positionZ_ = arena.allocateArray<f32>(capacity);
    rotationY_ = arena.allocateArray<f32>(capacity);
    scale_ = arena.allocateArray<f32>(capacity);
    previousX_ = arena.allocateArray<f32>(capacity);
    previousY_ = arena.allocateArray<f32>(capacity);
    previousZ_ = arena.allocateArray<f32>(capacity);
    previousRotationY_ = arena.allocateArray<f32>(capacity);

    if (positionX_ == nullptr || positionY_ == nullptr || positionZ_ == nullptr ||
        rotationY_ == nullptr || scale_ == nullptr || previousX_ == nullptr ||
        previousY_ == nullptr || previousZ_ == nullptr || previousRotationY_ == nullptr) {
        return false;
    }

    capacity_ = capacity;
    count_ = 0;
    return true;
}

usize World::byteSize() const noexcept
{
    return static_cast<usize>(capacity_) * 9u * sizeof(f32);
}

bool World::spawn(f32 x, f32 y, f32 z, f32 scale) noexcept
{
    if (count_ >= capacity_) {
        return false;
    }

    const u32 index = count_;
    positionX_[index] = x;
    positionY_[index] = y;
    positionZ_[index] = z;
    rotationY_[index] = 0.0f;
    scale_[index] = scale;
    // The previous state starts equal to the current one, so the first frame
    // does not interpolate from the origin.
    previousX_[index] = x;
    previousY_[index] = y;
    previousZ_[index] = z;
    previousRotationY_[index] = 0.0f;

    ++count_;
    return true;
}

void World::setPosition(u32 index, f32 x, f32 y, f32 z) noexcept
{
    if (index >= count_) {
        return;
    }
    positionX_[index] = x;
    positionY_[index] = y;
    positionZ_[index] = z;
}

void World::setRotationY(u32 index, f32 radians) noexcept
{
    if (index >= count_) {
        return;
    }
    rotationY_[index] = radians;
}

void World::setScale(u32 index, f32 scale) noexcept
{
    if (index >= count_) {
        return;
    }
    scale_[index] = scale;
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
            scale_[i],
            previousRotationY_[i] + (rotationY_[i] - previousRotationY_[i]) * t,
            0.0f,
            0.0f,
            0.0f,
        };
    }
}

} // namespace apex::core
