#pragma once
// The short ways of the EE's memory bus, and the switch that turns them off for a comparison.
//   1. A guest access to the scratchpad reaches its host block in one step (Ps2ScratchAt, used by the out-of-line half
//      of READ32 / WRITE32 and the others in ps2_runtime_macros.h). The level drawing code keeps its working set
//      there: about 340,000 accesses a frame in Wartok Canyons.
//   2. A DMA chain is gathered without the bookkeeping of a vector per piece (PS2Memory::gatherDmaChain).
// The guest sees the same values and the same order of events either way.
//
// PS2X_BUS_CUTS=0            the former ways.
// PS2X_BUS_CUTS_TOGGLE=<s>   (test) the former ways in every second period of s seconds; logs
//                            "[bus-cuts] now old|new at <us> us".
// PS2X_BUS_CUTS_VERIFY=1     (test) every chain is gathered both ways and compared; logs a count.
#include "runtime/ps2_address.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace ps2x_bus_cuts {
inline double togglePeriod() {
    static const double period = [] {
        const char* text = std::getenv("PS2X_BUS_CUTS_TOGGLE");
        return text ? std::atof(text) : 0.0;
    }();
    return period;
}

inline bool verify() {
    static const bool on = [] {
        const char* text = std::getenv("PS2X_BUS_CUTS_VERIFY");
        return text && text[0] == '1';
    }();
    return on;
}

// True: the former ways. Asked by the EE thread between two guest accesses (once per DMA chain).
inline bool off() {
    static const bool always = [] {
        const char* text = std::getenv("PS2X_BUS_CUTS");
        return text && text[0] == '0';
    }();
    if (always)
        return true;
    const double period = togglePeriod();
    if (period <= 0)
        return false;
    using Clock = std::chrono::steady_clock;
    static const Clock::time_point start = Clock::now();
    const Clock::time_point now = Clock::now();
    const long long phase = static_cast<long long>(std::chrono::duration<double>(now - start).count() / period);
    static std::atomic<long long> logged{-1};
    long long seen = logged.load(std::memory_order_relaxed);
    if (seen != phase && logged.compare_exchange_strong(seen, phase))
        std::fprintf(stderr, "[bus-cuts] now %s at %lld us\n", phase % 2 ? "old" : "new",
                     static_cast<long long>(
                         std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count()));
    return phase % 2 != 0;
}
} // namespace ps2x_bus_cuts

// The scratchpad's host block while its short way is on, null otherwise (no memory yet, PS2X_BUS_CUTS=0,
// PS2X_TERRAIN_BUS_FAST=0, or DRAKAN_SLOW_MEM_STATS=1, which has to see every access). Written by the EE thread.
inline uint8_t* g_ps2ScratchDirect = nullptr;

// Host address of an aligned access of `bytes` (a power of two) at the scratchpad's own guest addresses, else null.
static inline uint8_t* Ps2ScratchAt(uint32_t addr, uint32_t bytes) {
    const uint32_t offset = addr - PS2_SCRATCHPAD_BASE;
    if (offset >= PS2_SCRATCHPAD_SIZE || (addr & (bytes - 1)) != 0)
        return nullptr;
    uint8_t* const block = g_ps2ScratchDirect;
    return block ? block + offset : nullptr;
}

// Offset in main RAM of `bytes` bytes at `addr` when they lie in it as one piece and the address reaches it without
// the TLB (physical, uncached mirror, KSEG0, KSEG1); kPs2NotDirectRam for everything else (scratchpad, I/O, KSEG2/3,
// a block that runs past the end). The same offset PS2Memory::translateAddress gives.
static constexpr uint32_t kPs2NotDirectRam = 0xFFFFFFFFu;
static inline constexpr uint32_t Ps2DirectRamOffset(uint32_t addr, uint32_t bytes) {
    const uint32_t offset = addr & 0x1FFFFFFFu;
    const bool direct = addr < 0x40000000u || (addr - PS2_KSEG0_BASE) < 0x40000000u;
    return direct && bytes <= PS2_RAM_SIZE && offset <= PS2_RAM_SIZE - bytes ? offset : kPs2NotDirectRam;
}
