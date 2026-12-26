// Draws on Direct3D 11: the API calls behind the shared per-draw code (gs_draw.inl).
#include "d3d11_backend_impl.h"

namespace gsr {

namespace {
D3D11_BLEND toD3D(rhi::BlendFactor f) {
    static const D3D11_BLEND map[] = {D3D11_BLEND_ZERO,           D3D11_BLEND_ONE,           D3D11_BLEND_SRC1_COLOR,
                                      D3D11_BLEND_INV_SRC1_COLOR, D3D11_BLEND_SRC1_ALPHA,    D3D11_BLEND_INV_SRC1_ALPHA,
                                      D3D11_BLEND_SRC_ALPHA,      D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_DEST_ALPHA,
                                      D3D11_BLEND_INV_DEST_ALPHA};
    return map[(size_t)f];
}
D3D11_BLEND_OP toD3D(rhi::BlendOp op) {
    static const D3D11_BLEND_OP map[] = {D3D11_BLEND_OP_ADD, D3D11_BLEND_OP_SUBTRACT, D3D11_BLEND_OP_REV_SUBTRACT,
                                         D3D11_BLEND_OP_MIN, D3D11_BLEND_OP_MAX};
    return map[(size_t)op];
}
D3D11_COMPARISON_FUNC toD3D(rhi::Compare c) {
    static const D3D11_COMPARISON_FUNC map[] = {D3D11_COMPARISON_NEVER,         D3D11_COMPARISON_LESS,
                                                D3D11_COMPARISON_EQUAL,         D3D11_COMPARISON_LESS_EQUAL,
                                                D3D11_COMPARISON_GREATER,       D3D11_COMPARISON_NOT_EQUAL,
                                                D3D11_COMPARISON_GREATER_EQUAL, D3D11_COMPARISON_ALWAYS};
    return map[(size_t)c];
}
} // namespace

void D3D11Backend::Impl::clearTarget(RT& rt, const float rgba[4]) {
    if (rt.rtv)
        ctx->ClearRenderTargetView(rt.rtv.Get(), rgba);
}

// Ring buffer: append with NO_OVERWRITE and discard only on wrap. A DISCARD per draw exhausts the driver's
// renaming pool once the GPU runs a frame behind, and Map then blocks until the GPU catches up.
// A failed buffer or Map (a removed device: d3d11_device_loss.cpp) hands the shared draw code a copy in vbFallback
// instead, so it never writes through a null pointer; nothing of that draw reaches the GPU.
DrawVertex* D3D11Backend::Impl::beginVertices(const DrawVertex* v, uint32_t count) {
    const uint32_t need = count * sizeof(DrawVertex);
    vbMapped = false;
    if (need > vbCapacity && !gone()) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = std::max(need, 16u << 20);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        vb.Reset();
        vbCapacity = 0;
        if (deviceOk(dev->CreateBuffer(&bd, nullptr, &vb), "draw vertex buffer")) {
            vbCapacity = bd.ByteWidth;
            vbOffset = vbCapacity; // the first map discards
        }
    }
    D3D11_MAPPED_SUBRESOURCE ms{};
    if (need <= vbCapacity) {
        D3D11_MAP vbMode = D3D11_MAP_WRITE_NO_OVERWRITE;
        if (need > vbCapacity - vbOffset) {
            vbMode = D3D11_MAP_WRITE_DISCARD;
            vbOffset = 0;
        }
        if (SUCCEEDED(map(vb.Get(), vbMode, ms, "draw vertices", device_loss::Site::Map))) {
            vbDrawOffset = vbOffset;
            vbOffset += need;
            vbMapped = true;
            auto* const out = reinterpret_cast<DrawVertex*>(static_cast<uint8_t*>(ms.pData) + vbDrawOffset);
            std::memcpy(out, v, need);
            return out;
        }
    }
    vbFallback.assign(v, v + count);
    return vbFallback.data();
}

void D3D11Backend::Impl::endVertices() {
    if (vbMapped)
        ctx.raw()->Unmap(vb.Get(), 0);
}

namespace {
uint64_t word(const void* p) {
    return (uint64_t)(uintptr_t)p;
}
uint64_t floatBits(float f) {
    uint32_t u;
    std::memcpy(&u, &f, sizeof u);
    return u;
}
} // namespace

