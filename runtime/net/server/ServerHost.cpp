#include "ServerHost.h"

#include "common/Path.h"
#include "net/ArenaMaps.h"
#include "net/CampaignLevels.h"
#include "net/GameModes.h"
#ifdef DRAKAN_NET_HAVE_UDP
#include "net/UdpTransport.h"
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <thread>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace drakan::server {

using namespace drakan::net;

namespace {

constexpr size_t kLogKeep = 4000; // lines the window can scroll back through

bool readFile(const std::string& path, std::string& text) {
    std::ifstream in(common::pathFromUtf8(path), std::ios::binary);
    if (!in)
        return false;
    std::stringstream ss;
    ss << in.rdbuf();
    text = ss.str();
    return true;
}

std::string lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
        ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
        --e;
    return s.substr(b, e - b);
}

// The text after the first `words` words of `line` (quotes respected), without the quotes around a single quoted value.
std::string restOfLine(const std::string& line, size_t words) {
    size_t i = 0;
    for (size_t w = 0; w < words; ++w) {
        while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i])))
            ++i;
        bool quoted = false;
        while (i < line.size() && (quoted || !std::isspace(static_cast<unsigned char>(line[i])))) {
            if (line[i] == '\\' && quoted && i + 1 < line.size())
                ++i;
            else if (line[i] == '"')
                quoted = !quoted;
            ++i;
        }
    }
    std::string rest = trim(line.substr(std::min(i, line.size())));
    if (rest.size() >= 2 && rest.front() == '"' && rest.back() == '"' && rest.find('"', 1) == rest.size() - 1)
        rest = rest.substr(1, rest.size() - 2);
    return rest;
}

std::string wallClock() {
    const std::time_t t = std::time(nullptr);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", std::localtime(&t));
    return buf;
}

std::string duration(uint64_t ms) {
    const uint64_t s = ms / 1000;
    char buf[32];
    if (s >= 3600)
        std::snprintf(buf, sizeof buf, "%llu:%02llu:%02llu", static_cast<unsigned long long>(s / 3600),
                      static_cast<unsigned long long>(s / 60 % 60), static_cast<unsigned long long>(s % 60));
    else
        std::snprintf(buf, sizeof buf, "%llu:%02llu", static_cast<unsigned long long>(s / 60),
                      static_cast<unsigned long long>(s % 60));
    return buf;
}

const char* const kDefaultTeamNames[] = {"Fire", "Water", "Earth", "Air"};

// Why the command file must not be used (empty = fine): a symbolic link, and on Linux a file or folder that other users
// can write, or a file of another user.
std::string commandFileProblem(const std::filesystem::path& p) {
    std::error_code ec;
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(p, ec)))
        return "it is a symbolic link";
#ifndef _WIN32
    struct stat st = {};
    if (lstat(p.c_str(), &st) != 0)
        return {};
    if (!S_ISREG(st.st_mode))
        return "it is not a plain file";
    if (st.st_mode & S_IWOTH)
        return "every user may write it (chmod o-w)";
    if (st.st_uid != geteuid())
        return "it belongs to another user";
    const std::filesystem::path dir = p.has_parent_path() ? p.parent_path() : std::filesystem::path(".");
    struct stat ds = {};
    if (stat(dir.c_str(), &ds) == 0 && (ds.st_mode & S_IWOTH))
        return "every user may write its folder";
#endif
    return {};
}

} // namespace

const char* phaseText(MatchPhase p) {
    return p == MatchPhase::Lobby     ? "lobby"
           : p == MatchPhase::Loading ? "loading"
           : p == MatchPhase::Playing ? "playing"
                                      : "results";
}

const char* modeText(MatchMode m) {
    return m == MatchMode::Deathmatch ? "deathmatch" : m == MatchMode::Coop ? "co-op" : "team deathmatch";
}

// ---- command table ----------------------------------------------------------------------------------------------

