// Which of several connected controllers plays, the same on every platform. The current one stays until it is idle and
// another is used; a button press also beats a stick.
#pragma once
#include "input/FrameInput.h"
#include <cstddef>
#include <vector>

namespace drakan_input {

struct PadCandidate {
    unsigned source = 0; // the host's number for the pad, never 0
    GamepadState state;  // sticks with the dead zone applied, so a resting one is 0
};

// The index into `pads` (not empty). `current` is the source chosen last time, 0 for none.
inline size_t choosePad(const std::vector<PadCandidate>& pads, unsigned current) {
    const auto inUse = [](const GamepadState& g) { return g.buttons || g.lx || g.ly || g.rx || g.ry; };
    const auto first = [&](auto&& wanted) {
        size_t i = 0;
        while (i < pads.size() && !wanted(pads[i]))
            ++i;
        return i;
    };
    const size_t own = first([&](const PadCandidate& p) { return p.source == current; });
    if (own == pads.size() || !inUse(pads[own].state)) {
        const size_t active = first([&](const PadCandidate& p) { return inUse(p.state); });
        return active != pads.size() ? active : own != pads.size() ? own : 0;
    }
    if (!pads[own].state.buttons)
        if (const size_t pressed = first([](const PadCandidate& p) { return p.state.buttons != 0; });
            pressed != pads.size())
            return pressed;
    return own;
}

} // namespace drakan_input
