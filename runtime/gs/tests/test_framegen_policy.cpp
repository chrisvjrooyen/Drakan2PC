// Frame generation decisions (src/framegen_policy.h): settings text, generator choice, pauses, resets, sizes, rings.
#include "framegen_policy.h"

#include <cstdio>
#include <cstdlib>

using namespace gsr::framegen;

static int failures = 0;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) {                                                                                                    \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x);                                                 \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

static Support yes(uint32_t max) {
    return {true, true, max, {}};
}
static Support no(const char* why) {
    return {true, false, 2, why};
}

static void names() {
    CHECK(multiplierFromName("off") == 1 && multiplierFromName("2x") == 2 && multiplierFromName("4x") == 4);
    CHECK(multiplierFromName("5x") == 1 && multiplierFromName("") == 1);
    CHECK(generatorFromName("dlss") == Generator::Dlss && generatorFromName("fsr") == Generator::Fsr);
    CHECK(generatorFromName("other") == Generator::Auto);
    CHECK(reflexFromName("boost") == Reflex::Boost && reflexFromName("x") == Reflex::Off);
    CHECK(sanitized({9, Generator(7), Reflex(9)}) == (Request{4, Generator::Auto, Reflex::Off}));
    CHECK(sanitized({0, Generator::Fsr, Reflex::On}) == (Request{1, Generator::Fsr, Reflex::On}));
}

static void choices() {
    const Support unknown;
    const DlssTerms vsync = dlssTerms(true, false), noVsync = dlssTerms(false, false), test = dlssTerms(false, true);
    CHECK(!choose({}, yes(4), yes(2), vsync).ok && !choose({}, unknown, unknown, vsync).pending);
    for (const DlssTerms& terms : {vsync, noVsync, test}) {
        // auto: FSR whatever the card can do, and DLSS is not even asked
        for (const Support& dlss : {yes(6), no("a"), unknown}) {
            auto c = choose({4, Generator::Auto}, dlss, yes(2), terms);
            CHECK(c.ok && c.generator == Generator::Fsr && c.multiplier == 2);
            c = choose({2, Generator::Auto}, dlss, unknown, terms);
            CHECK(!c.ok && c.pending);
            c = choose({2, Generator::Auto}, dlss, no("b"), terms);
            CHECK(!c.ok && !c.pending && c.reason == "b");
            c = choose({2, Generator::Fsr}, dlss, yes(2), terms);
            CHECK(c.ok && c.generator == Generator::Fsr);
        }
    }
    // auto in a build without AMD's files: DLSS on its own terms, and AMD's reason when neither is there
    const Support fsrMissing{true, false, 2, "no FSR", false}, dlssMissing{true, false, 2, "no DLSS", false};
    auto only = choose({4, Generator::Auto}, yes(4), fsrMissing, vsync);
    CHECK(only.ok && only.generator == Generator::Dlss && only.multiplier == 2);
    CHECK(choose({2, Generator::Auto}, unknown, fsrMissing, vsync).pending);
    CHECK(choose({2, Generator::Auto}, yes(4), fsrMissing, noVsync).reason == noVsync.barrier);
    CHECK(choose({2, Generator::Auto}, no("a"), fsrMissing, vsync).reason == "a");
    CHECK(choose({2, Generator::Auto}, dlssMissing, fsrMissing, vsync).reason == "no FSR");
    CHECK(choose({2, Generator::Fsr}, yes(4), fsrMissing, vsync).reason == "no FSR"); // by name: never replaced
    CHECK(choose({2, Generator::Dlss}, dlssMissing, yes(2), vsync).reason == "no DLSS");
    for (const Generator generator : {Generator::Auto, Generator::Fsr, Generator::Dlss}) {
        CHECK(wantsDlss({2, generator}, yes(4), yes(2)) == (generator == Generator::Dlss));
        CHECK(wantsDlss({2, generator}, yes(4), fsrMissing) == (generator != Generator::Fsr));
    }
    // DLSS by name: 2x with vsync, where its images were seen on the screen; never replaced by FSR
    auto c = choose({4, Generator::Dlss}, yes(6), yes(2), vsync);
    CHECK(c.ok && c.generator == Generator::Dlss && c.multiplier == 2);
    c = choose({2, Generator::Dlss}, unknown, yes(2), vsync);
    CHECK(!c.ok && c.pending);
    c = choose({2, Generator::Dlss}, no("a"), yes(2), vsync);
    CHECK(!c.ok && !c.pending && c.reason == "a");
    for (const Support& dlss : {yes(6), no("a"), unknown}) {
        c = choose({2, Generator::Dlss}, dlss, yes(2), noVsync);
        CHECK(!c.ok && !c.pending && !c.reason.empty() && c.reason == noVsync.barrier);
    }
    c = choose({4, Generator::Dlss}, yes(6), yes(2), test);
    CHECK(c.ok && c.multiplier == 4);
    c = choose({4, Generator::Dlss}, yes(2), yes(2), test);
    CHECK(c.ok && c.multiplier == 2);
    CHECK(runningText(Generator::Fsr, 2, 4).find("no more than 2x here") != std::string::npos);
    CHECK(runningText(Generator::Dlss, 2, 2).find("no more") == std::string::npos);
}