const std::vector<CommandInfo>& serverCommands() {
    static const std::vector<CommandInfo> kCommands = {
        {"help", "?", "help [command or setting]", "list the commands, or explain one command or setting",
         "Without a word: every command with a one line summary. With a command name: its syntax, what it does and "
         "an example. With a setting name (help port): what the setting means and when a change takes effect.",
         "help kick"},
        {"status", "", "status", "the server, the match and the player table",
         "Shows whether the server is running, the addresses players type to join, how long it has been up, the "
         "match (phase, game type, level, players, countdown), settings that wait for the next match or a restart, "
         "and the player table.",
         "status"},
        {"players", "who", "players", "the player table",
         "One line per player: id, name, team, ready, score, kills / deaths, ping, and (host) for the player "
         "connected the longest, (world) for the co-op player that owns the level's creatures.",
         "players"},
        {"kick", "", "kick <id|name> [reason]", "remove a player",
         "Removes the player with that id (see players) or name. With a reason, everybody is told why. The player "
         "can join again; set a password to keep people out.",
         "kick 3 too much lag"},
        {"say", "", "say <text>", "a message to every player", "Sends a chat line from the server to every player.",
         "say Next match starts in five minutes"},
        {"start", "", "start", "start the match now",
         "Starts the match from the lobby (with the start countdown), without waiting for Ready or for more "
         "players.",
         "start"},
        {"end", "", "end", "end the current match", "Ends the running match; the results screen shows as usual.",
         "end"},
        {"nextmap", "", "nextmap", "move on to the next multiplayer map",
         "Lobby: the next map of the list that fits the game type becomes the level. Results screen: the same as the "
         "host's Next map button. During a match: the next map is set for the match after this one.",
         "nextmap"},
        {"rematch", "", "rematch", "results screen: play the same map again",
         "The same as the host's Rematch button on the results screen.", "rematch"},
        {"lobby", "", "lobby", "results screen: back to the lobby",
         "The same as the host's Back to lobby button on the results screen.", "lobby"},
        {"restart", "", "restart", "end the match and start it again",
         "During a match: ends it and starts the same map again. Lobby: starts the match. Results: a rematch.",
         "restart"},
        {"mode", "", "mode <coop|dm|tdm|game mode> [level]", "change the game type for the next match",
         "coop, dm (deathmatch), tdm (team deathmatch) or the id of a custom game mode (see modes). The level "
         "goes back to the first level or map that fits unless you name one. Applies in the lobby: at once when the "
         "lobby is showing, else when the current match is over.",
         "mode dm Surdana Meadow"},
        {"level", "map", "level <code or name>", "change the level or map for the next match",
         "Co-op: a campaign level (1A, Surdana, \"Level 3B - ...\"; see levels). Deathmatch: a multiplayer map name "
         "or id (see maps). Applies in the lobby like mode.",
         "level 2A"},
        {"levels", "", "levels", "list the campaign levels for co-op", "The codes and names level accepts in co-op.",
         "levels"},
        {"maps", "", "maps", "list the multiplayer maps",
         "Every multiplayer map the server knows (built in and from map packs) with the game types it fits.", "maps"},
        {"modes", "", "modes", "list the custom game modes", "Every custom game mode mode accepts, with its goal.",
         "modes"},
        {"set", "", "set <setting> <value>", "change a setting",
         "Changes any server.ini setting (see get for the list). The reply says when it takes effect: now, at the "
         "next match, or when the server is started again (port, bind, tick-rate). An empty value (set password "
         "\"\") goes back to the default. Use save to keep the change in server.ini.",
         "set max-players 6"},
        {"get", "settings", "get [setting]", "show the settings",
         "Without a word: every setting with its value and when a change takes effect. With a setting: its value "
         "and help.",
         "get frag-limit"},
        {"save", "", "save [file]", "write the settings to server.ini",
         "Writes the current settings to the settings file the server read (or the file you name), keeping its "
         "comments.",
         "save"},
        {"load", "", "load [file]", "read the settings from server.ini again",
         "Reads the settings file again (or the file you name) and applies it like set does.", "load coop-night.ini"},
        {"server", "", "server <start|stop|restart>", "start or stop the server",
         "stop tells the players and closes the port, the window and console stay open; start opens it again with "
         "the current settings; restart does both, to apply port, bind or tick-rate.",
         "server restart"},
        {"quit", "exit", "quit", "stop the server and close it",
         "Tells the players the server is shutting down and exits (Ctrl+C or closing the window does the same).",
         "quit"},
    };
    return kCommands;
}

const CommandInfo* findCommand(const std::string& word) {
    const std::string w = lower(word);
    for (const CommandInfo& c : serverCommands()) {
        if (w == c.name)
            return &c;
        std::istringstream aliases(c.aliases);
        std::string a;
        while (aliases >> a)
            if (w == a)
                return &c;
    }
    return nullptr;
}

std::vector<std::string> splitCommandLine(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    bool quoted = false, have = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quoted && c == '\\' && i + 1 < line.size() && line[i + 1] == '"') {
            cur += '"';
            ++i;
        } else if (c == '"') {
            quoted = !quoted;
            have = true;
        } else if (!quoted && std::isspace(static_cast<unsigned char>(c))) {
            if (have || !cur.empty())
                out.push_back(cur);
            cur.clear();
            have = false;
        } else {
            cur += c;
        }
    }
    if (have || !cur.empty())
        out.push_back(cur);
    return out;
}

// ---- host ------------------------------------------------------------------------------------------------------

ServerHost::ServerHost() {
    clockStart_ = nowMs();
    refreshCatalog();
}

ServerHost::~ServerHost() {
    if (logFile_)
        std::fclose(logFile_);
}

