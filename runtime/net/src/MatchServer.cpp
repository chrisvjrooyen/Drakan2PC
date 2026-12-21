#include "net/MatchServer.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace drakan::net {

namespace {

bool validName(const std::string& n) {
    return !n.empty() && n.size() <= kMaxNameLength && !isControlText(n); // names reach the server console and log
}

// Token bucket shared by the per-player limits: `tokens` < 0 means untouched (a full bucket).
bool spendToken(float& tokens, uint64_t& atMs, uint64_t now, float burst, float perSec) {
    if (tokens < 0.0f)
        tokens = burst;
    else if (now > atMs)
        tokens = std::min(burst, tokens + static_cast<float>(now - atMs) * perSec / 1000.0f);
    atMs = now;
    if (tokens < 1.0f)
        return false;
    tokens -= 1.0f;
    return true;
}

// Compares every byte whatever the first difference (no timing hint about how much of a guess was right).
bool sameSecret(const std::string& a, const std::string& b) {
    unsigned diff = a.size() == b.size() ? 0u : 1u;
    for (size_t i = 0; i < b.size(); ++i)
        diff |= static_cast<unsigned char>(i < a.size() ? a[i] : 0) ^ static_cast<unsigned char>(b[i]);
    return diff == 0;
}

const char* phaseName(MatchPhase p) {
    switch (p) {
        case MatchPhase::Lobby:
            return "lobby";
        case MatchPhase::Loading:
            return "loading";
        case MatchPhase::Playing:
            return "playing";
        case MatchPhase::Results:
            return "results";
    }
    return "?";
}

bool configValid(const MatchConfigData& c) {
    return c.maxPlayers >= 1 && c.maxPlayers <= kMaxPlayers && c.startHealth > 0 && c.level.size() <= kMaxLevelLength;
}

} // namespace

MatchServer::MatchServer(Transport& transport, ServerOptions options)
    : transport_(transport), options_(std::move(options)), pickupRandom_(options_.serverId) {
    if (!configValid(options_.config))
        options_.config = MatchConfigData{};
    options_.config.serverSaves = options_.serverSaves;
}

void MatchServer::log(const std::string& s) {
    if (onLog)
        onLog(s);
}

const ServerPlayer* MatchServer::player(PlayerId id) const {
    auto it = players_.find(id);
    return it == players_.end() ? nullptr : &it->second;
}

void MatchServer::sendTo(PeerId peer, const std::vector<uint8_t>& bytes, Channel ch) {
    transport_.send(peer, ch, bytes);
}

// A failed send is not retried: a transport that cannot queue a reliable message drops that peer (Disconnected event)
// rather than lose it, so the player is removed on the next poll.
void MatchServer::broadcast(const std::vector<uint8_t>& bytes, Channel ch) {
    for (const auto& kv : peers_)
        if (kv.second.player != kNoPlayer)
            transport_.send(kv.first, ch, bytes);
}

bool MatchServer::allowCoopRelay(ServerPlayer& p) {
    return spendToken(p.coopTokens, p.coopAtMs, now_, static_cast<float>(options_.coopRelayBurst),
                      options_.coopRelayPerSec);
}

bool MatchServer::allowPlayerLog(ServerPlayer& p) {
    return spendToken(p.logTokens, p.logAtMs, now_, 20.0f, 1.0f);
}

std::string MatchServer::passwordRejection(PeerId peer, const std::string& given) {
    if (options_.password.empty())
        return {};
    const std::string host = transport_.peerHost(peer);
    const auto burst = static_cast<float>(options_.passwordAttempts);
    const float perSec = options_.passwordRetryMs ? 1000.0f / static_cast<float>(options_.passwordRetryMs) : burst;
    auto it = passwordBudget_.find(host);
    if (it == passwordBudget_.end()) {
        if (passwordBudget_.size() >= 4096) // forget the addresses whose budget is whole again
            for (auto b = passwordBudget_.begin(); b != passwordBudget_.end();)
                b = b->second.tokens + static_cast<float>(now_ - b->second.atMs) * perSec / 1000.0f >= burst
                        ? passwordBudget_.erase(b)
                        : std::next(b);
        it = passwordBudget_.emplace(host, AttemptBudget{burst, now_}).first;
    }
    AttemptBudget& b = it->second;
    if (now_ > b.atMs)
        b.tokens = std::min(burst, b.tokens + static_cast<float>(now_ - b.atMs) * perSec / 1000.0f);
    b.atMs = now_;
    if (b.tokens < 1.0f)
        return "too many wrong passwords, try again in a few seconds";
    if (sameSecret(given, options_.password))
        return {};
    b.tokens -= 1.0f;
    return "wrong password";
}

bool MatchServer::allowLobbyMessage(ServerPlayer& p) {
    const auto burst = static_cast<float>(options_.lobbyMsgBurst);
    if (p.lobbyMsgTokens < 0.0f)
        p.lobbyMsgTokens = burst;
    else if (now_ > p.lobbyMsgAtMs)
        p.lobbyMsgTokens = std::min(burst, p.lobbyMsgTokens + static_cast<float>(now_ - p.lobbyMsgAtMs) *
                                                                  options_.lobbyMsgPerSec / 1000.0f);
    p.lobbyMsgAtMs = now_;
    if (p.lobbyMsgTokens < 1.0f)
        return false;
    p.lobbyMsgTokens -= 1.0f;
    return true;
}

void MatchServer::tick(uint64_t nowMs) {
    now_ = nowMs;

    TransportEvent ev;
    while (transport_.poll(ev))
        handleEvent(ev);

    // Peers that never said Hello, and rejected peers whose Reject had time to arrive.
    std::vector<PeerId> drop;
    for (const auto& kv : peers_) {
        const Peer& p = kv.second;
        if (p.closeAtMs != 0) {
            if (now_ >= p.closeAtMs)
                drop.push_back(kv.first);
        } else if (p.player == kNoPlayer && now_ - p.connectedAtMs > options_.helloTimeoutMs) {
            log("dropping peer that sent no Hello");
            drop.push_back(kv.first);
        }
    }
    for (PeerId id : drop) {
        transport_.disconnect(id);
        peers_.erase(id);
    }

    switch (phase_) {
        case MatchPhase::Lobby:
            if (options_.startWhenAllReady) {
                if (!startPending_ && allReady()) {
                    log("every player is ready");
                    if (startMatch(now_))
                        readyStart_ = startPending_;
                } else if (startPending_ && readyStart_ && !allReady()) {
                    startPending_ = false;
                    readyStart_ = false;
                    lastStatusMs_ = 0; // the clients' countdown goes away at once
                    log("start countdown cancelled (a player is no longer ready)");
                }
                if (phase_ != MatchPhase::Lobby)
                    break;
            }
            if (startPending_) {
                if (players_.empty() && !emptyStart_)
                    startPending_ = false;
                else if (now_ - startPendingAtMs_ >= options_.startCountdownMs) {
                    startPending_ = false;
                    beginLoading();
                }
            }
            if (phase_ != MatchPhase::Lobby)
                break;
            if (options_.autoStartPlayers > 0 && players_.size() >= options_.autoStartPlayers) {
                if (!countdownActive_) {
                    countdownActive_ = true;
                    lobbyCountdownStartMs_ = now_;
                    log("lobby countdown started");
                } else if (now_ - lobbyCountdownStartMs_ >= options_.lobbyCountdownMs) {
                    beginLoading();
                }
            } else {
                countdownActive_ = false;
            }
            break;
        case MatchPhase::Loading: {
            pumpLaunchSave();
            if (players_.empty()) { // an empty match (startMatchEvenEmpty, keepRunning): nobody to wait for
                beginPlaying();
                break;
            }
            const bool allLoaded =
                std::all_of(players_.begin(), players_.end(), [](const auto& kv) { return kv.second.loaded; });
            if (allLoaded || now_ - phaseStartMs_ >= options_.loadTimeoutMs)
                beginPlaying();
            break;
        }
        case MatchPhase::Playing: {
            pumpLaunchSave();
            for (auto& kv : players_) {
                ServerPlayer& p = kv.second;
                if (!p.alive && p.respawnAtMs != 0 && now_ >= p.respawnAtMs)
                    spawnPlayer(p);
            }
            for (size_t i = 0; i < pickupBackAtMs_.size(); ++i) { // arena pickups coming back
                if (pickupBackAtMs_[i] != 0 && now_ >= pickupBackAtMs_[i]) {
                    pickupBackAtMs_[i] = 0;
                    pickupTakenBy_[i] = kNoPlayer;
                    const auto count = options_.arena.pickups[i].rewards.size();
                    if (count > 1)
                        pickupRewards_[i] =
                            static_cast<uint8_t>(std::uniform_int_distribution<size_t>(0, count - 1)(pickupRandom_));
                    broadcast(encode(pickupState(i)), Channel::Reliable);
                }
            }
            tickArenaHazards();
            tickObjectives();
            const uint32_t limit = options_.config.mode == MatchMode::Coop ? 0 : options_.config.timeLimitSec;
            if (limit > 0 && now_ - phaseStartMs_ >= uint64_t(limit) * 1000) {
                log("time limit reached");
                endMatchWith(EndReason::TimeLimit);
            }
            if (phase_ == MatchPhase::Playing && now_ - lastSnapshotMs_ >= options_.snapshotIntervalMs) {
                lastSnapshotMs_ = now_;
                sendSnapshot();
            }
            break;
        }
        case MatchPhase::Results:
            if (now_ - phaseStartMs_ >= options_.resultsDurationMs) {
                const bool applied = leaveResults(false);
                if (options_.keepRunning) { // the next match starts on its own, on the next map of the rotation
                    if (!applied)
                        advanceMap();
                    startMatchEvenEmpty(now_);
                } else if (options_.autoRotateArena && (applied || advanceMap())) {
                    startMatch(now_);
                }
            }
            break;
    }
    if (!players_.empty() && now_ - lastStatusMs_ >= kStatusIntervalMs) {
        lastStatusMs_ = now_;
        sendStatus();
    }
}

void MatchServer::handleEvent(const TransportEvent& ev) {
    switch (ev.type) {
        case TransportEventType::Connected: {
            Peer p;
            p.connectedAtMs = now_;
            peers_[ev.peer] = p;
            break;
        }
        case TransportEventType::Disconnected:
            removePlayer(ev.peer);
            peers_.erase(ev.peer);
            break;
        case TransportEventType::Message: {
            auto it = peers_.find(ev.peer);
            if (it != peers_.end() && it->second.closeAtMs == 0)
                handleMessage(ev, it->second);
            break;
        }
    }
}