// The draw path binds through ctx.raw() and the draw state cache (draw_state_cache.h). With [video]
// draw_state_cache off every slot is set as before (Cache::set is always true) and endDraw releases at once; with it
// on, a slot that already holds the value is left alone and the release of a draw is held until another user of the
// context (TrackedContext) or a draw that samples a render target.
void D3D11Backend::Impl::releaseDrawBindings() {
    ID3D11DeviceContext* const c = ctx.raw();
    ID3D11ShaderResourceView* nulls[2] = {nullptr, nullptr};
    c->PSSetShaderResources(0, 2, nulls);
    c->OMSetRenderTargets(0, nullptr, nullptr);
}

void D3D11Backend::Impl::foreignContext() {
    if (!drawState.enabled())
        return;
    if (drawState.take())
        releaseDrawBindings();
}

// GSR_DRAW_STATE_VERIFY: every slot the cache holds as known is read back from the context and compared.
void D3D11Backend::Impl::verifyDrawState() {
    using draw_state::Slot;
    ID3D11DeviceContext* const c = ctx.raw();
    uint64_t actual[(size_t)Slot::Count] = {};
    {
        ComPtr<ID3D11InputLayout> v;
        c->IAGetInputLayout(&v);
        actual[(size_t)Slot::InputLayout] = word(v.Get());
    }
    for (UINT slot : {0u, 1u}) {
        ComPtr<ID3D11Buffer> b;
        UINT stride = 0, offset = 0;
        c->IAGetVertexBuffers(slot, 1, &b, &stride, &offset);
        actual[(size_t)(slot ? Slot::VertexBuffer1 : Slot::VertexBuffer0)] = draw_state::pair(word(b.Get()), offset);
    }
    {
        D3D11_PRIMITIVE_TOPOLOGY t{};
        c->IAGetPrimitiveTopology(&t);
        actual[(size_t)Slot::Topology] = (uint64_t)t;
    }
    {
        ComPtr<ID3D11VertexShader> v;
        c->VSGetShader(&v, nullptr, nullptr);
        actual[(size_t)Slot::VertexShader] = word(v.Get());
        ComPtr<ID3D11PixelShader> p;
        c->PSGetShader(&p, nullptr, nullptr);
        actual[(size_t)Slot::PixelShader] = word(p.Get());
    }
    {
        ComPtr<ID3D11Buffer> v, p;
        c->VSGetConstantBuffers(0, 1, &v);
        c->PSGetConstantBuffers(0, 1, &p);
        actual[(size_t)Slot::VertexConstants] = word(v.Get());
        actual[(size_t)Slot::PixelConstants] = word(p.Get());
    }
    {
        ID3D11ShaderResourceView* t[2] = {};
        c->PSGetShaderResources(0, 2, t);
        actual[(size_t)Slot::Textures] = draw_state::pair(word(t[0]), word(t[1]));
        for (auto* x : t)
            if (x)
                x->Release();
        ID3D11SamplerState* m[2] = {};
        c->PSGetSamplers(0, 2, m);
        actual[(size_t)Slot::Samplers] = draw_state::pair(word(m[0]), word(m[1]));
        for (auto* x : m)
            if (x)
                x->Release();
    }
    {
        ComPtr<ID3D11RasterizerState> r;
        c->RSGetState(&r);
        actual[(size_t)Slot::Rasterizer] = word(r.Get());
        UINT n = 1;
        D3D11_VIEWPORT vp{};
        c->RSGetViewports(&n, &vp);
        actual[(size_t)Slot::Viewport] =
            n == 1 && vp.TopLeftX == 0 && vp.TopLeftY == 0 && vp.MinDepth == 0 && vp.MaxDepth == 1
                ? draw_state::pair(floatBits(vp.Width), floatBits(vp.Height))
                : ~0ull;
        n = 1;
        D3D11_RECT sr{};
        c->RSGetScissorRects(&n, &sr);
        const int32_t rect[4] = {(int32_t)sr.left, (int32_t)sr.top, (int32_t)sr.right, (int32_t)sr.bottom};
        actual[(size_t)Slot::Scissor] = n == 1 ? draw_state::words(rect, sizeof rect) : ~0ull;
    }
    {
        ComPtr<ID3D11RenderTargetView> rtv;
        ComPtr<ID3D11DepthStencilView> dsv;
        c->OMGetRenderTargets(1, &rtv, &dsv);
        actual[(size_t)Slot::Targets] = draw_state::pair(word(rtv.Get()), word(dsv.Get()));
        ComPtr<ID3D11BlendState> bs;
        float factor[4];
        UINT mask = 0;
        c->OMGetBlendState(&bs, factor, &mask);
        actual[(size_t)Slot::Blend] = mask == 0xFFFFFFFFu ? word(bs.Get()) : ~0ull;
        ComPtr<ID3D11DepthStencilState> ds;
        UINT ref = 0;
        c->OMGetDepthStencilState(&ds, &ref);
        actual[(size_t)Slot::Depth] = ref == 0 ? word(ds.Get()) : ~0ull;
    }
    for (size_t i = 0; i < (size_t)Slot::Count; ++i) {
        if (!drawState.known((Slot)i))
            continue;
        ++drawStateChecked;
        if (drawState.value((Slot)i) != actual[i]) {
            if (drawStateWrong < 16)
                std::fprintf(stderr, "[draw-state] verify: slot %zu holds another value than the cache knows\n", i);
            ++drawStateWrong;
        }
    }
}

