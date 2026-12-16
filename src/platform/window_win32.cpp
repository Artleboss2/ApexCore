// Win32 window, input and GDI blit.
//
// It creates a plain window and owns a 32-bit DIB section: the software
// rasterizer writes straight into that memory (zero copy), then StretchDIBits
// sends it to the screen. The GPU backend resolves the active HWND through
// win32ActiveWindowHandle() so the Window interface stays OS-agnostic.

#include "platform/window.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdlib>
#include <cstring>

namespace apex::platform {

namespace {

// The GPU backend asks the platform module for the active HWND instead of
// widening the Window interface. Offscreen runs keep it null.
void *g_activeHwnd = nullptr;

constexpr const wchar_t *kClassName = L"RenderbudWindow";
constexpr const wchar_t *kWindowTitle = L"Renderbud";

LRESULT CALLBACK windowProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

// Last-resort report: no console may be visible, so a failed start shows a
// message box instead of disappearing without a word.
void reportStartupFailure() noexcept
{
    MessageBoxW(nullptr, L"Renderbud could not open its window.", L"Renderbud",
                MB_OK | MB_ICONERROR);
}

} // namespace

Window::~Window()
{
    destroy();
}

bool Window::create(const char *title, u32 width, u32 height) noexcept
{
    if (handle_ != nullptr || offscreen_) {
        return true;
    }

    // APEX_OFFSCREEN=1: no window is created at all. A memory DC is enough to
    // create the DIB section, so a benchmark or a capture renders and writes its
    // file without opening, moving or closing anything on the desktop.
    if (std::getenv("APEX_OFFSCREEN") != nullptr) {
        offscreen_ = true;
        width_ = width > 0 ? width : 1;
        height_ = height > 0 ? height : 1;
        deviceContext_ = CreateCompatibleDC(nullptr);
        return deviceContext_ != nullptr;
    }

    const HINSTANCE instance = GetModuleHandleW(nullptr);

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(WNDCLASSEXW);
    windowClass.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    windowClass.lpfnWndProc = windowProcedure;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
    windowClass.hbrBackground = nullptr;
    // Icon embedded by apex_icon.rc: the same mark in Explorer and the taskbar.
    windowClass.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    windowClass.hIconSm = LoadIconW(instance, MAKEINTRESOURCEW(101));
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
        reportStartupFailure();
        return false;
    }

    // The console is hidden now, so the game window has to come forward by
    // itself: a window behind another one reads as "the .exe did nothing".
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);

    handle_ = hwnd;
    g_activeHwnd = hwnd;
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
    if (memoryDc_ != nullptr) {
        if (bitmap_ != nullptr) {
            SelectObject(static_cast<HDC>(memoryDc_), nullptr);
        }
        DeleteDC(static_cast<HDC>(memoryDc_));
        memoryDc_ = nullptr;
    }
    if (bitmap_ != nullptr) {
        DeleteObject(static_cast<HBITMAP>(bitmap_));
        bitmap_ = nullptr;
        bits_ = nullptr;
    }
    if (deviceContext_ != nullptr) {
        if (handle_ != nullptr) {
            ReleaseDC(static_cast<HWND>(handle_), static_cast<HDC>(deviceContext_));
        } else {
            DeleteDC(static_cast<HDC>(deviceContext_));
        }
        deviceContext_ = nullptr;
    }
    if (handle_ != nullptr) {
        if (g_activeHwnd == handle_) {
            g_activeHwnd = nullptr;
        }
        DestroyWindow(static_cast<HWND>(handle_));
        handle_ = nullptr;
    }
}

