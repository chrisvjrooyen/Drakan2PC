// Drakan: bridge between the runtime's GS interface and the standalone D3D11 renderer `gsr`
// (decomp/runtime/gs). Selected at runtime with PS2X_GS=d3d11 (default: software GS).
// This header deliberately does not include gsr headers or <windows.h>.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

struct GSRegisters;
namespace gsr {
struct SceneGuideCamera;
struct ObjectMotionScope;
struct SceneGeometry;
struct SceneModels;
} // namespace gsr

class GsrBridge {
public:
    // parentHwnd: the native top-level game window (drakan_window); the flip-model swapchain is created directly on it.
    // Returns nullptr on failure.
    static std::unique_ptr<GsrBridge> create(void* parentHwnd, GSRegisters* priv);
    ~GsrBridge();

    void submitGif(uint8_t path, const uint8_t* data, uint32_t sizeBytes); // path 1..3
    void writeRegister(uint8_t reg, uint64_t value);
    void uploadImage(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg, uint64_t trxdir, const uint8_t* data,
                     uint32_t sizeBytes);
    uint32_t consumeLocalToHost(uint8_t* dst, uint32_t maxBytes);
    // Queues a reader for the local-to-host transfer set up by the records queued before this call: the GS worker
    // takes up to `bytes` of it when it gets there and calls `done` with them (on the GS worker; `done` must not
    // wait for the EE or for this queue). Nothing waits. Without the worker the read happens at once.
    void readLocalToHostLater(uint32_t bytes, std::function<void(std::vector<uint8_t>&&)> done);
    uint32_t readVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y);
    void writeVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value);
    // Temporal upscaler camera tap (see docs/reference/dlss.md): a VIF1 UNPACK touched VU1 data rows 0..6; rows = 28
    // floats. Ordered with the GIF stream.
    void noteVuUpload(uint32_t vuAddr, uint32_t qwCount, const float* rows);
    void noteSceneCamera(const gsr::SceneGuideCamera& camera);
    void noteObjectMotion(const gsr::ObjectMotionScope& scope);
    void noteSceneGeometry(const gsr::SceneGeometry& geometry);
    void noteSceneModels(std::shared_ptr<const gsr::SceneModels> models);

    // Complete native 0x1e0048 transaction, called once after its guarded return.
    // Caller must process pending transfers and synchronize VU1 BEFORE calling,
    // outside GS/context locks, so all completed world/HUD work precedes this
    // immutable privileged-register snapshot in the renderer FIFO. No args:
    // the snapshot comes from this bridge's GSRegisters. No-op unless startup
    // video.world_rate / DRAKAN_WORLD_RATE is "uncapped". Does not signal vblank.
    // Blocks the producer until the queued frame retires, including its host
    // handoff (also in native mode). Call on the EE producer, never the host
    // presentation thread, and hold no GS/queue/context locks across this call.
    void commitDisplay();
    // The same in two steps, for a producer that queues the commit behind its own ordered work (the VU1 worker's
    // render tasks, runtime/ps2_render_queue.h): take the privileged-register snapshot on the EE thread at the flip,
    // hand it over from the thread that feeds the FIFO once everything kicked before the flip has been fed. The
    // second step blocks that thread until the previous commit has retired.
    static constexpr unsigned kDisplayWords = 17;
    void snapshotDisplay(uint64_t* words) const;
    bool uncapped() const; // commitDisplay does something: every flip is a frame of its own
    void commitDisplay(const uint64_t* words);
    // For the first of those steps: announceCommit() counts a commit that is on its way to the bridge,
    // commitAnnounced() is commitDisplay(words) for it, and waitForCommits() blocks the calling (EE) thread until at
    // most `atMost` commits, announced or handed over, have not retired yet. It bounds how far the game runs ahead of
    // the picture, at the flip, where the game already takes its frame time.
    void announceCommit();
    void commitAnnounced(const uint64_t* words);
    void waitForCommits(uint32_t atMost);

    // Vertical blank: startup/field-sensitive fallback completes a frame;
    // after a safe native commit this only signals VSINT/FIELD. Does not present.
    void vsync(uint64_t vsyncTick);
    void vsync(uint64_t vsyncTick, const uint64_t* words); // with a snapshot taken earlier (snapshotDisplay)
    // Main-thread tick (once per host frame): follows the parent's client size, presents the display.
    void hostTick();
    // Borderless fullscreen on the monitor the window is on (Alt+Enter / F11 / drakan.ini [video] fullscreen).
    void setFullscreen(bool on);
    bool isFullscreen() const;

    struct Impl;

private:
    GsrBridge();
    std::unique_ptr<Impl> m_impl;
};
