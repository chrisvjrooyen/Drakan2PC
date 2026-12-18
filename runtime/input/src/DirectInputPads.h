// Windows: the game controllers XInput does not serve (PlayStation, Nintendo, Stadia, arcade sticks and unbranded USB /
// Bluetooth pads) through DirectInput 8, which is part of Windows. One thread owns DirectInput: it sleeps until a pad
// reports a change or a device is plugged in, so an idle pad costs nothing.
#pragma once
#include "input/ControllerIcons.h"
#include "input/FrameInput.h"
#include <vector>

namespace drakan_input {

struct DirectInputPad {
    unsigned id = 0; // stays the same while the pad is connected
    ControllerInfo info;
    GamepadState state; // sticks without a dead zone
    // A mapped pad and a device Windows calls a gamepad count at once. Any other joystick (it may be a throttle whose
    // axes rest off centre) counts after its first button press.
    bool trusted = false;
};

// The connected pads, in the order they were found. Starts the thread on the first call; `waitMs` then waits for the
// first device scan.
std::vector<DirectInputPad> directInputPads(unsigned waitMs = 0);

} // namespace drakan_input
