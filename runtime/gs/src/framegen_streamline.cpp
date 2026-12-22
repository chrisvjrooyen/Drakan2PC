// DLSS Frame Generation (DLSS-G) through NVIDIA Streamline, with Reflex and the PC latency markers it needs. Built with
// the CMake option GSR_STREAMLINE when the Streamline SDK headers are present; the signed libraries (sl.*.dll,
// nvngx_dlssg.dll) are the player's own copies beside the game and are loaded only after NVIDIA's signature check.
//
// Streamline runs with manual hooking: nothing of the game's own Direct3D 11 path passes through it. Only the swap
// chain of the Direct3D 12 presenter (present12.cpp) is one of its proxies. Order of a frame: the game threads send
// the simulation and render markers (gsr/latency.h), the present thread hands over options, constants and the tagged
// images under the same frame number and presents.
//
// The set-up order was checked against VODKA's streamline.rs (GPL-3.0, see THIRD_PARTY.md).
#include "framegen_generator.h"
#include "streamline_signature.h"

#include <gsr/latency.h>

#include <sl.h>
#include <sl_consts.h>
#include <sl_dlss_g.h>
#include <sl_pcl.h>
#include <sl_reflex.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <type_traits>

using Microsoft::WRL::ComPtr;

namespace gsr::framegen {
namespace {

// The project id of the DLSS module (dlss_ngx.cpp): one game, one id.
constexpr const char* kProjectId = "d1c2f0a3-6b7e-4d58-9a0e-3f5b2c8e7a41";
constexpr const char* kFiles[] = {"sl.interposer.dll", "sl.common.dll", "sl.dlss_g.dll",
                                  "sl.reflex.dll",     "sl.pcl.dll",    "nvngx_dlssg.dll"};
constexpr const char* kNeedsCard = "DLSS Frame Generation needs a GeForce RTX 40 or RTX 50 card";

struct Api {
    PFun_slInit* init = nullptr;
    PFun_slShutdown* shutdown = nullptr;
    PFun_slIsFeatureSupported* isFeatureSupported = nullptr;
    PFun_slSetD3DDevice* setD3DDevice = nullptr;
    PFun_slGetFeatureFunction* getFeatureFunction = nullptr;
    PFun_slUpgradeInterface* upgradeInterface = nullptr;
    PFun_slGetNativeInterface* getNativeInterface = nullptr;
    PFun_slGetNewFrameToken* getNewFrameToken = nullptr;
    PFun_slSetConstants* setConstants = nullptr;
    PFun_slSetTagForFrame* setTagForFrame = nullptr;
    PFun_slFreeResources* freeResources = nullptr;
    PFun_slDLSSGSetOptions* dlssgSetOptions = nullptr;
    PFun_slDLSSGGetState* dlssgGetState = nullptr;
    PFun_slReflexSetOptions* reflexSetOptions = nullptr;
    PFun_slReflexSleep* reflexSleep = nullptr;
    PFun_slReflexGetState* reflexGetState = nullptr;
    PFun_slPCLSetMarker* pclSetMarker = nullptr;
};
Api g_sl; // filled once by load(), before anything can call into it

// GSR_FRAMEGEN_LOG=1: Streamline's warnings as well, 2: everything it says.
int logLevel() {
    static const int level = [] {
        const char* value = std::getenv("GSR_FRAMEGEN_LOG");
        return value ? std::atoi(value) : 0;
    }();
    return level;
}
void slLog(sl::LogType type, const char* message) {
    static std::atomic<unsigned> errors{0};
    const bool show = type == sl::LogType::eError  ? logLevel() > 0 || errors.fetch_add(1) < 20
                      : type == sl::LogType::eWarn ? logLevel() > 0
                                                   : logLevel() > 1;
    if (show)
        std::fprintf(stderr, "[streamline] %s", message);
}

std::wstring exeFolder() {
    std::wstring text(32768, L'\0');
    text.resize(GetModuleFileNameW(nullptr, text.data(), DWORD(text.size())));
    const size_t slash = text.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : text.substr(0, slash);
}
std::wstring inFolder(const std::wstring& folder, const char* file) {
    return folder + L"\\" + std::wstring(file, file + std::strlen(file));
}
bool fileExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}
// The folder with the Streamline libraries: DRAKAN_STREAMLINE_DIR, the game's folder, or its `streamline` folder.
std::wstring findFolder(std::string& missing) {
    std::wstring folders[3];
    std::wstring text(32768, L'\0');
    text.resize(GetEnvironmentVariableW(L"DRAKAN_STREAMLINE_DIR", text.data(), DWORD(text.size())));
    folders[0] = text;
    folders[1] = exeFolder();
    folders[2] = folders[1] + L"\\streamline";
    missing = kFiles[0];
    for (const std::wstring& folder : folders) {
        if (folder.empty() || !fileExists(inFolder(folder, kFiles[0])))
            continue;
        for (const char* file : kFiles)
            if (!fileExists(inFolder(folder, file))) {
                missing = file;
                return {};
            }
        std::wstring full(32768, L'\0'); // Streamline and its signature check take full paths only
        full.resize(GetFullPathNameW(folder.c_str(), DWORD(full.size()), full.data(), nullptr));
        return full;
    }
    return {};
}

std::string resultReason(sl::Result result) {
    switch (result) {
        case sl::Result::eErrorDriverOutOfDate:
            return "DLSS Frame Generation needs a newer NVIDIA driver";
        case sl::Result::eErrorOSOutOfDate:
            return "DLSS Frame Generation needs Windows 10 version 2004 or newer";
        case sl::Result::eErrorOSDisabledHWS:
            return "turn on \"Hardware-accelerated GPU scheduling\" in the Windows graphics settings and restart the "
                   "PC";
        case sl::Result::eErrorNoSupportedAdapterFound:
        case sl::Result::eErrorAdapterNotSupported:
            return kNeedsCard;
        default:
            return "Streamline refused DLSS Frame Generation (result " + std::to_string(int(result)) + ")";
    }
}
bool passed(sl::Result result) {
    return result == sl::Result::eOk || result == sl::Result::eWarnOutOfVRAM;
}

sl::FrameToken* token(uint64_t frame) {
    sl::FrameToken* result = nullptr;
    const uint32_t index = uint32_t(frame);
    return g_sl.getNewFrameToken(result, &index) == sl::Result::eOk ? result : nullptr;
}
void sleepFor(uint64_t frame) {
    if (auto* t = token(frame))
        g_sl.reflexSleep(*t);
}
void sendMarker(uint64_t frame, latency::Marker marker) {
    static constexpr sl::PCLMarker kMarkers[] = {sl::PCLMarker::eSimulationStart,   sl::PCLMarker::eSimulationEnd,
                                                 sl::PCLMarker::eRenderSubmitStart, sl::PCLMarker::eRenderSubmitEnd,
                                                 sl::PCLMarker::ePresentStart,      sl::PCLMarker::ePresentEnd};
    if (auto* t = token(frame))
        g_sl.pclSetMarker(kMarkers[uint32_t(marker)], *t);
}

sl::float4x4 matrix(const float* m) {
    sl::float4x4 out;
    for (uint32_t row = 0; row < 4; ++row)
        out.setRow(row, sl::float4(m[row * 4], m[row * 4 + 1], m[row * 4 + 2], m[row * 4 + 3]));
    return out;
}
sl::float3 vector(const float* v) {
    return {v[0], v[1], v[2]};
}
sl::Boolean boolean(bool value) {
    return value ? sl::Boolean::eTrue : sl::Boolean::eFalse;
}
sl::Extent extent(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
    sl::Extent e{};
    e.left = x;
    e.top = y;
    e.width = width;
    e.height = height;
    return e;
}

class StreamlineGenerator final : public Generator12 {
public:
    StreamlineGenerator(ComPtr<ID3D12Device> device, ComPtr<IDXGIFactory2> proxyFactory,
                        ComPtr<ID3D12CommandQueue> proxyQueue, ComPtr<ID3D12CommandQueue> nativeQueue,
                        uint32_t maxGenerated)
        : m_device(std::move(device)), m_factory(std::move(proxyFactory)), m_proxyQueue(std::move(proxyQueue)),
          m_queue(std::move(nativeQueue)), m_maxGenerated(maxGenerated) {}

