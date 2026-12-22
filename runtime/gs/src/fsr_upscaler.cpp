// AMD FSR upscaling through the FidelityFX API. The runtime works on Direct3D 12, the renderer on Direct3D 11: the
// textures are shared between the two devices of the same adapter and two shared fences order the work on the GPU:
//   D3D11 writes the inputs, signals `produced` -> D3D12 waits, upscales, signals `consumed` -> D3D11 waits, goes on.
// The CPU never waits for the GPU here, except for a frame slot that is still in use (kSlots frames behind).
#include "fsr_upscaler.h"
#include "fsr_runtime.h"
#include "runtime_flags.h"

#include "api/include/dx12/ffx_api_dx12.h"
#include "upscalers/include/ffx_upscale.h"

#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace gsr {
namespace {
using Clock = std::chrono::steady_clock;

// The runtime keeps the constants and descriptors of its last dispatches; a list may be reused once its frame is done.
constexpr uint32_t kSlots = 3;
constexpr float kWorldUnitsPerMetre = 500.0f; // docs/reference/dlss.md
constexpr float kDefaultNear = 32.0f;         // the engine's projection has clip.z = 32
constexpr float kDefaultFovY = 0.87f;

constexpr UINT kSharedFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

struct Handle {
    HANDLE value = nullptr;
    ~Handle() {
        if (value)
            CloseHandle(value);
    }
};

double microseconds(Clock::duration d) {
    return std::chrono::duration<double, std::micro>(d).count();
}

std::string hresultText(const char* what, HRESULT hr) {
    char text[128];
    std::snprintf(text, sizeof text, "%s (0x%08lx)", what, static_cast<unsigned long>(hr));
    return text;
}

ComPtr<IDXGIAdapter> adapterOf(ID3D11Device* dev) {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    if (dev && SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dxgi))))
        dxgi->GetAdapter(&adapter);
    return adapter;
}

std::string adapterName(IDXGIAdapter* adapter) {
    DXGI_ADAPTER_DESC desc{};
    if (!adapter || FAILED(adapter->GetDesc(&desc)))
        return "unknown GPU";
    char text[256] = {};
    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, text, sizeof text, nullptr, nullptr);
    return text;
}

