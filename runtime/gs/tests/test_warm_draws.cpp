// The start-up warm draws (D3D11Backend::Impl::warmMainPipelines) read constants that were written, never what a new
// buffer happens to hold, and plain draws take the shader without the terrain projections (issue #59). Runs on WARP.
#include "d3d11_backend_impl.h"
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace gsr;

namespace {
template <class T>
T contents(D3D11Backend::Impl& renderer, ID3D11Buffer* buffer) {
    D3D11_BUFFER_DESC desc{};
    buffer->GetDesc(&desc);
    assert(desc.ByteWidth == sizeof(T));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Buffer> copy;
    assert(SUCCEEDED(renderer.dev->CreateBuffer(&desc, nullptr, &copy)));
    renderer.ctx->CopyResource(copy.Get(), buffer);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    assert(SUCCEEDED(renderer.ctx->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    T out;
    std::memcpy(&out, mapped.pData, sizeof(out));
    renderer.ctx->Unmap(copy.Get(), 0);
    return out;
}
} // namespace

int main() {
    LocalMemory memory;
    Config config;
    config.scale = 1;
    config.forceWarp = true;
    config.textureUpscale = 1;
    Stats stats;
    D3D11Backend::Impl renderer(memory, config, stats);
    if (!renderer.init()) {
        std::puts("SKIP: no D3D11 device");
        return 77;
    }
    // Nothing has been drawn since init(): the buffers hold what the warm draws read.
    const auto draw = contents<PSConsts>(renderer, renderer.cbPS.Get());
    assert(draw.rt[0] == 8.0f && draw.rt[1] == 8.0f && draw.rt[2] == 1.0f && draw.rt[3] == 1.0f);
    assert(draw.a[0] == 0u && draw.f[0] == 1.0f && draw.f[2] == 1.0f);
    const auto present = contents<PresentConsts>(renderer, renderer.cbPresent.Get());
    assert(present.sizes[0] == 8.0f && present.sizes[3] == 8.0f && present.modes[3] == 1u && present.color[0] == 1.0f);
    const auto display = contents<DispConsts>(renderer, renderer.cbDisp.Get());
    assert(display.m[0] == 0u && display.m[1] == 0u);
    assert(!renderer.cbPSValid); // the first real draw uploads its own

    for (const bool hw : {false, true}) {
        ID3D11PixelShader* const general = hw ? renderer.psHw.Get() : renderer.psSb.Get();
        ID3D11PixelShader* const simple = hw ? renderer.psHwSimple.Get() : renderer.psSbSimple.Get();
        ID3D11PixelShader* const snow = hw ? renderer.psHwSnow.Get() : renderer.psSbSnow.Get();
        assert(general && simple && snow);
        assert(renderer.drawPixelShader(hw, 0u) == simple);
        assert(renderer.drawPixelShader(hw, PF_TERRAIN) == simple);
        assert(renderer.drawPixelShader(hw, PF_TERRAIN | PF_TERRAIN_SNOW) == snow);
        assert(renderer.drawPixelShader(hw, PF_TERRAIN | PF_TERRAIN_SIDE) == general);
        assert(renderer.drawPixelShader(hw, PF_TERRAIN_SIDE | PF_TERRAIN_SNOW) == general);
    }
    std::puts("Warm draw constants and plain-draw shader choice passed");
    std::fflush(stdout);
}
