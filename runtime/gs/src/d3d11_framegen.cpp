// See d3d11_framegen.h.
#include "d3d11_framegen.h"
#include "d3d11_backend_impl.h"
#include "framegen_interface.h"

#include <gsr/latency.h>

namespace gsr {
namespace {

// Depth and motion of the world at the generator's size: of the guide pixels one output pixel covers, the one nearest
// to the camera, so that a thin foreground edge keeps its own motion.
constexpr const char* kGuideShader = R"(
Texture2D<float> Depth : register(t0);
Texture2D<float2> Motion : register(t1);
cbuffer C : register(b0) { uint4 sizes; }; // guide size, output size
void main(float4 pos : SV_Position, out float depth : SV_Target0, out float2 motion : SV_Target1)
{
    uint2 o = uint2(pos.xy);
    uint2 first = o * sizes.xy / sizes.zw;
    uint2 last = max(first, min(((o + 1u) * sizes.xy + sizes.zw - 1u) / sizes.zw, sizes.xy) - 1u);
    uint2 best = first;
    depth = Depth.Load(int3(first, 0));
    [loop] for (uint y = first.y; y <= last.y; ++y)
        [loop] for (uint x = first.x; x <= last.x; ++x)
        {
            float d = Depth.Load(int3(x, y, 0));
            if (d > depth) { depth = d; best = uint2(x, y); }
        }
    motion = Motion.Load(int3(best, 0));
}
)";

// GSR_FRAMEGEN_INTERFACE: what the generator is told about the HUD (test). "<s>" seconds: the three ways in turn.
enum class InterfaceWay : uint32_t { None, Alpha, Apart };
InterfaceWay interfaceWay() {
    static const char* const text = std::getenv("GSR_FRAMEGEN_INTERFACE");
    if (!text)
        return InterfaceWay::Apart;
    if (std::strcmp(text, "none") == 0)
        return InterfaceWay::None;
    if (std::strcmp(text, "alpha") == 0)
        return InterfaceWay::Alpha;
    const double period = std::atof(text);
    if (period <= 0)
        return InterfaceWay::Apart;
    using Seconds = std::chrono::duration<double>;
    static const auto start = std::chrono::steady_clock::now();
    static uint32_t logged = UINT32_MAX;
    const auto now = std::chrono::steady_clock::now();
    const uint32_t phase = uint32_t(Seconds(now - start).count() / period) % 3;
    if (std::exchange(logged, phase) != phase)
        std::fprintf(stderr, "[framegen-interface] now %s at %lld us\n",
                     phase == 0   ? "none"
                     : phase == 1 ? "alpha"
                                  : "apart",
                     (long long)std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
    return InterfaceWay(phase);
}

bool frameGenLog() {
    static const bool on = std::getenv("GSR_FRAMEGEN_LOG") != nullptr;
    return on;
}

// Rounded down on "59.94 Hz" screens, which the gate's margins allow for. 0 = unknown.
double monitorRefresh(HWND window) {
    MONITORINFOEXW monitor{};
    monitor.cbSize = sizeof monitor;
    DEVMODEW mode{};
    mode.dmSize = sizeof mode;
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor) ||
        !EnumDisplaySettingsW(monitor.szDevice, ENUM_CURRENT_SETTINGS, &mode) || mode.dmDisplayFrequency < 20)
        return 0; // 0 and 1 stand for "the hardware's default"
    return mode.dmDisplayFrequency;
}

framegen::Host& hostOf(D3D11Backend::Impl& s) {
    if (!s.frameGen) {
        s.frameGen = std::make_unique<framegen::Host>();
        s.frameGen->dlss = framegen::createStreamlineLibrary();
        s.frameGen->fsr = framegen::createFsrLibrary();
    }
    return *s.frameGen;
}

} // namespace

framegen::Host::~Host() {
    if (loader.joinable())
        loader.join();
    presenter.reset(); // its swap chain and queue belong to a library
    if (dlss)
        dlss->shutdown();
    if (fsr)
        fsr->shutdown();
}

void D3D11Backend::Impl::frameGenLatched() {
    auto& f = *frameGen;
    f.latchedNumber = latency::lastRendered();
    const bool wanted = frameGenShows() && f.visible;
    if (f.guides == wanted)
        return;
    const bool readable = readableWorldDepth();
    f.guides = wanted;
    f.guideEpoch = 0;
    if (!readable && f.guides) { // the next world's depth must be a texture the guides can read
        discardTemporalWorlds();
        depths.clear();
        neuralReset = true;
        motionHistory.reset();
    }
}

