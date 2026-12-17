// Gamepad polling: XInput on Windows, joystick device on Linux, none elsewhere.

#include "platform/gamepad.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__linux__)
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <linux/joystick.h>
#include <unistd.h>
#endif

namespace apex::platform {

#if defined(_WIN32)

namespace {

struct XInputGamepad {
    WORD buttons;
    BYTE leftTrigger;
    BYTE rightTrigger;
    SHORT leftX;
    SHORT leftY;
    SHORT rightX;
    SHORT rightY;
};

struct XInputState {
    DWORD packetNumber;
    XInputGamepad gamepad;
};

using XInputGetStateFn = DWORD(WINAPI *)(DWORD, XInputState *);

XInputGetStateFn loadXInput() noexcept
{
    static XInputGetStateFn fn = nullptr;
    static bool tried = false;
    if (tried) {
        return fn;
    }
    tried = true;
    const char *names[] = {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"};
    for (const char *name : names) {
        HMODULE module = LoadLibraryA(name);
        if (module == nullptr) {
            continue;
        }
        fn = reinterpret_cast<XInputGetStateFn>(
            reinterpret_cast<void *>(GetProcAddress(module, "XInputGetState")));
        if (fn != nullptr) {
            break;
        }
    }
    return fn;
}

f32 axisValue(SHORT raw) noexcept
{
    f32 value = static_cast<f32>(raw) / 32767.0f;
    if (value > -0.18f && value < 0.18f) {
        value = 0.0f;
    }
    if (value < -1.0f) {
        value = -1.0f;
    }
    if (value > 1.0f) {
        value = 1.0f;
    }
    return value;
}

} // namespace

void pollGamepad(GamepadState &out) noexcept
{
    out = GamepadState{};
    const XInputGetStateFn fn = loadXInput();
    if (fn == nullptr) {
        return;
    }
    XInputState state{};
    if (fn(0u, &state) != 0u) {
        return;
    }
    const WORD b = state.gamepad.buttons;
    out.connected = true;
    out.up = (b & 0x0001u) != 0u;
    out.down = (b & 0x0002u) != 0u;
    out.left = (b & 0x0004u) != 0u;
    out.right = (b & 0x0008u) != 0u;
    out.confirm = (b & 0x1000u) != 0u;
    out.cancel = (b & 0x2000u) != 0u;
    out.leftX = axisValue(state.gamepad.leftX);
    out.leftY = axisValue(state.gamepad.leftY);
}

#elif defined(__linux__)

namespace {

int gFd = -1;
u32 gPollCount = 0;
GamepadState gState{};

void closeDevice() noexcept
{
    if (gFd >= 0) {
        close(gFd);
        gFd = -1;
    }
    gState = GamepadState{};
}

void openDevice() noexcept
{
    if (gFd >= 0) {
        return;
    }
    // Try on the first poll, then retry every ~2 seconds at 60 fps when no
    // pad is plugged in.
    if (gPollCount != 1u && (gPollCount % 120u) != 0u) {
        return;
    }
    for (int i = 0; i < 4; ++i) {
        char path[32];
        std::snprintf(path, sizeof(path), "/dev/input/js%d", i);
        const int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd >= 0) {
            gFd = fd;
            gState = GamepadState{};
            gState.connected = true;
            return;
        }
    }
}

} // namespace

void pollGamepad(GamepadState &out) noexcept
{
    ++gPollCount;
    openDevice();
    if (gFd < 0) {
        out = GamepadState{};
        return;
    }
    for (;;) {
        js_event event{};
        const ssize_t got = read(gFd, &event, sizeof(event));
        if (got != static_cast<ssize_t>(sizeof(event))) {
            if (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                closeDevice();
            }
            break;
        }
        const u8 type = event.type & ~JS_EVENT_INIT;
        if (type == JS_EVENT_BUTTON) {
            const bool down = event.value != 0;
            switch (event.number) {
            case 0:
                gState.confirm = down;
                break;
            case 1:
                gState.cancel = down;
                break;
            case 11:
                gState.up = down;
                break;
            case 12:
                gState.down = down;
                break;
            case 13:
                gState.left = down;
                break;
            case 14:
                gState.right = down;
                break;
            default:
                break;
            }
        } else if (type == JS_EVENT_AXIS) {
            f32 value = static_cast<f32>(event.value) / 32767.0f;
            if (value > -0.18f && value < 0.18f) {
                value = 0.0f;
            }
            if (value < -1.0f) {
                value = -1.0f;
            }
            if (value > 1.0f) {
                value = 1.0f;
            }
            switch (event.number) {
            case 0:
                gState.leftX = value;
                break;
            case 1:
                gState.leftY = value;
                break;
            case 6:
                gState.left = value < -0.5f;
                gState.right = value > 0.5f;
                break;
            case 7:
                gState.up = value < -0.5f;
                gState.down = value > 0.5f;
                break;
            default:
                break;
            }
        }
    }
    out = gState;
}

#else

void pollGamepad(GamepadState &out) noexcept
{
    out = GamepadState{};
}

#endif

} // namespace apex::platform
