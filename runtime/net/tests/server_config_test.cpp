// drakan_server's settings (ServerConfig.h): server.ini parsing, the command line keys, campaign level names and what
// finalizeServerConfig makes of a co-op and a deathmatch server. Also loads the server.ini the release zip ships.
#include "net/CampaignLevels.h"
#include "net/ServerConfig.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                       \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (0)

using namespace drakan::net;

namespace {

void campaignNames() {
    CHECK(campaignLevels().size() == 13);
    CHECK(defaultCoopLevel() == "Level 1A - Surdana");
    CHECK(resolveCampaignLevel("Level 4A - Ravenshold") == "Level 4A - Ravenshold");
    CHECK(resolveCampaignLevel("  level 4a - ravenshold ") == "Level 4A - Ravenshold");
    CHECK(resolveCampaignLevel("1a") == "Level 1A - Surdana");
    CHECK(resolveCampaignLevel("Level 3B") == "Level 3B - Crystal Mine");
    CHECK(resolveCampaignLevel("8") == "Level 8 - Stratos");
    CHECK(resolveCampaignLevel("northern tundra") == "Level 4B - Northern Tundra");
    CHECK(resolveCampaignLevel("Inquisitor's Lair") == "Level 1E - Inquisitor's Lair");
    CHECK(resolveCampaignLevel("6") == "Level 6 - Valley of the Fallen");
    CHECK(resolveCampaignLevel("Level 6 - Transition to Desert").empty());
    CHECK(resolveCampaignLevel("Surdana Meadow").empty());
    CHECK(resolveCampaignLevel("").empty());
}

void settings() {
    DedicatedServerConfig cfg = defaultDedicatedServerConfig();
    CHECK(cfg.options.startWhenAllReady && cfg.options.autoStartPlayers == 2);
    CHECK(cfg.options.damageScale == 3.0f); // the game's PvP tuning
    std::string error;
    CHECK(applyServerSetting(cfg, "port", "47805", error) && cfg.port == 47805);
    CHECK(applyServerSetting(cfg, "--max-players", "4", error) && cfg.options.config.maxPlayers == 4);
    CHECK(applyServerSetting(cfg, "max_players", "5", error) && cfg.options.config.maxPlayers == 5);
    CHECK(!applyServerSetting(cfg, "max-players", "17", error) && !error.empty());
    CHECK(!applyServerSetting(cfg, "max-players", "-1", error));
    CHECK(cfg.options.config.maxPlayers == 5);
    CHECK(applyServerSetting(cfg, "mode", "coop", error) && cfg.options.config.mode == MatchMode::Coop);
    CHECK(!applyServerSetting(cfg, "mode", "ctf", error));
    CHECK(applyServerSetting(cfg, "teams", "4", error) && cfg.options.config.teams == 4);
    CHECK(!applyServerSetting(cfg, "teams", "1", error));
    CHECK(!applyServerSetting(cfg, "teams", "5", error));
    CHECK(applyServerSetting(cfg, "host-kick", "yes", error) && cfg.options.hostKick);
    CHECK(applyServerSetting(cfg, "host-kick", "off", error) && !cfg.options.hostKick);
    CHECK(!applyServerSetting(cfg, "host-kick", "maybe", error));
    CHECK(applyServerSetting(cfg, "ready-start", "no", error) && !cfg.options.startWhenAllReady);
    CHECK(applyServerSetting(cfg, "password", "", error) && cfg.options.password.empty()); // empty keeps the default
    CHECK(!applyServerSetting(cfg, "password", std::string(kMaxPasswordLength + 1, 'x'), error));
    CHECK(applyServerSetting(cfg, "maps", "a.ini", error) && applyServerSetting(cfg, "maps", "b.ini", error));
    CHECK(cfg.mapFiles.size() == 2);
    CHECK(applyServerSetting(cfg, "profile-hash", "10bb", error) && cfg.options.profileHash == 0x10BB);
    CHECK(applyServerSetting(cfg, "damage-scale", "2.5", error) && cfg.options.damageScale == 2.5f);
    CHECK(!applyServerSetting(cfg, "damage-scale", "500", error));
    CHECK(!applyServerSetting(cfg, "no-such-thing", "1", error) && error.find("unknown") != std::string::npos);
    CHECK(!applyServerSetting(cfg, "no-such-thing", "", error));
    CHECK(serverSettingIsSwitch("host-kick") && !serverSettingIsSwitch("port"));
}

void iniText() {
    DedicatedServerConfig cfg = defaultDedicatedServerConfig();
    std::vector<std::string> errors;
    const std::string text = "\xEF\xBB\xBF# comment\n"
                             "; also a comment\n"
                             "[server]\n"
                             "port = 47801\r\n"
                             "name = \"  Spaced Name  \"\n"
                             "password = a#b;c\n"
                             "mode = tdm\n"
                             "level =\n"
                             "log = server.log\n";
    CHECK(applyServerConfigText(cfg, text, "server.ini", errors));
    CHECK(errors.empty());
    CHECK(cfg.port == 47801);
    CHECK(cfg.options.config.serverName == "  Spaced Name  ");
    CHECK(cfg.options.password == "a#b;c"); // only whole-line comments: a password may hold '#'
    CHECK(cfg.options.config.mode == MatchMode::TeamDeathmatch);
    CHECK(cfg.options.config.level.empty());
    CHECK(cfg.logFile == "server.log");

    // Bad lines are reported with their line number; the good ones still apply.
    DedicatedServerConfig bad = defaultDedicatedServerConfig();
    errors.clear();
    CHECK(!applyServerConfigText(bad, "port = 99999\njust words\nmax-players = 3\nconfig = other.ini\n", "x.ini",
                                 errors));
    CHECK(errors.size() == 3);
    CHECK(errors[0].rfind("x.ini:1: ", 0) == 0 && errors[1].rfind("x.ini:2: ", 0) == 0);
    CHECK(errors[2].rfind("x.ini:4: ", 0) == 0);
    CHECK(bad.options.config.maxPlayers == 3 && bad.port == 0);
}

void finalizeCoop() {
    std::vector<std::string> notes;
    std::string error;
    DedicatedServerConfig cfg = defaultDedicatedServerConfig();
    std::string e;
    CHECK(applyServerSetting(cfg, "mode", "coop", e));
    CHECK(finalizeServerConfig(cfg, {}, notes, error));
    CHECK(cfg.options.config.level == "Level 1A - Surdana"); // no level: the start of the campaign
    CHECK(!cfg.options.hasArena && cfg.options.rotation.empty());
    CHECK(cfg.options.startCountdownMs == 5000);

    cfg = defaultDedicatedServerConfig();
    CHECK(applyServerSetting(cfg, "mode", "coop", e) && applyServerSetting(cfg, "level", "ravenshold", e));
    CHECK(finalizeServerConfig(cfg, {}, notes, error));
    CHECK(cfg.options.config.level == "Level 4A - Ravenshold");
    CHECK(applyServerSetting(cfg, "level", "Level 6 - Transition to Desert", e));
    CHECK(!finalizeServerConfig(cfg, {}, notes, error) && error.find("no disc level") != std::string::npos);

    // A multiplayer arena is no co-op level.
    cfg = defaultDedicatedServerConfig();
    CHECK(applyServerSetting(cfg, "mode", "coop", e) && applyServerSetting(cfg, "level", "Surdana Meadow", e));
    CHECK(!finalizeServerConfig(cfg, {}, notes, error) && error.find("multiplayer map") != std::string::npos);

    // A mod pack's level is kept, with a note.
    cfg = defaultDedicatedServerConfig();
    notes.clear();
    CHECK(applyServerSetting(cfg, "mode", "coop", e) && applyServerSetting(cfg, "level", "My Mod Level", e));
    CHECK(finalizeServerConfig(cfg, {}, notes, error));
    CHECK(cfg.options.config.level == "My Mod Level");
    bool noted = false;
    for (const std::string& n : notes)
        noted = noted || n.find("mod pack") != std::string::npos;
    CHECK(noted);

    // Custom deathmatch modes do not apply to co-op.
    cfg = defaultDedicatedServerConfig();
    CHECK(applyServerSetting(cfg, "mode", "coop", e) && applyServerSetting(cfg, "game-mode", "anything", e));
    CHECK(!finalizeServerConfig(cfg, {}, notes, error));
}

void finalizePvp() {
    std::vector<std::string> notes;
    std::string error;
    std::string e;
    // No level: the first built-in map that fits deathmatch, with its spawns, and the whole list as the rotation.
    DedicatedServerConfig cfg = defaultDedicatedServerConfig();
    CHECK(finalizeServerConfig(cfg, {}, notes, error));
    CHECK(cfg.options.hasArena && !cfg.options.config.level.empty());
    CHECK(cfg.options.config.level == cfg.options.arena.name && cfg.options.arena.deathmatch);
    CHECK(!cfg.options.rotation.empty());

    // A named map.
    cfg = defaultDedicatedServerConfig();
    CHECK(applyServerSetting(cfg, "level", "Surdana Meadow", e));
    CHECK(finalizeServerConfig(cfg, {}, notes, error));
    CHECK(cfg.options.hasArena && cfg.options.config.level == "Surdana Meadow");

    // An extra maps file adds a map the server can be pointed at.
    cfg = defaultDedicatedServerConfig();
    CHECK(applyServerSetting(cfg, "level", "Test Yard", e));
    const std::string extra = "[arena test_yard]\n"
                              "name = Test Yard\n"
                              "level = Level 1A - Surdana\n"
                              "modes = dm\n"
                              "spawn = 0 0 0 0\n"
                              "spawn = 100 0 100 0\n";
    notes.clear();
    const bool ok = finalizeServerConfig(cfg, {{"extra.ini", extra}}, notes, error);
    if (!ok || !cfg.options.hasArena) {
        for (const std::string& n : notes)
            std::fprintf(stderr, "note: %s\n", n.c_str());
        std::fprintf(stderr, "error: %s\n", error.c_str());
    }
    CHECK(ok && cfg.options.hasArena && cfg.options.config.level == "Test Yard");

    // An unknown custom mode stops the server.
    cfg = defaultDedicatedServerConfig();
    CHECK(applyServerSetting(cfg, "game-mode", "no_such_mode", e));
    CHECK(!finalizeServerConfig(cfg, {}, notes, error) && error.find("no_such_mode") != std::string::npos);
}

void teamCapacity() {
    const std::string extra = "[arena tiny]\nname = Tiny\nlevel = Level 1A - Surdana\nplayers = 2\n"
                              "spawn = 0 0 0\nspawn = 100 0 0\n"
                              "[mode trio]\nname = Trio\nbase = tdm\nteams = 3\n";
    std::vector<std::string> notes;
    std::string error;
    auto cfg = defaultDedicatedServerConfig();
    CHECK(applyServerSetting(cfg, "mode", "tdm", error));
    CHECK(applyServerSetting(cfg, "teams", "4", error));
    CHECK(applyServerSetting(cfg, "map-rotation", "tiny,surdana-meadow", error));
    CHECK(finalizeServerConfig(cfg, {{"test", extra}}, notes, error));
    CHECK(cfg.options.config.teams == 4 && cfg.options.arena.id == "surdana-meadow");
    CHECK(applyServerSetting(cfg, "level", "tiny", error));
    CHECK(!finalizeServerConfig(cfg, {{"test", extra}}, notes, error) && error.find("4 teams") != std::string::npos);

    cfg = defaultDedicatedServerConfig();
    CHECK(applyServerSetting(cfg, "mode", "tdm", error));
    CHECK(applyServerSetting(cfg, "teams", "4", error));
    CHECK(applyServerSetting(cfg, "max-players", "3", error));
    CHECK(!finalizeServerConfig(cfg, {}, notes, error) && error.find("max-players") != std::string::npos);
    CHECK(applyServerSetting(cfg, "game-mode", "trio", error));
    CHECK(finalizeServerConfig(cfg, {{"test", extra}}, notes, error));
    CHECK(cfg.options.config.teams == 3);
}

void arenaGroups() {
    const auto arena = [](const std::string& id, const std::string& rules, int order) {
        return "[arena " + id + "]\nname = " + id + "\nlevel = Test\nootf_rules = " + rules +
               "\nootf_order = " + std::to_string(order) + "\nspawn = 0 0 0\nspawn = 100 0 0\n";
    };
    const std::vector<MapDefinitions> extra = {
        {"maps/sky.ini", arena("sky2", "air", 2) + arena("sky1", "air", 1), "sky-pack", "Drakan 1"},
        {"maps/land.ini",
         arena("land", "ground", 0) + arena("unfinished", "qod", 4) + arena("crown", "qod", 3) +
             "marker = zone 0 0 0 name=Red dragon launch pad\n"
             "pickup = 1000 0 1000 1 rewards=soul_crystal\n"
             "[mode flags]\nname = Flags\nobjective = capture\n",
         "sky-pack"}};
    std::vector<std::string> notes;
    std::string error;
    auto cfg = defaultDedicatedServerConfig();
    CHECK(!applyServerSetting(cfg, "arena-group", "unknown", error));
    CHECK(applyServerSetting(cfg, "arena-group", "AIR", error));
    CHECK(!finalizeServerConfig(cfg, {}, notes, error));
    CHECK(applyServerSetting(cfg, "campaign", "ootf", error));
    CHECK(applyServerSetting(cfg, "required-mods", "SKY-PACK", error));
    CHECK(finalizeServerConfig(cfg, extra, notes, error));
    CHECK(cfg.options.rotation.size() == 2 && cfg.options.rotation[0].id == "sky1");
    CHECK(cfg.options.autoRotateArena && cfg.options.arena.game == "Drakan 1");
    CHECK(cfg.options.requiredMods.size() == 1 && cfg.options.config.campaign.empty());

    cfg = defaultDedicatedServerConfig();
    CHECK(applyServerSetting(cfg, "arena-group", "air", error));
    CHECK(applyServerSetting(cfg, "map-rotation", "land,sky2,sky1", error));
    CHECK(finalizeServerConfig(cfg, extra, notes, error));
    CHECK(cfg.options.rotation.size() == 2 && cfg.options.rotation[0].id == "sky2");
    CHECK(cfg.options.requiredMods == std::vector<std::string>{"sky-pack"});
    CHECK(applyServerSetting(cfg, "level", "land", error));
    CHECK(!finalizeServerConfig(cfg, extra, notes, error));
    CHECK(applyServerSetting(cfg, "level", "unknown", error));
    CHECK(!finalizeServerConfig(cfg, extra, notes, error));

    cfg = defaultDedicatedServerConfig();
    CHECK(applyServerSetting(cfg, "arena-group", "master", error));
    CHECK(finalizeServerConfig(cfg, extra, notes, error));
    CHECK(cfg.options.rotation.size() == 1 && cfg.options.arena.id == "crown");
    CHECK(applyServerSetting(cfg, "level", "unfinished", error));
    CHECK(!finalizeServerConfig(cfg, extra, notes, error));

    cfg = defaultDedicatedServerConfig();
    CHECK(applyServerSetting(cfg, "mode", "coop", error));
    CHECK(finalizeServerConfig(cfg, extra, notes, error));
    CHECK(cfg.options.requiredMods.empty() && !cfg.options.hasArena);
    cfg = defaultDedicatedServerConfig();
    cfg.options.requiredMods.resize(kMaxHelloMods, "another");
    CHECK(!finalizeServerConfig(cfg, extra, notes, error) && error.find("too many") != std::string::npos);
    cfg = defaultDedicatedServerConfig();
    CHECK(applyServerSetting(cfg, "game-mode", "flags", error));
    CHECK(applyServerSetting(cfg, "level", "Surdana", error));
    CHECK(!finalizeServerConfig(cfg, extra, notes, error) && error.find("objective") != std::string::npos);
}

void shippedIni() {
#ifdef DRAKAN_SERVER_INI
    std::ifstream in(DRAKAN_SERVER_INI, std::ios::binary);
    CHECK(in.good());
    std::stringstream ss;
    ss << in.rdbuf();
    DedicatedServerConfig cfg = defaultDedicatedServerConfig();
    std::vector<std::string> errors;
    const bool ok = applyServerConfigText(cfg, ss.str(), "server.ini", errors);
    for (const std::string& err : errors)
        std::fprintf(stderr, "%s\n", err.c_str());
    CHECK(ok);
    CHECK(cfg.port == kDefaultPort && cfg.options.config.mode == MatchMode::Coop);
    std::vector<std::string> notes;
    std::string error;
    CHECK(finalizeServerConfig(cfg, {}, notes, error));
    CHECK(cfg.options.config.level == defaultCoopLevel());
#endif
}

} // namespace

int main() {
    campaignNames();
    settings();
    iniText();
    finalizeCoop();
    finalizePvp();
    teamCapacity();
    arenaGroups();
    shippedIni();
    std::puts("net_server_config_test ok");
    return 0;
}