uint64_t ServerHost::nowMs() const {
    if (clock_)
        return clock_();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

uint64_t ServerHost::serverMs() const {
    return nowMs() - serverStartMs_;
}

void ServerHost::log(LogLine::Kind kind, const std::string& text) {
    std::string body = text;
    while (!body.empty() && body.back() == '\n')
        body.pop_back();
    std::lock_guard<std::mutex> l(logMutex_);
    std::istringstream lines(body);
    std::string line;
    while (std::getline(lines, line)) {
        if (echo_ && kind != LogLine::Echo) {
            FILE* f = kind == LogLine::Error ? stderr : stdout;
            std::fputs(line.c_str(), f);
            std::fputc('\n', f);
            std::fflush(f);
        }
        if (logFile_) {
            std::fputs(line.c_str(), logFile_);
            std::fputc('\n', logFile_);
            std::fflush(logFile_);
        }
        log_.push_back(LogLine{++logSeq_, kind, line});
        if (log_.size() > kLogKeep)
            log_.pop_front();
    }
}

std::vector<LogLine> ServerHost::logSince(uint64_t afterSeq) const {
    std::lock_guard<std::mutex> l(logMutex_);
    std::vector<LogLine> out;
    for (auto it = log_.rbegin(); it != log_.rend() && it->seq > afterSeq; ++it)
        out.push_back(*it);
    std::reverse(out.begin(), out.end());
    return out;
}

void ServerHost::post(const std::string& line) {
    std::lock_guard<std::mutex> l(queueMutex_);
    queue_.push_back(line);
}

HostSnapshot ServerHost::snapshot() const {
    std::lock_guard<std::mutex> l(snapMutex_);
    return snap_;
}

bool ServerHost::loadSettingsFile(const std::string& path, std::vector<std::string>& errors) {
    std::string text;
    if (!readFile(path, text)) {
        errors.push_back("cannot read the settings file " + path);
        return false;
    }
    ServerSettings s;
    if (!s.loadText(text, path, errors))
        return false;
    settings_ = s;
    savedSettings_ = s;
    configPath_ = path;
    refreshCatalog();
    return true;
}

bool ServerHost::buildConfig(const ServerSettings& s, DedicatedServerConfig& cfg, std::vector<std::string>* notes,
                             std::string& error) const {
    std::vector<std::string> n;
    const bool ok = s.build(cfg, readFile, n, error);
    if (notes)
        *notes = std::move(n);
    return ok;
}

void ServerHost::openLogFile() {
    const std::string path = settings_.get("log");
    std::lock_guard<std::mutex> l(logMutex_);
    if (path == logFilePath_ && (logFile_ || path.empty()))
        return;
    if (logFile_) {
        std::fprintf(logFile_, "---- DrakanServer log closed %s\n", wallClock().c_str());
        std::fclose(logFile_);
        logFile_ = nullptr;
    }
    logFilePath_ = path;
    if (path.empty())
        return;
    logFile_ = std::fopen(path.c_str(), "ab");
    if (logFile_)
        std::fprintf(logFile_, "---- DrakanServer started %s\n", wallClock().c_str());
}

void ServerHost::refreshCatalog() {
    HostSnapshot c;
    c.campaignLevels = campaignLevels();
    ArenaCatalog maps;
    ModeCatalog modes;
    maps.add(builtinArenaText(), "built-in");
    modes.add(builtinArenaText(), "built-in");
    for (const std::string& f : settings_.mapFiles()) {
        std::string text;
        if (readFile(f, text)) {
            maps.add(text, f);
            modes.add(text, f);
        }
    }
    for (const ModeDef& m : modes.modes())
        c.modes.push_back({m.id, m.name, m.description.empty() ? modeGoal(m) : m.description});
    for (const ArenaDef& a : maps.arenas()) {
        HostSnapshot::MapChoice m;
        m.id = a.id;
        m.name = a.name;
        m.description = a.description;
        m.dm = a.deathmatch;
        m.tdm = a.teamDeathmatch;
        m.maxPlayers = a.maxPlayers;
        for (const ModeDef& mode : modes.modes())
            if (modeFitsArena(mode, a))
                m.modes.push_back(mode.id);
        c.maps.push_back(std::move(m));
    }
    std::lock_guard<std::mutex> l(snapMutex_);
    catalog_ = std::move(c);
}

bool ServerHost::startServer() {
    openLogFile();
    if (server_) {
        reply("the server is already running");
        return true;
    }
    DedicatedServerConfig cfg;
    std::vector<std::string> notes;
    std::string error;
    const bool ok = buildConfig(settings_, cfg, &notes, error);
    for (const std::string& n : notes)
        log(LogLine::Info, "drakan_server: " + n);
    if (!ok) {
        listenError_ = error;
        exitCode_ = 2;
        fail("drakan_server: " + error);
        return false;
    }
    ServerOptions& opt = cfg.options;
    opt.tickRateHz = static_cast<uint8_t>(std::min(cfg.tickRate, 240u));
    opt.serverId = static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count() ^
                                         static_cast<uint64_t>(std::time(nullptr)));
    const uint16_t port = cfg.port ? cfg.port : basePort();
    std::unique_ptr<Transport> transport;
    if (transportFactory_) {
        transport = transportFactory_();
    } else {
#ifdef DRAKAN_NET_HAVE_UDP
        auto udp = std::make_unique<UdpTransport>();
        if (!udp->available()) {
            listenError_ = "cannot start networking on this PC";
            exitCode_ = 1;
            fail(listenError_);
            return false;
        }
        if (!udp->setBindAddress(cfg.bindAddress)) {
            listenError_ = "bad bind address '" + cfg.bindAddress + "' (an IPv4 address such as 192.168.1.10)";
            exitCode_ = 2;
            fail(listenError_);
            return false;
        }
        transport = std::move(udp);
#endif
    }
    if (!transport || !transport->listen(port)) {
        listenError_ = "cannot listen on UDP port " + std::to_string(port) +
                       (cfg.bindAddress.empty() ? "" : " of " + cfg.bindAddress) + " (another server running?)";
        exitCode_ = 1;
        fail(listenError_);
        return false;
    }
    listenError_.clear();
    exitCode_ = 0;
    transport_ = std::move(transport);
    server_ = std::make_unique<MatchServer>(*transport_, opt);
#ifdef DRAKAN_NET_HAVE_UDP
    if (auto* udp = dynamic_cast<UdpTransport*>(transport_.get())) {
        MatchServer* srv = server_.get();
        udp->setQueryResponder([srv](const std::vector<uint8_t>& req) { return srv->answerQuery(req); });
    }
#endif
    serverStartMs_ = nowMs();
    server_->onLog = [this](const std::string& line) {
        char ts[24];
        std::snprintf(ts, sizeof ts, "[%8.3f] ", static_cast<double>(serverMs()) / 1000.0);
        log(LogLine::Info, ts + line);
    };
    active_ = cfg;
    runningSettings_ = settings_;
    changesWaiting_ = false;
    lastCountdownSec_ = -1;
    lastCountdownKind_ = CountdownKind::None;
    lastStatusPrintMs_ = 0;
    addresses_ = localAddresses(cfg.bindAddress);
    const uint16_t actual = transport_->localPort() ? transport_->localPort() : port;
    listenPort_ = actual;
    for (std::string& a : addresses_)
        a += ":" + std::to_string(actual);
    char line[320];
    std::snprintf(line, sizeof line, "drakan_server: protocol v%u, UDP %s%s%u, %s, max %u players, tick %u Hz%s%s",
                  kProtocolVersion, cfg.bindAddress.empty() ? "port " : cfg.bindAddress.c_str(),
                  cfg.bindAddress.empty() ? "" : ":", actual, modeText(opt.config.mode), opt.config.maxPlayers,
                  cfg.tickRate, opt.password.empty() ? "" : ", password",
                  opt.startWhenAllReady ? ", starts when everyone is ready" : "");
    log(LogLine::Info, line);
    if (!addresses_.empty()) {
        std::string list;
        for (const std::string& a : addresses_)
            list += (list.empty() ? "" : ", ") + a;
        log(LogLine::Info, "drakan_server: players join at " + list);
    }
    updateSnapshot();
    return true;
}

