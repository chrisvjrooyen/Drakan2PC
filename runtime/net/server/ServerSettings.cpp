#include "ServerSettings.h"

#include "ModFolder.h"
#include "common/Path.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <set>
#include <sstream>

namespace drakan::server {

namespace {

using K = SettingKind;
using A = SettingApply;

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
        ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
        --e;
    return s.substr(b, e - b);
}

std::string normalKey(std::string key) {
    key = trim(key);
    while (!key.empty() && key.front() == '-')
        key.erase(key.begin());
    for (char& c : key)
        c = c == '_' ? '-' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return key;
}

std::vector<std::string> splitList(const std::string& text) {
    std::vector<std::string> out;
    std::string item;
    std::istringstream in(text);
    while (std::getline(in, item, ','))
        if (const std::string t = trim(item); !t.empty())
            out.push_back(t);
    return out;
}

// One line of a server.ini text: the key of a `key = value` line, empty for comments, headings and blank lines.
std::string lineKey(const std::string& line) {
    std::string t = trim(line);
    if (t.size() >= 3 && static_cast<unsigned char>(t[0]) == 0xEF && static_cast<unsigned char>(t[1]) == 0xBB &&
        static_cast<unsigned char>(t[2]) == 0xBF)
        t = trim(t.substr(3));
    if (t.empty() || t[0] == '#' || t[0] == ';' || t[0] == '[')
        return {};
    const size_t eq = t.find('=');
    return eq == std::string::npos ? std::string() : normalKey(t.substr(0, eq));
}

void addComment(std::string& out, const std::string& text) {
    // Wraps the help at ~110 columns as `# ` lines.
    std::istringstream words(text);
    std::string word, line;
    while (words >> word) {
        if (!line.empty() && line.size() + 1 + word.size() > 110) {
            out += "# " + line + "\n";
            line.clear();
        }
        line += (line.empty() ? "" : " ") + word;
    }
    if (!line.empty())
        out += "# " + line + "\n";
}

} // namespace

