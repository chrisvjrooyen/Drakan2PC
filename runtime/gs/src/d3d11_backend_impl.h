// Direct3D 11 backend: render target cache (FBP keyed), depth buffers (ZBP keyed), texture cache decoded from GS
// local memory, uber pixel shader implementing the GS pixel pipeline, display (PMODE/DISPFB) presentation.
//
// Private header shared by the d3d11_*.cpp files: the internal types and the D3D11Backend::Impl class. Member
// functions are defined in d3d11_device / textures / targets / world / draw / present / capture .cpp and
// d3d11_backend.cpp holds the public Backend API.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi1_3.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include "gs_internal.h"
#include "gs_backend_shared.h"
#include "gs_draw_plan.h"
#include "gs_pipeline_state.h"
#include "gs_texdecode.h"
#include "gs_texup.h"
#include "menu_pictures.h"
#include "gs_palette_hd.h"
#include "gs_shaders.h"
#include "gs_alpha.h"
#include "hud_page.h"
#include "menu_artwork.h"
#include "sprite_footprint.h"
#include "temporal.h"
#include "motion_history.h"
#include "vertex_program_draw.h"
#include "model_motion.h"
#include "model_motion_worker.h"
#include "nr_guides.h"
#include "sr_combined.h"
#include "dlssnr_capture.h"
#include "dlssnr_compose.h"
#include "dlssnr_ngx.h"
#include "upscale_render_size.h"
#include "d3d11_gpu_passes.h"
#include "draw_state_cache.h"
#include "motion_coverage.h"
#include "upscale_controls.h"
#include "cpu_profile.h"
#include "rt_upload.h"
#include "rt_upload_runs.h"
#include "rt_readback.h"
#include "rt_texture_source.h"
#include "rt_sync_rows.h"
#include "rt_local_copy.h"
#include "partial_upload.h"
#include "partial_upload_d3d11.h"
#include "rt_upload_d3d11.h"
#include "temporal_presentation.h"
#include "surface_geometry.h"
#include "ray_pass_loader.h"
#include "d3d11_framegen.h"
#include "ray_water.h"
#include "shader_compile_d3d.h"
#include "surface_builder.h"
#include "surface_gpu_d3d11.h"
#include "runtime_flags.h"
#include "terrain_detail.h"
#include "material_detail.h"
#include "device_loss.h"
#include <gsr/scene_models.h>
#include "resident_scene.h"
#include <gsr/scene_guide_camera.h>
#include <gsr/object_motion_scope.h>

#include <algorithm>
#include <set>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <unordered_map>
#include <unordered_set>

using Microsoft::WRL::ComPtr;

namespace gsr {

// Start-up prewarm of the small lazily created shaders (d3d11_movie.cpp, d3d11_backdrop.cpp).
void prewarmMovieShader(ID3D11Device* dev);
void prewarmBackdropShader(ID3D11Device* dev);

namespace d3d11_detail {
// The immediate context of the backend. Every use through `->` or Get() first tells the draw state cache
// (draw_state_cache.h) that something other than the draw path is about to use the context: a held release is
// carried out and the known state dropped. The draw path itself uses raw() (d3d11_draw.cpp), as do Map / Unmap,
// which change no binding.
class TrackedContext {
public:
    using Notify = void (*)(void*);
    void attach(Notify notify, void* owner) {
        notify_ = notify;
        owner_ = owner;
    }
    ID3D11DeviceContext* operator->() const {
        touch();
        return p_.Get();
    }
    ID3D11DeviceContext* Get() const {
        touch();
        return p_.Get();
    }
    ID3D11DeviceContext* raw() const { return p_.Get(); }
    ID3D11DeviceContext** operator&() { return p_.ReleaseAndGetAddressOf(); }
    template <class P>
    HRESULT As(P out) const {
        return p_.As(out);
    }
    explicit operator bool() const { return p_ != nullptr; }
    void Reset() { p_.Reset(); }

private:
    void touch() const {
        if (notify_)
            notify_(owner_);
    }
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> p_;
    Notify notify_ = nullptr;
    void* owner_ = nullptr;
};

// A sampled texture as the shared texture cache holds it (GpuTexture of gs_backend_shared.h).
struct GpuTexture {
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    explicit operator bool() const { return srv != nullptr; }
    ID3D11ShaderResourceView* get() const { return srv.Get(); }
    void reset() {
        srv.Reset();
        tex.Reset();
    }
};
using UpEntry = UpEntryOf<GpuTexture>;
using UpDone = UpDoneOf<GpuTexture>;
using TexEntry = TexEntryOf<GpuTexture>;
// What a draw binds to sample a texture or a target.
using GpuView = ID3D11ShaderResourceView*;

struct RT {
    uint32_t fbp = 0, fbw = 1, cls = 0, psm = 0; // cls: 0 = 32-bit, 1 = 16-bit
    uint32_t w = 0, h = 0;                       // native pixels
    ComPtr<ID3D11Texture2D> tex, copy;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv, copySrv;
    bool dirty = false;
    uint64_t writes = 0;    // GPU content changes (draws, uploads); see aliased textures in resolveTexture
    uint64_t drawFrame = 0; // frame of the last draw into this target
    uint32_t dy0 = 0, dy1 = 0;
    std::vector<uint64_t> rowStamp;
    // Per page row, outside the dirty range: 1 = the GPU rows were last filled from memory (never drawn, or an upload
    // was pushed up by syncRT / trimmed clean), 0 = they hold draws that were read back. See findRTForTexture.
    std::vector<uint8_t> rowFromMemory;
    uint64_t seen = 0;
    // A row-range refresh (syncRows) left rows outside its range unchecked: `seen` must not short-cut the next scan.
    bool partialSync = false;
    uint64_t lastUse = 0;
    bool copyValid = false;
    // Blocks an applied upload made identical on the GPU and in memory (completeTargetUpload), valid while rt.writes
    // still equals cleanWrites: any later GPU write (draw, row sync, resize) invalidates the whole set.
    std::vector<uint64_t> cleanBlocks;
    std::unordered_map<uint32_t, uint32_t> cleanWords; // known CPU/GPU-identical bits of partially uploaded words
    struct ReadbackCopy {
        ComPtr<ID3D11Texture2D> texture;
        uint32_t width = 0, height = 0, y0 = 0, y1 = 0, readScale = 0, renderScale = 0;
        uint64_t writes = ~0ull;
    } readbackCopy;
    uint64_t readbackFrame = ~0ull;
    uint64_t cleanWrites = ~0ull;
    hud::CanvasFrame inventoryCanvasFrame;
    hud::CanvasFrame campaignCanvasFrame;
    uint32_t titleBackdropRevision = 0;
    uint64_t displaySeenFrame = ~0ull;
    uint32_t displayHeight = 0;
    // temporal upscaler (temporal.h): 0 = full resolution, 1 = the 3D world of this frame is being drawn into the
    // top-left render rectangle, 2 = world resolved, the rest of the frame (HUD, fades) is drawn at full resolution;
    // back to 0 when the target was displayed
    uint8_t wstate = 0;
    TemporalPipeline::Geom wgeom;
    SceneCamera wcam;
    float wjx = 0, wjy = 0;
    uint32_t wzbp = 0;
    float wzmax = 4294967295.0f;
    uint64_t wframe = 0; // vsync counter at the last state change
    uint8_t neuralState = 0;
    bool temporalSR = false;
    // The upscaler's finished picture this target's world was last written from, when it is window-sized
    // (upscale::Plan::windowSized): the presenter shows it unscaled where the target still holds it.
    ComPtr<ID3D11ShaderResourceView> srViewSrv;
    uint32_t srViewW = 0, srViewH = 0, srTargetW = 0, srTargetH = 0;
    uint64_t temporalEpoch = 0;
    uint64_t neuralOutputEpoch = 0;
    ComPtr<ID3D11Texture2D> compareTex;
    ComPtr<ID3D11RenderTargetView> compareRtv;
    ComPtr<ID3D11ShaderResourceView> compareSrv;
    uint64_t compareEpoch = 0;
    uint64_t waterOutputEpoch = 0, rayOutputEpoch = 0;
    surface::SurfaceList surface;       // this world's reconstructed surface triangles (written by surfaceBuilder)
    uint64_t surfaceSubmittedEpoch = 0; // GS worker side: last epoch a surface job was submitted for
    uint64_t worldPhaseSeen = 0;
    uint64_t worldEpoch = 0;  // world ownership also exists with SR/NR disabled
    uint64_t worldFogcol = 0; // GS FOGCOL of the world's latest fogged draw
    SceneGuideCamera neuralCamera;
    uint32_t neuralDepth = 0;
    float neuralZmax = 4294967295.0f;
    float neuralXY[2]{};
    ComPtr<ID3D11Texture2D> motionTex;
    ComPtr<ID3D11RenderTargetView> motionRtv;
    ComPtr<ID3D11ShaderResourceView> motionSrv;
    uint64_t motionEpoch = 0;      // the world the target was last cleared for (its entries belong to that world)
    uint64_t motionWorldEpoch = 0; // the world beginMotionWorld last ran for
    // [video] velocity_skip (motion_coverage.h): where this world's motion entries may be valid. The shadow target
    // (GSR_VELOCITY_SKIP_VERIFY only) receives every velocity pass, as without the skip, for the comparison.
    motion_coverage::Grid motionCoverage;
    ComPtr<ID3D11Texture2D> motionShadowTex;
    ComPtr<ID3D11RenderTargetView> motionShadowRtv;
    bool motionShadowBlind = false; // a pass this world drew only into the real target (vertex programs)
    uint32_t pageH() const { return cls == 0 ? 32u : 64u; }
    uint32_t base() const { return fbp * 32u; }
    GpuView view() const { return srv.Get(); }
    GpuView copyView() const { return copySrv.Get(); }
};

struct DepthBuf {
    uint32_t zbp = 0, w = 0, h = 0;
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11Texture2D> copy;
    ComPtr<ID3D11ShaderResourceView> copySrv;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11ShaderResourceView> srv; // only when the temporal upscaler is active (typeless R32 texture)
    uint64_t lastUse = 0;
};

} // namespace d3d11_detail
using namespace d3d11_detail;

class D3D11Backend final : public BackendApi {
public:
    D3D11Backend(LocalMemory& mem, const Config& cfg, Stats& stats);
    ~D3D11Backend() override;
    bool init() override;
    bool valid() const override;
    std::string adapterName() const override;
    bool deviceLost(std::string* reason = nullptr) const override; // d3d11_device_loss.cpp
    uint32_t autoScaleLimit() const override;
    void draw(const GsDrawState& st, const ClutBuf& clut, const DrawVertex* v, uint32_t count) override;
    void drawSegments(const DrawSegment* segments, uint32_t segmentCount, const DrawVertex* v, uint32_t count) override;
    void flushToMemory(uint32_t firstBlock, uint32_t lastBlock) override;
    void flushForRead(uint32_t firstBlock, uint32_t lastBlock, const VramRect* rect = nullptr) override;
    bool copyLocal(uint32_t spsm, uint32_t sbp, uint32_t sbw, uint32_t sx, uint32_t sy, uint32_t dpsm, uint32_t dbp,
                   uint32_t dbw, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h) override;
    bool beginTargetUpload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w,
                           uint32_t h) override;
    void completeTargetUpload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                              bool apply, uint64_t written) override;
    void flushAll() override;
    void drawMovieFrame(uint32_t dbp, uint32_t dbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        const MovieImage& image, uint64_t imageId) override;
    void present(const DisplayState& d) override;
    void latchDisplay(const DisplayState& d, uint32_t field) override;
    void presentLatched() override;
    void* beginPresentWait() override;
    void endPresentWait(bool ready) override;
    void setVsync(bool on) override;
    bool vsyncEnabled() const override;
    void applyLive(const LiveSettings& ls) override;
    uint32_t internalScale() const override;
    void getViewport(uint32_t& w, uint32_t& h) const override;
    void setOverlayCallback(std::function<void(const OverlayContext&)> cb) override;
    bool capture(const DisplayState& d, Image& out) override;
    bool captureLastGameplay(Image& out, float& aspect) override;
    bool captureFramebuffer(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t w, uint32_t h, Image& out) override;
    void resize(uint32_t w, uint32_t h) override;
    void reset() override;
    void endFrame() override;
    void noteVuUpload(uint32_t vuAddr, uint32_t qwCount, const float* vuRows0to6) override;
    void noteSceneCamera(const SceneGuideCamera& camera) override;
    void noteObjectMotion(const ObjectMotionScope& scope) override;
    bool deferObjectMotion() const override;
    bool vertexPrograms(vpath::Fallback* why, bool batchPath) const override;
    vpath::Capability vertexPathCapability() const override;
    void drawVertexProgram(const GsDrawState& st, const ClutBuf& clut, const VertexProgramBatch& batch) override;
    void setMotionNotes(const motion::Note* notes, uint32_t count) override;
    void noteSceneGeometry(const SceneGeometry& geometry) override;
    void noteSceneModels(std::shared_ptr<const SceneModels> models) override;
    std::string upscaleStatus() const override;
    double upscaleGpuMs() const override;
    void upscaleCut() override;
    bool upscaleAvailable(std::string& status) const override;
    bool upscalerAvailable(UpscalerVendor vendor, std::string& status) const override;
    UpscalerVendor upscalerInUse() const override;
    bool neuralRenderingAvailable(std::string& status) const override;
    std::string neuralRenderingStatus() const override;
    bool waterRenderingAvailable(std::string& status) const override;
    std::string waterRenderingStatus() const override;
    std::string rayTracingStatus() const override;
    std::string frameGenerationStatus() const override;
    static bool waitPresentHandle(void* wait, uint32_t timeoutMs);
    struct Impl;

