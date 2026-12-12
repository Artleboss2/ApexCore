#pragma once

#include "core/Types.h"
#include "renderer/InstanceData.h"

namespace apex::memory {
class ArenaAllocator;
}

namespace apex::core {

// Data-Oriented Design world.
//
// There is no Entity class and no per-entity object: a transform is eight
// parallel float arrays. The update loop therefore walks contiguous memory and
// the CPU prefetcher sees a straight line, while a hierarchy of transform
// objects would follow a pointer per entity and miss the cache every time.
//
// The SoA block is carved once from the arena at start-up: 8 * 4 bytes per
// entity, 32 KiB for 1024 entities, and nothing is allocated per frame.
class World {
public:
    static constexpr u32 kMaxEntities = 4096;

    World() = default;
    World(const World &) = delete;
    World &operator=(const World &) = delete;

    [[nodiscard]] bool init(memory::ArenaAllocator &arena, u32 entityCount) noexcept;

    // Simulation step. Only ever called with a constant delta, never with a
    // wall-clock delta: the same input always produces the same state.
    void update(f32 fixedDeltaSeconds) noexcept;

    // Fills the instance stream for the renderer. alpha blends the previous and
    // the current simulation state, so an uncapped renderer stays smooth.
    void writeInstances(renderer::InstanceData *out, f32 alpha) const noexcept;

    [[nodiscard]] u32 count() const noexcept { return count_; }
    [[nodiscard]] usize byteSize() const noexcept;

private:
    // SoA: one array per field.
    f32 *angle_ = nullptr;         // orbit angle around the origin, radians
    f32 *previousAngle_ = nullptr; // state at the start of the current step
    f32 *spin_ = nullptr;          // own rotation, radians
    f32 *previousSpin_ = nullptr;
    f32 *radius_ = nullptr;        // orbit radius
    f32 *orbitSpeed_ = nullptr;    // radians per second
    f32 *spinSpeed_ = nullptr;     // radians per second
    f32 *scale_ = nullptr;         // cube size

    u32 count_ = 0;
};

} // namespace apex::core
