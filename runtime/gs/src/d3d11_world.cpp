// Temporal/neural world passes: world entry and resolve, depth stretch, object motion, upscaler setup.
#include "d3d11_backend_impl.h"
#include "ambient_occlusion.h"
#include "shader_cache.h"
#include <cstddef>

namespace gsr {

bool D3D11Backend::Impl::enterWorld(RT& rt, DepthBuf& db, uint32_t zbp, float zmax, int sx1, int sy1) {
    foreignContext(); // its passes and the upscaler use the context, partly through their own pointers
    if (gone())       // a removed device: no world passes (d3d11_device_loss.cpp)
        return false;
    const uint32_t fw = std::min<uint32_t>((uint32_t)sx1 + 1, rt.w), fh = std::min<uint32_t>((uint32_t)sy1 + 1, rt.h);
    if (!db.srv || !db.dsv) {
        upFault = true;
        upStatusText = "Upscaler: readable depth allocation failed";
        return false;
    }
    if (!camCur.haveVP || !camCur.haveSO)
        return false;
    rt.wgeom = worldGeometry(fw, fh);
    for (auto& other : rts)
        if (other.get() != &rt)
            finalizeWorld(*other);
    if (!tp->prepare(rt.wgeom, upMode, upPreset, camCur)) {
        upStatusText = tp->status();
        upFault = true;
        return false;
    }
    rt.wcam = camCur;
    rt.wzbp = zbp;
    rt.wzmax = zmax;
    const TemporalPipeline::Geom& g = rt.wgeom;
    if (g.renderW < g.outW || g.renderH < g.outH) {
        // what was drawn so far (clear, backdrop) was drawn at full resolution: shrink it into the render rectangle
        ID3D11ShaderResourceView* srv = snapshot(rt, nullptr);
        if (!tp->stretch(srv, rt.w * scale, rt.h * scale, g.outW, g.outH, rt.rtv.Get(), g.renderW, g.renderH, true)) {
            upFault = true;
            upStatusText = "Upscaler: backdrop copy failed";
            return false;
        }
    }
    ctx->ClearDepthStencilView(db.dsv.Get(), D3D11_CLEAR_DEPTH, 0.0f, 0);
    rt.wstate = 1;
    rt.wframe = frame;
    if (lastWorldFrame != 0 && frame - lastWorldFrame > 12)
        upReset = true; // paused / menu / loading in between: history is stale
    tp->jitter(worldFrames, g, curJx, curJy);
    if (hud::frozenWorld(sceneCamera.guiScreen, nativeMenu, nativeMenuScreen))
        curJx = curJy = 0; // a still world under the pause menu must not be resampled (hud_page.h)
    rt.wjx = curJx;
    rt.wjy = curJy;
    if (tpLog)
        std::fprintf(stderr,
                     "[dlss] f%llu enter world fbp=%u frame %ux%u render %ux%u out %ux%u jitter %.3f,%.3f reset=%d "
                     "cam=%d/%d\n",
                     (unsigned long long)frame, rt.fbp, g.frameW, g.frameH, g.renderW, g.renderH, g.outW, g.outH, curJx,
                     curJy, (int)upReset, (int)camCur.haveVP, (int)camCur.haveSO);
    return true;
}

bool D3D11Backend::Impl::stretchDepth(DepthBuf& depth, uint32_t sourceW, uint32_t sourceH, uint32_t destW,
                                      uint32_t destH, float jitterX, float jitterY) {
    if (!depth.srv || !depth.dsv || !psStretchDepth || !cbPresent)
        return false;
    if (!depth.copy) {
        D3D11_TEXTURE2D_DESC desc{};
        depth.tex->GetDesc(&desc);
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> copy;
        ComPtr<ID3D11ShaderResourceView> srv;
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_R32_FLOAT;
        view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        view.Texture2D.MipLevels = 1;
        if (FAILED(dev->CreateTexture2D(&desc, nullptr, &copy)) ||
            FAILED(dev->CreateShaderResourceView(copy.Get(), &view, &srv)))
            return false;
        depth.copy = copy;
        depth.copySrv = srv;
    }
    const float params[8] = {(float)sourceW, (float)sourceH, (float)destW, (float)destH, jitterX, jitterY, 0, 0};
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(map(cbPresent.Get(), D3D11_MAP_WRITE_DISCARD, mapped, "depth stretch constants")))
        return false;
    std::memcpy(mapped.pData, params, sizeof(params));
    ctx->Unmap(cbPresent.Get(), 0);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    gpuPasses.checkpoint("depth copy");
    ctx->CopyResource(depth.copy.Get(), depth.tex.Get());
    gpuPasses.checkpoint("depth stretch draw");
    ctx->OMSetRenderTargets(0, nullptr, depth.dsv.Get());
    // The world's draws leave a two-source blend bound. Intel UHD 630 hangs when a shader without a second colour is
    // drawn with it (docs/journal/2026-12-28/fsr-intel-hang.md), even with no colour target.
    ctx->OMSetBlendState(blendOff.Get(), nullptr, 0xffffffffu);
    ctx->OMSetDepthStencilState(getDepthState(D3D11_COMPARISON_ALWAYS, true), 0);
    const D3D11_VIEWPORT vp{0, 0, (float)destW, (float)destH, 0, 1};
    const D3D11_RECT sc{0, 0, (LONG)destW, (LONG)destH};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetScissorRects(1, &sc);
    ctx->RSSetState(rast.Get());
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vsFull.Get(), nullptr, 0);
    ctx->PSSetShader(psStretchDepth.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(2, 1, cbPresent.GetAddressOf());
    ctx->PSSetShaderResources(0, 1, depth.copySrv.GetAddressOf());
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(0, 1, &none);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    return true;
}

bool D3D11Backend::Impl::restoreWorldDepth(RT& rt, DepthBuf& depth, bool resolved) {
    if (rt.wgeom.renderW == rt.wgeom.outW && rt.wgeom.renderH == rt.wgeom.outH)
        return true;
    // Spatial color recovery is an unjittered stretch of the raster image;
    // only a resolved SR output uses the unjittered output-grid mapping.
    if (stretchDepth(depth, rt.wgeom.renderW, rt.wgeom.renderH, rt.wgeom.outW, rt.wgeom.outH, resolved ? rt.wjx : 0,
                     resolved ? rt.wjy : 0))
        return true;
    // Allocation/map failures happen before stretchDepth updates its copy.
    // The entry snapshot therefore still has full-coordinate depth. Restore
    // that baseline rather than handing reduced depth to native UI draws.
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    if (depth.copy)
        ctx->CopyResource(depth.tex.Get(), depth.copy.Get());
    upFault = true;
    neuralReset = true;
    upStatusText = "SR depth restore failed; native depth baseline restored and reduced rendering disabled";
    std::fprintf(stderr, "[dlss-sr] %s\n", upStatusText.c_str());
    return false;
}

