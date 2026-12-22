#pragma once
// Reconstruction of world-space surface triangles from GS draws for the ray scene, optionally on its own thread.
//
// The GS worker classifies draws and submits their vertices. Reconstruction and resident material updates have
// one owner and follow submission order. At a reader's drain, the GS worker can take over the unstarted tail
// after the active batch finishes. Both execution paths produce the same lists and material projections.
#include "cpu_profile.h"
#include "gs_alpha.h"
#include "gs_internal.h"
#include "resident_scene.h"
#include "surface_geometry.h"
#include "thread_name.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cfenv>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#if (defined(_M_X64) || defined(_M_IX86) || defined(__SSE__)) && !defined(__EMSCRIPTEN__)
#include <xmmintrin.h>
#endif

namespace gsr::surface {
// Whether a draw may be reconstructed against `camera`. A world camera is accepted under any GUI screen: the host's
// publication gate (guiAllowsWorld) already withholds World from front-end, loading and movie screens, and the game
// keeps drawing the world behind its pause menu (0x17). Without a world camera (the window after EndWorld) only a
// gameplay camera is accepted.
inline bool surfaceCameraAccepted(const SceneGuideCamera& camera, bool pendingTemporalEnd) {
    return (camera.flags & SceneGuideCamera::World) || (pendingTemporalEnd && camera.guiScreen < 0);
}

// One target's reconstructed triangles of the current engine world (epoch).
struct SurfaceList {
    uint64_t epoch = 0;
    std::vector<Triangle> triangles;
};

// Per-draw values of the eligibility test, computed on the GS worker from the draw state.
struct DrawSurfaceParams {
    bool waterState = false, nativeWaterPass = false, opaqueEligible = false, materialEligible = false;
    bool transparent = false, textureAlpha = false, fst = false;
    bool failedWaterWritesColor = false;
    uint32_t alphaTest = 1, textureFunction = 0;
    float alphaReference = 0;
    uint32_t texture = ~0u;
    float texWidth = 1, texHeight = 1; // FST texel -> normalized divisors
    bool streamed = false;             // the vertices came from the GPU vertex path's stream (GSR_SURFACE_STATS)
};

// GSR_SURFACE_STATS: what the reconstruction did with the triangles of the draws, split by where their vertices came
// from (0 = the CPU, 1 = the GPU vertex path's stream). Diagnosis only; counted on the builder thread.
struct SurfaceStats {
    enum Kind : unsigned { Draws, WaterDraws, Triangles, Invalid, Water, Observed, Emitted, Skipped, kKinds };
    std::atomic<uint64_t> count[2][kKinds]{};
    static SurfaceStats& get() {
        static SurfaceStats s;
        return s;
    }
    static bool enabled() {
        static const bool on = std::getenv("GSR_SURFACE_STATS") != nullptr;
        return on;
    }
    void add(bool streamed, Kind k, uint64_t n = 1) { count[streamed][k].fetch_add(n, std::memory_order_relaxed); }
};

inline constexpr size_t kMaxSurfaceTriangles = 250000;

// Appends the eligible triangles of one draw to out (the former inline loop of Backend::Impl::draw).
// A reference run of reconstructDraw (surface_gpu.h verification and tests): the scene is only read, and which input
// triangles were appended is recorded.
struct ReconstructProbe {
    std::vector<uint32_t>* appended = nullptr; // the draw-relative triangle index of every appended triangle
    uint64_t observes = 0;                     // observe() calls that were skipped
    uint64_t changing = 0;                     // of them, calls that would have replaced a stored projection
    struct Observed {
        uint32_t triangle = 0; // draw-relative triangle index
        int index = -1;        // the resident triangle
        Triangle tri;          // what observe() would have read
    };
    std::vector<Observed>* observed = nullptr; // every skipped observe() call, in order
};

inline void reconstructDraw(const DrawSurfaceParams& d, const DrawVertex* v, uint32_t count,
                            CachedRasterToWorld& camera, ResidentScene& scene, std::vector<Triangle>& out,
                            ReconstructProbe* probe = nullptr) {
    SurfaceStats* stats = SurfaceStats::enabled() ? &SurfaceStats::get() : nullptr;
    if (stats && count) {
        stats->add(d.streamed, SurfaceStats::Draws);
        if (d.waterState)
            stats->add(d.streamed, SurfaceStats::WaterDraws);
        stats->add(d.streamed, SurfaceStats::Triangles, count / 3);
    }
    for (uint32_t i = 0; i < count && out.size() < kMaxSurfaceTriangles; i += 3) {
        Triangle tri;
        bool valid = true;
        for (unsigned j = 0; j < 3 && valid; ++j)
            valid = v[i + j].z > 0 && camera.point(v[i + j].x, v[i + j].y, v[i + j].z, tri.p[j]);
        if (!valid || length(sub(tri.p[1], tri.p[0])) > 2000000) {
            if (stats)
                stats->add(d.streamed, SurfaceStats::Invalid);
            continue;
        }
        // A resident water match found here is also the water-layer match used below.
        const int waterMatch = d.waterState && !d.nativeWaterPass ? scene.match(tri, true) : -1;
        tri.water = d.waterState && (d.nativeWaterPass || waterMatch >= 0);
        const int resident = waterMatch >= 0 ? waterMatch : scene.match(tri, tri.water);
        const bool emit = tri.water || (resident < 0 && (d.opaqueEligible || d.materialEligible));
        const bool observe = resident >= 0 && (d.opaqueEligible || tri.water) && d.texture != ~0u;
        if (stats) {
            if (tri.water)
                stats->add(d.streamed, SurfaceStats::Water);
            if (observe)
                stats->add(d.streamed, SurfaceStats::Observed);
            if (emit)
                stats->add(d.streamed, SurfaceStats::Emitted);
            else if (!observe)
                stats->add(d.streamed, SurfaceStats::Skipped);
        }
        if (!emit && !observe)
            continue;
        tri.texture = d.texture;
        // An opaque triangle that keeps its resident projection needs no vertex UVs.
        if (observe && !emit && !probe && !scene.observeWouldChange(tri, resident))
            continue;
        for (unsigned j = 0; j < 3; ++j) {
            const float q = d.fst ? 1.f : v[i + j].q;
            if (std::abs(q) > 1e-12) {
                tri.uv[j][0] = v[i + j].s / q;
                tri.uv[j][1] = v[i + j].t / q;
                if (d.fst) {
                    tri.uv[j][0] /= d.texWidth;
                    tri.uv[j][1] /= d.texHeight;
                }
            }
        }
        if (observe) {
            if (probe) {
                ++probe->observes;
                probe->changing += scene.observeWouldChange(tri, resident) ? 1 : 0;
                if (probe->observed)
                    probe->observed->push_back({i / 3, resident, tri});
            } else
                scene.observe(tri, resident);
        }
        if (!emit)
            continue;
        // A matched resident surface consumes its texture projection only. Build ray shading
        // attributes only for geometry that will actually be appended to the frame.
        tri.vertexLit = true;
        tri.shadowGeometry = false;
        tri.alphaTest = tri.water && d.failedWaterWritesColor ? 1 : d.alphaTest;
        tri.alphaReference = d.alphaReference;
        tri.textureAlpha = d.textureAlpha;
        tri.textureFunction = d.textureFunction;
        tri.transparent = d.transparent;
        for (unsigned j = 0; j < 3; ++j) {
            tri.color[0] += v[i + j].r / (128.f * 3);
            tri.color[1] += v[i + j].g / (128.f * 3);
            tri.color[2] += v[i + j].b / (128.f * 3);
            tri.opacity[j] = std::clamp(v[i + j].a / 128.f, 0.f, 1.f);
            tri.lighting[j][0] = v[i + j].r / 128.f;
            tri.lighting[j][1] = v[i + j].g / 128.f;
            tri.lighting[j][2] = v[i + j].b / 128.f;
        }
        if (probe && probe->appended)
            probe->appended->push_back(i / 3);
        out.push_back(tri);
    }
}

class SurfaceBuilder {
public:
    struct Job {
        SurfaceList* list = nullptr;
        uint64_t epoch = 0;
        bool configure = false; // camera/xyoffset changed since the previous job
        SceneGuideCamera camera;
        uint64_t xyoffset = 0;
        unsigned mathMode = 0;
        DrawSurfaceParams params;
        std::vector<DrawVertex> vertices;
        std::function<void()> task; // instead of a draw: run this (in order with the draw jobs)
    };