void D3D11Backend::Impl::logDrawState(bool force) {
    if (!drawState.enabled() || (!force && (runtimeFlags().profileSeconds <= 0 || frame < drawStateLogFrame + 240)))
        return;
    drawStateLogFrame = frame;
    const auto& n = drawState.counters();
    std::fprintf(stderr,
                 "[draw-state] frame %llu: draws %llu, binds made %llu, left out %llu, state dropped %llu, releases "
                 "held %llu, carried out %llu; verified slots %llu, wrong %llu\n",
                 (unsigned long long)frame, (unsigned long long)n.draws, (unsigned long long)n.sets,
                 (unsigned long long)n.skipped, (unsigned long long)n.forgets, (unsigned long long)n.holds,
                 (unsigned long long)n.releases, (unsigned long long)drawStateChecked,
                 (unsigned long long)drawStateWrong);
    if (velocitySkip)
        std::fprintf(stderr,
                     "[velocity-skip] frame %llu: velocity passes drawn %llu, left out %llu; verified worlds %llu, "
                     "pixels %llu, valid %llu, differ %llu\n",
                     (unsigned long long)frame, (unsigned long long)velocityPassesDrawn,
                     (unsigned long long)velocityPassesLeftOut, (unsigned long long)velocityVerifyWorlds,
                     (unsigned long long)velocityVerifyPixels, (unsigned long long)velocityVerifyValid,
                     (unsigned long long)velocityVerifyDiffer);
    if (runtimeFlags().motionPrepareVerify)
        std::fprintf(stderr,
                     "[motion-prepare] frame %llu: streams checked %llu, differ %llu; tracked batches checked %llu, "
                     "differ %llu\n",
                     (unsigned long long)frame, (unsigned long long)motionPrepareChecked,
                     (unsigned long long)motionPrepareDiffer, (unsigned long long)motionHistory.verifyChecked(),
                     (unsigned long long)motionHistory.verifyDiffer());
}

ID3D11PixelShader* D3D11Backend::Impl::drawPixelShader(bool useHw, uint32_t flags) const {
    if (flags & kTerrainRepeatFilter) {
        const auto& repeat = useHw ? psHwTerrainRepeat : psSbTerrainRepeat;
        if (repeat)
            return repeat.Get();
    }
    // Only the side projection needs the general shader's loop over three projections. Text, HUD, sprites and models
    // give the same pixels without it.
    if (!(flags & PF_TERRAIN_SIDE)) {
        const bool snow = (flags & PF_TERRAIN_SNOW) != 0u;
        const auto& single = snow ? (useHw ? psHwSnow : psSbSnow) : (useHw ? psHwSimple : psSbSimple);
        if (single)
            return single.Get();
    }
    return useHw ? psHw.Get() : psSb.Get();
}

