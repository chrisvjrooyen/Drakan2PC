// Device, swap chain, neural bridge lifecycle, live settings and reset.
#include "d3d11_backend_impl.h"
#include "d3d11_adapter.h"
#include "shader_cache.h"

#include <charconv>
#include <cstring>

namespace gsr {

D3D11Backend::Impl::Impl(LocalMemory& m, const Config& c, Stats& s) : mem(m), cfg(c), st(s) {
    scale = std::clamp(c.scale, 1u, 8u);
    const RuntimeFlags& f = runtimeFlags();
    spriteFootprint = f.spriteFootprint;
    if (f.inventoryDrawLogDelay >= 0)
        inventoryLogDelay = f.inventoryDrawLogDelay;
    drawLogVerts = f.drawLogVerts;
    rtDump.insert(f.rtDumpDraws.begin(), f.rtDumpDraws.end());
    drawStop = f.drawStop;
    skipA = f.drawSkipFirst;
    skipB = f.drawSkipLast;
    if (f.winShotPrefix) {
        winShotPrefix = *f.winShotPrefix;
        winShotByPresent = f.winShotByPresent;
        winShots = f.winShotAt;
    }
    drawLogTbp = f.drawLogTbp;
    drawLogFirst = f.drawLogFirst;
    drawLogLast = f.drawLogLast;
}

bool D3D11Backend::Impl::compile(const char* entry, const char* target, const char* defines, ComPtr<ID3DBlob>& out,
                                 bool material, bool terrainRepeatFilter) {
    // MATERIAL adds the material detail variant of the pixel shader (gs_material.inc); without it the source is
    // the one every other draw uses.
    const char* mode = material ? "MATERIAL" : terrainRepeatFilter ? "TERRAIN_REPEAT_FILTER" : nullptr;
    D3D_SHADER_MACRO macros[] = {{"HW_BLEND", defines}, {mode, "1"}, {nullptr, nullptr}};
    ComPtr<ID3DBlob> err;
    HRESULT hr = shader_compile::compile(kHlslMain, std::strlen(kHlslMain), "gs_shaders", macros, entry, target,
                                         D3DCOMPILE_OPTIMIZATION_LEVEL3, &out, &err);
    if (FAILED(hr)) {
        std::fprintf(stderr, "[gsr] shader compile failed (%s): %s\n", entry,
                     err ? (const char*)err->GetBufferPointer() : "?");
        return false;
    }
    return true;
}

bool D3D11Backend::Impl::init() {
    const auto initStart = std::chrono::steady_clock::now();
    const char* simpleShader = std::getenv("GSR_SIMPLE_PIXEL_SHADER");
    const char* snowShader = std::getenv("GSR_SNOW_PIXEL_SHADER");
    const char* repeatShader = std::getenv("GSR_TERRAIN_REPEAT_FILTER");
    const bool simpleEnabled = !simpleShader || simpleShader[0] != '0';
    struct TerrainShaders {
        const char* entry;
        const char* label;
        bool enabled;
        bool repeatFilter;
        ComPtr<ID3D11PixelShader>& hw;
        ComPtr<ID3D11PixelShader>& sw;
    };
    const TerrainShaders terrainShaders[] = {
        {"PSMainSimple", "single-projection", simpleEnabled, false, psHwSimple, psSbSimple},
        {"PSMainSnow", "single-projection snow", !snowShader || snowShader[0] != '0', false, psHwSnow, psSbSnow},
        {"PSMainSimple", "terrain repeat filter", simpleEnabled && (!repeatShader || repeatShader[0] != '0'), true,
         psHwTerrainRepeat, psSbTerrainRepeat},
    };
    shader_compile::configureDirectory();
    {
        // The uber shader variants are independent compiles of one source: run them side by side (the sequential
        // creation below then takes them from the cache).
        struct Variant {
            const char* entry;
            const char* target;
            const char* define;
        };
        static constexpr Variant kMain[] = {
            {"VSMain", "vs_5_0", "0"},    {"VSMotion", "vs_5_0", "0"},   {"PSMotion", "ps_5_0", "0"},
            {"PSMain", "ps_5_0", "1"},    {"PSMain", "ps_5_0", "0"},     {"VSFull", "vs_5_0", "0"},
            {"PSDisplay", "ps_5_0", "0"}, {"PSBlit", "ps_5_0", "0"},     {"PSBlitPt", "ps_5_0", "0"},
            {"PSPresent", "ps_5_0", "0"}, {"PSCopyRGBA", "ps_5_0", "0"}, {"PSStretchDepth", "ps_5_0", "0"}};
        std::vector<std::thread> compilers;
        for (const Variant& v : kMain)
            compilers.emplace_back([this, v] {
                ComPtr<ID3DBlob> ignored;
                compile(v.entry, v.target, v.define, ignored);
            });
        for (const auto& terrain : terrainShaders) {
            if (!terrain.enabled)
                continue;
            for (const char* define : {"0", "1"})
                compilers.emplace_back([this, entry = terrain.entry, define, repeat = terrain.repeatFilter] {
                    ComPtr<ID3DBlob> ignored;
                    compile(entry, "ps_5_0", define, ignored, false, repeat);
                });
        }
        for (auto& t : compilers)
            t.join();
    }
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (cfg.debugLayer)
        flags |= D3D11_CREATE_DEVICE_DEBUG;
    const D3D_FEATURE_LEVEL lv[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL got{};
    ComPtr<IDXGIAdapter> selected;
    if (const char* value = std::getenv("GSR_D3D11_ADAPTER"); value && !cfg.forceWarp) {
        UINT index = 0;
        const char* end = value + std::strlen(value);
        const auto parsed = std::from_chars(value, end, index);
        ComPtr<IDXGIFactory1> factory;
        if (parsed.ec != std::errc{} || parsed.ptr != end || FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
            FAILED(factory->EnumAdapters(index, &selected))) {
            std::fprintf(stderr, "[gsr] invalid or unavailable DXGI adapter index '%s'\n", value);
            return false;
        }
    }
    // The adapters to try in order: the one asked for, or all of them, best first, and then DXGI's default (null).
    std::vector<ComPtr<IDXGIAdapter>> candidates;
    if (!selected && !cfg.forceWarp)
        for (const auto& adapterByRank : adaptersByPerformance())
            candidates.push_back(adapterByRank);
    if (candidates.size() > 1)
        for (size_t i = 0; i < candidates.size(); ++i) {
            DXGI_ADAPTER_DESC d{};
            candidates[i]->GetDesc(&d);
            std::fprintf(stderr, "[gsr] graphics card %zu of %zu, in Windows' order for games: %ls\n", i + 1,
                         candidates.size(), d.Description);
        }
    if (!cfg.forceWarp)
        candidates.push_back(selected);
    HRESULT hr = E_FAIL;
    const auto openHardware = [&] {
        for (const auto& candidate : candidates) {
            hr = D3D11CreateDevice(candidate.Get(), candidate ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                                   nullptr, flags, lv, 2, D3D11_SDK_VERSION, &dev, &got, &ctx);
            if (SUCCEEDED(hr))
                return;
        }
    };
    openHardware();
    if (FAILED(hr) && cfg.debugLayer) {
        flags &= ~D3D11_CREATE_DEVICE_DEBUG;
        openHardware();
    }
    if (FAILED(hr) && !selected && (cfg.allowWarp || cfg.forceWarp))
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, lv, 2, D3D11_SDK_VERSION, &dev, &got,
                               &ctx);
    if (FAILED(hr)) {
        std::fprintf(stderr, "[gsr] D3D11CreateDevice failed 0x%08lx\n", (unsigned long)hr);
        return false;
    }
    // Render targets scale on both axes. Use native targets for Auto on shared-memory GPUs.
    D3D11_FEATURE_DATA_D3D11_OPTIONS2 options{};
    const char* umaScale = std::getenv("GSR_AUTO_SCALE_UMA");
    if (FAILED(dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &options, sizeof(options))))
        options = {};
    if ((!umaScale || umaScale[0] != '0') && options.UnifiedMemoryArchitecture)
        autoScaleLimit = 1;
    if (cfg.scaleAuto)
        scale = std::min(scale, autoScaleLimit);
    initTexQuality();
    ctx.attach([](void* owner) { static_cast<Impl*>(owner)->foreignContext(); }, this);
    drawState.enable(runtimeFlags().drawStateCache.value_or(cfg.drawStateCache));
    velocitySkip = runtimeFlags().velocitySkip.value_or(cfg.velocitySkip);
    velocitySkipVerify = velocitySkip || runtimeFlags().velocitySkipToggle > 0 ? runtimeFlags().velocitySkipVerify : 0;
    if (const char* hold = std::getenv("GSR_DRAW_STATE_HOLD"))
        drawStateHold = hold[0] != '0';
    if (const char* verify = std::getenv("GSR_DRAW_STATE_VERIFY"))
        drawStateVerify = verify[0] == '1';
    if (const char* toggle = std::getenv("GSR_DRAW_STATE_CACHE_TOGGLE"))
        drawStateToggle = std::strtoull(toggle, nullptr, 10);
    std::fprintf(stderr, "[draw-state] draw state cache %s\n", drawState.enabled() ? "on" : "off");
    ctx.As(&inventoryContext1);
    if (!inventoryContext1) {
        // D3D11.0 fallback uses the existing fullscreen vertex shader and
        // normal scissor/raster states, without adding shader-file dependencies.
        constexpr char solid[] = "float4 main():SV_Target{return float4(0,0,0,128.0/255.0);}";
        ComPtr<ID3DBlob> shader, errors;
        if (FAILED(shader_compile::compile(solid, sizeof(solid) - 1, "inventory_canvas", nullptr, "main", "ps_5_0", 0,
                                           &shader, &errors)) ||
            FAILED(dev->CreatePixelShader(shader->GetBufferPointer(), shader->GetBufferSize(), nullptr,
                                          &psInventoryCanvas)))
            return false;
    }
    {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> ad;
        if (SUCCEEDED(dev.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&ad))) {
            DXGI_ADAPTER_DESC d{};
            ad->GetDesc(&d);
            char buf[256];
            WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, buf, sizeof(buf), nullptr, nullptr);
            adapter = buf;
            adapterVendor = d.VendorId;
            LARGE_INTEGER driver{};
            char detail[400];
            if (SUCCEEDED(ad->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver)))
                std::snprintf(detail, sizeof detail, "'%s' (%04x:%04x), driver %u.%u.%u.%u", buf, d.VendorId,
                              d.DeviceId, unsigned(driver.QuadPart >> 48), unsigned(driver.QuadPart >> 32 & 0xffff),
                              unsigned(driver.QuadPart >> 16 & 0xffff), unsigned(driver.QuadPart & 0xffff));
            else
                std::snprintf(detail, sizeof detail, "'%s' (%04x:%04x), driver unknown", buf, d.VendorId, d.DeviceId);
            adapterDetail = detail;
            adapterDetail += options.UnifiedMemoryArchitecture ? ", shared memory" : ", own memory";
            std::fprintf(stderr, "[gsr] Direct3D 11 on %s, feature level %u.%u\n", adapterDetail.c_str(),
                         unsigned(got) >> 12, unsigned(got) >> 8 & 0xf);
            if (texBudgetAuto) {
                const uint64_t vram = (uint64_t)d.DedicatedVideoMemory;
                texBudget = std::clamp<uint64_t>(vram * 4 / 10, 1536ull << 20, 8192ull << 20);
            }
        }
    }

    ComPtr<ID3DBlob> b;
    if (!compile("VSMain", "vs_5_0", "0", b))
        return false;
    dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &vs);
    const D3D11_INPUT_ELEMENT_DESC il[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    dev->CreateInputLayout(il, 3, b->GetBufferPointer(), b->GetBufferSize(), &layout);
    {
        ComPtr<ID3DBlob> motionVS, motionPS;
        if (!compile("VSMotion", "vs_5_0", "0", motionVS) || !compile("PSMotion", "ps_5_0", "0", motionPS))
            return false;
        if (FAILED(
                dev->CreateVertexShader(motionVS->GetBufferPointer(), motionVS->GetBufferSize(), nullptr, &vsMotion)) ||
            FAILED(dev->CreatePixelShader(motionPS->GetBufferPointer(), motionPS->GetBufferSize(), nullptr, &psMotion)))
            return false;
        const D3D11_INPUT_ELEMENT_DESC mi[] = {
            il[0], il[1], il[2], {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}};
        if (FAILED(
                dev->CreateInputLayout(mi, 4, motionVS->GetBufferPointer(), motionVS->GetBufferSize(), &motionLayout)))
            return false;
    }
    ComPtr<ID3DBlob> p;
    if (!compile("PSMain", "ps_5_0", "1", p))
        return false;
    dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &psHw);
    p.Reset();
    if (!compile("PSMain", "ps_5_0", "0", p))
        return false;
    dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &psSb);
    for (const auto& terrain : terrainShaders) {
        if (!terrain.enabled)
            continue;
        const auto makeShader = [&](const char* define, ComPtr<ID3D11PixelShader>& shader) {
            ComPtr<ID3DBlob> bytecode;
            return compile(terrain.entry, "ps_5_0", define, bytecode, false, terrain.repeatFilter) &&
                   SUCCEEDED(dev->CreatePixelShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr,
                                                    shader.GetAddressOf()));
        };
        if (!makeShader("1", terrain.hw) || !makeShader("0", terrain.sw)) {
            terrain.hw.Reset();
            terrain.sw.Reset();
            std::fprintf(stderr, "[gsr-shader] %s shader unavailable\n", terrain.label);
        } else {
            std::fprintf(stderr, "[gsr-shader] %s shader active\n", terrain.label);
        }
    }
    auto mk = [&](const char* e, const char* t, ComPtr<ID3D11PixelShader>* ps, ComPtr<ID3D11VertexShader>* v) {
        ComPtr<ID3DBlob> bb;
        if (!compile(e, t, "0", bb))
            return false;
        if (ps)
            dev->CreatePixelShader(bb->GetBufferPointer(), bb->GetBufferSize(), nullptr, ps->GetAddressOf());
        if (v)
            dev->CreateVertexShader(bb->GetBufferPointer(), bb->GetBufferSize(), nullptr, v->GetAddressOf());
        return true;
    };
    if (!mk("VSFull", "vs_5_0", nullptr, &vsFull) || !mk("PSDisplay", "ps_5_0", &psDisplay, nullptr) ||
        !mk("PSBlit", "ps_5_0", &psBlit, nullptr) || !mk("PSBlitPt", "ps_5_0", &psBlitPt, nullptr) ||
        !mk("PSPresent", "ps_5_0", &psPresent, nullptr) || !mk("PSCopyRGBA", "ps_5_0", &psCopyRGBA, nullptr) ||
        !mk("PSStretchDepth", "ps_5_0", &psStretchDepth, nullptr) ||
        !mk("PSPresentView", "ps_5_0", &psPresentView, nullptr))
        return false;

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(PSConsts);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    dev->CreateBuffer(&bd, nullptr, &cbPS);
    cbPSValid = false;
    bd.ByteWidth = sizeof(DispConsts);
    dev->CreateBuffer(&bd, nullptr, &cbDisp);
    bd.ByteWidth = sizeof(PresentConsts);
    dev->CreateBuffer(&bd, nullptr, &cbPresent);

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&sd, &smpPt);
    sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    dev->CreateSamplerState(&sd, &smpLin);
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    dev->CreateSamplerState(&sd, &smpWrap);

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.ScissorEnable = TRUE;
    rd.DepthClipEnable = FALSE;
    dev->CreateRasterizerState(&rd, &rast);

    D3D11_BLEND_DESC bl{};
    bl.RenderTarget[0].RenderTargetWriteMask = 0xF;
    dev->CreateBlendState(&bl, &blendOff);
    // The objects above are used without further checks by every draw and present: a device that refused one (or was
    // removed during start-up) does not make a renderer.
    if (!vs || !layout || !psHw || !psSb || !cbPS || !cbDisp || !cbPresent || !smpPt || !smpLin || !smpWrap || !rast ||
        !blendOff) {
        probeDevice("start-up");
        std::fprintf(stderr, "[gsr] Direct3D 11: the device refused a pipeline object at start-up\n");
        return false;
    }

    vsyncOn = cfg.vsync;
    if (cfg.hwnd)
        createSwapchain();
    ok = true;
    { // temporal upscaler: config + environment (GSR_UPSCALE=off|dlaa|quality|balanced|performance,
      // GSR_UPSCALE_PRESET=auto|j|k|l|m, GSR_UPSCALE_SHARP, DRAKAN_DLSS_LOG)
        uint32_t m = cfg.upscaleMode, pr = cfg.upscalePreset;
        float sh = cfg.upscaleSharpness;
        if (runtimeFlags().upscaleMode)
            m = *runtimeFlags().upscaleMode;
        if (runtimeFlags().upscalePreset)
            pr = *runtimeFlags().upscalePreset;
        if (runtimeFlags().upscaleSharp)
            sh = *runtimeFlags().upscaleSharp;
        upVendor = cfg.upscaler;
        tpLog = runtimeFlags().dlssLog;
        tpTiming = runtimeFlags().upscaleTiming;
        if (runtimeFlags().gpuPassWait)
            gpuPasses.waitAfterEachPass(dev.Get(), ctx.Get());
        if (runtimeFlags().gpuPassTiming)
            gpuPasses.enable(dev.Get(), ctx.Get(), runtimeFlags().gpuPassTiming == 2);
        if (m)
            setUpscale(m, pr, sh);
    }
    neuralResolution = cfg.neuralResolution;
    if (cfg.neuralRendering)
        setNeural(true);
    warmMainPipelines();
    startPrewarm();
    shader_compile::markStartupDone();
    const auto stats = shader_cache::global().stats();
    const std::string cacheDir = shader_cache::global().directory();
    std::fprintf(stderr,
                 "[gsr-shader] renderer start-up %.0f ms: %llu compiled (%.0f ms), %llu from the disk cache, %llu "
                 "from memory; cache folder %s\n",
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - initStart).count(),
                 (unsigned long long)stats.produced, stats.produceMs, (unsigned long long)stats.diskHits,
                 (unsigned long long)stats.memoryHits, cacheDir.empty() ? "(off)" : cacheDir.c_str());
    return true;
}

