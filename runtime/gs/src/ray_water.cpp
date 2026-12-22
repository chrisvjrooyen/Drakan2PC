#include "ray_water.h"
#include "ray_water_tiles.h"
#include "upscale_render_size.h"
#include "thread_name.h"
#ifdef GSR_HAVE_DXR_WATER
#include "ray_water_bytecode.h"
#include "ray_cached_compose_bytecode.h"
#include "ray_dry_compose_bytecode.h"
#include "ray_sky_bytecode.h"
#include "ray_transport_bytecode.h"
#include "nr_interop.h"
#include "cpu_profile.h"
#include "runtime_flags.h"
#include "ray_world_cache.h"
#include "ray_normals.h"
#include "surface_gpu.h"
#include "model_motion_worker.h"
#include <d3d11_1.h>
#include <optional>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <cstdio>
#include <stdexcept>
#include <unordered_map>
#include <set>
#include <cstdlib>
using Microsoft::WRL::ComPtr;
namespace gsr::surface {
namespace {
constexpr uint32_t kWaterMapDebug = 8; // GSR_WATER_COVERAGE_DEBUG: show the water map instead of the picture
constexpr uint32_t kTilesOff = 0, kTilesUsed = 1, kTilesShown = 2; // TileInfo.x in ray_water.hlsl
constexpr uint32_t kLevelSurfaceMask = 32, kValidatedLevelSurfaceMask = 64;
constexpr uint32_t kValidatedTerrainMasks = kDirectShadowMask | kValidatedGeometryMask | kValidatedLevelSurfaceMask;

void check(HRESULT h, const char* message) {
    if (FAILED(h)) {
        char b[256];
        std::snprintf(b, sizeof(b), "%s (0x%08lx)", message, (unsigned long)h);
        throw std::runtime_error(b);
    }
}
void logLine(const char* format, ...) {
    char b[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(b, sizeof(b), format, args);
    va_end(args);
    std::fprintf(stderr, "[ray-water] %s\n", b);
}
using Clock = std::chrono::steady_clock;
double msSince(Clock::time_point t) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}
D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
    D3D12_RESOURCE_BARRIER v{};
    v.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    v.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
    return v;
}
bool nativeTriangleIsOpaque(const Triangle& tri) {
    // packAttributes sets neither the model bit nor the water-layer bit for this combination.
    // An unblended ALWAYS alpha test accepts regardless of texture or vertex alpha.
    return !tri.water && tri.shadowGeometry && tri.alphaTest == 1 && !tri.transparent && tri.textureFunction <= 3;
}
struct alignas(256) Parameters {
    float projection[16], inverse[16], right[4], up[4], forward[4], sizeTime[4], jitter[4], limits[4];
    uint32_t scene[4];
    float ambient[4], lightVector[4][4], lightColor[4][4];
    uint32_t effects[4];
    float fogColour[4], fogRange[4];
};
} // namespace
// Upload-heap buffer that stays mapped for its whole life (Map/Unmap per upload costs kernel calls).
struct UploadBuffer {
    ComPtr<ID3D12Resource> resource;
    uint8_t* data = nullptr;
    ID3D12Resource* operator->() const { return resource.Get(); }
    ID3D12Resource* Get() const { return resource.Get(); }
};