const std::vector<SettingInfo>& serverSettings() {
    static const std::vector<SettingInfo> kSettings = {
        {"theme", "Window theme", "Appearance", K::Theme, A::Now, "retro",
         "Retro uses Order of the Flame styling. GitHub Pages follows the Drakan PC site. This only affects the "
         "server window."},
        {"game-folder", "Game folder", "Game", K::Folder, A::Now, "",
         "The folder of the Drakan PC game (the one with drakan.exe). Setup takes the disc image, the mods folder and "
         "the player's map pack (mp_maps.ini) from it. The server never runs or reads the game itself."},
        {"iso", "Disc image", "Game", K::File, A::Now, "",
         "The game's disc image (.iso). Setup reads only its SYSTEM.CNF to tell which disc it is (PAL or USA) for "
         "the required disc profile; the server never reads anything else on it."},
        {"port", "Port", "Network", K::Number, A::Restart, "47800",
         "UDP port. Players type the server's address and this port in Multiplayer > Join Game > Add Server (for "
         "example 192.168.1.20:47800). The game's LAN list finds servers on ports 47800 to 47809."},
        {"bind", "Network card address", "Network", K::Text, A::Restart, "",
         "Listen on one IPv4 address of this PC only (empty = every network card)."},
        {"name", "Server name", "Network", K::Text, A::Now, "Drakan Server",
         "The name shown in the game's server list (up to 32 characters). A change shows at once."},
        {"password", "Password", "Network", K::Secret, A::Now, "",
         "Players must type this to join (empty = open, up to 24 characters). A change applies at once to new joins; "
         "players already in stay. It is not encryption: play over a LAN or a private VPN."},
        {"max-players", "Player slots", "Network", K::Number, A::Now, "8",
         "How many players may join, 1 to 16. A change applies at once (never below the players already in)."},
        {"mode", "Game type", "What to play", K::Mode, A::NextMatch, "dm",
         "coop = the campaign together, dm = deathmatch, tdm = team deathmatch."},
        {"teams", "Number of teams", "What to play", K::Number, A::NextMatch, "2",
         "Standard team deathmatch uses 2, 3 or 4 teams. Allow at least one player slot per team. A custom mode sets "
         "its own team count."},
        {"arena-group", "Arena group", "What to play", K::ArenaGroup, A::NextMatch, "all",
         "All maps, or one Order of the Flame group from a selected map pack. Air plays Dragon's Duel. Ground uses "
         "foot combat. Master plays Dragon Master. A map rotation can narrow the group further."},
        {"campaign", "Co-op campaign", "What to play", K::Campaign, A::NextMatch, "",
         "Co-op: the campaign to play. Empty = the disc's own campaign; else the campaign id of a mod pack in the mods "
         "folder (campaigns lists them). Every player needs that pack."},
        {"level", "Level or map", "What to play", K::Level, A::NextMatch, "",
         "Co-op: the campaign level to start from, as a code (1A, 3B, 8), a place (Surdana) or the full name. "
         "Deathmatch: a multiplayer map name or id. Empty = the campaign's first level, or the first map that fits "
         "the game type."},
        {"map-rotation", "Map rotation", "What to play", K::MapList, A::Now, "",
         "The multiplayer maps that may be played, in order, comma separated (names or ids). Next map, the map vote "
         "and nextmap only offer these, and level only accepts these. Empty = every map that fits the game type."},
        {"maps", "Map packs", "What to play", K::File, A::NextMatch, "",
         "Choose mp_maps.ini files or mod packs (ZIP or folder) with maps/*.ini. Players need these packs for "
         "versus matches. Repeat the line in server.ini or separate paths with commas here."},
        {"game-mode", "Custom game mode", "What to play", K::GameMode, A::NextMatch, "",
         "A custom game mode id from the built-in list or a map pack (deathmatch only), for example a capture or a "
         "lives mode. Empty = a standard match. It also sets the limits it names."},
        {"frag-limit", "Kills to win", "Match rules", K::Number, A::Now, "20",
         "Kills that win a deathmatch, 0 = no limit. A change applies at once (lowered below the leader's score, it "
         "ends the match). Co-op ignores it."},
        {"time-limit", "Match length (seconds)", "Match rules", K::Number, A::Now, "600",
         "Seconds a deathmatch lasts, 0 = no limit. A change applies at once, counted from the match start. Co-op "
         "ignores it."},
        {"damage-scale", "Damage multiplier", "Match rules", K::Decimal, A::Now, "3",
         "Multiplier on the damage of accepted hits (0.1 to 100). A change applies at once."},
        {"respawn-ms", "Respawn delay (ms)", "Match rules", K::Number, A::Now, "3000",
         "Milliseconds before a fallen player comes back (500 to 60000). A change applies at once."},
        {"friendly-fire", "Friendly fire", "Match rules", K::Switch, A::Now, "no",
         "Team deathmatch: team mates can hurt each other (yes / no). A change applies at once."},
        {"max-hit-range", "Melee reach check", "Match rules", K::Decimal, A::Now, "900",
         "The farthest two players may be apart for a sword hit to count, in game units (0 or less = no check)."},
        {"allowed-characters", "Allowed characters", "Match rules", K::CharacterList, A::Now, "",
         "Co-op: the characters players may pick in the lobby, comma separated (names or ids; characters lists them). "
         "Empty = all. Rynn is always allowed: a player on another character plays as Rynn and is told why."},
        {"required-mods", "Required mod packs", "Match rules", K::ModList, A::Now, "",
         "Mod pack ids every player must have turned on, comma separated (mods lists the packs in the mods folder). "
         "A player without one is refused with a message naming it. A co-op campaign's pack is always required."},
        {"ready-start", "Start when all are ready", "Starting a match", K::Switch, A::Now, "yes",
         "Start the match once every connected player pressed Ready (yes / no)."},
        {"auto-start", "Start at this many players", "Starting a match", K::Number, A::Now, "2",
         "Start the match once this many players are connected, after the lobby countdown (0 = never)."},
        {"lobby-countdown", "Lobby countdown (seconds)", "Starting a match", K::Number, A::Now, "5",
         "Countdown of the automatic start above, 0 to 60 seconds."},
        {"start-countdown", "Start countdown (seconds)", "Starting a match", K::Number, A::Now, "5",
         "Countdown once a match is starting, 0 to 60 seconds."},
        {"results-sec", "Results screen (seconds)", "Starting a match", K::Number, A::Now, "15",
         "How long the results screen stays up before the lobby returns, 1 to 600 seconds."},
        {"host-kick", "Longest player may kick", "Starting a match", K::Switch, A::Now, "no",
         "Let the player connected the longest kick others and choose Back to lobby, Next map or Rematch on the "
         "results screen (yes / no)."},
        {"keep-running", "Keep the match running", "Starting a match", K::Switch, A::Now, "no",
         "The match keeps running when the last player leaves, and after the results the next match starts on its "
         "own (on the next map of the rotation), with or without players (yes / no)."},
        {"start-empty", "Start a match at server start", "Starting a match", K::Switch, A::Restart, "no",
         "Start the first match as soon as the server starts, with nobody connected; players who join later drop into "
         "the running match (yes / no). Use with keep-running for a server that is always in a match."},
        {"server-saves", "Keep co-op saves on the server", "Co-op saves", K::Switch, A::Now, "yes",
         "Co-op: the world owner's saves are sent to the server and kept in the saves folder, so the party can start "
         "a later match from one (saves) (yes / no)."},
        {"saves-folder", "Saves folder", "Co-op saves", K::Folder, A::Now, "saves",
         "Where the server keeps co-op saves (one folder per campaign)."},
        {"saves-max", "Saves kept per campaign", "Co-op saves", K::Number, A::Now, "50",
         "How many uploaded saves the server keeps per campaign, 1 to 1000; the oldest go first (saves renamed or "
         "imported by the admin and the one the next match starts from stay)."},
        {"log", "Log file", "Admin", K::File, A::Now, "",
         "Also write everything the server log shows to this file (empty = no file)."},
        {"status-sec", "Player table every (seconds)", "Admin", K::Number, A::Now, "0",
         "Print the player table to the log every N seconds (0 = only when you ask for it)."},
        {"command-file", "Command file", "Admin", K::File, A::Now, "",
         "For a server without a console (a service): console commands written to this file, one per line, are run "
         "and the file is emptied. Empty = off. Whoever may write the file can run the server, so keep it in the "
         "server's own folder."},
        {"tick-rate", "Server ticks per second", "Admin", K::Number, A::Restart, "30",
         "How often the server updates the match, 1 to 240 (30 is plenty)."},
        {"profile-hash", "Required disc profile", "Admin", K::DiscProfile, A::Now, "",
         "Only accept players whose game was built from this disc: pal, usa, or a profile hash in hex (empty or any = "
         "accept every disc)."},
        {"mods-folder", "Mods folder", "Admin", K::Folder, A::Now, "mods",
         "The folder with the mod packs (zip files or folders) the server lists for required-mods and campaign. Only "
         "each pack's manifest is read."},
        {"mods", "Mod packs shown", "Admin", K::ModList, A::Now, "",
         "Mod pack names shown in server lists, comma separated, so players know what to install (empty = the "
         "required mod packs; at most 96 characters)."},
        {"setup-done", "Setup finished", "Admin", K::Switch, A::Now, "no",
         "no = the window and the console open the first-time setup (game folder, disc, mod and map packs) before the "
         "server starts. Setup sets it to yes; DrakanServer --setup runs it again."},
    };
    return kSettings;
}