void runtimeMessage(uint32_t type, const wchar_t* message) {
    std::fprintf(stderr, "[fsr] %s: %ls\n", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", message);
}

const char* modeName(uint32_t mode) {
    switch (mode) {
        case 1:
            return "Native AA";
        case 3:
            return "Balanced";
        case 4:
            return "Performance";
        default:
            return "Quality";
    }
}

// Shown in the settings, translated by their exact text (runtime/gameui/src/SettingsTextRu.inc).
constexpr const char* kDeviceLost =
    "FSR stopped because the graphics device was reset. Restart the game to use FSR again.";
constexpr const char* kFailed = "FSR stopped after an error. Turn upscaling off and on to start it again.";

class FsrUpscaler final : public Upscaler {
public:
    ~FsrUpscaler() override {
        waitIdle();
        if (m_context)
            m_api->destroy(&m_context, nullptr);
    }

    bool init(ID3D11Device* dev, ID3D11DeviceContext* ctx, const Desc& desc, const FsrOptions& options,
              std::string& status) {
        m_desc = desc;
        m_options = options;
        m_api = fsr::load(fsr::Effect::Upscaler, status);
        if (!m_api)
            return false;
        if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&m_dev11))) ||
            FAILED(ctx->QueryInterface(IID_PPV_ARGS(&m_ctx11)))) {
            status = "FSR needs Windows 10 version 1703 or later";
            return false;
        }
        const ComPtr<IDXGIAdapter> adapter = adapterOf(dev);
        HRESULT hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_dev12));
        if (FAILED(hr)) {
            // The adapter gives out its lost device for as long as anything holds it (ray-traced water does).
            status = hr == DXGI_ERROR_DEVICE_REMOVED ? kDeviceLost : hresultText("FSR could not start Direct3D 12", hr);
            return false;
        }
        if (!createQueue(status) || !createFences(status) || !createContext(status))
            return false;
        char text[224];
        std::snprintf(text, sizeof text, "FSR %s %s %ux%u -> %ux%u", m_version.empty() ? "?" : m_version.c_str(),
                      modeName(desc.mode), desc.renderW, desc.renderH, desc.outW, desc.outH);
        m_name = text;
        status = m_name;
        return true;
    }

    bool evaluate(const Inputs& in) override {
        const auto start = Clock::now();
        m_pendingReset |= in.reset;
        if (m_failure || !in.color || !in.depth || !in.mv || !in.out)
            return false;
        testLoss();
        Job job;
        job.color = acquire(in.color, false);
        job.depth = acquire(in.depth, false);
        job.motion = acquire(in.mv, false);
        job.output = acquire(in.out, true);
        if (!job.color || !job.depth || !job.motion || !job.output)
            return fail("the textures could not be shared with Direct3D 12", E_FAIL);
        job.in = in;
        job.reset = m_pendingReset;
        const auto now = Clock::now();
        job.frameMs = m_haveTime && !job.reset
                          ? std::clamp(std::chrono::duration<float, std::milli>(now - m_lastTime).count(), 1.0f, 200.0f)
                          : 16.7f;
        m_lastTime = now;
        m_haveTime = true;

        // The raster work and the guides are submitted first: the GPU runs them while the list below is recorded.
        job.produced = ++m_produced;
        HRESULT hr = m_ctx11->Signal(m_produced11.Get(), job.produced);
        if (FAILED(hr))
            return fail("the Direct3D 11 fence signal failed", hr);
        m_ctx11->Flush();
        const auto flushed = Clock::now();
        job.consumed = m_consumed + 1;
        if (!run(job))
            return false;
        m_consumed = job.consumed;
        const auto submitted = Clock::now();
        hr = m_ctx11->Wait(m_consumed11.Get(), job.consumed);
        if (FAILED(hr))
            return fail("the Direct3D 11 fence wait failed", hr);
        if (m_outputCopy) {
            m_ctx11->CopyResource(in.out, m_outputCopy.Get());
            m_outputCopy.Reset();
        }
        m_pendingReset = false;
        note(microseconds(flushed - start), microseconds(submitted - flushed), microseconds(Clock::now() - submitted));
        return true;
    }

    std::string name() const override { return m_name; }
    bool wantsSharedTextures() const override { return true; }
    UpscalerVendor vendor() const override { return UpscalerVendor::Fsr; }
    const char* failure() const override { return m_failure; }