void D3D11Backend::Impl::setFrameGeneration(const framegen::Request& wanted) {
    const framegen::Request request = framegen::sanitized(wanted);
    if (!frameGen && !request.on())
        return;
    auto& f = hostOf(*this);
    if (f.request == request)
        return;
    f.request = request;
    f.failure.clear(); // a changed setting tries again
    if (f.presenter)
        f.presenter->generator().setReflex(request.reflex);
    // The swap chain changes at the next present, on the window's own thread.
}

// Loads the next library the setting needs to know about. Streamline takes seconds to start.
static void loadNext(D3D11Backend::Impl& s, framegen::Host& f) {
    if (f.loading.load(std::memory_order_acquire))
        return;
    if (f.loader.joinable())
        f.loader.join();
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(s.dev.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&desc)))
        return;
    const bool dlss = framegen::wantsDlss(f.request, f.dlss->support(), f.fsr->support());
    framegen::Library* library = dlss ? f.dlss.get() : f.fsr.get();
    f.loading.store(true, std::memory_order_release);
    f.loader = std::thread([&f, library, luid = desc.AdapterLuid] {
        nameCurrentThread(L"GSR framegen load");
        library->load(luid);
        f.loading.store(false, std::memory_order_release);
    });
}

// Direct3D 11 already waits on the GPU for ray passes whose Direct3D 12 commands their own thread has yet to submit.
// Destroying a swap chain waits in the driver for all of that work and holds a lock of the driver that the submission
// needs: the game stood still until the ray watchdog gave up after 21 s. So every pass is submitted first.
// No pass can follow in between: both this and RayWater::submit run under Renderer::Impl::mtx. The ray thread takes
// neither that lock nor the Direct3D 11 context, and what it waits for on the GPU was flushed when the pass was queued
// (NrInterop::produce11), so this cannot wait for itself.
void D3D11Backend::Impl::finishRayPass() {
    if (waterRenderer)
        waterRenderer->finish();
}

