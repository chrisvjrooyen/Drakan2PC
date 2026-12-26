// Which graphics card the Direct3D 11 renderer starts on.
//
// A device made without an adapter gets DXGI's adapter 0, the one that drives the desktop: on a laptop with two
// graphics units that is the slow one inside the processor. Windows' own high performance order is used instead. The
// player's choice for the game in Windows (Settings > Display > Graphics) still comes first in that order.
#pragma once
#include <windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <vector>

namespace gsr {

// The hardware adapters, best first. Empty when Windows cannot order them (before Windows 10 1803) or has none.
inline std::vector<Microsoft::WRL::ComPtr<IDXGIAdapter1>> adaptersByPerformance() {
    std::vector<Microsoft::WRL::ComPtr<IDXGIAdapter1>> found;
    Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return found;
    for (UINT i = 0;; ++i) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(
                factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter))))
            return found;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            found.push_back(adapter);
    }
}

} // namespace gsr