void MatchServer::handleMessage(const TransportEvent& ev, Peer& state) {
    const auto& data = ev.data;
    MsgType type;
    if (!peekType(data.data(), data.size(), type))
        return;
    if (type == MsgType::Hello) {
        if (state.player == kNoPlayer)
            onHello(ev.peer, state, data);
        return;
    }
    if (state.player == kNoPlayer)
        return; // everything else needs a completed handshake
    auto it = players_.find(state.player);
    if (it == players_.end())
        return;
    ServerPlayer& p = it->second;
    if ((type == MsgType::CoopCreatures && ev.channel != Channel::Unreliable) ||
        ((type == MsgType::CoopEvent || type == MsgType::LevelChange) && ev.channel != Channel::Reliable)) {
        ++stats_.coopRejected;
        return;
    }
    switch (type) {
        case MsgType::LoadDone:
            if (phase_ == MatchPhase::Loading)
                p.loaded = true;
            break;
        case MsgType::PlayerState:
            onPlayerState(p, data);
            break;
        case MsgType::Hit:
            onHit(p, data);
            break;
        case MsgType::Chat:
            onChat(p, data);
            break;
        case MsgType::Ready:
            onReady(p, data);
            break;
        case MsgType::CoopCreatures:
            onCoopCreatures(p, data);
            break;
        case MsgType::CoopEvent:
            onCoopEvent(p, data);
            break;
        case MsgType::LevelChange:
            onLevelChange(p, data);
            break;
        case MsgType::PickupClaim:
            onPickupClaim(p, data);
            break;
        case MsgType::StatusEcho:
            onStatusEcho(p, data);
            break;
        case MsgType::Kick:
            onKick(p, data);
            break;
        case MsgType::Character:
            onSetCharacter(p, data);
            break;
        case MsgType::ResultsAction:
            onResultsAction(p, data);
            break;
        case MsgType::MapVote:
            onMapVote(p, data);
            break;
        case MsgType::Vitals:
            onVitals(p, data);
            break;
        case MsgType::SaveChunk:
            if (!onSaveChunk(p, data)) {
                const PeerId peer = p.peer;
                log("player " + std::to_string(p.id) + " '" + p.name + "' dropped: bad save upload");
                Reject r;
                r.reason = RejectReason::Kicked;
                r.message = "Removed: bad save upload";
                sendTo(peer, encode(r), Channel::Reliable);
                removePlayer(peer); // p is gone from here on
                state.closeAtMs = now_ + options_.rejectLingerMs;
            }
            break;
        default:
            break; // server-to-client types from a client are ignored
    }
}

void MatchServer::reject(PeerId peer, Peer& state, RejectReason why, const std::string& text) {
    Reject r;
    r.reason = why;
    r.serverVersion = kProtocolVersion;
    r.message = text.substr(0, kMaxRejectMessageLength);
    sendTo(peer, encode(r), Channel::Reliable);
    state.closeAtMs = now_ + options_.rejectLingerMs;
    ++stats_.joinsRejected;
    log("rejected join: " + text);
}

const ModeDef* MatchServer::activeMode() const {
    if (options_.config.modeId.empty())
        return nullptr;
    for (const ModeDef& m : options_.modes)
        if (m.id == options_.config.modeId)
            return &m;
    return nullptr;
}

uint8_t MatchServer::teamCount() const {
    if (options_.config.mode != MatchMode::TeamDeathmatch)
        return 0;
    const ModeDef* m = activeMode();
    return std::clamp<uint8_t>(m ? m->teamCount() : options_.config.teams, 2, kMaxTeams);
}

// The team with the fewest players (the lowest index on a tie); `except` is a player that is being placed.
uint8_t MatchServer::pickTeam(PlayerId except) const {
    int count[kMaxTeams] = {0, 0, 0, 0};
    for (const auto& kv : players_)
        if (kv.first != except && kv.second.team < kMaxTeams)
            ++count[kv.second.team];
    const size_t teams = std::max<size_t>(teamCount(), 2);
    size_t best = 0;
    for (size_t t = 1; t < teams; ++t)
        if (count[t] < count[best])
            best = t;
    return static_cast<uint8_t>(best);
}

// Reassign the whole roster when the team count changes so a new team also gets players who are already in the lobby.
void MatchServer::fixTeams(bool reassign) {
    const uint8_t teams = teamCount();
    size_t index = 0;
    for (auto& kv : players_) {
        ServerPlayer& p = kv.second;
        const uint8_t want = teams == 0 ? kNoTeam
                             : reassign ? static_cast<uint8_t>(index++ % teams)
                                        : (p.team < teams ? p.team : pickTeam(p.id));
        if (want == p.team)
            continue;
        p.team = want;
        PlayerJoin j;
        j.player = p.id;
        j.team = p.team;
        j.name = p.name;
        broadcast(encode(j), Channel::Reliable);
    }
}

Score MatchServer::makeScore(const ServerPlayer& p) const {
    Score s;
    s.player = p.id;
    s.kills = p.kills;
    s.deaths = p.deaths;
    s.teamKills[0] = teamKills_[0];
    s.teamKills[1] = teamKills_[1];
    s.score = p.score;
    for (size_t t = 0; t < kMaxTeams; ++t)
        s.teamScore[t] = teamScore_[t];
    s.lives = p.lives;
    s.eliminated = p.eliminated;
    return s;
}

// Objective points to a player (and its team).
void MatchServer::award(ServerPlayer& p, int32_t points) {
    p.score += points;
    if (p.team < kMaxTeams)
        teamScore_[p.team] += points;
}

void MatchServer::announce(const std::string& text) {
    Chat c;
    c.player = 0; // system line
    c.text = text;
    broadcast(encode(c), Channel::Reliable);
}

size_t MatchServer::disconnectAll() {
    size_t players = 0;
    std::vector<PeerId> ids;
    ids.reserve(peers_.size());
    for (const auto& kv : peers_)
        ids.push_back(kv.first);
    for (PeerId id : ids) {
        if (peers_[id].player != kNoPlayer)
            ++players;
        removePlayer(id);
        transport_.disconnect(id);
        peers_.erase(id);
    }
    return players;
}

void MatchServer::onHello(PeerId peer, Peer& state, const std::vector<uint8_t>& data) {
    Hello h;
    if (!decode(data, h)) {
        reject(peer, state, RejectReason::BadName, "malformed Hello");
        return;
    }
    if (h.protocolVersion != kProtocolVersion) {
        reject(peer, state, RejectReason::VersionMismatch,
               "protocol version " + std::to_string(kProtocolVersion) + " required");
        return;
    }
    if (options_.profileHash != 0 && h.profileHash != options_.profileHash) {
        reject(peer, state, RejectReason::ProfileMismatch, "disc profile mismatch");
        return;
    }
    if (const std::string why = passwordRejection(peer, h.password); !why.empty()) {
        reject(peer, state, RejectReason::BadPassword, why);
        return;
    }
    if (!validName(h.name)) {
        reject(peer, state, RejectReason::BadName, "invalid player name");
        return;
    }
    if (!options_.requiredMods.empty()) {
        std::string missing;
        for (const std::string& want : options_.requiredMods) {
            const bool have = std::any_of(h.mods.begin(), h.mods.end(), [&](const std::string& m) {
                return m.size() == want.size() && std::equal(m.begin(), m.end(), want.begin(), [](char a, char b) {
                           return std::tolower(static_cast<unsigned char>(a)) ==
                                  std::tolower(static_cast<unsigned char>(b));
                       });
            });
            if (!have)
                missing += (missing.empty() ? "" : ", ") + want;
        }
        if (!missing.empty()) {
            reject(peer, state, RejectReason::MissingMods, "Missing mod packs: " + missing);
            return;
        }
    }
    if (players_.size() >= options_.config.maxPlayers) {
        reject(peer, state, RejectReason::ServerFull, "server full");
        return;
    }
    if (phase_ == MatchPhase::Playing && options_.config.mode == MatchMode::Coop && !coopRouteComplete_) {
        reject(peer, state, RejectReason::CoopRouteUnavailable, "Co-op route is too long. Start a new match to join.");
        return;
    }

    PlayerId id = kNoPlayer;
    for (PlayerId c = 1; c <= kMaxPlayers; ++c)
        if (!players_.count(c)) {
            id = c;
            break;
        }
    if (id == kNoPlayer) {
        reject(peer, state, RejectReason::ServerFull, "server full");
        return;
    }

    ServerPlayer p;
    p.id = id;
    p.peer = peer;
    p.name = h.name;
    p.team = teamCount() > 0 ? pickTeam() : kNoTeam;
    p.joinSeq = ++joinCounter_;
    state.player = id;

    Welcome w;
    w.player = id;
    w.tickRateHz = options_.tickRateHz;
    w.phase = phase_;
    w.serverTimeMs = serverTimeMs();
    w.config = options_.config;
    sendTo(peer, encode(w), Channel::Reliable);

    // Roster for the newcomer, then the newcomer to everyone else.
    for (const auto& kv : players_) {
        PlayerJoin j;
        j.player = kv.first;
        j.team = kv.second.team;
        j.name = kv.second.name;
        sendTo(peer, encode(j), Channel::Reliable);
        if (kv.second.ready) {
            Ready rd;
            rd.player = kv.first;
            rd.ready = true;
            sendTo(peer, encode(rd), Channel::Reliable);
        }
        if (kv.second.kills || kv.second.deaths || kv.second.score)
            sendTo(peer, encode(makeScore(kv.second)), Channel::Reliable);
    }
    PlayerJoin self;
    self.player = id;
    self.team = p.team;
    self.name = p.name;
    broadcast(encode(self), Channel::Reliable); // includes the newcomer: it learns its own team this way

    players_[id] = p;
    log("player " + std::to_string(id) + " '" + p.name + "' joined (" + std::to_string(players_.size()) + "/" +
        std::to_string(options_.config.maxPlayers) + ")");

    if (options_.config.mode == MatchMode::Coop) {
        if (coopAuthority_ == kNoPlayer)
            assignCoopAuthority();
        else {
            CoopAuthority a;
            a.player = coopAuthority_;
            sendTo(peer, encode(a), Channel::Reliable);
        }
    }

    if (phase_ == MatchPhase::Playing) {
        if (options_.config.mode == MatchMode::Coop)
            for (const auto& exit : coopRoute_)
                sendTo(peer, encode(exit), Channel::Reliable);
        for (size_t i = 0; i < pickupBackAtMs_.size(); ++i) { // the newcomer learns which arena pickups are gone
            if (pickupBackAtMs_[i] != 0 || !options_.arena.pickups[i].rewards.empty())
                sendTo(peer, encode(pickupState(i)), Channel::Reliable);
        }
        ServerPlayer& np = players_[id];
        const ModeDef* mode = activeMode();
        if (mode && mode->lives > 0 && livesArmed_) {
            // Last one standing is under way: the newcomer watches until the next match.
            np.lives = 0;
            np.eliminated = true;
            scoreFor(np);
            announce(np.name + " joined a match in progress and will play the next one");
            log("player " + std::to_string(id) + " joined a last-standing match in progress: spectating");
        } else {
            np.lives = mode && mode->lives > 0 ? mode->lives : kLivesUnlimited;
            spawnPlayer(np);
            if (mode && mode->lives > 0) {
                scoreFor(np);
                livesArmed_ = livesArmed_ || sidesLeft() >= 2;
            }
        }
    }
}

void MatchServer::removePlayer(PeerId peer) {
    auto pit = peers_.find(peer);
    if (pit == peers_.end() || pit->second.player == kNoPlayer)
        return;
    const PlayerId id = pit->second.player;
    auto it = players_.find(id);
    if (it == players_.end())
        return;
    log("player " + std::to_string(id) + " '" + it->second.name + "' left");
    if (id == dragonOwner_)
        setDragonOwner(kNoPlayer);
    for (PlayerId& c : flagCarrier_)
        if (c == id)
            c = kNoPlayer; // its flag is back home
    players_.erase(it);
    if (votes_.erase(id) && phase_ == MatchPhase::Results)
        sendVoteState();
    pit->second.player = kNoPlayer;
    PlayerLeave l;
    l.player = id;
    broadcast(encode(l), Channel::Reliable);
    if (id == coopAuthority_) {
        // Host migration: the longest-connected remaining player owns the creature world from now on. The announcement
        // follows PlayerLeave on the same reliable channel, so every client sees the old owner go before the new one is
        // named.
        coopAuthority_ = kNoPlayer;
        if (!players_.empty()) {
            assignCoopAuthority();
            ++stats_.coopMigrations;
        } else
            broadcast(encode(CoopAuthority{}), Channel::Reliable);
    }
    if (players_.empty() && phase_ != MatchPhase::Lobby && options_.keepRunning) {
        log("last player left, the match keeps running");
    } else if (players_.empty() && phase_ != MatchPhase::Lobby) {
        log("last player left, back to lobby");
        setPhase(MatchPhase::Lobby);
    } else {
        checkLastStanding(); // the leaver may have been the last opponent
    }
}

