#pragma once
#include "ps2_runtime.h"
#include "drakan_text.h"
#include "drakan_guest_layout.h"
#include "ps2_runtime_macros.h"
#include "drakan_config.h"
#include "drakan_frame_policy.h"
#include "drakan_software_frame_clock.h"
#include "drakan_dlss.h"
#include "drakan_present_clock.h"
#include "drakan_region.h"
#if defined(PS2X_HAVE_GSR)
#include "drakan_intro_movie.h"
#endif
#include "runtime/ee_scheduler.h"
#include "runtime/ps2_readback.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <cctype>

// Keep the guest vblank and elapsed clock
// unchanged; the graphics worker still performs its normal hardware checks.
namespace drakan_frame_rate {
using drakan_region::guestAddress;
inline const uint32_t kDisplayWorker = guestAddress(0x1d78f0u);
inline const uint32_t kDisplayWorkerEnd = kDisplayWorker + 0x140u;
inline const uint32_t kDisplayFlipReturn = kDisplayWorker + 0x114u;
inline const uint32_t kDisplaySleepReturn = kDisplayWorker + 0x134u;
inline const uint32_t kDisplayWait = guestAddress(0x1d8660u);
inline const uint32_t kDisplaySubmit = guestAddress(0x1d86d0u);
inline const uint32_t kDisplayFlip = guestAddress(0x1e0048u);
inline const uint32_t kSleepThread = guestAddress(0x4bc080u);
inline const uint32_t kFlipCount = guestAddress(0x4e8e98u);
inline const uint32_t kWorkerObject = guestAddress(0x4e8ee0u);
inline const uint32_t kEngineContext = guestAddress(drakan_layout::kEngineContextPtr);
inline const uint32_t kWorldDt = guestAddress(drakan_layout::kWorldDt);
inline const uint32_t kTimeScale = guestAddress(0x512db4u);
inline const uint32_t kWalkFlags = guestAddress(0x4fbb34u);
inline const uint32_t kWalkAction = guestAddress(0x2fe198u);
inline const uint32_t kWalkJumpReturn = guestAddress(0x2f90c8u) + 0x3e8u;
inline const uint32_t kJumpStart = guestAddress(0x2f9520u);
inline const uint32_t kVelocity = guestAddress(0x325d30u);
inline const uint32_t kVelocityResume = kVelocity + 0x74u;
inline const uint32_t kJumpVelocityReturn = guestAddress(0x325f30u) + 0x24u;
inline const uint32_t kLayerSpeed = guestAddress(0x450cf0u);
inline const uint32_t kLayerSpeedReturn = guestAddress(0x2fa328u) + 0x1590u;
inline constexpr uint32_t kPlayerMotionFlags = drakan_region::build().frame.playerMotionFlags;
inline const uint32_t kTickTime = guestAddress(0x1c3028u);
inline const uint32_t kTickTimeReturn = guestAddress(0x1433c0u) + 0x28u;
inline const uint32_t kAuditTick = guestAddress(0x143448u);
inline const uint32_t kAuditReturn = guestAddress(0x135c40u) + 0xfcu;
inline const uint32_t kStoreImage = guestAddress(0x1dbfa8u);
inline const uint32_t kFinishPoll = kStoreImage + 0x6c0u;
inline const uint32_t kWindStep = guestAddress(0x141d80u);
inline const uint32_t kRopeUpdate = guestAddress(0x3e3610u);
inline const uint32_t kRopeLength = guestAddress(0x3e4310u);
inline const uint32_t kRopeRestore = guestAddress(0x3e4a00u);
inline const uint32_t kLightingRelease = guestAddress(0x17e478u);
inline const uint32_t kFarLightingReturn = guestAddress(0x189288u) + 0x104u;
inline const uint32_t kSceneObjectVtable = guestAddress(0x51b8b0u);

inline PS2Runtime::RecompiledFunction sleepOriginal = nullptr, timerOriginal = nullptr;
inline bool highRate = false;
inline bool uncapped = false;
inline PS2Runtime::RecompiledFunction waitOriginal = nullptr, flipOriginal = nullptr;
inline uint64_t retryGeneration = 0;
inline uint64_t wakeRequests = 0, completedFlips = 0, retryRequests = 0;
inline uint32_t readWord(const uint8_t* ram, uint32_t address) {
    uint32_t value = 0;
    std::memcpy(&value, ram + address, 4);
    return value;
}
inline bool validWorker(uint8_t* ram, uint32_t object, int thread) {
    return object >= 0x100000u && object <= PS2_RAM_SIZE - 16 && readWord(ram, kWorkerObject) == object &&
           readWord(ram, object + 12) == static_cast<uint32_t>(thread);
}
// DRAKAN_FRAME_AUDIT=4: one `[ft] K <us> <event> <a> <b>` line per step of the display worker hand-shake.
inline bool handshakeTrace() {
    static const bool on = [] {
        const char* v = drakan_cfg::diagnosticValue("DRAKAN_FRAME_AUDIT", "2");
        return v && std::atoi(v) >= 4;
    }();
    return on;
}
inline void traceHandshake(char event, uint32_t a, uint32_t b) {
    if (!handshakeTrace())
        return;
    std::fprintf(stderr, "[ft] K %lld %c %x %x\n",
                 (long long)std::chrono::duration_cast<std::chrono::microseconds>(
                     std::chrono::steady_clock::now().time_since_epoch())
                     .count(),
                 event, a, b);
}
inline void wakePending(uint8_t* ram, PS2Runtime* rt, uint32_t object, int thread) {
    if (!validWorker(ram, object, thread) || readWord(ram, object + 4) != 0) {
        traceHandshake('n', readWord(ram, object + 4), 0);
        return;
    }
    auto* worker = rt->eeScheduler().thread(thread);
    if (handshakeTrace())
        traceHandshake('w', worker ? unsigned(worker->status) : 99u, worker ? unsigned(worker->wait.reason) : 99u);
    // Never accumulate wake credits: a ready/running worker already has work.
    if (worker && worker->entry == kDisplayWorker && worker->status == EeThreadStatus::Waiting &&
        worker->wait.reason == EeWaitReason::Sleep) {
        const uint32_t ready = 4;
        std::memcpy(ram + kFlipCount, &ready, 4);
        rt->eeScheduler().wakeupThread(thread, true);
        ++wakeRequests;
    }
}
inline void waitHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    if (ctx->pc == kDisplayWait) {
        const uint32_t object = GPR_U32(ctx, 4);
        traceHandshake('q', object, GPR_U32(ctx, 31));
        if (object >= 0x100000u && object <= PS2_RAM_SIZE - 16)
            wakePending(ram, rt, object, static_cast<int>(readWord(ram, object + 12)));
    }
    waitOriginal(ram, ctx, rt);
    traceHandshake('r', ctx->pc, 0);
}
// 1d86d0 hands a finished frame to the flip worker (object+4 = 0 under the object's semaphore). The worker only looks
// at it when it is woken: by the main thread's next 1d8660 request (waitHook) or by the guest vblank, which is a host
// timer of 16,667 us. When the main thread then blocks before its next request (on the GS read-back, which waits for
// the present of the frame the worker has not flipped yet), only the vblank breaks the chain and the frame rate locks
// to 60 (the Ruined Village with DLSS quality, 14 November). [video] flip_on_submit = 1 wakes the worker as soon as
// the frame is handed over; the worker still runs its own readiness tests before it flips.
inline bool flipOnSubmit = false;
inline PS2Runtime::RecompiledFunction submitOriginal = nullptr;
inline uint64_t submitWakes = 0;
// DRAKAN_FLIP_ON_SUBMIT_TOGGLE=<seconds> (test): the hook is installed and switches itself on and off every <seconds>,
// starting with the ini value, so both paths can be compared in one run under the same machine load.
inline double flipOnSubmitToggle = 0;
inline bool flipOnSubmitActive() {
    if (flipOnSubmitToggle <= 0)
        return true;
    static const auto start = std::chrono::steady_clock::now();
    static long long lastPhase = -1;
    const auto phase = static_cast<long long>(
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() / flipOnSubmitToggle);
    const bool on = (phase % 2 == 0) == flipOnSubmit;
    if (phase != lastPhase) {
        lastPhase = phase;
        std::fprintf(stderr, "[frame-rate] flip on submit now %s at %lld us\n", on ? "on" : "off",
                     (long long)std::chrono::duration_cast<std::chrono::microseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count());
    }
    return on;
}
inline void submitHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    submitOriginal(ram, ctx, rt);
    if (!flipOnSubmitActive())
        return;
    const uint32_t object = readWord(ram, kWorkerObject);
    if (object < 0x100000u || object > PS2_RAM_SIZE - 16)
        return;
    traceHandshake('u', object, readWord(ram, object + 4));
    // Only once the frame is handed over (a resume inside the semaphore wait leaves object+4 at 1: nothing to do).
    if (readWord(ram, object + 4) == 0) {
        ++submitWakes;
        wakePending(ram, rt, object, static_cast<int>(readWord(ram, object + 12)));
    }
}
inline void flipHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    const bool worker = ctx->pc == kDisplayFlip && GPR_U32(ctx, 31) == kDisplayFlipReturn &&
                        validWorker(ram, GPR_U32(ctx, 16), rt->eeScheduler().currentThreadId());
    if (worker)
        traceHandshake('f', readWord(ram, GPR_U32(ctx, 16) + 4), 0);
    flipOriginal(ram, ctx, rt);
    // This leaf routine has completed every privileged display-register write.
    if (worker && ctx->pc == kDisplayFlipReturn) {
#if defined(PS2X_HAVE_GSR)
        drakan_dlss::commitDisplay(*rt);
#endif
        ++completedFlips;
        static const bool trace = [] {
            const char* v = drakan_cfg::diagnosticValue("DRAKAN_FRAME_AUDIT", "2");
            return v && std::atoi(v) >= 2;
        }();
        if (trace)
            std::fprintf(stderr, "[ft] F %lld\n",
                         (long long)std::chrono::duration_cast<std::chrono::microseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count());
        static auto begin = std::chrono::steady_clock::now();
#if !defined(PS2X_HAVE_GSR)
        std::unique_lock frameLatch(drakan_presentation::g_frameLatchMutex, std::defer_lock);
        if (uncapped) {
            frameLatch.lock();
            // Capture at the original flip, before subsequent guest draws can
            // queue ahead of presentation. Publish only once the image is ready.
            rt->gs().latchHostPresentationFrame();
        }
#endif
        const auto now = std::chrono::steady_clock::now();
        drakan_presentation::g_frameClock.commit(
            std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count());
#if !defined(PS2X_HAVE_GSR)
        if (frameLatch.owns_lock())
            frameLatch.unlock();
#endif
        const double elapsed = std::chrono::duration<double>(now - begin).count();
        if (elapsed >= 2) {
            std::fprintf(stderr,
                         "[frame-uncapped] seconds=%.6f completedFlips=%llu wakes=%llu retries=%llu submitWakes=%llu\n",
                         elapsed, (unsigned long long)completedFlips, (unsigned long long)wakeRequests,
                         (unsigned long long)retryRequests, (unsigned long long)submitWakes);
            begin = now;
            completedFlips = wakeRequests = retryRequests = submitWakes = 0;
        }
    }
}
inline void sleepHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    if ((highRate || uncapped) && ctx->pc == kSleepThread && GPR_U32(ctx, 31) == kDisplaySleepReturn) {
        uint32_t object = 0, thread = 0;
        std::memcpy(&object, ram + kWorkerObject, 4);
        if (object < 0x100000u || object > PS2_RAM_SIZE - 16 || object != GPR_U32(ctx, 16)) {
            sleepOriginal(ram, ctx, rt);
            return;
        }
        std::memcpy(&thread, ram + object + 12, 4);
        if (thread != static_cast<uint32_t>(rt->eeScheduler().currentThreadId())) {
            sleepOriginal(ram, ctx, rt);
            return;
        }
        uint32_t count = 0;
        std::memcpy(&count, ram + kFlipCount, 4);
        // The worker increments before sleeping. Reaching two wake cycles
        // satisfies the original four-count gate on its next iteration.
        traceHandshake('s', count, readWord(ram, object + 4));
        count = cadenceCount(count, highRate);
        std::memcpy(ram + kFlipCount, &count, 4);
        if (uncapped) {
            // Yield to the executor while DMA/VIF readiness is pending. This
            // retry has no wall-clock deadline and is independent of vblank.
            // Native readiness tests and completion flag writes stay intact.
            rt->eeScheduler().cancelWakeup(static_cast<int>(thread));
            const auto generation = ++retryGeneration;
            if (readWord(ram, object + 4) == 0) {
                ++retryRequests;
                rt->eeScheduler().postAfterGuestCycles(65536, [ram, rt, object, thread, generation] {
                    if (generation == retryGeneration)
                        wakePending(ram, rt, object, static_cast<int>(thread));
                });
            }
        }
    }
    sleepOriginal(ram, ctx, rt);
}
inline PS2Runtime::RecompiledFunction velocityOriginal = nullptr;
inline float readFloat(const uint8_t* ram, uint32_t address) {
    float value = 0;
    std::memcpy(&value, ram + address, 4);
    return value;
}
// 325d30 turns a tick's displacement into units per second as
// displacement * min(30, 1 / (engine+2c tick seconds * time scale 512db4)).
// At a faster world cadence the 30 cap under-reports speed by 30 / rate, so
// 2f90c8's running-jump test (player+8 > 1000) failed and jumps went straight
// up. Rescale to the real rate; paused (fixed 30 by 142688) stays native.
inline void velocityHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    // 325da4 resumes after the pause query. Its arguments/return address now live in the guest frame, not a0/a1/ra.
    const bool resumed = ctx->pc == kVelocityResume;
    const uint32_t sp = GPR_U32(ctx, 29);
    if (resumed && sp > PS2_RAM_SIZE - 128) {
        velocityOriginal(ram, ctx, rt);
        return;
    }
    const uint32_t out = GPR_U32(ctx, resumed ? 16 : 4), player = GPR_U32(ctx, resumed ? 17 : 5);
    const uint32_t ra = resumed ? readWord(ram, sp + 96) : GPR_U32(ctx, 31);
    const uint32_t engine = readWord(ram, kEngineContext);
    velocityOriginal(ram, ctx, rt);
    if (ctx->pc != ra || out < 0x100000u || out > PS2_RAM_SIZE - 12 || engine < 0x100000u ||
        engine > PS2_RAM_SIZE - 0x4c8)
        return;
    if (readWord(ram, engine + 0x4c4) & 2u)
        return;
    const float tick = readFloat(ram, engine + 0x2c) * readFloat(ram, kTimeScale);
    if (!(tick > 0.001f)) // also rejects NaN; caps the rate at 1000 Hz
        return;
    const float rate = 1.0f / tick;
    if (rate <= 30.0f)
        return;
    float velocity[3] = {readFloat(ram, out), readFloat(ram, out + 4), readFloat(ram, out + 8)};
    if (ra == kJumpVelocityReturn && player >= 0x100000u && player <= PS2_RAM_SIZE - kPlayerMotionFlags - 4) {
        const uint32_t handle = readWord(ram, player + 0x80);
        if (handle >= 0x100000u && handle <= PS2_RAM_SIZE - 0x54) {
            const uint32_t model = readWord(ram, handle + 0x50);
            if (model >= 0x100000u && model <= PS2_RAM_SIZE - 0x180) {
                float displacement[3], motion[3];
                for (uint32_t i = 0; i < 3; ++i) {
                    displacement[i] = readFloat(ram, handle + 0x14 + 4 * i) - readFloat(ram, model + 0x174 + 4 * i);
                    motion[i] = readFloat(ram, model + 0xc8 + 4 * i);
                }
                restoreGroundSnapMotion(velocity, displacement, motion,
                                        (readWord(ram, player + kPlayerMotionFlags) & 0x400u) != 0);
            }
        }
    }
    const float scale = rate / 30.0f;
    for (uint32_t i = 0; i < 3; ++i) {
        const float v = velocity[i] * scale;
        std::memcpy(ram + out + 4 * i, &v, 4);
    }
}
inline PS2Runtime::RecompiledFunction walkActionOriginal = nullptr, jumpStartOriginal = nullptr;
inline void walkActionHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    const uint32_t player = GPR_U32(ctx, 4);
    if (GPR_U32(ctx, 31) == kWalkJumpReturn && player >= 0x100000u && player <= PS2_RAM_SIZE - 0x50c &&
        useForwardWalkJump(readWord(ram, kWalkFlags), readWord(ram, player + 0xc4), readWord(ram, player + 0x504),
                           readWord(ram, player + 0x508), readFloat(ram, player + 8))) {
        // Discard only the pending vertical dodge, then tail-call the native running jump. No temporary global
        // flag changes or host-side guest-call loop: a scheduler yield resumes in the native jump as usual.
        const uint32_t none = 0xffffffffu;
        std::memcpy(ram + player + 0xc4, &none, 4);
        SET_GPR_U32(ctx, 5, 2u);
        SET_GPR_U32(ctx, 6, 0u);
        ctx->pc = kJumpStart;
        jumpStartOriginal(ram, ctx, rt);
        return;
    }
    walkActionOriginal(ram, ctx, rt);
}
inline PS2Runtime::RecompiledFunction layerSpeedOriginal = nullptr;
// 450cf0(speed, player, layer) sets an animation layer's speed. The in-air update 2fa328 calls it with (0, Rynn, 0)
// at 2fb8b0 when the takeoff animation is within 0.03 s of its end, just before it starts the in-air loop on layer 0
// (directly, or through 3253a0 while an attack plays on layer player+0xaec, ab0 bit 2). A 30 Hz tick (0.033 s) steps
// over that window, so the takeoff animation has already ended (speed 0) and the call changes nothing. At 60 Hz and
// above it lands inside the window, writes speed 0 to every bone record, the attack layer's upper body included, and
// 3253a0 re-applies that speed to the attack layer: Rynn froze in the jump pose after attacking and jumping, until
// the attack ended much later. Skip the call while an attack layer is active, as at 30 Hz.
inline void layerSpeedHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    const uint32_t player = GPR_U32(ctx, 4) & 0x1fffffffu, ra = GPR_U32(ctx, 31);
    if (ra == kLayerSpeedReturn && GPR_U32(ctx, 5) == 0 && ctx->f[12] == 0.0f && player >= 0x100000u &&
        player <= PS2_RAM_SIZE - kPlayerMotionFlags - 4 && (readWord(ram, player + kPlayerMotionFlags) & 2u)) {
        ctx->pc = ra;
        return;
    }
    layerSpeedOriginal(ram, ctx, rt);
}
inline PS2Runtime::RecompiledFunction tickTimeOriginal = nullptr;
inline double tickTimeCarry = 0.0;
// 1c3028(timer, out), called once per engine tick from 1433c0 with out = engine+24: out = clock delta (ms) *
// timer+10 (s per ms) * timer+28 (time scale). See snapTickToRefresh in drakan_frame_policy.h.
inline void tickTimeHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    const uint32_t timer = GPR_U32(ctx, 4), out = GPR_U32(ctx, 5), ra = GPR_U32(ctx, 31);
    tickTimeOriginal(ram, ctx, rt);
    if (ctx->pc != ra || ra != kTickTimeReturn || out < 0x100000u || out > PS2_RAM_SIZE - 4 || timer < 0x100000u ||
        timer > PS2_RAM_SIZE - 0x2c)
        return;
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
    // DRAKAN_INTRO_RENDER: a fixed time step per tick, whatever the clock measured (drakan_intro_movie.h).
    if (const double fixedStep = drakan_intro_movie::renderTickSeconds(); fixedStep > 0.0) {
        const float fixedScale = readFloat(ram, timer + 0x28);
        if (fixedScale > 0.0f) {
            const float fixedGiven = static_cast<float>(fixedStep * fixedScale);
            std::memcpy(ram + out, &fixedGiven, 4);
            return;
        }
    }
