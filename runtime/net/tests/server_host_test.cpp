// The dedicated server's admin layer (runtime/net/server: ServerHost, ServerSettings): the command table, every
// setting through set / get, server.ini save keeping comments, the docs naming every command and setting, and the
// commands against a live match over the loopback transport (kick, say, mode / level for the next match, results
// buttons, server stop / start). The window posts these same command lines, so this covers it too.
#include "TestUtil.h"

#include "ModFolder.h"
#include "SaveStore.h"
#include "ServerHost.h"
#include "ServerSettings.h"
#include "ServerSetup.h"
#include "net/CoopCharacters.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>

using namespace drakan::net;
using namespace drakan::net::test;
using namespace drakan::server;

namespace {

std::string readText(const char* path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// The log lines of `host` after `seq` (advances it), as one text.
std::string newLog(ServerHost& host, uint64_t& seq, bool* error = nullptr) {
    std::string out;
    for (const LogLine& l : host.logSince(seq)) {
        seq = l.seq;
        out += l.text + "\n";
        if (error && l.kind == LogLine::Error)
            *error = true;
    }
    return out;
}

void commandTable() {
    std::set<std::string> words;
    for (const CommandInfo& c : serverCommands()) {
        CHECK(*c.name && *c.usage && *c.summary && *c.details && *c.example);
        CHECK(std::string(c.usage).rfind(c.name, 0) == 0); // the usage starts with the command
        CHECK(words.insert(c.name).second);
        CHECK(findCommand(c.name) == &c);
        std::istringstream aliases(c.aliases);
        std::string a;
        while (aliases >> a) {
            CHECK(words.insert(a).second); // no alias names two commands
            CHECK(findCommand(a) == &c);
        }
        // The example parses to this command.
        const std::vector<std::string> ex = splitCommandLine(c.example);
        CHECK(!ex.empty() && findCommand(ex[0]) == &c);
    }
    CHECK(!findCommand("frobnicate"));

    ServerHost host;
    host.setEchoToStdout(false);
    uint64_t seq = 0;
    for (const CommandInfo& c : serverCommands()) {
        host.execute(std::string("help ") + c.name);
        bool error = false;
        const std::string out = newLog(host, seq, &error);
        CHECK(!error && out.find(c.usage) != std::string::npos);
    }
    host.execute("help");
    {
        const std::string out = newLog(host, seq);
        for (const CommandInfo& c : serverCommands())
            CHECK(out.find(c.usage) != std::string::npos);
    }
    bool error = false;
    host.execute("frobnicate now");
    CHECK(newLog(host, seq, &error).find("help") != std::string::npos && error);
    // Commands that need a running server say so instead of failing silently.
    for (const char* cmd : {"players", "kick 1", "say hi", "start", "end", "nextmap", "rematch", "lobby", "restart"}) {
        error = false;
        host.execute(cmd);
        const std::string out = newLog(host, seq, &error);
        CHECK(error && out.find("server start") != std::string::npos);
    }
    host.execute("status");
    CHECK(newLog(host, seq).find("stopped") != std::string::npos);
    for (const char* cmd : {"levels", "maps", "modes", "get", "mode", "level", "server"}) {
        error = false;
        host.execute(cmd);
        CHECK(!newLog(host, seq, &error).empty() && !error);
    }
    host.execute("quit");
    CHECK(host.quitRequested());
}

void splitting() {
    const auto w = splitCommandLine("kick \"Big Bob\"  too \"much \\\"lag\\\"\" \"\"");
    CHECK(w.size() == 5 && w[1] == "Big Bob" && w[2] == "too" && w[3] == "much \"lag\"" && w[4].empty());
    CHECK(splitCommandLine("   ").empty());
}

void settingsTable() {
    std::set<std::string> keys;
    for (const SettingInfo& s : serverSettings()) {
        CHECK(*s.key && *s.label && *s.group && *s.help);
        CHECK(keys.insert(s.key).second);
        CHECK(findSetting(s.key) == &s);
        // The default is a value the server accepts.
        DedicatedServerConfig cfg = defaultDedicatedServerConfig();
        std::string error;
        CHECK(applyServerSetting(cfg, s.key, s.defaultValue, error));
    }
    CHECK(findSetting("MAX_PLAYERS") && std::string(findSetting("--max-players")->key) == "max-players");

    // set / get through the console for every setting: back to its default, then the reply names when it applies.
    ServerHost host;
    host.setEchoToStdout(false);
    uint64_t seq = 0;
    for (const SettingInfo& s : serverSettings()) {
        host.execute(std::string("get ") + s.key);
        bool error = false;
        CHECK(newLog(host, seq, &error).find(s.key) != std::string::npos && !error);
        if (s.kind == SettingKind::File)
            continue; // a file the test does not have
        host.execute(std::string("set ") + s.key + " \"" + s.defaultValue + "\"");
        const std::string out = newLog(host, seq, &error);
        CHECK(!error && (out.find("takes effect") != std::string::npos || out.find("in effect") != std::string::npos));
    }
    bool error = false;
    host.execute("set max-players 40");
    CHECK(newLog(host, seq, &error).find("not changed") != std::string::npos && error);
    CHECK(host.settings().get("max-players") == "8");
    CHECK(host.settings().get("theme") == "retro");
    host.execute("set theme pages");
    CHECK(host.settings().get("theme") == "pages");
    host.execute("set theme unknown");
    CHECK(newLog(host, seq, &error).find("retro or pages") != std::string::npos && error);
    CHECK(host.settings().get("theme") == "pages");
    host.execute("set nonsense 1");
    error = false;
    newLog(host, seq, &error);
    CHECK(error);
    // mode: a custom mode id needs a fitting map; co-op refuses a multiplayer map.
    host.execute("mode coop 2A");
    CHECK(host.settings().get("mode") == "coop" && host.settings().get("level") == "2A");
    error = false;
    host.execute("mode coop Surdana Meadow");
    newLog(host, seq, &error);
    CHECK(error && host.settings().get("level") == "2A");
    host.execute("mode dm");
    CHECK(host.settings().get("mode") == "dm" && host.settings().get("level").empty());
    host.execute("set password \"\"");
    CHECK(host.settings().get("password").empty());
}

void saveKeepsComments() {
    const std::string shipped = readText(DRAKAN_SERVER_INI);
    CHECK(!shipped.empty());
    ServerSettings s;
    std::vector<std::string> errors;
    CHECK(s.loadText(shipped, "server.ini", errors));
    std::string error;
    CHECK(s.get("theme") == "retro");
    CHECK(s.applyCommandLine({{"theme", "pages"}}, error));
    CHECK(s.set("name", "  Spaced Name  ", error));
    CHECK(s.set("max-players", "6", error));
    CHECK(s.set("maps", "a.ini, b pack.ini", error));
    CHECK(s.set("command-file", "commands.txt", error));
    const std::string saved = s.saveText(shipped);
    // Every comment line of the shipped file is still there.
    std::istringstream in(shipped);
    std::string line;
    while (std::getline(in, line))
        if (!line.empty() && line[0] == '#')
            CHECK(saved.find(line) != std::string::npos);
    CHECK(saved.find("max-players = 6") != std::string::npos);
    CHECK(saved.find("name = \"  Spaced Name  \"") != std::string::npos);
    ServerSettings back;
    CHECK(back.loadText(saved, "saved", errors));
    CHECK(back.get("theme") == "pages");
    for (const SettingInfo& info : serverSettings())
        CHECK(back.get(info.key) == s.get(info.key));
    CHECK(back.mapFiles().size() == 2 && back.mapFiles()[1] == "b pack.ini");
    // No file yet: a commented file of every setting that loads back.
    const std::string fresh = s.saveText("");
    ServerSettings again;
    CHECK(again.loadText(fresh, "fresh", errors));
    for (const SettingInfo& info : serverSettings()) {
        CHECK(fresh.find(std::string(info.key) + " =") != std::string::npos);
        CHECK(again.get(info.key) == s.get(info.key));
    }
    CHECK(s.set("name", "two\nlines", error) == false);
    CHECK(s.applyCommandLine({{"maps", "one.ini"}, {"maps", "two pack.zip"}, {"mode", "tdm"}}, error));
    CHECK(s.mapFiles().size() == 2 && s.mapFiles()[0] == "one.ini" && s.mapFiles()[1] == "two pack.zip");
    CHECK(!s.applyCommandLine({{"maps", "new.ini"}, {"teams", "5"}}, error));
    CHECK(s.mapFiles().size() == 2 && s.get("mode") == "tdm");
}

// README.txt (shipped in the release zip) and server.ini name every command and setting, so the docs cannot drift.
void docsCoverEverything() {
    const std::string readme = readText(DRAKAN_SERVER_README);
    const std::string ini = readText(DRAKAN_SERVER_INI);
    CHECK(!readme.empty() && !ini.empty());
    for (const CommandInfo& c : serverCommands()) {
        if (readme.find(c.usage) == std::string::npos)
            std::fprintf(stderr, "README.txt does not show the command '%s'\n", c.usage);
        CHECK(readme.find(c.usage) != std::string::npos);
    }
    for (const SettingInfo& s : serverSettings()) {
        const std::string key = s.key;
        if (readme.find(key + " ") == std::string::npos)
            std::fprintf(stderr, "README.txt does not describe the setting '%s'\n", s.key);
        CHECK(readme.find(key + " ") != std::string::npos);
        CHECK(ini.find("\n" + key + " =") != std::string::npos);
    }
    CHECK(readme.find("--headless") != std::string::npos && readme.find("--console") != std::string::npos);
}

struct LiveRig {
    LoopbackNetwork net;
    uint64_t now = 1000;
    ServerHost host;
    std::vector<std::unique_ptr<LoopbackTransport>> clientTransports;
    std::vector<std::unique_ptr<MatchClient>> clients;
    uint64_t seq = 0;

    LiveRig() {
        host.setEchoToStdout(false);
        host.setClock([this] { return now; });
        host.setTransportFactory([this] { return std::unique_ptr<Transport>(net.createTransport()); });
    }
    MatchClient& add(const std::string& name, const std::vector<std::string>& mods = {}) {
        ClientOptions co;
        co.name = name;
        co.mods = mods;
        clientTransports.push_back(net.createTransport());
        clients.push_back(std::make_unique<MatchClient>(*clientTransports.back(), co));
        CHECK(clients.back()->connect("127.0.0.1", 47800, now));
        return *clients.back();
    }
    void run(uint32_t ms) {
        for (uint32_t t = 0; t < ms; t += 10) {
            now += 10;
            net.advance(10);
            host.pump();
            for (auto& c : clients)
                c->tick(now);
            host.pump();
        }
    }
    std::string log() { return newLog(host, seq); }
};

void immediateRestarts() {
    LiveRig rig;
    std::string error;
    for (const char* key : {"auto-start", "start-countdown", "time-limit"})
        CHECK(rig.host.settings().set(key, "0", error));
    CHECK(rig.host.settings().set("start-empty", "yes", error));
    CHECK(rig.host.settings().set("keep-running", "yes", error));
    CHECK(rig.host.settings().set("results-sec", "1", error));
    CHECK(rig.host.startServer());
    rig.run(100);
    CHECK(rig.host.matchServer()->phase() == MatchPhase::Playing);

    // A restart from the console works even with no players, and applies the pending match before loading.
    rig.host.post("mode coop 3B");
    rig.host.post("restart");
    rig.run(100);
    CHECK(rig.host.matchServer()->phase() == MatchPhase::Playing);
    CHECK(rig.host.matchServer()->config().level == "Level 3B - Crystal Mine");
    CHECK(!rig.host.snapshot().changesWaiting);

    // A keep-running server with no countdown can leave Results and enter Loading in the same tick.
    rig.host.post("mode tdm city-skeleton-square");
    rig.host.post("end");
    rig.run(1200);
    CHECK(rig.host.matchServer()->phase() == MatchPhase::Playing);
    CHECK(rig.host.matchServer()->config().mode == MatchMode::TeamDeathmatch);
    CHECK(rig.host.matchServer()->options().arena.id == "city-skeleton-square");
    CHECK(!rig.host.snapshot().changesWaiting);

    // No changes queued: an ordinary next map still advances.
    rig.host.post("end");
    rig.host.post("nextmap");
    rig.run(100);
    CHECK(rig.host.matchServer()->phase() == MatchPhase::Playing);
    CHECK(rig.host.matchServer()->options().arena.id == "inquisitor-depths");
    CHECK(rig.host.matchServer()->config().maxPlayers == 6);
    rig.host.post("set name Updated");
    rig.run(50);
    CHECK(rig.host.matchServer()->config().maxPlayers == 6);
    rig.host.post("end");
    rig.run(1200);
    CHECK(rig.host.matchServer()->options().arena.id == "surdana-meadow");
    CHECK(rig.host.matchServer()->config().maxPlayers == 8);

    // The live rotation can drop the original starting map. Do not import the pending mode's rules early.
    const auto delay = rig.host.matchServer()->config().respawnDelayMs;
    rig.host.postSettings({{"level", "inquisitor-depths"},
                           {"map-rotation", "inquisitor-depths"},
                           {"game-mode", "instagib-lite"},
                           {"name", "Updated again"}});
    rig.run(50);
    CHECK(rig.host.matchServer()->config().serverName == "Updated again");
    CHECK(rig.host.matchServer()->options().rotation.size() == 1);
    CHECK(rig.host.matchServer()->config().respawnDelayMs == delay);
    rig.host.post("restart");
    rig.run(100);
    CHECK(rig.host.matchServer()->config().respawnDelayMs == 1000);
    CHECK(rig.host.matchServer()->options().arena.id == "inquisitor-depths");
}

void dedicatedResults() {
    LiveRig rig;
    std::string error;
    CHECK(rig.host.settings().set("auto-start", "0", error));
    CHECK(rig.host.settings().set("start-countdown", "0", error));
    CHECK(rig.host.startServer());
    MatchClient& a = rig.add("Alpha");
    rig.run(1100);
    CHECK(a.connected() && a.hostPlayer() == kNoPlayer);
    CHECK(!rig.host.snapshot().players.front().host);
    rig.host.post("start");
    rig.run(100);
    a.sendLoadDone();
    rig.run(100);
    rig.host.post("end");
    rig.run(100);
    a.sendResultsAction(ResultsChoice::Rematch);
    rig.run(100);
    CHECK(rig.host.matchServer()->phase() == MatchPhase::Results);
    rig.host.post("set host-kick yes");
    rig.run(1100);
    CHECK(a.hostPlayer() == a.playerId());
    CHECK(rig.host.snapshot().players.front().host);
    rig.host.post("mode coop 1A");
    a.sendResultsAction(ResultsChoice::Rematch);
    rig.run(100);
    CHECK(a.phase() == MatchPhase::Loading && a.config().mode == MatchMode::Coop);
    CHECK(!rig.host.snapshot().changesWaiting);
    rig.host.post("end");
    rig.host.post("set host-kick no");
    rig.run(1100);
    CHECK(rig.host.matchServer()->phase() == MatchPhase::Results);
    CHECK(a.hostPlayer() == kNoPlayer);
}

void lobbyTeams() {
    LiveRig rig;
    std::string error;
    CHECK(rig.host.settings().set("auto-start", "0", error));
    CHECK(rig.host.settings().set("start-countdown", "0", error));
    CHECK(rig.host.startServer());
    for (int i = 0; i < 4; ++i)
        rig.add("Player " + std::to_string(i));
    rig.run(200);
    rig.host.post("mode tdm");
    for (int teams : {2, 3, 4, 2}) {
        rig.host.post("set teams " + std::to_string(teams));
        rig.run(100);
        CHECK(rig.host.matchServer()->teamCount() == teams &&
              rig.host.snapshot().teamCount == static_cast<unsigned>(teams));
        for (const auto& client : rig.clients) {
            CHECK(client->teamCount() == teams);
            std::set<int> assigned;
            for (const auto& p : client->roster())
                assigned.insert(p.second.team);
            CHECK(assigned.size() == static_cast<size_t>(teams) && *assigned.rbegin() == teams - 1);
        }
    }
    rig.host.post("start");
    rig.run(100);
    for (const auto& client : rig.clients)
        client->sendLoadDone();
    rig.run(100);
    rig.host.post("set teams 4");
    rig.run(100);
    CHECK(rig.host.matchServer()->teamCount() == 2 && rig.host.snapshot().changesWaiting);
    rig.host.post("restart");
    rig.run(100);
    CHECK(rig.host.matchServer()->teamCount() == 4 && rig.clients.front()->teamCount() == 4);
}

void liveCommands() {
    LiveRig rig;
    std::string error;
    CHECK(rig.host.settings().set("port", "47800", error));
    CHECK(rig.host.settings().set("level", "Surdana Meadow", error));
    CHECK(rig.host.settings().set("auto-start", "0", error));
    CHECK(rig.host.settings().set("ready-start", "no", error));
    CHECK(rig.host.settings().set("start-countdown", "0", error));
    CHECK(rig.host.settings().set("results-sec", "30", error));
    CHECK(rig.host.startServer());
    MatchClient& a = rig.add("Alpha");
    MatchClient& b = rig.add("Bravo");
    rig.run(400);
    CHECK(a.connected() && b.connected());
    rig.log();

    rig.host.post("players");
    rig.run(20);
    std::string out = rig.log();
    CHECK(out.find("Alpha") != std::string::npos && out.find("(host)") == std::string::npos);
    rig.host.post("status");
    rig.run(20);
    out = rig.log();
    CHECK(out.find("phase lobby") != std::string::npos && out.find("2/") != std::string::npos);
    CHECK(rig.host.snapshot().players.size() == 2 && rig.host.snapshot().phase == "lobby");

    // say reaches the players
    collect(a);
    rig.host.post("say \"Hello  there\"");
    rig.run(100);
    bool heard = false;
    for (const ClientEvent& e : collect(a))
        if (const Chat* c = std::get_if<Chat>(&e))
            heard = heard || c->text == "Hello  there";
    CHECK(heard);

    // Next match settings: in the lobby they apply at once and reach the clients.
    rig.host.post("set frag-limit 7");
    rig.run(100);
    CHECK(rig.host.matchServer()->config().fragLimit == 7 && b.config().fragLimit == 7);
    rig.host.post("mode tdm");
    rig.run(100);
    CHECK(rig.host.matchServer()->config().mode == MatchMode::TeamDeathmatch);
    rig.host.post("nextmap");
    rig.run(100);
    const std::string firstMap = rig.host.matchServer()->config().level;
    CHECK(rig.host.settings().get("level") == firstMap);

    // During a match they wait for the lobby.
    rig.host.post("start");
    rig.run(200);
    a.sendLoadDone();
    b.sendLoadDone();
    rig.run(300);
    CHECK(rig.host.matchServer()->phase() == MatchPhase::Playing);
    // Live settings apply at once and reach the clients; the password is never echoed.
    rig.host.post("set frag-limit 9");
    rig.run(50);
    CHECK(rig.log().find("in effect now") != std::string::npos);
    CHECK(rig.host.matchServer()->config().fragLimit == 9 && b.config().fragLimit == 9);
    rig.host.post("set password hunter2");
    rig.run(50);
    out = rig.log();
    CHECK(out.find("password set") != std::string::npos && out.find("hunter2") == std::string::npos);
    CHECK(rig.host.matchServer()->info().passwordProtected && a.connected() && b.connected());
    rig.host.post("get password");
    rig.run(20);
    out = rig.log();
    CHECK(out.find("password = (set)") != std::string::npos && out.find("hunter2") == std::string::npos);
    CHECK(commandForLog("set password hunter2").find("hunter2") == std::string::npos);
    rig.host.post("set password \"\"");
    rig.run(50);
    CHECK(rig.log().find("password cleared") != std::string::npos && !rig.host.matchServer()->info().passwordProtected);
    // Next match settings wait.
    rig.host.post("mode dm");
    rig.run(50);
    CHECK(rig.log().find("after the current match") != std::string::npos);
    CHECK(rig.host.matchServer()->config().mode == MatchMode::TeamDeathmatch && rig.host.snapshot().changesWaiting);
    rig.host.post("end");
    rig.run(200);
    CHECK(rig.host.matchServer()->phase() == MatchPhase::Results);
    rig.host.post("lobby");
    rig.run(200);
    CHECK(rig.host.matchServer()->phase() == MatchPhase::Lobby);
    CHECK(rig.host.matchServer()->config().mode == MatchMode::Deathmatch && !rig.host.snapshot().changesWaiting);

    // Results: rematch starts again.
    rig.host.post("restart");
    rig.run(200);
    CHECK(rig.host.matchServer()->phase() == MatchPhase::Loading);
    a.sendLoadDone();
    b.sendLoadDone();
    rig.run(300);
    rig.host.post("restart"); // during a match: ends it and starts the same map again
    rig.run(300);
    CHECK(rig.host.matchServer()->phase() == MatchPhase::Loading);

    // An id past the player range does not wrap around to another player (257 is not player 1).
    rig.host.post("kick 257");
    rig.run(20);
    CHECK(rig.log().find("no such player") != std::string::npos && rig.host.matchServer()->players().size() == 2);

    // The command file: its lines run like typed commands, then it is emptied.
    {
        // A folder only this user may write (the server refuses a file others could change).
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "drakan_server_host_test";
        std::filesystem::create_directories(dir);
        std::filesystem::permissions(dir, std::filesystem::perms::owner_all, std::filesystem::perm_options::replace);
        const std::string path = (dir / "commands.txt").string();
        std::remove(path.c_str());
        CHECK(rig.host.settings().set("command-file", path, error));
        std::ofstream(path) << "# a comment\nsay from the file\n";
        rig.run(1100);
        out = rig.log();
        CHECK(out.find("(command file) say from the file") != std::string::npos);
        CHECK(out.find("said: from the file") != std::string::npos);
        std::ifstream left(path);
        CHECK(!left.good());
        CHECK(rig.host.settings().set("command-file", "", error));
    }

    // kick with a reason: everybody is told, the player is gone.
    collect(a);
    rig.host.post("kick bravo lag test");
    rig.run(1500);
    out = rig.log();
    CHECK(out.find("kicked player") != std::string::npos);
    CHECK(b.state() == ClientState::Rejected || !b.connected());
    CHECK(rig.host.matchServer()->players().size() == 1);
    bool told = false;
    for (const ClientEvent& e : collect(a))
        if (const Chat* c = std::get_if<Chat>(&e))
            told = told || c->text.find("lag test") != std::string::npos;
    CHECK(told);
    rig.host.post("kick nobody");
    rig.run(20);
    CHECK(rig.log().find("no such player") != std::string::npos);

    // server stop tells the player; start opens it again.
    rig.host.post("server stop");
    rig.run(100);
    CHECK(!rig.host.listening());
    CHECK(rig.host.snapshot().phase == "stopped");
    rig.run(500);
    CHECK(!a.connected());
    rig.host.post("server start");
    rig.run(50);
    CHECK(rig.host.listening());
    // Restart settings wait for a restart.
    rig.host.post("set port 47801");
    rig.run(20);
    CHECK(rig.log().find("server restart") != std::string::npos && rig.host.snapshot().restartNeeded);
}

// The match control commands: an empty start, rotation, characters, mods / campaigns from a mods folder, saves.
void matchControl() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "drakan_server_control_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "mods" / "test-campaign");
    std::ofstream(dir / "mods" / "test-campaign" / "mod.toml")
        << "format = 1\nid = \"test-camp\"\nname = \"Test Campaign\"\nversion = \"1.2\"\n"
           "levels = [\"Level 9A - Green Vale\", \"Level 9B - Old Keep\"]\n"
           "campaign = \"vale\"\ncampaign_name = \"The Vale\"\ncampaign_start = \"Level 9A - Green Vale\"\n"
           "campaign_description = \"A short test campaign\"\n[target]\nprofile = \"pal\"\n";
    fs::create_directories(dir / "mods" / "broken");
    std::ofstream(dir / "mods" / "broken" / "mod.toml") << "this is = = not toml [\n";
    const std::string mods = (dir / "mods").string(), saves = (dir / "saves").string();
    fs::create_directories(dir / "converted" / "campaign");
    std::ofstream(dir / "converted" / "campaign" / "mod.toml")
        << "format = 1\nid = \"converted\"\ncampaign = \"ootf\"\n"
           "levels = [\"Village\", \"Hill (ground)\", \"Duel (air)\", \"Crown (mod)\", \"End\"]\n";
    const auto converted = scanModFolder((dir / "converted").string());
    CHECK(converted.size() == 1 && converted[0].levels.size() == 2);
    CHECK(converted[0].levels.front() == "Village" && converted[0].levels.back() == "End");

    // A pack in mods-folder contributes a campaign only. An explicit maps setting opts into its arenas.
    {
        const auto pack = dir / "mods" / "test-campaign";
        fs::create_directories(pack / "maps" / "nested");
        std::ofstream(pack / "maps" / "duel.ini")
            << "[arena sky2]\nname = Sky Two\nlevel = Test\nootf_rules = air\nootf_order = 2\n"
               "spawn = 0 0 0\nspawn = 100 0 0\n"
               "[arena sky1]\nname = Sky One\nlevel = Test\nootf_rules = air\nootf_order = 1\n"
               "players = 2\nspawn = 0 0 0\nspawn = 100 0 0\n[mode flying]\nname = Flying\nbase = dm\n";
        std::ofstream(pack / "maps" / "nested" / "skip.ini") << "[mode nested]\nname = Nested\n";
        LiveRig preview;
        auto& h = preview.host;
        h.setConfigPath((dir / "preview.ini").string());
        h.postSettings({{"mode", "coop"}, {"level", "1A"}, {"mods-folder", mods}, {"auto-start", "0"}}, false, true);
        preview.run(50);
        CHECK(h.listening() && h.snapshot().levelOptions("dm", "", "air", "2", {}).empty());
        h.postSettings({{"campaign", "vale"}, {"level", "9B"}});
        preview.run(50);
        CHECK(h.matchServer()->config().level == "Level 9B - Old Keep");
        h.postSettings({{"mode", "dm"}, {"maps", pack.string()}, {"arena-group", "air"}, {"level", ""}});
        preview.run(50);
        const auto snap = h.snapshot();
        const auto sky = snap.levelOptions("dm", "", "air", "2", {});
        CHECK(sky.size() == 2 && sky.front() == "Sky One" && sky.back() == "Sky Two");
        CHECK(snap.levelOptions("tdm", "", "air", "4", {}) == std::vector<std::string>{"Sky Two"});
        CHECK(snap.levelOptions("flying", "", "air", "2", {"sky2", "sky1"}).front() == "Sky Two");
        CHECK(snap.levelOptions("nested", "", "air", "2", {}).empty());
        CHECK(h.matchServer()->config().level == sky.front() && h.matchServer()->config().campaign.empty());
        auto& missing = preview.add("Missing");
        auto& player = preview.add("Installed", {"test-camp"});
        preview.run(200);
        CHECK(missing.rejected() && missing.rejectInfo().reason == RejectReason::MissingMods);
        CHECK(player.connected() && player.config().level == sky.front());
        h.postSettings({{"name", "Partial"}, {"arena-group", "master"}}, true, true);
        preview.run(50);
        CHECK(h.settings().get("name") != "Partial" && h.settings().get("arena-group") == "air");
        CHECK(!fs::exists(dir / "preview.ini"));
        h.postSettings({{"mode", "coop"}, {"campaign", ""}, {"level", "1A"}}, true);
        preview.run(50);
        CHECK(h.matchServer()->options().requiredMods.empty() && fs::exists(dir / "preview.ini"));
        ServerSettings trial;
        std::vector<MapDefinitions> extra;
        std::string why;
        CHECK(trial.set("maps", (dir / "mods" / "broken").string(), why));
        CHECK(!trial.readMaps({}, extra, why) && extra.empty());
        std::ofstream(pack / "maps" / "oversize.ini") << std::string(1024 * 1024 + 1, 'x');
        CHECK(trial.set("maps", pack.string(), why));
        CHECK(!trial.readMaps({}, extra, why) && extra.empty());
    }

    LiveRig rig;
    std::string error;
    CHECK(rig.host.settings().set("port", "47800", error));
    CHECK(rig.host.settings().set("auto-start", "0", error));
    CHECK(rig.host.settings().set("ready-start", "no", error));
    CHECK(rig.host.settings().set("start-countdown", "0", error));
    CHECK(rig.host.settings().set("time-limit", "0", error));
    CHECK(rig.host.settings().set("mods-folder", mods, error));
    CHECK(rig.host.settings().set("saves-folder", saves, error));
    CHECK(rig.host.settings().set("start-empty", "yes", error));
    CHECK(rig.host.startServer());
    rig.run(200);
    // start-empty: in a match with nobody connected.
    CHECK(rig.host.matchServer()->phase() == MatchPhase::Playing && rig.host.matchServer()->players().empty());
    rig.host.post("end");
    rig.run(100);
    rig.host.post("lobby");
    rig.run(100);
    CHECK(rig.host.matchServer()->phase() == MatchPhase::Lobby);
    rig.host.post("start");
    rig.run(100);
    CHECK(rig.log().find("runs empty") != std::string::npos);
    CHECK(rig.host.matchServer()->phase() == MatchPhase::Playing);

    // rotation
    rig.host.post("rotation add Surdana Meadow");
    rig.host.post("rotation add city-skeleton-square");
    rig.run(50);
    std::string out = rig.log();
    CHECK(rig.host.snapshot().rotation.size() == 2 && rig.host.snapshot().rotation[0] == "Surdana Meadow");
    CHECK(rig.host.matchServer()->options().rotation.size() == 2); // live
    rig.host.post("rotation move \"Surdana Meadow\" 2");
    rig.run(50);
    CHECK(rig.host.snapshot().rotation[1] == "Surdana Meadow");
    bool err = false;
    rig.host.post("rotation add Nowhere Land");
    rig.run(50);
    newLog(rig.host, rig.seq, &err);
    CHECK(err);
    rig.host.post("maps");
    rig.run(50);
    out = rig.log();
    CHECK(out.find(" * Surdana Meadow") != std::string::npos && out.find("spawns") != std::string::npos);
    rig.host.post("rotation clear");
    rig.run(50);
    CHECK(rig.host.snapshot().rotation.empty());

    // characters
    rig.host.post("characters deny Monk Boss");
    rig.run(50);
    bool monkBoss = true;
    for (const auto& c : rig.host.snapshot().characters)
        if (c.name == "Monk Boss")
            monkBoss = c.allowed;
    CHECK(!monkBoss && rig.host.matchServer()->config().allowedCharacters.size() == coopCharacters().size() - 2);
    rig.host.post("characters all");
    rig.run(50);
    CHECK(rig.host.matchServer()->config().allowedCharacters.empty());
    rig.host.post("characters");
    rig.run(50);
    CHECK(rig.log().find("Northmen Archer") != std::string::npos);

    // mods and campaigns
    rig.host.post("mods");
    rig.run(50);
    out = rig.log();
    CHECK(out.find("test-camp") != std::string::npos && out.find("cannot be read") != std::string::npos);
    rig.host.post("mods require test-camp");
    rig.run(50);
    CHECK(rig.host.matchServer()->options().requiredMods.size() == 1);
    MatchClient& noMods = rig.add("NoMods");
    rig.run(300);
    CHECK(noMods.rejected() && noMods.rejectInfo().reason == RejectReason::MissingMods);
    rig.host.post("mods optional test-camp");
    rig.run(50);
    CHECK(rig.host.matchServer()->options().requiredMods.empty());
    rig.host.post("campaigns");
    rig.run(50);
    CHECK(rig.log().find("The Vale") != std::string::npos);
    rig.host.post("set campaign vale");
    rig.host.post("mode coop 9B");
    rig.run(50);
    CHECK(rig.host.settings().get("campaign") == "vale");
    rig.host.post("end");
    rig.run(100);
    rig.host.post("lobby");
    rig.run(100);
    CHECK(rig.host.matchServer()->config().mode == MatchMode::Coop);
    CHECK(rig.host.matchServer()->config().campaign == "vale");
    CHECK(rig.host.matchServer()->config().level == "Level 9B - Old Keep");
    CHECK(rig.host.matchServer()->options().requiredMods.size() == 1); // the campaign's pack
    rig.host.post("levels");
    rig.run(50);
    CHECK(rig.log().find("Level 9A - Green Vale") != std::string::npos);
    err = false;
    rig.host.post("level 3B"); // not a level of this campaign
    rig.run(50);
    newLog(rig.host, rig.seq, &err);
    CHECK(err);

    // saves: one stored as an upload would be, then listed, launched, renamed, deleted, imported.
    {
        SaveStore store(saves);
        std::string name;
        CHECK(store.store("vale", "Level 9B - Old Keep", "Old Keep", "Alpha", std::vector<uint8_t>(3000, 9), 50, name,
                          error));
        CHECK(validSaveName(name));
        CHECK(!validSaveName("../evil") && !validSaveName("a/b") && !validSaveName("") && !validSaveName("   "));
        rig.host.post("saves");
        rig.run(50);
        out = rig.log();
        CHECK(out.find(name) != std::string::npos && out.find("Level 9B - Old Keep") != std::string::npos);
        rig.host.post("saves launch \"" + name + "\"");
        rig.run(50);
        CHECK(rig.log().find("starts from the save") != std::string::npos && rig.host.matchServer()->hasLaunchSave());
        CHECK(rig.host.snapshot().launchSave == name);
        rig.host.post("saves rename \"" + name + "\" Before the keep");
        rig.run(50);
        CHECK(rig.host.snapshot().launchSave == "Before the keep");
        err = false;
        rig.host.post("saves rename \"Before the keep\" ../../outside");
        rig.run(50);
        newLog(rig.host, rig.seq, &err);
        CHECK(err && !fs::exists(dir / "outside.dsave"));
        // export by copying the file, then import it back under its own name
        fs::copy_file(dir / "saves" / "vale" / "Before the keep.dsave", dir / "Exported save.dsave");
        rig.host.post("saves import \"" + (dir / "Exported save.dsave").string() + "\"");
        rig.run(50);
        CHECK(fs::exists(dir / "saves" / "vale" / "Exported save.dsave"));
        // something that is not a save is refused
        std::ofstream(dir / "junk.dsave") << "MZ not a save";
        err = false;
        rig.host.post("saves import \"" + (dir / "junk.dsave").string() + "\"");
        rig.run(50);
        newLog(rig.host, rig.seq, &err);
        CHECK(err);
        rig.host.post("saves delete Before the keep");
        rig.run(50);
        CHECK(!fs::exists(dir / "saves" / "vale" / "Before the keep.dsave") && rig.host.snapshot().launchSave.empty());
        CHECK(!rig.host.matchServer()->hasLaunchSave());
        // A queued save belongs to its campaign and save directory, even if another has the same filename.
        rig.host.post("saves launch \"Exported save\"");
        rig.run(50);
        CHECK(rig.host.matchServer()->hasLaunchSave());
        rig.host.postSettings({{"campaign", ""}, {"level", "1A"}});
        rig.run(50);
        CHECK(rig.host.matchServer()->config().campaign.empty());
        CHECK(!rig.host.matchServer()->hasLaunchSave() && rig.host.snapshot().launchSave.empty());
        rig.host.postSettings({{"campaign", "vale"}, {"level", "9B"}});
        rig.host.post("saves launch \"Exported save\"");
        rig.run(50);
        CHECK(rig.host.matchServer()->hasLaunchSave());
        rig.host.postSettings({{"saves-folder", (dir / "other").string()}});
        rig.run(50);
        CHECK(!rig.host.matchServer()->hasLaunchSave() && rig.host.snapshot().launchSave.empty());
        rig.host.postSettings({{"saves-folder", saves}});
        rig.run(50);
        // keep only `saves-max` of the uploads; a world owner uploading as often as it may never pushes out a save the
        // admin named or the one the next match starts from.
        CHECK(store.store("vale", "Level 9A - Green Vale", "x", "", std::vector<uint8_t>(10, 1), 3, name, error));
        CHECK(store.rename("vale", name, "Admin keeps this", error));
        CHECK(store.store("vale", "Level 9A - Green Vale", "x", "", std::vector<uint8_t>(10, 1), 3, name, error));
        const std::string launch = name;
        const auto automatic = [&] {
            size_t n = 0;
            for (const SaveInfo& s : store.list("vale", error))
                n += s.name.rfind("20", 0) == 0 ? 1 : 0;
            return n;
        };
        for (int i = 0; i < 6; ++i)
            CHECK(store.store("vale", "Level 9A - Green Vale", "x", "", std::vector<uint8_t>(10, 1), 3, name, error,
                              launch));
        CHECK(automatic() == 4); // three plus the protected one
        CHECK(fs::exists(dir / "saves" / "vale" / "Admin keeps this.dsave"));
        CHECK(fs::exists(dir / "saves" / "vale" / (launch + ".dsave")));
        for (int i = 0; i < 2; ++i)
            CHECK(store.store("vale", "Level 9A - Green Vale", "x", "", std::vector<uint8_t>(10, 1), 3, name, error));
        CHECK(automatic() == 3 && fs::exists(dir / "saves" / "vale" / "Admin keeps this.dsave"));
    }
    rig.host.post("server stop");
    rig.run(100);
    fs::remove_all(dir, ec);
}

// The first-time setup: disc profiles by name, SYSTEM.CNF, what a game folder offers, and the console's questions.
void firstTimeSetup() {
    namespace fs = std::filesystem;
    // profile-hash takes a disc id, any, or the hash; the ids give the hash the game sends.
    {
        DedicatedServerConfig cfg = defaultDedicatedServerConfig();
        std::string error;
        CHECK(applyServerSetting(cfg, "profile-hash", "pal", error));
        CHECK(cfg.options.profileHash == discProfileHash("SCES-50006", "BESCES-50006"));
        CHECK(applyServerSetting(cfg, "profile-hash", "USA", error));
        CHECK(cfg.options.profileHash == discProfileHash("SCUS-97128", "BASCUS-97128"));
        CHECK(applyServerSetting(cfg, "profile-hash", "any", error) && cfg.options.profileHash == 0);
        CHECK(applyServerSetting(cfg, "profile-hash", "10bb", error) && cfg.options.profileHash == 0x10BB);
        CHECK(!applyServerSetting(cfg, "profile-hash", "japan", error));
        CHECK(!applyServerSetting(cfg, "setup-done", "maybe", error));
        CHECK(applyServerSetting(cfg, "setup-done", "yes", error));
        char hex[32];
        std::snprintf(hex, sizeof hex, "%llx",
                      static_cast<unsigned long long>(discProfileHash("SCES-50006", "BESCES-50006")));
        const KnownDiscProfile* pal = findKnownDiscProfile(hex);
        CHECK(pal && std::string(pal->id) == "pal");
        CHECK(findKnownDiscProfile("") == nullptr && findKnownDiscProfile("any") == nullptr);
    }
    CHECK(bootFileFromSystemCnf("BOOT2 = cdrom0:\\SCES_500.06;1\r\nVER = 1.00\r\nVMODE = PAL\r\n") == "SCES_500.06");
    CHECK(bootFileFromSystemCnf("boot2=cdrom0:\\scus_971.28;1") == "SCUS_971.28");
    CHECK(bootFileFromSystemCnf("VER = 1.00") == "");

    ServerSettings s;
    CHECK(setupNeeded(s));
    std::string error;
    CHECK(s.set("setup-done", "yes", error) && !setupNeeded(s));

    // A game folder: drakan.ini names the disc image, mods/ with mods.ini, mp_maps.ini.
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path() / "drakan_server_setup_test";
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "game" / "mods", ec);
    std::ofstream(dir / "game" / "drakan.exe") << "x";
    std::ofstream(dir / "disc.iso") << "not a disc";
    std::ofstream(dir / "game" / "drakan.ini") << "; settings\niso = " << (dir / "disc.iso").string() << "\n";
    std::ofstream(dir / "game" / "mods" / "mods.ini") << "[mods]\nootf-levels = on\nold-pack = off\n";
    std::ofstream(dir / "game" / "mp_maps.ini") << "; no maps\n";
    const GameFolderInfo info = scanGameFolder((dir / "game").string());
    CHECK(info.found && info.error.empty());
    CHECK(fs::path(info.iso) == dir / "disc.iso");
    CHECK(fs::path(info.modsFolder) == dir / "game" / "mods");
    CHECK(fs::path(info.mapPack) == dir / "game" / "mp_maps.ini");
    CHECK(info.enabledMods.size() == 1 && info.enabledMods[0] == "ootf-levels");
    CHECK(!scanGameFolder((dir / "game" / "mods").string()).found);
    CHECK(!scanGameFolder((dir / "nowhere").string()).found);
    const DiscInfo bad = detectDisc((dir / "disc.iso").string());
    CHECK(!bad.profile && !bad.error.empty());

