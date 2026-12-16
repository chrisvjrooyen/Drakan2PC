// drakan_server (shipped as DrakanServer.exe): headless dedicated match server for co-op and deathmatch. Runs
// MatchServer over UdpTransport at a fixed tick. No game, no ISO: it only tracks match state and relays the players'
// worlds (see docs/reference/netcode.md "Dedicated server"). Settings come from server.ini, then the command line.
#include "net/MatchServer.h"
#include "net/ServerConfig.h"
#include "net/UdpTransport.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace {

std::atomic<bool> g_stop{false};
std::atomic<bool> g_finished{false}; // main has said goodbye to the players (the console close handler waits for it)

void onSignal(int) {
    g_stop = true;
}

#ifdef _WIN32
// Closing the console window, logging off or shutting down: Windows ends the process when this returns, so ask the
// loop to stop and give it a moment to tell the players.
BOOL WINAPI onConsoleEvent(DWORD type) {
    g_stop = true;
    if (type == CTRL_CLOSE_EVENT || type == CTRL_LOGOFF_EVENT || type == CTRL_SHUTDOWN_EVENT) {
        for (int i = 0; i < 40 && !g_finished; ++i)
            Sleep(50);
    }
    return TRUE;
}
#endif

// Console output, copied to the --log file when there is one.
FILE* g_logFile = nullptr;

void out(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    std::fputs(buf, stdout);
    std::fflush(stdout);
    if (g_logFile) {
        std::fputs(buf, g_logFile);
        std::fflush(g_logFile);
    }
}

void err(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    std::fputs(buf, stderr);
    std::fflush(stderr);
    if (g_logFile) {
        std::fputs(buf, g_logFile);
        std::fflush(g_logFile);
    }
}

void usage() {
    std::puts(
        "usage: DrakanServer [options]\n"
        "Settings are read from server.ini (next to the server, or in the current folder) and then from these\n"
        "options; every option is also a server.ini key without the dashes (port = 47800).\n"
        "  --config FILE     read this settings file instead of server.ini\n"
        "  --no-config       read no settings file\n"
        "  --port N          UDP port (default 47800; LAN discovery probes 47800..47809)\n"
        "  --bind ADDR       listen on this IPv4 address only (default every interface)\n"
        "  --name TEXT       server name shown in server lists\n"
        "  --password TEXT   require this password to join\n"
        "  --max-players N   1..16 (default 8)\n"
        "  --mode dm|tdm|coop deathmatch, team deathmatch or co-op campaign (default dm)\n"
        "  --level NAME      co-op: the campaign level to start from (1A, Surdana or \"Level 1A - Surdana\"; default\n"
        "                    the first level). Deathmatch: a multiplayer map name or id (default the first map\n"
        "                    that fits the mode); it gives the spawn points and pickups\n"
        "  --maps FILE       extra multiplayer map and mode definitions (the mp_maps.ini format); repeatable\n"
        "  --frag-limit N    kills to win, 0 = none (default 20)\n"
        "  --time-limit SEC  match length, 0 = none (default 600)\n"
        "  --auto-start N    start the match once N players joined (default 2, 0 = never)\n"
        "  --ready-start yes|no  start the match once every player pressed Ready (default yes)\n"
        "  --start-countdown SEC  countdown before a started match loads (default 5)\n"
        "  --lobby-countdown SEC  countdown of --auto-start (default 5)\n"
        "  --results-sec SEC how long the results stay up before the lobby returns (default 15)\n"
        "  --game-mode ID    custom game mode ([mode <id>] of the built-in list or --maps files): scoring,\n"
        "                    teams, friendly fire, capture / hold objectives; also sets the limits it names\n"
        "  --host-kick       the longest connected player may kick others and choose on the results screen\n"
        "  --tick-rate HZ    server ticks per second (default 30)\n"
        "  --profile-hash H  require this disc profile hash (hex, default accept any)\n"
        "  --mods LIST       mod pack names shown in server lists (comma separated)\n"
        "  --damage-scale F  multiplier on accepted hit damage (default 3)\n"
        "  --respawn-ms N    respawn delay after a death, 500..60000 (default 3000)\n"
        "  --max-hit-range F melee reach check between the two players, game units (default 900)\n"
        "  --status-sec N    print the player table (ping, score, team) every N seconds (default 0 = off)\n"
        "  --log FILE        also append everything the console shows to FILE\n"
        "  --help\n"
        "console commands: status | say <text> | kick <id|name> | start | end | help | quit (or Ctrl+C)");
}