static void pauses() {
    PresentFacts f{true, false, 12, 11, true, true};
    CHECK(pauseFor(f) == Pause::None);
    auto with = [&](auto change) {
        PresentFacts g = f;
        change(g);
        return pauseFor(g);
    };
    CHECK(with([](auto& g) { g.gameWorld = false; }) == Pause::NoWorld);
    CHECK(with([](auto& g) { g.worldEpoch = 0; }) == Pause::NoWorld);
    CHECK(with([](auto& g) { g.frozenWorld = true; }) == Pause::FrozenWorld);
    CHECK(with([](auto& g) { g.presentedEpoch = 12; }) == Pause::Repeat);
    CHECK(with([](auto& g) { g.haveInputs = false; }) == Pause::NoInputs);
    CHECK(with([](auto& g) { g.screenFull = true, g.haveInputs = false; }) == Pause::ScreenFull);
    CHECK(with([](auto& g) { g.sameWindow = false; }) == Pause::Resized);
    // resets: a cut, the first generated frame, and a gap between the shown worlds
    CHECK(!needsReset(false, 11, 11, true));
    CHECK(needsReset(true, 11, 11, true));
    CHECK(needsReset(false, 11, 11, false));
    CHECK(needsReset(false, 11, 10, true));
    CHECK(needsReset(false, 0, 0, true));
}

// Feeds `seconds` of frames at a steady rate and returns what the gate said last.
static bool play(ScreenGate& gate, double& now, double seconds, double rate, double refresh, bool vsync = false) {
    bool visible = false;
    for (const double end = now + seconds; now < end;)
        visible = gate.frame(now += 1.0 / rate, refresh, vsync);
    return visible;
}
static void screens() {
    double now = 100;
    ScreenGate fast; // 200 frames per second on a 60 Hz screen: never, not even at the start
    CHECK(!play(fast, now, 0.5, 200, 60) && !fast.full());
    CHECK(!play(fast, now, 3, 200, 60) && fast.full());
    ScreenGate slow; // 40 on 60 Hz: after the first second
    CHECK(!play(slow, now, 0.5, 40, 60));
    CHECK(play(slow, now, 2, 40, 60));
    ScreenGate both; // the cost of generation (62 alone, 52 with it) and small changes do not make it flap
    CHECK(!play(both, now, 3, 62, 60) && !play(both, now, 5, 54, 60));
    CHECK(play(both, now, 3, 48, 60) && play(both, now, 5, 57, 60));
    CHECK(!play(both, now, 3, 60, 60));
    ScreenGate wide; // the same 100 frames per second have room on a 144 Hz screen and none on a 60 Hz one
    CHECK(play(wide, now, 3, 100, 144) && !play(wide, now, 3, 100, 60));
    ScreenGate locked; // vsync: 2x would hold a fast game at 30; it is measured alone again after each menu
    CHECK(!play(locked, now, 3, 60, 60, true) && locked.full());
    ScreenGate held;
    CHECK(play(held, now, 3, 45, 60, true) && play(held, now, 3, 30, 60, true));
    now += 2; // a menu
    CHECK(!play(held, now, 0.5, 60, 60, true) && !play(held, now, 3, 60, 60, true) && held.full());
    ScreenGate unknown;
    CHECK(play(unknown, now, 0.1, 500, 0));
    CHECK(screenFullText(Generator::Dlss, 59.94).find("(60 Hz)") != std::string::npos);
}