// Frames overlap on the GPU. Each submitted frame waits on the GPU for the D3D11 producer fence, and D3D11 waits
// for the previous frame's consumer fence before it produces again, so GPU-only resources (BLAS, TLAS, scratch,
// materials, sky) are never used by two frames at once. Only CPU-written memory (allocator, descriptors, upload
// buffers) needs a slot per frame in flight; the CPU waits only before reusing a slot.
//
// Threads: render() runs on the renderer thread (validation, texture change detection, the D3D11 copies and fence
// operations) and queues a Job. The pass thread packs and uploads the geometry, records and submits the D3D12 work
// and signals the consumer fence, one job at a time in queue order. Everything below the "pass thread" marker is
// used only by that thread, except while it is idle (finish()).
struct RayWater::Impl {
    static constexpr unsigned kFrames = 3;
    static constexpr unsigned kQueuedJobs = 2; // render() blocks while this many passes are waiting or running
    static constexpr uint32_t kTriangleBudget = 500000;
    static constexpr uint32_t kTextureBudget = 768;
    static constexpr UINT64 kTracedPasses = 3; // the first passes of each interop are logged step by step
    static constexpr UINT kGpuTimestamps = 5;
    struct Frame {
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12DescriptorHeap> heap;
        ComPtr<ID3D12Resource> transport, transportGuide, shadowMap;
        UploadBuffer vertices, instances, constants, staging, models;
        std::vector<ComPtr<ID3D12Resource>> retired; // released once this slot's fence has passed
        uint64_t fence = 0;
        ComPtr<ID3D12QueryHeap> timestamps;
        ComPtr<ID3D12Resource> timestampReadback;
        uint64_t timedPass = 0;
        uint64_t timedUploadBytes = 0, timedDynamicBytes = 0, timedDynamicTotal = 0;
        uint32_t timedWidth = 0, timedHeight = 0, timedEffects = 0;
        uint32_t timedRejectedTriangles = 0;
        bool timedCachedCompose = false;
        bool timedDryCompose = false, timedHalfShadows = false;
        uint32_t timedWaterGroups = 0, timedGroups = 0; // 0 of 0: composed in one dispatch
    };
    struct TextureUpload {
        uint32_t slot = 0;
        std::vector<uint32_t> pixels;
    };
    // Everything a pass reads, owned by the job: the renderer thread reuses its own buffers for the next frame.
    struct Job {
        std::vector<Triangle> triangles;
        std::shared_ptr<const std::vector<Triangle>> staticTriangles;
        uint64_t staticGeometry = 0, staticAttributes = 0;
        // The static triangles whose attributes may differ from version changedFrom (sorted, unique); valid only when
        // changedKnown.
        std::vector<uint32_t> changed;
        uint64_t changedFrom = 0;
        bool changedKnown = false;
        bool warm = false; // the first pass of a new level: D3D11 does not wait for it (GSR_RAY_WARM_START)
        std::shared_ptr<const SceneModels> models;
        uint32_t textureCount = 0, nativeTextureBase = 0;
        std::vector<TextureUpload> textureUploads; // texture slots whose texels changed since the previous job
        nr::guides::FrameConstants camera{};
        float seconds = 0;
        bool reflections = false;
        RayOptions options;
        std::string diagnosticDump;
        uint32_t width = 0, height = 0;
        UINT64 produced = 0, consumed = 0;
        bool consumedSignaled = false;
        bool cpuCache = false, checkCache = false, worldCache = false, packedTextures = false, modelReuse = true;
        bool stableUpload = true;
        bool staticGlossy = false;
        std::span<const Triangle> staticTriangleSpan() const {
            return staticTriangles ? std::span<const Triangle>(*staticTriangles) : std::span<const Triangle>();
        }
        uint32_t coverageDebug = 0;
        // GSR_VERTEX_SURFACE=gpu: the frame triangles the GPU built (surface_gpu.h layout, in the shared texture's
        // rows) and their slot count.
        ComPtr<ID3D12Resource> gpuSurfaces;
        uint32_t gpuSlots = 0;
    };
    // The textures the D3D11 kernel writes the GPU-built frame triangles into (two, used in turn; Direct3D 11 and 12
    // share textures, not buffers), and on the pass thread the buffer their rows are copied into (the acceleration
    // structure's vertices, the attributes' copy source) and the acceleration structure.
    struct SharedSurfaces {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11UnorderedAccessView> view;
        ComPtr<ID3D12Resource> resource;
        uint32_t rows = 0;
    };
    std::array<SharedSurfaces, 2> gpuShared;
    unsigned gpuSharedNext = 0;
    bool gpuSharedFailed = false;
    ComPtr<ID3D12Resource> gpuLinear, gpuBlas; // pass thread
    bool sharedSurfaces(SharedSurfaces& target, uint32_t rows);
    CpuProfile cpuProfile;    // renderer thread
    CpuProfile threadProfile; // pass thread
    mutable std::mutex statusMutex;
    std::string status = "DXR water uninitialized";
    std::string adapterText = "unknown adapter"; // for log lines
    bool initialized = false;
    std::atomic<bool> faulted{false};
    // The watchdog gave up on a stuck pass: nothing is queued or waited for any more (implies faulted).
    std::atomic<bool> abandoned{false};
    // Pass thread progress, read by the watchdog.
    enum Stage : int { kIdle, kPacking, kWaitingSlot, kUploading, kRecording, kSubmitted };
    static const char* stageName(int stage) {
        static const char* const names[] = {
            "idle",      "packing geometry on the CPU", "waiting for a D3D12 frame slot",
            "uploading", "recording D3D12 commands",    "submitted to the D3D12 queue"};
        return stage >= 0 && stage <= kSubmitted ? names[stage] : "?";
    }
    std::atomic<int> passStage{kIdle};
    std::atomic<UINT64> passJob{0};      // consumer value of the job the pass thread runs or last ran
    std::atomic<UINT64> passSignaled{0}; // highest consumer value handed to the D3D12 queue
    std::atomic<Clock::rep> passStageSince{0}, passSignaledAt{0};
    void setStage(int stage) {
        passStage = stage;
        passStageSince = Clock::now().time_since_epoch().count();
    }
    // Watchdog thread. Guarded by watchMutex (taken before queueMutex, never after it).
    std::mutex watchMutex;
    std::condition_variable watchWake;
    std::thread watchdog;
    bool watchStopping = false;
    std::shared_ptr<NrInterop> watchInterop;
    std::deque<std::pair<UINT64, Clock::time_point>> watchPending; // reserved consumer values not yet completed
    UINT64 watchProduced = 0, watchConsumed = 0;                   // highest values handed out
    // Job queue. The front job is the one running; it stays queued until it has been submitted.
    std::mutex queueMutex;
    std::condition_variable wake, idle;
    std::deque<std::unique_ptr<Job>> jobs;
    std::vector<std::vector<Triangle>> spareTriangles; // recycled per-frame triangle storage (keeps capacity)
    bool stopping = false;
    std::thread worker;
    // Renderer thread state.
    std::vector<uint64_t> textureFingerprints;
    std::shared_ptr<const std::vector<Triangle>> staticPublished;
    uint64_t staticPublishedGeometry = 0, staticPublishedAttributes = 0, staticPublishedTopology = 0;
    uint32_t staticPublishedWater = 0;
    bool staticPublishedGlossy = false;
    bool staticPublishedValid = false;
    // The static triangles changed since the version the next job will start from (pendingFrom).
    std::vector<uint32_t> pendingChanged;
    uint64_t pendingFrom = 0;
    bool pendingKnown = false;
    // GSR_RAY_WARM_START: the first pass of a new static world builds its acceleration structures, normals and
    // material textures (about 200 ms) without D3D11 waiting for it; the frames bypass the pass until the completion
    // fence passes warmSerial (written by the pass thread when the warm job is submitted, 0 until then).
    uint64_t lastJobTopology = ~0ull;
    bool warming = false;
    bool synchronous = false; // render(): the caller waits for the pass, so it is never a warm start
    std::atomic<uint64_t> warmSerial{0};
    void setStatus(std::string text) {
        std::lock_guard lock(statusMutex);
        status = std::move(text);
    }
    void fault(const char* what) {
        if (!faulted.exchange(true)) {
            const HRESULT removed = device ? device->GetDeviceRemovedReason() : S_OK;
            logLine("pass failed, modern water/ray shadows fall back to native rendering: %s (D3D12 device %s 0x%08lx)",
                    what, removed == S_OK ? "ok" : "removed", (unsigned long)removed);
        }
        setStatus(what);
    }
    void finish() {
        std::unique_lock lock(queueMutex);
        idle.wait(lock, [&] { return jobs.empty() || abandoned; });
    }
    void stop() {
        {
            std::lock_guard lock(queueMutex);
            stopping = true;
        }
        wake.notify_all();
        if (worker.joinable())
            worker.join();
    }
    // False when the watchdog has abandoned the pass: the job is dropped and nothing will signal its fence values.
    bool enqueue(std::unique_ptr<Job> job, std::vector<Triangle>& recycled) {
        if (!worker.joinable())
            worker = std::thread([this] {
                nameCurrentThread(L"RayWater");
                loop();
            });
        std::unique_lock lock(queueMutex);
        idle.wait(lock, [&] { return jobs.size() < kQueuedJobs || abandoned; });
        if (abandoned)
            return false;
        recycled.clear();
        if (!spareTriangles.empty()) {
            recycled.swap(spareTriangles.back());
            spareTriangles.pop_back();
        }
        jobs.push_back(std::move(job));
        lock.unlock();
        wake.notify_one();
        return true;
    }
    void loop() {
        std::unique_lock lock(queueMutex);
        for (;;) {
            wake.wait(lock, [&] { return stopping || !jobs.empty(); });
            if (jobs.empty())
                return;
            Job& job = *jobs.front();
            lock.unlock();
            run(job);
            lock.lock();
            job.triangles.clear();
            if (job.triangles.capacity() && spareTriangles.size() < kQueuedJobs + 1)
                spareTriangles.push_back(std::move(job.triangles));
            jobs.pop_front();
            idle.notify_all();
        }
    }
    void run(Job& job) {
        const auto started = Clock::now();
        passStats = {};
        passStats.mark = started;
        passJob = job.consumed;
        setStage(kPacking);
        if (!faulted) {
            try {
                execute(job);
            } catch (const std::exception& e) {
                fault(e.what());
            }
        }
        // The renderer's D3D11 context waits for this value on the GPU; it must be signaled even after a failure.
        if (!job.consumedSignaled && interop && queue)
            try {
                signalConsumed(job);
            } catch (...) {
            }
        if (job.warm)
            warmSerial.store(serial ? serial : 1, std::memory_order_release); // the job's completion signal
        setStage(kIdle);
        const double ms = msSince(started);
        const bool slow = ms > 250 && (lastSlowLog == Clock::time_point{} || msSince(lastSlowLog) > 5000);
        if (job.consumed <= kTracedPasses || runtimeFlags().waterLog || slow) {
            if (slow)
                lastSlowLog = Clock::now();
            logLine("pass %llu %s in %.1f ms on the pass thread%s: %s", (unsigned long long)job.consumed,
                    faulted ? "failed" : "submitted", ms, slow ? " (slow)" : "", currentStatus().c_str());
        }
        if (runtimeFlags().waterLog) {
            const auto& p = passStats;
            std::fprintf(
                stderr,
                "[ray-pass] t=%lld pass=%llu ms=%.2f static=%.2f frame=%.2f models=%.2f wait=%.2f "
                "upload=%.2f record=%.2f rebase=%d allocs=%u alloc_ms=%.2f alloc_kb=%llu blas=%u refits=%u "
                "attrs=%u staging_kb=%llu textures=%zu warm=%d\n",
                (long long)std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch())
                    .count(),
                (unsigned long long)job.consumed, ms, p.ms[PassStats::kStatic], p.ms[PassStats::kFrame],
                p.ms[PassStats::kModels], p.ms[PassStats::kWait], p.ms[PassStats::kUpload], p.ms[PassStats::kRecord],
                int(p.rebase), p.allocations, p.allocationMs, (unsigned long long)(p.allocationBytes / 1024),
                p.blasBuilds, p.blasRefits, p.attributeBuilds, (unsigned long long)(p.stagingBytes / 1024),
                job.textureUploads.size(), int(job.warm));
        }
    }
    // Hands the consumer value to the D3D12 queue (after the pass's GPU work, or alone after a failure).
    void signalConsumed(Job& job) {
        const auto& drop = runtimeFlags().rayTestDropSignal;
        if (abandoned) {
            // The watchdog has released the fences; a late lower signal would only lower them again.
        } else if (drop && *drop == job.consumed)
            logLine("test hook GSR_RAY_TEST_DROP_SIGNAL: pass %llu does not signal D3D11",
                    (unsigned long long)job.consumed);
        else
            interop->signal12(queue.Get(), job.consumed);
        job.consumedSignaled = true;
        passSignaledAt = Clock::now().time_since_epoch().count();
        passSignaled = job.consumed;
    }
    std::string currentStatus() const {
        std::lock_guard lock(statusMutex);
        return status;
    }
    // Keeps a lost signal from freezing the game: each D3D11 frame waits on the GPU for its pass's consumer value, and
    // D3D12 for the producer value, with no timeout. A pass that stays incomplete too long is reported, then abandoned:
    // both fences are raised from the CPU and modern water stays off for the session.
    void startWatchdog() {
        if (!watchdog.joinable())
            watchdog = std::thread([this] { watch(); });
    }
    void stopWatchdog() {
        {
            std::lock_guard lock(watchMutex);
            watchStopping = true;
        }
        watchWake.notify_all();
        if (watchdog.joinable())
            watchdog.join();
    }
    void watchQueued(UINT64 produced, UINT64 consumed) {
        std::lock_guard lock(watchMutex);
        watchPending.emplace_back(consumed, Clock::now());
        watchProduced = std::max(watchProduced, produced);
        watchConsumed = std::max(watchConsumed, consumed);
    }
    void watch() {
        const double gpuLimit = runtimeFlags().rayWatchdogMs, cpuLimit = gpuLimit * 7;
        Clock::time_point lastReport{};
        std::unique_lock lock(watchMutex);
        while (!watchStopping) {
            watchWake.wait_for(lock, std::chrono::milliseconds(100));
            if (watchStopping || !watchInterop)
                continue;
            try {
                if (abandoned) {
                    // Signals queued before the release may still lower the fences; keep them raised.
                    watchInterop->release12(watchProduced, watchConsumed);
                    continue;
                }
                const UINT64 completed = watchInterop->consumedCompleted();
                while (!watchPending.empty() && watchPending.front().first <= completed)
                    watchPending.pop_front();
                if (watchPending.empty()) {
                    lastReport = {};
                    continue;
                }
                const auto [value, reserved] = watchPending.front();
                const bool onGpu = passSignaled >= value;
                const double age =
                    onGpu ? msSince(Clock::time_point(Clock::duration(passSignaledAt.load()))) : msSince(reserved);
                const double limit = onGpu ? gpuLimit : cpuLimit;
                const bool stuck = limit > 0 && age > limit;
                if (!stuck && (age < 1000 || (lastReport != Clock::time_point{} && msSince(lastReport) < 2000)))
                    continue;
                lastReport = Clock::now();
                char where[256];
                if (onGpu)
                    std::snprintf(where, sizeof(where), "its signal is queued on D3D12 but the GPU has not reached it");
                else
                    std::snprintf(where, sizeof(where), "pass thread on pass %llu: %s for %.0f ms",
                                  (unsigned long long)passJob.load(), stageName(passStage),
                                  msSince(Clock::time_point(Clock::duration(passStageSince.load()))));
                const HRESULT removed = device ? device->GetDeviceRemovedReason() : S_OK;
                logLine("watchdog: pass %llu not finished after %.0f ms (%s); consumer fence %llu of %llu, producer "
                        "fence %llu of %llu, D3D12 device 0x%08lx, %s",
                        (unsigned long long)value, age, where, (unsigned long long)completed,
                        (unsigned long long)watchConsumed, (unsigned long long)watchInterop->producedCompleted(),
                        (unsigned long long)watchProduced, (unsigned long)removed, adapterText.c_str());
                if (!stuck)
                    continue;
                logLine("watchdog: pass %llu is stuck; releasing the shared fences and turning modern water/ray "
                        "shadows off for this session (please report this log)",
                        (unsigned long long)value);
                setStatus("DXR pass stuck; modern water disabled by the watchdog");
                faulted = true;
                abandoned = true;
                watchInterop->release12(watchProduced, watchConsumed);
                {
                    std::lock_guard queueLock(queueMutex);
                }
                idle.notify_all();
            } catch (const std::exception& e) {
                logLine("watchdog: %s", e.what());
            }
        }
    }
    Clock::time_point lastSlowLog{}; // pass thread
    // GSR_WATER_LOG: where one pass spent its time on the pass thread (one `[ray-pass]` line per pass).
    struct PassStats {
        enum Step : unsigned { kStatic, kFrame, kModels, kWait, kUpload, kRecord, kSteps };
        double ms[kSteps]{};
        Clock::time_point mark{};
        uint32_t allocations = 0, blasBuilds = 0, blasRefits = 0, attributeBuilds = 0;
        double allocationMs = 0;
        uint64_t allocationBytes = 0, stagingBytes = 0;
        int rebase = 0; // 1 = static world rebuilt, 2 = rebuilt with GSR_RAY_REBASE_REUSE
        void step(Step s) {
            const auto now = Clock::now();
            ms[s] += std::chrono::duration<double, std::milli>(now - mark).count();
            mark = now;
        }
    };
    PassStats passStats;   // pass thread
    WaterTiles waterTiles; // pass thread: the groups of this pass that can show water
    std::vector<uint8_t> constantData;
    // Materials buffer: the triangle attributes, then the texture texels from this attribute index on.
    static constexpr uint32_t kTexelOffset = kTriangleBudget * kTriangleAttributes;
    // The working state of one pass, handed from stage to stage of execute() (pass thread, on its stack).
    struct PassWork {
        bool pruneRejected = false, classifyNativeOpaque = false; // runtime flags, read once per pass
        Point origin{};                         // the camera: every position of the pass is relative to it
        bool parallelPack = false;              // the frame triangles are packed beside the models
        bool validatedFrame = false;            // the frame's opaque triangles passed validation
        std::span<const Point> staticPositions; // set when the static BLAS are rebuilt this pass
        uint32_t staticTotal = 0;               // static triangles (attribute slots before the dynamic ones)
        // Frame positions and dynamic attributes: the Impl's cpu* caches with job.cpuCache, else the temporaries.
        std::vector<Point> temporaryPositions;
        std::vector<Attribute> temporaryColors, temporaryFrameColors;
        std::vector<Point>* positions = nullptr;
        std::vector<Attribute>* colors = nullptr;      // all dynamic attributes (models and frame triangles)
        std::vector<Attribute>* frameColors = nullptr; // the frame triangles' attributes
        std::span<const uint32_t> alphaCoverage;
        uint32_t counts[3]{};      // frame triangles per instance group (0 dry, 1 water coverage, 2 native water)
        uint32_t totalCounts[3]{}; // ... with the static world
        uint32_t omittedFrameTriangles = 0;
        uint32_t texturedTriangles = 0, texturedFrameTriangles = 0;
        std::vector<uint32_t> modelOffsets; // first attribute slot of each model mesh
        std::set<uint64_t> usedMeshes, usedTopologies;
        uint32_t frameBase = 0, gpuBase = 0, gpuSlots = 0; // first attribute slots; GPU-built triangle slots
        // upload
        size_t textureBytes = 0;
        struct Copy {
            uint64_t destination, source, bytes;
        };
        std::vector<Copy> copies; // staging buffer -> materials buffer
        uint64_t stagingBytes = 0;
        std::vector<std::pair<size_t, size_t>> dynamicDirty; // changed ranges of *colors
        bool reuseAttributes = false; // *colors still holds the last pass's attributes (GSR_RAY_ATTRIBUTE_REUSE)
        size_t modelAttributes = 0;   // with reuseAttributes: how many of them belong to the models so far
        Parameters params{};
        bool nativeOpaque = false; // the static dry world needs no any-hit test
        // recording
        bool gpuTiming = false, transportEnabled = false, useDryCompose = false;
        // The water map: kTilesOff, kTilesUsed (compose in two dispatches: groups that may show water, the others) or
        // kTilesShown (GSR_WATER_COVERAGE_DEBUG=8).
        uint32_t waterTiles = 0;
    };
    void execute(Job& job);
    // The stages of execute(), in their order (ray_water.cpp).
    void retireModelsOfOldLevel(const SceneModels* models);
    void packGeometry(Job& job, PassWork& w);
    bool packStaticPositions(Job& job, PassWork& w);
    void packStaticMaterials(Job& job, const PassWork& w);
    void prepareDynamicAttributes(Job& job, PassWork& w);
    void packFrameTriangles(const Job& job, PassWork& w);
    void packModelMeshes(Job& job, PassWork& w);
    void layoutDynamicAttributes(Job& job, PassWork& w);
    Frame& waitForFrameSlot();
    void uploadPass(Job& job, PassWork& w, Frame& frame);
    void uploadMaterials(Job& job, PassWork& w, Frame& frame);
    void buildParameters(Job& job, PassWork& w);
    void mapWaterTiles(const Job& job, PassWork& w);
    void writeDiagnosticDump(Job& job, const PassWork& w);
    void recordPass(Job& job, PassWork& w, Frame& frame);
    void timestamp(const PassWork& w, Frame& frame, UINT index);
    void recordMaterialCopies(Job& job, PassWork& w, Frame& frame);
    void buildBottomLevel(PassWork& w, Frame& frame);
    void buildTopLevel(Job& job, PassWork& w, Frame& frame);
    void addModelInstances(Job& job, PassWork& w, Frame& frame, std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& instances);
    void recordDispatches(Job& job, PassWork& w, Frame& frame);
    void submitPass(Job& job, PassWork& w, Frame& frame);
    // ---- pass thread
    RayWorldCache worldCache;
    motion::ModelWorker packWorker{L"RayPack"}; // GSR_RAY_PARALLEL_PACK: the frame triangles of a pass
    ComPtr<ID3D11Device> d11;
    ComPtr<ID3D12Device5> device;
    ComPtr<ID3D12InfoQueue> debug;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12GraphicsCommandList4> list;
    ComPtr<ID3D12Fence> fence;
    HANDLE event = nullptr;
    uint64_t serial = 0;
    std::array<Frame, kFrames> frames;
    unsigned frameIndex = 0;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline, dryComposePipeline, skyPipeline, transportPipeline;
    bool cachedCompose = false;
    ComPtr<ID3D12Resource> materials, scratch, blas[3], tlas, sky;
    uint64_t skyLevel = UINT64_MAX;
    // Replaced by the renderer thread only while the pass thread is idle; the watchdog holds its own reference.
    std::shared_ptr<NrInterop> interop;
    struct NativeMesh {
        ComPtr<ID3D12Resource> blas;
        bool built = false;
        std::shared_ptr<const SceneModelMesh> blasSource;
        std::shared_ptr<const SceneModelMesh> attributeSource;
        std::vector<Attribute> attributes;
        uint64_t attributeGeneration = 0;
        uint32_t attributeBase = 0;    // nativeTextureBase of attributes
        uint64_t attributeVersion = 0; // attributeSerial when `attributes` last changed: no two contents share one
        uint32_t texturedTriangles = 0;
        // Welded normals of attributeSource's geometry (GSR_RAY_STABLE_UPLOAD), from the welds of normalWelds.
        std::vector<Point> normals;
        std::vector<float> packedNormals;
        uint64_t normalWelds = 0;
        bool normalsValid = false, normalsPacked = false;
    };
    std::unordered_map<uint64_t, NativeMesh> nativeMeshes;
    std::optional<uint64_t> modelLevel;
    std::vector<ComPtr<ID3D12Resource>> retiredModelResources;
    // Vertex-normal welds by mesh topology: each pose of an animated model is a new mesh with the same welds.
    std::unordered_map<uint64_t, CornerWelds> modelWelds;
    std::unordered_map<uint64_t, uint64_t> modelWeldVersions; // topology -> weldSerial of its last weldCorners
    uint64_t weldSerial = 0;
    // Animated models get a new mesh identity for every pose but keep their topology. Each pose reuses a BLAS of the
    // same topology that no current mesh uses and refits it in place (passes run in order on one queue), instead of
    // allocating and building a new one; a full rebuild every kRefits updates bounds the loss of trace quality.
    // A pose whose shape drifted too far from the slot's last full build (modelRefitFits) is rebuilt, not refitted.
    struct Deformable {
        ComPtr<ID3D12Resource> blas;
        uint32_t vertexCount = 0, updates = 0;
        uint64_t identity = 0, used = 0;
        ModelPoseShape built; // shape of the pose of the last full build
    };
    // screenModelPose: scratch, and the session's counts of deactivated triangles and of refits turned into rebuilds.
    std::vector<float> poseScratch;
    uint64_t poseInactive = 0, poseRebuilds = 0;
    Clock::time_point lastPoseLog{};
    static constexpr uint32_t kRefits = 60;
    static constexpr uint64_t kDeformableIdle = 120; // passes before an unused one is released
    std::unordered_map<uint64_t, std::deque<Deformable>> deformables;
    std::vector<Point> modelPositions;
    uint64_t modelPass = 0, modelRefits = 0;
    std::vector<Point> cpuPositions;
    std::vector<Attribute> cpuMaterials;
    std::vector<Attribute> cpuFrameMaterials; // the frame triangles' part of cpuMaterials (GSR_RAY_STABLE_UPLOAD)
    // Exact bytes most recently submitted to the single queue-ordered GPU material buffer.
    std::vector<Attribute> uploadedDynamicAttributes;
    // GSR_RAY_ATTRIBUTE_REUSE: which mesh attributes stand where in cpuMaterials, in model order. A pass copies the
    // meshes that changed or moved, and compares only those (attributeChanges) with the mirror above.
    struct AttributeSlot {
        uint64_t version;
        size_t first, count;
        bool operator==(const AttributeSlot&) const = default;
    };
    std::vector<AttributeSlot> attributeSlots;
    std::vector<std::pair<size_t, size_t>> attributeChanges; // ranges of cpuMaterials, ascending
    bool attributeSlotsCurrent = false; // the last pass finished: cpuMaterials, the slots and the mirror agree
    uint64_t attributeSerial = 0;
    uint32_t uploadedDynamicBase = ~0u;
    std::vector<D3D12_RAYTRACING_INSTANCE_DESC> cpuInstances;
    std::vector<uint32_t> materialFlags;
    ModelAlphaCoverage modelAlphaCoverage;
    uint64_t materialGeneration = 0, checkedFrames = 0;
    uint64_t timestampFrequency = 0;
    uint32_t width = 0, height = 0; // interop extent (renderer thread)
    // Static world the GPU currently holds.
    uint64_t staticGeometry = ~0ull, staticAttributes = ~0ull;
    size_t staticTextureCount = ~size_t(0);
    bool staticUploaded = false; // staticAttributeData has been copied into the materials buffer
    Point staticBase{};
    uint32_t staticCounts[3]{}, staticTextured = 0;
    uint32_t staticNativeTestedCount = 0;
    std::vector<Attribute> staticAttributeData;
    // Per geometry version: welded vertex normals and each triangle's attribute slot (instance group order).
    std::vector<Point> staticNormals;
    std::vector<uint32_t> staticSlot;
    // The triangles staticAttributeData was packed from; a new material version repacks only the triangles that
    // differ, and only their slot ranges are uploaded.
    std::shared_ptr<const std::vector<Triangle>> staticPacked;
    std::vector<std::pair<uint32_t, uint32_t>> staticDirty;
    uint32_t staticSlotFirst[3]{}, staticSlotCount[3]{}; // each instance group's slot range in staticSlot
    std::vector<Point> staticPositionData;               // camera-relative positions of the last rebuild (kept)
    UploadBuffer staticVertices;
    uint64_t staticVerticesFence = 0; // completion value of the pass that last built from staticVertices
    ComPtr<ID3D12Resource> staticBlas[3];
    // GSR_RAY_REBASE_REUSE: the static BLAS a rebuild replaced, kept for the next rebuild once staticSpareFence passed.
    ComPtr<ID3D12Resource> staticSpareBlas[3];
    uint64_t staticSpareFence = 0;
    bool rebaseReuse = false; // GSR_RAY_REBASE_REUSE for the current rebuild
    uint64_t rebaseCount = 0;
    ~Impl() {
        stop();
        try {
            drain();
        } catch (...) {
        }
        stopWatchdog(); // last: it can release fences that the steps above wait for
        if (event)
            CloseHandle(event);
    }
    void waitFor(uint64_t value) {
        if (!fence || fence->GetCompletedValue() >= value)
            return;
        check(fence->SetEventOnCompletion(value, event), "DXR completion event");
        if (WaitForSingleObject(event, 10000) != WAIT_OBJECT_0)
            throw std::runtime_error("DXR GPU completion timeout");
    }
    void drain() {
        if (!queue || !fence)
            return;
        check(queue->Signal(fence.Get(), ++serial), "DXR drain signal");
        waitFor(serial);
        for (auto& f : frames) {
            reportGpuTime(f);
            f.retired.clear();
        }
    }
    // Read only after the slot's existing completion fence, never add a profiling wait to the rendering path.
    void reportGpuTime(Frame& f) {
        if (!f.timedPass || !f.timestampReadback)
            return;
        const D3D12_RANGE read{0, kGpuTimestamps * sizeof(uint64_t)};
        uint64_t* ticks = nullptr;
        check(f.timestampReadback->Map(0, &read, reinterpret_cast<void**>(&ticks)), "DXR timestamp readback");
        const auto elapsed = [&](unsigned a, unsigned b) {
            return double(ticks[b] - ticks[a]) * 1000.0 / double(timestampFrequency);
        };
        std::fprintf(stderr,
                     "[ray-gpu] pass=%llu size=%ux%u effects=%u build=%.4fms sky=%.4fms transport=%.4fms "
                     "compose=%.4fms total=%.4fms upload_bytes=%llu dynamic_bytes=%llu dynamic_total=%llu "
                     "rejected_frame_triangles=%u cached_compose=%u dry_compose=%u half_shadows=%u "
                     "water_groups=%u/%u\n",
                     static_cast<unsigned long long>(f.timedPass), f.timedWidth, f.timedHeight, f.timedEffects,
                     elapsed(0, 1), elapsed(1, 2), elapsed(2, 3), elapsed(3, 4), elapsed(0, 4),
                     static_cast<unsigned long long>(f.timedUploadBytes),
                     static_cast<unsigned long long>(f.timedDynamicBytes),
                     static_cast<unsigned long long>(f.timedDynamicTotal), f.timedRejectedTriangles,
                     unsigned(f.timedCachedCompose), unsigned(f.timedDryCompose), unsigned(f.timedHalfShadows),
                     f.timedWaterGroups, f.timedGroups);
        const D3D12_RANGE written{0, 0};
        f.timestampReadback->Unmap(0, &written);
        f.timedPass = 0;
    }
    Frame& acquire() {
        Frame& f = frames[frameIndex];
        waitFor(f.fence);
        reportGpuTime(f);
        f.retired.clear();
        return f;
    }
    void submitted(Frame& f) {
        check(queue->Signal(fence.Get(), ++serial), "DXR completion signal");
        f.fence = serial;
        frameIndex = (frameIndex + 1) % kFrames;
        check(device->GetDeviceRemovedReason(), "DXR device removed");
    }
    // Grows a buffer; the replaced one stays alive until the current frame's work has completed.
    void buffer(ComPtr<ID3D12Resource>& out, uint64_t bytes, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state,
                std::vector<ComPtr<ID3D12Resource>>& retired, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
        bytes = (bytes + 255) & ~255ull;
        if (out && out->GetDesc().Width >= bytes)
            return;
        // A buffer that grows (frame triangles, staging, model positions, TLAS, scratch) keeps growing by small steps
        // while the scene fills in; with GSR_RAY_STABLE_UPLOAD it gets a quarter more room, so it is not allocated
        // again for every few hundred triangles. Only the capacity changes, never what is written or read.
        if (out && runtimeFlags().rayStableUpload)
            bytes = (bytes + bytes / 4 + 65535) & ~65535ull;
        if (out)
            retired.push_back(out);
        out.Reset();
        D3D12_HEAP_PROPERTIES h{};
        h.Type = type;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = std::max<uint64_t>(bytes, 256);
        d.Height = 1;
        d.DepthOrArraySize = d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        d.Flags = flags;
        const auto started = Clock::now();
        check(device->CreateCommittedResource(&h, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&out)),
              "DXR buffer allocation");
        ++passStats.allocations;
        passStats.allocationMs += msSince(started);
        passStats.allocationBytes += d.Width;
    }
    void ensureUpload(UploadBuffer& out, uint64_t bytes, std::vector<ComPtr<ID3D12Resource>>& retired) {
        ID3D12Resource* before = out.resource.Get();
        buffer(out.resource, bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, retired);
        if (out.resource.Get() != before || !out.data) {
            void* mapped = nullptr;
            const D3D12_RANGE read{0, 0};
            check(out.resource->Map(0, &read, &mapped), "DXR upload map");
            out.data = static_cast<uint8_t*>(mapped);
        }
    }
    void upload(UploadBuffer& out, const void* data, size_t bytes, std::vector<ComPtr<ID3D12Resource>>& retired) {
        ensureUpload(out, bytes, retired);
        if (bytes)
            std::memcpy(out.data, data, bytes);
    }
    void upload(ComPtr<ID3D12Resource>& out, const void* data, size_t bytes,
                std::vector<ComPtr<ID3D12Resource>>& retired) {
        buffer(out, bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, retired);
        void* mapped = nullptr;
        const D3D12_RANGE read{0, 0};
        check(out->Map(0, &read, &mapped), "DXR upload map");
        if (bytes)
            std::memcpy(mapped, data, bytes);
        out->Unmap(0, nullptr);
    }
    void barrier(ID3D12Resource* resource) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        b.UAV.pResource = resource;
        list->ResourceBarrier(1, &b);
    }
    void buildBlas(ComPtr<ID3D12Resource>& target, D3D12_GPU_VIRTUAL_ADDRESS vertices, uint32_t vertexCount,
                   D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags,
                   std::vector<ComPtr<ID3D12Resource>>& retired, bool replace, bool update = false) {
        D3D12_RAYTRACING_GEOMETRY_DESC geo{};
        geo.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geo.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
        geo.Triangles.VertexBuffer = {vertices, sizeof(Point)};
        geo.Triangles.VertexCount = vertexCount;
        geo.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in{};
        in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        in.NumDescs = 1;
        in.pGeometryDescs = &geo;
        in.Flags = flags;
        if (update)
            in.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO size{};
        device->GetRaytracingAccelerationStructurePrebuildInfo(&in, &size);
        if (update) {
            // Same topology and flags as the structure being refitted, so it already has the right size.
            buffer(scratch, size.UpdateScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS, retired, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
            build.Inputs = in;
            build.DestAccelerationStructureData = build.SourceAccelerationStructureData =
                target->GetGPUVirtualAddress();
            build.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
            list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
            barrier(target.Get());
            barrier(scratch.Get());
            return;
        }
        if (replace && target) {
            // Earlier frames may still trace the old structure; never rebuild it in place.
            retired.push_back(target);
            target.Reset();
        }
        buffer(target, size.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
               D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, retired,
               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        buffer(scratch, size.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
               retired, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
        build.Inputs = in;
        build.DestAccelerationStructureData = target->GetGPUVirtualAddress();
        build.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
        list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
        barrier(target.Get());
        barrier(scratch.Get());
    }
};
RayWater::RayWater(ID3D11Device* d11, ID3D11DeviceContext*) : impl(std::make_unique<Impl>()) {
    auto& s = *impl;
    s.d11 = d11;
    try {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        check(d11->QueryInterface(IID_PPV_ARGS(&dxgi)), "DXR adapter query");
        check(dxgi->GetAdapter(&adapter), "DXR adapter");
        DXGI_ADAPTER_DESC ad{};
        if (SUCCEEDED(adapter->GetDesc(&ad))) {
            char b[256];
            LARGE_INTEGER umd{};
            if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
                std::snprintf(b, sizeof(b), "'%ls' driver %u.%u.%u.%u", ad.Description, unsigned(umd.QuadPart >> 48),
                              unsigned(umd.QuadPart >> 32 & 0xffff), unsigned(umd.QuadPart >> 16 & 0xffff),
                              unsigned(umd.QuadPart & 0xffff));
            else
                std::snprintf(b, sizeof(b), "'%ls'", ad.Description);
            s.adapterText = b;
        }
        check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&s.device)), "DXR device creation");
        D3D12_FEATURE_DATA_D3D12_OPTIONS5 options{};
        check(s.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options, sizeof(options)),
              "DXR capability query");
        if (options.RaytracingTier < D3D12_RAYTRACING_TIER_1_1)
            throw std::runtime_error("DXR 1.1 inline ray tracing is unavailable");
        D3D12_COMMAND_QUEUE_DESC q{};
        q.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        check(s.device->CreateCommandQueue(&q, IID_PPV_ARGS(&s.queue)), "DXR queue");
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.NumDescriptors = 6;
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        for (auto& f : s.frames) {
            check(s.device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&f.allocator)), "DXR allocator");
            check(s.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&f.heap)), "DXR water descriptors");
        }
        check(s.device->CreateCommandList(0, q.Type, s.frames[0].allocator.Get(), nullptr, IID_PPV_ARGS(&s.list)),
              "DXR command list");
        check(s.list->Close(), "DXR initial close");
        check(s.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&s.fence)), "DXR fence");
        s.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!s.event)
            throw std::runtime_error("DXR event creation failed");
        D3D12_DESCRIPTOR_RANGE ranges[3]{};
        ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 2, 0, 0};
        ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 2};
        ranges[2] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 3, 2, 0, 3};
        D3D12_ROOT_PARAMETER p[6]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        p[0].Descriptor.ShaderRegister = 0;
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        p[1].Descriptor.ShaderRegister = 0;
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        p[2].Descriptor.ShaderRegister = 1;
        p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[3].DescriptorTable = {3, ranges};
        p[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        p[4].Descriptor.ShaderRegister = 1;
        p[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; // the water map, behind the pass constants
        p[5].Descriptor.ShaderRegister = 1;
        D3D12_ROOT_SIGNATURE_DESC rd{};
        rd.NumParameters = 6;
        rd.pParameters = p;
        ComPtr<ID3DBlob> code, error;
        check(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &code, &error),
              "DXR root signature serialization");
        check(s.device->CreateRootSignature(0, code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&s.root)),
              "DXR root signature");
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = s.root.Get();
        if (runtimeFlags().rayCachedCompose) {
            pd.CS = {g_rayCachedCompose, sizeof(g_rayCachedCompose)};
            const HRESULT hr = s.device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&s.pipeline));
            s.cachedCompose = SUCCEEDED(hr);
            if (FAILED(hr))
                logLine("DXR cached composition pipeline unavailable (0x%08lx)", static_cast<unsigned long>(hr));
        }
        if (!s.cachedCompose) {
            pd.CS = {g_rayWater, sizeof(g_rayWater)};
            check(s.device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&s.pipeline)), "DXR water pipeline");
        } else {
            pd.CS = {g_rayDryCompose, sizeof(g_rayDryCompose)};
            const HRESULT hr = s.device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&s.dryComposePipeline));
            if (FAILED(hr))
                logLine("DXR dry composition pipeline unavailable (0x%08lx)", static_cast<unsigned long>(hr));
        }
        pd.CS = {g_raySky, sizeof(g_raySky)};
        check(s.device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&s.skyPipeline)), "DXR sky reduction pipeline");
        pd.CS = {g_rayTransport, sizeof(g_rayTransport)};
        check(s.device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&s.transportPipeline)), "DXR transport pipeline");
        s.device.As(&s.debug);
        if (s.debug)
            s.debug->ClearStoredMessages();
        s.initialized = true;
        s.status = "DXR 1.1 water/reflection pipeline ready";
    } catch (const std::exception& e) {
        s.status = e.what();
    }
    logLine("%s on %s (watchdog %u ms%s)", s.status.c_str(), s.adapterText.c_str(), runtimeFlags().rayWatchdogMs,
            s.debug ? ", D3D12 debug layer" : "");
}
RayWater::~RayWater() = default;
bool RayWater::ready() const {
    return impl->initialized && !impl->faulted;
}
std::string RayWater::status() const {
    std::lock_guard lock(impl->statusMutex);
    return impl->status;
}
void RayWater::finish() {
    impl->finish();
}
void RayWater::setStaticWorld(std::span<const Triangle> triangles, uint64_t geometryVersion,
                              uint64_t attributeVersion) {
    auto& s = *impl;
    if (s.staticPublishedValid && s.staticPublishedGeometry == geometryVersion &&
        s.staticPublishedAttributes == attributeVersion)
        return;
    shareStaticWorld(std::make_shared<const std::vector<Triangle>>(triangles.begin(), triangles.end()), geometryVersion,
                     attributeVersion, geometryVersion);
}
void RayWater::shareStaticWorld(std::shared_ptr<const std::vector<Triangle>> triangles, uint64_t geometryVersion,
                                uint64_t attributeVersion, uint64_t topologyVersion,
                                const std::vector<uint32_t>* changed) {
    auto& s = *impl;
    if (!triangles)
        triangles = std::make_shared<const std::vector<Triangle>>();
    if (!s.staticPublishedValid || s.staticPublishedGeometry != geometryVersion) {
        s.pendingKnown = false; // Changed triangle positions require a full static world rebuild.
    } else if (s.staticPublishedAttributes != attributeVersion) {
        if (changed && s.pendingKnown)
            s.pendingChanged.insert(s.pendingChanged.end(), changed->begin(), changed->end());
        else
            s.pendingKnown = false;
    }
    if (s.staticPublishedGeometry != geometryVersion && s.staticPublished != triangles)
        s.staticPublishedWater =
            uint32_t(std::count_if(triangles->begin(), triangles->end(), [](const Triangle& t) { return t.water; }));
    if (!s.staticPublishedValid || s.staticPublishedGeometry != geometryVersion ||
        s.staticPublishedAttributes != attributeVersion)
        s.staticPublishedGlossy = std::any_of(triangles->begin(), triangles->end(),
                                              [](const Triangle& t) { return rayMaterialGlossy(t.roughness); });
    s.staticPublished = std::move(triangles);
    s.staticPublishedGeometry = geometryVersion;
    s.staticPublishedAttributes = attributeVersion;
    s.staticPublishedTopology = topologyVersion;
    s.staticPublishedValid = true;
}
// An R32_UINT texture of at least `rows` rows of GpuSurfaceLayout::kRowWords, created on the renderer's D3D11 device
// as a shared resource (as NrInterop's textures) and opened on the D3D12 device.
bool RayWater::Impl::sharedSurfaces(SharedSurfaces& target, uint32_t rows) {
    if (target.view && target.rows >= rows)
        return true;
    target = {};
    rows = std::min<uint32_t>(rows + rows / 4 + 8, D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION);
    HANDLE handle = nullptr;
    ComPtr<IDXGIResource1> resource;
    bool ok = true;
    {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = GpuSurfaceLayout::kRowWords;
        d.Height = rows;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_R32_UINT;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        d.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        ok = ok && SUCCEEDED(d11->CreateTexture2D(&d, nullptr, &target.texture)) &&
             SUCCEEDED(d11->CreateUnorderedAccessView(target.texture.Get(), nullptr, &target.view)) &&
             SUCCEEDED(target.texture.As(&resource)) &&
             SUCCEEDED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                    nullptr, &handle)) &&
             SUCCEEDED(device->OpenSharedHandle(handle, IID_PPV_ARGS(&target.resource)));
    }
    if (handle)
        CloseHandle(handle);
    if (!ok) {
        target = {};
        gpuSharedFailed = true;
        logLine("GPU-built frame triangles: no texture shared between Direct3D 11 and 12; they are left out");
        return false;
    }
    target.rows = rows;
    return true;
}
bool RayWater::render(ID3D11Texture2D* color, ID3D11Texture2D* depth, ID3D11Texture2D* output,
                      const nr::guides::FrameConstants& camera, std::span<const Triangle> triangles, float seconds,
                      bool reflections, std::span<const Texture> textures, const SceneModels* models,
                      const RayOptions& options) {
    std::vector<Triangle> copy(triangles.begin(), triangles.end());
    // The caller keeps ownership of `models`: wait for the pass before returning.
    impl->synchronous = true;
    const bool queued = submit(color, depth, output, camera, copy, seconds, reflections, textures,
                               std::shared_ptr<const SceneModels>(models, [](const SceneModels*) {}), options);
    impl->synchronous = false;
    impl->finish();
    return queued;
}
bool RayWater::submit(ID3D11Texture2D* color, ID3D11Texture2D* depth, ID3D11Texture2D* output,
                      const nr::guides::FrameConstants& camera, std::vector<Triangle>& triangles, float seconds,
                      bool reflections, std::span<const Texture> textures, std::shared_ptr<const SceneModels> models,
                      const RayOptions& options, const GpuFrameTriangles* gpu) {
    auto& s = *impl;
    if (!ready())
        return false;
    try {
        std::optional<CpuProfile::Scope> stage;
        stage.emplace(s.cpuProfile, CpuProfile::RayProduce);
        if (s.warming) {
            const uint64_t target = s.warmSerial.load(std::memory_order_acquire);
            if (!target || !s.fence || s.fence->GetCompletedValue() < target) {
                s.setStatus("DXR water: preparing the level's ray scene");
                return false;
            }
            s.warming = false;
            logLine("the level's ray scene is ready (warm pass completed on the GPU)");
        }
        if (camera.orthographic) {
            s.setStatus("DXR water bypassed for orthographic camera");
            return false;
        }
        if (!color || !depth || !output || !std::isfinite(seconds))
            throw std::runtime_error("DXR requires complete finite frame inputs");
        D3D11_TEXTURE2D_DESC d{};
        color->GetDesc(&d);
        for (unsigned i = 0; i < 16; ++i)
            if (!std::isfinite(camera.currentViewToClip[i]) || !std::isfinite(camera.clipToCameraView[i]))
                throw std::runtime_error("DXR requires finite camera projection");
        for (unsigned i = 0; i < 3; ++i)
            if (!std::isfinite(camera.cameraPosition[i]) || !std::isfinite(camera.cameraRight[i]) ||
                !std::isfinite(camera.cameraUp[i]) || !std::isfinite(camera.cameraForward[i]))
                throw std::runtime_error("DXR requires finite camera basis");
        if (!std::isfinite(camera.nearPlane) || camera.nearPlane <= 0)
            throw std::runtime_error("DXR requires a positive near plane");
        auto validate = [&](ID3D11Texture2D* texture, DXGI_FORMAT format) {
            D3D11_TEXTURE2D_DESC t{};
            texture->GetDesc(&t);
            ComPtr<ID3D11Device> owner;
            texture->GetDevice(&owner);
            if (owner.Get() != s.d11.Get() || t.Width != d.Width || t.Height != d.Height || t.Format != format ||
                t.SampleDesc.Count != 1 || t.ArraySize != 1 || t.MipLevels != 1)
                throw std::runtime_error("DXR texture device/extent/format mismatch");
        };
        validate(color, DXGI_FORMAT_R16G16B16A16_FLOAT);
        validate(output, DXGI_FORMAT_R16G16B16A16_FLOAT);
        validate(depth, DXGI_FORMAT_R32_FLOAT);
        if (!s.staticPublishedValid)
            RayWater::shareStaticWorld(std::shared_ptr<const std::vector<Triangle>>(), 0, 0, 0);
        const auto& staticTriangles = *s.staticPublished;
        if (!output || !depth || triangles.size() + staticTriangles.size() > Impl::kTriangleBudget)
            throw std::runtime_error("DXR world input is incomplete or exceeds triangle budget");
        struct MaterialTexture {
            uint64_t identity;
            std::span<const uint32_t> pixels;
        };
        std::vector<MaterialTexture> allTextures;
        allTextures.reserve(textures.size() + (models ? models->textures.size() : 0));
        for (const auto& t : textures)
            allTextures.push_back({t.identity, t.pixels});
        // The model textures follow the frame's own textures. A slot is uploaded again whenever its occupant changes,
        // so with a base that moved with every new frame texture all ~200 model textures were re-uploaded at once (a
        // 17 to 27 ms pass while walking). The base moves in steps of kModelTextureStep; the gap holds one constant
        // texture, uploaded once (its identity never changes).
        {
            static const std::vector<uint32_t> placeholder(Texture::size * Texture::size, 0u);
            constexpr uint64_t kPlaceholderIdentity = 0x9e3779b97f4a7c15ull;
            constexpr size_t kModelTextureStep = 64;
            const size_t padded = (allTextures.size() + kModelTextureStep - 1) / kModelTextureStep * kModelTextureStep;
            if (padded + (models ? models->textures.size() : 0) <= Impl::kTextureBudget)
                while (allTextures.size() < padded)
                    allTextures.push_back({kPlaceholderIdentity, placeholder});
        }
        const uint32_t nativeTextureBase = uint32_t(allTextures.size());
        if (models)
            for (const auto& t : models->textures)
                allTextures.push_back({t->identity, t->pixels});
        size_t totalTriangles = triangles.size() + staticTriangles.size();
        if (models)
            for (const auto& m : models->meshes)
                totalTriangles += m->triangles.size();
        if (totalTriangles > Impl::kTriangleBudget || allTextures.size() > Impl::kTextureBudget) {
            s.setStatus("DXR scene exceeds geometry/material budget");
            return false;
        }
        if (models)
            for (const auto& source : models->instances) {
                if (source.mesh >= models->meshes.size())
                    throw std::runtime_error("DXR invalid native model instance");
                if (!std::isfinite(source.opacity))
                    throw std::runtime_error("DXR invalid native model opacity");
            }
        const bool frameWater =
            std::any_of(triangles.begin(), triangles.end(), [](const Triangle& t) { return t.water; });
        if (!frameWater && !s.staticPublishedWater && !options.shadows && !options.globalIllumination &&
            !options.materialReflections) {
            s.setStatus("DXR water bypassed: no verified water world geometry");
            return false;
        }
        for (const auto& texture : allTextures)
            if (texture.pixels.size() != Texture::size * Texture::size)
                throw std::runtime_error("DXR invalid material texture");
        if (!s.interop || d.Width != s.width || d.Height != s.height) {
            s.finish();
            s.drain(); // in-flight frames still use the old shared textures
            auto interop = std::make_shared<NrInterop>(s.device.Get(), d.Width, d.Height, s.d11.Get());
            {
                // Every value of the old fences has completed (drained above); the new ones start from zero.
                std::lock_guard lock(s.watchMutex);
                s.watchInterop = interop;
                s.watchPending.clear();
                s.watchProduced = s.watchConsumed = 0;
            }
            s.interop = std::move(interop);
            s.width = d.Width;
            s.height = d.Height;
            s.startWatchdog();
        }
        auto job = std::make_unique<Impl::Job>();
        // Texel uploads only for texture slots whose content changed since the previous pass.
        s.textureFingerprints.resize(allTextures.size());
        for (size_t i = 0; i < allTextures.size(); ++i) {
            const auto& texture = allTextures[i];
            uint64_t fingerprint = texture.identity;
            if (!fingerprint) {
                fingerprint = 14695981039346656037ull;
                for (auto pixel : texture.pixels) {
                    fingerprint ^= pixel;
                    fingerprint *= 1099511628211ull;
                }
            }
            if (s.textureFingerprints[i] == fingerprint)
                continue;
            s.textureFingerprints[i] = fingerprint;
            job->textureUploads.push_back({uint32_t(i), {texture.pixels.begin(), texture.pixels.end()}});
        }
        job->staticTriangles = s.staticPublished;
        job->staticGlossy = s.staticPublishedGlossy;
        job->staticGeometry = s.staticPublishedGeometry;
        job->staticAttributes = s.staticPublishedAttributes;
        job->changedKnown = s.pendingKnown;
        job->changedFrom = s.pendingFrom;
        if (s.pendingKnown) {
            std::sort(s.pendingChanged.begin(), s.pendingChanged.end());
            s.pendingChanged.erase(std::unique(s.pendingChanged.begin(), s.pendingChanged.end()),
                                   s.pendingChanged.end());
            job->changed.swap(s.pendingChanged);
        }
        s.pendingChanged.clear();
        s.pendingFrom = s.staticPublishedAttributes;
        s.pendingKnown = true;
        job->models = std::move(models);
        job->textureCount = uint32_t(allTextures.size());
        job->nativeTextureBase = nativeTextureBase;
        job->camera = camera;
        job->seconds = seconds;
        job->reflections = reflections;
        job->options = options;
        if (options.diagnosticDump)
            job->diagnosticDump = options.diagnosticDump;
        job->options.diagnosticDump = nullptr;
        job->width = d.Width;
        job->height = d.Height;
        job->cpuCache = runtimeFlags().rayCpuCache;
        job->modelReuse = runtimeFlags().rayModelReuse;
        job->checkCache = runtimeFlags().rayCpuCacheCheck;
        job->worldCache = runtimeFlags().rayWorldCache;
        job->packedTextures = runtimeFlags().rayPackedTextures;
        job->stableUpload = runtimeFlags().rayStableUpload;
        job->coverageDebug = runtimeFlags().waterCoverageDebug;
        // D3D11 side, in this frame's order: the inputs are copied before the D3D12 queue reads them, and later
        // D3D11 work waits on the GPU for the pass result before the output is copied back.
        // GSR_VERTEX_SURFACE=gpu: the kernel writes this pass's GPU-built frame triangles before the inputs are
        // produced (the D3D12 queue waits for that signal before it reads them).
        if (gpu && gpu->slots && gpu->write && !s.gpuSharedFailed) {
            const GpuSurfaceLayout layout{gpu->slots};
            if (totalTriangles + gpu->slots > Impl::kTriangleBudget) {
                static bool warned = false;
                if (!warned)
                    logLine("GPU-built frame triangles exceed the triangle budget; this pass leaves them out");
                warned = true;
            } else {
                auto& target = s.gpuShared[s.gpuSharedNext];
                s.gpuSharedNext ^= 1;
                const Point origin{camera.cameraPosition[0], camera.cameraPosition[1], camera.cameraPosition[2]};
                if (s.sharedSurfaces(target, layout.rows()) &&
                    gpu->write(target.view.Get(), target.texture.Get(), origin, uint32_t(allTextures.size()))) {
                    job->gpuSurfaces = target.resource;
                    job->gpuSlots = gpu->slots;
                }
            }
        }
        job->produced = s.interop->produce11({color, nullptr, nullptr, depth});
        job->consumed = s.interop->reserve11(output);
        job->triangles.swap(triangles);
        stage.reset();
        const UINT64 consumed = job->consumed;
        const bool traced = consumed <= Impl::kTracedPasses || runtimeFlags().waterLog;
        if (traced)
            logLine(
                "pass %llu queued: %ux%u, %zu frame (+%u GPU slots) + %zu resident triangles (%zu total), %zu model "
                "instances, %zu material textures (%zu changed), water=%d reflections=%d shadows=%d",
                (unsigned long long)consumed, d.Width, d.Height, job->triangles.size(), job->gpuSlots,
                staticTriangles.size(), totalTriangles, job->models ? job->models->instances.size() : size_t(0),
                allTextures.size(), job->textureUploads.size(), int(options.water), int(reflections),
                int(options.shadows));
        s.watchQueued(job->produced, consumed);
        // The pass thread owns the job (and so the signal) before D3D11 waits on it: a driver that waits on the
        // CPU for a shared fence would otherwise block the only thread that can let the signal happen.
        stage.emplace(s.cpuProfile, CpuProfile::RayEnqueue);
        // Present plain raster while a new resident mesh warms up. Animated heights still rebuild the ray geometry,
        // and their passes follow the normal wait so the level keeps its ray lighting.
        const bool warm = runtimeFlags().rayWarmStart && !s.synchronous && !staticTriangles.empty() &&
                          s.staticPublishedTopology != s.lastJobTopology;
        job->warm = warm;
        if (warm)
            s.warmSerial.store(0, std::memory_order_release);
        if (!s.enqueue(std::move(job), triangles))
            return false; // abandoned by the watchdog: nothing will signal this value, so D3D11 must not wait for it
        s.lastJobTopology = s.staticPublishedTopology;
        if (warm) {
            s.warming = true;
            s.setStatus("DXR water: preparing the level's ray scene");
            if (traced)
                logLine("pass %llu: warm start, D3D11 does not wait for it", (unsigned long long)consumed);
            return false;
        }
        stage.emplace(s.cpuProfile, CpuProfile::RayConsume);
        s.interop->consume11(output, consumed);
        stage.reset();
        if (traced)
            logLine("pass %llu: D3D11 waits for it on the GPU", (unsigned long long)consumed);
        return true;
    } catch (const std::exception& e) {
        s.fault(e.what());
        return false;
    }
}
// ---- one pass on the pass thread ----
//
// execute() runs the stages of a pass in order. Each stage is one function and sets passStage (run() has already set
// kPacking), which the watchdog reports when a pass hangs. The state the stages hand on lives in a PassWork.
// render() bypassed passes without water or shadows before queuing them.
void RayWater::Impl::execute(Job& job) {
    auto& s = *this;
    PassWork w;
    w.origin = {job.camera.cameraPosition[0], job.camera.cameraPosition[1], job.camera.cameraPosition[2]};
    w.pruneRejected = runtimeFlags().rayPruneRejected;
    w.classifyNativeOpaque = runtimeFlags().rayNativeOpaque;
    w.validatedFrame = !w.pruneRejected || hasValidatedOpaque(job.triangles);
    retireModelsOfOldLevel(job.models.get());
    {
        CpuProfile::Scope profile(s.threadProfile, CpuProfile::RayPack);
        packGeometry(job, w); // kPacking
    }
    s.passStats.step(PassStats::kModels);
    Frame* frame = nullptr;
    {
        CpuProfile::Scope profile(s.threadProfile, CpuProfile::RayWait);
        frame = &waitForFrameSlot(); // kWaitingSlot
    }
    {
        CpuProfile::Scope profile(s.threadProfile, CpuProfile::RayUpload);
        uploadPass(job, w, *frame); // kUploading
    }
    s.passStats.stagingBytes = w.stagingBytes;
    s.passStats.step(PassStats::kUpload);
    {
        CpuProfile::Scope profile(s.threadProfile, CpuProfile::RayBuild);
        recordPass(job, w, *frame); // kRecording
        submitPass(job, w, *frame); // kSubmitted
    }
}

