#pragma once
// Authoritative match state: roster, phases, damage resolution, scoring, respawns. Driven by tick(nowMs) with an
// explicit clock so tests are deterministic. Owns no sockets: it talks through a Transport it is handed (a
// listen server hands it the loopback or UDP transport; the dedicated server hands it UdpTransport).
// See docs/reference/netcode.md for the authority model.
#include "net/ArenaMaps.h"
#include "net/GameModes.h"
#include "net/Protocol.h"
#include "net/Scoreboard.h"
#include "net/Transport.h"
#include "net/WeaponTable.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace drakan::net {

struct ServerOptions {
    MatchConfigData config;
    uint64_t profileHash = 0; // required disc profile hash; 0 accepts any
    std::string password;     // v5: Hello.password must equal this when non-empty
    uint32_t serverId = 0;    // v5: reported in ServerInfo (random per run; 0 = unknown)
    uint8_t tickRateHz = 30;  // advertised to clients
    uint32_t snapshotIntervalMs = 50;
    uint32_t helloTimeoutMs = 5000; // a connection that never says Hello is dropped
    uint32_t rejectLingerMs = 1000; // keep a rejected peer around so the Reject can arrive
    uint32_t loadTimeoutMs = 60000; // Loading ends after this even if clients have not reported
    uint32_t resultsDurationMs = 15000;
    uint8_t autoStartPlayers = 0;     // 0 = never start on its own (host calls startMatch())
    uint32_t lobbyCountdownMs = 5000; // countdown once autoStartPlayers have joined
    uint32_t startCountdownMs = 0;    // startMatch(): 0 = Loading at once, else a countdown (Status shows it) first
    bool hostKick = false; // let the longest connected player kick and choose results actions (on for a listen server)
    // Lobby: once every connected player pressed Ready, start the match (startMatch(), so with its countdown); a player
    // taking Ready back during that countdown cancels it. A dedicated server has no host to press Start Match, so it
    // sets this; a listen server leaves it off (its host starts the match).
    bool startWhenAllReady = false;
    std::string mods; // comma separated mod pack names, reported in ServerInfo (<= kMaxModsLength)
    // Sanity limits for client claims (all in world units / ms).
    uint32_t respawnProtectionMs = 2000;
    uint16_t maxDamagePerHit = 200;
    uint32_t minHitIntervalMs = 50;     // per attacker
    float maxHitRange = 500.0f;         // melee: attacker to victim, from their last accepted states; <= 0 disables
    float maxHitRangeRanged = 12000.0f; // Hit.weapon == kHitProjectile (arrows, bolts); <= 0 disables
    // Damage table, opt in: a melee claim's damage may not exceed the entry of the record id the attacker holds in
    // the claimed hand (PlayerState.weaponRight / weaponLeft of its last accepted state), min'd with maxDamagePerHit.
    // A held record without an entry is only limited by maxDamagePerHit; an empty hand by unarmedMaxDamage (0 = no
    // such check). Projectile claims use the left-hand (bow) entry.
    std::map<uint32_t, uint16_t> weaponMaxDamage;
    uint16_t unarmedMaxDamage = 0;
    uint16_t maxProjectileDamage = 0; // cap on every projectile claim (arrows, bolts, spells); 0 = only maxDamagePerHit
    // The accepted claim's damage is multiplied by this before it is applied and broadcast (the game's weapons do
    // 4..20 against a 100 point health bar, a deathmatch tuning knob). The limits above apply to the claimed damage.
    float damageScale = 1.0f;
    float maxSpeed = 30000.0f; // units/s between accepted states; <= 0 disables. Rynn runs ~2500 u/s (game units), so
                               // 2000 dropped real movement
    // PvP arena (ArenaMaps.h, docs/reference/netcode.md "Multiplayer maps"): with spawns, every (re)spawn takes the
    // spawn point farthest from the other living players (Respawn.spawnIndex = its index); with pickups the server owns
    // their taken / available state and respawn timers (PickupClaim / PickupState). Off (hasArena == false) = the old
    // behaviour, spawnIndex only counts up and the clients choose a spot themselves.
    bool hasArena = false;
    ArenaDef arena;
    float pickupClaimRange = 4000.0f; // a claim from farther than this from the pickup (last known position) is refused
    // Custom game modes (GameModes.h): the rules the match runs are the entry of `modes` named by config.modeId
    // (scoring, 2..4 teams, friendly fire, capture / hold objectives on the arena's markers); an unknown id or an empty
    // one is a standard match. applyModeToConfig() fills the match options the mode implies.
    std::vector<ModeDef> modes;
    // The maps "Next map" on the results screen walks through (the arena after the current one that the mode fits,
    // wrapping around); empty = the same map again. The game fills it from its multiplayer map list.
    std::vector<ArenaDef> rotation;
    uint8_t playerLimit = 0; // configured slots before the current arena's cap (0 uses config.maxPlayers)
    bool autoRotateArena = false;
    // Chat, Ready and Character messages are rebroadcast reliably to everybody, so one flooding client could fill every
    // peer's reliable backlog. Each player gets a token bucket of this many messages, refilled at lobbyMsgPerSec; the
    // excess is dropped.
    uint32_t lobbyMsgBurst = 8;
    float lobbyMsgPerSec = 2.0f;
    // Co-op relays (CoopEvent and CoopCreatures, forwarded to every other player) get their own bucket: a level's
    // catch-up sends a few hundred events at once, a flood would fill the other players' reliable backlogs.
    uint32_t coopRelayBurst = 1024;
    float coopRelayPerSec = 256.0f;
    // Wrong passwords: this many attempts per remote address (Transport::peerHost), then one more per
    // passwordRetryMs; a join from an address over its budget is refused without looking at the password.
    uint32_t passwordAttempts = 5;
    uint32_t passwordRetryMs = 5000;
    // A server that keeps a match running whoever is connected (a dedicated server's `keep-running`): the last player
    // leaving does not send the match back to the lobby, and when the results are over the next match starts on its own
    // (with nobody connected too).
    bool keepRunning = false;
    // Mod pack ids every player must have loaded (Hello.mods, compared without case); a player missing one is refused
    // with RejectReason::MissingMods naming them. At most kMaxHelloMods entries.
    std::vector<std::string> requiredMods;
    // Co-op saves kept by the server (SaveChunk): the world owner's uploads are accepted and handed to onSaveUploaded;
    // off = every SaveChunk from a client is dropped.
    bool serverSaves = false;
    // Upload budget per player: this many saves at once, one more every saveRetryMs (a save a few seconds after another
    // one is refused). Abuse (a slice out of order, a save while another is unfinished past its size) drops the player.
    uint32_t saveBurst = 3;
    uint32_t saveRetryMs = 20000;
};

