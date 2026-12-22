// The picture of what the HUD covers (src/framegen_interface.h), computed off screen by Windows' software renderer from
// images whose answer is known.
#include "framegen_interface.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {
constexpr int kW = 32, kH = 16;
int g_failures = 0;
void check(bool ok, const char* what, double got = 0) {
    std::printf("%s %s (%.3f)\n", ok ? "ok  " : "FAIL", what, got);
    g_failures += !ok;
}
struct Pixel {
    uint8_t r, g, b, a;
};
Pixel over(Pixel world, double r, double g, double b, double alpha) {
    const auto mix = [&](uint8_t w, double c) { return uint8_t(std::lround(w * (1 - alpha) + 255 * c * alpha)); };
    return {mix(world.r, r), mix(world.g, g), mix(world.b, b), 255};
}
} // namespace

int main() {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device,
                                 nullptr, &context))) {
        std::puts("no software renderer");
        return 77;
    }
    const char* fullScreen = "float4 main(uint i : SV_VertexID) : SV_Position"
                             "{ return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1); }";
    ComPtr<ID3DBlob> vertex, pixel, errors;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    D3DCompile(fullScreen, std::strlen(fullScreen), nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0, &vertex,
               nullptr);
    if (FAILED(D3DCompile(gsr::framegen::kInterfaceShader, std::strlen(gsr::framegen::kInterfaceShader), nullptr,
                          nullptr, nullptr, "main", "ps_5_0", D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, &pixel, &errors))) {
        std::printf("FAIL the shader does not compile: %s\n",
                    errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        return 1;
    }
    device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, &vs);
    device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, &ps);

    // Grass; a solid red block, one half transparent, one a quarter black, and rounding differences.
    std::vector<Pixel> world(kW * kH), image;
    for (int i = 0; i < kW * kH; ++i)
        world[i] = {uint8_t(40 + i % 7), uint8_t(70 + i % 11), 25, 255};
    image = world;
    const auto block = [&](int x0, double r, double g, double b, double alpha) {
        for (int y = 4; y < 10; ++y)
            for (int x = x0; x < x0 + 5; ++x)
                image[y * kW + x] = over(world[y * kW + x], r, g, b, alpha);
    };
    block(2, 0.55, 0, 0, 1);
    block(10, 1, 1, 1, 0.5);
    block(18, 0, 0, 0, 0.25);
    for (int y = 4; y < 10; ++y)
        for (int x = 26; x < 30; ++x)
            image[y * kW + x].g += 2;

    ComPtr<ID3D11ShaderResourceView> views[2];
    for (int i = 0; i < 2; ++i) {
        const CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_R8G8B8A8_UNORM, kW, kH, 1, 1);
        const D3D11_SUBRESOURCE_DATA data{(i ? world : image).data(), kW * 4, 0};
        ComPtr<ID3D11Texture2D> texture;
        device->CreateTexture2D(&desc, &data, &texture);
        device->CreateShaderResourceView(texture.Get(), nullptr, &views[i]);
    }
    CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_R8_UNORM, kW, kH, 1, 1, D3D11_BIND_RENDER_TARGET);
    ComPtr<ID3D11Texture2D> target, staging;
    ComPtr<ID3D11RenderTargetView> rtv;
    device->CreateTexture2D(&desc, nullptr, &target);
    device->CreateRenderTargetView(target.Get(), nullptr, &rtv);
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    device->CreateTexture2D(&desc, nullptr, &staging);
    const CD3D11_VIEWPORT viewport(0.0f, 0.0f, float(kW), float(kH));
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs.Get(), nullptr, 0);
    context->PSSetShader(ps.Get(), nullptr, 0);
    ID3D11ShaderResourceView* const inputs[2] = {views[0].Get(), views[1].Get()};
    context->PSSetShaderResources(0, 2, inputs);
    context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    context->RSSetViewports(1, &viewport);
    context->Draw(3, 0);
    context->CopyResource(staging.Get(), target.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return 1;
    const auto alpha = [&](int x, int y) {
        return static_cast<const uint8_t*>(mapped.pData)[y * mapped.RowPitch + x] / 255.0;
    };
    check(alpha(4, 7) > 0.99, "a solid display covers the world", alpha(4, 7));
    check(alpha(1, 7) > 0.99, "and so does the pixel beside its edge", alpha(1, 7));
    check(std::abs(alpha(12, 7) - 0.5) < 0.03, "white at one half", alpha(12, 7));
    check(alpha(20, 7) > 0.2 && alpha(20, 7) < 0.33, "a shade of one quarter", alpha(20, 7));
    check(alpha(28, 7) == 0, "rounding differences are no display", alpha(28, 7));
    check(alpha(12, 1) == 0 && alpha(0, 0) == 0 && alpha(31, 15) == 0, "the world alone is free", alpha(12, 1));
    context->Unmap(staging.Get(), 0);
    std::printf("%d failures\n", g_failures);
    return g_failures ? 1 : 0;
}
