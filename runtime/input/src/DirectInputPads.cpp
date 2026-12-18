#ifdef _WIN32
#include "DirectInputPads.h"
#include "input/ControllerMap.h"
#include "input/ThreadBoost.h"

#define DIRECTINPUT_VERSION 0x0800
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbt.h>
#include <dinput.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "common/Path.h"

namespace drakan_input {
std::string exeDirectory(); // HostInput.cpp

namespace {

constexpr LONG kAxisRange = 32767;
constexpr size_t kMaxPads = 16;      // MsgWaitForMultipleObjects takes at most 63 handles
constexpr DWORD kPolledMs = 4;       // pads whose driver does not signal changes
constexpr ULONGLONG kSettleMs = 250; // one plug event brings several notifications
constexpr GUID kHidInterface = {0x4D1E55B2, 0xF16F, 0x11CF, {0x88, 0xCB, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30}};

std::string utf8(const wchar_t* text) {
    const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1)
        return {};
    std::string out(static_cast<size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), length, nullptr, nullptr);
    out.resize(static_cast<size_t>(length) - 1);
    return out;
}

struct Device {
    unsigned id = 0;
    GUID instance{};
    ControllerInfo info;
    IDirectInputDevice8W* device = nullptr;
    HANDLE event = nullptr;
    bool polled = false, trusted = false, seen = false;
    ControllerMapping mapping;
    PadShape shape;
    std::vector<DWORD> axisOffsets; // DIJOFS_*, sorted: the database's axis numbers
    int sliders = 0;
    RawPadState raw;
    GamepadState state;

    Device() = default;
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;
    ~Device() {
        if (device) {
            device->Unacquire();
            device->SetEventNotification(nullptr);
            device->Release();
        }
        if (event)
            CloseHandle(event);
    }

    static BOOL CALLBACK onObject(const DIDEVICEOBJECTINSTANCEW* object, void* context) {
        Device& d = *static_cast<Device*>(context);
        if (object->dwType & DIDFT_BUTTON)
            d.shape.buttons = std::min(d.shape.buttons + 1, RawPadState::kMaxButtons);
        else if (object->dwType & DIDFT_POV)
            d.shape.hats = std::min(d.shape.hats + 1, RawPadState::kMaxHats);
        else if (object->dwType & DIDFT_AXIS) {
            const GUID& g = object->guidType;
            DWORD offset = 0;
            if (g == GUID_XAxis)
                offset = DIJOFS_X;
            else if (g == GUID_YAxis)
                offset = DIJOFS_Y;
            else if (g == GUID_ZAxis)
                offset = DIJOFS_Z;
            else if (g == GUID_RxAxis)
                offset = DIJOFS_RX;
            else if (g == GUID_RyAxis)
                offset = DIJOFS_RY;
            else if (g == GUID_RzAxis)
                offset = DIJOFS_RZ;
            else if (g == GUID_Slider && d.sliders < 2)
                offset = static_cast<DWORD>(DIJOFS_SLIDER(d.sliders++));
            else
                return DIENUM_CONTINUE;
            DIPROPRANGE range{};
            range.diph = {sizeof range, sizeof range.diph, object->dwType, DIPH_BYID};
            range.lMin = -kAxisRange;
            range.lMax = kAxisRange;
            DIPROPDWORD zone{};
            zone.diph = {sizeof zone, sizeof zone.diph, object->dwType, DIPH_BYID};
            if (FAILED(d.device->SetProperty(DIPROP_RANGE, &range.diph)) ||
                FAILED(d.device->SetProperty(DIPROP_DEADZONE, &zone.diph)))
                return DIENUM_CONTINUE;
            d.axisOffsets.push_back(offset);
        }
        return DIENUM_CONTINUE;
    }

