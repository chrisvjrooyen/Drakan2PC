#include "dlssnr_compose.h"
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
float3 Change(uint2 p, uint2 size) { // the model's picture minus what it was given
    uint w, h;
    Enhanced.GetDimensions(w, h);
    if (w == size.x && h == size.y)
        return Enhanced[p].rgb - Picture[p].rgb;
    const float2 uv = (p + 0.5) / float2(size);
    return Enhanced.SampleLevel(Smooth, uv, 0).rgb - Reduced.SampleLevel(Smooth, uv, 0).rgb;
}
[numthreads(8, 8, 1)] void CSCombine(uint3 p : SV_DispatchThreadID) {
    uint w, h;
    Result.GetDimensions(w, h);
    if (p.x >= w || p.y >= h)
        return;
    const float4 own = Picture[p.xy];
    Result[p.xy] = float4(max(own.rgb + Change(p.xy, uint2(w, h)), 0), own.a);
}
[numthreads(8, 8, 1)] void CSKeepColors(uint3 p : SV_DispatchThreadID) {
    uint w, h;
    Result.GetDimensions(w, h);
    if (p.x >= w || p.y >= h)
        return;
    const float3 weight = float3(0.2126, 0.7152, 0.0722);
    const float dark = 1.0 / 256; // holds back near black, where one step of 8 bits is already a large factor
    const float4 own = Picture[p.xy];
    const float light = dot(own.rgb, weight);
    const float wanted = max(light + dot(Change(p.xy, uint2(w, h)), weight), 0);
    const float brightest = max(own.r, max(own.g, own.b));
    // No channel is pushed past white: that would change the hue after all.
    const float factor = min((wanted + dark) / (light + dark), max(1 / max(brightest, 1e-4), 1));
    Result[p.xy] = float4(own.rgb * factor, own.a);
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

struct ComposePass::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext1> context;
    ComPtr<ID3DDeviceContextState> state;
    ComPtr<ID3D11ComputeShader> reduceShader, combineShader, keepShader;
    ComPtr<ID3D11SamplerState> smooth;
    Target reduced, enhanced, full;
    Size size;         // of the full picture
    bool half = false; // the model works on `reduced`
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
        return SUCCEEDED(shader_compile::compile(kShader, std::strlen(kShader), "dlssnr_compose", nullptr, entry,
                                                 "cs_5_0", 0, &code, nullptr)) &&
               SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &out));
    }
    bool prepare(ID3D11Texture2D* picture, bool atHalf) {
        D3D11_TEXTURE2D_DESC d{};
        picture->GetDesc(&d);
        if (!keepShader) {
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
                !shader("CSCombine", combineShader) || !shader("CSKeepColors", keepShader)) {
                keepShader.Reset();
                return false;
            }
        }
        const Size wanted{d.Width, d.Height};
        if (wanted != size || atHalf != half || !full.uav) {
            size = {};
            reduced = enhanced = {};
            const Size model = atHalf ? halfSize(wanted) : wanted;
            if ((atHalf && !make(reduced, model)) || !make(enhanced, model) || !make(full, wanted))
                return false;
            size = wanted;
            half = atHalf;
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

ComposePass::ComposePass(ID3D11Device* device, ID3D11DeviceContext* context) : impl(new Impl) {
    impl->device = device;
    if (context)
        context->QueryInterface(IID_PPV_ARGS(&impl->context));
}
ComposePass::~ComposePass() = default;

ID3D11Texture2D* ComposePass::enhanced() const {
    return impl->enhanced.texture.Get();
}

ID3D11Texture2D* ComposePass::begin(ID3D11Texture2D* picture, bool half, std::string& status) {
    Impl& s = *impl;
    if (!picture || !s.context || !s.prepare(picture, half)) {
        status = "DLSS 5: the passes that blend its picture could not be created";
        return nullptr;
    }
    if (!half)
        return picture;
    const Size model = halfSize(s.size);
    const Scope scope(s.context.Get(), s.state.Get());
    s.context->CSSetShader(s.reduceShader.Get(), nullptr, 0);
    s.context->CSSetSamplers(0, 1, s.smooth.GetAddressOf());
    s.context->CSSetShaderResources(0, 1, s.view.GetAddressOf());
    s.context->CSSetUnorderedAccessViews(0, 1, s.reduced.uav.GetAddressOf(), nullptr);
    s.context->Dispatch((model.width + 7) / 8, (model.height + 7) / 8, 1);
    return s.reduced.texture.Get();
}

bool ComposePass::combine(ID3D11Texture2D* picture, ID3D11Texture2D* output, bool keepColors, std::string& status) {
    Impl& s = *impl;
    if (!output || picture != s.viewed.Get()) {
        status = "DLSS 5: the picture changed in between";
        return false;
    }
    {
        const Scope scope(s.context.Get(), s.state.Get());
        ID3D11ShaderResourceView* const views[] = {s.view.Get(), s.reduced.srv.Get(), s.enhanced.srv.Get()};
        s.context->CSSetShader(keepColors ? s.keepShader.Get() : s.combineShader.Get(), nullptr, 0);
        s.context->CSSetSamplers(0, 1, s.smooth.GetAddressOf());
        s.context->CSSetShaderResources(0, 3, views);
        s.context->CSSetUnorderedAccessViews(0, 1, s.full.uav.GetAddressOf(), nullptr);
        s.context->Dispatch((s.size.width + 7) / 8, (s.size.height + 7) / 8, 1);
    }
    s.context->CopyResource(output, s.full.texture.Get());
    return true;
}
} // namespace gsr::dlssnr