void D3D11Backend::Impl::stopFrameGen() {
    auto& f = *frameGen;
    if (!f.presenter)
        return;
    const auto begin = std::chrono::steady_clock::now();
    finishRayPass();
    foreignContext();
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    f.presenter.reset();
    ctx->Flush();
    f.generating = false;
    f.pause = framegen::Pause::NoWorld;
    if (!gone())
        createSwapchain(swapW, swapH); // the window may have another size than at the start
    std::fprintf(stderr, "[framegen] off, Direct3D 11 swap chain %s: %ux%u in %.0f ms\n",
                 swapRtv ? "restored" : "FAILED", swapW, swapH,
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
}

bool D3D11Backend::Impl::startFrameGen(framegen::Generator which) {
    auto& f = *frameGen;
    std::string status;
    framegen::Generator12* generator = (which == framegen::Generator::Dlss ? f.dlss : f.fsr)->generator(status);
    if (!generator) {
        f.failure = status;
        std::fprintf(stderr, "[framegen] %s: %s\n", framegen::generatorName(which), status.c_str());
        return false;
    }
    const auto begin = std::chrono::steady_clock::now();
    finishRayPass();
    foreignContext();
    // A window has one flip-model swap chain: the Direct3D 11 one must be gone, not only released, before the next.
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    swapRtv.Reset();
    closeSwapWait();
    swap.Reset();
    ctx->Flush();
    framegen::Presenter12::Desc desc;
    desc.window = (HWND)cfg.hwnd;
    desc.size = {swapW, swapH};
    desc.device = dev.Get();
    desc.context = ctx.Get();
    generator->setReflex(f.request.reflex);
    f.presenter = framegen::Presenter12::create(desc, *generator, status);
    if (!f.presenter) {
        f.failure = status;
        createSwapchain(swapW, swapH);
        std::fprintf(stderr, "[framegen] %s: %s\n", framegen::generatorName(which), status.c_str());
        return false;
    }
    f.active = which;
    f.presentedEpoch = 0;
    f.generating = false;
    std::fprintf(stderr, "[framegen] %s started in %.0f ms: %ux%u\n", framegen::generatorName(which),
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count(), swapW,
                 swapH);
    return true;
}

// Window thread, at the start of a present: brings the presenter in line with the setting.
void D3D11Backend::Impl::updateFrameGen() {
    auto& f = *frameGen;
    if (f.presenter)
        if (std::string why = f.presenter->failure(); !why.empty()) {
            std::fprintf(stderr, "[framegen] stopped: %s\n", why.c_str());
            f.failure = std::move(why);
            stopFrameGen();
            probeDevice("frame generation");
            if (gone())
                return;
        }
    static const bool test = std::getenv("GSR_FRAMEGEN_DLSS") != nullptr; // DLSS without vsync and above 2x
    const framegen::DlssTerms terms = framegen::dlssTerms(vsyncOn, test);
    framegen::Choice choice;
    if (f.failure.empty())
        choice = framegen::choose(f.request, f.dlss->support(), f.fsr->support(), terms);
    f.reason = choice.reason;
    f.multiplier = choice.multiplier;
    if (choice.pending)
        loadNext(*this, f);
    if (f.presenter && (!choice.ok || choice.generator != f.active))
        stopFrameGen();
    if (!f.presenter && choice.ok && cfg.hwnd && !gone())
        startFrameGen(choice.generator);
}

bool D3D11Backend::Impl::resizeFrameGen(uint32_t w, uint32_t h) {
    if (!frameGenShows())
        return false;
    auto& f = *frameGen;
    finishRayPass();
    foreignContext();
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    std::string status;
    const bool resized = f.presenter->resize({w, h}, status);
    swapW = w;
    swapH = h;
    if (!resized) { // the Direct3D 11 swap chain takes over at the new size
        std::fprintf(stderr, "[framegen] resize to %ux%u: %s\n", w, h, status.c_str());
        f.failure = status;
        stopFrameGen();
    }
    return true;
}

// The finished world of `rt`, before the HUD is drawn over it: its picture as the window will show it, and its depth
// and motion. Runs where the guides were just made (finalizeNeuralWorld).
void D3D11Backend::Impl::captureFrameGenWorld(RT& rt, const nr::guides::Textures& guides,
                                              const nr::guides::FrameConstants& constants) {
    auto& f = *frameGen;
    const uint64_t previous = f.guideEpoch;
    f.guideEpoch = motionEpoch;
    const uint32_t frameW = rt.wgeom.frameW, frameH = rt.wgeom.frameH;
    // Only a display that shows the world's frame one to one: anything else has no HUD-less counterpart.
    if (!f.presenter || !vpW || !vpH || !displayAtOrigin || worldDisplayW != frameW || worldDisplayH != frameH ||
        !guides.depth.srv || !guides.motion.srv)
        return;
    GpuPassTimer::Scope gpuPass(gpuPasses, gpupass::Pass::Compose);
    if (!f.guideShader) {
        ComPtr<ID3DBlob> code;
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 16;
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(shader_compile::compile(kGuideShader, std::strlen(kGuideShader), "framegen_guides", nullptr, "main",
                                           "ps_5_0", 0, &code, nullptr)) ||
            FAILED(dev->CreateBuffer(&bd, nullptr, &f.guideConstants)) ||
            FAILED(dev->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &f.guideShader))) {
            f.guideShader.Reset();
            return;
        }
    }
    framegen::Presenter12::WorldInfo info;
    info.epoch = motionEpoch;
    info.previousEpoch = previous;
    info.reset = constants.reset;
    info.view = {uint32_t(vpX), uint32_t(vpY), vpW, vpH};
    info.guides = framegen::guideSize({guides.size.width, guides.size.height}, {vpW, vpH});
    info.motionScale[0] = constants.motionScale[0];
    info.motionScale[1] = constants.motionScale[1];
    info.camera = constants;
    framegen::Presenter12::WorldTargets targets;
    if (!f.presenter->beginWorld(info.guides, targets))
        return;

    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vsFull.Get(), nullptr, 0);
    ctx->RSSetState(rast.Get());
    ctx->OMSetBlendState(blendOff.Get(), nullptr, 0xFFFFFFFFu);
    ctx->OMSetDepthStencilState(nullptr, 0);
    const auto area = [&](float x, float y, float w, float h, uint32_t right, uint32_t bottom) {
        const D3D11_VIEWPORT vp{x, y, w, h, 0, 1};
        const D3D11_RECT sc{0, 0, (LONG)right, (LONG)bottom};
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetScissorRects(1, &sc);
    };

    // The picture, through the presenter's own filter and tone (drawWindowImage).
    const bool view = rt.srViewSrv && rt.srViewW == vpW && rt.srViewH == vpH;
    D3D11_TEXTURE2D_DESC source{};
    rt.tex->GetDesc(&source);
    const uint32_t dispWidth = frameW * scale, dispHeight = frameH * scale;
    const bool whole = source.Width == dispWidth && source.Height == dispHeight;
    const PresentConsts pc{
        {(float)dispWidth, (float)dispHeight, (float)vpW, (float)vpH},
        {cfg.deinterlace, latchedField, cfg.sharpPresent || !whole ? 1u : 0u, scale}, // plain bilinear samples it all
        {cfg.brightness, cfg.contrast, view ? 1.0f : 0.0f, 0.0f}};
    D3D11_MAPPED_SUBRESOURCE ms{};
    if (FAILED(map(cbPresent.Get(), D3D11_MAP_WRITE_DISCARD, ms, "frame generation constants")))
        return;
    std::memcpy(ms.pData, &pc, sizeof pc);
    ctx->Unmap(cbPresent.Get(), 0);
    if (vpX != 0 || vpY != 0 || vpW != swapW || vpH != swapH) {
        const float black[4] = {0, 0, 0, 1};
        ctx->ClearRenderTargetView(targets.hudless, black);
    }
    ctx->OMSetRenderTargets(1, &targets.hudless, nullptr);
    area(vpX, vpY, (float)vpW, (float)vpH, swapW, swapH);
    ctx->PSSetShader(psPresent.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(2, 1, cbPresent.GetAddressOf());
    ID3D11SamplerState* samplers[2] = {smpPt.Get(), smpLin.Get()};
    ctx->PSSetSamplers(0, 2, samplers);
    ID3D11ShaderResourceView* picture = view ? rt.srViewSrv.Get() : rt.srv.Get();
    ctx->PSSetShaderResources(0, 1, &picture);
    ctx->Draw(3, 0);

    // Depth and motion.
    const uint32_t sizes[4] = {guides.size.width, guides.size.height, info.guides.width, info.guides.height};
    if (FAILED(map(f.guideConstants.Get(), D3D11_MAP_WRITE_DISCARD, ms, "frame generation constants")))
        return;
    std::memcpy(ms.pData, sizes, sizeof sizes);
    ctx->Unmap(f.guideConstants.Get(), 0);
    ID3D11RenderTargetView* guideTargets[2] = {targets.depth, targets.motion};
    ctx->OMSetRenderTargets(2, guideTargets, nullptr);
    area(0, 0, (float)info.guides.width, (float)info.guides.height, info.guides.width, info.guides.height);
    ctx->PSSetShader(f.guideShader.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, f.guideConstants.GetAddressOf());
    ID3D11ShaderResourceView* inputs[2] = {guides.depth.srv, guides.motion.srv};
    ctx->PSSetShaderResources(0, 2, inputs);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none[2] = {};
    ctx->PSSetShaderResources(0, 2, none);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    cbPSValid = false; // b0 is the draw path's constant buffer
    f.presenter->endWorld(info);
}

