#pragma once

#include "core/Types.h"

// GLFW is only forward declared here, so the rest of the engine does not have
// to pull in the windowing headers (or the platform GL headers they include).
struct GLFWwindow;

namespace apex::core {

// GLFW true value; mirrored here so call sites need no GLFW include.
inline constexpr int kKeyEscape = 256;

// One window, one GL 4.5 core context. Deliberately thin: the engine only needs
// create / poll / swap / title, plus the mouse state the games read.
class Window {
public:
    Window() = default;
    ~Window();

    Window(const Window &) = delete;
    Window &operator=(const Window &) = delete;

    [[nodiscard]] bool create(u32 width, u32 height, const char *title) noexcept;
    void destroy() noexcept;

    [[nodiscard]] bool shouldClose() const noexcept;
    void requestClose() noexcept;

    void pollEvents() noexcept;
    void swapBuffers() noexcept;
    void setTitle(const char *title) noexcept;

    // Framebuffer size in pixels (HiDPI aware), refreshed by the resize callback.
    [[nodiscard]] u32 width() const noexcept { return width_; }
    [[nodiscard]] u32 height() const noexcept { return height_; }

    [[nodiscard]] bool isKeyPressed(int key) const noexcept;

    // Mouse. The delta is measured in pixels since the previous pollEvents().
    void setCursorCaptured(bool captured) noexcept;
    [[nodiscard]] f32 mouseDeltaX() const noexcept { return mouseDeltaX_; }
    [[nodiscard]] f32 mouseDeltaY() const noexcept { return mouseDeltaY_; }
    [[nodiscard]] bool isMouseButtonDown(int button) const noexcept;
    [[nodiscard]] bool wasMouseButtonPressed(int button) const noexcept;

private:
    static void onFramebufferResize(GLFWwindow *window, int width, int height) noexcept;

    GLFWwindow *handle_ = nullptr;
    u32 width_ = 0;
    u32 height_ = 0;

    f64 mouseX_ = 0.0;
    f64 mouseY_ = 0.0;
    f32 mouseDeltaX_ = 0.0f;
    f32 mouseDeltaY_ = 0.0f;
    // Left, right and middle button: down and edge state for the current frame.
    bool mouseDown_[3]{};
    bool mousePressed_[3]{};
};

} // namespace apex::core