void D3D11Backend::Impl::bindDraw(RT& rt, DepthBuf& db, bool useHw, GpuView texture, GpuView dest, float viewportW,
                                  float viewportH, const int32_t scissor[4], bool samplesTarget, uint32_t pixelFlags) {
    using draw_state::Slot;
    ID3D11DeviceContext* const c = ctx.raw();
    logDrawState(false);
    if (drawStateToggle) {
        const bool want = (frame / drawStateToggle) % 2 == 1;
        if (want != drawState.enabled()) {
            foreignContext(); // a held release first
            drawState.enable(want);
        }
    }
    drawSampledTarget = samplesTarget;
    if (samplesTarget)
        foreignContext();  // a target is read: bound from a released state, as without the cache
    drawState.beginDraw(); // after that: what is still bound now belongs to this draw
    const UINT stride = sizeof(DrawVertex), offs = vbDrawOffset;
    if (drawState.set(Slot::InputLayout, word(layout.Get())))
        c->IASetInputLayout(layout.Get());
    if (drawState.set(Slot::VertexBuffer0, draw_state::pair(word(vb.Get()), offs)))
        c->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offs);
    if (drawState.set(Slot::Topology, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST))
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (drawState.set(Slot::VertexShader, word(vs.Get())))
        c->VSSetShader(vs.Get(), nullptr, 0);
    if (drawState.set(Slot::VertexConstants, word(cbPS.Get())))
        c->VSSetConstantBuffers(0, 1, cbPS.GetAddressOf());
    if (drawState.set(Slot::PixelConstants, word(cbPS.Get())))
        c->PSSetConstantBuffers(0, 1, cbPS.GetAddressOf());
    ID3D11PixelShader* const ps = drawPixelShader(useHw, pixelFlags);
    using TrailShader = WorkTrail::Shader;
    const TrailShader trailShader = ps == psHw.Get() || ps == psSb.Get()               ? TrailShader::General
                                    : ps == psHwSimple.Get() || ps == psSbSimple.Get() ? TrailShader::Simple
                                    : ps == psHwSnow.Get() || ps == psSbSnow.Get()     ? TrailShader::Snow
                                    : pixelFlags & kTerrainRepeatFilter                ? TrailShader::TerrainRepeat
                                                                                       : TrailShader::Other;
    gpuPasses.trail.draw(trailShader, !useHw, samplesTarget, (uint32_t)viewportW, (uint32_t)viewportH);
    if ((pixelFlags & kTerrainRepeatFilter) && !terrainRepeatLogged) {
        terrainRepeatLogged = true;
        std::fputs("[gsr-shader] terrain repeat filtering in use\n", stderr);
    }
    if (drawState.set(Slot::PixelShader, word(ps)))
        c->PSSetShader(ps, nullptr, 0);
    if (drawState.set(Slot::Textures, draw_state::pair(word(texture), word(dest)))) {
        ID3D11ShaderResourceView* srvs[2] = {texture, dest};
        c->PSSetShaderResources(0, 2, srvs);
    }
    if (drawState.set(Slot::Samplers, draw_state::pair(word(smpPt.Get()), word(smpLin.Get())))) {
        ID3D11SamplerState* smps[2] = {smpPt.Get(), smpLin.Get()};
        c->PSSetSamplers(0, 2, smps);
        c->PSSetSamplers(4, 1, smpWrap.GetAddressOf()); // only the GS shader uses s4 (a state clear also empties s0)
    }
    if (drawState.set(Slot::Rasterizer, word(rast.Get())))
        c->RSSetState(rast.Get());
    if (drawState.set(Slot::Viewport, draw_state::pair(floatBits(viewportW), floatBits(viewportH)))) {
        D3D11_VIEWPORT vp{0, 0, viewportW, viewportH, 0, 1};
        c->RSSetViewports(1, &vp);
    }
    if (drawState.set(Slot::Scissor, draw_state::words(scissor, 4 * sizeof(int32_t)))) {
        const D3D11_RECT sr{scissor[0], scissor[1], scissor[2], scissor[3]};
        c->RSSetScissorRects(1, &sr);
    }
    if (drawState.set(Slot::Targets, draw_state::pair(word(rt.rtv.Get()), word(db.dsv.Get())))) {
        ID3D11RenderTargetView* rtvs[1] = {rt.rtv.Get()};
        c->OMSetRenderTargets(1, rtvs, db.dsv.Get());
    }
}