// Resource/topology IDs are level-local: a new level drops every per-model cache.
void RayWater::Impl::retireModelsOfOldLevel(const SceneModels* models) {
    auto& s = *this;
    if (models && s.modelLevel != models->level) {
        // Keep old GPU allocations alive until a later queued frame's completion fence; CPU normal/material state may
        // be discarded immediately on this ordered worker.
        for (auto& [identity, mesh] : s.nativeMeshes)
            if (mesh.blas)
                s.retiredModelResources.push_back(std::move(mesh.blas));
        for (auto& [topology, slots] : s.deformables)
            for (auto& slot : slots)
                if (slot.blas)
                    s.retiredModelResources.push_back(std::move(slot.blas));
        s.nativeMeshes.clear();
        s.modelWelds.clear();
        s.deformables.clear();
        s.materialFlags.clear();
        s.modelAlphaCoverage = {};
        ++s.materialGeneration;
        s.modelLevel = models->level;
    }
}

// ---- stage kPacking: the pass's geometry and material attributes on the CPU
void RayWater::Impl::packGeometry(Job& job, PassWork& w) {
    auto& s = *this;
    {
        CpuProfile::Scope profile(s.threadProfile, CpuProfile::RayTriangles);
        const bool rebuildStatic = packStaticPositions(job, w);
        packStaticMaterials(job, w);
        w.staticTotal = s.staticCounts[0] + s.staticCounts[1] + s.staticCounts[2];
        s.passStats.rebase = rebuildStatic ? (s.rebaseReuse ? 2 : 1) : 0;
        s.passStats.step(PassStats::kStatic);
        const bool staticWaterVisible = s.staticCounts[1] || (s.staticCounts[2] && !job.options.requireWaterCoverage);
        // Unvalidated frame geometry is excluded by the land ray masks. Only water reflections can see it.
        if (!w.validatedFrame && !job.triangles.empty() && !staticWaterVisible && !job.gpuSlots &&
            job.diagnosticDump.empty() && runtimeFlags().raySkipUnusedFrame &&
            std::none_of(job.triangles.begin(), job.triangles.end(), [](const Triangle& t) { return t.water; })) {
            w.omittedFrameTriangles = uint32_t(job.triangles.size());
            job.triangles.clear();
        }
        prepareDynamicAttributes(job, w);
    }
    // GSR_RAY_PARALLEL_PACK: the frame triangles on a second thread while this one packs the models.
    struct FramePack {
        motion::ModelWorker& worker;
        std::exception_ptr error;
        ~FramePack() { worker.finish(); } // the task uses this pass's state: never unwind past it
    } framePack{s.packWorker, {}};
    w.parallelPack = job.stableUpload && job.models && (runtimeFlags().rayParallelPack || job.options.parallelPack) &&
                     !dlssGpuToggledOff(true);
    if (w.parallelPack)
        s.packWorker.submit([&] {
            try {
                packFrameTriangles(job, w);
            } catch (...) {
                framePack.error = std::current_exception();
            }
        });
    else {
        CpuProfile::Scope profile(s.threadProfile, CpuProfile::RayTriangles);
        packFrameTriangles(job, w);
    }
    s.passStats.step(PassStats::kFrame);
    {
        CpuProfile::Scope profile(s.threadProfile, CpuProfile::RayModelAttributes);
        packModelMeshes(job, w);
    }
    s.passStats.step(PassStats::kModels);
    if (w.parallelPack) {
        s.packWorker.finish();
        if (framePack.error)
            std::rethrow_exception(framePack.error);
        s.passStats.step(PassStats::kFrame); // the rest of the frame triangles
    }
    CpuProfile::Scope profile(s.threadProfile, CpuProfile::RayModelAttributes);
    layoutDynamicAttributes(job, w);
}

