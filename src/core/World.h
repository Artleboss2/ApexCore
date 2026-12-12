#pragma once

#include "core/Types.h"

namespace apex::memory {
class ArenaAllocator;
}

namespace apex::renderer {
class Renderer;
struct InstanceData;
} // namespace apex::renderer

namespace apex::core {

// Scene storage, data-oriented.
//
// There is no Entity class: an entity is one slot in eight parallel float
// arrays (32 bytes per entity). Game code writes into contiguous memory and the
// simulation loop walks a straight line, so the CPU prefetcher is happy and no
// pointer chase happens.
//
// The arrays are carved once from the arena at start-up. spawn() and the
// setters never allocate: the capacity is fixed, and a full world simply
// refuses the spawn.
class World {
public:
    static constexpr u32 kMaxEntities = 4096;

    World() = default;
    World(const World &) = delete;
    World &operator=(const World &) = delete;

    // Allocates the SoA block (8 arrays * capacity). Called by the engine.
    [[nodiscard]] bool init(memory::ArenaAllocator &arena, u32 capacity) noexcept;

    [[nodiscard]] u32 capacity() const noexcept { return capacity_; }
    [[nodiscard]] u32 count() const noexcept { return count_; }
    [[nodiscard]] usize byteSize() const noexcept;
    [[nodiscard]] bool isFull() const noexcept { return count_ >= capacity_; }

    // Appends one cube. Positions are world-space, scale is the cube size
    // (1.0 = one unit). Returns false when the world is full; the call is not
    // [[nodiscard]] so game loops can ignore it without a warning.
    bool spawn(f32 x, f32 y, f32 z, f32 scale) noexcept;

    // Drops every entity. The storage stays: the next spawn reuses slot 0.
    void clear() noexcept { count_ = 0; }

    // Out-of-range indices are ignored, never fatal.
    void setPosition(u32 index, f32 x, f32 y, f32 z) noexcept;
    void setRotationY(u32 index, f32 radians) noexcept;
    void setScale(u32 index, f32 scale) noexcept;

    // Called by the engine once per fixed step, before the game writes. It
    // keeps the previous state so the renderer can interpolate between steps.
    void beginStep() noexcept;

private:
    friend class renderer::Renderer;

    // Fills the 32-byte instance stream. Renderer-only: game code does not
    // touch the GPU layout.
    void writeInstances(renderer::InstanceData *out, f32 alpha) const noexcept;

    // SoA: one array per field, plus the previous state for interpolation.
    f32 *positionX_ = nullptr;
    f32 *positionY_ = nullptr;
    f32 *positionZ_ = nullptr;
    f32 *rotationY_ = nullptr;
    f32 *scale_ = nullptr;
    f32 *previousX_ = nullptr;
    f32 *previousY_ = nullptr;
    f32 *previousZ_ = nullptr;
    f32 *previousRotationY_ = nullptr;

    u32 capacity_ = 0;
    u32 count_ = 0;
};

} // namespace apex::core
