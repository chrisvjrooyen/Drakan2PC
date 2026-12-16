#include "net/ServerConfig.h"

#include "net/ArenaMaps.h"
#include "net/CampaignLevels.h"
#include "net/GameModes.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace drakan::net {

namespace {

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

bool parseUint(const std::string& s, unsigned long long maxValue, unsigned long long& out, int base = 10) {
    if (s.empty() || s[0] == '-' || s[0] == '+')
        return false;
    char* end = nullptr;
    out = std::strtoull(s.c_str(), &end, base);
    return end != s.c_str() && *end == '\0' && out <= maxValue;
}

bool parseFloat(const std::string& s, float& out) {
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end == s.c_str() || *end != '\0')
        return false;
    out = static_cast<float>(v);
    return true;
}

bool parseBool(const std::string& s, bool& out) {
    std::string v = s;
    std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (v == "1" || v == "yes" || v == "true" || v == "on") {
        out = true;
        return true;
    }
    if (v == "0" || v == "no" || v == "false" || v == "off") {
        out = false;
        return true;
    }
    return false;
}

const char* modeText(MatchMode m) {
    return m == MatchMode::Coop ? "co-op" : m == MatchMode::TeamDeathmatch ? "team deathmatch" : "deathmatch";
}

} // namespace

DedicatedServerConfig defaultDedicatedServerConfig() {
    DedicatedServerConfig cfg;
    applyDrakanPvpTuning(cfg.options);
    cfg.options.autoStartPlayers = 2;
    cfg.options.startWhenAllReady = true; // nobody can press Start Match on a dedicated server
    return cfg;
}

bool serverSettingIsSwitch(const std::string& key) {
    return normalKey(key) == "host-kick";
}