void D3D11Backend::Impl::setPass(const PSConsts& k, const rhi::BlendState& blend, const rhi::DepthState& depth) {
    // cbPS is only written here: an upload identical to the buffer's current content is skipped.
    if (!cbPSValid || std::memcmp(&cbPSContent, &k, sizeof(k)) != 0) {
        CpuProfile::Scope constantsProfile(cpuProfile, CpuProfile::DrawConstants);
        D3D11_MAPPED_SUBRESOURCE cm{};
        if (SUCCEEDED(map(cbPS.Get(), D3D11_MAP_WRITE_DISCARD, cm, "draw constants", device_loss::Site::Map))) {
            std::memcpy(cm.pData, &k, sizeof(k));
            ctx.raw()->Unmap(cbPS.Get(), 0);
            cbPSContent = k;
            cbPSValid = true;
        } else
            cbPSValid = false; // the buffer holds what it held: the next draw uploads again
    }
    ID3D11DeviceContext* const c = ctx.raw();
    ID3D11BlendState* bs =
        getBlendState(blend.enable, toD3D(blend.op), toD3D(blend.src), toD3D(blend.dst), blend.writeMask);
    if (drawState.set(draw_state::Slot::Blend, word(bs)))
        c->OMSetBlendState(bs, nullptr, 0xFFFFFFFFu);
    ID3D11DepthStencilState* const ds = getDepthState(toD3D(depth.compare), depth.write);
    if (drawState.set(draw_state::Slot::Depth, word(ds)))
        c->OMSetDepthStencilState(ds, 0);
}

void D3D11Backend::Impl::drawVertices(uint32_t count) {
    if (!vbMapped) // the vertices of a failed Map never reached the buffer
        return;
    gpuPasses.trail.vertices(count);
    if (joinDraws.empty()) {
        if (drawStateVerify)
            verifyDrawState();
        ctx.raw()->Draw(count, 0);
    } else
        drawJoinedSegments();
}

// A joined draw (gs_draw.inl, drawSegments): the segments in order, each with its texture in slot 0. The joined draw
// blends in the fixed-function blender, so slot 1 (the destination copy) is empty.
void D3D11Backend::Impl::drawJoinedSegments() {
    ID3D11DeviceContext* const c = ctx.raw();
    for (const auto& d : joinDraws) {
        if (drawState.set(draw_state::Slot::Textures, draw_state::pair(word(d.texture), 0))) {
            ID3D11ShaderResourceView* srvs[2] = {d.texture, nullptr};
            c->PSSetShaderResources(0, 2, srvs);
        }
        if (drawStateVerify)
            verifyDrawState();
        c->Draw(d.count, d.first);
    }
}

