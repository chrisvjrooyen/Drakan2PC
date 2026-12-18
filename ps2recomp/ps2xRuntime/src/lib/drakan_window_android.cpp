#include "drakan_window.h"
#include "drakan_android_touch.h"
#include "drakan_portable_camera.h"
#include "input/ControllerIcons.h"
#include "input/FrameInput.h"

#include <android_native_app_glue.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>

extern "C" android_app* GetAndroidApp();

namespace drakan_win {
namespace {
using namespace drakan_input;
std::atomic<bool> g_close{false};
android_app* g_app = nullptr;
ANativeWindow* g_window = nullptr;
bool g_focused = false;
bool g_paused = true;
bool (*g_surfaceChanged)(void*, void*, int, int) = nullptr;
void* g_surfaceContext = nullptr;
GamepadState g_pad;
uint16_t g_keys = 0;
uint16_t g_hat = 0;
int32_t g_controller = -1;
bool g_driverAxes = false; // the right stick is RX / RY and the triggers Z / RZ
std::chrono::steady_clock::time_point g_controllerCheck;

struct JavaPad {
    bool present = false, driverAxes = false;
    ControllerInfo info;
};

// android.view.InputDevice: the NDK has no call for a pad's name and ids. Window thread.
JavaPad javaPad(int32_t id) {
    JavaPad pad;
    JavaVM* vm = g_app->activity->vm;
    JNIEnv* env = nullptr;
    const bool attach = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attach && vm->AttachCurrentThread(&env, nullptr) != JNI_OK)
        return pad;
    if (env && env->PushLocalFrame(16) == JNI_OK) {
        const jclass type = env->FindClass("android/view/InputDevice");
        const jmethodID get = env->GetStaticMethodID(type, "getDevice", "(I)Landroid/view/InputDevice;");
        if (const jobject device = env->CallStaticObjectMethod(type, get, id)) {
            pad.present = pad.info.connected = true;
            const auto number = [&](const char* method) {
                return static_cast<uint16_t>(env->CallIntMethod(device, env->GetMethodID(type, method, "()I")));
            };
            pad.info.vendor = number("getVendorId");
            pad.info.product = number("getProductId");
            const auto name = static_cast<jstring>(
                env->CallObjectMethod(device, env->GetMethodID(type, "getName", "()Ljava/lang/String;")));
            if (const char* text = name ? env->GetStringUTFChars(name, nullptr) : nullptr) {
                pad.info.name = text;
                env->ReleaseStringUTFChars(name, text);
            }
            const jmethodID range =
                env->GetMethodID(type, "getMotionRange", "(I)Landroid/view/InputDevice$MotionRange;");
            const auto has = [&](int axis) { return env->CallObjectMethod(device, range, axis) != nullptr; };
            // Without a key layout of its own, a pad served by a Linux driver (PlayStation, Xbox) shows that driver's
            // axes. Every other pad has the right stick on Z / RZ, as Android asks for.
            pad.driverAxes = has(AMOTION_EVENT_AXIS_RX) && has(AMOTION_EVENT_AXIS_RY) &&
                             !has(AMOTION_EVENT_AXIS_LTRIGGER) && !has(AMOTION_EVENT_AXIS_BRAKE) &&
                             !has(AMOTION_EVENT_AXIS_GAS);
        }
        if (env->ExceptionCheck())
            env->ExceptionClear();
        env->PopLocalFrame(nullptr);
    }
    if (attach)
        vm->DetachCurrentThread();
    return pad;
}

void dropController() {
    g_controller = -1;
    g_pad = {};
    g_keys = g_hat = 0;
}

// A pad that was switched off or is out of range sends nothing: it is asked for once a second, so no button stays held.
void checkController() {
    const auto now = std::chrono::steady_clock::now();
    if (g_controller < 0 || now < g_controllerCheck)
        return;
    g_controllerCheck = now + std::chrono::seconds(1);
    if (!javaPad(g_controller).present) {
        dropController();
        setActiveController({});
    }
}

void command(android_app* app, int32_t cmd) {
    switch (cmd) {
        case APP_CMD_WINDOW_RESIZED:
            if (!g_window || app->window != g_window)
                break;
            [[fallthrough]];
        case APP_CMD_INIT_WINDOW:
            g_window = app->window;
            if (g_surfaceChanged && g_window &&
                !g_surfaceChanged(g_surfaceContext, g_window, ANativeWindow_getWidth(g_window),
                                  ANativeWindow_getHeight(g_window)))
                requestClose();
            break;
        case APP_CMD_TERM_WINDOW:
            if (g_surfaceChanged)
                g_surfaceChanged(g_surfaceContext, nullptr, 0, 0);
            g_window = nullptr;
            break;
        case APP_CMD_GAINED_FOCUS:
            g_focused = true;
            break;
        case APP_CMD_LOST_FOCUS:
            g_focused = false;
            dropController();
            break;
        case APP_CMD_RESUME:
            g_paused = false;
            break;
        case APP_CMD_PAUSE:
            g_paused = true;
            break;
        case APP_CMD_DESTROY:
            g_close.store(true);
            break;
        default:
            break;
    }
}

uint16_t padButton(int key) {
    switch (key) {
        case AKEYCODE_BUTTON_A:
            return Pad::CROSS;
        case AKEYCODE_BUTTON_B:
            return Pad::CIRCLE;
        case AKEYCODE_BUTTON_X:
            return Pad::SQUARE;
        case AKEYCODE_BUTTON_Y:
            return Pad::TRIANGLE;
        case AKEYCODE_BUTTON_L1:
            return Pad::L1;
        case AKEYCODE_BUTTON_R1:
            return Pad::R1;
        case AKEYCODE_BUTTON_L2:
            return Pad::L2;
        case AKEYCODE_BUTTON_R2:
            return Pad::R2;
        case AKEYCODE_BUTTON_THUMBL:
            return Pad::L3;
        case AKEYCODE_BUTTON_THUMBR:
            return Pad::R3;
        case AKEYCODE_BUTTON_START:
            return Pad::START;
        case AKEYCODE_BUTTON_SELECT:
            return Pad::SELECT;
        case AKEYCODE_DPAD_UP:
            return Pad::UP;
        case AKEYCODE_DPAD_DOWN:
            return Pad::DOWN;
        case AKEYCODE_DPAD_LEFT:
            return Pad::LEFT;
        case AKEYCODE_DPAD_RIGHT:
            return Pad::RIGHT;
        // A pad Android has no layout for: numbered buttons, most often in the PlayStation order.
        case AKEYCODE_BUTTON_1:
            return Pad::SQUARE;
        case AKEYCODE_BUTTON_2:
            return Pad::CROSS;
        case AKEYCODE_BUTTON_3:
            return Pad::CIRCLE;
        case AKEYCODE_BUTTON_4:
            return Pad::TRIANGLE;
        case AKEYCODE_BUTTON_5:
            return Pad::L1;
        case AKEYCODE_BUTTON_6:
            return Pad::R1;
        case AKEYCODE_BUTTON_7:
            return Pad::L2;
        case AKEYCODE_BUTTON_8:
            return Pad::R2;
        case AKEYCODE_BUTTON_9:
            return Pad::SELECT;
        case AKEYCODE_BUTTON_10:
            return Pad::START;
        case AKEYCODE_BUTTON_11:
            return Pad::L3;
        case AKEYCODE_BUTTON_12:
            return Pad::R3;
        default:
            return 0;
    }
}

int32_t input(android_app*, AInputEvent* event) {
    const int source = AInputEvent_getSource(event);
    if ((source & AINPUT_SOURCE_GAMEPAD) != AINPUT_SOURCE_GAMEPAD &&
        (source & AINPUT_SOURCE_JOYSTICK) != AINPUT_SOURCE_JOYSTICK &&
        (source & AINPUT_SOURCE_DPAD) != AINPUT_SOURCE_DPAD)
        return 0;
    const int device = AInputEvent_getDeviceId(event);
    if (device != g_controller) {
        dropController();
        g_controller = device;
        JavaPad pad = javaPad(device);
        g_driverAxes = pad.driverAxes;
        std::fprintf(stderr, "[input] controller: %s (%04x:%04x)\n", pad.info.name.c_str(), pad.info.vendor,
                     pad.info.product);
        setActiveController(std::move(pad.info));
    }
    g_pad.connected = true;
    if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_KEY) {
        const uint16_t button = padButton(AKeyEvent_getKeyCode(event));
        if (!button)
            return 0;
        if (AKeyEvent_getAction(event) == AKEY_EVENT_ACTION_DOWN)
            g_keys |= button;
        else
            g_keys &= ~button;
    } else if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_MOTION) {
        const auto axis = [event](int id) { return AMotionEvent_getAxisValue(event, id, 0); };
        const auto stick = [](float value) {
            constexpr float deadZone = 0.15f;
            return std::copysign(std::clamp((std::abs(value) - deadZone) / (1.0f - deadZone), 0.0f, 1.0f), value);
        };
        g_pad.lx = stick(axis(AMOTION_EVENT_AXIS_X));
        g_pad.ly = -stick(axis(AMOTION_EVENT_AXIS_Y));
        g_pad.rx = stick(axis(g_driverAxes ? AMOTION_EVENT_AXIS_RX : AMOTION_EVENT_AXIS_Z));
        g_pad.ry = -stick(axis(g_driverAxes ? AMOTION_EVENT_AXIS_RY : AMOTION_EVENT_AXIS_RZ));
        // 30 / 255 of the way, as in the other hosts. The driver's trigger axes run -1 .. 1, the named ones 0 .. 1.
        constexpr float kTrigger = 30.0f / 255.0f;
        const auto trigger = [&](int driver, int first, int second) {
            return g_driverAxes ? (axis(driver) + 1.0f) * 0.5f > kTrigger
                                : std::max(axis(first), axis(second)) > kTrigger;
        };
        const float x = axis(AMOTION_EVENT_AXIS_HAT_X), y = axis(AMOTION_EVENT_AXIS_HAT_Y);
        g_hat = (x < -0.5f  ? Pad::LEFT
                 : x > 0.5f ? Pad::RIGHT
                            : 0) |
                (y < -0.5f  ? Pad::UP
                 : y > 0.5f ? Pad::DOWN
                            : 0) |
                (trigger(AMOTION_EVENT_AXIS_Z, AMOTION_EVENT_AXIS_LTRIGGER, AMOTION_EVENT_AXIS_BRAKE) ? Pad::L2 : 0) |
                (trigger(AMOTION_EVENT_AXIS_RZ, AMOTION_EVENT_AXIS_RTRIGGER, AMOTION_EVENT_AXIS_GAS) ? Pad::R2 : 0);
    }
    g_pad.buttons = g_keys | g_hat;
    return 1;
}

