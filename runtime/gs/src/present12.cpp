// See present12.h.
#include "present12.h"

#include "thread_name.h"

#include <gsr/latency.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace gsr::framegen {
namespace {
constexpr const char* kDeviceLost = "the graphics device stopped";
constexpr DXGI_FORMAT kWindowFormat = DXGI_FORMAT_R8G8B8A8_UNORM; // as the Direct3D 11 swap chain

struct Handle {
    HANDLE value = nullptr;
    ~Handle() {
        if (value)
            CloseHandle(value);
    }
};

std::string withCode(const char* what, HRESULT hr) {
    char text[160];
    std::snprintf(text, sizeof text, "%s (0x%08lx)", what, static_cast<unsigned long>(hr));
    return text;
}
D3D12_RESOURCE_BARRIER transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = from;
    barrier.Transition.StateAfter = to;
    return barrier;
}
} // namespace

bool SharedTexture::create(ID3D11Device* device11, ID3D12Device* device12, Size wanted, DXGI_FORMAT format) {
    reset();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = wanted.width;
    desc.Height = wanted.height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = format;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    ComPtr<IDXGIResource1> resource;
    Handle shared;
    if (FAILED(device11->CreateTexture2D(&desc, nullptr, &texture11)) ||
        FAILED(device11->CreateRenderTargetView(texture11.Get(), nullptr, &target)) ||
        FAILED(device11->CreateShaderResourceView(texture11.Get(), nullptr, &view)) ||
        FAILED(texture11.As(&resource)) ||
        FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr,
                                            &shared.value)) ||
        FAILED(device12->OpenSharedHandle(shared.value, IID_PPV_ARGS(&texture12)))) {
        reset();
        return false;
    }
    size = wanted;
    return true;
}

std::unique_ptr<Presenter12> Presenter12::create(const Desc& desc, Generator12& generator, std::string& status) {
    std::unique_ptr<Presenter12> presenter(new Presenter12(generator));
    if (!presenter->start(desc, status))
        return nullptr;
    return presenter;
}

bool Presenter12::start(const Desc& desc, std::string& status) {
    m_window = desc.window;
    m_size = desc.size;
    ComPtr<ID3D11DeviceContext> context = desc.context;
    if (FAILED(desc.device->QueryInterface(IID_PPV_ARGS(&m_device11))) || FAILED(context.As(&m_context11))) {
        status = "this Windows version cannot share images between Direct3D 11 and 12";
        return false;
    }
    ID3D12Device* device = m_generator.device();
    Handle shared;
    if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&m_ready12))) ||
        FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_done12))) ||
        FAILED(device->CreateSharedHandle(m_ready12.Get(), nullptr, GENERIC_ALL, nullptr, &shared.value)) ||
        FAILED(m_device11->OpenSharedFence(shared.value, IID_PPV_ARGS(&m_ready11)))) {
        status = "the graphics driver cannot share fences between Direct3D 11 and 12";
        return false;
    }
    ComPtr<IDXGIFactory5> factory;
    BOOL tearing = FALSE;
    if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof tearing)))
        m_tearing = tearing != FALSE;
    for (Window& window : m_windows)
        if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&window.allocator))) ||
            FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, window.allocator.Get(), nullptr,
                                             IID_PPV_ARGS(&window.list))) ||
            FAILED(window.list->Close())) {
            status = "a Direct3D 12 command list could not be made";
            return false;
        }
    if (!createImages(status))
        return false;
    // No frame-latency waitable: the generator owns the pacing of this swap chain (Streamline waits on the one waitable
    // object a swap chain has, and two waiters would take each other's signals).
    DXGI_SWAP_CHAIN_DESC1 chain{};
    chain.Width = m_size.width;
    chain.Height = m_size.height;
    chain.Format = kWindowFormat;
    chain.SampleDesc.Count = 1;
    chain.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    chain.BufferCount = UINT(m_backBuffers.size());
    chain.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    chain.Flags = m_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;
    if (const HRESULT hr = m_generator.createSwapChain(m_window, chain, m_chain); FAILED(hr)) {
        m_chain.Reset();
        status = withCode("the window refused the Direct3D 12 swap chain", hr);
        return false;
    }
    if (!openBackBuffers()) {
        status = "the Direct3D 12 swap chain gave no images";
        return false;
    }
    m_thread = std::thread([this] { presentLoop(); });
    if (std::getenv("GSR_FRAMEGEN_DISPLAY"))
        m_watch = std::thread([this] { watchDisplay(); });
    return true;
}

