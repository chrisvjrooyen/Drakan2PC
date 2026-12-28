// Parses the environment into RuntimeFlags. See runtime_flags.h for the per-flag documentation.
#include "runtime_flags.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <gsr/gsr.h>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace gsr {
namespace {

const char* env(const char* name) {
    return std::getenv(name);
}
bool present(const char* name) {
    return env(name) != nullptr;
}
// "not-"0"": set, and not exactly "0"
bool setAndNotZero(const char* name) {
    const char* v = env(name);
    return v && std::strcmp(v, "0");
}
// unset or not-"0"
bool unsetOrNotZero(const char* name) {
    const char* v = env(name);
    return !v || std::strcmp(v, "0");
}
// first-char != '0', unset counts as on
bool firstCharNotZeroDefaultOn(const char* name) {
    const char* v = env(name);
    return !(v && v[0] == '0');
}
std::optional<std::string> optString(const char* name) {
    const char* v = env(name);
    return v ? std::optional<std::string>(v) : std::nullopt;
}
bool iequals(const char* a, const char* b) {
    for (; *a && *b; ++a, ++b)
        if (std::tolower((unsigned char)*a) != std::tolower((unsigned char)*b))
            return false;
    return *a == *b;
}

RuntimeFlags parse() {
    RuntimeFlags f;

    // modern water / ray tracing
    f.modernWater = setAndNotZero("GSR_MODERN_WATER");
    f.vertexSurfaceStream = setAndNotZero("GSR_VERTEX_SURFACE");
    if (const char* v = env("GSR_VERTEX_SURFACE")) {
        f.vertexSurfaceLate = std::strcmp(v, "late") == 0;
        f.vertexSurfaceGpu = std::strcmp(v, "gpu") == 0;
    }
    f.surfaceGpuVerify = present("GSR_SURFACE_GPU_VERIFY");
    f.vertexSurfaceVerify = present("GSR_VERTEX_SURFACE_VERIFY");
    f.surfaceStreamFused = unsetOrNotZero("GSR_SURFACE_SO_FUSED");
    f.surfaceGpuFastDivide = setAndNotZero("GSR_SURFACE_GPU_FAST_DIV");
    f.rayReflections = setAndNotZero("GSR_RAY_REFLECTIONS");
    f.rayShadows = setAndNotZero("GSR_RAY_SHADOWS");
    f.rayGlobalIllumination = setAndNotZero("GSR_RAY_GI");
    f.rayGpuTiming = present("GSR_RAY_GPU_TIMING");
    f.rayHalfShadows = firstCharNotZeroDefaultOn("GSR_RAY_HALF_SHADOWS");
    f.upscaleBeyondTarget = setAndNotZero("GSR_UPSCALE_BEYOND_TARGET");
    f.upscaleDirectCompose = firstCharNotZeroDefaultOn("GSR_UPSCALE_DIRECT_COMPOSE");
    f.rayUpscalingHalfShadows = firstCharNotZeroDefaultOn("GSR_RAY_UPSCALED_HALF_SHADOWS");
    f.rayWaterTiles = firstCharNotZeroDefaultOn("GSR_RAY_WATER_TILES");
    f.rayNativeOpaque = firstCharNotZeroDefaultOn("GSR_RAY_NATIVE_OPAQUE");
    f.rayCachedCompose = firstCharNotZeroDefaultOn("GSR_RAY_CACHED_COMPOSE");
    f.rayAlphaFastPath = firstCharNotZeroDefaultOn("GSR_RAY_ALPHA_FAST_PATH");
    f.rayAlphaCoverage = firstCharNotZeroDefaultOn("GSR_RAY_ALPHA_COVERAGE");
    f.rayAcceptedAlpha = firstCharNotZeroDefaultOn("GSR_RAY_ACCEPTED_ALPHA");
    f.rayZeroAmbient = firstCharNotZeroDefaultOn("GSR_RAY_ZERO_AMBIENT");
    f.rayPruneRejected = firstCharNotZeroDefaultOn("GSR_RAY_PRUNE_REJECTED");
    f.raySkipUnusedFrame = firstCharNotZeroDefaultOn("GSR_RAY_SKIP_UNUSED_FRAME");
    f.raySkipEmptyTransport = firstCharNotZeroDefaultOn("GSR_RAY_SKIP_EMPTY_TRANSPORT");
    f.rtUploadSpecialize = firstCharNotZeroDefaultOn("GSR_RT_UPLOAD_SPECIALIZE");
    f.rayUploadCache = firstCharNotZeroDefaultOn("GSR_RAY_UPLOAD_CACHE");
    f.rayCpuCache = firstCharNotZeroDefaultOn("GSR_RAY_CPU_CACHE");
    f.rayModelReuse = firstCharNotZeroDefaultOn("GSR_RAY_MODEL_REUSE");
    f.surfaceOverlap = firstCharNotZeroDefaultOn("GSR_SURFACE_OVERLAP");
    f.surfaceAsync = firstCharNotZeroDefaultOn("GSR_SURFACE_ASYNC");
    if (const char* e = env("GSR_RAY_CPU_CACHE_CHECK"))
        f.rayCpuCacheCheck = e[0] == '1';
    f.rayWorldCache = firstCharNotZeroDefaultOn("GSR_RAY_WORLD_CACHE");
    f.rayPackedTextures = firstCharNotZeroDefaultOn("GSR_RAY_PACKED_TEXTURES");
    f.rayStableUpload = firstCharNotZeroDefaultOn("GSR_RAY_STABLE_UPLOAD");
    f.rayParallelPack = setAndNotZero("GSR_RAY_PARALLEL_PACK");
    f.rayAttributeReuse = firstCharNotZeroDefaultOn("GSR_RAY_ATTRIBUTE_REUSE");
    if (const char* e = env("GSR_WATER_COVERAGE_DEBUG"))
        f.waterCoverageDebug = uint32_t(std::atoi(e));
    if (const char* e = env("GSR_WATER_TIME"))
        f.waterTime = std::strtof(e, nullptr);
    f.raySceneDump = optString("GSR_RAY_SCENE_DUMP");
    f.rayDiagnostic = optString("GSR_RAY_DIAGNOSTIC");
    if (const char* value = env("GSR_RAY_SCENE_DUMP_EPOCH")) {
        char* end = nullptr;
        const auto epoch = std::strtoull(value, &end, 10);
        if (*value >= '0' && *value <= '9' && end && !*end && epoch > 0)
            f.raySceneDumpEpoch = epoch;
    }
    f.waterLog = present("GSR_WATER_LOG");
    f.rayWarmStart = unsetOrNotZero("GSR_RAY_WARM_START");
    if (const char* e = env("GSR_RAY_REBASE_REUSE"))
        f.rayRebaseReuse = uint32_t(std::atoi(e));
    if (const char* e = env("GSR_RAY_WATCHDOG_MS"))
        f.rayWatchdogMs = uint32_t(std::atoi(e));
    if (const char* e = env("GSR_RAY_TEST_DROP_SIGNAL"))
        f.rayTestDropSignal = std::strtoull(e, nullptr, 10);
    if (const char* e = env("GSR_RAY_REBASE_DISTANCE")) {
        const float value = std::strtof(e, nullptr);
        if (std::isfinite(value) && value > 0)
            f.rayRebaseDistance = value;
    }

    // temporal upscaler / DLSS
    if (const char* e = env("GSR_UPSCALE"))
        f.upscaleMode = iequals(e, "dlaa")          ? 1u
                        : iequals(e, "quality")     ? 2u
                        : iequals(e, "balanced")    ? 3u
                        : iequals(e, "performance") ? 4u
                                                    : 0u;
    if (const char* e = env("GSR_UPSCALE_PRESET"))
        f.upscalePreset = iequals(e, "j")   ? 10u
                          : iequals(e, "k") ? 11u
                          : iequals(e, "l") ? 12u
                          : iequals(e, "m") ? 13u
                                            : 0u;
    if (const char* e = env("GSR_UPSCALE_SHARP"))
        f.upscaleSharp = (float)std::atof(e);
    f.upscaleTiming = present("GSR_UPSCALE_TIMING");
    if (const char* e = env("GSR_GPU_PASS_WAIT"))
        f.gpuPassWait = *e != '0';
    if (const char* e = env("GSR_GPU_PASS_TIMING"))
        f.gpuPassTiming = std::max(1, std::atoi(e));
    f.dlssLog = present("DRAKAN_DLSS_LOG");
    f.dlssDir = optString("DRAKAN_DLSS_DIR");
    f.fsrDir = optString("DRAKAN_FSR_DIR");
    if (const char* e = env("DRAKAN_DLSS_DEBUG"))
        f.dlssDebugMode = iequals(e, "mv") ? 1u : 0u;
    f.dlssValidate = present("DRAKAN_DLSS_VALIDATE");
    f.dlssPresentLog = present("DRAKAN_DLSS_PRESENT_LOG");
    f.motionValidate = present("DRAKAN_MOTION_VALIDATE");
    f.motionLog = present("DRAKAN_MOTION_LOG");
    f.temporalDumpDir = optString("GSR_TEMPORAL_DUMP_DIR");
    f.temporalDumpFrame = optString("GSR_TEMPORAL_DUMP_FRAME");
    f.temporalDumpEpoch = optString("GSR_TEMPORAL_DUMP_EPOCH");

    // matched comparisons / world screenshots
    if (const char* e = env("GSR_MATCHED_COMPARE_EPOCH"))
        f.matchedCompareEpoch = std::strtoull(e, nullptr, 10);
    f.matchedCompareEffect = optString("GSR_MATCHED_COMPARE_EFFECT");
    f.matchedComparePrefix = optString("GSR_MATCHED_COMPARE");
    if (const char* e = env("GSR_WORLD_SHOT_AT"))
        f.worldShotAt = std::strtoull(e, nullptr, 10);
    f.worldShotPrefix = optString("GSR_WORLD_SHOT");

    // surface picking / audit
    f.surfacePick = optString("GSR_SURFACE_PICK");
    if (const char* e = env("GSR_SURFACE_PICK_EPOCH"))
        f.surfacePickEpoch = std::strtoull(e, nullptr, 10);
    f.surfaceAudit = optString("GSR_SURFACE_AUDIT");

    // texture options
    if (const char* v = env("GSR_TEXUP"))
        f.texUpFactor = iequals(v, "auto") ? 0u : iequals(v, "off") ? 1u : (uint32_t)std::atoi(v);
    if (const char* v = env("GSR_TEXUP_FILTER"))
        f.texUpFilter = iequals(v, "xbrz") ? 1u : iequals(v, "smooth") ? 2u : 0u;
    if (const char* v = env("GSR_ANISO"))
        f.aniso = (uint32_t)std::atoi(v);
    if (const char* v = env("GSR_HW_FILTER"))
        f.hwFilter = v[0] == '1';
    if (const char* v = env("GSR_TERRAIN_DETAIL"))
        f.terrainDetail = v[0] == '1';
    if (const char* v = env("GSR_TERRAIN_CLIFFS"))
        f.terrainCliffs = v[0] == '1';
    if (const char* v = env("GSR_DRAW_STATE_CACHE"))
        f.drawStateCache = v[0] == '1';
    if (const char* v = env("GSR_TERRAIN_BATCHING"))
        f.terrainBatching = v[0] == '1';
    if (const char* v = env("GSR_VELOCITY_SKIP"))
        f.velocitySkip = v[0] == '1';
    if (const char* v = env("GSR_VELOCITY_SKIP_VERIFY"))
        f.velocitySkipVerify = (uint32_t)std::max(0, std::atoi(v));
    if (const char* v = env("GSR_VELOCITY_SKIP_TOGGLE"))
        f.velocitySkipToggle = std::max(0.0, std::atof(v));
    if (const char* v = env("GSR_VELOCITY_SKIP_DEBUG"))
        f.velocitySkipIgnoreGrid = v[0] == '1';
    if (const char* v = env("GSR_MOTION_PREPARE_FAST"))
        f.motionPrepareFast = v[0] != '0';
    if (const char* v = env("GSR_MOTION_PREPARE_VERIFY"))
        f.motionPrepareVerify = v[0] == '1';
    if (const char* v = env("GSR_MOTION_LAZY"))
        f.motionLazy = v[0] != '0';
    if (const char* v = env("GSR_MODEL_MOTION_WORKER"))
        f.modelMotionWorker = v[0] != '0';
    if (const char* v = env("GSR_MODEL_MOTION_GPU"))
        f.modelMotionGpu = v[0] != '0';
    if (const char* v = env("GSR_MOTION_TRACK_FUSED"))
        f.motionTrackFused = v[0] != '0';
    if (const char* v = env("GSR_TERRAIN_STRENGTH"))
        f.terrainStrength = (float)std::atof(v);
    if (const char* v = env("GSR_TERRAIN_DEBUG"))
        f.terrainDebug = (uint32_t)std::atoi(v);
    f.terrainAudit = present("GSR_TERRAIN_AUDIT");
    f.terrainGpuTiming = present("GSR_TERRAIN_GPU_TIMING");
    if (const char* v = env("GSR_MIPBIAS")) {
        RuntimeFlags::MipBias m;
        m.automatic = iequals(v, "auto");
        m.value = m.automatic ? 0.0f : (float)std::atof(v);
        f.mipBias = m;
    }
    if (const char* v = env("GSR_TEXDUMP"))
        f.texDump = std::atoi(v) != 0;
    if (const char* v = env("GSR_TEXREPLACE"))
        f.texReplace = std::atoi(v) != 0;
    f.texDir = optString("GSR_TEXDIR");
    if (const char* v = env("GSR_TEXBUDGET"))
        f.texBudget = std::atoi(v);
    if (const char* v = env("GSR_TEXKEEP"))
        f.texKeep = std::atoi(v);
    if (const char* v = env("GSR_HDMIPS"))
        f.hdMips = std::atoi(v) != 0;
    if (const char* v = env("GSR_TEXUP_SYNC"))
        f.texUpSync = std::atoi(v) != 0;
    if (const char* v = env("GSR_PALETTE_HD"))
        f.paletteHd = std::atoi(v) != 0;
    f.paletteHdDump = optString("GSR_PALETTE_HD_DUMP");
    f.texUpLog = present("GSR_TEXUP_LOG");
    f.texLog = present("GSR_TEXLOG");
    f.lodStat = present("GSR_LODSTAT");
    f.hlDump = optString("GSR_HLDUMP");

    // HUD / menu
    if (const char* v = env("GSR_HUDSCALE"))
        f.hudScale = (float)std::atof(v);
    if (const char* v = env("GSR_SMOOTHHL"))
        f.smoothHighlight = std::atoi(v) != 0;
    if (const char* p = env("GSR_SPRITE_FOOTPRINT"))
        f.spriteFootprint = std::atoi(p) != 0;
    f.hudLog = present("GSR_HUDLOG");
    f.hudCanvasLog = present("GSR_HUD_CANVAS_LOG");
    f.hudCornerLog = present("GSR_HUD_CORNER_LOG");
    if (const char* e = env("GSR_HUD_CORNER_FROM"))
        f.hudCornerFrom = std::strtoull(e, nullptr, 10);
    f.subtitleLog = present("GSR_SUBTITLE_LOG");
    if (const char* p = env("GSR_INVENTORY_DRAWLOG"))
        f.inventoryDrawLogDelay = std::max<int64_t>(0, std::strtoll(p, nullptr, 10));

    // draw / render-target debugging
    if (const char* dl = env("GSR_DRAWLOG")) {
        long a = 0, b = 0;
        if (std::sscanf(dl, "%ld-%ld", &a, &b) >= 1) {
            f.drawLogFirst = a;
            f.drawLogLast = (std::sscanf(dl, "%ld-%ld", &a, &b) == 2) ? b : a;
        }
    }
    if (const char* dt = env("GSR_DRAWLOGTBP"))
        f.drawLogTbp = std::strtol(dt, nullptr, 0);
    if (const char* dv = env("GSR_DRAWLOGV"))
        f.drawLogVerts = (uint32_t)std::atoi(dv);
    if (const char* ds = env("GSR_DRAWSTOP"))
        f.drawStop = std::atoll(ds);
    if (const char* dk = env("GSR_DRAWSKIP")) {
        long a = 0, b = 0;
        if (std::sscanf(dk, "%ld-%ld", &a, &b) == 2) {
            f.drawSkipFirst = a;
            f.drawSkipLast = b;
        }
    }
    if (const char* rd = env("GSR_RTDUMP"))
        for (const char* q = rd; *q;) {
            char* e = nullptr;
            const long long v = std::strtoll(q, &e, 10);
            if (e == q)
                break;
            f.rtDumpDraws.push_back(v);
            if (*e != ',')
                break;
            q = e + 1;
        }
    if (const char* rd = env("GSR_RTDUMPD")) {
        f.rtDumpFrameFirst = std::atoll(rd);
        f.rtDumpFrameLast =
            f.rtDumpFrameFirst >= 0 && std::strchr(rd, '-') ? std::atoll(std::strchr(rd, '-') + 1) : f.rtDumpFrameFirst;
    }
    if (const char* e = env("GSR_RTDUMP_ROWS"))
        f.rtDumpRows = (uint32_t)std::atoi(e);
    if (const char* d = env("GSR_RTDUMP_DIR"))
        f.rtDumpDir = d;
    if (const char* rf = env("GSR_RTDUMPF")) {
        long a = 0, b = 0;
        if (std::sscanf(rf, "%ld-%ld", &a, &b) == 2)
            f.rtDumpFrames = std::make_pair(a, b);
    }
    f.rtList = present("GSR_RTLIST");
    f.nativeReadback = unsetOrNotZero("GSR_NATIVE_READBACK");

    // window screenshots
    if (const char* wsp = env("GSR_WINSHOT")) {
        f.winShotPrefix = wsp;
        f.winShotByPresent = present("GSR_WINSHOT_PRESENT");
        const char* at = env("GSR_WINSHOT_AT");
        for (const char* q = at ? at : "600"; *q;) {
            char* e = nullptr;
            const unsigned long long v = std::strtoull(q, &e, 10);
            if (e == q)
                break;
            f.winShotAt.push_back(v);
            q = (*e == ',') ? e + 1 : e;
        }
        std::sort(f.winShotAt.begin(), f.winShotAt.end());
    }

    // gs_core / profiling
    f.xferLog = present("GSR_XFERLOG");
    if (const char* e = env("GSR_SEAMFIX"))
        f.seamFix = e[0] != '0';
    if (const char* v = env("GSR_CPU_CUTS"))
        f.cpuCuts = v[0] != '0';
    if (const char* v = env("GSR_STREAM_CUTS"))
        f.streamCuts = v[0] != '0';
    if (const char* v = env("GSR_STREAM_CUTS_VERIFY"))
        f.streamCutsVerify = v[0] == '1';
    if (const char* v = env("GSR_CPU_OFFLOAD_VERIFY"))
        f.cpuOffloadVerify = v[0] == '1';
    if (const char* value = env("GSR_PROFILE")) {
        const double n = std::strtod(value, nullptr);
        if (n > 0)
            f.profileSeconds = n >= 2 && n <= 60 ? n : 2;
    }
    return f;
}

} // namespace