private:
    struct Shared {
        ComPtr<ID3D11Texture2D> source; // the renderer's texture (held, so that its address stays unique)
        ComPtr<ID3D11Texture2D> copy;   // our shared twin when `source` is not shared itself
        ComPtr<ID3D12Resource> texture;
    };
    struct Job {
        ID3D12Resource *color = nullptr, *depth = nullptr, *motion = nullptr, *output = nullptr;
        Inputs in;
        bool reset = false;
        float frameMs = 16.7f;
        UINT64 produced = 0, consumed = 0;
    };
    struct Slot {
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        UINT64 value = 0; // of m_consumed12 when the GPU is done with it
        bool timed = false;
    };

    // Test aid, off by default: GSR_TEST_FSR_DEVICE_LOSS=<n> removes this device, and nothing else, at the n-th
    // evaluation of the process.
    void testLoss() const {
        static const char* const text = std::getenv("GSR_TEST_FSR_DEVICE_LOSS");
        static const long at = text ? std::strtol(text, nullptr, 10) : 0;
        static long count = 0;
        ComPtr<ID3D12Device5> device;
        if (at <= 0 || ++count != at || FAILED(m_dev12.As(&device)))
            return;
        std::fprintf(stderr, "[fsr] test: GSR_TEST_FSR_DEVICE_LOSS removes the Direct3D 12 device\n");
        device->RemoveDevice();
    }

    // Final: after a failure the state of AMD's runtime and of the queue is unknown, so nothing is evaluated any more.
    bool fail(const char* what, HRESULT hr) {
        const HRESULT lost = m_dev12->GetDeviceRemovedReason();
        if (FAILED(lost)) {
            what = "the Direct3D 12 device was removed";
            hr = lost;
        }
        m_failure = FAILED(lost) ? kDeviceLost : kFailed;
        std::fprintf(stderr, "[fsr] %s. %s\n", hresultText(what, hr).c_str(), m_failure);
        return false;
    }

    bool createQueue(std::string& status) {
        const D3D12_COMMAND_LIST_TYPE type =
            m_options.computeQueue ? D3D12_COMMAND_LIST_TYPE_COMPUTE : D3D12_COMMAND_LIST_TYPE_DIRECT;
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = type;
        qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        HRESULT hr = m_dev12->CreateCommandQueue(&qd, IID_PPV_ARGS(&m_queue));
        for (Slot& slot : m_slots) {
            if (SUCCEEDED(hr))
                hr = m_dev12->CreateCommandAllocator(type, IID_PPV_ARGS(&slot.allocator));
            if (SUCCEEDED(hr))
                hr = m_dev12->CreateCommandList(0, type, slot.allocator.Get(), nullptr, IID_PPV_ARGS(&slot.list));
            if (SUCCEEDED(hr))
                hr = slot.list->Close();
        }
        if (FAILED(hr)) {
            status = hresultText("FSR could not create a Direct3D 12 queue", hr);
            return false;
        }
        m_timing = runtimeFlags().upscaleTiming;
        if (m_timing && FAILED(createTimer()))
            m_timing = false;
        return true;
    }

    HRESULT createTimer() {
        D3D12_QUERY_HEAP_DESC hd{};
        hd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        hd.Count = kSlots * 2;
        HRESULT hr = m_dev12->CreateQueryHeap(&hd, IID_PPV_ARGS(&m_queries));
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = sizeof(UINT64) * kSlots * 2;
        rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (SUCCEEDED(hr))
            hr = m_dev12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                  nullptr, IID_PPV_ARGS(&m_readback));
        if (SUCCEEDED(hr))
            hr = m_queue->GetTimestampFrequency(&m_frequency);
        return hr;
    }

    bool createFences(std::string& status) {
        auto make = [this](ComPtr<ID3D12Fence>& f12, ComPtr<ID3D11Fence>& f11) {
            HRESULT hr = m_dev12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&f12));
            Handle shared;
            if (SUCCEEDED(hr))
                hr = m_dev12->CreateSharedHandle(f12.Get(), nullptr, GENERIC_ALL, nullptr, &shared.value);
            if (SUCCEEDED(hr))
                hr = m_dev11->OpenSharedFence(shared.value, IID_PPV_ARGS(&f11));
            return hr;
        };
        HRESULT hr = make(m_produced12, m_produced11);
        if (SUCCEEDED(hr))
            hr = make(m_consumed12, m_consumed11);
        if (FAILED(hr))
            status = hresultText("FSR could not share a fence with Direct3D 11", hr);
        return SUCCEEDED(hr);
    }

    bool createContext(std::string& status) {
        ffxCreateContextDescUpscaleVersion version{};
        version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
        version.version = FFX_UPSCALER_VERSION;
        ffxCreateBackendDX12Desc backend{};
        backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
        backend.header.pNext = &version.header;
        backend.device = m_dev12.Get();
        ffxCreateContextDescUpscale create{};
        create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
        create.header.pNext = &backend.header;
        create.maxRenderSize = {m_desc.renderW, m_desc.renderH};
        create.maxUpscaleSize = {m_desc.outW, m_desc.outH};
        create.flags = m_desc.depthInverted ? FFX_UPSCALE_ENABLE_DEPTH_INVERTED | FFX_UPSCALE_ENABLE_DEPTH_INFINITE : 0;
        if (m_options.autoExposure)
            create.flags |= FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
        if (m_options.gammaColor)
            create.flags |= FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
        if (m_options.debugChecks) {
            create.flags |= FFX_UPSCALE_ENABLE_DEBUG_CHECKING;
            create.fpMessage = runtimeMessage;
        }
        const ffxReturnCode_t code = m_api->create(&m_context, &create.header, nullptr);
        if (code != FFX_API_RETURN_OK) {
            m_context = nullptr;
            char text[96];
            std::snprintf(text, sizeof text, "FSR could not start on this GPU (code %u)", static_cast<unsigned>(code));
            status = text;
            return false;
        }
        m_version = fsr::contextVersion(*m_api, m_context);
        return true;
    }

    // The D3D12 view of a renderer texture: the texture itself when it was made shareable, else a shared twin that the
    // contents are copied through.
    ID3D12Resource* acquire(ID3D11Texture2D* texture, bool output) {
        auto it =
            std::find_if(m_shared.begin(), m_shared.end(), [&](const Shared& s) { return s.source.Get() == texture; });
        if (it == m_shared.end()) {
            if (m_shared.size() >= 12) { // textures were replaced without a new upscaler: drop the old ones
                waitIdle();
                m_shared.clear();
            }
            Shared s;
            s.source = texture;
            D3D11_TEXTURE2D_DESC desc{};
            texture->GetDesc(&desc);
            ID3D11Texture2D* shareable = texture;
            if ((desc.MiscFlags & kSharedFlags) != kSharedFlags) {
                desc.MiscFlags = kSharedFlags;
                desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
                desc.Usage = D3D11_USAGE_DEFAULT;
                desc.CPUAccessFlags = 0;
                if (FAILED(m_dev11->CreateTexture2D(&desc, nullptr, &s.copy)))
                    return nullptr;
                shareable = s.copy.Get();
            }
            ComPtr<IDXGIResource1> resource;
            Handle shared;
            if (FAILED(shareable->QueryInterface(IID_PPV_ARGS(&resource))) ||
                FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                    nullptr, &shared.value)) ||
                FAILED(m_dev12->OpenSharedHandle(shared.value, IID_PPV_ARGS(&s.texture))))
                return nullptr;
            m_shared.push_back(std::move(s));
            it = std::prev(m_shared.end());
        }
        if (it->copy && output)
            m_outputCopy = it->copy;
        else if (it->copy)
            m_ctx11->CopyResource(it->copy.Get(), texture);
        return it->texture.Get();
    }

    // Records and submits one upscale. False: nothing was submitted, so `consumed` will not be signalled.
    bool run(const Job& job) {
        const uint32_t index = m_next;
        Slot& slot = m_slots[index];
        if (!waitFor(slot.value))
            return fail("the GPU did not finish an earlier frame", E_FAIL);
        // Recording and submitting go on without an error after the device is gone, so it has to be asked.
        if (const HRESULT lost = m_dev12->GetDeviceRemovedReason(); FAILED(lost))
            return fail("the Direct3D 12 device was removed", lost);
        readTimer(index);
        HRESULT hr = slot.allocator->Reset();
        if (SUCCEEDED(hr))
            hr = slot.list->Reset(slot.allocator.Get(), nullptr);
        if (FAILED(hr))
            return fail("the command list reset failed", hr);
        ID3D12GraphicsCommandList* list = slot.list.Get();
        if (m_timing)
            list->EndQuery(m_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index * 2);
        transition(list, job, true);
        const ffxReturnCode_t code = dispatch(list, job);
        transition(list, job, false);
        if (m_timing) {
            list->EndQuery(m_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index * 2 + 1);
            list->ResolveQueryData(m_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index * 2, 2, m_readback.Get(),
                                   sizeof(UINT64) * index * 2);
        }
        hr = list->Close();
        if (code != FFX_API_RETURN_OK)
            return fail("the FSR dispatch failed", static_cast<HRESULT>(code));
        if (FAILED(hr))
            return fail("the command list is invalid", hr);
        hr = m_queue->Wait(m_produced12.Get(), job.produced);
        if (FAILED(hr))
            return fail("the Direct3D 12 fence wait failed", hr);
        ID3D12CommandList* lists[] = {list};
        m_queue->ExecuteCommandLists(1, lists);
        hr = m_queue->Signal(m_consumed12.Get(), job.consumed);
        if (FAILED(hr))
            return fail("the Direct3D 12 fence signal failed", hr);
        slot.value = job.consumed;
        slot.timed = m_timing;
        m_next = (index + 1) % kSlots;
        return true;
    }

    // Shared textures rest in COMMON, the state both APIs expect outside this list.
    static void transition(ID3D12GraphicsCommandList* list, const Job& job, bool enter) {
        ID3D12Resource* const textures[] = {job.color, job.depth, job.motion, job.output};
        std::array<D3D12_RESOURCE_BARRIER, 4> barriers{};
        for (size_t i = 0; i < barriers.size(); ++i) {
            const D3D12_RESOURCE_STATES used =
                i == 3 ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            barriers[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barriers[i].Transition.pResource = textures[i];
            barriers[i].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            barriers[i].Transition.StateBefore = enter ? D3D12_RESOURCE_STATE_COMMON : used;
            barriers[i].Transition.StateAfter = enter ? used : D3D12_RESOURCE_STATE_COMMON;
        }
        list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    }

    ffxReturnCode_t dispatch(ID3D12GraphicsCommandList* list, const Job& job) {
        ffxDispatchDescUpscale d{};
        d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
        d.commandList = list;
        d.color = ffxApiGetResourceDX12(job.color, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        d.depth = ffxApiGetResourceDX12(job.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        d.motionVectors = ffxApiGetResourceDX12(job.motion, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        d.output = ffxApiGetResourceDX12(job.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        // Same conventions as the renderer's: jitter in render pixels as it was applied to the geometry (+x right,
        // +y down), motion from the current pixel to its previous position without jitter.
        d.jitterOffset = {job.in.jitterX, job.in.jitterY};
        d.motionVectorScale = {job.in.mvScaleX, job.in.mvScaleY};
        d.renderSize = {m_desc.renderW, m_desc.renderH};
        d.upscaleSize = {m_desc.outW, m_desc.outH};
        d.enableSharpening = false; // sr_combined sharpens the picture of either vendor
        d.frameTimeDelta = job.frameMs;
        d.preExposure = 1.0f;
        d.reset = job.reset;
        d.cameraNear = job.in.cameraNear > 0 ? job.in.cameraNear : kDefaultNear;
        d.cameraFar = FLT_MAX;
        d.cameraFovAngleVertical = job.in.cameraFovY > 0 ? job.in.cameraFovY : kDefaultFovY;
        d.viewSpaceToMetersFactor = 1.0f / kWorldUnitsPerMetre;
        d.flags = m_options.gammaColor ? FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB : 0;
        return m_api->dispatch(&m_context, &d.header);
    }

    bool waitFor(UINT64 value) {
        if (!m_consumed12 || m_consumed12->GetCompletedValue() >= value)
            return true;
        const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event)
            return false;
        const bool done = SUCCEEDED(m_consumed12->SetEventOnCompletion(value, event)) &&
                          WaitForSingleObject(event, 5000) == WAIT_OBJECT_0;
        CloseHandle(event);
        return done;
    }
    void waitIdle() {
        if (!m_consumed)
            return;
        m_ctx11->Flush(); // the D3D12 queue may still wait for a signal that sits in the D3D11 context
        waitFor(m_consumed);
    }

    void readTimer(uint32_t index) {
        Slot& slot = m_slots[index];
        if (!slot.timed)
            return;
        slot.timed = false;
        const D3D12_RANGE range{sizeof(UINT64) * index * 2, sizeof(UINT64) * (index * 2 + 2)};
        void* data = nullptr;
        if (FAILED(m_readback->Map(0, &range, &data)))
            return;
        const UINT64* t = static_cast<const UINT64*>(data) + index * 2;
        if (t[1] > t[0] && m_frequency)
            m_gpuMs.push_back(
                static_cast<float>(1000.0 * static_cast<double>(t[1] - t[0]) / static_cast<double>(m_frequency)));
        const D3D12_RANGE none{0, 0};
        m_readback->Unmap(0, &none);
    }

    // GSR_UPSCALE_TIMING=1: medians every 300 evaluations.
    void note(double flushUs, double recordUs, double waitUs) {
        if (!m_timing)
            return;
        m_flushUs.push_back(static_cast<float>(flushUs));
        m_recordUs.push_back(static_cast<float>(recordUs));
        m_waitUs.push_back(static_cast<float>(waitUs));
        if (m_flushUs.size() < 300)
            return;
        auto median = [](std::vector<float>& v) {
            if (v.empty())
                return 0.0f;
            std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
            const float m = v[v.size() / 2];
            v.clear();
            return m;
        };
        const float gpu = median(m_gpuMs), flush = median(m_flushUs), record = median(m_recordUs),
                    wait = median(m_waitUs);
        std::fprintf(stderr,
                     "[fsr] %s, medians of 300: gpu %.3f ms; cpu copy+flush %.0f us, record+submit %.0f us, wait %.0f "
                     "us\n",
                     m_name.c_str(), gpu, flush, record, wait);
    }

    Desc m_desc;
    FsrOptions m_options;
    const fsr::Api* m_api = nullptr;
    ffxContext m_context = nullptr;
    std::string m_name, m_version;
    ComPtr<ID3D11Device5> m_dev11;
    ComPtr<ID3D11DeviceContext4> m_ctx11;
    ComPtr<ID3D12Device> m_dev12;
    ComPtr<ID3D12CommandQueue> m_queue;
    ComPtr<ID3D12Fence> m_produced12, m_consumed12;
    ComPtr<ID3D11Fence> m_produced11, m_consumed11;
    UINT64 m_produced = 0, m_consumed = 0;
    std::array<Slot, kSlots> m_slots;
    uint32_t m_next = 0;
    std::vector<Shared> m_shared;
    ComPtr<ID3D11Texture2D> m_outputCopy; // set while an evaluation writes the twin of a texture that is not shared
    bool m_pendingReset = true, m_haveTime = false;
    Clock::time_point m_lastTime;
    const char* m_failure = nullptr;
    bool m_timing = false;
    ComPtr<ID3D12QueryHeap> m_queries;
    ComPtr<ID3D12Resource> m_readback;
    UINT64 m_frequency = 0;
    std::vector<float> m_gpuMs, m_flushUs, m_recordUs, m_waitUs;
};

// Whether the adapter runs Direct3D 12. Asked by the settings page, so the answer is kept per adapter.
bool supportsD3D12(IDXGIAdapter* adapter) {
    static std::mutex mutex;
    static LUID known{};
    static bool haveKnown = false, supported = false;
    DXGI_ADAPTER_DESC desc{};
    if (!adapter || FAILED(adapter->GetDesc(&desc)))
        return false;
    const std::lock_guard<std::mutex> lock(mutex);
    if (!haveKnown || known.LowPart != desc.AdapterLuid.LowPart || known.HighPart != desc.AdapterLuid.HighPart) {
        supported = SUCCEEDED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr));
        known = desc.AdapterLuid;
        haveKnown = true;
    }
    return supported;
}
} // namespace