bool Presenter12::createImages(std::string& status) {
    m_windowRing.clear();
    m_worldRing.clear();
    m_windowIndex = m_worldIndex = m_worldLatest = WindowRing::kNone;
    for (World& world : m_worlds)
        world = {}; // made by the first world that needs them
    for (Window& window : m_windows) {
        window.interfaceAlpha.reset(); // made by the first image that needs it
        window.interfaceDrawn = false;
        if (!window.image.create(m_device11.Get(), m_generator.device(), m_size, kWindowFormat)) {
            status = "not enough graphics memory for the shared window images";
            return false;
        }
    }
    return true;
}

bool Presenter12::openBackBuffers() {
    for (UINT i = 0; i < m_backBuffers.size(); ++i)
        if (FAILED(m_chain->GetBuffer(i, IID_PPV_ARGS(&m_backBuffers[i]))))
            return false;
    return true;
}

Presenter12::~Presenter12() {
    m_stopWatch = true;
    if (m_watch.joinable())
        m_watch.join();
    waitIdle();
    if (m_thread.joinable()) {
        {
            std::lock_guard lock(m_mutex);
            m_stop = true;
        }
        m_wake.notify_all();
        m_thread.join();
    }
    if (m_chain) {
        m_generator.suspend();
        waitIdle();
        for (auto& buffer : m_backBuffers)
            buffer.Reset();
        m_chain.Reset();
        m_generator.swapChainReleased();
    }
}

