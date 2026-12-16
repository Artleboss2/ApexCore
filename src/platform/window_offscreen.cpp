// Offscreen window: the portable fallback of the window layer.
//
// Linux and macOS builds use it so the whole engine, the games and the editor
// compile and package without a native window: the rasterizer writes into a
// heap buffer, and APEX_SHOT still writes that buffer to a BMP. The native X11
// and Cocoa windows are the next step; nothing above this file changes when
// they land.

#include "platform/window.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace apex::platform {

namespace {

// A headless run stops after a handful of frames: there is no window to close,
// and a game loops forever otherwise.
constexpr u32 kHeadlessFrames = 3;
// A capture needs many more frames before its screenshot frame.
constexpr u32 kHeadlessCaptureFrames = 4000;

} // namespace

Window::~Window()
{
    destroy();
}

bool Window::create(const char *title, u32 width, u32 height) noexcept
{
    if (bits_ != nullptr) {
        return true;
    }
    width_ = width > 0 ? width : 1;
    height_ = height > 0 ? height : 1;
    setTitle(title);
    std::fprintf(stderr,
                 "[Renderbud] no native window on this system: offscreen run "
                 "(set APEX_SHOT to save a frame).\n");
    return true;
}

void Window::destroy() noexcept
{
    // The back buffer belongs to this file: free it with the same allocator.
    if (bits_ != nullptr) {
        std::free(bits_);
        bits_ = nullptr;
    }
    bufferWidth_ = 0;
    bufferHeight_ = 0;
}

bool Window::pump() noexcept
{
    if (bits_ == nullptr || closeRequested_) {
        return false;
    }
    // Present counts the frames: a capture runs until its frame, a plain run
    // stops after three.
    static u32 frames = 0;
    const bool capturing = std::getenv("APEX_SHOT") != nullptr;
    const u32 limit = capturing ? kHeadlessCaptureFrames : kHeadlessFrames;
    return ++frames <= limit;
}

void Window::requestClose() noexcept
{
    closeRequested_ = true;
}

void Window::setTitle(const char *title) noexcept
{
    (void)title;
}

bool Window::keyDown(int virtualKey) const noexcept
{
    (void)virtualKey;
    return false;
}

void Window::captureMouse(bool captured) noexcept
{
    captured_ = captured;
}

void Window::onResize(u32 width, u32 height) noexcept
{
    width_ = width > 0 ? width : 1;
    height_ = height > 0 ? height : 1;
}

void Window::onKey(int virtualKey, bool down) noexcept
{
    if (virtualKey >= 0 && virtualKey < 256) {
        keys_[virtualKey] = down;
    }
}

void Window::onMouseButton(int button, bool down, i32 clientX, i32 clientY) noexcept
{
    if (button < 0 || button >= 3) {
        return;
    }
    if (down && !mouseDown_[button]) {
        mousePressed_[button] = true;
        clickX_ = clientX;
        clickY_ = clientY;
    }
    mouseDown_[button] = down;
}

bool Window::mouseDown(int button) const noexcept
{
    return button >= 0 && button < 3 && mouseDown_[button];
}

bool Window::mouseClicked(int button) const noexcept
{
    return button >= 0 && button < 3 && mousePressed_[button];
}

u32 *Window::backBuffer(u32 width, u32 height) noexcept
{
    if (width == 0 || height == 0) {
        return nullptr;
    }
    if (bits_ != nullptr && width == bufferWidth_ && height == bufferHeight_) {
        return bits_;
    }
    std::free(bits_);
    bits_ = static_cast<u32 *>(std::calloc(static_cast<size_t>(width) * height, sizeof(u32)));
    bufferWidth_ = width;
    bufferHeight_ = height;
    return bits_;
}

void Window::fillRect(i32 x, i32 y, i32 width, i32 height, u32 rgb) noexcept
{
    if (bits_ == nullptr || width <= 0 || height <= 0) {
        return;
    }
    const i32 x0 = x < 0 ? 0 : x;
    const i32 y0 = y < 0 ? 0 : y;
    const i32 x1 = x + width > static_cast<i32>(bufferWidth_) ? static_cast<i32>(bufferWidth_)
                                                             : x + width;
    const i32 y1 = y + height > static_cast<i32>(bufferHeight_)
                       ? static_cast<i32>(bufferHeight_)
                       : y + height;
    for (i32 row = y0; row < y1; ++row) {
        u32 *line = bits_ + static_cast<size_t>(row) * bufferWidth_;
        for (i32 col = x0; col < x1; ++col) {
            line[col] = rgb;
        }
    }
}

void Window::drawText(i32 x, i32 y, u32 rgb, const char *text, i32 pixelSize, bool bold) noexcept
{
    // No font layer without an OS: the panels stay empty, the 3D frame does not.
    (void)x;
    (void)y;
    (void)rgb;
    (void)text;
    (void)pixelSize;
    (void)bold;
}

i32 Window::textWidth(const char *text, i32 pixelSize) const noexcept
{
    (void)pixelSize;
    return text != nullptr ? static_cast<i32>(std::strlen(text)) * 8 : 0;
}

void Window::onChar(u32 codepoint) noexcept
{
    if (codepoint == 0 || codepoint > 126) {
        return;
    }
    const u32 next = (charHead_ + 1u) % 256u;
    if (next == charTail_) {
        return;
    }
    charQueue_[charHead_] = static_cast<char>(codepoint);
    charHead_ = next;
}

char Window::nextChar() noexcept
{
    if (charTail_ == charHead_) {
        return 0;
    }
    const char value = charQueue_[charTail_];
    charTail_ = (charTail_ + 1u) % 256u;
    return value;
}

void Window::present() noexcept
{
    // Nothing to show: the pixels stay in the buffer, where APEX_SHOT reads them.
}

} // namespace apex::platform