    // The answers become settings in an order `set` takes one by one, ending with setup-done.
    SetupChoices c;
    applyGameFolder(c, info, true);
    CHECK(c.iso == info.iso && c.modsFolder == info.modsFolder && c.mapPacks.size() == 1);
    const auto list = setupSettings(c);
    CHECK(list.back().first == "setup-done" && list.back().second == "yes");
    size_t folderAt = 0, requiredAt = 0;
    for (size_t i = 0; i < list.size(); ++i) {
        CHECK(findSetting(list[i].first) != nullptr);
        folderAt = list[i].first == "mods-folder" ? i : folderAt;
        requiredAt = list[i].first == "required-mods" ? i : requiredAt;
    }
    CHECK(folderAt < requiredAt);

    // The console: every answer from the input; `quit` changes nothing.
    {
        ServerSettings fresh;
        std::istringstream in((dir / "game").string() + "\n\n2\n\n\nMy Server\n47801\ncoop\nsecret\n");
        std::ostringstream out;
        CHECK(runConsoleSetup(fresh, in, out));
        CHECK(fresh.get("name") == "My Server" && fresh.get("port") == "47801" && fresh.get("mode") == "coop");
        CHECK(fresh.get("password") == "secret" && fresh.get("profile-hash") == "usa");
        CHECK(fs::path(fresh.get("game-folder")) == dir / "game" && !setupNeeded(fresh));
        CHECK(fresh.mapFiles().size() == 1);
        CHECK(out.str().find("1/5") != std::string::npos);
    }
    {
        ServerSettings fresh;
        std::istringstream in("quit\n");
        std::ostringstream out;
        CHECK(!runConsoleSetup(fresh, in, out) && setupNeeded(fresh) && fresh.get("name") == "Drakan Server");
        std::istringstream early("\n\n70000\n");
        CHECK(!runConsoleSetup(fresh, early, out)); // the input ends before the last question
    }
    fs::remove_all(dir, ec);
}

