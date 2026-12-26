// The Direct3D 11 renderer must not start on the graphics unit inside the processor while the PC has a graphics card
// of its own (src/d3d11_adapter.h). Runs on the PC's real adapters; skips (77) without one.
#include <d3d11.h>
#include <d3d11_3.h>

#include "d3d11_adapter.h"

#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;

int main() {
    const auto adapters = gsr::adaptersByPerformance();
    if (adapters.empty()) {
        std::printf("d3d11 adapter: no hardware adapter, skipped\n");
        return 77;
    }
    int failures = 0;
    bool firstShared = false;
    for (size_t i = 0; i < adapters.size(); ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        adapters[i]->GetDesc1(&desc);
        ComPtr<ID3D11Device> device;
        D3D11_FEATURE_DATA_D3D11_OPTIONS2 options{};
        const HRESULT hr = D3D11CreateDevice(adapters[i].Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                             D3D11_SDK_VERSION, &device, nullptr, nullptr);
        const bool known = SUCCEEDED(hr) && SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2,
                                                                                  &options, sizeof options));
        std::printf("%zu: %ls, device 0x%08lx, %s memory\n", i, desc.Description, static_cast<unsigned long>(hr),
                    !known                              ? "unknown"
                    : options.UnifiedMemoryArchitecture ? "shared"
                                                        : "its own");
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
            std::printf("FAIL: a software adapter is in the list\n");
            ++failures;
        }
        for (size_t j = 0; j < i; ++j) {
            DXGI_ADAPTER_DESC1 other{};
            adapters[j]->GetDesc1(&other);
            if (!std::memcmp(&other.AdapterLuid, &desc.AdapterLuid, sizeof(LUID))) {
                std::printf("FAIL: an adapter is listed twice\n");
                ++failures;
            }
        }
        if (i == 0)
            firstShared = known && options.UnifiedMemoryArchitecture;
        else if (firstShared && known && !options.UnifiedMemoryArchitecture) {
            std::printf("FAIL: the first choice shares the processor's memory although this card has its own\n");
            ++failures;
        }
    }
    std::printf("%s\n", failures ? "d3d11 adapter: FAILED" : "d3d11 adapter: ok");
    return failures ? 1 : 0;
}
