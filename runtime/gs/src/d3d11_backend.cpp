// D3D11Backend: the BackendApi of this backend. The forwarding and the phase machine are shared (gs_backend_api.inl);
// this file holds the hooks it asks for and what only this backend answers (present wait, motion-scope batching,
// DLSS and neural rendering).
#include "d3d11_backend_impl.h"
#include "ray_status.h"
#include "upscaler_factory.h"

#include <gsr/latency.h>

namespace gsr::backend_hook {

// Backend interface of gs_backend_api.inl.
inline void constructed(D3D11Backend::Impl& s, std::atomic<bool>& lostNow) {
    s.lost = &lostNow; // a removed device closes gsr::Backend's latch at the next forwarded call
}
inline void releaseBeforeWorkers(D3D11Backend::Impl& s) {
    if (s.upLog || std::getenv("GSR_MATERIAL_LOG"))
        std::fprintf(stderr, "[material] exit: mode %u, %llu material maps loaded (%.1f MB), %llu draws shaded\n",
                     (unsigned)s.materialMode, (unsigned long long)s.materialGpu.texturesLoaded,
                     s.materialGpu.bytes / 1048576.0, (unsigned long long)s.materialGpu.draws);
    s.joinPrewarm(); // its shader objects and ray device use the device
    s.tp.reset();    // release the upscaler before context/device teardown
    s.combinedSr.reset();
    s.neuralCompose.reset();
    s.neuralSession.reset();
    s.neuralGuides.reset();
    dlssShutdown(s.dev.Get());
}
inline void markGpuPass(D3D11Backend::Impl& s, gpupass::Pass pass, bool begin) {
    s.gpuPasses.mark(pass, begin);
}
inline void worldPhaseOpened(D3D11Backend::Impl& s) {
    latency::worldStarted();
    if (s.neuralEnabled)
        s.neuralStatusText = "Waiting for a valid world camera, depth and render target.";
}
inline void motionWorldOpened(D3D11Backend::Impl& s) {
    s.motionOrdinals.clear();
}
inline void levelHistoryReset(D3D11Backend::Impl& s) {
    s.upReset = s.neuralReset = true;
    s.camPrevValid = false;
    s.neuralPrevious = {};
    s.modelMotion.reset();
    s.modelWorker.finish();
    s.pendingModels.ready = false;
    s.pendingModels.scene.reset();
    s.pendingModels.previous.reset();
    s.foreignContext(); // the combined upscaler may use the context through its own pointer
    if (s.combinedSr)
        s.combinedSr->reset();
}
inline void sceneModelsNoted(D3D11Backend::Impl& s) {
    // Keep both snapshots alive until this world's motion preparation runs.
    if (s.nativeModels && s.modelMotion.previous() && (s.neuralEnabled || s.combinedSr || s.frameGenGuides()) &&
        s.surfaceBuilder->async()) {
        auto& target = s.pendingModels;
        const bool newPath = !dlssCpuToggledOff();
        // The world's end sends the snapshot again when a native shadow claimed a caster (drakan_dlss.cpp). Its poses
        // are the ones already prepared or being prepared. (GSR_MOTION_PREPARE_VERIFY prepares both and logs them.)
        if (newPath && target.ready && target.scene && s.nativeModels->poses &&
            target.scene->poses == s.nativeModels->poses && target.previous == s.modelMotion.previous() &&
            !runtimeFlags().motionPrepareVerify) {
            target.scene = s.nativeModels;
            return;
        }
        auto prepare = [&s, scene = s.nativeModels, previous = s.modelMotion.previous(), epoch = s.motionEpoch] {
            auto& pending = s.pendingModels;
            motion::Models::prepareFrom(previous.get(), *scene, false, pending.frame, pending.scratch);
            if (runtimeFlags().motionPrepareVerify) {
                // GSR_MOTION_PREPARE_VERIFY: what this preparation gives, per world; with DRAKAN_SCENE_SHADOW_RESEND=1
                // a world's start and end snapshots both log one, and equal hashes show the second changed nothing.
                uint64_t hash = 1469598103934665603ull;
                const auto mix = [&hash](const void* data, size_t bytes) {
                    const auto* p = static_cast<const uint8_t*>(data);
                    for (size_t i = 0; i < bytes; ++i)
                        hash = (hash ^ p[i]) * 1099511628211ull;
                };
                mix(pending.frame.vertices.data(), pending.frame.vertices.size() * sizeof(pending.frame.vertices[0]));
                for (const auto& t : pending.frame.textures)
                    mix(&t.identity, sizeof t.identity);
                std::fprintf(stderr, "[model-prepare] epoch=%llu scene=%p vertices=%zu textures=%zu hash=%016llx\n",
                             (unsigned long long)epoch, (const void*)scene.get(), pending.frame.vertices.size(),
                             pending.frame.textures.size(), (unsigned long long)hash);
            }
        };
        // GSR_MODEL_MOTION_WORKER (default on): on a thread of its own, so that the surface builder's draw jobs do not
        // wait for it nor it for them. It reads the two snapshots only. One preparation at a time writes the frame:
        // the previous one is over here unless its world was never resolved.
        const bool onWorker = newPath && runtimeFlags().modelMotionWorker;
        s.modelWorker.finish();
        if (onWorker && !target.onWorker)
            s.drainSurfaces();
        // Read by prepareModelGuides after the preparation is complete (modelWorker.finish() or the builder's drain).
        target.scene = s.nativeModels;
        target.previous = s.modelMotion.previous();
        target.ready = true;
        target.onWorker = onWorker;
        if (onWorker)
            s.modelWorker.submit(std::move(prepare));
        else if (s.surfaceBuilder->preferIndependentPreparation())
            s.surfaceBuilder->stageIndependentTask(std::move(prepare));
        else
            s.surfaceBuilder->submitTask(std::move(prepare));
    }
}
inline bool rayDeviceMissing(D3D11Backend::Impl&, [[maybe_unused]] std::string& status) {
#ifdef GSR_HAVE_DXR_WATER
    return false;
#else
    status = "DXR water unavailable in this build (requires DXC and the D3D12 interop module)";
    return true;
#endif
}
inline surface::RayWater* acquireRayPass(D3D11Backend::Impl& s) {
    return s.rayPass();
}
inline const surface::RayWater* rayPassOf(const D3D11Backend::Impl& s) {
    return s.waterRenderer.get();
}
constexpr const char* kRayReflectionsName = "DXR reflections";
constexpr const char* kRayImageSuffix = "";

} // namespace gsr::backend_hook