private:
    std::unique_ptr<Impl> m_impl;
};

struct D3D11Backend::Impl {
    // What this backend can do beyond the common interface (gs_backend_shared.h).
    static constexpr BackendCaps kCaps{.texturesOffThread = true,
                                       .materialDetail = true,
                                       .terrainDetail = true,
                                       .motionVectors = true,
                                       .vertexPrograms = true,
                                       .programSurfaces = true,
                                       .gpuSurfaces = true,
                                       .temporalUpscaler = true,
                                       .readbackPrefetch = true,
                                       .cleanRowRefresh = true,
                                       .partialUploads = true,
                                       .readbackVerify = true};
    CpuProfile cpuProfile;
    LocalMemory& mem;
    Config cfg;
    Stats& st;
    uint32_t scale = 1;
    uint32_t autoScaleLimit = 8;
    // ---- temporal upscaler (DLSS, optional): see temporal.h / docs/reference/dlss.md. upMode 0 = everything below is
    // dormant.
    uint32_t upMode = 0, upPreset = 0;
    float upSharp = 0.0f;
    UpscalerVendor upVendor = UpscalerVendor::Auto; // [video] upscaler
    SceneCamera camCur, camPrev;
    SceneGuideCamera sceneCamera;
    bool nativeSubtitleOpen = false; // ordered native Subtitle_Draw scope
    // Off-screen capture of a host screen's native item grid (marker sourcePc 0x437170, reserved 1 = begin / 0 = end;
    // viewportOffset = the grid's box in GUI frame units): the region the grid's draws touch is saved at the scope's
    // first display draw, copied into `tex` at its end and restored, so the icons can be cropped from `tex` while the
    // presented frame shows what was there before (the host I strip, drakan_settings_host.cpp).
    struct GridCapture {
        bool open = false;
        RT* rt = nullptr;
        float box[4]{};
        D3D11_BOX px{};
        ComPtr<ID3D11Texture2D> save, tex;
        ComPtr<ID3D11ShaderResourceView> srv;
        uint32_t texW = 0, texH = 0;
        DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
        uint32_t rtW = 0, rtH = 0; // native size of the captured target
        float hudScale = 1.0f;
        bool centred = false;
        uint64_t serial = 0, frame = 0;
        uint32_t latches = 0; // display latches while open
    } gridCapture;
    void gridCaptureStart(RT& rt);
    void gridCaptureEnd();
    hud::SubtitleBounds nativeSubtitleBounds;
    hud::TutorialBandRows tutorialBandRows;
    bool neuralWorldClosed = true;
    ObjectMotionScope objectScope;
    motion::PairedHistory motionHistory{64ull * 1024 * 1024, true}; // ordinary draws and vertex-program records
    motion::Models modelMotion;
    motion::Models::Frame modelFrame; // reused every frame (capacity kept)
    // Model motion prepared on the surface builder when the scene models arrive (world start); used by
    // finalizeNeuralWorld after its drain when the scene and the committed previous scene are still the ones used.
    struct PendingModels {
        std::shared_ptr<const SceneModels> scene, previous;
        motion::Models::Frame frame;
        motion::Models::Scratch scratch;
        bool ready = false, onWorker = false;
    } pendingModels;
    motion::ModelWorker modelWorker; // writes pendingModels until finish(); after it in this struct: stops before it
    std::unordered_map<motion::Key, uint32_t, motion::KeyHash> motionOrdinals;
    uint64_t motionEpoch = 0, motionGuideSerial = 0, worldPhaseSerial = 0;
    RT* temporalOwner = nullptr;
    uint64_t temporalOwnerEpoch = 0;
    bool motionWorldOpen = false;
    // Engine draw phase includes sky/backdrops before a validated camera. It
    // controls UI classification only; temporal history uses validated cameras.
    bool engineWorldOpen = false;
    bool nativeWaterPass = false;
    // Last Valid|World camera of the open engine phase; reconstructs native water draws when a mid-world preview
    // viewport has replaced sceneCamera (see d3d11_draw.cpp).
    SceneGuideCamera waterWorldCamera;
    bool pendingTemporalEnd = false;
    std::shared_ptr<const SceneModels> nativeModels;
    uint64_t motionMatchedBatches = 0, motionMatchedVertices = 0, motionRejectedBatches = 0;
    // [video] velocity_skip (motion_coverage.h; d3d11_world.cpp, d3d11_draw.cpp). velocityLeftOut: the velocity pass of
    // the draw being drawn goes to the shadow target only (verify mode; without it the pass is not drawn at all).
    bool velocitySkip = false;
    uint32_t velocitySkipVerify = 0;
    bool velocityLeftOut = false;
    uint64_t velocityPassesDrawn = 0, velocityPassesLeftOut = 0;
    uint64_t velocityVerifyWorlds = 0, velocityVerifyPixels = 0, velocityVerifyValid = 0, velocityVerifyDiffer = 0;
    void clearMotionTarget(RT& rt); // the target, its shadow and its coverage, as at a world's start
    void verifyVelocitySkip(RT& rt, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h);
    uint64_t motionPackets = 0, motionEligiblePackets = 0, motionScopedBatches = 0;
    uint32_t motionValidationSamples = 0;
    std::vector<motion::Vertex> motionVertices;
    std::vector<motion::Previous> motionPrevious, motionSegmentPrevious;
    // GSR_MOTION_PREPARE_FAST (default on, d3d11_world.cpp prepareObjectMotion): a draw's previous stream is built only
    // when one of its segments matched (otherwise it is the default entry throughout and written straight into the
    // upload, only when its pass is drawn). Taken at a world's start (GSR_DLSS_PATH_TOGGLE switches it).
    bool motionPrepareFast = true;
    // GSR_MOTION_TRACK_FUSED (default on): History::track converts, checks and keeps a segment in one pass from the
    // draw's own vertices. Taken at a world's start (GSR_DLSS_CANYON_TOGGLE switches it).
    bool motionTrackFused = true;
    // GSR_MOTION_LAZY (default on): the target is made and cleared by the first draw that writes to it, and while no
    // entry of a world can be valid its other draws skip the box test. Taken at a world's start (GSR_DLSS_CPU_TOGGLE).
    bool motionLazy = true;
    std::vector<motion::Previous> motionPrepareReference; // GSR_MOTION_PREPARE_VERIFY: the stream built as before
    uint64_t motionPrepareChecked = 0, motionPrepareDiffer = 0;
    // Scope notes of the batch being drawn (BackendApi::setMotionNotes), null once prepareObjectMotion walked them.
    const motion::Note* pendingMotionNotes = nullptr;
    uint32_t pendingMotionNoteCount = 0, pendingMotionCount = 0;
    const DrawVertex* pendingMotionBase = nullptr;
    void applyObjectMotion(const ObjectMotionScope& scope);
    bool camPrevValid = false, upReset = true, upFault = false;
    uint32_t worldFrames = 0; // world frames resolved so far (Halton index)
    TemporalPipeline::Geom lastWorldGeom;
    uint64_t lastWorldFrame = 0; // vsync counter of the last resolve
    float curJx = 0, curJy = 0;  // jitter (render pixels) of the world frame in progress
    bool tpLog = false, tpTiming = false;
    GpuPassTimer gpuPasses; // GSR_GPU_PASS_TIMING
    std::string upStatusText;

