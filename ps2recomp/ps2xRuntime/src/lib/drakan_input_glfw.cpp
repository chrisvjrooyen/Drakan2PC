// Drakan: drakan_input's host input on GLFW, see drakan_input_glfw.h. GLFW's callbacks and queries run on the window
// thread; HostInput::poll runs on the game thread and only reads the snapshot taken by mainThreadTick().
#include "drakan_input_glfw.h"
#include "drakan_config.h"
#include "drakan_glfw_keys.h"

#include <input/ControllerIcons.h>
#include <input/ControllerMap.h>
#include <input/FrameInput.h>
#include <input/HostInput.h>
#include <input/PadChoice.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

namespace drakan_input_glfw {
namespace {
using namespace drakan_input;

class GlfwHostInput;
GlfwHostInput* g_active = nullptr; // window thread callbacks and mainThreadTick act on it

// GLFW knows the controllers in its built-in copy of SDL_GameControllerDB; one it does not know gets a guessed layout
// (guessLinuxMapping). Newer mappings come from SDL_GAMECONTROLLERCONFIG (Steam sets it) and from a
// gamecontrollerdb.txt next to drakan_input.ini (or the game), in SDL's format. Window thread, after glfwInit.
void loadGamepadMappings() {
    static bool loaded = false;
    if (std::exchange(loaded, true))
        return;
    if (const char* env = std::getenv("SDL_GAMECONTROLLERCONFIG"); env && *env)
        std::fprintf(stderr, "[input] SDL_GAMECONTROLLERCONFIG gamepad mappings %s\n",
                     glfwUpdateGamepadMappings(env) ? "loaded" : "rejected");
    std::filesystem::path file = drakan_cfg::exeDirPath() / "gamecontrollerdb.txt";
    if (const char* ini = std::getenv("DRAKAN_INPUT_INI"); ini && *ini)
        file = std::filesystem::path(ini).parent_path() / "gamecontrollerdb.txt";
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return;
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::fprintf(stderr, "[input] gamepad mappings from %s %s\n", file.string().c_str(),
                 glfwUpdateGamepadMappings(text.c_str()) ? "loaded" : "rejected (see the GLFW error above)");
}

// A controller without a mapping: most often one GLFW knows over USB but not over Bluetooth.
bool addGuessedMapping(int joystick) {
    const char* guid = glfwGetJoystickGUID(joystick);
    const char* name = glfwGetJoystickName(joystick);
    PadShape shape;
    glfwGetJoystickAxes(joystick, &shape.axes);
    glfwGetJoystickHats(joystick, &shape.hats);
    glfwGetJoystickButtons(joystick, &shape.buttons);
    shape.buttons -= shape.hats * 4; // GLFW_JOYSTICK_HAT_BUTTONS, on by default, adds them
    const std::string line = guessLinuxMapping(guid ? guid : "", name ? name : "", shape);
    return !line.empty() && glfwUpdateGamepadMappings(line.c_str()) && glfwJoystickIsGamepad(joystick);
}

ControllerInfo controllerInfo(int joystick) {
    ControllerInfo info;
    info.connected = true;
    if (const char* name = glfwGetGamepadName(joystick))
        info.name = name;
    if (const char* guid = glfwGetJoystickGUID(joystick))
        controllerIdsOfGuid(guid, &info.vendor, &info.product);
    return info;
}

// Sticks without a dead zone, +y = up.
GamepadState fromGlfw(const GLFWgamepadstate& pad) {
    GamepadState g;
    g.connected = true;
    static constexpr struct {
        int button;
        uint16_t mask;
    } kButtons[] = {{GLFW_GAMEPAD_BUTTON_A, Pad::CROSS},        {GLFW_GAMEPAD_BUTTON_B, Pad::CIRCLE},
                    {GLFW_GAMEPAD_BUTTON_X, Pad::SQUARE},       {GLFW_GAMEPAD_BUTTON_Y, Pad::TRIANGLE},
                    {GLFW_GAMEPAD_BUTTON_LEFT_BUMPER, Pad::L1}, {GLFW_GAMEPAD_BUTTON_RIGHT_BUMPER, Pad::R1},
                    {GLFW_GAMEPAD_BUTTON_BACK, Pad::SELECT},    {GLFW_GAMEPAD_BUTTON_START, Pad::START},
                    {GLFW_GAMEPAD_BUTTON_LEFT_THUMB, Pad::L3},  {GLFW_GAMEPAD_BUTTON_RIGHT_THUMB, Pad::R3},
                    {GLFW_GAMEPAD_BUTTON_DPAD_UP, Pad::UP},     {GLFW_GAMEPAD_BUTTON_DPAD_DOWN, Pad::DOWN},
                    {GLFW_GAMEPAD_BUTTON_DPAD_LEFT, Pad::LEFT}, {GLFW_GAMEPAD_BUTTON_DPAD_RIGHT, Pad::RIGHT}};
    for (const auto& b : kButtons)
        if (pad.buttons[b.button] == GLFW_PRESS)
            g.buttons |= b.mask;
    // Triggers run -1 (released) .. 1; the XInput host's threshold is 30 / 255.
    constexpr float kTrigger = -1.0f + 2.0f * 30.0f / 255.0f;
    if (pad.axes[GLFW_GAMEPAD_AXIS_LEFT_TRIGGER] > kTrigger)
        g.buttons |= Pad::L2;
    if (pad.axes[GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER] > kTrigger)
        g.buttons |= Pad::R2;
    g.lx = pad.axes[GLFW_GAMEPAD_AXIS_LEFT_X];
    g.ly = -pad.axes[GLFW_GAMEPAD_AXIS_LEFT_Y];
    g.rx = pad.axes[GLFW_GAMEPAD_AXIS_RIGHT_X];
    g.ry = -pad.axes[GLFW_GAMEPAD_AXIS_RIGHT_Y];
    return g;
}

class GlfwHostInput final : public HostInputBackend {
public:
    bool init(void* window, InputAccumulator* acc) override {
        window_ = static_cast<GLFWwindow*>(window);
        acc_ = acc;
        if (!window_ || !acc_)
            return false;
        // Chained: the window layer's callbacks (and the overlay's, installed later, chain to these) still run.
        prevKey_ = glfwSetKeyCallback(window_, onKey);
        prevButton_ = glfwSetMouseButtonCallback(window_, onButton);
        prevCursor_ = glfwSetCursorPosCallback(window_, onCursor);
        prevScroll_ = glfwSetScrollCallback(window_, onScroll);
        g_active = this;
        return true;
    }
    void shutdown() override {
        if (g_active == this)
            g_active = nullptr;
    }

