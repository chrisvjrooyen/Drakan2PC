// Drakan: networked ghosts (drakan_netplay.h).
#include "drakan_config.h"
#include "drakan_game.h"
#include "drakan_netplay.h"
#include "drakan_netplay_policy.h"
#include "drakan_arena.h"
#include "drakan_coop.h"
#include "drakan_coop_character.h"
#include "drakan_coop_saves.h"
#include "drakan_ghost.h"
#include "drakan_levelchange.h"
#include "drakan_lifecycle.h"
#include "drakan_modes.h"
#include "drakan_pvp.h"
#include "drakan_region.h"
#include "drakan_world.h"
#include "net/CampaignLevels.h"
#include "net/MatchClient.h"
#include "net/MatchServer.h"
#include "net/ServerBrowser.h"
#include "net/UdpTransport.h"
#include "ps2_runtime.h"
#include "runtime/guest_access.h"
#include "world/Pose.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <mutex>
#include <string>
#include <tuple>
#include <thread>

namespace drakan_netplay {
namespace {

using Clock = std::chrono::steady_clock;
const Clock::time_point g_epoch = Clock::now();

uint64_t nowMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - g_epoch).count());
}
double nowSec() {
    return std::chrono::duration<double>(Clock::now() - g_epoch).count();
}

uint32_t fnv32(const std::string& s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) {
        h ^= c;
        h *= 16777619u;
    }
    return h ? h : 1u; // 0 means "loading / unknown" on the wire
}

uint64_t fnv64(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h ? h : 1ull;
}

using RdramMemory = guest::RamView<world::IGuestMemory>;

constexpr uint32_t kSendIntervalMs = 50; // 20 Hz
constexpr uint64_t kStaleLocalMs = 1000; // the EE thread stopped publishing (loading): tell the others "level 0"
// The session loop runs every ~4 ms. The UI state / scoreboard (copies of the roster and rows) are rebuilt when what
// they show changes (connection, phase, roster size), else at most every kUiPublishMs; the arena session (a deep copy
// of the ArenaDef) when its inputs change, else every kArenaRefreshMs so a catalog change or another writer is still
// corrected soon.
constexpr uint64_t kUiPublishMs = 50;
constexpr uint64_t kArenaRefreshMs = 250;

struct RemoteIn {
    drakan::net::PlayerState state;
    std::string name;
    uint64_t serial = 0;         // bumped whenever the interpolated state changed
    uint32_t sampleServerMs = 0; // server time carried by `state`
    uint32_t serverNowMs = 0;    // our estimate of the server clock when this entry was last refreshed ...
    uint64_t wallMs = 0;         // ... at this local time
};

struct Shared {
    std::mutex m;
    // EE -> net
    drakan::net::PlayerState local;
    uint64_t localAtMs = 0;
    bool haveLocal = false;
    // net -> EE
    std::map<drakan::net::PlayerId, RemoteIn> remotes;
    bool playing = false;
};

Shared g_s;
std::atomic<bool> g_enabled{false};
std::atomic<bool> g_stop{false};
bool g_trace = false;                 // DRAKAN_NET_TRACE=1: one line per ghost per EE tick (harness: per-frame deltas)
std::atomic<uint32_t> g_levelHash{0}; // written by the lifecycle listeners (EE thread)
std::atomic<uint32_t> g_ghostsVisible{0};
std::thread g_thread;
std::string g_name = "Rynn";
uint64_t g_profileHash = 0;
std::mutex g_levelM;
std::string g_levelName;      // last loaded level stem, for the host's MatchConfig
bool g_levelPlayable = false; // guarded by g_levelM

void netLog(const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "[netplay %.3f] %s\n", nowSec(), buf);
}

// ------------------------------------------------------------------------------------------------ session control

struct Cmd {
    enum Kind { Host, Join, Leave, Start, Ready, Chat, Kick, Results, Vote } kind = Leave;
    HostConfig host;
    std::string addr, password, name, text;
    bool flag = false;
    int value = 0; // Kick: the player id
};
std::mutex g_cmdM;
std::deque<Cmd> g_cmds;
std::mutex g_stM; // g_state, g_chat
State g_state;
std::vector<ChatLine> g_chat;
std::string g_chatAtPlay; // g_stM: a system line said again when the match HUD is next up (it fades during a load)
std::atomic<bool> g_inSession{false};
std::string g_unavailableWhy = "not installed";
std::mutex g_modsM;
std::string g_mods;                   // setLoadedMods
std::vector<std::string> g_modIds;    // setLoadedModIds
std::atomic<bool> g_modsKnown{false}; // setLoadedModIds ran: the Hello may name the packs
std::string loadedMods() {
    std::lock_guard<std::mutex> l(g_modsM);
    return g_mods;
}
std::vector<std::string> loadedModIds() {
    std::lock_guard<std::mutex> l(g_modsM);
    return g_modIds;
}
std::mutex g_partyM;
std::vector<CoopPartnerInfo> g_party;
struct LocalVitals {
    int hp = -1, hpMax = 0, dragonHp = 0, dragonMax = 0;
};
LocalVitals g_localVitals;             // guarded by g_partyM
std::atomic<int> g_dragonHpNow{0};     // Arokh's health while the local player rides him (float at data+0x6b4), else 0
std::atomic<int> g_dragonHpSeenMax{0}; // highest value seen this ride: the dragon has no max field we know
std::vector<PartnerVitals> g_partnerVitals; // guarded by g_partyM
bool g_partyComplete = false;
std::mutex g_lanM;
std::vector<LanServer> g_lan;
std::atomic<uint64_t> g_lanRefreshAt{0}; // nowMs() + 1 when a sweep was asked for
std::atomic<uint64_t> g_lanWantedAt{0};  // last lanServers() call: the browser keeps sweeping while the UI looks
std::atomic<bool> g_lanScanning{false};
std::mutex g_launchM;
std::string g_launchLevel, g_matchLevel; // g_matchLevel: the level the redirect stands in for (hash of the real name)
bool g_launchPending = false;
bool g_launchDone = false; // this match already started its New Game
std::atomic<bool> g_launchTaps{false};
std::atomic<bool> g_redirectActive{false};
bool g_launchDirect = false;  // g_launchM: the pending / running launch loads the map in place of "Level 0 - Intro"
std::string g_launchCampaign; // g_launchM: co-op: the server's campaign (v18 MatchConfig.campaign, "" = the disc's)
std::string g_redirectFrom;   // g_launchM: the level name the file redirect replaces (what the lifecycle hooks report)
constexpr const char* kIntroLevel = "Level 0 - Intro"; // New Game opens this (the movie) before the first level
std::function<void(const std::string&, const std::string&)> g_redirectFn;
std::vector<std::string> g_extraLevels;
constexpr const char* kFirstLevel = "Level 1A - Surdana"; // the level New Game opens after the intro

// ---- co-op transport state (drakan_coop talks to the peer through this session's MatchClient) ----
std::mutex g_coopM; // everything below
std::deque<drakan::net::CoopCreatures> g_coopInCreatures;
std::deque<drakan::net::CoopEvent> g_coopInEvents;
std::deque<drakan::net::CoopCreatures> g_coopOutCreatures;
std::deque<drakan::net::CoopEvent> g_coopOutEvents;
CoopLink g_coopLink;
std::atomic<bool> g_coopMode{false};
uint64_t g_sessionSerial = 0;
constexpr size_t kCoopQueueMax = 8192;
struct LevelChangeOut {
    uint32_t destHash = 0;
    float pos[3] = {};
};
std::mutex g_lcM;
std::deque<LevelChangeOut> g_lcOut; // EE thread (exit listener) -> network thread

// The follower's check of a LevelChange (netcode.md "Level follow check"): after the leader's message the follower
// fires the same exit; when the next level has finished loading its hash must equal the message's destHash.
struct FollowCheck {
    bool active = false;
    uint32_t destHash = 0;
    float exit[3] = {0, 0, 0};
    uint64_t loadsAtStart = 0; // g_levelLoads when the wait for a load began
    double startedAt = 0;
    double retryAt = 0; // > 0: a mismatch was reported, the exit list is searched at this time
    int attempt = 0;
};
std::mutex g_followM;
std::deque<drakan::net::LevelChange> g_followIn; // network thread -> EE thread, oldest exit first
bool g_followReset = false;                      // guarded by g_followM
std::atomic<uint64_t> g_levelLoads{0};           // playable level loads finished (written by the lifecycle listener)
FollowCheck g_follow;                            // EE thread
uint32_t g_testDestHash = 0; // test aid DRAKAN_NET_TEST_LC_DEST=<level name>: the destination the follower expects
constexpr double kFollowTimeoutSec = 45.0; // no level load after the message: the exit did not fire, fire it again
constexpr int kFollowMaxAttempts = 3;

void resetFollow() {
    std::lock_guard<std::mutex> l(g_followM);
    g_followIn.clear();
    g_followReset = true;
    drakan_levelchange::cancelFollow();
}

// ---- combat (PvP) state shared between the network thread, the EE thread and the UI ----
struct ClaimOut {
    uint8_t victim = 0, weapon = 0;
    uint16_t damage = 0;
    bool dragon = false;
};
std::mutex g_combatM; // g_claims, g_owner, g_board
std::deque<ClaimOut> g_claims;
struct GhostTarget {
    int player;
    bool dragon;
    uint8_t breath = 0; // a dragon body: the breath its rider holds (PlayerState.breath)
};
std::map<int, GhostTarget> g_ghostToPlayer;
std::map<int, int> g_playerToGhost; // EE thread writes, anyone reads
Scoreboard g_board;
double g_deadSince = -1;   // net thread: when the server declared the local player dead
double g_respawnDelay = 0; // seconds
uint64_t g_playingSinceServerMs = 0;
bool g_havePlayingSince = false;

void pushCmd(Cmd c) {
    std::lock_guard<std::mutex> l(g_cmdM);
    g_cmds.push_back(std::move(c));
}
bool popCmd(Cmd& out) {
    std::lock_guard<std::mutex> l(g_cmdM);
    if (g_cmds.empty())
        return false;
    out = std::move(g_cmds.front());
    g_cmds.pop_front();
    return true;
}

void addChat(int player, const std::string& who, const std::string& text) {
    if (player != 0)
        netLog("chat: <%s> %s", who.c_str(), text.c_str());
    else
        netLog("chat (system): %s", text.c_str());
    std::lock_guard<std::mutex> l(g_stM);
    g_chat.push_back({player, who, text, nowSec()});
    if (g_chat.size() > 64)
        g_chat.erase(g_chat.begin());
}

// `direct`: a deathmatch map is loaded in place of the intro level itself (Multiplayer maps: no movie, no cut scene, no
// intro taps, straight into the arena). Co-op keeps the old route: New Game, intro, the first level of the campaign.
// Called with g_launchM held (or from the network thread's cleanup).
void setRedirect(const std::string& level, bool direct = false) {
    if (!g_redirectFn)
        return;
    if (level.empty() || (!direct && (level == kFirstLevel || level == drakan_game::firstLevel()))) {
        // (the chosen game's own first level: New Game already opens it, for Order of the Flame through the campaign
        // redirect)
        g_redirectFn("", "");
        g_redirectActive.store(false);
        g_redirectFrom.clear();
    } else {
        g_redirectFrom = direct ? kIntroLevel : kFirstLevel;
        g_redirectFn(g_redirectFrom, level);
        g_redirectActive.store(true);
    }
}

// The name of the level whose FNV-1a hash this is (disc levels and the mod layer's levels), "" when unknown.
std::string levelNameForHash(uint32_t hash) {
    for (const auto& n : drakan::net::campaignLevels())
        if (fnv32(n) == hash)
            return n;
    for (const std::string& n : g_extraLevels)
        if (fnv32(n) == hash)
            return n;
    return {};
}

// Every level title this game knows: the disc's and the mod layer's (a co-op save may name only these).
std::vector<std::string> knownLevels() {
    auto out = drakan::net::campaignLevels();
    out.insert(out.end(), g_extraLevels.begin(), g_extraLevels.end());
    return out;
}

bool levelInstalled(const std::string& levelOrMap) {
    std::string level = levelOrMap;
    if (const drakan::net::ArenaDef* arena = drakan_arena::findMap(levelOrMap))
        level = arena->level; // a multiplayer map: its base level has to be here
    for (const auto& n : drakan::net::campaignLevels())
        if (level == n)
            return true;
    for (const std::string& n : g_extraLevels)
        if (level == n)
            return true;
    return false;
}

std::string g_launchError; // guarded by g_launchM

// The game card index of a co-op campaign id ("" = the disc game), -1 when it is not installed here.
int campaignGameIndex(const std::string& campaign) {
    const std::vector<drakan_game::GameInfo> games = drakan_game::games();
    for (size_t i = 0; i < games.size(); ++i)
        if (campaign.empty() ? games[i].kind == drakan_game::Game::Drakan : games[i].id == campaign)
            return static_cast<int>(i);
    return -1;
}

// Start a New Game at the match level when the server enters Loading or we join a match in progress.
void requestLaunch(const std::string& levelOrMap, bool direct, const std::string& campaign = {}) {
    std::lock_guard<std::mutex> l(g_launchM);
    if (g_launchDone)
        return;
    g_launchDone = true;
    // Co-op on a server that plays a campaign pack: the pack has to be here (the server requires it at join, so this
    // only trips for a pack turned off since).
    if (!direct && !campaign.empty() && campaignGameIndex(campaign) < 0) {
        g_launchError = "This server plays the campaign '" + campaign + "', which is not installed here";
        netLog("launch refused: %s", g_launchError.c_str());
        return;
    }
    std::string level = levelOrMap;
    if (const drakan::net::ArenaDef* arena = drakan_arena::findMap(levelOrMap))
        level = arena->level;
    // OotF requires identical level files on the client and the server. A map this client does not have (a mod pack
    // level that is not installed) cannot be played: say so instead of loading something else.
    if (!levelInstalled(levelOrMap)) {
        g_launchError = "Level files mismatch: '" + levelOrMap + "' is not installed here (mod pack missing?)";
        netLog("launch refused: %s", g_launchError.c_str());
        return;
    }
    g_launchError.clear();
    g_launchPending = true;
    g_launchLevel = level;
    g_matchLevel = level;
    g_launchDirect = direct;
    g_launchCampaign = direct ? std::string() : campaign;
    netLog("launch: New Game with level '%s'%s", level.c_str(), direct ? " (straight into the map, no intro)" : "");
}

void serviceLan(drakan::net::ServerBrowser& browser, uint64_t now, uint64_t& lastSweep) {
    using namespace drakan::net;
    const uint64_t asked = g_lanRefreshAt.exchange(0);
    const bool watching = g_lanWantedAt.load() != 0 && now - g_lanWantedAt.load() < 1500;
    if (asked || (watching && now - lastSweep > 2000)) {
        if (asked) {
            browser.clear();
            g_lanScanning.store(true);
        }
        browser.queryLan();
        lastSweep = now;
    }
    if (g_lanScanning.load() && now - lastSweep > 3000 && !asked)
        g_lanScanning.store(false);
    const std::vector<ServerEntry>& found = browser.poll();
    std::vector<LanServer> out;
    for (const ServerEntry& e : found) {
        if (e.ageMs > 8000)
            continue;
        LanServer s;
        s.host = e.host;
        s.port = e.port;
        s.name = e.info.name;
        s.level = e.info.level;
        s.mode = static_cast<int>(e.info.mode);
        s.players = e.info.players;
        s.maxPlayers = e.info.maxPlayers;
        s.passwordProtected = e.info.passwordProtected;
        s.inProgress = e.info.phase != MatchPhase::Lobby;
        s.pingMs = static_cast<int>(e.pingMs);
        s.mods = e.info.mods;
        out.push_back(std::move(s));
    }
    std::lock_guard<std::mutex> l(g_lanM);
    g_lan = std::move(out);
}

// ------------------------------------------------------------------------------------------------ network thread

// One session (hosting or joined) until leave() or exit. `legacy` = started from the DRAKAN_NET_* shortcut.
// ---- one session (net thread): runSession sets it up, SessionLoop ticks it until Leave, endSession tears it down

