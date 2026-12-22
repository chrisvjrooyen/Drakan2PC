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
    CHECK(!choose({}, yes(4), yes(2)).ok && !choose({}, unknown, unknown).pending);
    // auto: DLSS first, FSR where it cannot run, and nothing decided before DLSS was asked
    auto c = choose({4, Generator::Auto}, yes(6), yes(2));
    CHECK(c.ok && c.generator == Generator::Dlss && c.multiplier == 4);
    c = choose({4, Generator::Auto}, yes(2), yes(2));
    CHECK(c.ok && c.generator == Generator::Dlss && c.multiplier == 2);
    c = choose({3, Generator::Auto}, no("no RTX 40 or 50"), yes(2));
    CHECK(c.ok && c.generator == Generator::Fsr && c.multiplier == 2);
    c = choose({2, Generator::Auto}, unknown, yes(2));
    CHECK(!c.ok && c.pending);
    c = choose({2, Generator::Auto}, no("a"), unknown);
    CHECK(!c.ok && c.pending);
    c = choose({2, Generator::Auto}, no("a"), no("b"));
    CHECK(!c.ok && !c.pending && c.reason == "a; b");
    // a named generator is never replaced
    c = choose({2, Generator::Dlss}, no("a"), yes(2));
    CHECK(!c.ok && !c.pending && c.reason == "a");
    c = choose({2, Generator::Fsr}, yes(4), no("b"));
    CHECK(!c.ok && c.reason == "b");
    c = choose({2, Generator::Fsr}, unknown, yes(2));
    CHECK(c.ok && c.generator == Generator::Fsr);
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
    CHECK(with([](auto& g) { g.sameWindow = false; }) == Pause::Resized);
    // resets: a cut, the first generated frame, and a gap between the shown worlds
    CHECK(!needsReset(false, 11, 11, true));
    CHECK(needsReset(true, 11, 11, true));
    CHECK(needsReset(false, 11, 11, false));
    CHECK(needsReset(false, 11, 10, true));
    CHECK(needsReset(false, 0, 0, true));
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
    sizes();
    rings();
    numbers();
    text();
    if (failures)
        return EXIT_FAILURE;
    std::puts("framegen policy: ok");
    return EXIT_SUCCESS;
}