bool pollEvent(int timeoutMs) {
    android_poll_source* source = nullptr;
    if (ALooper_pollOnce(timeoutMs, nullptr, nullptr, reinterpret_cast<void**>(&source)) < 0)
        return false;
    if (source)
        source->process(g_app, source);
    return true;
}
} // namespace

bool create(const char*, int, int) {
    g_app = GetAndroidApp();
    g_app->onAppCmd = command;
    g_app->onInputEvent = input;
    while (!g_window && !closeRequested())
        pollEvent(-1);
    if (g_window)
        drakanAndroidInstallTouch(ANativeWindow_getWidth(g_window), ANativeWindow_getHeight(g_window));
    return g_window != nullptr && !closeRequested();
}

void pump() {
    pollEvent(minimized() ? 30 : 0);
    for (int remaining = 63; remaining > 0 && !closeRequested() && pollEvent(0); --remaining) {
    }
    checkController();
    FrameInput frame;
    frame.focused = focused();
    clientSize(frame.clientW, frame.clientH);
    if (frame.focused)
        frame.gamepad = g_pad;
    drakanPortablePublishInput(frame);
}

void show() {}
void destroy() {
    setSurfaceCallback(nullptr, nullptr);
    g_window = nullptr;
    g_app->onAppCmd = nullptr;
    g_app->onInputEvent = nullptr;
}
void* handle() {
    return g_window;
}
bool closeRequested() {
    return g_close.load();
}
void requestClose() {
    g_close.store(true);
}
void notice(const char* title, const char* message) {
    std::fprintf(stderr, "[android] %s: %s\n", title, message);
}
void setModalTick(void (*)(void*), void*) {}
void setHideCursor(bool) {}
void setPosition(int, int) {}
Surface surface() {
    return {Surface::Kind::Android, nullptr, g_window};
}
bool clientSize(int& w, int& h) {
    if (!g_window)
        return false;
    w = ANativeWindow_getWidth(g_window);
    h = ANativeWindow_getHeight(g_window);
    return w > 0 && h > 0;
}
bool minimized() {
    return !g_window || g_paused;
}
bool focused() {
    return g_focused && !minimized();
}
void setFullscreen(bool) {}
bool fullscreen() {
    return true;
}
bool monitorSize(int& w, int& h) {
    return clientSize(w, h);
}
void setClientSize(int, int) {}
double refreshSeconds() {
    return 0;
}
bool keyDown(int) {
    return false;
}
void setSurfaceCallback(bool (*fn)(void*, void*, int, int), void* ctx) {
    g_surfaceChanged = fn;
    g_surfaceContext = ctx;
}
} // namespace drakan_win
