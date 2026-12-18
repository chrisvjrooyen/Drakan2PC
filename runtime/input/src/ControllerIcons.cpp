#include "input/ControllerIcons.h"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <mutex>
#include <sstream>

#include "common/Text.h"

namespace drakan_input {
namespace {

using drakan::common::asciiUpper;
using drakan::common::iequals;
using drakan::common::trim;

constexpr uint32_t kNeutral = 0xE0E0E0;
constexpr uint32_t kGreen = 0x52B03E, kRed = 0xD64038, kBlue = 0x3476D6, kYellow = 0xECBE24;
constexpr uint32_t kPsBlue = 0x689CEC, kPsRed = 0xEC605C, kPsPink = 0xE87CBC, kPsGreen = 0x58C88C;

const char* const kSlotKeys[kIconSlots] = {"bottom", "right", "left",   "top",   "l1", "r1",
                                           "l2",     "r2",    "select", "start", "l3", "r3"};
const char* const kSlotActions[kIconSlots] = {"CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "L1", "R1",
                                              "L2",    "R2",     "SELECT", "START",    "L3", "R3"};

struct SetName {
    IconSet set;
    const char* name;
};
const SetName kSetNames[] = {
    {IconSet::Xbox, "xbox"},     {IconSet::Xbox360, "xbox360"}, {IconSet::Ps5, "ps5"},
    {IconSet::Ps4, "ps4"},       {IconSet::Ps3, "ps3"},         {IconSet::Ps2, "ps2"},
    {IconSet::Switch, "switch"}, {IconSet::Stadia, "stadia"},   {IconSet::Steam, "steam"},
};

const struct {
    const char* name;
    const char* title;
    PadSymbol symbol;
    uint32_t rgb;
} kSymbols[] = {{"CROSS", "Cross", PadSymbol::Cross, kPsBlue},
                {"CIRCLE", "Circle", PadSymbol::Circle, kPsRed},
                {"SQUARE", "Square", PadSymbol::Square, kPsPink},
                {"TRIANGLE", "Triangle", PadSymbol::Triangle, kPsGreen}};

bool parseHex(std::string_view text, size_t digits, uint32_t* out) {
    uint32_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, 16);
    if (text.size() != digits || error != std::errc() || end != text.data() + text.size())
        return false;
    *out = value;
    return true;
}

bool parseControllerSection(std::string_view section, uint16_t* vendor, uint16_t* product) {
    constexpr std::string_view kWord = "controller ";
    if (section.size() <= kWord.size() || !iequals(section.substr(0, kWord.size()), kWord))
        return false;
    const std::string id = trim(std::string(section.substr(kWord.size())));
    uint32_t v = 0, p = 0;
    if (id.size() != 9 || id[4] != ':' || !parseHex(std::string_view(id).substr(0, 4), 4, &v) ||
        !parseHex(std::string_view(id).substr(5), 4, &p))
        return false;
    *vendor = static_cast<uint16_t>(v);
    *product = static_cast<uint16_t>(p);
    return true;
}

struct Active {
    std::mutex m;
    ControllerInfo controller;
    IconConfig config;
    uint64_t generation = 1;
    // the last answer
    uint64_t cachedGeneration = 0;
    std::string cachedStyle;
    std::shared_ptr<const PadIcons> cached;
};
Active& active() {
    static Active a;
    return a;
}

} // namespace

PadIcons iconsOf(IconSet set) {
    PadIcons icons;
    const auto put = [&](int slot, const char* cap, const char* name, uint32_t rgb = kNeutral) {
        icons[static_cast<size_t>(slot)] = {cap, name, PadSymbol::None, rgb};
    };
    const auto letters = [&](const char* bottom, const char* right, const char* left, const char* top,
                             std::array<uint32_t, 4> rgb) {
        put(kIconBottom, bottom, bottom, rgb[0]);
        put(kIconRight, right, right, rgb[1]);
        put(kIconLeft, left, left, rgb[2]);
        put(kIconTop, top, top, rgb[3]);
    };
    const auto shoulders = [&](const char* l1, const char* r1, const char* l2, const char* r2) {
        put(kIconL1, l1, l1);
        put(kIconR1, r1, r1);
        put(kIconL2, l2, l2);
        put(kIconR2, r2, r2);
    };
    constexpr std::array<uint32_t, 4> kPlain = {kNeutral, kNeutral, kNeutral, kNeutral};
    put(kIconL3, "L3", "L3");
    put(kIconR3, "R3", "R3");
    switch (set) {
        case IconSet::Xbox:
        case IconSet::Xbox360:
            letters("A", "B", "X", "Y", {kGreen, kRed, kBlue, kYellow});
            shoulders("LB", "RB", "LT", "RT");
            put(kIconL3, "LS", "LS");
            put(kIconR3, "RS", "RS");
            if (set == IconSet::Xbox) {
                put(kIconSelect, "VW", "View");
                put(kIconStart, "MNU", "Menu");
            } else {
                put(kIconSelect, "BCK", "Back");
                put(kIconStart, "STA", "Start");
            }
            return icons;
        case IconSet::Switch:
            letters("B", "A", "Y", "X", kPlain);
            shoulders("L", "R", "ZL", "ZR");
            put(kIconSelect, "-", "Minus");
            put(kIconStart, "+", "Plus");
            return icons;
        case IconSet::Stadia:
            letters("A", "B", "X", "Y", kPlain);
            shoulders("L1", "R1", "L2", "R2");
            put(kIconSelect, "OPT", "Options");
            put(kIconStart, "MNU", "Menu");
            return icons;
        case IconSet::Steam:
            letters("A", "B", "X", "Y", kPlain);
            shoulders("L1", "R1", "L2", "R2");
            put(kIconSelect, "VW", "View");
            put(kIconStart, "MNU", "Menu");
            return icons;
        case IconSet::Ps5:
        case IconSet::Ps4:
        case IconSet::Ps3:
        case IconSet::Ps2:
            break;
    }
    const char* const caps[] = {"X", "O", "SQ", "TRI"};
    for (size_t i = 0; i < 4; ++i) // Bottom, Right, Left, Top = Cross, Circle, Square, Triangle
        icons[i] = {caps[i], kSymbols[i].title, kSymbols[i].symbol, kSymbols[i].rgb};
    shoulders("L1", "R1", "L2", "R2");
    if (set == IconSet::Ps5)
        put(kIconSelect, "CRT", "Create");
    else if (set == IconSet::Ps4)
        put(kIconSelect, "SHR", "Share");
    else
        put(kIconSelect, "SEL", "Select");
    if (set == IconSet::Ps5 || set == IconSet::Ps4)
        put(kIconStart, "OPT", "Options");
    else
        put(kIconStart, "STA", "Start");
    return icons;
}