const char* phaseText(drakan::net::MatchPhase p) {
    using drakan::net::MatchPhase;
    return p == MatchPhase::Lobby     ? "lobby"
           : p == MatchPhase::Loading ? "loading"
           : p == MatchPhase::Playing ? "playing"
                                      : "results";
}

const char* modeText(drakan::net::MatchMode m) {
    using drakan::net::MatchMode;
    return m == MatchMode::Deathmatch ? "deathmatch" : m == MatchMode::Coop ? "co-op" : "team deathmatch";
}

// The player table of the console `status` command: id, name, team, ready, score, kills / deaths, ping.
std::string playerTable(const drakan::net::MatchServer& server) {
    using namespace drakan::net;
    std::ostringstream o;
    uint32_t ms = 0;
    const CountdownKind kind = server.countdown(ms);
    o << "phase " << phaseText(server.phase()) << ", " << server.players().size() << "/"
      << static_cast<int>(server.config().maxPlayers) << " players, " << modeText(server.config().mode) << ", level '"
      << server.config().level << "'";
    if (!server.config().modeId.empty())
        o << ", mode " << server.config().modeId;
    if (server.config().mode == MatchMode::Coop && server.coopAuthority() != kNoPlayer)
        o << ", world owner " << static_cast<int>(server.coopAuthority());
    if (kind != CountdownKind::None)
        o << ", " << (kind == CountdownKind::MatchStart ? "match starts in " : "next match in ") << (ms + 999) / 1000
          << " s";
    o << "\n";
    o << "  id  name                      team  ready  score  k/d      ping\n";
    const PlayerId host = server.hostPlayer();
    for (const auto& kv : server.players()) {
        const ServerPlayer& p = kv.second;
        char line[160];
        char team[8];
        if (p.team == kNoTeam)
            std::snprintf(team, sizeof team, "-");
        else
            std::snprintf(team, sizeof team, "%d", p.team + 1);
        char ping[16];
        if (p.pingMs == kPingUnknown)
            std::snprintf(ping, sizeof ping, "?");
        else
            std::snprintf(ping, sizeof ping, "%u ms", p.pingMs);
        char kd[16];
        std::snprintf(kd, sizeof kd, "%u/%u", p.kills, p.deaths);
        std::snprintf(line, sizeof line, "  %-3u %-25s %-5s %-6s %-6d %-8s %s%s\n", p.id, p.name.c_str(), team,
                      p.ready ? "yes" : "no", p.score, kd, ping, p.id == host ? "  (host)" : "");
        o << line;
    }
    return o.str();
}

bool readFile(const std::filesystem::path& path, std::string& text) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::stringstream ss;
    ss << in.rdbuf();
    text = ss.str();
    return true;
}

// The settings file to read when --config names none: server.ini in the current folder, else next to the server.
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

std::string wallClock() {
    const std::time_t t = std::time(nullptr);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", std::localtime(&t));
    return buf;
}

} // namespace

