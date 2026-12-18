// controller_probe [seconds]: prints the controller the game would use, its icons and every change it sends. Works
// without a window, so it also answers "does Windows see my pad at all". Not run in CI.
#include "input/ControllerIcons.h"
#include "input/HostInput.h"
#include "input/IniSchema.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>

int main(int argc, char** argv) {
    using namespace drakan_input;
    const int seconds = argc > 1 ? std::atoi(argv[1]) : 10;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    GamepadState last = pollHostGamepad(0.15f, false, 3000);
    const ControllerInfo info = activeController();
    if (!info.connected)
        std::printf("no controller in use yet (an unknown one counts after its first button press)\n");
    else {
        std::printf("using %s (%04x:%04x), icons:", info.name.c_str(), info.vendor, info.product);
        for (const PadIcon& icon : *padIconsFor("auto"))
            std::printf(" %s", icon.name.c_str());
        std::printf("\n");
    }
    const ULONGLONG end = GetTickCount64() + static_cast<ULONGLONG>(seconds) * 1000;
    while (GetTickCount64() < end) {
        const GamepadState g = pollHostGamepad(0.15f);
        if (g.connected != last.connected || g.buttons != last.buttons || std::fabs(g.lx - last.lx) > 0.1f ||
            std::fabs(g.ly - last.ly) > 0.1f || std::fabs(g.rx - last.rx) > 0.1f || std::fabs(g.ry - last.ry) > 0.1f) {
            std::printf("%s  left %+.2f %+.2f  right %+.2f %+.2f  %s\n", g.connected ? "connected" : "no pad", g.lx,
                        g.ly, g.rx, g.ry, padComboToText(g.buttons).c_str());
            last = g;
        }
        Sleep(8);
    }
    return 0;
}