    SurfaceBuilder(ResidentScene& scene, bool async, bool assist = true)
        : scene_(scene), async_(async), assist_(assist) {
        if (async_)
            thread_ = std::thread([this] {
                nameCurrentThread(L"SurfaceBuilder");
                run();
            });
    }
    ~SurfaceBuilder() {
        if (thread_.joinable()) {
            {
                std::lock_guard lock(mutex_);
                stop_ = true;
            }
            wake_.notify_one();
            thread_.join();
        }
    }
    SurfaceBuilder(const SurfaceBuilder&) = delete;
    SurfaceBuilder& operator=(const SurfaceBuilder&) = delete;

    bool async() const { return async_; }
    // Mirrors the camera cache of the synchronous path: configure only when the camera serial or xyoffset changed.
    bool needsConfigure(uint64_t serial, uint64_t xyoffset) {
        if (serial == cameraSerial_ && xyoffset == cameraXY_)
            return false;
        cameraSerial_ = serial;
        cameraXY_ = xyoffset;
        return true;
    }
    // The camera the next job converts with (the latest staged one wins, as the latest configure did).
    void stageCamera(const SceneGuideCamera& camera, uint64_t xyoffset) {
        staged_ = true;
        stagedCamera_ = camera;
        stagedXY_ = xyoffset;
        ++stages_;
    }
    // The camera the builder converts the next draw with (the latest staged one), and how many were staged so far
    // (0: none, the builder's camera is still unconfigured). Producer side (surface_gpu.h).
    uint64_t stages() const { return stages_; }
    const SceneGuideCamera& latestCamera() const { return stagedCamera_; }
    uint64_t latestXY() const { return stagedXY_; }

