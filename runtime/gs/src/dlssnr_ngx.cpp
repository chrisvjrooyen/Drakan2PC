// DLSS 5 neural rendering through NGX feature 18, Direct3D 12. Windows / NVIDIA only, built with GSR_DLSS.
//
// NVIDIA publishes no header for the feature's options. The parameter names and the order of the calls follow the
// neural rendering module of VODKA (GPL-3.0, the licence of this project; THIRD_PARTY.md), of which only the path for
// NVIDIA's signed runtime on a GPU where NGX itself reports the feature is used. The names may change with a runtime
// version: the file's signature and version are checked before NGX sees it, every return code is checked, and any
// failure leaves the game's own picture.
#include "dlssnr_ngx.h"
#include "nr_interop.h"
#include "runtime_flags.h"

#include <dxgi1_6.h>
#include <intrin.h>
#include <nvsdk_ngx.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <future>
#include <map>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace gsr::dlssnr {
namespace {
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

// The same development project as dlss_ngx.cpp.
constexpr const char* kProjectId = "d1c2f0a3-6b7e-4d58-9a0e-3f5b2c8e7a41";
constexpr auto kFeature = static_cast<NVSDK_NGX_Feature>(18); // reserved in the public header
constexpr const wchar_t* kRuntimeName = L"nvngx_dlssnr.dll";
constexpr const wchar_t* kSigner = L"NVIDIA Corporation";
constexpr unsigned kSlots = 3;                                       // command lists in flight
constexpr DWORD kGpuTimeoutMs = 4000;                                // a wait this long means the device hangs
constexpr unsigned kColor = 0, kOutput = 1, kMotion = 2, kDepth = 3; // NrInterop's order

double millisecondsSince(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

void check(HRESULT hr, const char* what) {
    if (SUCCEEDED(hr))
        return;
    char text[128];
    std::snprintf(text, sizeof text, "%s failed (0x%08lx)", what, static_cast<unsigned long>(hr));
    throw std::runtime_error(text);
}

std::string ngxError(const char* what, NVSDK_NGX_Result r) {
    char text[128];
    std::snprintf(text, sizeof text, "%s failed (0x%08x)", what, static_cast<unsigned>(r));
    return text;
}

// ---- the runtime file ----

struct FileCheck {
    bool ok = false;
    Version version;
    std::string status;
    HANDLE pin = INVALID_HANDLE_VALUE; // held for the process: the file NGX loads is the one that was checked
};

bool signedByNvidia(const std::wstring& path, HANDLE file) {
    WINTRUST_FILE_INFO info{};
    info.cbStruct = sizeof info;
    info.pcwszFilePath = path.c_str();
    info.hFile = file;
    WINTRUST_DATA trust{};
    trust.cbStruct = sizeof trust;
    trust.dwUIChoice = WTD_UI_NONE;
    trust.fdwRevocationChecks = WTD_REVOKE_NONE;
    trust.dwUnionChoice = WTD_CHOICE_FILE;
    trust.pFile = &info;
    trust.dwStateAction = WTD_STATEACTION_VERIFY;
    trust.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL; // no network access
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const HWND noWindow = static_cast<HWND>(INVALID_HANDLE_VALUE);
    bool ok = WinVerifyTrust(noWindow, &action, &trust) == ERROR_SUCCESS;
    if (ok) {
        CRYPT_PROVIDER_DATA* data = WTHelperProvDataFromStateData(trust.hWVTStateData);
        CRYPT_PROVIDER_SGNR* chain = data ? WTHelperGetProvSignerFromChain(data, 0, FALSE, 0) : nullptr;
        CRYPT_PROVIDER_CERT* certificate = chain ? WTHelperGetProvCertFromChain(chain, 0) : nullptr;
        wchar_t name[256] = {};
        if (certificate && certificate->pCert)
            CertGetNameStringW(certificate->pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name,
                               static_cast<DWORD>(std::size(name)));
        ok = std::wcscmp(name, kSigner) == 0;
    }
    trust.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(noWindow, &action, &trust);
    return ok;
}

Version fileVersion(const std::wstring& path) {
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    std::vector<uint8_t> data(size);
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!size || !GetFileVersionInfoW(path.c_str(), 0, size, data.data()) ||
        !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || !info)
        return {};
    return {HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS), HIWORD(info->dwFileVersionLS),
            LOWORD(info->dwFileVersionLS)};
}

