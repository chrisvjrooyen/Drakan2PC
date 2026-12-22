// DLSS 5 at half size without the model: what the two passes around it do. Runs on the software rasterizer.
#include "dlssnr_half.h"

#include <DirectXPackedVector.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using DirectX::PackedVector::XMConvertFloatToHalf;
using DirectX::PackedVector::XMConvertHalfToFloat;
using Microsoft::WRL::ComPtr;

namespace {
constexpr UINT kW = 514, kH = 512;
ComPtr<ID3D11Device> device;
ComPtr<ID3D11DeviceContext> context;

ComPtr<ID3D11Texture2D> texture(UINT w, UINT h, const std::vector<uint16_t>* data, bool staging = false) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.SampleDesc.Count = 1;
    d.Usage = staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
    d.CPUAccessFlags = staging ? D3D11_CPU_ACCESS_READ : 0;
    d.BindFlags = staging ? 0 : D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    D3D11_SUBRESOURCE_DATA init{data ? data->data() : nullptr, w * 8, 0};
    ComPtr<ID3D11Texture2D> t;
    assert(SUCCEEDED(device->CreateTexture2D(&d, data ? &init : nullptr, &t)));
    return t;
}
std::vector<uint16_t> read(ID3D11Texture2D* source) {
    D3D11_TEXTURE2D_DESC d{};
    source->GetDesc(&d);
    const auto copy = texture(d.Width, d.Height, nullptr, true);
    context->CopyResource(copy.Get(), source);
    D3D11_MAPPED_SUBRESOURCE m{};
    assert(SUCCEEDED(context->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &m)));
    std::vector<uint16_t> out(size_t{d.Width} * d.Height * 4);
    for (UINT y = 0; y < d.Height; ++y)
        std::memcpy(&out[size_t{y} * d.Width * 4], static_cast<const uint8_t*>(m.pData) + size_t{y} * m.RowPitch,
                    size_t{d.Width} * 8);
    context->Unmap(copy.Get(), 0);
    return out;
}
} // namespace

int main() {
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_1;
    assert(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &device,
                                       nullptr, &context)));
    std::vector<uint16_t> pixels(size_t{kW} * kH * 4);
    for (size_t i = 0; i < pixels.size(); ++i)
        pixels[i] = XMConvertFloatToHalf(static_cast<float>((i * 7919) % 256) / 255.0f);
    const auto picture = texture(kW, kH, &pixels);
    gsr::dlssnr::HalfPass pass(device.Get(), context.Get());
    std::string status;

    // The small picture is the average of 2x2 pixels.
    ID3D11Texture2D* const small4 = pass.reduce(picture.Get(), status);
    assert(small4);
    const auto reduced = read(small4);
    assert(reduced.size() == pixels.size() / 4);
    for (const UINT x : {0u, 31u, 256u})
        for (const UINT y : {0u, 100u, 255u}) {
            const auto full = [&](UINT dx, UINT dy) {
                return XMConvertHalfToFloat(pixels[((y * 2 + dy) * size_t{kW} + x * 2 + dx) * 4]);
            };
            const float mean = (full(0, 0) + full(1, 0) + full(0, 1) + full(1, 1)) / 4;
            assert(std::fabs(XMConvertHalfToFloat(reduced[(y * size_t{kW / 2} + x) * 4]) - mean) < 0.003f);
        }

    // A model that changes nothing leaves the picture exactly as it was, also in place.
    context->CopyResource(pass.enhanced(), small4);
    assert(pass.combine(picture.Get(), picture.Get(), status));
    assert(read(picture.Get()) == pixels);

    // An even change arrives everywhere, dark pixels stop at zero, and alpha stays the picture's.
    auto changed = reduced;
    for (size_t i = 0; i < changed.size(); ++i)
        changed[i] = XMConvertFloatToHalf(XMConvertHalfToFloat(changed[i]) + (i % 4 == 0 ? 0.25f : -0.25f));
    const auto model = texture(kW / 2, kH / 2, &changed);
    context->CopyResource(pass.enhanced(), model.Get());
    const auto output = texture(kW, kH, nullptr);
    assert(pass.combine(picture.Get(), output.Get(), status));
    const auto result = read(output.Get());
    for (size_t i = 0; i < result.size(); i += 4) {
        const float r = XMConvertHalfToFloat(pixels[i]), g = XMConvertHalfToFloat(pixels[i + 1]);
        assert(std::fabs(XMConvertHalfToFloat(result[i]) - (r + 0.25f)) < 0.003f);
        assert(std::fabs(XMConvertHalfToFloat(result[i + 1]) - std::fmax(g - 0.25f, 0.0f)) < 0.003f);
        assert(result[i + 3] == pixels[i + 3]);
    }
    // Another picture between the two calls is refused.
    assert(!pass.combine(output.Get(), output.Get(), status) && !status.empty());
    std::puts("dlssnr half size: ok");
}