    // A job for the list's world epoch with an empty vertex vector whose capacity is reused.
    Job makeJob(SurfaceList* list, uint64_t epoch) {
        Job job;
        job.list = list;
        job.epoch = epoch;
        if (staged_) {
            job.configure = true;
            job.camera = stagedCamera_;
            job.xyoffset = stagedXY_;
            staged_ = false;
        }
        if (async_) {
            std::lock_guard lock(mutex_);
            if (!spare_.empty()) {
                job.vertices = std::move(spare_.back());
                spare_.pop_back();
            }
        }
        job.vertices.clear();
        job.mathMode = currentMathMode();
        return job;
    }
    // Synchronous mode: processes in place without copying vertices (vertices may then stay empty).
    void submit(Job&& job, const DrawVertex* vertices, uint32_t count) {
        if (!async_) {
            process(job, vertices, count);
            return;
        }
        job.vertices.assign(vertices, vertices + count);
        enqueue(std::move(job));
    }
    // Submission and drains are serialized by one producer. Normally keep model work overlapped
    // with rendering on the worker; a real draw backlog at the preceding join gives it priority.
    bool preferIndependentPreparation() const { return deferNextPreparation_ || bool(independentTask_); }
    void stageIndependentTask(std::function<void()> task) {
        deferNextPreparation_ = false;
        independentMathMode_ = currentMathMode();
        independentTask_ = std::move(task); // a newer immutable snapshot supersedes unused work
    }
    void submitTask(std::function<void()> task) {
        if (!async_) {
            task();
            return;
        }
        Job job;
        job.task = std::move(task);
        job.mathMode = currentMathMode();
        enqueue(std::move(job));
    }
    bool hasIndependentTask() const { return bool(independentTask_); }
    void finishIndependentTask() {
        if (!independentTask_)
            return;
        auto task = std::exchange(independentTask_, {});
        RestoreMathMode restore;
        setMathMode(independentMathMode_);
        task();
    }
    // Finish independent producer work before waiting for the ordered geometry jobs.
    void drain(CpuProfile* profile = nullptr) {
        finishIndependentTask();
        if (!async_)
            return;
        std::unique_lock lock(mutex_);
        if (completed_ == submitted_)
            return;
        ++drainWaits_;
        if (!assist_ && parked_ && !queue_.empty()) { // jobs too few to have woken it (enqueue)
            parked_ = false;
            wake_.notify_one();
        }
        if (!assist_ || queue_.empty() || (workerBusy_ && queue_.size() < kBatchSize)) {
            CpuProfile::Scope wait(profile, CpuProfile::SurfaceWait);
            done_.wait(lock, [this] { return completed_ == submitted_; });
            return;
        }

        // The producer has reached a reader and can run the remaining FIFO itself. Wait only
        // for the already claimed batch. Exactly one thread owns the camera, lists and resident
        // material updates at a time; the worker cannot start another batch during this handoff.
        producerJoining_ = true;
        if (workerBusy_) {
            CpuProfile::Scope wait(profile, CpuProfile::SurfaceWait);
            done_.wait(lock, [this] { return !workerBusy_; });
        }
        std::deque<Job> tail;
        tail.swap(queue_);
        if (tail.size() >= kBatchSize)
            deferNextPreparation_ = true;
        producerJoining_ = false; // the sole producer owns the detached tail and submits nothing until drain returns
        lock.unlock();
        {
            CpuProfile::Scope assist(profile, CpuProfile::SurfaceAssist);
            RestoreMathMode restore;
            for (auto& job : tail)
                execute(job);
        }
        lock.lock();
        for (auto& job : tail)
            recycle(job);
        completed_ += tail.size();
        lock.unlock(); // discard any surplus vertex storage outside the queue lock
    }
    uint64_t drainWaits() const { return drainWaits_; }
    // GSR_STREAM_CUTS=0 (comparison): the thread is woken for every draw that finds the queue empty. Producer side.
    void setEagerWake(bool on) { eagerWake_ = on; }

private:
    static unsigned currentMathMode() {
#if (defined(_M_X64) || defined(_M_IX86) || defined(__SSE__)) && !defined(__EMSCRIPTEN__)
        return _mm_getcsr();
#else
        return static_cast<unsigned>(std::fegetround());
#endif
    }
    static void setMathMode(unsigned mode) {
#if (defined(_M_X64) || defined(_M_IX86) || defined(__SSE__)) && !defined(__EMSCRIPTEN__)
        if (_mm_getcsr() != mode)
            _mm_setcsr(mode);
#else
        if (mode != static_cast<unsigned>(-1) && static_cast<unsigned>(std::fegetround()) != mode)
            std::fesetround(static_cast<int>(mode));
#endif
    }
    struct RestoreMathMode {
        unsigned saved = currentMathMode();
        ~RestoreMathMode() { setMathMode(saved); }
    };
    void process(const Job& job, const DrawVertex* vertices, uint32_t count) {
        auto& list = *job.list;
        if (list.epoch != job.epoch) {
            list.triangles.clear();
            list.epoch = job.epoch;
        }
        if (job.configure)
            camera_.configure(job.camera, job.xyoffset);
        reconstructDraw(job.params, vertices, count, camera_, scene_, list.triangles);
    }
    void execute(Job& job) {
        setMathMode(job.mathMode);
        if (job.task) {
            job.task();
            job.task = {}; // release captured snapshots outside the queue lock
        } else
            process(job, job.vertices.data(), uint32_t(job.vertices.size()));
    }
    void recycle(Job& job) {
        if (spare_.size() < 64 && job.vertices.capacity())
            spare_.push_back(std::move(job.vertices));
    }
    void enqueue(Job&& job) {
        bool wake;
        {
            std::lock_guard lock(mutex_);
            // Waking a parked thread costs more than most draws take to reconstruct, and a draw usually found it parked
            // again. It is woken for a whole batch; a few draws left over at the end wait for the drain, which runs
            // them on the producer.
            wake = eagerWake_ ? queue_.empty() : parked_ && (queue_.size() + 1 >= kBatchSize || job.task);
            queue_.push_back(std::move(job));
            ++submitted_;
            if (wake)
                parked_ = false;
        }
        if (wake)
            wake_.notify_one();
    }
    void run() {
        // Under load there can be hundreds of queued draws. Take a small FIFO batch per lock
        // acquisition, returning vertex storage regularly so the producer can reuse it.
        std::array<Job, kBatchSize> batch;
        std::unique_lock lock(mutex_);
        for (;;) {
            const auto work = [this] { return stop_ || (!producerJoining_ && !queue_.empty()); };
            while (!work()) {
                parked_ = true;
                wake_.wait(lock);
            }
            parked_ = false;
            if (queue_.empty())
                return;
            const size_t count = std::min(batch.size(), queue_.size());
            for (size_t i = 0; i < count; ++i) {
                batch[i] = std::move(queue_.front());
                queue_.pop_front();
            }
            workerBusy_ = true;
            lock.unlock();
            for (size_t i = 0; i < count; ++i)
                execute(batch[i]);
            lock.lock();
            workerBusy_ = false;
            for (size_t i = 0; i < count; ++i)
                recycle(batch[i]);
            completed_ += count;
            if (producerJoining_ || completed_ == submitted_)
                done_.notify_all();
        }
    }

