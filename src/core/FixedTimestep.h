#pragma once

#include <chrono>

#include "core/Types.h"

namespace apex::core {

// Fixed-timestep clock.
//
// Wall-clock time is accumulated and consumed in exact kFixedTimestep slices, so
// the simulation sees a constant delta on every step (deterministic), while the
// renderer runs as fast as the GPU allows. alpha is the fraction of a step left
// over, used to interpolate visuals between two simulation states.
class FixedTimestep {
public:
    using Clock = std::chrono::steady_clock;

    explicit FixedTimestep(f32 stepSeconds = kFixedTimestep) noexcept;

    // Reads the clock once and adds the clamped frame delta to the accumulator.
    void beginFrame() noexcept;

    // Consumes one fixed step if the accumulator allows it.
    [[nodiscard]] bool nextStep() noexcept;

    // Runs the given callable once per pending fixed step.
    template <typename StepFn>
    void consumeSteps(StepFn &&step) noexcept
    {
        while (nextStep()) {
            step();
        }
    }

    [[nodiscard]] f32 alpha() const noexcept;
    [[nodiscard]] f32 stepSeconds() const noexcept { return step_; }
    [[nodiscard]] f32 frameSeconds() const noexcept { return frameSeconds_; }

private:
    f32 step_ = kFixedTimestep;
    f32 accumulator_ = 0.0f;
    f32 frameSeconds_ = 0.0f;
    Clock::time_point last_{};
};

} // namespace apex::core
