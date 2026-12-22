// drakan_server (shipped as DrakanServerConsole.exe / DrakanServer) and drakan_server_window (DrakanServer.exe,
// Windows): the dedicated match server for co-op and deathmatch. No game, no ISO: it only tracks match state and relays
// the players' worlds (see docs/reference/netcode.md "Dedicated server"). Settings come from server.ini, then the
// command line. Both programs are this file; the window one is built for the Windows GUI subsystem
// (DRAKAN_SERVER_GUI_SUBSYSTEM), so Explorer starts it without a console. Three ways to run it, one command layer
// (ServerHost):
//   window    DrakanServer.exe default: settings, players, match controls and a console in one window
//   console   a terminal that reads the console commands (DrakanServerConsole.exe and Linux default; --console)
//   headless  no window and no prompt (--headless): services and scheduled tasks; stdin commands still work when there
//             is one, and `command-file` takes commands from a file
#include "ServerHost.h"
#include "ServerSetup.h"
#include "ServerWindow.h"

#include "common/Path.h"
#include "net/ServerConfig.h"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {

using drakan::server::ServerHost;

std::atomic<ServerHost*> g_host{nullptr};
std::atomic<bool> g_finished{false}; // the players were told (the console close handler waits for it)

void onSignal(int) {
    if (ServerHost* h = g_host.load())
        h->requestQuit();
}

#ifdef _WIN32
// Closing the console window, logging off or shutting down: Windows ends the process when this returns, so ask the
// loop to stop and give it a moment to tell the players.
BOOL WINAPI onConsoleEvent(DWORD type) {
    if (ServerHost* h = g_host.load())
        h->requestQuit();
    if (type == CTRL_CLOSE_EVENT || type == CTRL_LOGOFF_EVENT || type == CTRL_SHUTDOWN_EVENT) {
        for (int i = 0; i < 40 && !g_finished; ++i)
            Sleep(50);
    }
    return TRUE;
}

#ifdef DRAKAN_SERVER_GUI_SUBSYSTEM
// The window program has no console of its own. For --console, --headless or --help from a terminal it borrows the
// terminal it was started from (or opens one for --console), and points the C streams at it; a stream that already
// goes to a pipe or a file (a script, a scheduled task) is left alone. Note the terminal does not wait for a window
// program: DrakanServerConsole.exe is the one to type commands into.
bool handleIsUsable(DWORD which) {
    const HANDLE h = GetStdHandle(which);
    return h != nullptr && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
}

void useParentConsole(bool openIfNone) {
    const bool haveIn = handleIsUsable(STD_INPUT_HANDLE), haveOut = handleIsUsable(STD_OUTPUT_HANDLE),
               haveErr = handleIsUsable(STD_ERROR_HANDLE);
    if (!AttachConsole(ATTACH_PARENT_PROCESS) && !(openIfNone && AllocConsole()))
        return;
    std::FILE* f = nullptr;
    if (!haveOut)
        freopen_s(&f, "CONOUT$", "w", stdout);
    if (!haveErr)
        freopen_s(&f, "CONOUT$", "w", stderr);
    if (!haveIn)
        freopen_s(&f, "CONIN$", "r", stdin);
    std::ios::sync_with_stdio(true);
    std::cin.clear();
    std::cout.clear();
    std::cerr.clear();
}
#endif

// The console was made for this process alone (started from Explorer, not from a terminal).
bool ownsConsole() {
    DWORD ids[4];
    return GetConsoleWindow() != nullptr && GetConsoleProcessList(ids, 4) <= 1;
}

#endif

// A person types into stdin (not a pipe or a file): only then can the console ask the setup's questions.
bool stdinIsTerminal() {
#ifdef _WIN32
    return _isatty(_fileno(stdin)) != 0;
#else
    return isatty(fileno(stdin)) != 0;
#endif
}