bool Window::pump() noexcept
{
    if (handle_ == nullptr) {
        // Offscreen: no message queue exists, so the loop runs until the engine
        // or a benchmark asks to stop.
        return offscreen_ && !closeRequested_;
    }

    HWND hwnd = static_cast<HWND>(handle_);

    // Mouse delta: read the cursor once per frame. With the cursor captured the
    // pointer is recentred, so the delta keeps growing without hitting the
    // screen edge.
    POINT cursor{};
    GetCursorPos(&cursor);

    // Cursor position in back-buffer pixels: the overlay and the editor work in
    // render resolution, not in window pixels.
    POINT client = cursor;
    ScreenToClient(hwnd, &client);
    if (bufferWidth_ > 0 && bufferHeight_ > 0 && width_ > 0 && height_ > 0) {
        mouseX_ = static_cast<i32>((static_cast<i64>(client.x) * bufferWidth_) /
                                   static_cast<i64>(width_));
        mouseY_ = static_cast<i32>((static_cast<i64>(client.y) * bufferHeight_) /
                                   static_cast<i64>(height_));
    }

    if (!hasLastCursor_) {
        lastCursorX_ = cursor.x;
        lastCursorY_ = cursor.y;
        hasLastCursor_ = true;
    }

    // A captured pointer goes back to the centre of the window on every frame,
    // so a turn never stops at the edge of the screen. Movement is measured
    // between two frames, not from the centre: if the recentre fails, the worst
    // case is one frame of the last movement, not a spin. The pointer is only
    // taken while this window has the focus, so another program keeps its own.
    const bool grabbed = captured_ && GetForegroundWindow() == hwnd;
    if (grabbed) {
        mouseDeltaX_ = static_cast<f32>(cursor.x - lastCursorX_);
        mouseDeltaY_ = static_cast<f32>(cursor.y - lastCursorY_);

        RECT client{};
        GetClientRect(hwnd, &client);
        POINT center{};
        center.x = (client.right - client.left) / 2;
        center.y = (client.bottom - client.top) / 2;
        ClientToScreen(hwnd, &center);

        if (SetCursorPos(center.x, center.y) != 0) {
            lastCursorX_ = center.x;
            lastCursorY_ = center.y;
        } else {
            lastCursorX_ = cursor.x;
            lastCursorY_ = cursor.y;
        }
    } else {
        mouseDeltaX_ = 0.0f;
        mouseDeltaY_ = 0.0f;
        lastCursorX_ = cursor.x;
        lastCursorY_ = cursor.y;
    }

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
    // The next frame takes the pointer as a new starting point: a click that
    // grabs the mouse again must not turn the view by the distance moved while
    // it was free.
    hasLastCursor_ = false;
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
        // Client pixels to back-buffer pixels, the space of the 2D overlay.
        if (bufferWidth_ > 0 && bufferHeight_ > 0 && width_ > 0 && height_ > 0) {
            clickX_ = static_cast<i32>((static_cast<i64>(clientX) * bufferWidth_) /
                                       static_cast<i64>(width_));
            clickY_ = static_cast<i32>((static_cast<i64>(clientY) * bufferHeight_) /
                                       static_cast<i64>(height_));
        }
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
    if ((handle_ == nullptr && !offscreen_) || width == 0 || height == 0) {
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

    // A memory DC with the DIB selected lets GDI draw the editor overlay
    // straight into the same pixels the rasterizer writes: still zero copy.
    if (memoryDc_ == nullptr) {
        HDC memory = CreateCompatibleDC(static_cast<HDC>(deviceContext_));
        if (memory != nullptr) {
            SelectObject(memory, bitmap);
            memoryDc_ = memory;
        }
    } else {
        SelectObject(static_cast<HDC>(memoryDc_), bitmap);
    }

    bitmap_ = bitmap;
    bits_ = static_cast<u32 *>(pixels);
    bufferWidth_ = width;
    bufferHeight_ = height;
    return bits_;
}

void Window::fillRect(i32 x, i32 y, i32 width, i32 height, u32 rgb) noexcept
{
    if (memoryDc_ == nullptr || width <= 0 || height <= 0) {
        return;
    }
    RECT rect{};
    rect.left = x;
    rect.top = y;
    rect.right = x + width;
    rect.bottom = y + height;
    // The stock DC_BRUSH takes its colour from SetDCBrushColor: no brush is
    // created and no brush is deleted, which matters when the editor paints
    // forty rectangles per frame.
    HDC dc = static_cast<HDC>(memoryDc_);
    const HBRUSH brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, RGB((rgb >> 16) & 0xFFu, (rgb >> 8) & 0xFFu, rgb & 0xFFu));
    FillRect(dc, &rect, brush);
}