size_t ServerHost::stopServer() {
    if (!server_)
        return 0;
    log(LogLine::Info, "drakan_server: shutting down");
    if (!server_->players().empty()) {
        server_->announce("The server is shutting down");
        const uint64_t until = serverMs() + 300;
        while (serverMs() < until) {
            server_->tick(serverMs());
            if (clock_)
                break; // a test clock does not move on its own
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    const size_t dropped = server_->disconnectAll();
    if (dropped)
        log(LogLine::Info, "drakan_server: disconnected " + std::to_string(dropped) + " player(s)");
    server_.reset();
    transport_.reset();
    addresses_.clear();
    updateSnapshot();
    return dropped;
}

void ServerHost::run() {
    while (!quit_) {
        pump();
        const unsigned rate = server_ ? std::max(1u, active_.tickRate) : 20u;
        std::this_thread::sleep_for(std::chrono::microseconds(1000000 / rate));
    }
    stopServer();
    std::lock_guard<std::mutex> l(logMutex_);
    if (logFile_) {
        std::fprintf(logFile_, "---- DrakanServer stopped %s\n", wallClock().c_str());
        std::fclose(logFile_);
        logFile_ = nullptr;
    }
}

void ServerHost::pump() {
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> l(queueMutex_);
        lines.swap(queue_);
    }
    for (const std::string& line : lines)
        execute(line);
    if (server_) {
        server_->tick(serverMs());
        uint32_t ms = 0;
        const CountdownKind kind = server_->countdown(ms);
        const int sec = kind == CountdownKind::None ? -1 : static_cast<int>((ms + 999) / 1000);
        if (kind != lastCountdownKind_ || sec != lastCountdownSec_) {
            if (kind != CountdownKind::None) {
                char buf[96];
                std::snprintf(buf, sizeof buf, "[%8.3f] %s in %d s", static_cast<double>(serverMs()) / 1000.0,
                              kind == CountdownKind::MatchStart ? "match starts" : "next match (lobby)", sec);
                log(LogLine::Info, buf);
            }
            lastCountdownKind_ = kind;
            lastCountdownSec_ = sec;
        }
        if (active_.statusSec > 0 && serverMs() - lastStatusPrintMs_ >= active_.statusSec * 1000ull &&
            !server_->players().empty()) {
            lastStatusPrintMs_ = serverMs();
            log(LogLine::Info, playerTable());
        }
        applyWaitingSettings();
    }
    if (nowMs() - lastCommandFilePollMs_ >= 1000) {
        lastCommandFilePollMs_ = nowMs();
        pollCommandFile();
    }
    updateSnapshot();
}

void ServerHost::pollCommandFile() {
    const std::string path = settings_.get("command-file");
    if (path.empty())
        return;
    std::error_code ec;
    const std::filesystem::path p = common::pathFromUtf8(path);
    if (!std::filesystem::exists(std::filesystem::symlink_status(p, ec)))
        return;
    // Whoever can write this file runs the server: refuse one that others could have planted or changed.
    const std::string unsafe = commandFileProblem(p);
    if (!unsafe.empty()) {
        if (unsafe != commandFileWarning_)
            fail("command file " + path + " ignored: " + unsafe);
        commandFileWarning_ = unsafe;
        return;
    }
    commandFileWarning_.clear();
    if (!std::filesystem::is_regular_file(p, ec) || std::filesystem::file_size(p, ec) == 0)
        return;
    // Take the file away first (a rename is atomic), so a line written meanwhile lands in a new file.
    std::filesystem::path taken = p;
    taken += ".running";
    std::filesystem::rename(p, taken, ec);
    if (ec)
        return;
    std::string text;
    readFile(common::utf8FromPath(taken), text);
    std::filesystem::remove(taken, ec);
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#')
            continue;
        log(LogLine::Info, "(command file) " + line);
        execute(line);
    }
}

void ServerHost::applyWaitingSettings() {
    if (!changesWaiting_ || !server_ || server_->phase() != MatchPhase::Lobby)
        return;
    changesWaiting_ = false;
    DedicatedServerConfig cfg;
    std::string error;
    if (!buildConfig(settings_, cfg, nullptr, error)) {
        fail("the new settings cannot be used: " + error);
        return;
    }
    cfg.options.tickRateHz = active_.options.tickRateHz;
    if (!server_->applyOptions(cfg.options)) {
        fail("the new settings could not be applied");
        return;
    }
    // port, bind and tick rate stay as the listener was started
    cfg.port = active_.port;
    cfg.bindAddress = active_.bindAddress;
    cfg.tickRate = active_.tickRate;
    active_ = cfg;
    reply(std::string("the new settings are in effect: ") + modeText(cfg.options.config.mode) + " on '" +
          cfg.options.config.level + "'");
}

bool ServerHost::changeSetting(const std::string& key, const std::string& value, bool quiet) {
    return changeSettings({{key, value}}, quiet);
}