void usage() {
    std::puts(
        "usage: DrakanServer [--window | --console | --headless] [options]\n"
        "Settings are read from server.ini (next to the server, or in the current folder) and then from these\n"
        "options; every option is also a server.ini key without the dashes (port = 47800).\n"
        "How it runs:\n"
        "  --window          the server window: settings, players, match controls and a console (Windows; the\n"
        "                    default when started from Explorer or a terminal)\n"
        "  --console         the text console in this terminal (the default on Linux and with piped input)\n"
        "  --headless        no window and no prompt, for services and scheduled tasks; commands still come from\n"
        "                    piped input and from the command-file setting\n"
        "  --setup           run the first-time setup again (game folder, disc, mod and map packs) before\n"
        "                    the server starts; it also runs while server.ini has setup-done = no\n"
        "Settings:\n"
        "  --config FILE     read this settings file instead of server.ini\n"
        "  --no-config       read no settings file\n"
        "  --port N          UDP port (default 47800; LAN discovery probes 47800..47809)\n"
        "  --bind ADDR       listen on this IPv4 address only (default every interface)\n"
        "  --name TEXT       server name shown in server lists\n"
        "  --password TEXT   require this password to join\n"
        "  --max-players N   1..16 (default 8)\n"
        "  --mode dm|tdm|coop deathmatch, team deathmatch or co-op campaign (default dm)\n"
        "  --teams N         2, 3 or 4 teams in standard team deathmatch (default 2)\n"
        "  --level NAME      co-op: the campaign level to start from (1A, Surdana or \"Level 1A - Surdana\"; default\n"
        "                    the first level). Deathmatch: a multiplayer map name or id (default the first map\n"
        "                    that fits the mode); it gives the spawn points and pickups\n"
        "  --maps PATH       mp_maps.ini or a ZIP/folder pack containing maps/*.ini (repeatable)\n"
        "  --arena-group ID  all (default), air (Dragon's Duel), ground or master (Dragon Master)\n"
        "  --game-mode ID    custom game mode ([mode <id>] of the built-in list or --maps files): scoring,\n"
        "                    teams, friendly fire, capture / hold objectives; also sets the limits it names\n"
        "  --frag-limit N    kills to win, 0 = none (default 20)\n"
        "  --time-limit SEC  match length, 0 = none (default 600)\n"
        "  --damage-scale F  multiplier on accepted hit damage (default 3)\n"
        "  --respawn-ms N    respawn delay after a death, 500..60000 (default 3000)\n"
        "  --max-hit-range F melee reach check between the two players, game units (default 900)\n"
        "  --ready-start yes|no  start the match once every player pressed Ready (default yes)\n"
        "  --auto-start N    start the match once N players joined (default 2, 0 = never)\n"
        "  --lobby-countdown SEC  countdown of --auto-start (default 5)\n"
        "  --start-countdown SEC  countdown before a started match loads (default 5)\n"
        "  --results-sec SEC how long the results stay up before the lobby returns (default 15)\n"
        "  --host-kick       the longest connected player may kick others and choose on the results screen\n"
        "  --log FILE        also append everything the server log shows to FILE\n"
        "  --status-sec N    print the player table every N seconds (default 0 = off)\n"
        "  --command-file FILE  run console commands written to FILE (for a server without a console)\n"
        "  --tick-rate HZ    server ticks per second (default 30)\n"
        "  --profile-hash H  require this disc: pal, usa or a profile hash in hex (default any)\n"
        "  --theme retro|pages  window style (Order of the Flame or the Drakan PC site, default retro)\n"
        "  --game-folder DIR the Drakan PC game folder setup reads (disc image, mods folder, map pack)\n"
        "  --iso FILE        the disc image setup reads the disc profile from (only SYSTEM.CNF)\n"
        "  --setup-done yes|no  no = run the first-time setup before the server starts\n"
        "  --mods LIST       mod pack names shown in server lists (comma separated)\n"
        "  --campaign ID     co-op: a campaign pack's id (default the disc's campaign)\n"
        "  --map-rotation LIST  the maps that may be played, in order (comma separated)\n"
        "  --friendly-fire yes|no  team mates can hurt each other (team deathmatch)\n"
        "  --allowed-characters LIST  co-op characters players may pick (default all)\n"
        "  --required-mods LIST  mod pack ids every player must have\n"
        "  --mods-folder DIR the mod packs folder (default mods)\n"
        "  --keep-running yes|no  keep the match running without players, start the next one on its own\n"
        "  --start-empty yes|no   start the first match at server start, with nobody connected\n"
        "  --server-saves yes|no  keep the co-op world owner's saves (default yes)\n"
        "  --saves-folder DIR where the co-op saves are kept (default saves)\n"
        "  --saves-max N     saves kept per campaign (default 50)\n"
        "  --help            this text\n"
        "Console commands (type `help` in the console, or `help <command>`): status, players, kick, say, start,\n"
        "end, nextmap, rematch, lobby, restart, mode, level, levels, maps, modes, rotation, characters, mods,\n"
        "campaigns, saves, set, get, save, load, server, quit. README.txt describes every command and setting.");
}

