// The only way the renderer creates a temporal upscaler: applies gsr/upscaler_choice.h to the modules in this build.
#pragma once
#include "gsr/upscaler_choice.h"
#include "temporal.h"

namespace gsr {
// Creates the first upscaler of upscalerOrder that this PC can run. Null with the reason in `status`: for auto the
// reasons of both vendors.
std::unique_ptr<Upscaler> createUpscaler(UpscalerVendor wanted, ID3D11Device* dev, ID3D11DeviceContext* ctx,
                                         const Upscaler::Desc& desc, std::string& status);
// Cheap probe of the same choice (adapter and files); no feature is created.
bool upscalerAvailable(UpscalerVendor wanted, ID3D11Device* dev, std::string& status);
// The vendor that would be tried first, Auto when none can run.
UpscalerVendor firstUpscaler(UpscalerVendor wanted, ID3D11Device* dev);
} // namespace gsr