    ComPtr<ID3D11Device> dev;
    d3d11_detail::TrackedContext ctx;
    // ---- draw state cache ([video] draw_state_cache, draw_state_cache.h; d3d11_draw.cpp)
    draw_state::Cache drawState;
    bool drawSampledTarget = false; // the draw being bound samples a render target (never held)
    // Something other than the draw path is about to use the context: carry out a held release, drop the known state.
    void foreignContext();
    void releaseDrawBindings();
    void logDrawState(bool force);
    uint64_t drawStateLogFrame = 0;
    bool drawStateHold = true; // GSR_DRAW_STATE_HOLD=0: diagnosis only, every draw releases at its end
    uint64_t drawStateToggle = 0;
    // GSR_DRAW_STATE_VERIFY=1 (test only): before every draw call the bound state is read back from the context and
    // compared with what the cache believes is bound, slot by slot; the [draw-state] line counts the differences.
    bool drawStateVerify = false;
    uint64_t drawStateChecked = 0, drawStateWrong = 0;
    void verifyDrawState(); // GSR_DRAW_STATE_CACHE_TOGGLE=<frames>: test only, the cache flips every n frames
    // ---- a removed device (d3d11_device_loss.cpp; which results count, the words and the test hook: device_loss.h).
    // Once `lost` is set no call may reach the device or write through a pointer it returned: gsr::Backend stops
    // forwarding at its next call, and the call in progress checks gone() where it would use a failed result.
    std::atomic<bool> lostHere{false};   // when the Impl runs without its D3D11Backend (renderer tests)
    std::atomic<bool>* lost = &lostHere; // the owning backend's BackendApi::lostNow
    mutable std::mutex lossMutex;
    uint32_t adapterVendor = 0;     // PCI vendor id, 0 = unknown
    std::string adapterDetail;      // the card, its ids, driver version and memory, for the log
    mutable std::string lossReason; // plain words (device_loss::plainWords), for deviceLost()
    bool gone() const { return lost->load(std::memory_order_relaxed); }
    // The result of a call on the device or its context: true when it succeeded. A failure that means the device is
    // gone latches the loss (logged once with the device's reason); any other failure is the caller's to handle.
    bool deviceOk(HRESULT hr, const char* site) const { return SUCCEEDED(hr) || deviceFailed(hr, site); }
    bool deviceFailed(HRESULT hr, const char* site, bool simulated = false) const; // always false
    void probeDevice(const char* site) const; // asks GetDeviceRemovedReason (after a failure without an HRESULT)
    // Map subresource 0 with the checks above; a failure leaves `out` unusable. `test` is the forced-loss site.
    HRESULT map(ID3D11Resource* resource, D3D11_MAP mode, D3D11_MAPPED_SUBRESOURCE& out, const char* site,
                device_loss::Site test = device_loss::Site::Off);
    // GSR_TEST_DEVICE_LOSS / GSR_TEST_DEVICE_LOSS_SITE: this call is to fail as if the device were removed (once).
    device_loss::TestPlan lossTest = device_loss::testPlanFromEnvironment();
    mutable std::atomic<bool> lossTestArmed{false}, lossTestFired{false};
    bool testLoss(device_loss::Site site) const;
    void testLossFrameEnd();
    ComPtr<ID3D11DeviceContext1> inventoryContext1;
    ComPtr<ID3D11PixelShader> psInventoryCanvas;
    // Optional wide menu backdrops from <texDir>/wide (d3d11_backdrop.cpp).
    struct WideBackdrop {
        ComPtr<ID3D11ShaderResourceView> srv;
        float aspect = 0;
    };
    std::unordered_map<std::string, std::vector<WideBackdrop>> wideBackdrops;
    ComPtr<ID3D11PixelShader> psWideBackdrop;
    bool wideBackdropShaderFailed = false;
    // A screen-specific wide image (screen<N>_*) carries the whole picture: the engine's own art is skipped on the
    // frame/target where it was drawn. `default_*` images only fill margins.
    uint64_t wideReplaceFrame = ~0ull;
    const RT* wideReplaceRT = nullptr;
    // The loading screen redraws the grabbed title page as backdrop tiles, which the menu map stretches from 4:3 to the
    // output. From the last title frame until another screen starts, the wide title image (screen8) replaces those
    // tiles.
    std::chrono::steady_clock::time_point titleBackdropAt{};
    bool titleBackdropRecent() const {
        return titleBackdropAt.time_since_epoch().count() != 0 &&
               std::chrono::steady_clock::now() - titleBackdropAt < std::chrono::minutes(2);
    }
    // HD movie frames drawn over the native movie (d3d11_movie.cpp, docs/reference/fmv.md section 9).
    ComPtr<ID3D11Texture2D> movieTex;
    ComPtr<ID3D11ShaderResourceView> movieSrv;
    ComPtr<ID3D11PixelShader> psMovie;
    ComPtr<ID3D11SamplerState> smpMovie;
    uint32_t movieTexW = 0, movieTexH = 0;
    uint64_t movieTexId = ~0ull;
    bool movieShaderFailed = false;
    void drawMovieFrame(uint32_t dbp, uint32_t dbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        const MovieImage& image, uint64_t imageId);
    uint32_t inventoryCanvasLogLines = 0;
    std::unique_ptr<TemporalPipeline> tp; // after dev / ctx: destroyed first
    std::unique_ptr<nr::guides::Guides> neuralGuides;
    std::unique_ptr<sr_combined::Pipeline> combinedSr;
    // DLSS 5 neural rendering: exists only while the option is on (it holds several hundred MiB of video memory).
    std::unique_ptr<dlssnr::Session> neuralSession;
    dlssnr::Tuning neuralTuning; // the options and their GSR_NR_* overrides
    dlssnr::FailureGate neuralFailures;
    dlssnr::Capture neuralCapture; // GSR_NR_CAPTURE
    bool neuralEnabled = false;
    NeuralResolution neuralResolution = NeuralResolution::Output; // cfg.neuralResolution / live setting
    std::string neuralStatusText = "DLSS 5 neural rendering off";
    TemporalPresentation neuralPresentation;
    bool modernWater = runtimeFlags().modernWater;
    bool rayReflections = runtimeFlags().rayReflections;
    bool rayShadows = runtimeFlags().rayShadows;
    bool rayGlobalIllumination = runtimeFlags().rayGlobalIllumination;
    std::unique_ptr<surface::RayWater> waterRenderer;
    // Start-up prewarm (d3d11_device.cpp): a background thread compiles and creates every lazily used shader and
    // builds the ray tracing device while the guest boots, so the GS worker never waits for a compiler.
    std::thread prewarmThread;
    // The ray tracing device and pipelines, built off the GS worker (18 s with a cold driver cache). waterRenderer
    // stays null until a world frame adopts the finished build (rayPass): frames meanwhile draw without ray effects.
    raystatus::PassLoader<surface::RayWater> rayLoader;
    surface::RayWater* rayPass();
    bool rayStarting() const { return !waterRenderer && rayLoader.pending(); }
    void startPrewarm();
    void startRayPrewarm();
    void joinPrewarm();
    bool writeWarmConstants();
    void warmMainPipelines();
    surface::ResidentScene residentScene;
    std::vector<surface::Texture> reflectionTextures;
    std::unordered_map<uint64_t, uint32_t> reflectionTextureHashes;

