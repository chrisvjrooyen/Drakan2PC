// The Direct3D 12 presenter of frame generation. It exists only while frame generation is on: the renderer then draws
// the finished window image into a shared texture instead of a swap chain buffer, and a present thread copies it into
// the generator's Direct3D 12 swap chain, hands over the world's images and presents. The renderer never waits here:
// waitHandle() tells the host loop when an image is free again, outside every lock.
#pragma once
#include "framegen_generator.h"

#include <d3d11_4.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace gsr::framegen {

// A texture both devices see. Outside each device's own commands it is in the COMMON state.
struct SharedTexture {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture11;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    Microsoft::WRL::ComPtr<ID3D12Resource> texture12;
    Size size;
    bool create(ID3D11Device* device11, ID3D12Device* device12, Size size, DXGI_FORMAT format);
    void reset() { *this = {}; }
};

class Presenter12 {
public:
    struct Desc {
        HWND window = nullptr;
        Size size;
        ID3D11Device* device = nullptr;
        ID3D11DeviceContext* context = nullptr;
    };
    // The window must have no other swap chain. Window thread. Null with a one-line `status` on failure.
    static std::unique_ptr<Presenter12> create(const Desc& desc, Generator12& generator, std::string& status);
    ~Presenter12();
    Presenter12(const Presenter12&) = delete;
    Presenter12& operator=(const Presenter12&) = delete;

    // ---- the world's images; renderer lock held, any thread ----
    struct WorldTargets {
        ID3D11RenderTargetView* hudless = nullptr; // window size
        ID3D11RenderTargetView* depth = nullptr;   // `guides` size
        ID3D11RenderTargetView* motion = nullptr;
    };
    struct WorldInfo {
        uint64_t epoch = 0;         // 0 = none
        uint64_t previousEpoch = 0; // the world its motion leads back to
        bool reset = false;
        Rect view;
        Size guides;
        float motionScale[2]{};
        nr::guides::FrameConstants camera;
    };
    // Images to draw the inputs of one world into; false when the Direct3D 12 side still reads them all.
    bool beginWorld(Size guides, WorldTargets& targets);
    void endWorld(const WorldInfo& info);
    const WorldInfo* world(uint64_t epoch) const;

    // ---- the window image; renderer lock held, presenting (window) thread ----
    ID3D11RenderTargetView* windowImage(); // the image to draw this present into; null when none is free
    struct InterfacePass {
        ID3D11ShaderResourceView* image = nullptr;   // the window image as drawn
        ID3D11ShaderResourceView* hudless = nullptr; // the same without the HUD
        ID3D11RenderTargetView* alpha = nullptr;     // to be filled from both, window size
    };
    // For a generator that wants it: what covers the world in the image drawn last. False when there is nothing to do.
    bool interfacePass(uint64_t worldEpoch, InterfacePass& pass);
    // `frame` without its images; `worldEpoch` names the world whose images go with it when frame.generate is set.
    bool present(GeneratorFrame frame, uint64_t worldEpoch, bool vsync);
    bool resize(Size size, std::string& status);
    // An event that is set once a window image is free, to be waited for outside the lock and closed by the caller;
    // null when one is free now.
    HANDLE waitHandle();

    Size size() const { return m_size; }
    std::string failure() const; // why this presenter cannot go on; empty while all is well
    Generator12& generator() const { return m_generator; }

private:
    // One image is drawn, one waits for its turn, one is being shown.
    static constexpr uint32_t kWindows = 3;
    static constexpr uint32_t kWorlds = 4; // the same three and the world drawn meanwhile
    using WindowRing = Ring<kWindows>;
    using WorldRing = Ring<kWorlds>;

    struct Window {
        SharedTexture image, interfaceAlpha;
        bool interfaceDrawn = false;
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
    };
    struct World {
        SharedTexture hudless, depth, motion;
        WorldInfo info;
    };
    struct Job {
        GeneratorFrame frame;
        uint32_t window = 0;
        uint64_t ready = 0, done = 0;
        bool vsync = false;
    };

    explicit Presenter12(Generator12& generator) : m_generator(generator) {}
    bool start(const Desc& desc, std::string& status);
    bool createImages(std::string& status);
    bool openBackBuffers();
    bool waitIdle(); // the present thread has nothing left and the GPU has finished
    void presentLoop();
    void run(const Job& job);
    void fail(std::string why);
    void watchDisplay();

    Generator12& m_generator;
    HWND m_window = nullptr;
    Size m_size;
    bool m_tearing = false;
    Microsoft::WRL::ComPtr<ID3D11Device5> m_device11;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> m_context11;
    Microsoft::WRL::ComPtr<IDXGISwapChain3> m_chain;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 3> m_backBuffers;
    // ready: Direct3D 11 finished drawing the images of a present; done: Direct3D 12 no longer reads them.
    Microsoft::WRL::ComPtr<ID3D12Fence> m_ready12, m_done12;
    Microsoft::WRL::ComPtr<ID3D11Fence> m_ready11;
    uint64_t m_value = 0;
    bool m_held = false; // GeneratorFrame::held of the next present

    std::array<Window, kWindows> m_windows;
    WindowRing m_windowRing;
    uint32_t m_windowIndex = WindowRing::kNone; // being drawn
    std::array<World, kWorlds> m_worlds;
    WorldRing m_worldRing;
    uint32_t m_worldIndex = WorldRing::kNone;  // being drawn
    uint32_t m_worldLatest = WorldRing::kNone; // finished last, may still be presented

    std::thread m_thread, m_watch;
    std::atomic<bool> m_stopWatch{false};
    mutable std::mutex m_mutex;
    std::condition_variable m_wake, m_idle;
    std::deque<Job> m_jobs;
    bool m_busy = false, m_stop = false;
    std::string m_failure;
};

} // namespace gsr::framegen