namespace {

// One cached font per size, regular and bold: creating an HFONT per string
// would cost more than the drawing itself.
HFONT fontFor(i32 pixelSize, bool bold) noexcept
{
    struct CachedFont {
        i32 size = 0;
        bool bold = false;
        HFONT font = nullptr;
    };
    static CachedFont cache[8]{};
    static u32 next = 0;

    for (u32 i = 0; i < 8; ++i) {
        if (cache[i].font != nullptr && cache[i].size == pixelSize && cache[i].bold == bold) {
            return cache[i].font;
        }
    }

    LOGFONTW logFont{};
    logFont.lfHeight = -pixelSize;
    logFont.lfWeight = bold ? FW_BOLD : FW_NORMAL;
    // Antialiased avoids the slow ClearType path when drawing into a DIB.
    logFont.lfQuality = ANTIALIASED_QUALITY;
    logFont.lfCharSet = DEFAULT_CHARSET;
    const wchar_t name[] = L"Consolas";
    for (u32 i = 0; i < 8 && name[i] != L'\0'; ++i) {
        logFont.lfFaceName[i] = name[i];
    }

    HFONT font = CreateFontIndirectW(&logFont);
    cache[next % 8] = CachedFont{pixelSize, bold, font};
    ++next;
    return font;
}

} // namespace

void Window::drawText(i32 x, i32 y, u32 rgb, const char *text, i32 pixelSize,
                      bool bold) noexcept
{
    if (memoryDc_ == nullptr || text == nullptr || pixelSize <= 0) {
        return;
    }
    HDC dc = static_cast<HDC>(memoryDc_);
    HFONT font = fontFor(pixelSize, bold);
    if (font != nullptr && font != font_) {
        SelectObject(dc, font);
        font_ = font;
    }
    if (!textState_) {
        SetBkMode(dc, TRANSPARENT);
        textState_ = true;
    }
    if (textColor_ != rgb) {
        SetTextColor(dc, RGB((rgb >> 16) & 0xFFu, (rgb >> 8) & 0xFFu, rgb & 0xFFu));
        textColor_ = rgb;
    }
    TextOutA(dc, x, y, text, static_cast<int>(std::strlen(text)));
}

i32 Window::textWidth(const char *text, i32 pixelSize) const noexcept
{
    if (memoryDc_ == nullptr || text == nullptr) {
        return 0;
    }
    HDC dc = static_cast<HDC>(memoryDc_);
    HFONT font = fontFor(pixelSize, false);
    HGDIOBJ previous = font != nullptr ? SelectObject(dc, font) : nullptr;
    SIZE size{};
    GetTextExtentPoint32A(dc, text, static_cast<int>(std::strlen(text)), &size);
    if (previous != nullptr) {
        SelectObject(dc, previous);
    }
    return size.cx;
}

void Window::onChar(u32 codepoint) noexcept
{
    if (codepoint == 0 || codepoint > 126) {
        return;
    }
    const u32 next = (charHead_ + 1u) % 256u;
    if (next == charTail_) {
        return; // queue full: drop the newest char, never block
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
    if (offscreen_ || handle_ == nullptr || bits_ == nullptr) {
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
        self->onMouseButton(0, true, static_cast<i32>(static_cast<short>(LOWORD(lparam))),
                            static_cast<i32>(static_cast<short>(HIWORD(lparam))));
        return 0;
    case WM_LBUTTONUP:
        self->onMouseButton(0, false, 0, 0);
        return 0;
    case WM_RBUTTONDOWN:
        self->onMouseButton(1, true, static_cast<i32>(static_cast<short>(LOWORD(lparam))),
                            static_cast<i32>(static_cast<short>(HIWORD(lparam))));
        return 0;
    case WM_RBUTTONUP:
        self->onMouseButton(1, false, 0, 0);
        return 0;
    case WM_MBUTTONDOWN:
        self->onMouseButton(2, true, static_cast<i32>(static_cast<short>(LOWORD(lparam))),
                            static_cast<i32>(static_cast<short>(HIWORD(lparam))));
        return 0;
    case WM_MBUTTONUP:
        self->onMouseButton(2, false, 0, 0);
        return 0;
    case WM_CHAR:
        self->onChar(static_cast<u32>(wparam));
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

} // namespace

void *win32ActiveWindowHandle() noexcept
{
    return g_activeHwnd;
}

} // namespace apex::platform