bool ServerHost::changeSettings(const std::vector<std::pair<std::string, std::string>>& changes, bool quiet) {
    ServerSettings trial = settings_;
    std::string error;
    for (const auto& [key, value] : changes)
        if (!trial.set(key, value, error)) {
            fail(error);
            return false;
        }
    DedicatedServerConfig cfg;
    if (!buildConfig(trial, cfg, nullptr, error)) {
        fail("not changed: " + error);
        return false;
    }
    settings_ = std::move(trial);
    for (const auto& [key, value] : changes) {
        const SettingInfo* info = findSetting(key);
        const std::string k = info->key;
        if (k == "maps")
            refreshCatalog();
        std::string when;
        switch (info->apply) {
            case SettingApply::Now:
                if (k == "log")
                    openLogFile();
                active_.statusSec = cfg.statusSec;
                active_.commandFile = cfg.commandFile;
                active_.logFile = cfg.logFile;
                when = "in effect now";
                break;
            case SettingApply::NextMatch:
                if (server_) {
                    changesWaiting_ = true;
                    when = server_->phase() == MatchPhase::Lobby ? "in effect now (lobby)"
                                                                 : "takes effect when the current match is over";
                } else {
                    when = "takes effect when the server starts";
                }
                break;
            case SettingApply::Restart:
                when = server_ ? "takes effect when the server is started again (server restart)"
                               : "takes effect when the server starts";
                break;
        }
        if (!quiet) {
            const std::string shown =
                info->kind == SettingKind::Secret && !value.empty() ? "(hidden)" : settings_.get(k);
            reply(k + " = " + shown + ": " + when);
        }
    }
    applyWaitingSettings();
    return true;
}

PlayerId ServerHost::findPlayer(const std::string& text, std::string& error) const {
    if (!server_) {
        error = "the server is stopped; `server start` opens it";
        return kNoPlayer;
    }
    char* end = nullptr;
    // An id is 1..kMaxPlayers; anything else is taken as a name (a cast would wrap 256 around to 0, 257 to 1).
    const unsigned long id = std::strtoul(text.c_str(), &end, 10);
    if (end != text.c_str() && *end == '\0' && id >= 1 && id <= kMaxPlayers &&
        server_->player(static_cast<PlayerId>(id)))
        return static_cast<PlayerId>(id);
    PlayerId exact = kNoPlayer, loose = kNoPlayer;
    int looseCount = 0;
    for (const auto& kv : server_->players()) {
        if (kv.second.name == text)
            exact = kv.first;
        if (lower(kv.second.name) == lower(text)) {
            loose = kv.first;
            ++looseCount;
        }
    }
    if (exact != kNoPlayer)
        return exact;
    if (looseCount == 1)
        return loose;
    error = looseCount > 1 ? "more than one player is called '" + text + "': use the id (players)"
                           : "no such player '" + text + "' (players lists them)";
    return kNoPlayer;
}

std::string ServerHost::playerTable() const {
    std::ostringstream o;
    o << "  id  name                      team  ready  score  k/d      ping\n";
    if (!server_)
        return o.str();
    const PlayerId host = server_->hostPlayer();
    const PlayerId owner = server_->config().mode == MatchMode::Coop ? server_->coopAuthority() : kNoPlayer;
    for (const auto& kv : server_->players()) {
        const ServerPlayer& p = kv.second;
        char line[200], team[8], ping[16], kd[16];
        if (p.team == kNoTeam)
            std::snprintf(team, sizeof team, "-");
        else
            std::snprintf(team, sizeof team, "%d", p.team + 1);
        if (p.pingMs == kPingUnknown)
            std::snprintf(ping, sizeof ping, "?");
        else
            std::snprintf(ping, sizeof ping, "%u ms", p.pingMs);
        std::snprintf(kd, sizeof kd, "%u/%u", p.kills, p.deaths);
        std::snprintf(line, sizeof line, "  %-3u %-25s %-5s %-6s %-6d %-8s %s%s%s\n", p.id, p.name.c_str(), team,
                      p.ready ? "yes" : "no", p.score, kd, ping, p.id == host ? "  (host)" : "",
                      p.id == owner ? "  (world)" : "");
        o << line;
    }
    return o.str();
}

std::string ServerHost::statusText() const {
    std::ostringstream o;
    if (!server_) {
        o << "server: stopped" << (listenError_.empty() ? "" : " (" + listenError_ + ")")
          << "; `server start` opens it\n";
    } else {
        o << "server: running for " << duration(serverMs()) << ", UDP port " << listenPort_;
        if (!addresses_.empty()) {
            o << ", players join at";
            for (size_t i = 0; i < addresses_.size(); ++i)
                o << (i ? ", " : " ") << addresses_[i];
        }
        o << "\n";
        uint32_t ms = 0;
        const CountdownKind kind = server_->countdown(ms);
        const MatchConfigData& c = server_->config();
        o << "phase " << phaseText(server_->phase()) << ", " << server_->players().size() << "/"
          << static_cast<int>(c.maxPlayers) << " players, " << modeText(c.mode) << ", level '" << c.level << "'";
        if (!c.modeId.empty())
            o << ", mode " << c.modeId;
        if (c.mode == MatchMode::Coop && server_->coopAuthority() != kNoPlayer)
            o << ", world owner " << static_cast<int>(server_->coopAuthority());
        if (kind != CountdownKind::None)
            o << ", " << (kind == CountdownKind::MatchStart ? "match starts in " : "next match in ")
              << (ms + 999) / 1000 << " s";
        o << "\n";
    }
    if (changesWaiting_)
        o << "settings: changes wait for the lobby (they apply when the current match is over)\n";
    std::string restartKeys;
    for (const SettingInfo& s : serverSettings())
        if (server_ && s.apply == SettingApply::Restart && settings_.get(s.key) != runningSettings_.get(s.key))
            restartKeys += std::string(restartKeys.empty() ? "" : ", ") + s.key;
    if (!restartKeys.empty())
        o << "settings: " << restartKeys << " changed; `server restart` applies them\n";
    if (server_)
        o << playerTable();
    return o.str();
}

