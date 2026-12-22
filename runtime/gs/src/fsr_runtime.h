// AMD's FidelityFX runtime: finds, checks and loads the signed DLLs of the FSR SDK (internal; built with GSR_FSR).
// Used by FSR upscaling (fsr_upscaler.cpp) and FSR frame generation.
#pragma once
#include "api/include/ffx_api.h"

#include <cstdint>
#include <string>
#include <vector>

struct ID3D12Device;

namespace gsr::fsr {
enum class Effect { Upscaler, FrameGeneration };

// The loader's five entry points (function pointers; nothing of AMD's is linked). They never throw: AMD's DLLs do when
// the Direct3D 12 device is lost during a call, which arrives here as FFX_API_RETURN_ERROR_RUNTIME_ERROR.
struct Api {
    PfnFfxCreateContext create = nullptr;
    PfnFfxDestroyContext destroy = nullptr;
    PfnFfxConfigure configure = nullptr;
    PfnFfxQuery query = nullptr;
    PfnFfxDispatch dispatch = nullptr;
};

// Loads amd_fidelityfx_loader_dx12.dll and the effect's DLL from the game's folder (or <exe>/fsr, or DRAKAN_FSR_DIR)
// after checking that both carry a valid signature by Advanced Micro Devices. Null with a one-line `status` otherwise.
// The answer is kept for the process; any thread may call it. The first call reads the files to check them.
const Api* load(Effect effect, std::string& status);

// Whether the effect's files are there. Reads no file contents, so a settings page may ask at any time.
bool present(Effect effect, std::string& status);

// The versions the runtime offers on this device for a create description (FFX_API_CREATE_CONTEXT_DESC_TYPE_*), in the
// runtime's order: the first is the one it picks by itself.
struct Version {
    uint64_t id = 0;
    std::string name;
};
std::vector<Version> versions(const Api& api, uint64_t createDescType, ID3D12Device* device);

// The version a created context runs ("4.1.2", "3.1.6"), empty when the runtime does not say.
std::string contextVersion(const Api& api, ffxContext& context);
} // namespace gsr::fsr