// Static world: rebuilt on a new level/geometry, or when the camera has moved far from the BLAS base (positions are
// stored relative to that base to keep float precision near the camera). True: rebuilt this pass (staticPositions).
bool RayWater::Impl::packStaticPositions(Job& job, PassWork& w) {
    auto& s = *this;
    const std::span<const Triangle> staticTriangles = job.staticTriangleSpan();
    const uint64_t staticGeometryInput = job.staticGeometry;
    const bool checkCache = job.checkCache;
    const Point origin = w.origin;
    const auto offset = sub(origin, s.staticBase);
    const bool rebuildStatic =
        !staticTriangles.empty() &&
        (s.staticGeometry != staticGeometryInput || (!s.staticBlas[0] && !s.staticBlas[1] && !s.staticBlas[2]) ||
         length(offset) > runtimeFlags().rayRebaseDistance);
    if (staticTriangles.empty()) {
        s.staticCounts[0] = s.staticCounts[1] = s.staticCounts[2] = 0;
        s.staticTextured = 0;
        s.staticNativeTestedCount = 0;
        s.staticGeometry = s.staticAttributes = ~0ull;
        s.staticTextureCount = ~size_t(0);
        s.staticAttributeData.clear();
        s.staticNormals.clear();
        s.staticSlot.clear();
        s.staticPacked.reset();
    } else if (rebuildStatic) {
        if (s.staticGeometry != staticGeometryInput || s.staticSlot.size() != staticTriangles.size()) {
            // The resident terrain grid shares exact corner positions, so welding recovers its smooth shading.
            s.staticNormals.clear();
            smoothNormals(
                staticTriangles.size(),
                [&](size_t i, Point(&p)[3]) { std::copy(staticTriangles[i].p, staticTriangles[i].p + 3, p); },
                s.staticNormals);
            s.staticSlot.assign(staticTriangles.size(), 0);
            uint32_t slot = 0;
            for (unsigned g = 0; g < 3; ++g) {
                const uint32_t first = slot;
                for (size_t i = 0; i < staticTriangles.size(); ++i)
                    if (group(staticTriangles[i]) == g)
                        s.staticSlot[i] = slot++;
                s.staticSlotFirst[g] = first;
                s.staticSlotCount[g] = slot - first;
            }
            s.staticPacked.reset();
            s.staticAttributes = ~0ull; // group order may have changed
        }
        {
            const uint32_t mode = runtimeFlags().rayRebaseReuse;
            s.rebaseReuse = mode == 1 || (mode == 2 && (++s.rebaseCount & 1));
        }
        s.staticBase = origin;
        // Camera-relative positions in instance group order. The slot table already holds that order, so one
        // pass writes each triangle where the three group passes below would put it (same values, same order);
        // they only run when a triangle's group no longer matches its slot.
        auto& positionData = s.staticPositionData;
        bool slotted = s.rebaseReuse && s.staticSlot.size() == staticTriangles.size();
        if (slotted) {
            positionData.resize(staticTriangles.size() * 3);
            uint32_t counts[3]{};
            for (size_t i = 0; i < staticTriangles.size(); ++i) {
                const Triangle& tri = staticTriangles[i];
                const unsigned g = group(tri);
                const uint32_t slot = s.staticSlot[i];
                if (slot - s.staticSlotFirst[g] >= s.staticSlotCount[g]) {
                    slotted = false;
                    break;
                }
                Point* out = &positionData[size_t(slot) * 3];
                for (unsigned j = 0; j < 3; ++j)
                    out[j] = sub(tri.p[j], origin);
                ++counts[g];
            }
            if (slotted)
                for (unsigned g = 0; g < 3; ++g)
                    s.staticCounts[g] = counts[g];
        }
        const auto groupPass = [&](std::vector<Point>& out, uint32_t(&outCounts)[3]) {
            out.clear();
            out.reserve(staticTriangles.size() * 3);
            for (unsigned g = 0; g < 3; ++g) {
                outCounts[g] = 0;
                for (const auto& tri : staticTriangles)
                    if (group(tri) == g) {
                        for (const auto& p : tri.p)
                            out.push_back(sub(p, origin));
                        ++outCounts[g];
                    }
            }
        };
        if (!slotted) {
            if (!s.rebaseReuse)
                std::vector<Point>().swap(positionData); // as before: fresh memory for every rebuild
            groupPass(positionData, s.staticCounts);
        } else if (checkCache) {
            std::vector<Point> reference;
            uint32_t referenceCounts[3];
            groupPass(reference, referenceCounts);
            if (std::memcmp(referenceCounts, s.staticCounts, sizeof(referenceCounts)) ||
                reference.size() != positionData.size() ||
                std::memcmp(reference.data(), positionData.data(), reference.size() * sizeof(Point)))
                throw std::runtime_error("DXR static rebase positions differ from the group passes");
        }
        w.staticPositions = std::span<const Point>(positionData);
        s.staticGeometry = staticGeometryInput;
    }
    return rebuildStatic;
}

