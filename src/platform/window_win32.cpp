// Win32 window, input and GDI blit.
//
// This is the only file that includes a Windows header. It creates a plain
// window and owns a 32-bit DIB section: the software rasterizer writes straight
// into that memory (zero copy), then StretchDIBits sends it to the screen.

#include "platform/window.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace apex::platform {

namespace {

constexpr const wchar_t *kClassName = L"ApexCoreWindow";
constexpr const wchar_t *kWindowTitle = L"ApexCore";

LRESULT CALLBACK windowProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

} // namespace

Window::~Window()
{
    destroy();
}

bool Window::create(const char *title, u32 width, u32 height) noexcept
{
    if (handle_ != nullptr) {
        return true;
    }

    const HINSTANCE instance = GetModuleHandleW(nullptr);

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(WNDCLASSEXW);
    windowClass.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    windowClass.lpfnWndProc = windowProcedure;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
    windowClass.hbrBackground = nullptr;
    windowClass.lpszClassName = kClassName;
    if (RegisterClassExW(&windowClass) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    RECT rect{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    AdjustWindowRectEx(&rect, WS_OVERLAPPEDWINDOW, FALSE, 0);

    HWND hwnd = CreateWindowExW(0, kClassName, kWindowTitle,
                                WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                CW_USEDEFAULT, CW_USEDEFAULT,
                                rect.right - rect.left, rect.bottom - rect.top,
                                nullptr, nullptr, instance, this);
    if (hwnd == nullptr) {
        return false;
    }

    handle_ = hwnd;
    deviceContext_ = GetDC(hwnd);

    RECT client{};
    GetClientRect(hwnd, &client);
    width_ = static_cast<u32>(client.right - client.left);
    height_ = static_cast<u32>(client.bottom - client.top);

    // The window title comes from the caller (UTF-8 assumed for the simple
    // ASCII names the games use).
    setTitle(title);

    return true;
}

void Window::destroy() noexcept
{
    if (bitmap_ != nullptr) {
        DeleteObject(static_cast<HBITMAP>(bitmap_));
        bitmap_ = nullptr;
        bits_ = nullptr;
    }
    if (deviceContext_ != nullptr && handle_ != nullptr) {
        ReleaseDC(static_cast<HWND>(handle_), static_cast<HDC>(deviceContext_));
        deviceContext_ = nullptr;
    }
    if (handle_ != nullptr) {
        DestroyWindow(static_cast<HWND>(handle_));
        handle_ = nullptr;
    }
}

bool Window::pump() noexcept
{
    if (handle_ == nullptr) {
        return false;
    }

    HWND hwnd = static_cast<HWND>(handle_);

    // Mouse delta: read the cursor once per frame. With the cursor captured the
    // pointer is recentred, so the delta keeps growing without hitting the
    // screen edge.
    POINT cursor{};
    GetCursorPos(&cursor);
    if (!hasLastCursor_) {
        lastCursorX_ = cursor.x;
        lastCursorY_ = cursor.y;
        hasLastCursor_ = true;
    }

    if (captured_) {
        // Delta since the previous frame. Measuring movement (instead of the
        // distance to the window centre) means a failed recentre cannot spin
        // the camera: the worst case is one frame of a fast flick.
        mouseDeltaX_ = static_cast<f32>(cursor.x - lastCursorX_);
        mouseDeltaY_ = static_cast<f32>(cursor.y - lastCursorY_);

        RECT client{};
        GetClientRect(hwnd, &client);
        const i32 margin = 64;
        if (cursor.x < 0 || cursor.y < 0 || cursor.x > client.right - client.left ||
            cursor.y > client.bottom - client.top) {
            POINT center{};
            center.x = (client.right - client.left) / 2;
            center.y = (client.bottom - client.top) / 2;
            ClientToScreen(hwnd, &center);
            SetCursorPos(center.x, center.y);
            lastCursorX_ = center.x;
            lastCursorY_ = center.y;
        }
        (void)margin;
    } else {
        mouseDeltaX_ = 0.0f;
        mouseDeltaY_ = 0.0f;
    }
    lastCursorX_ = cursor.x;
    lastCursorY_ = cursor.y;

    for (int i = 0; i < 3; ++i) {
        mousePressed_[i] = false;
    }

    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0) {
        if (message.message == WM_QUIT) {
            closeRequested_ = true;
            continue;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    return !closeRequested_;
}

void Window::requestClose() noexcept
{
    closeRequested_ = true;
}

void Window::setTitle(const char *title) noexcept
{
    if (handle_ == nullptr || title == nullptr) {
        return;
    }
    // ASCII title: a widening on the stack, no allocation.
    wchar_t wide[160];
    usize i = 0;
    for (; title[i] != '\0' && i + 1 < sizeof(wide) / sizeof(wide[0]); ++i) {
        wide[i] = static_cast<wchar_t>(static_cast<unsigned char>(title[i]));
    }
    wide[i] = L'\0';
    SetWindowTextW(static_cast<HWND>(handle_), wide);
}

bool Window::keyDown(int virtualKey) const noexcept
{
    return virtualKey >= 0 && virtualKey < 256 && keys_[virtualKey];
}

void Window::captureMouse(bool captured) noexcept
{
    captured_ = captured;
    if (handle_ == nullptr) {
        return;
    }
    if (captured) {
        ShowCursor(FALSE);
        SetCapture(static_cast<HWND>(handle_));
    } else {
        ShowCursor(TRUE);
        ReleaseCapture();
    }
    mouseDeltaX_ = 0.0f;
    mouseDeltaY_ = 0.0f;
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

void Window::onMouseButton(int button, bool down) noexcept
{
    if (button < 0 || button >= 3) {
        return;
    }
    if (down && !mouseDown_[button]) {
        mousePressed_[button] = true;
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
    if (handle_ == nullptr || width == 0 || height == 0) {
        return nullptr;
    }
    if (bits_ != nullptr && width == bufferWidth_ && height == bufferHeight_) {
        return bits_;
    }

    if (bitmap_ != nullptr) {
        DeleteObject(static_cast<HBITMAP>(bitmap_));
        bitmap_ = nullptr;
        bits_ = nullptr;
    }

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = static_cast<LONG>(width);
    // Negative height: top-down DIB, the rasterizer writes rows top to bottom.
    info.bmiHeader.biHeight = -static_cast<LONG>(height);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    void *pixels = nullptr;
    HBITMAP bitmap = CreateDIBSection(static_cast<HDC>(deviceContext_), &info,
                                     DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (bitmap == nullptr || pixels == nullptr) {
        return nullptr;
    }

    bitmap_ = bitmap;
    bits_ = static_cast<u32 *>(pixels);
    bufferWidth_ = width;
    bufferHeight_ = height;
    return bits_;
}

void Window::present() noexcept
{
    if (handle_ == nullptr || bits_ == nullptr) {
        return;
    }

    HDC dc = static_cast<HDC>(deviceContext_);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = static_cast<LONG>(bufferWidth_);
    info.bmiHeader.biHeight = -static_cast<LONG>(bufferHeight_);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    // One StretchDIBits: GDI does the scaling to the client area, so the
    // engine can render at 640x360 and show it at any window size.
    StretchDIBits(dc, 0, 0, static_cast<int>(width_), static_cast<int>(height_),
                  0, 0, static_cast<int>(bufferWidth_), static_cast<int>(bufferHeight_),
                  bits_, &info, DIB_RGB_COLORS, SRCCOPY);
}

namespace {

LRESULT CALLBACK windowProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    // Retrieve the Window instance stored at creation (WM_NCCREATE payload).
    Window *self = nullptr;
    if (message == WM_NCCREATE) {
        auto *create = reinterpret_cast<CREATESTRUCTW *>(lparam);
        self = static_cast<Window *>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        // The window class hides its own cursor business: the game decides.
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    self = reinterpret_cast<Window *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self == nullptr) {
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }

    // The Window fields are private: this function is a friend through the
    // public API only, so the state is updated by small accessors below.
    switch (message) {
    case WM_CLOSE:
        // Ask the game to stop; the engine closes on the next pump.
        PostQuitMessage(0);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case WM_SIZE:
        if (wparam != SIZE_MINIMIZED) {
            RECT client{};
            GetClientRect(hwnd, &client);
            self->onResize(static_cast<u32>(client.right - client.left),
                           static_cast<u32>(client.bottom - client.top));
        }
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (wparam < 256) {
            self->onKey(static_cast<int>(wparam), true);
        }
        return 0;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (wparam < 256) {
            self->onKey(static_cast<int>(wparam), false);
        }
        return 0;
    case WM_LBUTTONDOWN:
        self->onMouseButton(0, true);
        return 0;
    case WM_LBUTTONUP:
        self->onMouseButton(0, false);
        return 0;
    case WM_RBUTTONDOWN:
        self->onMouseButton(1, true);
        return 0;
    case WM_RBUTTONUP:
        self->onMouseButton(1, false);
        return 0;
    case WM_MBUTTONDOWN:
        self->onMouseButton(2, true);
        return 0;
    case WM_MBUTTONUP:
        self->onMouseButton(2, false);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

} // namespace

} // namespace apex::platform
