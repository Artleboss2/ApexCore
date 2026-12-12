#pragma once

#include "core/Types.h"

namespace apex::core {

// Frame monitor. All state lives in this struct: sampling and formatting never
// allocate, which keeps the main loop free of heap traffic.
class FrameStats {
public:
    void sample(f32 frameSeconds) noexcept;

    // True when the window title is due for a refresh. The title is updated a
    // few times per second only: each glfwSetWindowTitle is a window-system
    // round trip.
    [[nodiscard]] bool titleDue() noexcept;

    [[nodiscard]] u32 fps() const noexcept { return fps_; }
    [[nodiscard]] f32 frameMs() const noexcept { return smoothedMs_; }

private:
    static constexpr f32 kSmoothing = 0.08f;
    static constexpr f32 kTitleInterval = 0.2f;

    f32 smoothedMs_ = 0.0f;
    f32 frameSeconds_ = 0.0f;
    f32 windowSeconds_ = 0.0f;
    f32 titleTimer_ = 0.0f;
    u32 windowFrames_ = 0;
    u32 fps_ = 0;
};

// Writes "ApexCore | FPS: XX | Frame: X.XX ms | RAM Arena: X.XX Mo" into out,
// followed by " | <status>" when a game provides a status line.
// snprintf writes into a caller-provided stack buffer: no std::string, no heap.
void formatWindowTitle(char *out, usize capacity, u32 fps, f32 frameMs,
                       usize arenaBytes, const char *status = nullptr) noexcept;

} // namespace apex::core