const SettingInfo* findSetting(const std::string& key) {
    const std::string k = normalKey(key);
    for (const SettingInfo& s : serverSettings())
        if (k == s.key)
            return &s;
    return nullptr;
}

const char* applyText(SettingApply a) {
    return a == SettingApply::Now ? "now" : a == SettingApply::NextMatch ? "next match" : "restart";
}

std::string ServerSettings::get(const std::string& key) const {
    const SettingInfo* s = findSetting(key);
    if (!s)
        return {};
    if (std::string(s->key) == "maps") {
        std::string out;
        for (const std::string& m : maps_)
            out += (out.empty() ? "" : ", ") + m;
        return out;
    }
    const auto it = values_.find(s->key);
    return it == values_.end() ? s->defaultValue : it->second;
}

bool ServerSettings::isSet(const std::string& key) const {
    const SettingInfo* s = findSetting(key);
    if (!s)
        return false;
    return std::string(s->key) == "maps" ? !maps_.empty() : values_.count(s->key) != 0;
}

bool ServerSettings::set(const std::string& key, const std::string& value, std::string& error) {
    const SettingInfo* s = findSetting(key);
    if (!s) {
        error = "unknown setting '" + key + "' (type `get` to list them)";
        return false;
    }
    if (value.find_first_of("\r\n") != std::string::npos) {
        error = "a value cannot span lines";
        return false;
    }
    if (std::string(s->key) == "maps")
        maps_ = splitList(value);
    else if (value.empty())
        values_.erase(s->key); // back to the default
    else
        values_[s->key] = value;
    return true;
}