void publishState(const State& s) {
    std::lock_guard<std::mutex> l(g_stM);
    g_state = s;
}

// The co-op queues and link start empty in every session, and a new serial tells drakan_coop that the link changed.
void resetCoopTransport() {
    std::lock_guard<std::mutex> lk(g_coopM);
    ++g_sessionSerial;
    g_coopLink = CoopLink();
    g_coopInCreatures.clear();
    g_coopInEvents.clear();
    g_coopOutCreatures.clear();
    g_coopOutEvents.clear();
}

// Where this session's client connects: the host's own server on this PC, or the joined "host[:port]".
struct SessionEndpoint {
    std::string host = "127.0.0.1";
    uint16_t port = 0;
};
SessionEndpoint sessionEndpoint(const Cmd& c) {
    using drakan::net::basePort;
    SessionEndpoint ep;
    if (c.kind == Cmd::Host) {
        ep.port = c.host.port ? c.host.port : basePort();
        return ep;
    }
    const size_t colon = c.addr.rfind(':');
    ep.host = colon == std::string::npos ? c.addr : c.addr.substr(0, colon);
    const long p = colon == std::string::npos ? basePort() : std::strtol(c.addr.c_str() + colon + 1, nullptr, 10);
    ep.port = static_cast<uint16_t>(p > 0 && p < 65536 ? p : basePort());
    return ep;
}

// The match server's options for a Host command: the menu's choices, the map's and custom mode's rules, then the
// DRAKAN_* test aids.
drakan::net::ServerOptions buildServerOptions(const Cmd& c) {
    using namespace drakan::net;
    std::string level = c.host.level;
    if (level.empty()) {
        std::lock_guard<std::mutex> l(g_levelM);
        level = g_levelName;
    }
    ServerOptions so;
    applyDrakanPvpTuning(so); // custom modes can override the standard 3-second respawn delay below
    so.config.mode = c.host.mode == 2   ? MatchMode::Coop
                     : c.host.mode == 1 ? MatchMode::TeamDeathmatch
                                        : MatchMode::Deathmatch;
    if (so.config.mode == MatchMode::Coop) {
        so.config.campaign = c.host.campaign;
        if (!c.host.campaignPack.empty())
            so.requiredMods.push_back(c.host.campaignPack);
    }
    so.config.teams = static_cast<uint8_t>(std::clamp(c.host.teams, 2, static_cast<int>(kMaxTeams)));
    so.config.friendlyFire = so.config.mode == MatchMode::TeamDeathmatch && c.host.friendlyFire;
    if (const char* ml = std::getenv("DRAKAN_MP_MAP"); ml && *ml) // test aid: pick the map without the menu
        level = ml;
    so.config.level = (level.empty() ? std::string("any") : level).substr(0, kMaxLevelLength);
    // A custom game mode (mp_maps.ini [mode <id>]): the server runs its scoring, teams and objectives, and the mode
    // brings its game type (base) and limits.
    const drakan::net::ModeDef* customMode = nullptr;
    if (!c.host.modeId.empty() && so.config.mode != MatchMode::Coop)
        customMode = drakan_modes::customModes().find(c.host.modeId);
    if (customMode)
        so.config.mode = customMode->teamBase ? MatchMode::TeamDeathmatch : MatchMode::Deathmatch;
    if (const drakan::net::ArenaDef* arena = drakan_arena::findMap(level);
        arena && so.config.mode != MatchMode::Coop && arena->supportsOotfRules(arena->ootfRules) &&
        arena->supportsOotfRules(c.host.ootfRules) && drakan::net::matchFitsArena(so.config, customMode, *arena)) {
        // A multiplayer map: the server also owns its spawn choice and its pickups (MatchServer arena options).
        so.hasArena = true;
        so.arena = *arena;
        so.config.level = arena->name.substr(0, kMaxLevelLength);
        so.config.startHealth = arena->startHealth;
        if (const char* ps = std::getenv("DRAKAN_ARENA_PICKUP_SEC"); ps && *ps) // test aid: quick respawns
            for (drakan::net::ArenaPickup& p : so.arena.pickups)
                p.respawnSec = static_cast<uint32_t>(std::clamp(std::atoi(ps), 1, 3600));
    }
    so.config.serverName = c.host.serverName.substr(0, kMaxServerNameLength);
    so.config.fragLimit = static_cast<uint16_t>(std::clamp(c.host.fragLimit, 0, 65535));
    so.config.timeLimitSec = static_cast<uint16_t>(std::clamp(c.host.timeLimitSec, 0, 65535));
    so.modes = drakan_modes::customModes().modes();
    if (customMode)
        drakan::net::applyModeToConfig(*customMode, so.config); // its limits, respawn delay, start health
    // A map vote must not switch players onto a pack they were never required to have when they joined.
    if (so.config.mode != MatchMode::Coop) {
        const auto available = [&](const std::string& pack) {
            return pack.empty() ||
                   std::find(so.requiredMods.begin(), so.requiredMods.end(), pack) != so.requiredMods.end();
        };
        if (const auto pack = policy::definitionPack(so.arena.source); !available(pack))
            so.requiredMods.push_back(pack);
        if (customMode)
            if (const auto pack = policy::definitionPack(customMode->source); !available(pack))
                so.requiredMods.push_back(pack);
        for (const auto& me : drakan_arena::maps()) {
            if (!me.installed || !available(policy::definitionPack(me.source)))
                continue;
            if (const auto* a = drakan_arena::findMap(me.id);
                a && a->supportsOotfRules(a->ootfRules) && a->supportsOotfRules(c.host.ootfRules))
                so.rotation.push_back(*a);
        }
    }
    if (so.arena.ootfRules != drakan::net::OotfArenaRules::None)
        std::stable_sort(so.rotation.begin(), so.rotation.end(),
                         [](const auto& a, const auto& b) { return a.ootfOrder < b.ootfOrder; });
    so.autoRotateArena = c.host.ootfRules != OotfArenaRules::None;
    // Test aids for the menu host (the menu offers 5 .. 200 kills and 5 .. 60 minutes): a short match for the
    // harness.
    if (const char* fl = std::getenv("DRAKAN_MP_FRAG_LIMIT"); fl && *fl)
        so.config.fragLimit = static_cast<uint16_t>(std::clamp(std::atoi(fl), 0, 65535));
    if (const char* tl = std::getenv("DRAKAN_MP_TIME_LIMIT_SEC"); tl && *tl)
        so.config.timeLimitSec = static_cast<uint16_t>(std::clamp(std::atoi(tl), 0, 65535));
    so.config.maxPlayers = static_cast<uint8_t>(std::clamp(c.host.maxPlayers, 1, static_cast<int>(kMaxPlayers)));
    so.playerLimit = so.config.maxPlayers;
    if (so.hasArena)
        so.config.maxPlayers = std::min<uint8_t>(so.config.maxPlayers, so.arena.maxPlayers);
    so.password = c.host.password.substr(0, kMaxPasswordLength);
    so.serverId = std::random_device{}() | 1u;
    so.profileHash = g_profileHash;
    so.autoStartPlayers = c.host.autoStart ? 1 : 0;
    // Test aid DRAKAN_NET_AUTO_START_PLAYERS=<n>: the shortcut host waits in the lobby for n players (a
    // last-standing match with three: the third would otherwise join a match in progress and watch).
    if (const char* ap = std::getenv("DRAKAN_NET_AUTO_START_PLAYERS"); ap && *ap && c.host.autoStart)
        so.autoStartPlayers = static_cast<uint8_t>(std::clamp(std::atoi(ap), 1, static_cast<int>(kMaxPlayers)));
    if (const char* hr = std::getenv("DRAKAN_PVP_MAX_HIT_RANGE"); hr && *hr) // test aid: the harness's ghosts are held
    {
        so.maxHitRange = static_cast<float>(std::atof(hr)); // next to each player, far from the real spawns
        so.maxHitRangeRanged = so.maxHitRange;              // (also for breath and arrow claims)
    }
    if (const char* ds = std::getenv("DRAKAN_PVP_DAMAGE_SCALE"); ds && *ds)
        so.damageScale = std::clamp(static_cast<float>(std::atof(ds)), 0.1f, 100.0f);
    if (const char* rd = std::getenv("DRAKAN_PVP_RESPAWN_MS"); rd && *rd)
        so.config.respawnDelayMs = static_cast<uint16_t>(std::clamp(std::atoi(rd), 500, 60000));
    so.lobbyCountdownMs = 200;
    so.hostKick = true;
    so.mods = loadedMods();
    // The menu Start Match counts down 3 s (Status shows it); the shortcuts start at once.
    so.startCountdownMs = c.host.autoStart ? 0 : 3000;
    if (const char* sc = std::getenv("DRAKAN_MP_START_COUNTDOWN_MS"); sc && *sc)
        so.startCountdownMs = static_cast<uint32_t>(std::clamp(std::atoi(sc), 0, 60000));
    if (const char* rs = std::getenv("DRAKAN_MP_RESULTS_SEC"); rs && *rs)
        so.resultsDurationMs = static_cast<uint32_t>(std::clamp(std::atoi(rs), 1, 600)) * 1000u;
    so.loadTimeoutMs = c.host.autoStart ? 3000 : 120000; // a New Game from the title takes a while to load
    return so;
}

