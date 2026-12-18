#include "ui/Bindings.h"
#include "input/IniSchema.h"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include "common/Text.h"

namespace drakan_ui {

using drakan::common::asciiUpper;
using drakan::common::trim;

Bindings Bindings::defaults() {
    Bindings b;
    b.parse(drakan_input::ini::defaultIniText()); // the file the game writes when there is none
    return b;
}

Bindings Bindings::load(const std::string& path, bool* found) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (found)
            *found = false;
        return defaults();
    }
    std::stringstream ss;
    ss << in.rdbuf();
    Bindings b;
    b.parse(ss.str());
    if (!b.haveGame_) {
        Bindings d = defaults();
        b.game_ = d.game_;
        b.haveGame_ = true;
    }
    if (!b.haveMenu_) {
        Bindings d = defaults();
        b.menu_ = d.menu_;
        b.haveMenu_ = true;
    }
    if (found)
        *found = true;
    return b;
}

void Bindings::parse(const std::string& text) {
    std::istringstream in(text);
    std::string line, section;
    while (std::getline(in, line)) {
        for (size_t i = 0; i < line.size(); ++i)
            if ((line[i] == ';' || line[i] == '#') && (i == 0 || std::isspace((unsigned char)line[i - 1]))) {
                line.resize(i);
                break;
            }
        line = trim(line);
        if (line.empty())
            continue;
        if (line.front() == '[' && line.back() == ']') {
            section = asciiUpper(trim(line.substr(1, line.size() - 2)));
            continue;
        }
        if (section != "BINDINGS" && section != "MENU_BINDINGS")
            continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string src = asciiUpper(trim(line.substr(0, eq)));
        std::stringstream acts(line.substr(eq + 1));
        std::string a;
        auto& v = section == "BINDINGS" ? game_ : menu_;
        (section == "BINDINGS" ? haveGame_ : haveMenu_) = true;
        while (std::getline(acts, a, '|')) {
            a = asciiUpper(trim(a));
            if (!a.empty())
                v.push_back({src, a});
        }
    }
}

std::vector<std::string> Bindings::sources(const std::string& action, bool menu) const {
    std::vector<std::string> r;
    std::string A = asciiUpper(action);
    for (auto& e : menu ? menu_ : game_)
        if (e.action == A)
            r.push_back(e.source);
    return r;
}

namespace {
// Face button colours (the picture is drawn by drawLabelCap): Xbox A green, B red, X blue, Y yellow; PlayStation 5
// cross blue, circle red, square pink, triangle green.
Label padLabel(const drakan_input::PadIcons& icons, const std::string& action) {
    Label l;
    // The stick clicks have no prompt of their own in the game's text.
    if (const int slot = drakan_input::iconSlotOfAction(action); slot >= 0 && slot < drakan_input::kIconCustomSlots) {
        const drakan_input::PadIcon& icon = icons[static_cast<size_t>(slot)];
        l.kind = Label::Pad;
        l.cap = icon.cap;
        l.name = icon.name;
        l.padSymbol = icon.symbol;
        l.padRgb = icon.rgb;
        l.padFace =
            slot <= drakan_input::kIconTop && (icon.symbol != drakan_input::PadSymbol::None || icon.cap.size() == 1);
        return l;
    }
    static const struct {
        const char* action;
        const char* source;
    } dirs[] = {{"DPAD_UP", "UP"},   {"DPAD_DOWN", "DOWN"},   {"DPAD_LEFT", "LEFT"},   {"DPAD_RIGHT", "RIGHT"},
                {"LSTICK_UP", "UP"}, {"LSTICK_DOWN", "DOWN"}, {"LSTICK_LEFT", "LEFT"}, {"LSTICK_RIGHT", "RIGHT"}};
    for (const auto& d : dirs)
        if (action == d.action)
            return Bindings::labelFor(d.source);
    return l;
}
} // namespace

Bindings Bindings::pad(const drakan_input::PadIcons& icons) {
    Bindings b;
    b.pad_ = std::make_shared<const drakan_input::PadIcons>(icons);
    b.haveGame_ = b.haveMenu_ = true;
    return b;
}

Bindings Bindings::touch() {
    Bindings bindings;
    bindings.touch_ = true;
    return bindings;
}

Label Bindings::primary(const std::string& action, bool menu) const {
    if (touch_) {
        const auto name = asciiUpper(action);
        for (const char* dir : {"UP", "DOWN", "LEFT", "RIGHT"})
            if (name.ends_with(dir))
                return labelFor(dir);
        if (menu && (name == "L1" || name == "R1"))
            return labelFor(name == "L1" ? "LEFT" : "RIGHT");
        Label label;
        label.kind = Label::Pad;
        label.cap = "Tap";
        label.name = name == "START" ? "Pause" : name == "SELECT" ? "Inventory" : "on-screen";
        return label;
    }
    if (pad_)
        return padLabel(*pad_, asciiUpper(action));
    auto s = sources(action, menu);
    return s.empty() ? Label{} : labelFor(s.front());
}