#endif
    const double refresh = drakan_present_clock::lockedRefreshSeconds();
    const float scale = readFloat(ram, timer + 0x28);
    if (!(refresh > 0.0) || !(scale > 0.0f)) {
        tickTimeCarry = 0.0;
        return;
    }
    const float measured = readFloat(ram, out);
    const float given = static_cast<float>(snapTickToRefresh(measured / scale, refresh, tickTimeCarry) * scale);
    std::memcpy(ram + out, &given, 4);
    static const bool trace = [] {
        const char* v = drakan_cfg::diagnosticValue("DRAKAN_FRAME_AUDIT", "2");
        return v && std::atoi(v) >= 2;
    }();
    if (trace)
        std::fprintf(stderr, "[ft] S %lld %.4f %.4f\n",
                     (long long)std::chrono::duration_cast<std::chrono::microseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count(),
                     measured * 1000.0f, given * 1000.0f);
}
inline PS2Runtime::RecompiledFunction storeImageOriginal = nullptr;
// 1dbfa8(gs, buffer, ...): the engine's GS store-image routine (transfer set-up with FINISH, FINISH poll at 1dc668,
// VIF1 read with CHCR.DIR=0). Called from 1dda88 for the 32 row probe image the world render reads back. The key
// names what is read (every argument but the destination), for runtime/ps2_readback.h.
inline void storeImageHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    if (ctx->pc == kStoreImage) { // a fresh call, not the resume of a call that yielded
        uint64_t key = 0xcbf29ce484222325ull;
        const uint32_t sp = GPR_U32(ctx, 29);
        const uint32_t words[] = {GPR_U32(ctx, 6),
                                  GPR_U32(ctx, 7),
                                  GPR_U32(ctx, 8),
                                  GPR_U32(ctx, 9),
                                  GPR_U32(ctx, 10),
                                  GPR_U32(ctx, 11),
                                  sp >= 0x100000u && sp <= PS2_RAM_SIZE - 4 ? readWord(ram, sp) : 0u};
        for (const uint32_t word : words)
            key = (key ^ word) * 0x100000001b3ull;
        ps2x_readback::noteCaller(key);
    }
    storeImageOriginal(ram, ctx, rt);
}
inline PS2Runtime::RecompiledFunction windOriginal = nullptr;
// 141d80 (engine wind gusts) eases the direction +40c..414 towards the gust
// target +418..420 by a fixed 25% per update: x' = 0.75 x + 0.25 t. Pre-shift x
// so the native step yields t + (x - t) * 0.75^(dt * 30), the 30 Hz decay.
inline void windHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    const uint32_t engine = GPR_U32(ctx, 4);
    if (engine >= 0x100000u && engine <= PS2_RAM_SIZE - 0x430) {
        const float dt = readFloat(ram, engine + 0x24);
        if (dt > 0.0f && dt < 1.0f / 30.0f) {
            const float keep = std::pow(0.75f, dt * 30.0f) / 0.75f;
            for (uint32_t i = 0; i < 3; ++i) {
                const float x = readFloat(ram, engine + 0x40c + 4 * i), t = readFloat(ram, engine + 0x418 + 4 * i);
                const float v = t + (x - t) * keep;
                std::memcpy(ram + engine + 0x40c + 4 * i, &v, 4);
            }
        }
    }
    windOriginal(ram, ctx, rt);
}
inline PS2Runtime::RecompiledFunction ropeUpdateOriginal = nullptr;
// The rope update 3e3610 in steps of at most the console's tick: ropeTicks (drakan_frame_policy.h).
inline void ropeUpdateHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    const uint32_t rope = GPR_U32(ctx, 4), engine = readWord(ram, kEngineContext), ra = GPR_U32(ctx, 31);
    if (rope < 0x100000u || rope > PS2_RAM_SIZE - 0x28 || engine < 0x100000u || engine > PS2_RAM_SIZE - 0x28) {
        ropeUpdateOriginal(ram, ctx, rt);
        return;
    }
    // rope +4: 1 = swinging; +1c: the carried-object group (bit 0 = bound, u16 at +8 = the rope's own handle ref)
    const float tick = readFloat(ram, engine + 0x24);
    const RopeTicks t = ropeTicks(tick, readWord(ram, rope + 4) == 1, (readWord(ram, rope + 0x24) & 0xffffu) != 0,
                                  (readWord(ram, rope + 0x1c) & 1u) != 0);
    if (t.steps == 1 && t.seconds == tick) {
        ropeUpdateOriginal(ram, ctx, rt);
        return;
    }
    const R5900Context entry = *ctx;
    std::memcpy(ram + engine + 0x24, &t.seconds, 4);
    for (int i = 0; i < t.steps; ++i) {
        if (i)
            *ctx = entry;
        ropeUpdateOriginal(ram, ctx, rt);
        if (ctx->pc != ra) // did not run to its end: no further step on a half-run update
            break;
    }
    std::memcpy(ram + engine + 0x24, &tick, 4);
}
inline PS2Runtime::RecompiledFunction ropeLengthOriginal = nullptr;
// 3e4310(f12 = change, a0 = rope, a1 = move the carried objects): with a1 set it moves each carried object by
// rope +24/+30/+3c (the rope's axis) * +48 (its scale) * change, then the group update 3ab1f8 put them back at their
// bound offsets as soon as the rope swung. Shift the offsets by the same move (ropeCarriedOffsetShift), for every
// entry: whatever a rope links to hangs on it. Grimstone's crank cables carry their Pulley Crank and Release Lever with
// the counterweight Rynn rides; a crank left behind is out of reach after a few turns.
inline void ropeLengthHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    const uint32_t rope = GPR_U32(ctx, 4), carry = GPR_U32(ctx, 5), ra = GPR_U32(ctx, 31);
    const float change = ctx->f[12];
    ropeLengthOriginal(ram, ctx, rt);
    if (!carry || ctx->pc != ra || rope < 0x100000u || rope > PS2_RAM_SIZE - 0x80)
        return;
    const uint32_t entity = readWord(ram, rope), group = rope + 0x1c;
    if (entity < 0x100000u || entity > PS2_RAM_SIZE - 0x50)
        return;
    float r[9];
    for (int k = 0; k < 9; ++k)
        r[k] = readFloat(ram, entity + 0x20 + 4 * k);
    const float scale = readFloat(ram, entity + 0x48) * change;
    const float move[3] = {r[1] * scale, r[4] * scale, r[7] * scale};
    float shift[3];
    if (!(change != 0.0f) || !drakan_frame_rate::ropeCarriedOffsetShift(r, move, shift))
        return;
    const uint32_t entries = readWord(ram, group + 0x48), count = readWord(ram, group + 0x50);
    if (count > 256 || entries < 0x100000u || entries > PS2_RAM_SIZE - count * 0x40)
        return;
    static std::atomic<int> logged{0};
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t entry = entries + i * 0x40;
        for (uint32_t k = 0; k < 3; ++k) {
            const float v = readFloat(ram, entry + 0x10 + 4 * k) + shift[k];
            std::memcpy(ram + entry + 0x10 + 4 * k, &v, 4);
        }
        if (logged.fetch_add(1) < 8)
            std::fprintf(stderr, "[rope] %08x winds its load (entry %u of %u) by %.1f\n", rope, i, count,
                         static_cast<double>(change));
    }
}
inline PS2Runtime::RecompiledFunction ropeRestoreOriginal = nullptr;
// 3e4a00(a0 = rope, ..., a2 = entity) rebuilds a loaded rope's mesh (3e30d0), which also sets the rope's length
// (+7c) to the length of its model: a loaded rope forgot how far it had been wound (every Order of the Flame rope
// came back 8.1 lu long, the length of its mesh). The saved length is still in +7c when it is called: put the mesh
// back to it, as the rope's own start (3e3378) does with the Starting Length (3e4310 with a1 = 0 moves no objects).
inline void ropeRestoreHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    const uint32_t rope = GPR_U32(ctx, 4), ra = GPR_U32(ctx, 31);
    const bool valid = rope >= 0x100000u && rope <= PS2_RAM_SIZE - 0x80;
    const float saved = valid ? readFloat(ram, rope + 0x7c) : 0.0f;
    ropeRestoreOriginal(ram, ctx, rt);
    if (!valid || ctx->pc != ra)
        return;
    const float model = readFloat(ram, rope + 0x7c);
    const bool restore = drakan_frame_rate::restoreRopeLength(saved, model);
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 32)
        std::fprintf(stderr, "[rope] restore %08x: saved length %.1f, model %.1f%s\n", rope, static_cast<double>(saved),
                     static_cast<double>(model), restore ? " -> saved" : "");
    if (!restore)
        return;
    ctx->f[12] = saved - model;
    SET_GPR_U32(ctx, 4, rope);
    SET_GPR_U32(ctx, 5, 0u);
    SET_GPR_U32(ctx, 31, ra);
    // A tail call: 3e4310 returns to our caller itself. If it yields part-way (its model and allocator calls can), the
    // scheduler resumes it there, so pc must stay where it left it.
    ctx->pc = kRopeLength;
    ropeLengthOriginal(ram, ctx, rt);
}
inline void timerHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    // This engine boundary follows timestep completion, including calculations
    // that yield and resume. Do not infer completion from a wrapper return.
    if (ctx->pc != kAuditTick || GPR_U32(ctx, 31) != kAuditReturn) {
        timerOriginal(ram, ctx, rt);
        return;
    }
    static auto start = std::chrono::steady_clock::now();
    static double total = 0, localTotal = 0;
    static unsigned frames = 0, capped = 0;
    float dt = 0;
    std::memcpy(&dt, ram + kWorldDt, 4);
    drakan_presentation::g_frameMetrics.gameDelta(dt);
    static const int audit = [] {
        const char* value = drakan_cfg::diagnosticValue("DRAKAN_FRAME_AUDIT", "2");
        return value ? std::atoi(value) : 0;
    }();
    const bool trace = audit >= 2;
    if (audit == 0) {
        timerOriginal(ram, ctx, rt);
        return;
    }
    if (trace)
        std::fprintf(stderr, "[ft] U %lld %.4f\n",
                     (long long)std::chrono::duration_cast<std::chrono::microseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count(),
                     dt * 1000.0f);
    total += dt;
    localTotal += dt > 0.030f ? 0.030f : dt;
    capped += dt > 0.030f;
    ++frames;
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - start).count();
    if (audit != 0 && seconds >= 2) {
        std::fprintf(stderr,
                     "[frame-time] seconds=%.6f updates=%u dtSum=%.6f dtMean=%.6f localCapProxy=%.6f over30ms=%u\n",
                     seconds, frames, total, total / frames, localTotal, capped);
        total = 0;
        localTotal = 0;
        frames = 0;
        capped = 0;
        start = now;
    }
    timerOriginal(ram, ctx, rt);
}
inline PS2Runtime::RecompiledFunction lightingReleaseOriginal = nullptr;
inline uint64_t keptLighting = 0;
// vtable +11c (17e478): see keepUnrebuildableLighting in drakan_frame_policy.h.
inline void lightingReleaseHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    const uint32_t object = GPR_U32(ctx, 4) & 0x1fffffffu, ra = GPR_U32(ctx, 31);
    if (ctx->pc == kLightingRelease && ra == kFarLightingReturn && object >= 0x100000u &&
        object <= PS2_RAM_SIZE - 0x120) {
        const uint32_t link = readWord(ram, object + 0xa0) & 0x1fffffffu;
        const ObjectLighting lighting{readWord(ram, object), readWord(ram, object + 0x7c),
                                      link >= 0x100000u && link <= PS2_RAM_SIZE - 8 ? readWord(ram, link + 4) : 0,
                                      readWord(ram, object + 0x78)};
        if (keepUnrebuildableLighting(kSceneObjectVtable, lighting)) {
            if (++keptLighting <= 4)
                std::fprintf(stderr, "[frame-rate] kept the lighting of far object %x (nothing could rebuild it)\n",
                             object);
            ctx->pc = ra;
            return;
        }
    }
    lightingReleaseOriginal(ram, ctx, rt);
}
inline void install(PS2Runtime& rt) {
    const bool knownStoreImage = rt.hasFunction(kStoreImage);
    const bool frameQueue = drakan_cfg::getBool("video", "frame_queue", nullptr, false);
    using ReadbackMode = ps2x_readback::Mode;
    // The only per-frame read is the 32 row probe image of a light: its bytes of the frame before cost no wait for the
    // workers (docs/journal/2026-12-27/late-readback.md). PS2X_READBACK=eager waits for the current ones.
    const auto readbackDefault = frameQueue || knownStoreImage ? ReadbackMode::Late : ReadbackMode::Poll;
    ps2x_readback::configuredMode().store(readbackDefault, std::memory_order_relaxed);
    ps2x_readback::configuredFrameQueue().store(frameQueue, std::memory_order_relaxed);
    const char* metricsValue = std::getenv("DRAKAN_FRAME_METRICS");
    const bool metrics = metricsValue && std::atoi(metricsValue) != 0;
    drakan_presentation::g_frameMetrics.enable(metrics);
    drakan_presentation::g_frameClock.reset(false);
    auto rate = drakan_cfg::getString("video", "world_rate", "DRAKAN_WORLD_RATE", nullptr);
    drakan_text::lowerInPlace(rate);
    highRate = rate == "60";
    uncapped = rate == "uncapped";
    if (uncapped && (!rt.hasFunction(kDisplayWorker) || !rt.hasFunction(kSleepThread) ||
                     !rt.hasFunction(kDisplayWait) || !rt.hasFunction(kDisplayFlip))) {
        uncapped = false;
        std::fprintf(stderr, "[frame-rate] required native boundaries unavailable; uncapped disabled\n");
    }
    retryGeneration = 0;
    if (rt.hasFunction(kWalkAction) && rt.hasFunction(kJumpStart)) {
        walkActionOriginal = rt.lookupFunction(kWalkAction);
        jumpStartOriginal = rt.lookupFunction(kJumpStart);
        rt.replaceFunction(kWalkAction, walkActionHook);
    }
    if (rate != "30" && rate != "60" && !uncapped)
        std::fprintf(stderr, "[frame-rate] unsupported world_rate; using original 30 FPS cadence\n");
    if ((highRate || uncapped) && rt.hasFunction(kDisplayWorker) && rt.hasFunction(kSleepThread)) {
        sleepOriginal = rt.lookupFunction(kSleepThread);
        rt.replaceFunction(kSleepThread, sleepHook);
        std::fprintf(stderr, "[frame-rate] %s world cadence; guest clock unchanged\n",
                     uncapped ? "uncapped" : "60 FPS");
    }
    if ((highRate || uncapped) && rt.hasFunction(kVelocity) && rt.hasFunction(kVelocityResume)) {
        velocityOriginal = rt.lookupFunction(kVelocity);
        rt.replaceFunction(kVelocity, velocityHook);
        rt.replaceFunction(kVelocityResume, velocityHook);
    }
    if ((highRate || uncapped) && rt.hasFunction(kLayerSpeed)) {
        layerSpeedOriginal = rt.lookupFunction(kLayerSpeed);
        rt.replaceFunction(kLayerSpeed, layerSpeedHook);
    }
    // Smooth tick time unless DRAKAN_TICK_SNAP=0 (any cadence: snapping only acts while presents are vsync-locked or
    // paced by frame_limit = auto).
    if (drakan_cfg::getBool("video", "tick_snap", "DRAKAN_TICK_SNAP", true) && rt.hasFunction(kTickTime)) {
        tickTimeOriginal = rt.lookupFunction(kTickTime);
        rt.replaceFunction(kTickTime, tickTimeHook);
    }
    if ((highRate || uncapped) && rt.hasFunction(kWindStep)) {
        windOriginal = rt.lookupFunction(kWindStep);
        rt.replaceFunction(kWindStep, windHook);
    }
    if ((highRate || uncapped) && rt.hasFunction(kLightingRelease)) {
        lightingReleaseOriginal = rt.lookupFunction(kLightingRelease);
        rt.replaceFunction(kLightingRelease, lightingReleaseHook);
    }
    if (uncapped && rt.hasFunction(kDisplayWait) && rt.hasFunction(kDisplayFlip)) {
        drakan_presentation::g_frameClock.reset(true);
        waitOriginal = rt.lookupFunction(kDisplayWait);
        rt.replaceFunction(kDisplayWait, waitHook);
        flipOriginal = rt.lookupFunction(kDisplayFlip);
        rt.replaceFunction(kDisplayFlip, flipHook);
        // The frame hand-over and its resume points (after the dirty-region call, the semaphore wait and the signal).
        flipOnSubmit = drakan_cfg::getBool("video", "flip_on_submit", "DRAKAN_FLIP_ON_SUBMIT", false) &&
                       rt.hasFunction(kDisplaySubmit);
        if (const char* toggle = std::getenv("DRAKAN_FLIP_ON_SUBMIT_TOGGLE"))
            flipOnSubmitToggle = rt.hasFunction(kDisplaySubmit) ? std::atof(toggle) : 0.0;
        if (flipOnSubmit || flipOnSubmitToggle > 0) {
            submitOriginal = rt.lookupFunction(kDisplaySubmit);
            for (const uint32_t address :
                 {kDisplaySubmit, kDisplaySubmit + 0x38u, kDisplaySubmit + 0x40u, kDisplaySubmit + 0x50u})
                rt.replaceFunction(address, submitHook);
        }
        std::fprintf(stderr, "[frame-rate] flip on submit %s\n", flipOnSubmit ? "on" : "off");
    }
    // Ropes keep their carried objects on the rope and their swing centred at any tick length
    // (DRAKAN_ROPE_TICK=0: the native update).
    const char* ropeTick = std::getenv("DRAKAN_ROPE_TICK");
    if (rt.hasFunction(kRopeUpdate) && !(ropeTick && *ropeTick == '0')) {
        ropeUpdateOriginal = rt.lookupFunction(kRopeUpdate);
        rt.replaceFunction(kRopeUpdate, ropeUpdateHook);
    }
    // A rope that winds up or pays out takes what it carries along, also while it swings (DRAKAN_ROPE_CARRY=0: native).
    const char* ropeCarry = std::getenv("DRAKAN_ROPE_CARRY");
    if (rt.hasFunction(kRopeLength) && !(ropeCarry && *ropeCarry == '0')) {
        ropeLengthOriginal = rt.lookupFunction(kRopeLength);
        rt.replaceFunction(kRopeLength, ropeLengthHook);
        // A loaded rope keeps the length it was saved with.
        if (rt.hasFunction(kRopeRestore)) {
            ropeRestoreOriginal = rt.lookupFunction(kRopeRestore);
            rt.replaceFunction(kRopeRestore, ropeRestoreHook);
        }
    }
    // GS read-backs that do not stop the frame pipeline (PS2X_READBACK, runtime/ps2_readback.h). The profile supplies
    // the store-image and FINISH poll sites.
    const auto readbackMode = ps2x_readback::mode();
    if (knownStoreImage && readbackMode != ReadbackMode::Poll) {
        if (readbackMode == ReadbackMode::Late) {
            storeImageOriginal = rt.lookupFunction(kStoreImage);
            rt.replaceFunction(kStoreImage, storeImageHook);
        }
        ps2x_readback::setFinishPollPc(kFinishPoll);
        std::fprintf(
            stderr, "[readback] %s%s\n",
            readbackMode == ReadbackMode::Late ? "late: a repeated small read gets the bytes of its previous read"
                                               : "eager: no FINISH poll, blocking read",
            readbackMode == ReadbackMode::Late && ps2x_readback::verify() ? ", verified against the blocking read"
                                                                          : "");
    }
    // PS2X_FRAME_QUEUE: the flip worker (1d78f0) tests the VIF1 / GIF status and the DMA channels before every flip.
    if (ps2x_readback::frameQueue() && rt.hasFunction(kDisplayWorker)) {
        ps2x_readback::setFlipReadyRange(kDisplayWorker, kDisplayWorkerEnd);
        std::fprintf(stderr, "[readback] frame queue: display commits and vertical blanks follow the VU1 work in "
                             "its queue\n");
    }
    const char* audit = drakan_cfg::diagnosticValue("DRAKAN_FRAME_AUDIT", "2");
    if (((audit && std::atoi(audit) != 0) || metrics) && rt.hasFunction(kAuditTick)) {
        timerOriginal = rt.lookupFunction(kAuditTick);
        rt.replaceFunction(kAuditTick, timerHook);
    }
    // Diagnostic only (docs/reference/env-flags.md): DRAKAN_DEBUG_SKIP_FN=<hex>[,<hex>...] makes the listed guest
    // functions return at once, to find out what a function is for and what it costs. It breaks whatever they do.
    if (const char* skip = std::getenv("DRAKAN_DEBUG_SKIP_FN"); skip && *skip) {
        for (const char* at = skip; *at;) {
            char* end = nullptr;
            const uint32_t address = static_cast<uint32_t>(std::strtoul(at, &end, 16));
            if (end == at)
                break;
            if (rt.hasFunction(address)) {
                rt.replaceFunction(address,
                                   [](uint8_t*, R5900Context* ctx, PS2Runtime*) { ctx->pc = GPR_U32(ctx, 31); });
                std::fprintf(stderr, "[debug] guest function %x returns at once (DRAKAN_DEBUG_SKIP_FN)\n", address);
            }
            at = *end == ',' ? end + 1 : end;
        }
    }
}
} // namespace drakan_frame_rate