std::filesystem::path defaultConfigPath(const char* argv0) {
    std::error_code ec;
    if (std::filesystem::is_regular_file("server.ini", ec))
        return "server.ini";
    if (argv0 && *argv0) {
        const std::filesystem::path beside = std::filesystem::path(argv0).parent_path() / "server.ini";
        if (std::filesystem::is_regular_file(beside, ec))
            return beside;
    }
    return {};
}

enum class Ui { Default, Window, Console, Headless };

} // namespace

int main(int argc, char** argv) {
    using namespace drakan::server;
#ifdef DRAKAN_SERVER_GUI_SUBSYSTEM
    {
        bool console = false, other = false;
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            console |= a == "--console";
            other = true;
        }
        if (other)
            useParentConsole(console); // --help, errors and the log reach the terminal it was started from
    }
#endif

    std::vector<std::pair<std::string, std::string>> cli;
    std::string configPath;
    bool noConfig = false, forceSetup = false;
    Ui ui = Ui::Default;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--help" || a == "-h" || a == "/?") {
            usage();
            return 0;
        }
        if (a == "--window" || a == "--gui") {
            ui = Ui::Window;
            continue;
        }
        if (a == "--console") {
            ui = Ui::Console;
            continue;
        }
        if (a == "--headless") {
            ui = Ui::Headless;
            continue;
        }
        if (a == "--setup") {
            forceSetup = true;
            continue;
        }
        if (a.size() < 3 || a.compare(0, 2, "--") != 0) {
            std::fprintf(stderr, "unexpected argument '%s' (options start with --; --help lists them)\n", a.c_str());
            return 2;
        }
        const std::string key = a.substr(2);
        if (key == "no-config") {
            noConfig = true;
            continue;
        }
        if (drakan::net::serverSettingIsSwitch(key)) {
            cli.emplace_back(key, "yes");
            continue;
        }
        if (i + 1 >= argc) {
            std::fprintf(stderr, "missing value for %s\n", a.c_str());
            return 2;
        }
        if (key == "config")
            configPath = argv[++i];
        else
            cli.emplace_back(key, argv[++i]);
    }

#ifdef DRAKAN_SERVER_GUI_SUBSYSTEM
    if (ui == Ui::Default)
        ui = Ui::Window; // DrakanServer.exe: the window, also when started from a terminal or a shortcut
#else
    if (ui == Ui::Default) // DrakanServerConsole.exe and Linux: the console; --window opens the window
        ui = Ui::Console;
#endif
    if (ui == Ui::Window && !serverWindowAvailable()) {
        std::fprintf(stderr, "the server window is in the Windows build only; use --console or --headless\n");
        return 2;
    }

    // Never destroyed: the detached stdin reader below may still use it while the process exits.
    ServerHost& host = *new ServerHost;
    bool echo = true;