int main(int argc, char** argv) {
    using namespace drakan::net;

    // The command line as key / value pairs; --config, --no-config and --help are handled here.
    std::vector<std::pair<std::string, std::string>> cli;
    std::string configPath;
    bool noConfig = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--help" || a == "-h" || a == "/?") {
            usage();
            return 0;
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
        if (serverSettingIsSwitch(key)) {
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

    DedicatedServerConfig cfg = defaultDedicatedServerConfig();
    std::vector<std::string> startupNotes;
    if (!noConfig) {
        const std::filesystem::path path =
            configPath.empty() ? defaultConfigPath(argc > 0 ? argv[0] : nullptr) : std::filesystem::path(configPath);
        if (!path.empty()) {
            std::string text;
            if (!readFile(path, text)) {
                std::fprintf(stderr, "cannot read the settings file %s\n", path.string().c_str());
                return 2;
            }
            std::vector<std::string> errors;
            if (!applyServerConfigText(cfg, text, path.string(), errors)) {
                for (const std::string& e : errors)
                    std::fprintf(stderr, "%s\n", e.c_str());
                return 2;
            }
            startupNotes.push_back("settings from " + path.string());
        }
    }
    for (const auto& [key, value] : cli) {
        std::string error;
        if (!applyServerSetting(cfg, key, value, error)) {
            std::fprintf(stderr, "--%s: %s\n", key.c_str(), error.c_str());
            usage();
            return 2;
        }
    }

    if (!cfg.logFile.empty()) {
        g_logFile = std::fopen(cfg.logFile.c_str(), "ab");
        if (!g_logFile) {
            std::fprintf(stderr, "cannot open the log file %s\n", cfg.logFile.c_str());
            return 2;
        }
        std::fprintf(g_logFile, "---- DrakanServer started %s\n", wallClock().c_str());
    }
    for (const std::string& n : startupNotes)
        out("drakan_server: %s\n", n.c_str());

    std::vector<MapDefinitions> extraMaps;
    for (const std::string& f : cfg.mapFiles) {
        MapDefinitions m;
        m.origin = f;
        if (!readFile(f, m.text)) {
            err("cannot read the maps file %s\n", f.c_str());
            return 2;
        }
        extraMaps.push_back(std::move(m));
    }
    {
        std::vector<std::string> notes;
        std::string error;
        const bool ok = finalizeServerConfig(cfg, extraMaps, notes, error);
        for (const std::string& n : notes)
            out("drakan_server: %s\n", n.c_str());
        if (!ok) {
            err("drakan_server: %s\n", error.c_str());
            return 2;
        }
    }
    ServerOptions& opt = cfg.options;
    opt.tickRateHz = static_cast<uint8_t>(cfg.tickRate);
    opt.serverId = static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count() ^
                                         static_cast<uint64_t>(std::time(nullptr)));

    UdpTransport transport;
    const uint16_t port = cfg.port ? cfg.port : basePort();
    if (!transport.available()) {
        err("cannot start networking on this PC\n");
        return 1;
    }
    if (!transport.setBindAddress(cfg.bindAddress)) {
        err("bad bind address '%s' (an IPv4 address such as 192.168.1.10)\n", cfg.bindAddress.c_str());
        return 2;
    }
    if (!transport.listen(port)) {
        err("cannot listen on UDP port %u%s%s (another server running?)\n", port, cfg.bindAddress.empty() ? "" : " of ",
            cfg.bindAddress.c_str());
        return 1;
    }

    const auto start = std::chrono::steady_clock::now();
    const auto elapsedMs = [&] {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
    };

    MatchServer server(transport, opt);
    transport.setQueryResponder([&server](const std::vector<uint8_t>& req) { return server.answerQuery(req); });
    server.onLog = [&](const std::string& line) {
        out("[%8.3f] %s\n", static_cast<double>(elapsedMs()) / 1000.0, line.c_str());
    };
    out("drakan_server: protocol v%u, UDP %s%s%u, %s, max %u players, tick %u Hz%s%s\n", kProtocolVersion,
        cfg.bindAddress.empty() ? "port " : cfg.bindAddress.c_str(), cfg.bindAddress.empty() ? "" : ":",
        transport.localPort(), modeText(opt.config.mode), opt.config.maxPlayers, cfg.tickRate,
        opt.password.empty() ? "" : ", password", opt.startWhenAllReady ? ", starts when everyone is ready" : "");
    out("drakan_server: type `help` for the console commands, `quit` or Ctrl+C to stop\n");

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
#ifdef SIGBREAK
    std::signal(SIGBREAK, onSignal);
#endif
#ifdef _WIN32
    SetConsoleCtrlHandler(onConsoleEvent, TRUE);
#endif

    // Console: lines from stdin, handled on the server thread (the MatchServer is not thread safe). The reader is
    // detached and may still sit in getline() when main returns, so the queue it fills is shared ownership, not a local
    // of main.
    struct ConsoleQueue {
        std::mutex m;
        std::vector<std::string> lines;
    };
    const auto console = std::make_shared<ConsoleQueue>();
    std::thread consoleThread([console] {
        std::string line;
        while (!g_stop && std::getline(std::cin, line)) {
            // A console fed from Windows (a pipe, some SSH clients) ends lines with CR LF; the Linux build keeps the
            // CR.
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
                line.pop_back();
            std::lock_guard<std::mutex> l(console->m);
            console->lines.push_back(line);
        }
    });
    consoleThread.detach();
    const auto say = [&](const std::string& text) { out("%s", text.c_str()); };
    const auto handleConsole = [&](const std::string& line) {
        std::istringstream in(line);
        std::string cmd;
        in >> cmd;
        std::string rest;
        std::getline(in >> std::ws, rest);
        if (cmd == "status" || cmd == "players") {
            say(playerTable(server));
        } else if (cmd == "say") {
            if (rest.empty())
                say("usage: say <text>\n");
            else
                server.announce(rest.substr(0, kMaxChatLength));
        } else if (cmd == "kick") {
            if (rest.empty()) {
                say("usage: kick <id|name>\n");
                return;
            }
            PlayerId target = kNoPlayer;
            char* end = nullptr;
            const unsigned long id = std::strtoul(rest.c_str(), &end, 10);
            if (end != rest.c_str() && *end == '\0') {
                target = static_cast<PlayerId>(id);
            } else {
                for (const auto& kv : server.players())
                    if (kv.second.name == rest)
                        target = kv.first;
            }
            say(server.kick(target) ? "kicked player " + std::to_string(target) + "\n"
                                    : "no such player '" + rest + "'\n");
        } else if (cmd == "start") {
            say(server.startMatch(elapsedMs()) ? "starting\n"
                                               : "cannot start (not in the lobby, or nobody connected)\n");
        } else if (cmd == "end") {
            server.endMatch(elapsedMs());
        } else if (cmd == "lobby") {
            say("the results screen's Back to lobby is the host's button; use `end` and wait for the results timer\n");
        } else if (cmd == "quit" || cmd == "exit" || cmd == "stop") {
            g_stop = true;
        } else if (cmd == "help" || cmd == "?") {
            say("commands: status | say <text> | kick <id|name> | start | end | quit\n");
        } else if (!cmd.empty()) {
            say("unknown command '" + cmd + "' (help)\n");
        }
    };
    uint64_t lastStatusPrintMs = 0;
    int lastCountdownSec = -1;
    CountdownKind lastCountdownKind = CountdownKind::None;

    const auto period = std::chrono::microseconds(1000000 / cfg.tickRate);
    auto next = std::chrono::steady_clock::now();
    while (!g_stop) {
        server.tick(elapsedMs());
        {
            std::vector<std::string> lines;
            {
                std::lock_guard<std::mutex> l(console->m);
                lines.swap(console->lines);
            }
            for (const std::string& l : lines)
                handleConsole(l);
        }
        { // countdowns: one console line per second while the match start / the next match counts down
            uint32_t ms = 0;
            const CountdownKind kind = server.countdown(ms);
            const int sec = kind == CountdownKind::None ? -1 : static_cast<int>((ms + 999) / 1000);
            if (kind != lastCountdownKind || sec != lastCountdownSec) {
                if (kind != CountdownKind::None)
                    out("[%8.3f] %s in %d s\n", static_cast<double>(elapsedMs()) / 1000.0,
                        kind == CountdownKind::MatchStart ? "match starts" : "next match (lobby)", sec);
                lastCountdownKind = kind;
                lastCountdownSec = sec;
            }
        }
        if (cfg.statusSec > 0 && elapsedMs() - lastStatusPrintMs >= cfg.statusSec * 1000ull &&
            !server.players().empty()) {
            lastStatusPrintMs = elapsedMs();
            say(playerTable(server));
        }
        next += period;
        const auto now = std::chrono::steady_clock::now();
        if (next < now)
            next = now; // fell behind; do not burst
        std::this_thread::sleep_until(next);
    }

    // Shutdown: tell the players (a chat line, then the transport's disconnect) instead of leaving them to time out.
    out("drakan_server: shutting down\n");
    if (!server.players().empty()) {
        server.announce("The server is shutting down");
        const uint64_t until = elapsedMs() + 300;
        while (elapsedMs() < until) {
            server.tick(elapsedMs());
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    const size_t dropped = server.disconnectAll();
    if (dropped)
        out("drakan_server: disconnected %zu player(s)\n", dropped);
    if (g_logFile) {
        std::fprintf(g_logFile, "---- DrakanServer stopped %s\n", wallClock().c_str());
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
    g_finished = true;
    return 0;
}