void MatchServer::setPhase(MatchPhase p, bool byHost, EndReason reason) {
    phase_ = p;
    phaseStartMs_ = now_;
    countdownActive_ = false;
    startPending_ = false;
    readyStart_ = false;
    PhaseChange pc;
    pc.phase = p;
    pc.serverTimeMs = serverTimeMs();
    pc.byHost = byHost;
    pc.endReason = p == MatchPhase::Results ? static_cast<uint8_t>(reason) : 0;
    broadcast(encode(pc), Channel::Reliable);
    log(std::string("phase -> ") + phaseName(p));
    if (p == MatchPhase::Lobby && currentSave_.data) {
        // A save supplies the level for just this match. Restore the configured starting level for a fresh game.
        currentSave_ = {};
        options_.config.level = std::move(levelBeforeSave_);
        broadcast(encode(MatchConfigMsg{options_.config}), Channel::Reliable);
    }
    if (p == MatchPhase::Lobby)
        for (auto& kv : players_)
            if (kv.second.ready) {
                kv.second.ready = false;
                Ready r;
                r.player = kv.first;
                r.ready = false;
                broadcast(encode(r), Channel::Reliable);
            }
}

void MatchServer::resetMatch() {
    coopRoute_.clear();
    coopRouteComplete_ = true;
    teamKills_[0] = teamKills_[1] = 0;
    for (int32_t& t : teamScore_)
        t = 0;
    resetObjectives();
    livesArmed_ = false;
    const ModeDef* mode = activeMode();
    const uint8_t lives = mode && mode->lives > 0 ? mode->lives : kLivesUnlimited;
    for (auto& kv : players_) {
        ServerPlayer& p = kv.second;
        p.lives = lives;
        p.eliminated = false;
        p.kills = p.deaths = 0;
        p.score = 0;
        p.objectives = 0;
        p.carriedFlag = -1;
        p.alive = false;
        p.loaded = false;
        p.health = 0;
        p.hasState = false;
        p.hasHit = false;
        p.respawnAtMs = 0;
        p.nextCoopSyncMs = 0;
        scoreFor(p);
    }
}

bool MatchServer::startMatchEvenEmpty(uint64_t nowMs) {
    now_ = nowMs;
    if (phase_ != MatchPhase::Lobby)
        return false;
    if (players_.empty()) {
        emptyStart_ = true;
        log("starting the match with nobody connected");
    }
    return startMatch(nowMs);
}

bool MatchServer::startMatch(uint64_t nowMs) {
    now_ = nowMs;
    if (phase_ != MatchPhase::Lobby || (players_.empty() && !emptyStart_))
        return false;
    if (options_.startCountdownMs > 0) {
        if (!startPending_) {
            startPending_ = true;
            readyStart_ = false;
            startPendingAtMs_ = now_;
            log("start countdown " + std::to_string(options_.startCountdownMs) + " ms");
            lastStatusMs_ = 0; // tell the clients now
        }
        return true;
    }
    beginLoading();
    return true;
}

CountdownKind MatchServer::countdown(uint32_t& remainingMs) const {
    remainingMs = 0;
    const auto left = [&](uint64_t startedAt, uint32_t total) {
        const uint64_t el = now_ >= startedAt ? now_ - startedAt : 0;
        return static_cast<uint32_t>(el >= total ? 0 : total - el);
    };
    if (phase_ == MatchPhase::Lobby && startPending_) {
        remainingMs = left(startPendingAtMs_, options_.startCountdownMs);
        return CountdownKind::MatchStart;
    }
    if (phase_ == MatchPhase::Lobby && countdownActive_) {
        remainingMs = left(lobbyCountdownStartMs_, options_.lobbyCountdownMs);
        return CountdownKind::MatchStart;
    }
    if (phase_ == MatchPhase::Results) {
        remainingMs = left(phaseStartMs_, options_.resultsDurationMs);
        return CountdownKind::NextMatch;
    }
    return CountdownKind::None;
}

PlayerId MatchServer::hostPlayer() const {
    const ServerPlayer* best = nullptr;
    for (const auto& kv : players_)
        if (!best || kv.second.joinSeq < best->joinSeq)
            best = &kv.second;
    return best ? best->id : kNoPlayer;
}

void MatchServer::sendStatus() {
    Status st;
    st.token = serverTimeMs();
    uint32_t ms = 0;
    st.countdown = countdown(ms);
    st.countdownMs = ms;
    st.host = options_.hostKick ? hostPlayer() : kNoPlayer;
    for (const auto& kv : players_)
        if (st.pings.size() < kMaxStatusPlayers)
            st.pings.push_back({kv.first, kv.second.pingMs, kv.second.character});
    broadcast(encode(st), Channel::Unreliable);
    Vitals v;
    for (const auto& kv : players_)
        if (kv.second.hasVitals && v.entries.size() < kMaxStatusPlayers)
            v.entries.push_back(kv.second.vitals);
    if (!v.entries.empty())
        broadcast(encode(v), Channel::Unreliable);
}

void MatchServer::onVitals(ServerPlayer& p, const std::vector<uint8_t>& data) {
    Vitals v;
    if (!decode(data, v) || v.entries.size() != 1)
        return;
    const PlayerVitals old = p.vitals;
    p.vitals = v.entries[0];
    p.vitals.player = p.id;
    p.hasVitals = true;
    if (old.hp != p.vitals.hp || old.maxHp != p.vitals.maxHp || old.dragonHp != p.vitals.dragonHp)
        lastStatusMs_ = 0; // a change reaches everybody at the next tick
}

void MatchServer::onStatusEcho(ServerPlayer& p, const std::vector<uint8_t>& data) {
    StatusEcho e;
    if (!decode(data, e))
        return;
    const uint32_t rtt = serverTimeMs() - e.token; // wraps like the clock
    if (rtt > 20000)
        return; // a stale echo
    p.pingMs = p.pingMs == kPingUnknown
                   ? static_cast<uint16_t>(rtt)
                   : static_cast<uint16_t>(p.pingMs + (static_cast<int>(rtt) - static_cast<int>(p.pingMs)) / 3);
}

bool MatchServer::kick(PlayerId target) {
    auto it = players_.find(target);
    if (it == players_.end())
        return false;
    const PeerId peer = it->second.peer;
    auto pit = peers_.find(peer);
    if (pit == peers_.end())
        return false;
    log("player " + std::to_string(target) + " '" + it->second.name + "' kicked by the host");
    Reject r;
    r.reason = RejectReason::Kicked;
    r.message = "Kicked by the host";
    sendTo(peer, encode(r), Channel::Reliable);
    removePlayer(peer);
    pit->second.closeAtMs = now_ + options_.rejectLingerMs; // the Reject has time to arrive, then the peer goes
    return true;
}

void MatchServer::onSetCharacter(ServerPlayer& p, const std::vector<uint8_t>& data) {
    SetCharacter c;
    if (!decode(data, c) || phase_ != MatchPhase::Lobby || !allowLobbyMessage(p))
        return;
    if (c.character != p.character)
        p.characterWarned = false;
    p.character = c.character;
    enforceCharacter(p);
    lastStatusMs_ = 0; // everybody sees it at the next tick
}

bool MatchServer::characterAllowed(uint16_t character) const {
    const auto& list = options_.config.allowedCharacters;
    return character == 0 || list.empty() || std::find(list.begin(), list.end(), character) != list.end();
}

void MatchServer::tellPlayer(const ServerPlayer& p, const std::string& text) {
    Chat c;
    c.player = 0; // a system line, to this player only
    c.text = text.substr(0, kMaxChatLength);
    sendTo(p.peer, encode(c), Channel::Reliable);
}

// A character the server does not allow becomes Rynn for everybody (the lobby pick and the relayed PlayerState); the
// player is told once per pick.
void MatchServer::enforceCharacter(ServerPlayer& p) {
    if (characterAllowed(p.character))
        return;
    p.character = 0;
    if (!p.characterWarned) {
        p.characterWarned = true;
        tellPlayer(p, "That character is not allowed on this server: you play as Rynn");
        log("player " + std::to_string(p.id) + " picked a character the server does not allow: Rynn instead");
    }
}

void MatchServer::onKick(ServerPlayer& p, const std::vector<uint8_t>& data) {
    Kick k;
    if (!decode(data, k) || !options_.hostKick || p.id != hostPlayer() || k.player == p.id)
        return;
    kick(k.player);
}

void MatchServer::beginLoading() {
    startPending_ = false;
    const bool empty = emptyStart_ || options_.keepRunning;
    emptyStart_ = false;
    if (phase_ != MatchPhase::Lobby || (players_.empty() && !empty))
        return;
    if (beforeLoading)
        beforeLoading();
    fixTeams();
    resetMatch();
    outcome_ = MatchOutcome{};
    if (options_.config.mode == MatchMode::Coop && hasLaunchSave()) {
        // The match starts from the save: its level is the match's level, the world owner gets the save.
        currentSave_ = launchSave_;
        levelBeforeSave_ = options_.config.level;
        options_.config.level = currentSave_.level;
        launchSaveTo_ = kNoPlayer;
        launchSaveSent_ = 0;
    }
    MatchConfigMsg c;
    c.config = options_.config;
    broadcast(encode(c), Channel::Reliable);
    setPhase(MatchPhase::Loading);
}

bool MatchServer::setConfig(const MatchConfigData& config) {
    return setLobbyConfig(config, teamCount());
}

bool MatchServer::setLobbyConfig(const MatchConfigData& config, uint8_t oldTeams) {
    if (phase_ != MatchPhase::Lobby || !configValid(config) || config.maxPlayers < players_.size())
        return false;
    options_.config = config;
    options_.config.serverSaves = options_.serverSaves; // the server's own setting, never the host's say
    MatchConfigMsg c;
    c.config = options_.config;
    broadcast(encode(c), Channel::Reliable);
    if (teamCount() != oldTeams)
        fixTeams(true);
    if (config.mode != MatchMode::Coop && coopAuthority_ != kNoPlayer) {
        coopAuthority_ = kNoPlayer;
        broadcast(encode(CoopAuthority{}), Channel::Reliable);
    }
    if (config.mode == MatchMode::Coop && coopAuthority_ == kNoPlayer)
        assignCoopAuthority();
    return true;
}

void MatchServer::beginPlaying() {
    setPhase(MatchPhase::Playing);
    lastSnapshotMs_ = now_;
    lastObjectiveMs_ = now_;
    resetPickups();
    for (auto& kv : players_) {
        kv.second.lastSpawn = -1;
        kv.second.hasSpawnPos = false;
    }
    for (auto& kv : players_)
        spawnPlayer(kv.second);
    livesArmed_ = sidesLeft() >= 2;
}

void MatchServer::endMatch(uint64_t nowMs) {
    now_ = nowMs;
    if (phase_ == MatchPhase::Playing || phase_ == MatchPhase::Loading)
        endMatchWith(EndReason::Ended);
}

void MatchServer::endMatchWith(EndReason reason) {
    outcome_ = decideOutcome(scoreboard(), options_.config.mode, teamScore_, reason, teamCount());
    setPhase(MatchPhase::Results, false, reason);
    if (outcome_.tie)
        log("match over: tie");
    else if (outcome_.winner != kNoPlayer)
        log("match over: player " + std::to_string(outcome_.winner) + " wins");
    else
        log("match over: team " + std::to_string(outcome_.winningTeam) + " wins");
    updateVote(true);
}

std::vector<ScoreRow> MatchServer::scoreboard() const {
    return buildScoreboard(players_);
}

