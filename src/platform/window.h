#pragma once

// Platform window interface.
//
// The renderer never talks to an OS API: it writes pixels into a buffer that
// this window blits. Each platform module (win32, x11, cocoa...) implements the
// same handful of methods, so the engine code above is OS-agnostic.

#include "core/math.h"
#include "core/types.h"

namespace apex::platform {

class Window {
public:
    Window() = default;
    ~Window();

    Window(const Window &) = delete;
    Window &operator=(const Window &) = delete;

    [[nodiscard]] bool create(const char *title, u32 width, u32 height) noexcept;
    void destroy() noexcept;

    // Processes the OS message queue. Returns false when the window must close.
    [[nodiscard]] bool pump() noexcept;

    // Asks the loop to stop (the game called Engine::quit).
    void requestClose() noexcept;

    void setTitle(const char *title) noexcept;
    [[nodiscard]] u32 width() const noexcept { return width_; }
    [[nodiscard]] u32 height() const noexcept { return height_; }

    // Virtual key code (the public apex::Key values are Win32 VK codes).
    [[nodiscard]] bool keyDown(int virtualKey) const noexcept;

    void captureMouse(bool captured) noexcept;
    [[nodiscard]] f32 mouseDeltaX() const noexcept { return mouseDeltaX_; }
    [[nodiscard]] f32 mouseDeltaY() const noexcept { return mouseDeltaY_; }
    // Cursor position in back-buffer pixels (window pixels scaled to the
    // render resolution), 0,0 at the top left of the client area.
    [[nodiscard]] i32 mouseX() const noexcept { return mouseX_; }
    [[nodiscard]] i32 mouseY() const noexcept { return mouseY_; }
    // Position of the last press, also in back-buffer pixels: the click carries
    // its own coordinates, so it cannot disagree with the current cursor.
    [[nodiscard]] i32 clickX() const noexcept { return clickX_; }
    [[nodiscard]] i32 clickY() const noexcept { return clickY_; }
    [[nodiscard]] bool mouseDown(int button) const noexcept;
    [[nodiscard]] bool mouseClicked(int button) const noexcept;

    // Returns a zero-copy pointer to the system blit buffer, sized to the asked
    // resolution. The CPU rasterizer writes its pixels there directly.
    [[nodiscard]] u32 *backBuffer(u32 width, u32 height) noexcept;

    // Sends the back buffer to the screen, scaled to the client area.
    void present() noexcept;

    // 2D overlay, drawn into the back buffer after the renderer. Used by the
    // editor (panels, text) and available for game HUDs. Colours are 0x00RRGGBB.
    void fillRect(i32 x, i32 y, i32 width, i32 height, u32 rgb) noexcept;
    void drawText(i32 x, i32 y, u32 rgb, const char *text, i32 pixelSize, bool bold) noexcept;
    [[nodiscard]] i32 textWidth(const char *text, i32 pixelSize) const noexcept;

    // Typed characters (WM_CHAR), ASCII only, 0 when the queue is empty.
    [[nodiscard]] char nextChar() noexcept;

    // OS callback entry points. The platform message procedure calls these;
    // the engine never does.
    void onResize(u32 width, u32 height) noexcept;
    void onKey(int virtualKey, bool down) noexcept;
    void onMouseButton(int button, bool down, i32 clientX, i32 clientY) noexcept;
    void onChar(u32 codepoint) noexcept;

    // Helpers for platform event handlers that receive motion outside a message
    // loop (the Cocoa view callbacks). Positions are in client pixels.
    void setMouseClientPosition(i32 clientX, i32 clientY) noexcept
    {
        if (bufferWidth_ > 0 && bufferHeight_ > 0 && width_ > 0 && height_ > 0) {
            mouseX_ = static_cast<i32>((static_cast<i64>(clientX) * bufferWidth_) /
                                       static_cast<i64>(width_));
            mouseY_ = static_cast<i32>((static_cast<i64>(clientY) * bufferHeight_) /
                                       static_cast<i64>(height_));
        }
    }
    void addMouseDelta(f32 dx, f32 dy) noexcept
    {
        mouseDeltaX_ += dx;
        mouseDeltaY_ += dy;
    }

private:
    void *handle_ = nullptr; // HWND on Windows, X11 Window or Wayland surface on Linux
    [[maybe_unused]] void *deviceContext_ = nullptr; // HDC (Win32 only)
    [[maybe_unused]] void *bitmap_ = nullptr;        // HBITMAP (Win32 only)
    [[maybe_unused]] void *memoryDc_ = nullptr;      // memory HDC (Win32 only)
    u32 *bits_ = nullptr; // top-down 0x00RRGGBB back buffer

    // Overlay state: the GDI objects stay selected between calls, because
    // selecting a font for every string costs more than the string itself.
    // Win32 only; the X11, Wayland and Cocoa windows keep their state in module globals.
    [[maybe_unused]] void *font_ = nullptr;
    [[maybe_unused]] u32 textColor_ = 0xFFFFFFFFu;
    [[maybe_unused]] bool textState_ = false;

    char charQueue_[256]{};
    u32 charHead_ = 0;
    u32 charTail_ = 0;

    u32 width_ = 0;
    u32 height_ = 0;
    u32 bufferWidth_ = 0;
    u32 bufferHeight_ = 0;

    bool keys_[256]{};
    bool mouseDown_[3]{};
    bool mousePressed_[3]{};
    bool captured_ = false;
    f32 mouseDeltaX_ = 0.0f;
    f32 mouseDeltaY_ = 0.0f;
    [[maybe_unused]] i32 lastCursorX_ = 0;
    [[maybe_unused]] i32 lastCursorY_ = 0;
    i32 mouseX_ = 0;
    i32 mouseY_ = 0;
    i32 clickX_ = 0;
    i32 clickY_ = 0;
    bool hasLastCursor_ = false;
    bool closeRequested_ = false;
    // APEX_OFFSCREEN=1: the buffer exists, no window does. Benchmarks and
    // captures then never open, move or close anything on the desktop.
    bool offscreen_ = false;
};

} // namespace apex::platform
