// Drakan: optional upscaler glue (NVIDIA DLSS, AMD FSR), see drakan_dlss.h and docs/reference/dlss.md.
#include "drakan_dlss.h"
#include "drakan_region.h"
#include "gs/gs_scene_sync_profile.h"
#include "drakan_config.h"
#include "drakan_guest_layout.h"
#include "drakan_lifecycle.h"
#include "drakan_vu1_hook.h"
#include "drakan_scene_camera.h"
#include "drakan_scene_geometry.h"
#include "drakan_scene_models.h"
#include "drakan_shadow_ownership.h"
#include "drakan_scene_assets.h"
#include "drakan_object_motion.h"
#include "ps2_runtime.h"
#include "runtime/ps2_readback.h"
#include "runtime/ps2_vu1_async.h"
#include "runtime/gs/gs_gsr_bridge.h"

#include <array>
#include <gsr/gsr.h>
#include <gsr/latency.h>

#include <atomic>
#include <mutex>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <functional>
#include <memory>
#include <new>
#include <optional>

#include "runtime/ps2_render_queue.h"

namespace drakan_dlss {
static drakan_scene_models::Assets reflectionAssets;
static drakan_shadow::Frame shadowFrame;
void noteNativeCharacterShadow(uint32_t object) {
    object &= 0x1fffffffu;
    const auto found = drakan_scene_models::generations.find(object);
    if (found != drakan_scene_models::generations.end())
        shadowFrame.record(object, found->second);
}
void setAssetSource(hle::IsoFs* fs) {
    reflectionAssets.source(fs);
}
namespace {
bool g_riftCrystal = false; // EE thread
GsrBridge* g_bridge = nullptr;
gsr::Renderer* g_gs = nullptr;
std::atomic<bool> g_tap{false};
std::mutex g_mutex;
bool g_requested = false;
std::atomic<bool> g_neuralRequested{false};
struct FrameGeneration {
    uint32_t multiplier = 1, generator = 0, reflex = 0;
};
FrameGeneration g_frameGeneration; // g_mutex
FrameGeneration frameGenerationFromText(const std::string& amount, const std::string& generator,
                                        const std::string& reflex) {
    const auto is = [](const std::string& text, const char* value) {
        return drakan_cfg::compareNoCase(text.c_str(), value) == 0;
    };
    FrameGeneration f;
    f.multiplier = is(amount, "2x") || is(amount, "on") ? 2u : is(amount, "3x") ? 3u : is(amount, "4x") ? 4u : 1u;
    f.generator = is(generator, "dlss") ? 1u : is(generator, "fsr") ? 2u : 0u;
    f.reflex = is(reflex, "on") ? 1u : is(reflex, "boost") ? 2u : 0u;
    return f;
}
std::atomic<const std::atomic<uint64_t>*> g_ticks{nullptr};
std::condition_variable g_idle;
unsigned g_active = 0;
// Never hold g_mutex across renderer/queue calls: the GS worker can query status from an overlay callback.
struct Lease {
    GsrBridge* bridge;
    gsr::Renderer* gs;
    Lease() {
        std::lock_guard<std::mutex> lock(g_mutex);
        bridge = g_bridge;
        gs = g_gs;
        ++g_active;
    }
    ~Lease() {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (--g_active == 0)
            g_idle.notify_all();
    }
};
void sceneSink(PS2Runtime& runtime, const gsr::SceneGuideCamera& camera, void*) {
    auto lease = std::make_shared<Lease>();
    // World/UI boundaries also drive native rendering (HUD classification).
    // Only the bridge lifetime gates them; SR/NR controls the expensive taps.
    if (!lease->bridge)
        return;
    const bool async = vu1async::renderQueueEnabled();
    const auto send = [lease, async](auto action) {
        if (async)
            vu1async::submitRenderTask([lease, action = std::move(action)] { action(*lease->bridge); });
        else
            action(*lease->bridge);
    };
    static drakan_pacing::SceneSyncProfile profile;
    profile.begin();
    const bool before = profile.enabled() && vu1async::g_pending.load(std::memory_order_acquire) != 0;
    runtime.memory().processPendingTransfers();
    profile.transfersDone();
    const bool after = profile.enabled() && vu1async::g_pending.load(std::memory_order_acquire) != 0;
    if (!async)
        vu1async::sync();
    profile.finish(camera.sourcePc, (camera.flags & gsr::SceneGuideCamera::EndWorld) != 0, before, after);
    // Publish ownership before EndWorld can trigger the modern pass. The initial immutable snapshot was captured
    // before native projector calls; this second snapshot carries only this world's actual projector requests.
    // Only the ray passes read that ownership (SceneModelInstance::nativeShadow). Without a ray effect, or without a
    // request, the second snapshot equals the first in everything else, and sending it again only made the renderer
    // prepare this world's model motion a second time at its end, which the renderer then waited for
    // (DRAKAN_SCENE_SHADOW_RESEND=1: send it anyway, as before).
    static const bool alwaysResend = [] {
        const char* value = std::getenv("DRAKAN_SCENE_SHADOW_RESEND");
        return value && value[0] == '1';
    }();
    constexpr bool sceneModels = drakan_region::supports(drakan_region::Feature::SceneHooks);
    if (sceneModels && (camera.flags & gsr::SceneGuideCamera::EndWorld) &&
        (camera.sourcePc == 0x147690u || camera.sourcePc == 0x139010u)) {
        const bool rayReaders = lease->gs && lease->gs->waterRenderingRequested();
        if (!alwaysResend && !gsr::dlssPathToggledOff() && (!rayReaders || !shadowFrame.owns()))
            shadowFrame.begin(nullptr);
        else if (auto models = shadowFrame.finish()) {
            static bool logged = false;
            const auto count = std::count_if(models->instances.begin(), models->instances.end(),
                                             [](const auto& model) { return model.nativeShadow; });
            if (count && !logged) {
                logged = true;
                std::fprintf(stderr,
                             "[shadow-policy] native projection owns direct casting for %zu caster(s) in this world\n",
                             size_t(count));
            }
            send([models = std::move(models)](GsrBridge& bridge) { bridge.noteSceneModels(models); });
        }
    }
    send([camera](GsrBridge& bridge) { bridge.noteSceneCamera(camera); });
    // World entry precedes camera culling; export resident level layers, not
    // just the current GIF stream. Hash checks avoid reuploading static data.
    if (sceneModels && camera.sourcePc == 0x139010u && !(camera.flags & gsr::SceneGuideCamera::EndWorld)) {
        struct Timed { // PS2X_SCENE_PACING: the capture's EE time, in the [scene-pacing] line
            drakan_pacing::SceneSyncProfile& p;
            std::chrono::steady_clock::time_point begin = p.captureBegin();
            ~Timed() { p.captureEnd(begin); }
        } timed{profile};
        shadowFrame.begin(nullptr);
        static uint64_t identity = 0;
        static uint64_t topology = 0;
        static uint64_t layout = 0;
        static unsigned checks = 0;
        static bool wasOn = false;
        const bool on = lease->gs && lease->gs->sceneModelsRequested();
        const uint32_t terrain = drakan_region::guestAddress(0x4dc110u);
        const auto* ram = runtime.memory().getRDRAM();
        const uint32_t bytes = runtime.memory().guestRamInUse();
        const uint64_t currentLayout = on ? drakan_scene_geometry::layoutIdentity(ram, bytes, terrain) : 0;
        using drakan_region::guestAddress;
        static drakan_scene_models::Capture capture(
            {.cameraPosition = guestAddress(drakan_layout::kWorldView) + drakan_layout::kWorldViewCameraPos,
             .databaseList = guestAddress(0x4dade8u),
             .modelResources = guestAddress(drakan_layout::kModelManager),
             .textureResources = guestAddress(drakan_layout::kTextureManager),
             .objectResources = guestAddress(0x4db4c0u),
             .terrain = terrain,
             .rigidModelVtable = guestAddress(0x519a00u),
             .objectVtable = guestAddress(drakan_layout::kHandleVtable),
             .modelVtable = guestAddress(0x51cc98u),
             .textureVtable = guestAddress(0x51cfe8u),
             .poseUpdate = guestAddress(0x106aa8u)});
        static std::optional<uint64_t> failedLayout;
        if (!on)
            failedLayout.reset();
        if (on && failedLayout == currentLayout)
            return;
        try {
            const bool layoutChanged = currentLayout != layout;
            if (on &&
                (!wasOn || (++checks % 32) == 0 || layoutChanged || (camera.flags & gsr::SceneGuideCamera::Reset))) {
                layout = currentLayout;
                auto geometry = drakan_scene_geometry::capture(ram, bytes, identity, terrain);
                if (geometry.identity != identity || !wasOn) {
                    if (!wasOn && geometry.identity == identity)
                        geometry = drakan_scene_geometry::capture(ram, bytes, 0, terrain);
                    identity = geometry.identity;
                    topology = geometry.topology;
                    std::fprintf(stderr, "[resident-scene] identity=%llx layers=%u waterLayers=%u triangles=%zu\n",
                                 (unsigned long long)identity, geometry.layers, geometry.waterLayers,
                                 geometry.triangles.size());
                    send([geometry = std::move(geometry)](GsrBridge& bridge) { bridge.noteSceneGeometry(geometry); });
                }
            }
            drakan_scene_models::enabled = on;
            if (on) {
                static const bool includeSkyForComparison = [] {
                    const char* value = std::getenv("DRAKAN_RAY_INCLUDE_SKY");
                    if (!value || std::strcmp(value, "1") != 0)
                        return false;
                    std::fprintf(stderr, "[ray-diagnostic] including native sky models for comparison\n");
                    return true;
                }();
                static uint64_t assetLevel = ~0ull;
                if (assetLevel != topology) {
                    reflectionAssets.clear();
                    assetLevel = topology;
                }
                if (!wasOn)
                    capture.reset();
                capture.loadTexture = [](uint32_t id, const std::string& path) {
                    return reflectionAssets.load(id, path);
                };
                // With no ray effect on, only object motion reads the snapshot: models that stand still are
                // left out (DRAKAN_SCENE_CAPTURE_MOTION_ONLY=0 captures everything, for comparisons).
                static const bool motionOnlyAllowed = [] {
                    const char* value = std::getenv("DRAKAN_SCENE_CAPTURE_MOTION_ONLY");
                    return !value || value[0] != '0';
                }();
                capture.motionOnly = motionOnlyAllowed && lease->gs->sceneModelsMotionOnly();
                capture.posedFused = drakan_scene_models::Capture::posedFusedDefault() && !gsr::dlssCanyonToggledOff();
                capture.poseOnly = drakan_scene_models::Capture::poseOnlyDefault() && !gsr::dlssCpuToggledOff();
                auto models = capture.capture(ram, bytes, topology, includeSkyForComparison, g_riftCrystal);
                shadowFrame.begin(models);
                if (!wasOn || checks % 120 == 0)
                    std::fprintf(stderr,
                                 "[resident-models] level=%llx instances=%zu meshes=%zu textures=%zu rejected=%u "
                                 "untextured=%u motionOnly=%d leftOutStill=%u\n",
                                 (unsigned long long)identity, models->instances.size(), models->meshes.size(),
                                 models->textures.size(), models->rejectedInstances, models->untexturedTriangles,
                                 int(models->motionOnly), models->unchangedInstances);
                send([models = std::move(models)](GsrBridge& bridge) { bridge.noteSceneModels(models); });
            }
        } catch (const std::bad_alloc&) {
            // Resident geometry and model snapshots are optional inputs for the PC effects.
            // Release this world's working set and let the native draw continue during memory pressure.
            capture.reset();
            reflectionAssets.clear();
            shadowFrame.begin(nullptr);
            drakan_scene_models::enabled = false;
            wasOn = false;
            failedLayout = currentLayout;
            send([](GsrBridge& bridge) {
                bridge.noteSceneModels(nullptr);
                bridge.noteSceneGeometry({});
            });
            std::fprintf(stderr, "[resident-scene] out of snapshot memory, using native geometry for this layout\n");
            return;
        }
        failedLayout.reset();
        wasOn = on;
    }
}
void objectSink(const gsr::ObjectMotionScope& scope, void*) {
    Lease lease;
    if (g_tap.load(std::memory_order_relaxed) && lease.bridge)
        lease.bridge->noteObjectMotion(scope);
}

gsr::NeuralResolution neuralResolutionFromText(const std::string& value) {
    return drakan_cfg::compareNoCase(value.c_str(), "render") == 0 ? gsr::NeuralResolution::Render
           : drakan_cfg::compareNoCase(value.c_str(), "half") == 0 ? gsr::NeuralResolution::Half
                                                                   : gsr::NeuralResolution::Output;
}
uint32_t modeFromText(const std::string& s) {
    const char* c = s.c_str();
    if (!drakan_cfg::compareNoCase(c, "dlaa"))
        return 1;
    if (!drakan_cfg::compareNoCase(c, "quality") || !drakan_cfg::compareNoCase(c, "on"))
        return 2;
    if (!drakan_cfg::compareNoCase(c, "balanced"))
        return 3;
    if (!drakan_cfg::compareNoCase(c, "performance") || !drakan_cfg::compareNoCase(c, "perf"))
        return 4;
    return 0;
}
uint32_t presetFromText(const std::string& s) {
    const char* c = s.c_str();
    if (!drakan_cfg::compareNoCase(c, "j"))
        return 10;
    if (!drakan_cfg::compareNoCase(c, "k"))
        return 11;
    if (!drakan_cfg::compareNoCase(c, "l"))
        return 12;
    if (!drakan_cfg::compareNoCase(c, "m"))
        return 13;
    return 0;
}

void tapHook(uint32_t addr, uint32_t qw, const uint8_t* vu1) {
    Lease lease;
    if (!g_tap.load(std::memory_order_relaxed) || !lease.bridge)
        return;
    float rows[28];
    std::memcpy(rows, vu1, sizeof(rows));
    lease.bridge->noteVuUpload(addr, qw, rows);
}

// g_mutex held. Frame generation needs the objects' own motion but not the VU1 camera tap.
void installHooks() {
    const bool on = g_bridge && (g_requested || g_neuralRequested);
    drakan_object_motion::setEnabled(on || (g_bridge && g_frameGeneration.multiplier > 1));
    g_tap.store(on);
    drakan_vu1::g_uploadHook.store(on ? &tapHook : nullptr, std::memory_order_release);
}
} // namespace
void commitDisplay(PS2Runtime& runtime) {
    auto lease = std::make_shared<Lease>();
    if (!lease->bridge)
        return;
    // Frame markers for a frame generator's low latency mode; one relaxed load each without one. Only where the
    // renderer counts the same flips (doDisplayCommit).
    struct FrameMarkers {
        const bool on;
        explicit FrameMarkers(bool enabled) : on(enabled) {
            if (on)
                gsr::latency::simulationDone();
        }
        ~FrameMarkers() {
            if (on)
                gsr::latency::simulationNext();
        }
    } markers(lease->bridge->uncapped());
    runtime.memory().processPendingTransfers();
    // PS2X_FRAME_QUEUE=1 (runtime/ps2_readback.h): the commit is queued behind everything the game kicked before
    // the flip, with the display registers of this moment, and the VU1 worker hands it to the renderer when it gets
    // there. The EE does not wait for the worker.
    if (ps2x_readback::frameQueue() && vu1async::renderQueueEnabled() && !vu1async::onWorker()) {
        std::array<uint64_t, GsrBridge::kDisplayWords> words;
        lease->bridge->snapshotDisplay(words.data());
        lease->bridge->announceCommit();
        vu1async::submitRenderTask([lease, words] { lease->bridge->commitAnnounced(words.data()); });
        // This frame and the one before it may be on their way while the game starts the next. Waiting here, and not
        // wherever the worker's queue happens to be full, keeps the game's frame times as even as the picture's.
        if (const uint32_t ahead = ps2x_readback::framesAhead())
            lease->bridge->waitForCommits(ahead);
        return;
    }
    vu1async::sync();
    lease->bridge->commitDisplay();
}
bool readLocalToHostLater(uint32_t bytes, std::function<void(std::vector<uint8_t>&&)> done) {
    Lease lease;
    if (!lease.bridge)
        return false;
    lease.bridge->readLocalToHostLater(bytes, std::move(done));
    return true;
}

void configure(gsr::Config& cfg) {
    cfg.upscaler = gsr::parseUpscalerVendor(drakan_cfg::getString("video", "upscaler", "DRAKAN_UPSCALER", "auto"));
    const std::string m = drakan_cfg::getString("video", "dlss", "DRAKAN_DLSS", "off");
    const std::string p = drakan_cfg::getString("video", "dlss_preset", "DRAKAN_DLSS_PRESET", "auto");
    cfg.upscaleMode = modeFromText(m);
    // Honor the renderer override too, so the camera tap and selected mode agree.
    if (const char* e = std::getenv("GSR_UPSCALE"))
        cfg.upscaleMode = modeFromText(e);
    g_requested = cfg.upscaleMode != 0;
    cfg.neuralRendering = drakan_cfg::getBool("video", "dlss_neural", "DRAKAN_DLSS_NEURAL", false);
    cfg.neuralRuntimeDir = drakan_cfg::getString("video", "dlss_neural_runtime", "DRAKAN_DLSS_NEURAL_DIR", "");
    cfg.neuralResolution = neuralResolutionFromText(
        drakan_cfg::getString("video", "dlss_neural_resolution", "DRAKAN_DLSS_NEURAL_RESOLUTION", "output"));
    cfg.neuralStyle =
        neuralStyleFromText(drakan_cfg::getString("video", "dlss_neural_style", "DRAKAN_DLSS_NEURAL_STYLE", "natural"));
    cfg.neuralStrength =
        (float)drakan_cfg::getFloat("video", "dlss_neural_strength", "DRAKAN_DLSS_NEURAL_STRENGTH", 1.0);
    cfg.neuralKeepColors =
        drakan_cfg::getBool("video", "dlss_neural_keep_colors", "DRAKAN_DLSS_NEURAL_KEEP_COLORS", true);
    g_neuralRequested = cfg.neuralRendering;
    g_frameGeneration =
        frameGenerationFromText(drakan_cfg::getString("video", "frame_generation", "DRAKAN_FRAME_GENERATION", "off"),
                                drakan_cfg::getString("video", "frame_generator", "DRAKAN_FRAME_GENERATOR", "auto"),
                                drakan_cfg::getString("video", "reflex", "DRAKAN_REFLEX", "off"));
    cfg.upscalePreset = presetFromText(p);
    cfg.upscaleSharpness = (float)drakan_cfg::getFloat("video", "dlss_sharpness", "DRAKAN_DLSS_SHARPNESS", 0.0);
}

void installRenderHooks(PS2Runtime& runtime) {
    using drakan_region::Feature;
    using drakan_region::supports;
    const auto* tick = &runtime.memory().gs().vsyncTick;
    if constexpr (supports(Feature::SceneCamera)) {
        g_ticks.store(tick, std::memory_order_release);
        if (!drakan_scene_camera::install(runtime, tick, &sceneSink, nullptr))
            std::fprintf(stderr, "[dlss] engine scene camera hooks unavailable\n");
    }
    if constexpr (supports(Feature::SceneHooks)) {
        if (!drakan_object_motion::install(runtime, &objectSink, nullptr))
            std::fprintf(stderr, "[dlss] engine object motion hooks unavailable\n");
    }
    if constexpr (supports(Feature::DialoguePresentation))
        if (!drakan_scene_camera::installSubtitlePresentation(runtime, tick, &sceneSink))
            std::fprintf(stderr, "[subtitles] gameplay subtitle presentation hook unavailable\n");
}

void attach(GsrBridge* bridge, gsr::Renderer* gs) {
    static const auto levelListener =
        drakan_lifecycle::subscribe(drakan_lifecycle::Kind::AfterLevelLoad, [](const drakan_lifecycle::Event& event) {
            if (event.ok)
                g_riftCrystal = event.level == "OotF 08 - Rift Crystal";
        });
    (void)levelListener;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_bridge = bridge;
    g_gs = gs;
    drakan_scene_camera::setEnabled(bridge != nullptr);
    installHooks();
    if (gs && g_frameGeneration.multiplier > 1) // only queued here: applied by the renderer's next frame
        gs->setFrameGeneration(g_frameGeneration.multiplier, g_frameGeneration.generator, g_frameGeneration.reflex);
}

void detach() {
    std::unique_lock<std::mutex> lock(g_mutex);
    drakan_scene_camera::setEnabled(false);
    g_ticks.store(nullptr, std::memory_order_release);
    g_bridge = nullptr;
    g_gs = nullptr;
    installHooks();
    g_idle.wait(lock, [] { return g_active == 0; });
}

void setMode(const std::string& vendor, const std::string& mode, const std::string& preset, float sharpness) {
    Lease lease;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_requested = modeFromText(mode) != 0;
        installHooks();
    }
    if (!lease.gs)
        return;
    lease.gs->setUpscaler(gsr::parseUpscalerVendor(vendor));
    lease.gs->setUpscale(modeFromText(mode), presetFromText(preset), sharpness);
}

