#include "core/World.h"

#include <cmath>

#include "memory/ArenaAllocator.h"

namespace apex::core {

namespace {

// Golden angle (pi * (3 - sqrt(5))): spreads N points evenly over a disc without
// any storage for positions.
constexpr f32 kGoldenAngle = 2.399963229728653f;

// Integer hash, so the layout is identical on every platform and every run.
// No std::random and no per-entity RNG state: determinism is part of the design.
f32 hash01(u32 index, u32 salt) noexcept
{
    u32 x = index * 747796405u + salt * 2891336453u;
    x ^= x >> 16;
    x *= 2246822519u;
    x ^= x >> 13;
    x *= 3266489917u;
    x ^= x >> 16;
    return static_cast<f32>(x & 0x00FFFFFFu) / static_cast<f32>(0x01000000u);
}

} // namespace

bool World::init(memory::ArenaAllocator &arena, u32 entityCount) noexcept
{
    if (entityCount > kMaxEntities) {
        entityCount = kMaxEntities;
    }
    if (entityCount == 0) {
        return false;
    }

    // One contiguous carve per field. All eight fields together are 32 bytes per
    // entity, so 1024 entities cost 32 KiB for the whole world.
    angle_ = arena.allocateArray<f32>(entityCount);
    previousAngle_ = arena.allocateArray<f32>(entityCount);
    spin_ = arena.allocateArray<f32>(entityCount);
    previousSpin_ = arena.allocateArray<f32>(entityCount);
    radius_ = arena.allocateArray<f32>(entityCount);
    orbitSpeed_ = arena.allocateArray<f32>(entityCount);
    spinSpeed_ = arena.allocateArray<f32>(entityCount);
    scale_ = arena.allocateArray<f32>(entityCount);

    if (angle_ == nullptr || previousAngle_ == nullptr || spin_ == nullptr ||
        previousSpin_ == nullptr || radius_ == nullptr || orbitSpeed_ == nullptr ||
        spinSpeed_ == nullptr || scale_ == nullptr) {
        return false;
    }

    count_ = entityCount;

    for (u32 i = 0; i < count_; ++i) {
        radius_[i] = 3.0f + 9.0f * hash01(i, 1u);
        angle_[i] = static_cast<f32>(i) * kGoldenAngle + hash01(i, 2u) * 0.5f;
        previousAngle_[i] = angle_[i];
        orbitSpeed_[i] = 0.08f + 0.22f * hash01(i, 3u);
        spin_[i] = 0.0f;
        previousSpin_[i] = 0.0f;
        spinSpeed_[i] = 0.5f + 1.5f * hash01(i, 4u);
        scale_[i] = 0.35f + 0.55f * hash01(i, 5u);
    }

    return true;
}

void World::update(f32 fixedDeltaSeconds) noexcept
{
    // Straight-line pass over contiguous arrays: no branches, no pointers, no
    // allocation. The previous values are kept for interpolation only.
    for (u32 i = 0; i < count_; ++i) {
        previousAngle_[i] = angle_[i];
        angle_[i] += orbitSpeed_[i] * fixedDeltaSeconds;
        previousSpin_[i] = spin_[i];
        spin_[i] += spinSpeed_[i] * fixedDeltaSeconds;
    }
}

void World::writeInstances(renderer::InstanceData *out, f32 alpha) const noexcept
{
    const f32 t = alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha);
    const u32 n = count_;

    for (u32 i = 0; i < n; ++i) {
        const f32 a = previousAngle_[i] + (angle_[i] - previousAngle_[i]) * t;
        const f32 s = previousSpin_[i] + (spin_[i] - previousSpin_[i]) * t;
        const f32 r = radius_[i];
        const f32 sc = scale_[i];

        // Written in place into the renderer staging array: 32 bytes per
        // instance, sequential, no temporary container.
        out[i] = renderer::InstanceData{
            std::cos(a) * r, // x
            sc * 0.5f,       // y: cube rests on the ground plane
            std::sin(a) * r, // z
            sc,              // scale
            s,               // rotation around Y
            0.0f,
            0.0f,
            0.0f,
        };
    }
}

usize World::byteSize() const noexcept
{
    return static_cast<usize>(count_) * 8u * sizeof(f32);
}

} // namespace apex::core
