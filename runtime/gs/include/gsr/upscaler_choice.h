// Which vendor's temporal upscaler runs: `[video] upscaler` = auto | dlss | fsr. The rules are pure functions (tested
// in runtime/gs/tests/test_upscaler_choice.cpp); src/upscaler_factory.h applies them.
#pragma once
#include <array>
#include <cstdint>
#include <string_view>

namespace gsr {
enum class UpscalerVendor : uint32_t { Auto = 0, Dlss = 1, Fsr = 2 };

constexpr UpscalerVendor upscalerVendorFromIndex(uint32_t index) {
    return index <= 2 ? static_cast<UpscalerVendor>(index) : UpscalerVendor::Auto;
}

// "auto", "dlss", "fsr" in any case. An unknown word is auto: the game then still picks what the PC can run.
constexpr UpscalerVendor parseUpscalerVendor(std::string_view text) {
    auto is = [text](std::string_view word) {
        if (text.size() != word.size())
            return false;
        for (size_t i = 0; i < word.size(); ++i) {
            const char c = text[i] >= 'A' && text[i] <= 'Z' ? static_cast<char>(text[i] - 'A' + 'a') : text[i];
            if (c != word[i])
                return false;
        }
        return true;
    };
    return is("dlss") ? UpscalerVendor::Dlss : is("fsr") ? UpscalerVendor::Fsr : UpscalerVendor::Auto;
}
constexpr const char* upscalerVendorKey(UpscalerVendor vendor) {
    return vendor == UpscalerVendor::Dlss ? "dlss" : vendor == UpscalerVendor::Fsr ? "fsr" : "auto";
}

// The vendors to try, in order. A named vendor is never replaced by another one: the player asked for that picture, so
// an unsupported choice is reported instead. Auto tries DLSS first, and only where its module says it can run.
struct UpscalerOrder {
    std::array<UpscalerVendor, 2> vendors{};
    uint32_t count = 0;
};
constexpr UpscalerOrder upscalerOrder(UpscalerVendor wanted, bool dlssCandidate, bool fsrCandidate) {
    UpscalerOrder order;
    if (dlssCandidate && wanted != UpscalerVendor::Fsr)
        order.vendors[order.count++] = UpscalerVendor::Dlss;
    if (fsrCandidate && wanted != UpscalerVendor::Dlss)
        order.vendors[order.count++] = UpscalerVendor::Fsr;
    return order;
}
} // namespace gsr
