#pragma once
#include <chrono>

// Decides when a second finished picture may wait for the display (docs/journal/2026-12-27/present-queue.md).
//
// With one picture in the queue the swap chain has no slack: on some systems, laptops that hand the pictures of one
// graphics unit to another above all, the display takes a finished picture a refresh late in bursts of several seconds.
// A second waiting picture hides that, but can make the controls answer up to one refresh later, so it is used only
// after the display was seen to be late with pictures that were ready.
namespace drakan_pacing {
class PresentQueue {
public:
    using Clock = std::chrono::steady_clock;

    // One wait for a free image: `lastPresent` = the previous present returned, `asked` = a finished picture was there
    // and the wait began, `opened` = it ended. True once, when the second picture should be allowed from now on.
    bool note(Clock::time_point lastPresent, Clock::time_point asked, Clock::time_point opened,
              std::chrono::nanoseconds refresh) {
        if (m_deep || refresh.count() <= 0 || asked < lastPresent)
            return false;
        // In time: asked before the refresh the picture belonged to. Late: the image came free after that refresh.
        // More than three refreshes is a pause (loading, a hidden window), not this fault.
        const bool inTime = asked - lastPresent < refresh * 9 / 10;
        const auto open = opened - lastPresent;
        if (!inTime || open < refresh * 3 / 2 || open > refresh * 3)
            return false;
        if (!m_late || opened - m_first > kWindow) {
            m_first = opened;
            m_late = 0;
        }
        m_deep = ++m_late >= kLate;
        return m_deep;
    }
    bool deep() const { return m_deep; }

private:
    static constexpr int kLate = 2;
    static constexpr std::chrono::seconds kWindow{10};
    Clock::time_point m_first{};
    int m_late = 0;
    bool m_deep = false;
};
} // namespace drakan_pacing
