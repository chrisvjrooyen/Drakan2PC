#pragma once
#include <cstdlib>
#include "gsr/gsr.h"
#include "gsr/vertex_batch.h"
#include "gsr/vertex_path.h"
#include "gsr/vertex_program.h"
#include "framegen_policy.h"
#include "gs_mem.h"
#include "motion_segments.h"

#include <atomic>
#include <cstdint>
#include <string>

namespace gsr {

inline uint64_t bitsOf(uint64_t v, unsigned lo, unsigned n) {
    return (v >> lo) & ((n >= 64) ? ~0ull : ((1ull << n) - 1ull));
}

struct DrawVertex {
    float x, y;       // pixels, drawing-area relative (XYOFFSET already subtracted)
    float z;          // raw GS z (0..2^32)
    float fog;        // 0..255
    float r, g, b, a; // 0..255
    float s, t, q;    // ST/Q, or UV in texels (q = 1) when FST
};
static_assert(sizeof(DrawVertex) == 44, "vertex layout");

// One vertex of a vertex-program batch: the program's inputs, which program and which constants (index).
struct VertexProgramVertex {
    vp::Vertex in;
    uint32_t constants;
    uint32_t program;
    uint32_t pad[2];
};
static_assert(sizeof(VertexProgramVertex) == 64, "vertex layout");
// One record of a batch: its vertices, and what identifies it between two worlds (motion vectors).
struct VertexProgramRecord {
    uint32_t firstVertex = 0, vertexCount = 0;
    uint32_t constants = 0; // index into the batch's constants (batch path: its first pass in `passes`)
    uint32_t program = 0;
    uint64_t shape = 0;     // hash of the program and the strip lengths (batch path: also indices and pass kinds)
    uint32_t passCount = 0; // batch path: its passes
    // Strips: every vertex of the record is in a triangle of the index list (no strip of fewer than three vertices);
    // the bounds then need not look the vertices up in the index list (program_draw::stripBounds).
    bool allDrawn = false;
};
struct VertexProgramBatch {
    const vp::Constants* constants = nullptr;
    uint32_t constantCount = 0;
    const VertexProgramVertex* vertices = nullptr;
    uint32_t vertexCount = 0;
    const uint32_t* indices = nullptr; // triangle list
    uint32_t indexCount = 0;
    const VertexProgramRecord* records = nullptr; // in stream order; their vertex ranges partition `vertices`
    uint32_t recordCount = 0;
    // Object-motion scope notes that arrived while the batch was open: Note::vertex is the number of RECORDS queued
    // before the note. The backend applies every one of them (vertex_program_draw.h).
    const motion::Note* notes = nullptr;
    uint32_t noteCount = 0;
    // A batch of batch-path records (gsr/vertex_batch.h) instead: `batchVertices` (vertexCount of them) in place of
    // `vertices`, each a vp::BatchVertex as its record holds it with the `slot` word replaced by the row of the
    // record's first pass in the table of `passes` (thirteen rows a pass), and `passes` in place of `constants`. One
    // batch never mixes the two kinds: they have different vertex programs.
    bool batchPath = false;
    // The vertices the core counted as drawn by a shader for this batch (vpath::Counters::gpuVertices): a backend
    // that evaluates the batch on the CPU after all moves them to cpuVertices.
    uint32_t countedVertices = 0;
    const vp::BatchVertex* batchVertices = nullptr;
    const vp::Pass* passes = nullptr;
    uint32_t passCount = 0;
};

// Everything a draw needs from the register file (POD, memcmp-comparable).
struct GsDrawState {
    uint64_t frame, zbuf, scissor, test, alpha, tex0, tex1, clamp, miptbp1, miptbp2, texa, fogcol, dimx, xyoffset;
    uint32_t fba;
    uint32_t flags;
    uint32_t clutSerial;
    uint32_t pad;
};

enum DrawFlags : uint32_t {
    DF_TME = 1u << 0,
    DF_FGE = 1u << 1,
    DF_ABE = 1u << 2,
    DF_FST = 1u << 3,
    DF_IIP = 1u << 4,
    DF_COLCLAMP = 1u << 5,
    DF_DTHE = 1u << 6,
    DF_PABE = 1u << 7,
    DF_AA1 = 1u << 8,
    DF_SPRITE = 1u << 9,
    DF_LINE = 1u << 10,
    DF_POINT = 1u << 11,
};

// XYZ uses 16-bit 12.4 coordinates. A projected off-screen vertex can wrap across the 4096-pixel boundary. Triangles
// of perspective-textured, fogged world geometry with an edge spanning half that range are dropped: the game's world
// clip window is only 512 pixels across, even with anamorphic widescreen. Every path that draws triangles applies
// the same rule (x, y in native pixels after XYOFFSET), so the vertex-program shader paths match the core.
inline constexpr float kWrappedTriangleSpan = 2048.0f;
inline bool dropsWrappedTriangles(uint32_t flags) {
    return (flags & (DF_TME | DF_FGE | DF_FST)) == (DF_TME | DF_FGE);
}
inline bool wrappedTriangle(float ax, float ay, float bx, float by, float cx, float cy) {
    const auto span = [](float a, float b, float c) {
        const float lo = a < b ? (a < c ? a : c) : (b < c ? b : c);
        const float hi = a > b ? (a > c ? a : c) : (b > c ? b : c);
        return hi - lo;
    };
    return span(ax, bx, cx) > kWrappedTriangleSpan || span(ay, by, cy) > kWrappedTriangleSpan;
}

struct ClutBuf {
    uint32_t raw[512] = {};
    bool is16 = false; // CPSM was a 16-bit format
    uint32_t cpsm = 0; // CT32 / CT24 / CT16 / CT16S
    uint32_t serial = 0;
};

// One segment of a joined batch (draw_join.h): vertices [first, first + count) of the batch, drawn with `state` and
// `clut`.
struct DrawSegment {
    uint32_t first = 0, count = 0;
    const GsDrawState* state = nullptr;
    const ClutBuf* clut = nullptr;
};

struct DisplayCircuit {
    bool enable = false;
    uint32_t fbp = 0, fbw = 0, psm = 0, dbx = 0, dby = 0;
    uint32_t dx = 0, dy = 0, magh = 0, magv = 0, dw = 0, dh = 0; // dw/dh raw (+1 = clocks / lines)
    uint32_t width() const { return (dw + 1) / (magh + 1); }
    uint32_t height() const { return (dh + 1) / (magv + 1); }
};

struct DisplayState {
    uint64_t pmode = 0, smode2 = 0, bgcolor = 0;
    DisplayCircuit c[2];
};

// Queued live settings (Renderer::set*), handed to Backend::applyLive at a frame boundary. A bit in `mask` says the
// field is valid.
struct LiveSettings {
    enum : uint32_t {
        F_ASPECT = 1u << 0,
        F_FILTER = 1u << 1,
        F_DEINT = 1u << 2,
        F_FLICKER = 1u << 3,
        F_SHARP = 1u << 4,
        F_ANISO = 1u << 5,
        F_MIP = 1u << 6,
        F_TEXUP = 1u << 7,
        F_REPLACE = 1u << 8,
        F_DUMP = 1u << 9,
        F_RESCAN = 1u << 10,
        F_SCALE = 1u << 11,
        F_VSYNC = 1u << 12,
        F_LATENCY = 1u << 13,
        F_HUD = 1u << 14,
        F_HLSMOOTH = 1u << 15,
        F_HUDSIZE = 1u << 16,
        F_UPSCALE = 1u << 17,
        F_NEURAL = 1u << 18,
        F_NATIVE_MENU = 1u << 19,
        F_WATER = 1u << 20,
        F_NEURAL_RES = 1u << 21,
        F_TERRAIN = 1u << 22,
        F_MATERIAL = 1u << 23,
        F_PAUSE_HUD = 1u << 24,
        F_HWFILTER = 1u << 25,
        F_AMBIENT_OCCLUSION = 1u << 26,
        F_TONE = 1u << 27,
        F_FRAMEGEN = 1u << 28,
        F_NEURAL_LOOK = 1u << 29,
        F_UPSCALER = 1u << 30,
    };
    uint32_t mask = 0;
    bool terrainDetail = false, terrainCliffs = false;
    float terrainStrength = 1.0f;
    uint32_t materialDetail = 0; // material::Mode
    float materialStrength = 1.0f, materialSpecular = 0.0f;
    float forcedAspect = 0.0f;
    bool stretch = false;
    uint32_t filter = 0, deinterlace = 0, aniso = 0, upFactor = 0, upFilter = 0, scale = 1, latency = 1;
    bool flicker = false, sharp = true, mipAuto = true, replace = true, dump = false, vsync = true;
    bool hwFilter = true;                     // F_HWFILTER
    float brightness = 1.0f, contrast = 1.0f; // F_TONE
    float mipBias = 0.0f;
    float hudScale = 1.0f;
    float pauseMenuHudScale = 0.0f; // F_PAUSE_HUD
    float hudSize = 1.0f;
    bool hlSmooth = false;
    bool nativeMenu = false;
    int nativeMenuScreen = -1;
    uint32_t upMode = 0, upPreset = 0; // temporal upscaler (DLSS): mode 0 off .. 4 performance, preset 0 auto / 10..13
    float upSharp = 0.0f;
    UpscalerVendor upVendor = UpscalerVendor::Auto; // F_UPSCALER
    bool neural = false;
    NeuralResolution neuralResolution = NeuralResolution::Output; // F_NEURAL_RES
    uint32_t neuralStyle = 1;                                     // F_NEURAL_LOOK
    float neuralStrength = 1.0f;
    bool neuralKeepColors = true;
    bool modernWater = false, rayReflections = false, rayShadows = false, rayGlobalIllumination = false;
    AmbientOcclusion ambientOcclusion = AmbientOcclusion::Off;
    framegen::Request frameGen; // F_FRAMEGEN
};

// process wide texture hash exclusion list (gsr::excludeTextureHash)
bool isTextureHashExcluded(uint64_t hash);
bool isPhotographicTexture(uint64_t hash);
// next queued gsr::requestWindowShot path, or false when none is pending
bool takeWindowShotRequest(std::string& path);
struct RuntimeTexture {
    uint32_t width = 0, height = 0;
    std::vector<uint32_t> pixels;
    bool fontAtlas = false;
    // registerRuntimeOverlay: pixels apply where coverage > 0; the rest comes from the pack image of the original
    // texture (exact hash, then RGB alias), else from the automatic upscale of the native texture.
    std::vector<uint8_t> coverage;
    uint64_t packHash = 0, packRgbHash = 0;
};
struct SavePreview {
    std::string path;
    bool flipY = false;
    uint64_t version = 0;
};
SavePreview savePreview(uint64_t hash);
std::shared_ptr<const RuntimeTexture> runtimeTexture(uint64_t hash);

// One GS backend (a graphics API): D3D11Backend (d3d11_*.cpp, Windows) or WgpuBackend (wgpu_*.cpp, every target).
class BackendApi {
public:
    virtual ~BackendApi() = default;
    virtual bool init() = 0;
    virtual bool valid() const = 0;
    virtual std::string adapterName() const = 0;
    virtual uint32_t autoScaleLimit() const { return 8; }
    // The backend lost its graphics device and cannot draw any more (reason for the log and the player). Backend
    // stops forwarding work once this is true; the host ends the session (gsr::Renderer::deviceLost).
    virtual bool deviceLost(std::string* /*reason*/ = nullptr) const { return false; }
    // Set (from any thread) by a backend that finds its device lost in the middle of a frame; deviceLost() must
    // report true from then on. Backend reads it on every forwarded call (one relaxed load, no virtual call) and stops
    // forwarding at once instead of at the next frame boundary. A backend that never sets it (WebGPU, whose loss is
    // found at the frame boundaries) is latched exactly as before.
    std::atomic<bool> lostNow{false};
    virtual void draw(const GsDrawState& st, const ClutBuf& clut, const DrawVertex* v, uint32_t count) = 0;
    // A batch of consecutive draws that differ only in their texture (draw_join.h): `segments` in order over the
    // `count` vertices at `v`. Never called with object-motion notes. The default draws them one by one.
    virtual void drawSegments(const DrawSegment* segments, uint32_t segmentCount, const DrawVertex* v,
                              uint32_t /*count*/) {
        for (uint32_t i = 0; i < segmentCount; ++i)
            draw(*segments[i].state, *segments[i].clut, v + segments[i].first, segments[i].count);
    }
    // Object-motion notes inside a batch (motion_segments.h). A backend that returns true from deferObjectMotion
    // gets the notes of an open batch through setMotionNotes right before that batch's draw() (valid for that one
    // call, which must apply every one of them); otherwise the core ends the batch at each note as before.
    // Vertex-program draws (gsr/vertex_program.h): an indexed triangle list of program inputs with the constants
    // each vertex names. A backend that returns false from vertexPrograms() (with the reason) does not get one; the
    // core then evaluates the records on the CPU and draws them through draw(). vertexPathCapability() is what the
    // player's setting is resolved against (gsr/vertex_path.h).
    // `batchPath`: the question is about a batch-path record (gsr/vertex_batch.h), which has a vertex program of its
    // own.
    virtual bool vertexPrograms(vpath::Fallback* why, bool /*batchPath*/ = false) const {
        if (why)
            *why = vpath::Fallback::BackendNoPath;
        return false;
    }
    virtual vpath::Capability vertexPathCapability() const { return {}; }
    virtual void drawVertexProgram(const GsDrawState& /*st*/, const ClutBuf& /*clut*/,
                                   const VertexProgramBatch& /*batch*/) {}
    virtual bool deferObjectMotion() const { return false; }
    virtual void setMotionNotes(const motion::Note* /*notes*/, uint32_t /*count*/) {}
    virtual void flushToMemory(uint32_t firstBlock, uint32_t lastBlock) = 0;
    // Same, for a reader of local memory (CLUT load, texture decode, local->host read): a backend may skip a readback
    // when every block asked for is known to be identical on the GPU and in memory. Writers must use flushToMemory.
    virtual void flushForRead(uint32_t firstBlock, uint32_t lastBlock, const VramRect* = nullptr) {
        flushToMemory(firstBlock, lastBlock);
    }
    // Local-to-local transfer between two whole render targets: true = done on the GPU (the destination is then
    // GPU-owned like after a draw), false = the caller copies through memory.
    virtual bool copyLocal(uint32_t /*spsm*/, uint32_t /*sbp*/, uint32_t /*sbw*/, uint32_t /*sx*/, uint32_t /*sy*/,
                           uint32_t /*dpsm*/, uint32_t /*dbp*/, uint32_t /*dbw*/, uint32_t /*dx*/, uint32_t /*dy*/,
                           uint32_t /*w*/, uint32_t /*h*/) {
        return false;
    }
    virtual bool beginTargetUpload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w,
                                   uint32_t h) = 0;
    // apply=false reserves rows (written=0) or reports fragment progress;
    // apply=true ends the transfer; written reports the actual received prefix,
    // including an abort, so masked paths can preserve bits that never arrived.
    virtual void completeTargetUpload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w,
                                      uint32_t h, bool apply, uint64_t written) = 0;
    virtual void flushAll() = 0;
    virtual void drawMovieFrame(uint32_t dbp, uint32_t dbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                const MovieImage& image, uint64_t imageId) = 0;
    virtual void present(const DisplayState& d) = 0;
    virtual void latchDisplay(const DisplayState& d, uint32_t field) = 0;
    virtual void presentLatched() = 0;
    virtual void* beginPresentWait() = 0;
    virtual void endPresentWait(bool ready) = 0;
    virtual void setVsync(bool on) = 0;
    virtual bool vsyncEnabled() const = 0;
    virtual void applyLive(const LiveSettings& ls) = 0;
    virtual uint32_t internalScale() const = 0;
    virtual void getViewport(uint32_t& w, uint32_t& h) const = 0;
    virtual void setOverlayCallback(std::function<void(const OverlayContext&)> cb) = 0;
    virtual bool capture(const DisplayState& d, Image& out) = 0;
    virtual bool captureLastGameplay(Image& out, float& aspect) = 0;
    virtual bool captureFramebuffer(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t w, uint32_t h, Image& out) = 0;
    virtual void resize(uint32_t w, uint32_t h) = 0;