// A co-op save the world owner uploaded (MatchServer::onSaveUploaded), complete and within the limits.
struct UploadedSave {
    PlayerId player = kNoPlayer;
    std::string playerName;
    std::string level, label; // control characters already refused by the decoder
    std::vector<uint8_t> data;
};

// Arena potion effects: index into ServerPlayer::powerUntilMs and bit of PlayerState::arenaPower.
constexpr size_t kPowerSpeed = 0, kPowerInvisibility = 1, kPowerInvulnerability = 2, kArenaPowerCount = 3;

struct ServerPlayer {
    PlayerId id = kNoPlayer;
    PeerId peer = kInvalidPeer;
    std::string name;
    uint8_t team = kNoTeam;
    bool alive = false;
    bool loaded = false;
    bool ready = false; // v5 lobby ready flag
    int32_t health = 0;
    uint16_t kills = 0;
    uint16_t deaths = 0;
    bool hasState = false;
    PlayerState state;
    uint64_t stateAtMs = 0;
    bool acceptAnyState = true; // first state after (re)spawn is not speed checked
    // Speed-rejected states in a row that agree with each other (a teleport the server was not told about): after a few
    // the player is taken to be at the new place.
    bool spawnPending =
        false; // arena: spawned, the game has not yet moved her to the spawn point (level still loading)
    uint32_t rejectStreak = 0;
    float lastRejectPos[3] = {0, 0, 0};
    uint64_t respawnAtMs = 0;
    uint64_t protectedUntilMs = 0;
    std::array<uint64_t, kArenaPowerCount> powerUntilMs{}; // arena potions, by kPower* (PlayerState::arenaPower bits)
    uint64_t lastHitAtMs = 0;
    bool hasHit = false;
    int lastSpawn = -1; // arena: index of the spawn point of the previous life
    float spawnPos[2] = {
        0, 0}; // arena: x / z of the spawn point it was given (stands in for its position until it publishes)
    bool hasSpawnPos = false;
    uint64_t spawnedAtMs = 0;       // arena: when it last (re)spawned
    uint32_t joinSeq = 0;           // join order (ids are recycled, so the lowest id is not the oldest player)
    uint16_t character = 0;         // co-op character picked in the lobby (SetCharacter), 0 = Rynn
    uint16_t pingMs = kPingUnknown; // round trip measured with Status / StatusEcho (smoothed)
    int32_t score = 0;              // points: kills, deaths and objectives as the match's mode values them
    uint16_t objectives = 0;        // objectives completed this match (flag captures, zone holds)
    int carriedFlag = -1;           // capture objective: index into the arena's markers of the flag it carries
    bool hasVitals = false;
    PlayerVitals vitals;             // the last Vitals the player sent (co-op party HUD)
    uint8_t lives = kLivesUnlimited; // a mode with lives: lives left this match
    bool eliminated = false;         // out of lives: not respawned, cannot hurt or be hurt until the next match
    float lobbyMsgTokens = -1.0f;    // Chat / Ready / Character budget (< 0: untouched, a full bucket)
    uint64_t lobbyMsgAtMs = 0;
    uint64_t nextCoopSyncMs = 0; // earliest next catch-up request from this guest
    float coopTokens = -1.0f;    // co-op relay budget (ServerOptions::coopRelayBurst; < 0: a full bucket)
    uint64_t coopAtMs = 0;
    float logTokens = -1.0f; // log lines about this player's refused claims (a flood must not flood the log)
    uint64_t logAtMs = 0;
    bool characterWarned = false; // told that its character is not allowed (once per pick)
    // The save it is uploading (SaveChunk), and its upload budget (ServerOptions::saveBurst; < 0: a full bucket).
    std::vector<uint8_t> saveData;
    uint32_t saveTotal = 0;
    std::string saveLevel, saveLabel;
    float saveTokens = -1.0f;
    uint64_t saveAtMs = 0;
};