std::string ServerHost::nextMapName() const {
    const ServerOptions& opt = active_.options;
    if (opt.rotation.empty() || opt.config.mode == MatchMode::Coop)
        return {};
    const std::string level = server_ ? server_->config().level : opt.config.level;
    const size_t n = opt.rotation.size();
    size_t cur = n;
    for (size_t i = 0; i < n; ++i)
        if (opt.rotation[i].name == level || opt.rotation[i].id == level)
            cur = i;
    const ModeDef* mode = nullptr;
    for (const ModeDef& m : opt.modes)
        if (!opt.config.modeId.empty() && m.id == opt.config.modeId)
            mode = &m;
    for (size_t step = 1; step <= n; ++step) {
        const size_t i = cur == n ? step - 1 : (cur + step) % n;
        if (i == cur)
            break;
        const ArenaDef& a = opt.rotation[i];
        const bool fits = mode ? modeFitsArena(*mode, a)
                               : (opt.config.mode == MatchMode::TeamDeathmatch ? a.teamDeathmatch : a.deathmatch);
        if (fits)
            return a.name;
    }
    return {};
}

void ServerHost::updateSnapshot() {
    std::lock_guard<std::mutex> l(snapMutex_);
    HostSnapshot s;
    s.campaignLevels = catalog_.campaignLevels;
    s.maps = catalog_.maps;
    s.modes = catalog_.modes;
    s.listening = server_ != nullptr;
    s.listenError = listenError_;
    s.configPath = configPath_;
    s.changesWaiting = changesWaiting_;
    for (const SettingInfo& info : serverSettings()) {
        s.settings.emplace_back(info.key, settings_.get(info.key));
        if (settings_.get(info.key) != savedSettings_.get(info.key))
            s.unsaved = true;
        if (server_ && info.apply == SettingApply::Restart && settings_.get(info.key) != runningSettings_.get(info.key))
            s.restartNeeded = true;
    }
    if (server_) {
        s.port = listenPort_;
        s.addresses = addresses_;
        s.uptimeMs = serverMs();
        s.phase = phaseText(server_->phase());
        const MatchConfigData& c = server_->config();
        s.modeText = modeText(c.mode);
        s.modeId = c.modeId;
        s.level = c.level;
        s.playerCount = server_->players().size();
        s.maxPlayers = c.maxPlayers;
        uint32_t ms = 0;
        const CountdownKind kind = server_->countdown(ms);
        if (kind != CountdownKind::None)
            s.countdown = std::string(kind == CountdownKind::MatchStart ? "match starts in " : "next match in ") +
                          std::to_string((ms + 999) / 1000) + " s";
        const PlayerId host = server_->hostPlayer();
        const PlayerId owner = c.mode == MatchMode::Coop ? server_->coopAuthority() : kNoPlayer;
        const ModeDef* mode = server_->activeMode();
        const bool teams = server_->teamCount() > 0;
        for (const auto& kv : server_->players()) {
            const ServerPlayer& p = kv.second;
            PlayerRow r;
            r.id = p.id;
            r.name = p.name;
            if (!teams || p.team == kNoTeam)
                r.team = "-";
            else if (mode && p.team < mode->teamNames.size())
                r.team = mode->teamNames[p.team];
            else
                r.team = p.team < 4 ? kDefaultTeamNames[p.team] : std::to_string(p.team + 1);
            r.ready = p.ready;
            r.alive = p.alive;
            r.score = p.score;
            r.kills = p.kills;
            r.deaths = p.deaths;
            r.pingMs = p.pingMs;
            r.host = p.id == host;
            r.worldOwner = p.id == owner;
            s.players.push_back(std::move(r));
        }
    } else {
        s.phase = "stopped";
    }
    s.version = snap_.version + 1;
    snap_ = std::move(s);
}

// ---- commands -------------------------------------------------------------------------------------------------

void ServerHost::execute(const std::string& rawLine) {
    const std::string line = trim(rawLine);
    const std::vector<std::string> a = splitCommandLine(line);
    if (a.empty())
        return;
    const CommandInfo* c = findCommand(a[0]);
    if (!c) {
        std::string hint;
        for (const CommandInfo& k : serverCommands())
            if (std::string(k.name).rfind(lower(a[0]).substr(0, 2), 0) == 0)
                hint += std::string(hint.empty() ? "" : ", ") + k.name;
        fail("unknown command '" + a[0] + "'" + (hint.empty() ? "" : " (did you mean " + hint + "?)") +
             "; type `help` for the list");
        return;
    }
    const std::string name = c->name;
    const auto needServer = [&]() {
        if (server_)
            return true;
        fail("the server is stopped; `server start` opens it");
        return false;
    };
    if (name == "help") {
        cmdHelp(a);
    } else if (name == "status") {
        reply(statusText());
    } else if (name == "players") {
        if (needServer())
            reply(std::to_string(server_->players().size()) + " player(s)\n" + playerTable());
    } else if (name == "kick") {
        cmdKick(a);
    } else if (name == "say") {
        const std::string text = restOfLine(line, 1);
        if (text.empty())
            fail("usage: " + std::string(c->usage));
        else if (needServer()) {
            server_->announce(text.substr(0, kMaxChatLength));
            reply("said: " + text.substr(0, kMaxChatLength));
        }
    } else if (name == "start") {
        if (needServer())
            server_->startMatch(serverMs()) ? reply("starting")
                                            : fail("cannot start (not in the lobby, or nobody connected)");
    } else if (name == "end") {
        if (needServer()) {
            const MatchPhase p = server_->phase();
            if (p == MatchPhase::Playing || p == MatchPhase::Loading) {
                server_->endMatch(serverMs());
                reply("ending the match");
            } else {
                fail(std::string("no match is running (") + phaseText(p) + ")");
            }
        }
    } else if (name == "nextmap") {
        if (!needServer())
            return;
        if (server_->config().mode == MatchMode::Coop) {
            fail("co-op plays the campaign; choose a level with `level <code>`");
        } else if (server_->phase() == MatchPhase::Results) {
            cmdResults(ResultsChoice::NextMap, "next map");
        } else {
            const std::string next = nextMapName();
            if (next.empty())
                fail("no other map fits this game type (maps lists them)");
            else
                changeSetting("level", next);
        }
    } else if (name == "rematch") {
        if (needServer())
            cmdResults(ResultsChoice::Rematch, "rematch");
    } else if (name == "lobby") {
        if (needServer())
            cmdResults(ResultsChoice::BackToLobby, "back to the lobby");
    } else if (name == "restart") {
        if (!needServer())
            return;
        const MatchPhase p = server_->phase();
        if (p == MatchPhase::Playing || p == MatchPhase::Loading) {
            server_->endMatch(serverMs());
            cmdResults(ResultsChoice::Rematch, "restarting the match");
        } else if (p == MatchPhase::Results) {
            cmdResults(ResultsChoice::Rematch, "rematch");
        } else {
            server_->startMatch(serverMs()) ? reply("starting") : fail("cannot start (nobody connected)");
        }
    } else if (name == "mode") {
        cmdMode(a);
    } else if (name == "level") {
        cmdLevel(a);
    } else if (name == "levels" || name == "maps" || name == "modes") {
        cmdList(name);
    } else if (name == "set") {
        if (a.size() < 2) {
            fail("usage: " + std::string(c->usage) + " (get lists the settings)");
            return;
        }
        if (!findSetting(a[1])) {
            fail("unknown setting '" + a[1] + "' (get lists the settings)");
            return;
        }
        changeSetting(a[1], restOfLine(line, 2));
    } else if (name == "get") {
        cmdGet(a);
    } else if (name == "save") {
        cmdSave(a);
    } else if (name == "load") {
        cmdLoad(a);
    } else if (name == "server") {
        cmdServer(a);
    } else if (name == "quit") {
        reply("stopping the server");
        quit_ = true;
    }
}

