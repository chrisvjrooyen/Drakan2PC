#include "upscaler_factory.h"
#include "fsr_upscaler.h"

#include <atomic>

namespace gsr {
namespace {
// Both vendors' answers; the status of a vendor that was not asked stays empty.
struct Candidates {
    bool dlss = false, fsr = false;
    std::string dlssStatus, fsrStatus;
};
// A GeForce GTX passes the DLSS probe and is refused by NGX later. Only names the vendor while the mode is off: every
// creation asks NGX again.
std::atomic<bool> g_dlssRefused{false};

Candidates probe(UpscalerVendor wanted, ID3D11Device* dev) {
    Candidates c;
    if (wanted != UpscalerVendor::Fsr)
        c.dlss = dlssAvailable(dev, c.dlssStatus);
    if (wanted != UpscalerVendor::Dlss)
        c.fsr = fsrAvailable(dev, c.fsrStatus);
    return c;
}
std::string join(const std::string& a, const std::string& b) {
    return a.empty() ? b : b.empty() ? a : a + "; " + b;
}
} // namespace

std::unique_ptr<Upscaler> createUpscaler(UpscalerVendor wanted, ID3D11Device* dev, ID3D11DeviceContext* ctx,
                                         const Upscaler::Desc& desc, std::string& status) {
    Candidates c = probe(wanted, dev);
    const UpscalerOrder order = upscalerOrder(wanted, c.dlss, c.fsr);
    for (uint32_t i = 0; i < order.count; ++i) {
        const bool dlss = order.vendors[i] == UpscalerVendor::Dlss;
        std::string& reason = dlss ? c.dlssStatus : c.fsrStatus;
        auto upscaler = dlss ? createDlssUpscaler(dev, ctx, desc, reason) : createFsrUpscaler(dev, ctx, desc, reason);
        if (dlss)
            g_dlssRefused = !upscaler;
        if (upscaler) {
            status = reason;
            return upscaler;
        }
    }
    status = join(c.dlssStatus, c.fsrStatus);
    return nullptr;
}

bool upscalerAvailable(UpscalerVendor wanted, ID3D11Device* dev, std::string& status) {
    const Candidates c = probe(wanted, dev);
    const UpscalerOrder order = upscalerOrder(wanted, c.dlss, c.fsr);
    if (order.count)
        status = order.vendors[0] == UpscalerVendor::Dlss ? c.dlssStatus : c.fsrStatus;
    else
        status = join(c.dlssStatus, c.fsrStatus);
    return order.count != 0;
}

UpscalerVendor firstUpscaler(UpscalerVendor wanted, ID3D11Device* dev) {
    const Candidates c = probe(wanted, dev);
    const UpscalerOrder order = upscalerOrder(wanted, c.dlss && !g_dlssRefused, c.fsr);
    return order.count ? order.vendors[0] : UpscalerVendor::Auto;
}
} // namespace gsr
