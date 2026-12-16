#pragma once
// Client side of a match: connect handshake, roster, snapshot buffer with interpolation of remote players, and an
// event queue for the game to drain. Driven by tick(nowMs) with an explicit clock (deterministic in tests).
#include "net/Protocol.h"
#include "net/Scoreboard.h"
#include "net/Transport.h"

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <variant>
#include <vector>

namespace drakan::net {

struct ClientOptions {
    std::string name = "Player";
    uint64_t profileHash = 0;
    std::string password;                // v5: sent in Hello
    std::vector<std::string> mods;       // v18: the ids of the mod packs the game loaded (sent in Hello)
    uint32_t interpolationDelayMs = 100; // remote players are shown this far behind the server clock
    uint32_t connectTimeoutMs = 5000;    // handshake (transport connect + Welcome) must finish within this
    size_t maxBufferedStates = 32;       // per remote player
};

enum class ClientState : uint8_t { Disconnected, Connecting, Handshaking, Connected, Rejected };

struct RemotePlayer {
    PlayerId id = kNoPlayer;
    std::string name;
    uint8_t team = kNoTeam;
    uint16_t kills = 0;
    uint16_t deaths = 0;
    bool alive = false;
    bool ready = false; // v5 lobby ready flag
    int32_t health = 0;
    bool hasVitals = false;
    PlayerVitals vitals;             // the server's last relay of this player's health (Vitals)
    uint16_t character = 0;          // co-op character the player picked in the lobby (Status), 0 = Rynn
    uint16_t pingMs = kPingUnknown;  // the server's measure of this player's round trip (Status), kPingUnknown = none
    int32_t score = 0;               // points of the match's mode (a standard match: the kills)
    uint8_t lives = kLivesUnlimited; // a mode with lives: lives left (Score)
    bool eliminated = false;         // out of lives (Score)
};

struct DisconnectedEvent {
    bool wasRejected = false;
};

using ClientEvent =
    std::variant<Hit, Death, Respawn, Chat, Score, PhaseChange, PlayerJoin, PlayerLeave, MatchConfigMsg, Ready,
                 DisconnectedEvent, CoopAuthority, CoopCreatures, CoopEvent, LevelChange, PickupState>;

class MatchClient {
public:
    MatchClient(Transport& transport, ClientOptions options);

    // Start connecting. False if the transport refuses the address.
    bool connect(const std::string& host, uint16_t port, uint64_t nowMs);
    void disconnect();
    // Pump the transport, advance the handshake, buffer snapshots, queue events.
    void tick(uint64_t nowMs);

    ClientState state() const { return state_; }
    bool connected() const { return state_ == ClientState::Connected; }
    bool rejected() const { return state_ == ClientState::Rejected; }
    const Reject& rejectInfo() const { return reject_; }
    PlayerId playerId() const { return self_; }
    // v6: the player that owns the creature world of a Coop match (0 = unknown / none), and whether that is us.
    PlayerId coopAuthority() const { return coopAuthority_; }
    // The host (the longest connected player) as the server last reported it (Status); kNoPlayer until the first
    // report.
    PlayerId hostPlayer() const { return host_; }
    bool isCoopAuthority() const { return coopAuthority_ != kNoPlayer && coopAuthority_ == self_; }
    MatchPhase phase() const { return phase_; }
    const MatchConfigData& config() const { return config_; }
    uint8_t tickRateHz() const { return tickRateHz_; }
    const std::map<PlayerId, RemotePlayer>& roster() const { return roster_; }
    const RemotePlayer* self() const;
    uint16_t teamKills(uint8_t team) const { return team < 2 ? teamKills_[team] : 0; }
    int32_t teamScore(uint8_t team) const { return team < kMaxTeams ? teamScore_[team] : 0; }
    // Teams in play (the highest team on the roster + 1, at least 2 in a team game, 0 otherwise).
    uint8_t teamCount() const;
    // Scoreboard from the roster (sorted, see sortScoreboard) and the outcome the current scores give. The outcome is
    // final once phase() == Results; its reason is the one the server sent with the Results PhaseChange (older servers:
    // inferred from the config and the roster: one side left with lives, frag limit reached, else time limit).
    std::vector<ScoreRow> scoreboard() const;
    MatchOutcome outcome() const;

    // Outgoing. All are no-ops (false) until connected.
    bool sendState(PlayerState state); // fills player + sequence
    bool sendHit(PlayerId victim, uint8_t weapon, uint16_t damage, bool dragon = false);
    bool sendChat(const std::string& text);
    bool sendLoadDone();
    bool sendReady(bool ready);             // lobby only (the server ignores it elsewhere)
    bool sendCharacter(uint16_t character); // co-op lobby: the character this player picks
    bool sendVitals(const PlayerVitals& v); // co-op: own health, unreliable
    bool sendKick(PlayerId player);         // the host removes a player (the server checks, ServerOptions::hostKick)
    // Results screen buttons (host only; the server ignores anybody else and any other phase).
    bool sendResultsAction(ResultsChoice choice);
    // Map vote (results screen): the candidates and tallies the server last sent (empty = no vote now) and ours.
    bool sendMapVote(uint8_t candidate); // kNoVote withdraws
    const MapVoteState& mapVote() const { return mapVote_; }
    uint8_t myMapVote() const { return myVote_; }
    // v6 co-op (the server drops what the routing rules forbid, see MatchServer): the authority streams creatures and
    // sends the authority-origin events, the others send claims / death notices / catch-up requests.
    bool sendCoopCreatures(const CoopCreatures& c); // unreliable
    bool sendCoopEvent(const CoopEvent& e);
    bool sendLevelChange(uint32_t destHash, const float exit[3]);
    // PvP arena: the local player took pickup `index` of the map's list (the server answers with a PickupState).
    bool sendPickupClaim(uint16_t index);
    // v18 server-kept co-op saves. The world owner uploads a save it made (paced in tick(), a few slices per tick); a
    // new upload replaces one still going out. False when not connected or the save is empty or too large.
    bool uploadSave(const std::string& level, const std::string& label, const std::vector<uint8_t>& data);
    bool uploadingSave() const { return uploadSent_ < upload_.size(); }
    // The save the match starts from, once all of it arrived (SaveChunk from the server); taken once.
    struct ReceivedSave {
        std::string level, label;
        std::vector<uint8_t> data;
    };
    bool takeReceivedSave(ReceivedSave& out);
    // True while a save from the server is arriving (its first slice came, its last not yet).
    bool receivingSave() const { return incomingTotal_ != 0; }