static void sizes() {
    CHECK((guideSize({2560, 2560}, {3840, 2160}) == Size{2560, 2160}));
    CHECK((guideSize({1280, 720}, {3840, 2160}) == Size{1280, 720}));
    CHECK((guideSize({0, 0}, {0, 0}) == Size{1, 1}));
}

static void rings() {
    using Three = Ring<3>;
    Three ring;
    CHECK(ring.acquire(0) == 0);
    ring.handOver(0, 1);
    CHECK(ring.acquire(0) == 1);
    ring.handOver(1, 2);
    ring.handOver(2, 3);
    CHECK(ring.acquire(0) == Three::kNone);
    CHECK(ring.nextFree() == 1);
    CHECK(ring.acquire(1) == 0);
    CHECK(ring.acquire(3) == 0);    // the oldest first
    CHECK(ring.acquire(3, 0) == 1); // but never the kept one
    CHECK(ring.acquire(1, 0) == Three::kNone);
    ring.clear();
    CHECK(ring.acquire(0) == 0 && ring.nextFree() == 0);
}

static void pacing() {
    PacingMargin p;
    CHECK(p.frame(false, 16.7f) == PacingMargin::kNormalMs);
    CHECK(p.frame(true, 16.7f) == PacingMargin::kNormalMs); // one late frame changes nothing
    float m = 0;
    for (int i = 0; i < 30; ++i)
        m = p.frame(true, 16.7f);
    CHECK(m > 0.2f * 16.7f && m < 0.3f * 16.7f); // held for good: a quarter less every time
    for (int i = 0; i < 10; ++i)
        m = p.frame(false, 16.7f);
    CHECK(m == PacingMargin::kNormalMs); // and back to the even one
    for (int i = 0; i < 40; ++i)
        CHECK(p.frame(i % 2 == 0, 16.7f) < 1.5f); // now and then: hardly
}

static void numbers() {
    auto n = frameNumber(5, 6, true, false);
    CHECK(n.value == 6 && n.driven && !n.repeat);
    n = frameNumber(5, 9, true, true); // images left out: the number follows the game, in menus too
    CHECK(n.value == 9 && n.driven && !n.repeat);
    n = frameNumber(6, 6, true, false); // the same flip again
    CHECK(n.value == 6 && n.repeat && !n.driven);
    n = frameNumber(9, 4, true, false); // never backwards
    CHECK(n.value == 9 && n.repeat);
    n = frameNumber(5, 0, false, false); // fixed-rate mode: the presenter counts
    CHECK(n.value == 6 && !n.driven && !n.repeat);
    n = frameNumber(5, 0, false, true);
    CHECK(n.value == 5 && n.repeat);
}

static void text() {
    CHECK(runningText(Generator::Dlss, 2, 2) == "DLSS Frame Generation 2x is on");
    CHECK(runningText(Generator::Fsr, 2, 4).find("no more than 2x") != std::string::npos);
    CHECK(unavailableText("x") == "Frame generation is not available: x");
    CHECK(!unavailableText({}).empty());
    for (uint32_t i = 0; i <= uint32_t(Pause::Resized); ++i)
        CHECK(pauseName(Pause(i))[0] != '?');
}

int main() {
    names();
    choices();
    pauses();
    screens();
    sizes();
    rings();
    pacing();
    numbers();
    text();
    if (failures)
        return EXIT_FAILURE;
    std::puts("framegen policy: ok");
    return EXIT_SUCCESS;
}