    static constexpr size_t kBatchSize = 8;
    ResidentScene& scene_;
    const bool async_, assist_;
    CachedRasterToWorld camera_; // builder side (or worker side in synchronous mode)
    uint64_t cameraSerial_ = ~0ull, cameraXY_ = 0;
    bool staged_ = false;
    uint64_t stages_ = 0;
    SceneGuideCamera stagedCamera_;
    uint64_t stagedXY_ = 0;
    std::function<void()> independentTask_; // producer-owned, never accessed by the worker
    unsigned independentMathMode_ = 0;
    bool deferNextPreparation_ = false;
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::deque<Job> queue_;
    std::vector<std::vector<DrawVertex>> spare_;
    uint64_t submitted_ = 0, completed_ = 0, drainWaits_ = 0;
    bool stop_ = false, workerBusy_ = false, producerJoining_ = false;
    bool parked_ = false;    // the thread waits for wake_ and nobody has notified it yet
    bool eagerWake_ = false; // producer only
    std::thread thread_;
};

// What the ray-surface submission of one draw reads, taken at the draw (gs_draw.inl). The draw's vertices are passed
// separately: a draw whose vertices only the GPU computed (a vertex-program batch, streamed out) is submitted once they
// are read back, and so is every later draw meanwhile, so the builder sees the draws in their order either way.
struct DrawInput {
    SurfaceList* list = nullptr;
    uint64_t epoch = 0;
    bool firstOfEpoch = false; // the target's first draw reaching the builder in this world: its job starts the list
    SceneGuideCamera camera;   // staged when the builder's camera key differs
    uint64_t cameraSerial = 0;
    GsDrawState s{};
    bool nativeWaterPass = false, haveTex = false, texIsRT = false, residentWater = false;
    uint8_t texMinimumAlpha = 0;
    float vertexAlpha = -1; // the smallest vertex alpha of the draw when the caller has it; negative: taken here
    uint32_t reflectionTexture = ~0u;
    bool streamed = false; // a vertex-program batch (GSR_SURFACE_STATS)
};

// The eligibility terms of one draw for the ray scene (the former body of the surface block in Impl::draw): fills `d`
// and returns whether the draw is eligible at all.
inline bool drawParams(const DrawInput& in, const DrawVertex* v, uint32_t count, DrawSurfaceParams& d) {
    const GsDrawState& s = in.s;
    const bool zmsk = (s.zbuf >> 32) & 1;
    // Eligibility is proved against native layer geometry, independent
    // of level, texture format, palette animation or vertex tint.
    const bool waterState =
        in.nativeWaterPass || (in.residentWater && zmsk && in.haveTex && !in.texIsRT && (s.flags & DF_ABE));
    bool constantAlphaPass = false;
    const uint32_t alphaTest = uint32_t(bitsOf(s.test, 1, 3)), alphaRef = uint32_t(bitsOf(s.test, 4, 8));
    float vertexAlpha = in.vertexAlpha;
    if (vertexAlpha < 0) {
        vertexAlpha = 255;
        for (uint32_t i = 0; i < count; ++i)
            vertexAlpha = std::min(vertexAlpha, v[i].a);
    }
    const bool textureAlpha = in.haveTex && bitsOf(s.tex0, 34, 1) != 0;
    if ((!textureAlpha || (bitsOf(s.tex0, 35, 2) == 0 && vertexAlpha >= 128)) &&
        ((alphaTest == 5 && (textureAlpha ? in.texMinimumAlpha : vertexAlpha) >= alphaRef) ||
         (alphaTest == 6 && (textureAlpha ? in.texMinimumAlpha : vertexAlpha) > alphaRef)))
        constantAlphaPass = true;
    // A passing alpha test does not make a blended terrain/detail
    // layer opaque. Only a fully replacing GS blend may occlude rays.
    const bool opaqueBlend =
        !(s.flags & DF_ABE) || (s.alpha == 0x44 && vertexAlpha >= 128 &&
                                (!textureAlpha || (bitsOf(s.tex0, 35, 2) == 0 && in.texMinimumAlpha >= 128)));
    const bool opaqueEligible = !zmsk && opaqueBlend && (!(s.test & 1) || alphaTest == 1 || constantAlphaPass);
    const bool materialEligible =
        in.haveTex && !in.texIsRT && (!(s.flags & DF_ABE) || s.alpha == 0x44) && (!(s.test & 1) || alphaTest != 0);
    d = DrawSurfaceParams{};
    d.waterState = waterState;
    d.nativeWaterPass = in.nativeWaterPass;
    d.opaqueEligible = opaqueEligible;
    d.materialEligible = materialEligible;
    d.transparent = (s.flags & DF_ABE) != 0 && !opaqueBlend;
    d.textureAlpha = textureAlpha;
    d.fst = (s.flags & DF_FST) != 0;
    d.alphaTest = (s.test & 1) ? alphaTest : 1;
    d.failedWaterWritesColor = alpha::failurePass(uint32_t(bitsOf(s.test, 12, 2)), 7, false).colorMask != 0;
    d.alphaReference = float(alphaRef);
    d.textureFunction = uint32_t(bitsOf(s.tex0, 35, 2));
    if (in.haveTex && !in.texIsRT)
        d.texture = in.reflectionTexture;
    d.texWidth = float(1u << bitsOf(s.tex0, 26, 4));
    d.texHeight = float(1u << bitsOf(s.tex0, 30, 4));
    d.streamed = in.streamed;
    return opaqueEligible || materialEligible || waterState;
}

// The eligibility of one draw for the ray scene and its job.
inline void submitDraw(SurfaceBuilder& builder, const DrawInput& in, const DrawVertex* v, uint32_t count) {
    // Same camera cache key as before the builder: every draw reaching this point may reconfigure it.
    if (builder.needsConfigure(in.cameraSerial, in.s.xyoffset))
        builder.stageCamera(in.camera, in.s.xyoffset);
    DrawSurfaceParams params;
    const bool eligible = drawParams(in, v, count, params);
    if (!eligible && !in.firstOfEpoch)
        return;
    // Conversion to world space, the resident match/observe and the append run on the builder (in submission order);
    // readers of the results drain it first. A job without vertices only starts the target's list for this world,
    // like the clear the inline loop did at every draw reaching it.
    auto job = builder.makeJob(in.list, in.epoch);
    job.params = params;
    builder.submit(std::move(job), v, eligible ? count : 0);
}

// GSR_SURFACE_STATS: one line of the counters, at most every five seconds.
inline void logSurfaceStats() {
    if (!SurfaceStats::enabled())
        return;
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(5))
        return;
    last = now;
    auto& c = SurfaceStats::get().count;
    for (unsigned k = 0; k < 2; ++k)
        std::fprintf(stderr,
                     "[surface-stats] %s draws=%llu water_draws=%llu triangles=%llu invalid=%llu water=%llu "
                     "observed=%llu emitted=%llu skipped=%llu\n",
                     k ? "program" : "other", (unsigned long long)c[k][0].load(), (unsigned long long)c[k][1].load(),
                     (unsigned long long)c[k][2].load(), (unsigned long long)c[k][3].load(),
                     (unsigned long long)c[k][4].load(), (unsigned long long)c[k][5].load(),
                     (unsigned long long)c[k][6].load(), (unsigned long long)c[k][7].load());
}