// The static world's material attributes, repacked where they changed.
void RayWater::Impl::packStaticMaterials(Job& job, const PassWork& w) {
    auto& s = *this;
    const std::span<const Triangle> staticTriangles = job.staticTriangleSpan();
    const uint64_t staticAttributeInput = job.staticAttributes;
    const size_t textureCount = job.textureCount;
    const bool checkCache = job.checkCache;
    const bool classifyNativeOpaque = w.classifyNativeOpaque;
    if (staticTriangles.empty() || (s.staticAttributes == staticAttributeInput && s.staticTextureCount == textureCount))
        return;
    // Material projections change a few layers at a time (most frames while the camera moves): repack only
    // the triangles that differ from the last packed snapshot or whose texture index crosses the texture count.
    const std::vector<Triangle>* previous =
        s.staticPacked && s.staticPacked->size() == staticTriangles.size() &&
                s.staticAttributeData.size() == staticTriangles.size() * kTriangleAttributes
            ? s.staticPacked.get()
            : nullptr;
    if (!previous) {
        s.staticAttributeData.assign(staticTriangles.size() * kTriangleAttributes, Attribute{});
        s.staticTextured = 0;
        s.staticNativeTestedCount = 0;
        s.staticUploaded = false;
    }
    const size_t oldTextures = previous ? s.staticTextureCount : 0;
    std::vector<Attribute> packed;
    std::vector<uint32_t> dirty;
    const auto repack = [&](size_t i) {
        const Triangle& t = staticTriangles[i];
        const uint32_t slot = s.staticSlot[i];
        const bool nativeSlot = classifyNativeOpaque && slot < s.staticSlotCount[0];
        if (previous) {
            const Triangle& old = (*previous)[i];
            if (std::memcmp(&old, &t, sizeof(Triangle)) == 0 && (t.texture < oldTextures) == (t.texture < textureCount))
                return;
            s.staticTextured -= old.texture < oldTextures ? 1u : 0u;
            s.staticNativeTestedCount -= nativeSlot && !nativeTriangleIsOpaque(old);
        }
        packed.clear();
        s.staticTextured += packAttributes(t, textureCount, packed, &s.staticNormals[i * 3]);
        s.staticNativeTestedCount += nativeSlot && !nativeTriangleIsOpaque(t);
        std::copy(packed.begin(), packed.end(), s.staticAttributeData.begin() + size_t(slot) * kTriangleAttributes);
        if (previous)
            dirty.push_back(slot);
    };
    // The renderer names the triangles whose projection changed since the version packed last (resident scene
    // change log): with the same texture count only those can differ, so the other ~140,000 are not compared.
    if (previous && job.changedKnown && job.changedFrom == s.staticAttributes && oldTextures == textureCount) {
        for (const uint32_t i : job.changed)
            if (i < staticTriangles.size())
                repack(i);
    } else {
        for (size_t i = 0; i < staticTriangles.size(); ++i)
            repack(i);
    }
    if (s.staticUploaded && !dirty.empty()) {
        // Slot ranges to upload; nearby runs merge so the copy count stays small.
        std::sort(dirty.begin(), dirty.end());
        for (const auto slot : dirty)
            if (!s.staticDirty.empty() && slot <= s.staticDirty.back().second + 64)
                s.staticDirty.back().second = std::max(s.staticDirty.back().second, slot + 1);
            else
                s.staticDirty.push_back({slot, slot + 1});
    }
    s.staticPacked = job.staticTriangles;
    s.staticAttributes = staticAttributeInput;
    s.staticTextureCount = textureCount;
    if (checkCache) {
        std::vector<Attribute> reference(s.staticAttributeData.size()), one;
        uint32_t referenceTextured = 0;
        uint32_t referenceNativeTested = 0;
        for (size_t i = 0; i < staticTriangles.size(); ++i) {
            one.clear();
            referenceTextured += packAttributes(staticTriangles[i], textureCount, one, &s.staticNormals[i * 3]);
            referenceNativeTested += classifyNativeOpaque && s.staticSlot[i] < s.staticSlotCount[0] &&
                                     !nativeTriangleIsOpaque(staticTriangles[i]);
            std::copy(one.begin(), one.end(), reference.begin() + size_t(s.staticSlot[i]) * kTriangleAttributes);
        }
        if (referenceTextured != s.staticTextured || referenceNativeTested != s.staticNativeTestedCount ||
            std::memcmp(reference.data(), s.staticAttributeData.data(), reference.size() * sizeof(Attribute)))
            throw std::runtime_error("DXR static material repack differs from a full pack");
    }
}

// What the frame triangles and the models are packed into: the buffers, and the materials' current generation.
void RayWater::Impl::prepareDynamicAttributes(Job& job, PassWork& w) {
    auto& s = *this;
    const auto& triangles = job.triangles;
    const SceneModels* models = job.models.get();
    const bool cpuCache = job.cpuCache;
    size_t totalTriangles = triangles.size() + job.staticTriangleSpan().size();
    if (models)
        for (const auto& m : models->meshes)
            totalTriangles += m->triangles.size();
    w.positions = cpuCache ? &s.cpuPositions : &w.temporaryPositions;
    w.colors = cpuCache ? &s.cpuMaterials : &w.temporaryColors;
    auto& positions = *w.positions;
    auto& colors = *w.colors;
    // GSR_RAY_STABLE_UPLOAD: the dynamic attributes are laid out [native models][frame triangles] instead of
    // [frame triangles][native models], so a change of the frame's triangle count no longer moves (and re-uploads)
    // the ~12 MB of model attributes; the shader finds every triangle's attributes through its instance ID.
    const bool stableUpload = job.stableUpload;
    w.frameColors = !stableUpload ? &colors : cpuCache ? &s.cpuFrameMaterials : &w.temporaryFrameColors;
    auto& frameColors = *w.frameColors;
    positions.clear();
    w.reuseAttributes = models && cpuCache && stableUpload && runtimeFlags().rayUploadCache &&
                        runtimeFlags().rayAttributeReuse && !dlssGpuToggledOff();
    if (!w.reuseAttributes)
        colors.clear();
    if (!w.reuseAttributes || !s.attributeSlotsCurrent)
        s.attributeSlots.clear();
    s.attributeSlotsCurrent = false; // until this pass's attributes are in the mirror (uploadMaterials)
    s.attributeChanges.clear();
    frameColors.clear();
    positions.reserve(triangles.size() * 3);
    colors.reserve((totalTriangles - job.staticTriangleSpan().size()) * kTriangleAttributes);
    w.alphaCoverage = s.modelAlphaCoverage.update(models);
    if (cpuCache) {
        // Material attributes depend on flags, texture-table indices and
        // immutable mesh data, not on instance transforms or lighting. A new
        // texture base (frame texture count) only moves the texture indices.
        std::vector<uint32_t> flags;
        if (models) {
            flags.reserve(models->textures.size() * 3);
            for (size_t index = 0; index < models->textures.size(); ++index) {
                const auto& t = models->textures[index];
                flags.push_back(t->flags);
                flags.push_back(uint32_t(surface::packRayMaterial(t->roughness, t->reflectance)));
                flags.push_back(w.alphaCoverage[index]);
            }
        }
        if (flags != s.materialFlags) {
            s.materialFlags = std::move(flags);
            ++s.materialGeneration;
        }
    }
}

// Per-frame (dynamic) triangles, camera relative, into the positions and attributes prepared above. May run beside
// packModelMeshes: with GSR_RAY_STABLE_UPLOAD the two write different buffers.
void RayWater::Impl::packFrameTriangles(const Job& job, PassWork& w) {
    auto& s = *this;
    const auto& triangles = job.triangles;
    const size_t textureCount = job.textureCount;
    const bool checkCache = job.checkCache;
    const Point origin = w.origin;
    auto& positions = *w.positions;
    auto& frameColors = *w.frameColors;
    uint32_t(&counts)[3] = w.counts;
    const auto originalPack = [&](auto& positions, auto& colors, auto& counts) {
        uint32_t texturedTriangles = 0;
        for (unsigned g = 0; g < 3; ++g)
            for (const auto& tri : triangles)
                if (group(tri) == g) {
                    for (const auto& p : tri.p)
                        positions.push_back(sub(p, origin));
                    texturedTriangles += packAttributes(tri, textureCount, colors);
                    ++counts[g];
                }
        return texturedTriangles;
    };
    if (job.worldCache) {
        w.texturedFrameTriangles = s.worldCache.append(triangles, origin, textureCount, positions, frameColors, counts);
        if (checkCache) {
            std::vector<Point> referencePositions;
            std::vector<Attribute> referenceColors;
            uint32_t referenceCounts[3]{};
            const auto referenceTextured = originalPack(referencePositions, referenceColors, referenceCounts);
            if (referenceTextured != w.texturedFrameTriangles || std::memcmp(counts, referenceCounts, sizeof(counts)) ||
                referencePositions.size() != positions.size() || referenceColors.size() != frameColors.size() ||
                std::memcmp(referencePositions.data(), positions.data(), positions.size() * sizeof(Point)) ||
                std::memcmp(referenceColors.data(), frameColors.data(), frameColors.size() * sizeof(Attribute)))
                throw std::runtime_error("DXR world cache differs from original packing");
        }
    } else
        w.texturedFrameTriangles = originalPack(positions, frameColors, counts);
}

// The native models' attributes (cached per mesh with cpuCache), in model order after the frame triangles.
void RayWater::Impl::packModelMeshes(Job& job, PassWork& w) {
    auto& s = *this;
    const SceneModels* models = job.models.get();
    const uint32_t nativeTextureBase = job.nativeTextureBase;
    const bool cpuCache = job.cpuCache, checkCache = job.checkCache;
    auto& colors = *w.colors;
    const std::span<const uint32_t> alphaCoverage = w.alphaCoverage;
    if (models)
        w.modelOffsets.reserve(models->meshes.size());
    if (!models)
        return;
    // GSR_RAY_ATTRIBUTE_REUSE: the mesh's attributes at the next place, copied unless they stand there already. The
    // slots of a pass follow each other without gaps, so a copy never overwrites a slot that is kept.
    const auto placeAttributes = [&](const Impl::NativeMesh& mesh) {
        const Impl::AttributeSlot slot{mesh.attributeVersion, w.modelAttributes, mesh.attributes.size()};
        const size_t index = w.modelOffsets.size() - 1, end = slot.first + slot.count;
        w.modelAttributes = end;
        if (index < s.attributeSlots.size() && s.attributeSlots[index] == slot)
            return;
        if (colors.size() < end)
            colors.resize(end);
        std::copy(mesh.attributes.begin(), mesh.attributes.end(), colors.begin() + slot.first);
        if (index < s.attributeSlots.size())
            s.attributeSlots[index] = slot;
        else
            s.attributeSlots.push_back(slot);
        if (!s.attributeChanges.empty() && s.attributeChanges.back().second == slot.first)
            s.attributeChanges.back().second = end;
        else
            s.attributeChanges.emplace_back(slot.first, end);
    };
    for (const auto& model : models->meshes) {
        const size_t placed = w.reuseAttributes ? w.modelAttributes : colors.size();
        w.modelOffsets.push_back(w.staticTotal + uint32_t(placed / kTriangleAttributes));
        w.usedMeshes.insert(model->identity);
        w.usedTopologies.insert(model->topology);
        // cache: the mesh's entry when its geometry is unchanged since its attributes were last built. Its
        // welded normals depend only on the geometry and the welds (not on materials), so a material generation
        // change (GSR_RAY_STABLE_UPLOAD) reuses them instead of welding and smoothing again.
        const auto buildAttributes = [&](std::vector<Attribute>& target, NativeMesh* cache = nullptr) {
            const auto corners = [&](size_t i, Point(&p)[3]) {
                for (unsigned j = 0; j < 3; ++j) {
                    const auto& v = model->triangles[i].position[j];
                    p[j] = {v[0], v[1], v[2]};
                }
            };
            CornerWelds unshared;
            auto& welds = model->topology ? s.modelWelds[model->topology] : unshared;
            uint64_t weldVersion = 0; // which welds the normals come from (0: this mesh's own corners)
            if (welds.corners.size() != model->triangles.size() * 3 || welds.collapsed) {
                weldCorners(model->triangles.size(), corners, welds);
                if (model->topology)
                    s.modelWeldVersions[model->topology] = ++s.weldSerial;
            }
            if (model->topology)
                weldVersion = s.modelWeldVersions[model->topology];
            const bool reuse = cache && cache->normalsValid && cache->normalWelds == weldVersion &&
                               cache->normalsPacked == job.modelReuse && !welds.collapsed;
            std::vector<Point> ownNormals;
            std::vector<float> ownPacked;
            auto& normals = cache ? cache->normals : ownNormals;
            auto& packedNormals = cache ? cache->packedNormals : ownPacked;
            if (!reuse) {
                normals.clear();
                packedNormals.clear();
                smoothNormals(model->triangles.size(), corners, welds, normals);
                if (job.modelReuse)
                    packCornerNormals(welds, normals, packedNormals);
                if (cache) {
                    cache->normalsValid = true;
                    cache->normalWelds = weldVersion;
                    cache->normalsPacked = job.modelReuse;
                }
            }
            return packModelAttributes(*model, *models, nativeTextureBase, normals, target, packedNormals,
                                       alphaCoverage);
        };
        if (cpuCache) {
            auto& cached = s.nativeMeshes[model->identity];
            const bool unchanged =
                cached.attributeSource == model ||
                (job.modelReuse && cached.attributeSource && sameModelGeometry(*cached.attributeSource, *model));
            if (!unchanged || cached.attributeGeneration != s.materialGeneration) {
                cached.attributes.clear();
                cached.attributes.reserve(model->triangles.size() * kTriangleAttributes);
                if (!unchanged)
                    cached.normalsValid = false;
                cached.texturedTriangles = buildAttributes(cached.attributes, job.stableUpload ? &cached : nullptr);
                ++s.passStats.attributeBuilds;
                cached.attributeSource = model;
                cached.attributeGeneration = s.materialGeneration;
                cached.attributeBase = nativeTextureBase;
                cached.attributeVersion = ++s.attributeSerial;
            } else if (cached.attributeBase != nativeTextureBase) {
                rebaseModelAttributes(*model, *models, nativeTextureBase, cached.attributes);
                cached.attributeBase = nativeTextureBase;
                cached.attributeVersion = ++s.attributeSerial;
            }
            cached.attributeSource = model;
            if (checkCache) {
                std::vector<Attribute> reference;
                reference.reserve(model->triangles.size() * kTriangleAttributes);
                const auto count = buildAttributes(reference);
                if (count != cached.texturedTriangles || reference.size() != cached.attributes.size() ||
                    (!reference.empty() &&
                     std::memcmp(reference.data(), cached.attributes.data(), reference.size() * sizeof(reference[0]))))
                    throw std::runtime_error("ray CPU material cache differs from uncached attributes");
            }
            if (w.reuseAttributes)
                placeAttributes(cached);
            else
                colors.insert(colors.end(), cached.attributes.begin(), cached.attributes.end());
            w.texturedTriangles += cached.texturedTriangles;
        } else
            w.texturedTriangles += buildAttributes(colors);
    }
}

