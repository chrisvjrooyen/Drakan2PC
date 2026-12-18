#include "input/HostInput.h"
#include "input/ControllerIcons.h"
#include "input/ThreadBoost.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <xinput.h>
#include "DirectInputPads.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cmath>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace drakan_input {

namespace {
using PFN_XInputGetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
// xinput1_4 ordinal 108 (undocumented, SDL uses it too): the capabilities with the pad's USB ids.
struct XInputCapabilitiesEx {
    XINPUT_CAPABILITIES base;
    WORD vendor, product, version, unused;
    DWORD unused2;
};
using PFN_XInputGetCapabilitiesEx = DWORD(WINAPI*)(DWORD, DWORD, DWORD, XInputCapabilitiesEx*);

struct XInput {
    HMODULE library = nullptr;
    PFN_XInputGetState getState = nullptr;
    PFN_XInputGetCapabilitiesEx getCapabilitiesEx = nullptr;
    XInput() {
        for (const std::wstring_view name : {L"xinput1_4.dll", L"xinput9_1_0.dll", L"xinput1_3.dll"}) {
            library = LoadLibraryW(name.data());
            if (library) {
                getState = reinterpret_cast<PFN_XInputGetState>(GetProcAddress(library, "XInputGetState"));
                if (getState) {
                    if (name == L"xinput1_4.dll")
                        getCapabilitiesEx = reinterpret_cast<PFN_XInputGetCapabilitiesEx>(
                            GetProcAddress(library, MAKEINTRESOURCEA(108)));
                    break;
                }
                FreeLibrary(library);
                library = nullptr;
            }
        }
    }
    ~XInput() {
        if (library)
            FreeLibrary(library);
    }
};
const XInput& xinputLibrary() {
    static const XInput xinput;
    return xinput;
}

ControllerInfo xinputInfo(DWORD slot) {
    ControllerInfo info{true, 0, 0, "Xbox controller"};
    XInputCapabilitiesEx caps{};
    const XInput& xinput = xinputLibrary();
    if (xinput.getCapabilitiesEx && xinput.getCapabilitiesEx(1, slot, 0, &caps) == ERROR_SUCCESS) {
        info.vendor = caps.vendor;
        info.product = caps.product;
    }
    return info;
}

// Cursor hiding for windows owned by another thread (GLFW / D3D child): subclass WM_SETCURSOR.
std::atomic<bool> g_cursorHidden{false};
std::atomic<bool> g_menuCursorHidden{false};
std::mutex g_subM;
std::unordered_map<HWND, WNDPROC> g_orig;

LRESULT CALLBACK subProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    WNDPROC orig = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_subM);
        auto it = g_orig.find(h);
        if (it != g_orig.end())
            orig = it->second;
    }
    if (msg == WM_SETCURSOR && (g_cursorHidden || g_menuCursorHidden) && LOWORD(l) == HTCLIENT) {
        SetCursor(nullptr);
        return TRUE;
    }
    return orig ? CallWindowProcW(orig, h, msg, w, l) : DefWindowProcW(h, msg, w, l);
}

void subclassOne(HWND h) {
    std::lock_guard<std::mutex> lock(g_subM);
    if (g_orig.count(h))
        return;
    WNDPROC old = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&subProc)));
    if (old)
        g_orig[h] = old;
}
BOOL CALLBACK subChild(HWND h, LPARAM) {
    subclassOne(h);
    return TRUE;
}
} // namespace

std::string exeDirectory() {
    // Wide API + UTF-8 result, whatever the ANSI code page. The buffer grows until the whole path fits (long paths
    // exceed MAX_PATH): GetModuleFileNameW truncates silently and returns the buffer size when it is too small.
    std::wstring w(MAX_PATH, L'\0');
    DWORD n = 0;
    while (true) {
        n = GetModuleFileNameW(nullptr, w.data(), static_cast<DWORD>(w.size()));
        if (n == 0)
            return "";
        if (n < w.size())
            break;
        if (w.size() >= 32768) // the longest path Windows has
            return "";
        w.resize(w.size() * 2);
    }
    w.resize(n);
    size_t pos = w.find_last_of(L"/\\");
    if (pos == std::wstring::npos)
        return "";
    w.resize(pos + 1);
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(len), 'X');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