struct ServerStats {
    uint32_t hitsAccepted = 0;
    uint32_t hitsRejected = 0;
    uint32_t statesRejected = 0;
    uint32_t joinsRejected = 0;
    uint32_t coopRelayed = 0;    // v6: co-op messages forwarded
    uint32_t coopRejected = 0;   // v6: co-op messages dropped by the routing rules
    uint32_t coopMigrations = 0; // v6: times the co-op authority left and another player took over
    uint32_t savesUploaded = 0;  // v18: complete uploads handed to onSaveUploaded
    uint32_t savesRefused =
        0; // v18: SaveChunk messages dropped (not the world owner, over the budget, server saves off)
};

class MatchServer {
public:
    MatchServer(Transport& transport, ServerOptions options);

    // Process transport events and timers. Call regularly with a monotonic millisecond clock.
    void tick(uint64_t nowMs);

    // Lobby -> Loading. False if not in the lobby or nobody is connected. With options.startCountdownMs > 0 this starts
    // the countdown (CountdownKind::MatchStart in Status) and Loading follows when it is up; true while one runs.
    bool startMatch(uint64_t nowMs);
    // The dedicated server's admin start: like startMatch(), but also with nobody connected (the match loads and plays
    // empty; players who join later drop into it like any late joiner). False outside the lobby.
    bool startMatchEvenEmpty(uint64_t nowMs);
    // The countdown a client would be shown right now (kind None / 0 when nothing counts down).
    CountdownKind countdown(uint32_t& remainingMs) const;
    // The host (longest connected player, kNoPlayer when empty).
    PlayerId hostPlayer() const;
    // Remove a player as the host would (Kick message). False when unknown.
    bool kick(PlayerId target);
    // Change the configuration while in the lobby (broadcast to clients). False otherwise or if invalid.
    bool setConfig(const MatchConfigData& config);
    // The dedicated server's admin (window or console) changed its settings: the next match plays with `next` (mode,
    // level, arena, rotation, rules, password, start rules). Lobby only, like setConfig; serverId is kept, and
    // maxPlayers is raised to the players already connected. False outside the lobby or when the config is invalid.
    bool applyOptions(const ServerOptions& next);
    // The settings a running match can take at once (any phase): frag / time limits, max players (never below the
    // players connected), respawn delay, server name, friendly fire, allowed characters, password, profile hash, mod
    // lists, damage scale, reach check, start rules, results time, keep running, server saves, the map rotation. The
    // rest of `next` (mode, level, game mode, campaign, teams, arena) waits for applyOptions() in the lobby. A changed
    // MatchConfig is broadcast (the HUD shows the new limits); a reached frag limit ends the match. False when invalid.
    bool applyLive(const ServerOptions& next);
    // The co-op save the next match starts from (a dedicated server's `saves launch`): when a Coop match loads, the
    // server sends it to the world owner (SaveChunk, paced over several ticks). Empty data = start from the level.
    void setLaunchSave(std::vector<uint8_t> data, const std::string& level, const std::string& label);
    bool hasLaunchSave() const { return launchSave_.data != nullptr; }
    const std::string& launchSaveLevel() const { return launchSave_.level; }
    // What the host's results screen buttons do, for the dedicated server's admin. Results phase only.
    bool resultsChoice(ResultsChoice choice);
    // End the current match early (Loading or Playing -> Results).
    void endMatch(uint64_t nowMs);
    // A system chat line to every player (the dedicated server console's `say`, the shutdown notice).
    void announce(const std::string& text);
    // Close every connection (a server shutting down): each client is told at once instead of timing out, the roster
    // empties and the match returns to the lobby. Returns how many players were connected.
    size_t disconnectAll();
    // v5: the status answer for a LAN / direct query (see UdpTransport::setQueryResponder).
    ServerInfo info() const;
    // The wire answer for a raw Query body (empty when the request does not parse or the version differs).
    std::vector<uint8_t> answerQuery(const std::vector<uint8_t>& request) const;
    bool allReady() const; // at least one player and every player ready