// Fills the generator's picture of what the HUD covers. The window image is finished and no longer a target.
bool D3D11Backend::Impl::drawFrameGenInterface() {
    auto& f = *frameGen;
    if (f.interfaceFailed)
        return false;
    if (!f.interfaceShader) {
        ComPtr<ID3DBlob> code;
        if (FAILED(shader_compile::compile(framegen::kInterfaceShader, std::strlen(framegen::kInterfaceShader),
                                           "framegen_interface", nullptr, "main", "ps_5_0", 0, &code, nullptr)) ||
            FAILED(
                dev->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &f.interfaceShader))) {
            f.interfaceShader.Reset();
            f.interfaceFailed = true; // the generator does without
            return false;
        }
    }
    framegen::Presenter12::InterfacePass pass;
    if (!f.presenter->interfacePass(latchedWorldEpoch, pass))
        return false;
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vsFull.Get(), nullptr, 0);
    ctx->RSSetState(rast.Get());
    ctx->OMSetBlendState(blendOff.Get(), nullptr, 0xFFFFFFFFu);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->OMSetRenderTargets(1, &pass.alpha, nullptr);
    const D3D11_VIEWPORT vp{0, 0, (float)swapW, (float)swapH, 0, 1};
    const D3D11_RECT sc{0, 0, (LONG)swapW, (LONG)swapH};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetScissorRects(1, &sc);
    ctx->PSSetShader(f.interfaceShader.Get(), nullptr, 0);
    ID3D11ShaderResourceView* inputs[2] = {pass.image, pass.hudless};
    ctx->PSSetShaderResources(0, 2, inputs);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none[2] = {};
    ctx->PSSetShaderResources(0, 2, none);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    return true;
}