bool ServerSettings::applyCommandLine(const std::vector<std::pair<std::string, std::string>>& options,
                                      std::string& error) {
    ServerSettings trial = *this;
    net::DedicatedServerConfig cfg = net::defaultDedicatedServerConfig();
    bool replaceMaps = true;
    for (const auto& [key, value] : options) {
        if (!net::applyServerSetting(cfg, key, value, error)) {
            error = "--" + key + ": " + error;
            return false;
        }
        if (normalKey(key) == "maps") {
            if (replaceMaps)
                trial.maps_.clear();
            replaceMaps = false;
            if (value.find_first_of("\r\n") != std::string::npos) {
                error = "--maps: a path cannot span lines";
                return false;
            }
            if (!value.empty())
                trial.maps_.push_back(value);
        } else if (!trial.set(key, value, error))
            return false;
    }
    *this = std::move(trial);
    return true;
}

bool ServerSettings::loadText(const std::string& text, const std::string& origin, std::vector<std::string>& errors) {
    // Checked with the same parser the server always used, then taken over line by line.
    net::DedicatedServerConfig scratch = net::defaultDedicatedServerConfig();
    const bool ok = net::applyServerConfigText(scratch, text, origin, errors);
    ServerSettings next;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const std::string key = lineKey(line);
        const SettingInfo* s = key.empty() ? nullptr : findSetting(key);
        if (!s)
            continue;
        std::string value = trim(line.substr(line.find('=') + 1));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
            value = value.substr(1, value.size() - 2);
        if (value.empty())
            continue; // an empty value keeps the default
        if (std::string(s->key) == "maps")
            next.maps_.push_back(value);
        else
            next.values_[s->key] = value;
    }
    if (!ok)
        return false;
    *this = std::move(next);
    return true;
}

std::string iniValue(const std::string& value) {
    if (!value.empty() && (std::isspace(static_cast<unsigned char>(value.front())) ||
                           std::isspace(static_cast<unsigned char>(value.back())) || value.front() == '"'))
        return "\"" + value + "\"";
    return value;
}