// Where the frame triangles' and the GPU-built triangles' attributes go in the dynamic attributes, and the totals.
void RayWater::Impl::layoutDynamicAttributes(Job& job, PassWork& w) {
    auto& s = *this;
    const SceneModels* models = job.models.get();
    const bool cpuCache = job.cpuCache, checkCache = job.checkCache;
    const bool stableUpload = job.stableUpload;
    const uint32_t staticTotal = w.staticTotal;
    auto& colors = *w.colors;
    const auto& frameColors = *w.frameColors;
    const uint32_t(&counts)[3] = w.counts;
    // Attribute slot of the first frame triangle: after the models with GSR_RAY_STABLE_UPLOAD, else after the
    // static world (the models follow the frame triangles).
    const size_t modelEnd = w.reuseAttributes ? w.modelAttributes : colors.size();
    w.frameBase = stableUpload ? staticTotal + uint32_t(modelEnd / kTriangleAttributes) : staticTotal;
    const uint32_t frameBase = w.frameBase;
    if (w.reuseAttributes) {
        s.attributeSlots.resize(models->meshes.size());
        colors.resize(modelEnd + frameColors.size());
        std::copy(frameColors.begin(), frameColors.end(), colors.begin() + modelEnd);
        s.attributeChanges.emplace_back(modelEnd, colors.size());
    } else if (stableUpload)
        colors.insert(colors.end(), frameColors.begin(), frameColors.end());
    // GSR_VERTEX_SURFACE=gpu: the GPU-built frame triangles' attributes follow all dynamic attributes.
    w.gpuBase = staticTotal + uint32_t(colors.size() / kTriangleAttributes);
    w.gpuSlots = job.gpuSurfaces && w.gpuBase + job.gpuSlots <= Impl::kTriangleBudget ? job.gpuSlots : 0;
    if (checkCache) {
        // The shader reads a triangle's attributes at its instance ID plus its primitive index: every frame
        // triangle and every model mesh must find exactly its own attributes there, in either layout.
        const auto at = [&](uint32_t slot) { return colors.data() + size_t(slot - staticTotal) * kTriangleAttributes; };
        const size_t frameAttributes = size_t(counts[0] + counts[1] + counts[2]) * kTriangleAttributes;
        bool same = frameBase >= staticTotal &&
                    size_t(frameBase - staticTotal) * kTriangleAttributes + frameAttributes <= colors.size();
        if (same && stableUpload)
            same = std::memcmp(at(frameBase), frameColors.data(), frameAttributes * sizeof(Attribute)) == 0;
        if (same && models && cpuCache)
            for (size_t m = 0; m < models->meshes.size() && same; ++m) {
                const auto& attributes = s.nativeMeshes[models->meshes[m]->identity].attributes;
                same = size_t(w.modelOffsets[m] - staticTotal) * kTriangleAttributes + attributes.size() <=
                           colors.size() &&
                       (attributes.empty() || std::memcmp(at(w.modelOffsets[m]), attributes.data(),
                                                          attributes.size() * sizeof(Attribute)) == 0);
            }
        if (!same)
            throw std::runtime_error("DXR dynamic attribute layout does not match the instance IDs");
    }
    if (cpuCache && checkCache && (++s.checkedFrames == 1 || s.checkedFrames % 60 == 0))
        std::fprintf(stderr,
                     "[ray-cpu-cache] frames=%llu world/materials compared byte-for-byte, zero mismatches; world "
                     "blocks rebuilt=%zu/%zu\n",
                     (unsigned long long)s.checkedFrames, s.worldCache.rebuiltBlocks(), s.worldCache.blockCount());
    w.texturedTriangles += w.texturedFrameTriangles + s.staticTextured;
    for (unsigned g = 0; g < 3; ++g)
        w.totalCounts[g] = counts[g] + s.staticCounts[g];
}

// ---- stage kWaitingSlot: a frame slot whose previous use the GPU has finished
RayWater::Impl::Frame& RayWater::Impl::waitForFrameSlot() {
    auto& s = *this;
    s.setStage(kWaitingSlot);
    auto& frame = s.acquire();
    s.passStats.step(PassStats::kWait);
    for (auto& resource : s.retiredModelResources)
        frame.retired.push_back(std::move(resource));
    s.retiredModelResources.clear();
    return frame;
}

// ---- stage kUploading: materials, positions and the pass constants into the frame's upload buffers
void RayWater::Impl::uploadPass(Job& job, PassWork& w, Frame& frame) {
    auto& s = *this;
    s.setStage(kUploading);
    uploadMaterials(job, w, frame);
    const auto& positions = *w.positions;
    if (!positions.empty())
        s.upload(frame.vertices, positions.data(), positions.size() * sizeof(Point), frame.retired);
    if (!w.staticPositions.empty()) {
        // Only the static BLAS builds read this buffer. Once the pass that last built from it has completed on
        // the GPU, a rebase writes the new positions into it instead of allocating another 5 MB upload buffer.
        const bool reuse =
            s.rebaseReuse && s.staticVertices.resource && s.fence->GetCompletedValue() >= s.staticVerticesFence;
        if (!reuse) {
            if (s.staticVertices.resource)
                frame.retired.push_back(s.staticVertices.resource);
            s.staticVertices = {};
        }
        s.upload(s.staticVertices, w.staticPositions.data(), w.staticPositions.size() * sizeof(Point), frame.retired);
        s.staticVerticesFence = s.serial + 1; // this pass's completion value (submitted() below)
    }
    buildParameters(job, w);
    mapWaterTiles(job, w);
    if (!job.diagnosticDump.empty())
        writeDiagnosticDump(job, w);
    // The pass constants, then the water map (cbuffer WaterTiles): x = use, y = groups per row, then the bits.
    const auto& words = s.waterTiles.words();
    const uint32_t info[4] = {w.waterTiles, s.waterTiles.columns()};
    const size_t bits = w.waterTiles != kTilesOff ? words.size() * sizeof(words[0]) : 0;
    s.constantData.assign(sizeof(w.params) + ((sizeof(info) + bits + 255) & ~size_t(255)), 0);
    std::memcpy(s.constantData.data(), &w.params, sizeof(w.params));
    std::memcpy(s.constantData.data() + sizeof(w.params), info, sizeof(info));
    if (bits)
        std::memcpy(s.constantData.data() + sizeof(w.params) + sizeof(info), words.data(), bits);
    s.upload(frame.constants, s.constantData.data(), s.constantData.size(), frame.retired);
}

// GSR_RAY_WATER_TILES: the groups of the composition that can show water (ray_water_tiles.h). Only when the drawn
// water decides alone what is water: its triangles are then this frame's group 1.
void RayWater::Impl::mapWaterTiles(const Job& job, PassWork& w) {
    auto& s = *this;
    w.waterTiles = kTilesOff;
    const bool check = job.coverageDebug == kWaterMapDebug;
    const bool on = runtimeFlags().rayWaterTiles && job.options.waterTiles;
    if ((!on && !check) || !s.dryComposePipeline || (job.coverageDebug && !check) ||
        !job.options.requireWaterCoverage || s.staticCounts[1] || !w.counts[1] || (w.params.effects[3] & 224u))
        return;
    if (dlssGpuToggledOff() && !check)
        return;
    const auto& positions = *w.positions;
    const size_t first = size_t(w.counts[0]) * 3, end = first + size_t(w.counts[1]) * 3;
    WaterTiles::Camera camera;
    camera.projection = w.params.projection;
    camera.right = w.params.right;
    camera.up = w.params.up;
    camera.forward = w.params.forward;
    camera.nearPlane = w.params.limits[0];
    camera.jitter[0] = w.params.jitter[0];
    camera.jitter[1] = w.params.jitter[1];
    if (end > positions.size() || !s.waterTiles.reset(job.width, job.height, camera))
        return;
    for (size_t i = first; i < end; i += 3)
        s.waterTiles.mark(&positions[i].x, &positions[i + 1].x, &positions[i + 2].x);
    w.waterTiles = check ? kTilesShown : kTilesUsed;
}

// Materials live in GPU memory. Layout: [static world][native models][frame triangles] attributes (frame triangles
// before the models without GSR_RAY_STABLE_UPLOAD), then texture texels at a fixed offset. Only changed ranges are
// copied from this frame's upload buffer: this plans the copies (recorded in recordPass) and fills the staging buffer.
void RayWater::Impl::uploadMaterials(Job& job, PassWork& w, Frame& frame) {
    auto& s = *this;
    const bool checkCache = job.checkCache;
    const bool stableUpload = job.stableUpload;
    const uint32_t staticTotal = w.staticTotal;
    const auto& colors = *w.colors;
    const bool packedTextures = job.packedTextures;
    w.textureBytes = Texture::size * Texture::size * (packedTextures ? sizeof(uint32_t) : sizeof(Attribute));
    const size_t textureBytes = w.textureBytes;
    const uint64_t materialBytes = uint64_t(kTexelOffset) * sizeof(Attribute) + Impl::kTextureBudget * textureBytes;
    if (!s.materials) {
        // Allocated once: render() sends the texels of every texture slot with the first pass.
        s.buffer(s.materials, materialBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, frame.retired);
        s.staticUploaded = false;
    } else if (s.materials->GetDesc().Width < materialBytes)
        throw std::runtime_error("DXR material buffer layout changed");
    auto& copies = w.copies;
    uint64_t& stagingBytes = w.stagingBytes;
    const auto addCopy = [&](uint64_t destination, uint64_t bytes) {
        if (bytes)
            copies.push_back({destination, stagingBytes, bytes});
        stagingBytes += bytes;
    };
    const bool uploadStatic = !s.staticUploaded && !s.staticAttributeData.empty();
    if (uploadStatic)
        addCopy(0, s.staticAttributeData.size() * sizeof(Attribute));
    else
        for (const auto& [first, end] : s.staticDirty)
            addCopy(uint64_t(first) * kTriangleAttributes * sizeof(Attribute),
                    uint64_t(end - first) * kTriangleAttributes * sizeof(Attribute));
    const bool uploadCache = runtimeFlags().rayUploadCache;
    auto& dynamicDirty = w.dynamicDirty;
    if (!colors.empty()) {
        if (!uploadCache || s.uploadedDynamicBase != staticTotal ||
            (!stableUpload && s.uploadedDynamicAttributes.size() != colors.size()))
            dynamicDirty.emplace_back(0, colors.size());
        else {
            // Preserve triangle boundaries, and coalesce adjacent changed blocks into one DMA copy. The GPU holds
            // the mirror's bytes at the same offsets: compare where both exist, upload what lies beyond the mirror.
            constexpr size_t kBlockAttributes = 128 * kTriangleAttributes;
            const size_t common = std::min(colors.size(), s.uploadedDynamicAttributes.size());
            const auto compare = [&](size_t from, size_t to) {
                for (size_t first = from; first < to; first += kBlockAttributes) {
                    const size_t end = std::min(first + kBlockAttributes, to);
                    if (std::memcmp(colors.data() + first, s.uploadedDynamicAttributes.data() + first,
                                    (end - first) * sizeof(Attribute)) != 0) {
                        if (!dynamicDirty.empty() && dynamicDirty.back().second == first)
                            dynamicDirty.back().second = end;
                        else
                            dynamicDirty.emplace_back(first, end);
                    }
                }
            };
            if (w.reuseAttributes)
                for (const auto& [first, end] : s.attributeChanges)
                    compare(first, std::min(end, common));
            else
                compare(0, common);
            if (colors.size() > common) {
                if (!dynamicDirty.empty() && dynamicDirty.back().second == common)
                    dynamicDirty.back().second = colors.size();
                else
                    dynamicDirty.emplace_back(common, colors.size());
            }
        }
    }
    for (const auto& [first, end] : dynamicDirty)
        addCopy((uint64_t(staticTotal) * kTriangleAttributes + first) * sizeof(Attribute),
                (end - first) * sizeof(Attribute));
    for (const auto& upload : job.textureUploads)
        addCopy(uint64_t(kTexelOffset) * sizeof(Attribute) + upload.slot * textureBytes, textureBytes);
    if (stagingBytes) {
        s.ensureUpload(frame.staging, stagingBytes, frame.retired);
        auto* bytes = frame.staging.data;
        size_t at = 0;
        if (uploadStatic) {
            std::memcpy(bytes, s.staticAttributeData.data(), s.staticAttributeData.size() * sizeof(Attribute));
            at += s.staticAttributeData.size() * sizeof(Attribute);
        } else
            for (const auto& [first, end] : s.staticDirty) {
                const size_t size = size_t(end - first) * kTriangleAttributes * sizeof(Attribute);
                std::memcpy(bytes + at, s.staticAttributeData.data() + size_t(first) * kTriangleAttributes, size);
                at += size;
            }
        for (const auto& [first, end] : dynamicDirty) {
            const size_t size = (end - first) * sizeof(Attribute);
            std::memcpy(bytes + at, colors.data() + first, size);
            at += size;
        }
        for (const auto& texture : job.textureUploads) {
            if (packedTextures)
                std::memcpy(bytes + at, texture.pixels.data(), textureBytes);
            else {
                auto* pixels = reinterpret_cast<Attribute*>(bytes + at);
                for (size_t p = 0; p < texture.pixels.size(); ++p) {
                    auto pixel = texture.pixels[p];
                    pixels[p] = {float(pixel & 255) / 255.f, float((pixel >> 8) & 255) / 255.f,
                                 float((pixel >> 16) & 255) / 255.f, float(pixel >> 24) / 255.f};
                }
            }
            at += textureBytes;
        }
    }
    if (uploadCache) {
        s.uploadedDynamicAttributes.resize(colors.size());
        for (const auto& [first, end] : dynamicDirty)
            std::memcpy(s.uploadedDynamicAttributes.data() + first, colors.data() + first,
                        (end - first) * sizeof(Attribute));
        s.uploadedDynamicBase = staticTotal;
        // The mirror is what the GPU buffer holds after this pass's copies: it must equal every attribute.
        if (checkCache &&
            std::memcmp(s.uploadedDynamicAttributes.data(), colors.data(), colors.size() * sizeof(Attribute)))
            throw std::runtime_error("DXR dynamic attribute upload missed a changed range");
        s.attributeSlotsCurrent = w.reuseAttributes;
    }
    if (uploadStatic)
        s.staticUploaded = true;
    s.staticDirty.clear();
}

// The pass constants (Parameters, the cbuffer of ray_water.hlsl): camera, scene layout, effect flags and lights.
void RayWater::Impl::buildParameters(Job& job, PassWork& w) {
    auto& s = *this;
    const auto& camera = job.camera;
    const SceneModels* models = job.models.get();
    const auto& options = job.options;
    const bool packedTextures = job.packedTextures;
    const Point origin = w.origin;
    const uint32_t(&totalCounts)[3] = w.totalCounts;
    Parameters& params = w.params;
    std::copy(camera.currentViewToClip, camera.currentViewToClip + 16, params.projection);
    std::copy(camera.clipToCameraView, camera.clipToCameraView + 16, params.inverse);
    std::copy(camera.cameraRight, camera.cameraRight + 3, params.right);
    std::copy(camera.cameraUp, camera.cameraUp + 3, params.up);
    std::copy(camera.cameraForward, camera.cameraForward + 3, params.forward);
    params.sizeTime[0] = float(job.width);
    params.sizeTime[1] = float(job.height);
    params.sizeTime[2] = job.seconds;
    params.sizeTime[3] = job.reflections ? 1.f : 0.f;
    params.jitter[0] = camera.jitterPixels[0];
    params.jitter[1] = camera.jitterPixels[1];
    params.limits[0] = camera.nearPlane;
    params.limits[1] = float(totalCounts[0]);
    params.limits[2] = origin.x; // world-anchored water waves, caustics and foam
    params.limits[3] = origin.z;
    params.scene[0] = kTexelOffset;
    params.scene[1] = uint32_t(job.textureCount);
    static_assert(std::has_single_bit(Texture::size), "DXR atlas wrapping requires a power-of-two texture size");
    params.scene[2] = Texture::size;
    params.scene[3] = job.coverageDebug;
    params.effects[0] = options.water && (totalCounts[1] || totalCounts[2]);
    params.effects[1] = options.shadows;
    std::copy(options.fog.colour, options.fog.colour + 3, params.fogColour);
    params.fogRange[0] = options.fog.start;
    params.fogRange[1] = options.fog.inverseLength;
    params.effects[3] = (totalCounts[2] ? 1u : 0u) | (totalCounts[1] ? 2u : 0u) |
                        (options.requireWaterCoverage ? 4u : 0u) | (packedTextures ? 16u : 0u);
    bool opaqueReflections = options.materialReflections;
    // Without a glossy material, opaque reflection transport can only return zero. GPU-built geometry and
    // coverage diagnostics still need the original dispatch decision.
    if (opaqueReflections && !options.globalIllumination && runtimeFlags().raySkipEmptyTransport &&
        !job.coverageDebug && !w.gpuSlots && !job.staticGlossy) {
        opaqueReflections = std::any_of(job.triangles.begin(), job.triangles.end(),
                                        [](const Triangle& t) { return rayMaterialGlossy(t.roughness); }) ||
                            (models && std::any_of(models->textures.begin(), models->textures.end(),
                                                   [](const auto& t) { return rayMaterialGlossy(t->roughness); }));
    }
    params.effects[3] |= (options.globalIllumination ? 512u : 0u) | (opaqueReflections ? 1024u : 0u);
    params.effects[3] |= runtimeFlags().rayAlphaFastPath ? 2048u : 0u;
    params.effects[3] |= runtimeFlags().rayAlphaCoverage ? 4096u : 0u;
    params.effects[3] |= runtimeFlags().rayAcceptedAlpha ? 8192u : 0u;
    params.effects[3] |= w.pruneRejected ? 32768u : 0u;
    w.nativeOpaque = w.classifyNativeOpaque && s.staticPacked && s.staticCounts[0] &&
                     s.staticCounts[0] == s.staticSlotCount[0] && !s.staticNativeTestedCount;
    params.effects[3] |= rayDiagnosticEffects(runtimeFlags().rayDiagnostic.value_or(""));
    // Keep full-resolution receivers for diagnostics and smaller pictures (rayHalfShadows).
    const bool upscaledHalf = runtimeFlags().rayUpscalingHalfShadows && !dlssGpuToggledOff();
    params.jitter[2] =
        options.shadows && runtimeFlags().rayHalfShadows && !job.coverageDebug && !(params.effects[3] & 224u) &&
                upscale::rayHalfShadows(std::min(job.width, job.height), upscaledHalf ? options.pictureSide : 0)
            ? 1.f
            : 0.f;
    const uint64_t skyLevel = models ? models->level : 0;
    if (s.skyLevel != skyLevel) {
        params.effects[3] |= 8;
        s.skyLevel = skyLevel;
    }
    if (models) {
        for (unsigned j = 0; j < 3; ++j)
            params.ambient[j] =
                std::isfinite(models->lighting.ambient[j]) ? std::clamp(models->lighting.ambient[j], 0.f, 16.f) : 0.f;
        for (const auto& light : models->lighting.lights) {
            if (params.effects[2] >= 4)
                break;
            bool valid = light.type <= SceneLight::Point;
            float lengthSquared = 0;
            for (unsigned j = 0; j < 3; ++j) {
                valid &= std::isfinite(light.vector[j]) && std::isfinite(light.color[j]) && light.color[j] >= 0 &&
                         light.color[j] <= 16;
                lengthSquared += light.vector[j] * light.vector[j];
            }
            if (light.type == SceneLight::Directional)
                valid &= std::isfinite(lengthSquared) && lengthSquared > 1e-12f;
            else
                valid &= std::isfinite(light.radiusSquared) && light.radiusSquared > 0;
            if (!valid)
                continue;
            unsigned i = params.effects[2]++;
            std::copy(light.vector, light.vector + 3, params.lightVector[i]);
            std::copy(light.color, light.color + 3, params.lightColor[i]);
            params.lightVector[i][3] = light.type ? 1.f : 0.f;
            params.lightColor[i][3] = light.radiusSquared;
            if (light.type) {
                params.lightVector[i][0] -= origin.x;
                params.lightVector[i][1] -= origin.y;
                params.lightVector[i][2] -= origin.z;
            }
        }
    }
    // AO only multiplies the ambient term. With all three channels zero,
    // its result cannot change either primary lighting or the fallback.
    if (runtimeFlags().rayZeroAmbient && params.ambient[0] == 0 && params.ambient[1] == 0 && params.ambient[2] == 0)
        params.effects[3] |= 16384u;
}

