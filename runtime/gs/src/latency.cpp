// See gsr/latency.h.
#include "gsr/latency.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <shared_mutex>

namespace gsr::latency {
namespace {
constexpr uint64_t kMostQueued = 16; // far more than the frame queue between the two threads holds
std::atomic<bool> g_attached{false};
std::shared_mutex g_sinkMutex; // shared: inside a sink call; exclusive: attach / detach
Sink g_sink;
std::atomic<uint64_t> g_generated{0};
std::atomic<uint64_t> g_rendered{0};
std::atomic<uint64_t> g_simulated{0}; // written by the simulation thread: frames handed over
uint64_t g_worldFrame = 0;            // renderer thread: frame whose RenderStart was sent
uint64_t g_simulationOpen = 0;        // simulation thread: frame whose SimulationStart was sent

void send(uint64_t frame, Marker marker) {
    std::shared_lock lock(g_sinkMutex);
    if (g_sink.marker)
        g_sink.marker(frame, marker);
}
// Test: GSR_FRAME_TIMES=<file> gets a line per frame of the game, "milliseconds, generated frames so far".
void noteFrameTime() {
    static std::FILE* const file = [] {
        const char* path = std::getenv("GSR_FRAME_TIMES");
        return path ? std::fopen(path, "w") : nullptr;
    }();
    if (!file)
        return;
    static const auto start = std::chrono::steady_clock::now();
    static double flushed = 0;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::fprintf(file, "%.3f,%llu\n", ms, static_cast<unsigned long long>(g_generated.load(std::memory_order_relaxed)));
    if (ms - flushed > 1000) {
        flushed = ms;
        std::fflush(file);
    }
}
bool attached() {
    return g_attached.load(std::memory_order_acquire);
}
} // namespace

void simulationDone() {
    const uint64_t frame = g_simulated.fetch_add(1, std::memory_order_relaxed) + 1;
    if (!attached())
        return;
    if (g_simulationOpen != frame) // attached in the middle of this frame
        send(frame, Marker::SimulationStart);
    send(frame, Marker::SimulationEnd);
}

void simulationNext() {
    if (!attached())
        return;
    const uint64_t frame = g_simulated.load(std::memory_order_relaxed) + 1;
    {
        std::shared_lock lock(g_sinkMutex);
        if (g_sink.sleep)
            g_sink.sleep(frame);
    }
    g_simulationOpen = frame;
    send(frame, Marker::SimulationStart);
}

void worldStarted() {
    if (!attached())
        return;
    const uint64_t frame = g_rendered.load(std::memory_order_relaxed) + 1;
    if (g_worldFrame == frame)
        return;
    g_worldFrame = frame;
    send(frame, Marker::RenderStart);
}

uint64_t frameRendered() {
    uint64_t frame = g_rendered.load(std::memory_order_relaxed) + 1;
    // Frames that were queued when a renderer was replaced never arrive here: take the count up again.
    if (const uint64_t simulated = g_simulated.load(std::memory_order_relaxed); frame + kMostQueued < simulated)
        frame = simulated;
    g_rendered.store(frame, std::memory_order_relaxed);
    noteFrameTime();
    if (attached()) {
        if (g_worldFrame != frame)
            send(frame, Marker::RenderStart);
        send(frame, Marker::RenderEnd);
    }
    return frame;
}

uint64_t lastRendered() {
    return g_rendered.load(std::memory_order_relaxed);
}

uint64_t generatedFrames() {
    return g_generated.load(std::memory_order_relaxed);
}
void addGenerated(uint32_t frames) {
    g_generated.fetch_add(frames, std::memory_order_relaxed);
}

void attach(const Sink& sink) {
    std::unique_lock lock(g_sinkMutex);
    g_sink = sink;
    g_attached.store(sink.marker || sink.sleep, std::memory_order_release);
}
void detach() {
    g_attached.store(false, std::memory_order_release);
    std::unique_lock lock(g_sinkMutex);
    g_sink = {};
}

} // namespace gsr::latency