std::string ServerSettings::saveText(const std::string& original) const {
    const auto valueOf = [&](const SettingInfo& s) {
        if (std::string(s.key) == "maps")
            return std::string();
        const auto it = values_.find(s.key);
        return it == values_.end() ? std::string(s.defaultValue) : it->second;
    };
    std::string out;
    if (original.empty()) {
        out += "# DrakanServer settings. Every line is `key = value`; lines starting with # are comments. A key with\n"
               "# nothing after the `=` keeps its default. Every key is also a command line option (--port 47801).\n";
        std::string group;
        for (const SettingInfo& s : serverSettings()) {
            if (group != s.group) {
                group = s.group;
                out += "\n# ---- " + group + " ----\n";
            }
            addComment(out, s.help);
            if (std::string(s.key) == "maps") {
                if (maps_.empty())
                    out += "maps =\n";
                for (const std::string& m : maps_)
                    out += "maps = " + iniValue(m) + "\n";
            } else {
                const std::string v = valueOf(s);
                out += std::string(s.key) + " =" + (v.empty() ? "" : " " + iniValue(v)) + "\n";
            }
        }
        return out;
    }
    std::set<std::string> written;
    std::istringstream in(original);
    std::string line;
    bool firstLine = true;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (firstLine && line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF)
            line.erase(0, 3);
        firstLine = false;
        const std::string key = lineKey(line);
        const SettingInfo* s = key.empty() ? nullptr : findSetting(key);
        if (!s) {
            out += line + "\n";
            continue;
        }
        if (!written.insert(s->key).second)
            continue; // a repeated key (maps) was written in full at its first line
        if (std::string(s->key) == "maps") {
            if (maps_.empty())
                out += "maps =\n";
            for (const std::string& m : maps_)
                out += "maps = " + iniValue(m) + "\n";
            continue;
        }
        const std::string v = valueOf(*s);
        out += std::string(s->key) + " =" + (v.empty() ? "" : " " + iniValue(v)) + "\n";
    }
    bool heading = false;
    for (const SettingInfo& s : serverSettings()) {
        if (written.count(s.key) || !isSet(s.key))
            continue;
        if (!heading) {
            out += "\n# ---- Added by DrakanServer ----\n";
            heading = true;
        }
        addComment(out, s.help);
        if (std::string(s.key) == "maps") {
            for (const std::string& m : maps_)
                out += "maps = " + iniValue(m) + "\n";
        } else {
            out += std::string(s.key) + " = " + iniValue(valueOf(s)) + "\n";
        }
    }
    return out;
}

bool ServerSettings::readMaps(const ReadFile& readFile, std::vector<net::MapDefinitions>& extra,
                              std::string& error) const {
    for (const std::string& f : maps_) {
        const auto path = common::pathFromUtf8(f);
        std::error_code ec;
        std::string ext = common::utf8FromPath(path.extension());
        for (char& c : ext)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext == ".zip" || std::filesystem::is_directory(path, ec)) {
            if (!readMapPack(f, extra, error)) {
                error = "cannot load the map pack " + f + ": " + error;
                return false;
            }
        } else {
            net::MapDefinitions m;
            m.origin = f;
            if (!readFile || !readFile(f, m.text)) {
                error = "cannot read the maps file " + f;
                return false;
            }
            extra.push_back(std::move(m));
        }
    }
    return true;
}

bool ServerSettings::build(net::DedicatedServerConfig& cfg, const ReadFile& readFile, std::vector<std::string>& notes,
                           std::string& error, const ScanMods& scanMods) const {
    cfg = net::defaultDedicatedServerConfig();
    for (const SettingInfo& s : serverSettings()) {
        if (std::string(s.key) == "maps") {
            for (const std::string& m : maps_)
                if (!net::applyServerSetting(cfg, "maps", m, error))
                    return false;
            continue;
        }
        const std::string v = get(s.key);
        std::string e;
        if (!v.empty() && !net::applyServerSetting(cfg, s.key, v, e)) {
            error = e;
            return false;
        }
    }
    std::vector<net::MapDefinitions> extra;
    if (!readMaps(readFile, extra, error))
        return false;
    if (scanMods)
        cfg.modPacks = scanMods(cfg.modsFolder);
    return net::finalizeServerConfig(cfg, extra, notes, error);
}

} // namespace drakan::server