    ID3D12Device* device() const override { return m_device.Get(); }
    ID3D12CommandQueue* queue() const override { return m_queue.Get(); }

    HRESULT createSwapChain(HWND window, const DXGI_SWAP_CHAIN_DESC1& desc, ComPtr<IDXGISwapChain3>& chain) override {
        ComPtr<IDXGISwapChain1> first;
        HRESULT hr = m_factory->CreateSwapChainForHwnd(m_proxyQueue.Get(), window, &desc, nullptr, nullptr, &first);
        if (FAILED(hr))
            return hr;
        m_factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
        hr = first.As(&chain);
        if (FAILED(hr))
            return hr;
        m_window = window;
        m_on = m_tagged = false;
        m_badFrames = 0;
        m_reflexApplied = false;
        setText(m_failure, {});
        setText(m_diagnosis, {});
        latency::attach({sleepFor, sendMarker});
        return hr;
    }
    void suspend() override {
        setOptions(1, false);
        clearTags();
        g_sl.freeResources(sl::kFeatureDLSS_G, kViewport);
    }
    void swapChainReleased() override { latency::detach(); }
    ComPtr<IDXGISwapChain3> nativeChain(IDXGISwapChain3* chain) const override {
        void* native = nullptr;
        ComPtr<IDXGISwapChain3> result;
        if (g_sl.getNativeInterface(chain, &native) == sl::Result::eOk && native) {
            ComPtr<IUnknown> owned;
            owned.Attach(static_cast<IUnknown*>(native));
            owned.As(&result);
        }
        return result ? result : chain;
    }