void D3D11Backend::Impl::enterTemporalWorld(RT& rt, uint32_t zbp, float zmax, uint64_t xyoffset) {
    foreignContext(); // its passes and the upscaler use the context, partly through their own pointers
    if (gone())
        return;
    GpuPassTimer::Scope gpuPass(gpuPasses, gpupass::Pass::WorldEntry);
    dumpTemporalStage("entry-color", rt.tex.Get());
    rt.neuralState = 1;
    rt.temporalEpoch = motionEpoch;
    rt.temporalSR = false;
    rt.srViewSrv.Reset(); // this world replaces the picture the target was written from
    rt.neuralCamera = sceneCamera;
    rt.neuralDepth = zbp;
    rt.neuralZmax = zmax;
    rt.neuralXY[0] = (float)bitsOf(xyoffset, 0, 16);
    rt.neuralXY[1] = (float)bitsOf(xyoffset, 32, 16);
    rt.wgeom = {};
    rt.wgeom.frameW = sceneCamera.frameWidth;
    rt.wgeom.frameH = sceneCamera.frameHeight;
    rt.wgeom.outW = rt.wgeom.renderW = rt.wgeom.frameW * scale;
    rt.wgeom.outH = rt.wgeom.renderH = rt.wgeom.frameH * scale;
    rt.wjx = rt.wjy = 0;
    // One temporal feature/history owns one complete world target. Reserve
    // before any reduced draw, rather than competing at EndWorld.
    if ((temporalOwnerEpoch == motionEpoch && temporalOwner != &rt) ||
        (neuralEnabled && neuralLastPresent == presentCount)) {
        rt.neuralState = 2;
        return;
    }
    auto* readableDepth = getDepth(zbp, rt.w, rt.h);
    if (!readableDepth || !readableDepth->srv) {
        rt.neuralState = 2;
        neuralReset = true;
        return;
    }
    temporalOwner = &rt;
    temporalOwnerEpoch = motionEpoch;
    if (!neuralGuides) {
        shader_compile::Timed timed("nr_guides pipeline");
        neuralGuides = std::make_unique<nr::guides::Guides>(dev.Get(), ctx.Get());
    }
    if (!upMode || upFault || (neuralEnabled && neuralLastPresent == presentCount))
        return;
    if (!combinedSr) {
        shader_compile::Timed timed("sr_combined pipeline");
        combinedSr = std::make_unique<sr_combined::Pipeline>(dev.Get(), ctx.Get());
    }
    if (!tp) {
        shader_compile::Timed timed("temporal pipeline");
        tp = std::make_unique<TemporalPipeline>(dev.Get(), ctx.Get(), upVendor);
    }
    const auto geometry = worldGeometry(rt.wgeom.frameW, rt.wgeom.frameH);
    const sr_combined::Config config{
        {geometry.renderW, geometry.renderH}, {geometry.resolveW, geometry.resolveH}, upMode, upPreset, upVendor};
    if (!combinedSr->configure(config)) {
        upStatusText = combinedSr->status();
        upFault = true;
        return;
    }
    rt.wgeom = geometry;
    {
        // GSR_TEMPORAL_JITTER_INDEX=<n>: every world takes sample n of the jitter sequence (matched upscaler inputs of
        // two worlds, GSR_TEMPORAL_DUMP_EPOCHS). Diagnosis only: a fixed sample gives the upscaler nothing to resolve.
        static const char* const fixed = std::getenv("GSR_TEMPORAL_JITTER_INDEX");
        sr_combined::Pipeline::jitter(fixed && *fixed ? std::strtoull(fixed, nullptr, 10) : motionGuideSerial + 1,
                                      config, rt.wjx, rt.wjy);
    }
    if (hud::frozenWorld(sceneCamera.guiScreen, nativeMenu, nativeMenuScreen))
        rt.wjx = rt.wjy = 0; // a still world under the pause menu must not be resampled (hud_page.h)
    if (geometry.renderW != geometry.outW || geometry.renderH != geometry.outH) {
        // Inventory clears only its preview depth rectangle. Leaving that
        // clear in full-resolution coordinates makes reduced world draws
        // test against stale UI depth, cutting holes out of the scenery.
        if (!stretchDepth(*readableDepth, geometry.outW, geometry.outH, geometry.renderW, geometry.renderH)) {
            upStatusText = "SR depth resize failed";
            upFault = true;
            rt.wgeom.renderW = geometry.outW;
            rt.wgeom.renderH = geometry.outH;
            rt.wjx = rt.wjy = 0;
            return;
        }
        gpuPasses.checkpoint("backdrop copy");
        auto* image = snapshot(rt, nullptr);
        gpuPasses.checkpoint("backdrop stretch");
        if (!tp->stretch(image, rt.w * scale, rt.h * scale, geometry.outW, geometry.outH, rt.rtv.Get(),
                         geometry.renderW, geometry.renderH, true, true)) {
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->CopyResource(readableDepth->tex.Get(), readableDepth->copy.Get());
            upStatusText = "SR backdrop copy failed";
            upFault = true;
            rt.wgeom.renderW = geometry.outW;
            rt.wgeom.renderH = geometry.outH;
            rt.wjx = rt.wjy = 0;
            return;
        }
        rt.copyValid = false;
    }
    rt.temporalSR = true;
    upStatusText = combinedSr->status();
    if (tpLog)
        std::fprintf(stderr,
                     "[dlss-sr] begin epoch=%llu render=%ux%u output=%ux%u target=%ux%u windowSized=%d lodBias=%.3f "
                     "jitter=%g,%g NR=%d\n",
                     (unsigned long long)motionEpoch, geometry.renderW, geometry.renderH, geometry.resolveW,
                     geometry.resolveH, geometry.outW, geometry.outH, (int)geometry.windowSized, geometry.lodBias,
                     rt.wjx, rt.wjy, (int)neuralEnabled);
}

void D3D11Backend::Impl::restoreTemporalAlpha(RT& rt, ID3D11ShaderResourceView* alpha, uint32_t width,
                                              uint32_t height) {
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ctx->OMSetRenderTargets(1, rt.rtv.GetAddressOf(), nullptr);
    ctx->OMSetDepthStencilState(getDepthState(D3D11_COMPARISON_ALWAYS, false), 0);
    ctx->OMSetBlendState(getBlendState(false, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, 8), nullptr,
                         0xffffffffu);
    const D3D11_VIEWPORT vp{0, 0, (float)width, (float)height, 0, 1};
    const D3D11_RECT sc{0, 0, (LONG)width, (LONG)height};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetScissorRects(1, &sc);
    ctx->RSSetState(rast.Get());
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vsFull.Get(), nullptr, 0);
    ctx->PSSetShader(psCopyRGBA.Get(), nullptr, 0);
    ctx->PSSetSamplers(0, 1, smpPt.GetAddressOf());
    ctx->PSSetShaderResources(0, 1, &alpha);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(0, 1, &none);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
}

// GSR_UPSCALE_WINDOW_OUTPUT=0 restores the pipeline from before 12 November 2026 for comparisons: the upscaler
// writes the whole target, output-sized guides are rebuilt after it, and colour and alpha go back in two passes.
static bool upscaleWindowOutput() {
    static const bool on = [] {
        const char* value = std::getenv("GSR_UPSCALE_WINDOW_OUTPUT");
        return !value || value[0] != '0';
    }();
    return on;
}

// How a world frame reaches the window, for upscale::plan: zeros unless the presenter can show a window-sized
// picture unscaled (weave, one display circuit at the target's corner, a known window viewport).
upscale::View D3D11Backend::Impl::presentView() const {
    const bool windowOutput = upscaleWindowOutput();
    if (!windowOutput || !haveLatch || !displayAtOrigin || cfg.deinterlace != 0 || !psPresentView)
        return {};
    // The display size of the last latched world when there was one: a menu shown in between (another display
    // size) must not change the plan, and with it the upscaler's history, for the world that follows it.
    if (worldDisplayW && worldDisplayH)
        return {worldDisplayW, worldDisplayH, vpW, vpH, runtimeFlags().upscaleBeyondTarget};
    return {latchedW, latchedH, vpW, vpH, runtimeFlags().upscaleBeyondTarget};
}

// Geometry of a world frame under the upscaler (the rule is upscale::plan, upscale_render_size.h).
TemporalPipeline::Geom D3D11Backend::Impl::worldGeometry(uint32_t fw, uint32_t fh) const {
    return tp->geometry(fw, fh, scale, upMode, presentView());
}