Label Bindings::labelFor(const std::string& source) {
    std::string s = asciiUpper(source);
    Label l;
    if (s.size() == 6 && s.rfind("MOUSE", 0) == 0 && s[5] >= '1' && s[5] <= '5') {
        int n = s[5] - '0';
        l.kind = Label::Mouse;
        l.mouseButton = n;
        static const char* caps[] = {"", "LMB", "RMB", "MMB", "M4", "M5"};
        static const char* names[] = {
            "", "Left Mouse Button", "Right Mouse Button", "Middle Mouse Button", "Mouse Button 4", "Mouse Button 5"};
        l.cap = caps[n];
        l.name = names[n];
        return l;
    }
    if (s == "WHEELUP" || s == "WHEELDOWN") {
        l.kind = Label::Wheel;
        l.arrow = s == "WHEELUP" ? 0 : 1;
        l.cap = s == "WHEELUP" ? "WHU" : "WHD";
        l.name = s == "WHEELUP" ? "Mouse Wheel Up" : "Mouse Wheel Down";
        return l;
    }
    struct N {
        const char* src;
        const char* cap;
        const char* name;
    };
    static const N table[] = {
        {"SPACE", "SPC", "Space"},
        {"LCONTROL", "CTL", "Left Ctrl"},
        {"RCONTROL", "CTL", "Right Ctrl"},
        {"LSHIFT", "SHF", "Left Shift"},
        {"RSHIFT", "SHF", "Right Shift"},
        {"LALT", "ALT", "Left Alt"},
        {"RALT", "ALT", "Right Alt"},
        {"TAB", "TAB", "Tab"},
        {"ENTER", "ENT", "Enter"},
        {"NUMPADENTER", "ENT", "Numpad Enter"},
        {"ESC", "ESC", "Esc"},
        {"BACKSPACE", "BSP", "Backspace"},
        {"CAPSLOCK", "CAP", "Caps Lock"},
        {"HOME", "HOM", "Home"},
        {"END", "END", "End"},
        {"PGUP", "PGU", "Page Up"},
        {"PGDN", "PGD", "Page Down"},
        {"INSERT", "INS", "Insert"},
        {"DELETE", "DEL", "Delete"},
        {"MINUS", "-", "-"},
        {"EQUALS", "=", "="},
        {"COMMA", ",", ","},
        {"PERIOD", ".", "."},
        {"SLASH", "/", "/"},
        {"BACKSLASH", "\\", "\\"},
        {"SEMICOLON", ";", ";"},
        {"APOSTROPHE", "'", "'"},
        {"GRAVE", "`", "`"},
        {"LBRACKET", "[", "["},
        {"RBRACKET", "]", "]"},
        {"NUMPADPLUS", "N+", "Numpad +"},
        {"NUMPADMINUS", "N-", "Numpad -"},
        {"NUMPADMUL", "N*", "Numpad *"},
        {"NUMPADDIV", "N/", "Numpad /"},
        {"NUMPADDOT", "N.", "Numpad ."},
    };
    if (s == "UP" || s == "DOWN" || s == "LEFT" || s == "RIGHT") {
        l.kind = Label::ArrowKey;
        l.arrow = s == "UP" ? 0 : s == "DOWN" ? 1 : s == "LEFT" ? 2 : 3;
        static const char* nm[] = {"Up Arrow", "Down Arrow", "Left Arrow", "Right Arrow"};
        l.name = nm[l.arrow];
        l.cap = s == "UP" ? "UP" : s == "DOWN" ? "DN" : s == "LEFT" ? "LT" : "RT";
        return l;
    }
    l.kind = Label::Key;
    for (auto& n : table)
        if (s == n.src) {
            l.cap = n.cap;
            l.name = n.name;
            return l;
        }
    if (s.size() == 7 && s.rfind("NUMPAD", 0) == 0 && std::isdigit((unsigned char)s[6])) {
        l.cap = std::string("N") + s[6];
        l.name = std::string("Numpad ") + s[6];
        return l;
    }
    l.cap = s.substr(0, 3); // single letters, digits, F1..F12 and anything unknown
    l.name = s.size() == 1 ? s : std::string(1, s[0]) + (s.size() > 1 ? [&] {
                                     std::string t = s.substr(1);
                                     for (auto& c : t)
                                         c = (char)std::tolower((unsigned char)c);
                                     return t;
                                 }()
                                                                      : "");
    return l;
}

} // namespace drakan_ui