    bool wantsInterface() const override { return true; }

    void setReflex(Reflex mode) override {
        if (m_reflex.exchange(mode) != mode)
            m_reflexApplied = false;
    }

    void begin(const GeneratorFrame& frame) override {
        applyReflex();
        setOptions(frame.generate ? frame.multiplier : 1, frame.interfaceApart && frame.interfaceAlpha);
        if (!frame.generate) {
            clearTags();
            return;
        }
        auto* t = token(frame.number.value);
        if (!t)
            return;
        const auto& camera = frame.camera;
        sl::Constants c{};
        c.cameraViewToClip = matrix(camera.currentViewToClip);
        c.clipToCameraView = matrix(camera.clipToCameraView);
        c.clipToPrevClip = matrix(camera.clipToPrevClip);
        c.prevClipToClip = matrix(camera.prevClipToClip);
        c.jitterOffset = {camera.jitterPixels[0], camera.jitterPixels[1]};
        c.mvecScale = {frame.motionScale[0], frame.motionScale[1]};
        c.cameraPinholeOffset = {0, 0};
        c.cameraPos = vector(camera.cameraPosition);
        c.cameraUp = vector(camera.cameraUp);
        c.cameraRight = vector(camera.cameraRight);
        c.cameraFwd = vector(camera.cameraForward);
        c.cameraNear = camera.nearPlane;
        // The engine's projection has no far plane; FLT_MAX means "not set" to Streamline.
        c.cameraFar = camera.infiniteFar ? 1.0e6f : std::min(camera.farPlane, 1.0e6f);
        c.cameraFOV = camera.verticalFov;
        c.cameraAspectRatio = camera.aspectRatio;
        c.depthInverted = boolean(camera.depthInverted);
        c.cameraMotionIncluded = boolean(camera.cameraMotionIncluded);
        c.motionVectors3D = sl::Boolean::eFalse;
        c.reset = boolean(frame.reset);
        report("slSetConstants", g_sl.setConstants(c, *t, kViewport));
    }

    void record(ID3D12GraphicsCommandList* list, const GeneratorFrame& frame) override {
        if (!frame.generate)
            return;
        auto* t = token(frame.number.value);
        if (!t)
            return;
        // The images stay unchanged until the present's fence value: no copies inside Streamline. COMMON is the state
        // shared images have between the two devices.
        sl::Resource depth(sl::ResourceType::eTex2d, frame.depth, uint32_t(D3D12_RESOURCE_STATE_COMMON));
        sl::Resource motion(sl::ResourceType::eTex2d, frame.motion, uint32_t(D3D12_RESOURCE_STATE_COMMON));
        sl::Resource hudless(sl::ResourceType::eTex2d, frame.hudless, uint32_t(D3D12_RESOURCE_STATE_COMMON));
        const sl::Extent guides = extent(0, 0, frame.guides.width, frame.guides.height);
        const sl::Extent view = extent(frame.view.x, frame.view.y, frame.view.width, frame.view.height);
        const auto life = sl::ResourceLifecycle::eValidUntilPresent;
        // Without the interface's alpha the HUD's colours leak into the generated world beside it. A null tag drops the
        // one of an earlier frame.
        sl::Resource alpha(sl::ResourceType::eTex2d, frame.interfaceAlpha, uint32_t(D3D12_RESOURCE_STATE_COMMON));
        const sl::ResourceTag tags[] = {{&depth, sl::kBufferTypeDepth, life, &guides},
                                        {&motion, sl::kBufferTypeMotionVectors, life, &guides},
                                        {&hudless, sl::kBufferTypeHUDLessColor, life, &view},
                                        {frame.interfaceAlpha ? &alpha : nullptr, sl::kBufferTypeUIAlpha, life, &view},
                                        {nullptr, sl::kBufferTypeBackbuffer, life, &view}};
        const bool whole = frame.view == Rect{0, 0, frame.window.width, frame.window.height};
        report("slSetTagForFrame", g_sl.setTagForFrame(*t, kViewport, tags, whole ? 4u : 5u, list));
        m_tagged = true;
        m_lastTagged = frame.number.value;
    }

