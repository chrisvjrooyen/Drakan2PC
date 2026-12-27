#pragma once
// GS local-to-host reads ("store image") without stopping the frame pipeline.
//
// A game reads pixels back from the GS in three steps: it sends the transfer set-up with a FINISH register write,
// polls CSR.FINISH until the GS has drawn everything queued so far, then starts a VIF1 DMA with CHCR.DIR=0 that
// carries the pixels to memory. Here the VU1 worker and the GS worker run behind the EE thread, so both waits stop
// the EE until the two workers have finished the frame: the three threads run one after another instead of side by
// side (docs/journal/2026-11-12/perf-round2.md).
//
// PS2X_READBACK selects how such a read is served:
//   poll   the guest's own FINISH poll, then a blocking read (the behaviour up to 2026-11-12)
//   eager  the FINISH poll of a known store-image routine succeeds at once; the read itself still waits for the
//          workers, so the bytes are exactly the same and only the spinning poll is gone
//   late   as eager, and a read whose caller and size were seen before is answered with the bytes of that caller's
//          previous read; the current pixels are fetched by a task queued behind the frame's draws and become the
//          answer to the next read. The guest sees such data one read late.
// PS2X_READBACK_VERIFY=1 (with late): every read is also done the blocking way; reads whose late answer would have
// differed are counted (the `[readback]` line at exit and `rb_diff/s` in the PS2X_PERF line) and the exact bytes are
// served.
//
// The game side names the routine: setFinishPollPc (guest pc of the routine's first CSR read) and noteCaller (a key
// for the next read, taken from the routine's arguments). Without them every read is served the poll way.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace ps2x_readback {
enum class Mode { Poll, Eager, Late };

// The PAL port configures Late at startup for its known store-image routine; the frame queue is a separate choice
// (drakan.ini [video] frame_queue) and implies Late. The two environment overrides take precedence independently.
inline std::atomic<Mode>& configuredMode() {
    static std::atomic<Mode> value{Mode::Poll};
    return value;
}

inline std::atomic<bool>& configuredFrameQueue() {
    static std::atomic<bool> value{false};
    return value;
}

inline Mode mode() {
    static const int fromEnvironment = [] {
        const char* text = std::getenv("PS2X_READBACK");
        if (!text)
            return -1;
        if (std::strcmp(text, "eager") == 0)
            return static_cast<int>(Mode::Eager);
        if (std::strcmp(text, "late") == 0)
            return static_cast<int>(Mode::Late);
        return static_cast<int>(Mode::Poll);
    }();
    if (fromEnvironment >= 0)
        return static_cast<Mode>(fromEnvironment);
    return configuredMode().load(std::memory_order_relaxed);
}

inline bool verify() {
    static const bool value = [] {
        const char* text = std::getenv("PS2X_READBACK_VERIFY");
        return text && text[0] == '1';
    }();
    return value;
}

// PS2X_FRAME_QUEUE=1: the display commit of a flip and the vertical blank are queued behind the VU1 worker's pending
// work (render tasks, runtime/ps2_render_queue.h) with the display registers of that moment, instead of the EE thread
// waiting until the worker has fed everything kicked before them. The order in the renderer's queue is the same; the
// EE no longer stops once per frame and per vertical blank. Needs the render queue (DRAKAN_RENDER_QUEUE, on by
// default).
//
// PS2X_FRAME_QUEUE_TOGGLE=<s> (test): on in the first and off in every second period of s seconds, for a comparison
// inside one run; logs "[readback] frame queue now on|off at <us> us". The read-back mode does not change with it.
// Every use decides for one event on the EE thread, so a switch between two events is safe.
inline bool frameQueueTogglePhaseOn(double period) {
    using Clock = std::chrono::steady_clock;
    static const Clock::time_point start = Clock::now();
    const Clock::time_point now = Clock::now();
    const long long phase = static_cast<long long>(std::chrono::duration<double>(now - start).count() / period);
    static std::atomic<long long> logged{-1};
    long long seen = logged.load(std::memory_order_relaxed);
    if (seen != phase && logged.compare_exchange_strong(seen, phase))
        std::fprintf(stderr, "[readback] frame queue now %s at %lld us\n", phase % 2 ? "off" : "on",
                     static_cast<long long>(
                         std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count()));
    return phase % 2 == 0;
}

