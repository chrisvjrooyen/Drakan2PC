#include "ServerHost.h"

#include "ModFolder.h"

#include "common/Path.h"
#include "net/ArenaMaps.h"
#include "net/CampaignLevels.h"
#include "net/CoopCharacters.h"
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
#include <fcntl.h>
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
        {"start", "", "start", "start the match now, with or without players",
         "Starts the match from the lobby (with the start countdown), without waiting for Ready or for more "
         "players, also with nobody connected: the match loads and runs empty and players who join later drop "
         "into it.",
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
        {"levels", "", "levels", "list the levels of the co-op campaign",
         "The codes and names level accepts in co-op, for the chosen campaign (the disc's or a campaign pack's).",
         "levels"},
        {"maps", "", "maps", "list the multiplayer maps",
         "Every multiplayer map the server knows (built in and from map packs): players, spawn points, pickups, "
         "air or ground rules, the game types it fits, and whether it is in the map rotation.",
         "maps"},
        {"rotation", "", "rotation [add|remove|move|clear] [map] [position]", "show or edit the map rotation",
         "Without a word: the maps that may be played, in order. add <map> puts a map at the end, remove <map> takes "
         "it out, move <map> <position> moves it (1 = first), clear allows every map again. The same as set "
         "map-rotation; it applies at once (the next map, the map vote and nextmap use it).",
         "rotation add Hill of Fire (ground)"},
        {"characters", "", "characters [allow|deny|all] [character]", "show or choose the allowed co-op characters",
         "Without a word: every co-op character with yes / no for allowed. allow <character> and deny <character> "
         "change one (a name or id), all allows every character again. The same as set allowed-characters; it "
         "applies at once: a player on a character that is no longer allowed plays as Rynn and is told why.",
         "characters deny Monk Boss"},
        {"mods", "", "mods [require|optional|rescan] [pack id]", "list the mod packs and choose the required ones",
         "Without a word: the mod packs in the mods folder (id, name, version, campaign, required). require <id> "
         "makes a pack required to join, optional <id> makes it optional again, rescan reads the folder again. The "
         "same as set required-mods; it applies at once to new joins.",
         "mods require ootf"},
        {"campaigns", "", "campaigns", "list the co-op campaigns",
         "The disc's campaign and every campaign pack in the mods folder, with its id for set campaign and its start "
         "level.",
         "campaigns"},
        {"saves", "", "saves [launch|fresh|delete|rename|import] [name] [new name or file]",
         "list, launch and manage the co-op saves the server keeps",
         "Without a word: the saves of the chosen campaign, newest first (name, level, date, players). launch <name> "
         "makes the next co-op match start from that save (the world owner's game gets it when the match loads), "
         "fresh starts from the level again, delete <name> removes one, rename <name> <new name> renames one, "
         "import <file> copies a .dsave file into the saves folder.",
         "saves launch \"2026-12-16 20-15-03 3B\""},
        {"modes", "", "modes", "list the custom game modes", "Every custom game mode mode accepts, with its goal.",
         "modes"},
        {"set", "", "set <setting> <value>", "change a setting",
         "Changes any server.ini setting (see get for the list). The reply says when it takes effect: now (also "
         "during a match: limits, password, slots, allowed characters, required mods, the map rotation), at the "
         "next match (game type, level, campaign, game mode), or when the server is started again (port, bind, "
         "tick-rate, start-empty). An empty value (set password \"\") goes back to the default. Use save to keep "
         "the change in server.ini.",
         "set max-players 6"},
        {"get", "settings", "get [setting]", "show the settings",
         "Without a word: every setting with its value and when a change takes effect. With a setting: its value "
         "and help. The password shows only as (set) or (none).",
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

std::string commandForLog(const std::string& line) {
    const std::vector<std::string> a = splitCommandLine(line);
    if (a.size() >= 2 && lower(a[0]) == "set")
        if (const SettingInfo* s = findSetting(a[1]); s && s->kind == SettingKind::Secret)
            return "set " + std::string(s->key) + " (hidden)";
    return line;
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
        line = cleanText(line); // names from a map pack must not send control sequences to the admin's terminal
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

std::vector<std::string> HostSnapshot::levelOptions(const std::string& mode, const std::string& campaignId,
                                                    const std::string& group, const std::string& teams,
                                                    const std::vector<std::string>& mapRotation) const {
    if (mode == "coop") {
        for (const auto& c : campaigns)
            if (lower(c.id) == lower(campaignId) || (c.id.empty() && isDiscCampaign(campaignId)))
                return c.levels;
        return {};
    }
    std::vector<const MapChoice*> choices;
    const bool grouped = !group.empty() && lower(group) != "all";
    const unsigned count = teams == "4" ? 4 : teams == "3" ? 3 : 2;
    for (const auto& m : maps) {
        if (grouped && lower(group) != m.rules)
            continue;
        const bool fits = mode == "dm"    ? m.dm
                          : mode == "tdm" ? m.tdm && count <= m.maxPlayers
                                          : std::find(m.modes.begin(), m.modes.end(), mode) != m.modes.end();
        if (fits)
            choices.push_back(&m);
    }
    std::vector<std::string> out;
    if (mapRotation.empty()) {
        if (grouped)
            std::stable_sort(choices.begin(), choices.end(),
                             [](const auto* a, const auto* b) { return a->order < b->order; });
        for (const auto* m : choices)
            out.push_back(m->name);
    } else {
        for (const auto& name : mapRotation)
            for (const auto* m : choices)
                if (lower(m->id) == lower(name) || lower(m->name) == lower(name)) {
                    if (std::find(out.begin(), out.end(), m->name) == out.end())
                        out.push_back(m->name);
                    break;
                }
    }
    return out;
}

void ServerHost::post(const std::string& line) {
    std::lock_guard<std::mutex> l(queueMutex_);
    queue_.push_back({line, {}});
}

void ServerHost::postSettings(Changes changes, bool save, bool start) {
    std::lock_guard<std::mutex> l(queueMutex_);
    queue_.push_back({{}, std::move(changes), save, start});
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
    const bool ok = s.build(cfg, readFile, n, error, [this](const std::string& folder) { return packsFor(folder); });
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

const std::vector<ServerModPack>& ServerHost::packsFor(const std::string& folder) const {
    if (!modsCacheValid_ || folder != modsFolderCached_) {
        modsCache_ = scanModFolder(folder);
        modsFolderCached_ = folder;
        modsCacheValid_ = true;
    }
    return modsCache_;
}

std::string ServerHost::chosenCampaign() const {
    if (server_ && server_->config().mode == MatchMode::Coop)
        return server_->config().campaign;
    const std::string c = settings_.get("campaign");
    return isDiscCampaign(c) ? std::string() : c;
}

void ServerHost::refreshCatalog() {
    modsCacheValid_ = false; // the folder is read again
    HostSnapshot c;
    ArenaCatalog maps;
    ModeCatalog modes;
    maps.add(builtinArenaText(), "built-in");
    modes.add(builtinArenaText(), "built-in");
    std::vector<MapDefinitions> extra;
    std::string error;
    if (!settings_.readMaps(readFile, extra, error))
        fail(error);
    for (const auto& m : extra) {
        maps.add(m.text, m.origin, nullptr, m.defaultGame);
        modes.add(m.text, m.origin);
    }
    for (const ModeDef& m : modes.modes())
        c.modes.push_back({m.id, m.name, m.description.empty() ? modeGoal(m) : m.description});
    for (const ArenaDef& a : maps.arenas()) {
        if (!a.supportsOotfRules(a.ootfRules))
            continue;
        HostSnapshot::MapChoice m;
        m.id = a.id;
        m.name = a.name;
        m.description = a.description;
        m.level = a.level;
        m.game = a.game;
        m.rules = a.ootfRules == OotfArenaRules::Air                 ? "air"
                  : a.ootfRules == OotfArenaRules::Ground            ? "ground"
                  : a.ootfRules == OotfArenaRules::MasterOfTheDragon ? "master"
                                                                     : "";
        m.order = a.ootfOrder;
        m.dm = a.deathmatch;
        m.tdm = a.teamDeathmatch;
        m.maxPlayers = a.maxPlayers;
        m.spawns = static_cast<unsigned>(a.spawns.size());
        m.pickups = static_cast<unsigned>(a.pickups.size());
        for (const ModeDef& mode : modes.modes())
            if (modeFitsArena(mode, a))
                m.modes.push_back(mode.id);
        c.maps.push_back(std::move(m));
    }
    // Campaigns: the disc's, then every campaign pack of the mods folder.
    HostSnapshot::CampaignChoice disc;
    disc.name = "Drakan: The Ancients' Gates";
    disc.description = "The disc's own campaign";
    disc.start = defaultCoopLevel();
    disc.levels = campaignLevels();
    c.campaigns.push_back(disc);
    const std::vector<std::string> required = [&] {
        DedicatedServerConfig cfg = defaultDedicatedServerConfig();
        std::string e;
        applyServerSetting(cfg, "required-mods", settings_.get("required-mods"), e);
        return cfg.options.requiredMods;
    }();
    const std::string campaign = lower(settings_.get("campaign"));
    const bool coop = settings_.get("mode") == "coop" || settings_.get("mode") == "co-op";
    for (const ServerModPack& p : packsFor(settings_.get("mods-folder"))) {
        HostSnapshot::ModChoice m;
        m.file = p.file;
        m.id = p.id;
        m.name = p.name;
        m.version = p.version;
        m.description = p.description;
        m.campaign = p.campaign;
        m.error = p.error;
        for (const std::string& r : required)
            m.required = m.required || (!p.id.empty() && lower(r) == lower(p.id));
        if (coop)
            m.required = m.required || (!p.campaign.empty() && lower(p.campaign) == campaign);
        else
            for (const auto& source : extra)
                m.required = m.required || (!source.packId.empty() && lower(source.packId) == lower(p.id));
        c.modPacks.push_back(std::move(m));
        if (!p.campaign.empty() && p.error.empty()) {
            HostSnapshot::CampaignChoice k;
            k.id = p.campaign;
            k.name = p.campaignName.empty() ? p.campaign : p.campaignName;
            k.description = p.campaignDescription;
            k.start = !p.campaignStart.empty() ? p.campaignStart : (p.levels.empty() ? "" : p.levels.front());
            k.modId = p.id;
            k.levels = p.levels;
            c.campaigns.push_back(std::move(k));
        }
    }
    c.campaignLevels = campaignLevels();
    for (const HostSnapshot::CampaignChoice& k : c.campaigns)
        if (!k.id.empty() && lower(k.id) == campaign)
            c.campaignLevels = k.levels;
    {
        std::lock_guard<std::mutex> l(snapMutex_);
        c.saves = catalog_.saves;
        catalog_ = std::move(c);
    }
    refreshSaves();
}

void ServerHost::checkLaunchSave() {
    if (launchSaveName_.empty() ||
        (launchSaveCampaign_ == campaignFolder(chosenCampaign()) && launchSaveFolder_ == settings_.get("saves-folder")))
        return;
    launchSaveName_.clear();
    if (server_)
        server_->setLaunchSave({}, "", "");
    reply("the campaign or saves folder changed, so the next co-op match starts fresh");
}

void ServerHost::refreshSaves() {
    checkLaunchSave();
    std::string error;
    std::vector<SaveInfo> saves = saveStore().list(chosenCampaign(), error);
    std::lock_guard<std::mutex> l(snapMutex_);
    catalog_.saves = std::move(saves);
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
    server_->onSaveUploaded = [this](const UploadedSave& up) { storeUpload(up); };
    server_->beforeLoading = [this] { applyWaitingSettings(); };
    active_ = cfg;
    runningSettings_ = settings_;
    appliedSettings_ = settings_;
    changesWaiting_ = false;
    checkLaunchSave();
    if (!launchSaveName_.empty()) {
        std::vector<uint8_t> data;
        SaveInfo info;
        std::string e;
        if (saveStore().read(chosenCampaign(), launchSaveName_, data, info, e))
            server_->setLaunchSave(std::move(data), info.level, info.label);
        else {
            fail("the save to start from is gone: " + e);
            launchSaveName_.clear();
        }
    }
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
    if (cfg.startEmpty) {
        log(LogLine::Info, "drakan_server: start-empty: the match starts now");
        server_->startMatchEvenEmpty(serverMs());
    }
    refreshSaves();
    updateSnapshot();
    return true;
}

void ServerHost::storeUpload(const UploadedSave& up) {
    if (!server_ || !active_.options.serverSaves)
        return;
    std::string players;
    for (const auto& kv : server_->players())
        players += (players.empty() ? "" : ", ") + kv.second.name;
    std::string name, error;
    if (saveStore().store(server_->config().campaign, up.level, up.label, players, up.data, active_.savesMax, name,
                          error, launchSaveName_)) {
        log(LogLine::Info, "drakan_server: kept the co-op save '" + name + "' (" + up.level + ")");
        refreshSaves();
    } else {
        fail("could not keep the co-op save: " + error);
    }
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
    refreshSaves();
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
    std::vector<Request> requests;
    {
        std::lock_guard<std::mutex> l(queueMutex_);
        requests.swap(queue_);
    }
    for (const auto& request : requests) {
        if (request.changes.empty()) {
            execute(request.command);
            continue;
        }
        if (!changeSettings(request.changes) || (request.save && !cmdSave({"save"})))
            continue;
        if (request.start && !server_)
            startServer();
    }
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
    const uintmax_t size = std::filesystem::is_regular_file(p, ec) ? std::filesystem::file_size(p, ec) : 0;
    if (ec || size == 0)
        return;
    constexpr uintmax_t kMaxCommandFileBytes = 64 * 1024; // a few hundred commands; more is not an admin typing
    if (size > kMaxCommandFileBytes) {
        if (commandFileWarning_ != "large")
            fail("command file " + path + " ignored: larger than 64 KB");
        commandFileWarning_ = "large";
        return;
    }
    commandFileWarning_.clear();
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
        log(LogLine::Info, "(command file) " + commandForLog(line));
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
    appliedSettings_ = settings_;
    refreshSaves(); // the campaign may have changed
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
    bool live = false, refresh = false;
    for (const auto& [key, value] : changes) {
        const SettingInfo* info = findSetting(key);
        const std::string k = info->key;
        if (k == "maps" || k == "mods-folder" || k == "campaign" || k == "required-mods" || k == "saves-folder" ||
            k == "mode")
            refresh = true;
        std::string when;
        switch (info->apply) {
            case SettingApply::Now:
                if (k == "log")
                    openLogFile();
                active_.statusSec = cfg.statusSec;
                active_.commandFile = cfg.commandFile;
                active_.logFile = cfg.logFile;
                active_.modsFolder = cfg.modsFolder;
                active_.savesFolder = cfg.savesFolder;
                active_.savesMax = cfg.savesMax;
                live = live || (k != "theme" && k != "log" && k != "status-sec" && k != "command-file" &&
                                k != "mods-folder" && k != "saves-folder" && k != "saves-max");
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
            // The password is never shown or logged: only whether one is set.
            if (info->kind == SettingKind::Secret)
                reply(k + (value.empty() ? " cleared" : " set") + ": " + when +
                      (k == "password" && server_ ? " (players already in stay)" : ""));
            else
                reply(k + " = " + settings_.get(k) + ": " + when);
        }
    }
    if (refresh)
        refreshCatalog();
    if (live)
        applyLiveSettings();
    applyWaitingSettings();
    return true;
}

// The settings a running match takes at once: built from the current values, with the next-match ones (mode, level,
// campaign, ...) as the match runs them, so a waiting game type does not bring its limits in early.
void ServerHost::applyLiveSettings() {
    if (!server_)
        return;
    ServerSettings view = appliedSettings_;
    std::string error;
    for (const SettingInfo& s : serverSettings())
        if (s.apply == SettingApply::Now)
            view.set(s.key, settings_.get(s.key), error);
    // A live rotation may remove the original starting map. The running arena is already fixed by applyLive.
    if (server_->config().mode != MatchMode::Coop && !view.get("map-rotation").empty())
        view.set("level", "", error);
    DedicatedServerConfig cfg;
    if (!buildConfig(view, cfg, nullptr, error)) {
        // A new group or pack may have no maps in common with the current match. Keep its rules until restart.
        for (const char* key : {"level", "map-rotation", "mods-folder", "max-players"})
            view.set(key, appliedSettings_.get(key), error);
        if (!buildConfig(view, cfg, nullptr, error)) {
            fail("not applied: " + error);
            return;
        }
        cfg.options.rotation = server_->options().rotation;
        cfg.options.playerLimit = server_->options().playerLimit;
    }
    if (!server_->applyLive(cfg.options)) {
        fail("the change could not be applied to the running match");
        return;
    }
    active_.options.rotation = server_->options().rotation;
    active_.options.password = cfg.options.password;
    active_.options.serverSaves = cfg.options.serverSaves;
    active_.options.keepRunning = cfg.options.keepRunning;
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
    const PlayerId host = server_->options().hostKick ? server_->hostPlayer() : kNoPlayer;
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
        if (c.mode == MatchMode::TeamDeathmatch)
            o << ", " << static_cast<unsigned>(server_->teamCount()) << " teams";
        if (c.mode == MatchMode::Coop && server_->coopAuthority() != kNoPlayer)
            o << ", world owner " << static_cast<int>(server_->coopAuthority());
        if (kind != CountdownKind::None)
            o << ", " << (kind == CountdownKind::MatchStart ? "match starts in " : "next match in ")
              << (ms + 999) / 1000 << " s";
        o << "\n";
        if (c.mode == MatchMode::Coop)
            o << "campaign " << (c.campaign.empty() ? std::string("of the disc") : "'" + c.campaign + "'")
              << (launchSaveName_.empty() ? "" : ", next match starts from the save '" + launchSaveName_ + "'") << "\n";
        if (active_.options.keepRunning)
            o << "keep-running: the match goes on without players and the next one starts on its own\n";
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
        if (matchFitsArena(opt.config, mode, a))
            return a.name;
    }
    return {};
}

void ServerHost::updateSnapshot() {
    if (!publishSnapshot_)
        return;
    std::lock_guard<std::mutex> l(snapMutex_);
    HostSnapshot s;
    s.campaignLevels = catalog_.campaignLevels;
    s.maps = catalog_.maps;
    s.modes = catalog_.modes;
    s.campaigns = catalog_.campaigns;
    s.modPacks = catalog_.modPacks;
    s.saves = catalog_.saves;
    s.launchSave = launchSaveName_;
    {
        std::error_code ec;
        s.workDir = common::utf8FromPath(std::filesystem::current_path(ec));
    }
    {
        DedicatedServerConfig cfg = defaultDedicatedServerConfig();
        std::string e;
        applyServerSetting(cfg, "allowed-characters", settings_.get("allowed-characters"), e);
        const std::vector<uint16_t>& allowed = cfg.options.config.allowedCharacters;
        for (const CoopCharacter& ch : coopCharacters())
            s.characters.push_back(
                {ch.id, ch.name,
                 ch.id == 0 || allowed.empty() || std::find(allowed.begin(), allowed.end(), ch.id) != allowed.end()});
        applyServerSetting(cfg, "map-rotation", settings_.get("map-rotation"), e);
        for (const std::string& r : cfg.mapRotation) {
            std::string name = r;
            for (const auto& m : s.maps)
                if (lower(m.name) == lower(r) || lower(m.id) == lower(r))
                    name = m.name;
            s.rotation.push_back(name);
        }
    }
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
        s.campaign = c.campaign;
        s.playerCount = server_->players().size();
        s.maxPlayers = c.maxPlayers;
        s.teamCount = server_->teamCount();
        uint32_t ms = 0;
        const CountdownKind kind = server_->countdown(ms);
        if (kind != CountdownKind::None)
            s.countdown = std::string(kind == CountdownKind::MatchStart ? "match starts in " : "next match in ") +
                          std::to_string((ms + 999) / 1000) + " s";
        const PlayerId host = server_->options().hostKick ? server_->hostPlayer() : kNoPlayer;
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
            server_->startMatchEvenEmpty(serverMs())
                ? reply(server_->players().empty() ? "starting (nobody is connected: the match runs empty)"
                                                   : "starting")
                : fail(std::string("cannot start: a match is already on (") + phaseText(server_->phase()) + ")");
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
            server_->startMatchEvenEmpty(serverMs()) ? reply("starting") : fail("cannot start");
        }
    } else if (name == "mode") {
        cmdMode(a);
    } else if (name == "level") {
        cmdLevel(a);
    } else if (name == "levels" || name == "maps" || name == "modes" || name == "campaigns") {
        cmdList(name);
    } else if (name == "rotation") {
        cmdRotation(a);
    } else if (name == "characters") {
        cmdCharacters(a);
    } else if (name == "mods") {
        cmdMods(a);
    } else if (name == "saves") {
        cmdSaves(a);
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
    if (!changeSettings({{"mode", mode}, {"game-mode", gameMode}, {"level", level}}, true))
        return;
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
    if (what == "campaigns")
        refreshCatalog(); // a pack copied in since
    HostSnapshot c;
    {
        std::lock_guard<std::mutex> l(snapMutex_);
        c = catalog_;
    }
    std::string out;
    if (what == "levels") {
        std::string name = "the disc's campaign";
        for (const auto& k : c.campaigns)
            if (!k.id.empty() && lower(k.id) == lower(settings_.get("campaign")))
                name = k.name;
        out = "levels of " + name + " (co-op; `level 1A` or `level Surdana`):\n";
        for (const std::string& l : c.campaignLevels)
            out += "  " + l + "\n";
    } else if (what == "maps") {
        out = "multiplayer maps (`level <name or id>`; * = in the map rotation):\n";
        const std::vector<std::string> rotation = [&] {
            DedicatedServerConfig cfg = defaultDedicatedServerConfig();
            std::string e;
            applyServerSetting(cfg, "map-rotation", settings_.get("map-rotation"), e);
            return cfg.mapRotation;
        }();
        for (const auto& m : c.maps) {
            std::string fits = m.dm ? "dm" : "";
            if (m.tdm)
                fits += fits.empty() ? "tdm" : " tdm";
            for (const std::string& id : m.modes)
                fits += " " + id;
            bool inRotation = rotation.empty();
            for (const std::string& r : rotation)
                inRotation = inRotation || lower(r) == lower(m.name) || lower(r) == lower(m.id);
            const std::string group = lower(settings_.get("arena-group"));
            inRotation = inRotation && (group == "all" || group == m.rules);
            char line[400];
            std::snprintf(line, sizeof line, "%s %-28s %-24s %2u players, %2u spawns, %2u pickups%s%s: %s\n",
                          inRotation ? " *" : "  ", m.name.c_str(), m.id.c_str(), m.maxPlayers, m.spawns, m.pickups,
                          m.rules.empty() ? "" : ", ", m.rules.c_str(), fits.c_str());
            out += line;
        }
    } else if (what == "campaigns") {
        out = "co-op campaigns (`set campaign <id>`, then `mode coop [level]`):\n";
        for (const auto& k : c.campaigns) {
            char line[400];
            std::snprintf(line, sizeof line, "  %-16s %-34s starts at '%s'%s%s\n",
                          k.id.empty() ? "(disc)" : k.id.c_str(), k.name.c_str(), k.start.c_str(),
                          k.modId.empty() ? "" : ", mod pack ", k.modId.c_str());
            out += line;
            if (!k.description.empty())
                out += "      " + k.description + "\n";
        }
        if (c.campaigns.size() == 1)
            out += "  (no campaign packs in the mods folder '" + settings_.get("mods-folder") + "')\n";
    } else {
        out = "game modes (`mode <id>`; coop, dm and tdm are always there):\n";
        for (const char* group : {"air", "ground", "master"})
            if (std::any_of(c.maps.begin(), c.maps.end(), [&](const auto& map) { return map.rules == group; }))
                out += std::string("  set arena-group ") + group +
                       (std::string(group) == "air"      ? "  Dragon's Duel\n"
                        : std::string(group) == "master" ? "  Dragon Master\n"
                                                         : "  Ground combat\n");
        for (const auto& m : c.modes) {
            char line[400];
            std::snprintf(line, sizeof line, "  %-16s %-24s %s\n", m.id.c_str(), m.name.c_str(), m.description.c_str());
            out += line;
        }
    }
    reply(out);
}

namespace {

std::string joinList(const std::vector<std::string>& v) {
    std::string out;
    for (const std::string& s : v)
        out += (out.empty() ? "" : ", ") + s;
    return out;
}

std::string restWords(const std::vector<std::string>& a, size_t from) {
    std::string out;
    for (size_t i = from; i < a.size(); ++i)
        out += (out.empty() ? "" : " ") + a[i];
    return out;
}

} // namespace

void ServerHost::cmdRotation(const std::vector<std::string>& a) {
    DedicatedServerConfig cfg = defaultDedicatedServerConfig();
    std::string error;
    applyServerSetting(cfg, "map-rotation", settings_.get("map-rotation"), error);
    std::vector<std::string> list = cfg.mapRotation;
    HostSnapshot c;
    {
        std::lock_guard<std::mutex> l(snapMutex_);
        c = catalog_;
    }
    const auto mapName = [&](const std::string& text) -> std::string {
        for (const auto& m : c.maps)
            if (lower(m.name) == lower(text) || lower(m.id) == lower(text))
                return m.name;
        return {};
    };
    const std::string what = a.size() >= 2 ? lower(a[1]) : "";
    if (what.empty() || what == "list") {
        if (list.empty()) {
            reply("map rotation: every map that fits the game type (`rotation add <map>` limits it)");
            return;
        }
        std::string out = "map rotation (played in this order):\n";
        for (size_t i = 0; i < list.size(); ++i)
            out += "  " + std::to_string(i + 1) + ". " + list[i] + "\n";
        reply(out);
        return;
    }
    if (what == "clear") {
        changeSetting("map-rotation", "");
        return;
    }
    if (what != "add" && what != "remove" && what != "move") {
        fail("usage: rotation [add|remove|move|clear] [map] [position]");
        return;
    }
    std::string mapText = restWords(a, 2);
    size_t position = 0;
    if (what == "move" && a.size() >= 4) {
        char* end = nullptr;
        const unsigned long p = std::strtoul(a.back().c_str(), &end, 10);
        if (end != a.back().c_str() && *end == '\0') {
            position = p;
            mapText = restWords(std::vector<std::string>(a.begin(), a.end() - 1), 2);
        }
    }
    const std::string name = mapName(mapText);
    if (name.empty()) {
        fail("no multiplayer map '" + mapText + "' (maps lists them)");
        return;
    }
    const auto it = std::find_if(list.begin(), list.end(), [&](const std::string& s) { return mapName(s) == name; });
    if (what == "add") {
        if (it != list.end()) {
            fail(name + " is already in the rotation");
            return;
        }
        list.push_back(name);
    } else if (what == "remove") {
        if (it == list.end()) {
            fail(name + " is not in the rotation");
            return;
        }
        list.erase(it);
        if (list.empty()) {
            fail("the rotation needs a map; `rotation clear` allows every map");
            return;
        }
        // The level setting must stay in the rotation: it moves on to the first map left.
        if (mapName(settings_.get("level")) == name) {
            changeSettings({{"map-rotation", joinList(list)}, {"level", list.front()}});
            return;
        }
    } else {
        if (it == list.end() || position < 1 || position > list.size()) {
            fail("usage: rotation move <map in the rotation> <position 1.." + std::to_string(list.size()) + ">");
            return;
        }
        list.erase(it);
        list.insert(list.begin() + static_cast<std::ptrdiff_t>(position - 1), name);
    }
    changeSetting("map-rotation", joinList(list));
}

void ServerHost::cmdCharacters(const std::vector<std::string>& a) {
    DedicatedServerConfig cfg = defaultDedicatedServerConfig();
    std::string error;
    applyServerSetting(cfg, "allowed-characters", settings_.get("allowed-characters"), error);
    std::vector<uint16_t> allowed = cfg.options.config.allowedCharacters;
    const auto isAllowed = [&](uint16_t id) {
        return id == 0 || allowed.empty() || std::find(allowed.begin(), allowed.end(), id) != allowed.end();
    };
    const std::string what = a.size() >= 2 ? lower(a[1]) : "";
    if (what.empty() || what == "list") {
        std::string out = "co-op characters (characters allow|deny <name>; Rynn is always allowed):\n";
        for (const CoopCharacter& ch : coopCharacters()) {
            char line[120];
            std::snprintf(line, sizeof line, "  %04x  %-20s %s\n", ch.id, ch.name, isAllowed(ch.id) ? "yes" : "no");
            out += line;
        }
        reply(out);
        return;
    }
    if (what == "all") {
        changeSetting("allowed-characters", "");
        return;
    }
    if (what != "allow" && what != "deny") {
        fail("usage: characters [allow|deny|all] [character]");
        return;
    }
    uint16_t id = 0;
    const std::string who = restWords(a, 2);
    if (!findCoopCharacter(who, id)) {
        fail("no character '" + who + "' (characters lists them)");
        return;
    }
    if (id == 0) {
        fail("Rynn is always allowed");
        return;
    }
    if (allowed.empty())
        for (const CoopCharacter& ch : coopCharacters())
            if (ch.id != 0)
                allowed.push_back(ch.id);
    allowed.erase(std::remove(allowed.begin(), allowed.end(), id), allowed.end());
    if (what == "allow")
        allowed.push_back(id);
    std::vector<std::string> names;
    bool all = true;
    for (const CoopCharacter& ch : coopCharacters())
        if (ch.id != 0) {
            if (std::find(allowed.begin(), allowed.end(), ch.id) != allowed.end())
                names.push_back(ch.name);
            else
                all = false;
        }
    if (names.empty())
        names.push_back("Rynn"); // only Rynn
    changeSetting("allowed-characters", all ? std::string() : joinList(names));
}

void ServerHost::cmdMods(const std::vector<std::string>& a) {
    const std::string what = a.size() >= 2 ? lower(a[1]) : "";
    if (what.empty() || what == "list" || what == "rescan") {
        refreshCatalog();
        HostSnapshot c;
        {
            std::lock_guard<std::mutex> l(snapMutex_);
            c = catalog_;
        }
        std::string out = "mod packs in '" + settings_.get("mods-folder") + "' (mods require|optional <id>):\n";
        for (const auto& m : c.modPacks) {
            char line[400];
            if (!m.error.empty())
                std::snprintf(line, sizeof line, "  %-24s cannot be read: %s\n", m.file.c_str(), m.error.c_str());
            else
                std::snprintf(line, sizeof line, "  %-20s %-30s %-8s %s%s%s\n", m.id.c_str(), m.name.c_str(),
                              m.version.c_str(), m.required ? "required" : "optional",
                              m.campaign.empty() ? "" : ", campaign ", m.campaign.c_str());
            out += line;
        }
        if (c.modPacks.empty())
            out += "  (none)\n";
        reply(out);
        return;
    }
    if (what != "require" && what != "optional") {
        fail("usage: mods [require|optional|rescan] [pack id]");
        return;
    }
    if (a.size() < 3) {
        fail("usage: mods " + what + " <pack id>");
        return;
    }
    DedicatedServerConfig cfg = defaultDedicatedServerConfig();
    std::string error;
    applyServerSetting(cfg, "required-mods", settings_.get("required-mods"), error);
    std::vector<std::string> list = cfg.options.requiredMods;
    const std::string id = a[2];
    const auto it = std::find_if(list.begin(), list.end(), [&](const std::string& s) { return lower(s) == lower(id); });
    if (what == "require") {
        if (it != list.end()) {
            fail(id + " is already required");
            return;
        }
        list.push_back(id);
    } else {
        if (it == list.end()) {
            fail(id + " is not in required-mods");
            return;
        }
        list.erase(it);
    }
    changeSetting("required-mods", joinList(list));
}

void ServerHost::cmdSaves(const std::vector<std::string>& a) {
    const std::string what = a.size() >= 2 ? lower(a[1]) : "";
    const std::string campaign = chosenCampaign();
    const SaveStore store = saveStore();
    std::string error;
    if (what.empty() || what == "list") {
        refreshSaves();
        const std::vector<SaveInfo> saves = store.list(campaign, error);
        std::string out = "co-op saves of " + campaignFolder(campaign) + " in '" + settings_.get("saves-folder") +
                          "' (newest first" + (launchSaveName_.empty() ? "" : "; > = the next match starts from it") +
                          "):\n";
        for (const SaveInfo& s : saves) {
            char line[512];
            std::snprintf(line, sizeof line, "%s %-32s %-30s %s  %s\n", s.name == launchSaveName_ ? ">" : " ",
                          s.name.c_str(), s.level.c_str(), s.date.c_str(), s.players.c_str());
            out += line;
        }
        if (saves.empty())
            out += std::string("  (none yet") +
                   (settings_.get("server-saves") == "yes" ? "; saves the world owner's game sends arrive here" : "") +
                   ")\n";
        reply(out);
        return;
    }
    if (what == "fresh") {
        launchSaveName_.clear();
        if (server_)
            server_->setLaunchSave({}, "", "");
        reply("the next co-op match starts from its level");
        return;
    }
    if (a.size() < 3) {
        fail("usage: saves " + what + " <name>");
        return;
    }
    if (what == "launch") {
        std::vector<uint8_t> data;
        SaveInfo info;
        if (!store.read(campaign, restWords(a, 2), data, info, error)) {
            fail(error);
            return;
        }
        launchSaveName_ = info.name;
        launchSaveCampaign_ = campaignFolder(campaign);
        launchSaveFolder_ = settings_.get("saves-folder");
        if (server_)
            server_->setLaunchSave(std::move(data), info.level, info.label);
        const bool coop = settings_.get("mode") == "coop" || settings_.get("mode") == "co-op";
        reply("the next co-op match starts from the save '" + info.name + "' (" + info.level + ")" +
              (coop ? "" : "; set the game type to co-op (mode coop) to play it") +
              (server_ && server_->phase() != MatchPhase::Lobby ? "; it applies when this match is over" : ""));
    } else if (what == "delete") {
        const std::string name = restWords(a, 2);
        if (!store.remove(campaign, name, error)) {
            fail(error);
            return;
        }
        if (name == launchSaveName_)
            cmdSaves({"saves", "fresh"});
        reply("deleted the save '" + name + "'");
    } else if (what == "rename") {
        const std::string to = restWords(a, 3);
        if (!store.rename(campaign, a[2], to, error)) {
            fail(error);
            return;
        }
        if (a[2] == launchSaveName_)
            launchSaveName_ = to;
        reply("renamed the save '" + a[2] + "' to '" + to + "'");
    } else if (what == "import") {
        std::string name;
        unsigned keep = 50;
        {
            DedicatedServerConfig cfg = defaultDedicatedServerConfig();
            applyServerSetting(cfg, "saves-max", settings_.get("saves-max"), error);
            keep = cfg.savesMax;
        }
        if (!store.import(campaign, restWords(a, 2), keep, name, error)) {
            fail(error);
            return;
        }
        reply("imported the save as '" + name + "'");
    } else {
        fail("usage: saves [launch|fresh|delete|rename|import] [name] [new name or file]");
        return;
    }
    refreshSaves();
}

void ServerHost::cmdGet(const std::vector<std::string>& a) {
    if (a.size() >= 2) {
        const SettingInfo* s = findSetting(a[1]);
        if (!s) {
            fail("unknown setting '" + a[1] + "' (get lists the settings)");
            return;
        }
        // The password is never shown or logged (the reply goes to the log file too); server.ini holds it.
        const std::string v = s->kind != SettingKind::Secret  ? settings_.get(s->key)
                              : settings_.get(s->key).empty() ? "(none)"
                                                              : "(set)";
        reply(std::string(s->key) + " = " + v + "  (a change applies " + applyText(s->apply) + ")\n  " + s->help);
        return;
    }
    std::string out = "settings (set <setting> <value> changes one; help <setting> explains it):\n";
    for (const SettingInfo& s : serverSettings()) {
        std::string v = settings_.get(s.key);
        if (s.kind == SettingKind::Secret && !v.empty())
            v = "(set)";
        char line[300];
        std::snprintf(line, sizeof line, "  %-16s = %-28s applies %s\n", s.key, v.c_str(), applyText(s.apply));
        out += line;
    }
    reply(out);
}

bool ServerHost::cmdSave(const std::vector<std::string>& a) {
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
#ifndef _WIN32
    // The file can hold the password: a new one is for its owner only, and an existing one keeps the mode the admin
    // gave it (the systemd setup needs a root owned file the service account can read).
    {
        struct stat old{};
        const mode_t mode = ::stat(p.c_str(), &old) == 0 ? old.st_mode & 0777 : 0600;
        ::unlink(tmp.c_str());
        const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
        const bool ready = fd >= 0 && ::fchmod(fd, mode) == 0;
        if (fd >= 0)
            ::close(fd);
        if (!ready) {
            fail("cannot write " + common::utf8FromPath(tmp));
            return false;
        }
    }
#endif
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out) {
            fail("cannot write " + common::utf8FromPath(tmp));
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, p, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        fail("cannot write " + path);
        return false;
    }
    savedSettings_ = settings_;
    configPath_ = path;
    reply("settings saved to " + path);
    return true;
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
    applyLiveSettings();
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
