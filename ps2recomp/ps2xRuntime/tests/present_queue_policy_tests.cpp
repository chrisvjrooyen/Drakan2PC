// When a second finished picture may wait for the display (src/lib/gs/gs_present_queue.h).
#include "../src/lib/gs/gs_present_queue.h"

#include <cassert>

using drakan_pacing::PresentQueue;
using std::chrono::microseconds;
using std::chrono::milliseconds;

namespace {
constexpr microseconds kRefresh{16667};
struct Run {
    PresentQueue queue;
    PresentQueue::Clock::time_point now{std::chrono::hours(1)};
    bool frame(int askMs, int openMs, microseconds refresh = kRefresh) {
        const auto last = now;
        now += milliseconds(openMs);
        return queue.note(last, last + milliseconds(askMs), now, refresh);
    }
};
} // namespace

int main() {
    Run burst; // ready after 3 ms, taken a refresh late: the second one switches, once
    assert(!burst.frame(3, 33) && !burst.frame(3, 16) && !burst.queue.deep());
    assert(burst.frame(3, 33) && burst.queue.deep() && !burst.frame(3, 33));

    Run spread; // two late pictures five seconds apart belong together
    assert(!spread.frame(3, 33));
    for (int k = 0; k < 300; ++k)
        assert(!spread.frame(3, 16));
    assert(spread.frame(3, 33));

    Run rare; // single late pictures far apart are left alone
    for (int i = 0; i < 20; ++i) {
        assert(!rare.frame(3, 33));
        for (int k = 0; k < 700; ++k)
            assert(!rare.frame(3, 16));
    }
    Run slow, paused, unknown, smooth;
    for (int i = 0; i < 50; ++i) {
        assert(!slow.frame(20, 33));                    // the game was late, not the display
        assert(!paused.frame(3, 250));                  // screen off, loading
        assert(!unknown.frame(3, 33, microseconds(0))); // no refresh known
        assert(!smooth.frame(3, 16));
    }
    Run fast; // 144 Hz: a refresh is 6.9 ms
    assert(!fast.frame(1, 14, microseconds(6944)));
    assert(fast.frame(1, 14, microseconds(6944)));
}
