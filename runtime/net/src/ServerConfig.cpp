#include "net/ServerConfig.h"

#include "net/ArenaMaps.h"
#include "net/CampaignLevels.h"
#include "net/CoopCharacters.h"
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

std::vector<std::string> splitList(const std::string& text) {
    std::vector<std::string> out;
    std::string item;
    std::istringstream in(text);
    while (std::getline(in, item, ','))
        if (const std::string t = trim(item); !t.empty())
            out.push_back(t);
    return out;
}

std::string lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// A mod pack id or campaign id as a setting may name it: 1..64 of letters, digits, '.', '_', '-'.
bool validPackId(const std::string& s) {
    if (s.empty() || s.size() > kMaxModIdLength)
        return false;
    for (const char c : s)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '_' && c != '-')
            return false;
    return true;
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
    cfg.options.serverSaves = true;       // the dedicated server keeps the co-op saves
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
            "port",          "bind",         "name",         "password",      "max-players",  "mode",
            "level",         "maps",         "frag-limit",   "time-limit",    "auto-start",   "tick-rate",
            "profile-hash",  "damage-scale", "respawn-ms",   "max-hit-range", "game-mode",    "start-countdown",
            "results-sec",   "status-sec",   "log",          "mods",          "ready-start",  "lobby-countdown",
            "host-kick",     "command-file", "keep-running", "start-empty",   "map-rotation", "allowed-characters",
            "required-mods", "mods-folder",  "campaign",     "server-saves",  "saves-folder", "saves-max",
            "friendly-fire", "game-folder",  "iso",          "setup-done",    "teams",        "arena-group",
            "theme"};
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
    } else if (key == "teams") {
        if (!parseUint(value, kMaxTeams, v) || v < 2)
            return bad("2..4");
        opt.config.teams = static_cast<uint8_t>(v);
    } else if (key == "arena-group") {
        const auto group = lower(value);
        if (group == "all")
            cfg.arenaGroup = OotfArenaRules::None;
        else if (group == "air")
            cfg.arenaGroup = OotfArenaRules::Air;
        else if (group == "ground")
            cfg.arenaGroup = OotfArenaRules::Ground;
        else if (group == "master")
            cfg.arenaGroup = OotfArenaRules::MasterOfTheDragon;
        else
            return bad("all, air, ground or master");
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
        if (lower(value) == "any") {
            opt.profileHash = 0;
        } else if (const KnownDiscProfile* d = findKnownDiscProfile(value); d && lower(value) == lower(d->id)) {
            opt.profileHash = discProfileHash(d->serial, d->saveId);
        } else {
            if (!parseUint(value, ~0ULL, v, 16))
                return bad("any, a disc (pal, usa) or a hash in hex");
            opt.profileHash = v;
        }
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
    } else if (key == "keep-running") {
        if (!parseBool(value, opt.keepRunning))
            return bad("yes or no");
    } else if (key == "start-empty") {
        if (!parseBool(value, cfg.startEmpty))
            return bad("yes or no");
    } else if (key == "server-saves") {
        if (!parseBool(value, opt.serverSaves))
            return bad("yes or no");
    } else if (key == "friendly-fire") {
        if (!parseBool(value, opt.config.friendlyFire))
            return bad("yes or no");
    } else if (key == "map-rotation") {
        cfg.mapRotation = splitList(value);
        if (cfg.mapRotation.size() > 256)
            return bad("at most 256 maps");
    } else if (key == "allowed-characters") {
        opt.config.allowedCharacters.clear();
        for (const std::string& n : splitList(value)) {
            uint16_t id = 0;
            if (!findCoopCharacter(n, id))
                return bad("no character '" + n + "'; `characters` lists them");
            if (std::find(opt.config.allowedCharacters.begin(), opt.config.allowedCharacters.end(), id) ==
                opt.config.allowedCharacters.end())
                opt.config.allowedCharacters.push_back(id);
        }
        if (opt.config.allowedCharacters.size() > kMaxAllowedCharacters)
            return bad("too many characters");
    } else if (key == "required-mods") {
        opt.requiredMods.clear();
        for (const std::string& n : splitList(value)) {
            if (!validPackId(n))
                return bad("a mod pack id is letters, digits, '.', '_' and '-'");
            opt.requiredMods.push_back(n);
        }
        if (opt.requiredMods.size() > kMaxHelloMods)
            return bad("at most " + std::to_string(kMaxHelloMods) + " packs");
    } else if (key == "campaign") {
        if (!isDiscCampaign(value) && !validPackId(value))
            return bad("a campaign id is letters, digits, '.', '_' and '-'");
        opt.config.campaign = isDiscCampaign(value) ? std::string() : value.substr(0, kMaxCampaignIdLength);
    } else if (key == "mods-folder") {
        cfg.modsFolder = value;
    } else if (key == "saves-folder") {
        cfg.savesFolder = value;
    } else if (key == "theme") {
        // Like setup, kept by ServerSettings. Never part of the match or the network protocol.
        if (value != "retro" && value != "pages")
            return bad("retro or pages");
    } else if (key == "game-folder" || key == "iso") {
        // Setup only: where the setup looked for the mods folder, the map packs and the disc profile. The match never
        // reads the game or the disc.
    } else if (key == "setup-done") {
        bool done = false;
        if (!parseBool(value, done))
            return bad("yes or no");
    } else if (key == "saves-max") {
        if (!parseUint(value, 1000, v) || v < 1)
            return bad("1..1000");
        cfg.savesMax = static_cast<unsigned>(v);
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

const std::vector<KnownDiscProfile>& knownDiscProfiles() {
    static const std::vector<KnownDiscProfile> kProfiles = {
        {"pal", "PAL (Europe) SCES-500.06", "SCES_500.06", "SCES-50006", "BESCES-50006"},
        {"usa", "USA (NTSC-U) SCUS-97128", "SCUS_971.28", "SCUS-97128", "BASCUS-97128"},
    };
    return kProfiles;
}

uint64_t discProfileHash(const std::string& serial, const std::string& saveId) {
    uint64_t h = 1469598103934665603ull;
    for (const unsigned char c : serial + "|" + saveId) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h ? h : 1ull;
}

const KnownDiscProfile* findKnownDiscProfile(const std::string& idOrHex) {
    const std::string want = lower(trim(idOrHex));
    if (want.empty())
        return nullptr;
    unsigned long long hash = 0;
    const bool isHex = parseUint(want, ~0ULL, hash, 16);
    for (const KnownDiscProfile& d : knownDiscProfiles())
        if (want == d.id || (isHex && hash == discProfileHash(d.serial, d.saveId)))
            return &d;
    return nullptr;
}

bool isDiscCampaign(const std::string& id) {
    const std::string l = lower(trim(id));
    return l.empty() || l == "d2" || l == "drakan" || l == "disc";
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
        maps.add(m.text, m.origin, &errors, m.defaultGame);
        modes.add(m.text, m.origin, &errors);
    }
    for (const std::string& e : errors)
        notes.push_back("maps: " + e);
    opt.modes = modes.modes();

    const bool coop = opt.config.mode == MatchMode::Coop;
    const auto requirePack = [&](const std::string& id) {
        if (!validPackId(id)) {
            error = "invalid multiplayer pack id '" + id + "'";
            return false;
        }
        for (const auto& existing : opt.requiredMods)
            if (lower(existing) == lower(id))
                return true;
        if (opt.requiredMods.size() >= kMaxHelloMods) {
            error = "too many required mods to include '" + id + "' (maximum " + std::to_string(kMaxHelloMods) + ")";
            return false;
        }
        opt.requiredMods.push_back(id);
        return true;
    };
    opt.playerLimit = opt.config.maxPlayers;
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

    if (opt.config.mode == MatchMode::TeamDeathmatch && opt.config.teams > opt.config.maxPlayers) {
        error = "team deathmatch needs at least one player slot per team (raise max-players or choose fewer teams)";
        return false;
    }
    if (coop && !opt.config.campaign.empty()) {
        // A mod pack's campaign: its levels, from its start level; every player needs the pack.
        const ServerModPack* pack = nullptr;
        for (const ServerModPack& p : cfg.modPacks)
            if (!p.campaign.empty() && lower(p.campaign) == lower(opt.config.campaign))
                pack = &p;
        if (!pack) {
            error = "no campaign '" + opt.config.campaign + "' in the mods folder (`campaigns` lists them)";
            return false;
        }
        opt.config.campaign = pack->campaign;
        opt.rotation.clear();
        opt.hasArena = false;
        const std::string given = opt.config.level;
        std::string level;
        if (given.empty()) {
            level = !pack->campaignStart.empty() ? pack->campaignStart
                                                 : (pack->levels.empty() ? std::string() : pack->levels.front());
        } else {
            int matches = 0;
            for (const std::string& l : pack->levels) {
                const std::string ll = lower(l);
                const std::string want = lower(trim(given));
                // the full title, or its code / place as in "Level 9X - Name"
                const size_t dash = ll.find(" - ");
                const bool code = ll.rfind("level ", 0) == 0 && dash != std::string::npos &&
                                  (ll.substr(6, dash - 6) == want || ll.substr(dash + 3) == want);
                if (ll == want) {
                    level = l;
                    matches = 1;
                    break;
                }
                if (code) {
                    level = l;
                    ++matches;
                }
            }
            if (matches != 1) {
                error = "'" + given + "' is not a level of the campaign '" + pack->campaign + "' (`levels` lists them)";
                return false;
            }
        }
        if (level.empty() || level.size() > kMaxLevelLength) {
            error = "the campaign '" + pack->campaign + "' names no start level";
            return false;
        }
        opt.config.level = level;
        if (!requirePack(pack->id))
            return false;
        notes.push_back("co-op campaign '" + (pack->campaignName.empty() ? pack->campaign : pack->campaignName) +
                        "' from '" + level + "' (mod pack " + pack->id + ")");
        return true;
    }

    const auto levelText = lower(trim(opt.config.level));
    if (levelText == "level 6 - transition to desert" || levelText == "transition to desert") {
        error = "Transition to Desert has no disc level file. Use 6 for Valley of the Fallen.";
        return false;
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

    // "Next map" on the results screen and the vote walk through the rotation: the admin's map-rotation (only those
    // maps may be played) or the whole list.
    opt.config.campaign.clear(); // switching from a campaign pack to an arena does not launch that campaign
    for (const auto& m : extraMaps)
        if (!m.packId.empty() && !requirePack(m.packId))
            return false;
    const auto inGroup = [&](const ArenaDef& a) {
        return a.supportsOotfRules(a.ootfRules) && a.supportsOotfRules(cfg.arenaGroup);
    };
    opt.autoRotateArena = cfg.arenaGroup != OotfArenaRules::None;
    opt.rotation.clear();
    if (cfg.mapRotation.empty()) {
        for (const auto& a : maps.arenas())
            if (inGroup(a))
                opt.rotation.push_back(a);
        if (opt.autoRotateArena)
            std::stable_sort(opt.rotation.begin(), opt.rotation.end(),
                             [](const auto& a, const auto& b) { return a.ootfOrder < b.ootfOrder; });
    } else {
        for (const std::string& n : cfg.mapRotation) {
            const ArenaDef* a = maps.find(n);
            if (!a) {
                error = "map-rotation: no multiplayer map '" + n + "' (`maps` lists them)";
                return false;
            }
            if (inGroup(*a) && std::none_of(opt.rotation.begin(), opt.rotation.end(),
                                            [&](const ArenaDef& r) { return r.id == a->id; }))
                opt.rotation.push_back(*a);
        }
    }
    const auto fits = [&](const ArenaDef& a) { return matchFitsArena(opt.config, mode, a); };
    const ArenaDef* arena = nullptr;
    if (opt.autoRotateArena && opt.rotation.empty()) {
        error = "no maps in the selected arena-group (check maps and map-rotation)";
        return false;
    }
    if (!opt.config.level.empty()) {
        const ArenaDef* want = maps.find(opt.config.level);
        if ((want && !inGroup(*want)) || (!want && opt.autoRotateArena)) {
            error = "map '" + opt.config.level + "' does not support the selected arena rules";
            return false;
        }
        if (!want && mode && !mode->objectives.empty()) {
            error = "game mode '" + mode->id + "' requires a multiplayer map with objective markers";
            return false;
        }
        if (!cfg.mapRotation.empty() && (!want || std::none_of(opt.rotation.begin(), opt.rotation.end(),
                                                               [&](const ArenaDef& r) { return r.id == want->id; }))) {
            error = "map '" + opt.config.level + "' is not in map-rotation (add it with `rotation add`)";
            return false;
        }
    }
    if (opt.config.level.empty()) {
        for (const ArenaDef& a : opt.rotation)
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
            if (!mode && opt.config.mode == MatchMode::TeamDeathmatch && opt.config.teams > arena->maxPlayers)
                error += " with " + std::to_string(opt.config.teams) + " teams";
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