    MatchPhase phase() const { return phase_; }
    const MatchConfigData& config() const { return options_.config; }
    const std::map<PlayerId, ServerPlayer>& players() const { return players_; }
    const ServerPlayer* player(PlayerId id) const;
    uint16_t teamKills(uint8_t team) const { return team < 2 ? teamKills_[team] : 0; }
    int32_t teamScore(uint8_t team) const { return team < kMaxTeams ? teamScore_[team] : 0; }
    // The custom mode the match runs (null = a standard match) and how many teams it plays with (0 = free for all).
    const ModeDef* activeMode() const;
    uint8_t teamCount() const;
    // The results screen's map vote (empty outside the Results phase or when the rotation offers no choice).
    const std::vector<ArenaDef>& voteCandidates() const { return voteCands_; }
    int voteTally(size_t candidate) const;
    const ServerStats& stats() const { return stats_; }
    // Scoreboard (sorted, see sortScoreboard) and, once the phase is Results, how and with whom the match ended.
    std::vector<ScoreRow> scoreboard() const;
    const MatchOutcome& outcome() const { return outcome_; }
    uint32_t serverTimeMs() const { return static_cast<uint32_t>(now_); }
    // v6: the player that owns the creature world in a Coop match (first to join; 0 = none). When it leaves or
    // times out the longest-connected remaining player takes over (CoopAuthority broadcast, stats().coopMigrations).
    PlayerId coopAuthority() const { return coopAuthority_; }

