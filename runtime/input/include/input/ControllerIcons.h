// What is printed on the controller in the player's hands: the icon sets of the known families, which family a device
// belongs to, and the player's own labels (drakan_input.ini [gamepad] icon_* and [controller VVVV:PPPP]). Used by the
// game's text and font (runtime/ui) and by the modern menus (runtime/settings). Platform free, part of
// drakan::input_ini.
#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace drakan_input {

enum class IconSet { Xbox, Xbox360, Ps5, Ps4, Ps3, Ps2, Switch, Stadia, Steam };

// Buttons by position, so a label never changes what a button does: Bottom is the game's Cross on every pad.
enum PadIconSlot {
    kIconBottom,
    kIconRight,
    kIconLeft,
    kIconTop,
    kIconL1,
    kIconR1,
    kIconL2,
    kIconR2,
    kIconSelect,
    kIconStart,
    kIconL3,
    kIconR3,
    kIconSlots
};
constexpr int kIconCustomSlots = kIconL3; // the slots the player can relabel

enum class PadSymbol { None, Cross, Circle, Square, Triangle };

struct PadIcon {
    std::string cap;  // at most 3 characters: the text on the picture ("A", "LB", "OPT")
    std::string name; // in a sentence ("Options")
    PadSymbol symbol = PadSymbol::None;
    uint32_t rgb = 0xE0E0E0; // face buttons: the colour of the letter or symbol
};
using PadIcons = std::array<PadIcon, kIconSlots>;

PadIcons iconsOf(IconSet set);
const char* iconSetName(IconSet set); // the ini spelling: "xbox", "ps5" ...
bool iconSetFromName(std::string_view name, IconSet* set);
// From the USB ids, else from words in the device's name; an unknown pad gets the Xbox letters, the usual ones.
IconSet iconSetOfDevice(uint16_t vendor, uint16_t product, std::string_view name);
int iconSlotOfAction(std::string_view action); // "CROSS" -> kIconBottom; -1 for sticks, the D-pad and unknown names
const char* iconSlotKey(int slot);             // "bottom", "right", "l1" ... (ini: icon_<key>)

// A label as the ini writes it: CROSS | CIRCLE | SQUARE | TRIANGLE or 1 to 3 characters, optionally ":RRGGBB" for a
// face button's colour ("X:3478D6"). "auto" (or empty) keeps the icon as it is. False when malformed (icon unchanged).
bool applyIconLabel(const std::string& text, PadIcon& icon);

struct IconConfig {
    std::array<std::string, kIconCustomSlots> custom; // [gamepad] icon_*: used by the "custom" prompt style
    struct Controller { // [controller 2563:0526]: used whenever that pad is the active one
        uint16_t vendor = 0, product = 0;
        std::string icons; // base set ("ps5"); empty = detected
        std::array<std::string, kIconCustomSlots> label;
    };
    std::vector<Controller> controllers;
    static IconConfig parse(const std::string& iniText);
};
bool isControllerSection(std::string_view section); // "controller 2563:0526", any case

struct ControllerInfo {
    bool connected = false;
    uint16_t vendor = 0, product = 0;
    std::string name;
    bool operator==(const ControllerInfo&) const = default;
};

// The controller in use (published by the host input) and the player's labels. Any thread.
void setActiveController(ControllerInfo info);
ControllerInfo activeController();
void setIconConfig(IconConfig config);

// The icons for a prompt style ([general] ui_prompts): a set's name shows that set; "custom" the player's labels over
// the detected set; anything else (auto, keyboard) the detected set. Cached until something changes.
std::shared_ptr<const PadIcons> padIconsFor(std::string_view promptStyle);
// Goes up with every change of the controller in use or of the labels (for text that was built from them).
uint64_t controllerIconsRevision();

} // namespace drakan_input