struct HostInput::Impl {
    InputAccumulator* acc = nullptr;
    HWND hwnd = nullptr;   // window supplied by the owner (may be null)
    HWND ownWnd = nullptr; // hidden message window when hwnd is null
    HWND capWnd = nullptr; // window to clip / hide the cursor for (may be null: foreground window of the process)
    std::thread thr;
    // Sink thread handshake: 0 starting, 1 window ready, -1 window creation failed (the thread has exited).
    std::atomic<int> sinkState{0};
    std::atomic<bool> stop{false};
    std::atomic<DWORD> sinkThreadId{0};
    std::atomic<bool> captured{false};
    bool wasFocused = true;
    bool sink = false;
    int wheelRemainder = 0;
    bool cursorHidden = false;
    std::vector<BYTE> rawBuf;

    bool processFocus() const {
        HWND fg = GetForegroundWindow();
        if (!fg)
            return false;
        if (hwnd)
            return fg == hwnd || GetAncestor(fg, GA_ROOT) == GetAncestor(hwnd, GA_ROOT);
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        return pid == GetCurrentProcessId();
    }
    HWND target() const { return hwnd ? hwnd : capWnd ? capWnd : (processFocus() ? GetForegroundWindow() : nullptr); }

    void onRaw(HRAWINPUT h) {
        UINT size = 0;
        if (GetRawInputData(h, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) != 0 || size == 0)
            return;
        if (rawBuf.size() < size)
            rawBuf.resize(size);
        if (GetRawInputData(h, RID_INPUT, rawBuf.data(), &size, sizeof(RAWINPUTHEADER)) != size)
            return;
        const RAWINPUT* ri = reinterpret_cast<const RAWINPUT*>(rawBuf.data());
        if (sink && !processFocus())
            return; // background sink: ignore other apps' input
        if (ri->header.dwType == RIM_TYPEMOUSE) {
            const RAWMOUSE& m = ri->data.mouse;
            if (!(m.usFlags & MOUSE_MOVE_ABSOLUTE) && (m.lLastX || m.lLastY))
                acc->onMouseMove(m.lLastX, m.lLastY);
            USHORT f = m.usButtonFlags;
            if (f & RI_MOUSE_LEFT_BUTTON_DOWN)
                acc->onMouseButton(MBTN_LEFT, true);
            if (f & RI_MOUSE_LEFT_BUTTON_UP)
                acc->onMouseButton(MBTN_LEFT, false);
            if (f & RI_MOUSE_RIGHT_BUTTON_DOWN)
                acc->onMouseButton(MBTN_RIGHT, true);
            if (f & RI_MOUSE_RIGHT_BUTTON_UP)
                acc->onMouseButton(MBTN_RIGHT, false);
            if (f & RI_MOUSE_MIDDLE_BUTTON_DOWN)
                acc->onMouseButton(MBTN_MIDDLE, true);
            if (f & RI_MOUSE_MIDDLE_BUTTON_UP)
                acc->onMouseButton(MBTN_MIDDLE, false);
            if (f & RI_MOUSE_BUTTON_4_DOWN)
                acc->onMouseButton(MBTN_X1, true);
            if (f & RI_MOUSE_BUTTON_4_UP)
                acc->onMouseButton(MBTN_X1, false);
            if (f & RI_MOUSE_BUTTON_5_DOWN)
                acc->onMouseButton(MBTN_X2, true);
            if (f & RI_MOUSE_BUTTON_5_UP)
                acc->onMouseButton(MBTN_X2, false);
            if (f & RI_MOUSE_WHEEL) {
                wheelRemainder += static_cast<SHORT>(m.usButtonData);
                int n = wheelRemainder / WHEEL_DELTA;
                wheelRemainder -= n * WHEEL_DELTA;
                if (n)
                    acc->onWheel(n);
            }
        } else if (ri->header.dwType == RIM_TYPEKEYBOARD) {
            const RAWKEYBOARD& k = ri->data.keyboard;
            if (k.MakeCode == 0 || k.MakeCode == 0xFF)
                return; // fake / overrun keys
            bool e0 = (k.Flags & RI_KEY_E0) != 0;
            if (e0 && (k.MakeCode == 0x2A || k.MakeCode == 0x36))
                return; // fake shift sent with some E0 keys
            int dik = (k.MakeCode & 0x7F) | (e0 ? 0x80 : 0);
            acc->onKey(dik, !(k.Flags & RI_KEY_BREAK));
        }
    }