// The first draw of a world that asks for object motion: the switches a world is drawn with and the empty map of where
// valid entries lie. The target itself is made and cleared by ensureMotionTarget, with GSR_MOTION_LAZY (default on)
// only once a draw writes to it: a world without tracked draws has none, and the guides then use the camera motion
// throughout, as they did for a target of invalid entries.
void D3D11Backend::Impl::beginMotionWorld(RT& rt) {
    if (rt.motionWorldEpoch == motionEpoch)
        return;
    rt.motionWorldEpoch = motionEpoch;
    // GSR_VELOCITY_SKIP_TOGGLE=<s> (test): the skip switches at a world's start every s seconds, beginning with the
    // configured state, so both are measured in one run under the same load.
    if (const double period = runtimeFlags().velocitySkipToggle; period > 0) {
        static const bool configured = velocitySkip;
        static const auto start = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        const auto phase = (long long)(std::chrono::duration<double>(now - start).count() / period);
        const bool on = (phase % 2 == 0) == configured;
        if (on != velocitySkip || phase == 0) {
            static long long logged = -1;
            if (phase != logged) {
                logged = phase;
                std::fprintf(
                    stderr, "[velocity-skip] now %s at %lld us\n", on ? "on" : "off",
                    (long long)std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
            }
        }
        velocitySkip = on;
    }
    motionPrepareFast = runtimeFlags().motionPrepareFast && !dlssPathToggledOff();
    motionTrackFused = motionPrepareFast && runtimeFlags().motionTrackFused && !dlssCanyonToggledOff();
    motionHistory.setFast(motionPrepareFast);
    motionHistory.setVerify(runtimeFlags().motionPrepareVerify);
    motionLazy = runtimeFlags().motionLazy && !dlssCpuToggledOff();
    rt.motionCoverage.reset(rt.w * scale, rt.h * scale);
}

bool D3D11Backend::Impl::ensureMotionTarget(RT& rt) {
    if (gone())
        return false;
    beginMotionWorld(rt);
    D3D11_TEXTURE2D_DESC desc{};
    if (rt.motionTex)
        rt.motionTex->GetDesc(&desc);
    if (!rt.motionTex || !rt.motionRtv || !rt.motionSrv || desc.Width != rt.w * scale || desc.Height != rt.h * scale) {
        rt.motionRtv.Reset();
        rt.motionSrv.Reset();
        rt.motionTex.Reset();
        rt.motionEpoch = 0;
        auto texture = makeTex(rt.w * scale, rt.h * scale, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                               DXGI_FORMAT_R32G32B32A32_FLOAT);
        ComPtr<ID3D11RenderTargetView> rtv;
        ComPtr<ID3D11ShaderResourceView> srv;
        if (!texture || FAILED(dev->CreateRenderTargetView(texture.Get(), nullptr, &rtv)) ||
            FAILED(dev->CreateShaderResourceView(texture.Get(), nullptr, &srv)))
            return false;
        rt.motionTex = std::move(texture);
        rt.motionRtv = std::move(rtv);
        rt.motionSrv = std::move(srv);
        rt.motionShadowTex.Reset();
        rt.motionShadowRtv.Reset();
    }
    if (velocitySkipVerify && !rt.motionShadowRtv) { // GSR_VELOCITY_SKIP_VERIFY: every pass, as without the skip
        auto texture = makeTex(rt.w * scale, rt.h * scale, D3D11_BIND_RENDER_TARGET, DXGI_FORMAT_R32G32B32A32_FLOAT);
        ComPtr<ID3D11RenderTargetView> rtv;
        if (texture && SUCCEEDED(dev->CreateRenderTargetView(texture.Get(), nullptr, &rtv))) {
            rt.motionShadowTex = std::move(texture);
            rt.motionShadowRtv = std::move(rtv);
            rt.motionEpoch = 0; // both cleared below
        }
    }
    if (rt.motionEpoch != motionEpoch) {
        clearMotionTarget(rt);
        rt.motionEpoch = motionEpoch;
    }
    return true;
}

void D3D11Backend::Impl::clearMotionTarget(RT& rt) {
    const float clear[4]{};
    ctx.raw()->ClearRenderTargetView(rt.motionRtv.Get(), clear);
    if (rt.motionShadowRtv)
        ctx.raw()->ClearRenderTargetView(rt.motionShadowRtv.Get(), clear);
    rt.motionCoverage.reset(rt.w * scale, rt.h * scale);
    rt.motionShadowBlind = false;
}

// A joined draw (gs_draw.inl, drawSegments) is tracked as one batch: the same as its segments only while nothing is
// tracked (no temporal world, or an open scope without object or mesh, which History::track refuses whatever the
// vertices; its ordinals are never looked up).
bool D3D11Backend::Impl::joinKeepsMotion() const {
    const bool active = motionWorldOpen && (neuralEnabled || upMode || frameGenGuides());
    return !active || !objectScope.objectId || !objectScope.meshId;
}

bool D3D11Backend::Impl::prepareObjectMotion(RT& rt, const GsDrawState& s, const DrawVertex* vertices, uint32_t count,
                                             float sx, float sy) {
    const bool active = motionWorldOpen && (neuralEnabled || upMode || frameGenGuides()) && rt.neuralState == 1;
    if (!active || gone())
        return false;
    beginMotionWorld(rt);
    if ((!motionLazy || velocitySkipVerify) && !ensureMotionTarget(rt))
        return false;
    auto invalidateMotion = [&]() {
        clearMotionTarget(rt);
        return false;
    };
    // One history entry per run of vertices under one scope: the whole batch, or the segments between the scope
    // notes that arrived while the batch was open (motion_segments.h). A segment is tracked exactly as the separate
    // draw it used to be.
    // GSR_MOTION_PREPARE_FAST (on by default): a segment that does not match has the default entry (no previous
    // position) throughout and a matched one a valid entry at every vertex (History::track). The stream is written in
    // place: History::track writes a tracked segment's entries straight into it, default entries fill the gaps, and a
    // draw none of whose segments matched is never built at all: it is the default entry throughout and written so
    // into the upload, only when its pass is drawn. History::track itself runs its vertex loops without early exits.
    // Same bytes uploaded, same passes left out: GSR_MOTION_PREPARE_VERIFY=1 assembles the stream as before beside it
    // and keeps a second history with the first track() implementation, and counts every difference.
    const bool fast = motionPrepareFast;
    const bool verify = runtimeFlags().motionPrepareVerify;
    uint32_t filled = 0; // fast: entries of motionPrevious written for this draw
    if (fast && motionPrevious.size() < count)
        motionPrevious.resize(count);
    // Tracks one segment and returns whether it matched. The first implementation (`fast` off) writes the segment's
    // entries into `output`, defaults included; the fast one into motionPrevious at `first`, tracked segments only.
    const auto trackSegment = [&](uint32_t first, uint32_t n, std::vector<motion::Previous>& output) {
        motion::Key key{objectScope.objectId, objectScope.generation, objectScope.meshId,
                        objectScope.partId,   objectScope.passKey,    0};
        // A key without object or mesh is refused below whatever its ordinal, and an ordinal counts only its own key:
        // with motionTrackFused such a draw (most scenery) skips the map.
        if (!motionTrackFused || (key.object && key.mesh))
            key.batch = motionOrdinals[key]++;
        const uint32_t required = ObjectMotionScope::Valid | ObjectMotionScope::TopologyStable;
        const uint32_t rejected = ObjectMotionScope::Reset | ObjectMotionScope::Clipped | ObjectMotionScope::Ambiguous |
                                  ObjectMotionScope::Rejected;
        const bool known = (objectScope.flags & required) == required && !(objectScope.flags & rejected);
        motionScopedBatches += known;
        if (!known || !key.object || !key.mesh) {
            // History::track refuses these before it looks at a vertex: no previous position, nothing stored.
            if (!fast)
                output.assign(n, {});
            if (verify)
                motionPrepareReference.resize(motionPrepareReference.size() + n);
            ++motionRejectedBatches;
            return false;
        }
        uint64_t topology = objectScope.topologyHash;
        for (uint64_t value : {uint64_t(n), s.tex0, s.alpha, uint64_t(s.flags), s.test})
            topology = (topology ^ value) * 1099511628211ull;
        // Fused (fast path, GSR_MOTION_TRACK_FUSED): History::track reads the draw's vertices itself, converting
        // each with the expressions below, in the same pass as its checks and the copy it keeps.
        const bool fused = fast && motionTrackFused;
        if (!fused) {
            motionVertices.resize(n);
            for (uint32_t i = 0; i < n; ++i) {
                const auto& v = vertices[first + i];
                const float iq = (s.flags & DF_FST) ? 1.0f : (v.q != 0 ? 1.0f / v.q : 0);
                motionVertices[i] = {v.x, v.y, v.z, v.s * iq, v.t * iq};
            }
        }
        motion::Result result;
        if (!fast)
            result = motionHistory.track(key, topology, motionVertices.data(), n, sx, sy, known, output);
        else {
            std::fill(motionPrevious.begin() + filled, motionPrevious.begin() + first, motion::Previous{});
            if (fused) {
                static_assert(offsetof(DrawVertex, x) == 0 && offsetof(DrawVertex, y) == 4 &&
                                  offsetof(DrawVertex, z) == 8 && offsetof(DrawVertex, s) == 32 &&
                                  offsetof(DrawVertex, t) == 36 && offsetof(DrawVertex, q) == 40,
                              "motion::Source offsets");
                const motion::Source source{
                    &vertices[first].x, sizeof(DrawVertex) / sizeof(float), 0, 1, 2, 8, 9, 10, (s.flags & DF_FST) != 0};
                result = motionHistory.track(key, topology, source, n, sx, sy, known, motionPrevious.data() + first);
            } else
                result = motionHistory.track(key, topology, motionVertices.data(), n, sx, sy, known,
                                             motionPrevious.data() + first);
            filled = first + n;
            if (verify)
                motionPrepareReference.insert(motionPrepareReference.end(), motionPrevious.begin() + first,
                                              motionPrevious.begin() + first + n);
        }
        if (result.matched) {
            ++motionMatchedBatches;
            motionMatchedVertices += n;
        } else
            ++motionRejectedBatches;
        return result.matched;
    };
    bool anyMatched = false;
    if (verify)
        motionPrepareReference.clear();
    if (pendingMotionNotes && vertices == pendingMotionBase && count == pendingMotionCount) {
        if (!fast)
            motionPrevious.clear();
        motion::forEachSegment(
            pendingMotionNotes, pendingMotionNoteCount, count,
            [&](const ObjectMotionScope& scope) { applyObjectMotion(scope); },
            [&](uint32_t first, uint32_t n) {
                anyMatched |= trackSegment(first, n, motionSegmentPrevious);
                if (!fast)
                    motionPrevious.insert(motionPrevious.end(), motionSegmentPrevious.begin(),
                                          motionSegmentPrevious.end());
            });
        pendingMotionNotes = nullptr; // consumed
    } else
        anyMatched = trackSegment(0, count, motionPrevious);
    // The stream: as tracked (first implementation), or in the fast path the tracked entries and defaults up to the
    // draw's end when a segment matched, else nothing (default throughout, written at the upload).
    const bool streamBuilt = !fast || anyMatched;
    if (fast && anyMatched)
        std::fill(motionPrevious.begin() + filled, motionPrevious.begin() + count, motion::Previous{});
    if (verify && fast) { // motionPrepareReference: the stream assembled as before
        bool referenceValid = false;
        for (const auto& p : motionPrepareReference)
            referenceValid |= p.valid != 0;
        bool same = referenceValid == anyMatched && motionPrepareReference.size() == count;
        if (same && anyMatched)
            same = std::memcmp(motionPrevious.data(), motionPrepareReference.data(),
                               count * sizeof(motion::Previous)) == 0;
        else if (same) {
            const motion::Previous none{};
            for (const auto& p : motionPrepareReference)
                same &= std::memcmp(&p, &none, sizeof none) == 0;
        }
        ++motionPrepareChecked;
        motionPrepareDiffer += !same;
    }
    // [video] velocity_skip (motion_coverage.h): a draw without a previous position anywhere writes only invalid
    // entries; where none of this world's entries can be valid under it yet, its pass changes nothing the guides read.
    // The box is of the vertices as handed over; the draw code moves vertices afterwards only for HUD and menu
    // artwork outside the engine's world (not taken here) and by at most two GS pixels for a menu highlight or an
    // inventory font shadow (inside the margin).
    velocityLeftOut = false;
    if (velocitySkip) {
        bool mayBeValid = anyMatched;
        if (!fast) {
            mayBeValid = false;
            for (const auto& p : motionPrevious)
                if (p.valid != 0) {
                    mayBeValid = true;
                    break;
                }
        }
        // While no valid entry lies anywhere in this world's target, a draw without one is left out whatever its box.
        if (motionLazy && !mayBeValid && engineWorldOpen && !rt.motionCoverage.any()) {
            ++velocityPassesLeftOut;
            if (!rt.motionShadowRtv)
                return false;
            velocityLeftOut = true; // verify: drawn into the shadow target only
        } else {
            const int32_t margin = (int32_t)std::ceil(2.0f * std::max(sx, sy)) + 2;
            const motion_coverage::Rect box = motion_coverage::bounds(
                vertices, count, sx, sy, margin, rt.motionCoverage.width(), rt.motionCoverage.height());
            const bool leaveOut = engineWorldOpen && !mayBeValid &&
                                  (runtimeFlags().velocitySkipIgnoreGrid || !rt.motionCoverage.touches(box));
            // The first pass of the world makes and clears the target, which empties the map: before the mark below.
            if (!leaveOut && !ensureMotionTarget(rt))
                return false;
            if (!engineWorldOpen) {
                if (mayBeValid) // outside the engine's world positions may still move: no box is trusted
                    rt.motionCoverage.markAll();
            } else if (mayBeValid)
                rt.motionCoverage.mark(box);
            else if (leaveOut) {
                ++velocityPassesLeftOut;
                if (!rt.motionShadowRtv)
                    return false;
                velocityLeftOut = true; // verify: drawn into the shadow target only
            }
        }
        velocityPassesDrawn += !velocityLeftOut;
    } else if (!ensureMotionTarget(rt))
        return false;
    const uint32_t bytes = count * sizeof(motion::Previous);
    // Ring buffer like the draw vertex buffer: a DISCARD per draw blocked Map once the GPU ran a frame behind.
    if (!motionVb || bytes > motionVbCapacity / 4) {
        const uint32_t capacity = std::max(bytes * 4, 4u << 20);
        ComPtr<ID3D11Buffer> buffer;
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = capacity;
        d.Usage = D3D11_USAGE_DYNAMIC;
        d.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(dev->CreateBuffer(&d, nullptr, &buffer)))
            return invalidateMotion();
        motionVb = std::move(buffer);
        motionVbCapacity = capacity;
        motionVbOffset = capacity; // the first map discards
    }
    D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (bytes > motionVbCapacity - motionVbOffset) {
        mode = D3D11_MAP_WRITE_DISCARD;
        motionVbOffset = 0;
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(map(motionVb.Get(), mode, mapped, "motion vertices")))
        return invalidateMotion();
    motionVbDrawOffset = motionVbOffset;
    motionVbOffset += bytes;
    auto* const out = reinterpret_cast<motion::Previous*>(static_cast<uint8_t*>(mapped.pData) + motionVbDrawOffset);
    if (streamBuilt)
        std::memcpy(out, motionPrevious.data(), bytes);
    else
        std::fill(out, out + count, motion::Previous{});
    ctx.raw()->Unmap(motionVb.Get(), 0);
    return true;
}