void ServerHost::cmdHelp(const std::vector<std::string>& a) {
    if (a.size() < 2) {
        std::string out = "commands (help <command> for more, help <setting> for a setting):\n";
        for (const CommandInfo& c : serverCommands()) {
            char line[200];
            std::snprintf(line, sizeof line, "  %-36s %s\n", c.usage, c.summary);
            out += line;
        }
        reply(out);
        return;
    }
    if (const CommandInfo* c = findCommand(a[1])) {
        std::string out = std::string(c->usage) + "\n  " + c->details + "\n  example: " + c->example;
        if (*c->aliases)
            out += std::string("\n  also: ") + c->aliases;
        reply(out);
        return;
    }
    if (const SettingInfo* s = findSetting(a[1])) {
        reply(std::string(s->key) + " (" + s->label + "), default '" + s->defaultValue + "', a change applies " +
              applyText(s->apply) + "\n  " + s->help);
        return;
    }
    fail("no command or setting '" + a[1] + "'; type `help` for the list");
}

void ServerHost::cmdKick(const std::vector<std::string>& a) {
    if (a.size() < 2) {
        fail("usage: kick <id|name> [reason]");
        return;
    }
    std::string error;
    const PlayerId target = findPlayer(a[1], error);
    if (target == kNoPlayer) {
        fail(error);
        return;
    }
    std::string reason;
    for (size_t i = 2; i < a.size(); ++i)
        reason += (reason.empty() ? "" : " ") + a[i];
    const std::string who = server_->player(target)->name;
    if (!reason.empty())
        server_->announce((who + " was removed from the server: " + reason).substr(0, kMaxChatLength));
    server_->kick(target) ? reply("kicked player " + std::to_string(target) + " (" + who + ")")
                          : fail("could not kick player " + std::to_string(target));
}

void ServerHost::cmdMode(const std::vector<std::string>& a) {
    if (a.size() < 2) {
        reply("game type: " + settings_.get("mode") +
              (settings_.get("game-mode").empty() ? "" : ", game mode " + settings_.get("game-mode")) +
              "; usage: mode <coop|dm|tdm|game mode> [level] (modes lists the game modes)");
        return;
    }
    const std::string want = lower(a[1]);
    std::string mode, gameMode;
    if (want == "coop" || want == "co-op")
        mode = "coop";
    else if (want == "dm" || want == "deathmatch")
        mode = "dm";
    else if (want == "tdm" || want == "team-deathmatch")
        mode = "tdm";
    else {
        HostSnapshot::ModeChoice found;
        {
            std::lock_guard<std::mutex> l(snapMutex_);
            for (const auto& m : catalog_.modes)
                if (lower(m.id) == want || lower(m.name) == want)
                    found = m;
        }
        if (found.id.empty()) {
            fail("unknown game type '" + a[1] + "': coop, dm, tdm or a game mode id (modes lists them)");
            return;
        }
        mode = settings_.get("mode") == "tdm" ? "tdm" : "dm";
        gameMode = found.id;
    }
    std::string level;
    for (size_t i = 2; i < a.size(); ++i)
        level += (level.empty() ? "" : " ") + a[i];
    ServerSettings trial = settings_;
    std::string error;
    trial.set("mode", mode, error);
    trial.set("game-mode", gameMode, error);
    trial.set("level", level, error);
    DedicatedServerConfig cfg;
    if (!buildConfig(trial, cfg, nullptr, error)) {
        fail("not changed: " + error);
        return;
    }
    changeSettings({{"mode", mode}, {"game-mode", gameMode}, {"level", level}}, true);
    reply(std::string("next match: ") + modeText(cfg.options.config.mode) +
          (gameMode.empty() ? "" : " (" + gameMode + ")") + " on '" + cfg.options.config.level + "'" +
          (server_ && server_->phase() != MatchPhase::Lobby && changesWaiting_ ? ", after the current match" : ""));
}