const RuntimeFlags& runtimeFlags() {
    static const RuntimeFlags parsed = parse();
    return parsed;
}

bool dlssPathToggledOff() {
    static const double period = [] {
        const char* v = env("GSR_DLSS_PATH_TOGGLE");
        return v ? std::max(0.0, std::atof(v)) : 0.0;
    }();
    if (period <= 0)
        return false;
    static const auto start = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const long long phase = (long long)(std::chrono::duration<double>(now - start).count() / period);
    static std::atomic<long long> logged{-1};
    long long seen = logged.load(std::memory_order_relaxed);
    if (seen != phase && logged.compare_exchange_strong(seen, phase))
        std::fprintf(stderr, "[dlss-path] now %s at %lld us\n", phase % 2 ? "old" : "new",
                     (long long)std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
    return phase % 2 == 1;
}

bool dlssCanyonToggledOff() {
    static const double period = [] {
        const char* v = env("GSR_DLSS_CANYON_TOGGLE");
        return v ? std::max(0.0, std::atof(v)) : 0.0;
    }();
    if (period <= 0)
        return false;
    static const auto start = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const long long phase = (long long)(std::chrono::duration<double>(now - start).count() / period);
    static std::atomic<long long> logged{-1};
    long long seen = logged.load(std::memory_order_relaxed);
    if (seen != phase && logged.compare_exchange_strong(seen, phase))
        std::fprintf(stderr, "[dlss-canyon] now %s at %lld us\n", phase % 2 ? "old" : "new",
                     (long long)std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
    return phase % 2 == 1;
}

bool dlssCpuToggledOff() {
    static const double period = [] {
        const char* v = env("GSR_DLSS_CPU_TOGGLE");
        return v ? std::max(0.0, std::atof(v)) : 0.0;
    }();
    if (period <= 0)
        return false;
    static const auto start = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const long long phase = (long long)(std::chrono::duration<double>(now - start).count() / period);
    static std::atomic<long long> logged{-1};
    long long seen = logged.load(std::memory_order_relaxed);
    if (seen != phase && logged.compare_exchange_strong(seen, phase))
        std::fprintf(stderr, "[dlss-cpu] now %s at %lld us\n", phase % 2 ? "old" : "new",
                     (long long)std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
    return phase % 2 == 1;
}

bool dlssGpuToggledOff(bool packing) {
    static const double period = [] {
        const char* v = env("GSR_DLSS_GPU_TOGGLE");
        return v ? std::max(0.0, std::atof(v)) : 0.0;
    }();
    if (period <= 0)
        return false;
    static const auto start = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const long long phase = (long long)(std::chrono::duration<double>(now - start).count() / period);
    static std::atomic<long long> logged{-1};
    long long seen = logged.load(std::memory_order_relaxed);
    if (seen != phase && logged.compare_exchange_strong(seen, phase))
        std::fprintf(stderr, "[dlss-gpu] now %s at %lld us\n", phase % 2 ? "old" : "new",
                     (long long)std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
    static const bool packingOnly = setAndNotZero("GSR_DLSS_GPU_TOGGLE_PACK");
    return phase % 2 == 1 && (packing || !packingOnly);
}

bool terrainBatchingToggledOff() {
    static const double period = [] {
        const char* v = env("GSR_TERRAIN_BATCHING_TOGGLE");
        return v ? std::max(0.0, std::atof(v)) : 0.0;
    }();
    if (period <= 0)
        return false;
    static const auto start = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const long long phase = (long long)(std::chrono::duration<double>(now - start).count() / period);
    static std::atomic<long long> logged{-1};
    long long seen = logged.load(std::memory_order_relaxed);
    if (seen != phase && logged.compare_exchange_strong(seen, phase))
        std::fprintf(stderr, "[terrain-batching] now %s at %lld us\n", phase % 2 ? "old" : "new",
                     (long long)std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
    return phase % 2 == 1;
}

bool cpuOffloadToggledOff() {
    static const double period = [] {
        const char* v = env("GSR_CPU_OFFLOAD_TOGGLE");
        return v ? std::max(0.0, std::atof(v)) : 0.0;
    }();
    if (period <= 0)
        return false;
    static const auto start = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const long long phase = (long long)(std::chrono::duration<double>(now - start).count() / period);
    static std::atomic<long long> logged{-1};
    long long seen = logged.load(std::memory_order_relaxed);
    if (seen != phase && logged.compare_exchange_strong(seen, phase))
        std::fprintf(stderr, "[cpu-offload] now %s at %lld us\n", phase % 2 ? "old" : "new",
                     (long long)std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
    return phase % 2 == 1;
}

bool streamCutsOff() {
    static const double period = [] {
        const char* v = env("GSR_STREAM_CUTS_TOGGLE");
        return v ? std::max(0.0, std::atof(v)) : 0.0;
    }();
    if (!runtimeFlags().streamCuts)
        return true;
    if (period <= 0)
        return false;
    static const auto start = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const long long phase = (long long)(std::chrono::duration<double>(now - start).count() / period);
    static std::atomic<long long> logged{-1};
    long long seen = logged.load(std::memory_order_relaxed);
    if (seen != phase && logged.compare_exchange_strong(seen, phase))
        std::fprintf(stderr, "[stream-cuts] now %s at %lld us\n", phase % 2 ? "old" : "new",
                     (long long)std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
    return phase % 2 == 1;
}

bool surfaceGpuToggledOff() {
    static const double period = [] {
        const char* v = env("GSR_SURFACE_GPU_TOGGLE");
        return v ? std::max(0.0, std::atof(v)) : 0.0;
    }();
    if (period <= 0)
        return false;
    static const auto start = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const long long phase = (long long)(std::chrono::duration<double>(now - start).count() / period);
    static std::atomic<long long> logged{-1};
    long long seen = logged.load(std::memory_order_relaxed);
    if (seen != phase && logged.compare_exchange_strong(seen, phase))
        std::fprintf(stderr, "[surface-gpu] now %s at %lld us\n", phase % 2 ? "old" : "new",
                     (long long)std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
    return phase % 2 == 1;
}

} // namespace gsr