    void poll(FrameInput& in, bool gamepadEnabled, float deadzone) override {
        std::lock_guard<std::mutex> lock(m_);
        in.focused = focused_;
        in.cursorX = cursorX_;
        in.cursorY = cursorY_;
        in.clientW = clientW_;
        in.clientH = clientH_;
        in.gamepad = GamepadState{};
        if (!gamepadEnabled || !pad_.connected)
            return;
        GamepadState& g = in.gamepad;
        g = pad_;
        applyRadialDeadzone(pad_.lx, pad_.ly, deadzone, &g.lx, &g.ly);
        applyRadialDeadzone(pad_.rx, pad_.ry, deadzone, &g.rx, &g.ry);
    }

    void setCapture(bool captured) override { wantCapture_.store(captured); }
    bool captured() const override { return wantCapture_.load(); }
    void setMenuCursorHidden(bool hidden) override { wantMenuHidden_.store(hidden); }

    // Window thread.
    void tick() {
        const bool capture = wantCapture_.load(), menuHidden = wantMenuHidden_.load();
        if (capture != appliedCapture_ || menuHidden != appliedMenuHidden_) {
            appliedCapture_ = capture;
            appliedMenuHidden_ = menuHidden;
            if (capture && glfwRawMouseMotionSupported())
                glfwSetInputMode(window_, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);
            glfwSetInputMode(window_, GLFW_CURSOR,
                             capture      ? GLFW_CURSOR_DISABLED
                             : menuHidden ? GLFW_CURSOR_HIDDEN
                                          : GLFW_CURSOR_NORMAL);
            haveLast_ = false; // the cursor position jumps with the mode: no motion from it
        }
        const bool focused = glfwGetWindowAttrib(window_, GLFW_FOCUSED) != 0;
        if (focused_ != focused && !focused)
            acc_->releaseAll();
        loadGamepadMappings();
        std::vector<PadCandidate> pads;
        std::vector<GamepadState> states; // the same pads without a dead zone
        for (int j = GLFW_JOYSTICK_1; j <= GLFW_JOYSTICK_LAST; ++j) {
            const unsigned bit = 1u << (j - GLFW_JOYSTICK_1);
            if (!glfwJoystickPresent(j)) {
                reported_ &= ~bit;
                untrusted_ &= ~bit;
                continue;
            }
            bool gamepad = glfwJoystickIsGamepad(j);
            if (!(reported_ & bit)) {
                // Once per connection: an unknown controller otherwise does nothing with no hint why.
                reported_ |= bit;
                const bool guessed = !gamepad && addGuessedMapping(j);
                if (guessed) {
                    gamepad = true;
                    untrusted_ |= bit;
                }
                const char* name = glfwGetJoystickName(j);
                const char* guid = glfwGetJoystickGUID(j);
                if (gamepad)
                    std::fprintf(stderr, "[input] controller %d: %s (%s)%s\n", j, glfwGetGamepadName(j),
                                 guid ? guid : "",
                                 guessed ? ", guessed layout: if it is wrong, add its SDL_GameControllerDB line to "
                                           "gamecontrollerdb.txt next to drakan_input.ini"
                                         : "");
                else
                    std::fprintf(stderr,
                                 "[input] controller %d: '%s' (GUID %s) has no gamepad mapping or likely layout and is "
                                 "ignored; add its "
                                 "SDL_GameControllerDB line to gamecontrollerdb.txt next to drakan_input.ini\n",
                                 j, name ? name : "?", guid ? guid : "?");
            }
            GLFWgamepadstate raw{};
            if (!gamepad || !glfwGetGamepadState(j, &raw))
                continue;
            const GamepadState state = fromGlfw(raw);
            if (state.buttons)
                untrusted_ &= ~bit;
            if (untrusted_ & bit)
                continue; // a guessed one may rest off centre: it counts after its first button press
            PadCandidate c{static_cast<unsigned>(j) + 1, state};
            applyRadialDeadzone(state.lx, state.ly, kIdleStick, &c.state.lx, &c.state.ly);
            applyRadialDeadzone(state.rx, state.ry, kIdleStick, &c.state.rx, &c.state.ry);
            pads.push_back(c);
            states.push_back(state);
        }
        const bool connected = !pads.empty();
        const size_t chosen = connected ? choosePad(pads, static_cast<unsigned>(usedPad_ + 1)) : 0;
        const int used = connected ? static_cast<int>(pads[chosen].source) - 1 : -1;
        if (used != usedPad_) { // its button icons
            usedPad_ = used;
            setActiveController(connected ? controllerInfo(used) : ControllerInfo{});
        }
        double cx = 0, cy = 0;
        glfwGetCursorPos(window_, &cx, &cy);
        int w = 0, h = 0;
        glfwGetWindowSize(window_, &w, &h);
        std::lock_guard<std::mutex> lock(m_);
        focused_ = focused;
        pad_ = connected ? states[chosen] : GamepadState{};
        cursorX_ = static_cast<int>(cx);
        cursorY_ = static_cast<int>(cy);
        clientW_ = w;
        clientH_ = h;
    }

private:
    static void onKey(GLFWwindow* w, int key, int scancode, int action, int mods) {
        if (GlfwHostInput* s = g_active) {
            if (const int dik = drakan_keys::dikFromGlfw(key); dik && action != GLFW_REPEAT)
                s->acc_->onKey(dik, action == GLFW_PRESS);
            if (s->prevKey_)
                s->prevKey_(w, key, scancode, action, mods);
        }
    }
    static void onButton(GLFWwindow* w, int button, int action, int mods) {
        if (GlfwHostInput* s = g_active) {
            const uint8_t bit = button == GLFW_MOUSE_BUTTON_LEFT     ? MBTN_LEFT
                                : button == GLFW_MOUSE_BUTTON_RIGHT  ? MBTN_RIGHT
                                : button == GLFW_MOUSE_BUTTON_MIDDLE ? MBTN_MIDDLE
                                : button == GLFW_MOUSE_BUTTON_4      ? MBTN_X1
                                : button == GLFW_MOUSE_BUTTON_5      ? MBTN_X2
                                                                     : 0;
            if (bit)
                s->acc_->onMouseButton(bit, action == GLFW_PRESS);
            if (s->prevButton_)
                s->prevButton_(w, button, action, mods);
        }
    }
    static void onCursor(GLFWwindow* w, double x, double y) {
        if (GlfwHostInput* s = g_active) {
            if (s->haveLast_) {
                // Whole counts; the fraction carries over (raw motion is integral, scaled desktops are not).
                s->restX_ += x - s->lastX_;
                s->restY_ += y - s->lastY_;
                const int dx = static_cast<int>(s->restX_), dy = static_cast<int>(s->restY_);
                s->restX_ -= dx;
                s->restY_ -= dy;
                if (dx || dy)
                    s->acc_->onMouseMove(dx, dy);
            }
            s->lastX_ = x;
            s->lastY_ = y;
            s->haveLast_ = true;
            if (s->prevCursor_)
                s->prevCursor_(w, x, y);
        }
    }
    static void onScroll(GLFWwindow* w, double dx, double dy) {
        if (GlfwHostInput* s = g_active) {
            s->restWheel_ += dy;
            const int notches = static_cast<int>(s->restWheel_);
            s->restWheel_ -= notches;
            if (notches)
                s->acc_->onWheel(notches);
            if (s->prevScroll_)
                s->prevScroll_(w, dx, dy);
        }
    }

