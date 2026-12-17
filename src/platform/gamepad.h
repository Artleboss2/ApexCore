#pragma once

// Portable gamepad polling for the UI focus/navigation layer.
//
// Windows uses XInput loaded at run time (no import library), Linux reads the
// first /dev/input/js* device non-blocking, other systems report no pad. The
// state is a plain snapshot: no allocation, no blocking call.

#include "core/types.h"

namespace apex::platform {

struct GamepadState {
    bool connected = false;
    f32 leftX = 0.0f;
    f32 leftY = 0.0f;
    bool up = false;
    bool down = false;
    bool left = false;
    bool right = false;
    bool confirm = false;
    bool cancel = false;
};

void pollGamepad(GamepadState &out) noexcept;

} // namespace apex::platform