    const std::chrono::steady_clock::time_point waterStartTime = std::chrono::steady_clock::now();
    // Surface audit/pick diagnostics only; the ray-scene reconstruction uses surfaceBuilder's own camera.
    surface::CachedRasterToWorld surfaceCamera;
    uint64_t surfaceCameraSerial = ~0ull, surfaceXY = 0;
    std::set<uint64_t> surfaceAuditMaterials;
    SceneGuideCamera neuralPrevious;
    float neuralPreviousXY[2]{};
    bool neuralReset = true;
    bool neuralHistoryValid = false; // the runtime saw the previous world of this history
    uint64_t neuralLastPresent = ~0ull;
    bool latchedNeuralWorld = false, latchedGameWorld = false;
    uint64_t latchedWorldEpoch = 0;
    bool neuralValidated = false;
    ComPtr<IDXGISwapChain1> swap;
    ComPtr<ID3D11RenderTargetView> swapRtv;
    uint32_t swapW = 0, swapH = 0;
    // ---- frame generation (d3d11_framegen.cpp): null until the setting is turned on for the first time. While its
    // presenter exists there is no Direct3D 11 swap chain (`swap` and `swapRtv` are null).
    std::unique_ptr<framegen::Host> frameGen;
    void setFrameGeneration(const framegen::Request& wanted);
    bool frameGenShows() const { return frameGen && frameGen->presenter; } // presents go through the presenter
    bool frameGenGuides() const { return frameGen && frameGen->guides; }   // worlds need depth and motion for it
    void frameGenLatched(); // frame boundary, after the display was latched
    void updateFrameGen();
    bool startFrameGen(framegen::Generator which);
    void stopFrameGen();
    void finishRayPass(); // before the window's swap chain or an image shared with Direct3D 12 goes
    bool resizeFrameGen(uint32_t w, uint32_t h); // false: the Direct3D 11 swap chain is in use
    void captureFrameGenWorld(RT& rt, const nr::guides::Textures& guides, const nr::guides::FrameConstants& constants);
    int presentFrameGen();
    bool drawFrameGenInterface();
    std::string frameGenStatus() const;
    // Depth buffers are made as readable textures: some effect reads the world's depth.
    bool readableWorldDepth() const {
        return upMode || neuralEnabled || modernWater || rayShadows || rayReflections || rayGlobalIllumination ||
               cfg.ambientOcclusion != AmbientOcclusion::Off || frameGenGuides();
    }
    std::string adapter;
    bool ok = false;

    ComPtr<ID3D11VertexShader> vs, vsFull;
    ComPtr<ID3D11VertexShader> vsMotion;
    ComPtr<ID3D11PixelShader> psMotion;
    ComPtr<ID3D11InputLayout> motionLayout;
    ComPtr<ID3D11Buffer> motionVb;
    uint32_t motionVbCapacity = 0, motionVbOffset = 0, motionVbDrawOffset = 0; // ring: NO_OVERWRITE appends
    ComPtr<ID3D11PixelShader> psHw, psSb, psDisplay, psBlit, psBlitPt, psPresent, psCopyRGBA, psStretchDepth;
    ComPtr<ID3D11PixelShader> psAmbientOcclusion, psAmbientOcclusionResolve;
    ComPtr<ID3D11Texture2D> ambientOcclusionTex; // the unresolved occlusion, as large as the world's render size
    ComPtr<ID3D11RenderTargetView> ambientOcclusionRtv;
    ComPtr<ID3D11ShaderResourceView> ambientOcclusionSrv;
    bool ambientOcclusionTried = false;
    AmbientOcclusion lastAppliedOcclusion = AmbientOcclusion::Off;
    void drawAmbientOcclusion(RT& rt);
    ComPtr<ID3D11PixelShader> psHwSimple, psSbSimple, psHwSnow, psSbSnow;
    ComPtr<ID3D11PixelShader> psHwTerrainRepeat, psSbTerrainRepeat;
    static constexpr uint32_t kTerrainRepeatFilter = 1u << 30;
    bool terrainRepeatLogged = false;
    // Window-sized upscaler output (rule: upscale_render_size.h; d3d11_world.cpp writes, d3d11_present.cpp shows).
    ComPtr<ID3D11PixelShader> psPresentView;
    ComPtr<ID3D11Texture2D> viewTex; // the latched display at window size: the upscaler's pixels where untouched
    ComPtr<ID3D11RenderTargetView> viewRtv;
    ComPtr<ID3D11ShaderResourceView> viewSrv;
    ComPtr<ID3D11Buffer> cbView;
    uint32_t viewTexW = 0, viewTexH = 0;
    uint32_t worldDisplayW = 0, worldDisplayH = 0; // display size of the last latched frame that held a world
    bool latchedView = false;                      // presentLatched shows viewTex instead of scaling dispTex
    bool displayAtOrigin = false;      // the latched display is one circuit that starts at its target's top-left corner
    upscale::View presentView() const; // how a world frame reaches the window, zeros when not presentable unscaled
    void renderViewImage(const DisplayState& d, uint32_t w, uint32_t h);
    ComPtr<ID3D11Buffer> cbPresent;
    HANDLE swapWait = nullptr;    // frame-latency waitable object (flip model)
    UINT frameLatency = 1;        // presents that may wait for the display (Renderer::setFrameLatency)
    bool presentSlotHeld = false; // swapWait was consumed; the next Present uses that slot
    bool tearingOk =
        false; // DXGI_FEATURE_PRESENT_ALLOW_TEARING (VRR / G-SYNC: vsync off presents without waiting for the blank)
    UINT swapFlags() const {
        return DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
               (tearingOk ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u);
    }
    bool vsyncOn = true;
    std::function<void(const OverlayContext&)> overlayCb; // settings overlay hook, see gsr.h
    uint32_t latchedW = 0, latchedH = 0, latchedField = 0,
             latchedScale = 1; // native size of the latched display image, scale it was rendered at
    float latchedHudAnchorX = 0.5f;
    uint32_t latchedTitleBackdropRevision = 0;
    bool latchedTitle = false;
    uint64_t worldShotEpoch = 0;
    ComPtr<ID3D11Texture2D> compareDisplayTex;
    ComPtr<ID3D11ShaderResourceView> compareDisplaySrv;
    bool latchedWaterWorld = false, lastPresentedWater = false, latchedRayWorld = false, lastPresentedRay = false;
    bool compareReady = false;
    uint64_t compareSaved = 0;
    bool haveLatch = false;
    uint32_t vpW = 0, vpH = 0;
    float vpX = 0, vpY = 0; // present viewport origin (back buffer pixels), reported to the overlay callback
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> vb, cbPS, cbDisp;
    PSConsts cbPSContent{}; // last upload to cbPS (draw() is its only writer)
    bool cbPSValid = false;
    uint32_t vbCapacity = 0, vbOffset = 0, vbDrawOffset = 0;
    bool vbMapped = false;              // beginVertices mapped vb; false: the draw writes into vbFallback only
    std::vector<DrawVertex> vbFallback; // the vertices of a draw whose Map failed (nothing reaches the GPU)
    ComPtr<ID3D11SamplerState> smpPt, smpLin, smpWrap; // smpWrap: s4 of the GS shader (sampleLvlHw)
    // ---- terrain detail (d3d11_terrain.cpp; policy and maths in terrain_detail.h) ----
    terrain::Settings terrainCfg;
    struct TerrainGpu {
        ComPtr<ID3D11Buffer> cb;
        ComPtr<ID3D11ShaderResourceView> noise;
        // Smooth normals of the resident height field (terrain::NormalGrid), rebuilt when the level geometry changes.
        ComPtr<ID3D11ShaderResourceView> grid;
        terrain::NormalGrid gridInfo; // texels released after the upload
        uint64_t gridVersion = ~0ull;
        ComPtr<ID3D11SamplerState> sampler;
        bool failed = false, contentValid = false;
        terrain::ShaderConsts content{};
        terrain::Unproject unproject;
        // what `unproject` was built from
        uint64_t cameraSerial = ~0ull, xyoffset = 0;
        float key[4]{};
        terrain::Settings settings;
        uint64_t draws = 0, sideDraws = 0; // classified draws since start (GSR_TERRAIN_AUDIT prints them)
        // GSR_TERRAIN_GPU_TIMING: timestamp queries around every terrain layer draw, read a few frames later.
        struct Timed {
            ComPtr<ID3D11Query> begin, end, disjoint;
            uint64_t frame = 0;
            bool pending = false;
        };
        std::vector<Timed> timed;
        size_t timedNext = 0;
        bool timingOpen = false;
        double timedMs = 0, timedCpuMs = 0; // GPU time of the draws, CPU time inside prepareTerrain
        terrain::Settings timedSettings;
        uint64_t timedDraws = 0, timedFrames = 0, timedFrame = ~0ull, timedLost = 0;
    } terrainGpu;
    // ---- vertex-program draws (d3d11_vertex_program.cpp; the shared rules are in vertex_program_draw.h) ----
    struct ProgramGpu;                      // shaders (compiled in the background), buffers, the previous stream
    std::shared_ptr<ProgramGpu> programGpu; // made at the first request
    const VertexProgramBatch* programBatch = nullptr; // set around the draw() of a batch
    ProgramGpu& programState();
    bool programTakes(vpath::Fallback* why, bool batchPath);
    // program_draw::cpuReadsVertices of the current settings, written on the renderer thread (applyLive, initTerrain,
    // programTakes) and read by vertexPathCapability on the EE thread.
    std::atomic<bool> vertexReaders{false};
    // A ray effect is on and its surfaces come from the stream: only strip batches are offered.
    std::atomic<bool> raySurfaceStream{false};
    void fillVertexReaders(program_draw::BackendState& b) const;
    void publishVertexReaders();
    void publishVertexReaders(const program_draw::BackendState& b);
    void programFailed(const char* what);
    bool prepareProgramMotion(RT& rt, const GsDrawState& s, const VertexProgramBatch& batch, float sx, float sy);
    void bindProgramDraw(const GsDrawState& s, const VertexProgramBatch& batch);
    void drawProgramVertices(const VertexProgramBatch& batch);
    void drawProgramVelocity(RT& rt, DepthBuf& db, const VertexProgramBatch& batch, rhi::Compare depthCompare,
                             bool restore, bool materialDraw, bool useHw);
    void beginMotionWorld(RT& rt);
    bool ensureMotionTarget(RT& rt); // the velocity target of a world target, cleared once per world
    void initTerrain();
    void beginTerrainTiming();
    void endTerrainTiming(); // after the last Draw of a draw() whose prepareTerrain opened a timing
    // Flags to add to the pixel flags of this draw (0 = not a terrain layer or the feature is off); binds the terrain
    // constants, noise volume and sampler when it returns flags, and stores the side projection density in k.g[3].
    uint32_t prepareTerrain(const GsDrawState& s, const DrawVertex* v, uint32_t count, bool haveTex, bool texIsTarget,
                            const RT& rt, bool depthMasked, float dsx, float dsy, PSConsts& k);
    void auditShadowProjection(const GsDrawState& s, bool textureIsTarget, bool depthMasked);
    void auditTerrain(const GsDrawState& s, const DrawVertex* v, uint32_t count, bool classified, bool depthMasked,
                      const terrain::Unproject& u, float dsx, float dsy, const PSConsts& k);
    // ---- material detail (d3d11_material.cpp; table, rule and maths in material_detail.h) ----
    material::Mode materialMode = material::Mode::Off;
    material::Settings materialSettings;
    material::Table materialTable; // <texture_dir>/materials/materials.txt
    struct MaterialGpu {
        ComPtr<ID3D11PixelShader> psHw, psSb;
        ComPtr<ID3D11Buffer> cb;
        ComPtr<ID3D11SamplerState> sampler[4]; // wrapS | wrapT << 1 (0 repeat, 1 clamp)
        bool failed = false, contentValid = false;
        material::Consts content{};
        uint64_t draws = 0, texturesLoaded = 0, bytes = 0;
    } materialGpu;
    void initMaterial();
    void scanMaterials();
    bool ensureMaterialGpu();
    // The material record to load with a texture job (null: none, class off, feature off).
    const material::Record* materialFor(uint64_t packHash) const;
    // Worker side: read <dir>/materials/<hash>_n.png / _orm.png into d.materialLevels.
    void loadMaterialLevels(UpDone& d, const std::string& packDir, uint64_t packHash, const material::Record& record,
                            uint32_t logicalW, uint32_t logicalH) const;
    void createMaterialTexture(UpDone& d) const;
    void noteMaterialTexture(uint64_t bytes); // a material map entered the texture cache
    // Binds the material pixel shader, constants, map and sampler for this draw and returns true, or returns
    // false and leaves the pipeline alone.
    bool prepareMaterial(const GsDrawState& s, GpuView materialSrv, uint8_t materialClass, bool haveTex,
                         bool texIsTarget, const RT& rt, bool depthTested, uint32_t pixelFlags, float dsx, float dsy,
                         bool hwBlend);
    ComPtr<ID3D11RasterizerState> rast;
    std::unordered_map<uint32_t, ComPtr<ID3D11BlendState>> blendStates;
    std::unordered_map<uint32_t, ComPtr<ID3D11DepthStencilState>> depthStates;
    ComPtr<ID3D11BlendState> blendOff;