    // False when the device is gone.
    bool update() {
        DIJOYSTATE2 s{};
        device->Poll();
        HRESULT hr = device->GetDeviceState(sizeof s, &s);
        if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED) {
            device->Acquire();
            device->Poll();
            hr = device->GetDeviceState(sizeof s, &s);
        }
        if (FAILED(hr)) {
            state = {};
            return false;
        }
        for (size_t i = 0; i < axisOffsets.size() && i < raw.axis.size(); ++i) {
            const LONG value = *reinterpret_cast<const LONG*>(reinterpret_cast<const char*>(&s) + axisOffsets[i]);
            raw.axis[i] = std::clamp(static_cast<float>(value) / static_cast<float>(kAxisRange), -1.0f, 1.0f);
            if (std::abs(value) > kAxisRange / 64)
                raw.axisSeen.set(i);
        }
        for (int i = 0; i < RawPadState::kMaxButtons; ++i)
            raw.button[static_cast<size_t>(i)] = (s.rgbButtons[i] & 0x80) != 0;
        for (int i = 0; i < RawPadState::kMaxHats; ++i) {
            const DWORD angle = s.rgdwPOV[i]; // hundredths of a degree, clockwise from up; 0xFFFF = centred
            static constexpr uint8_t kDirections[8] = {1, 3, 2, 6, 4, 12, 8, 9};
            raw.hat[static_cast<size_t>(i)] =
                LOWORD(angle) == 0xFFFF || i >= shape.hats ? uint8_t{0} : kDirections[(angle + 2250) % 36000 / 4500];
        }
        state = mapping.apply(raw);
        trusted = trusted || state.buttons != 0;
        return true;
    }
};