    const ServerOptions& options() const { return options_; }
    // A character id is allowed by config().allowedCharacters (Rynn always is).
    bool characterAllowed(uint16_t character) const;

    // Optional log sink (joins, leaves, phase changes, rejections).
    std::function<void(const std::string&)> onLog;
    // A zero-countdown rematch can pass through the lobby inside a single tick.
    std::function<void()> beforeLoading;
    // A complete co-op save the world owner uploaded (ServerOptions::serverSaves). The receiver stores it.
    std::function<void(const UploadedSave&)> onSaveUploaded;

private:
    struct Peer {
        PlayerId player = kNoPlayer;
        uint64_t connectedAtMs = 0;
        uint64_t closeAtMs = 0; // rejected: disconnect at this time
    };

    void log(const std::string& s);
    void handleEvent(const TransportEvent& ev);
    void handleMessage(const TransportEvent& ev, Peer& state);
    void onHello(PeerId peer, Peer& state, const std::vector<uint8_t>& data);
    void onPlayerState(ServerPlayer& p, const std::vector<uint8_t>& data);
    void onHit(ServerPlayer& attacker, const std::vector<uint8_t>& data);
    // Why a claimed hit is refused (nullptr = accepted). *distance / *range are set for the range check.
    const char* hitRejection(const ServerPlayer& attacker, const Hit& h, float* distance, float* range) const;
    bool invulnerable(const ServerPlayer& p) const; // respawn protection or the invulnerability potion
    void applyArenaDamage(ServerPlayer& victim, ServerPlayer* attacker, uint8_t weapon, uint16_t damage,
                          bool dragon = false);
    void onChat(ServerPlayer& p, const std::vector<uint8_t>& data);
    void onReady(ServerPlayer& p, const std::vector<uint8_t>& data);
    void onCoopCreatures(ServerPlayer& p, const std::vector<uint8_t>& data);
    void onCoopEvent(ServerPlayer& p, const std::vector<uint8_t>& data);
    void onLevelChange(ServerPlayer& p, const std::vector<uint8_t>& data);
    void onPickupClaim(ServerPlayer& p, const std::vector<uint8_t>& data);
    void onStatusEcho(ServerPlayer& p, const std::vector<uint8_t>& data);
    void onKick(ServerPlayer& p, const std::vector<uint8_t>& data);
    void onVitals(ServerPlayer& p, const std::vector<uint8_t>& data);
    void onSetCharacter(ServerPlayer& p, const std::vector<uint8_t>& data);
    void onResultsAction(ServerPlayer& p, const std::vector<uint8_t>& data);
    // false: the player abused the upload and must be dropped
    bool onSaveChunk(ServerPlayer& p, const std::vector<uint8_t>& data);
    void enforceCharacter(ServerPlayer& p);
    void tellPlayer(const ServerPlayer& p, const std::string& text);
    void pumpLaunchSave();
    void returnToLobby(bool byHost = false);
    bool advanceMap();
    bool applyArena(const ArenaDef& a);
    void updateVote(bool newMatch);
    void collectCandidates();
    void onMapVote(ServerPlayer& p, const std::vector<uint8_t>& data);
    void sendVoteState(uint8_t winner = kNoVote);
    int voteLeader() const;
    // Leaves the results for the lobby, applying the vote's leading map when there is one (true then).
    bool leaveResults(bool byHost);
    bool setLobbyConfig(const MatchConfigData& config, uint8_t oldTeams);
    void fixTeams(bool reassign = false);
    Score makeScore(const ServerPlayer& p) const;
    void award(ServerPlayer& p, int32_t points);
    void tickObjectives();
    void resetObjectives();
    void sendStatus();
    void beginLoading();
    void resetPickups();
    void tickArenaHazards();
    PickupState pickupState(size_t index) const;
    void setDragonOwner(PlayerId player);
    int chooseSpawn(const ServerPlayer& p) const;
    void assignCoopAuthority();
    void sendExcept(PlayerId except, const std::vector<uint8_t>& bytes, Channel ch);
    void reject(PeerId peer, Peer& state, RejectReason why, const std::string& text);
    void removePlayer(PeerId peer);
    void setPhase(MatchPhase p, bool byHost = false, EndReason reason = EndReason::None); // reason: Results only
    void beginPlaying();
    void spawnPlayer(ServerPlayer& p);
    void scoreFor(const ServerPlayer& p);
    void checkMatchEnd();
    // A mode with lives: how many sides (players in a free for all, teams) still have a player in the match.
    size_t sidesLeft() const;
    void checkLastStanding();
    void endMatchWith(EndReason reason);
    uint16_t hitLimit(const ServerPlayer& attacker, uint8_t weapon) const;
    void resetMatch();
    void sendSnapshot();
    uint8_t pickTeam(PlayerId except = kNoPlayer) const;