// Debug (job.diagnosticDump): the pass's constants and every triangle it traces, camera relative, plus the models'
// provenance as CSV next to it.
void RayWater::Impl::writeDiagnosticDump(Job& job, const PassWork& w) {
    const SceneModels* models = job.models.get();
    const auto& triangles = job.triangles;
    const std::span<const Triangle> staticTriangles = job.staticTriangleSpan();
    const Point origin = w.origin;
    const Parameters& params = w.params;
    if (FILE* file = std::fopen(job.diagnosticDump.c_str(), "wb")) {
        const uint32_t header[] = {0x52545831, uint32_t(sizeof(params))}; // 'RTX1', then the size of the constants
        std::fwrite(header, sizeof(header), 1, file);
        std::fwrite(&params, sizeof(params), 1, file);
        auto record = [&](const Point* p, uint32_t kind, uint32_t object, uint32_t material) {
            std::fwrite(p, sizeof(Point), 3, file);
            uint32_t tags[] = {kind, object, material};
            std::fwrite(tags, sizeof(tags), 1, file);
        };
        for (const auto source : {staticTriangles, std::span<const Triangle>(triangles)})
            for (const auto& tri : source) {
                Point p[3];
                for (unsigned j = 0; j < 3; ++j)
                    p[j] = sub(tri.p[j], origin);
                record(p, tri.water ? (tri.shadowGeometry ? 4 : 3) : tri.shadowGeometry ? 0 : 1, 0, tri.texture);
            }
        if (models)
            for (const auto& instance : models->instances) {
                const auto& mesh = *models->meshes[instance.mesh];
                const auto& m = instance.transform;
                if (cameraShell(mesh, m, origin))
                    continue;
                for (const auto& tri : mesh.triangles) {
                    Point p[3];
                    for (unsigned j = 0; j < 3; ++j) {
                        const auto& v = tri.position[j];
                        p[j] = {m[0] * v[0] + m[1] * v[1] + m[2] * v[2] + m[3] - origin.x,
                                m[4] * v[0] + m[5] * v[1] + m[6] * v[2] + m[7] - origin.y,
                                m[8] * v[0] + m[9] * v[1] + m[10] * v[2] + m[11] - origin.z};
                    }
                    record(p, 2, instance.object,
                           tri.material < models->textures.size() ? models->textures[tri.material]->nativeId : ~0u);
                }
            }
        std::fclose(file);
        // Exact-frame source provenance for the triangle dump. This contains metadata only, and
        // describes exported instances before admission/build success (opacity and shell are explicit).
        const std::string metadataPath = job.diagnosticDump + ".models.csv";
        if (models)
            if (FILE* metadata = std::fopen(metadataPath.c_str(), "wb")) {
                std::fprintf(metadata, "object,resource,mesh,generation,triangles,opacity,shell,cameraX,cameraY,"
                                       "cameraZ,level,m0,m1,m2,m3,m4,m5,m6,m7,m8,m9,m10,m11,nativeShadow\n");
                for (const auto& instance : models->instances) {
                    if (instance.mesh >= models->meshes.size())
                        continue;
                    const auto& mesh = *models->meshes[instance.mesh];
                    std::fprintf(metadata, "%x,%x,%llx,%llu,%zu,%.9g,%u,%.9g,%.9g,%.9g,%llx", instance.object,
                                 mesh.nativeId, static_cast<unsigned long long>(mesh.identity),
                                 static_cast<unsigned long long>(instance.generation), mesh.triangles.size(),
                                 instance.opacity, unsigned(cameraShell(mesh, instance.transform, origin)), origin.x,
                                 origin.y, origin.z, static_cast<unsigned long long>(models->level));
                    for (float value : instance.transform)
                        std::fprintf(metadata, ",%.9g", value);
                    std::fprintf(metadata, ",%u\n", unsigned(instance.nativeShadow));
                }
                std::fclose(metadata);
            }
    }
}