class Pads {
public:
    Pads() : thread_([this] { run(); }) {}
    ~Pads() {
        stop_ = true;
        if (const DWORD id = threadId_.load())
            PostThreadMessageW(id, WM_QUIT, 0, 0);
        thread_.join();
    }
    std::vector<DirectInputPad> snapshot(unsigned waitMs) {
        std::unique_lock lock(m_);
        if (!scanned_ && waitMs)
            ready_.wait_for(lock, std::chrono::milliseconds(waitMs), [this] { return scanned_; });
        return pads_;
    }

private:
    static LRESULT CALLBACK windowProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
        if (msg == WM_DEVICECHANGE)
            if (auto* self = reinterpret_cast<Pads*>(GetWindowLongPtrW(h, GWLP_USERDATA)))
                self->rescanAt_ = GetTickCount64() + kSettleMs;
        return DefWindowProcW(h, msg, w, l);
    }

    void run() {
        boostThread(ThreadRole::Input);
        MSG msg;
        PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE); // the queue exists before ~Pads posts to it
        threadId_ = GetCurrentThreadId();
        IDirectInput8W* input = nullptr;
        if (SUCCEEDED(DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W,
                                         reinterpret_cast<void**>(&input), nullptr)))
            serve(*input);
        else {
            std::fprintf(stderr, "[input] DirectInput is not available: only XInput controllers work\n");
            publish(true);
        }
        if (input)
            input->Release();
    }

    void serve(IDirectInput8W& input) {
        input_ = &input;
        loadMappings();
        WNDCLASSW wc{};
        wc.lpfnWndProc = &Pads::windowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"DrakanControllers";
        RegisterClassW(&wc);
        window_ =
            CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
        HDEVNOTIFY notify = nullptr;
        if (window_) {
            SetWindowLongPtrW(window_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
            DEV_BROADCAST_DEVICEINTERFACE_W filter{};
            filter.dbcc_size = sizeof filter;
            filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
            filter.dbcc_classguid = kHidInterface;
            notify = RegisterDeviceNotificationW(window_, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
        }
        scan();
        publish(true);
        while (!stop_) {
            std::vector<HANDLE> events;
            bool polled = false;
            for (const auto& d : devices_) {
                if (d->polled)
                    polled = true;
                else
                    events.push_back(d->event);
            }
            DWORD timeout = polled ? kPolledMs : INFINITE;
            if (rescanAt_) {
                const ULONGLONG now = GetTickCount64();
                timeout = std::min(timeout, rescanAt_ > now ? static_cast<DWORD>(rescanAt_ - now) : DWORD{0});
            }
            MsgWaitForMultipleObjectsEx(static_cast<DWORD>(events.size()), events.data(), timeout, QS_ALLINPUT,
                                        MWMO_INPUTAVAILABLE);
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT)
                    stop_ = true;
                DispatchMessageW(&msg);
            }
            if (rescanAt_ && GetTickCount64() >= rescanAt_) {
                rescanAt_ = 0;
                scan();
            }
            // A pad that stopped answering is dropped here; the notification of its return finds it again.
            std::erase_if(devices_, [](const auto& d) {
                const bool gone = !d->update();
                if (gone)
                    std::fprintf(stderr, "[input] controller disconnected: %s\n", d->info.name.c_str());
                return gone;
            });
            publish(false);
        }
        if (notify)
            UnregisterDeviceNotification(notify);
        devices_.clear(); // before their cooperative-level window goes
        if (window_)
            DestroyWindow(window_);
    }

    // gamecontrollerdb.txt next to the game (or next to DRAKAN_INPUT_INI), in SDL's format, as on Linux.
    void loadMappings() {
        std::filesystem::path file = drakan::common::pathFromUtf8(exeDirectory()) / "gamecontrollerdb.txt";
        if (const char* ini = std::getenv("DRAKAN_INPUT_INI"); ini && *ini)
            file = std::filesystem::path(ini).parent_path() / "gamecontrollerdb.txt";
        if (std::ifstream in(file, std::ios::binary); in) {
            const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            std::fprintf(stderr, "[input] gamecontrollerdb.txt: %d controller mappings\n",
                         database_.addUserMappings(text));
        }
        if (const char* env = std::getenv("SDL_GAMECONTROLLERCONFIG"); env && *env)
            database_.addUserMappings(env);
        if (const char* env = std::getenv("SDL_GAMECONTROLLER_IGNORE_DEVICES"); env)
            ignored_ = env;
    }

    void scan() {
        for (auto& d : devices_)
            d->seen = false;
        input_->EnumDevices(DI8DEVCLASS_GAMECTRL, &Pads::onDevice, this, DIEDFL_ATTACHEDONLY);
        std::erase_if(devices_, [](const auto& d) {
            if (!d->seen)
                std::fprintf(stderr, "[input] controller disconnected: %s\n", d->info.name.c_str());
            return !d->seen;
        });
    }

    static BOOL CALLBACK onDevice(const DIDEVICEINSTANCEW* instance, void* context) {
        static_cast<Pads*>(context)->found(*instance);
        return DIENUM_CONTINUE;
    }

    void found(const DIDEVICEINSTANCEW& instance) {
        for (auto& d : devices_)
            if (d->instance == instance.guidInstance) {
                d->seen = true;
                return;
            }
        if (devices_.size() >= kMaxPads)
            return;
        auto d = std::make_unique<Device>();
        d->instance = instance.guidInstance;
        d->seen = true;
        d->info.connected = true;
        d->info.name = utf8(instance.tszProductName);
        // guidProduct of a HID device: {pppp vvvv-0000-0000-0000-504944564944}, the tail spelling "PIDVID".
        static constexpr unsigned char kPidVid[8] = {0, 0, 'P', 'I', 'D', 'V', 'I', 'D'};
        if (std::equal(std::begin(kPidVid), std::end(kPidVid), instance.guidProduct.Data4)) {
            d->info.vendor = LOWORD(instance.guidProduct.Data1);
            d->info.product = HIWORD(instance.guidProduct.Data1);
        }
        if (controllerIgnored(ignored_, d->info.vendor, d->info.product))
            return; // Steam Input already presents this one as an Xbox pad
        if (FAILED(input_->CreateDevice(instance.guidInstance, &d->device, nullptr)))
            return;
        DIPROPGUIDANDPATH path{};
        path.diph = {sizeof path, sizeof path.diph, 0, DIPH_DEVICE};
        if (SUCCEEDED(d->device->GetProperty(DIPROP_GUIDANDPATH, &path.diph))) {
            std::wstring device = path.wszPath;
            std::transform(device.begin(), device.end(), device.begin(),
                           [](wchar_t c) { return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - 32) : c; });
            if (device.find(L"IG_") != std::wstring::npos)
                return; // an XInput pad: HostInput reads it there
        }
        d->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!d->event || FAILED(d->device->SetCooperativeLevel(window_, DISCL_NONEXCLUSIVE | DISCL_BACKGROUND)) ||
            FAILED(d->device->SetDataFormat(&c_dfDIJoystick2)))
            return;
        d->device->EnumObjects(&Device::onObject, d.get(), DIDFT_BUTTON | DIDFT_AXIS | DIDFT_POV);
        std::sort(d->axisOffsets.begin(), d->axisOffsets.end());
        d->shape.axes = static_cast<int>(d->axisOffsets.size());

        const ControllerMapping* known = database_.find(d->info.vendor, d->info.product);
        if (known) {
            d->mapping = *known;
            d->trusted = true;
        } else {
            const DWORD type = GET_DIDEVICE_TYPE(instance.dwDevType);
            const bool pad = type == DI8DEVTYPE_GAMEPAD || type == DI8DEVTYPE_1STPERSON ||
                             (type == DI8DEVTYPE_JOYSTICK && d->shape.buttons >= 8 && d->shape.axes >= 2);
            if (!pad) {
                std::fprintf(stderr, "[input] '%s' (%04x:%04x) is not a gamepad and is ignored\n", d->info.name.c_str(),
                             d->info.vendor, d->info.product);
                return;
            }
            d->mapping = ControllerMapping::guess(d->shape);
            d->trusted = type == DI8DEVTYPE_GAMEPAD;
        }
        const HRESULT notification = d->device->SetEventNotification(d->event);
        d->polled = notification == DI_POLLEDDEVICE || FAILED(notification);
        if (FAILED(d->device->Acquire()) || !d->update())
            return;
        d->id = ++lastId_;
        const std::string layout = known ? "layout '" + known->name + "'"
                                         : "unknown: guessed layout, correct it with gamecontrollerdb.txt next to the "
                                           "game";
        std::fprintf(stderr, "[input] controller: %s (%04x:%04x), %d buttons, %d axes, %s\n", d->info.name.c_str(),
                     d->info.vendor, d->info.product, d->shape.buttons, d->shape.axes, layout.c_str());
        devices_.push_back(std::move(d));
    }

    void publish(bool scanned) {
        std::vector<DirectInputPad> pads;
        pads.reserve(devices_.size());
        for (const auto& d : devices_)
            pads.push_back({d->id, d->info, d->state, d->trusted});
        std::lock_guard lock(m_);
        pads_ = std::move(pads);
        if (scanned) {
            scanned_ = true;
            ready_.notify_all();
        }
    }

    std::mutex m_;
    std::condition_variable ready_;
    bool scanned_ = false;
    std::vector<DirectInputPad> pads_;
    std::atomic<bool> stop_{false};
    std::atomic<DWORD> threadId_{0};
    // the thread's own
    IDirectInput8W* input_ = nullptr;
    HWND window_ = nullptr;
    ULONGLONG rescanAt_ = 0;
    unsigned lastId_ = 0;
    ControllerDatabase database_;
    std::string ignored_;
    std::vector<std::unique_ptr<Device>> devices_;
    std::thread thread_; // last: it uses everything above
};

} // namespace

std::vector<DirectInputPad> directInputPads(unsigned waitMs) {
    static Pads pads;
    return pads.snapshot(waitMs);
}

} // namespace drakan_input
#endif