    std::vector<std::unique_ptr<RT>> rts;
    // Shared by synchronous target uploads on this renderer's immediate context.
    std::vector<uint32_t> uploadPixels, scaledUploadPixels;
    // Declared after rts and residentScene: destroyed (and joined) before the targets and scene its jobs use.
    std::unique_ptr<surface::SurfaceBuilder> surfaceBuilder = std::make_unique<surface::SurfaceBuilder>(
        residentScene, runtimeFlags().surfaceAsync, runtimeFlags().surfaceOverlap);
    // Ray-surface submissions (gs_draw.inl): drainSurfaces replaces surfaceBuilder->drain for every reader.
    surface::PendingDraws pendingSurfaces;
    // The resident scene version last handed to the ray pass and the triangles changed since (d3d11_world.cpp).
    uint64_t sharedGeometry = ~0ull, sharedAttributes = 0;
    std::vector<uint32_t> sharedChanged;
    void submitSurface(const surface::DrawInput& in, const DrawVertex* v, uint32_t count);
    void submitOrHoldSurface(const surface::DrawInput& in, const DrawVertex* v, uint32_t count);
    void submitProgramSurface(const surface::DrawInput& in, const VertexProgramBatch& batch);
    void flushSurfaces();
    void drainSurfaces(CpuProfile* profile = nullptr, bool worldEnd = false);
    // kCaps.programSurfaces: room in the stream for `count` vertices of the batch being drawn (its first index), and
    // the streamed vertices since the last flush, read back.
    bool reserveProgramSurface(uint32_t count, uint32_t& first);
    bool readProgramSurfaces(const surface::RawVertex*& vertices, uint32_t& count);
    // GSR_VERTEX_SURFACE=late: copy the stream now, map that copy at the next world's end.
    bool copyLateProgramSurfaces();
    bool mapLateProgramSurfaces(const surface::RawVertex*& vertices, uint32_t& count);
    void flushLateSurfaces();
    // GSR_VERTEX_SURFACE=gpu (surface_gpu.h, d3d11_vertex_program.cpp): the streamed draws wait in gpuSurfaces for the
    // world's ray pass, which takes them as GPU-built frame triangles (gpuSurfaceTriangles) instead of the builder.
    surface::GpuSurfaceDraws gpuSurfaces;
    surface::SurfaceGpuKernel surfaceKernel;
    std::vector<surface::GpuDraw> gpuSurfaceBatch; // the draws of the pass being submitted, with their slots
    std::vector<size_t> gpuSurfaceSelected;        // their records
    bool gpuSurfacesOn();
    bool submitGpuSurface(const surface::DrawInput& in, const VertexProgramBatch& batch);
    void gpuSurfaceUnstreamed(const VertexProgramBatch& batch, const GsDrawState& st);
    bool gpuSurfaceTriangles(RT& rt, surface::GpuFrameTriangles& out);
    bool writeGpuSurfaces(ID3D11UnorderedAccessView* out, ID3D11Texture2D* texture, surface::Point origin,
                          uint32_t textures);
    uint64_t gpuSurfaceReference(std::vector<std::vector<surface::Triangle>>& lists,
                                 std::vector<const surface::Triangle*>& expected, uint32_t slots);
    void appendGpuSurfaceReference(std::vector<surface::Triangle>& out);
    void endGpuSurfaceWorld(RT& rt);
    void resetGpuSurfaceStream();
    void logGpuSurfaces();
    std::vector<std::unique_ptr<DepthBuf>> depths;
    std::unordered_map<TexKey, TexEntry, TexKeyHash> texCache;
    uint64_t texBytes = 0;
    uint64_t frame = 0;
    bool streamCutsOld = false; // GSR_STREAM_CUTS: this frame takes a draw's bounds as before (packed_strips.h)
    bool cpuCutsOld = false;    // GSR_CPU_OFFLOAD_TOGGLE: this frame runs the CPU cuts of 17 Nov 2026 as before
    struct CpuCutStats {        // GSR_CPU_OFFLOAD_VERIFY: shortcuts taken and how many the old way disagreed with
        uint64_t syncSkipped = 0, syncDiffer = 0, flushSkipped = 0, flushDiffer = 0, clutHashes = 0, clutCollide = 0;
        std::unordered_map<uint64_t, uint64_t> clutOld; // new palette hash -> old one
    } cpuCuts;
    bool texLog = runtimeFlags().texLog;