void ServerHost::cmdLevel(const std::vector<std::string>& a) {
    if (a.size() < 2) {
        reply("level: '" + (server_ ? server_->config().level : settings_.get("level")) +
              "'; usage: level <code or name> (levels and maps list them)");
        return;
    }
    std::string level;
    for (size_t i = 1; i < a.size(); ++i)
        level += (level.empty() ? "" : " ") + a[i];
    changeSetting("level", level);
}

void ServerHost::cmdList(const std::string& what) {
    HostSnapshot c;
    {
        std::lock_guard<std::mutex> l(snapMutex_);
        c = catalog_;
    }
    std::string out;
    if (what == "levels") {
        out = "campaign levels (co-op; `level 1A` or `level Surdana`):\n";
        for (const std::string& l : c.campaignLevels)
            out += "  " + l + "\n";
    } else if (what == "maps") {
        out = "multiplayer maps (`level <name or id>`):\n";
        for (const auto& m : c.maps) {
            std::string fits = m.dm ? "dm" : "";
            if (m.tdm)
                fits += fits.empty() ? "tdm" : " tdm";
            for (const std::string& id : m.modes)
                fits += " " + id;
            char line[300];
            std::snprintf(line, sizeof line, "  %-28s %-24s up to %2u players: %s\n", m.name.c_str(), m.id.c_str(),
                          m.maxPlayers, fits.c_str());
            out += line;
        }
    } else {
        out = "game modes (`mode <id>`; coop, dm and tdm are always there):\n";
        for (const auto& m : c.modes) {
            char line[400];
            std::snprintf(line, sizeof line, "  %-16s %-24s %s\n", m.id.c_str(), m.name.c_str(), m.description.c_str());
            out += line;
        }
    }
    reply(out);
}

void ServerHost::cmdGet(const std::vector<std::string>& a) {
    if (a.size() >= 2) {
        const SettingInfo* s = findSetting(a[1]);
        if (!s) {
            fail("unknown setting '" + a[1] + "' (get lists the settings)");
            return;
        }
        reply(std::string(s->key) + " = " + settings_.get(s->key) + "  (a change applies " + applyText(s->apply) +
              ")\n  " + s->help);
        return;
    }
    std::string out = "settings (set <setting> <value> changes one; help <setting> explains it):\n";
    for (const SettingInfo& s : serverSettings()) {
        std::string v = settings_.get(s.key);
        if (s.kind == SettingKind::Secret && !v.empty())
            v = "(set; get " + std::string(s.key) + " shows it)";
        char line[300];
        std::snprintf(line, sizeof line, "  %-16s = %-28s applies %s\n", s.key, v.c_str(), applyText(s.apply));
        out += line;
    }
    reply(out);
}

void ServerHost::cmdSave(const std::vector<std::string>& a) {
    std::string path = configPath_;
    if (a.size() >= 2) {
        path.clear();
        for (size_t i = 1; i < a.size(); ++i)
            path += (path.empty() ? "" : " ") + a[i];
    }
    if (path.empty())
        path = "server.ini";
    std::string original;
    readFile(path, original);
    const std::string text = settings_.saveText(original);
    const std::filesystem::path p = common::pathFromUtf8(path);
    std::filesystem::path tmp = p;
    tmp += ".saving";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out) {
            fail("cannot write " + common::utf8FromPath(tmp));
            return;
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, p, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        fail("cannot write " + path);
        return;
    }
    savedSettings_ = settings_;
    configPath_ = path;
    reply("settings saved to " + path);
}

void ServerHost::cmdLoad(const std::vector<std::string>& a) {
    std::string path = configPath_;
    if (a.size() >= 2) {
        path.clear();
        for (size_t i = 1; i < a.size(); ++i)
            path += (path.empty() ? "" : " ") + a[i];
    }
    if (path.empty())
        path = "server.ini";
    std::string text;
    if (!readFile(path, text)) {
        fail("cannot read " + path);
        return;
    }
    ServerSettings loaded;
    std::vector<std::string> errors;
    if (!loaded.loadText(text, path, errors)) {
        for (const std::string& e : errors)
            fail(e);
        fail("not loaded");
        return;
    }
    DedicatedServerConfig cfg;
    std::string error;
    if (!buildConfig(loaded, cfg, nullptr, error)) {
        fail("not loaded: " + error);
        return;
    }
    const ServerSettings before = settings_;
    settings_ = loaded;
    savedSettings_ = loaded;
    configPath_ = path;
    refreshCatalog();
    openLogFile();
    active_.statusSec = cfg.statusSec;
    active_.commandFile = cfg.commandFile;
    bool next = false;
    for (const SettingInfo& s : serverSettings())
        if (s.apply == SettingApply::NextMatch && before.get(s.key) != settings_.get(s.key))
            next = true;
    if (server_ && next)
        changesWaiting_ = true;
    reply("settings loaded from " + path +
          (server_ && next ? (server_->phase() == MatchPhase::Lobby ? "" : "; match settings apply after this match")
                           : ""));
    applyWaitingSettings();
}

void ServerHost::cmdServer(const std::vector<std::string>& a) {
    const std::string what = a.size() >= 2 ? lower(a[1]) : "";
    if (what == "start") {
        if (server_)
            fail("the server is already running");
        else
            startServer();
    } else if (what == "stop") {
        if (!server_)
            fail("the server is already stopped");
        else {
            stopServer();
            reply("server stopped; `server start` opens it again");
        }
    } else if (what == "restart") {
        stopServer();
        startServer();
    } else {
        reply(std::string("the server is ") + (server_ ? "running" : "stopped") +
              "; usage: server <start|stop|restart>");
    }
}

void ServerHost::cmdResults(ResultsChoice choice, const char* what) {
    if (!server_->resultsChoice(choice)) {
        fail(std::string("only on the results screen (now: ") + phaseText(server_->phase()) + ")");
        return;
    }
    reply(what);
    applyWaitingSettings();
}

} // namespace drakan::server