    void sendTo(PeerId peer, const std::vector<uint8_t>& bytes, Channel ch);
    void broadcast(const std::vector<uint8_t>& bytes, Channel ch);
    // Spends one token of p's chat / lobby message bucket (ServerOptions::lobbyMsgBurst); false = drop the message.
    bool allowLobbyMessage(ServerPlayer& p);
    bool allowCoopRelay(ServerPlayer& p);
    bool allowPlayerLog(ServerPlayer& p);
    // The password check of a Hello (constant time, with the per-address attempt budget). Empty = accepted.
    std::string passwordRejection(PeerId peer, const std::string& given);

    Transport& transport_;
    ServerOptions options_;
    uint64_t now_ = 0;
    MatchPhase phase_ = MatchPhase::Lobby;
    uint64_t phaseStartMs_ = 0;
    uint64_t lobbyCountdownStartMs_ = 0;
    bool countdownActive_ = false;
    bool startPending_ = false; // startMatch() countdown running
    bool emptyStart_ = false;   // startMatchEvenEmpty(): the countdown / load go on with nobody connected
    bool readyStart_ = false;   // that countdown was started by startWhenAllReady (a Ready taken back cancels it)
    uint64_t startPendingAtMs_ = 0;
    uint64_t lastStatusMs_ = 0;
    uint64_t lastSnapshotMs_ = 0;
    uint8_t spawnCounter_ = 0;
    uint16_t teamKills_[2] = {0, 0};
    int32_t teamScore_[kMaxTeams] = {0, 0, 0, 0};
    // Objective state (capture: who carries each flag marker; hold: who is alone in each zone and for how long).
    struct ZoneState {
        int holder = -1; // team index, or 100 + player id in a free for all; -1 = empty or contested
        uint64_t heldMs = 0;
    };
    std::vector<PlayerId> flagCarrier_; // per arena marker (only Flag markers are used)
    std::vector<ZoneState> zones_;      // per arena marker (only Zone markers are used)
    uint64_t lastObjectiveMs_ = 0;
    // A mode with lives: the last-standing check is armed once two sides have played (a listen server starts alone
    // and the opponent joins a moment later); a player joining after that watches until the next match.
    bool livesArmed_ = false;
    std::vector<uint64_t> pickupBackAtMs_; // arena pickups: 0 = available, else the time it returns
    std::vector<PlayerId> pickupTakenBy_;
    std::vector<uint8_t> pickupRewards_;
    std::mt19937 pickupRandom_;
    size_t soulCrystal_ = kAllPickups;
    PlayerId dragonOwner_ = kNoPlayer;
    std::optional<std::array<float, 3>> dragonPosition_;
    std::optional<NeutralDragonState> neutralDragon_;
    uint64_t nextHazardTick_ = 0, nextNeutralBreath_ = 0;
    float neutralEnergy_ = 0;
    struct FireRing {
        std::array<float, 3> center;
        PlayerId owner;
        ArenaReward reward;
        uint64_t startMs;
        float lastRadius = 0;
        std::array<bool, kMaxPlayers + 1> hit{};
    };
    std::vector<FireRing> fireRings_;
    int32_t dragonHealth_ = 100;
    PlayerId coopAuthority_ = kNoPlayer;
    std::vector<LevelChange> coopRoute_;
    bool coopRouteComplete_ = true;
    uint32_t joinCounter_ = 0;
    std::unordered_map<PeerId, Peer> peers_;
    struct AttemptBudget {
        float tokens = 0;
        uint64_t atMs = 0;
    };
    std::unordered_map<std::string, AttemptBudget> passwordBudget_; // remote host -> wrong password budget
    std::vector<ArenaDef> voteCands_;                               // the results screen's candidates
    std::map<PlayerId, uint8_t> votes_;                             // player -> candidate index
    std::map<PlayerId, ServerPlayer> players_;
    // Editing the next start must leave the current owner's transfer intact, including during migration.
    struct LaunchSave {
        std::shared_ptr<const std::vector<uint8_t>> data;
        std::string level, label;
    };
    LaunchSave launchSave_, currentSave_;
    std::string levelBeforeSave_;
    PlayerId launchSaveTo_ = kNoPlayer;
    size_t launchSaveSent_ = 0;
    ServerStats stats_;
    MatchOutcome outcome_;
};

