#include "core/frame_stats.h"

#include <cstdio>

namespace apex {

void FrameStats::sample(f32 frameSeconds) noexcept
{
    frameSeconds_ = frameSeconds;

    const f32 ms = frameSeconds * 1000.0f;
    smoothedMs_ = smoothedMs_ <= 0.0f ? ms : smoothedMs_ + (ms - smoothedMs_) * kSmoothing;

    windowSeconds_ += frameSeconds;
    ++windowFrames_;
    if (windowSeconds_ > 0.0f) {
        fps_ = static_cast<u32>(static_cast<f32>(windowFrames_) / windowSeconds_ + 0.5f);
    }
}

bool FrameStats::titleDue() noexcept
{
    titleTimer_ += frameSeconds_;
    if (titleTimer_ < kTitleInterval) {
        return false;
    }
    titleTimer_ = 0.0f;
    windowSeconds_ = 0.0f;
    windowFrames_ = 0;
    return true;
}

void formatWindowTitle(char *out, usize capacity, u32 fps, f32 frameMs,
                       usize arenaBytes, const char *status) noexcept
{
    const f64 arenaMiB = static_cast<f64>(arenaBytes) / (1024.0 * 1024.0);

    if (status != nullptr && status[0] != '\0') {
        std::snprintf(out, capacity,
                      "Renderbud | FPS: %u | Frame: %.2f ms | RAM Arena: %.2f Mo | %s",
                      fps, static_cast<f64>(frameMs), arenaMiB, status);
        return;
    }

    std::snprintf(out, capacity, "Renderbud | FPS: %u | Frame: %.2f ms | RAM Arena: %.2f Mo",
                  fps, static_cast<f64>(frameMs), arenaMiB);
}

} // namespace apex