    GLFWwindow* window_ = nullptr;
    InputAccumulator* acc_ = nullptr;
    GLFWkeyfun prevKey_ = nullptr;
    GLFWmousebuttonfun prevButton_ = nullptr;
    GLFWcursorposfun prevCursor_ = nullptr;
    GLFWscrollfun prevScroll_ = nullptr;
    std::atomic<bool> wantCapture_{false}, wantMenuHidden_{false};
    bool appliedCapture_ = false, appliedMenuHidden_ = false;
    // window thread only
    static constexpr float kIdleStick = 0.25f; // only for choosing between pads
    unsigned reported_ = 0;                    // joystick slots whose connection has been logged
    unsigned untrusted_ = 0;                   // slots with a guessed layout and no button press yet
    bool haveLast_ = false;
    double lastX_ = 0, lastY_ = 0, restX_ = 0, restY_ = 0, restWheel_ = 0;
    // snapshot for poll()
    mutable std::mutex m_;
    bool focused_ = false;
    GamepadState pad_; // without a dead zone
    int usedPad_ = -1; // the joystick slot pad_ comes from
    int cursorX_ = 0, cursorY_ = 0, clientW_ = 0, clientH_ = 0;
};

std::unique_ptr<HostInputBackend> create() {
    return std::make_unique<GlfwHostInput>();
}
} // namespace

void install() {
    setHostInputBackendFactory(&create);
}

void findController() {
    loadGamepadMappings();
    for (int j = GLFW_JOYSTICK_1; j <= GLFW_JOYSTICK_LAST; ++j)
        if (glfwJoystickPresent(j) && glfwJoystickIsGamepad(j)) {
            setActiveController(controllerInfo(j));
            return;
        }
}

void mainThreadTick() {
    if (g_active)
        g_active->tick();
}
} // namespace drakan_input_glfw