// Opens the host's server on the first free UDP port from `port` (updated to the one in use). On failure the error
// stays on screen until the UI leaves, and false is returned.
bool startServer(const Cmd& c, uint16_t& port, State& base, std::unique_ptr<drakan::net::UdpTransport>& serverT,
                 std::unique_ptr<drakan::net::MatchServer>& server) {
    using namespace drakan::net;
    const ServerOptions so = buildServerOptions(c);
    const bool validArena = c.host.ootfRules == OotfArenaRules::None || so.hasArena;
    serverT = std::make_unique<UdpTransport>();
    // The first free port from the requested one (a second instance on this PC takes the next, LAN discovery probes
    // ten ports).
    bool listening = false;
    for (uint16_t p = port; validArena && p < port + 10 && serverT->available() && !listening; ++p) {
        serverT = std::make_unique<UdpTransport>();
        listening = serverT->listen(p);
    }
    if (listening)
        port = serverT->localPort();
    if (!listening) {
        base.conn = Conn::Rejected;
        base.message = validArena ? "Cannot listen on UDP port " + std::to_string(port) + " (already in use?)"
                                  : "The selected map does not support these arena rules.";
        netLog("host: %s", base.message.c_str());
        publishState(base);
        while (!g_stop.load()) { // stay until the UI leaves, so it can show the message
            Cmd x;
            if (popCmd(x) && x.kind == Cmd::Leave)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return false;
    }
    server = std::make_unique<MatchServer>(*serverT, so);
    server->onLog = [](const std::string& s) { netLog("server: %s", s.c_str()); };
    serverT->setQueryResponder([&server](const std::vector<uint8_t>& req) { return server->answerQuery(req); });
    netLog("host: listening on UDP %u (profile hash %016llx, level '%s')", serverT->localPort(),
           static_cast<unsigned long long>(g_profileHash), so.config.level.c_str());
    return true;
}

// The running session: every pass (about 4 ms) takes the UI's commands, ticks the server (host) and the client,
// handles the client's events (onEvent) and then runs one pump per subsystem that exchanges state with the EE thread
// and the UI. Net thread only; the shared state each pump touches is behind that subsystem's mutex.
class SessionLoop {
public:
    SessionLoop(drakan::net::MatchClient& client, drakan::net::MatchServer* server, const State& base,
                const SessionEndpoint& endpoint, const std::string& name, bool legacy,
                drakan::net::ServerBrowser& browser, uint64_t& lastSweep)
        : client_(client), server_(server), base_(base), endpoint_(endpoint), name_(name), legacy_(legacy),
          browser_(browser), lastSweep_(lastSweep) {}

    void run() {
        while (!g_stop.load() && !leaving_) {
            const uint64_t now = nowMs();
            pumpCommands(now);
            if (leaving_)
                break;
            serviceLan(browser_, now, lastSweep_);
            if (server_)
                server_->tick(now);
            client_.tick(now);
            g_coopMode.store(client_.connected() && client_.config().mode == drakan::net::MatchMode::Coop);
            pumpConnect(now);
            drakan::net::ClientEvent ev;
            while (client_.pollEvent(ev))
                std::visit([this, now](auto& e) { onEvent(e, now); }, ev);

            const bool connected = client_.connected();
            if (connected != wasConnected_) {
                netLog("%s (player id %u, tick rate %u Hz)", connected ? "connected" : "connection lost",
                       client_.playerId(), client_.tickRateHz());
                wasConnected_ = connected;
            }
            pumpArenaWorld(now, connected);
            pumpSaves(connected);
            if (connected)
                pumpMatchPhase(now);
            pumpHitClaims(connected);
            pumpCoop(connected);
            pumpCharacter(connected);
            pumpLocalPose(now, connected);
            pumpVitals(now, connected);
            pumpRemotes(now, connected);
            publishUi(now, connected);
            logStats(now, connected);
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
    }

private:
    // ---- UI commands (the public API queues them)
    void pumpCommands(uint64_t now) {
        using namespace drakan::net;
        Cmd cmd;
        while (popCmd(cmd)) {
            switch (cmd.kind) {
                case Cmd::Leave:
                    leaving_ = true;
                    break;
                case Cmd::Start:
                    if (server_ && !server_->startMatch(now))
                        netLog("start refused (not in the lobby, or nobody connected)");
                    break;
                case Cmd::Ready:
                    client_.sendReady(cmd.flag);
                    break;
                case Cmd::Kick:
                    if (!client_.sendKick(static_cast<PlayerId>(cmd.value)))
                        netLog("kick refused (not connected)");
                    break;
                case Cmd::Results:
                    netLog("results: button %d%s", cmd.value,
                           client_.sendResultsAction(static_cast<ResultsChoice>(cmd.value)) ? "" : " (not sent)");
                    break;
                case Cmd::Vote:
                    client_.sendMapVote(cmd.value < 0 ? drakan::net::kNoVote : static_cast<uint8_t>(cmd.value));
                    break;
                case Cmd::Chat:
                    client_.sendChat(cmd.text);
                    break;
                default: // Host / Join while in a session: ignored (the API refuses them first)
                    break;
            }
        }
    }

    // ---- connecting: the shortcut (legacy) sessions retry every 2 s, a menu join tries once
    void pumpConnect(uint64_t now) {
        using namespace drakan::net;
        const std::string& host = endpoint_.host;
        const uint16_t port = endpoint_.port;
        if (!client_.connected() && !client_.rejected() && !failed_ && !wasConnected_ &&
            (!tried_ || (client_.state() == ClientState::Disconnected && now - lastConnectTry_ > 2000))) {
            if (tried_ && !legacy_) { // a menu join does not retry forever
                failed_ = true;
                failMessage_ = "Could not connect to " + host + ":" + std::to_string(port);
            } else {
                tried_ = true;
                lastConnectTry_ = now;
                netLog("connecting to %s:%u as '%s'", host.c_str(), port, name_.c_str());
                if (!client_.connect(host, port, now)) {
                    netLog("cannot use address %s:%u", host.c_str(), port);
                    failed_ = true;
                    failMessage_ = "Cannot use address " + host + ":" + std::to_string(port);
                }
            }
        }
        if (client_.rejected() && !rejectLogged_) {
            rejectLogged_ = true;
            netLog("REJECTED by the server: reason %d, '%s' (server protocol %u, ours %u)",
                   static_cast<int>(client_.rejectInfo().reason), client_.rejectInfo().message.c_str(),
                   client_.rejectInfo().serverVersion, kProtocolVersion);
        }
    }

    // ---- client events (one overload per ClientEvent alternative; the others are ignored)
    template <typename Event>
    void onEvent(const Event&, uint64_t) {}

    void onEvent(const drakan::net::DisconnectedEvent& d, uint64_t now) {
        netLog("disconnected%s", d.wasRejected ? " (rejected)" : "");
        loadDoneSent_ = false;
        if (wasConnected_) {
            failed_ = true;
            const uint64_t rx = client_.lastRxMs();
            endNotice_ = failMessage_ =
                policy::disconnectNotice(rx != 0 && now >= rx ? now - rx : policy::kHostLeftSilenceMs);
            netLog("server gone: '%s' (silent for %llu ms)", failMessage_.c_str(),
                   static_cast<unsigned long long>(rx != 0 && now >= rx ? now - rx : 0));
            // Keep the error for the title lobby, which acknowledges it with Leave.
            // A loaded native level otherwise keeps accepting input after the socket closes.
            requestReturnToTitle();
        }
        tried_ = legacy_ && !failed_ ? false : tried_;
    }
    void onEvent(const drakan::net::PlayerJoin& j, uint64_t) {
        netLog("player %u '%s' joined", j.player, j.name.c_str());
        addChat(0, "", j.name + " joined");
    }
    void onEvent(const drakan::net::PlayerLeave& l, uint64_t) { netLog("player %u left", l.player); }
    void onEvent(const drakan::net::Chat& ch, uint64_t) {
        const auto it = client_.roster().find(ch.player);
        // Player 0 is the server's own line (MatchServer::announce: flags, "<name> is out of lives"): no name.
        addChat(ch.player,
                ch.player == 0                 ? std::string()
                : it != client_.roster().end() ? it->second.name
                                               : std::string("?"),
                ch.text);
    }
    void onEvent(const drakan::net::CoopAuthority& ca, uint64_t) {
        netLog("co-op authority: player %u%s", ca.player, ca.player == client_.playerId() ? " (us)" : "");
    }
    void onEvent(drakan::net::CoopCreatures& cc, uint64_t) {
        std::lock_guard<std::mutex> lk(g_coopM);
        g_coopInCreatures.push_back(std::move(cc));
        if (g_coopInCreatures.size() > 64)
            g_coopInCreatures.pop_front();
    }
    void onEvent(const drakan::net::CoopEvent& ce, uint64_t) {
        std::lock_guard<std::mutex> lk(g_coopM);
        if (g_coopInEvents.size() < kCoopQueueMax)
            g_coopInEvents.push_back(ce);
    }
    void onEvent(const drakan::net::PickupState& pu, uint64_t) { drakan_arena::onPickupState(pu); }
    void onEvent(const drakan::net::LevelChange& lc, uint64_t) {
        // The leader went through a level exit: fire the same exit in our copy of the level (the world position
        // of the trigger is the same on every machine, drakan_levelchange).
        netLog("player %u changed level through the exit at %.0f %.0f %.0f (destination hash %08x): following",
               lc.player, static_cast<double>(lc.exit[0]), static_cast<double>(lc.exit[1]),
               static_cast<double>(lc.exit[2]), lc.destHash);
        std::lock_guard<std::mutex> fl(g_followM);
        if (g_followIn.size() < 2 * drakan::net::kMaxCoopRoute)
            g_followIn.push_back(lc);
    }
    void onEvent(const drakan::net::Hit& hit, uint64_t) {
        netLog("hit: player %u hit player %u for %u (weapon %u), health now %u", hit.attacker, hit.victim, hit.damage,
               hit.weapon, hit.healthAfter);
        drakan_pvp::onServerHit(hit.attacker, hit.victim, hit.weapon, hit.damage, hit.healthAfter, hit.dragon);
    }
    void onEvent(const drakan::net::Death& dth, uint64_t) {
        using namespace drakan::net;
        const auto nameOf = [&](PlayerId id) {
            const auto r = client_.roster().find(id);
            return r != client_.roster().end() ? r->second.name : std::string("?");
        };
        netLog("death: player %u killed by player %u (weapon %u)", dth.victim, dth.killer, dth.weapon);
        {
            std::lock_guard<std::mutex> lk(g_combatM);
            KillFeedEntry k;
            k.killer = dth.killer;
            k.victim = dth.victim;
            k.killerName = nameOf(dth.killer);
            k.victimName = nameOf(dth.victim);
            k.weapon = dth.weapon;
            {
                // The killer's held item as of its newest state: the hand that struck, the bow for a projectile.
                drakan::net::PlayerState ks;
                uint32_t ksMs = 0;
                uint32_t record = 0;
                if (client_.newestSample(dth.killer, ks, ksMs))
                    record = dth.weapon == drakan::net::kHitMeleeRight ? ks.weaponRight : ks.weaponLeft;
                else if (dth.killer == client_.playerId()) {
                    std::lock_guard<std::mutex> ll(g_s.m);
                    record = dth.weapon == drakan::net::kHitMeleeRight ? g_s.local.weaponRight : g_s.local.weaponLeft;
                }
                k.weaponName = drakan::net::weaponDisplayName(dth.weapon, record);
            }
            k.at = nowSec();
            g_board.killFeed.push_back(std::move(k));
            if (g_board.killFeed.size() > 8)
                g_board.killFeed.erase(g_board.killFeed.begin());
            if (dth.victim == client_.playerId())
                g_deadSince = nowSec();
        }
        drakan_pvp::onServerDeath(dth.victim, dth.killer, dth.weapon);
    }
    void onEvent(const drakan::net::Respawn& rsp, uint64_t) {
        netLog("respawn: player %u at spawn %u with health %u", rsp.player, rsp.spawnIndex, rsp.health);
        if (rsp.player == client_.playerId()) {
            std::lock_guard<std::mutex> lk(g_combatM);
            g_deadSince = -1;
        }
        drakan_pvp::onServerRespawn(rsp.player, rsp.spawnIndex, rsp.health);
    }
    void onEvent(const drakan::net::Score& sc, uint64_t) {
        if (sc.lives != drakan::net::kLivesUnlimited)
            netLog("score: player %u kills %u deaths %u points %d lives %u%s", sc.player, sc.kills, sc.deaths,
                   static_cast<int>(sc.score), sc.lives, sc.eliminated ? " (eliminated)" : "");
        else
            netLog("score: player %u kills %u deaths %u points %d (team kills %u / %u, team points %d / %d)", sc.player,
                   sc.kills, sc.deaths, static_cast<int>(sc.score), sc.teamKills[0], sc.teamKills[1],
                   static_cast<int>(sc.teamScore[0]), static_cast<int>(sc.teamScore[1]));
    }
    void onEvent(const drakan::net::PhaseChange& pc, uint64_t) {
        using namespace drakan::net;
        drakan_pvp::onServerPhase(static_cast<uint8_t>(pc.phase));
        if (pc.phase == MatchPhase::Lobby) {
            resetFollow();
            std::lock_guard<std::mutex> l(g_launchM);
            g_launchDone = false;
            setRedirect("");
        }
        // An automatic rotation can start loading while this client is still in the previous arena.
        const bool hostLeftResults = pc.byHost && pc.phase == MatchPhase::Lobby;
        if (hostLeftResults || (pc.phase == MatchPhase::Loading && nextMatchNeedsTitle_)) {
            nextMatchNeedsTitle_ = false;
            netLog(hostLeftResults ? "host chose from the results: returning to the title"
                                   : "next match loading: returning to the title");
            requestReturnToTitle();
        }
        if (pc.phase == MatchPhase::Results) {
            const MatchOutcome o = client_.outcome();
            std::string rows;
            for (const drakan::net::ScoreRow& r : client_.scoreboard())
                rows += " [" + std::to_string(r.player) + " '" + r.name + "' " + std::to_string(r.kills) + "/" +
                        std::to_string(r.deaths) + "]";
            netLog("match over (%s): %s, results (kills/deaths):%s", endReasonText(o.reason, "ended"),
                   o.tie                   ? "tie"
                   : o.winner != kNoPlayer ? ("player " + std::to_string(o.winner) + " wins").c_str()
                                           : ("team " + std::to_string(o.winningTeam) + " wins").c_str(),
                   rows.c_str());
        }
        if (pc.phase == MatchPhase::Playing) {
            nextMatchNeedsTitle_ = !legacy_;
            std::lock_guard<std::mutex> lk(g_combatM);
            g_playingSinceServerMs = pc.serverTimeMs;
            g_havePlayingSince = true;
            g_board.killFeed.clear();
            g_deadSince = -1;
        }
    }

    static const char* endReasonText(drakan::net::EndReason reason, const char* otherwise) {
        using drakan::net::EndReason;
        return reason == EndReason::FragLimit      ? "frag limit"
               : reason == EndReason::TimeLimit    ? "time limit"
               : reason == EndReason::LastStanding ? "last one standing"
                                                   : otherwise;
    }

    // ---- co-op saves kept by a dedicated server (drakan_coop_saves.h): the world owner uploads its slot saves and
    // takes the save a launched match starts from. Never when hosting (the save is already ours) or for a shortcut.
    bool worldOwner(bool connected) const {
        return connected && !server_ && !legacy_ && client_.config().mode == drakan::net::MatchMode::Coop &&
               client_.isCoopAuthority();
    }

    void pumpSaves(bool connected) {
        using namespace drakan::net;
        const MatchPhase phase = client_.phase();
        if (phase != savePhase_) {
            if (phase == MatchPhase::Lobby || phase == MatchPhase::Loading) { // a new match: a save may come again
                saveDecided_ = false;
                saveWaitSinceMs_ = 0;
                drakan_coop_saves::dropLaunchSave();
            }
            savePhase_ = phase;
        }
        // Only a server that keeps co-op saves gets them: any other one would drop every upload.
        const bool owner = worldOwner(connected);
        const bool upload = owner && phase == MatchPhase::Playing && client_.config().serverSaves;
        drakan_coop_saves::setUploading(upload);
        drakan_coop_saves::Upload up;
        if (upload && drakan_coop_saves::takeUpload(knownLevels(), up))
            netLog("co-op save of '%s' (%s, %zu bytes): %s", up.level.c_str(), up.label.c_str(), up.blob.size(),
                   client_.uploadSave(up.level, up.label, up.blob) ? "uploading to the server" : "not sent");
        MatchClient::ReceivedSave rs;
        if (!client_.takeReceivedSave(rs))
            return;
        bool launched = false;
        {
            std::lock_guard<std::mutex> l(g_launchM);
            launched = g_launchDone;
        }
        // Only the save of a match about to start, for the world owner, once: anything else is dropped unread.
        if (!owner || launched || saveDecided_ || (phase != MatchPhase::Loading && phase != MatchPhase::Playing)) {
            netLog("a save from the server was dropped (%s)",
                   !owner ? "not the co-op world owner" : "the match was already started");
            return;
        }
        saveDecided_ = true;
        std::string err;
        if (drakan_coop_saves::acceptLaunchSave(rs.data, client_.config().level, knownLevels(), err)) {
            netLog("the match starts from the server's save '%s' of '%s' (%zu bytes)", rs.label.c_str(),
                   rs.level.c_str(), rs.data.size());
        } else {
            netLog("the server's save was refused: %s; New Game instead", err.c_str());
            const std::string line = err + ". The match starts from its level instead.";
            addChat(0, "", line);
            std::lock_guard<std::mutex> l(g_stM);
            g_chatAtPlay = line; // it fades during the load and the opening scene: said again once the HUD is up
        }
    }

    // The world owner waits a moment at a co-op launch on a dedicated server: the save a launched match starts from
    // follows the phase change (a tick later, then 16 KiB a tick). True while waiting.
    bool waitingForSave(uint64_t now) {
        constexpr uint64_t kSaveGraceMs = 1500, kSaveArrivalMs = 60000;
        if (saveDecided_ || !worldOwner(true))
            return false;
        {
            std::lock_guard<std::mutex> l(g_launchM);
            if (g_launchDone)
                return false;
        }
        if (saveWaitSinceMs_ == 0) {
            saveWaitSinceMs_ = now;
            netLog("co-op world owner: waiting a moment for a save from the server");
        }
        const uint64_t waited = now - saveWaitSinceMs_;
        if (waited < kSaveGraceMs || (client_.receivingSave() && waited < kSaveArrivalMs))
            return true;
        saveDecided_ = true;
        netLog("no save from the server: New Game");
        return false;
    }

    // ---- match phase: level launch and LoadDone (connected only)
    void pumpMatchPhase(uint64_t now) {
        using namespace drakan::net;
        if (client_.phase() != lastPhase_) {
            netLog("phase -> %d (match level '%s')", static_cast<int>(client_.phase()), client_.config().level.c_str());
            lastPhase_ = client_.phase();
            loadDoneSent_ = false;
            // A new match loads its level from the title: the hash of the level of the match before (the title
            // was reached by "Quit to Title", which reports no load) must not count as "our level is up".
            if (client_.phase() == MatchPhase::Loading)
                g_levelHash.store(0);
        }
        if (!legacy_ && (client_.phase() == MatchPhase::Loading || client_.phase() == MatchPhase::Playing) &&
            !waitingForSave(now))
            requestLaunch(client_.config().level, client_.config().mode != MatchMode::Coop, client_.config().campaign);
        // LoadDone only once our own level is up (a New Game from the title needs the intro and the load first).
        if (client_.phase() == MatchPhase::Loading && !loadDoneSent_ && g_levelHash.load() != 0)
            loadDoneSent_ = client_.sendLoadDone();
    }

    // ---- the arena world mode (drakan_arena) follows the session: on for a deathmatch match that is loading,
    // playing or showing its results; a menu launched match strips the campaign from any level, the DRAKAN_NET_*
    // shortcuts only for a multiplayer map.
    void pumpArenaWorld(uint64_t now, bool connected) {
        using namespace drakan::net;
        const bool dm =
            policy::arenaWorldWanted(true, connected, client_.config().mode == MatchMode::Coop,
                                     client_.phase() == MatchPhase::Loading || client_.phase() == MatchPhase::Playing ||
                                         client_.phase() == MatchPhase::Results);
        const drakan::net::ArenaDef* found = dm ? drakan_arena::findMap(client_.config().level) : nullptr;
        const bool want = dm && (!legacy_ || found);
        // setSession copies the whole ArenaDef: only when the session's inputs change (or the periodic refresh).
        if (!arenaSet_ || want != lastArenaWant_ || found != lastArenaDef_ ||
            client_.config().modeId != lastArenaModeId_ || now - lastArenaSetMs_ >= kArenaRefreshMs) {
            const drakan::net::ArenaDef* def = found;
            // A custom game mode's `loadout` is given on top of the map's.
            drakan::net::ArenaDef withMode;
            if (def && !client_.config().modeId.empty())
                if (const drakan::net::ModeDef* m = drakan_modes::customModes().find(client_.config().modeId);
                    m && !m->loadout.empty()) {
                    withMode = *def;
                    for (uint32_t id : m->loadout)
                        if (std::find(withMode.loadout.begin(), withMode.loadout.end(), id) == withMode.loadout.end())
                            withMode.loadout.push_back(id);
                    def = &withMode;
                }
            drakan_arena::setSession(want, def);
            arenaSet_ = true;
            lastArenaWant_ = want;
            lastArenaDef_ = found;
            lastArenaModeId_ = client_.config().modeId;
            lastArenaSetMs_ = now;
        }
        drakan_arena::setLocalPlayer(connected ? client_.playerId() : 0);
        drakan_arena::setNeutralDragon(connected && client_.phase() == MatchPhase::Playing ? client_.neutralDragon()
                                                                                           : std::nullopt);
    }

    // ---- outgoing hit claims from the EE thread (the server validates them)
    void pumpHitClaims(bool connected) {
        if (!connected) {
            drakan_pvp::setLocalPlayer(0);
            return;
        }
        std::deque<ClaimOut> claims;
        {
            std::lock_guard<std::mutex> lk(g_combatM);
            claims.swap(g_claims);
        }
        for (const ClaimOut& cl : claims) {
            const bool sent = client_.sendHit(cl.victim, cl.weapon, cl.damage, cl.dragon);
            netLog("claim: hit on player %u, weapon %u, damage %u%s", cl.victim, cl.weapon, cl.damage,
                   sent ? "" : " (not sent)");
        }
        drakan_pvp::setLocalPlayer(client_.playerId());
    }

    // ---- co-op: the link for drakan_coop, then the outgoing creature stream / events and the host's level changes
    void pumpCoop(bool connected) {
        using namespace drakan::net;
        const bool coopMatch = connected && client_.config().mode == MatchMode::Coop;
        const bool active = coopMatch && client_.phase() == MatchPhase::Playing;
        g_coopMode.store(coopMatch);
        CoopLink link;
        link.active = active;
        link.host = active && client_.isCoopAuthority();
        link.self = client_.playerId();
        link.authority = client_.coopAuthority();
        link.players = static_cast<int>(client_.roster().size());
        for (const auto& kv : client_.roster())
            if (kv.first != client_.playerId()) {
                link.partner = kv.first;
                break;
            }
        std::deque<CoopCreatures> oc;
        std::deque<CoopEvent> oe;
        {
            std::lock_guard<std::mutex> lk(g_coopM);
            link.session = g_sessionSerial;
            g_coopLink = link;
            if (active) {
                oc.swap(g_coopOutCreatures);
                oe.swap(g_coopOutEvents);
            } else {
                g_coopOutCreatures.clear();
                g_coopOutEvents.clear();
                g_coopInCreatures.clear();
                g_coopInEvents.clear();
            }
        }
        for (const CoopCreatures& c : oc)
            client_.sendCoopCreatures(c);
        for (const CoopEvent& e : oe)
            client_.sendCoopEvent(e);
        // A level change goes out from the one the server lets lead: the co-op authority, else the lowest id.
        std::deque<LevelChangeOut> lcs;
        {
            std::lock_guard<std::mutex> lk(g_lcM);
            lcs.swap(g_lcOut);
        }
        if (connected && client_.phase() == MatchPhase::Playing) {
            const bool leader =
                client_.config().mode == MatchMode::Coop
                    ? client_.isCoopAuthority()
                    : (!client_.roster().empty() && client_.roster().begin()->first == client_.playerId());
            if (leader)
                for (const LevelChangeOut& l : lcs) {
                    netLog("level change: telling the others (exit %.0f %.0f %.0f, destination hash %08x)",
                           static_cast<double>(l.pos[0]), static_cast<double>(l.pos[1]), static_cast<double>(l.pos[2]),
                           l.destHash);
                    client_.sendLevelChange(l.destHash, l.pos);
                }
        }
    }

    // ---- the co-op character picked in the lobby goes to the server (it relays it to everybody with Status)
    void pumpCharacter(bool connected) {
        if (!connected)
            charSent_ = false;
        else if (client_.phase() == drakan::net::MatchPhase::Lobby) {
            const uint16_t ch = drakan_coop_character::selected();
            if (!charSent_ || ch != lastChar_) {
                charSent_ = client_.sendCharacter(ch);
                lastChar_ = ch;
            }
        }
    }

    // ---- outgoing: the pose the EE thread last published, at 20 Hz, and the pickups it claimed
    void pumpLocalPose(uint64_t now, bool connected) {
        if (!connected || now - lastSend_ < kSendIntervalMs)
            return;
        lastSend_ = now;
        drakan::net::PlayerState s;
        bool have;
        uint64_t at;
        {
            std::lock_guard<std::mutex> l(g_s.m);
            s = g_s.local;
            have = g_s.haveLocal;
            at = g_s.localAtMs;
        }
        if (!have || now - at > kStaleLocalMs)
            s.levelHash = 0;
        if (client_.sendState(s))
            ++statSent_;
        // A pickup claim is validated against the collector's latest position.
        uint16_t pickup = 0;
        while (drakan_arena::takePickupClaim(pickup)) {
            const bool sent = client_.sendPickupClaim(pickup);
            netLog("claim: pickup %u%s", pickup, sent ? "" : " (not sent)");
        }
    }

    // ---- co-op health: own to the server about 5 times a second (and at once on a change), the partners' into the
    // party panel's feed.
    void pumpVitals(uint64_t now, bool connected) {
        // Function statics, as before the split: the send throttle carries over from one session to the next.
        static uint64_t lastVitals = 0;
        static LocalVitals sentV;
        LocalVitals lv;
        std::vector<PartnerVitals> pv;
        if (connected)
            for (const auto& kv : client_.roster())
                if (kv.first != client_.playerId() && kv.second.hasVitals)
                    pv.push_back({kv.first, kv.second.vitals.hp, kv.second.vitals.maxHp, kv.second.vitals.dragonHp,
                                  kv.second.vitals.dragonMaxHp});
        {
            std::lock_guard<std::mutex> l(g_partyM);
            lv = g_localVitals;
            if (pv.size() != g_partnerVitals.size() || !std::equal(pv.begin(), pv.end(), g_partnerVitals.begin(),
                                                                   [](const PartnerVitals& a, const PartnerVitals& b) {
                                                                       return a.player == b.player && a.hp == b.hp;
                                                                   }))
                for (const PartnerVitals& e : pv)
                    netLog("vitals: player %d hp %d / %d", e.player, e.hp, e.hpMax);
            g_partnerVitals = std::move(pv);
        }
        const bool changed = lv.hp != sentV.hp || lv.hpMax != sentV.hpMax || lv.dragonHp != sentV.dragonHp;
        if (connected && lv.hp >= 0 && (changed || now - lastVitals >= 200) && now - lastVitals >= 60) {
            lastVitals = now;
            if (changed)
                netLog("vitals: sent hp %d / %d", lv.hp, lv.hpMax);
            sentV = lv;
            drakan::net::PlayerVitals v;
            v.hp = static_cast<uint16_t>(std::clamp(lv.hp, 0, 65535));
            v.maxHp = static_cast<uint16_t>(std::clamp(lv.hpMax, 0, 65535));
            v.dragonHp = static_cast<uint16_t>(std::clamp(lv.dragonHp, 0, 65535));
            v.dragonMaxHp = static_cast<uint16_t>(std::clamp(lv.dragonMax, 0, 65535));
            client_.sendVitals(v);
        }
    }

    // ---- incoming: interpolated remote states for the EE thread
    void pumpRemotes(uint64_t now, bool connected) {
        std::lock_guard<std::mutex> l(g_s.m);
        g_s.playing = connected && client_.phase() == drakan::net::MatchPhase::Playing;
        for (auto it = g_s.remotes.begin(); it != g_s.remotes.end();) {
            if (!connected || !client_.roster().count(it->first)) {
                it = g_s.remotes.erase(it);
            } else
                ++it;
        }
        if (!connected)
            return;
        for (const auto& kv : client_.roster()) {
            if (kv.first == client_.playerId())
                continue;
            drakan::net::PlayerState ps;
            uint32_t sampleMs;
            if (!client_.newestSample(kv.first, ps, sampleMs)) {
                g_s.remotes.erase(kv.first); // a respawn invalidated the previous life's pose
                continue;
            }
            RemoteIn& r = g_s.remotes[kv.first];
            r.name = kv.second.name;
            r.state = ps;
            r.sampleServerMs = sampleMs;
            r.serverNowMs = client_.serverTimeAt(now);
            r.wallMs = now;
        }
    }

    // ---- state for the UI and the scoreboard (see kUiPublishMs). The kill feed does not wait: onEvent appends to
    // g_board itself.
    void publishUi(uint64_t now, bool connected) {
        const std::tuple<bool, bool, bool, int, size_t> uiKey{client_.rejected(), connected, failed_,
                                                              connected ? static_cast<int>(client_.phase()) : -1,
                                                              connected ? client_.roster().size() : 0};
        if (uiKey == lastUiKey_ && now - lastUiPublishMs_ < kUiPublishMs)
            return;
        lastUiKey_ = uiKey;
        lastUiPublishMs_ = now;
        const std::vector<Player> boardRoster = publishLobbyState(now, connected); // for the ping / time columns
        publishScoreboard(now, connected, boardRoster);
    }

    // Publishes the lobby / connection state; returns its roster.
    std::vector<Player> publishLobbyState(uint64_t now, bool connected) {
        using namespace drakan::net;
        State s = base_;
        s.conn = client_.rejected() ? Conn::Rejected
                 : connected        ? Conn::Connected
                 : failed_          ? Conn::Rejected
                                    : Conn::Connecting;
        if (client_.rejected())
            s.message = client_.rejectInfo().message.empty() ? std::string("Rejected by the server")
                                                             : client_.rejectInfo().message;
        else if (failed_)
            s.message = failMessage_;
        else if (connected)
            s.message.clear();
        s.endNotice = endNotice_;
        if (connected) {
            const MatchConfigData& cf = client_.config();
            s.phase = static_cast<Phase>(static_cast<int>(client_.phase()));
            s.serverName = cf.serverName;
            s.level = cf.level;
            s.mode = static_cast<int>(cf.mode);
            s.maxPlayers = cf.maxPlayers;
            s.fragLimit = cf.fragLimit;
            s.timeLimitSec = cf.timeLimitSec;
            s.modeId = cf.modeId;
            s.allowedCharacters.assign(cf.allowedCharacters.begin(), cf.allowedCharacters.end());
            s.campaign = cf.campaign;
            s.teamCount = client_.teamCount();
            s.hostId = base_.hosting ? client_.playerId() : client_.hostPlayer();
            s.selfId = client_.playerId();
            {
                uint32_t ms = 0;
                s.countdownKind = static_cast<int>(client_.countdown(now, ms));
                s.countdownSec = s.countdownKind ? ms / 1000.0 : -1.0;
            }
            s.teamKills[0] = client_.teamKills(0);
            s.teamKills[1] = client_.teamKills(1);
            for (const auto& kv : client_.roster()) {
                Player p;
                p.id = kv.first;
                p.name = kv.second.name;
                p.team = kv.second.team < kMaxTeams ? kv.second.team : -1;
                p.ready = kv.second.ready;
                p.self = kv.first == client_.playerId();
                p.host = static_cast<int>(kv.first) == s.hostId;
                p.kills = kv.second.kills;
                p.deaths = kv.second.deaths;
                p.score = kv.second.score;
                if (!seenAt_.count(p.id))
                    seenAt_[p.id] = now;
                p.timeSec = static_cast<int>((now - seenAt_[p.id]) / 1000);
                if (kv.second.pingMs != kPingUnknown)
                    p.pingMs = kv.second.pingMs; // the server measure (Status), for every player
                else if (p.self && client_.rttMs() >= 0)
                    p.pingMs = static_cast<int>(client_.rttMs());
                p.character = kv.second.character;
                // Playing snapshots are authoritative for the body (direct-start sessions may skip lobby
                // selection).
                if (client_.phase() == MatchPhase::Playing) {
                    PlayerState pose;
                    uint32_t sampleMs = 0;
                    if (p.self)
                        p.character = drakan_coop_character::selected();
                    else if (client_.newestSample(kv.first, pose, sampleMs))
                        p.character = pose.character;
                }
                if (p.self)
                    s.selfReady = p.ready;
                s.roster.push_back(std::move(p));
            }
        }
        {
            std::lock_guard<std::mutex> l(g_launchM);
            s.launching = g_launchPending || g_launchTaps.load();
            s.launchError = g_launchError;
            if (!g_launchError.empty())
                s.message = g_launchError;
        }
        std::vector<Player> roster = s.roster;
        publishState(s);
        return roster;
    }

    // Scoreboard for the overlay / results screen (the kill feed is appended by onEvent).
    void publishScoreboard(uint64_t now, bool connected, const std::vector<Player>& boardRoster) {
        using namespace drakan::net;
        std::lock_guard<std::mutex> lk(g_combatM);
        Scoreboard b;
        b.killFeed = std::move(g_board.killFeed);
        b.now = nowSec();
        if (connected) {
            const MatchConfigData& cf = client_.config();
            b.phase = static_cast<Phase>(static_cast<int>(client_.phase()));
            b.inMatch = client_.phase() == MatchPhase::Playing || client_.phase() == MatchPhase::Results;
            b.mode = static_cast<int>(cf.mode);
            // Co-op has no frag or time limit (the server ignores them there): the HUD must not count one down.
            const bool coop = cf.mode == MatchMode::Coop;
            b.fragLimit = coop ? 0 : cf.fragLimit;
            b.timeLimitSec = coop ? 0 : cf.timeLimitSec;
            b.teamKills[0] = client_.teamKills(0);
            b.teamKills[1] = client_.teamKills(1);
            b.modeId = cf.modeId;
            b.teamCount = client_.teamCount();
            for (size_t t = 0; t < 4; ++t)
                b.teamScore[t] = client_.teamScore(static_cast<uint8_t>(t));
            for (size_t i = 0; i < client_.mapVote().candidates.size(); ++i) {
                b.voteNames.push_back(client_.mapVote().candidates[i]);
                b.voteTally.push_back(i < client_.mapVote().tally.size() ? client_.mapVote().tally[i] : 0);
            }
            b.voteMine = client_.myMapVote() == kNoVote ? -1 : client_.myMapVote();
            b.voteWinner = client_.mapVote().winner == kNoVote ? -1 : client_.mapVote().winner;
            b.selfHost =
                base_.hosting || (client_.hostPlayer() != kNoPlayer && client_.hostPlayer() == client_.playerId());
            for (const drakan::net::ScoreRow& n : client_.scoreboard()) {
                drakan_netplay::ScoreRow r;
                r.id = n.player;
                r.name = n.name;
                r.team = n.team < kMaxTeams ? n.team : -1;
                r.kills = n.kills;
                r.deaths = n.deaths;
                r.score = n.points();
                r.health = n.health;
                r.alive = n.alive;
                r.lives = n.lives == drakan::net::kLivesUnlimited ? -1 : n.lives;
                r.eliminated = n.eliminated;
                for (const Player& pl : boardRoster)
                    if (pl.id == r.id) {
                        r.pingMs = pl.pingMs;
                        r.timeSec = pl.timeSec;
                    }
                r.self = n.player == client_.playerId();
                if (r.self) {
                    b.selfHealth = r.health;
                    b.selfAlive = r.alive;
                    b.selfEliminated = r.eliminated;
                    b.selfLives = r.lives;
                }
                b.rows.push_back(std::move(r));
            }
            b.selfMaxHealth = cf.startHealth;
            if (client_.phase() == MatchPhase::Playing && b.timeLimitSec > 0 && g_havePlayingSince) {
                const int64_t elapsed =
                    static_cast<int64_t>(client_.serverTimeAt(now)) - static_cast<int64_t>(g_playingSinceServerMs);
                b.timeLeftSec =
                    static_cast<int>(std::max<int64_t>(0, static_cast<int64_t>(cf.timeLimitSec) - elapsed / 1000));
            }
            if (!b.selfAlive && g_deadSince >= 0)
                b.respawnInSec = std::max(0.0, cf.respawnDelayMs / 1000.0 - (b.now - g_deadSince));
            if (client_.phase() == MatchPhase::Results) {
                uint32_t ms = 0;
                if (client_.countdown(now, ms) == CountdownKind::NextMatch)
                    b.nextMatchSec = ms / 1000.0;
                const MatchOutcome o = client_.outcome();
                b.over = true;
                b.tie = o.tie;
                b.winnerId = o.winner;
                b.winnerTeam = o.winningTeam < kMaxTeams ? o.winningTeam : -1;
                if (o.winner != kNoPlayer)
                    for (const drakan_netplay::ScoreRow& r : b.rows)
                        if (r.id == o.winner)
                            b.winnerName = r.name;
                b.reason = endReasonText(o.reason, "match ended");
            }
        }
        g_board = std::move(b);
    }

    // ---- a line of link statistics every 5 s
    void logStats(uint64_t now, bool connected) {
        if (now - lastStats_ < 5000)
            return;
        const uint64_t dt = lastStats_ ? now - lastStats_ : 5000;
        const uint64_t snaps = client_.snapshotCount();
        if (connected)
            netLog("stats: rtt %.1f ms, snapshots %.1f/s, states sent %.1f/s, remotes %zu, ghosts shown %u",
                   client_.rttMs(), static_cast<double>(snaps - statSnapshots_) * 1000.0 / static_cast<double>(dt),
                   static_cast<double>(statSent_) * 1000.0 / static_cast<double>(dt), client_.roster().size() - 1,
                   g_ghostsVisible.load());
        statSnapshots_ = snaps;
        statSent_ = 0;
        lastStats_ = now;
    }

    drakan::net::MatchClient& client_;
    drakan::net::MatchServer* server_; // the host's own server, else null
    const State& base_;                // the session's fixed fields (hosting, max players) for every publish
    const SessionEndpoint& endpoint_;
    const std::string& name_;
    const bool legacy_; // a DRAKAN_NET_* shortcut session: retries the connection, launches no level itself
    drakan::net::ServerBrowser& browser_;
    uint64_t& lastSweep_;

    uint64_t lastSend_ = 0, lastConnectTry_ = 0, lastStats_ = 0;
    uint64_t statSnapshots_ = 0, statSent_ = 0;
    drakan::net::MatchPhase lastPhase_ = drakan::net::MatchPhase::Lobby;
    drakan::net::MatchPhase savePhase_ = drakan::net::MatchPhase::Lobby;
    bool saveDecided_ = false;     // this match's launch knows whether it loads a save from the server
    uint64_t saveWaitSinceMs_ = 0; // when the world owner began to wait for one
    bool loadDoneSent_ = false;
    bool nextMatchNeedsTitle_ = false;
    bool charSent_ = false;
    uint16_t lastChar_ = 0;
    bool wasConnected_ = false;
    bool tried_ = false;
    bool rejectLogged_ = false;
    bool failed_ = false;
    std::string failMessage_;
    std::string endNotice_; // title screen notice: the server left or the connection dropped after we were connected
    bool leaving_ = false;
    std::map<int, uint64_t> seenAt_; // player id -> when this client first saw it (scoreboard Time column)
    uint64_t lastUiPublishMs_ = 0, lastArenaSetMs_ = 0;
    std::tuple<bool, bool, bool, int, size_t> lastUiKey_{};
    bool arenaSet_ = false, lastArenaWant_ = false;
    const drakan::net::ArenaDef* lastArenaDef_ = nullptr;
    std::string lastArenaModeId_;
};

// After Leave: say goodbye to the server and put everything the match latched back to singleplayer.
void endSession(drakan::net::MatchClient& client, drakan::net::MatchServer* server) {
    client.disconnect();
    for (int i = 0; i < 5; ++i) { // let the Disconnect datagram out and the server see it
        if (server)
            server->tick(nowMs());
        client.tick(nowMs());
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    {
        std::lock_guard<std::mutex> l(g_s.m);
        g_s.playing = false;
        g_s.remotes.clear();
    }
    g_coopMode.store(false);
    resetCoopTransport();
    resetFollow();
    // Everything the match latched goes back to singleplayer: the arena world mode (it only follows the session
    // inside the loop above, so a Quit to Title left it on and the next Continue / New Game loaded the arena version
    // of the level, issue #1), the player ids, the New Game level redirect and the launch.
    drakan_arena::setSession(policy::arenaWorldWanted(false, false, false, false), nullptr);
    drakan_arena::setLocalPlayer(0);
    drakan_pvp::setLocalPlayer(0);
    {
        std::lock_guard<std::mutex> l(g_combatM);
        g_claims.clear();
    }
    {
        std::lock_guard<std::mutex> l(g_lcM);
        g_lcOut.clear();
    }
    setRedirect("");
    drakan_coop_saves::setUploading(false);
    drakan_coop_saves::dropLaunchSave();
    {
        std::lock_guard<std::mutex> l(g_launchM);
        g_launchPending = false;
        g_launchDone = false;
        g_launchDirect = false;
        g_matchLevel.clear();
    }
    g_launchTaps.store(false);
}

// One Host / Join command, from connecting to teardown (net thread).
void runSession(const Cmd& c, drakan::net::ServerBrowser& browser, uint64_t& lastSweep) {
    using namespace drakan::net;
    const bool hosting = c.kind == Cmd::Host;
    const bool legacy = hosting ? c.host.autoStart : c.flag;
    SessionEndpoint endpoint = sessionEndpoint(c);
    State base;
    base.available = true;
    base.inSession = true;
    base.hosting = hosting;
    base.conn = Conn::Connecting;
    base.message = "Connecting to " + endpoint.host + ":" + std::to_string(endpoint.port) + " ...";
    base.maxPlayers = hosting ? c.host.maxPlayers : 8;
    publishState(base);
    {
        std::lock_guard<std::mutex> l(g_launchM);
        g_launchDone = false;
        g_launchPending = false;
    }
    resetCoopTransport();

    // A session started at boot (the DRAKAN_NET_* shortcuts) can get here before the mod packs are read: the Hello
    // (and a hosted server's list entry) would name none and a server with required packs or a campaign pack would
    // refuse the join. Wait for them.
    for (int i = 0; i < 1500 && !g_modsKnown.load() && !g_stop.load(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (!g_modsKnown.load())
        netLog("the mod packs are not known yet: joining without them");
    std::unique_ptr<UdpTransport> serverT;
    std::unique_ptr<MatchServer> server;
    if (hosting && !startServer(c, endpoint.port, base, serverT, server))
        return;

    UdpTransport clientT;
    if (!clientT.available()) {
        netLog("sockets unavailable; networking off");
        return;
    }
    ClientOptions co;
    co.name = c.name.empty() ? g_name : c.name;
    co.password = hosting ? c.host.password : c.password;
    co.profileHash = g_profileHash;
    co.mods = loadedModIds(); // v18: a server that requires packs checks these
    co.interpolationDelayMs = 100;
    MatchClient client(clientT, co);

    SessionLoop(client, server.get(), base, endpoint, co.name, legacy, browser, lastSweep).run();
    endSession(client, server.get());
}

void netThread() {
    using namespace drakan::net;
    ServerBrowser browser;
    uint64_t lastSweep = 0;
    while (!g_stop.load()) {
        Cmd c;
        if (popCmd(c)) {
            if (c.kind == Cmd::Host || c.kind == Cmd::Join) {
                g_inSession.store(true);
                runSession(c, browser, lastSweep);
                g_inSession.store(false);
                std::lock_guard<std::mutex> l(g_stM);
                // The title lobby acknowledges a failed session with Leave. Keep the reason after teardown so it
                // remains readable; Host/Join initialize a fresh State before queuing the next session.
                const bool rejected = g_state.conn == Conn::Rejected;
                const std::string message = rejected ? g_state.message : std::string();
                const std::string notice = g_state.endNotice; // survives the teardown; the next Host / Join clears it
                g_chatAtPlay.clear(); // a line for the match level is not said in a later single player level
                g_state = State();
                g_state.available = true;
                g_state.endNotice = notice;
                if (rejected) {
                    g_state.conn = Conn::Rejected;
                    g_state.message = message;
                }
            }
            continue; // Leave / Start / Ready / Chat outside a session: dropped
        }
        serviceLan(browser, nowMs(), lastSweep);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

void stopThread() {
    g_stop.store(true);
    if (g_thread.joinable())
        g_thread.join();
}

// ------------------------------------------------------------------------------------------------ EE thread

world::Globals g_globals;
world::PoseReadState g_poseState;
world::InventoryPoseFilter g_inventoryPose;
uint32_t g_tick = 0;
uint32_t g_stampMs = 0;      // the last PlayerState.tick sent: this pose's time in ms (protocol v9)
double g_spawnNotBefore = 0; // EE thread
constexpr double kSettleSec = 1.5;
constexpr double kDebounceSec = 0.5;
// PlayerState.tick is the sender's pose time in milliseconds (protocol v9; it used to count the sender's frames, which
// are not evenly spaced when uncapped, so a constant-rate replay ran the body faster and slower than it really moved).
// PoseBuffer time unit: sender ticks / kTickHz = sender seconds.
constexpr double kTickHz = 1000.0;

world::PoseBufferConfig bufferConfig() {
    world::PoseBufferConfig c;
    c.delaySec = 0;          // unused: the replay position is chosen by tick (sampleAt)
    c.maxExtrapolateSec = 0; // sender-tick seconds and wire velocity's wall seconds are different clocks
    return c;
}

struct RemoteView {
    world::PoseBuffer buffer{bufferConfig()};
    bool haveSample = false;
    uint32_t newestTick = 0;
    world::PosePlaybackClock playback{kTickHz};
    int ghostId = 0;
    int dragonId = 0; // the partner's Arokh while the partner is mounted (a second, visual-only dragon body)
    world::PlayerPose lastDragonPose; // the dragon's last mounted pose (where a dismounted dragon is parked)
    bool dragonParked = false; // the partner dismounted: the dragon body stays where it landed (last mounted pose)
    double dragonRetryAt = 0;
    uint16_t character = 0; // the stand-in character the ghost was spawned as (PlayerState.character)
    bool wasVisible = false;
    double unwantedSince = -1;
    double lastWantLog = -10; // DRAKAN_NET_TRACE diagnostics
    double retryAt = 0;       // after a ghost that vanished by itself
    int failures = 0;
    uint8_t breath = 0; // the breath the mounted partner holds (newest PlayerState.breath), 0 on foot / hidden
};
std::map<drakan::net::PlayerId, RemoteView> g_views; // EE thread

// A load is about to block the EE thread (no more publishes): tell the network thread at once that we are loading.
void publishLoading() {
    std::lock_guard<std::mutex> l(g_s.m);
    if (g_s.haveLocal) {
        g_s.local.levelHash = 0;
        g_s.localAtMs = nowMs();
    }
}

// The level / save is being replaced: drakan_ghost destroys the actors itself, we only drop our ids.
void forgetGhosts() {
    g_inventoryPose = {};
    for (auto& kv : g_views) {
        if (kv.second.ghostId)
            netLog("ghost of player %u removed (local level change or save)", kv.first);
        kv.second.ghostId = 0;
        kv.second.dragonId = 0;
        kv.second.dragonParked = false;
        kv.second.wasVisible = false;
        kv.second.buffer.clear();
        kv.second.haveSample = false;
        kv.second.playback = world::PosePlaybackClock(kTickHz);
    }
    g_ghostsVisible.store(0);
}

bool ghostExists(int id) {
    bool found = false;
    drakan_ghost::forEach([&](const drakan_ghost::Info& i) {
        if (i.id == id)
            found = true;
    });
    return found;
}

void hide(drakan::net::PlayerId id, RemoteView& v, const char* why) {
    if (v.dragonId) {
        drakan_ghost::destroy(v.dragonId);
        v.dragonId = 0;
        v.dragonParked = false;
    }
    if (v.ghostId) {
        drakan_ghost::destroy(v.ghostId);
        netLog("ghost of player %u removed (%s)", id, why);
        v.ghostId = 0;
    }
    v.buffer.clear();
    v.haveSample = false;
    v.playback = world::PosePlaybackClock(kTickHz);
    v.wasVisible = false;
    v.failures = 0;
    v.retryAt = 0;
}

} // namespace

bool enabled() {
    return g_enabled.load();
}

bool wanted() {
    const char* e = std::getenv("DRAKAN_MULTIPLAYER");
    return !(e && e[0] == '0');
}

// ---- control API ----

namespace {
std::string clampName(const std::string& n) {
    std::string out;
    for (unsigned char c : n)
        if (c >= 0x20 && c < 0x7f && out.size() < drakan::net::kMaxNameLength)
            out.push_back(static_cast<char>(c));
    return out.empty() ? std::string("Rynn") : out;
}
} // namespace

bool hostMatch(const HostConfig& cfg, const std::string& playerName) {
    if (!g_enabled.load() || g_inSession.load())
        return false;
    Cmd c;
    c.kind = Cmd::Host;
    c.host = cfg;
    c.name = clampName(playerName);
    g_inSession.store(true); // refuses a second call at once, the thread clears it when the session ends
    {
        std::lock_guard<std::mutex> l(g_stM);
        g_state = State();
        g_state.available = true;
        g_state.inSession = true;
        g_state.hosting = true;
        g_state.conn = Conn::Connecting;
    }
    pushCmd(std::move(c));
    return true;
}

bool joinMatch(const std::string& address, const std::string& password, const std::string& playerName) {
    if (!g_enabled.load() || g_inSession.load() || address.empty())
        return false;
    Cmd c;
    c.kind = Cmd::Join;
    c.addr = address;
    c.password = password;
    c.name = clampName(playerName);
    g_inSession.store(true);
    {
        std::lock_guard<std::mutex> l(g_stM);
        g_state = State();
        g_state.available = true;
        g_state.inSession = true;
        g_state.conn = Conn::Connecting;
        g_state.message = "Connecting to " + address + " ...";
    }
    pushCmd(std::move(c));
    return true;
}

void leave() {
    Cmd c;
    c.kind = Cmd::Leave;
    pushCmd(std::move(c));
}

bool startMatch() {
    if (!g_inSession.load())
        return false;
    Cmd c;
    c.kind = Cmd::Start;
    pushCmd(std::move(c));
    return true;
}

void setReady(bool ready) {
    Cmd c;
    c.kind = Cmd::Ready;
    c.flag = ready;
    pushCmd(std::move(c));
}

void kickPlayer(int playerId) {
    if (!g_inSession.load() || playerId <= 0)
        return;
    Cmd c;
    c.kind = Cmd::Kick;
    c.value = playerId;
    pushCmd(std::move(c));
}

void voteMap(int candidate) {
    if (!g_inSession.load() || candidate < -1 || candidate > 2)
        return;
    Cmd c;
    c.kind = Cmd::Vote;
    c.value = candidate;
    pushCmd(std::move(c));
}

void resultsAction(int choice) {
    if (!g_inSession.load() || choice < 1 || choice > 3)
        return;
    Cmd c;
    c.kind = Cmd::Results;
    c.value = choice;
    pushCmd(std::move(c));
}

namespace {
std::atomic<bool> g_returnToTitle{false};
}
void requestReturnToTitle() {
    g_returnToTitle.store(true);
}
bool returnToTitleRequested() {
    return g_returnToTitle.load();
}
void clearReturnToTitle() {
    g_returnToTitle.store(false);
}

void pickCharacter(uint16_t id) {
    drakan_coop_character::setSelected(id);
}

void setLoadedModIds(const std::vector<std::string>& ids) {
    std::lock_guard<std::mutex> l(g_modsM);
    g_modIds = ids;
    g_modsKnown.store(true);
}

void setLoadedMods(const std::string& names) {
    std::lock_guard<std::mutex> l(g_modsM);
    g_mods = names;
}

void setLocalVitals(int hp, int hpMax, int dragonHp, int dragonMax) {
    std::lock_guard<std::mutex> l(g_partyM);
    if (dragonMax <= 0 &&
        g_dragonHpSeenMax.load() > 0) { // the netplay layer reads Arokh's health itself (mounted only)
        dragonHp = g_dragonHpNow.load();
        dragonMax = g_dragonHpSeenMax.load();
    }
    g_localVitals = {hp, hpMax, dragonHp, dragonMax};
}
std::vector<PartnerVitals> partnerVitals() {
    std::lock_guard<std::mutex> l(g_partyM);
    return g_partnerVitals;
}

void setCoopParty(const std::vector<CoopPartnerInfo>& partners, bool levelComplete) {
    std::lock_guard<std::mutex> l(g_partyM);
    g_party = partners;
    g_partyComplete = levelComplete;
}
std::vector<CoopPartnerInfo> coopParty(bool& levelComplete) {
    std::lock_guard<std::mutex> l(g_partyM);
    levelComplete = g_partyComplete;
    return g_party;
}

void sendChat(const std::string& text) {
    if (text.empty())
        return;
    Cmd c;
    c.kind = Cmd::Chat;
    c.text = text;
    pushCmd(std::move(c));
}

void dismissNotice() {
    std::lock_guard<std::mutex> l(g_stM);
    g_state.endNotice.clear();
}

bool resumeLobbyAtTitle() {
    std::lock_guard<std::mutex> l(g_stM);
    return policy::resumeLobby(g_state.inSession, g_state.conn == Conn::Rejected, g_state.conn == Conn::Connected,
                               g_state.phase == Phase::Lobby || g_state.phase == Phase::Results);
}

State state() {
    State s;
    {
        std::lock_guard<std::mutex> l(g_stM);
        s = g_state;
    }
    s.available = g_enabled.load();
    if (!s.available)
        s.unavailableWhy = g_unavailableWhy;
    s.now = nowSec();
    return s;
}

void sayHeldChat() {
    std::string again;
    {
        std::lock_guard<std::mutex> l(g_stM);
        if (g_chatAtPlay.empty())
            return;
        again.swap(g_chatAtPlay);
    }
    addChat(0, "", again);
}

std::vector<ChatLine> chatLog() {
    std::lock_guard<std::mutex> l(g_stM);
    return g_chat;
}

void refreshLan() {
    g_lanRefreshAt.store(nowMs() + 1);
    g_lanWantedAt.store(nowMs() + 1);
    g_lanScanning.store(true);
}

std::vector<LanServer> lanServers() {
    g_lanWantedAt.store(nowMs() + 1);
    std::lock_guard<std::mutex> l(g_lanM);
    return g_lan;
}

CoopLink coopLink() {
    std::lock_guard<std::mutex> l(g_coopM);
    return g_coopLink;
}
bool coopMatch() {
    return g_coopMode.load();
}
void coopSend(const drakan::net::CoopCreatures& c) {
    std::lock_guard<std::mutex> l(g_coopM);
    if (!g_coopLink.active)
        return;
    g_coopOutCreatures.push_back(c);
    if (g_coopOutCreatures.size() > 64)
        g_coopOutCreatures.pop_front();
}
void coopSend(const drakan::net::CoopEvent& e) {
    std::lock_guard<std::mutex> l(g_coopM);
    if (g_coopLink.active && g_coopOutEvents.size() < kCoopQueueMax)
        g_coopOutEvents.push_back(e);
}
bool coopPoll(drakan::net::CoopCreatures& out) {
    std::lock_guard<std::mutex> l(g_coopM);
    if (g_coopInCreatures.empty())
        return false;
    out = std::move(g_coopInCreatures.front());
    g_coopInCreatures.pop_front();
    return true;
}
bool coopPoll(drakan::net::CoopEvent& out) {
    std::lock_guard<std::mutex> l(g_coopM);
    if (g_coopInEvents.empty())
        return false;
    out = g_coopInEvents.front();
    g_coopInEvents.pop_front();
    return true;
}

void sendHitClaim(uint8_t victimPlayer, uint8_t weapon, uint16_t damage, bool dragon) {
    std::lock_guard<std::mutex> l(g_combatM);
    if (g_claims.size() < 64)
        g_claims.push_back({victimPlayer, weapon, damage, dragon});
}

int playerOfGhost(int ghostId) {
    std::lock_guard<std::mutex> l(g_combatM);
    const auto it = g_ghostToPlayer.find(ghostId);
    return it == g_ghostToPlayer.end() ? 0 : it->second.player;
}

bool isDragonGhost(int ghostId) {
    std::lock_guard<std::mutex> l(g_combatM);
    const auto it = g_ghostToPlayer.find(ghostId);
    return it != g_ghostToPlayer.end() && it->second.dragon;
}

uint8_t breathOfGhost(int ghostId) {
    std::lock_guard<std::mutex> l(g_combatM);
    const auto it = g_ghostToPlayer.find(ghostId);
    return it != g_ghostToPlayer.end() && it->second.dragon ? it->second.breath : 0;
}

int ghostOfPlayer(int player) {
    std::lock_guard<std::mutex> l(g_combatM);
    const auto it = g_playerToGhost.find(player);
    return it == g_playerToGhost.end() ? 0 : it->second;
}

Scoreboard scoreboard() {
    std::lock_guard<std::mutex> l(g_combatM);
    Scoreboard b = g_board;
    b.now = nowSec();
    return b;
}

bool lanScanning() {
    return g_lanScanning.load();
}

bool takeLaunchRequest(std::string& level, int& loadSlot) {
    loadSlot = 0;
    // Out of the session that used it, the server card goes: the player's own saves again.
    if (!g_inSession.load() && drakan_game::serverCardInUse()) {
        drakan_game::useServerCard(false);
        drakan_coop_saves::dropLaunchSave();
    }
    // Co-op: play the server's campaign. Switching the game (redirect, memory card folder, menu skin) is what the
    // title's game card does; it happens here, on the title's thread, before the New Game.
    int game = -1;
    bool direct = false;
    {
        std::lock_guard<std::mutex> l(g_launchM);
        if (!g_launchPending)
            return false;
        direct = g_launchDirect;
        if (!direct)
            game = campaignGameIndex(g_launchCampaign);
    }
    if (game >= 0 && game != drakan_game::currentIndex()) {
        netLog("co-op campaign of the server: switching to game %d", game);
        drakan_game::select(game);
    }
    // A co-op save the server sent (the world owner only): the server card, the save written into its slot.
    const bool fromSave = !direct && drakan_coop_saves::haveLaunchSave();
    drakan_game::useServerCard(fromSave);
    if (fromSave) {
        std::string err;
        loadSlot = drakan_coop_saves::installLaunchSave(err);
        if (loadSlot == 0) {
            netLog("the server's save could not be put on the card (%s): New Game instead", err.c_str());
            drakan_game::useServerCard(false);
        }
    }
    std::lock_guard<std::mutex> l(g_launchM);
    if (!g_launchPending)
        return false;
    g_launchPending = false;
    level = g_launchLevel;
    if (loadSlot != 0) {
        // The save loads its own level by its real name: no file redirect, no intro to skip.
        g_launchTaps.store(false);
        setRedirect("");
        netLog("launch: loading the server's save of '%s' (slot %d of the server card)", level.c_str(), loadSlot);
        return true;
    }
    g_launchTaps.store(!g_launchDirect); // a direct map launch has no intro to skip
    setRedirect(level, g_launchDirect);
    return true;
}

bool launchTaps() {
    return g_launchTaps.load();
}

void setLevelRedirectFn(std::function<void(const std::string&, const std::string&)> fn) {
    g_redirectFn = std::move(fn);
}

void setExtraLevels(std::vector<std::string> names) {
    g_extraLevels = std::move(names);
}

std::vector<std::string> extraLevels() {
    return g_extraLevels;
}

void install(PS2Runtime& rt) {
    (void)rt;
    if (!wanted())
        return;
    if (const char* d = std::getenv("DRAKAN_NET_TEST_LC_DEST");
        d && *d) // test aid: expect another level after a follow
        g_testDestHash = fnv32(d);
    const char* host = std::getenv("DRAKAN_NET_HOST");
    const char* conn = std::getenv("DRAKAN_NET_CONNECT");
    const bool wantHost = host && *host;
    const bool wantConn = conn && *conn;
#if !defined(DRAKAN_NET_HAVE_UDP)
    g_unavailableWhy = "this build has no UDP transport";
    std::fprintf(stderr, "[netplay] disabled: %s\n", g_unavailableWhy.c_str());
#else
    if (wantHost && wantConn) {
        std::fprintf(stderr, "[netplay] set only one of DRAKAN_NET_HOST / DRAKAN_NET_CONNECT\n");
        return;
    }
    if (!drakan_ghost::enabled()) {
        g_unavailableWhy = "the ghost module is not installed";
        std::fprintf(stderr, "[netplay] disabled: %s\n", g_unavailableWhy.c_str());
        return;
    }
    if (!drakan_lifecycle::installed()) {
        g_unavailableWhy = "unsupported disc profile";
        std::fprintf(stderr, "[netplay] disabled: lifecycle hooks are not installed (unsupported disc profile)\n");
        return;
    }
    world::Globals g;
    g.contextPtr = drakan_region::guestAddress(g.contextPtr);
    g.hpKey = drakan_region::guestAddress(g.hpKey);
    g.playerStats = drakan_region::guestAddress(g.playerStats);
    g.handleVtable = drakan_region::guestAddress(g.handleVtable);
    if (!g.contextPtr || !g.hpKey || !g.playerStats || !g.handleVtable) {
        g_unavailableWhy = "unsupported disc profile";
        std::fprintf(stderr, "[netplay] disabled: no address translation for this disc profile\n");
        return;
    }
    g_globals = g;
    if (const char* n = std::getenv("DRAKAN_NET_NAME"); n && *n)
        g_name = std::string(n).substr(0, drakan::net::kMaxNameLength);
    const char* tr = drakan_cfg::diagnosticValue("DRAKAN_NET_TRACE");
    g_trace = tr && tr[0] && tr[0] != '0';
    const auto& prof = drakan_region::build();
    g_profileHash = fnv64(std::string(prof.serial ? prof.serial : "") + "|" + (prof.saveId ? prof.saveId : ""));

    // The leader's level change reaches the others as a LevelChange message (protocol v6): the exit's world position
    // and the hash of the destination name when the exit list knows it. The network thread sends it when this player
    // leads.
    drakan_levelchange::setExitListener([](const float* pos) {
        if (!g_inSession.load())
            return;
        LevelChangeOut o;
        std::memcpy(o.pos, pos, sizeof o.pos);
        for (const auto& e : drakan_levelchange::exits()) {
            const float dx = e.pos[0] - pos[0], dy = e.pos[1] - pos[1], dz = e.pos[2] - pos[2];
            if (dx * dx + dy * dy + dz * dz < 1.0f && !e.destName.empty()) {
                o.destHash = fnv32(e.destName);
                break;
            }
        }
        std::lock_guard<std::mutex> lk(g_lcM);
        if (g_lcOut.size() < 8)
            g_lcOut.push_back(o);
    });
    // The lifecycle hooks report the level name the guest asked for; behind a file redirect (a menu launch, the
    // DRAKAN_START_LEVEL test aid) another level loads under that name. Every listener (ghosts, co-op, the arena) gets
    // the real one.
    if (const char* to = std::getenv("DRAKAN_START_LEVEL"); to && *to) {
        const char* from = std::getenv("DRAKAN_START_LEVEL_FROM");
        std::lock_guard<std::mutex> lk(g_launchM);
        g_redirectFrom = from && *from ? from : kFirstLevel;
        g_matchLevel = to;
        g_redirectActive.store(true);
    }
    drakan_lifecycle::setLevelNameMapper([](const std::string& name) {
        std::lock_guard<std::mutex> lk(g_launchM);
        return g_redirectActive.load() && name == g_redirectFrom && !g_matchLevel.empty()
                   ? g_matchLevel
                   : drakan_game::mapLevelName(name); // d1: the opening cut scene level is the campaign's start
    });
    using drakan_lifecycle::Kind;
    drakan_lifecycle::subscribe(Kind::BeforeLevelLoad, [](const drakan_lifecycle::Event&) {
        g_levelHash.store(0); // still loading: peers hide their ghost of us
        publishLoading();
        forgetGhosts();
    });
    drakan_lifecycle::subscribe(Kind::BeforeSaveRestore, [](const drakan_lifecycle::Event&) {
        g_levelHash.store(0);
        publishLoading();
    });
    drakan_lifecycle::subscribe(Kind::AfterSaveRestore, [](const drakan_lifecycle::Event&) {
        // A restore that failed before its Level_Load leaves the old level loaded: take it back.
        std::lock_guard<std::mutex> lk(g_levelM);
        if (g_levelHash.load() == 0 && g_levelPlayable)
            g_levelHash.store(fnv32(g_levelName));
    });
    drakan_lifecycle::subscribe(Kind::BeforeSaveWrite, [](const drakan_lifecycle::Event&) { forgetGhosts(); });
    drakan_coop_saves::install(); // a co-op world owner's slot saves go to a dedicated server that keeps them
    drakan_lifecycle::subscribe(Kind::AfterLevelLoad, [](const drakan_lifecycle::Event& e) {
        if (!e.ok || e.level.empty())
            return;
        std::string name = e.level;
        bool directLaunch = false;
        {
            // A menu launch loads its level under the first level's name (file redirect, the engine and the lifecycle
            // hooks still report "Level 1A - Surdana"): the match level is the real name.
            std::lock_guard<std::mutex> lk(g_launchM);
            if (g_redirectActive.load() && name == g_redirectFrom && !g_matchLevel.empty())
                name = g_matchLevel;
            directLaunch =
                g_redirectActive.load() && name == g_matchLevel && drakan_game::isDiscCutsceneLevel(g_redirectFrom);
        }
        // "Level 0 - Intro" is the opening cut scene: Rynn is there but a second actor breaks it (a ghost spawned in it
        // made the guest jump to a null target, docs/journal/2026-10-31/netplay-spike.md), so it is not a level for
        // ghosts. Spawns also wait kSettleSec after a load (the engine is still creating its own actors).
        const bool playable =
            !drakan_game::isDiscCutsceneLevel(name) && (directLaunch || !drakan_game::isDiscCutscenePath(e.path));
        {
            std::lock_guard<std::mutex> lk(g_levelM);
            g_levelName = name;
            g_levelPlayable = playable;
        }
        g_levelHash.store(playable ? fnv32(name) : 0);
        if (playable)
            ++g_levelLoads;
        g_spawnNotBefore = nowSec() + kSettleSec;
        if (playable)
            g_launchTaps.store(false); // the intro was skipped, the match level is up
        netLog("level '%s' loaded (%s, hash %08x)", name.c_str(), playable ? "playable" : "cut scene: no ghosts",
               playable ? fnv32(name) : 0);
    });

    g_enabled.store(true);
    g_state.available = true;
    g_thread = std::thread(netThread);
    std::atexit(stopThread);
    std::fprintf(stderr, "[netplay] enabled (%sDRAKAN_NET_* shortcuts), name '%s'\n",
                 drakan_region::build().identityAddresses ? "multiplayer menu and " : "", g_name.c_str());

    // Dev shortcuts: the same calls the menu makes.
    if (wantHost) {
        const long p = std::strtol(host, nullptr, 10);
        if (p < 1 || p > 65535) {
            std::fprintf(stderr, "[netplay] bad DRAKAN_NET_HOST port '%s'\n", host);
            return;
        }
        HostConfig hc;
        hc.port = static_cast<uint16_t>(p);
        hc.fragLimit = 0;
        hc.timeLimitSec = 0;
        if (const char* fl = std::getenv("DRAKAN_NET_FRAG_LIMIT"); fl && *fl) // test aids: end the match with results
            hc.fragLimit = std::clamp(std::atoi(fl), 0, 65535);
        if (const char* tl = std::getenv("DRAKAN_NET_TIME_LIMIT"); tl && *tl)
            hc.timeLimitSec = std::clamp(std::atoi(tl), 0, 65535);
        hc.autoStart = true;
        if (const char* m = std::getenv("DRAKAN_NET_MODE"); m && *m) // test aid: co-op host
            hc.mode = std::string(m) == "coop" ? 2 : std::string(m) == "tdm" ? 1 : 0;
        if (const char* gm = std::getenv("DRAKAN_NET_GAME_MODE"); gm && *gm) // test aid: a custom game mode by id
            hc.modeId = gm;
        hc.serverName = g_name + "'s game";
        std::fprintf(stderr, "[netplay] DRAKAN_NET_HOST: host on UDP %u, name '%s'\n", hc.port, g_name.c_str());
        if (hc.modeId.empty()) {
            hostMatch(hc, g_name);
        } else {
            // A custom mode (and its map) usually comes from a mod pack, whose maps and modes are registered after this
            // install: wait for the map (drakan_arena's catalogue is thread safe; the pack's modes are added right
            // after its maps), then host. The menu hosts long after start-up and needs none of this.
            std::thread([hc, name = g_name] {
                const char* ml = std::getenv("DRAKAN_MP_MAP");
                for (int i = 0; i < 300 && ml && *ml && !drakan_arena::findMap(ml); ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                std::this_thread::sleep_for(std::chrono::milliseconds(ml && *ml ? 500 : 3000));
                std::fprintf(stderr, "[netplay] DRAKAN_NET_GAME_MODE: hosting with mode '%s'\n", hc.modeId.c_str());
                hostMatch(hc, name);
            }).detach();
        }
    } else if (wantConn) {
        const std::string c = conn;
        const size_t colon = c.rfind(':');
        const long p = colon == std::string::npos ? 0 : std::strtol(c.c_str() + colon + 1, nullptr, 10);
        if (colon == std::string::npos || colon == 0 || p < 1 || p > 65535) {
            std::fprintf(stderr, "[netplay] bad DRAKAN_NET_CONNECT '%s' (want host:port)\n", conn);
            return;
        }
        std::fprintf(stderr, "[netplay] DRAKAN_NET_CONNECT: client of %s, name '%s'\n", conn, g_name.c_str());
        Cmd cmd;
        cmd.kind = Cmd::Join;
        cmd.addr = c;
        cmd.name = g_name;
        cmd.flag = true; // legacy: no launch, retries the connection
        g_inSession.store(true);
        pushCmd(std::move(cmd));
    } else if (const char* join = std::getenv("DRAKAN_NET_JOIN"); join && *join) {
        // Test aid: the join the Multiplayer menu makes (one try, the title launches every match the server starts),
        // for a dedicated server the harness runs.
        std::fprintf(stderr, "[netplay] DRAKAN_NET_JOIN: joining %s as the menu does, name '%s'\n", join,
                     g_name.c_str());
        Cmd cmd;
        cmd.kind = Cmd::Join;
        cmd.addr = join;
        cmd.name = g_name;
        cmd.flag = false;
        g_inSession.store(true);
        {
            std::lock_guard<std::mutex> l(g_stM);
            g_state.inSession = true;
            g_state.conn = Conn::Connecting;
        }
        pushCmd(std::move(cmd));
    }
#endif
}

// EE thread, every boundary: the follower's check that a level change it followed ended in the leader's level. A
// matching hash ends the check. A mismatch is reported (log and a chat line), then the exit list of the level it landed
// in is searched for an exit to the destination and taken; no such exit means the destination cannot be reached from
// here (there is no direct level load: the engine's entry hangs when called from outside its own transition) and the
// check gives up. A follower whose exit never fired (no load within kFollowTimeoutSec) fires it again. Until the hashes
// are equal the ghosts stay hidden by themselves: updateGhosts() only shows a player whose level hash equals ours.
void serviceFollow(double t, uint32_t myLevel) {
    {
        std::lock_guard<std::mutex> l(g_followM);
        if (g_followReset) {
            g_follow = {};
            g_followReset = false;
        }
        if (!g_follow.active && myLevel && !g_followIn.empty()) {
            const auto lc = g_followIn.front();
            g_followIn.pop_front();
            g_follow = {};
            g_follow.active = true;
            g_follow.destHash = g_testDestHash ? g_testDestHash : lc.destHash;
            g_follow.loadsAtStart = g_levelLoads.load();
            g_follow.startedAt = t;
            std::memcpy(g_follow.exit, lc.exit, sizeof g_follow.exit);
            drakan_levelchange::followExit(lc.exit[0], lc.exit[1], lc.exit[2]);
        }
    }
    FollowCheck& f = g_follow;
    if (!f.active)
        return;
    if (f.retryAt > 0) { // a mismatch was reported: look for the way on once the exit list of this level is there
        drakan_levelchange::requestScan();
        if (t < f.retryAt || myLevel == 0)
            return;
        f.retryAt = 0;
        for (const auto& e : drakan_levelchange::exits())
            if (!e.destName.empty() && fnv32(e.destName) == f.destHash) {
                netLog("level follow: retry %d, taking the exit to '%s' (%.0f %.0f %.0f)", f.attempt,
                       e.destName.c_str(), static_cast<double>(e.pos[0]), static_cast<double>(e.pos[1]),
                       static_cast<double>(e.pos[2]));
                f.loadsAtStart = g_levelLoads.load();
                f.startedAt = t;
                drakan_levelchange::followExit(e.pos[0], e.pos[1], e.pos[2]);
                return;
            }
        const std::string want = levelNameForHash(f.destHash);
        netLog("level follow: giving up, no exit of this level leads to '%s' (hash %08x)",
               want.empty() ? "an unknown level" : want.c_str(), f.destHash);
        addChat(0, "", "Could not follow the leader to " + (want.empty() ? std::string("the next level") : want));
        resetFollow();
        return;
    }
    if (g_levelLoads.load() > f.loadsAtStart) {
        if (myLevel == 0)
            return; // a cut scene or still loading
        if (f.destHash == 0 || myLevel == f.destHash) {
            netLog("level follow: arrived in the leader's level (hash %08x)%s", myLevel,
                   f.destHash == 0 ? " (the message carried no destination to compare)" : "");
            f.active = false;
            return;
        }
        std::string have;
        {
            std::lock_guard<std::mutex> l(g_levelM);
            have = g_levelName;
        }
        const std::string want = levelNameForHash(f.destHash);
        netLog("level follow: MISMATCH, loaded '%s' (hash %08x) but the leader went to '%s' (hash %08x)", have.c_str(),
               myLevel, want.empty() ? "?" : want.c_str(), f.destHash);
        addChat(0, "", "Level mismatch: you are in " + have + ", the leader is in " + (want.empty() ? "?" : want));
        if (++f.attempt > kFollowMaxAttempts) {
            netLog("level follow: giving up after %d attempts", kFollowMaxAttempts);
            resetFollow();
            return;
        }
        f.retryAt = t + 4.0; // the exit list is scanned about once a second after a load
        return;
    }
    if (t - f.startedAt > kFollowTimeoutSec) {
        if (++f.attempt > kFollowMaxAttempts) {
            netLog("level follow: giving up, the exit never fired (%d attempts)", kFollowMaxAttempts);
            addChat(0, "", "Could not follow the leader through the level exit");
            resetFollow();
            return;
        }
        netLog("level follow: no level load %.0f s after the message, firing the exit again (attempt %d)",
               t - f.startedAt, f.attempt);
        f.startedAt = t;
        drakan_levelchange::followExit(f.exit[0], f.exit[1], f.exit[2]);
    }
}

// Where a partner who rides Arokh sits, in the dragon's own frame (world = R * local + position; measured from the
// local player's own mount, DRAKAN_DRAGON_PROBE=1 logs it): DRAKAN_DRAGON_RIDER_OFFSET=x,y,z overrides.
float g_riderOffset[3] = {0.0f, 330.0f, -40.0f};
float g_riderYaw = 0.0f; // DRAKAN_DRAGON_RIDER_YAW=<radians>: the rider's heading relative to the dragon
bool g_dragonProbe = false;
float g_dragonTestOffset[3] = {0, 0,
                               0}; // DRAKAN_DRAGON_TEST_OFFSET=x,y,z: draws a mounted partner this far off (test aid)
constexpr uint32_t kRiderRideClip = 0x5afu; // Rynn's "Ride" clip, low half (mapped to the stand-in's idle)

void loadDragonEnv() {
    static bool done = false;
    if (done)
        return;
    done = true;
    g_dragonProbe = std::getenv("DRAKAN_DRAGON_PROBE") != nullptr;
    if (const char* e = std::getenv("DRAKAN_DRAGON_RIDER_OFFSET"))
        std::sscanf(e, "%f,%f,%f", &g_riderOffset[0], &g_riderOffset[1], &g_riderOffset[2]);
    if (const char* e = std::getenv("DRAKAN_DRAGON_TEST_OFFSET"))
        std::sscanf(e, "%f,%f,%f", &g_dragonTestOffset[0], &g_dragonTestOffset[1], &g_dragonTestOffset[2]);
    if (const char* e = std::getenv("DRAKAN_DRAGON_RIDER_YAW"))
        g_riderYaw = static_cast<float>(std::atof(e));
}

// The pose of the rider body of a mounted partner: the dragon's transform plus the saddle offset, the dragon's
// orientation (turned by g_riderYaw) and the "Ride" clip.
world::PlayerPose riderPose(const world::PlayerPose& dragon) {
    world::PlayerPose b = dragon;
    b.mounted = false;
    const float* r = dragon.rotation;
    const float* o = g_riderOffset;
    b.position.x = dragon.position.x + r[0] * o[0] + r[1] * o[1] + r[2] * o[2];
    b.position.y = dragon.position.y + r[3] * o[0] + r[4] * o[1] + r[5] * o[2];
    b.position.z = dragon.position.z + r[6] * o[0] + r[7] * o[1] + r[8] * o[2];
    if (g_riderYaw != 0.0f) { // R * Ry(a): a turn about the dragon's own up axis
        const float c = std::cos(g_riderYaw), sn = std::sin(g_riderYaw);
        for (int row = 0; row < 3; ++row) {
            const float x = r[row * 3], z = r[row * 3 + 2];
            b.rotation[row * 3] = x * c - z * sn;
            b.rotation[row * 3 + 2] = x * sn + z * c;
        }
    }
    b.lower = b.upper = {(dragon.lower.clip & 0xffff0000u) | kRiderRideClip, 0.0f};
    b.lowerMask = ~0u;
    b.weaponRight = b.weaponLeft = 0;
    b.attacking = false;
    return b;
}

// Test aid (a ground level's real Arokh is parked far from the start): DRAKAN_COOP_FAKE_MOUNT=on1,off1[,on2,off2...]
// (seconds after the first pose) publishes the local player as mounted on a dragon at DRAKAN_COOP_FAKE_MOUNT_OFFSET
// (x,y,z from Rynn, default 600,0,0) during each on..off window and as on foot between them. Only what the partners
// are told changes; the local game is untouched.
void fakeMount(world::PlayerPose& pose, double t) {
    static std::vector<double> sched;
    static float off[3] = {600.0f, 0.0f, 0.0f};
    static double t0 = -1;
    static bool init = false;
    if (!init) {
        init = true;
        if (const char* e = std::getenv("DRAKAN_COOP_FAKE_MOUNT")) {
            for (const char* c = e; *c;) {
                char* end = nullptr;
                sched.push_back(std::strtod(c, &end));
                if (end == c)
                    break;
                c = *end == ',' ? end + 1 : end;
            }
        }
        if (const char* e = std::getenv("DRAKAN_COOP_FAKE_MOUNT_OFFSET"))
            std::sscanf(e, "%f,%f,%f", &off[0], &off[1], &off[2]);
    }
    if (sched.empty())
        return;
    if (t0 < 0)
        t0 = t;
    const double dt = t - t0;
    bool on = false;
    for (size_t i = 0; i + 1 < sched.size() + 1; i += 2)
        if (dt >= sched[i] && (i + 1 >= sched.size() || dt < sched[i + 1]))
            on = true;
    if (!on)
        return;
    pose.mounted = true;
    pose.position.x += off[0];
    pose.position.y += off[1];
    pose.position.z += off[2];
    pose.pitch = pose.roll = 0;
    const uint32_t hi = pose.lower.clip & 0xffff0000u;
    const uint32_t hover = (hi ? hi : 0x20000u) | 0x663u; // Arokh's "Hover" clip of this level's SYSTEM database
    pose.lower = pose.upper = {hover, static_cast<float>(std::fmod(dt, 1.0))};
    pose.lowerMask = ~0u;
}

// DRAKAN_DRAGON_PROBE: the local player's rider seen from the dragon (the controlled actor is the dragon, its
// data+0x4d8 holds the rider's registry ref): offset in the dragon's frame and the heading difference, one line a
// second.
void probeRider(const uint8_t* rdram, const world::PlayerPose& dragon, double t) {
    static double last = -10;
    if (!g_dragonProbe || t - last < 1.0)
        return;
    last = t;
    const RdramMemory m(rdram);
    const auto f = [&](uint32_t a) {
        const uint32_t v = m.read32(a);
        float x;
        std::memcpy(&x, &v, 4);
        return x;
    };
    const uint32_t inner = m.read32(dragon.handle + 0xfc);
    const uint32_t data = m.read32(inner + 0x10);
    const uint32_t ref = m.read32(data + 0x4d8) & 0xffffu;
    const uint32_t ctx = m.read32(g_globals.contextPtr);
    const uint32_t table = m.read32(ctx + 0x7c);
    const uint32_t rider = ref && ref <= m.read32(ctx + 0x84) + 1 ? m.read32(table + (ref - 1) * 8u) : 0;
    if (!rider) {
        netLog("dragon probe: no rider (ref %x)", ref);
        return;
    }
    const float d[3] = {f(rider + 0x14) - f(dragon.handle + 0x14), f(rider + 0x18) - f(dragon.handle + 0x18),
                        f(rider + 0x1c) - f(dragon.handle + 0x1c)};
    const float* r = dragon.rotation;
    float local[3];
    for (int c = 0; c < 3; ++c)
        local[c] = r[c] * d[0] + r[3 + c] * d[1] + r[6 + c] * d[2];
    const float ryaw = std::atan2(f(rider + 0x28), f(rider + 0x20));
    const uint32_t sk = m.read32(rider + 0x50), ch = m.read32(sk + 0xe8);
    netLog("dragon probe: rider %x offset in the dragon frame %.1f %.1f %.1f, rider yaw %.3f (dragon yaw %.3f pitch "
           "%.3f roll %.3f), "
           "rider clip %x@%.3f, dragon clip %x@%.3f",
           rider, local[0], local[1], local[2], ryaw, dragon.yaw, dragon.pitch, dragon.roll, m.read32(ch + 0x50),
           f(ch + 0x58), dragon.lower.clip, dragon.lower.time);
}

// The clip a dismounted (parked) partner dragon plays: Arokh's landed idle (G_Idle_WingsW2, SYSTEM clip 0x880) after a
// ground clip, his flying hover (F_hover2, 0x663) when the last mounted clip was a hover. The dragon clips are ADB
// group 71 of SYSTEM.ADB; the engine loops them once started.
uint32_t parkedDragonClip(uint32_t lastClip) {
    const uint32_t low = lastClip & 0xffffu;
    const bool hover = low == 0x663u || low == 0x899u || low == 0x63cu || low == 0x78cu;
    return hover ? 0x663u : 0x880u;
}

// DRAKAN_DRAGON_HP_PROBE=1: while the controlled actor is Arokh, logs every word of his instance data (and of the
// actor record) that reads as a health-like number, raw and decoded with the stats key (a research aid for the dragon's
// HP field, coop-dragons-ground.md), once every 3 seconds.
// Arokh's health: the float at his instance data + 0x6b4 (the engine getter 0x3d3b80 returns it, -1.0 without a dragon;
// the delta function 0x3d3bc0 adds to it). Read every tick while mounted; 0x6b8 is not a max (the engine stores -1
// there).
void readDragonHp(const uint8_t* rdram, uint32_t handle, bool mounted) {
    if (!mounted) {
        g_dragonHpNow.store(0);
        g_dragonHpSeenMax.store(0);
        return;
    }
    const RdramMemory m(rdram);
    const uint32_t inner = m.read32(handle + 0xfc);
    const uint32_t data = inner ? m.read32(inner + 0x10) : 0;
    if (!data)
        return;
    const uint32_t v = m.read32(data + 0x6b4);
    float f;
    std::memcpy(&f, &v, 4);
    if (!(f >= 0.0f && f <= 60000.0f))
        return;
    const int hp = static_cast<int>(f + 0.5f);
    if (hp != g_dragonHpNow.load())
        netLog("dragon health %d (seen max %d)", hp, std::max(hp, g_dragonHpSeenMax.load()));
    g_dragonHpNow.store(hp);
    if (hp > g_dragonHpSeenMax.load())
        g_dragonHpSeenMax.store(hp);
}

void probeDragonHp(const uint8_t* rdram, uint32_t handle, double t) {
    static const bool on = std::getenv("DRAKAN_DRAGON_HP_PROBE") != nullptr;
    static double last = -10;
    if (!on || t - last < 3.0)
        return;
    last = t;
    const RdramMemory m(rdram);
    const uint32_t inner = m.read32(handle + 0xfc);
    const uint32_t data = m.read32(inner + 0x10);
    const uint32_t key = m.read32(g_globals.hpKey);
    const auto rotr8 = [](uint32_t x) { return (x >> 8) | (x << 24); };
    const auto asF = [](uint32_t v) {
        float x;
        std::memcpy(&x, &v, 4);
        return x;
    };
    // DRAKAN_DRAGON_HP_POKE=<hex offset>:<float>[,..]: writes floats into the dragon's data once (test aid: which field
    // moves the game's own health orb).
    if (data) { // every probe tick: the engine heals / the value would otherwise be read before the HUD shows it
        if (const char* e = std::getenv("DRAKAN_DRAGON_HP_POKE")) {
            for (const char* q = e; q && *q;) {
                unsigned off = 0;
                float val = 0;
                if (std::sscanf(q, "%x:%f", &off, &val) == 2) {
                    uint32_t bits;
                    std::memcpy(&bits, &val, 4);
                    const uint32_t at = (data + off) & PS2_RAM_MASK;
                    if (at + 4 <= PS2_RAM_SIZE)
                        std::memcpy(const_cast<uint8_t*>(rdram) + at, &bits, 4);
                    netLog("hp poke: data+%x = %.2f", off, static_cast<double>(val));
                }
                q = std::strchr(q, ',');
                if (q)
                    ++q;
            }
        }
    }
    netLog("hp probe: handle %x inner %x data %x key %x", handle, inner, data, key);
    for (int pass = 0; pass < 3; ++pass) {
        const uint32_t base = pass == 0 ? data : pass == 1 ? handle : inner;
        const uint32_t len = pass == 0 ? 0x1000u : 0x200u;
        if (!base)
            continue;
        for (uint32_t o = 0; o < len; o += 4) {
            const uint32_t v = m.read32(base + o);
            const int32_t dec = static_cast<int32_t>(rotr8(v ^ key));
            const float f = asF(v);
            const bool rawI = v >= 20 && v <= 20000, decI = dec >= 20 && dec <= 20000;
            const bool rawF = f >= 20.0f && f <= 20000.0f;
            if (rawI || decI || rawF)
                netLog("hp probe: %s+%x raw %u float %.2f dec %d",
                       pass == 0   ? "data"
                       : pass == 1 ? "actor"
                                   : "inner",
                       o, v, static_cast<double>(f), dec);
        }
    }
}

// The breath the local rider holds (PlayerState.breath): Arokh's controller keeps bit 1 of his instance data +0x90 set
// while the attack command (0x4006, left mouse) is held and bit 5 while the alternate attack (0x4007, right mouse) is
// (journal 2026-11-01/ootf-dragon-pvp.md). The breath itself (the engine's projectiles or the arena's flame) exists
// only in the rider's own world, so the receivers draw it from these bits.
uint8_t heldBreath(const uint8_t* rdram, const world::PlayerPose& pose) {
    if (!pose.mounted || pose.classId != world::kClassDragon)
        return 0;
    const RdramMemory m(rdram);
    const uint32_t inner = m.read32(pose.handle + 0xfc);
    const uint32_t data = inner ? m.read32(inner + 0x10) : 0;
    const uint32_t f = data ? m.read32(data + 0x90) : 0;
    const auto held = static_cast<uint8_t>(((f & 0x2u) ? drakan::net::kBreathPrimary : 0u) |
                                           ((f & 0x20u) ? drakan::net::kBreathAlternate : 0u));
    // Arokh's breath energy (the gold orb, the float at data+0x6b4): the flame drains it (96 to 0 in about 7 s); with
    // none left, or while it refills (the engine pauses to recover with the button still held, then breathes again), no
    // flame comes out. So a held button counts unless the energy is empty or rose in the last 0.3 s. In the arenas the
    // engine's breath does not fire and the energy stays put, so the held button counts there as before.
    static float lastEnergy = 0.0f;
    static double lastRise = -1.0;
    float energy = 0.0f;
    const uint32_t raw = data ? m.read32(data + 0x6b4) : 0;
    std::memcpy(&energy, &raw, sizeof energy);
    const double t = nowSec();
    if (energy > lastEnergy + 0.01f)
        lastRise = t;
    lastEnergy = energy;
    return held && energy > 1.0f && t - lastRise >= 0.3 ? held : 0;
}

void beforePadMgr(const uint8_t* rdram) {
    if (!g_enabled.load(std::memory_order_relaxed) || !rdram) {
        drakan_ghost::setLocalCharacterEnabled(false);
        return;
    }
    // A guest callback may re-enter PadMgr while AI perception is using the partner's transform.
    // Leave the last genuine sample in the network slot, including its original timestamp.
    if (drakan_coop::borrowingPlayerTransform())
        return;
    loadDragonEnv();
    const double t = nowSec();
    const uint32_t myLevel = g_levelHash.load();
    serviceFollow(t, myLevel);
    const bool transition = drakan_lifecycle::transitionActive();

    // Local pose -> published slot.
    world::PlayerPose pose;
    world::PoseStatus status = world::PoseStatus::NoContext;
    if (!transition)
        status = world::readPlayerPose(RdramMemory(rdram), g_globals, g_poseState, t, ++g_tick, pose,
                                       drakan_world::weaponHolders());
    if (transition || myLevel == 0)
        g_inventoryPose = {};
    if (status == world::PoseStatus::Ok) {
        // This native stats flag remains set under inventory help / confirmation dialogs, unlike the top screen id.
        const bool inventoryOpen = RdramMemory(rdram).read32(g_globals.playerStats + 0x34u) != 0;
        if (!g_inventoryPose.apply(pose, inventoryOpen))
            status = world::PoseStatus::NoPlayer;
    }
    const bool posed = status == world::PoseStatus::Ok && myLevel != 0 && !transition;
    if (posed && !pose.mounted)
        fakeMount(pose, t);
    if (posed && pose.mounted)
        probeRider(rdram, pose, t);
    readDragonHp(rdram, pose.handle, posed && pose.mounted);
    if (posed && pose.mounted)
        probeDragonHp(rdram, pose.handle, t);
    if (g_trace && posed)
        std::fprintf(stderr, "[nettrace-local %.4f] %.2f %.2f %.2f yaw %.3f lower %x@%.3f\n", t, pose.position.x,
                     pose.position.y, pose.position.z, pose.yaw, pose.lower.clip, pose.lower.time);
    {
        std::lock_guard<std::mutex> l(g_s.m);
        if (posed) {
            if (pose.weaponRight != g_s.local.weaponRight || pose.weaponLeft != g_s.local.weaponLeft)
                netLog("local weapons: right %x left %x", pose.weaponRight, pose.weaponLeft);
            world::toPlayerState(pose, g_s.local);
            // The sample coordinate receivers replay on: when this pose was read, strictly increasing.
            g_stampMs = std::max(g_stampMs + 1, static_cast<uint32_t>(t * 1000.0) + 1);
            g_s.local.tick = g_stampMs;
            g_s.local.character = drakan_coop_character::selected();
            g_s.local.placing = drakan_arena::awaitingSpawn(); // receivers hide us until we stand at the spawn
            const uint8_t breath = heldBreath(rdram, pose);
            if (breath != g_s.local.breath)
                netLog("local breath %u", static_cast<unsigned>(breath));
            g_s.local.breath = breath;
            g_s.local.levelHash = myLevel;
            g_s.haveLocal = true;
            g_s.localAtMs = nowMs();
        } else if (g_s.haveLocal) {
            g_s.local.levelHash = 0;
            g_s.localAtMs = nowMs();
        }
    }

    // Remote poses -> ghosts.
    std::map<drakan::net::PlayerId, RemoteIn> remotes;
    bool playing;
    {
        std::lock_guard<std::mutex> l(g_s.m);
        remotes = g_s.remotes;
        playing = g_s.playing;
    }
    // Prepare the avatar during the session's level loading, not only after Playing. Native loading UI already
    // covers that transition; cosmetic preparation must never add a gameplay-blocking gate of its own.
    drakan_ghost::setLocalCharacterEnabled(g_inSession.load() && myLevel != 0 && !transition);
    for (auto it = g_views.begin(); it != g_views.end();) {
        if (!remotes.count(it->first)) {
            hide(it->first, it->second, "player left");
            it = g_views.erase(it);
        } else
            ++it;
    }
    uint32_t shown = 0;
    for (const auto& kv : remotes) {
        RemoteView& v = g_views[kv.first];
        const RemoteIn& r = kv.second;
        const bool sameLevel = r.state.levelHash != 0 && r.state.levelHash == myLevel;
        // A player still at the level start (her arena spawn placement has not taken yet) is not shown: she would
        // appear there and then jump to her spawn point a few seconds later.
        const bool placing = r.state.placing;
        const bool want = posed && playing && sameLevel && !placing;
        if (g_trace && t - v.lastWantLog >= 2.0) { // one line per remote every 2 s: why a ghost is (not) wanted
            v.lastWantLog = t;
            std::fprintf(
                stderr, "[nettrace-want %.1f] p%u posed=%d playing=%d sameLevel=%d mounted=%d local=%08x remote=%08x\n",
                t, kv.first, posed, playing, sameLevel, r.state.mounted, myLevel, r.state.levelHash);
        }
        v.breath = want && r.state.mounted ? r.state.breath : 0;
        if (!want) {
            // Our own load / save is immediate (the guest is about to free the actors). Anything else must persist
            // kDebounceSec: the pose read fails for a frame or two when a menu opens, which must not flap the ghost.
            const bool immediate = transition || myLevel == 0 || (placing && posed && playing && sameLevel);
            if (v.unwantedSince < 0)
                v.unwantedSince = t;
            if ((v.ghostId || v.wasVisible) && (immediate || t - v.unwantedSince >= kDebounceSec))
                hide(kv.first, v,
                     placing && !transition && myLevel != 0 ? "player not at the spawn yet"
                     : immediate                            ? "local level change"
                     : !posed                               ? "local pose unavailable"
                     : !sameLevel                           ? "player in another level"
                                                            : "match not playing");
            continue;
        }
        v.unwantedSince = -1;
        // Keep sender ticks as the interpolation coordinate, but do not equate one local update with one sender
        // update. Uncapped gameplay and inventory can run at very different cadences on the two machines.
        // The network layer already rejects stale snapshots. A smaller tick in a newer snapshot starts a
        // new sender timeline; keeping the old samples would freeze the body until the old tick was reached.
        if (v.haveSample && r.state.tick < v.newestTick) {
            v.buffer.clear();
            v.haveSample = false;
            v.playback = world::PosePlaybackClock(kTickHz);
        }
        if (!v.haveSample || r.state.tick > v.newestTick) {
            v.haveSample = true;
            v.newestTick = r.state.tick;
            auto sample = world::fromPlayerState(r.state, r.state.tick / kTickHz);
            sample.snapshotSec = r.sampleServerMs * 0.001;
            v.buffer.push(sample);
        }
        const double playTick = v.playback.advance(r.state.tick, r.sampleServerMs, t);
        world::PlayerPose p;
        if (!v.buffer.sampleAt(playTick / kTickHz, p, kTickHz / v.playback.rate()))
            continue;
        if (p.mounted) {
            // DRAKAN_DRAGON_TEST_SPREAD=1: partner N is drawn N times the offset away (three dragons side by side)
            static const bool spread = std::getenv("DRAKAN_DRAGON_TEST_SPREAD") != nullptr;
            const float k = spread ? static_cast<float>(kv.first) : 1.0f;
            p.position.x += g_dragonTestOffset[0] * k;
            p.position.y += g_dragonTestOffset[1] * k;
            p.position.z += g_dragonTestOffset[2] * k;
        }
        v.wasVisible = true;
        if (v.ghostId && !ghostExists(v.ghostId)) {
            // drakan_ghost drops a ghost whose spawn failed (e.g. a position outside the loaded level): back off, or
            // this respawns every frame.
            v.failures = std::min(v.failures + 1, 5);
            v.retryAt = t + std::min(2.0 * v.failures, 10.0);
            netLog("ghost of player %u vanished (failure %d); retry in %.0f s", kv.first, v.failures, v.retryAt - t);
            v.ghostId = 0;
        }
        if (v.ghostId && v.character != r.state.character) { // the partner picked another character: respawn it
            netLog("player %u is now character %x (was %x): ghost respawned", kv.first, r.state.character, v.character);
            drakan_ghost::destroy(v.ghostId);
            v.ghostId = 0;
            v.retryAt = t + 0.3;
        }
        // A mounted partner is two bodies: the dragon (the pose we receive is Arokh's) and the rider on it.
        const world::PlayerPose bodyPose = p.mounted ? riderPose(p) : p;
        if (!v.ghostId && t >= g_spawnNotBefore && t >= v.retryAt && drakan_ghost::ready()) {
            drakan_ghost::Transform tr;
            std::memcpy(tr.pos, &bodyPose.position, sizeof tr.pos);
            std::memcpy(tr.rot, bodyPose.rotation, sizeof tr.rot);
            v.character = r.state.character;
            v.ghostId = drakan_ghost::spawn(&tr, v.character, true);
            if (!v.ghostId) { // refused (engine not ready, transition): try again shortly
                v.retryAt = t + 0.5;
                continue;
            }
            netLog("ghost of player %u '%s' spawned (id %d) at %.0f %.0f %.0f", kv.first, r.name.c_str(), v.ghostId,
                   p.position.x, p.position.y, p.position.z);
        } else if (v.ghostId) {
            drakan_ghost::setPose(v.ghostId, bodyPose);
            if (g_trace)
                std::fprintf(stderr, "[nettrace %.4f] p%u %.2f %.2f %.2f yaw %.3f lower %x@%.3f upper %x@%.3f\n", t,
                             kv.first, p.position.x, p.position.y, p.position.z, p.yaw, p.lower.clip, p.lower.time,
                             p.upper.clip, p.upper.time);
        }
        if (v.ghostId)
            drakan_ghost::setInvisible(v.ghostId, (r.state.arenaPower & 2u) != 0);
        // The partner's own Arokh: a visual dragon body replaying the received dragon pose and clips.
        const auto owner = drakan_arena::dragonOwner();
        const bool hasDragon = !owner || *owner == kv.first;
        if (v.dragonId && !hasDragon) {
            drakan_ghost::destroy(v.dragonId);
            v.dragonId = 0;
            v.dragonParked = false;
        }
        if (v.dragonId && !ghostExists(v.dragonId)) {
            netLog("dragon of player %u vanished; retry in 2 s", kv.first);
            v.dragonId = 0;
            v.dragonRetryAt = t + 2.0;
        }
        if (p.mounted && v.ghostId && hasDragon) {
            if (!v.dragonId && t >= g_spawnNotBefore && t >= v.dragonRetryAt && drakan_ghost::ready()) {
                drakan_ghost::Transform tr;
                std::memcpy(tr.pos, &p.position, sizeof tr.pos);
                std::memcpy(tr.rot, p.rotation, sizeof tr.rot);
                v.dragonId = drakan_ghost::spawnDragon(&tr);
                if (!v.dragonId)
                    v.dragonRetryAt = t + 0.5;
                else {
                    v.lastDragonPose = p;
                    v.dragonParked = false;
                }
                if (v.dragonId)
                    netLog("dragon of player %u spawned (id %d) at %.0f %.0f %.0f, clips %x", kv.first, v.dragonId,
                           p.position.x, p.position.y, p.position.z, p.lower.clip);
            } else if (v.dragonId) {
                if (v.dragonParked)
                    netLog("dragon of player %u re-mounted", kv.first);
                v.dragonParked = false;
                drakan_ghost::setPose(v.dragonId, p);
                v.lastDragonPose = p;
            }
        } else if (!p.mounted && v.dragonId && !v.dragonParked) {
            // Dismounted: the partner's Arokh stays where it landed (it is parked in the partner's own world too);
            // the rider body is already on foot (the pose we receive is Rynn's again). Re-mounting reuses the body.
            v.dragonParked = true;
            drakan_ghost::setPose(v.dragonId, v.lastDragonPose);
            drakan_ghost::setAnimFree(v.dragonId, parkedDragonClip(v.lastDragonPose.lower.clip));
            netLog("dragon of player %u parked (dismounted) at %.0f %.0f %.0f", kv.first, v.lastDragonPose.position.x,
                   v.lastDragonPose.position.y, v.lastDragonPose.position.z);
        }
        ++shown;
    }
    g_ghostsVisible.store(shown);
    {
        std::lock_guard<std::mutex> l(g_combatM);
        g_ghostToPlayer.clear();
        g_playerToGhost.clear();
        for (const auto& kv : g_views) {
            if (kv.second.ghostId) {
                g_ghostToPlayer[kv.second.ghostId] = {kv.first, false};
                g_playerToGhost[kv.first] = kv.second.ghostId;
            }
            if (kv.second.dragonId)
                g_ghostToPlayer[kv.second.dragonId] = {kv.first, true,
                                                       kv.second.dragonParked ? uint8_t{0} : kv.second.breath};
        }
    }
}

} // namespace drakan_netplay
