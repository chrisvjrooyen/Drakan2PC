// The record of the last work given to the graphics card (src/work_trail.h).
#include "work_trail.h"

#include <cstdio>
#include <string>

namespace {
int g_failures = 0;
void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}
bool has(const std::string& text, const char* part) {
    return text.find(part) != std::string::npos;
}
} // namespace

int main() {
    using gsr::WorkTrail;
    using gsr::gpupass::Pass;
    using Shader = WorkTrail::Shader;
    {
        WorkTrail trail;
        expect(trail.lines().empty() && trail.frameAgeMs() == 0.0, "an unused trail is empty");
        trail.vertices(3); // before any draw: nothing to add to
        trail.beginFrame(7);
        for (int i = 0; i < 5; ++i) {
            trail.draw(Shader::General, true, false, 512, 448);
            trail.vertices(6);
        }
        trail.draw(Shader::General, true, true, 512, 448);
        trail.vertices(3);
        trail.pass(Pass::PresentBlit);
        const auto lines = trail.lines();
        expect(lines.size() == 3, "draws alike in a row share one line");
        if (lines.size() == 3) {
            std::printf("%s\n%s\n%s\n", lines[0].c_str(), lines[1].c_str(), lines[2].c_str());
            expect(has(lines[0], "frame 7 frame: general shader, blends in the shader, target 512x448, 5 draws, 30 "
                                 "vertices"),
                   "with their count and vertices");
            expect(has(lines[1], "reads a target") && has(lines[1], "1 draws, 3 vertices"), "another kind starts anew");
            expect(has(lines[2], "presentBlit") && !has(lines[2], "draws,"), "a pass is listed without counts");
        }
        expect(trail.frameAgeMs() >= 0.0, "the frame's age is known");
    }
    {
        WorkTrail trail;
        for (uint64_t f = 0; f < 10; ++f) {
            trail.beginFrame(f);
            trail.draw(Shader::Simple, false, false, 64, 64);
        }
        const auto lines = trail.lines();
        expect(lines.size() == 3 && has(lines.front(), "frame 7 ") && has(lines.back(), "frame 9 "),
               "the last three frames, oldest first; the same draw in a new frame is a new line");
    }
    {
        WorkTrail trail;
        trail.beginFrame(1);
        for (uint32_t i = 0; i < 1000; ++i)
            trail.draw(Shader::Snow, false, false, i + 1, 1);
        const auto lines = trail.lines();
        expect(lines.size() == WorkTrail::kEntries && has(lines.back(), "1000x1") && has(lines.front(), "905x1"),
               "a long frame keeps its newest entries");
    }
    std::printf("%s\n", g_failures ? "work trail: FAILED" : "work trail: ok");
    return g_failures ? 1 : 0;
}