#if defined(__ANDROID__)
    virtual bool setAndroidWindow(void* window, uint32_t w, uint32_t h) = 0;
#endif
    virtual void reset() = 0;
    virtual void endFrame() = 0;
    virtual void noteVuUpload(uint32_t vuAddr, uint32_t qwCount, const float* vuRows0to6) = 0;
    virtual void noteSceneCamera(const SceneGuideCamera& camera) = 0;
    virtual void noteObjectMotion(const ObjectMotionScope& scope) = 0;
    virtual void noteSceneGeometry(const SceneGeometry& geometry) = 0;
    virtual void noteSceneModels(std::shared_ptr<const SceneModels> models) = 0;
    virtual std::string upscaleStatus() const = 0;
    virtual double upscaleGpuMs() const = 0;
    virtual void upscaleCut() = 0;
    virtual bool upscaleAvailable(std::string& status) const = 0;
    virtual bool upscalerAvailable(UpscalerVendor, std::string&) const { return false; }
    virtual UpscalerVendor upscalerInUse() const { return UpscalerVendor::Auto; }
    virtual bool neuralRenderingAvailable(std::string& status) const = 0;
    virtual std::string neuralRenderingStatus() const = 0;
    virtual bool waterRenderingAvailable(std::string& status) const = 0;
    virtual std::string waterRenderingStatus() const = 0;
    virtual std::string rayTracingStatus() const = 0;
    virtual std::string frameGenerationStatus() const { return "Frame generation needs the Direct3D 11 renderer"; }
    virtual bool frameGenerationOffersDlss() const { return false; }
};