// What the warm draws read. The buffers are created without contents and Direct3D 11 does not say what is in them then:
// on a graphics unit that shares the PC's memory it can be anything. The shaders take loop counts from them (the
// anisotropy taps), so leftovers there can keep such a unit busy until Windows restarts its driver (issue #59).
bool D3D11Backend::Impl::writeWarmConstants() {
    PSConsts draw{}; // no texture, test or blend: every optional part of the shader is off
    draw.rt[0] = draw.rt[1] = 8.0f;
    draw.rt[2] = draw.rt[3] = 1.0f;
    draw.f[0] = draw.f[2] = 1.0f;
    const DispConsts display{};
    const PresentConsts present{{8.0f, 8.0f, 8.0f, 8.0f}, {0, 0, 0, 1}, {1.0f, 1.0f, 0.0f, 0.0f}};
    const auto write = [this](ID3D11Buffer* buffer, const auto& values) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(map(buffer, D3D11_MAP_WRITE_DISCARD, mapped, "warm draw constants")))
            return false;
        std::memcpy(mapped.pData, &values, sizeof(values));
        ctx->Unmap(buffer, 0);
        return true;
    };
    return write(cbPS.Get(), draw) && write(cbDisp.Get(), display) && write(cbPresent.Get(), present);
}

void D3D11Backend::Impl::warmMainPipelines() {
    // Drivers translate a shader for the GPU at its first draw, not at Create*Shader: on a clean machine under load
    // that took 13 to 30 s inside the first menu frame, on the GS worker, while the EE waited for its commit
    // (docs/journal/2026-11-06/boot-hang.md). Draw every start-up pipeline once into tiny targets here, before the
    // guest runs, and wait for the GPU.
    if (const char* v = std::getenv("GSR_SHADER_WARM_DRAWS"); v && v[0] == '0')
        return;
    shader_compile::Timed timed("main pipelines (warm draws)");
    auto colorTex = makeTex(8, 8, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    auto sourceTex = makeTex(8, 8, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    auto motionTex = makeTex(8, 8, D3D11_BIND_RENDER_TARGET, DXGI_FORMAT_R32G32B32A32_FLOAT);
    auto depthTex = makeTex(8, 8, D3D11_BIND_DEPTH_STENCIL, DXGI_FORMAT_D32_FLOAT);
    ComPtr<ID3D11RenderTargetView> colorRtv, motionRtv;
    ComPtr<ID3D11ShaderResourceView> sourceSrv;
    ComPtr<ID3D11DepthStencilView> dsv;
    if (!colorTex || !sourceTex || !motionTex || !depthTex ||
        FAILED(dev->CreateRenderTargetView(colorTex.Get(), nullptr, &colorRtv)) ||
        FAILED(dev->CreateRenderTargetView(motionTex.Get(), nullptr, &motionRtv)) ||
        FAILED(dev->CreateShaderResourceView(sourceTex.Get(), nullptr, &sourceSrv)) ||
        FAILED(dev->CreateDepthStencilView(depthTex.Get(), nullptr, &dsv)))
        return;
    ComPtr<ID3D11Buffer> vb, mvb;
    {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = 3 * sizeof(DrawVertex);
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        const DrawVertex tri[3] = {{0, 0, 0, 0, 255, 255, 255, 128, 0, 0, 1},
                                   {8, 0, 0, 0, 255, 255, 255, 128, 1, 0, 1},
                                   {0, 8, 0, 0, 255, 255, 255, 128, 0, 1, 1}};
        D3D11_SUBRESOURCE_DATA vertices{tri, 0, 0};
        dev->CreateBuffer(&d, &vertices, &vb);
        d.ByteWidth = 3 * sizeof(motion::Previous);
        const motion::Previous prev[3]{};
        D3D11_SUBRESOURCE_DATA previous{prev, 0, 0};
        dev->CreateBuffer(&d, &previous, &mvb);
    }
    if (!vb || !mvb || !writeWarmConstants())
        return;
    const D3D11_VIEWPORT vp{0, 0, 8, 8, 0, 1};
    const D3D11_RECT sc{0, 0, 8, 8};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetScissorRects(1, &sc);
    ctx->RSSetState(rast.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11SamplerState* smps[2] = {smpPt.Get(), smpLin.Get()};
    ctx->PSSetSamplers(0, 2, smps);
    ctx->PSSetSamplers(4, 1, smpWrap.GetAddressOf());
    ID3D11ShaderResourceView* srvs[2] = {sourceSrv.Get(), sourceSrv.Get()};
    ID3D11ShaderResourceView* nulls[2] = {nullptr, nullptr};
    // GS pixel pipeline: both uber shader variants, opaque and alpha blended, with and without depth writes.
    const UINT stride = sizeof(DrawVertex), mstride = sizeof(motion::Previous), zero = 0;
    ctx->IASetInputLayout(layout.Get());
    ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &zero);
    ctx->VSSetShader(vs.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, cbPS.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, cbPS.GetAddressOf());
    ctx->PSSetShaderResources(0, 2, srvs);
    ctx->OMSetRenderTargets(1, colorRtv.GetAddressOf(), dsv.Get());
    ID3D11BlendState* blends[2] = {
        blendOff.Get(), getBlendState(true, D3D11_BLEND_OP_ADD, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, 0xF)};
    ID3D11PixelShader* const gsShaders[] = {
        psHw.Get(),     psSb.Get(),     psHwSimple.Get(),        psSbSimple.Get(),
        psHwSnow.Get(), psSbSnow.Get(), psHwTerrainRepeat.Get(), psSbTerrainRepeat.Get()};
    for (ID3D11PixelShader* ps : gsShaders) {
        if (!ps)
            continue;
        for (ID3D11BlendState* bs : blends)
            for (bool zw : {false, true}) {
                ctx->PSSetShader(ps, nullptr, 0);
                ctx->OMSetBlendState(bs, nullptr, 0xffffffffu);
                ctx->OMSetDepthStencilState(getDepthState(D3D11_COMPARISON_GREATER_EQUAL, zw), 0);
                ctx->Draw(3, 0);
            }
    }
    // Velocity pass of the motion pipeline.
    ctx->PSSetShaderResources(0, 2, nulls);
    ctx->OMSetRenderTargets(1, motionRtv.GetAddressOf(), dsv.Get());
    ctx->OMSetBlendState(blendOff.Get(), nullptr, 0xffffffffu);
    ctx->OMSetDepthStencilState(getDepthState(D3D11_COMPARISON_EQUAL, false), 0);
    ctx->IASetInputLayout(motionLayout.Get());
    ctx->IASetVertexBuffers(1, 1, mvb.GetAddressOf(), &mstride, &zero);
    ctx->VSSetShader(vsMotion.Get(), nullptr, 0);
    ctx->PSSetShader(psMotion.Get(), nullptr, 0);
    ctx->Draw(3, 0);
    ID3D11Buffer* noBuffer = nullptr;
    ctx->IASetVertexBuffers(1, 1, &noBuffer, &zero, &zero);
    // Full-screen passes (display, blits, present, copies, inventory canvas, depth stretch).
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(vsFull.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(1, 1, cbDisp.GetAddressOf());
    ctx->PSSetConstantBuffers(2, 1, cbPresent.GetAddressOf());
    ctx->OMSetBlendState(blendOff.Get(), nullptr, 0xffffffffu);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->OMSetRenderTargets(1, colorRtv.GetAddressOf(), nullptr);
    ctx->PSSetShaderResources(0, 2, srvs);
    for (ID3D11PixelShader* ps :
         {psDisplay.Get(), psBlit.Get(), psBlitPt.Get(), psPresent.Get(), psCopyRGBA.Get(), psInventoryCanvas.Get()}) {
        if (!ps)
            continue;
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->Draw(3, 0);
    }
    ctx->PSSetShaderResources(0, 2, nulls);
    if (psStretchDepth) {
        ctx->OMSetRenderTargets(0, nullptr, dsv.Get());
        ctx->OMSetDepthStencilState(getDepthState(D3D11_COMPARISON_ALWAYS, true), 0);
        ctx->PSSetShaderResources(0, 1, srvs);
        ctx->PSSetShader(psStretchDepth.Get(), nullptr, 0);
        ctx->Draw(3, 0);
        ctx->PSSetShaderResources(0, 2, nulls);
    }
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
    ComPtr<ID3D11Query> done;
    if (FAILED(dev->CreateQuery(&qd, &done)))
        return;
    ctx->End(done.Get());
    ctx->Flush();
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    BOOL finished = FALSE;
    while (ctx->GetData(done.Get(), &finished, sizeof finished, 0) == S_FALSE &&
           std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

void D3D11Backend::Impl::startPrewarm() {
    if (const char* v = std::getenv("GSR_SHADER_PREWARM"); v && v[0] == '0')
        return;
    // The device outlives the thread: ~D3D11Backend joins it before releasing anything. D3D11 device methods are
    // free-threaded; the immediate context is never touched here.
    ID3D11Device* device = dev.Get();
    prewarmThread = std::thread([device] {
        shader_compile::markPrewarmThread();
        const auto t0 = std::chrono::steady_clock::now();
        TemporalPipeline::prewarm(device);
        sr_combined::Pipeline::prewarm(device);
        nr::guides::prewarm(device);
        NativeReadback::prewarm(device);
        PartialUploadGpu::prewarm(device);
        TargetUploadGpu::prewarm(device);
        if (runtimeFlags().vertexSurfaceGpu)
            surface::SurfaceGpuKernel::prewarm(device, runtimeFlags().surfaceGpuFastDivide);
        prewarmMovieShader(device);
        prewarmBackdropShader(device);
        std::fprintf(stderr, "[gsr-shader] background prewarm done in %.0f ms\n",
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    });
    if (modernWater || rayShadows || rayReflections || rayGlobalIllumination)
        startRayPrewarm();
}

// The ray tracing renderer (its own D3D12 device and three compute pipelines) takes about a second to create, 18 s
// with a cold driver cache. Build it on a background thread as soon as a ray effect is configured (start-up or the
// live settings the host applies right after it); world frames adopt it once it is finished (rayPass) and draw
// without the ray effects until then. Nothing waits for it.
void D3D11Backend::Impl::startRayPrewarm() {
    ID3D11Device* device = dev.Get();
    rayLoader.start(
        [device] {
            shader_compile::markPrewarmThread();
            shader_compile::Timed timed("ray tracing device and pipelines");
            return std::make_unique<surface::RayWater>(device, nullptr);
        },
        raystatus::prewarmDelay());
}

void D3D11Backend::Impl::joinPrewarm() {
    if (prewarmThread.joinable())
        prewarmThread.join();
    rayLoader.join();
}

// The ray pass for this frame, or null while it is still being built (the frame then draws the plain raster). Starts
// the build when no setting did (GSR_SHADER_PREWARM=0 or a renderer created with the effects off).
surface::RayWater* D3D11Backend::Impl::rayPass() {
    return raystatus::acquirePass(
        waterRenderer, rayLoader, [&] { startRayPrewarm(); },
        [](std::unique_ptr<surface::RayWater> built) {
            std::fprintf(stderr, "[modern-water] ray tracing ready: %s\n", built->status().c_str());
            return built;
        });
}

void D3D11Backend::Impl::createSwapchain(uint32_t width, uint32_t height) {
    closeSwapWait(); // a re-create must not leak the old waitable object or keep waiting on a dead swapchain
    HWND hwnd = (HWND)cfg.hwnd;
    RECT rc{};
    GetClientRect(hwnd, &rc);
    if (!width || !height) { // the start: the size the window was asked for
        width = cfg.windowWidth;
        height = cfg.windowHeight;
    }
    swapW = width ? width : std::max<LONG>(rc.right - rc.left, 1);
    swapH = height ? height : std::max<LONG>(rc.bottom - rc.top, 1);
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> ad;
    ComPtr<IDXGIFactory2> fac;
    dev.As(&dxgi);
    dxgi->GetAdapter(&ad);
    ad->GetParent(IID_PPV_ARGS(&fac));
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = swapW;
    sd.Height = swapH;
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 3;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    {
        ComPtr<IDXGIFactory5> fac5;
        BOOL allow = FALSE;
        if (SUCCEEDED(fac.As(&fac5)) &&
            SUCCEEDED(fac5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof allow)))
            tearingOk = allow != FALSE;
    }
    sd.Flags = swapFlags();
    if (FAILED(fac->CreateSwapChainForHwnd(dev.Get(), hwnd, &sd, nullptr, nullptr, &swap))) {
        std::fprintf(stderr, "[gsr] CreateSwapChainForHwnd failed\n");
        swap.Reset();
        return;
    }
    fac->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    {
        ComPtr<IDXGISwapChain2> sc2;
        if (SUCCEEDED(swap.As(&sc2))) {
            sc2->SetMaximumFrameLatency(frameLatency);
            swapWait = sc2->GetFrameLatencyWaitableObject();
            presentSlotHeld = false;
        }
    }
    makeSwapRtv();
}

// The folder with nvngx_dlssnr.dll: DRAKAN_DLSS_NEURAL_DIR, the play folder's nr, the play folder.
std::wstring D3D11Backend::Impl::neuralDirectory() const {
    if (!cfg.neuralRuntimeDir.empty())
        return std::filesystem::u8path(cfg.neuralRuntimeDir).wstring();
    wchar_t executable[32768]{};
    const DWORD n = GetModuleFileNameW(nullptr, executable, (DWORD)std::size(executable));
    if (!n || n >= std::size(executable))
        return {};
    const auto folder = std::filesystem::path(executable).parent_path();
    std::error_code ignored;
    if (!std::filesystem::exists(folder / L"nr" / L"nvngx_dlssnr.dll", ignored) &&
        std::filesystem::exists(folder / L"nvngx_dlssnr.dll", ignored))
        return folder.wstring();
    return (folder / L"nr").wstring();
}

bool D3D11Backend::Impl::neuralAvailable(std::string& status) const {
    return dlssnr::runtimePresent(dev.Get(), neuralDirectory(), status);
}

std::string D3D11Backend::Impl::neuralStatus() const {
    if (!cfg.neuralRendering || !neuralEnabled)
        return neuralStatusText;
    std::string text = neuralPresentation.status(neuralStatusText);
    if (neuralSession && neuralSession->timing().evaluations) {
        char cost[96];
        std::snprintf(cost, sizeof cost, " Costs %.1f ms of GPU time per frame.", neuralSession->timing().gpuMs);
        text += cost;
    }
    return text;
}

void D3D11Backend::Impl::setNeural(bool on) {
    foreignContext(); // its passes and the upscaler use the context, partly through their own pointers
    neuralPresentation.reset();
    discardTemporalWorlds();
    for (auto& target : rts) {
        if (target->wstate == 1)
            finalizeWorld(*target);
        target->neuralState = 0;
        target->neuralOutputEpoch = 0;
    }
    motionHistory.reset();
    motionOrdinals.clear();
    motionWorldOpen = false;
    objectScope = {};
    neuralPrevious = {};
    if (combinedSr)
        combinedSr->reset();
    cfg.neuralRendering = on;
    upReset = true;
    camPrevValid = false;
    neuralReset = true;
    neuralHistoryValid = false;
    neuralFailures = {};
    neuralCompose.reset();
    // Gives the video memory back. NGX stays up until the renderer ends: starting it is what stops the game.
    if (neuralSession && !neuralSession->rest())
        neuralSession.reset();
    neuralStatusText = "DLSS 5 neural rendering off";
    const bool was = neuralEnabled;
    neuralEnabled = false;
    if (on) {
        setNeuralLook(cfg.neuralStyle, cfg.neuralStrength, cfg.neuralKeepColors);
        const auto start = std::chrono::steady_clock::now();
        if (neuralSession)
            neuralStatusText = neuralSession->ready();
        else
            neuralSession = dlssnr::Session::open(dev.Get(), neuralDirectory(), neuralStatusText);
        neuralEnabled = neuralSession != nullptr;
        std::fprintf(stderr, "[dlss-nr] %s (%.0f ms)\n", neuralStatusText.c_str(),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    if (was != neuralEnabled) {
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        depths.clear(); // depth buffers are readable while a pass needs them (createDepthTexture)
    }
}

void D3D11Backend::Impl::setNeuralLook(uint32_t style, float strength, bool keepColors) {
    cfg.neuralStyle = style;
    cfg.neuralStrength = strength;
    cfg.neuralKeepColors = keepColors; // ours, not an option of the runtime (dlssnr_compose.h)
    dlssnr::Tuning t;
    t.style = static_cast<dlssnr::Style>(style);
    t.strength = strength;
    // Test overrides of single options (docs/reference/dlss.md).
    const auto number = [](const char* name, float fallback) {
        const char* e = std::getenv(name);
        return e && *e ? static_cast<float>(std::atof(e)) : fallback;
    };
    t.preset = static_cast<dlssnr::Preset>(static_cast<uint32_t>(number("GSR_NR_PRESET", 0.0f)));
    t.style = static_cast<dlssnr::Style>(static_cast<uint32_t>(number("GSR_NR_STYLE", static_cast<float>(style))));
    t.strength = number("GSR_NR_STRENGTH", strength);
    t.detail = number("GSR_NR_DETAIL", t.detail);
    t.tone = number("GSR_NR_TONE", t.tone);
    t.skin = number("GSR_NR_SKIN", t.skin);
    t.networkRatio = number("GSR_NR_RATIO", t.networkRatio);
    t.characterMask = number("GSR_NR_MASK", 1.0f) != 0.0f;
    neuralTuning = dlssnr::sanitized(t);
}

// After a failure: the game goes on with its own picture until the option is switched on again.
void D3D11Backend::Impl::retireNeural(const std::string& failure) {
    neuralEnabled = false;
    neuralReset = true;
    neuralHistoryValid = false;
    neuralPresentation.reset();
    neuralCompose.reset();
    neuralSession.reset();
    neuralStatusText = "DLSS 5 disabled after failure: " + failure;
    std::fprintf(stderr, "[dlss-nr] %s\n", neuralStatusText.c_str());
}

void D3D11Backend::Impl::makeSwapRtv() {
    swapRtv.Reset();
    ComPtr<ID3D11Texture2D> bb;
    if (swap && !gone() && deviceOk(swap->GetBuffer(0, IID_PPV_ARGS(&bb)), "window image") &&
        !deviceOk(dev->CreateRenderTargetView(bb.Get(), nullptr, &swapRtv), "window image view"))
        swapRtv.Reset(); // presentLatched draws nothing without it
}

void D3D11Backend::Impl::resize(uint32_t w, uint32_t h) {
    if (!w || !h)
        return;
    if (!gone() && resizeFrameGen(w, h))
        return;
    if (!swap || gone())
        return;
    finishRayPass();
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    swapRtv.Reset();
    deviceOk(swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, swapFlags()), "window resize");
    swapW = w;
    swapH = h;
    makeSwapRtv();
}

ComPtr<ID3D11Texture2D> D3D11Backend::Impl::makeTex(uint32_t w, uint32_t h, UINT bind, DXGI_FORMAT fmt) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = bind;
    ComPtr<ID3D11Texture2D> t;
    if (gone() || !deviceOk(dev->CreateTexture2D(&d, nullptr, &t), "render texture"))
        t.Reset(); // callers handle a null texture; a removed device also stops gsr::Backend's forwarding
    return t;
}

void D3D11Backend::Impl::changeScale(uint32_t ns) {
    foreignContext(); // its passes and the upscaler use the context, partly through their own pointers
    if (ns == scale)
        return;
    // GPU render targets -> local memory (so nothing the game drew is lost), then drop every scale dependent
    // object; targets are re-created at the new size on demand and re-filled from local memory (syncRT), upscaled
    // with nearest filtering.
    discardTemporalWorlds();
    finalizeAllWorlds();
    flushAll();
    if (tp)
        tp->reset();
    upReset = true;
    camPrevValid = false;
    worldFrames = 0;
    lastWorldFrame = 0;
    drainSurfaces();
    gridCapture.open = false; // it points into rts, which is about to be freed
    gridCapture.rt = nullptr;
    rts.clear();
    depths.clear();
    neuralReset = true;
    neuralWorldClosed = true;
    neuralPrevious = {};
    motionHistory.reset();
    motionOrdinals.clear();
    motionWorldOpen = false;
    objectScope = {};
    if (combinedSr)
        combinedSr->reset();
    scale = ns; // dispTex (latched image) stays valid until the next latch re-renders it; latchedScale keeps
                // presenting it correctly
    mipBias = cfg.mipBiasAuto ? -std::log2((float)scale) : cfg.mipBias;
    if (upFactorCfg == 0)
        flushTexCaches(); // "auto" upscale factor depends on the internal scale
    st.liveScaleChanges++;
}

void D3D11Backend::Impl::applyLive(const LiveSettings& ls) {
    foreignContext(); // its passes and the upscaler use the context, partly through their own pointers
    using L = LiveSettings;
    if (ls.mask & L::F_ASPECT) {
        cfg.forcedAspect = ls.forcedAspect;
        cfg.stretchToWindow = ls.stretch;
    }
    if (ls.mask & L::F_FILTER)
        cfg.textureFilter = std::min(ls.filter, 2u);
    if (ls.mask & L::F_DEINT)
        cfg.deinterlace = std::min(ls.deinterlace, 2u);
    if (ls.mask & L::F_SHARP)
        cfg.sharpPresent = ls.sharp;
    if (ls.mask & L::F_TONE) {
        cfg.brightness = ls.brightness;
        cfg.contrast = ls.contrast;
    }
    if (ls.mask & L::F_TERRAIN) {
        cfg.terrainDetail = ls.terrainDetail;
        cfg.terrainCliffs = ls.terrainCliffs;
        cfg.terrainDetailStrength = ls.terrainStrength;
        initTerrain();
    }
    if (ls.mask & L::F_ANISO) {
        cfg.anisotropic = std::min(ls.aniso, 16u);
        aniso = cfg.anisotropic;
    }
    if (ls.mask & L::F_HWFILTER)
        cfg.hardwareTextureFilter = ls.hwFilter;
    if (ls.mask & L::F_MIP) {
        cfg.mipBiasAuto = ls.mipAuto;
        cfg.mipBias = ls.mipBias;
        userMipBias = ls.mipBias;
        mipBias = ls.mipAuto ? -std::log2((float)scale) : ls.mipBias;
    }
    bool flush = false, rescan = (ls.mask & L::F_RESCAN) != 0;
    if (ls.mask & L::F_TEXUP) {
        const uint32_t f = normUpFactor(ls.upFactor);
        const texup::Algo a = (texup::Algo)std::min(ls.upFilter, 2u);
        if (f != upFactorCfg || a != upAlgoCfg)
            flush = true;
        upFactorCfg = f;
        upAlgoCfg = a;
        cfg.textureUpscale = ls.upFactor;
        cfg.textureUpscaleFilter = ls.upFilter;
    }
    if ((ls.mask & L::F_REPLACE) && ls.replace != texReplace) {
        texReplace = ls.replace;
        cfg.textureReplace = texReplace;
        rescan = true;
    }
    if ((ls.mask & L::F_DUMP) && ls.dump != texDump) {
        texDump = ls.dump;
        cfg.textureDump = texDump;
        rescan = true;
        flush = true;
    }
    if (ls.mask & L::F_MATERIAL) {
        const material::Mode before = materialMode;
        cfg.materialDetail = std::min(ls.materialDetail, 2u);
        cfg.materialDetailStrength = ls.materialStrength;
        cfg.materialSpecular = ls.materialSpecular;
        initMaterial();
        if (materialMode != before) { // other classes, or maps to load / drop: decode the textures again
            rescan = true;
            flush = true;
        }
    }
    if (ls.mask & L::F_NATIVE_MENU) {
        nativeMenu = ls.nativeMenu;
        nativeMenuScreen = ls.nativeMenuScreen;
    }
    if (ls.mask & L::F_HUD)
        pauseHud.hostPush(hudScale, ls.hudScale);
    if (ls.mask & L::F_PAUSE_HUD)
        pauseHud.menu = ls.pauseMenuHudScale;
    if (ls.mask & (L::F_NATIVE_MENU | L::F_HUD | L::F_PAUSE_HUD))
        syncPauseHudScale("host");
    if (ls.mask & L::F_HUDSIZE)
        hudSize = ls.hudSize;
    if ((ls.mask & L::F_HLSMOOTH) && ls.hlSmooth != smoothHL) {
        smoothHL = ls.hlSmooth;
        flush = true;
    }
    if (rescan) {
        scanTexDir();
        flush = true;
    }
    if (flush)
        flushTexCaches();
    if (flush || rescan)
        ensurePool();
    if (ls.mask & L::F_SCALE)
        changeScale(ls.scale);
    if ((ls.mask & L::F_UPSCALER) && ls.upVendor != upVendor) {
        upVendor = ls.upVendor;
        upFault = true; // makes setUpscale start a fresh pipeline although the mode is the same
        if (!(ls.mask & L::F_UPSCALE))
            setUpscale(upMode, upPreset, upSharp);
    }
    if (ls.mask & L::F_UPSCALE)
        setUpscale(ls.upMode, ls.upPreset, ls.upSharp);
    if (ls.mask & L::F_AMBIENT_OCCLUSION) {
        if (cfg.ambientOcclusion == AmbientOcclusion::Off && ls.ambientOcclusion != AmbientOcclusion::Off) {
            discardTemporalWorlds();
            depths.clear(); // recreate cached depth targets with shader-readable views
        }
        cfg.ambientOcclusion = ls.ambientOcclusion;
        neuralReset = true;
        if (combinedSr)
            combinedSr->reset();
    }
    if (ls.mask & L::F_WATER) {
        if (ls.modernWater || ls.rayShadows || ls.rayReflections || ls.rayGlobalIllumination)
            startRayPrewarm(); // build the ray tracing device now, not inside the first world frame
        discardTemporalWorlds();
        const bool newlyEnabled = !(modernWater || rayShadows || rayReflections || rayGlobalIllumination) &&
                                  (ls.modernWater || ls.rayShadows || ls.rayReflections || ls.rayGlobalIllumination);
        modernWater = ls.modernWater;
        rayReflections = ls.rayReflections;
        rayShadows = ls.rayShadows;
        rayGlobalIllumination = ls.rayGlobalIllumination;
        lastPresentedWater = false;
        lastPresentedRay = false;
        if (newlyEnabled)
            flushTexCaches();
        // Disabling does not leave stale AS triangles or an enhanced epoch.
        drainSurfaces();
        for (auto& target : rts) {
            target->surface.triangles.clear();
            target->surface.epoch = target->surfaceSubmittedEpoch = 0;
            target->waterOutputEpoch = target->rayOutputEpoch = 0;
        }
        depths.clear();
        neuralReset = true;
        motionHistory.reset();
        if (neuralGuides)
            neuralGuides->reset();
        if (combinedSr)
            combinedSr->reset();
    }
    if (ls.mask & L::F_NEURAL)
        setNeural(ls.neural);
    if (ls.mask & L::F_NEURAL_LOOK)
        setNeuralLook(ls.neuralStyle, ls.neuralStrength,
                      ls.neuralKeepColors); // the next evaluation uses it, the history stays
    if ((ls.mask & L::F_NEURAL_RES) && ls.neuralResolution != neuralResolution) {
        // NR and SR now see different images: neither history carries over.
        discardTemporalWorlds();
        neuralResolution = ls.neuralResolution;
        neuralCompose.reset();
        neuralReset = true;
        neuralHistoryValid = false;
        motionHistory.reset();
        if (neuralGuides)
            neuralGuides->reset();
        if (combinedSr)
            combinedSr->reset();
    }
    if (flush || (ls.mask & L::F_SCALE)) {
        // released textures / targets are only destroyed by D3D once the context no longer references them: unbind
        // and flush
        ID3D11ShaderResourceView* nulSrv[16] = {};
        ctx->PSSetShaderResources(0, 16, nulSrv);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->Flush();
    }
    if (ls.mask & L::F_VSYNC)
        vsyncOn = ls.vsync;
    if (ls.mask & L::F_FRAMEGEN)
        setFrameGeneration(ls.frameGen);
    if (ls.mask & L::F_LATENCY) {
        frameLatency = ls.latency; // also for a swap chain made later
        ComPtr<IDXGISwapChain2> sc2;
        if (swap && SUCCEEDED(swap.As(&sc2)))
            sc2->SetMaximumFrameLatency(ls.latency);
    }
    publishVertexReaders();
}

void D3D11Backend::Impl::reset() {
    foreignContext(); // its passes and the upscaler use the context, partly through their own pointers
    engineWorldOpen = false;
    gridCapture.open = false;
    gridCapture.rt = nullptr;
    // Guest reset invalidates scene and GPU history; discard pending world phases.
    for (auto& r : rts)
        r->wstate = 0;
    if (tp)
        tp->reset();
    camCur = {};
    camPrev = {};
    neuralReset = true;
    neuralWorldClosed = true;
    neuralPrevious = {};
    sceneCamera = {};
    waterWorldCamera = {};
    motionHistory.reset();
    motionOrdinals.clear();
    motionWorldOpen = false;
    objectScope = {};
    if (combinedSr)
        combinedSr->reset();
    upReset = true;
    camPrevValid = false;
    worldFrames = 0;
    lastWorldFrame = 0;
    curJx = curJy = 0;
    drainSurfaces();
    rts.clear();
    depths.clear();
    texCache.clear();
    texBytes = 0;
    upCache.clear();
    upBytes = 0;
}

} // namespace gsr