FileCheck checkFile(const std::wstring& path) {
    FileCheck r;
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        r.status = "nvngx_dlssnr.dll cannot be opened";
        return r;
    }
    r.version = fileVersion(path);
    static const bool anyVersion = std::getenv("GSR_NR_ANY_VERSION") != nullptr;
    if (!versionAccepted(r.version) && !anyVersion)
        r.status = "nvngx_dlssnr.dll " + text(r.version) + " was not tested with this game (needs 310.9.16)";
    else if (!signedByNvidia(path, file))
        r.status = "nvngx_dlssnr.dll is not signed by NVIDIA and was not loaded";
    else {
        r.ok = true;
        r.pin = file;
        return r;
    }
    CloseHandle(file);
    return r;
}

bool fileExists(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::shared_future<FileCheck> fileCheck(const std::wstring& path) {
    static std::mutex mutex;
    static std::map<std::wstring, std::shared_future<FileCheck>> checks;
    std::lock_guard<std::mutex> lock(mutex);
    auto& entry = checks[path];
    if (!entry.valid())
        entry = std::async(std::launch::async, [path] { return checkFile(path); }).share();
    return entry;
}

ComPtr<IDXGIAdapter> adapterOf(ID3D11Device* device) {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    if (device && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))))
        dxgi->GetAdapter(&adapter);
    return adapter;
}

bool nvidiaAdapter(IDXGIAdapter* adapter) {
    DXGI_ADAPTER_DESC desc{};
    return adapter && SUCCEEDED(adapter->GetDesc(&desc)) && desc.VendorId == 0x10DE;
}

std::wstring dataDirectory() {
    wchar_t path[32768] = {};
    GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    std::wstring s = path;
    const size_t slash = s.find_last_of(L"\\/");
    s = (slash == std::wstring::npos ? L"." : s.substr(0, slash)) + L"\\ngx_data";
    CreateDirectoryW(s.c_str(), nullptr);
    return s;
}

void NVSDK_CONV ngxLog(const char* message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature) {
    if (runtimeFlags().dlssLog)
        std::fprintf(stderr, "[ngx-nr] %s", message);
}

ComPtr<ID3D12Resource> readbackBuffer(ID3D12Device* device, UINT64 bytes) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> r;
    check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&r)),
          "timing buffer");
    return r;
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    return b;
}
} // namespace

struct Session::Impl {
    struct Slot {
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        UINT64 value = 0;
        bool timed = false;
    };
    std::wstring directory, data;
    Version version;
    ComPtr<ID3D11Device> d11;
    ComPtr<ID3D12Device> device;
    ComPtr<IDXGIAdapter3> adapter;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    HANDLE event = nullptr;
    UINT64 submitted = 0;
    std::array<Slot, kSlots> slots;
    unsigned next = 0;
    ComPtr<ID3D12QueryHeap> queries;
    ComPtr<ID3D12Resource> times;
    const UINT64* mapped = nullptr;
    UINT64 frequency = 1;
    bool ngx = false;
    NVSDK_NGX_Parameter* params = nullptr;
    NVSDK_NGX_Handle* feature = nullptr;
    std::unique_ptr<NrInterop> interop;
    std::array<NrInterop::Extent, 4> extents{};
    Tuning tuning; // of the created feature
    bool broken = false;
    Timing timing;
    // GSR_NR_GPU_TIMING=1: averages over 240 evaluations on stderr. While the GPU is the limit most of the hand-over is
    // waiting, so the thread's own work (cycles) and the wait for a free command list are counted apart from it.
    double sumGpu = 0, maxGpu = 0, sumCpu = 0, sumWait = 0;
    ULONG64 sumCycles = 0;
    unsigned __int64 periodTsc = 0;
    Clock::time_point periodStart;
    unsigned samples = 0;
    static bool printTiming() {
        static const bool on = std::getenv("GSR_NR_GPU_TIMING") != nullptr;
        return on;
    }
    void clearTiming() {
        sumGpu = maxGpu = sumCpu = sumWait = 0;
        sumCycles = 0;
        samples = 0;
        periodTsc = __rdtsc();
        periodStart = Clock::now();
    }

    ~Impl() {
        if (queue && fence)
            waitIdle();
        releaseFeature();
        if (ngx)
            NVSDK_NGX_D3D12_Shutdown1(device.Get());
        interop.reset();
        if (event)
            CloseHandle(event);
    }