// GSR_RB_SKIP=0 turns off the readback avoidance (clean-block reads, dirty-row trimming, no-op local copies) and
// restores the previous always-read-back behaviour; GSR_RB_VERIFY=1 additionally cross-checks every skip.
inline bool readbackSkipEnabled() {
    static const bool on = [] {
        const char* e = std::getenv("GSR_RB_SKIP");
        return !(e && e[0] == '0');
    }();
    return on;
}

class Backend {
public:
    // The implementation follows cfg.api (backend_select.inl): Auto = WebGPU when this build has it, else D3D11.
    Backend(LocalMemory& mem, const Config& cfg, Stats& stats);
    ~Backend();
    bool init();
    bool valid() const;
    std::string adapterName() const;
    uint32_t autoScaleLimit() const { return m_api->autoScaleLimit(); }

    // draw a triangle list
    void draw(const GsDrawState& st, const ClutBuf& clut, const DrawVertex* v, uint32_t count);
    void drawSegments(const DrawSegment* segments, uint32_t segmentCount, const DrawVertex* v, uint32_t count);
    bool vertexPrograms(vpath::Fallback* why, bool batchPath = false) const;
    vpath::Capability vertexPathCapability() const;
    void drawVertexProgram(const GsDrawState& st, const ClutBuf& clut, const VertexProgramBatch& batch);
    // make local memory reflect GPU render targets overlapping blocks [first,last]
    void flushToMemory(uint32_t firstBlock, uint32_t lastBlock);
    void flushForRead(uint32_t firstBlock, uint32_t lastBlock, const VramRect* rect = nullptr);
    bool copyLocal(uint32_t spsm, uint32_t sbp, uint32_t sbw, uint32_t sx, uint32_t sy, uint32_t dpsm, uint32_t dbp,
                   uint32_t dbw, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h);
    // host->local image upload into a GPU-owned render target: true = apply it to the target when it completes
    // (completeTargetUpload) instead of reading the target back first
    bool beginTargetUpload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
    // apply = false: only mark the target rows current (transfer start); true: write the uploaded pixels (completion)
    void completeTargetUpload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                              bool apply, uint64_t written);
    void flushAll();
    // draw an HD movie frame over the rectangle (x, y, w, h) of the frame buffer at block dbp (gs_core movie tracking);
    // imageId identifies the image so a repeated frame is not uploaded again
    void drawMovieFrame(uint32_t dbp, uint32_t dbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        const MovieImage& image, uint64_t imageId);
    void present(const DisplayState& d);                      // render the live display + blit to the window
    void latchDisplay(const DisplayState& d, uint32_t field); // render the display into the latched image (vblank)
    void presentLatched();                                    // blit the latched image to the window
    // Unlocked swapchain wait, in three steps: beginPresentWait (renderer lock held) returns a handle to wait on, or
    // null when there is none or the next Present already has its slot; waitPresentHandle (no lock) waits and releases
    // it; endPresentWait (lock held) records the result.
    void* beginPresentWait();
    static bool waitPresentHandle(void* wait, uint32_t timeoutMs); // any backend's handle
    void endPresentWait(bool ready);
    void setVsync(bool on);
    bool vsyncEnabled() const;
    void applyLive(const LiveSettings& ls); // frame boundary only, renderer lock held, pending batch already flushed
    uint32_t internalScale() const;
    void getViewport(uint32_t& w, uint32_t& h) const;
    void setOverlayCallback(std::function<void(const OverlayContext&)> cb);
    bool capture(const DisplayState& d, Image& out);
    bool captureLastGameplay(Image& out, float& aspect);
    bool captureFramebuffer(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t w, uint32_t h, Image& out);
    void resize(uint32_t w, uint32_t h);