bool Presenter12::waitIdle() {
    {
        std::unique_lock lock(m_mutex);
        // A present can take as long as the display needs; one that takes seconds is stuck and is left behind.
        if (!m_idle.wait_for(lock, std::chrono::seconds(5), [&] { return m_jobs.empty() && !m_busy; }))
            return false;
    }
    ComPtr<ID3D12Fence> fence;
    if (!m_generator.queue() ||
        FAILED(m_generator.device()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) ||
        FAILED(m_generator.queue()->Signal(fence.Get(), 1)))
        return false;
    Handle event{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    return event.value && SUCCEEDED(fence->SetEventOnCompletion(1, event.value)) &&
           WaitForSingleObject(event.value, 3000) == WAIT_OBJECT_0;
}

// ---- the world's images
// ----------------------------------------------------------------------------------------------

bool Presenter12::beginWorld(Size guides, WorldTargets& targets) {
    m_worldIndex = m_worldRing.acquire(m_done12->GetCompletedValue(), m_worldLatest);
    if (m_worldIndex == WorldRing::kNone)
        return false;
    World& world = m_worlds[m_worldIndex];
    world.info = {};
    ID3D12Device* device = m_generator.device();
    if ((world.hudless.size != m_size && !world.hudless.create(m_device11.Get(), device, m_size, kWindowFormat)) ||
        (world.depth.size != guides && !world.depth.create(m_device11.Get(), device, guides, DXGI_FORMAT_R32_FLOAT)) ||
        (world.motion.size != guides &&
         !world.motion.create(m_device11.Get(), device, guides, DXGI_FORMAT_R16G16_FLOAT))) {
        m_worldIndex = WorldRing::kNone;
        fail("not enough graphics memory for frame generation");
        return false;
    }
    targets = {world.hudless.target.Get(), world.depth.target.Get(), world.motion.target.Get()};
    return true;
}

void Presenter12::endWorld(const WorldInfo& info) {
    if (m_worldIndex == WorldRing::kNone)
        return;
    m_worlds[m_worldIndex].info = info;
    m_worldLatest = m_worldIndex;
    m_worldIndex = WorldRing::kNone;
}

const Presenter12::WorldInfo* Presenter12::world(uint64_t epoch) const {
    if (epoch)
        for (const World& world : m_worlds)
            if (world.info.epoch == epoch)
                return &world.info;
    return nullptr;
}

// ---- the window image
// ------------------------------------------------------------------------------------------------

ID3D11RenderTargetView* Presenter12::windowImage() {
    if (m_windowIndex == WindowRing::kNone)
        m_windowIndex = m_windowRing.acquire(m_done12->GetCompletedValue());
    return m_windowIndex == WindowRing::kNone ? nullptr : m_windows[m_windowIndex].image.target.Get();
}

HANDLE Presenter12::waitHandle() {
    if (m_windowIndex != WindowRing::kNone || m_windowRing.acquire(m_done12->GetCompletedValue()) != WindowRing::kNone)
        return nullptr;
    if (m_ready12->GetCompletedValue() >= m_value) // everything drawn so far is finished: the wait is not the GPU's
        m_held = true;
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (event && FAILED(m_done12->SetEventOnCompletion(m_windowRing.nextFree(), event))) {
        CloseHandle(event);
        event = nullptr;
    }
    return event;
}

bool Presenter12::interfacePass(uint64_t worldEpoch, InterfacePass& pass) {
    if (m_windowIndex == WindowRing::kNone || !worldEpoch || !m_generator.wantsInterface())
        return false;
    Window& window = m_windows[m_windowIndex];
    for (World& world : m_worlds) {
        if (world.info.epoch != worldEpoch)
            continue;
        // Without the memory for it the generator does without.
        if (window.interfaceAlpha.size != m_size &&
            !window.interfaceAlpha.create(m_device11.Get(), m_generator.device(), m_size, DXGI_FORMAT_R8_UNORM))
            return false;
        pass = {window.image.view.Get(), world.hudless.view.Get(), window.interfaceAlpha.target.Get()};
        window.interfaceDrawn = true;
        return true;
    }
    return false;
}

bool Presenter12::present(GeneratorFrame frame, uint64_t worldEpoch, bool vsync) {
    if (m_windowIndex == WindowRing::kNone)
        return false;
    Job job;
    job.window = m_windowIndex;
    job.ready = job.done = ++m_value;
    job.vsync = vsync;
    frame.window = m_size;
    if (frame.generate) {
        frame.generate = false;
        for (uint32_t i = 0; i < kWorlds; ++i) {
            World& world = m_worlds[i];
            if (world.info.epoch != worldEpoch)
                continue;
            frame.generate = true;
            frame.view = world.info.view;
            frame.hudless = world.hudless.texture12.Get();
            if (m_windows[job.window].interfaceDrawn)
                frame.interfaceAlpha = m_windows[job.window].interfaceAlpha.texture12.Get();
            frame.depth = world.depth.texture12.Get();
            frame.motion = world.motion.texture12.Get();
            frame.guides = world.info.guides;
            frame.motionScale[0] = world.info.motionScale[0];
            frame.motionScale[1] = world.info.motionScale[1];
            frame.camera = world.info.camera;
            m_worldRing.handOver(i, job.done);
            break;
        }
    }
    m_windows[job.window].interfaceDrawn = false;
    frame.held = std::exchange(m_held, false);
    job.frame = frame;
    m_windowRing.handOver(job.window, job.done);
    m_windowIndex = WindowRing::kNone;
    const HRESULT hr = m_context11->Signal(m_ready11.Get(), job.ready);
    m_context11->Flush();
    if (FAILED(hr)) {
        m_done12->Signal(job.done); // nothing will be shown: the images are free again
        fail(withCode(kDeviceLost, hr));
        return false;
    }
    {
        std::lock_guard lock(m_mutex);
        m_jobs.push_back(job);
    }
    m_wake.notify_one();
    return true;
}

bool Presenter12::resize(Size size, std::string& status) {
    if (size == m_size)
        return true;
    if (!waitIdle()) {
        status = "the last image did not finish";
        return false;
    }
    m_generator.suspend();
    waitIdle();
    for (auto& buffer : m_backBuffers)
        buffer.Reset();
    m_size = size;
    if (!createImages(status))
        return false;
    const HRESULT hr = m_chain->ResizeBuffers(0, size.width, size.height, DXGI_FORMAT_UNKNOWN,
                                              m_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u);
    if (FAILED(hr) || !openBackBuffers()) {
        status = withCode("the Direct3D 12 swap chain could not be resized", hr);
        return false;
    }
    return true;
}

// ---- present thread
// --------------------------------------------------------------------------------------------------

void Presenter12::presentLoop() {
    nameCurrentThread(L"GSR present 12");
    std::unique_lock lock(m_mutex);
    bool behind = false; // the next image came before the last one was shown
    for (;;) {
        m_wake.wait(lock, [&] { return m_stop || !m_jobs.empty(); });
        if (m_jobs.empty())
            return;
        Job job = m_jobs.front();
        m_jobs.pop_front();
        if (behind && m_ready12->GetCompletedValue() >= job.ready)
            job.frame.held = true;
        m_busy = true;
        lock.unlock();
        run(job);
        lock.lock();
        m_busy = false;
        behind = !m_jobs.empty();
        if (!behind)
            m_idle.notify_all();
    }
}

void Presenter12::run(const Job& job) {
    Window& window = m_windows[job.window];
    ID3D12CommandQueue* queue = m_generator.queue();
    const auto give = [&](const char* what, HRESULT hr) {
        m_done12->Signal(job.done);
        fail(withCode(what, hr));
    };
    // The vendor libraries go on for a while after the device is lost and say that all is well: ask the device.
    ID3D12Device* device = m_generator.device();
    if (const HRESULT lost = device->GetDeviceRemovedReason(); FAILED(lost))
        return give(kDeviceLost, lost);
    m_generator.begin(job.frame);
    HRESULT hr = window.allocator->Reset();
    if (SUCCEEDED(hr))
        hr = window.list->Reset(window.allocator.Get(), nullptr);
    if (FAILED(hr))
        return give("the Direct3D 12 command list failed", hr);
    m_generator.record(window.list.Get(), job.frame);
    ID3D12Resource* source = window.image.texture12.Get();
    ID3D12Resource* target = m_backBuffers[m_chain->GetCurrentBackBufferIndex() % m_backBuffers.size()].Get();
    const D3D12_RESOURCE_BARRIER before[] = {
        transition(source, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE),
        transition(target, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST)};
    const D3D12_RESOURCE_BARRIER after[] = {
        transition(source, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON),
        transition(target, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT)};
    window.list->ResourceBarrier(2, before);
    window.list->CopyResource(target, source);
    window.list->ResourceBarrier(2, after);
    hr = window.list->Close();
    if (FAILED(hr))
        return give("the Direct3D 12 command list failed", hr);
    queue->Wait(m_ready12.Get(), job.ready);
    ID3D12CommandList* const lists[] = {window.list.Get()};
    queue->ExecuteCommandLists(1, lists);
    PresentResult result;
    try { // a vendor library may throw when the device is lost inside it
        result = m_generator.present(m_chain.Get(), job.vsync ? 1u : 0u,
                                     !job.vsync && m_tearing ? DXGI_PRESENT_ALLOW_TEARING : 0u, job.frame);
    } catch (...) {
        result.hr = E_UNEXPECTED;
    }
    if (const HRESULT lost = device->GetDeviceRemovedReason(); FAILED(lost))
        return give(kDeviceLost, lost);
    if (FAILED(result.hr))
        return give("the Direct3D 12 present failed", result.hr);
    // The generator's own GPU work for this present sits before this signal on the same queue.
    if (FAILED(queue->Signal(m_done12.Get(), job.done)))
        return give(kDeviceLost, device->GetDeviceRemovedReason());
    if (result.shown > 1)
        latency::addGenerated(result.shown - 1);
}

// Diagnosis (GSR_FRAMEGEN_DISPLAY=1): which presents the screen really showed. The generators count what they present;
// two presents within one refresh of the screen are one visible image. DXGI names the last present that was shown and
// the refresh it was shown at, so looking often enough sees every one.
void Presenter12::watchDisplay() {
    nameCurrentThread(L"GSR display watch");
    const ComPtr<IDXGISwapChain3> chain = m_generator.nativeChain(m_chain.Get());
    DXGI_FRAME_STATISTICS last{}, now{};
    UINT lastCalls = 0;
    unsigned shown = 0, skipped = 0, errors = 0, looks = 0;
    HRESULT error = S_OK;
    UINT firstRefresh = 0;
    chain->GetLastPresentCount(&lastCalls);
    auto begin = std::chrono::steady_clock::now();
    while (!m_stopWatch.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ++looks;
        if (const HRESULT hr = chain->GetFrameStatistics(&now); FAILED(hr)) {
            ++errors;
            error = hr;
        } else if (now.PresentCount != last.PresentCount) {
            if (last.PresentCount && now.PresentRefreshCount != last.PresentRefreshCount) {
                ++shown;
                skipped += now.PresentCount - last.PresentCount - 1;
            }
            last = now;
        }
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        if (seconds < 2)
            continue;
        UINT calls = 0;
        chain->GetLastPresentCount(&calls);
        std::fprintf(stderr,
                     "[framegen] screen: %.1f images/s shown, %.1f presents/s, %.1f presents/s never shown, %.1f "
                     "refreshes/s (%u looks, %u without an answer, 0x%08lx)\n",
                     shown / seconds, (calls - lastCalls) / seconds, skipped / seconds,
                     firstRefresh ? (last.SyncRefreshCount - firstRefresh) / seconds : 0.0, looks, errors,
                     static_cast<unsigned long>(error));
        lastCalls = calls;
        firstRefresh = last.SyncRefreshCount;
        shown = skipped = errors = looks = 0;
        begin = std::chrono::steady_clock::now();
    }
}

void Presenter12::fail(std::string why) {
    std::lock_guard lock(m_mutex);
    if (m_failure.empty())
        m_failure = std::move(why);
}

std::string Presenter12::failure() const {
    {
        std::lock_guard lock(m_mutex);
        if (!m_failure.empty())
            return m_failure;
    }
    return m_generator.failure();
}

} // namespace gsr::framegen
