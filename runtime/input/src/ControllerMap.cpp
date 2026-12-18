#include "input/ControllerMap.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <iterator>

namespace drakan_input {
namespace {

const char* const kBuiltIn[] = {
#include "dinput.inc"
};

// The XInput host's trigger threshold (30 / 255).
constexpr float kTriggerPress = 30.0f / 255.0f;
constexpr float kButtonPress = 0.5f;

struct ButtonName {
    const char* name;
    uint16_t mask;
};
const ButtonName kButtons[] = {
    {"a", Pad::CROSS},         {"b", Pad::CIRCLE},         {"x", Pad::SQUARE},       {"y", Pad::TRIANGLE},
    {"back", Pad::SELECT},     {"start", Pad::START},      {"leftstick", Pad::L3},   {"rightstick", Pad::R3},
    {"leftshoulder", Pad::L1}, {"rightshoulder", Pad::R1}, {"lefttrigger", Pad::L2}, {"righttrigger", Pad::R2},
    {"dpup", Pad::UP},         {"dpdown", Pad::DOWN},      {"dpleft", Pad::LEFT},    {"dpright", Pad::RIGHT},
};

bool parseHex16(std::string_view text, uint16_t* out) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), *out, 16);
    return error == std::errc() && end == text.data() + text.size();
}

// "4c05" (little endian, as the GUID stores it) -> 0x054c
bool parseGuidId(std::string_view text, uint16_t* out) {
    uint16_t swapped = 0;
    if (!parseHex16(text, &swapped))
        return false;
    *out = static_cast<uint16_t>(swapped << 8 | swapped >> 8);
    return true;
}

bool parseIndex(std::string_view text, int limit, uint8_t* out) {
    int value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc() || end != text.data() + text.size() || value < 0 || value >= limit)
        return false;
    *out = static_cast<uint8_t>(value);
    return true;
}

} // namespace

bool ControllerMapping::add(std::string_view target, std::string_view source) {
    Bind b;
    if (!target.empty() && (target.front() == '+' || target.front() == '-')) {
        b.targetSign = target.front() == '+' ? 1 : -1;
        target.remove_prefix(1);
    }
    if (target == "leftx")
        b.target = Target::LeftX;
    else if (target == "lefty")
        b.target = Target::LeftY;
    else if (target == "rightx")
        b.target = Target::RightX;
    else if (target == "righty")
        b.target = Target::RightY;
    else {
        const auto known = std::find_if(std::begin(kButtons), std::end(kButtons),
                                        [&](const ButtonName& n) { return target == n.name; });
        if (known == std::end(kButtons))
            return false; // guide, touchpad, paddles ...: the game has no use for them
        b.mask = known->mask;
        b.trigger = b.mask == Pad::L2 || b.mask == Pad::R2;
    }
    if (!source.empty() && (source.front() == '+' || source.front() == '-')) {
        b.axisSign = source.front() == '+' ? 1 : -1;
        source.remove_prefix(1);
    }
    if (!source.empty() && source.back() == '~') {
        b.invert = true;
        source.remove_suffix(1);
    }
    if (source.size() < 2)
        return false;
    const char kind = source.front();
    source.remove_prefix(1);
    if (kind == 'b') {
        b.source = Source::Button;
        if (!parseIndex(source, RawPadState::kMaxButtons, &b.index))
            return false;
    } else if (kind == 'a') {
        b.source = Source::Axis;
        if (!parseIndex(source, RawPadState::kMaxAxes, &b.index))
            return false;
    } else if (kind == 'h') {
        b.source = Source::Hat;
        const size_t dot = source.find('.');
        if (dot == std::string_view::npos || !parseIndex(source.substr(0, dot), RawPadState::kMaxHats, &b.index) ||
            !parseIndex(source.substr(dot + 1), 16, &b.hatMask) || !b.hatMask)
            return false;
    } else
        return false;
    binds_.push_back(b);
    return true;
}

bool ControllerMapping::parse(std::string_view line) {
    *this = {};
    while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
        line.remove_suffix(1);
    const size_t guidEnd = line.find(',');
    if (guidEnd != 32) // a comment, a blank line, or SDL's "xinput" / "default" names
        return false;
    if (!controllerIdsOfGuid(line.substr(0, 32), &vendor, &product))
        return false;
    line.remove_prefix(33);
    size_t comma = line.find(',');
    if (comma == std::string_view::npos)
        return false;
    name = line.substr(0, comma);
    line.remove_prefix(comma + 1);
    bool byLabel = false;
    while (!line.empty()) {
        comma = line.find(',');
        const std::string_view field = line.substr(0, comma);
        line = comma == std::string_view::npos ? std::string_view{} : line.substr(comma + 1);
        const size_t colon = field.find(':');
        if (colon == std::string_view::npos)
            continue;
        const std::string_view key = field.substr(0, colon), value = field.substr(colon + 1);
        if (key == "platform") {
            if (value != "Windows")
                return false;
        } else if (key == "hint")
            // Nintendo style pads: without the '!' the line names the printed letters, not the positions.
            byLabel = byLabel || value.starts_with("SDL_GAMECONTROLLER_USE_BUTTON_LABELS");
        else
            add(key, value);
    }
    if (byLabel)
        for (Bind& b : binds_)
            b.mask = b.mask == Pad::CROSS      ? Pad::CIRCLE
                     : b.mask == Pad::CIRCLE   ? Pad::CROSS
                     : b.mask == Pad::SQUARE   ? Pad::TRIANGLE
                     : b.mask == Pad::TRIANGLE ? Pad::SQUARE
                                               : b.mask;
    return !binds_.empty();
}

