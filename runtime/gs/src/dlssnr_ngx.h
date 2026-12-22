// DLSS 5 neural rendering (NR) through NVIDIA NGX, on a Direct3D 12 device next to the renderer's Direct3D 11 one.
// NGX offers the feature on Direct3D 12 only; NrInterop carries the picture and its guides across. Optional: built with
// GSR_DLSS, otherwise dlssnr_stub.cpp. See docs/reference/dlss.md.
#pragma once
#include "dlssnr_policy.h"

#include <cstdint>
#include <memory>
#include <string>

struct ID3D11Device;
struct ID3D11Texture2D;

namespace gsr::dlssnr {

struct Frame {
    // Of the renderer's device, single mip and slice. Colour and output: same size, RGBA16F. Depth (R32F, reverse Z)
    // and motion (RG16F, previous minus current position in its own pixels) may be smaller than the picture.
    ID3D11Texture2D* color = nullptr;
    ID3D11Texture2D* depth = nullptr;
    ID3D11Texture2D* motion = nullptr;
    ID3D11Texture2D* output = nullptr; // may be `color`
    bool reset = false;                // no usable previous frame
};

struct Timing {
    double gpuMs = 0;         // the runtime's own work, of the last finished evaluation
    double cpuUs = 0;         // the hand-over on the calling thread, with its waits, of the last evaluation
    double createMs = 0;      // the last time a feature was made
    uint64_t videoMemory = 0; // growth of the process' video memory when the feature was made
    uint64_t evaluations = 0;
};

// The runtime file in `directory` is there, carries NVIDIA's signature and has an accepted version, and the renderer
// runs on an NVIDIA GPU. The check of the file (266 MB) runs once per directory on a thread of its own; false with
// "checking" in `status` until it is done. Does not touch NGX: support by the GPU is known after Session::open.
bool runtimePresent(ID3D11Device* device, const std::wstring& directory, std::string& status);

class Session {
public:
    // Creates the Direct3D 12 side and asks NGX. Null with a reason when the feature cannot be used. Blocks (the
    // runtime is loaded here); also waits for the file check.
    static std::unique_ptr<Session> open(ID3D11Device* device, const std::wstring& directory, std::string& status);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    // Queues one evaluation between the Direct3D 11 work before and after this call. False: `output` is untouched
    // and `status` says why; `lost()` then tells whether another try makes sense.
    bool evaluate(const Frame& frame, const Tuning& tuning, std::string& status);
    bool lost() const;
    // Neural rendering is switched off: gives back the feature, the shared textures and so the video memory, but keeps
    // NGX running, because starting it takes 1 to 2 s. The next evaluate() makes the feature again (0.1 to 0.25 s).
    // False when the session is of no further use (after an error or with a lost device): destroy it then.
    bool rest();
    std::string ready() const; // "DLSS 5 <version> ready"
    const Timing& timing() const;
    std::string describe() const; // version, sizes, preset: one line

private:
    struct Impl;
    explicit Session(std::unique_ptr<Impl> state);
    std::unique_ptr<Impl> impl;
};

} // namespace gsr::dlssnr