    void registerDevices(HWND target, DWORD flags) {
        RAWINPUTDEVICE d[2] = {};
        d[0].usUsagePage = 0x01;
        d[0].usUsage = 0x02;
        d[0].dwFlags = flags;
        d[0].hwndTarget = target; // mouse
        d[1].usUsagePage = 0x01;
        d[1].usUsage = 0x06;
        d[1].dwFlags = flags;
        d[1].hwndTarget = target; // keyboard
        RegisterRawInputDevices(d, 2, sizeof(RAWINPUTDEVICE));
    }

    static LRESULT CALLBACK ownProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (msg == WM_INPUT && self)
            self->onRaw(reinterpret_cast<HRAWINPUT>(l));
        return DefWindowProcW(h, msg, w, l);
    }

    void ownThread() {
        boostThread(ThreadRole::Input);
        WNDCLASSW wc = {};
        wc.lpfnWndProc = &Impl::ownProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"DrakanInputSink";
        RegisterClassW(&wc);
        ownWnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
        if (!ownWnd) {
            sinkState = -1; // nothing would ever post to this thread: exit instead of blocking in GetMessageW
            return;
        }
        SetWindowLongPtrW(ownWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        registerDevices(ownWnd, RIDEV_INPUTSINK);
        // Make sure the thread has a message queue before shutdown() may PostThreadMessageW to it. `stop` is checked
        // after this, so a quit posted before the queue existed is still seen.
        MSG msg;
        PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        sinkThreadId = GetCurrentThreadId();
        sinkState = 1;
        while (!stop && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (ownWnd)
            DestroyWindow(ownWnd);
        ownWnd = nullptr;
    }
};

HostInput::HostInput() : p_(std::make_unique<Impl>()) {}
HostInput::~HostInput() {
    shutdown();
}

bool HostInput::init(void* hwnd, InputAccumulator* acc) {
    p_->acc = acc;
    p_->hwnd = static_cast<HWND>(hwnd);
    if (p_->hwnd) {
        p_->registerDevices(p_->hwnd, 0);
    } else {
        p_->sink = true;
        p_->thr = std::thread([this] { p_->ownThread(); });
        for (int i = 0; i < 200 && p_->sinkState == 0; ++i)
            Sleep(5);
        if (p_->sinkState != 1)
            return false; // failed (the thread has exited) or still starting: shutdown() stops and joins it
    }
    return true;
}

void HostInput::shutdown() {
    if (!p_)
        return;
    setCapture(false);
    if (p_->thr.joinable()) {
        // WM_QUIT goes to the thread, not the window: the window may not exist (creation failed or still starting).
        p_->stop = true;
        if (const DWORD id = p_->sinkThreadId)
            PostThreadMessageW(id, WM_QUIT, 0, 0);
        p_->thr.join();
        p_->stop = false;
        p_->sinkState = 0;
        p_->sinkThreadId = 0;
    }
}

bool HostInput::handleMessage(void*, unsigned msg, uintptr_t wParam, intptr_t lParam, intptr_t* result) {
    switch (msg) {
        case WM_INPUT:
            p_->onRaw(reinterpret_cast<HRAWINPUT>(lParam));
            return false;
        case WM_KILLFOCUS:
        case WM_CAPTURECHANGED:
            p_->acc->releaseAll();
            return false;
        case WM_ACTIVATEAPP:
            if (!wParam)
                p_->acc->releaseAll();
            return false;
        case WM_SETCURSOR:
            if (p_->captured && LOWORD(lParam) == HTCLIENT) {
                SetCursor(nullptr);
                if (result)
                    *result = TRUE;
                return true;
            }
            return false;
        default:
            return false;
    }
}

static GamepadState pollXInputGamepad(float deadzone, bool preferActive, DWORD* usedSlot) {
    const XInput& xinput = xinputLibrary();
    if (!xinput.getState)
        return {};

    // Empty slots are slow to probe. The connected pad is read every frame, and empty slots are retried once a second.
    thread_local DWORD preferredSlot = 0;
    thread_local ULONGLONG retryAt[XUSER_MAX_COUNT] = {};
    const ULONGLONG now = GetTickCount64();
    XINPUT_STATE state{};
    GamepadState idle;
    for (DWORD offset = 0; offset < XUSER_MAX_COUNT; ++offset) {
        const DWORD slot = (preferredSlot + offset) % XUSER_MAX_COUNT;
        if (now < retryAt[slot])
            continue;
        if (xinput.getState(slot, &state) != ERROR_SUCCESS) {
            retryAt[slot] = now + 1000;
            continue;
        }
        retryAt[slot] = 0;
        const XINPUT_GAMEPAD& pad = state.Gamepad;
        GamepadState g;
        g.connected = true;
        const auto map = [&](WORD button, uint16_t bit) {
            if (pad.wButtons & button)
                g.buttons |= bit;
        };
        map(XINPUT_GAMEPAD_A, Pad::CROSS);
        map(XINPUT_GAMEPAD_B, Pad::CIRCLE);
        map(XINPUT_GAMEPAD_X, Pad::SQUARE);
        map(XINPUT_GAMEPAD_Y, Pad::TRIANGLE);
        map(XINPUT_GAMEPAD_LEFT_SHOULDER, Pad::L1);
        map(XINPUT_GAMEPAD_RIGHT_SHOULDER, Pad::R1);
        map(XINPUT_GAMEPAD_BACK, Pad::SELECT);
        map(XINPUT_GAMEPAD_START, Pad::START);
        map(XINPUT_GAMEPAD_LEFT_THUMB, Pad::L3);
        map(XINPUT_GAMEPAD_RIGHT_THUMB, Pad::R3);
        map(XINPUT_GAMEPAD_DPAD_UP, Pad::UP);
        map(XINPUT_GAMEPAD_DPAD_DOWN, Pad::DOWN);
        map(XINPUT_GAMEPAD_DPAD_LEFT, Pad::LEFT);
        map(XINPUT_GAMEPAD_DPAD_RIGHT, Pad::RIGHT);
        if (pad.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD)
            g.buttons |= Pad::L2;
        if (pad.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD)
            g.buttons |= Pad::R2;
        applyRadialDeadzone(pad.sThumbLX / 32767.0f, pad.sThumbLY / 32767.0f, deadzone, &g.lx, &g.ly);
        applyRadialDeadzone(pad.sThumbRX / 32767.0f, pad.sThumbRY / 32767.0f, deadzone, &g.rx, &g.ry);
        if (!preferActive || g.buttons || g.lx || g.ly || g.rx || g.ry) {
            preferredSlot = slot;
            *usedSlot = slot;
            return g;
        }
        if (!idle.connected) {
            idle = g;
            *usedSlot = slot;
        }
    }
    return idle;
}

GamepadState pollHostGamepad(float deadzone, bool preferActive, unsigned waitMs) {
    struct Candidate {
        unsigned source; // 1 + XInput slot, or kDirectInput + the pad's id
        GamepadState state;
        const ControllerInfo* info; // nullptr: XInput, asked for when the pad is chosen
    };
    constexpr unsigned kDirectInput = 0x100;
    thread_local unsigned current = 0;

    const std::vector<DirectInputPad> others = directInputPads(waitMs);
    std::vector<Candidate> pads;
    DWORD slot = 0;
    if (const GamepadState x = pollXInputGamepad(deadzone, preferActive, &slot); x.connected)
        pads.push_back({1 + slot, x, nullptr});
    for (const DirectInputPad& p : others) {
        if (!p.trusted)
            continue;
        GamepadState g = p.state;
        applyRadialDeadzone(g.lx, g.ly, deadzone, &g.lx, &g.ly);
        applyRadialDeadzone(g.rx, g.ry, deadzone, &g.rx, &g.ry);
        pads.push_back({kDirectInput + p.id, g, &p.info});
    }
    if (pads.empty()) {
        if (current)
            setActiveController({});
        current = 0;
        return {};
    }
    const auto inUse = [](const GamepadState& g) { return g.buttons || g.lx || g.ly || g.rx || g.ry; };
    const auto find = [&](auto&& wanted) { return std::find_if(pads.begin(), pads.end(), wanted); };
    auto chosen = find([&](const Candidate& c) { return c.source == current; });
    if (chosen == pads.end() || !inUse(chosen->state)) {
        if (const auto active = find([&](const Candidate& c) { return inUse(c.state); }); active != pads.end())
            chosen = active;
        else if (chosen == pads.end())
            chosen = pads.begin();
    } else if (!chosen->state.buttons) { // only a stick: a button press elsewhere wins
        if (const auto pressed = find([](const Candidate& c) { return c.state.buttons != 0; }); pressed != pads.end())
            chosen = pressed;
    }
    if (chosen->source != current) {
        current = chosen->source;
        setActiveController(chosen->info ? *chosen->info : xinputInfo(current - 1));
    }
    return chosen->state;
}

void HostInput::poll(FrameInput& in, bool gamepadEnabled, float dz) {
    bool foc = p_->processFocus();
    if (p_->wasFocused && !foc)
        p_->acc->releaseAll();
    p_->wasFocused = foc;
    in.focused = foc;
    in.clientW = in.clientH = 0;
    if (HWND t = p_->target()) {
        POINT pt;
        RECT rc;
        if (GetCursorPos(&pt) && ScreenToClient(t, &pt) && GetClientRect(t, &rc)) {
            in.cursorX = pt.x;
            in.cursorY = pt.y;
            in.clientW = rc.right - rc.left;
            in.clientH = rc.bottom - rc.top;
        }
    }
    in.gamepad = gamepadEnabled ? pollHostGamepad(dz) : GamepadState{};
}

void HostInput::setCapture(bool want) {
    if (want) {
        if (HWND t = p_->target()) {
            RECT rc;
            POINT tl{0, 0};
            if (GetClientRect(t, &rc) && ClientToScreen(t, &tl)) {
                RECT clip{tl.x, tl.y, tl.x + rc.right, tl.y + rc.bottom};
                ClipCursor(&clip);
            }
        }
        if (!p_->cursorHidden) {
            g_cursorHidden = true;
            p_->cursorHidden = true;
        }
    } else {
        if (p_->captured)
            ClipCursor(nullptr);
        if (p_->cursorHidden) {
            g_cursorHidden = false;
            p_->cursorHidden = false;
        }
    }
    p_->captured = want;
}

bool HostInput::captured() const {
    return p_->captured;
}

void HostInput::setMenuCursorHidden(bool hidden) {
    g_menuCursorHidden = hidden;
}

void HostInput::setCaptureWindow(void* hwnd) {
    p_->capWnd = static_cast<HWND>(hwnd);
    if (p_->capWnd) {
        subclassOne(p_->capWnd);
        EnumChildWindows(p_->capWnd, &subChild, 0);
    }
}

bool screenshotWindowBmp(void* hwndv, const char* path) {
    HWND hwnd = static_cast<HWND>(hwndv);
    RECT rc;
    POINT tl{0, 0};
    if (!hwnd || !GetClientRect(hwnd, &rc) || !ClientToScreen(hwnd, &tl))
        return false;
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0)
        return false;
    HDC scr = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(scr);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = h; // bottom-up
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (bmp && bits) {
        HGDIOBJ old = SelectObject(mem, bmp);
        ok = BitBlt(mem, 0, 0, w, h, scr, tl.x, tl.y, SRCCOPY | CAPTUREBLT) != 0;
        SelectObject(mem, old);
        if (ok) {
            size_t stride = (static_cast<size_t>(w) * 3 + 3) & ~static_cast<size_t>(3);
            BITMAPFILEHEADER fh = {};
            fh.bfType = 0x4D42;
            fh.bfOffBits = sizeof(fh) + sizeof(BITMAPINFOHEADER);
            fh.bfSize = static_cast<DWORD>(fh.bfOffBits + stride * h);
            FILE* f = std::fopen(path, "wb");
            if (f) {
                std::fwrite(&fh, sizeof fh, 1, f);
                std::fwrite(&bi.bmiHeader, sizeof(BITMAPINFOHEADER), 1, f);
                std::fwrite(bits, stride * h, 1, f);
                std::fclose(f);
            } else
                ok = false;
        }
    }
    if (bmp)
        DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, scr);
    return ok;
}

