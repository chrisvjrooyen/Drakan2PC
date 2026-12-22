// Which vendor upscales for each setting and PC (gsr/upscaler_choice.h).
#include "gsr/upscaler_choice.h"

#include <cassert>
#include <cstdio>

using namespace gsr;

namespace {
// The order as text: "d" DLSS, "f" FSR.
const char* order(UpscalerVendor wanted, bool dlss, bool fsr) {
    const UpscalerOrder o = upscalerOrder(wanted, dlss, fsr);
    if (o.count == 2)
        return o.vendors[0] == UpscalerVendor::Dlss && o.vendors[1] == UpscalerVendor::Fsr ? "df" : "wrong";
    if (o.count == 1)
        return o.vendors[0] == UpscalerVendor::Dlss ? "d" : "f";
    return "";
}
bool is(const char* a, const char* b) {
    return std::string_view(a) == b;
}
} // namespace

int main() {
    assert(parseUpscalerVendor("auto") == UpscalerVendor::Auto);
    assert(parseUpscalerVendor("DLSS") == UpscalerVendor::Dlss);
    assert(parseUpscalerVendor("Fsr") == UpscalerVendor::Fsr);
    assert(parseUpscalerVendor("") == UpscalerVendor::Auto && parseUpscalerVendor("xess") == UpscalerVendor::Auto);
    assert(parseUpscalerVendor("fsr2") == UpscalerVendor::Auto);
    for (UpscalerVendor v : {UpscalerVendor::Auto, UpscalerVendor::Dlss, UpscalerVendor::Fsr}) {
        assert(parseUpscalerVendor(upscalerVendorKey(v)) == v);
        assert(upscalerVendorFromIndex(static_cast<uint32_t>(v)) == v);
        assert(is(order(v, false, false), "")); // nothing can run: off with a reason
    }
    assert(upscalerVendorFromIndex(7) == UpscalerVendor::Auto);

    // An RTX card with both: DLSS, and FSR when NGX then refuses the feature (a GTX card is a DLSS candidate too).
    assert(is(order(UpscalerVendor::Auto, true, true), "df"));
    assert(is(order(UpscalerVendor::Auto, true, false), "d"));
    // An AMD or Intel GPU, or a build without DLSS.
    assert(is(order(UpscalerVendor::Auto, false, true), "f"));
    // A named vendor is never replaced.
    assert(is(order(UpscalerVendor::Dlss, true, true), "d"));
    assert(is(order(UpscalerVendor::Dlss, false, true), ""));
    assert(is(order(UpscalerVendor::Fsr, true, true), "f"));
    assert(is(order(UpscalerVendor::Fsr, true, false), ""));
    std::puts("upscaler choice: PASS");
    return 0;
}