void D3D11Backend::Impl::drawAmbientOcclusion(RT& rt) {
    const auto& cam = rt.neuralCamera;
    const uint32_t w = rt.wgeom.renderW, h = rt.wgeom.renderH;
    ambient_occlusion::Constants k{};
    if (cam.frameWidth > rt.w || cam.frameHeight > rt.h ||
        !ambient_occlusion::setup(k, cfg.ambientOcclusion, cam, rt.neuralXY, rt.neuralZmax, w, h, rt.wjx, rt.wjy))
        return;
    DepthBuf* depth = getDepth(rt.neuralDepth, rt.w, rt.h);
    if (!depth || !depth->srv)
        return;
    if (!ambientOcclusionTried) {
        ambientOcclusionTried = true;
        const auto& source = ambient_occlusion::hlsl;
        auto create = [&](const char* entry, ComPtr<ID3D11PixelShader>& shader) {
            ComPtr<ID3DBlob> bytecode, error;
            if (SUCCEEDED(shader_compile::compile(source, sizeof(source) - 1, "ambient_occlusion", nullptr, entry,
                                                  "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, &bytecode, &error)))
                dev->CreatePixelShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader);
            if (!shader)
                std::fprintf(stderr, "[ambient-occlusion] D3D11 shader '%s' unavailable: %s\n", entry,
                             error ? static_cast<const char*>(error->GetBufferPointer())
                                   : "could not create pixel shader");
        };
        create("main", psAmbientOcclusion);
        create("resolve", psAmbientOcclusionResolve);
    }
    if (!psAmbientOcclusion || !psAmbientOcclusionResolve)
        return;
    D3D11_TEXTURE2D_DESC td{};
    if (ambientOcclusionTex)
        ambientOcclusionTex->GetDesc(&td);
    if (td.Width != w || td.Height != h) {
        ambientOcclusionTex.Reset();
        ambientOcclusionRtv.Reset();
        ambientOcclusionSrv.Reset();
        td = {};
        td.Width = w;
        td.Height = h;
        td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
        td.Format = DXGI_FORMAT_R8G8_UNORM;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &ambientOcclusionTex)) ||
            FAILED(dev->CreateRenderTargetView(ambientOcclusionTex.Get(), nullptr, &ambientOcclusionRtv)) ||
            FAILED(dev->CreateShaderResourceView(ambientOcclusionTex.Get(), nullptr, &ambientOcclusionSrv))) {
            ambientOcclusionTex.Reset(); // tried again with the next world
            return;
        }
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(map(cbPresent.Get(), D3D11_MAP_WRITE_DISCARD, mapped, "ambient occlusion constants")))
        return;
    std::memcpy(mapped.pData, &k, sizeof(k));
    ctx->Unmap(cbPresent.Get(), 0);
    ctx->OMSetRenderTargets(1, ambientOcclusionRtv.GetAddressOf(), nullptr);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    const D3D11_VIEWPORT vp{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
    const D3D11_RECT clip{0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetScissorRects(1, &clip);
    ctx->RSSetState(rast.Get());
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vsFull.Get(), nullptr, 0);
    ctx->PSSetShader(psAmbientOcclusion.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, cbPresent.GetAddressOf());
    ctx->PSSetShaderResources(0, 1, depth->srv.GetAddressOf());
    ctx->Draw(3, 0);
    ctx->OMSetRenderTargets(1, rt.rtv.GetAddressOf(), nullptr);
    ctx->OMSetBlendState(getBlendState(true, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, 0x7),
                         nullptr, 0xffffffffu);
    ctx->PSSetShader(psAmbientOcclusionResolve.Get(), nullptr, 0);
    ctx->PSSetShaderResources(1, 1, ambientOcclusionSrv.GetAddressOf());
    ctx->Draw(3, 0);
    ambient_occlusion::noteApplied(lastAppliedOcclusion, cfg.ambientOcclusion, k);
    ID3D11ShaderResourceView* none[2] = {};
    ctx->PSSetShaderResources(0, 2, none);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    rt.dirty = true;
    ++rt.writes;
    rt.dy0 = 0;
    rt.dy1 = std::max(rt.dy1, cam.frameHeight);
    rt.copyValid = false;
}