    bool pollEvent(ClientEvent& out);

    // Server clock estimate for a local time, and the interpolated pose of a remote player at that local time
    // (renders interpolationDelayMs behind). False if fewer than one buffered state exists.
    uint32_t serverTimeAt(uint64_t localNowMs) const;
    bool remoteState(PlayerId id, uint64_t localNowMs, PlayerState& out) const;
    size_t bufferedStates(PlayerId id) const;
    // The newest buffered raw snapshot sample of a remote player and the server time it carries (for a game-side pose
    // buffer that interpolates on its own clock). False when nothing is buffered.
    bool newestSample(PlayerId id, PlayerState& out, uint32_t& serverTimeMs) const;
    const std::optional<NeutralDragonState>& neutralDragon() const { return neutralDragon_; }

    // Diagnostics. rttMs() is the smoothed round trip of our own PlayerState: send time to the arrival of the snapshot
    // that echoes its sequence (so it includes up to one server snapshot interval); < 0 until measured.
    // The running countdown the server last reported (Status, ~2 Hz) and what is left of it at local time `nowMs`
    // (CountdownKind::None / 0 when nothing counts down or the report is older than 2 s).
    CountdownKind countdown(uint64_t nowMs, uint32_t& remainingMs) const;
    uint64_t snapshotCount() const { return snapshotCount_; }
    // Local time of the last datagram from the server (any message; 0 = none yet): a Disconnected event right after
    // it is the server leaving, one long after it is a timeout.
    uint64_t lastRxMs() const { return lastRxMs_; }
    double rttMs() const { return rttMs_; }

private:
    struct Sample {
        uint32_t serverTimeMs = 0;
        PlayerState state;
    };

    void handleMessage(const TransportEvent& ev);
    void handleHandshake(MsgType type, const std::vector<uint8_t>& data); // Welcome / Reject while Handshaking
    void applyStatus(const Status& st);
    void applySnapshot(const Snapshot& s);
    void applyScore(const Score& s);
    bool sendReliable(const std::vector<uint8_t>& bytes);
    void pumpUpload();
    void onSaveChunk(const SaveChunk& c);

    Transport& transport_;
    ClientOptions options_;
    ClientState state_ = ClientState::Disconnected;
    PeerId peer_ = kInvalidPeer;
    uint64_t connectStartMs_ = 0;
    uint64_t now_ = 0;
    uint64_t lastRxMs_ = 0;
    Reject reject_;
    PlayerId self_ = kNoPlayer;
    PlayerId coopAuthority_ = kNoPlayer;
    PlayerId host_ = kNoPlayer;
    MapVoteState mapVote_;
    uint8_t myVote_ = kNoVote;
    MatchPhase phase_ = MatchPhase::Lobby;
    uint8_t endReason_ = 0; // the server's EndReason of the last Results PhaseChange (0 = not said)
    MatchConfigData config_;
    uint8_t tickRateHz_ = 30;
    uint16_t teamKills_[2] = {0, 0};
    int32_t teamScore_[kMaxTeams] = {0, 0, 0, 0};
    uint32_t sendSequence_ = 0;
    uint32_t sendTick_ = 0;
    // When each of the last kSentMarks own states was sent (by sequence), so the server's echo in a Snapshot gives
    // the round trip time.
    struct SentMark {
        uint32_t sequence = 0;
        uint64_t atMs = 0;
    };
    static constexpr uint32_t kSentMarks = 64; // a power of two: indexed by sequence & (kSentMarks - 1)
    SentMark sent_[kSentMarks];
    uint64_t snapshotCount_ = 0;
    double rttMs_ = -1.0;
    CountdownKind countdownKind_ = CountdownKind::None;
    uint32_t countdownMs_ = 0;
    uint64_t countdownAtMs_ = 0;
    bool haveClock_ = false;
    int64_t clockOffset_ = 0; // serverTime - localTime
    std::map<PlayerId, RemotePlayer> roster_;
    std::map<PlayerId, std::deque<Sample>> buffers_;
    std::optional<NeutralDragonState> neutralDragon_;
    uint32_t neutralDragonTime_ = 0;
    std::deque<ClientEvent> events_;
    std::vector<uint8_t> upload_;
    size_t uploadSent_ = 0;
    std::string uploadLevel_, uploadLabel_;
    ReceivedSave incoming_;
    uint32_t incomingTotal_ = 0;
    bool haveReceived_ = false;
    ReceivedSave received_;
};

} // namespace drakan::net