const char* iconSetName(IconSet set) {
    for (const SetName& n : kSetNames)
        if (n.set == set)
            return n.name;
    return "xbox";
}

bool iconSetFromName(std::string_view name, IconSet* set) {
    for (const SetName& n : kSetNames)
        if (iequals(name, n.name)) {
            *set = n.set;
            return true;
        }
    return false;
}

IconSet iconSetOfDevice(uint16_t vendor, uint16_t product, std::string_view name) {
    const struct {
        uint16_t vendor, product; // product 0 = every other product of the vendor
        IconSet set;
    } ids[] = {
        {0x054c, 0x0ce6, IconSet::Ps5},     // DualSense
        {0x054c, 0x0df2, IconSet::Ps5},     // DualSense Edge
        {0x054c, 0x0e5f, IconSet::Ps5},     // Access
        {0x054c, 0x0268, IconSet::Ps3},     // DualShock 3 / Sixaxis
        {0x054c, 0, IconSet::Ps4},          // DualShock 4 (three ids) and its USB adapter
        {0x057e, 0, IconSet::Switch},       // Nintendo
        {0x18d1, 0x9400, IconSet::Stadia},  // Google Stadia
        {0x28de, 0, IconSet::Steam},        // Valve
        {0x045e, 0x028e, IconSet::Xbox360}, // Xbox 360 wired
        {0x045e, 0x028f, IconSet::Xbox360}, {0x045e, 0x0291, IconSet::Xbox360}, // wireless receivers
        {0x045e, 0x02a1, IconSet::Xbox360}, {0x045e, 0x0719, IconSet::Xbox360},
        {0x045e, 0, IconSet::Xbox},         {0x0810, 0, IconSet::Ps2}, // PlayStation 2 pad to USB adapters
        {0x0925, 0x8866, IconSet::Ps2},     {0x0925, 0x8888, IconSet::Ps2},
    };
    for (const auto& id : ids)
        if (vendor == id.vendor && (product == id.product || !id.product))
            return id.set;
    const std::string n = asciiUpper(std::string(name));
    const struct {
        const char* word;
        IconSet set;
    } words[] = {
        {"STADIA", IconSet::Stadia},  {"XBOX 360", IconSet::Xbox360},
        {"XBOX", IconSet::Xbox},      {"DUALSENSE", IconSet::Ps5},
        {"PS5", IconSet::Ps5},        {"DUALSHOCK 4", IconSet::Ps4},
        {"PS4", IconSet::Ps4},        {"DUALSHOCK 3", IconSet::Ps3},
        {"PS3", IconSet::Ps3},        {"PLAYSTATION(R)3", IconSet::Ps3},
        {"PS2", IconSet::Ps2},        {"PLAYSTATION", IconSet::Ps4},
        {"SWITCH", IconSet::Switch},  {"NINTENDO", IconSet::Switch},
        {"JOY-CON", IconSet::Switch}, {"STEAM", IconSet::Steam},
    };
    for (const auto& w : words)
        if (n.find(w.word) != std::string::npos)
            return w.set;
    return IconSet::Xbox;
}

int iconSlotOfAction(std::string_view action) {
    for (int i = 0; i < kIconSlots; ++i)
        if (iequals(action, kSlotActions[i]))
            return i;
    return -1;
}

const char* iconSlotKey(int slot) {
    return slot >= 0 && slot < kIconSlots ? kSlotKeys[slot] : "";
}

