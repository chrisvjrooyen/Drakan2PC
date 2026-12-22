// Drakan: networked ghosts and the multiplayer session control (docs/reference/netcode.md "Playing over the network",
// docs/reference/netcode.md "Multiplayer menu", docs/journal/2026-10-31/netplay-spike.md). Game instances see each
// other's Rynn as a ghost (drakan_ghost).
//
// Control: the title menu's Multiplayer pages call the API below (hostMatch / joinMatch / leave / state / lanServers /
// startMatch / setReady / sendChat). The environment variables stay as dev shortcuts that issue the same calls at
// start:
//   DRAKAN_NET_HOST=<port>          listen server: a drakan::net MatchServer lives in this process, the game joins it;
//                                   the match starts at once (one player, no limits)
//   DRAKAN_NET_CONNECT=<host:port>  client of a listen server or of drakan_server (start that with --auto-start 1)
//   DRAKAN_NET_NAME=<name>          player name (default "Rynn", at most 24 characters)
//   DRAKAN_MULTIPLAYER=0            turn the whole feature off (default on; the ghosts need no DRAKAN_GHOST then)
//
// Threads: all sockets, the server and the client live on one network thread that never touches guest memory. The EE
// thread, once per PadMgr_Update (beforePadMgr), publishes the local pose into a mutex-protected slot and applies the
// remote poses it finds in another one. The network thread sends the published PlayerState at 20 Hz. The API below is
// thread safe (UI thread, EE thread, network thread).
// Compiled only with the GS renderer (PS2X_HAVE_GSR), like drakan_ghost.
#pragma once
#include "net/ArenaMaps.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class PS2Runtime;

namespace drakan::net {
struct CoopCreatures;
struct CoopEvent;
} // namespace drakan::net