    PresentResult present(IDXGISwapChain3* chain, UINT interval, UINT flags, const GeneratorFrame& frame) override {
        PresentResult result;
        const uint64_t number = frame.number.value;
        if (!frame.number.repeat) {
            if (!frame.number.driven) { // no game thread marks its frames: the present stands for the whole frame
                sleepFor(number);
                for (auto marker : {latency::Marker::SimulationStart, latency::Marker::SimulationEnd,
                                    latency::Marker::RenderStart, latency::Marker::RenderEnd})
                    sendMarker(number, marker);
            }
            sendMarker(number, latency::Marker::PresentStart);
        }
        result.hr = chain->Present(interval, flags);
        if (!frame.number.repeat)
            sendMarker(number, latency::Marker::PresentEnd);
        if (!frame.generate || FAILED(result.hr))
            return result;
        sl::DLSSGState state{};
        if (passed(g_sl.dlssgGetState(kViewport, state, nullptr))) {
            // The count runs since the last question, which a pause without generated images does not ask.
            result.shown = std::clamp(state.numFramesActuallyPresented, 1u, std::max(1u, frame.multiplier));
            checkStatus(state.status);
        }
        // NVIDIA's plugin generates only for the window that has the focus.
        const bool behind = result.shown == 1 && GetForegroundWindow() != m_window;
        if (behind != m_behind)
            setText(m_diagnosis, behind ? "paused while another window is in front" : "");
        m_behind = behind;
        if (!behind)
            measureLatency();
        return result;
    }

    std::string failure() const override { return text(m_failure); }
    std::string diagnosis() const override { return text(m_diagnosis); }

private:
    static inline const sl::ViewportHandle kViewport{0};

