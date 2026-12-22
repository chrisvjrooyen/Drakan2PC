#include "dlssnr_half.h"
#include "dlssnr_policy.h"
#include "shader_compile_d3d.h"

#include <d3d11_1.h>
#include <wrl/client.h>

#include <cstring>

using Microsoft::WRL::ComPtr;

namespace gsr::dlssnr {
namespace {
constexpr char kShader[] = R"(
Texture2D<float4> Picture : register(t0);
Texture2D<float4> Reduced : register(t1);
Texture2D<float4> Enhanced : register(t2);
RWTexture2D<float4> Result : register(u0);
SamplerState Smooth : register(s0);
[numthreads(8, 8, 1)] void CSReduce(uint3 p : SV_DispatchThreadID) {
    uint w, h;
    Result.GetDimensions(w, h);
    if (p.x >= w || p.y >= h)
        return;
    Result[p.xy] = Picture.SampleLevel(Smooth, (p.xy + 0.5) / float2(w, h), 0); // the centre of 2x2 pixels
}
[numthreads(8, 8, 1)] void CSCombine(uint3 p : SV_DispatchThreadID) {
    uint w, h;
    Result.GetDimensions(w, h);
    if (p.x >= w || p.y >= h)
        return;
    const float2 uv = (p.xy + 0.5) / float2(w, h);
    const float4 own = Picture[p.xy];
    const float3 change = Enhanced.SampleLevel(Smooth, uv, 0).rgb - Reduced.SampleLevel(Smooth, uv, 0).rgb;
    Result[p.xy] = float4(max(own.rgb + change, 0), own.a);
}
)";

struct Target {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
};

// The renderer tracks what it bound: these passes run in a context state of their own.
class Scope {
public:
    Scope(ID3D11DeviceContext1* c, ID3DDeviceContextState* own) : context(c) {
        context->SwapDeviceContextState(own, &previous);
    }
    ~Scope() {
        context->ClearState();
        context->SwapDeviceContextState(previous.Get(), nullptr);
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    ID3D11DeviceContext1* context;
    ComPtr<ID3DDeviceContextState> previous;
};
} // namespace

struct HalfPass::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext1> context;
    ComPtr<ID3DDeviceContextState> state;
    ComPtr<ID3D11ComputeShader> reduceShader, combineShader;
    ComPtr<ID3D11SamplerState> smooth;
    Target reduced, enhanced, full;
    Size size; // of the full picture
    // The view of the last picture; holds a reference, so the pointer cannot be reused by another texture.
    ComPtr<ID3D11Texture2D> viewed;
    ComPtr<ID3D11ShaderResourceView> view;

    bool make(Target& t, Size s) const {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = s.width;
        d.Height = s.height;
        d.MipLevels = d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        t = {};
        return SUCCEEDED(device->CreateTexture2D(&d, nullptr, &t.texture)) &&
               SUCCEEDED(device->CreateShaderResourceView(t.texture.Get(), nullptr, &t.srv)) &&
               SUCCEEDED(device->CreateUnorderedAccessView(t.texture.Get(), nullptr, &t.uav));
    }
    bool shader(const char* entry, ComPtr<ID3D11ComputeShader>& out) const {
        ComPtr<ID3DBlob> code;
        return SUCCEEDED(shader_compile::compile(kShader, std::strlen(kShader), "dlssnr_half", nullptr, entry, "cs_5_0",
                                                 0, &code, nullptr)) &&
               SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &out));
    }
    bool prepare(ID3D11Texture2D* picture) {
        D3D11_TEXTURE2D_DESC d{};
        picture->GetDesc(&d);
        if (!combineShader) {
            ComPtr<ID3D11Device1> device1;
            const D3D_FEATURE_LEVEL level = device->GetFeatureLevel();
            D3D11_SAMPLER_DESC sd{};
            sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.MaxLOD = D3D11_FLOAT32_MAX;
            if (FAILED(device.As(&device1)) ||
                FAILED(device1->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device),
                                                         nullptr, &state)) ||
                FAILED(device->CreateSamplerState(&sd, &smooth)) || !shader("CSReduce", reduceShader) ||
                !shader("CSCombine", combineShader)) {
                combineShader.Reset();
                return false;
            }
        }
        const Size wanted{d.Width, d.Height};
        if (wanted != size || !full.uav) {
            size = {};
            const Size half = halfSize(wanted);
            if (!make(reduced, half) || !make(enhanced, half) || !make(full, wanted))
                return false;
            size = wanted;
        }
        if (viewed.Get() != picture) {
            view.Reset();
            viewed.Reset();
            if (FAILED(device->CreateShaderResourceView(picture, nullptr, &view)))
                return false;
            viewed = picture;
        }
        return true;
    }
};

HalfPass::HalfPass(ID3D11Device* device, ID3D11DeviceContext* context) : impl(new Impl) {
    impl->device = device;
    if (context)
        context->QueryInterface(IID_PPV_ARGS(&impl->context));
}
HalfPass::~HalfPass() = default;

ID3D11Texture2D* HalfPass::enhanced() const {
    return impl->enhanced.texture.Get();
}

ID3D11Texture2D* HalfPass::reduce(ID3D11Texture2D* picture, std::string& status) {
    Impl& s = *impl;
    if (!picture || !s.context || !s.prepare(picture)) {
        status = "DLSS 5 at half size: the passes could not be created";
        return nullptr;
    }
    const Size half = halfSize(s.size);
    const Scope scope(s.context.Get(), s.state.Get());
    s.context->CSSetShader(s.reduceShader.Get(), nullptr, 0);
    s.context->CSSetSamplers(0, 1, s.smooth.GetAddressOf());
    s.context->CSSetShaderResources(0, 1, s.view.GetAddressOf());
    s.context->CSSetUnorderedAccessViews(0, 1, s.reduced.uav.GetAddressOf(), nullptr);
    s.context->Dispatch((half.width + 7) / 8, (half.height + 7) / 8, 1);
    return s.reduced.texture.Get();
}

bool HalfPass::combine(ID3D11Texture2D* picture, ID3D11Texture2D* output, std::string& status) {
    Impl& s = *impl;
    if (!output || picture != s.viewed.Get()) {
        status = "DLSS 5 at half size: the picture changed in between";
        return false;
    }
    {
        const Scope scope(s.context.Get(), s.state.Get());
        ID3D11ShaderResourceView* const views[] = {s.view.Get(), s.reduced.srv.Get(), s.enhanced.srv.Get()};
        s.context->CSSetShader(s.combineShader.Get(), nullptr, 0);
        s.context->CSSetSamplers(0, 1, s.smooth.GetAddressOf());
        s.context->CSSetShaderResources(0, 3, views);
        s.context->CSSetUnorderedAccessViews(0, 1, s.full.uav.GetAddressOf(), nullptr);
        s.context->Dispatch((s.size.width + 7) / 8, (s.size.height + 7) / 8, 1);
    }
    s.context->CopyResource(output, s.full.texture.Get());
    return true;
}
} // namespace gsr::dlssnr
