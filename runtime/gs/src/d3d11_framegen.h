// Frame generation in the Direct3D 11 renderer (d3d11_framegen.cpp): which generator runs, the switch between the
// Direct3D 11 swap chain and the Direct3D 12 presenter, and the inputs of each world. Exists from the first time the
// setting is turned on; without it the renderer takes none of these paths.
#pragma once
#include "present12.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

namespace gsr::framegen {

struct Host {
    Request request;
    std::unique_ptr<Library> dlss, fsr;
    std::unique_ptr<Presenter12> presenter; // only while frames are generated or could be
    Generator active = Generator::Auto;     // of the presenter
    uint32_t multiplier = 1;
    std::string failure; // ended frame generation; kept until the setting changes
    std::string reason;  // why no generator runs

    // Libraries load on a background thread, one after the other.
    std::thread loader;
    std::atomic<bool> loading{false};

    bool guides = false;         // worlds are drawn with what the generator needs (follows the presenter)
    uint64_t guideEpoch = 0;     // last world whose guides were made: the next world's motion leads back to it
    uint64_t latchedNumber = 0;  // frame number of the latched image (gsr/latency.h)
    uint64_t lastNumber = 0;     // of the image presented last
    uint64_t presentedEpoch = 0; // world of the image presented last
    bool generating = false;
    Pause pause = Pause::NoWorld;
    ScreenGate screen;
    bool visible = false; // the screen has room for generated images (ScreenGate)
    double refreshHz = 0; // of the window's monitor, asked for once a second
    std::chrono::steady_clock::time_point refreshAt{};
    std::chrono::steady_clock::time_point presentedAt{};
    // GSR_FRAMEGEN_LOG: counts since the last line
    std::chrono::steady_clock::time_point loggedAt{};
    uint32_t presents = 0, generated = 0, pauses[uint32_t(Pause::Resized) + 1]{};
    uint64_t shownBefore = 0;

    Microsoft::WRL::ComPtr<ID3D11PixelShader> guideShader;
    Microsoft::WRL::ComPtr<ID3D11Buffer> guideConstants;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> interfaceShader;
    bool interfaceFailed = false;

    ~Host();
};

} // namespace gsr::framegen
