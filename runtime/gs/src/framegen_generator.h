// What the Direct3D 12 presenter (present12.h) needs from a frame generator. One implementation per vendor library:
// framegen_streamline.cpp (DLSS Frame Generation) and framegen_fsr.cpp (FSR Frame Generation); without its SDK each is
// replaced by a stub that reports why it cannot run.
#pragma once
#include "framegen_policy.h"
#include "nr_guides.h"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <memory>
#include <string>

namespace gsr::framegen {

struct Rect {
    uint32_t x = 0, y = 0, width = 0, height = 0;
    friend constexpr bool operator==(const Rect&, const Rect&) = default;
};

// One presented image, as the generator sees it. The three textures are in the COMMON state and stay unchanged until
// the present's fence value is reached.
struct GeneratorFrame {
    bool generate = false; // false: show the image alone (menu, movie, pause); everything below may be empty
    uint32_t multiplier = 1;
    FrameNumber number;
    bool reset = false;
    Size window;                              // back buffer
    Rect view;                                // where the game image sits in it
    ID3D12Resource* hudless = nullptr;        // window size, the world without the HUD, `view` as in the back buffer
    ID3D12Resource* interfaceAlpha = nullptr; // window size, R8: how much the HUD covers; null = not known
    bool interfaceApart = false;              // generate the HUD on its own and lay it over the world again
    ID3D12Resource* depth = nullptr;          // R32F, 1 = near
    ID3D12Resource* motion = nullptr;         // RG16F, previous minus current position
    Size guides;                              // of depth and motion, covering `view`
    float motionScale[2]{};                   // motion * scale = share of the view
    nr::guides::FrameConstants camera;
    float frameMs = 16.6f; // time since the image before it
    bool held = false;     // it was finished and waited for the image before it: only the presenter is slow
};

struct PresentResult {
    HRESULT hr = S_OK;
    uint32_t shown = 1; // images this present put on screen, the game's own included
};

// All calls except the constructor-like start and the swap chain calls are made on the present thread.
class Generator12 {
public:
    virtual ~Generator12() = default;
    virtual ID3D12Device* device() const = 0;
    virtual ID3D12CommandQueue* queue() const = 0;

    // The window's swap chain, made through the vendor library. Window thread, no present in flight.
    virtual HRESULT createSwapChain(HWND window, const DXGI_SWAP_CHAIN_DESC1& desc,
                                    Microsoft::WRL::ComPtr<IDXGISwapChain3>& chain) = 0;
    // Before the swap chain is resized or released: generation off, no reference to the shared images left.
    // Window thread, no present in flight.
    virtual void suspend() = 0;
    // After the presenter released its last reference to the swap chain.
    virtual void swapChainReleased() {}

    // Windows' own swap chain behind the vendor's replacement, for diagnosis.
    virtual Microsoft::WRL::ComPtr<IDXGISwapChain3> nativeChain(IDXGISwapChain3* chain) const { return chain; }

    // Whether GeneratorFrame::interfaceAlpha is of use to it.
    virtual bool wantsInterface() const { return false; }

    virtual void setReflex(Reflex mode) = 0; // any thread
    // Before the command list of the frame is recorded, and into it (before the back buffer copy).
    virtual void begin(const GeneratorFrame& frame) = 0;
    virtual void record(ID3D12GraphicsCommandList* list, const GeneratorFrame& frame) = 0;
    virtual PresentResult present(IDXGISwapChain3* chain, UINT interval, UINT flags, const GeneratorFrame& frame) = 0;

    // A failure that ends frame generation for this session, empty while all is well. Any thread.
    virtual std::string failure() const = 0;
    // Diagnosis line of the last second or so (latency, vendor status), may be empty. Any thread.
    virtual std::string diagnosis() const { return {}; }
};

// One vendor library: loading it can take seconds, so load() runs on a background thread and everything else only looks
// at its result. The library stays loaded until shutdown (Streamline can be started once per process).
class Library {
public:
    virtual ~Library() = default;
    virtual void load(LUID adapter) = 0; // background thread, once
    virtual Support support() const = 0; // any thread
    // null: see `status`. Window thread, after support().available.
    virtual Generator12* generator(std::string& status) = 0;
    virtual void shutdown() = 0; // no presenter exists any more
};
std::unique_ptr<Library> createStreamlineLibrary();
std::unique_ptr<Library> createFsrLibrary();

} // namespace gsr::framegen