    bool waitFor(UINT64 value) {
        if (fence->GetCompletedValue() >= value)
            return true;
        if (FAILED(fence->SetEventOnCompletion(value, event)))
            return false;
        return WaitForSingleObject(event, kGpuTimeoutMs) == WAIT_OBJECT_0;
    }
    bool waitIdle() { return waitFor(submitted); }

    void releaseFeature() {
        if (feature)
            NVSDK_NGX_D3D12_ReleaseFeature(feature);
        if (params)
            NVSDK_NGX_D3D12_DestroyParameters(params);
        feature = nullptr;
        params = nullptr;
    }

    bool rest() {
        if (broken || !waitIdle() || FAILED(device->GetDeviceRemovedReason()))
            return false;
        const auto start = Clock::now();
        const bool had = feature != nullptr;
        releaseFeature();
        interop.reset();
        extents = {};
        for (Slot& slot : slots)
            slot.timed = false;
        timing = {};
        clearTiming();
        if (had)
            std::fprintf(stderr, "[dlss-nr] off: feature released in %.0f ms, NGX stays ready\n",
                         millisecondsSince(start));
        return true;
    }

    uint64_t videoMemory() const {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (adapter)
            adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info);
        return info.CurrentUsage;
    }

    Slot& beginList() {
        Slot& slot = slots[next];
        const auto waitStart = Clock::now();
        const bool finished = waitFor(slot.value);
        sumWait += millisecondsSince(waitStart) * 1000.0;
        if (!finished) {
            broken = true;
            throw std::runtime_error("the GPU did not finish the previous neural rendering work");
        }
        readTiming(next);
        check(slot.allocator->Reset(), "command allocator reset");
        check(slot.list->Reset(slot.allocator.Get(), nullptr), "command list reset");
        return slot;
    }
    void execute(Slot& slot) {
        ID3D12CommandList* lists[] = {slot.list.Get()};
        queue->ExecuteCommandLists(1, lists);
        check(queue->Signal(fence.Get(), ++submitted), "queue signal");
        slot.value = submitted;
        next = (next + 1) % kSlots;
    }

    void readTiming(unsigned index) {
        Slot& slot = slots[index];
        if (!slot.timed)
            return;
        slot.timed = false;
        timing.gpuMs =
            static_cast<double>(mapped[index * 2 + 1] - mapped[index * 2]) * 1000.0 / static_cast<double>(frequency);
        if (!printTiming())
            return;
        sumGpu += timing.gpuMs;
        maxGpu = std::max(maxGpu, timing.gpuMs);
        sumCpu += timing.cpuUs;
        if (++samples == 240) {
            const double tscPerUs =
                static_cast<double>(__rdtsc() - periodTsc) / (millisecondsSince(periodStart) * 1000.0);
            std::fprintf(
                stderr,
                "[nr-gpu] %ux%u gpu %.3f ms average, %.3f max; hand-over %.0f us (thread work %.0f us, waiting "
                "for the GPU %.0f us); %s\n",
                extents[kColor].width, extents[kColor].height, sumGpu / samples, maxGpu, sumCpu / samples,
                static_cast<double>(sumCycles) / tscPerUs / samples, sumWait / samples,
                describeOptions(tuning).c_str());
            clearTiming();
        }
    }

    static std::string describeOptions(const Tuning& t) {
        char s[96];
        std::snprintf(s, sizeof s, "preset %u style %u network %.2f", static_cast<unsigned>(t.preset),
                      static_cast<unsigned>(t.style), t.networkRatio > 0 ? t.networkRatio : 1.0f);
        return s;
    }

    void setTuning(const Tuning& t) {
        params->Set("DLSSNR.Intensity", t.strength);
        params->Set("DLSSNR.Style", static_cast<unsigned>(t.style));
        params->Set("DLSSNR.LocalStructureStrength", t.detail);
        params->Set("DLSSNR.LocalToneStrength", t.tone);
        params->Set("DLSSNR.SkinStructureStrength", t.skin);
        params->Set("DLSSNR.UseAutoMask", t.characterMask ? 1u : 0u);
        if (t.networkRatio > 0.0f)
            params->Set("DLSSNR.ScalingRatio", t.networkRatio);
    }
    void setRegion(const char* name, const NrInterop::Extent& e) {
        const std::string s = std::string("DLSSNR.") + name + "Subrect";
        params->Set((s + "BaseX").c_str(), 0u);
        params->Set((s + "BaseY").c_str(), 0u);
        params->Set((s + "Width").c_str(), e.width);
        params->Set((s + "Height").c_str(), e.height);
    }

    // The feature and the shared textures for these sizes. Waits for the GPU: only on a change of size or preset.
    bool build(const std::array<NrInterop::Extent, 4>& sizes, const Tuning& wanted, std::string& status) {
        const auto start = Clock::now();
        if (!waitIdle())
            throw std::runtime_error("the GPU did not finish the previous neural rendering work");
        releaseFeature();
        const uint64_t before = videoMemory();
        if (!interop || sizes != extents) {
            interop.reset();
            interop = std::make_unique<NrInterop>(device.Get(), sizes, d11.Get());
            extents = sizes;
        }
        NVSDK_NGX_Result r = NVSDK_NGX_D3D12_GetCapabilityParameters(&params);
        if (NVSDK_NGX_FAILED(r) || !params) {
            params = nullptr;
            status = ngxError("NGX parameter allocation", r);
            return false;
        }
        const NrInterop::Extent picture = sizes[kColor];
        params->Set("DLSSNR.Enabled", 1u);
        params->Set("DLSSNR.Width", picture.width);
        params->Set("DLSSNR.Height", picture.height);
        params->Set("CreationNodeMask", 1u);
        params->Set("VisibilityNodeMask", 1u);
        params->Set("DLSSNR.Hint.Render.Preset", static_cast<unsigned>(wanted.preset));
        params->Set("DLSSNR.UICorrection", 0u); // the HUD is drawn after this pass
        for (const char* unused : {"DLSSNR.ControlMask", "DLSSNR.UI", "DLSSNR.UIAlpha", "DLSSNR.Backbuffer"})
            params->Set(unused, static_cast<ID3D12Resource*>(nullptr));
        setTuning(wanted);
        Slot& slot = beginList();
        r = NVSDK_NGX_D3D12_CreateFeature(slot.list.Get(), kFeature, params, &feature);
        check(slot.list->Close(), "command list close");
        if (NVSDK_NGX_FAILED(r) || !feature) {
            feature = nullptr;
            releaseFeature();
            status = ngxError("DLSS 5 could not be created: NGX CreateFeature", r);
            return false;
        }
        execute(slot);
        if (!waitIdle())
            throw std::runtime_error("the GPU did not finish creating the feature");
        tuning = wanted;
        timing.createMs = millisecondsSince(start);
        const uint64_t after = videoMemory();
        timing.videoMemory = after > before ? after - before : 0;
        clearTiming();
        std::fprintf(stderr, "[dlss-nr] %s: made in %.0f ms, %.0f MiB of video memory\n", describe().c_str(),
                     timing.createMs, static_cast<double>(timing.videoMemory) / 1048576.0);
        return true;
    }

    std::string describe() const {
        char s[256];
        std::snprintf(s, sizeof s, "DLSS 5 %s on %ux%u (guides %ux%u), %s", text(version).c_str(),
                      extents[kColor].width, extents[kColor].height, extents[kDepth].width, extents[kDepth].height,
                      describeOptions(tuning).c_str());
        return s;
    }

    bool evaluate(const Frame& frame, const Tuning& requested, std::string& status) {
        const auto start = Clock::now();
        ULONG64 cycles = 0;
        if (printTiming())
            QueryThreadCycleTime(GetCurrentThread(), &cycles);
        const Tuning wanted = sanitized(requested);
        std::array<NrInterop::Extent, 4> sizes{};
        ID3D11Texture2D* const inputs[4] = {frame.color, frame.output, frame.motion, frame.depth};
        for (unsigned i = 0; i < 4; ++i) {
            if (!inputs[i]) {
                status = "neural rendering needs colour, depth and motion";
                return false;
            }
            D3D11_TEXTURE2D_DESC d{};
            inputs[i]->GetDesc(&d);
            sizes[i] = {d.Width, d.Height, d.Format};
        }
        bool reset = frame.reset;
        if (!feature || needsNewFeature(tuning, wanted) || sizes != extents) {
            if (!build(sizes, wanted, status))
                return false;
            reset = true;
        }
        const unsigned index = next;
        Slot& slot = beginList();
        ID3D12Resource* const color = interop->texture(kColor);
        ID3D12Resource* const output = interop->texture(kOutput);
        ID3D12Resource* const motion = interop->texture(kMotion);
        ID3D12Resource* const depth = interop->texture(kDepth);
        constexpr auto common = D3D12_RESOURCE_STATE_COMMON, read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                       write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        const D3D12_RESOURCE_BARRIER in[] = {transition(color, common, read), transition(motion, common, read),
                                             transition(depth, common, read), transition(output, common, write)};
        const D3D12_RESOURCE_BARRIER out[] = {transition(color, read, common), transition(motion, read, common),
                                              transition(depth, read, common), transition(output, write, common)};
        slot.list->ResourceBarrier(4, in);
        params->Set("DLSSNR.Color", color);
        params->Set("DLSSNR.Depth", depth);
        params->Set("DLSSNR.MVec", motion);
        params->Set("DLSSNR.Output", output);
        params->Set("DLSSNR.Enabled", 1u);
        params->Set("DLSSNR.Width", sizes[kColor].width);
        params->Set("DLSSNR.Height", sizes[kColor].height);
        params->Set("DLSSNR.DepthInverted", 1u);
        params->Set("DLSSNR.Reset", reset ? 1u : 0u);
        setRegion("Color", sizes[kColor]);
        setRegion("Output", sizes[kOutput]);
        setRegion("Depth", sizes[kDepth]);
        setRegion("MVec", sizes[kMotion]);
        params->Set("DLSSNR.MVecScaleX", 1.0f);
        params->Set("DLSSNR.MVecScaleY", 1.0f);
        setTuning(wanted);
        slot.list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index * 2);
        const NVSDK_NGX_Result r = NVSDK_NGX_D3D12_EvaluateFeature(slot.list.Get(), feature, params, nullptr);
        slot.list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index * 2 + 1);
        slot.list->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index * 2, 2, times.Get(),
                                    index * 2 * sizeof(UINT64));
        slot.list->ResourceBarrier(4, out);
        check(slot.list->Close(), "command list close");
        if (NVSDK_NGX_FAILED(r)) { // nothing was submitted, so nothing waits
            status = ngxError("NGX EvaluateFeature", r);
            return false;
        }
        // From here both APIs wait for each other's fence values: a failure in between releases them, or the
        // renderer's device would wait for ever.
        UINT64 produced = 0, consumed = 0;
        try {
            consumed = interop->reserve11(frame.output);
            produced = interop->produce11({frame.color, nullptr, frame.motion, frame.depth});
            interop->wait12(queue.Get(), produced);
            execute(slot);
            slot.timed = true;
            interop->signal12(queue.Get(), consumed);
            check(device->GetDeviceRemovedReason(), "neural rendering device");
            interop->consume11(frame.output, consumed);
        } catch (...) {
            broken = true;
            interop->release12(produced, consumed);
            throw;
        }
        tuning = wanted;
        ++timing.evaluations;
        timing.cpuUs = millisecondsSince(start) * 1000.0;
        if (printTiming()) {
            ULONG64 now = 0;
            QueryThreadCycleTime(GetCurrentThread(), &now);
            sumCycles += now - cycles;
        }
        return true;
    }
};