    // ---- texture upscaling / replacement / dump (core in gs_texup.{h,cpp}) ----
    uint32_t upFactorCfg = 0; // 0 auto, 1 off, 2/4/8
    texup::Algo upAlgoCfg = texup::Algo::Auto;
    bool upSync = false, upLog = false, texDump = false, texReplace = true;
    bool texPaletteHd = true; // HD index maps for palette-only animated textures (GSR_PALETTE_HD=0 turns them off)
    uint32_t aniso = 0;
    float mipBias = 0.0f;
    float userMipBias = 0.0f;
    float hudScale = 1.0f; // Config::hudScaleX
    hud::StartupTitle startupTitle{cfg.forcedAspect, cfg.stretchToWindow};
    bool nativeMenu = false;
    int nativeMenuScreen = -1;   // GUI screen the host saw when it set nativeMenu (wide backdrop fallback)
    float hudSize = 1.0f;        // hud_scale
    hud::PauseHudScale pauseHud; // hudScale on a pause open / resume the host has not seen yet (hud_page.h)
    struct HudBox {
        float x0, y0, x1, y1;
    };
    std::vector<HudBox> hudCur, hudPrev; // UI sprite boxes of this frame / UI clusters of the previous frame
    hud::InventoryFrame inventoryHudFrame;
    uint32_t hudCornerLogLines = 0;
    std::unordered_map<uint64_t, SlotInfo> slots;
    std::string winShotPrefix; // GSR_WINSHOT / GSR_WINSHOT_AT (debug / test screenshots of the presented window)
    std::vector<uint64_t> winShots;
    size_t winShotNext = 0;
    uint64_t presentCount = 0;
    bool winShotByPresent = false; // GSR_WINSHOT_PRESENT=1: GSR_WINSHOT_AT counts presented frames (advances while the
                                   // game is held by the F1 menu)
    uint64_t hlFrame = 0;          // last frame the palette-animated menu highlight (fire texture) was drawn
    bool smoothHL = false;         // Config::smoothMenuHighlight
    uint64_t texBudget = 1536ull << 20;
    std::string texDir = "textures", dumpDir;
    std::unordered_map<uint64_t, std::string> replIndex; // content hash -> file
    std::unordered_map<uint64_t, uint64_t>
        aliasIndex; // RGB-only hash -> content hash of a pack file (same picture, palette alpha edited by the game)
    bool texBudgetAuto = false;
    std::unordered_set<uint64_t> excluded, dumped;
    std::unordered_map<UpKey, std::shared_ptr<UpEntry>, UpKeyHash> upCache;
    std::unordered_map<uint64_t, std::shared_ptr<PalettePlane>> palettePlanes; // by index-plane hash
    std::unordered_set<UpKey, UpKeyHash> upInflight;
    // hd_texture_keep_s (0 = the old 240 frame age) and hd_texture_mips (gsr.h Config)
    uint32_t hdKeepSeconds = 60;
    bool hdMips = true;
    // keys of HD copies dropped from upCache (counts rebuilds, Stats::texUpRebuilt); renderer frame and its time at
    // each sweep, to turn hd_texture_keep_s into a frame age
    std::unordered_set<UpKey, UpKeyHash> upDropped;
    std::vector<std::pair<uint64_t, std::chrono::steady_clock::time_point>> sweepTimes;
    uint32_t upGen = 0;
    // Menu pictures built ahead (menu_pictures.h): the list, how far it was handed to the workers, the keys to keep
    std::shared_ptr<MenuPictures> menuPictures;
    std::vector<MenuPicture> menuList;
    size_t menuNext = 0;
    bool menuAhead = false; // setupUpscale is called for the list, not for a draw
    std::unordered_set<UpKey, UpKeyHash> menuKeys;
    uint64_t menuPlanned = 0; // estimated bytes of the pictures handed out
    std::mutex doneMu;
    std::vector<UpDone> done;
    std::atomic<uint32_t> doneCount{0};
    std::atomic<uint64_t> dumpedCount{0};
    uint64_t upBytes = 0;
    uint64_t texPeakBytes = 0;
    std::unique_ptr<texup::Pool> pool; // declared last among the upscale members: joined first on destruction
    // lod statistics (GSR_LODSTAT=1)
    bool lodStat = runtimeFlags().lodStat;
    struct LodAcc {
        double area = 0, gs = 0, major = 0, minor = 0, ratio = 0, dMaj = 0, dMin = 0;
        double hist[8] = {};  // area by anisotropy ratio bucket: <1.25, <2, <4, <8, >=8
        double histD[9] = {}; // area by (log2 major - gsLod) bucket
        uint64_t tris = 0;
    } lodAcc;
    // GSR_DRAWLOG=<first>-<last>: print every draw call of the vsync frames in that range to stderr (state + first
    // vertices)
    int64_t drawLogFirst = -1, drawLogLast = -1;
    int64_t drawLogTbp = -1; // GSR_DRAWLOGTBP=<tbp>: log draws (any frame) that sample this TBP
    uint32_t drawLogVerts = 3;
    uint64_t inventoryLogStart = ~uint64_t{0};
    int64_t inventoryLogDelay = -1;
    bool spriteFootprint = true; // GSR_SPRITE_FOOTPRINT=0 restores legacy atlas coverage
    // GSR_DRAWSTOP=<n>: only the first n draw calls of the run are executed (bisecting a bad frame);
    // GSR_DRAWSKIP=<a>-<b> skips draws a..b
    int64_t drawStop = -1, skipA = -1, skipB = -1, drawIndex = 0;
    std::set<int64_t> rtDump;
    // debug: GSR_RTDUMPD=<first>-<last>: dump the target after every draw of these frames
    int64_t rtDumpFrame = runtimeFlags().rtDumpFrameFirst;
    int64_t rtDumpFrameLast = runtimeFlags().rtDumpFrameLast;
    uint32_t dumpRows = runtimeFlags().rtDumpRows;
    ComPtr<ID3D11Texture2D> staging;
    NativeReadback nativeReadback;
    PartialUpload partialUpload;
    PartialUploadGpu partialUploadGpu;
    TargetUploadGpu targetUploadGpu;
    bool uploadPartial = false;
    bool nativeReadbackEnabled = runtimeFlags().nativeReadback;
    uint32_t stagingW = 0, stagingH = 0;

    ComPtr<ID3D11Texture2D> dispTex;
    ComPtr<ID3D11Texture2D> savePreviewTex;
    // Last presented menu frame. The game's loading screen redraws its own native-resolution grab of the menu; that
    // grab is drawn from this HD copy instead (d3d11_draw.cpp, holdGrab).
    ComPtr<ID3D11Texture2D> menuHoldTex;
    ComPtr<ID3D11ShaderResourceView> menuHoldSrv;
    bool menuHoldValid = false;
    uint32_t savePreviewW = 0, savePreviewH = 0;
    float savePreviewAspect = 4.0f / 3.0f, gameplayAspect = 4.0f / 3.0f;
    ComPtr<ID3D11RenderTargetView> dispRtv;
    ComPtr<ID3D11ShaderResourceView> dispSrv;
    uint32_t dispW = 0, dispH = 0;
    Impl(LocalMemory& m, const Config& c, Stats& s);
    // ~D3D11Backend joins the prewarm threads before it releases NGX and the pools; an Impl destroyed on its own (the
    // renderer tests) still has to, or the joinable prewarmThread calls std::terminate. Joining twice is harmless.
    ~Impl() {
        if (frameGen)
            finishRayPass();
        frameGen.reset(); // stops its present thread before anything it draws from is released
        joinPrewarm();
        closeSwapWait();
    }
    // GetFrameLatencyWaitableObject hands out a handle the caller owns (DXGI docs): close it, or it leaks.
    void closeSwapWait() {
        if (swapWait) {
            CloseHandle(swapWait);
            swapWait = nullptr;
        }
        presentSlotHeld = false;
    }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    // ---------------------------------------------------------------------------------------------
    // texture quality options / HD texture pack
    static bool iequals(const char* a, const char* b);
    void initTexQuality();
    static uint32_t normUpFactor(uint32_t f);
    void ensurePool();
    void scanTexDir();
    uint32_t pickFactor(uint32_t W, uint32_t H, bool ui = false) const;
    void submitJob(std::function<void()> job, bool urgent = false);
    void pushDone(UpDone&& d);
    void createUpTexture(UpDone& d);
    // Backend interface of the texture cache: a sampled RGBA8 texture with `count` levels of the given sizes and
    // pixels; `updatable` when target blocks are copied into it later (copyAliasedBlocks). Called from a texture
    // worker thread when kCaps.texturesOffThread.
    GpuTexture createSampledTexture(const std::vector<uint32_t>* levels, const uint32_t* lw, const uint32_t* lh,
                                    uint32_t count, bool updatable, const char* label);
    void pumpUp(std::chrono::microseconds budget = std::chrono::microseconds(0)); // 0: drain everything
    void adoptUp(TexEntry& e);
    void keepMenuPicture(const UpKey& key);
    void buildMenuPictures();
    uint32_t upChainMxl(uint32_t W, uint32_t H, uint32_t mxl, uint32_t N) const;
    uint32_t upDrawMxl(uint32_t mxl, const UpEntry& up) const;
    static void resampleBilinear(const std::vector<uint32_t>& img, uint32_t rw, uint32_t rh, uint32_t tw, uint32_t th,
                                 std::vector<uint32_t>& out);
    static void applyGameAlpha(std::vector<uint32_t>& hi, uint32_t tw, uint32_t th, const std::vector<uint32_t>& base,
                               uint32_t W, uint32_t H);
    static void smoothBinomial3(std::vector<uint32_t>& img, uint32_t w, uint32_t h);
    bool setupPaletteHd(TexEntry& e, const std::vector<uint8_t>& indices, uint64_t indexHash,
                        const std::vector<uint32_t>& base, uint32_t W, uint32_t H, uint32_t mxl, const GsDrawState& s,
                        bool ui);
    void setupUpscale(TexEntry& e, const std::vector<uint32_t>& base, uint32_t W, uint32_t H, uint32_t mxl,
                      const GsDrawState& s, bool ui, bool volatileSlot, const uint64_t* decodedHash);