ControllerMapping ControllerMapping::guess(const PadShape& shape) {
    ControllerMapping m;
    m.name = "unknown controller";
    const auto add = [&](std::string_view target, char kind, int index) {
        if (index < (kind == 'b' ? shape.buttons : shape.axes))
            m.add(target, kind + std::to_string(index));
    };
    const auto buttons = [&](std::initializer_list<std::pair<const char*, int>> list) {
        for (const auto& [target, index] : list)
            add(target, 'b', index);
    };
    if (shape.buttons >= 15) // the HID gamepad usages in order (A B C X Y Z ...): Android style pads
        buttons({{"a", 0},
                 {"b", 1},
                 {"x", 3},
                 {"y", 4},
                 {"leftshoulder", 6},
                 {"rightshoulder", 7},
                 {"lefttrigger", 8},
                 {"righttrigger", 9},
                 {"back", 10},
                 {"start", 11},
                 {"leftstick", 13},
                 {"rightstick", 14}});
    else // the PlayStation order, which most other DirectInput pads copy
        buttons({{"x", 0},
                 {"a", 1},
                 {"b", 2},
                 {"y", 3},
                 {"leftshoulder", 4},
                 {"rightshoulder", 5},
                 {"lefttrigger", 6},
                 {"righttrigger", 7},
                 {"back", 8},
                 {"start", 9},
                 {"leftstick", 10},
                 {"rightstick", 11}});
    add("leftx", 'a', 0);
    add("lefty", 'a', 1);
    add("rightx", 'a', 2);
    add("righty", 'a', shape.axes >= 6 ? 5 : 3); // X Y Z Rx Ry Rz, or X Y Z Rz
    if (shape.hats > 0)
        for (const auto& [target, source] : {std::pair<const char*, const char*>{"dpup", "h0.1"},
                                             {"dpright", "h0.2"},
                                             {"dpdown", "h0.4"},
                                             {"dpleft", "h0.8"}})
            m.add(target, source);
    return m;
}

GamepadState ControllerMapping::apply(const RawPadState& raw) const {
    GamepadState g;
    g.connected = true;
    for (const Bind& b : binds_) {
        float value = 0.0f; // 0..1, or -1..1 for a whole axis on a whole stick axis
        const bool stick = b.target != Target::Button;
        if (b.source == Source::Button)
            value = raw.button[b.index] ? 1.0f : 0.0f;
        else if (b.source == Source::Hat)
            value = (raw.hat[b.index] & b.hatMask) ? 1.0f : 0.0f;
        else {
            const float v = b.invert ? -raw.axis[b.index] : raw.axis[b.index];
            if (b.axisSign)
                value = std::max(0.0f, v * static_cast<float>(b.axisSign));
            else if (stick && !b.targetSign)
                value = v;
            else // a trigger at rest is -1; before its first report it reads the centre
                value = raw.axisSeen[b.index] ? (v + 1.0f) * 0.5f : 0.0f;
        }
        if (!stick) {
            if (value > (b.trigger ? kTriggerPress : kButtonPress))
                g.buttons |= b.mask;
            continue;
        }
        if (b.targetSign)
            value *= static_cast<float>(b.targetSign);
        float& out = b.target == Target::LeftX    ? g.lx
                     : b.target == Target::LeftY  ? g.ly
                     : b.target == Target::RightX ? g.rx
                                                  : g.ry;
        out = std::clamp(out + value, -1.0f, 1.0f);
    }
    g.ly = -g.ly; // the database's +y is down
    g.ry = -g.ry;
    return g;
}

ControllerDatabase::ControllerDatabase() {
    maps_.reserve(std::size(kBuiltIn));
    for (const char* line : kBuiltIn) {
        ControllerMapping m;
        if (m.parse(line))
            maps_.push_back(std::move(m));
    }
    // SDL reads the DualSense Edge without DirectInput, so its table has no line for it. It reports as a DualSense.
    if (const ControllerMapping* dualSense = find(0x054c, 0x0ce6); dualSense && !find(0x054c, 0x0df2)) {
        ControllerMapping edge = *dualSense;
        edge.product = 0x0df2;
        maps_.push_back(std::move(edge));
    }
}