uint16_t MatchServer::hitLimit(const ServerPlayer& attacker, uint8_t weapon) const {
    uint16_t limit = options_.maxDamagePerHit;
    if (weapon == kHitProjectile && options_.maxProjectileDamage > 0)
        limit = std::min(limit, options_.maxProjectileDamage);
    if (!attacker.hasState)
        return limit;
    const uint32_t record = weapon == kHitMeleeRight ? attacker.state.weaponRight : attacker.state.weaponLeft;
    if (record == 0) {
        if (weapon != kHitProjectile && options_.unarmedMaxDamage > 0)
            limit = std::min(limit, options_.unarmedMaxDamage);
        return limit;
    }
    const auto it = options_.weaponMaxDamage.find(record);
    return it == options_.weaponMaxDamage.end() ? limit : std::min(limit, it->second);
}

void MatchServer::spawnPlayer(ServerPlayer& p) {
    p.health = options_.config.startHealth;
    p.alive = true;
    p.respawnAtMs = 0;
    p.acceptAnyState = true;
    p.hasState = false; // the corpse's last pose must not be replicated as the new life's first one
    p.powerUntilMs = {};
    const ModeDef* mode = activeMode();
    p.protectedUntilMs =
        now_ + (mode && mode->spawnProtectionSec >= 0 ? static_cast<uint64_t>(mode->spawnProtectionSec) * 1000u
                                                      : static_cast<uint64_t>(options_.respawnProtectionMs));
    Respawn r;
    r.player = p.id;
    const int arenaSpawn = chooseSpawn(p);
    if (arenaSpawn >= 0) {
        r.spawnIndex = static_cast<uint8_t>(arenaSpawn);
        p.lastSpawn = arenaSpawn;
        p.spawnPos[0] = options_.arena.spawns[static_cast<size_t>(arenaSpawn)].pos[0];
        p.spawnPos[1] = options_.arena.spawns[static_cast<size_t>(arenaSpawn)].pos[2];
        p.hasSpawnPos = true;
        p.spawnedAtMs = now_;
        p.spawnPending = true;
    } else {
        r.spawnIndex = spawnCounter_++;
    }
    r.health = static_cast<uint16_t>(p.health);
    broadcast(encode(r), Channel::Reliable);
}

void MatchServer::scoreFor(const ServerPlayer& p) {
    broadcast(encode(makeScore(p)), Channel::Reliable);
}

constexpr uint64_t kSpawnTrustMs = 8000; // arena: how long a fresh spawn point stands in for the player's position
constexpr float kSpawnArrivalRadius = 3000.0f; // a state this close to the spawn point is the player arriving there
constexpr uint32_t kResyncStreak = 12;         // agreeing speed-rejected states before the server believes a teleport