bool applyServerSetting(DedicatedServerConfig& cfg, const std::string& rawKey, const std::string& rawValue,
                        std::string& error) {
    const std::string key = normalKey(rawKey);
    const std::string& value = rawValue; // server.ini trims; quotes there keep spaces at the ends
    ServerOptions& opt = cfg.options;
    unsigned long long v = 0;
    const auto bad = [&](const std::string& why) {
        // The password is never echoed (the error reaches the console and the log file).
        error = "bad " + key + (key == "password" ? std::string() : " '" + value + "'") +
                (why.empty() ? std::string() : " (" + why + ")");
        return false;
    };
    if (value.empty()) {
        // server.ini lists every key; an empty value keeps the default.
        static const char* const kKnown[] = {
            "port",         "bind",         "name",       "password",      "max-players", "mode",
            "level",        "maps",         "frag-limit", "time-limit",    "auto-start",  "tick-rate",
            "profile-hash", "damage-scale", "respawn-ms", "max-hit-range", "game-mode",   "start-countdown",
            "results-sec",  "status-sec",   "log",        "mods",          "ready-start", "lobby-countdown",
            "host-kick",    "command-file"};
        for (const char* k : kKnown)
            if (key == k)
                return true;
        error = "unknown setting '" + key + "'";
        return false;
    }
    if (key == "port") {
        if (!parseUint(value, 65535, v))
            return bad("0..65535");
        cfg.port = static_cast<uint16_t>(v);
    } else if (key == "bind") {
        cfg.bindAddress = value;
    } else if (key == "name") {
        opt.config.serverName = value.substr(0, kMaxServerNameLength);
    } else if (key == "password") {
        if (value.size() > kMaxPasswordLength)
            return bad("at most " + std::to_string(kMaxPasswordLength) + " characters");
        opt.password = value;
    } else if (key == "max-players") {
        if (!parseUint(value, kMaxPlayers, v) || v < 1)
            return bad("1.." + std::to_string(kMaxPlayers));
        opt.config.maxPlayers = static_cast<uint8_t>(v);
    } else if (key == "mode") {
        if (value == "dm" || value == "deathmatch")
            opt.config.mode = MatchMode::Deathmatch;
        else if (value == "tdm" || value == "team-deathmatch")
            opt.config.mode = MatchMode::TeamDeathmatch;
        else if (value == "coop" || value == "co-op")
            opt.config.mode = MatchMode::Coop;
        else
            return bad("dm, tdm or coop");
    } else if (key == "level") {
        if (value.size() > kMaxLevelLength)
            return bad("at most " + std::to_string(kMaxLevelLength) + " characters");
        opt.config.level = value;
    } else if (key == "maps") {
        cfg.mapFiles.push_back(value);
    } else if (key == "frag-limit") {
        if (!parseUint(value, 65535, v))
            return bad("0..65535");
        opt.config.fragLimit = static_cast<uint16_t>(v);
    } else if (key == "time-limit") {
        if (!parseUint(value, 65535, v))
            return bad("0..65535 seconds");
        opt.config.timeLimitSec = static_cast<uint16_t>(v);
    } else if (key == "auto-start") {
        if (!parseUint(value, kMaxPlayers, v))
            return bad("0.." + std::to_string(kMaxPlayers));
        opt.autoStartPlayers = static_cast<uint8_t>(v);
    } else if (key == "tick-rate") {
        if (!parseUint(value, 240, v) || v < 1)
            return bad("1..240");
        cfg.tickRate = static_cast<unsigned>(v);
    } else if (key == "profile-hash") {
        if (!parseUint(value, ~0ULL, v, 16))
            return bad("hex");
        opt.profileHash = v;
    } else if (key == "damage-scale") {
        float f = 0;
        if (!parseFloat(value, f) || !(f >= 0.1f && f <= 100.0f))
            return bad("0.1..100");
        opt.damageScale = f;
    } else if (key == "respawn-ms") {
        if (!parseUint(value, 60000, v) || v < 500)
            return bad("500..60000");
        opt.config.respawnDelayMs = static_cast<uint16_t>(v);
    } else if (key == "max-hit-range") {
        float f = 0;
        if (!parseFloat(value, f) || !std::isfinite(f)) // NaN would switch the range check off
            return bad("");
        opt.maxHitRange = f;
    } else if (key == "game-mode") {
        cfg.gameMode = value;
    } else if (key == "start-countdown") {
        if (!parseUint(value, 60, v))
            return bad("0..60 seconds");
        opt.startCountdownMs = static_cast<uint32_t>(v) * 1000u;
        cfg.startCountdownGiven = true;
    } else if (key == "lobby-countdown") {
        if (!parseUint(value, 60, v))
            return bad("0..60 seconds");
        opt.lobbyCountdownMs = static_cast<uint32_t>(v) * 1000u;
    } else if (key == "results-sec") {
        if (!parseUint(value, 600, v) || v < 1)
            return bad("1..600");
        opt.resultsDurationMs = static_cast<uint32_t>(v) * 1000u;
    } else if (key == "host-kick") {
        if (!parseBool(value, opt.hostKick))
            return bad("yes or no");
    } else if (key == "ready-start") {
        if (!parseBool(value, opt.startWhenAllReady))
            return bad("yes or no");
    } else if (key == "status-sec") {
        if (!parseUint(value, 3600, v))
            return bad("0..3600");
        cfg.statusSec = static_cast<unsigned>(v);
    } else if (key == "log") {
        cfg.logFile = value;
    } else if (key == "command-file") {
        cfg.commandFile = value;
    } else if (key == "mods") {
        if (value.size() > kMaxModsLength)
            return bad("at most " + std::to_string(kMaxModsLength) + " characters");
        opt.mods = value;
    } else {
        error = "unknown setting '" + key + "'";
        return false;
    }
    return true;
}

bool applyServerConfigText(DedicatedServerConfig& cfg, const std::string& text, const std::string& origin,
                           std::vector<std::string>& errors) {
    const size_t before = errors.size();
    std::istringstream in(text);
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        if (lineNo == 1 && line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF)
            line.erase(0, 3); // a UTF-8 byte order mark (Notepad)
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#' || t[0] == ';' || t[0] == '[')
            continue;
        const size_t eq = t.find('=');
        const std::string where = origin + ":" + std::to_string(lineNo) + ": ";
        if (eq == std::string::npos) {
            errors.push_back(where + "expected key = value");
            continue;
        }
        const std::string key = trim(t.substr(0, eq));
        std::string value = trim(t.substr(eq + 1));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
            value = value.substr(1, value.size() - 2);
        if (normalKey(key) == "config") {
            errors.push_back(where + "a config file cannot name another one");
            continue;
        }
        std::string error;
        if (!applyServerSetting(cfg, key, value, error))
            errors.push_back(where + error);
    }
    return errors.size() == before;
}

