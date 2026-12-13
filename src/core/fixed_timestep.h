#pragma once

#include <chrono>

#include "core/types.h"

namespace apex {

// Fixed-timestep clock: wall-clock time is accumulated and consumed in exact
// 1/60 s slices, so the simulation is deterministic while the renderer runs as
// fast as the machine allows.
class FixedTimestep {
public:
    using Clock = std::chrono::steady_clock;

    explicit FixedTimestep(f32 stepSeconds = kFixedTimestep) noexcept;

    void beginFrame() noexcept;
    [[nodiscard]] bool nextStep() noexcept;
    [[nodiscard]] f32 alpha() const noexcept;
    [[nodiscard]] f32 stepSeconds() const noexcept { return step_; }
    [[nodiscard]] f32 frameSeconds() const noexcept { return frameSeconds_; }

private:
    f32 step_ = kFixedTimestep;
    f32 accumulator_ = 0.0f;
    f32 frameSeconds_ = 0.0f;
    Clock::time_point last_{};
};

} // namespace apex
