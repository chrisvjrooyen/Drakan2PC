// Frame markers for the low-latency sleep of a frame generator (NVIDIA Reflex through Streamline) and the count of
// generated frames. The game threads call these at fixed points of every frame; with no generator running each call is
// one relaxed load.
//
// A frame has one number from its simulation to its present. The simulation thread numbers the frames it hands over
// (simulationDone), the renderer thread numbers the frames it completes (frameRendered); both see the same frames in
// the same order.
#pragma once
#include <cstdint>

namespace gsr::latency {

enum class Marker : uint32_t { SimulationStart, SimulationEnd, RenderStart, RenderEnd, PresentStart, PresentEnd };

// Simulation thread, at the flip: frame N is handed to the renderer, frame N+1 begins. simulationNext may sleep (a few
// milliseconds at most) so that the next frame reads the controller as late as possible.
void simulationDone();
void simulationNext();

// Renderer thread.
void worldStarted();      // the first world of a frame opens
uint64_t frameRendered(); // the frame is complete; returns its number
uint64_t lastRendered();  // the number of the frame completed last, 0 = none

// Frames a generator showed between the game's own frames, since the start of the process.
uint64_t generatedFrames();
void addGenerated(uint32_t frames);

// The generator's side. Both functions may be called from any thread while attached; detach returns after the last call
// has left them.
struct Sink {
    void (*sleep)(uint64_t frame) = nullptr;
    void (*marker)(uint64_t frame, Marker marker) = nullptr;
};
void attach(const Sink& sink);
void detach();

} // namespace gsr::latency