void MatchServer::onPlayerState(ServerPlayer& p, const std::vector<uint8_t>& data) {
    if (phase_ != MatchPhase::Playing) // a dead player keeps publishing: its death animation is shown to the others
        return;
    PlayerState s;
    if (!decode(data, s))
        return;
    if (options_.arena.ootfRules == OotfArenaRules::Air && !s.mounted)
        return;
    if (s.mounted && (options_.arena.ootfRules == OotfArenaRules::Ground ||
                      (options_.arena.ootfRules == OotfArenaRules::MasterOfTheDragon && p.id != dragonOwner_)))
        return;
    if (p.hasState && !sequenceNewer(s.sequence, p.state.sequence))
        return;                         // stale or duplicate
    constexpr float kMaxCoord = 4.0e6f; // Ravenshold lies at x = 1.3e6
    for (float v : s.pos)
        if (std::fabs(v) > kMaxCoord) {
            ++stats_.statesRejected;
            return;
        }
    // The spawn point stands in for a stale position right after a (re)spawn: a state that arrives there is the game
    // having moved the player (her last published position is the old life's or the level start's). A level takes
    // longer than any fixed window to load, so this holds until she has arrived once.
    bool arrivedAtSpawn = false;
    if (p.hasSpawnPos && p.spawnPending) {
        const float sx = s.pos[0] - p.spawnPos[0], sz = s.pos[2] - p.spawnPos[1];
        arrivedAtSpawn = sx * sx + sz * sz < kSpawnArrivalRadius * kSpawnArrivalRadius;
        if (arrivedAtSpawn)
            p.spawnPending = false;
    }
    // A level change (levelHash differs) moves the player to another coordinate space: not a speed violation.
    const bool levelChanged = p.hasState && s.levelHash != p.state.levelHash;
    if (p.hasState && !p.acceptAnyState && !levelChanged && options_.maxSpeed > 0.0f) {
        const float dx = s.pos[0] - p.state.pos[0];
        const float dy = s.pos[1] - p.state.pos[1];
        const float dz = s.pos[2] - p.state.pos[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float dt = std::max<float>(static_cast<float>(now_ - p.stateAtMs), 20.0f) / 1000.0f;
        if (dist / dt > options_.maxSpeed && !arrivedAtSpawn) {
            // Several rejected states that follow each other at a believable speed are a teleport (a respawn the
            // server was not told about, a level change on the client): resync instead of rejecting for ever.
            const float rx = s.pos[0] - p.lastRejectPos[0], ry = s.pos[1] - p.lastRejectPos[1],
                        rz = s.pos[2] - p.lastRejectPos[2];
            const bool consistent =
                p.rejectStreak > 0 && std::sqrt(rx * rx + ry * ry + rz * rz) / dt <= options_.maxSpeed;
            p.rejectStreak = consistent ? p.rejectStreak + 1 : 1;
            std::memcpy(p.lastRejectPos, s.pos, sizeof p.lastRejectPos);
            ++stats_.statesRejected;
            if (p.rejectStreak < kResyncStreak)
                return;
            if (allowPlayerLog(p))
                log("player " + std::to_string(p.id) + " resynced to " + std::to_string(static_cast<int>(s.pos[0])) +
                    " " + std::to_string(static_cast<int>(s.pos[2])) + " after " + std::to_string(p.rejectStreak) +
                    " rejected states (stale last position)");
        }
        p.rejectStreak = 0;
    }
    s.player = p.id;
    if (!s.mounted)
        s.breath = 0; // only a rider's dragon breathes
    if (!characterAllowed(s.character)) {
        if (s.character != p.character)
            p.characterWarned = false;
        p.character = s.character;
        enforceCharacter(p);
        s.character = 0; // relayed as Rynn
    }
    p.state = s;
    p.stateAtMs = now_;
    p.hasState = true;
    p.acceptAnyState = false;
    if (p.id == dragonOwner_ && s.mounted)
        dragonPosition_ = {s.pos[0], s.pos[1], s.pos[2]};
}

namespace {
constexpr uint64_t kLoggedHitRejections = 50; // the first rejections are logged with their reason
} // namespace

bool MatchServer::invulnerable(const ServerPlayer& p) const {
    return now_ < p.protectedUntilMs || now_ < p.powerUntilMs[kPowerInvulnerability];
}

// The server does not trust a client's hit claim: every rule below has to hold (checked in order, the first failure is
// the reason).
const char* MatchServer::hitRejection(const ServerPlayer& attacker, const Hit& h, float* distance, float* range) const {
    *distance = 0.0f;
    *range = 0.0f;
    auto vit = players_.find(h.victim);
    const bool separateDragon = dragonOwner_ && h.victim == dragonOwner_;
    if (options_.config.mode == MatchMode::Coop)
        return "co-op: players cannot hurt each other";
    if (phase_ != MatchPhase::Playing)
        return "match not playing";
    if (!attacker.alive)
        return "attacker dead";
    if (vit == players_.end() || vit->second.id == attacker.id)
        return "no such victim";
    const ServerPlayer& v = vit->second;
    if (!v.alive)
        return "victim dead";
    if (h.dragon && !separateDragon && (!v.hasState || !v.state.mounted))
        return "victim has no dragon";
    if (h.damage < 1 || h.weapon > kHitProjectile)
        return "bad damage or weapon";
    if (h.damage > hitLimit(attacker, h.weapon))
        return "damage above the weapon's limit";
    const ModeDef* mode = activeMode();
    if (mode && !mode->weapons.empty() && attacker.hasState) {
        // The mode allows only some weapons: a hit with another one does nothing (bare hands always count).
        const uint32_t held = h.weapon == kHitMeleeRight ? attacker.state.weaponRight : attacker.state.weaponLeft;
        if (held != 0 && std::find(mode->weapons.begin(), mode->weapons.end(), held) == mode->weapons.end())
            return "weapon not allowed in this mode";
    }
    if (invulnerable(v))
        return "victim protected after its respawn";
    if (options_.config.mode == MatchMode::TeamDeathmatch && v.team == attacker.team &&
        !(mode ? mode->friendlyFire : options_.config.friendlyFire))
        return "friendly fire";
    if (attacker.hasHit && now_ - attacker.lastHitAtMs < options_.minHitIntervalMs)
        return "attacker too fast";
    *range = h.weapon == kHitProjectile ? options_.maxHitRangeRanged : options_.maxHitRange;
    if (*range > 0.0f) { // 0 = no range check
        if (!attacker.hasState || !v.hasState)
            return "no position yet";
        // A rider's separate dragon (the OotF arena dragon) is hit where the dragon is, not where its owner is.
        const float* target = separateDragon && h.dragon && dragonPosition_ ? dragonPosition_->data() : v.state.pos;
        const float dx = attacker.state.pos[0] - target[0];
        const float dy = attacker.state.pos[1] - target[1];
        const float dz = attacker.state.pos[2] - target[2];
        *distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (*distance > *range)
            return "out of range";
    }
    return nullptr;
}

void MatchServer::onHit(ServerPlayer& attacker, const std::vector<uint8_t>& data) {
    Hit h;
    if (!decode(data, h))
        return;
    float dist = 0.0f, range = 0.0f;
    if (const char* why = hitRejection(attacker, h, &dist, &range)) {
        ++stats_.hitsRejected;
        const std::string reason = why;
        if (!allowPlayerLog(attacker))
            return;                   // a client sending claims in a loop must not fill the log
        if (reason == "out of range") // logged with the numbers: the range limits are tuned from these
            log("hit rejected: " + reason + " (" + std::to_string(static_cast<int>(dist)) + " > " +
                std::to_string(static_cast<int>(range)) + ")");
        else if (stats_.hitsRejected <= kLoggedHitRejections)
            log("hit rejected: " + reason);
        return;
    }
    ++stats_.hitsAccepted;
    attacker.lastHitAtMs = now_;
    attacker.hasHit = true;
    const uint16_t applied = static_cast<uint16_t>(
        std::clamp<long>(std::lround(static_cast<double>(h.damage) * options_.damageScale), 1L, 65535L));
    applyArenaDamage(players_.find(h.victim)->second, &attacker, h.weapon, applied, h.dragon);
}

void MatchServer::applyArenaDamage(ServerPlayer& v, ServerPlayer* attacker, uint8_t weapon, uint16_t applied,
                                   bool dragon) {
    if (!v.alive || invulnerable(v))
        return;
    const bool separateDragon = dragonOwner_ && v.id == dragonOwner_;
    int32_t& health = separateDragon && dragon ? dragonHealth_ : v.health;
    health = std::max<int32_t>(0, health - applied);

    Hit out;
    out.attacker = attacker ? attacker->id : kNoPlayer;
    out.victim = v.id;
    out.weapon = weapon;
    out.damage = applied;
    const uint32_t dragonMax = options_.arena.ootfDragon.health;
    out.healthAfter = static_cast<uint16_t>(
        separateDragon && dragon && dragonMax ? (health * 100u + dragonMax - 1) / dragonMax : health);
    out.dragon = separateDragon ? dragon : v.hasState && v.state.mounted;
    broadcast(encode(out), Channel::Reliable);

    if (health > 0)
        return;
    v.health = 0;
    v.alive = false;
    ++v.deaths;
    const ModeDef* mode = activeMode();
    if (attacker) {
        // Points: a kill is worth the mode's score_kill, a death its score_death; a team kill (friendly fire on) earns
        // nothing. Without a custom mode that is one point per kill.
        const bool teamKill = options_.config.mode == MatchMode::TeamDeathmatch && v.team == attacker->team;
        if (!teamKill || mode) {
            ++attacker->kills;
            if (attacker->team < 2)
                ++teamKills_[attacker->team];
        }
        if (!teamKill)
            award(*attacker, mode ? mode->scoreKill : 1);
        else if (mode && mode->scoreTeamKill)
            award(*attacker, mode->scoreTeamKill);
    }
    award(v, mode ? mode->scoreDeath : 0);
    if (v.carriedFlag >= 0 && static_cast<size_t>(v.carriedFlag) < flagCarrier_.size()) {
        flagCarrier_[static_cast<size_t>(v.carriedFlag)] = kNoPlayer; // dropped: the flag is back home
        announce(v.name + " lost the flag");
    }
    v.carriedFlag = -1;
    v.respawnAtMs = now_ + options_.config.respawnDelayMs;
    if (v.respawnAtMs == 0)
        v.respawnAtMs = 1;
    if (v.lives != kLivesUnlimited) {
        v.lives = v.lives > 0 ? static_cast<uint8_t>(v.lives - 1) : 0;
        if (v.lives == 0) { // out of lives: no respawn, the player watches until the match ends
            v.eliminated = true;
            v.respawnAtMs = 0;
            announce(v.name + " is out of lives");
            log("player " + std::to_string(v.id) + " eliminated (out of lives)");
        } else {
            log("player " + std::to_string(v.id) + " has " + std::to_string(v.lives) +
                (v.lives == 1 ? " life left" : " lives left"));
        }
    }
    Death d;
    d.victim = v.id;
    d.killer = out.attacker;
    d.weapon = weapon;
    broadcast(encode(d), Channel::Reliable);
    if (v.id == dragonOwner_)
        setDragonOwner(out.attacker);
    if (attacker)
        scoreFor(*attacker);
    scoreFor(v);
    log("player " + std::to_string(v.id) + " killed by " + std::to_string(out.attacker));
    checkMatchEnd();
}

size_t MatchServer::sidesLeft() const {
    const bool teams = options_.config.mode == MatchMode::TeamDeathmatch;
    bool team[kMaxTeams] = {false, false, false, false};
    size_t n = 0;
    for (const auto& kv : players_) {
        const ServerPlayer& p = kv.second;
        if (p.eliminated)
            continue;
        if (!teams)
            ++n;
        else if (p.team < kMaxTeams && !team[p.team]) {
            team[p.team] = true;
            ++n;
        }
    }
    return n;
}

void MatchServer::checkLastStanding() {
    const ModeDef* mode = activeMode();
    if (!mode || mode->lives == 0 || phase_ != MatchPhase::Playing || !livesArmed_ || players_.empty())
        return;
    if (sidesLeft() <= 1) {
        log("last one standing");
        endMatchWith(EndReason::LastStanding);
    }
}

void MatchServer::checkMatchEnd() {
    checkLastStanding();
    const uint16_t limit = options_.config.fragLimit;
    if (limit == 0 || phase_ != MatchPhase::Playing || options_.config.mode == MatchMode::Coop)
        return;
    bool reached = false;
    if (options_.config.mode == MatchMode::TeamDeathmatch) {
        for (size_t t = 0; t < std::max<size_t>(teamCount(), 2); ++t)
            reached = reached || teamScore_[t] >= limit;
    } else {
        for (const auto& kv : players_)
            if (kv.second.score >= limit)
                reached = true;
    }
    if (reached) {
        log("frag limit reached");
        endMatchWith(EndReason::FragLimit);
    }
}

void MatchServer::returnToLobby(bool byHost) {
    for (auto& kv : players_)
        kv.second.alive = false;
    setPhase(MatchPhase::Lobby, byHost);
}

// "Next map": the arena after the current one in options_.rotation that the match's mode fits (wrapping around).
// False when there is none other than the current one (the caller then replays the same map).
bool MatchServer::advanceMap() {
    if (options_.rotation.empty() || options_.config.mode == MatchMode::Coop)
        return false;
    size_t cur = options_.rotation.size();
    for (size_t i = 0; i < options_.rotation.size(); ++i)
        if (options_.rotation[i].name == options_.config.level || options_.rotation[i].id == options_.config.level)
            cur = i;
    const ModeDef* mode = activeMode();
    for (size_t step = 1; step <= options_.rotation.size(); ++step) {
        const size_t i = (cur == options_.rotation.size() ? step - 1 : (cur + step) % options_.rotation.size());
        const ArenaDef& a = options_.rotation[i];
        if (i == cur)
            break;
        if (!matchFitsArena(options_.config, mode, a))
            continue;
        return applyArena(a);
    }
    return false;
}

// Makes `a` the match's map (lobby only, like setConfig).
bool MatchServer::applyArena(const ArenaDef& a) {
    const ModeDef* mode = activeMode();
    MatchConfigData c = options_.config;
    c.level = a.name;
    c.startHealth = a.startHealth;
    if (mode && mode->startHealth)
        c.startHealth = mode->startHealth;
    const uint8_t slots = options_.playerLimit ? options_.playerLimit : options_.config.maxPlayers;
    c.maxPlayers = std::max<uint8_t>(static_cast<uint8_t>(players_.size()), std::min(slots, a.maxPlayers));
    if (!setConfig(c))
        return false;
    options_.hasArena = true;
    options_.arena = a;
    log("next map: " + a.name);
    return true;
}

// The vote opens with the results: up to kMaxVoteCandidates maps of the rotation that follow the current one and fit
// the mode; with fewer than that the current map fills the list, so there are two or three choices (none when the
// rotation offers no other map, in co-op or without a rotation).
void MatchServer::collectCandidates() {
    voteCands_.clear();
    if (options_.rotation.empty() || options_.config.mode == MatchMode::Coop)
        return;
    const size_t n = options_.rotation.size();
    size_t cur = n;
    for (size_t i = 0; i < n; ++i)
        if (options_.rotation[i].name == options_.config.level || options_.rotation[i].id == options_.config.level)
            cur = i;
    const ModeDef* mode = activeMode();
    for (size_t step = 1; step <= n && voteCands_.size() < kMaxVoteCandidates; ++step) {
        const size_t i = (cur == n ? step - 1 : (cur + step) % n);
        if (i == cur)
            break;
        const ArenaDef& a = options_.rotation[i];
        if (matchFitsArena(options_.config, mode, a))
            voteCands_.push_back(a);
    }
    if (cur != n && !voteCands_.empty() && voteCands_.size() < kMaxVoteCandidates)
        voteCands_.push_back(options_.rotation[cur]);
    if (voteCands_.size() < 2)
        voteCands_.clear();
}

void MatchServer::updateVote(bool newMatch) {
    // A live rotation edit can remove or reorder the cards. Votes follow the map, never the old card index.
    const auto previous = std::move(voteCands_);
    collectCandidates();
    if (newMatch) {
        votes_.clear();
        if (voteCands_.empty())
            return;
    } else if (std::equal(previous.begin(), previous.end(), voteCands_.begin(), voteCands_.end(),
                          [](const ArenaDef& a, const ArenaDef& b) { return a.name == b.name; })) {
        return;
    } else {
        for (auto it = votes_.begin(); it != votes_.end();) {
            const std::string& name = previous[it->second].name;
            const auto found =
                std::find_if(voteCands_.begin(), voteCands_.end(), [&](const ArenaDef& a) { return a.name == name; });
            if (found == voteCands_.end()) {
                it = votes_.erase(it);
            } else {
                it->second = static_cast<uint8_t>(found - voteCands_.begin());
                ++it;
            }
        }
    }
    sendVoteState();
}

int MatchServer::voteTally(size_t candidate) const {
    int n = 0;
    for (const auto& kv : votes_)
        if (kv.second == candidate)
            ++n;
    return n;
}

// The leading candidate (ties: the lowest index), -1 without votes.
int MatchServer::voteLeader() const {
    int best = -1, bestN = 0;
    for (size_t i = 0; i < voteCands_.size(); ++i) {
        const int n = voteTally(i);
        if (n > bestN) {
            bestN = n;
            best = static_cast<int>(i);
        }
    }
    return best;
}

void MatchServer::sendVoteState(uint8_t winner) {
    MapVoteState s;
    for (size_t i = 0; i < voteCands_.size(); ++i) {
        s.candidates.push_back(voteCands_[i].name);
        s.tally.push_back(static_cast<uint8_t>(std::min(voteTally(i), 255)));
    }
    s.winner = winner;
    broadcast(encode(s), Channel::Reliable);
}

void MatchServer::onMapVote(ServerPlayer& p, const std::vector<uint8_t>& data) {
    MapVote v;
    if (!decode(data, v) || phase_ != MatchPhase::Results || voteCands_.empty() || !allowLobbyMessage(p))
        return; // every vote is rebroadcast reliably: budgeted like chat
    if (v.choice == kNoVote)
        votes_.erase(p.id);
    else if (v.choice < voteCands_.size())
        votes_[p.id] = v.choice;
    else
        return;
    log("vote: player " + std::to_string(p.id) +
        (v.choice == kNoVote ? std::string(" withdrew") : " voted " + voteCands_[v.choice].name));
    sendVoteState();
}

// Results over: back to the lobby, on the map the vote chose (when anybody voted).
bool MatchServer::leaveResults(bool byHost) {
    const int w = voteLeader();
    if (w >= 0)
        sendVoteState(static_cast<uint8_t>(w));
    returnToLobby(byHost);
    bool applied = false;
    if (w >= 0) {
        const ArenaDef a = voteCands_[static_cast<size_t>(w)];
        applied = applyArena(a);
        log("vote result: " + a.name);
    }
    voteCands_.clear();
    votes_.clear();
    return applied;
}

// The results screen's buttons. Only the host (the longest connected player) decides; Leave is a disconnect, which
// needs no message.
void MatchServer::onResultsAction(ServerPlayer& p, const std::vector<uint8_t>& data) {
    ResultsAction a;
    if (!options_.hostKick || !decode(data, a) || phase_ != MatchPhase::Results || p.id != hostPlayer())
        return;
    switch (a.choice) {
        case ResultsChoice::BackToLobby:
            log("results: back to the lobby (host)");
            leaveResults(true);
            break;
        case ResultsChoice::NextMap:
        case ResultsChoice::Rematch:
            log(a.choice == ResultsChoice::NextMap ? "results: next map (host)" : "results: rematch (host)");
            if (a.choice == ResultsChoice::NextMap) {
                if (!leaveResults(true))
                    advanceMap();
            } else
                returnToLobby(true);
            startMatch(now_);
            break;
    }
}

void MatchServer::resetObjectives() {
    const size_t n = options_.hasArena ? options_.arena.markers.size() : 0;
    flagCarrier_.assign(n, kNoPlayer);
    zones_.assign(n, ZoneState{});
    lastObjectiveMs_ = now_;
}

// Capture and hold objectives of the active custom mode, on the arena's markers (docs/reference/netcode.md "Custom game
// modes"). Capture: touching a flag marker that is not your team's takes it, bringing it to one of your team's base
// markers scores `points + score_objective`; dying or leaving returns the flag. Hold: the only team (the only player in
// a free for all) inside a zone for `seconds` scores the same; a contested or empty zone starts over.
void MatchServer::tickObjectives() {
    const ModeDef* mode = activeMode();
    if (!mode || mode->objectives.empty() || !options_.hasArena || phase_ != MatchPhase::Playing)
        return;
    const std::vector<ArenaMarker>& markers = options_.arena.markers;
    if (flagCarrier_.size() != markers.size())
        resetObjectives();
    const uint64_t dt = now_ >= lastObjectiveMs_ ? now_ - lastObjectiveMs_ : 0;
    lastObjectiveMs_ = now_;
    const auto inside = [](const ServerPlayer& p, const ArenaMarker& m, float radius) {
        if (!p.alive || !p.hasState)
            return false;
        const float dx = p.state.pos[0] - m.pos[0], dz = p.state.pos[2] - m.pos[2];
        return dx * dx + dz * dz <= radius * radius;
    };
    const ModeObjective* capture = nullptr;
    for (const ModeObjective& o : mode->objectives)
        if (o.kind == ModeObjective::Kind::Capture && !capture)
            capture = &o;
    if (capture) {
        for (auto& kv : players_) {
            ServerPlayer& p = kv.second;
            if (p.carriedFlag < 0) {
                for (size_t i = 0; i < markers.size(); ++i) {
                    const ArenaMarker& m = markers[i];
                    if (m.kind != ArenaMarker::Kind::Flag || flagCarrier_[i] != kNoPlayer)
                        continue;
                    if (m.team != 0 && p.team != kNoTeam && m.team == p.team + 1)
                        continue; // a team does not take its own flag
                    if (!inside(p, m, capture->radius > 0 ? capture->radius : m.radius))
                        continue;
                    flagCarrier_[i] = p.id;
                    p.carriedFlag = static_cast<int>(i);
                    announce(p.name + " took the flag");
                    break;
                }
            } else {
                const size_t f = static_cast<size_t>(p.carriedFlag);
                for (size_t i = 0; i < markers.size(); ++i) {
                    const ArenaMarker& m = markers[i];
                    if (m.kind != ArenaMarker::Kind::Base)
                        continue;
                    if (m.team != 0 && p.team != kNoTeam && m.team != p.team + 1)
                        continue; // another team's base
                    if (!inside(p, m, capture->radius > 0 ? capture->radius : m.radius))
                        continue;
                    const int32_t pts = static_cast<int32_t>(capture->points) + mode->scoreObjective;
                    award(p, pts);
                    ++p.objectives;
                    if (f < flagCarrier_.size())
                        flagCarrier_[f] = kNoPlayer;
                    p.carriedFlag = -1;
                    announce(p.name + " captured the flag (+" + std::to_string(pts) + ")");
                    scoreFor(p);
                    checkMatchEnd();
                    break;
                }
            }
            if (phase_ != MatchPhase::Playing)
                return;
        }
    }
    for (const ModeObjective& o : mode->objectives) {
        if (o.kind != ModeObjective::Kind::Hold)
            continue;
        for (size_t i = 0; i < markers.size(); ++i) {
            const ArenaMarker& m = markers[i];
            if (m.kind != ArenaMarker::Kind::Zone)
                continue;
            int holder = -1;
            bool contested = false;
            ServerPlayer* who = nullptr;
            for (auto& kv : players_) {
                ServerPlayer& p = kv.second;
                if (!inside(p, m, o.radius > 0 ? o.radius : m.radius))
                    continue;
                const int key = p.team != kNoTeam ? p.team : 100 + p.id;
                if (holder >= 0 && holder != key)
                    contested = true;
                holder = key;
                who = &p;
            }
            ZoneState& z = zones_[i];
            if (contested || holder < 0 || holder != z.holder) {
                z.holder = contested ? -1 : holder;
                z.heldMs = 0;
                continue;
            }
            z.heldMs += dt;
            if (z.heldMs < uint64_t(o.seconds) * 1000)
                continue;
            z.heldMs = 0;
            const int32_t pts = static_cast<int32_t>(o.points) + mode->scoreObjective;
            award(*who, pts);
            ++who->objectives;
            announce((who->team != kNoTeam ? std::string("Team ") + std::to_string(who->team + 1) : who->name) +
                     " held the zone (+" + std::to_string(pts) + ")");
            scoreFor(*who);
            checkMatchEnd();
            if (phase_ != MatchPhase::Playing)
                return;
        }
    }
}

void MatchServer::onChat(ServerPlayer& p, const std::vector<uint8_t>& data) {
    Chat c;
    if (!decode(data, c))
        return;
    const std::string clean = cleanText(c.text);
    if (clean.empty() || !allowLobbyMessage(p))
        return;
    c.player = p.id;
    c.text = clean;
    broadcast(encode(c), Channel::Reliable);
}

void MatchServer::onReady(ServerPlayer& p, const std::vector<uint8_t>& data) {
    Ready r;
    if (!decode(data, r) || phase_ != MatchPhase::Lobby || !allowLobbyMessage(p))
        return;
    p.ready = r.ready;
    r.player = p.id;
    broadcast(encode(r), Channel::Reliable);
}

void MatchServer::sendExcept(PlayerId except, const std::vector<uint8_t>& bytes, Channel ch) {
    for (const auto& kv : peers_)
        if (kv.second.player != kNoPlayer && kv.second.player != except)
            transport_.send(kv.first, ch, bytes);
}

void MatchServer::assignCoopAuthority() {
    if (options_.config.mode != MatchMode::Coop || coopAuthority_ != kNoPlayer || players_.empty())
        return;
    // The longest-connected player (lowest join sequence; ids are recycled, so the lowest id is not necessarily the
    // oldest). For the first appointment that is the first joiner, after a migration the next one in line.
    coopAuthority_ = players_.begin()->first;
    for (const auto& kv : players_)
        if (kv.second.joinSeq < players_[coopAuthority_].joinSeq)
            coopAuthority_ = kv.first;
    CoopAuthority a;
    a.player = coopAuthority_;
    broadcast(encode(a), Channel::Reliable);
    log("co-op authority: player " + std::to_string(coopAuthority_));
}

// v6 relay rules (Coop mode, phase Playing): creature streams and authority events only from the authority; claims,
// death notices and catch-up requests only from the others and only to the authority; object events from anyone to
// everyone else. The server stamps the sender and never looks at the payload beyond range checks.
void MatchServer::onCoopCreatures(ServerPlayer& p, const std::vector<uint8_t>& data) {
    CoopCreatures c;
    if (options_.config.mode != MatchMode::Coop || phase_ != MatchPhase::Playing || p.id != coopAuthority_ ||
        !decode(data, c) || !allowCoopRelay(p)) {
        ++stats_.coopRejected;
        return;
    }
    ++stats_.coopRelayed;
    sendExcept(p.id, data, Channel::Unreliable);
}

void MatchServer::onCoopEvent(ServerPlayer& p, const std::vector<uint8_t>& data) {
    CoopEvent e;
    if (options_.config.mode != MatchMode::Coop || phase_ != MatchPhase::Playing || !decode(data, e) ||
        !allowCoopRelay(p)) {
        ++stats_.coopRejected;
        return;
    }
    const bool fromAuthority = p.id == coopAuthority_;
    if ((coopFromAuthorityOnly(e.kind) && !fromAuthority) || (coopToAuthorityOnly(e.kind) && fromAuthority) ||
        (e.kind == CoopKind::ObjMsg && e.msgType == kCoopChestSpew && !fromAuthority) ||
        (e.kind == CoopKind::Claim && (e.value < 0 || e.value > 10000)) ||
        (e.kind == CoopKind::Hurt && (e.value < 0 || e.value > 10000))) {
        ++stats_.coopRejected;
        return;
    }
    if (coopToAuthorityOnly(e.kind)) {
        e.player = p.id;
        const auto auth = players_.find(coopAuthority_);
        if (auth == players_.end()) {
            ++stats_.coopRejected;
            return;
        }
        if (e.kind == CoopKind::SyncReq) {
            if (now_ < p.nextCoopSyncMs) {
                ++stats_.coopRejected;
                return;
            }
            p.nextCoopSyncMs = now_ + 1000;
        }
        ++stats_.coopRelayed;
        sendTo(auth->second.peer, encode(e), Channel::Reliable);
        return;
    }
    if (e.kind == CoopKind::Hurt || e.kind == CoopKind::Respawn) {
        // Authority-origin and targeted: player = target (0 = everyone else); a target that is not here drops it.
        const PlayerId target = e.player;
        if (target != kNoPlayer) {
            const auto t = players_.find(target);
            if (t == players_.end() || target == p.id) {
                ++stats_.coopRejected;
                return;
            }
            ++stats_.coopRelayed;
            sendTo(t->second.peer, encode(e), Channel::Reliable);
            return;
        }
        ++stats_.coopRelayed;
        sendExcept(p.id, encode(e), Channel::Reliable);
        return;
    }
    e.player = p.id; // CreatureDied, ObjGone, ObjMsg, ObjState: the sender, to everyone else
    ++stats_.coopRelayed;
    sendExcept(p.id, encode(e), Channel::Reliable);
}

void MatchServer::onLevelChange(ServerPlayer& p, const std::vector<uint8_t>& data) {
    LevelChange lc;
    if (phase_ != MatchPhase::Playing || !decode(data, lc)) {
        ++stats_.coopRejected;
        return;
    }
    // Who may lead: the co-op authority; without one (deathmatch) the lowest player id (the host of a listen server).
    const PlayerId leader = options_.config.mode == MatchMode::Coop ? coopAuthority_ : players_.begin()->first;
    constexpr float kMaxCoord = 4.0e6f; // Ravenshold lies at x = 1.3e6
    for (float v : lc.exit)
        if (std::fabs(v) > kMaxCoord) {
            ++stats_.coopRejected;
            return;
        }
    if (p.id != leader) {
        ++stats_.coopRejected;
        return;
    }
    lc.player = p.id;
    if (options_.config.mode == MatchMode::Coop && coopRouteComplete_) {
        if (coopRoute_.size() < kMaxCoopRoute)
            coopRoute_.push_back(lc);
        else
            coopRouteComplete_ = false;
    }
    for (auto& [id, player] : players_)
        player.nextCoopSyncMs = 0;
    ++stats_.coopRelayed;
    log("player " + std::to_string(p.id) + " changed level (dest hash " + std::to_string(lc.destHash) + ")");
    sendExcept(p.id, encode(lc), Channel::Reliable);
}

bool MatchServer::allReady() const {
    if (players_.empty())
        return false;
    for (const auto& kv : players_)
        if (!kv.second.ready)
            return false;
    return true;
}

ServerInfo MatchServer::info() const {
    ServerInfo i;
    i.serverId = options_.serverId;
    i.name = options_.config.serverName;
    i.level = options_.config.level;
    i.mode = options_.config.mode;
    i.phase = phase_;
    i.players = static_cast<uint8_t>(std::min<size_t>(players_.size(), options_.config.maxPlayers));
    i.maxPlayers = options_.config.maxPlayers;
    i.passwordProtected = !options_.password.empty();
    std::string mods = options_.mods;
    if (mods.empty())
        for (const std::string& m : options_.requiredMods)
            mods += (mods.empty() ? "" : ", ") + m;
    i.mods = mods.substr(0, kMaxModsLength);
    return i;
}

std::vector<uint8_t> MatchServer::answerQuery(const std::vector<uint8_t>& request) const {
    Query q;
    if (!decode(request, q) || q.protocolVersion != kProtocolVersion)
        return {};
    ServerInfo i = info();
    i.token = q.token;
    return encode(i);
}

void MatchServer::sendSnapshot() {
    Snapshot s;
    s.players.reserve(players_.size());
    s.serverTimeMs = serverTimeMs();
    if (!dragonOwner_)
        s.neutralDragon = neutralDragon_;
    for (const auto& kv : players_)
        if (kv.second.hasState) {
            auto pose = kv.second.state;
            pose.arenaPower = 0;
            if (!kv.second.alive)
                pose.breath = 0; // a dead rider's last held breath is not drawn on his corpse
            if (kv.second.alive)
                for (size_t i = 0; i < kv.second.powerUntilMs.size(); ++i)
                    if (now_ < kv.second.powerUntilMs[i])
                        pose.arenaPower |= 1u << i;
            s.players.push_back(pose);
        }
    if (s.players.empty() && !s.neutralDragon)
        return;
    broadcast(encode(s), Channel::Unreliable);
}

// ---- PvP arena: spawn choice and pickups (docs/reference/netcode.md "Multiplayer maps") ----

namespace {}

int MatchServer::chooseSpawn(const ServerPlayer& p) const {
    if (!options_.hasArena || options_.arena.spawns.empty())
        return -1;
    std::vector<std::pair<float, float>> others;
    for (const auto& kv : players_) {
        const ServerPlayer& o = kv.second;
        if (o.id == p.id || !o.alive)
            continue;
        // A player's published position is the old life's / the level start's for a few seconds after a spawn (the game
        // moves her to the spawn point at the next frame boundary after the level is ready): trust the spawn point
        // first.
        const bool fresh = o.hasSpawnPos && now_ - o.spawnedAtMs < kSpawnTrustMs;
        if (!fresh && o.hasState && o.stateAtMs != 0)
            others.emplace_back(o.state.pos[0], o.state.pos[2]);
        else if (o.hasSpawnPos)
            others.emplace_back(o.spawnPos[0], o.spawnPos[1]);
    }
    return options_.arena.pickSpawn(others, p.lastSpawn);
}

void MatchServer::resetPickups() {
    const size_t n = options_.hasArena ? options_.arena.pickups.size() : 0;
    pickupBackAtMs_.assign(n, 0);
    pickupTakenBy_.assign(n, kNoPlayer);
    pickupRewards_.assign(n, 0);
    soulCrystal_ = kAllPickups;
    dragonOwner_ = kNoPlayer;
    dragonPosition_.reset();
    neutralDragon_.reset();
    neutralEnergy_ = options_.arena.ootfDragon.energy;
    nextHazardTick_ = nextNeutralBreath_ = now_;
    fireRings_.clear();
    if (options_.arena.ootfRules == OotfArenaRules::MasterOfTheDragon)
        for (const auto& marker : options_.arena.markers)
            if (marker.label == "Red dragon launch pad") {
                neutralDragon_.emplace();
                std::copy_n(marker.pos, 3, neutralDragon_->pos.begin());
                neutralDragon_->yaw = options_.arena.ootfDragon.yaw * (3.14159265f / 180.0f);
                break;
            }
    if (n == 0)
        return;
    PickupState all;
    all.index = kAllPickups;
    broadcast(encode(all), Channel::Reliable);
    for (size_t i = 0; i < n; ++i) {
        const auto& rewards = options_.arena.pickups[i].rewards;
        if (rewards.empty())
            continue;
        if (rewards.front().kind == ArenaReward::Kind::SoulCrystal &&
            options_.arena.ootfRules == OotfArenaRules::MasterOfTheDragon)
            soulCrystal_ = i;
        pickupRewards_[i] =
            static_cast<uint8_t>(std::uniform_int_distribution<size_t>(0, rewards.size() - 1)(pickupRandom_));
        broadcast(encode(pickupState(i)), Channel::Reliable);
    }
}

PickupState MatchServer::pickupState(size_t index) const {
    PickupState state{static_cast<uint16_t>(index), pickupBackAtMs_[index] != 0, pickupTakenBy_[index],
                      pickupRewards_[index]};
    if (index == soulCrystal_ && dragonOwner_)
        state.effectPosition = dragonPosition_;
    return state;
}

void MatchServer::setDragonOwner(PlayerId player) {
    if (soulCrystal_ == kAllPickups)
        return;
    if (!dragonOwner_ && player && neutralDragon_)
        dragonPosition_ = neutralDragon_->pos;
    else if (!player) {
        dragonPosition_.reset();
        if (neutralDragon_) {
            for (const auto& marker : options_.arena.markers)
                if (marker.label == "Red dragon launch pad") {
                    std::copy_n(marker.pos, 3, neutralDragon_->pos.begin());
                    break;
                }
            neutralDragon_->flying = false;
            neutralDragon_->yaw = options_.arena.ootfDragon.yaw * (3.14159265f / 180.0f);
            nextNeutralBreath_ = now_;
        }
    }
    dragonOwner_ = player;
    dragonHealth_ = options_.arena.ootfDragon.health ? options_.arena.ootfDragon.health : options_.config.startHealth;
    neutralEnergy_ = options_.arena.ootfDragon.energy;
    if (auto it = players_.find(player); it != players_.end())
        it->second.acceptAnyState = true; // the new rider moves to the dragon
    pickupBackAtMs_[soulCrystal_] = player ? UINT64_MAX : 0;
    pickupTakenBy_[soulCrystal_] = player;
    broadcast(encode(pickupState(soulCrystal_)), Channel::Reliable);
    log(player ? "dragon claimed by player " + std::to_string(player) : "dragon released; Soul Crystal available");
}

void MatchServer::tickArenaHazards() {
    if ((!neutralDragon_ && fireRings_.empty()) || now_ < nextHazardTick_)
        return;
    const float step = std::min<uint64_t>(250, now_ - nextHazardTick_ + 50) / 1000.0f;
    nextHazardTick_ = now_ + 50;
    const ModeDef* mode = activeMode();
    const bool protectTeammates = options_.config.mode == MatchMode::TeamDeathmatch &&
                                  !(mode ? mode->friendlyFire : options_.config.friendlyFire);
    for (auto& ring : fireRings_) {
        const auto elapsed = std::min<uint64_t>(ring.reward.durationMs, now_ - ring.startMs);
        const float radius = elapsed * ring.reward.speed / 1000.0f;
        const auto owner = players_.find(ring.owner);
        for (auto& [id, p] : players_) {
            if (id == ring.owner || ring.hit[id] || !p.alive || !p.hasState || p.state.placing)
                continue;
            if (protectTeammates && owner != players_.end() && p.team == owner->second.team)
                continue;
            const float distance = std::hypot(p.state.pos[0] - ring.center[0], p.state.pos[2] - ring.center[2]);
            if (std::abs(p.state.pos[1] - ring.center[1]) > 1500 || distance > radius + 500 ||
                distance < ring.lastRadius - 500)
                continue;
            ring.hit[id] = true;
            applyArenaDamage(p, owner == players_.end() ? nullptr : &owner->second, kHitProjectile,
                             static_cast<uint16_t>(std::min(ring.reward.damage, 65535u)));
        }
        ring.lastRadius = radius;
    }
    fireRings_.erase(std::remove_if(fireRings_.begin(), fireRings_.end(),
                                    [&](const FireRing& r) { return now_ - r.startMs >= r.reward.durationMs; }),
                     fireRings_.end());

    if (!neutralDragon_ || dragonOwner_ || phase_ != MatchPhase::Playing)
        return;
    auto& dragon = *neutralDragon_;
    const auto& tuning = options_.arena.ootfDragon;
    neutralEnergy_ = std::min(tuning.energy, neutralEnergy_ + tuning.energyRecharge * step);
    ServerPlayer* target = nullptr;
    float distance = 48000.0f;
    for (auto& [id, p] : players_) {
        if (!p.alive || !p.hasState || !p.state.levelHash || p.state.placing ||
            now_ < p.powerUntilMs[kPowerInvisibility])
            continue;
        const float d = std::hypot(p.state.pos[0] - dragon.pos[0], p.state.pos[2] - dragon.pos[2]);
        if (d < distance) {
            distance = d;
            target = &p;
        }
    }
    dragon.flying = target != nullptr;
    if (!target)
        return;
    const float dx = target->state.pos[0] - dragon.pos[0], dz = target->state.pos[2] - dragon.pos[2];
    dragon.yaw = std::atan2(dx, dz);
    if (distance > 4200) {
        const float travel = std::min(tuning.flySpeed * step, distance - 4200);
        dragon.pos[0] += dx * travel / distance;
        dragon.pos[2] += dz * travel / distance;
    }
    const float vertical = target->state.pos[1] + 2500 - dragon.pos[1];
    dragon.pos[1] += std::clamp(vertical, -tuning.climbSpeed * step, tuning.climbSpeed * step);
    if (distance <= 5500 && std::abs(vertical) < 3500 && now_ >= nextNeutralBreath_ &&
        neutralEnergy_ >= tuning.energyCost) {
        nextNeutralBreath_ = now_ + tuning.reloadMs;
        neutralEnergy_ -= tuning.energyCost;
        ++dragon.breath;
        applyArenaDamage(*target, nullptr, kHitProjectile, static_cast<uint16_t>(tuning.damage));
        log("unclaimed dragon breath hit player " + std::to_string(target->id));
    }
}

void MatchServer::onPickupClaim(ServerPlayer& p, const std::vector<uint8_t>& data) {
    PickupClaim c;
    if (!decode(data, c) || phase_ != MatchPhase::Playing)
        return;
    if (c.index == kReleaseDragon) {
        if (p.id == dragonOwner_)
            setDragonOwner(kNoPlayer);
        return;
    }
    if (c.index >= pickupBackAtMs_.size())
        return;
    if (!p.alive) {
        if (allowPlayerLog(p))
            log("pickup " + std::to_string(c.index) + " claim refused: player " + std::to_string(p.id) + " is dead");
        return;
    }
    const ArenaPickup& def = options_.arena.pickups[c.index];
    if (pickupBackAtMs_[c.index] != 0) {
        if (allowPlayerLog(p))
            log("pickup " + std::to_string(c.index) + " claim refused: already taken");
        return; // the claimer took it in its own world already: nothing to undo, both copies are gone
    }
    const ArenaReward* reward = def.rewards.empty() ? nullptr : &def.rewards[pickupRewards_[c.index]];
    if (reward && reward->kind != ArenaReward::Kind::Item) {
        const bool mounted = p.hasState && p.state.mounted;
        const bool dragon =
            reward->kind == ArenaReward::Kind::DragonHealth || reward->kind == ArenaReward::Kind::DragonProtection;
        if (reward->kind == ArenaReward::Kind::DragonHealth && p.id == dragonOwner_)
            return;
        if (!p.hasState || mounted != dragon)
            return;
        const float dx = p.state.pos[0] - def.pos[0], dy = p.state.pos[1] - def.pos[1],
                    dz = p.state.pos[2] - def.pos[2];
        constexpr float radius = 1600.0f;
        if (dx * dx + dy * dy + dz * dz > radius * radius)
            return;
    }
    // Right after a (re)spawn the last published position is the old life's (or the level start's) until the game has
    // moved the player to the spawn point: the spawn point stands in for it, so a claim from either is in reach.
    const bool spawnFresh = p.hasSpawnPos && (p.spawnPending || now_ - p.spawnedAtMs < kSpawnTrustMs);
    if (options_.pickupClaimRange > 0 && (p.hasState || spawnFresh)) {
        const float r2 = options_.pickupClaimRange * options_.pickupClaimRange;
        bool inReach = false;
        if (spawnFresh) {
            const float sx = p.spawnPos[0] - def.pos[0], sz = p.spawnPos[1] - def.pos[2];
            inReach = sx * sx + sz * sz <= r2;
        }
        const float dx = p.hasState ? p.state.pos[0] - def.pos[0] : 0.0f;
        const float dz = p.hasState ? p.state.pos[2] - def.pos[2] : 0.0f;
        inReach = inReach || !p.hasState || dx * dx + dz * dz <= r2;
        // The newest published position may be one the speed check refused (the player was just moved far by the game
        // and the resync has not come yet): it is the freshest there is.
        if (!inReach && p.rejectStreak > 0) {
            const float rx = p.lastRejectPos[0] - def.pos[0], rz = p.lastRejectPos[2] - def.pos[2];
            inReach = rx * rx + rz * rz <= r2;
        }
        if (!inReach) {
            if (allowPlayerLog(p))
                log("pickup " + std::to_string(c.index) + " claim refused: player " + std::to_string(p.id) +
                    " is too far (distance " + std::to_string(static_cast<int>(std::sqrt(dx * dx + dz * dz))) +
                    ", player at " + std::to_string(static_cast<int>(p.state.pos[0])) + " " +
                    std::to_string(static_cast<int>(p.state.pos[2])) + ", pickup at " +
                    std::to_string(static_cast<int>(def.pos[0])) + " " + std::to_string(static_cast<int>(def.pos[2])) +
                    ")");
            return;
        }
    }
    if (reward) {
        using Kind = ArenaReward::Kind;
        if (reward->kind == Kind::SoulCrystal) {
            if (c.index == soulCrystal_)
                setDragonOwner(p.id);
            return;
        }
        if (reward->kind == Kind::Health || reward->kind == Kind::DragonHealth) {
            const uint32_t amount = reward->kind == Kind::DragonHealth ? reward->value / 2 : reward->value;
            p.health = std::min<int32_t>(options_.config.startHealth, p.health + static_cast<int32_t>(amount));
            Hit restored;
            restored.victim = p.id;
            restored.healthAfter = static_cast<uint16_t>(p.health);
            restored.dragon = reward->kind == Kind::DragonHealth;
            broadcast(encode(restored), Channel::Reliable);
            scoreFor(p);
        } else if (reward->kind == Kind::DragonProtection) {
            p.protectedUntilMs = std::max(p.protectedUntilMs, now_ + uint64_t(reward->value) * 1000u);
        } else if (reward->potion()) {
            const size_t power = reward->kind == Kind::Speed          ? kPowerSpeed
                                 : reward->kind == Kind::Invisibility ? kPowerInvisibility
                                                                      : kPowerInvulnerability;
            p.powerUntilMs[power] = now_ + reward->durationMs;
            log("arena potion " + std::to_string(power) + " active for player " + std::to_string(p.id) + " for " +
                std::to_string(reward->durationMs) + " ms");
        } else if (reward->kind == Kind::FireRing) {
            fireRings_.push_back({{p.state.pos[0], p.state.pos[1], p.state.pos[2]}, p.id, *reward, now_});
            log("Fire Summon cast by player " + std::to_string(p.id));
        }
    }
    // The mode may override every pickup's time: never back (a last-standing match), or its own number of seconds.
    const ModeDef* mode = activeMode();
    const int32_t modeSec = mode ? mode->pickupRespawnSec : -1;
    const uint32_t backSec = modeSec > 0 ? static_cast<uint32_t>(modeSec) : def.respawnSec;
    pickupBackAtMs_[c.index] = modeSec == 0 ? UINT64_MAX : now_ + uint64_t(backSec) * 1000u;
    pickupTakenBy_[c.index] = p.id;
    PickupState taken = pickupState(c.index);
    if (reward && reward->kind == ArenaReward::Kind::FireRing)
        taken.effectPosition = fireRings_.back().center;
    broadcast(encode(taken), Channel::Reliable);
    log("pickup " + std::to_string(c.index) + " (" + def.label + ") taken by player " + std::to_string(p.id) +
        (modeSec == 0 ? std::string(", does not come back (game mode)")
                      : ", back in " + std::to_string(backSec) + " s"));
}

// Dedicated server admin: new settings for the next match (lobby only). The vote of a finished match is dropped.
bool MatchServer::applyOptions(const ServerOptions& next) {
    if (phase_ != MatchPhase::Lobby)
        return false;
    MatchConfigData c = next.config;
    c.maxPlayers = std::max<uint8_t>(c.maxPlayers, static_cast<uint8_t>(players_.size()));
    if (!configValid(c))
        return false;
    const uint8_t oldTeams = teamCount(); // the mode definition itself may have changed on reload
    const ServerOptions old = options_;
    options_ = next;
    options_.serverId = old.serverId;
    if (!setLobbyConfig(c, oldTeams)) {
        options_ = old;
        return false;
    }
    voteCands_.clear();
    votes_.clear();
    return true;
}

bool MatchServer::resultsChoice(ResultsChoice choice) {
    if (phase_ != MatchPhase::Results)
        return false;
    switch (choice) {
        case ResultsChoice::BackToLobby:
            log("results: back to the lobby (admin)");
            leaveResults(true);
            return true;
        case ResultsChoice::NextMap:
            log("results: next map (admin)");
            if (!leaveResults(true))
                advanceMap();
            break;
        case ResultsChoice::Rematch:
            log("results: rematch (admin)");
            returnToLobby(true);
            break;
    }
    return startMatchEvenEmpty(now_);
}

// Dedicated server admin: the settings a running match takes at once (MatchServer.h). The rest waits for the lobby.
bool MatchServer::applyLive(const ServerOptions& next) {
    MatchConfigData c = options_.config;
    c.fragLimit = next.config.fragLimit;
    c.timeLimitSec = next.config.timeLimitSec;
    const uint8_t slots = next.playerLimit ? next.playerLimit : next.config.maxPlayers;
    const uint8_t limit = options_.hasArena ? std::min(slots, options_.arena.maxPlayers) : slots;
    c.maxPlayers = std::max<uint8_t>(limit, static_cast<uint8_t>(players_.size()));
    c.respawnDelayMs = next.config.respawnDelayMs;
    c.serverName = next.config.serverName;
    c.friendlyFire = next.config.friendlyFire;
    c.allowedCharacters = next.config.allowedCharacters;
    if (!configValid(c) || c.allowedCharacters.size() > kMaxAllowedCharacters ||
        next.requiredMods.size() > kMaxHelloMods)
        return false;
    options_.password = next.password;
    options_.playerLimit = next.playerLimit;
    options_.profileHash = next.profileHash;
    options_.mods = next.mods;
    options_.requiredMods = next.requiredMods;
    options_.damageScale = next.damageScale;
    options_.maxHitRange = next.maxHitRange;
    options_.hostKick = next.hostKick;
    options_.startWhenAllReady = next.startWhenAllReady;
    options_.autoStartPlayers = next.autoStartPlayers;
    options_.lobbyCountdownMs = next.lobbyCountdownMs;
    options_.startCountdownMs = next.startCountdownMs;
    options_.resultsDurationMs = next.resultsDurationMs;
    options_.keepRunning = next.keepRunning;
    options_.serverSaves = next.serverSaves;
    c.serverSaves = options_.serverSaves;
    if (options_.config.mode != MatchMode::Coop) {
        options_.rotation = next.rotation;
        if (phase_ == MatchPhase::Results)
            updateVote(false);
    }
    const bool changed = encode(MatchConfigMsg{c}) != encode(MatchConfigMsg{options_.config});
    options_.config = c;
    if (changed) {
        MatchConfigMsg m;
        m.config = c;
        broadcast(encode(m), Channel::Reliable);
    }
    for (auto& kv : players_)
        enforceCharacter(kv.second);
    lastStatusMs_ = 0;
    if (phase_ == MatchPhase::Playing)
        checkMatchEnd(); // a lowered frag limit someone already reached; the time limit is checked every tick
    return true;
}

void MatchServer::setLaunchSave(std::vector<uint8_t> data, const std::string& level, const std::string& label) {
    if (data.empty() || data.size() > kMaxSaveBytes) {
        launchSave_ = {};
        return;
    }
    launchSave_ = {std::make_shared<const std::vector<uint8_t>>(std::move(data)), level.substr(0, kMaxLevelLength),
                   label.substr(0, kMaxSaveLabelLength)};
}

// The save the match starts from goes to the world owner in slices, at most kLaunchSaveBytesPerTick a tick so the
// reliable backlog never fills. A new world owner (the first left) gets it from the start.
void MatchServer::pumpLaunchSave() {
    constexpr size_t kLaunchSaveBytesPerTick = 16 * 1024;
    if (!currentSave_.data || launchSaveSent_ >= currentSave_.data->size() || coopAuthority_ == kNoPlayer)
        return;
    const auto& data = *currentSave_.data;
    const auto it = players_.find(coopAuthority_);
    if (it == players_.end())
        return;
    if (launchSaveTo_ != coopAuthority_) {
        launchSaveTo_ = coopAuthority_;
        launchSaveSent_ = 0;
        log("sending the save to start from to player " + std::to_string(coopAuthority_));
    }
    size_t budget = kLaunchSaveBytesPerTick;
    while (budget > 0 && launchSaveSent_ < data.size()) {
        SaveChunk c;
        c.total = static_cast<uint32_t>(data.size());
        c.offset = static_cast<uint32_t>(launchSaveSent_);
        c.level = currentSave_.level;
        c.label = currentSave_.label;
        const size_t n = std::min(kMaxSaveChunk, data.size() - launchSaveSent_);
        c.data.assign(data.begin() + static_cast<std::ptrdiff_t>(launchSaveSent_),
                      data.begin() + static_cast<std::ptrdiff_t>(launchSaveSent_ + n));
        sendTo(it->second.peer, encode(c), Channel::Reliable);
        launchSaveSent_ += n;
        budget -= std::min(budget, n);
    }
    if (launchSaveSent_ >= data.size())
        log("the save to start from reached player " + std::to_string(coopAuthority_));
}

// A slice of the world owner's save upload. True = fine (or quietly dropped), false = abuse: drop the player.
bool MatchServer::onSaveChunk(ServerPlayer& p, const std::vector<uint8_t>& data) {
    SaveChunk c;
    if (!decode(data, c)) {
        ++stats_.savesRefused;
        return false; // a v18 client never sends a malformed slice
    }
    const auto dropUpload = [&]() {
        p.saveData.clear();
        p.saveData.shrink_to_fit();
        p.saveTotal = 0;
    };
    if (!options_.serverSaves || options_.config.mode != MatchMode::Coop || p.id != coopAuthority_ ||
        phase_ != MatchPhase::Playing) {
        ++stats_.savesRefused; // a race with a migration or a setting change, not abuse
        dropUpload();
        return true;
    }
    if (c.offset == 0) {
        dropUpload();
        if (!spendToken(p.saveTokens, p.saveAtMs, now_, static_cast<float>(options_.saveBurst),
                        options_.saveRetryMs ? 1000.0f / static_cast<float>(options_.saveRetryMs) : 1.0f)) {
            ++stats_.savesRefused;
            if (allowPlayerLog(p))
                log("player " + std::to_string(p.id) + " save refused: too many saves in a short time");
            return true;
        }
        p.saveTotal = c.total;
        p.saveLevel = c.level;
        p.saveLabel = c.label;
    } else if (p.saveTotal == 0) {
        ++stats_.savesRefused; // the rest of a refused upload
        return true;
    } else if (c.total != p.saveTotal || c.offset != p.saveData.size()) {
        dropUpload();
        return false; // slices out of order or a changed size: the reliable channel never does that
    }
    p.saveData.insert(p.saveData.end(), c.data.begin(), c.data.end());
    if (p.saveData.size() < p.saveTotal)
        return true;
    UploadedSave up;
    up.player = p.id;
    up.playerName = p.name;
    up.level = p.saveLevel;
    up.label = p.saveLabel;
    up.data = std::move(p.saveData);
    dropUpload();
    ++stats_.savesUploaded;
    log("player " + std::to_string(p.id) + " uploaded a save (" + std::to_string(up.data.size()) + " bytes, '" +
        up.level + "')");
    if (onSaveUploaded)
        onSaveUploaded(up);
    return true;
}

} // namespace drakan::net
