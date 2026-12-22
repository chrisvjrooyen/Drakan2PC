// AMD's FSR runtime: refuses files without AMD's signature, and (with the player's SDK download) loads the signed DLLs
// and lists the upscaler versions this PC's GPU can run. Exit code 77: the DLLs are not here or no Direct3D 12 GPU.
#include "fsr_runtime.h"
#include "signed_module.h"
#include "upscalers/include/ffx_upscale.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <cassert>
#include <chrono>
#include <cstdio>

using Microsoft::WRL::ComPtr;

namespace {
double msSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}
} // namespace

int main() {
    using namespace gsr;
    std::string status;
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    assert(!signed_module::load(self, L"Advanced Micro Devices", status)); // this test program is not signed
    assert(status.find("no valid signature") != std::string::npos);
    assert(!signed_module::load(L"C:\\no\\such\\file.dll", L"Advanced Micro Devices", status));
    assert(status.find("cannot be opened") != std::string::npos);

    if (!fsr::present(fsr::Effect::Upscaler, status)) {
        assert(!fsr::load(fsr::Effect::Upscaler, status));
        std::printf("SKIP: %s\n", status.c_str());
        return 77;
    }
    auto start = std::chrono::steady_clock::now();
    const fsr::Api* api = fsr::load(fsr::Effect::Upscaler, status);
    std::printf("upscaler load: %.1f ms %s\n", msSince(start), status.c_str());
    assert(api);
    start = std::chrono::steady_clock::now();
    assert(fsr::load(fsr::Effect::Upscaler, status) == api);
    std::printf("second call: %.3f ms\n", msSince(start));
    // A module signed by AMD is not accepted for another vendor.
    wchar_t dll[MAX_PATH] = {};
    GetModuleFileNameW(GetModuleHandleW(L"amd_fidelityfx_loader_dx12.dll"), dll, MAX_PATH);
    assert(!signed_module::load(dll, L"NVIDIA Corporation", status));
    assert(status.find("signed by someone else") != std::string::npos);

    ComPtr<ID3D12Device> device;
    if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
        std::printf("SKIP: no Direct3D 12 device\n");
        return 77;
    }
    const auto list = fsr::versions(*api, FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, device.Get());
    for (const auto& v : list)
        std::printf("upscaler version %s (id 0x%llx)\n", v.name.c_str(), static_cast<unsigned long long>(v.id));
    assert(!list.empty());
    std::printf("PASS\n");
    return 0;
}
