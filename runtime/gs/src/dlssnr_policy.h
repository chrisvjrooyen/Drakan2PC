// DLSS 5 neural rendering: the decisions that need no GPU (unit tested): option values, which runtime version is
// accepted, why the feature is off, when to give up. The runtime itself is in dlssnr_ngx.cpp.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace gsr::dlssnr {

// Values of the runtime's options. NVIDIA publishes no header for them: the numbers are what the 310.9.16 runtime was
// measured to do (docs/reference/dlss.md).
enum class Style : uint32_t { Standard = 0, Natural = 1, Cinematic = 2 };
enum class Preset : uint32_t { Auto = 0, Main = 1, Fast = 2 };

struct Tuning {
    Preset preset = Preset::Auto;
    Style style = Style::Natural;
    float strength = 1.0f;     // 0 keeps the game's picture, 1 shows the runtime's
    float detail = 1.0f;       // fine surface detail, 0 .. 1
    float tone = 0.0f;         // local contrast, 0 .. 1
    float skin = -1.0f;        // detail of skin, 0 .. 1; negative follows `detail`
    float networkRatio = 0.0f; // size of the network relative to the picture; 0 leaves it to the runtime (1:1)
    bool characterMask = true; // the runtime finds characters itself
    bool operator==(const Tuning&) const = default;
};

inline Tuning sanitized(Tuning t) {
    const auto unit = [](float v, float fallback) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : fallback; };
    if (static_cast<uint32_t>(t.style) > 2)
        t.style = Style::Natural;
    if (static_cast<uint32_t>(t.preset) > 2)
        t.preset = Preset::Auto;
    t.strength = unit(t.strength, 1.0f);
    t.detail = unit(t.detail, 1.0f);
    t.tone = unit(t.tone, 0.0f);
    t.skin = std::isfinite(t.skin) && t.skin >= 0.0f ? std::min(t.skin, 1.0f) : -1.0f;
    t.networkRatio =
        std::isfinite(t.networkRatio) && t.networkRatio > 0.0f ? std::clamp(t.networkRatio, 0.25f, 1.0f) : 0.0f;
    return t;
}

// Options that are part of the created feature; everything else is given again at each evaluation.
constexpr bool needsNewFeature(const Tuning& a, const Tuning& b) {
    return a.preset != b.preset || a.networkRatio != b.networkRatio;
}

struct Size {
    uint32_t width = 0, height = 0;
    bool operator==(const Size&) const = default;
};
// The model's picture at half size: every full pixel is covered, and it never gets smaller than the model was tried
// with.
constexpr Size halfSize(Size full) {
    return {std::max((full.width + 1) / 2, std::min(full.width, 256u)),
            std::max((full.height + 1) / 2, std::min(full.height, 256u))};
}

struct Version {
    uint32_t major = 0, minor = 0, build = 0, revision = 0;
    bool operator==(const Version&) const = default;
};
inline std::string text(const Version& v) {
    return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.build);
}
// The option names are not published and may change with a release, so only the line that was tested is accepted:
// 310.9.16 and later builds of 310.9. Another signed version needs GSR_NR_ANY_VERSION=1.
constexpr bool versionAccepted(const Version& v) {
    return v.major == 310 && v.minor == 9 && v.build >= 16;
}

// What NGX reports about the feature after its own capability query.
struct Capability {
    bool reported = false; // NGX knows the feature at all
    bool available = false;
    bool needsDriver = false;
    uint32_t minDriverMajor = 0, minDriverMinor = 0;
    uint32_t initResult = 0;
};
// Empty: the feature can be used. Otherwise one line for the settings page.
inline std::string unavailableReason(const Capability& c) {
    if (c.reported && c.available)
        return {};
    if (c.needsDriver) {
        std::string s = "DLSS 5 needs a newer NVIDIA driver";
        if (c.minDriverMajor)
            s += " (" + std::to_string(c.minDriverMajor) + "." + (c.minDriverMinor < 10 ? "0" : "") +
                 std::to_string(c.minDriverMinor) + " or later)";
        return s;
    }
    if (!c.reported)
        return "The NVIDIA driver does not offer DLSS 5 neural rendering";
    return "DLSS 5 neural rendering is not supported on this GPU";
}

// A few failed evaluations are retried (the picture stays the plain one); then the feature turns itself off.
class FailureGate {
public:
    static constexpr uint32_t kLimit = 8;
    void succeeded() { failures = 0; }
    // True: give up now.
    bool failed() { return ++failures >= kLimit; }

private:
    uint32_t failures = 0;
};

} // namespace gsr::dlssnr