#if defined(__ANDROID__)
    bool setAndroidWindow(void* window, uint32_t w, uint32_t h) { return m_api->setAndroidWindow(window, w, h); }
#endif
    void reset();
    void endFrame();
    // temporal upscaler (optional module, temporal.h): scene camera from the VU1 constant block, status text, GPU time
    // of the last resolve
    void noteVuUpload(uint32_t vuAddr, uint32_t qwCount, const float* vuRows0to6);
    void noteSceneCamera(const SceneGuideCamera& camera);
    void noteObjectMotion(const ObjectMotionScope& scope);
    bool deferObjectMotion() const;
    void setMotionNotes(const motion::Note* notes, uint32_t count);
    void noteSceneGeometry(const SceneGeometry& geometry);
    void noteSceneModels(std::shared_ptr<const SceneModels> models);
    std::string upscaleStatus() const;
    double upscaleGpuMs() const;
    void upscaleCut();
    bool upscaleAvailable(std::string& status) const;
    bool upscalerAvailable(UpscalerVendor vendor, std::string& status) const;
    UpscalerVendor upscalerInUse() const;
    bool neuralRenderingAvailable(std::string& status) const;
    std::string neuralRenderingStatus() const;
    bool waterRenderingAvailable(std::string& status) const;
    std::string waterRenderingStatus() const;
    std::string rayTracingStatus() const;
    std::string frameGenerationStatus() const;
    bool frameGenerationOffersDlss() const;

    Config::Api api() const { return m_kind; }
    bool deviceLost(std::string* reason = nullptr) const;

private:
    std::unique_ptr<BackendApi> m_api;
    Config::Api m_kind = Config::Api::Auto;
    bool m_dead = false; // the backend reported its device lost: nothing is forwarded any more
    bool dead();         // latches m_dead (asked at the frame boundaries, where a loss is detected)
    // latches m_dead on a loss the backend found in the middle of a frame (BackendApi::lostNow); every other forwarder
    bool stopped() {
        if (!m_dead && m_api->lostNow.load(std::memory_order_relaxed))
            m_dead = true;
        return m_dead;
    }
    bool stoppedNow() const { return m_dead || m_api->lostNow.load(std::memory_order_relaxed); } // const forwarders
};

} // namespace gsr