bool windowClientSize(void* hwndv, int* width, int* height) {
    RECT rc{};
    if (!hwndv || !width || !height || !GetClientRect(static_cast<HWND>(hwndv), &rc) || rc.right <= rc.left ||
        rc.bottom <= rc.top)
        return false;
    *width = rc.right - rc.left;
    *height = rc.bottom - rc.top;
    return true;
}

void makeWindowTopmost(void* hwndv) {
    HWND hwnd = static_cast<HWND>(hwndv);
    if (hwnd)
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

} // namespace drakan_input

#else // other platforms: the installed HostInputBackend

namespace drakan_input {
namespace {
std::unique_ptr<HostInputBackend> (*g_factory)() = nullptr;
}
void setHostInputBackendFactory(std::unique_ptr<HostInputBackend> (*factory)()) {
    g_factory = factory;
}
struct HostInput::Impl {
    std::unique_ptr<HostInputBackend> backend;
    bool cap = false;
};
std::string exeDirectory() {
    return "";
}
bool windowClientSize(void*, int*, int*) {
    return false;
}
bool screenshotWindowBmp(void*, const char*) {
    return false;
}
void makeWindowTopmost(void*) {}
HostInput::HostInput() : p_(std::make_unique<Impl>()) {}
HostInput::~HostInput() = default;
bool HostInput::init(void* window, InputAccumulator* acc) {
    p_->backend = g_factory ? g_factory() : nullptr;
    if (p_->backend && !p_->backend->init(window, acc))
        p_->backend.reset();
    return p_->backend != nullptr;
}
void HostInput::shutdown() {
    if (p_->backend)
        p_->backend->shutdown();
    p_->backend.reset();
}
bool HostInput::handleMessage(void*, unsigned, uintptr_t, intptr_t, intptr_t*) {
    return false;
}
void HostInput::poll(FrameInput& in, bool gamepadEnabled, float deadzone) {
    if (p_->backend)
        p_->backend->poll(in, gamepadEnabled, deadzone);
}
void HostInput::setCapture(bool c) {
    p_->cap = c;
    if (p_->backend)
        p_->backend->setCapture(c);
}
void HostInput::setCaptureWindow(void*) {}
void HostInput::setMenuCursorHidden(bool hidden) {
    if (p_->backend)
        p_->backend->setMenuCursorHidden(hidden);
}
bool HostInput::captured() const {
    return p_->backend ? p_->backend->captured() : p_->cap;
}
} // namespace drakan_input

#endif

namespace drakan_input {
float applyRadialDeadzone(float x, float y, float dz, float* ox, float* oy) {
    const float m = std::sqrt(x * x + y * y);
    if (m <= dz) {
        *ox = *oy = 0;
        return 0;
    }
    const float s = std::min(1.0f, (m - dz) / (1.0f - dz)) / m;
    *ox = x * s;
    *oy = y * s;
    return m;
}
} // namespace drakan_input