inline bool frameQueue() {
    static const double toggle = [] {
        const char* text = std::getenv("PS2X_FRAME_QUEUE_TOGGLE");
        return text ? std::atof(text) : 0.0;
    }();
    if (toggle > 0)
        return frameQueueTogglePhaseOn(toggle);
    static const int fromEnvironment = [] {
        const char* text = std::getenv("PS2X_FRAME_QUEUE");
        return text ? (text[0] == '1' ? 1 : 0) : -1;
    }();
    if (fromEnvironment >= 0)
        return fromEnvironment == 1;
    return configuredFrameQueue().load(std::memory_order_relaxed);
}

// How many flipped frames may be unfinished when the game goes on after a flip with the frame queue: this one and the
// one before it. PS2X_FRAME_QUEUE_AHEAD=<n> (test) overrides it; 0 = no bound here, only the VU1 worker's queue.
inline uint32_t framesAhead() {
    static const uint32_t frames = [] {
        const char* text = std::getenv("PS2X_FRAME_QUEUE_AHEAD");
        return text ? static_cast<uint32_t>(std::strtoul(text, nullptr, 10)) : 2u;
    }();
    return frames;
}

// With the frame queue the game side also names the routine that decides whether a flip may happen
// (setFlipReadyRange): its reads of the VIF1 / GIF status registers ask "has everything I kicked been taken?". The
// flip is queued behind that work anyway, so while the VU1 worker still has work such a read gets the value the
// register had the last time the worker was idle, instead of waiting for the worker (PS2Runtime::Load32).

constexpr uint32_t kMaxLateBytes = 16384; // a 64x64 CT32 rectangle; larger reads (screen grabs) always wait

struct State {
    std::atomic<uint32_t> finishPollPc{0};
    std::atomic<uint32_t> flipReadyLow{0}, flipReadyHigh{0}; // guest pc range of the flip routine's readiness test
    std::atomic<uint64_t> flipReadyAnswered{0};              // VIF / GIF register reads answered without waiting
    std::atomic<uint64_t> callerKey{0}; // key of the store-image call in progress on the EE thread, 0 = unknown
    // counters (PS2X_PERF line, exit line)
    std::atomic<uint64_t> finishPolls{0}; // CSR reads that found FINISH clear
    std::atomic<uint64_t> eagerFinish{0}; // polls answered at once
    std::atomic<uint64_t> reads{0}, readBytes{0}, waitNs{0};
    std::atomic<uint64_t> lateServed{0}, lateMissed{0};
    std::atomic<uint64_t> verified{0}, verifyDifferent{0};

    std::mutex lock;
    std::unordered_map<uint64_t, std::vector<uint8_t>> previous; // caller key -> bytes of its last completed read

    bool lookup(uint64_t key, uint32_t bytes, uint8_t* out) {
        std::lock_guard<std::mutex> guard(lock);
        const auto found = previous.find(key);
        if (found == previous.end() || found->second.size() != bytes)
            return false;
        std::memcpy(out, found->second.data(), bytes);
        return true;
    }
    void store(uint64_t key, const uint8_t* data, uint32_t bytes) {
        std::lock_guard<std::mutex> guard(lock);
        if (previous.size() >= 64 && previous.find(key) == previous.end())
            previous.clear(); // callers are a handful; a runaway key set must not grow without bound
        previous[key].assign(data, data + bytes);
    }
};

inline State& state() {
    static State value;
    return value;
}

inline void setFinishPollPc(uint32_t pc) {
    state().finishPollPc.store(pc, std::memory_order_relaxed);
}
inline void setFlipReadyRange(uint32_t low, uint32_t high) {
    state().flipReadyLow.store(low, std::memory_order_relaxed);
    state().flipReadyHigh.store(high, std::memory_order_relaxed);
}
// True when a status register read at this guest pc belongs to the flip routine's readiness test and the frame queue
// is on.
inline bool flipReadyRead(uint32_t pc) {
    if (!frameQueue())
        return false;
    State& s = state();
    const uint32_t high = s.flipReadyHigh.load(std::memory_order_relaxed);
    return high && pc >= s.flipReadyLow.load(std::memory_order_relaxed) && pc < high;
}
// The store-image routine was entered with these arguments (anything that identifies what is read, not where to).
inline void noteCaller(uint64_t key) {
    state().callerKey.store(key ? key : 1, std::memory_order_relaxed);
}
// True when a CSR read at this guest pc is the FINISH poll of the known routine and may be answered at once.
inline bool eagerFinish(uint32_t pc) {
    if (mode() == Mode::Poll)
        return false;
    State& s = state();
    const uint32_t poll = s.finishPollPc.load(std::memory_order_relaxed);
    if (!poll || pc != poll)
        return false;
    s.eagerFinish.fetch_add(1, std::memory_order_relaxed);
    return true;
}
} // namespace ps2x_readback
