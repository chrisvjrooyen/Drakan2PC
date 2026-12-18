// Controller mappings in SDL's game controller database format ("<guid>,<name>,a:b0,leftx:a0,dpup:h0.1,..."): which
// button, axis or hat of a DirectInput device is which control of a standard pad. Platform free; the Windows host
// (DirectInputPads.cpp) feeds it the raw device state.
#pragma once
#include "input/FrameInput.h"
#include <array>
#include <bitset>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace drakan_input {

// What the device reports, numbered as SDL numbers DirectInput devices: axes in the order X Y Z Rx Ry Rz slider slider,
// leaving out those the device does not have.
struct RawPadState {
    static constexpr int kMaxAxes = 8, kMaxHats = 4, kMaxButtons = 128;
    std::array<float, kMaxAxes> axis{};  // -1..1, +y = down
    std::bitset<kMaxAxes> axisSeen;      // the axis has left its power-on centre (a resting trigger reads -1)
    std::array<uint8_t, kMaxHats> hat{}; // 1 up, 2 right, 4 down, 8 left
    std::bitset<kMaxButtons> button;
};

struct PadShape {
    int axes = 0, buttons = 0, hats = 0;
};

class ControllerMapping {
public:
    uint16_t vendor = 0, product = 0;
    std::string name;

    // One database line. False for a comment, another platform's line, a line without a USB id, or no usable control.
    bool parse(std::string_view line);
    // A layout for a pad no database knows, from what the two common families of unbranded pads report.
    static ControllerMapping guess(const PadShape& shape);
    // Buttons, and sticks without a dead zone (+y = up).
    GamepadState apply(const RawPadState& raw) const;
    bool empty() const { return binds_.empty(); }

private:
    enum class Source : uint8_t { Button, Axis, Hat };
    enum class Target : uint8_t { Button, LeftX, LeftY, RightX, RightY };
    struct Bind {
        Target target = Target::Button;
        uint16_t mask = 0;     // Target::Button: Pad:: bit
        int8_t targetSign = 0; // a stick half ("+leftx"): 1 / -1; 0 = the whole axis
        Source source = Source::Button;
        uint8_t index = 0;
        uint8_t hatMask = 0;
        int8_t axisSign = 0; // half an axis ("+a2"): 1 / -1; 0 = the whole axis
        bool invert = false;
        bool trigger = false; // analog trigger: pressed early
    };
    bool add(std::string_view target, std::string_view source);
    std::vector<Bind> binds_;
};

// The built-in database and the player's own gamecontrollerdb.txt, which wins.
class ControllerDatabase {
public:
    ControllerDatabase();                       // the built-in mappings
    int addUserMappings(std::string_view text); // the number of mappings read
    const ControllerMapping* find(uint16_t vendor, uint16_t product) const;
    size_t size() const { return maps_.size(); }

private:
    std::vector<ControllerMapping> maps_; // the first match wins
};

// Linux: the database line for a controller GLFW has no mapping for (its table knows many pads only over USB), from its
// SDL GUID and what it reports. The kernel's own drivers for the PlayStation, Switch and Xbox pads number their buttons
// alike over USB and Bluetooth; anything else gets a likely layout. Empty: not a game controller.
std::string guessLinuxMapping(std::string_view guid, std::string_view name, const PadShape& shape);

// The USB ids inside an SDL joystick GUID (32 hex digits). False when it carries none.
bool controllerIdsOfGuid(std::string_view guid, uint16_t* vendor, uint16_t* product);

// Steam lists the real devices it already presents as an Xbox pad ("0x054c/0x0ce6,0x057e/0x2009").
bool controllerIgnored(std::string_view list, uint16_t vendor, uint16_t product);

} // namespace drakan_input