void D3D11Backend::Impl::finalizeNeuralWorld(RT& rt) {
    foreignContext(); // its passes and the upscaler use the context, partly through their own pointers
    CpuProfile::Scope profile(cpuProfile, CpuProfile::TemporalResolve);
    if (rt.neuralState != 1 || gone())
        return;
    GpuPassTimer::Scope gpuPass(gpuPasses, gpupass::Pass::Guides);
    rt.neuralState = 2;
    if (cfg.ambientOcclusion != AmbientOcclusion::Off)
        drawAmbientOcclusion(rt);
    // Pose correspondence has independent immutable inputs. Do it here while the builder
    // finishes reconstructing the current world's surfaces.
    if (surfaceBuilder->hasIndependentTask()) {
        CpuProfile::Scope prepareStage(cpuProfile, CpuProfile::ModelPrepare);
        surfaceBuilder->finishIndependentTask();
    }
    // The reconstructed triangles and the resident material projections are complete once the builder drained.
    {
        CpuProfile::Scope drainStage(cpuProfile, CpuProfile::SurfaceDrain);
        drainSurfaces(&cpuProfile, true);
    }
    static const bool surfaceHash = std::getenv("GSR_SURFACE_HASH") != nullptr;
    if (surfaceHash && rt.surface.epoch == motionEpoch) {
        uint32_t water = 0;
        for (const auto& t : rt.surface.triangles)
            water += t.water ? 1u : 0u;
        std::fprintf(stderr, "[surface-hash] epoch=%llu path=%s triangles=%zu water=%u hash=%016llx\n",
                     (unsigned long long)motionEpoch, vpath::evalName(vpath::evalOf(vpath::controlWord())),
                     rt.surface.triangles.size(), water, (unsigned long long)surface::listHash(rt.surface.triangles));
    }
    const bool wantWater =
        modernWater && rt.surface.epoch == motionEpoch &&
        std::any_of(rt.surface.triangles.begin(), rt.surface.triangles.end(), [](const auto& t) { return t.water; });
    // Ambient-only worlds still need the contact-occlusion part of the shadow pass.
    const bool wantShadows = rayShadows && nativeModels && nativeModels->lighting.hasContribution();
    const bool wantRayEffect = wantWater || wantShadows || rayReflections || rayGlobalIllumination;
    // While the background thread still builds the ray pass, this frame draws the plain raster (the settings say "Ray
    // tracing is starting"); the first frame after the build finished adopts it. Never waits for the compile.
    const bool wantRayScene = wantRayEffect && rayPass();
    const NeuralPlan neural = neuralPlan();
    const bool wantNR = neural.on;
    const bool wantSR = rt.temporalSR && combinedSr;
    const bool wantFrameGen = frameGenGuides(); // needs the guides, changes nothing in the picture
    const bool changesWorld = wantNR || wantSR || wantRayScene;
    if ((!changesWorld && !wantFrameGen) || !neuralGuides)
        return;
    auto* depth = getDepth(rt.neuralDepth, rt.w, rt.h);
    if (!depth || !depth->srv) {
        recoverReducedWorld(rt);
        neuralReset = true;
        motionHistory.reset();
        if (wantNR)
            neuralStatusText = "DLSS 5 skipped: world depth is unavailable";
        if (combinedSr)
            combinedSr->reset();
        return;
    }
    nr::guides::Frame guide;
    guide.sourceColor = rt.srv.Get();
    guide.sourceDepth = depth->srv.Get();
    guide.sourceObjectMotion = rt.motionEpoch == motionEpoch ? rt.motionSrv.Get() : nullptr;
    guide.colorTexture = guide.depthTexture = {rt.w * scale, rt.h * scale};
    guide.frame = {rt.neuralCamera.frameWidth, rt.neuralCamera.frameHeight};
    guide.guide = {guide.frame.width * scale, guide.frame.height * scale};
    if (wantSR)
        guide.guide = {rt.wgeom.renderW, rt.wgeom.renderH};
    auto camera = [&](const SceneGuideCamera& packet, nr::guides::Camera& result, const float* xy) {
        std::copy(std::begin(packet.worldToClipVU), std::end(packet.worldToClipVU), result.vp);
        std::copy(std::begin(packet.viewportScale), std::end(packet.viewportScale), result.scale);
        std::copy(std::begin(packet.viewportOffset), std::end(packet.viewportOffset), result.offset);
        result.xyOffset[0] = xy[0];
        result.xyOffset[1] = xy[1];
        result.valid = (packet.flags & SceneGuideCamera::Valid) != 0;
    };
    camera(rt.neuralCamera, guide.current, rt.neuralXY);
    camera(neuralPrevious, guide.previous, neuralPreviousXY);
    guide.zmax = rt.neuralZmax;
    // Engine projection has clip.z=32, clip.w=-view.z: reverse infinite Z.
    guide.farGs = 16.0f * rt.neuralCamera.viewportOffset[2] / guide.zmax;
    guide.nearGs = 16.0f * (rt.neuralCamera.viewportOffset[2] + rt.neuralCamera.viewportScale[2]) / guide.zmax;
    guide.jitterPixels[0] = wantSR ? rt.wjx : 0;
    guide.jitterPixels[1] = wantSR ? rt.wjy : 0;
    guide.reset = neuralReset || (rt.neuralCamera.flags & SceneGuideCamera::Reset);
    guide.frameIndex = static_cast<uint32_t>(++motionGuideSerial);
    nr::guides::FrameConstants constants;
    bool success;
    neuralGuides->shareWithD3D12(wantSR && combinedSr->wantsSharedInputs());
    {
        CpuProfile::Scope stage(cpuProfile, CpuProfile::GuidePrepare);
        success = neuralGuides->prepare(guide) && neuralGuides->frameConstants(rt.neuralCamera.worldToView, constants);
    }
    if (success) {
        validateObjectMotion(rt, guide, constants);
        verifyVelocitySkip(rt, guide.depthX, guide.depthY, guide.guide.width, guide.guide.height);
    }
    auto textures = neuralGuides->textures();
    if (success) {
        dumpTemporalStage("world-color", rt.tex.Get());
        if (rt.motionEpoch == motionEpoch) // what the velocity passes of this world's draws wrote
            dumpTemporalStage("object-motion", rt.motionTex.Get());
        dumpTemporalStage("prepared-color", textures.color.texture);
        dumpTemporalStage("prepared-depth", textures.depth.texture);
        dumpTemporalStage("prepared-motion", textures.motion.texture);
    }
    RaySceneRun run;
    run.wantWater = wantWater;
    run.wantShadows = wantShadows;
    const char* compareEffect = cstr(runtimeFlags().matchedCompareEffect);
    run.compareWater = compareEffect && std::strcmp(compareEffect, "water") == 0 && !wantSR && !wantNR;
    run.compareModels = compareEffect && std::strcmp(compareEffect, "models") == 0 && !wantSR && !wantNR;
    run.compareShadows = compareEffect && std::strcmp(compareEffect, "shadows") == 0 && !wantSR && !wantNR;
    run.compareTransport = compareEffect && std::strcmp(compareEffect, "transport") == 0 && !wantSR && !wantNR;
    if (run.compareAny() && wantRayScene && runtimeFlags().matchedCompareEpoch &&
        motionEpoch == *runtimeFlags().matchedCompareEpoch) {
        D3D11_TEXTURE2D_DESC desc{};
        rt.tex->GetDesc(&desc);
        if (SUCCEEDED(dev->CreateTexture2D(&desc, nullptr, &run.waterBefore))) {
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->CopyResource(run.waterBefore.Get(), rt.tex.Get());
        }
    }
    if (success && wantRayScene)
        traceRayScene(rt, run, textures, constants, guide, success);
    if (runtimeFlags().vertexSurfaceGpu)
        endGpuSurfaceWorld(rt);
    if (success && (wantNR || wantSR || wantFrameGen) && nativeModels)
        prepareModelGuides(constants, success);
    // Render-resolution NR: the reduced raster goes through NR first and SR upscales the enhanced image. Only
    // meaningful with a reduced-resolution SR mode; without SR the raster already is output-sized. NR keeps the
    // raster's sample positions (measured: its output follows the input jitter, docs/journal/2026-10-23/
    // nr-resolution.md), so SR still sees jittered samples. An evaluation that fails leaves the plain picture.
    const bool neuralBeforeSr = wantNR && wantSR && neural.at == NeuralResolution::Render;
    const bool neuralAtHalf = neural.at == NeuralResolution::Half;
    bool neuralDone = false;
    bool haveSROutput = false;
    sr_combined::Outputs srOutput;
    if (!success)
        neuralStatusText = neuralGuides->status();
    // The ray-scene result is already in textures.color, leaving textures.output available for NR.
    if (success && wantNR && (neuralBeforeSr || !wantSR))
        neuralDone =
            evaluateNeural(textures.color.texture, textures.output.texture, textures, constants.reset, neuralAtHalf);
    if (success && wantSR) {
        CpuProfile::Scope stage(cpuProfile, CpuProfile::SuperResolution);
        sr_combined::Inputs in;
        in.color = neuralDone ? textures.output.srv : textures.color.srv;
        in.alphaRender = neuralDone ? textures.color.srv : nullptr; // GS alpha, not NR output alpha
        in.depth = textures.depth.srv;
        in.motion = textures.motion.srv;
        in.jitterPixels[0] = rt.wjx;
        in.jitterPixels[1] = rt.wjy;
        in.reset = constants.reset;
        in.cameraNear = constants.nearPlane;
        in.cameraFovY = constants.verticalFov;
        in.frameIndex = motionGuideSerial;
        in.guides = !upscaleWindowOutput(); // NR takes the render-sized guides: composeTarget writes the picture back
        in.afterEvaluate = [](void* timer) { static_cast<GpuPassTimer*>(timer)->mark(gpupass::Pass::Convert); };
        in.afterEvaluateContext = &gpuPasses;
        gpuPasses.mark(gpupass::Pass::Evaluate);
        haveSROutput = combinedSr->resolve(in);
        srOutput = combinedSr->outputs();
        success = haveSROutput && srOutput.srEvaluated;
        if (!success) // the upscalers report no HRESULT: ask the device whether that was a removal
            probeDevice("upscaler evaluate");
        if (testLoss(device_loss::Site::Upscale))
            deviceFailed((HRESULT)device_loss::kDeviceRemoved, "upscaler evaluate", true);
        if (gone()) // the rest of the pass would draw and copy on a removed device
            return;
        upStatusText = combinedSr->status();
        if (haveSROutput)
            constants.reset = constants.reset || srOutput.historyReset;
        if (tpLog)
            std::fprintf(stderr, "[dlss-sr] f%llu evaluate=%d render=%ux%u output=%ux%u serial=%llu reset=%d: %s\n",
                         (unsigned long long)frame, (int)success, rt.wgeom.renderW, rt.wgeom.renderH, rt.wgeom.resolveW,
                         rt.wgeom.resolveH, (unsigned long long)motionGuideSerial, (int)constants.reset,
                         upStatusText.c_str());
    }
    if (success && wantNR && wantSR && !neuralBeforeSr) {
        // On the upscaler's picture, in place: everything after this (sharpening, write-back, the presenter's
        // unscaled view) reads that texture. The guides stay render-sized.
        const auto picture = upscaleWindowOutput() ? srOutput.upscaled : srOutput.color;
        neuralDone = evaluateNeural(picture.texture, picture.texture, textures, constants.reset, neuralAtHalf);
    }
    {
        gpuPasses.mark(gpupass::Pass::Compose);
        CpuProfile::Scope stage(cpuProfile, CpuProfile::TemporalCompose);
        if (wantSR && haveSROutput) {
            // One unfiltered write of all four channels (the raster's alpha). A window-sized picture is remembered
            // with the target: the presenter shows it unscaled where the HUD left the target alone.
            sr_combined::Pipeline::ViewImage view;
            bool composed = false;
            const bool twoPasses = rt.wgeom.windowSized || !runtimeFlags().upscaleDirectCompose || dlssGpuToggledOff();
            if (upscaleWindowOutput())
                composed = combinedSr->composeTarget(rt.rtv.Get(), {rt.wgeom.outW, rt.wgeom.outH}, upSharp,
                                                     twoPasses ? &view : nullptr);
            else { // the comparison path: RGB, then the alpha of the rebuilt colour guide
                composed = combinedSr->composeRgb(rt.rtv.Get(), false, upSharp);
                restoreTemporalAlpha(rt, srOutput.color.srv, srOutput.size.width, srOutput.size.height);
            }
            rt.srViewSrv = composed && rt.wgeom.windowSized ? view.srv : nullptr;
            rt.srViewW = view.size.width;
            rt.srViewH = view.size.height;
            rt.srTargetW = rt.wgeom.outW;
            rt.srTargetH = rt.wgeom.outH;
            const bool restoredDepth = restoreWorldDepth(rt, *depth, true);
            if (!composed)
                neuralStatusText = "Temporal output composition failed: " + combinedSr->status();
            else if (!restoredDepth)
                neuralStatusText = "Temporal output depth restoration failed: " + upStatusText;
            success = success && composed && restoredDepth;
        } else if (!wantSR && success && changesWorld)
            success = neuralGuides->composeRgb(rt.rtv.Get(), neuralDone);
        else if (wantSR) {
            auto* image = snapshot(rt, nullptr);
            tp->stretch(image, rt.w * scale, rt.h * scale, rt.wgeom.renderW, rt.wgeom.renderH, rt.rtv.Get(),
                        rt.wgeom.outW, rt.wgeom.outH, true, true);
            restoreWorldDepth(rt, *depth, false);
        }
    }
    if (tpLog && wantNR)
        std::fprintf(stderr, "[dlss-nr] f%llu present=%llu scene=%llu evaluate=%d reset=%d guides=%ux%u (%s): %s\n",
                     (unsigned long long)frame, (unsigned long long)presentCount,
                     (unsigned long long)rt.neuralCamera.serial, (int)neuralDone, (int)constants.reset,
                     textures.size.width, textures.size.height,
                     neuralBeforeSr ? "render"
                     : neuralAtHalf ? "half"
                                    : "output",
                     neuralStatusText.c_str());
    neuralHistoryValid = success && neuralDone;
    neuralReset = !success;
    if (!success) {
        if (combinedSr)
            combinedSr->reset();
        motionHistory.reset();
        modelMotion.reset();
    }
    if (success) {
        dumpTemporalStage("composed-color", rt.tex.Get());
        if (neuralDone)
            rt.neuralOutputEpoch = motionEpoch;
        if (run.waterEvaluated)
            rt.waterOutputEpoch = motionEpoch;
        if (run.rayEvaluated)
            rt.rayOutputEpoch = motionEpoch;
        // The NR on/off compare needs the picture without NR next to it: NR before or on the SR picture leaves none
        // (GSR_NR_CYCLE switches it inside a run).
        keepCompareImage(rt, run, neuralDone && !wantSR, wantSR);
        neuralPrevious = rt.neuralCamera;
        motionHistory.commitFrame();
        modelMotion.commit(nativeModels);
        neuralPreviousXY[0] = rt.neuralXY[0];
        neuralPreviousXY[1] = rt.neuralXY[1];
        if (wantFrameGen)
            captureFrameGenWorld(rt, textures, constants);
        if (neuralDone)
            neuralStatusText = "DLSS 5 evaluated and composed; awaiting presentation";
    }
    if (!changesWorld)
        return;
    rt.copyValid = false;
    rt.dirty = true;
    ++rt.writes;
    rt.dy0 = 0;
    rt.dy1 = std::min(rt.h, guide.frame.height);
}

