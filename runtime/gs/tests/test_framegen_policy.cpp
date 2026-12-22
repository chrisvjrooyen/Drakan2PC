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
    CHECK(!choose({}, yes(4), yes(2), {}).ok && !choose({}, unknown, unknown, {}).pending);
    // auto: DLSS first, FSR where it cannot run, and nothing decided before DLSS was asked
    auto c = choose({4, Generator::Auto}, yes(6), yes(2), {});
    CHECK(c.ok && c.generator == Generator::Dlss && c.multiplier == 4);
    c = choose({4, Generator::Auto}, yes(2), yes(2), {});
    CHECK(c.ok && c.generator == Generator::Dlss && c.multiplier == 2);
    c = choose({3, Generator::Auto}, no("no RTX 40 or 50"), yes(2), {});
    CHECK(c.ok && c.generator == Generator::Fsr && c.multiplier == 2);
    c = choose({2, Generator::Auto}, unknown, yes(2), {});
    CHECK(!c.ok && c.pending);
    c = choose({2, Generator::Auto}, no("a"), unknown, {});
    CHECK(!c.ok && c.pending);
    c = choose({2, Generator::Auto}, no("a"), no("b"), {});
    CHECK(!c.ok && !c.pending && c.reason == "a; b");
    // a named generator is never replaced
    c = choose({2, Generator::Dlss}, no("a"), yes(2), {});
    CHECK(!c.ok && !c.pending && c.reason == "a");
    c = choose({2, Generator::Fsr}, yes(4), no("b"), {});
    CHECK(!c.ok && c.reason == "b");
    c = choose({2, Generator::Fsr}, unknown, yes(2), {});
    CHECK(c.ok && c.generator == Generator::Fsr);
}

// DLSS only where its images were seen on the screen, whatever the card can do.
static void dlssUse() {
    const Support unknown;
    CHECK(!dlssOffered(DlssUse::Never) && dlssOffered(DlssUse::WithVsync) && dlssOffered(DlssUse::Always));
    CHECK(dlssBarrier(DlssUse::WithVsync, true).empty() && dlssBarrier(DlssUse::Always, false).empty());
    CHECK(kDlssUse != DlssUse::Always);
    const std::string barriers[] = {dlssBarrier(DlssUse::Never, false), dlssBarrier(DlssUse::Never, true),
                                    dlssBarrier(DlssUse::WithVsync, false), dlssBarrier(kDlssUse, false)};
    for (const std::string& why : barriers) {
        CHECK(!why.empty());
        auto c = choose({4, Generator::Auto}, yes(6), yes(2), why);
        CHECK(c.ok && c.generator == Generator::Fsr && c.multiplier == 2);
        c = choose({2, Generator::Auto}, unknown, yes(2), why); // DLSS is not even asked
        CHECK(c.ok && c.generator == Generator::Fsr);
        c = choose({2, Generator::Auto}, unknown, unknown, why);
        CHECK(!c.ok && c.pending);
        c = choose({2, Generator::Auto}, no("a"), no("b"), why);
        CHECK(!c.ok && !c.pending && c.reason == "b");
        c = choose({2, Generator::Dlss}, yes(6), yes(2), why);
        CHECK(!c.ok && !c.pending && c.reason == why);
        c = choose({2, Generator::Fsr}, unknown, yes(2), why);
        CHECK(c.ok && c.generator == Generator::Fsr);
    }
    CHECK(runningText(Generator::Fsr, 2, 4).find("AMD FSR makes no more than 2x") != std::string::npos);
    CHECK(runningText(Generator::Dlss, 2, 4).find("this graphics card") != std::string::npos);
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
    dlssUse();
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