// GSR_SURFACE_HASH: one value for a world's reconstructed triangles, every field in list order (no padding bytes), so
// two vertex paths can be compared on the same paused scene.
inline uint64_t listHash(const std::vector<Triangle>& list) {
    uint64_t h = 1469598103934665603ull;
    const auto word = [&h](uint32_t v) { h = (h ^ v) * 1099511628211ull; };
    const auto real = [&word](float f) {
        uint32_t v;
        std::memcpy(&v, &f, 4);
        word(v);
    };
    for (const Triangle& t : list) {
        for (const Point& q : t.p) {
            real(q.x);
            real(q.y);
            real(q.z);
        }
        for (float f : t.color)
            real(f);
        for (const auto& row : t.lighting)
            for (float f : row)
                real(f);
        for (const auto& row : t.uv)
            for (float f : row)
                real(f);
        for (float f : t.opacity)
            real(f);
        word(t.texture);
        word(t.alphaTest);
        word(t.textureFunction);
        real(t.alphaReference);
        real(t.roughness);
        real(t.reflectance);
        word(uint32_t(t.water) | uint32_t(t.vertexLit) << 1 | uint32_t(t.textureAlpha) << 2 |
             uint32_t(t.transparent) << 3 | uint32_t(t.shadowGeometry) << 4);
    }
    return h;
}

