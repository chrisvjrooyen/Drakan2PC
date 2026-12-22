// DLSS 5 neural rendering with the player's own runtime (DRAKAN_DLSS_NEURAL_DIR): a synthetic picture through the
// Direct3D 11 / 12 hand-over, live option changes, a size change, and next to DLSS Super Resolution (DRAKAN_DLSS_DIR).
// Exits 77 (skipped) without the runtime or on a GPU that has no such feature. A picture-quality test it is not.
#include "dlssnr_ngx.h"
#include "temporal.h"

#include <DirectXPackedVector.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <windows.h>
#include <wrl/client.h>

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace gsr;

namespace {
ComPtr<ID3D11Device> dev;
ComPtr<ID3D11DeviceContext> ctx;

uint16_t half(float v) {
    return DirectX::PackedVector::XMConvertFloatToHalf(v);
}
float number(uint16_t v) {
    return DirectX::PackedVector::XMConvertHalfToFloat(v);
}

ComPtr<ID3D11Texture2D> texture(uint32_t w, uint32_t h, DXGI_FORMAT format, const void* data, uint32_t texel) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
    d.Format = format;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    const D3D11_SUBRESOURCE_DATA init{data, w * texel, 0};
    ComPtr<ID3D11Texture2D> t;
    assert(SUCCEEDED(dev->CreateTexture2D(&d, data ? &init : nullptr, &t)));
    return t;
}

struct Scene {
    ComPtr<ID3D11Texture2D> color, depth, motion, output;
};
// Blocks of colour with some texture, lit from the top.
Scene scene(uint32_t w, uint32_t h, uint32_t guideW, uint32_t guideH) {
    std::vector<uint16_t> color(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const float light = 0.25f + 0.5f * (1.0f - float(y) / float(h));
            const float grain = 0.06f * std::sin(float(x) * 0.9f) * std::sin(float(y) * 0.7f);
            uint16_t* p = &color[(size_t(y) * w + x) * 4];
            const bool odd = ((x / 40) + (y / 40)) & 1;
            p[0] = half(light * (odd ? 0.8f : 0.35f) + grain);
            p[1] = half(light * 0.55f + grain);
            p[2] = half(light * (odd ? 0.3f : 0.6f) + grain);
            p[3] = half(1.0f);
        }
    std::vector<float> depth(size_t(guideW) * guideH);
    for (uint32_t y = 0; y < guideH; ++y)
        for (uint32_t x = 0; x < guideW; ++x)
            depth[size_t(y) * guideW + x] = 0.01f + 0.1f * float(y) / float(guideH);
    const std::vector<uint16_t> motion(size_t(guideW) * guideH * 2, 0);
    return {texture(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, color.data(), 8),
            texture(guideW, guideH, DXGI_FORMAT_R32_FLOAT, depth.data(), 4),
            texture(guideW, guideH, DXGI_FORMAT_R16G16_FLOAT, motion.data(), 4),
            texture(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, nullptr, 8)};
}

std::vector<float> read(ID3D11Texture2D* t) {
    D3D11_TEXTURE2D_DESC d{};
    t->GetDesc(&d);
    d.BindFlags = 0;
    d.Usage = D3D11_USAGE_STAGING;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> copy;
    assert(SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &copy)));
    ctx->CopyResource(copy.Get(), t);
    D3D11_MAPPED_SUBRESOURCE m{};
    assert(SUCCEEDED(ctx->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &m)));
    std::vector<float> out;
    out.reserve(size_t(d.Width) * d.Height * 3);
    for (uint32_t y = 0; y < d.Height; ++y) {
        const auto* row =
            reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch);
        for (uint32_t x = 0; x < d.Width; ++x)
            for (int c = 0; c < 3; ++c)
                out.push_back(number(row[x * 4 + c]));
    }
    ctx->Unmap(copy.Get(), 0);
    return out;
}
double difference(const std::vector<float>& a, const std::vector<float>& b) {
    assert(a.size() == b.size());
    double sum = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        assert(std::isfinite(a[i]));
        sum += std::fabs(double(a[i]) - b[i]);
    }
    return sum / double(a.size());
}
} // namespace