#ifdef _WIN32
    // Started from Explorer: the console Windows made for us would sit behind the window (or show for a service), so
    // close it. Started from a terminal, the terminal keeps showing the log.
    if ((ui == Ui::Window || ui == Ui::Headless) && ownsConsole()) {
        FreeConsole();
        echo = false;
    }
#endif
    host.setEchoToStdout(echo);

    // Settings file, then the command line.
    bool settingsOk = true;
    if (!noConfig) {
        const std::filesystem::path path =
            configPath.empty() ? defaultConfigPath(argc > 0 ? argv[0] : nullptr) : std::filesystem::path(configPath);
        if (!path.empty()) {
            std::vector<std::string> errors;
            if (!host.loadSettingsFile(drakan::common::utf8FromPath(path), errors)) {
                for (const std::string& e : errors)
                    host.log(LogLine::Error, e);
                if (ui != Ui::Window)
                    return 2;
                settingsOk = false;
                host.setConfigPath(drakan::common::utf8FromPath(path));
            } else {
                host.log(LogLine::Info, "drakan_server: settings from " + drakan::common::utf8FromPath(path));
            }
        } else if (ui == Ui::Window || ui == Ui::Console) {
            // Save (and the setup) writes a server.ini next to the server.
            const std::filesystem::path beside =
                argc > 0 ? std::filesystem::path(argv[0]).parent_path() / "server.ini" : "server.ini";
            host.setConfigPath(drakan::common::utf8FromPath(beside));
        }
    }
    if (!cli.empty()) {
        std::string error;
        if (!host.settings().applyCommandLine(cli, error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            usage();
            return 2;
        }
        host.settingsChanged();
    }

    g_host = &host;
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
#ifdef SIGBREAK
    std::signal(SIGBREAK, onSignal);
#endif
#ifdef _WIN32
    SetConsoleCtrlHandler(onConsoleEvent, TRUE);
#endif

    // First-time setup (setup-done = no, or --setup): the window shows its setup page and the console asks its
    // questions; the server starts only once it is done. Not with --no-config (scripts, tests) or without a person at
    // the console (piped input, --headless: a service starts as configured).
    const bool wantSetup = !noConfig && (forceSetup || setupNeeded(host.settings()));
    if (wantSetup && ui == Ui::Console && stdinIsTerminal()) {
        if (!runConsoleSetup(host.settings(), std::cin, std::cout)) {
            std::puts("\nSetup was not finished; nothing was saved and the server did not start.");
            return 0;
        }
        host.settingsChanged();
        host.execute("save");
    } else if (wantSetup && ui != Ui::Window) {
        host.log(LogLine::Info, "drakan_server: setup was never run (setup-done = no); starting with the settings as "
                                "they are. Run DrakanServer --setup in a terminal or the window to choose the game "
                                "folder, disc and packs.");
    }

    if (ui == Ui::Window) {
        if (wantSetup)
            host.log(LogLine::Info, "first-time setup: choose the game folder, disc and packs, then Finish");
        else if (settingsOk)
            host.startServer();
        else
            host.log(LogLine::Error, "fix the settings and press Start");
        const int code = runServerWindow(host, wantSetup);
        g_finished = true;
        return code;
    }

    host.setPublishSnapshot(false);
    if (!host.startServer())
        return host.exitCode();

    // Console lines from stdin, run on the server thread (post()). The reader is detached and may still sit in
    // getline() when main returns; it only touches the host through post(), and the host outlives it only until exit.
    if (ui == Ui::Console)
        host.log(LogLine::Info, "drakan_server: type `help` for the console commands, `quit` or Ctrl+C to stop");
    std::thread([&host] {
        std::string line;
        while (!host.quitRequested() && std::getline(std::cin, line)) {
            // A console fed from Windows (a pipe, some SSH clients) ends lines with CR LF; the Linux build keeps the
            // CR.
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
                line.pop_back();
            host.post(line);
        }
    }).detach();

    host.run();
    g_finished = true;
    g_host = nullptr;
    return 0;
}