int D3D11Backend::Impl::presentFrameGen() {
    auto& f = *frameGen;
    const auto* world = f.presenter->world(latchedWorldEpoch);
    framegen::PresentFacts facts;
    facts.gameWorld = latchedGameWorld;
    facts.frozenWorld = hud::frozenWorld(sceneCamera.guiScreen, nativeMenu, nativeMenuScreen);
    facts.worldEpoch = latchedWorldEpoch;
    facts.presentedEpoch = f.presentedEpoch;
    const auto now = std::chrono::steady_clock::now();
    if (now - f.refreshAt >= std::chrono::seconds(1)) {
        f.refreshAt = now;
        f.refreshHz = monitorRefresh((HWND)cfg.hwnd);
    }
    static const bool always = std::getenv("GSR_FRAMEGEN_ALWAYS") != nullptr; // test: measure beyond the refresh rate
    if (facts.gameWorld && !facts.frozenWorld && facts.worldEpoch && facts.worldEpoch != facts.presentedEpoch)
        f.visible = always ||
                    f.screen.frame(std::chrono::duration<double>(now.time_since_epoch()).count(), f.refreshHz, vsyncOn);
    facts.screenFull = !f.visible;
    facts.haveInputs = world != nullptr;
    facts.sameWindow = world && world->view == framegen::Rect{uint32_t(vpX), uint32_t(vpY), vpW, vpH};
    f.pause = framegen::pauseFor(facts);
    framegen::GeneratorFrame frame;
    frame.number = framegen::frameNumber(f.lastNumber, f.latchedNumber, latency::lastRendered() != 0,
                                         f.pause != framegen::Pause::None);
    frame.generate = f.pause == framegen::Pause::None && !frame.number.repeat;
    static const bool idle = std::getenv("GSR_FRAMEGEN_IDLE") != nullptr; // test: the cost of the presenter alone
    if (idle)
        frame.generate = false;
    frame.multiplier = f.multiplier;
    if (frame.generate)
        frame.reset = framegen::needsReset(world->reset, world->previousEpoch, f.presentedEpoch, f.generating);
    frame.frameMs = std::clamp(std::chrono::duration<float, std::milli>(now - f.presentedAt).count(), 1.0f, 100.0f);
    f.presentedAt = now;
    f.lastNumber = frame.number.value;
    f.generating = frame.generate;
    if (const InterfaceWay way = interfaceWay(); frame.generate && way != InterfaceWay::None)
        frame.interfaceApart = drawFrameGenInterface() && way == InterfaceWay::Apart;
    const bool shown = f.presenter->present(frame, latchedWorldEpoch, vsyncOn);
    if (latchedGameWorld)
        f.presentedEpoch = latchedWorldEpoch;
    if (frameGenLog()) {
        ++f.presents;
        f.generated += frame.generate;
        ++f.pauses[uint32_t(f.pause)];
        if (now - f.loggedAt >= std::chrono::seconds(2)) {
            const double seconds = std::chrono::duration<double>(now - f.loggedAt).count();
            const uint64_t extra = latency::generatedFrames();
            std::string pauses;
            for (uint32_t i = 1; i <= uint32_t(framegen::Pause::Resized); ++i)
                if (f.pauses[i])
                    pauses +=
                        std::string(" ") + framegen::pauseName(framegen::Pause(i)) + "=" + std::to_string(f.pauses[i]);
            std::fprintf(stderr, "[framegen] game %.1f/s, generated %.1f/s, asked for %u of %u presents;%s %s\n",
                         f.presents / seconds, double(extra - f.shownBefore) / seconds, f.generated, f.presents,
                         pauses.c_str(), f.presenter->generator().diagnosis().c_str());
            f.loggedAt = now;
            f.presents = f.generated = 0;
            f.shownBefore = extra;
            std::fill(std::begin(f.pauses), std::end(f.pauses), 0u);
        }
    }
    return shown ? 1 : 0;
}

std::string D3D11Backend::Impl::frameGenStatus() const {
    if (!frameGen || !frameGen->request.on())
        return "Frame generation is off";
    const auto& f = *frameGen;
    if (f.presenter) {
        if (f.screen.full() && !f.visible)
            return framegen::screenFullText(f.active, f.screen.refreshHz());
        std::string text = framegen::runningText(f.active, f.multiplier, f.request.multiplier);
        if (const std::string more = f.presenter->generator().diagnosis(); !more.empty())
            text += ", " + more;
        return text;
    }
    if (!f.failure.empty())
        return framegen::unavailableText(f.failure);
    if (!f.reason.empty())
        return framegen::unavailableText(f.reason);
    return "Frame generation is starting";
}

} // namespace gsr