// One vertex of a vertex-program draw as the exact shader computes it (VSProgramRaw, VP_RAW_ONLY), streamed out.
struct RawVertex {
    uint32_t place[4];  // x, y (12.4 fixed point, low 16 bits), z, fog lane (bits 4..11 fog)
    uint32_t colour[4]; // r g b a, 0..255
    uint32_t stq[4];    // float bits of s, t, q; the fourth word is unused
};
static_assert(sizeof(RawVertex) == 48, "the stream-out layout");

// One triangle list vertex as GsCore::kick and toDV make it from the same values (ST/Q, no FST: program_draw::
// stateTakes declines FST records).
inline DrawVertex drawVertexOf(uint32_t x, uint32_t y, uint32_t z, uint32_t fog, const uint32_t colour[4],
                               const uint32_t stq[3], uint64_t xyoffset) {
    const int ofx = (int)(xyoffset & 0xFFFF), ofy = (int)((xyoffset >> 32) & 0xFFFF);
    DrawVertex d;
    d.x = ((int)(x & 0xFFFF) - ofx) * (1.0f / 16.0f);
    d.y = ((int)(y & 0xFFFF) - ofy) * (1.0f / 16.0f);
    d.z = (float)z;
    d.fog = (float)(fog & 0xFFu);
    d.r = (float)(colour[0] & 0xFFu);
    d.g = (float)(colour[1] & 0xFFu);
    d.b = (float)(colour[2] & 0xFFu);
    d.a = (float)(colour[3] & 0xFFu);
    std::memcpy(&d.s, &stq[0], 4);
    std::memcpy(&d.t, &stq[1], 4);
    std::memcpy(&d.q, &stq[2], 4);
    return d;
}
inline DrawVertex drawVertexOf(const RawVertex& r, uint64_t xyoffset) {
    return drawVertexOf(r.place[0], r.place[1], r.place[2], r.place[3] >> 4, r.colour, r.stq, xyoffset);
}
// emitTri without IIP: every vertex of a triangle takes the colour of its last one.
inline void flatShade(DrawVertex* v, uint32_t count) {
    for (uint32_t i = 0; i + 2 < count; i += 3)
        for (uint32_t j = 0; j < 2; ++j) {
            v[i + j].r = v[i + 2].r;
            v[i + j].g = v[i + 2].g;
            v[i + j].b = v[i + 2].b;
            v[i + j].a = v[i + 2].a;
        }
}