FsrOptions fsrOptions() {
    FsrOptions options;
    options.debugChecks = runtimeFlags().dlssLog;
    if (const char* value = std::getenv("DRAKAN_FSR_QUEUE"))
        options.computeQueue = std::string_view(value) == "compute";
    return options;
}

bool fsrAvailable(ID3D11Device* dev, std::string& status) {
    std::string reason;
    if (!fsr::present(fsr::Effect::Upscaler, reason)) {
        status = "FSR unavailable: " + reason;
        return false;
    }
    const ComPtr<IDXGIAdapter> adapter = adapterOf(dev);
    if (!supportsD3D12(adapter.Get())) {
        status = "FSR unavailable: " + adapterName(adapter.Get()) + " does not run Direct3D 12";
        return false;
    }
    status = "FSR candidate on " + adapterName(adapter.Get());
    return true;
}

std::unique_ptr<Upscaler> createFsrUpscaler(ID3D11Device* dev, ID3D11DeviceContext* ctx, const Upscaler::Desc& desc,
                                            std::string& status, const FsrOptions& options) {
    if (!fsrAvailable(dev, status))
        return nullptr;
    auto upscaler = std::make_unique<FsrUpscaler>();
    if (!upscaler->init(dev, ctx, desc, options, status))
        return nullptr;
    return upscaler;
}
std::unique_ptr<Upscaler> createFsrUpscaler(ID3D11Device* dev, ID3D11DeviceContext* ctx, const Upscaler::Desc& desc,
                                            std::string& status) {
    return createFsrUpscaler(dev, ctx, desc, status, fsrOptions());
}
} // namespace gsr