bool finalizeServerConfig(DedicatedServerConfig& cfg, const std::vector<MapDefinitions>& extraMaps,
                          std::vector<std::string>& notes, std::string& error) {
    ServerOptions& opt = cfg.options;
    if (!cfg.startCountdownGiven && (opt.autoStartPlayers > 0 || opt.startWhenAllReady))
        opt.startCountdownMs = 5000; // the console `start` and the lobby show a countdown like the listen server's

    // Multiplayer maps and modes: the built-in list, then the extra files (a later definition of an id wins).
    ArenaCatalog maps;
    ModeCatalog modes;
    std::vector<std::string> errors;
    maps.add(builtinArenaText(), "built-in", &errors);
    modes.add(builtinArenaText(), "built-in", &errors);
    for (const MapDefinitions& m : extraMaps) {
        maps.add(m.text, m.origin, &errors);
        modes.add(m.text, m.origin, &errors);
    }
    for (const std::string& e : errors)
        notes.push_back("maps: " + e);
    opt.modes = modes.modes();

    const bool coop = opt.config.mode == MatchMode::Coop;
    const ModeDef* mode = nullptr;
    if (!cfg.gameMode.empty()) {
        if (coop) {
            error = "game-mode '" + cfg.gameMode + "' is for deathmatch maps, not co-op";
            return false;
        }
        mode = modes.find(cfg.gameMode);
        if (!mode) {
            error = "unknown game-mode '" + cfg.gameMode + "'";
            return false;
        }
        applyModeToConfig(*mode, opt.config);
        notes.push_back("game mode '" + mode->id + "' (" + mode->name + "): score_kill " +
                        std::to_string(mode->scoreKill) + ", score_death " + std::to_string(mode->scoreDeath) +
                        ", limit " + std::to_string(mode->fragLimit) + ", " + std::to_string(mode->teamCount()) +
                        " teams, " + std::to_string(mode->objectives.size()) + " objectives");
    }

    if (coop) {
        // The campaign together: no arena, no rotation ("Next map" replays the level), a level every client has.
        opt.rotation.clear();
        opt.hasArena = false;
        const std::string given = opt.config.level;
        if (given.empty()) {
            opt.config.level = defaultCoopLevel();
        } else if (const std::string level = resolveCampaignLevel(given); !level.empty()) {
            opt.config.level = level;
        } else if (maps.find(given)) {
            error = "'" + given + "' is a multiplayer map; co-op plays a campaign level (for example 1A or Surdana)";
            return false;
        } else {
            notes.push_back("level '" + given +
                            "' is not a disc campaign level: every player needs the mod pack that adds it");
        }
        notes.push_back("co-op campaign from '" + opt.config.level + "'");
        return true;
    }

    opt.rotation = maps.arenas(); // "Next map" on the results screen walks through the whole list
    const auto fits = [&](const ArenaDef& a) {
        return mode ? modeFitsArena(*mode, a)
                    : (opt.config.mode == MatchMode::TeamDeathmatch ? a.teamDeathmatch : a.deathmatch);
    };
    const ArenaDef* arena = nullptr;
    if (opt.config.level.empty()) {
        for (const ArenaDef& a : maps.arenas())
            if (fits(a)) {
                arena = &a;
                break;
            }
        if (!arena) {
            error = std::string("no multiplayer map fits ") +
                    (mode ? "game mode '" + mode->id + "'" : modeText(opt.config.mode));
            return false;
        }
    } else {
        arena = maps.find(opt.config.level);
        if (!arena && !resolveCampaignLevel(opt.config.level).empty())
            opt.config.level = resolveCampaignLevel(opt.config.level); // a disc level with its campaign stripped
    }
    if (arena) {
        if (!fits(*arena)) {
            std::string why;
            if (mode)
                modeFitsArena(*mode, *arena, &why);
            error = "map '" + arena->name + "' does not fit " +
                    (mode ? "game mode '" + mode->id + "': " + why : std::string(modeText(opt.config.mode)));
            return false;
        }
        opt.hasArena = true;
        opt.arena = *arena;
        opt.config.level = arena->name;
        if (!(mode && mode->startHealth))
            opt.config.startHealth = arena->startHealth;
        opt.config.maxPlayers = std::min<uint8_t>(opt.config.maxPlayers, arena->maxPlayers);
        notes.push_back("multiplayer map '" + arena->name + "' (" + arena->level +
                        "): " + std::to_string(arena->spawns.size()) + " spawn points, " +
                        std::to_string(arena->pickups.size()) + " pickups");
    } else {
        notes.push_back("level '" + opt.config.level + "' is not a multiplayer map: players spawn where it puts them");
    }
    return true;
}

} // namespace drakan::net