// The ray passes (modern water, ray shadows, reflections, GI) over the prepared guides, into textures.color. A
// GSR_MATCHED_COMPARE_EFFECT run first traces the scene without the compared effect into run.waterBefore.
void D3D11Backend::Impl::traceRayScene(RT& rt, RaySceneRun& run, const nr::guides::Textures& textures,
                                       const nr::guides::FrameConstants& constants, nr::guides::Frame& guide,
                                       bool& success) {
    const bool wantWater = run.wantWater, wantShadows = run.wantShadows;
    const bool compareModels = run.compareModels, compareShadows = run.compareShadows,
               compareTransport = run.compareTransport;
    CpuProfile::Scope stage(cpuProfile, CpuProfile::RayScene); // waterRenderer exists: wantRayScene
    const surface::RayFog fog = surface::rayFog(rt.neuralCamera, rt.worldFogcol);
    float waterSeconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - waterStartTime).count();
    if (runtimeFlags().waterTime) {
        const float value = *runtimeFlags().waterTime;
        if (std::isfinite(value) && std::abs(value) < 1000000)
            waterSeconds = value;
    }
    // Resident level geometry keeps its acceleration structures across frames; only this frame's
    // reconstructed surface triangles are rebuilt.
    {
        // The changed triangles since the previous publication travel with it, so the pass repacks only those.
        auto shared = residentScene.projectedShared();
        const uint64_t attributes = residentScene.attributeVersion();
        sharedChanged.clear();
        const bool known = sharedGeometry == residentScene.geometryVersion &&
                           residentScene.changedSince(sharedAttributes, sharedChanged);
        waterRenderer->shareStaticWorld(std::move(shared), residentScene.geometryVersion, attributes,
                                        residentScene.topologyVersion, known ? &sharedChanged : nullptr);
        residentScene.forgetChangesUpTo(attributes);
        sharedGeometry = residentScene.geometryVersion;
        sharedAttributes = attributes;
    }
    // The pass takes this frame's reconstructed triangles (the target's list is not read again this frame).
    std::vector<surface::Triangle> noTriangles;
    auto& rayScene = rt.surface.epoch == motionEpoch ? rt.surface.triangles : noTriangles;
    std::vector<surface::Triangle> compareScene;
    if ((compareModels || compareShadows || compareTransport) && run.waterBefore)
        compareScene = rayScene;
    if ((compareModels || compareShadows || compareTransport) && run.waterBefore && waterRenderer->ready() &&
        waterRenderer->submit(textures.color.texture, textures.depth.texture, textures.output.texture, constants,
                              compareScene, waterSeconds, rayReflections, reflectionTextures,
                              compareModels ? nullptr : nativeModels,
                              surface::RayOptions{wantWater, compareShadows ? false : wantShadows, nullptr, true,
                                                  compareTransport ? false : rayGlobalIllumination,
                                                  compareTransport ? false : rayReflections, fog})) {
        ComPtr<ID3D11RenderTargetView> beforeRtv;
        if (SUCCEEDED(dev->CreateRenderTargetView(run.waterBefore.Get(), nullptr, &beforeRtv))) {
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->CopyResource(textures.color.texture, textures.output.texture);
            neuralGuides->composeRgb(beforeRtv.Get(), false);
            // Re-prepare the unchanged native image for the full scene.
            success = neuralGuides->prepare(guide);
        }
    }
    // GSR_VERTEX_SURFACE=gpu: this world's streamed draws, built into frame triangles on the GPU by the pass.
    surface::GpuFrameTriangles gpuTriangles;
    const bool gpuBuilt = gpuSurfacesOn() && gpuSurfaceTriangles(rt, gpuTriangles);
    // GSR_SURFACE_GPU_COMPARE=<n>[:<every>[:<from>]] (with GSR_SURFACE_GPU_VERIFY and GSR_TEMPORAL_DUMP_DIR): in
    // n worlds with GPU-built draws (every `every`th, default 60, from the `from`th, default 30), the same pass
    // first with the streamed draws reconstructed on the CPU appended to the frame list (the CPU path's
    // triangles), written as "water-cpu"; the pass with the GPU-built triangles follows ("water-gpu"). Same frame,
    // camera, inputs and water clock.
    static const std::array<unsigned, 3> compareSpec = [] {
        std::array<unsigned, 3> v{0, 60, 30};
        if (const char* e = std::getenv("GSR_SURFACE_GPU_COMPARE"))
            std::sscanf(e, "%u:%u:%u", &v[0], &v[1], &v[2]);
        v[1] = std::max(v[1], 1u);
        return v;
    }();
    const uint64_t built = gpuSurfaces.worlds;
    const bool compareGpu = gpuBuilt && runtimeFlags().surfaceGpuVerify && compareSpec[0] > 0 &&
                            gpuSurfaceCompared < compareSpec[0] && built >= compareSpec[2] &&
                            (built - compareSpec[2]) % compareSpec[1] == 0 && waterRenderer->ready();
    if (compareGpu) {
        std::vector<surface::Triangle> cpuScene(rayScene.begin(), rayScene.end());
        appendGpuSurfaceReference(cpuScene);
        if (waterRenderer->submit(textures.color.texture, textures.depth.texture, textures.output.texture, constants,
                                  cpuScene, waterSeconds, rayReflections, reflectionTextures, nativeModels,
                                  surface::RayOptions{wantWater, wantShadows, nullptr, true, rayGlobalIllumination,
                                                      rayReflections, fog})) {
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            writeStage("water-cpu", textures.output.texture);
        }
    }
    // The interop pass snapshots the input before it queues the result copy back to the guide.
    gpuPasses.mark(gpupass::Pass::RayWait);
    const uint32_t pictureSide = rt.temporalSR ? std::min(rt.wgeom.outW, rt.wgeom.outH) : 0;
    const bool traced =
        waterRenderer->ready() &&
        waterRenderer->submit(textures.color.texture, textures.depth.texture, textures.color.texture, constants,
                              rayScene, waterSeconds, rayReflections, reflectionTextures, nativeModels,
                              surface::RayOptions{wantWater, wantShadows,
                                                  motionEpoch == runtimeFlags().raySceneDumpEpoch
                                                      ? cstr(runtimeFlags().raySceneDump)
                                                      : nullptr,
                                                  true, rayGlobalIllumination, rayReflections, fog, pictureSide},
                              gpuBuilt ? &gpuTriangles : nullptr);
    gpuPasses.mark(gpupass::Pass::Guides);
    if (traced) {
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        run.waterEvaluated = wantWater;
        run.rayEvaluated = true;
        if (tpLog || runtimeFlags().waterLog)
            std::fprintf(stderr, "[modern-water] epoch=%llu %s\n", (unsigned long long)motionEpoch,
                         waterRenderer->status().c_str());
        dumpTemporalStage("water-color", textures.color.texture);
        if (compareGpu) {
            writeStage("water-gpu", textures.color.texture);
            ++gpuSurfaceCompared;
            std::fprintf(stderr, "[gsr] gpu surfaces: compare %u written (epoch %llu)\n", gpuSurfaceCompared,
                         (unsigned long long)motionEpoch);
        }
    } else {
        static bool warned = false;
        if (!warned) {
            std::fprintf(stderr, "[modern-water] bypass: %s\n", waterRenderer->status().c_str());
            warned = true;
        }
    }
}