int ControllerDatabase::addUserMappings(std::string_view text) {
    std::vector<ControllerMapping> user;
    while (!text.empty()) {
        const size_t end = text.find('\n');
        ControllerMapping m;
        if (m.parse(text.substr(0, end)))
            user.push_back(std::move(m));
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    }
    const int added = static_cast<int>(user.size());
    maps_.insert(maps_.begin(), std::make_move_iterator(user.begin()), std::make_move_iterator(user.end()));
    return added;
}

const ControllerMapping* ControllerDatabase::find(uint16_t vendor, uint16_t product) const {
    for (const ControllerMapping& m : maps_)
        if (m.vendor == vendor && m.product == product)
            return &m;
    return nullptr;
}

std::string guessLinuxMapping(std::string_view guid, std::string_view name, const PadShape& shape) {
    if (guid.size() != 32 || shape.buttons < 8 || shape.buttons > 32 || shape.axes < 2)
        return {};
    std::string upper(name);
    for (char& c : upper)
        c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
    for (const char* other :
         {"KEYBOARD", "MOUSE", "TOUCHPAD", "MOTION", "WHEEL", "PEDAL", "RUDDER", "THROTTLE", "HOTAS", "FLIGHT"})
        if (upper.find(other) != std::string::npos)
            return {};
    uint16_t vendor = 0, product = 0, version = 0;
    if (!controllerIdsOfGuid(guid, &vendor, &product) || !parseGuidId(guid.substr(24, 4), &version))
        vendor = product = version = 0;
    const bool driver = (version & 0x8000) != 0; // the PlayStation and Nintendo drivers mark the pads they serve

    // Buttons in the order a b x y, shoulders, triggers, back start, sticks; -1 = none.
    std::array<int, 12> b;
    std::array<int, 4> a = {2, 3, -1, -1}; // rightx righty lefttrigger righttrigger
    if (vendor == 0x054c && driver && shape.buttons >= 13) {
        b = {0, 1, 3, 2, 4, 5, -1, -1, 8, 9, 11, 12};
        a = {3, 4, 2, 5};
    } else if (vendor == 0x057e && driver && shape.buttons >= 14)
        b = {0, 1, 3, 2, 5, 6, 7, 8, 9, 10, 12, 13};
    else if (shape.buttons == 11 && shape.axes >= 6) { // xpad: wired Xbox pads and everything that copies them
        b = {0, 1, 2, 3, 4, 5, -1, -1, 6, 7, 9, 10};
        a = {3, 4, 2, 5};
    } else if (shape.buttons >= 15) { // the HID gamepad usages in order: Xbox and Stadia over Bluetooth, Android pads
        b = {0, 1, 3, 4, 6, 7, 8, 9, 10, 11, 13, 14};
        if (shape.axes >= 6) { // gas (right) and brake (left) come last
            b[6] = b[7] = -1;
            a = {2, 3, 5, 4};
        }
    } else { // the PlayStation order, as in ControllerMapping::guess
        b = {1, 2, 0, 3, 4, 5, 6, 7, 8, 9, 10, 11};
        if (shape.axes >= 6)
            a[1] = 5;
    }
    std::string line(guid);
    line += ',';
    for (const char c : name)
        line += c == ',' ? ' ' : c;
    const auto add = [&](const char* target, char kind, int index, int count) {
        if (index >= 0 && index < count)
            line += std::string(",") + target + ':' + kind + std::to_string(index);
    };
    static constexpr const char* kTargets[12] = {
        "a",    "b",     "x",         "y",         "leftshoulder", "rightshoulder", "lefttrigger", "righttrigger",
        "back", "start", "leftstick", "rightstick"};
    for (size_t i = 0; i < b.size(); ++i)
        add(kTargets[i], 'b', b[i], shape.buttons);
    add("leftx", 'a', 0, shape.axes);
    add("lefty", 'a', 1, shape.axes);
    add("rightx", 'a', a[0], shape.axes);
    add("righty", 'a', a[1], shape.axes);
    add("lefttrigger", 'a', a[2], shape.axes);
    add("righttrigger", 'a', a[3], shape.axes);
    if (shape.hats > 0)
        line += ",dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8";
    return line + ",platform:Linux,";
}

bool controllerIdsOfGuid(std::string_view guid, uint16_t* vendor, uint16_t* product) {
    return guid.size() == 32 && parseGuidId(guid.substr(8, 4), vendor) && parseGuidId(guid.substr(16, 4), product) &&
           *vendor != 0;
}

bool controllerIgnored(std::string_view list, uint16_t vendor, uint16_t product) {
    const auto id = [](std::string_view text, uint16_t* out) {
        if (text.starts_with("0x") || text.starts_with("0X"))
            text.remove_prefix(2);
        return parseHex16(text, out);
    };
    while (!list.empty()) {
        const size_t comma = list.find(',');
        const std::string_view entry = list.substr(0, comma);
        list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
        const size_t slash = entry.find('/');
        uint16_t v = 0, p = 0;
        if (slash != std::string_view::npos && id(entry.substr(0, slash), &v) && id(entry.substr(slash + 1), &p) &&
            v == vendor && p == product)
            return true;
    }
    return false;
}

} // namespace drakan_input