    void report(const char* what, sl::Result result) {
        if (passed(result) || m_reported++ >= 20)
            return;
        std::fprintf(stderr, "[framegen] %s: result %d\n", what, int(result));
    }
    void setText(std::string& target, std::string value) {
        std::lock_guard lock(m_textMutex);
        target = std::move(value);
    }
    std::string text(const std::string& source) const {
        std::lock_guard lock(m_textMutex);
        return source;
    }
    void applyReflex() {
        if (m_reflexApplied.exchange(true))
            return;
        // DLSS Frame Generation runs only with Reflex on, so "off" is the plain low latency mode here.
        sl::ReflexOptions options{};
        options.mode =
            m_reflex.load() == Reflex::Boost ? sl::ReflexMode::eLowLatencyWithBoost : sl::ReflexMode::eLowLatency;
        report("slReflexSetOptions", g_sl.reflexSetOptions(options));
    }
    void setOptions(uint32_t multiplier, bool interfaceApart) {
        const bool on = multiplier > 1;
        if (on == m_on && (!on || (multiplier == m_multiplier && interfaceApart == m_interfaceApart)))
            return;
        sl::DLSSGOptions options{};
        options.mode = on ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff;
        options.numFramesToGenerate = on ? std::clamp(multiplier - 1, 1u, m_maxGenerated) : 1u;
        options.enableUserInterfaceRecomposition = boolean(on && interfaceApart);
        options.flags = sl::DLSSGFlags::eRetainResourcesWhenOff; // a dialog or a pause comes back at once
        static const bool onlyGenerated = std::getenv("GSR_FRAMEGEN_ONLY_GENERATED") != nullptr;
        if (onlyGenerated) // diagnosis: the screen shows the generated images alone
            options.flags |= sl::DLSSGFlags::eShowOnlyInterpolatedFrame;
        sl::Result result = g_sl.dlssgSetOptions(kViewport, options);
        while (on && !passed(result) && options.numFramesToGenerate > 1) {
            --options.numFramesToGenerate;
            result = g_sl.dlssgSetOptions(kViewport, options);
        }
        report("slDLSSGSetOptions", result);
        if (on && !passed(result)) {
            setText(m_failure,
                    "DLSS Frame Generation could not be turned on (result " + std::to_string(int(result)) + ")");
            return;
        }
        m_on = on;
        m_multiplier = multiplier;
        m_interfaceApart = interfaceApart;
        m_badFrames = 0;
    }
    void clearTags() {
        if (!m_tagged)
            return;
        m_tagged = false;
        auto* t = token(m_lastTagged);
        if (!t)
            return;
        const auto life = sl::ResourceLifecycle::eValidUntilPresent;
        const sl::ResourceTag tags[] = {{nullptr, sl::kBufferTypeDepth, life},
                                        {nullptr, sl::kBufferTypeMotionVectors, life},
                                        {nullptr, sl::kBufferTypeHUDLessColor, life},
                                        {nullptr, sl::kBufferTypeUIAlpha, life},
                                        {nullptr, sl::kBufferTypeBackbuffer, life}};
        g_sl.setTagForFrame(*t, kViewport, tags, uint32_t(std::size(tags)), nullptr);
    }
    void checkStatus(sl::DLSSGStatus status) {
        if (status == sl::DLSSGStatus::eOk) {
            m_badFrames = 0;
            return;
        }
        // A bad state paints the picture pink: give it a moment (the first frames after a start), then stop.
        if (++m_badFrames < 30)
            return;
        const auto has = [&](sl::DLSSGStatus bit) { return (uint32_t(status) & uint32_t(bit)) != 0; };
        std::string why = "DLSS Frame Generation stopped (status " + std::to_string(uint32_t(status)) + ")";
        if (has(sl::DLSSGStatus::eFailResolutionTooLow))
            why = "the window is too small for DLSS Frame Generation";
        else if (has(sl::DLSSGStatus::eFailReflexNotDetectedAtRuntime))
            why = "DLSS Frame Generation stopped because Reflex is not running";
        setText(m_failure, std::move(why));
    }
    // About once a second: what Reflex measured from the start of a frame's simulation to the end of its GPU work.
    void measureLatency() {
        const auto now = std::chrono::steady_clock::now();
        if (now - m_latencyAt < std::chrono::seconds(1))
            return;
        m_latencyAt = now;
        auto state = std::make_unique<sl::ReflexState>(); // 64 frame reports: too large for the stack
        if (!passed(g_sl.reflexGetState(*state)) || !state->latencyReportAvailable)
            return;
        double latency = 0, gpu = 0;
        unsigned count = 0;
        for (const auto& r : state->frameReport)
            if (r.frameID && r.simStartTime && r.gpuRenderEndTime > r.simStartTime) {
                latency += double(r.gpuRenderEndTime - r.simStartTime);
                gpu += r.gpuActiveRenderTimeUs;
                ++count;
            }
        if (!count)
            return;
        char line[128];
        std::snprintf(line, sizeof line, "PC latency %.1f ms, GPU %.1f ms per frame", latency / count / 1000.0,
                      gpu / count / 1000.0);
        setText(m_diagnosis, line);
    }

    HWND m_window = nullptr;
    ComPtr<ID3D12Device> m_device;
    ComPtr<IDXGIFactory2> m_factory; // Streamline's proxy: the swap chain it makes is one too
    ComPtr<ID3D12CommandQueue> m_proxyQueue, m_queue;
    uint32_t m_maxGenerated;
    std::atomic<Reflex> m_reflex{Reflex::Off};
    std::atomic<bool> m_reflexApplied{false};
    // Present thread (and the window thread while no present is in flight).
    bool m_on = false, m_tagged = false, m_behind = false;
    uint32_t m_multiplier = 1, m_badFrames = 0, m_reported = 0;
    bool m_interfaceApart = false;
    uint64_t m_lastTagged = 0;
    std::chrono::steady_clock::time_point m_latencyAt{};
    mutable std::mutex m_textMutex;
    std::string m_failure, m_diagnosis;
};

class StreamlineLibrary final : public Library {
public:
    ~StreamlineLibrary() override { shutdown(); }

