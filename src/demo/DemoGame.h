#pragma once

#include "apex/ApexCore.h"

namespace apex::demo {

// Example game written only with the public API.
//
// Copy this file to start your own scene: it shows spawn(), the fixed-step
// update, the camera and the status line. Every array here is a fixed-size
// member, so the update path never allocates.
class DemoGame final : public Game {
public:
    void onStart(Engine &engine) noexcept override;
    void onFixedUpdate(Engine &engine, f32 fixedDelta) noexcept override;

private:
    static constexpr u32 kBoxCount = 1024;

    // Per-cube simulation data, in game-side memory (not in the world).
    f32 baseAngle_[kBoxCount]{};
    f32 orbitSpeed_[kBoxCount]{};
    f32 spinSpeed_[kBoxCount]{};
    f32 radius_[kBoxCount]{};
    f32 size_[kBoxCount]{};

    f32 time_ = 0.0f;
    char status_[64]{};
};

} // namespace apex::demo
