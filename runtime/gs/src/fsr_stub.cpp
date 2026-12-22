// Built when the FSR module is off (GSR_FSR=OFF, or no SDK found).
#include "fsr_upscaler.h"

namespace gsr {
bool fsrAvailable(ID3D11Device*, std::string& status) {
    status = "FSR support not compiled in (GSR_FSR=OFF or SDK missing)";
    return false;
}
std::unique_ptr<Upscaler> createFsrUpscaler(ID3D11Device*, ID3D11DeviceContext*, const Upscaler::Desc&,
                                            std::string& status) {
    status = "FSR support not compiled in";
    return nullptr;
}
} // namespace gsr