    void load(LUID adapter) override {
        Support result;
        result.available = start(adapter, result);
        result.known = true;
        std::fprintf(stderr, "[framegen] DLSS Frame Generation: %s\n",
                     result.available ? ("available, up to " + std::to_string(result.maxMultiplier) + "x").c_str()
                                      : result.reason.c_str());
        std::lock_guard lock(m_mutex);
        m_support = std::move(result);
    }
    Support support() const override {
        std::lock_guard lock(m_mutex);
        return m_support;
    }
    Generator12* generator(std::string& status) override {
        if (!m_generator)
            status = "Streamline did not start";
        else if (FAILED(m_generator->device()->GetDeviceRemovedReason())) {
            status = "the graphics device was lost. Restart the game to use DLSS Frame Generation again";
            return nullptr;
        }
        return m_generator.get();
    }
    void shutdown() override {
        latency::detach();
        if (m_started) // before the devices it knows are released
            g_sl.shutdown();
        m_started = false;
        m_generator.reset();
        std::lock_guard lock(m_mutex);
        m_support = {true, false, 2, "Streamline was shut down"};
    }

private:
    bool start(LUID luid, Support& support) {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter1> adapter;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) ||
            FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter))) || FAILED(adapter->GetDesc1(&desc))) {
            support.reason = "the graphics card could not be opened";
            return false;
        }
        if (desc.VendorId != 0x10DE) {
            support.reason = kNeedsCard;
            return false;
        }
        std::string missing;
        const std::wstring folder = findFolder(missing);
        if (folder.empty()) {
            support.reason = missing + " is missing from the game folder";
            return false;
        }
        const std::wstring interposer = inFolder(folder, kFiles[0]);
        if (!streamlineSignatureValid(interposer)) {
            support.reason = "sl.interposer.dll is not NVIDIA's signed file";
            return false;
        }
        const HMODULE module = LoadLibraryExW(interposer.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!module) {
            support.reason = "sl.interposer.dll could not be loaded";
            return false;
        }
        const auto load = [&](auto& pointer, const char* name) {
            pointer = reinterpret_cast<std::remove_reference_t<decltype(pointer)>>(GetProcAddress(module, name));
            return pointer != nullptr;
        };
        if (!load(g_sl.init, "slInit") || !load(g_sl.shutdown, "slShutdown") ||
            !load(g_sl.isFeatureSupported, "slIsFeatureSupported") || !load(g_sl.setD3DDevice, "slSetD3DDevice") ||
            !load(g_sl.getFeatureFunction, "slGetFeatureFunction") ||
            !load(g_sl.upgradeInterface, "slUpgradeInterface") ||
            !load(g_sl.getNativeInterface, "slGetNativeInterface") ||
            !load(g_sl.getNewFrameToken, "slGetNewFrameToken") || !load(g_sl.setConstants, "slSetConstants") ||
            !load(g_sl.setTagForFrame, "slSetTagForFrame") || !load(g_sl.freeResources, "slFreeResources")) {
            support.reason = "sl.interposer.dll is another version than this game was built for";
            return false;
        }
        sl::Preferences preferences{};
        preferences.logLevel = logLevel() > 1 ? sl::LogLevel::eVerbose : sl::LogLevel::eDefault;
        preferences.logMessageCallback = slLog;
        // No over-the-air plugins: only the files beside the game, which the player can see, are used.
        preferences.flags = sl::PreferenceFlags::eUseManualHooking | sl::PreferenceFlags::eDisableCLStateTracking |
                            sl::PreferenceFlags::eUseFrameBasedResourceTagging | sl::PreferenceFlags::eDisableDebugText;
        const wchar_t* folders[] = {folder.c_str()};
        preferences.pathsToPlugins = folders;
        preferences.numPathsToPlugins = 1;
        const sl::Feature features[] = {sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};
        preferences.featuresToLoad = features;
        preferences.numFeaturesToLoad = uint32_t(std::size(features));
        preferences.engine = sl::EngineType::eCustom;
        preferences.engineVersion = "1.0";
        preferences.projectId = kProjectId;
        preferences.renderAPI = sl::RenderAPI::eD3D12;
        if (const auto result = g_sl.init(preferences, sl::kSDKVersion); result != sl::Result::eOk) {
            support.reason = "Streamline did not start (result " + std::to_string(int(result)) + ")";
            return false;
        }
        m_started = true;
        sl::AdapterInfo info{};
        info.deviceLUID = reinterpret_cast<uint8_t*>(&luid);
        info.deviceLUIDSizeInBytes = sizeof luid;
        for (const sl::Feature feature : features)
            if (const auto result = g_sl.isFeatureSupported(feature, info); result != sl::Result::eOk) {
                support.reason = resultReason(result);
                return false;
            }
        ComPtr<ID3D12Device> device;
        if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) {
            support.reason = "Direct3D 12 is not available";
            return false;
        }
        if (const auto result = g_sl.setD3DDevice(device.Get()); result != sl::Result::eOk) {
            support.reason = "Streamline refused the Direct3D 12 device (result " + std::to_string(int(result)) + ")";
            return false;
        }
        const auto feature = [&](sl::Feature id, auto& pointer, const char* name) {
            void* function = nullptr;
            const bool found = g_sl.getFeatureFunction(id, name, function) == sl::Result::eOk && function;
            pointer = reinterpret_cast<std::remove_reference_t<decltype(pointer)>>(function);
            return found;
        };
        if (!feature(sl::kFeatureDLSS_G, g_sl.dlssgSetOptions, "slDLSSGSetOptions") ||
            !feature(sl::kFeatureDLSS_G, g_sl.dlssgGetState, "slDLSSGGetState") ||
            !feature(sl::kFeatureReflex, g_sl.reflexSetOptions, "slReflexSetOptions") ||
            !feature(sl::kFeatureReflex, g_sl.reflexSleep, "slReflexSleep") ||
            !feature(sl::kFeatureReflex, g_sl.reflexGetState, "slReflexGetState") ||
            !feature(sl::kFeaturePCL, g_sl.pclSetMarker, "slPCLSetMarker")) {
            support.reason = "the Streamline files beside the game do not belong together";
            return false;
        }
        // Proxies only for the calls Streamline intercepts: the queue and the factory that makes the swap chain.
        // slUpgradeInterface replaces the pointer in place and the proxy takes over the reference it was given.
        ComPtr<ID3D12Device> proxyDevice = device;
        ComPtr<IDXGIFactory2> proxyFactory;
        factory.As(&proxyFactory);
        if (g_sl.upgradeInterface(reinterpret_cast<void**>(proxyDevice.GetAddressOf())) != sl::Result::eOk ||
            g_sl.upgradeInterface(reinterpret_cast<void**>(proxyFactory.GetAddressOf())) != sl::Result::eOk) {
            support.reason = "Streamline refused the graphics interfaces";
            return false;
        }
        D3D12_COMMAND_QUEUE_DESC queueDesc{};
        queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        ComPtr<ID3D12CommandQueue> proxyQueue, nativeQueue;
        if (FAILED(proxyDevice->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&proxyQueue)))) {
            support.reason = "the Direct3D 12 queue could not be made";
            return false;
        }
        void* native = nullptr;
        if (g_sl.getNativeInterface(proxyQueue.Get(), &native) == sl::Result::eOk && native)
            nativeQueue.Attach(static_cast<ID3D12CommandQueue*>(native));
        else
            nativeQueue = proxyQueue;
        sl::DLSSGState state{};
        const sl::ViewportHandle viewport{0};
        if (passed(g_sl.dlssgGetState(viewport, state, nullptr)) && state.numFramesToGenerateMax)
            support.maxMultiplier = std::min(kMaxMultiplier, state.numFramesToGenerateMax + 1);
        m_proxyDevice = proxyDevice; // the queue's proxy points at it
        m_generator = std::make_unique<StreamlineGenerator>(device, proxyFactory, proxyQueue, nativeQueue,
                                                            support.maxMultiplier - 1);
        return true;
    }

    mutable std::mutex m_mutex;
    Support m_support;
    bool m_started = false;
    ComPtr<ID3D12Device> m_proxyDevice;
    std::unique_ptr<StreamlineGenerator> m_generator;
};
} // namespace

std::unique_ptr<Library> createStreamlineLibrary() {
    return std::make_unique<StreamlineLibrary>();
}

} // namespace gsr::framegen