bool runtimePresent(ID3D11Device* device, const std::wstring& directory, std::string& status) {
    if (!nvidiaAdapter(adapterOf(device).Get())) {
        status = "DLSS 5 needs an NVIDIA GPU";
        return false;
    }
    const std::wstring path = directory + L"\\" + kRuntimeName;
    if (!fileExists(path)) {
        status = "DLSS 5: nvngx_dlssnr.dll is not in the nr folder";
        return false;
    }
    const auto future = fileCheck(path);
    if (future.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        status = "DLSS 5: checking nvngx_dlssnr.dll";
        return false;
    }
    const FileCheck& result = future.get();
    status = result.ok ? "DLSS 5 " + text(result.version) + " found" : result.status;
    return result.ok;
}

Session::Session(std::unique_ptr<Impl> state) : impl(std::move(state)) {}
Session::~Session() = default;

std::unique_ptr<Session> Session::open(ID3D11Device* device, const std::wstring& directory, std::string& status) {
    const ComPtr<IDXGIAdapter> adapter = adapterOf(device);
    if (!nvidiaAdapter(adapter.Get())) {
        status = "DLSS 5 needs an NVIDIA GPU";
        return nullptr;
    }
    const std::wstring path = directory + L"\\" + kRuntimeName;
    if (!fileExists(path)) {
        status = "DLSS 5: nvngx_dlssnr.dll is not in the nr folder";
        return nullptr;
    }
    const FileCheck file = fileCheck(path).get();
    if (!file.ok) {
        status = file.status;
        return nullptr;
    }
    auto s = std::make_unique<Impl>();
    try {
        s->directory = directory;
        s->data = dataDirectory();
        s->version = file.version;
        s->d11 = device;
        adapter.As(&s->adapter);
        check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&s->device)),
              "Direct3D 12 device creation");
        const wchar_t* paths[] = {s->directory.c_str()};
        NVSDK_NGX_FeatureCommonInfo info{};
        info.PathListInfo.Path = paths;
        info.PathListInfo.Length = 1;
        info.LoggingInfo.LoggingCallback = ngxLog;
        info.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_ON;
        info.LoggingInfo.DisableOtherLoggingSinks = true;
        NVSDK_NGX_Result r = NVSDK_NGX_D3D12_Init_with_ProjectID(kProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0",
                                                                 s->data.c_str(), s->device.Get(), &info);
        if (NVSDK_NGX_FAILED(r)) {
            status = ngxError("NGX start", r);
            return nullptr;
        }
        s->ngx = true;
        NVSDK_NGX_Parameter* caps = nullptr;
        r = NVSDK_NGX_D3D12_GetCapabilityParameters(&caps);
        if (NVSDK_NGX_FAILED(r) || !caps) {
            status = ngxError("NGX capability query", r);
            return nullptr;
        }
        Capability c;
        int value = 0;
        if (NVSDK_NGX_SUCCEED(caps->Get("DLSSNR.Available", &value))) {
            c.reported = true;
            c.available = value != 0;
        }
        const auto number = [&](const char* name) {
            int v = 0;
            return NVSDK_NGX_SUCCEED(caps->Get(name, &v)) ? v : 0;
        };
        c.needsDriver = number("DLSSNR.NeedsUpdatedDriver") != 0;
        c.minDriverMajor = static_cast<uint32_t>(number("DLSSNR.MinDriverVersionMajor"));
        c.minDriverMinor = static_cast<uint32_t>(number("DLSSNR.MinDriverVersionMinor"));
        c.initResult = static_cast<uint32_t>(number("DLSSNR.FeatureInitResult"));
        NVSDK_NGX_D3D12_DestroyParameters(caps);
        if (std::string reason = unavailableReason(c); !reason.empty()) {
            char code[32];
            std::snprintf(code, sizeof code, " (0x%08x)", c.initResult);
            status = reason + code;
            return nullptr;
        }
        const D3D12_COMMAND_QUEUE_DESC qd{}; // direct queue, normal priority
        check(s->device->CreateCommandQueue(&qd, IID_PPV_ARGS(&s->queue)), "command queue");
        check(s->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&s->fence)), "fence");
        s->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!s->event)
            throw std::runtime_error("event creation failed");
        for (auto& slot : s->slots) {
            check(s->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)),
                  "command allocator");
            check(s->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                               IID_PPV_ARGS(&slot.list)),
                  "command list");
            check(slot.list->Close(), "command list close");
        }
        const D3D12_QUERY_HEAP_DESC qh{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kSlots * 2, 0};
        check(s->device->CreateQueryHeap(&qh, IID_PPV_ARGS(&s->queries)), "timing queries");
        s->times = readbackBuffer(s->device.Get(), kSlots * 2 * sizeof(UINT64));
        void* memory = nullptr;
        check(s->times->Map(0, nullptr, &memory), "timing buffer map");
        s->mapped = static_cast<const UINT64*>(memory);
        check(s->queue->GetTimestampFrequency(&s->frequency), "timestamp frequency");
    } catch (const std::exception& e) {
        status = std::string("DLSS 5: ") + e.what();
        return nullptr;
    }
    auto session = std::unique_ptr<Session>(new Session(std::move(s)));
    status = session->ready();
    return session;
}

bool Session::evaluate(const Frame& frame, const Tuning& tuning, std::string& status) {
    if (impl->broken) {
        status = "DLSS 5 stopped after an error";
        return false;
    }
    try {
        return impl->evaluate(frame, tuning, status);
    } catch (const std::exception& e) {
        impl->broken = true;
        status = std::string("DLSS 5: ") + e.what();
        return false;
    }
}
bool Session::lost() const {
    return impl->broken;
}
bool Session::rest() {
    return impl->rest();
}
std::string Session::ready() const {
    return "DLSS 5 " + text(impl->version) + " ready";
}
const Timing& Session::timing() const {
    return impl->timing;
}
std::string Session::describe() const {
    return impl->describe();
}

} // namespace gsr::dlssnr
