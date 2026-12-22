// Drakan: optional upscaling with NVIDIA DLSS or AMD FSR (Windows, Direct3D 11) - runtime glue. The modules themselves
// live in decomp/runtime/gs (src/dlss_ngx.cpp, fsr_upscaler.cpp, temporal.*); this file only reads drakan.ini [video]
// upscaler / dlss / dlss_preset / dlss_sharpness, forwards the VU1 camera tap and offers the live setters to the
// settings overlay. See docs/reference/dlss.md. Nothing here is
// needed for the game to run: with dlss = off (default) the hook is not even installed.
#pragma once
#include <vector>
#include <functional>
#include <string>
#include <cstdint>

namespace gsr {
class Renderer;
struct Config;
} // namespace gsr
namespace hle {
class IsoFs;
}
class GsrBridge;
class PS2Runtime;

namespace drakan_dlss {
void setAssetSource(hle::IsoFs* fs);
// Fills cfg.upscaler / upscaleMode / upscalePreset / upscaleSharpness from drakan.ini (env DRAKAN_UPSCALER,
// DRAKAN_DLSS, DRAKAN_DLSS_PRESET override). Call before Renderer::create.
void configure(gsr::Config& cfg);
// Installs the VIF1 camera tap (only when the mode is not off, or later when it is switched on).
void attach(GsrBridge* bridge, gsr::Renderer* gs);
void detach();
void installRenderHooks(PS2Runtime& runtime);
void noteNativeCharacterShadow(uint32_t object); // EE thread, native silhouette caster or drawn attachment
void hostTick();                                 // optional bounded developer toggle sequence
void commitDisplay(PS2Runtime& runtime);         // ordered complete native display transaction
// Queues a reader for the GS local-to-host transfer set up by what was queued before (GsrBridge::readLocalToHostLater).
// False without a renderer bridge.
bool readLocalToHostLater(uint32_t bytes, std::function<void(std::vector<uint8_t>&&)> done);

// Mode names: off | dlaa | quality | balanced | performance. Presets: auto | j | k | l | m.
// Vendors: auto | dlss | fsr.
void setMode(const std::string& vendor, const std::string& mode, const std::string& preset,
             float sharpness); // live; also installs the tap when needed
// True when the configured vendor (auto: either one) can run: its module is in this build, the GPU fits (NVIDIA for
// DLSS, Direct3D 12 for FSR) and its DLLs are in the search locations (preliminary probe, not confirmed feature
// support). `why` explains a false.
bool available(std::string* why = nullptr);
bool vendorAvailable(const std::string& vendor); // "dlss" or "fsr", whatever is configured
std::string vendorInUse();                       // "dlss" or "fsr": what runs or would run; empty: none
// "DLSS SR Quality 1024x1024 -> 1536x1536, preset K", "FSR 3.1.6 Quality ..." or the reason it is off / unavailable.
std::string status();
// Frame generation (gsr.h, Renderer::setFrameGeneration), live: [video] frame_generation off | 2x | 3x | 4x,
// frame_generator auto | dlss | fsr, reflex off | on | boost. Also keeps the object motion hooks on while it runs.
void setFrameGeneration(const std::string& amount, const std::string& generator, const std::string& reflex);
std::string frameGenerationStatus();
bool frameGenerationOffersDlss();
void setNeural(bool on);
// [video] dlss_neural_resolution: "output" (default; NR on the finished 3D picture) | "render" (on the reduced
// raster before SR) | "half" (at half size, only the change is added). Anything else reads as output. Live.
void setNeuralResolution(const std::string& value);
// [video] dlss_neural_style: natural | standard | cinematic; dlss_neural_strength: 0.1 .. 1; dlss_neural_keep_colors:
// only the brightness of its picture is used. Live.
uint32_t neuralStyleFromText(const std::string& value);
void setNeuralLook(const std::string& style, float strength, bool keepColors);
bool neuralRequested(); // host/GS presentation handoff; does not query the renderer
bool neuralAvailable(std::string* why = nullptr);
std::string neuralStatus();
} // namespace drakan_dlss