    // ---------------------------------------------------------------------------------------------
    bool compile(const char* entry, const char* target, const char* defines, ComPtr<ID3DBlob>& out,
                 bool material = false, bool terrainRepeatFilter = false);
    bool init();
    void createSwapchain(uint32_t width = 0, uint32_t height = 0); // 0: the configured size
    std::wstring neuralDirectory() const;
    bool neuralAvailable(std::string& status) const;
    std::string neuralStatus() const;
    void setNeural(bool on);
    void retireNeural(const std::string& failure);
    void setNeuralLook(uint32_t style, float strength, bool keepColors);
    std::unique_ptr<dlssnr::ComposePass> neuralCompose; // half size, or the game's colours
    struct NeuralPlan {
        bool on = false;
        NeuralResolution at = NeuralResolution::Output;
    };
    NeuralPlan neuralPlan();
    // One neural evaluation of `color` into `output` (may be the same texture) with this world's guides. False: the
    // picture is unchanged.
    bool evaluateNeural(ID3D11Texture2D* color, ID3D11Texture2D* output, const nr::guides::Textures& guides, bool reset,
                        bool half);
    void makeSwapRtv();
    void resize(uint32_t w, uint32_t h);

    // ---------------------------------------------------------------------------------------------
    // render targets
    ComPtr<ID3D11Texture2D> makeTex(uint32_t w, uint32_t h, UINT bind, DXGI_FORMAT fmt = DXGI_FORMAT_R8G8B8A8_UNORM);
    void allocRT(RT& rt, uint32_t newH);
    RT* getRT(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t needH);
    void clearInventoryCanvas(RT& rt, bool artwork = false, const std::string* campaignPicture = nullptr);
    const std::vector<WideBackdrop>& wideBackdropSet(const std::string& name);
    void drawWideBackdrop(RT& rt, int guiScreen, const std::string* campaignPicture);
    void rowSpan(const RT& rt, uint32_t y0, uint32_t y1, uint32_t& lo, uint32_t& hi) const;
    static uint32_t packPixel(uint32_t psm, const uint8_t* p);
    static uint32_t unpackPixel(uint32_t psm, uint32_t v);
    void ensureStaging(uint32_t w, uint32_t h);
    void readbackRT(RT& rt);
    // Backend interface of the target policy (gs_targets.inl).
    const uint8_t* beginReadback(RT& rt, uint32_t y0, uint32_t y1, uint32_t& readScale, size_t& pitch);
    void endReadback();
    ID3D11Texture2D* readbackMapped = nullptr; // beginReadback .. endReadback
    void copyTargetTop(RT& src, RT& dst, uint32_t w, uint32_t h);
    bool preparePartialPatch();
    // 8 x 8 native pixels at (bx, by): 64 pairs {bit mask, value}; the masked bits of the target become the value.
    void patchTargetBlock(RT& rt, uint32_t bx, uint32_t by, const uint32_t* patch);
    void prefetchReadback(RT& rt, bool stale = false);
    void uploadTargetRect(RT& rt, uint32_t x, uint32_t y, uint32_t width, uint32_t height);
    void syncRT(RT& rt);
    void syncRows(RT& rt, rt_sync::Rows rows);
    bool lazySyncTarget(const RT& rt) const { return rt_sync::lazySyncTarget(rt); } // d3d11_present.cpp
    void flushToMemory(uint32_t first, uint32_t last);
    void flushForRead(uint32_t first, uint32_t last, const VramRect* rect = nullptr);
    bool blocksAreClean(const RT& rt, uint32_t first, uint32_t last) const;
    bool readBitsAreClean(const RT& rt, const PartialUpload& requested) const;
    void verifyRTBlocks(RT& rt, uint32_t first, uint32_t last, uint32_t rowLo, uint32_t rowHi, uint32_t cmpBase = ~0u,
                        uint32_t cmpFbw = 0, const PartialUpload* requested = nullptr);
    bool copyLocal(uint32_t spsm, uint32_t sbp, uint32_t sbw, uint32_t sx, uint32_t sy, uint32_t dpsm, uint32_t dbp,
                   uint32_t dbw, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h);
    bool beginTargetUpload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
    bool beginPartialUpload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
    void completePartialUpload(bool apply, uint64_t written);
    void completeTargetUpload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                              bool apply, uint64_t written);
    bool uploadCovers(uint32_t block) const;
    void trimDirtyRows(RT& rt);
    RT* aliasedTarget(uint32_t psm, uint32_t mxl, const std::vector<std::pair<uint32_t, uint32_t>>& spans);
    void copyAliasedBlocks(RT& rt, GpuTexture& texture, uint32_t tbp, uint32_t tbw, uint32_t w, uint32_t h);
    bool touchesUpload(const RT& rt) const;
    rt_sync::Rows claimedRows(const RT& rt) const;
    bool uploadRows(const RT& rt, uint32_t& y0, uint32_t& y1) const;
    std::vector<uint64_t> uploadBlocks; // blocks rewritten by the image upload in progress (beginTargetUpload)
    uint32_t uploadLo = 0, uploadHi = 0;
    bool uploadActive = false;

    // ---------------------------------------------------------------------------------------------
    DepthBuf* getDepth(uint32_t zbp, uint32_t w, uint32_t h);
    ID3D11DepthStencilState* getDepthState(D3D11_COMPARISON_FUNC func, bool write);
    ID3D11BlendState* getBlendState(bool enable, D3D11_BLEND_OP op, D3D11_BLEND src, D3D11_BLEND dst, uint8_t mask);

    // ---------------------------------------------------------------------------------------------
    // textures
    void decodeLevel(uint32_t psm, uint32_t tbp, uint32_t tbw, uint32_t w, uint32_t h, uint64_t texa,
                     const ClutBuf& clut, uint32_t csa, std::vector<uint32_t>& out);
    uint64_t hashClut(const ClutBuf& c, uint32_t psm, uint32_t csa);

    struct TexBind {
        ID3D11ShaderResourceView* srv = nullptr;
        bool isRT = false;
        bool fontAtlas = false, menuArtwork = false, titleArtwork = false;
        bool volcanicLava = false;
        RT* rt = nullptr;
        float ox = 0, oy = 0;
        uint32_t mxl = 0;
        float averageColor[3]{.35f, .35f, .35f};
        uint8_t minimumAlpha = 0;
        uint32_t reflectionTexture = ~0u;
        uint32_t factor = 1;                             // physical texture size / logical size
        ID3D11ShaderResourceView* materialSrv = nullptr; // material map of the bound HD texture
        uint8_t materialClass = 0;
    };
    RT* findRTForTexture(uint32_t tbp, uint32_t tbw, uint32_t psm, uint32_t w, uint32_t h, float& ox, float& oy);
    std::pair<uint32_t, uint32_t> rowsFromMemory(const RT& rt, uint32_t py, uint32_t h) const;
    bool resolveTexture(const GsDrawState& s, const ClutBuf& clut, TexBind& out, bool uiHint = false);
    // The steps of resolveTexture (gs_texture_cache.inl).
    bool bindTargetTexture(const GsDrawState& s, const TexRequest& r, TexBind& out);
    bool textureFromReadback(const TexRequest& r);
    bool cachedTextureValid(const GsDrawState& s, const TexRequest& r, TexEntry& e);
    void bindCachedTexture(const GsDrawState& s, const ClutBuf& clut, const TexRequest& r, TexEntry& e, TexBind& out);
    void logTextureInvalidation(const TexKey& key, const TexEntry& e);
    bool decodeTexture(const GsDrawState& s, const ClutBuf& clut, const TexRequest& r, const TexKey& key, TexBind& out,
                       bool uiHint);
    void noteSlotAnimation(const TexRequest& r, const std::vector<uint32_t>& level0, SlotAnimation& a);
    bool smoothMenuHighlight(const GsDrawState& s, const TexRequest& r, std::vector<uint32_t>& level0,
                             bool volatileSlot);
    void sampleRayMaterial(const GsDrawState& s, const TexRequest& r, const std::vector<uint32_t>& level0, TexEntry& e);
    bool readBoundTexture(const TexBind& tb, Image& out); // debug dumps
    uint64_t rawHash(const std::vector<std::pair<uint32_t, uint32_t>>& spans) const;

    // ---------------------------------------------------------------------------------------------
    // Copy the target into rt.copy (the whole target, or the rectangle x0 y0 x1 y1 in target pixels).
    GpuView snapshot(RT& rt, const uint32_t* box);
    // Backend interface of the draw (gs_draw.inl).
    void clearTarget(RT& rt, const float rgba[4]);
    bool fixedFunctionBlend() const { return true; }
    DrawVertex* beginVertices(const DrawVertex* v, uint32_t count);
    void endVertices();
    ID3D11PixelShader* drawPixelShader(bool useHw, uint32_t flags) const;
    void bindDraw(RT& rt, DepthBuf& db, bool useHw, GpuView texture, GpuView dest, float viewportW, float viewportH,
                  const int32_t scissor[4], bool samplesTarget, uint32_t pixelFlags);
    void setPass(const PSConsts& k, const rhi::BlendState& blend, const rhi::DepthState& depth);
    void drawVertices(uint32_t count);
    void drawVelocity(RT& rt, DepthBuf& db, uint32_t count, rhi::Compare depthCompare, bool restore, bool materialDraw,
                      bool useHw);
    void endDraw();
    bool readTarget(RT& rt, uint32_t w, uint32_t h, Image& out, bool keepAlpha = false);
    void logTemporalDraw(const RT& rt, const GsDrawState& s, uint32_t fpsm, int sx0, int sy0, int sx1, int sy1,
                         bool zte, uint32_t ztst);
    void logDraw(const GsDrawState& s, const DrawVertex* v, uint32_t count);
    static bool oneToOneSprite(const GsDrawState& s, const DrawVertex* v, uint32_t count);
    void accumulateLod(const GsDrawState& s, const DrawVertex* v, uint32_t count);
    void printLodStat();

    // ---------------------------------------------------------------------------------------------
    // temporal upscaler (DLSS) - frame phases. A frame target goes 0 (idle) -> 1 (3D world: every draw lands in the
    // top-left render rectangle of the internal-scale target, jittered) -> 2 (resolved: the upscaled world was written
    // over the whole frame, HUD / fades / text are drawn at full resolution on top, so they never go through the
    // upscaler) -> 0 (the target was displayed). Everything here is dormant unless upActive(). The old VU-per-object
    // heuristic is dormant. Engine scene packets govern the shared SR/NR path, including its exact world-to-HUD
    // boundary.
    bool upActive() const { return false; }

    DepthBuf* worldDepth(RT& rt) { return getDepth(rt.wzbp, rt.w, rt.h); }
    bool enterWorld(RT& rt, DepthBuf& db, uint32_t zbp, float zmax, int sx1, int sy1);
    bool stretchDepth(DepthBuf& depth, uint32_t sourceW, uint32_t sourceH, uint32_t destW, uint32_t destH,
                      float jitterX = 0, float jitterY = 0);
    bool restoreWorldDepth(RT& rt, DepthBuf& depth, bool resolved);
    void enterTemporalWorld(RT& rt, uint32_t zbp, float zmax, uint64_t xyoffset);
    void restoreTemporalAlpha(RT& rt, ID3D11ShaderResourceView* alpha, uint32_t width, uint32_t height);
    TemporalPipeline::Geom worldGeometry(uint32_t fw, uint32_t fh) const;
    bool prepareObjectMotion(RT& rt, const GsDrawState& s, const DrawVertex* vertices, uint32_t count, float sx,
                             float sy);
    void validateObjectMotion(RT& rt, const nr::guides::Frame& guide, const nr::guides::FrameConstants& constants);
    void dumpTemporalStage(const char* stage, ID3D11Texture2D* texture);
    // Whether this world is one of GSR_TEMPORAL_DUMP_EPOCHS (with GSR_TEMPORAL_DUMP_DIR).
    bool temporalDumpSelected() const;
    void writeStage(const char* stage, ID3D11Texture2D* texture);
    uint32_t gpuSurfaceCompared = 0; // GSR_SURFACE_GPU_COMPARE: worlds compared so far
    void finalizeNeuralWorld(RT& rt);
    // The ray scene of one world finalizeNeuralWorld resolves (d3d11_world.cpp).
    struct RaySceneRun {
        bool wantWater = false, wantShadows = false;
        // GSR_MATCHED_COMPARE_EFFECT=<effect>: the ray pass also runs without that effect, for the on/off compare.
        bool compareWater = false, compareModels = false, compareShadows = false, compareTransport = false;
        bool compareAny() const { return compareWater || compareModels || compareShadows || compareTransport; }
        ComPtr<ID3D11Texture2D> waterBefore; // the world before the ray passes (GSR_MATCHED_COMPARE_EPOCH only)
        bool waterEvaluated = false, rayEvaluated = false;
    };
    void traceRayScene(RT& rt, RaySceneRun& run, const nr::guides::Textures& textures,
                       const nr::guides::FrameConstants& constants, nr::guides::Frame& guide, bool& success);
    void prepareModelGuides(const nr::guides::FrameConstants& constants, bool& success);
    void keepCompareImage(RT& rt, const RaySceneRun& run, bool neuralCompare, bool wantSR);
    void finalizeWorld(RT& rt);
    void finalizeAllWorlds();
    bool upscalePhase(RT& rt, DepthBuf& db, bool isWorld, bool depthGE, uint32_t zbp, float zmax, int sx1, int sy1);
    void recoverReducedWorld(RT& rt);
    void discardTemporalWorlds();
    void setUpscale(uint32_t mode, uint32_t preset, float sharp);
    void toggleUpscaler(); // GSR_UPSCALER_TOGGLE (measurements)
    void noteVuUpload(uint32_t a, uint32_t n, const float* rows);
    void draw(const GsDrawState& s, const ClutBuf& clut, const DrawVertex* v, uint32_t count);
    // [video] terrain_batching (draw_join.h, gs_draw.inl): the segments of a joined batch, set by drawSegments around
    // its draw(); joinDraws (the kept segments with their textures) replace the one draw of drawVertices and
    // drawVelocity while set.
    void drawSegments(const DrawSegment* segments, uint32_t segmentCount, const DrawVertex* v, uint32_t count);
    bool resolveJoined(TexBind& tb);
    // The phases of draw() (gs_draw.inl), in their order; each fills its part of the plan (gs_draw_plan.h).
    using Draw = DrawPlan<RT, DepthBuf, TexBind>;
    bool drawDebugHooks(Draw& d);
    void decodeTarget(Draw& d);
    void surfacePickProbe(const Draw& d);
    void resolveTarget(Draw& d);
    void noteWorldBoundary(Draw& d);
    bool clipDraw(Draw& d);
    bool clipJoinedSegments(Draw& d);
    void resolveDepth(Draw& d);
    bool resolveDrawTexture(Draw& d);
    void applyStartupArtwork(Draw& d);
    bool drawSpritesOneByOne(Draw& d);
    void surfaceAuditProbe(const Draw& d);
    void submitRaySurfaces(Draw& d);
    void worldPhase(Draw& d);
    void drawStatistics(const Draw& d);
    void planWriteMask(Draw& d);
    bool applyGuiRules(Draw& d);
    void planBlend(Draw& d);
    void buildConstants(Draw& d);
    void prepareDrawDetail(Draw& d);
    void logConstants(const Draw& d);
    void mapVertices(Draw& d);
    void classifyHudDraw(Draw& d);
    void mapHudVertices(Draw& d, DrawVertex* dv);
    void mapHudRange(Draw& d, const HudFrame& f, uint32_t b, uint32_t e);
    void logHudCorners(const Draw& d);
    void submitDraw(Draw& d);
    void snapshotDestination(Draw& d, GpuView& texSrv, GpuView& destSrv);
    void bindDrawTargets(Draw& d, GpuView texSrv, GpuView destSrv);
    void runDrawPasses(Draw& d);
    void noteTargetWritten(Draw& d);
    void dumpTargetAfterDraw(const Draw& d);
    const DrawSegment* joinSegments = nullptr;
    uint32_t joinCount = 0;
    bool joinRefused = false;
    std::vector<uint8_t> joinKept;
    std::vector<TexBind> joinTextures;
    std::vector<JoinDraw<GpuView>> joinDraws;
    bool terrainLayersActive() const; // prepareTerrain would add terrain layers (d3d11_terrain.cpp)
    bool joinKeepsMotion() const;     // prepareObjectMotion tracks no object for a batch now (d3d11_world.cpp)
    void drawJoinedSegments();        // joinDraws (d3d11_draw.cpp)

    // ---------------------------------------------------------------------------------------------
    // display
    void ensureDisp(uint32_t w, uint32_t h);
    bool renderDisplay(const DisplayState& d, uint32_t& outW, uint32_t& outH, bool recordLatch = false);
    void latchDisplay(const DisplayState& d, uint32_t field);
    HANDLE beginPresentWait();
    void present(const DisplayState& d);
    void presentLatched();
    bool readTexture(ID3D11Texture2D* tex, uint32_t w, uint32_t h, Image& out, bool keepAlpha = false);
    bool capture(const DisplayState& d, Image& out);
    bool captureLastGameplay(Image& out, float& aspect);
    bool captureFramebuffer(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t w, uint32_t h, Image& out);
    void flushAll();

    // ---------------------------------------------------------------------------------------------
    // live settings (frame boundary, renderer lock held, core batch flushed)
    void flushTexCaches();
    void changeScale(uint32_t ns);
    void applyLive(const LiveSettings& ls);
    void syncPauseHudScale(const char* why); // pauseHud against sceneCamera.guiScreen (gs_backend_api.inl)
    void reset();

    uint32_t hudEmptyFrames = 0;
    void clusterHud();
    void endFrame();
};

} // namespace gsr