// The triangle list vertices of a strip batch (not the batch path) evaluated on the CPU with the VU's arithmetic, in
// index order: what the core's kick would have queued for the same records. Appended to `out`.
inline void evaluateBatch(const VertexProgramBatch& batch, const GsDrawState& s, std::vector<DrawVertex>& out) {
    const size_t first = out.size();
    out.reserve(first + batch.indexCount);
    for (uint32_t k = 0; k < batch.indexCount; ++k) {
        const VertexProgramVertex& pv = batch.vertices[batch.indices[k]];
        const vp::Output o = vp::evaluate(pv.program, batch.constants[pv.constants], pv.in);
        const uint32_t colour[4] = {o.r, o.g, o.b, o.a};
        const uint32_t stq[3] = {o.s, o.t, o.q};
        out.push_back(drawVertexOf(o.x, o.y, o.z, o.fog, colour, stq, s.xyoffset));
    }
    if (!(s.flags & DF_IIP))
        flatShade(out.data() + first, batch.indexCount);
}

// Surface submissions held back behind a draw whose vertices are still on the GPU (gs_draw.inl, flushSurfaces).
struct PendingDraws {
    struct Draw {
        DrawInput in;
        uint32_t first = 0, count = 0; // in `vertices` (CPU draws), or in the backend's stream (gpu)
        bool gpu = false;
        uint32_t check = 0; // GSR_VERTEX_SURFACE_VERIFY: first of the CPU evaluation in `checks` (gpu draws)
    };
    std::vector<Draw> draws;
    std::vector<Draw> carried; // GSR_VERTEX_SURFACE=late: streamed draws of the previous world, waiting for its copy
    std::vector<DrawVertex> vertices, checks, scratch;
    std::vector<DrawVertex> converted; // flushSurfaces: streamed vertices read back, kept for the next flush
    uint64_t streamed = 0, compared = 0, differing = 0, flushes = 0;
    bool empty() const { return draws.empty(); }
    void clear() {
        draws.clear();
        vertices.clear();
        checks.clear();
    }
};
} // namespace gsr::surface