// The velocity pass of the colour pass just drawn, with the constants setPass uploaded for it. The final draw
// leaves the motion pipeline bound; every later user of the context binds its own state.
void D3D11Backend::Impl::drawVelocity(RT& rt, DepthBuf& db, uint32_t count, rhi::Compare depthCompare, bool restore,
                                      bool materialDraw, bool useHw) {
    if (!vbMapped) // see drawVertices
        return;
    using draw_state::Slot;
    ID3D11DeviceContext* const c = ctx.raw();
    // Without the cache the targets are unbound first, as always; with it the new target replaces the old one.
    if (!drawState.enabled())
        c->OMSetRenderTargets(0, nullptr, nullptr);
    // [video] velocity_skip with GSR_VELOCITY_SKIP_VERIFY: a pass left out goes to the shadow target only, every
    // other pass to both (the second draw below).
    ID3D11RenderTargetView* const motionTarget = velocityLeftOut ? rt.motionShadowRtv.Get() : rt.motionRtv.Get();
    if (drawState.set(Slot::Targets, draw_state::pair(word(motionTarget), word(db.dsv.Get()))))
        c->OMSetRenderTargets(1, &motionTarget, db.dsv.Get());
    if (drawState.set(Slot::Blend, word(blendOff.Get())))
        c->OMSetBlendState(blendOff.Get(), nullptr, 0xffffffffu);
    ID3D11DepthStencilState* const ds = getDepthState(toD3D(depthCompare), false);
    if (drawState.set(Slot::Depth, word(ds)))
        c->OMSetDepthStencilState(ds, 0);
    if (drawState.set(Slot::InputLayout, word(motionLayout.Get())))
        c->IASetInputLayout(motionLayout.Get());
    const UINT motionStride = sizeof(motion::Previous), motionOffset = motionVbDrawOffset;
    if (drawState.set(Slot::VertexBuffer1, draw_state::pair(word(motionVb.Get()), motionOffset)))
        c->IASetVertexBuffers(1, 1, motionVb.GetAddressOf(), &motionStride, &motionOffset);
    if (drawState.set(Slot::VertexShader, word(vsMotion.Get())))
        c->VSSetShader(vsMotion.Get(), nullptr, 0);
    if (drawState.set(Slot::PixelShader, word(psMotion.Get())))
        c->PSSetShader(psMotion.Get(), nullptr, 0);
    if (joinDraws.empty()) {
        if (drawStateVerify)
            verifyDrawState();
        c->Draw(count, 0);
    } else
        drawJoinedSegments(); // the motion vertex stream is indexed like the colour one
    if (rt.motionShadowRtv && !velocityLeftOut) {
        ID3D11RenderTargetView* const shadow = rt.motionShadowRtv.Get();
        if (drawState.set(Slot::Targets, draw_state::pair(word(shadow), word(db.dsv.Get()))))
            c->OMSetRenderTargets(1, &shadow, db.dsv.Get());
        if (joinDraws.empty())
            c->Draw(count, 0);
        else
            drawJoinedSegments();
    }
    if (!restore)
        return;
    if (!drawState.enabled())
        c->OMSetRenderTargets(0, nullptr, nullptr);
    if (drawState.set(Slot::Targets, draw_state::pair(word(rt.rtv.Get()), word(db.dsv.Get())))) {
        ID3D11RenderTargetView* rtvs[1] = {rt.rtv.Get()};
        c->OMSetRenderTargets(1, rtvs, db.dsv.Get());
    }
    if (drawState.set(Slot::InputLayout, word(layout.Get())))
        c->IASetInputLayout(layout.Get());
    if (drawState.set(Slot::VertexBuffer1, draw_state::pair(0, 0))) {
        ID3D11Buffer* nullBuffer = nullptr;
        const UINT zero = 0;
        c->IASetVertexBuffers(1, 1, &nullBuffer, &zero, &zero);
    }
    if (drawState.set(Slot::VertexShader, word(vs.Get())))
        c->VSSetShader(vs.Get(), nullptr, 0);
    ID3D11PixelShader* const colorShader = materialDraw ? (useHw ? materialGpu.psHw.Get() : materialGpu.psSb.Get())
                                                        : drawPixelShader(useHw, cbPSContent.a[0]);
    if (drawState.set(Slot::PixelShader, word(colorShader)))
        c->PSSetShader(colorShader, nullptr, 0);
}

void D3D11Backend::Impl::endDraw() {
    if (drawState.endDraw(drawSampledTarget || !drawStateHold)) {
        releaseDrawBindings();
        drawState.released(draw_state::pair(0, 0), draw_state::pair(0, 0));
    }
    if (terrainGpu.timingOpen)
        endTerrainTiming(); // GSR_TERRAIN_GPU_TIMING
}

bool D3D11Backend::Impl::readTarget(RT& rt, uint32_t w, uint32_t h, Image& out, bool keepAlpha) {
    return readTexture(rt.tex.Get(), w, h, out, keepAlpha);
}

bool D3D11Backend::Impl::readBoundTexture(const TexBind& tb, Image& out) {
    ComPtr<ID3D11Resource> resource;
    tb.srv->GetResource(&resource);
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(resource.As(&texture)))
        return false;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    return readTexture(texture.Get(), desc.Width, desc.Height, out);
}

void D3D11Backend::Impl::logTemporalDraw(const RT& rt, const GsDrawState& s, uint32_t fpsm, int sx0, int sy0, int sx1,
                                         int sy1, bool zte, uint32_t ztst) {
    static uint64_t diagnosticFrame = ~0ull;
    static unsigned diagnosticCount = 0;
    if (diagnosticFrame != frame) {
        diagnosticFrame = frame;
        diagnosticCount = 0;
    }
    if (frame >= 1500 && frame < 2600 && diagnosticCount++ < 6)
        std::fprintf(stderr,
                     "[dlss-draw] f%llu cls=%u psm=%x target=%ux%u scissor=%d,%d..%d,%d zte=%d ztst=%u "
                     "sprite=%d vp=%d so=%d\n",
                     (unsigned long long)frame, rt.cls, fpsm, rt.w, rt.h, sx0, sy0, sx1, sy1, (int)zte, ztst,
                     (int)!!(s.flags & DF_SPRITE), (int)camCur.haveVP, (int)camCur.haveSO);
}

} // namespace gsr

#define GSR_IMPL D3D11Backend::Impl
#include "gs_draw.inl"
#undef GSR_IMPL