bool applyIconLabel(const std::string& text, PadIcon& icon) {
    std::string label = trim(text);
    if (label.empty() || iequals(label, "auto"))
        return true;
    uint32_t rgb = 0;
    bool coloured = false;
    if (const size_t colon = label.find(':'); colon != std::string::npos) {
        if (!parseHex(std::string_view(label).substr(colon + 1), 6, &rgb))
            return false;
        coloured = true;
        label = trim(label.substr(0, colon));
    }
    for (const auto& s : kSymbols)
        if (iequals(label, s.name)) {
            icon = {std::string(1, s.name[0]), s.title, s.symbol, coloured ? rgb : s.rgb};
            return true;
        }
    label = asciiUpper(label);
    // The characters the game's small prompt font has (runtime/ui/src/Draw.cpp).
    if (label.empty() || label.size() > 3 || !std::all_of(label.begin(), label.end(), [](char c) {
            return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   std::string_view("+-=/\\.*?").find(c) != std::string_view::npos;
        }))
        return false;
    if (!coloured) { // on a pad with coloured letters the colour follows the letter; everything else is plain
        const bool colouredSet = icon.symbol == PadSymbol::None && icon.rgb != kNeutral;
        rgb = !colouredSet   ? kNeutral
              : label == "A" ? kGreen
              : label == "B" ? kRed
              : label == "X" ? kBlue
              : label == "Y" ? kYellow
                             : kNeutral;
    }
    icon = {label, label, PadSymbol::None, rgb};
    return true;
}

bool isControllerSection(std::string_view section) {
    uint16_t v = 0, p = 0;
    return parseControllerSection(section, &v, &p);
}

IconConfig IconConfig::parse(const std::string& iniText) {
    IconConfig c;
    std::istringstream in(iniText);
    std::string line;
    bool gamepad = false;
    Controller* device = nullptr;
    while (std::getline(in, line)) {
        for (size_t i = 0; i < line.size(); ++i)
            if ((line[i] == ';' || line[i] == '#') && (i == 0 || drakan::common::isAsciiSpace(line[i - 1]))) {
                line.resize(i);
                break;
            }
        line = trim(line);
        if (line.empty())
            continue;
        if (line.front() == '[' && line.back() == ']') {
            const std::string section = trim(line.substr(1, line.size() - 2));
            gamepad = iequals(section, "gamepad");
            device = nullptr;
            Controller next;
            if (parseControllerSection(section, &next.vendor, &next.product)) {
                c.controllers.push_back(next);
                device = &c.controllers.back();
            }
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos || (!gamepad && !device))
            continue;
        const std::string key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
        if (device && iequals(key, "icons"))
            device->icons = value;
        for (int i = 0; i < kIconCustomSlots; ++i)
            if (iequals(key, std::string("icon_") + kSlotKeys[i]))
                (device ? device->label : c.custom)[static_cast<size_t>(i)] = value;
    }
    return c;
}

void setActiveController(ControllerInfo info) {
    Active& a = active();
    std::lock_guard lock(a.m);
    if (a.controller == info)
        return;
    a.controller = std::move(info);
    ++a.generation;
}

ControllerInfo activeController() {
    Active& a = active();
    std::lock_guard lock(a.m);
    return a.controller;
}

void setIconConfig(IconConfig config) {
    Active& a = active();
    std::lock_guard lock(a.m);
    a.config = std::move(config);
    ++a.generation;
}

uint64_t controllerIconsRevision() {
    Active& a = active();
    std::lock_guard lock(a.m);
    return a.generation;
}

std::shared_ptr<const PadIcons> padIconsFor(std::string_view promptStyle) {
    Active& a = active();
    std::lock_guard lock(a.m);
    if (a.cached && a.cachedGeneration == a.generation && a.cachedStyle == promptStyle)
        return a.cached;
    IconSet set = IconSet::Xbox;
    PadIcons icons;
    const auto relabel = [&](const std::array<std::string, kIconCustomSlots>& labels) {
        for (size_t i = 0; i < labels.size(); ++i)
            applyIconLabel(labels[i], icons[i]);
    };
    if (iconSetFromName(promptStyle, &set))
        icons = iconsOf(set);
    else {
        const ControllerInfo& pad = a.controller;
        const auto own = std::find_if(a.config.controllers.begin(), a.config.controllers.end(), [&](const auto& c) {
            return pad.connected && c.vendor == pad.vendor && c.product == pad.product;
        });
        const bool hasOwn = own != a.config.controllers.end();
        if (pad.connected)
            set = iconSetOfDevice(pad.vendor, pad.product, pad.name);
        if (hasOwn)
            iconSetFromName(own->icons, &set); // left alone when empty or unknown
        icons = iconsOf(set);
        if (hasOwn)
            relabel(own->label);
        if (iequals(promptStyle, "custom"))
            relabel(a.config.custom);
    }
    a.cached = std::make_shared<const PadIcons>(std::move(icons));
    a.cachedStyle = promptStyle;
    a.cachedGeneration = a.generation;
    return a.cached;
}

} // namespace drakan_input