// Names from a map pack reach the log without control sequences; a saved server.ini keeps its mode (POSIX).
void hostileMapText() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "drakan_server_hostile_maps_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    std::ofstream(dir / "evil.ini")
        << "[arena evil]\nname = Evil\x1b[31m\x07\nlevel = L\nspawn = 0 0 0\nspawn = 1 0 0\n"
           "[arena odd]\nname = Odd\nbad\x1b[2Jkey = 1\n";
    LiveRig rig;
    rig.host.setConfigPath((dir / "server.ini").string());
    rig.host.postSettings({{"maps", (dir / "evil.ini").string()}, {"auto-start", "0"}}, false, true);
    rig.run(50);
    rig.host.post("maps");
    rig.run(50);
    const auto lines = rig.host.logSince(0);
    CHECK(std::any_of(lines.begin(), lines.end(),
                      [](const LogLine& l) { return l.text.find("Evil[31m") != std::string::npos; }));
    CHECK(std::none_of(lines.begin(), lines.end(), [](const LogLine& l) { return isControlText(l.text); }));

    const fs::path ini = dir / "saved.ini";
    rig.host.post("save " + ini.string());
    rig.run(50);
    CHECK(fs::exists(ini) && !fs::exists(dir / "saved.ini.saving"));
#ifndef _WIN32
    const auto mode = [&] { return fs::status(ini).permissions(); };
    CHECK(mode() == (fs::perms::owner_read | fs::perms::owner_write));
    fs::permissions(ini, fs::perms::group_read, fs::perm_options::add);
    rig.host.post("save " + ini.string());
    rig.run(50);
    CHECK(mode() == (fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read));
#endif
    fs::remove_all(dir, ec);
}

} // namespace

int main() {
    commandTable();
    splitting();
    settingsTable();
    saveKeepsComments();
    docsCoverEverything();
    immediateRestarts();
    dedicatedResults();
    lobbyTeams();
    liveCommands();
    matchControl();
    firstTimeSetup();
    hostileMapText();
    std::puts("server_host_test: ok");
    return 0;
}