int main() {
    const char* directory = std::getenv("DRAKAN_DLSS_NEURAL_DIR");
    if (!directory || !*directory) {
        std::puts("skipped: DRAKAN_DLSS_NEURAL_DIR is not set");
        return 77;
    }
    ComPtr<IDXGIFactory1> factory;
    assert(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        adapter->GetDesc1(&d);
        if (d.VendorId == 0x10DE)
            break;
        adapter.Reset();
    }
    if (!adapter || FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                             D3D11_SDK_VERSION, &dev, nullptr, &ctx))) {
        std::puts("skipped: no NVIDIA GPU");
        return 77;
    }
    std::wstring wide(MAX_PATH * 4, L'\0');
    wide.resize(size_t(MultiByteToWideChar(CP_UTF8, 0, directory, -1, wide.data(), int(wide.size()))) - 1);

    std::string status;
    // A folder without the runtime: a reason, no session.
    assert(!dlssnr::Session::open(dev.Get(), L"C:\\does not exist", status) && !status.empty());

    // The upscaler first, as in the game: NGX then serves both APIs of this process.
    std::unique_ptr<Upscaler> upscaler;
    Upscaler::Desc desc;
    desc.renderW = desc.renderH = 854;
    desc.outW = desc.outH = 1280;
    if (std::getenv("DRAKAN_DLSS_DIR")) {
        upscaler = createDlssUpscaler(dev.Get(), ctx.Get(), desc, status);
        std::printf("super resolution: %s\n", status.c_str());
    }

    auto session = dlssnr::Session::open(dev.Get(), wide, status);
    std::printf("open: %s\n", status.c_str());
    if (!session)
        return 77;
    std::string present;
    assert(dlssnr::runtimePresent(dev.Get(), wide, present)); // the file check is done by now

    const Scene s = scene(1280, 1280, 854, 854);
    const auto original = read(s.color.Get());
    dlssnr::Tuning tuning;
    dlssnr::Frame frame{s.color.Get(), s.depth.Get(), s.motion.Get(), s.output.Get(), true};
    for (int i = 0; i < 8; ++i) {
        assert(session->evaluate(frame, tuning, status));
        frame.reset = false;
    }
    const auto full = read(s.output.Get());
    const double changed = difference(full, original);
    std::printf("%s\n", session->describe().c_str());
    std::printf("strength 1: mean change %.4f, gpu %.2f ms, hand-over %.0f us\n", changed, session->timing().gpuMs,
                session->timing().cpuUs);
    assert(changed > 1e-4 && changed < 0.3); // something happened, and it is still this picture
    assert(session->timing().evaluations == 8 && session->timing().gpuMs > 0);
    assert(difference(read(s.color.Get()), original) == 0); // the input is not written

    tuning.strength = 0.0f;
    for (int i = 0; i < 4; ++i)
        assert(session->evaluate(frame, tuning, status));
    const double none = difference(read(s.output.Get()), original);
    tuning.strength = 0.5f;
    for (int i = 0; i < 4; ++i)
        assert(session->evaluate(frame, tuning, status));
    const double some = difference(read(s.output.Get()), original);
    std::printf("strength 0: mean change %.5f; strength 0.5: %.5f\n", none, some);
    assert(none < 0.002 && some > none && some < changed);

    // In place: the picture is replaced by the result.
    tuning.strength = 1.0f;
    dlssnr::Frame inPlace = frame;
    inPlace.output = s.color.Get();
    assert(session->evaluate(inPlace, tuning, status));
    assert(difference(read(s.color.Get()), original) > 1e-4);

    // The other model, another size and guides as large as the picture.
    tuning.preset = dlssnr::Preset::Fast;
    const Scene reduced = scene(960, 544, 960, 544);
    dlssnr::Frame other{reduced.color.Get(), reduced.depth.Get(), reduced.motion.Get(), reduced.output.Get(), false};
    for (int i = 0; i < 4; ++i)
        assert(session->evaluate(other, tuning, status));
    std::printf("%s\n", session->describe().c_str());
    assert(difference(read(reduced.output.Get()), read(reduced.color.Get())) > 1e-4);

    // Wrong input: refused with a reason, and the next evaluation works.
    dlssnr::Frame bad = other;
    bad.depth = nullptr;
    assert(!session->evaluate(bad, tuning, status) && !status.empty() && !session->lost());
    assert(session->evaluate(other, tuning, status));

    // Off and on again as in the game: the feature and its memory go, NGX stays. No growth over ten times.
    ComPtr<IDXGIAdapter3> memory;
    assert(SUCCEEDED(adapter.As(&memory)));
    const auto used = [&] {
        ctx->Flush();
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        memory->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info);
        return double(info.CurrentUsage) / 1048576.0;
    };
    double restedFirst = 0, restedLast = 0, on = 0;
    for (int i = 0; i < 10; ++i) {
        assert(session->evaluate(other, tuning, status) && session->timing().evaluations > 0);
        on = used();
        assert(session->rest() && !session->lost() && session->timing().evaluations == 0);
        assert(session->rest()); // off twice: nothing left to release
        restedLast = used();
        if (i == 0)
            restedFirst = restedLast;
        assert(restedLast < on - 100.0); // the model alone holds more than that
    }
    std::printf("ten times off and on: %.0f MB on, %.0f MB off at first, %.0f MB off at last\n", on, restedFirst,
                restedLast);
    assert(restedLast < restedFirst + 16.0);
    assert(session->ready().find("ready") != std::string::npos);

    // Closed and opened again, with the upscaler still working in between.
    session.reset();
    if (upscaler) {
        const Scene in = scene(854, 854, 854, 854), out = scene(1280, 1280, 16, 16);
        Upscaler::Inputs i;
        i.color = in.color.Get();
        i.depth = in.depth.Get();
        i.mv = in.motion.Get();
        i.out = out.output.Get();
        i.reset = true;
        assert(upscaler->evaluate(i));
        session = dlssnr::Session::open(dev.Get(), wide, status);
        assert(session && session->evaluate(other, tuning, status));
        i.reset = false;
        assert(upscaler->evaluate(i));
        assert(session->evaluate(other, tuning, status));
        session.reset();
        assert(upscaler->evaluate(i));
        upscaler.reset();
    } else {
        session = dlssnr::Session::open(dev.Get(), wide, status);
        assert(session && session->evaluate(other, tuning, status));
        session.reset();
    }
    dlssShutdown(dev.Get());
    std::puts("dlssnr: ok");
}