namespace drakan_netplay {

void install(PS2Runtime& runtime); // subscribes the lifecycle hooks, starts the (idle) network thread; env shortcuts
bool enabled();                    // the module is installed and can host / join
bool wanted();                     // DRAKAN_MULTIPLAYER is not 0: drakan_ghost installs its hooks for it
// EE thread, at the PadMgr_Update boundary (after drakan_ghost::beforePadMgr).
void beforePadMgr(const uint8_t* rdram);

// ---- session control ----

struct HostConfig {
    std::string serverName = "Drakan server";
    std::string level;                  // engine level name ("Level 1B - Kragmor"); the match is played there
    std::string campaign, campaignPack; // co-op game card and the pack every player needs, empty for the disc
    int mode = 0;                       // 0 deathmatch, 1 team deathmatch, 2 co-op (net::MatchMode)
    int teams = 2;
    bool friendlyFire = false;
    int maxPlayers = 8;     // 1..16 on the wire; the menu offers 2..8
    int fragLimit = 20;     // 0 = none
    int timeLimitSec = 600; // 0 = none
    std::string password;   // empty = open
    uint16_t port = 0; // UDP; 0 = net::basePort() (47800, or DRAKAN_MP_PORT); LAN discovery probes ten ports from it
    bool autoStart = false; // start as soon as one player is in (the DRAKAN_NET_HOST shortcut)
    drakan::net::OotfArenaRules ootfRules = drakan::net::OotfArenaRules::None;
    std::string
        modeId; // a custom game mode ([mode <id>], drakan_modes.h): scoring, teams, objectives; empty = standard
};

enum class Conn : uint8_t { Idle, Connecting, Connected, Rejected };
enum class Phase : uint8_t { Lobby, Loading, Playing, Results };

struct Player {
    int id = 0;
    std::string name;
    int team = -1; // 0..3, -1 none
    bool ready = false, self = false, host = false;
    int kills = 0, deaths = 0;
    int score = 0;     // points of the match's mode (a standard match: the kills)
    int pingMs = -1;   // own player: the measured round trip; others unknown (-1)
    int timeSec = 0;   // seconds since this client saw the player join
    int character = 0; // co-op character the player picked in the lobby (drakan_coop_character id, 0 = Rynn)
};

struct ChatLine {
    int player = 0; // 0 = system
    std::string who, text;
    double at = 0; // seconds, drakan_netplay's own clock
};

struct State {
    bool available = false; // can host / join (UDP transport, disc profile, hooks)
    std::string unavailableWhy;
    bool inSession = false; // hosting or joined (any Conn but Idle)
    bool hosting = false;
    Conn conn = Conn::Idle;
    Phase phase = Phase::Lobby;
    std::string message; // last reject / status text
    // Why a joined session ended on us ("The host ended the match", "Connection to the server lost"); kept after the
    // teardown so the title screen can show it, cleared by the next Host / Join or dismissNotice().
    std::string endNotice;
    std::string serverName, level;
    int mode = 0, maxPlayers = 8, fragLimit = 0, timeLimitSec = 0;
    std::string modeId; // the session's custom game mode (empty = standard rules)
    int teamCount = 0;  // team games: how many teams are in play (2..4), 0 = none
    int hostId = 0;     // the host (who may kick and use the results buttons), 0 = unknown
    int selfId = 0;
    bool selfReady = false;
    std::vector<Player> roster;
    int teamKills[2] = {0, 0};
    std::string launchError; // the match level is not installed here (OotF: "level files mismatch")
    bool launching = false;  // the level load for a started match is in progress / waiting for the title
    // The server's running countdown (Status): 0 none, 1 the match starts, 2 the next match / the lobby follows the
    // results. `countdownSec` is what is left (< 0 = none).
    int countdownKind = 0;
    double countdownSec = -1;
    double now = 0;
    // v18: the co-op characters the server allows (empty = all; Rynn always) and the co-op campaign it plays (empty =
    // the disc's).
    std::vector<int> allowedCharacters;
    std::string campaign;
};

struct LanServer {
    std::string host;
    uint16_t port = 0;
    std::string name, level;
    int mode = 0, players = 0, maxPlayers = 8;
    bool passwordProtected = false, inProgress = false;
    int pingMs = 0;
    std::string mods; // comma separated mod pack names the server runs
};

// Open a listen server on cfg.port and join it as the host (the match waits in the lobby until startMatch(), or starts
// at once with cfg.autoStart). False when unavailable or already in a session.
bool hostMatch(const HostConfig& cfg, const std::string& playerName);
// Join a server ("host:port", port defaults to 47800). False when unavailable, bad address or already in a session.
bool joinMatch(const std::string& address, const std::string& password, const std::string& playerName);
void leave();              // drop the session (the server shuts down with its host)
State state();             // snapshot
bool resumeLobbyAtTitle(); // return to a live lobby or show the reason a connection was lost
void dismissNotice();      // forget State::endNotice (the title screen showed it)
bool startMatch();         // host only, in the lobby (the server counts down first: State::countdownKind 1)
void setReady(bool ready);
void kickPlayer(int playerId); // host only: remove a player from the lobby / match (the server checks the sender)
// The results screen's buttons (host only, the server checks): 1 back to the lobby for everybody, 2 the next map
// (co-op: the same level again) and the match start, 3 a rematch on the same map.
void resultsAction(int choice);
// The results screen's map vote: the local player's pick (index into Scoreboard::voteNames, -1 withdraws).
void voteMap(int candidate);
// After a results choice, or Leave, the game is still in the match level: the EE glue goes to the title (Esc > Quit to
// Title, done for the player), where the lobby / the next match's load is. The glue polls returnToTitleRequested() and
// calls clearReturnToTitle() once the title is up.
void requestReturnToTitle();
bool returnToTitleRequested();
void clearReturnToTitle();
// Co-op lobby: tell the session which character the local player picked (also drakan_coop_character::setSelected).
void pickCharacter(uint16_t id);
// The mod packs this process runs (names, comma separated); a hosted server reports them in its query answer.
void setLoadedMods(const std::string& names);
// Their ids (manifest id, else the pack's file name): sent in the Hello so a server's required-mods can check them.
void setLoadedModIds(const std::vector<std::string>& ids);
void sendChat(const std::string& text);
std::vector<ChatLine> chatLog(); // newest last, at most 64
// A system line held while the match level loads (a refused server save): said now. The match HUD calls it when it is
// first drawn, so the player is in control and the line does not fade unseen during the load or the opening scene.
void sayHeldChat();
// LAN discovery: refreshLan() sends a Query sweep (broadcast to ports 47800..47809 plus loopback); lanServers() returns
// the answers so far (an entry not heard for 8 s is dropped).
void refreshLan();
std::vector<LanServer> lanServers();
bool lanScanning();

// ---- match launch (the title menu's NewGame path with a level override) ----
// When the server enters Loading, the client asks the title screen to start a New Game with the match level standing in
// for the first level (hle::FileService::setLevelRedirect, the DRAKAN_START_LEVEL mechanism). The title glue polls this
// on the UI thread, performs the New Game action, and the intro cut scene is skipped by Start taps while launchTaps().
// A co-op match a dedicated server starts from one of its saves (drakan_coop_saves.h): the world owner gets `loadSlot`
// != 0 (the slot of the server card the save was written into) and loads it with Continue instead of the New Game.
// Also, outside a session, puts the player's own memory card back after a server card (call it every title frame).
bool takeLaunchRequest(std::string& level, int& loadSlot); // one-shot; true when the match should be started now
bool launchTaps(); // true while START should be tapped to skip the intro cut scene
// The file layer hook: the HLE file service (drakan_overrides) registers how to redirect a level name.
void setLevelRedirectFn(std::function<void(const std::string& from, const std::string& to)> fn);
// Levels the mod layer registered (custom maps), for the Host screen's map list; set once at start-up.
void setExtraLevels(std::vector<std::string> names);
std::vector<std::string> extraLevels();

// ---- combat (PvP, drakan_pvp) ----
// The server owns health, deaths, respawns and scores; the game reports claims and applies the verdicts.
// Thread safe. A melee / projectile hit of the local player on the ghost of `victimPlayer` (drakan::net::Hit.weapon:
// 0 right hand, 1 left hand, 2 projectile; `damage` as the engine computed it); the server validates it.
void sendHitClaim(uint8_t victimPlayer, uint8_t weapon, uint16_t damage, bool dragon = false);
// Ghost id <-> player id of the remote players currently shown (0 = none).
int playerOfGhost(int ghostId);
bool isDragonGhost(int ghostId);
// The breath (drakan::net::kBreathPrimary / kBreathAlternate bits) the rider of the remote dragon body `ghostId` holds;
// 0 for any other ghost or while that partner is on foot.
uint8_t breathOfGhost(int ghostId);
int ghostOfPlayer(int player);

struct ScoreRow {
    int id = 0;
    std::string name;
    int team = -1;
    int kills = 0, deaths = 0;
    int score = 0;
    int health = 0;
    bool alive = false, self = false;
    int pingMs = -1;         // own player: measured round trip, others unknown (-1)
    int timeSec = 0;         // seconds since this client saw the player join
    int lives = -1;          // a game mode with lives: lives left (-1 = no limit)
    bool eliminated = false; // out of lives (watching until the match ends)
};
struct KillFeedEntry {
    int killer = 0, victim = 0; // player ids (killer 0 = none)
    std::string killerName, victimName;
    int weapon = 0;         // net::Hit.weapon: 0 right hand, 1 left hand, 2 projectile
    std::string weaponName; // "Rynn's Dagger", "Wood Club", "Short Wood Bow" ... (net/WeaponTable.h)
    double at = 0;          // drakan_netplay's own clock (seconds), compare with Scoreboard::now
};
struct Scoreboard {
    bool inMatch = false; // connected and the phase is Playing or Results
    Phase phase = Phase::Lobby;
    std::vector<ScoreRow> rows; // most kills first, then fewest deaths
    int mode = 0, fragLimit = 0, timeLimitSec = 0;
    int timeLeftSec = -1; // -1 = no time limit or not playing
    int teamKills[2] = {0, 0};
    std::string modeId;              // custom game mode of the match (empty = standard)
    int teamCount = 0;               // team games: teams in play (2..4)
    int teamScore[4] = {0, 0, 0, 0}; // points per team (a standard match: the team kills)
    bool selfHost = false;           // the local player may use the results buttons (the host)
    // The map vote of the Results phase (net::MapVoteState; empty = none): candidates, votes, our pick, the decided
    // one.
    std::vector<std::string> voteNames;
    std::vector<int> voteTally;
    int voteMine = -1, voteWinner = -1;
    int selfHealth = 0, selfMaxHealth = 100;
    bool selfAlive = true;
    bool selfEliminated = false; // a game mode with lives: we are out of lives
    int selfLives = -1;          // lives left (-1 = no limit)
    double respawnInSec = 0;     // while dead: seconds until the server respawns us
    // Once phase == Results (the match is over):
    bool over = false, tie = false;
    int winnerId = 0, winnerTeam = -1;   // deathmatch / team deathmatch winner (0 / -1 when tied; team 0..3)
    std::string winnerName;              // the deathmatch winner's name ("" when tied or team game)
    std::string reason;                  // "frag limit", "time limit", "last one standing" or "match ended"
    std::vector<KillFeedEntry> killFeed; // newest last, the last 8 kills
    double nextMatchSec = -1;            // Results: the server countdown to the next match / the lobby (< 0 = unknown)
    double now = 0;
};
Scoreboard scoreboard(); // snapshot for the scoreboard overlay / the results screen

// ---- co-op transport (drakan_coop; protocol v6, docs/reference/netcode.md "Co-op mode") ----
// The co-op game logic talks to the peer through the session's MatchClient: it queues messages here and the network
// thread sends / receives them. Thread safe. Nothing is queued unless a Coop match is Playing.
struct CoopLink {
    bool active = false;  // connected to a Coop match in the Playing phase
    bool host = false;    // we own the creature world (net::MatchClient::isCoopAuthority)
    int self = 0;         // our player id
    int authority = 0;    // the creature world's owner (0 = none)
    int partner = 0;      // the lowest other player id (the co-op logic is built for one partner), 0 = none
    int players = 0;      // roster size
    uint64_t session = 0; // changes with every connect: state tied to the old session is stale
};
CoopLink coopLink();
bool coopMatch();                                   // the session's mode is Coop (PvP stays out of it)
void coopSend(const drakan::net::CoopCreatures& c); // authority only; unreliable
void coopSend(const drakan::net::CoopEvent& e);
// Oldest first; false when nothing is waiting.
bool coopPoll(drakan::net::CoopCreatures& out);
bool coopPoll(drakan::net::CoopEvent& out);

// ---- co-op party HUD data (published by drakan_coop, shown by the in-game HUD) ----
// Health travels in the Vitals message (client -> server -> everybody); drakan_coop adds the downed state it knows
// (CoopKind::PlayerDied / Respawn) and the level completion, and publishes it here every EE tick.
struct CoopPartnerInfo {
    int player = 0;
    bool hpKnown = false;
    float hpFrac = 1;
    int hp = 0, hpMax = 0;
    bool dragonKnown = false;
    float dragonFrac = 1;
    bool down = false;
    double respawnInSec = 0; // while down, 0 = unknown
};
// The local player's health, published by the EE thread each tick (sent as Vitals about 5 times a second).
// dragonMax 0 = not mounted / unknown. Cleared with hp = -1.
void setLocalVitals(int hp, int hpMax, int dragonHp, int dragonMax);
// The partners' health as the server relayed it (player id -> hp / max / dragon); empty when none arrived.
struct PartnerVitals {
    int player = 0, hp = 0, hpMax = 0, dragonHp = 0, dragonMax = 0;
};
std::vector<PartnerVitals> partnerVitals();
void setCoopParty(const std::vector<CoopPartnerInfo>& partners, bool levelComplete);
std::vector<CoopPartnerInfo> coopParty(bool& levelComplete);

} // namespace drakan_netplay