// Upper bounds for one hit of the weapons whose damage is known (WeaponTable.h: item property 0x1a, "Damage" in the
// inventory screen, times the blade's multiplier, 1.0 .. 2.0 observed, with headroom): record id -> max claimed damage.
// Melee records get kMeleeLimitFactor x their damage; bows get kMaxProjectileDamage.
inline std::map<uint32_t, uint16_t> drakanWeaponDamageLimits() {
    std::map<uint32_t, uint16_t> m;
    for (const MeleeWeapon& w : kMeleeWeapons)
        m[w.record] = static_cast<uint16_t>(w.damage * kMeleeLimitFactor);
    for (const BowWeapon& b : kBows)
        m[b.record] = kMaxProjectileDamage;
    return m;
}

// Hit.weapon values (v1..v5 left the byte unspecified): which of the attacker's items dealt the hit.
constexpr uint8_t kHitMeleeRight = 0;
constexpr uint8_t kHitMeleeLeft = 1;
constexpr uint8_t kHitProjectile = 2;

// The deathmatch tuning the game uses (listen server and drakan_server), in real game units: melee reach (the dagger
// hit ghosts 90..260 units away in game runs) plus two snapshot intervals of running either way (Rynn runs ~2500 u/s),
// arrows fly far, the weapons of drakanWeaponDamageLimits(), damage x3 (the dagger does 4 against a 100 point bar),
// respawn after 3 s (the death clip is ~4.7 s: the victim must be back before the engine's game over would show).
inline void applyDrakanPvpTuning(ServerOptions& o) {
    o.maxHitRange = 900.0f;
    o.maxHitRangeRanged = 20000.0f;
    o.minHitIntervalMs = 100;
    o.respawnProtectionMs = 2000;
    o.weaponMaxDamage = drakanWeaponDamageLimits();
    o.unarmedMaxDamage = 8;
    o.maxProjectileDamage = kMaxProjectileDamage;
    o.damageScale = 3.0f;
    o.config.respawnDelayMs = 3000;
}

} // namespace drakan::net