#define GSR_IMPL D3D11Backend::Impl
#define GSR_BACKEND D3D11Backend
#include "gs_backend_api.inl"
#undef GSR_BACKEND
#undef GSR_IMPL

namespace gsr {

uint32_t D3D11Backend::autoScaleLimit() const {
    return m_impl->autoScaleLimit;
}

void D3D11Backend::draw(const GsDrawState& st, const ClutBuf& clut, const DrawVertex* v, uint32_t count) {
    m_impl->pendingMotionBase = v;
    m_impl->pendingMotionCount = count;
    m_impl->draw(st, clut, v, count);
    // Notes the draw did not walk (no temporal world, a skipped or split draw): the scope still advances.
    if (m_impl->pendingMotionNotes)
        for (uint32_t i = 0; i < m_impl->pendingMotionNoteCount; ++i)
            m_impl->applyObjectMotion(m_impl->pendingMotionNotes[i].scope);
    m_impl->pendingMotionNotes = nullptr;
    m_impl->pendingMotionNoteCount = 0;
}
void D3D11Backend::drawSegments(const DrawSegment* segments, uint32_t segmentCount, const DrawVertex* v,
                                uint32_t count) {
    m_impl->pendingMotionNotes = nullptr; // the core never joins a batch with object-motion notes
    m_impl->pendingMotionNoteCount = 0;
    m_impl->drawSegments(segments, segmentCount, v, count);
}
bool D3D11Backend::deferObjectMotion() const {
    static const bool enabled = [] {
        const char* value = std::getenv("GSR_MOTION_BATCH");
        return !value || value[0] != '0';
    }();
    return enabled;
}
void D3D11Backend::setMotionNotes(const motion::Note* notes, uint32_t count) {
    m_impl->pendingMotionNotes = count ? notes : nullptr;
    m_impl->pendingMotionNoteCount = count;
}
void* D3D11Backend::beginPresentWait() {
    return m_impl->beginPresentWait();
}
bool D3D11Backend::waitPresentHandle(void* wait, uint32_t timeoutMs) {
    const bool ready = WaitForSingleObjectEx(wait, timeoutMs, FALSE) == WAIT_OBJECT_0;
    CloseHandle(wait);
    return ready;
}
void D3D11Backend::endPresentWait(bool ready) {
    m_impl->presentSlotHeld = ready;
}
void D3D11Backend::setVsync(bool on) {
    m_impl->vsyncOn = on;
}
void D3D11Backend::Impl::applyObjectMotion(const ObjectMotionScope& scope) {
    applyObjectScope(*this, scope);
}
double D3D11Backend::upscaleGpuMs() const {
    return m_impl->tp ? m_impl->tp->lastGpuMs() : 0.0;
}
void D3D11Backend::upscaleCut() {
    m_impl->foreignContext(); // the upscalers may use the context through their own pointers
    m_impl->discardTemporalWorlds();
    m_impl->neuralReset = true;
    m_impl->neuralPrevious = {};
    m_impl->motionHistory.reset();
    if (m_impl->combinedSr)
        m_impl->combinedSr->reset();
    m_impl->finalizeAllWorlds();
    m_impl->upReset = true;
    m_impl->camPrevValid = false;
    m_impl->camCur = {};
    for (auto& r : m_impl->rts)
        r->wstate = 0;
}
bool D3D11Backend::upscaleAvailable(std::string& status) const {
    return gsr::upscalerAvailable(m_impl->upVendor, m_impl->dev.Get(), status);
}
bool D3D11Backend::upscalerAvailable(UpscalerVendor vendor, std::string& status) const {
    return gsr::upscalerAvailable(vendor, m_impl->dev.Get(), status);
}
UpscalerVendor D3D11Backend::upscalerInUse() const {
    const UpscalerVendor running = m_impl->combinedSr ? m_impl->combinedSr->vendor() : UpscalerVendor::Auto;
    return running != UpscalerVendor::Auto ? running : firstUpscaler(m_impl->upVendor, m_impl->dev.Get());
}
bool D3D11Backend::neuralRenderingAvailable(std::string& status) const {
    return m_impl->neuralAvailable(status);
}
std::string D3D11Backend::frameGenerationStatus() const {
    return m_impl->frameGenStatus();
}
std::string D3D11Backend::neuralRenderingStatus() const {
    return m_impl->neuralStatus();
}

std::unique_ptr<BackendApi> createD3D11Backend(LocalMemory& mem, const Config& cfg, Stats& stats) {
    return std::make_unique<D3D11Backend>(mem, cfg, stats);
}
bool d3d11WaitPresentHandle(void* wait, uint32_t timeoutMs) {
    return D3D11Backend::waitPresentHandle(wait, timeoutMs);
}

} // namespace gsr
