// AMD FSR upscaling (FidelityFX API on Direct3D 12, any vendor's GPU). Built with GSR_FSR, else fsr_stub.cpp.
#pragma once
#include "temporal.h"

namespace gsr {
struct FsrOptions {
    bool computeQueue = false; // the D3D12 work runs on a compute queue instead of a direct one
    bool worker = false;       // recording and submission run on their own thread
    bool autoExposure = false; // the game's colour is display referred: exposure stays 1
    bool gammaColor = true;    // tell the runtime that the colour is sRGB encoded
    bool debugChecks = false;  // the runtime's own checks of the inputs, printed to stderr
};
FsrOptions fsrOptions(); // the defaults with the DRAKAN_FSR_* switches applied

// Files and Direct3D 12 support of the adapter. Nothing is loaded from AMD's DLLs.
bool fsrAvailable(ID3D11Device* dev, std::string& status);
std::unique_ptr<Upscaler> createFsrUpscaler(ID3D11Device* dev, ID3D11DeviceContext* ctx, const Upscaler::Desc& desc,
                                            std::string& status);
std::unique_ptr<Upscaler> createFsrUpscaler(ID3D11Device* dev, ID3D11DeviceContext* ctx, const Upscaler::Desc& desc,
                                            std::string& status, const FsrOptions& options);
} // namespace gsr
