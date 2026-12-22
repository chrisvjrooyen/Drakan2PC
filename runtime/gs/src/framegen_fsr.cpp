// FSR Frame Generation through AMD's FidelityFX runtime (fsr_runtime.h loads the signed DLLs). AMD's replacement swap
// chain shows and paces the images; the runtime picks the version: the machine learning one on the cards that have it,
// else FSR 3.1's analytical one, which runs on any Direct3D 12 card. One image is generated for each of the game's.
//
// Order of a frame, all under one frame id that grows by one: configure, prepare (depth, motion, camera), and the
// generation itself, which the swap chain asks for inside Present. The runtime's contexts are not thread-safe: they are
// used on the present thread, and on the window thread only while no present is in flight.
//
// The call order was checked against VODKA's fsrfg.rs (GPL-3.0, see THIRD_PARTY.md).
#include "framegen_generator.h"
#include "fsr_runtime.h"

#include "api/include/dx12/ffx_api_dx12.h"
#include "framegeneration/include/dx12/ffx_api_framegeneration_dx12.h"
#include "framegeneration/include/ffx_framegeneration.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>

using Microsoft::WRL::ComPtr;

namespace gsr::framegen {
namespace {

// The game's units are centimetres or close to them; the runtime only scales its depth tolerance with this.
constexpr float kViewToMeters = 0.01f;

void message(uint32_t type, const wchar_t* text) {
    static std::atomic<unsigned> count{0};
    if (count.fetch_add(1) < 20)
        std::fprintf(stderr, "[fsr] %s: %ls\n", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", text);
}

FfxApiResource shared(ID3D12Resource* resource) {
    return ffxApiGetResourceDX12(resource, FFX_API_RESOURCE_STATE_COMMON);
}
FfxApiRect2D rect(const Rect& r) {
    return {int32_t(r.x), int32_t(r.y), int32_t(r.width), int32_t(r.height)};
}

class FsrGenerator final : public Generator12 {
public:
    FsrGenerator(const fsr::Api& api, ComPtr<ID3D12Device> device, ComPtr<IDXGIFactory4> factory,
                 ComPtr<ID3D12CommandQueue> queue)
        : m_api(api), m_device(std::move(device)), m_factory(std::move(factory)), m_queue(std::move(queue)) {}
    ~FsrGenerator() override { destroyContexts(); }

    ID3D12Device* device() const override { return m_device.Get(); }
    ID3D12CommandQueue* queue() const override { return m_queue.Get(); }

    HRESULT createSwapChain(HWND window, const DXGI_SWAP_CHAIN_DESC1& desc, ComPtr<IDXGISwapChain3>& chain) override {
        destroyContexts();
        m_stopped = false;
        setFailure({});
        DXGI_SWAP_CHAIN_DESC1 copy = desc;
        ComPtr<IDXGISwapChain4> replacement;
        ffxCreateContextDescFrameGenerationSwapChainVersionDX12 version{};
        version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12;
        version.version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION;
        ffxCreateContextDescFrameGenerationSwapChainForHwndDX12 create{};
        create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12;
        create.header.pNext = &version.header;
        create.swapchain = replacement.GetAddressOf();
        create.hwnd = window;
        create.desc = &copy;
        create.dxgiFactory = m_factory.Get();
        create.gameQueue = m_queue.Get();
        if (const auto result = m_api.create(&m_chainContext, &create.header, nullptr); result != FFX_API_RETURN_OK) {
            std::fprintf(stderr, "[framegen] FSR swap chain: result %u\n", unsigned(result));
            m_chainContext = nullptr;
            return E_FAIL;
        }
        m_factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
        m_enabled = false;
        const HRESULT hr = replacement.As(&chain);
        m_chain = chain.Get(); // the presenter keeps it until swapChainReleased
        return hr;
    }

    void suspend() override {
        if (m_chainContext && !lost()) {
            ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 wait{};
            wait.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12;
            check("waiting for the last images", m_api.dispatch(&m_chainContext, &wait.header));
        }
        // Off first: the swap chain must not call into a context that is gone. Its size belongs to the old window.
        if (m_context) {
            configure(nullptr); // also after a failure
            m_api.destroy(&m_context, nullptr);
            m_context = nullptr;
        }
    }
    void swapChainReleased() override { destroyContexts(); }
    void setReflex(Reflex) override {} // NVIDIA's; FSR's swap chain paces by itself

    void begin(const GeneratorFrame& frame) override {
        ++m_frame;
        m_ready = false;
        if (m_stopped)
            return;
        pace(frame);
        if (frame.generate && !m_context && !createContext(frame))
            return;
        if (!m_context)
            return;
        m_ready = configure(frame.generate ? &frame : nullptr) && frame.generate;
    }

    void record(ID3D12GraphicsCommandList* list, const GeneratorFrame& frame) override {
        if (!m_ready)
            return;
        const auto& camera = frame.camera;
        ffxDispatchDescFrameGenerationPrepareV2 prepare{};
        prepare.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
        prepare.frameID = m_frame;
        prepare.commandList = list;
        prepare.renderSize = {frame.guides.width, frame.guides.height};
        prepare.jitterOffset = {camera.jitterPixels[0], camera.jitterPixels[1]};
        prepare.motionVectorScale = {frame.motionScale[0] * frame.guides.width,
                                     frame.motionScale[1] * frame.guides.height};
        prepare.frameTimeDelta = frame.frameMs;
        prepare.reset = frame.reset;
        prepare.cameraNear = camera.nearPlane;
        prepare.cameraFar = camera.farPlane;
        prepare.cameraFovAngleVertical = camera.verticalFov;
        prepare.viewSpaceToMetersFactor = kViewToMeters;
        prepare.depth = shared(frame.depth);
        prepare.motionVectors = shared(frame.motion);
        std::copy_n(camera.cameraPosition, 3, prepare.cameraPosition);
        std::copy_n(camera.cameraUp, 3, prepare.cameraUp);
        std::copy_n(camera.cameraRight, 3, prepare.cameraRight);
        std::copy_n(camera.cameraForward, 3, prepare.cameraForward);
        m_ready = check("preparation", m_api.dispatch(&m_context, &prepare.header));
        m_reset = frame.reset;
    }

    PresentResult present(IDXGISwapChain3* chain, UINT interval, UINT flags, const GeneratorFrame&) override {
        PresentResult result;
        m_generated = 0;
        result.hr = chain->Present(interval, flags);
        // The swap chain calls generate() below inside Present for the image it then shows before the game's own.
        result.shown = 1 + m_generated;
        return result;
    }

    std::string failure() const override {
        std::lock_guard lock(m_textMutex);
        return m_failure;
    }
    std::string diagnosis() const override {
        std::lock_guard lock(m_textMutex);
        return m_version.empty() ? std::string() : "FSR " + m_version;
    }

private:
    static ffxReturnCode_t generate(ffxDispatchDescFrameGeneration* params, void* self) {
        auto& g = *static_cast<FsrGenerator*>(self);
        params->reset = params->reset || g.m_reset;
        if (g.m_stopped)
            return FFX_API_RETURN_ERROR_RUNTIME_ERROR;
        const auto result = g.m_api.dispatch(&g.m_context, &params->header);
        if (g.check("generation", result))
            g.m_generated = std::max(1u, params->numGeneratedFrames);
        return result;
    }
    bool lost() const { return FAILED(m_device->GetDeviceRemovedReason()); }
    void setFailure(std::string text) {
        std::lock_guard lock(m_textMutex);
        m_failure = std::move(text);
    }
    // The first error ends frame generation: AMD's runtime does not recover, and the next call may end the game.
    bool check(const char* what, ffxReturnCode_t result) {
        if (result == FFX_API_RETURN_OK)
            return true;
        if (!m_stopped.exchange(true))
            setFailure(lost() ? std::string("the graphics device stopped during FSR Frame Generation")
                              : std::string("FSR Frame Generation stopped (") + what + ", result " +
                                    std::to_string(result) + ")");
        return false;
    }

    bool createContext(const GeneratorFrame& frame) {
        ffxCreateBackendDX12Desc backend{};
        backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
        backend.device = m_device.Get();
        ffxCreateContextDescFrameGenerationHudless hudless{};
        hudless.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_HUDLESS;
        hudless.header.pNext = &backend.header;
        hudless.hudlessBackBufferFormat = ffxApiGetSurfaceFormatDX12(frame.hudless->GetDesc().Format);
        ffxCreateContextDescFrameGenerationVersion version{};
        version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
        version.header.pNext = &hudless.header;
        version.version = FFX_FRAMEGENERATION_VERSION;
        ffxCreateContextDescFrameGeneration create{};
        create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
        create.header.pNext = &version.header;
        create.displaySize = {frame.window.width, frame.window.height};
        create.maxRenderSize = create.displaySize; // guideSize never exceeds it
        create.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
        create.flags = FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED;
        if (frame.camera.infiniteFar)
            create.flags |= FFX_FRAMEGENERATION_ENABLE_DEPTH_INFINITE;
        if (std::getenv("GSR_FRAMEGEN_LOG"))
            create.flags |= FFX_FRAMEGENERATION_ENABLE_DEBUG_CHECKING;
        if (const auto result = m_api.create(&m_context, &create.header, nullptr); result != FFX_API_RETURN_OK) {
            m_context = nullptr;
            return check("start", result);
        }
        std::lock_guard lock(m_textMutex);
        m_version = fsr::contextVersion(m_api, m_context);
        std::fprintf(stderr, "[framegen] FSR Frame Generation %s: %ux%u from %ux%u guides\n", m_version.c_str(),
                     frame.window.width, frame.window.height, frame.guides.width, frame.guides.height);
        return true;
    }

    void pace(const GeneratorFrame& frame) {
        static const char* const test = std::getenv("GSR_FRAMEGEN_FSR_PACING"); // margin,variance,hybrid,wait
        FfxApiSwapchainFramePacingTuning tuning{};
        tuning.varianceFactor = 0.1f;
        tuning.hybridSpinTime = 2;
        tuning.safetyMarginInMs = m_pacing.frame(frame.held, frame.frameMs / 2);
        if (test) {
            int hybrid = 0, wait = 0;
            float margin = -1;
            std::sscanf(test, "%f,%f,%d,%d", &margin, &tuning.varianceFactor, &hybrid, &wait);
            if (margin >= 0)
                tuning.safetyMarginInMs = margin;
            tuning.allowHybridSpin = hybrid != 0;
            tuning.allowWaitForSingleObjectOnFence = wait != 0;
        }
        if (tuning.safetyMarginInMs == m_margin)
            return;
        ffxConfigureDescFrameGenerationSwapChainKeyValueDX12 config{};
        config.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_KEYVALUE_DX12;
        config.key = FFX_API_CONFIGURE_FG_SWAPCHAIN_KEY_FRAMEPACINGTUNING;
        config.ptr = &tuning;
        if (check("pacing", m_api.configure(&m_chainContext, &config.header)))
            m_margin = tuning.safetyMarginInMs;
    }

    // Null: generation off.
    bool configure(const GeneratorFrame* frame) {
        if (!frame && !m_enabled)
            return true;
        static const bool onlyGenerated = std::getenv("GSR_FRAMEGEN_ONLY_GENERATED") != nullptr;
        ffxConfigureDescFrameGeneration config{};
        config.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
        config.swapChain = m_chain;
        config.frameGenerationEnabled = frame != nullptr;
        config.frameGenerationCallback = frame ? &FsrGenerator::generate : nullptr;
        config.frameGenerationCallbackUserContext = frame ? this : nullptr;
        config.onlyPresentGenerated = frame && onlyGenerated;
        config.frameID = m_frame;
        if (frame) {
            config.HUDLessColor = shared(frame->hudless);
            config.generationRect = rect(frame->view);
        }
        m_enabled = frame != nullptr;
        if (!check("configuration", m_api.configure(&m_context, &config.header)))
            return false;
        if (!m_messages && std::getenv("GSR_FRAMEGEN_LOG")) {
            m_messages = true;
            ffxConfigureDescGlobalDebug debug{};
            debug.header.type = FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG;
            debug.effectId = FFX_API_EFFECT_ID_FRAMEGENERATION;
            debug.fpMessage = &message;
            debug.debugLevel = FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_WARNINGS;
            if (m_api.configure(&m_context, &debug.header) != FFX_API_RETURN_OK) // only the messages are missing then
                std::fprintf(stderr, "[framegen] FSR gives no messages\n");
        }
        return !m_stopped;
    }

    void destroyContexts() {
        if (m_context)
            m_api.destroy(&m_context, nullptr);
        if (m_chainContext) // after the last reference to the swap chain is gone
            m_api.destroy(&m_chainContext, nullptr);
        m_context = m_chainContext = nullptr;
        m_chain = nullptr;
        m_enabled = false;
        m_margin = -1;
        m_pacing = {};
    }

    const fsr::Api& m_api;
    ComPtr<ID3D12Device> m_device;
    ComPtr<IDXGIFactory4> m_factory;
    ComPtr<ID3D12CommandQueue> m_queue;
    ffxContext m_chainContext = nullptr, m_context = nullptr;
    IDXGISwapChain3* m_chain = nullptr; // the presenter's
    uint64_t m_frame = 0;
    PacingMargin m_pacing;
    float m_margin = -1; // the one the swap chain has, -1 = not set yet
    uint32_t m_generated = 0;
    std::atomic<bool> m_stopped{false};
    bool m_enabled = false, m_ready = false, m_reset = false, m_messages = false;
    mutable std::mutex m_textMutex;
    std::string m_failure, m_version;
};

class FsrLibrary final : public Library {
public:
    void load(LUID adapter) override {
        Support result;
        m_adapter = adapter;
        result.available = start(adapter, result);
        result.known = true;
        std::fprintf(stderr, "[framegen] FSR Frame Generation: %s\n",
                     result.available ? ("available, " + m_versions).c_str() : result.reason.c_str());
        std::lock_guard lock(m_mutex);
        m_support = std::move(result);
    }
    Support support() const override {
        std::lock_guard lock(m_mutex);
        return m_support;
    }
    Generator12* generator(std::string& status) override {
        if (m_generator && FAILED(m_generator->device()->GetDeviceRemovedReason())) { // on again after a lost device
            m_generator.reset();
            Support again;
            if (!start(m_adapter, again)) { // the ray tracing or another user still holds the lost one
                status = "the graphics device was lost. Restart the game to use FSR Frame Generation again";
                return nullptr;
            }
        }
        if (!m_generator)
            status = "AMD's runtime did not start";
        return m_generator.get();
    }
    void shutdown() override {
        m_generator.reset();
        std::lock_guard lock(m_mutex);
        m_support = {true, false, 2, "FSR was shut down"};
    }

private:
    bool start(LUID luid, Support& support) {
        const fsr::Api* api = fsr::load(fsr::Effect::FrameGeneration, support.reason);
        if (!api)
            return false;
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter1> adapter;
        ComPtr<ID3D12Device> device;
        ComPtr<ID3D12CommandQueue> queue;
        D3D12_COMMAND_QUEUE_DESC desc{};
        desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) ||
            FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter))) ||
            FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))) ||
            FAILED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)))) {
            support.reason = "Direct3D 12 is not available";
            return false;
        }
        const auto found = fsr::versions(*api, FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, device.Get());
        if (found.empty()) {
            support.reason = "AMD's runtime has no frame generation for this card";
            return false;
        }
        m_versions.clear();
        for (const auto& version : found)
            m_versions += (m_versions.empty() ? "" : ", ") + version.name;
        support.maxMultiplier = 2;
        m_generator = std::make_unique<FsrGenerator>(*api, device, factory, queue);
        return true;
    }
    mutable std::mutex m_mutex;
    Support m_support;
    LUID m_adapter{};
    std::string m_versions;
    std::unique_ptr<FsrGenerator> m_generator;
};
} // namespace

std::unique_ptr<Library> createFsrLibrary() {
    return std::make_unique<FsrLibrary>();
}

} // namespace gsr::framegen