// ---- stage kRecording: the D3D12 command list of the pass, up to its submission
void RayWater::Impl::recordPass(Job& job, PassWork& w, Frame& frame) {
    auto& s = *this;
    s.setStage(kRecording);
    s.interop->wait12(s.queue.Get(), job.produced); // the D3D11 input copies precede this pass on the GPU
    check(frame.allocator->Reset(), "DXR allocator reset");
    check(s.list->Reset(frame.allocator.Get(), nullptr), "DXR list reset");
    w.gpuTiming = runtimeFlags().rayGpuTiming;
    if (w.gpuTiming && !frame.timestamps) {
        if (!s.timestampFrequency)
            check(s.queue->GetTimestampFrequency(&s.timestampFrequency), "DXR timestamp frequency");
        D3D12_QUERY_HEAP_DESC query{};
        query.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        query.Count = Impl::kGpuTimestamps;
        check(s.device->CreateQueryHeap(&query, IID_PPV_ARGS(&frame.timestamps)), "DXR timestamp heap");
        s.buffer(frame.timestampReadback, Impl::kGpuTimestamps * sizeof(uint64_t), D3D12_HEAP_TYPE_READBACK,
                 D3D12_RESOURCE_STATE_COPY_DEST, frame.retired);
    }
    timestamp(w, frame, 0);
    // The sky radiance the sky dispatch reduces once per pass: 7 float4 (skyMain in ray_water.hlsl).
    s.buffer(s.sky, 7 * 16, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, frame.retired,
             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    recordMaterialCopies(job, w, frame);
    buildBottomLevel(w, frame);
    buildTopLevel(job, w, frame);
    recordDispatches(job, w, frame);
}

void RayWater::Impl::timestamp(const PassWork& w, Frame& frame, UINT index) {
    if (w.gpuTiming)
        list->EndQuery(frame.timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index);
}

// The staged material copies, and the GPU-built frame triangles (GSR_VERTEX_SURFACE=gpu) into their slots.
void RayWater::Impl::recordMaterialCopies(Job& job, PassWork& w, Frame& frame) {
    auto& s = *this;
    const uint32_t gpuSlots = w.gpuSlots;
    const GpuSurfaceLayout gpuLayout{gpuSlots};
    for (const auto& c : w.copies)
        s.list->CopyBufferRegion(s.materials.Get(), c.destination, frame.staging.Get(), c.source, c.bytes);
    if (gpuSlots) {
        // The shared texture's rows into one buffer (64 KiB rows: the footprint pitch is the row itself, so the
        // buffer holds the layout's words in order), then the attributes into their slots of the materials.
        frame.retired.push_back(job.gpuSurfaces);
        s.buffer(s.gpuLinear, uint64_t(gpuLayout.rows()) * GpuSurfaceLayout::kRowWords * 4, D3D12_HEAP_TYPE_DEFAULT,
                 D3D12_RESOURCE_STATE_COMMON, frame.retired);
        D3D12_RESOURCE_BARRIER toCopy[] = {
            transition(job.gpuSurfaces.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE),
            transition(s.gpuLinear.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST)};
        s.list->ResourceBarrier(2, toCopy);
        D3D12_TEXTURE_COPY_LOCATION destination{}, source{};
        destination.pResource = s.gpuLinear.Get();
        destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_UINT, GpuSurfaceLayout::kRowWords, gpuLayout.rows(), 1,
                                                 GpuSurfaceLayout::kRowWords * 4};
        source.pResource = job.gpuSurfaces.Get();
        source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_BOX box{0, 0, 0, GpuSurfaceLayout::kRowWords, gpuLayout.rows(), 1};
        s.list->CopyTextureRegion(&destination, 0, 0, 0, &source, &box);
        D3D12_RESOURCE_BARRIER toRead[] = {
            transition(job.gpuSurfaces.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON),
            transition(s.gpuLinear.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)};
        s.list->ResourceBarrier(2, toRead);
        s.list->CopyBufferRegion(s.materials.Get(), uint64_t(w.gpuBase) * kTriangleAttributes * sizeof(Attribute),
                                 s.gpuLinear.Get(), gpuLayout.attributeOffset(), gpuLayout.attributeBytes());
    }
    if (!w.copies.empty() || gpuSlots) {
        const auto ready = transition(s.materials.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        s.list->ResourceBarrier(1, &ready);
    }
}

// The bottom-level acceleration structures of the static world (when rebuilt), the frame triangles and the
// GPU-built triangles, one per instance group (0 dry, 1 water coverage, 2 native water).
void RayWater::Impl::buildBottomLevel(PassWork& w, Frame& frame) {
    auto& s = *this;
    if (!w.staticPositions.empty()) {
        // Earlier passes may still trace the current static BLAS, so a rebuild goes into another buffer. With
        // GSR_RAY_REBASE_REUSE that is the one the rebuild before replaced, once every pass that traced it has
        // completed on the GPU (a full build overwrites the whole structure), instead of a new allocation.
        const bool spareReady = s.rebaseReuse && s.fence->GetCompletedValue() >= s.staticSpareFence;
        uint64_t offset = 0;
        for (unsigned g = 0; g < 3; ++g) {
            if (s.staticCounts[g] && spareReady) {
                std::swap(s.staticBlas[g], s.staticSpareBlas[g]);
                s.buildBlas(s.staticBlas[g], s.staticVertices->GetGPUVirtualAddress() + offset, s.staticCounts[g] * 3,
                            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE, frame.retired, false);
            } else if (s.staticCounts[g])
                s.buildBlas(s.staticBlas[g], s.staticVertices->GetGPUVirtualAddress() + offset, s.staticCounts[g] * 3,
                            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE, frame.retired, true);
            else if (s.staticBlas[g]) {
                frame.retired.push_back(s.staticBlas[g]);
                s.staticBlas[g].Reset();
            }
            offset += uint64_t(s.staticCounts[g]) * 3 * sizeof(Point);
        }
        if (spareReady) // the replaced structures: earlier passes, at most up to this one, may still trace them
            s.staticSpareFence = s.serial + 1;
    }
    uint64_t offset = 0;
    for (unsigned g = 0; g < 3; ++g) {
        if (w.counts[g])
            s.buildBlas(s.blas[g], frame.vertices->GetGPUVirtualAddress() + offset, w.counts[g] * 3,
                        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD, frame.retired, false);
        offset += uint64_t(w.counts[g]) * 3 * sizeof(Point);
    }
    // The GPU-built frame triangles: one slot per streamed triangle, NaN positions for those the CPU path
    // would not have appended (inactive triangles in DXR).
    if (w.gpuSlots)
        s.buildBlas(s.gpuBlas, s.gpuLinear->GetGPUVirtualAddress(), w.gpuSlots * 3,
                    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD, frame.retired, false);
}

// The instances of the top-level structure (static world, frame triangles, native models, GPU-built triangles) and
// the structure itself. InstanceID packs the opacity (bits 19..23, 31 = opaque) over the first attribute slot.
void RayWater::Impl::buildTopLevel(Job& job, PassWork& w, Frame& frame) {
    auto& s = *this;
    const SceneModels* models = job.models.get();
    const Point origin = w.origin;
    std::vector<D3D12_RAYTRACING_INSTANCE_DESC> temporaryInstances;
    auto& instances = job.cpuCache ? s.cpuInstances : temporaryInstances;
    instances.clear();
    instances.reserve(6 + (models ? models->instances.size() : 0));
    const auto frameTerrainMasks = kLevelSurfaceMask | (w.validatedFrame ? kValidatedTerrainMasks : 0u);
    constexpr uint32_t kOpaqueInstance = 31u << 19;
    {
        // Static world first (translated from its base to the camera), then this frame's triangles.
        const auto translate = sub(s.staticBase, origin);
        uint32_t materialBase = 0;
        for (unsigned g = 0; g < 3; ++g) {
            if (s.staticCounts[g]) {
                D3D12_RAYTRACING_INSTANCE_DESC i{};
                i.Transform[0][0] = i.Transform[1][1] = i.Transform[2][2] = 1;
                i.Transform[0][3] = translate.x;
                i.Transform[1][3] = translate.y;
                i.Transform[2][3] = translate.z;
                i.InstanceID = kOpaqueInstance | materialBase;
                i.InstanceMask = (1u << g) | (g == 0 ? kLevelSurfaceMask | kValidatedTerrainMasks : 0u);
                if (g == 0 && w.nativeOpaque)
                    i.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE;
                i.AccelerationStructure = s.staticBlas[g]->GetGPUVirtualAddress();
                instances.push_back(i);
            }
            materialBase += s.staticCounts[g];
        }
        materialBase = w.frameBase;
        for (unsigned g = 0; g < 3; ++g) {
            if (w.counts[g]) {
                D3D12_RAYTRACING_INSTANCE_DESC i{};
                i.Transform[0][0] = i.Transform[1][1] = i.Transform[2][2] = 1;
                i.InstanceID = kOpaqueInstance | materialBase;
                i.InstanceMask = (1u << g) | (g == 0 ? frameTerrainMasks : 0u);
                i.AccelerationStructure = s.blas[g]->GetGPUVirtualAddress();
                instances.push_back(i);
            }
            materialBase += w.counts[g];
        }
    }
    if (models)
        addModelInstances(job, w, frame, instances);
    if (w.gpuSlots) {
        // Last, so the instance indices of everything else stay as without it; dry frame triangles (group 0).
        D3D12_RAYTRACING_INSTANCE_DESC i{};
        i.Transform[0][0] = i.Transform[1][1] = i.Transform[2][2] = 1;
        i.InstanceID = kOpaqueInstance | w.gpuBase;
        i.InstanceMask = 1u | frameTerrainMasks;
        i.AccelerationStructure = s.gpuBlas->GetGPUVirtualAddress();
        instances.push_back(i);
    }
    const unsigned instanceCount = unsigned(instances.size());
    s.upload(frame.instances, instances.data(), instances.size() * sizeof(instances[0]), frame.retired);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in{};
    in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    in.NumDescs = instanceCount;
    in.InstanceDescs = frame.instances->GetGPUVirtualAddress();
    in.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO size{};
    s.device->GetRaytracingAccelerationStructurePrebuildInfo(&in, &size);
    s.buffer(s.tlas, size.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
             D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, frame.retired,
             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    s.buffer(s.scratch, size.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
             frame.retired, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
    build.Inputs = in;
    build.DestAccelerationStructureData = s.tlas->GetGPUVirtualAddress();
    build.ScratchAccelerationStructureData = s.scratch->GetGPUVirtualAddress();
    s.list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    s.barrier(s.tlas.Get());
}

// The native models: a BLAS for each new pose or mesh (refitted in a free slot of its topology where it can be), then
// one instance per visible model instance.
void RayWater::Impl::addModelInstances(Job& job, PassWork& w, Frame& frame,
                                       std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& instances) {
    auto& s = *this;
    const SceneModels* models = job.models.get();
    const Point origin = w.origin;
    // New poses/meshes: positions go to this frame's upload buffer (a built BLAS no longer reads them).
    struct Build {
        NativeMesh* mesh;
        Deformable* slot;
        size_t first;
        uint32_t count;
        std::shared_ptr<const SceneModelMesh> source;
        ModelPoseShape shape;
    };
    std::vector<Build> builds;
    ++s.modelPass;
    s.modelPositions.clear();
    for (const auto& model : models->meshes) {
        auto& cached = s.nativeMeshes[model->identity];
        // Identity is only a lookup key: a reused/colliding ID must not pair new attributes with an old BLAS.
        // Keep this source separate from attributeSource, which was already updated during CPU packing.
        if ((cached.built && cached.blasSource && sameModelGeometry(*cached.blasSource, *model)) ||
            model->triangles.empty())
            continue;
        const size_t first = s.modelPositions.size();
        for (const auto& t : model->triangles)
            for (const auto& p : t.position)
                s.modelPositions.push_back({p[0], p[1], p[2]});
        const auto count = uint32_t(s.modelPositions.size() - first);
        // Broken poses must not reach the GPU as level-wide slivers (or non-finite corners).
        const auto shape = screenModelPose(std::span(s.modelPositions).subspan(first, count), s.poseScratch);
        if (shape.inactive) {
            s.poseInactive += shape.inactive;
            if (s.lastPoseLog == Clock::time_point{} || msSince(s.lastPoseLog) > 5000) {
                s.lastPoseLog = Clock::now();
                logLine("model %u (%zu triangles): %u stretched or invalid triangle(s) left out of the ray "
                        "scene, longest %.0f units (%llu so far)",
                        model->nativeId, model->triangles.size(), shape.inactive, shape.longestInactive,
                        (unsigned long long)s.poseInactive);
            }
        }
        Deformable* slot = nullptr;
        if (model->topology) {
            auto& slots = s.deformables[model->topology];
            for (auto& d : slots)
                if (d.vertexCount == count && d.used != s.modelPass && !w.usedMeshes.contains(d.identity)) {
                    slot = &d;
                    break;
                }
            if (!slot) {
                slot = &slots.emplace_back();
                slot->vertexCount = count;
            }
            slot->used = s.modelPass;
            slot->identity = model->identity;
        }
        builds.push_back({&cached, slot, first, count, model, shape});
    }
    if (!builds.empty()) {
        s.upload(frame.models, s.modelPositions.data(), s.modelPositions.size() * sizeof(Point), frame.retired);
        for (const auto& b : builds) {
            const auto vertices = frame.models->GetGPUVirtualAddress() + b.first * sizeof(Point);
            if (!b.slot) {
                s.buildBlas(b.mesh->blas, vertices, b.count,
                            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE, frame.retired, true);
                b.mesh->blasSource = b.source;
                b.mesh->built = true;
                ++s.passStats.blasBuilds;
                continue;
            }
            Deformable& d = *b.slot;
            const bool due = d.blas && d.updates < Impl::kRefits;
            const bool refit = due && modelRefitFits(d.built, b.shape);
            s.poseRebuilds += due && !refit;
            s.buildBlas(d.blas, vertices, b.count,
                        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE |
                            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE,
                        frame.retired, false, refit);
            d.updates = refit ? d.updates + 1 : 0;
            if (!refit)
                d.built = b.shape;
            ++(refit ? s.passStats.blasRefits : s.passStats.blasBuilds);
            s.modelRefits += refit;
            b.mesh->blas = d.blas;
            b.mesh->blasSource = b.source;
            b.mesh->built = true;
        }
    }
    for (const auto& source : models->instances) {
        if (source.mesh >= models->meshes.size())
            throw std::runtime_error("DXR invalid native model instance");
        const auto& model = models->meshes[source.mesh];
        if (model->triangles.empty())
            continue;
        // Zero-opacity props must not become primary shadow receivers
        // or consume the bounded transparent reflection traversal.
        if (!std::isfinite(source.opacity))
            throw std::runtime_error("DXR invalid native model opacity");
        const auto opacity = uint32_t(std::clamp(source.opacity, 0.f, 1.f) * 31 + .5f);
        if (!opacity || cameraShell(*model, source.transform, origin))
            continue;
        D3D12_RAYTRACING_INSTANCE_DESC i{};
        std::memcpy(i.Transform, source.transform, sizeof(i.Transform));
        i.Transform[0][3] -= origin.x;
        i.Transform[1][3] -= origin.y;
        i.Transform[2][3] -= origin.z;
        i.InstanceID = w.modelOffsets[source.mesh] | (opacity << 19);
        i.InstanceMask = 1u | kValidatedGeometryMask | (source.nativeShadow ? 0u : kDirectShadowMask);
        i.AccelerationStructure = s.nativeMeshes.at(model->identity).blas->GetGPUVirtualAddress();
        instances.push_back(i);
    }
}

// The dispatches: sky, then (with GI or material reflections) the half-resolution transport, then the compose pass
// into the interop output, all bound through one descriptor table. Ends with the submission.
void RayWater::Impl::recordDispatches(Job& job, PassWork& w, Frame& frame) {
    auto& s = *this;
    const UINT passW = job.width, passH = job.height;
    const uint32_t effects = w.params.effects[3];
    // GI (512) or material reflections (1024), unless a diagnostic mode (no AO, no direct light, receiver: 224)
    // is on.
    w.transportEnabled = (effects & 1536u) && !(effects & 224u);
    const bool transportEnabled = w.transportEnabled;
    const bool halfShadows = w.params.jitter[2] != 0.f;
    if (transportEnabled || halfShadows) {
        // Frame-owned images cannot be overwritten while an earlier queued pass still samples them.
        auto image = [&](ComPtr<ID3D12Resource>& resource) {
            const UINT halfWidth = (passW + 1) / 2, halfHeight = (passH + 1) / 2;
            if (resource && resource->GetDesc().Width == halfWidth && resource->GetDesc().Height == halfHeight)
                return;
            if (resource)
                frame.retired.push_back(resource);
            resource.Reset();
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC desc{};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            desc.Width = halfWidth;
            desc.Height = halfHeight;
            desc.DepthOrArraySize = desc.MipLevels = 1;
            desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            desc.SampleDesc.Count = 1;
            desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            check(s.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                    IID_PPV_ARGS(&resource)),
                  "DXR half-resolution lighting image");
        };
        if (transportEnabled) {
            image(frame.transport);
            image(frame.transportGuide);
        }
        if (halfShadows)
            image(frame.shadowMap);
    }
    // Interop textures 0 (RGBA16F) and 3 (R32F) are read, 1 (RGBA16F) is the pass output.
    D3D12_RESOURCE_BARRIER before[] = {
        transition(s.interop->texture(0), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        transition(s.interop->texture(3), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        transition(s.interop->texture(1), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
    s.list->ResourceBarrier(3, before);
    auto cpu = frame.heap->GetCPUDescriptorHandleForHeapStart();
    const auto stride = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    srv.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    s.device->CreateShaderResourceView(s.interop->texture(0), &srv, cpu);
    cpu.ptr += stride;
    srv.Format = DXGI_FORMAT_R32_FLOAT;
    s.device->CreateShaderResourceView(s.interop->texture(3), &srv, cpu);
    cpu.ptr += stride;
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    uav.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    s.device->CreateUnorderedAccessView(s.interop->texture(1), nullptr, &uav, cpu);
    cpu.ptr += stride;
    s.device->CreateUnorderedAccessView(transportEnabled ? frame.transport.Get() : nullptr, nullptr, &uav, cpu);
    cpu.ptr += stride;
    s.device->CreateUnorderedAccessView(transportEnabled ? frame.transportGuide.Get() : nullptr, nullptr, &uav, cpu);
    cpu.ptr += stride;
    s.device->CreateUnorderedAccessView(halfShadows ? frame.shadowMap.Get() : nullptr, nullptr, &uav, cpu);
    ID3D12DescriptorHeap* heaps[] = {frame.heap.Get()};
    s.list->SetDescriptorHeaps(1, heaps);
    s.list->SetComputeRootSignature(s.root.Get());
    s.list->SetComputeRootConstantBufferView(0, frame.constants->GetGPUVirtualAddress());
    s.list->SetComputeRootShaderResourceView(1, s.tlas->GetGPUVirtualAddress());
    s.list->SetComputeRootShaderResourceView(2, s.materials->GetGPUVirtualAddress());
    s.list->SetComputeRootDescriptorTable(3, frame.heap->GetGPUDescriptorHandleForHeapStart());
    s.list->SetComputeRootUnorderedAccessView(4, s.sky->GetGPUVirtualAddress());
    s.list->SetComputeRootConstantBufferView(5, frame.constants->GetGPUVirtualAddress() + sizeof(Parameters));
    timestamp(w, frame, 1);
    s.list->SetPipelineState(s.skyPipeline.Get());
    s.list->Dispatch(1, 1, 1);
    s.barrier(s.sky.Get());
    timestamp(w, frame, 2);
    if (transportEnabled || halfShadows) {
        s.list->SetPipelineState(s.transportPipeline.Get());
        s.list->Dispatch((passW + 15) / 16, (passH + 15) / 16, 1); // Each group covers 16x16 guide pixels.
        if (transportEnabled) {
            s.barrier(frame.transport.Get());
            s.barrier(frame.transportGuide.Get());
        }
        if (halfShadows)
            s.barrier(frame.shadowMap.Get());
    }
    timestamp(w, frame, 3);
    // Match waterSurface's coverage guard so the smaller shader only runs where a water hit is impossible.
    const uint32_t waterFlags = w.params.effects[3];
    const bool noWaterSurface = !(waterFlags & 3u) || ((waterFlags & 4u) && !(waterFlags & 2u));
    w.useDryCompose = s.dryComposePipeline && (transportEnabled || halfShadows) && !job.coverageDebug && noWaterSurface;
    s.list->SetPipelineState(w.useDryCompose ? s.dryComposePipeline.Get() : s.pipeline.Get());
    s.list->Dispatch((passW + 7) / 8, (passH + 7) / 8, 1); // 8x8 thread groups
    if (w.waterTiles == kTilesUsed) { // the groups the dispatch above left out; no pixel is written by both
        s.list->SetPipelineState(s.dryComposePipeline.Get());
        s.list->Dispatch((passW + 7) / 8, (passH + 7) / 8, 1);
    }
    timestamp(w, frame, 4);
    if (w.gpuTiming)
        s.list->ResolveQueryData(frame.timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, Impl::kGpuTimestamps,
                                 frame.timestampReadback.Get(), 0);
    for (auto& b : before)
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    s.list->ResourceBarrier(3, before);
    check(s.list->Close(), "DXR list close");
    ID3D12CommandList* lists[] = {s.list.Get()};
    s.queue->ExecuteCommandLists(1, lists);
}

// ---- stage kSubmitted: signal D3D11, check the debug layer, release what this pass no longer uses, report
void RayWater::Impl::submitPass(Job& job, PassWork& w, Frame& frame) {
    auto& s = *this;
    const SceneModels* models = job.models.get();
    const auto& options = job.options;
    const uint32_t(&totalCounts)[3] = w.totalCounts;
    s.setStage(kSubmitted);
    s.submitted(frame);
    s.passStats.step(PassStats::kRecord);
    if (w.gpuTiming) {
        frame.timedPass = job.consumed;
        frame.timedWidth = uint32_t(job.width);
        frame.timedHeight = job.height;
        frame.timedEffects = w.params.effects[3] | (w.nativeOpaque ? 1u << 17 : 0u);
        frame.timedRejectedTriangles = w.validatedFrame ? 0 : w.counts[0] + w.omittedFrameTriangles;
        frame.timedCachedCompose = w.transportEnabled && s.cachedCompose;
        frame.timedDryCompose = w.useDryCompose;
        frame.timedHalfShadows = w.params.jitter[2] != 0.f;
        frame.timedWaterGroups = w.waterTiles == kTilesUsed ? s.waterTiles.marked() : 0;
        frame.timedGroups = w.waterTiles == kTilesUsed ? s.waterTiles.columns() * s.waterTiles.rows() : 0;
        frame.timedUploadBytes = w.stagingBytes;
        frame.timedDynamicBytes = 0;
        for (const auto& [first, end] : w.dynamicDirty)
            frame.timedDynamicBytes += (end - first) * sizeof(Attribute);
        frame.timedDynamicTotal = w.colors->size() * sizeof(Attribute); // models and frame triangles
    }
    // The D3D11 context waits for this value on the GPU before it copies the output; the CPU continues.
    s.signalConsumed(job);
    if (s.debug) {
        bool errors = false;
        const UINT64 messages = s.debug->GetNumStoredMessagesAllowedByRetrievalFilter();
        for (UINT64 i = 0; i < messages; ++i) {
            SIZE_T bytes = 0;
            s.debug->GetMessage(i, nullptr, &bytes);
            std::vector<uint8_t> storage(bytes);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            if (SUCCEEDED(s.debug->GetMessage(i, message, &bytes)) &&
                message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
                std::fprintf(stderr, "[water-d3d12-error] %s\n", message->pDescription);
                errors = true;
            }
        }
        s.debug->ClearStoredMessages();
        if (errors)
            throw std::runtime_error("DXR debug validation reported an error");
    }
    for (auto it = s.nativeMeshes.begin(); it != s.nativeMeshes.end();)
        if (!w.usedMeshes.contains(it->first)) {
            if (it->second.blas)
                frame.retired.push_back(it->second.blas);
            it = s.nativeMeshes.erase(it);
        } else
            ++it;
    std::erase_if(s.modelWelds, [&](const auto& welds) { return !w.usedTopologies.contains(welds.first); });
    std::erase_if(s.modelWeldVersions, [&](const auto& entry) { return !w.usedTopologies.contains(entry.first); });
    for (auto it = s.deformables.begin(); it != s.deformables.end();) {
        auto& slots = it->second;
        for (auto d = slots.begin(); d != slots.end();)
            if (d->used + Impl::kDeformableIdle < s.modelPass) {
                if (d->blas)
                    frame.retired.push_back(d->blas);
                d = slots.erase(d);
            } else
                ++d;
        it = slots.empty() ? s.deformables.erase(it) : std::next(it);
    }
    s.setStatus(
        "DXR scene evaluated: " + std::to_string(totalCounts[0]) + " opaque (" + std::to_string(s.staticCounts[0]) +
        " resident) / " + std::to_string(totalCounts[2]) + " native water / " + std::to_string(totalCounts[1]) +
        " water coverage triangles; " + std::to_string(w.texturedTriangles) + " textured / " +
        std::to_string(job.textureCount) + " material textures; " +
        std::to_string(models ? models->instances.size() : 0) + " resident model instances; " +
        std::to_string(s.modelRefits) + " model BLAS refits" +
        (s.poseRebuilds || s.poseInactive ? " (" + std::to_string(s.poseRebuilds) + " rebuilt for a changed shape, " +
                                                std::to_string(s.poseInactive) + " stretched triangles left out)"
                                          : std::string()) +
        (w.waterTiles == kTilesUsed ? "; water in " + std::to_string(s.waterTiles.marked()) + " of " +
                                          std::to_string(s.waterTiles.columns() * s.waterTiles.rows()) + " groups"
                                    : std::string()) +
        (w.parallelPack ? "; packed on two threads" : "") + "; shadows=" +
        (options.shadows
             ? (w.params.effects[2] ? std::to_string(w.params.effects[2]) + " native lights"
                                    : (models && models->lighting.hasContribution() ? "ambient occlusion only"
                                                                                    : "waiting for native lighting"))
             : "off"));
    const uint32_t diagnostic = rayDiagnosticEffects(runtimeFlags().rayDiagnostic.value_or(""));
    static std::atomic_flag diagnosticLogged = ATOMIC_FLAG_INIT;
    if (diagnostic && !diagnosticLogged.test_and_set())
        std::fprintf(stderr, "[ray-diagnostic] backend=d3d11 mode=%s mask=%u applied in submitted pass\n",
                     runtimeFlags().rayDiagnostic->c_str(), diagnostic);
}
} // namespace gsr::surface
#else
namespace gsr::surface {
struct RayWater::Impl {
    std::string status = "DXR water unavailable in this build (requires DXC and the D3D12 interop module)";
};
RayWater::RayWater(ID3D11Device*, ID3D11DeviceContext*) : impl(std::make_unique<Impl>()) {}
RayWater::~RayWater() = default;
bool RayWater::ready() const {
    return false;
}
std::string RayWater::status() const {
    return impl->status;
}
void RayWater::finish() {}
void RayWater::setStaticWorld(std::span<const Triangle>, uint64_t, uint64_t) {}
void RayWater::shareStaticWorld(std::shared_ptr<const std::vector<Triangle>>, uint64_t, uint64_t, uint64_t,
                                const std::vector<uint32_t>*) {}
bool RayWater::submit(ID3D11Texture2D*, ID3D11Texture2D*, ID3D11Texture2D*, const nr::guides::FrameConstants&,
                      std::vector<Triangle>&, float, bool, std::span<const Texture>, std::shared_ptr<const SceneModels>,
                      const RayOptions&, const GpuFrameTriangles*) {
    return false;
}
bool RayWater::render(ID3D11Texture2D*, ID3D11Texture2D*, ID3D11Texture2D*, const nr::guides::FrameConstants&,
                      std::span<const Triangle>, float, bool, std::span<const Texture>, const SceneModels*,
                      const RayOptions&) {
    return false;
}
} // namespace gsr::surface
#endif
