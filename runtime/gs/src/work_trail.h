// What the renderer last gave the graphics card, for the log of a lost device ([gsr-trail] lines).
//
// Direct3D 11 does not say which draw a hung card was busy with. The driver is only a frame or so behind, so the last
// frames' work, in order, is the list of suspects. Always on: draws alike in a row share one entry, a draw costs a few
// compares, nothing is allocated and no query reaches the card. One thread writes; a loss may be found on another one
// while it does, so the entries are atomics and the newest line of such a list can be incomplete. Standard C++ only.
#pragma once
#include "gpu_pass_stats.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace gsr {

class WorkTrail {
public:
    enum class Shader : uint8_t { None, General, Simple, Snow, TerrainRepeat, Other };

    static const char* name(Shader shader) {
        switch (shader) {
            case Shader::None:
                return "no scene draws";
            case Shader::General:
                return "general shader";
            case Shader::Simple:
                return "single-projection shader";
            case Shader::Snow:
                return "single-projection snow shader";
            case Shader::TerrainRepeat:
                return "terrain repeat filter shader";
            case Shader::Other:
                break;
        }
        return "terrain or material shader";
    }

    void beginFrame(uint64_t frame) {
        m_frame = static_cast<uint32_t>(frame);
        m_open = false;
        m_frameStart.store(now(), std::memory_order_relaxed);
    }
    // From here on the work belongs to `pass`. Its own draws (upscaler, window image) are not counted.
    void pass(gpupass::Pass pass) {
        m_pass = pass;
        entry(key(Shader::None, false, false, 0, 0));
    }
    // A scene draw. shaderBlend: the shader blends itself; readsTarget: it samples a render target.
    void draw(Shader shader, bool shaderBlend, bool readsTarget, uint32_t width, uint32_t height) {
        entry(key(shader, shaderBlend, readsTarget, width, height));
        Entry& e = m_ring[(m_count.load(std::memory_order_relaxed) - 1) % kEntries];
        e.draws.store(e.draws.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }
    void vertices(uint32_t count) {
        const uint64_t n = m_count.load(std::memory_order_relaxed);
        if (!n)
            return;
        Entry& e = m_ring[(n - 1) % kEntries];
        e.vertices.store(e.vertices.load(std::memory_order_relaxed) + count, std::memory_order_relaxed);
    }

    // Oldest first: the entries of the last `frames` frames that are still in the ring.
    std::vector<std::string> lines(uint32_t frames = 3) const {
        std::vector<std::string> out;
        const uint64_t end = m_count.load(std::memory_order_acquire);
        if (!end)
            return out;
        const uint32_t newest = m_ring[(end - 1) % kEntries].frame.load(std::memory_order_relaxed);
        for (uint64_t i = end - std::min<uint64_t>(end, kEntries); i < end; ++i) {
            const Entry& e = m_ring[i % kEntries];
            const uint32_t frame = e.frame.load(std::memory_order_relaxed);
            if (newest - frame >= frames)
                continue;
            const uint64_t k = e.key.load(std::memory_order_relaxed);
            const auto shader = static_cast<Shader>(k >> 8 & 0xff);
            char line[224];
            int n = std::snprintf(line, sizeof line, "frame %u %s: %s", frame,
                                  gpupass::name(static_cast<gpupass::Pass>(k & 0xff)), name(shader));
            if (shader != Shader::None)
                std::snprintf(line + n, sizeof line - n, "%s%s, target %ux%u, %u draws, %llu vertices",
                              k >> 16 & 1 ? ", blends in the shader" : "", k >> 17 & 1 ? ", reads a target" : "",
                              unsigned(k >> 32 & 0xffff), unsigned(k >> 48), e.draws.load(std::memory_order_relaxed),
                              static_cast<unsigned long long>(e.vertices.load(std::memory_order_relaxed)));
            out.push_back(line);
        }
        return out;
    }
    // Milliseconds since the newest frame began: about 2000 and more when Windows waited for a hung card.
    double frameAgeMs() const {
        const int64_t start = m_frameStart.load(std::memory_order_relaxed);
        return start ? static_cast<double>(now() - start) / 1000.0 : 0.0;
    }

    static constexpr size_t kEntries = 96;

private:
    struct Entry {
        std::atomic<uint64_t> key{0}, vertices{0};
        std::atomic<uint32_t> frame{0}, draws{0};
    };
    static int64_t now() {
        return std::chrono::duration_cast<std::chrono::microseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }
    uint64_t key(Shader shader, bool shaderBlend, bool readsTarget, uint32_t width, uint32_t height) const {
        return uint64_t(m_pass) | uint64_t(shader) << 8 | uint64_t(shaderBlend) << 16 | uint64_t(readsTarget) << 17 |
               uint64_t(std::min(width, 0xffffu)) << 32 | uint64_t(std::min(height, 0xffffu)) << 48;
    }
    void entry(uint64_t key) {
        if (m_open && key == m_key)
            return;
        m_open = true;
        m_key = key;
        const uint64_t n = m_count.load(std::memory_order_relaxed);
        Entry& e = m_ring[n % kEntries];
        e.key.store(key, std::memory_order_relaxed);
        e.frame.store(m_frame, std::memory_order_relaxed);
        e.draws.store(0, std::memory_order_relaxed);
        e.vertices.store(0, std::memory_order_relaxed);
        m_count.store(n + 1, std::memory_order_release);
    }

    std::array<Entry, kEntries> m_ring;
    std::atomic<uint64_t> m_count{0};
    std::atomic<int64_t> m_frameStart{0};
    uint64_t m_key = 0;
    uint32_t m_frame = 0;
    gpupass::Pass m_pass = gpupass::Pass::Frame;
    bool m_open = false;
};

} // namespace gsr