// The native models' motion guides (model_motion.h) for the temporal upscaler. success turns false when the guides
// cannot take them.
void D3D11Backend::Impl::prepareModelGuides(const nr::guides::FrameConstants& constants, bool& success) {
    gpuPasses.mark(gpupass::Pass::ModelMotion);
    CpuProfile::Scope stage(cpuProfile, CpuProfile::ModelGuides);
    {
        CpuProfile::Scope prepareStage(cpuProfile, CpuProfile::ModelPrepare);
        modelWorker.finish();
        auto& pending = pendingModels; // complete: the builder was drained above, its own worker here
        if (pending.ready && pending.scene == nativeModels && pending.previous == modelMotion.previous()) {
            std::swap(modelFrame, pending.frame);
            if (constants.reset) { // what prepare(reset = true) returns
                modelFrame.vertices.clear();
                modelFrame.textures.clear();
                modelFrame.matched = modelFrame.rejected = 0;
            }
        } else
            modelMotion.prepare(*nativeModels, constants.reset, modelFrame);
        pending.ready = false;
    }
    const auto& models = modelFrame;
    neuralGuides->projectModelsOnGpu(runtimeFlags().modelMotionGpu && !dlssCpuToggledOff());
    if (!neuralGuides->modelMotion(models.vertices, models.textures)) {
        std::fprintf(stderr, "[native-model-motion] fallback: %s\n", neuralGuides->status().c_str());
        success = false;
    }
    if (runtimeFlags().motionValidate && motionEpoch % 30 == 0)
        std::fprintf(stderr, "[native-model-motion] epoch=%llu matched=%u rejected=%u vertices=%zu reset=%u\n",
                     (unsigned long long)motionEpoch, models.matched, models.rejected, models.vertices.size(),
                     unsigned(constants.reset));
    dumpTemporalStage("model-motion", neuralGuides->textures().motion.texture);
}

// GSR_MATCHED_COMPARE_EPOCH: keep the composed world and its "off" version (without NR, or without the compared ray
// effect) for the on/off comparison. neuralCompare: the NR comparison applies (output-resolution NR).
void D3D11Backend::Impl::keepCompareImage(RT& rt, const RaySceneRun& run, bool neuralCompare, bool wantSR) {
    if (!((neuralCompare || (run.compareAny() && run.waterBefore && run.rayEvaluated)) &&
          runtimeFlags().matchedCompareEpoch && motionEpoch == *runtimeFlags().matchedCompareEpoch))
        return;
    D3D11_TEXTURE2D_DESC desc{};
    rt.tex->GetDesc(&desc);
    rt.compareTex.Reset();
    rt.compareRtv.Reset();
    rt.compareSrv.Reset();
    if (SUCCEEDED(dev->CreateTexture2D(&desc, nullptr, &rt.compareTex)) &&
        SUCCEEDED(dev->CreateRenderTargetView(rt.compareTex.Get(), nullptr, &rt.compareRtv)) &&
        SUCCEEDED(dev->CreateShaderResourceView(rt.compareTex.Get(), nullptr, &rt.compareSrv))) {
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->CopyResource(rt.compareTex.Get(), rt.tex.Get());
        bool offComposed = true;
        if (run.compareAny()) {
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->CopyResource(rt.compareTex.Get(), run.waterBefore.Get());
        } else
            offComposed = wantSR
                              ? combinedSr->composeTarget(rt.compareRtv.Get(), {rt.wgeom.outW, rt.wgeom.outH}, upSharp)
                              : neuralGuides->composeRgb(rt.compareRtv.Get(), false);
        if (offComposed)
            rt.compareEpoch = motionEpoch;
    }
}

// What neural rendering does with the next world. GSR_NR_CYCLE=<seconds>:<state>,<state>,... with the states off,
// output, render and half walks through them inside one run (measurements and picture comparisons); the runtime stays
// loaded.
D3D11Backend::Impl::NeuralPlan D3D11Backend::Impl::neuralPlan() {
    NeuralPlan plan{neuralEnabled && neuralSession != nullptr, neuralResolution};
    static const std::string cycle = [] {
        const char* e = std::getenv("GSR_NR_CYCLE");
        return std::string(e ? e : "");
    }();
    if (cycle.empty() || !plan.on)
        return plan;
    static const auto start = std::chrono::steady_clock::now();
    static const std::vector<std::string> states = [] {
        std::vector<std::string> v;
        for (size_t at = cycle.find(':'); at != std::string::npos;) {
            const size_t next = cycle.find(',', at + 1);
            v.push_back(cycle.substr(at + 1, next == std::string::npos ? next : next - at - 1));
            at = next;
        }
        return v;
    }();
    const double seconds = std::max(0.1, std::atof(cycle.c_str()));
    if (states.empty())
        return plan;
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const std::string& state = states[static_cast<size_t>(now / seconds) % states.size()];
    static std::string last;
    if (state != last) {
        last = state;
        std::fprintf(stderr, "[nr-cycle] t=%.2f epoch=%llu state=%s\n", now, (unsigned long long)motionEpoch,
                     state.c_str());
    }
    plan.on = state != "off";
    plan.at = state == "render" ? NeuralResolution::Render
              : state == "half" ? NeuralResolution::Half
                                : NeuralResolution::Output;
    return plan;
}

bool D3D11Backend::Impl::evaluateNeural(ID3D11Texture2D* color, ID3D11Texture2D* output,
                                        const nr::guides::Textures& guides, bool reset, bool half) {
    CpuProfile::Scope stage(cpuProfile, CpuProfile::NeuralEvaluation);
    if (!color || !output)
        return false;
    ctx->OMSetRenderTargets(0, nullptr, nullptr); // the picture may still be bound
    dumpTemporalStage("neural-in", color);
    neuralCapture.before(ctx.Get(), color);
    const bool keepColors = cfg.neuralKeepColors, compose = half || keepColors;
    if (!compose)
        neuralCompose.reset();
    else if (!neuralCompose)
        neuralCompose = std::make_unique<dlssnr::ComposePass>(dev.Get(), ctx.Get());
    dlssnr::Frame f;
    f.color = compose ? neuralCompose->begin(color, half, neuralStatusText) : color;
    f.output = compose ? neuralCompose->enhanced() : output;
    f.depth = guides.depth.texture;
    f.motion = guides.motion.texture;
    f.reset = reset || neuralReset || !neuralHistoryValid;
    const bool evaluated = f.color && neuralSession->evaluate(f, neuralTuning, neuralStatusText) &&
                           (!compose || neuralCompose->combine(color, output, keepColors, neuralStatusText));
    neuralCapture.after(ctx.Get(), output, evaluated);
    if (evaluated) {
        neuralFailures.succeeded();
        dumpTemporalStage("neural-out", output);
        return true;
    }
    probeDevice("DLSS 5 evaluate");
    if (neuralSession->lost() || neuralFailures.failed())
        retireNeural(neuralStatusText);
    else
        std::fprintf(stderr, "[dlss-nr] %s\n", neuralStatusText.c_str());
    return false;
}

void D3D11Backend::Impl::finalizeWorld(RT& rt) {
    foreignContext(); // its passes and the upscaler use the context, partly through their own pointers
    if (rt.wstate != 1 || gone())
        return;
    finalizeNeuralWorld(rt); // neural RGB is reconstructed before SR and native HUD draws
    DepthBuf* db = worldDepth(rt);
    TemporalPipeline::ResolveIn in;
    in.colorRT = rt.tex.Get();
    in.colorSrv = rt.srv.Get();
    in.colorRtv = rt.rtv.Get();
    in.depthTex = db->tex.Get();
    in.depthSrv = db->srv.Get();
    in.g = rt.wgeom;
    in.zmax = rt.wzmax;
    in.cam = &rt.wcam;
    in.prev = camPrevValid ? &camPrev : nullptr;
    in.jx = rt.wjx;
    in.jy = rt.wjy;
    in.reset = upReset || lastWorldGeom.renderW != rt.wgeom.renderW || lastWorldGeom.renderH != rt.wgeom.renderH ||
               lastWorldGeom.outW != rt.wgeom.outW || lastWorldGeom.outH != rt.wgeom.outH;
    in.mode = upMode;
    in.preset = upPreset;
    in.sharpness = upSharp;
    const bool ok = tp->resolve(in);
    if (!ok)
        probeDevice("upscaler evaluate");
    if (testLoss(device_loss::Site::Upscale))
        deviceFailed((HRESULT)device_loss::kDeviceRemoved, "upscaler evaluate", true);
    if (gone())
        return;
    if (tpLog)
        std::fprintf(stderr, "[dlss] f%llu resolve fbp=%u dlss=%d reset=%d gpu=%.2fms\n", (unsigned long long)frame,
                     rt.fbp, (int)ok, (int)upReset, tp->lastGpuMs());
    upReset = !ok;
    if (!ok) {
        upFault = true;
        upStatusText = tp->status();
    } else
        upStatusText = tp->status();
    camPrev = rt.wcam;
    camPrevValid = ok && rt.wcam.haveVP && rt.wcam.haveSO;
    ++worldFrames;
    lastWorldFrame = frame;
    lastWorldGeom = rt.wgeom;
    rt.wstate = 2;
    rt.wframe = frame;
    rt.dirty = true;
    ++rt.writes;
    rt.dy0 = 0;
    rt.dy1 = std::min(rt.h, rt.wgeom.frameH);
    rt.copyValid = false;
    ctx->ClearDepthStencilView(db->dsv.Get(), D3D11_CLEAR_DEPTH, 0.0f, 0);
}

