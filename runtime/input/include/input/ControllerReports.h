// The long Bluetooth reports of the PlayStation 4 / 5 and Switch Pro pads. Over Bluetooth these pads start with a short
// report that DirectInput understands. Any program that talks to the pad (Steam, DS4Windows, an emulator) switches it
// to a longer one, whose fields the pad declares as vendor data: DirectInput then shows a connected pad that never
// moves, until the pad is switched off. The Windows host (DirectInputPads.cpp) reads that report itself. Platform free.
#pragma once
#include "input/FrameInput.h"
#include <array>
#include <cstddef>
#include <cstdint>

namespace drakan_input {

class LongReports {
public:
    enum class Kind : uint8_t {
        Short, // DirectInput has it
        Long,  // `state` was filled from it
        Other, // no controls in it (audio, a command's answer)
    };
    static bool supports(uint16_t vendor, uint16_t product);

    LongReports() = default;
    LongReports(uint16_t vendor, uint16_t product);
    // `data` starts with the report id. Sticks without a dead zone, +y = up.
    Kind read(const uint8_t* data, size_t size, GamepadState& state);

private:
    enum class Pads : uint8_t { None, DualShock4, DualSense, SwitchPro };
    Pads pads_ = Pads::None;
    bool centred_ = false;
    std::array<int, 4> centre_{}; // Switch Pro: the sticks' resting values differ per pad
};

} // namespace drakan_input
