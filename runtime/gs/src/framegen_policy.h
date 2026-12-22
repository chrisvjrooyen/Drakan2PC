// Frame generation: the decisions that need no graphics device. Settings text, which generator runs and how many frames
// it makes, when a presented frame may have generated neighbours, the ring bookkeeping of the shared images, and the
// sentences the settings page shows. Pure and unit-tested (tests/test_framegen_policy.cpp).
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace gsr::framegen {

enum class Generator : uint32_t { Auto, Dlss, Fsr };
enum class Reflex : uint32_t { Off, On, Boost };

inline constexpr uint32_t kMaxMultiplier = 4;

// drakan.ini [video] frame_generation = off | 2x | 3x | 4x. The result is the number of frames shown for each frame the
// game draws; 1 = off. Unknown text is off.
constexpr uint32_t multiplierFromName(std::string_view name) {
    if (name == "2x")
        return 2;
    if (name == "3x")
        return 3;
    if (name == "4x")
        return 4;
    return 1;
}
constexpr Generator generatorFromName(std::string_view name) {
    if (name == "dlss")
        return Generator::Dlss;
    if (name == "fsr")
        return Generator::Fsr;
    return Generator::Auto;
}
constexpr Reflex reflexFromName(std::string_view name) {
    if (name == "on")
        return Reflex::On;
    if (name == "boost")
        return Reflex::Boost;
    return Reflex::Off;
}
constexpr const char* generatorName(Generator generator) {
    switch (generator) {
        case Generator::Dlss:
            return "DLSS Frame Generation";
        case Generator::Fsr:
            return "FSR Frame Generation";
        default:
            return "Frame generation";
    }
}

struct Request {
    uint32_t multiplier = 1;
    Generator generator = Generator::Auto;
    Reflex reflex = Reflex::Off;
    constexpr bool on() const { return multiplier > 1; }
    friend constexpr bool operator==(const Request&, const Request&) = default;
};
constexpr Request sanitized(Request request) {
    request.multiplier = std::clamp(request.multiplier, 1u, kMaxMultiplier);
    if (request.generator > Generator::Fsr)
        request.generator = Generator::Auto;
    if (request.reflex > Reflex::Boost)
        request.reflex = Reflex::Off;
    return request;
}

// What one generator can do on this machine. `known` false: it has not been asked yet (its library is still loading).
struct Support {
    bool known = false;
    bool available = false;
    uint32_t maxMultiplier = 2;
    std::string reason; // why it is not available, one plain sentence without a full stop
};

struct Choice {
    bool pending = false; // a generator that would be preferred is still loading
    bool ok = false;
    Generator generator = Generator::Auto;
    uint32_t multiplier = 1;
    std::string reason; // !ok && !pending: why nothing runs
};

// Where DLSS may make images. Without vsync its images are presented, but neither a screen recording nor the swap
// chain's own count sees them (docs/journal/2026-12-22/frame-generation.md), so it is used only where they do.
enum class DlssUse : uint32_t {
    Never,     // hidden from the settings
    WithVsync, // each image gets a refresh of its own
    Always,    // GSR_FRAMEGEN_DLSS=1, to judge it by eye
};
inline constexpr DlssUse kDlssUse = DlssUse::Never;
constexpr bool dlssOffered(DlssUse use) {
    return use != DlssUse::Never;
}
// Why DLSS must not be used now although the card may have it, empty = it may.
inline std::string dlssBarrier(DlssUse use, bool vsync) {
    if (use == DlssUse::Always || (use == DlssUse::WithVsync && vsync))
        return {};
    return use == DlssUse::WithVsync ? "NVIDIA DLSS needs VSync" : "NVIDIA DLSS is not offered yet. Choose AMD FSR";
}

// Auto prefers DLSS (it uses the card's own hardware) and takes FSR where DLSS cannot run. A named generator is never
// replaced by the other one: the player asked for it and gets the reason instead.
// With a `dlssBarrier` Automatic takes FSR without asking DLSS, so its files are not even loaded.
inline Choice choose(const Request& request, const Support& dlss, const Support& fsr, const std::string& dlssBarrier) {
    Choice choice;
    if (!request.on())
        return choice;
    const auto take = [&](Generator generator, const Support& support) {
        choice.ok = true;
        choice.generator = generator;
        choice.multiplier = std::clamp(request.multiplier, 2u, std::max(2u, support.maxMultiplier));
    };
    if (request.generator == Generator::Dlss && !dlssBarrier.empty()) {
        choice.reason = dlssBarrier;
        return choice;
    }
    if (request.generator != Generator::Fsr && dlssBarrier.empty()) {
        if (!dlss.known) {
            choice.pending = true;
            return choice;
        }
        if (dlss.available) {
            take(Generator::Dlss, dlss);
            return choice;
        }
        if (request.generator == Generator::Dlss) {
            choice.reason = dlss.reason;
            return choice;
        }
    }
    if (!fsr.known) {
        choice.pending = true;
        return choice;
    }
    if (fsr.available) {
        take(Generator::Fsr, fsr);
        return choice;
    }
    choice.reason = request.generator == Generator::Fsr || !dlssBarrier.empty() || dlss.reason.empty() ? fsr.reason
                    : fsr.reason.empty()                                                               ? dlss.reason
                                         : dlss.reason + "; " + fsr.reason;
    return choice;
}

// ---- which presented frames may have generated neighbours --------------------------------------------------------

enum class Pause : uint32_t {
    None,        // generate
    NoWorld,     // menu, movie, loading screen: the image shows no 3D world
    FrozenWorld, // the world under the pause menu stands still
    Repeat,      // the same game frame is shown again
    ScreenFull,  // the game alone already makes as many frames as the screen can show (ScreenGate)
    NoInputs,    // no depth / motion for this world
    Resized,     // the inputs were made for another window size
};
constexpr const char* pauseName(Pause pause) {
    switch (pause) {
        case Pause::None:
            return "generating";
        case Pause::NoWorld:
            return "no world";
        case Pause::FrozenWorld:
            return "paused world";
        case Pause::Repeat:
            return "repeated image";
        case Pause::ScreenFull:
            return "screen full";
        case Pause::NoInputs:
            return "no depth or motion";
        case Pause::Resized:
            return "window changed";
    }
    return "?";
}

struct PresentFacts {
    bool gameWorld = false; // the latched image is gameplay
    bool frozenWorld = false;
    uint64_t worldEpoch = 0;     // of the latched image
    uint64_t presentedEpoch = 0; // of the last image handed to the presenter, 0 = none
    bool haveInputs = false;     // depth, motion and HUD-less image of worldEpoch exist
    bool sameWindow = false;     // and were made for this window and viewport
    bool screenFull = false;     // the screen has no room for generated images (ScreenGate)
};
constexpr Pause pauseFor(const PresentFacts& f) {
    if (!f.gameWorld || !f.worldEpoch)
        return Pause::NoWorld;
    if (f.frozenWorld)
        return Pause::FrozenWorld;
    if (f.worldEpoch == f.presentedEpoch)
        return Pause::Repeat;
    if (f.screenFull) // before the inputs: they are not made meanwhile
        return Pause::ScreenFull;
    if (!f.haveInputs)
        return Pause::NoInputs;
    if (!f.sameWindow)
        return Pause::Resized;
    return Pause::None;
}

// A screen shows no more images than its refresh rate. When the frames of the game fill it alone, generated ones are
// never seen and only take time from the game; with vsync they would even push every second game frame out. So the game
// is measured without generated images first, and again whenever its own rate is hidden: with vsync the generator holds
// the game at a fraction of the refresh rate, which looks the same as a slow game.
class ScreenGate {
public:
    static constexpr double kFull = 0.97, kFree = 0.85; // of the refresh rate; apart, so that it does not flap
    static constexpr double kWindow = 1.0;              // seconds
    static constexpr double kGap = 0.25;                // a longer one is a menu or a loading screen

    // A new frame of the game world at `now` (seconds). True: generated images can be seen. `refreshHz` 0 = unknown.
    bool frame(double now, double refreshHz, bool vsync) {
        if (vsync != vsync_ || refreshHz != refreshHz_) {
            vsync_ = vsync;
            refreshHz_ = refreshHz;
            state_ = State::Measuring;
            frames_ = 0;
        }
        if (!(refreshHz > 0))
            return true;
        if (!frames_ || now - last_ > kGap || now < last_) {
            if (frames_ && vsync)
                state_ = State::Measuring;
            start_ = last_ = now;
            frames_ = 1;
            return state_ == State::Free;
        }
        last_ = now;
        ++frames_;
        if (now - start_ >= kWindow) {
            rate_ = (frames_ - 1) / (now - start_);
            if (rate_ >= kFull * refreshHz)
                state_ = State::Full;
            else if (state_ == State::Measuring || rate_ < kFree * refreshHz)
                state_ = State::Free;
            start_ = now;
            frames_ = 1;
        }
        return state_ == State::Free;
    }
    bool full() const { return state_ == State::Full; }
    double refreshHz() const { return refreshHz_; }

private:
    enum class State : uint32_t { Measuring, Free, Full };
    State state_ = State::Measuring;
    bool vsync_ = false;
    double refreshHz_ = 0, start_ = 0, last_ = 0, rate_ = 0;
    uint32_t frames_ = 0;
};

// The motion of a world leads to the world drawn before it. When that one was not the image shown last (the first frame
// after a pause, a dropped image), the generator must not blend across the gap.
constexpr bool needsReset(bool worldReset, uint64_t previousWorld, uint64_t presentedEpoch, bool wasGenerating) {
    return worldReset || !wasGenerating || !presentedEpoch || previousWorld != presentedEpoch;
}

// ---- sizes -------------------------------------------------------------------------------------------------------

struct Size {
    uint32_t width = 0, height = 0;
    friend constexpr bool operator==(const Size&, const Size&) = default;
};
// Depth and motion go to the generator no larger than the shown picture: the internal image is square (2560 x 2560 for
// a 3840 x 2160 window), and the generators refuse guides larger than the window.
constexpr Size guideSize(Size source, Size view) {
    return {std::max(1u, std::min(source.width, view.width)), std::max(1u, std::min(source.height, view.height))};
}

// ---- rings of shared images --------------------------------------------------------------------------------------

// Which images the D3D12 side may still read. An image handed over is free again once the fence has reached the value
// of its present. Every call is made with the renderer lock held.
template <uint32_t N>
class Ring {
public:
    static constexpr uint32_t kNone = ~0u;
    // A free image, the one handed over longest ago first; kNone when the D3D12 side still reads them all.
    // `keep` is never returned.
    uint32_t acquire(uint64_t completed, uint32_t keep = kNone) const {
        uint32_t best = kNone;
        for (uint32_t i = 0; i < N; ++i)
            if (i != keep && until_[i] <= completed && (best == kNone || until_[i] < until_[best]))
                best = i;
        return best;
    }
    void handOver(uint32_t index, uint64_t value) { until_[index] = value; }
    // The fence value at which the next image becomes free.
    uint64_t nextFree() const { return *std::min_element(until_.begin(), until_.end()); }
    void clear() { until_ = {}; }

private:
    std::array<uint64_t, N> until_{};
};

// ---- pacing -----------------------------------------------------------------------------------------------------

// FSR's swap chain shows an image when the average time between images has passed, less a safety margin. A game that
// gets faster is held at the old rate by this and comes free only by the margin (AMD: "stuck" at the low rate; with
// their 0.1 ms the game needed many seconds). So the margin grows while finished frames of the game wait for the
// presenter, and goes back to AMD's own, which is the more even one, when they do not.
class PacingMargin {
public:
    static constexpr float kNormalMs = 0.1f, kStepMs = 0.25f, kShare = 0.25f; // of the time between two shown images
    // `held`: this frame was finished, the GPU's part too, and had to wait for the image before it.
    float frame(bool held, float shownMs) {
        held_ += ((held ? 1.0f : 0.0f) - held_) * 0.2f; // about the last five frames
        const float much = std::clamp((held_ - 0.5f) * 2, 0.0f, 1.0f);
        const float steps = float(int(much * kShare * std::clamp(shownMs, 0.0f, 50.0f) / kStepMs + 0.5f));
        return kNormalMs + steps * kStepMs;
    }

private:
    float held_ = 0;
};

// ---- frame numbers ----------------------------------------------------------------------------------------------

// The number a presented image carries through Streamline. In the game's normal mode every image comes from a flip
// whose simulation and render steps were marked with a number (gsr/latency.h): the present belongs to the same one. An
// image that did not come from a new flip has no number of its own and gets no generated neighbours. Without marked
// flips
// (`drivenGame` false, the old fixed-rate mode) the presenter counts by itself and sets all markers.
struct FrameNumber {
    uint64_t value = 0;
    bool driven = false; // the game threads set the simulation and render markers of this number
    bool repeat = true;  // no new number: no markers, no generation
};
constexpr FrameNumber frameNumber(uint64_t last, uint64_t latched, bool drivenGame, bool paused) {
    if (drivenGame && latched > last)
        return {latched, true, false};
    if (drivenGame || paused)
        return {last, false, true};
    return {last + 1, false, false};
}

// ---- text -------------------------------------------------------------------------------------------------------

inline std::string runningText(Generator generator, uint32_t multiplier, uint32_t requested) {
    std::string text = std::string(generatorName(generator)) + " " + std::to_string(multiplier) + "x is on";
    if (requested > multiplier)
        text += (generator == Generator::Fsr ? " (AMD FSR makes no more than "
                                             : " (this graphics card allows no more than ") +
                std::to_string(multiplier) + "x)";
    return text;
}
inline std::string screenFullText(Generator generator, double refreshHz) {
    return std::string(generatorName(generator)) +
           " is paused: the game already makes as many frames as this screen can show (" +
           std::to_string(uint32_t(refreshHz + 0.5)) + " Hz)";
}
inline std::string unavailableText(const std::string& reason) {
    return "Frame generation is not available: " + (reason.empty() ? std::string("unknown reason") : reason);
}

} // namespace gsr::framegen
