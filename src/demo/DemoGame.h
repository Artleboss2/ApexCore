#pragma once

#include "apex/ApexCore.h"

namespace apex::demo {

// Example game written only with the public API.
//
// Copy this file to start your own scene: it shows spawn(), the fixed-step
// update, the camera and the keyboard query. Every array here is a fixed-size
// member, so the update path never allocates.
class DemoGame final : public Game {
public:
    void onStart(Engine &engine) noexcept override;
    void onFixedUpdate(Engine &engine, f32 fixedDelta) noexcept override;

private:
    static constexpr u32 kCubeCount = 1024;

    // Per-cube simulation data, in game-side memory (not in the world).
    f32 baseAngle_[kCubeCount]{};
    f32 orbitSpeed_[kCubeCount]{};
    f32 spinSpeed_[kCubeCount]{};
    f32 radius_[kCubeCount]{};
    f32 size_[kCubeCount]{};

    f32 time_ = 0.0f;
};

} // namespace apex::demo