bool available(std::string* why) {
    Lease lease;
    std::string reason = "renderer not attached";
    const bool candidate = lease.gs && lease.gs->upscaleAvailable(reason);
    if (why)
        *why = reason;
    return candidate;
}

bool vendorAvailable(const std::string& vendor) {
    Lease lease;
    std::string reason;
    return lease.gs && lease.gs->upscalerAvailable(gsr::parseUpscalerVendor(vendor), reason);
}

std::string vendorInUse() {
    Lease lease;
    const gsr::UpscalerVendor vendor = lease.gs ? lease.gs->upscalerInUse() : gsr::UpscalerVendor::Auto;
    return vendor == gsr::UpscalerVendor::Auto ? "" : gsr::upscalerVendorKey(vendor);
}

std::string status() {
    Lease lease;
    return lease.gs ? lease.gs->upscaleStatus() : "Upscaling unavailable: renderer not attached";
}
void setFrameGeneration(const std::string& amount, const std::string& generator, const std::string& reflex) {
    Lease lease;
    const FrameGeneration f = frameGenerationFromText(amount, generator, reflex);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_frameGeneration = f;
        installHooks();
    }
    if (lease.gs)
        lease.gs->setFrameGeneration(f.multiplier, f.generator, f.reflex);
}
bool frameGenerationOffersDlss() {
    Lease lease;
    return lease.gs && lease.gs->frameGenerationOffersDlss();
}
std::string frameGenerationStatus() {
    Lease lease;
    return lease.gs ? lease.gs->frameGenerationStatus() : "";
}
void setNeural(bool on) {
    Lease lease;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_neuralRequested = on;
        installHooks();
    }
    if (lease.gs)
        lease.gs->setNeuralRendering(on);
}
void setNeuralResolution(const std::string& value) {
    Lease lease;
    if (lease.gs)
        lease.gs->setNeuralResolution(neuralResolutionFromText(value));
}
uint32_t neuralStyleFromText(const std::string& value) {
    return drakan_cfg::compareNoCase(value.c_str(), "standard") == 0    ? 0u
           : drakan_cfg::compareNoCase(value.c_str(), "cinematic") == 0 ? 2u
                                                                        : 1u;
}
void setNeuralLook(const std::string& style, float strength, bool keepColors) {
    Lease lease;
    if (lease.gs)
        lease.gs->setNeuralLook(neuralStyleFromText(style), strength, keepColors);
}
bool neuralRequested() {
    return g_neuralRequested.load(std::memory_order_acquire);
}
void hostTick() {
    const char* sequence = std::getenv("DRAKAN_NR_TEST_SEQ");
    const auto* ticks = g_ticks.load(std::memory_order_acquire);
    if (!sequence || !ticks)
        return;
    static const auto entries = [sequence] {
        std::vector<std::pair<uint64_t, bool>> result;
        const char* cursor = sequence;
        while (*cursor) {
            char* end = nullptr;
            const auto tick = std::strtoull(cursor, &end, 10);
            if (end == cursor || *end != ':' || (end[1] != '0' && end[1] != '1'))
                break;
            result.emplace_back(tick, end[1] == '1');
            cursor = std::strchr(end + 2, ',');
            if (!cursor)
                break;
            ++cursor;
        }
        return result;
    }();
    static size_t next = 0;
    const auto tick = ticks->load(std::memory_order_relaxed);
    if (next < entries.size() && tick >= entries[next].first) {
        const bool on = entries[next++].second;
        std::fprintf(stderr, "[dlss-nr-test] tick=%llu enable=%d\n", (unsigned long long)tick, (int)on);
        setNeural(on);
    }
}
bool neuralAvailable(std::string* why) {
    Lease lease;
    std::string reason = "renderer not attached";
    const bool ok = lease.gs && lease.gs->neuralRenderingAvailable(reason);
    if (why)
        *why = reason;
    return ok;
}
std::string neuralStatus() {
    Lease lease;
    return lease.gs ? lease.gs->neuralRenderingStatus() : "DLSS 5 unavailable: renderer not attached";
}
} // namespace drakan_dlss
