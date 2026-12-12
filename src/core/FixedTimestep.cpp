#include "core/FixedTimestep.h"

namespace apex::core {

FixedTimestep::FixedTimestep(f32 stepSeconds) noexcept
    : step_(stepSeconds > 0.0f ? stepSeconds : kFixedTimestep),
      last_(Clock::now())
{
}

void FixedTimestep::beginFrame() noexcept
{
    const Clock::time_point now = Clock::now();
    const f32 delta = std::chrono::duration<f32>(now - last_).count();
    last_ = now;

    frameSeconds_ = delta < 0.0f ? 0.0f : delta;
    if (frameSeconds_ > kMaxFrameTime) {
        frameSeconds_ = kMaxFrameTime; // never simulate minutes in one frame
    }
    accumulator_ += frameSeconds_;
}

bool FixedTimestep::nextStep() noexcept
{
    if (accumulator_ < step_) {
        return false;
    }
    accumulator_ -= step_;
    return true;
}

f32 FixedTimestep::alpha() const noexcept
{
    return accumulator_ / step_;
}

} // namespace apex::core
