#pragma once

#include <glm/vec3.hpp>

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
// There is no Entity class: an entity is one slot in ten parallel arrays. Game
// code writes into contiguous memory and the renderer walks a straight line, so
// the CPU prefetcher is happy and no pointer chase happens.
//
// The arrays are carved once from the arena at start-up. spawn() and the
// setters never allocate: the capacity is fixed, and a full world returns
// kInvalidEntity.
class World {
public:
    static constexpr u32 kMaxEntities = 4096;
    static constexpr u32 kInvalidEntity = 0xFFFFFFFFu;

    World() = default;
    World(const World &) = delete;
    World &operator=(const World &) = delete;

    // Allocates the SoA block (48 bytes per entity). Called by the engine.
    [[nodiscard]] bool init(memory::ArenaAllocator &arena, u32 capacity) noexcept;

    [[nodiscard]] u32 capacity() const noexcept { return capacity_; }
    [[nodiscard]] u32 count() const noexcept { return count_; }
    [[nodiscard]] usize byteSize() const noexcept;
    [[nodiscard]] bool isFull() const noexcept { return count_ >= capacity_; }

    // Appends one box. position is the centre in world space, size the full
    // extent on each axis (1.0 = one unit). Returns the entity index, or
    // kInvalidEntity when the world is full.
    u32 spawn(glm::vec3 position, glm::vec3 size) noexcept;

    // Drops every entity. The storage stays: the next spawn reuses slot 0.
    void clear() noexcept { count_ = 0; }

    // Out-of-range indices are ignored, never fatal.
    void setPosition(u32 index, glm::vec3 position) noexcept;
    void setScale(u32 index, glm::vec3 size) noexcept;
    void setRotationY(u32 index, f32 radians) noexcept;
    void setColor(u32 index, glm::vec3 rgb) noexcept;

    // Called by the engine once per fixed step, before the game writes. It
    // keeps the previous state so the renderer can interpolate between steps.
    void beginStep() noexcept;

private:
    friend class renderer::Renderer;

    // Fills the 32-byte instance stream. Renderer-only: game code does not
    // touch the GPU layout.
    void writeInstances(renderer::InstanceData *out, f32 alpha) const noexcept;

    // SoA: one array per field.
    f32 *positionX_ = nullptr;
    f32 *positionY_ = nullptr;
    f32 *positionZ_ = nullptr;
    f32 *scaleX_ = nullptr;
    f32 *scaleY_ = nullptr;
    f32 *scaleZ_ = nullptr;
    f32 *rotationY_ = nullptr;
    u32 *color_ = nullptr;

    // Previous state, used for interpolation by the renderer.
    f32 *previousX_ = nullptr;
    f32 *previousY_ = nullptr;
    f32 *previousZ_ = nullptr;
    f32 *previousRotationY_ = nullptr;

    u32 capacity_ = 0;
    u32 count_ = 0;
};

} // namespace apex::core