void D3D11Backend::Impl::finalizeAllWorlds() {
    if (!upMode)
        return;
    for (auto& r : rts)
        finalizeWorld(*r);
}

// returns true if this draw goes into the render rectangle (world phase), after any phase transition
bool D3D11Backend::Impl::upscalePhase(RT& rt, DepthBuf& db, bool isWorld, bool depthGE, uint32_t zbp, float zmax,
                                      int sx1, int sy1) {
    if (rt.wstate == 0) {
        if (!(isWorld && depthGE))
            return false;
        return enterWorld(rt, db, zbp, zmax, sx1, sy1);
    }
    if (rt.wstate == 1) {
        if (isWorld && rt.wzbp == zbp && rt.wzmax == zmax &&
            rt.wgeom.frameW == std::min<uint32_t>((uint32_t)sx1 + 1, rt.w) &&
            rt.wgeom.frameH == std::min<uint32_t>((uint32_t)sy1 + 1, rt.h))
            return true;
        finalizeWorld(rt);
    }
    return false;
}

void D3D11Backend::Impl::recoverReducedWorld(RT& rt) {
    foreignContext(); // its passes and the upscaler use the context, partly through their own pointers
    if (gone())
        return;
    if (rt.temporalSR && tp) {
        auto* image = snapshot(rt, nullptr);
        auto* depth = getDepth(rt.neuralDepth, rt.w, rt.h);
        if (depth)
            restoreWorldDepth(rt, *depth, false);
        if (!tp->stretch(image, rt.w * scale, rt.h * scale, rt.wgeom.renderW, rt.wgeom.renderH, rt.rtv.Get(),
                         rt.wgeom.outW, rt.wgeom.outH, true, true)) {
            upFault = true;
            neuralReset = true;
            upStatusText = "SR full-size recovery failed; reduced rendering disabled";
            std::fprintf(stderr, "[dlss-sr] %s\n", upStatusText.c_str());
        }
        rt.dirty = true;
        ++rt.writes;
        rt.dy0 = 0;
        rt.dy1 = std::min(rt.h, rt.wgeom.frameH);
        rt.copyValid = false;
    }
    rt.neuralState = 2;
    rt.temporalSR = false;
}

void D3D11Backend::Impl::discardTemporalWorlds() {
    pendingTemporalEnd = false;
    for (auto& target : rts) {
        auto& rt = *target;
        if (rt.neuralState != 1)
            continue;
        recoverReducedWorld(rt);
    }
    temporalOwner = nullptr;
    temporalOwnerEpoch = 0;
}

void D3D11Backend::Impl::setUpscale(uint32_t mode, uint32_t preset, float sharp) {
    foreignContext(); // its passes and the upscaler use the context, partly through their own pointers
    const bool requestedOff = mode == 0;
    mode = mode <= 4 ? mode : 0;
    preset = (preset >= 10 && preset <= 13) ? preset : 0;
    sharp = std::isfinite(sharp) ? std::clamp(sharp, 0.0f, 1.0f) : 0.0f;
    if (!upscaleNeedsReset(upMode, upPreset, mode, preset, upFault)) {
        upPreset = preset;
        upSharp = sharp;
        return;
    }
    discardTemporalWorlds();
    finalizeAllWorlds();
    if (combinedSr)
        combinedSr.reset();
    neuralReset = true;
    neuralPrevious = {};
    motionHistory.reset();
    motionOrdinals.clear();
    motionWorldOpen = false;
    for (auto& target : rts) {
        target->neuralState = 0;
        target->srViewSrv.Reset();
    }
    // A fresh pipeline drops feature history, failure latches and vendor state on each explicit toggle.
    tp.reset();
    upFault = false;
    if (mode && !tp) {
        shader_compile::Timed timed("temporal pipeline");
        tp = std::make_unique<TemporalPipeline>(dev.Get(), ctx.Get(), upVendor);
    }
    if (mode && tp && !tp->supported()) {
        upStatusText = tp->status();
        std::fprintf(stderr, "[gsr] upscaler unavailable: %s\n", upStatusText.c_str());
        mode = 0;
    }
    const bool was = upMode != 0;
    upMode = mode;
    upPreset = preset;
    upSharp = sharp;
    if (tp)
        tp->setGpuTiming(tpTiming);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    if (was != (mode != 0))
        depths.clear(); // depth buffers are typeless + shader readable while the upscaler runs
    for (auto& r : rts)
        r->wstate = 0;
    upReset = true;
    camPrevValid = false;
    camCur = {};
    camPrev = {};
    worldFrames = 0;
    lastWorldFrame = 0;
    curJx = curJy = 0;
    if (requestedOff)
        upStatusText = "Upscaler off";
    if (tp && mode)
        upStatusText = tp->status();
    if (!mode)
        tp.reset();
    if (mode)
        std::fprintf(stderr, "[gsr] upscaler mode %u preset %u: %s\n", mode, preset, upStatusText.c_str());
}

// GSR_UPSCALER_TOGGLE=<s>:<list> (test only): every s seconds the next entry of the list upscales ("dlss", "fsr", or
// "off" for the full-size raster), so they are measured in one run under the same load. Example: 10:dlss,fsr,off.
void D3D11Backend::Impl::toggleUpscaler() {
    struct Plan {
        double seconds = 0;
        std::vector<std::string> entries;
    };
    static const Plan plan = [] {
        Plan p;
        const char* text = std::getenv("GSR_UPSCALER_TOGGLE");
        char* rest = nullptr;
        p.seconds = text ? std::strtod(text, &rest) : 0;
        if (!rest || *rest != ':')
            return Plan{};
        std::string word;
        for (const char* c = rest + 1;; ++c) {
            if (*c && *c != ',') {
                word += *c;
                continue;
            }
            if (!word.empty())
                p.entries.push_back(word);
            word.clear();
            if (!*c)
                break;
        }
        return p;
    }();
    if (plan.seconds <= 0 || plan.entries.empty())
        return;
    static const auto start = std::chrono::steady_clock::now();
    static const uint32_t configured = upMode ? upMode : 2;
    static size_t current = ~size_t{0};
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const size_t step = static_cast<size_t>(now / plan.seconds);
    if (step == current)
        return;
    current = step;
    const std::string& entry = plan.entries[step % plan.entries.size()];
    if (entry != "off")
        upVendor = parseUpscalerVendor(entry);
    upFault = true; // a fresh pipeline
    setUpscale(entry == "off" ? 0 : configured, upPreset, upSharp);
    std::fprintf(stderr, "[upscaler-toggle] %.1f s: %s: %s\n", now, entry.c_str(), upStatusText.c_str());
}

void D3D11Backend::Impl::noteVuUpload(uint32_t a, uint32_t n, const float* rows) {
    if ((!upMode && !cfg.neuralRendering) || !rows)
        return;
    static uint64_t loggedFrame = ~0ull;
    static unsigned loggedMask = 0;
    if (loggedFrame != frame) {
        loggedFrame = frame;
        loggedMask = 0;
    }
    const unsigned logBit = a < 4 ? 1u : 2u;
    const bool logCamera = tpLog && frame < 4000 && !(loggedMask & logBit);
    if (logCamera) {
        loggedMask |= logBit;
        std::fprintf(stderr, "[dlss] f%llu vu upload addr=%u n=%u row0=%g %g %g %g\n", (unsigned long long)frame, a, n,
                     rows[0], rows[1], rows[2], rows[3]);
    }
    if (a >= 7 || !n)
        return;
    for (unsigned i = 0; i < 28; ++i)
        if ((i < 16 || i >= 20) && !std::isfinite(rows[i])) {
            upReset = true;
            camCur = {};
            return;
        }
    const bool vpChanged = a < 4 && std::memcmp(camCur.vp, rows, sizeof(camCur.vp)) != 0;
    const bool soChanged =
        a < 7 && a + n > 5 && (std::memcmp(camCur.offset, rows + 20, 16) || std::memcmp(camCur.scale, rows + 24, 16));
    if (vpChanged || soChanged)
        finalizeAllWorlds();
    if (a < 4) {
        std::memcpy(camCur.vp, rows, sizeof(camCur.vp));
        camCur.haveVP = true;
        ++camCur.serial;
    }
    if (a + n > 5) {
        if (logCamera)
            std::fprintf(stderr,
                         "[dlss-camera] f%llu viewport a=%u n=%u row4=%g,%g,%g,%g row5=%g,%g,%g,%g row6=%g,%g,%g,%g\n",
                         (unsigned long long)frame, a, n, rows[16], rows[17], rows[18], rows[19], rows[20], rows[21],
                         rows[22], rows[23], rows[24], rows[25], rows[26], rows[27]);
        std::memcpy(camCur.offset, rows + 20, 16);
        std::memcpy(camCur.scale, rows + 24, 16);
        camCur.haveSO = std::fabs(rows[24]) > 1e-6f && std::fabs(rows[25]) > 1e-6f && std::fabs(rows[26]) > 1e-6f;
    }
}

} // namespace gsr
