// DLSS 5 neural rendering without a GPU: option values, accepted runtime versions, reasons and the failure limit.
#include "dlssnr_policy.h"

#include <cassert>
#include <cstdio>
#include <limits>

using namespace gsr::dlssnr;

int main() {
    // The defaults are valid and stay what they are.
    assert(sanitized(Tuning{}) == Tuning{});

    // Out-of-range and non-finite values never reach the runtime.
    Tuning t;
    t.strength = 7.0f;
    t.detail = -1.0f;
    t.tone = std::numeric_limits<float>::quiet_NaN();
    t.skin = 3.0f;
    t.style = static_cast<Style>(9);
    t.preset = static_cast<Preset>(3);
    t.networkRatio = 0.01f;
    Tuning s = sanitized(t);
    assert(s.strength == 1.0f && s.detail == 0.0f && s.tone == 0.0f && s.skin == 1.0f);
    assert(s.style == Style::Natural && s.preset == Preset::Auto && s.networkRatio == 0.25f);
    t.strength = std::numeric_limits<float>::infinity();
    t.skin = -0.5f;
    t.networkRatio = -2.0f;
    s = sanitized(t);
    assert(s.strength == 1.0f && s.skin == -1.0f && s.networkRatio == 0.0f);

    // Strength and style are live; preset and network size need a new feature.
    Tuning a, b;
    b.strength = 0.5f;
    b.style = Style::Cinematic;
    assert(!needsNewFeature(a, b));
    b.preset = Preset::Fast;
    assert(needsNewFeature(a, b));
    b = a;
    b.networkRatio = 0.5f;
    assert(needsNewFeature(a, b));

    // Half size: covers odd sizes, stays usable for very small pictures and never exceeds the picture.
    assert((halfSize({2560, 2560}) == Size{1280, 1280}) && (halfSize({1707, 961}) == Size{854, 481}));
    assert((halfSize({300, 200}) == Size{256, 200}));

    // Only the tested line of runtimes.
    assert(versionAccepted({310, 9, 16, 0}) && versionAccepted({310, 9, 17, 1}));
    assert(!versionAccepted({310, 9, 15, 0}) && !versionAccepted({310, 8, 0, 0}) && !versionAccepted({310, 10, 1, 0}));
    assert(!versionAccepted({311, 9, 16, 0}) && !versionAccepted({}));
    assert(text(Version{310, 9, 16, 0}) == "310.9.16");

    // Reasons.
    Capability c;
    assert(unavailableReason(c).find("driver does not offer") != std::string::npos);
    c.reported = true;
    assert(unavailableReason(c).find("not supported on this GPU") != std::string::npos);
    c.needsDriver = true;
    c.minDriverMajor = 615;
    assert(unavailableReason(c).find("615.00 or later") != std::string::npos);
    c.needsDriver = false;
    c.available = true;
    assert(unavailableReason(c).empty());

    // Eight failures in a row, not eight in total.
    FailureGate gate;
    for (int round = 0; round < 3; ++round) {
        for (unsigned i = 1; i < FailureGate::kLimit; ++i)
            assert(!gate.failed());
        gate.succeeded();
    }
    for (unsigned i = 1; i < FailureGate::kLimit; ++i)
        assert(!gate.failed());
    assert(gate.failed());
    std::puts("dlssnr policy: ok");
}
