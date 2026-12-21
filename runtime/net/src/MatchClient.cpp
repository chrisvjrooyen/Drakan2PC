#include "net/MatchClient.h"

#include <algorithm>
#include <cmath>

namespace drakan::net {

namespace {

float lerp(float a, float b, float t) {
    return a + (b - a) * t;
}

float lerpAngle(float a, float b, float t) {
    constexpr float kPi = 3.14159265358979f;
    constexpr float kTwoPi = 2.0f * kPi;
    float d = std::fmod(b - a, kTwoPi);
    if (d > kPi)
        d -= kTwoPi;
    else if (d < -kPi)
        d += kTwoPi;
    return a + d * t;
}

// A server is not trusted with what the game draws: its strings lose control characters (GlyphText turns some into
// button icons) and positions beyond the world are dropped.
void cleanConfig(MatchConfigData& c) {
    c.level = cleanText(c.level);
    c.serverName = cleanText(c.serverName);
    c.modeId = cleanText(c.modeId);
}

template <class Position>
bool inWorld(const Position& pos) {
    for (float v : pos)
        if (std::fabs(v) > kMaxWorldCoord)
            return false;
    return true;
}

} // namespace

MatchClient::MatchClient(Transport& transport, ClientOptions options)
    : transport_(transport), options_(std::move(options)) {}

const RemotePlayer* MatchClient::self() const {
    auto it = roster_.find(self_);
    return it == roster_.end() ? nullptr : &it->second;
}

std::vector<ScoreRow> MatchClient::scoreboard() const {
    return buildScoreboard(roster_);
}

MatchOutcome MatchClient::outcome() const {
    EndReason reason = EndReason::Ended;
    const std::vector<ScoreRow> rows = scoreboard();
    if (phase_ == MatchPhase::Results && endReason_ != 0) // the server said why (a leaver is gone from the roster)
        return decideOutcome(rows, config_.mode, teamScore_, static_cast<EndReason>(endReason_), teamCount());
    {
        // A mode with lives that ended with one player (team) left in the match: last one standing.
        bool anyOut = false;
        std::vector<int> sides;
        for (const ScoreRow& r : rows) {
            anyOut = anyOut || r.eliminated;
            const int side = config_.mode == MatchMode::TeamDeathmatch ? r.team : 1000 + r.player;
            if (!r.eliminated && std::find(sides.begin(), sides.end(), side) == sides.end())
                sides.push_back(side);
        }
        if (anyOut && sides.size() <= 1)
            return decideOutcome(rows, config_.mode, teamScore_, EndReason::LastStanding, teamCount());
    }
    if (config_.fragLimit > 0) {
        bool hit = false;
        if (config_.mode == MatchMode::TeamDeathmatch) {
            for (size_t t = 0; t < std::max<size_t>(teamCount(), 2); ++t)
                hit = hit || teamScore_[t] >= config_.fragLimit;
        } else {
            for (const ScoreRow& r : rows)
                hit = hit || r.points() >= config_.fragLimit;
        }
        if (hit)
            reason = EndReason::FragLimit;
    }
    if (reason == EndReason::Ended && config_.timeLimitSec > 0)
        reason = EndReason::TimeLimit;
    return decideOutcome(rows, config_.mode, teamScore_, reason, teamCount());
}

uint8_t MatchClient::teamCount() const {
    if (config_.mode != MatchMode::TeamDeathmatch)
        return 0;
    uint8_t n = config_.teams;
    for (const auto& kv : roster_)
        if (kv.second.team < kMaxTeams && kv.second.team + 1 > n)
            n = static_cast<uint8_t>(kv.second.team + 1);
    return n;
}

bool MatchClient::connect(const std::string& host, uint16_t port, uint64_t nowMs) {
    if (state_ != ClientState::Disconnected && state_ != ClientState::Rejected)
        return false;
    peer_ = transport_.connect(host, port);
    if (peer_ == kInvalidPeer)
        return false;
    state_ = ClientState::Connecting;
    connectStartMs_ = now_ = nowMs;
    self_ = kNoPlayer;
    endReason_ = 0;
    roster_.clear();
    host_ = kNoPlayer;
    buffers_.clear();
    neutralDragon_.reset();
    neutralDragonTime_ = 0;
    haveClock_ = false;
    sendSequence_ = 0;
    return true;
}

void MatchClient::disconnect() {
    if (peer_ != kInvalidPeer)
        transport_.disconnect(peer_);
    peer_ = kInvalidPeer;
    if (state_ != ClientState::Rejected)
        state_ = ClientState::Disconnected;
}

bool MatchClient::uploadSave(const std::string& level, const std::string& label, const std::vector<uint8_t>& data) {
    if (state_ != ClientState::Connected || data.empty() || data.size() > kMaxSaveBytes)
        return false;
    upload_ = data;
    uploadSent_ = 0;
    uploadLevel_ = cleanText(level).substr(0, kMaxLevelLength);
    uploadLabel_ = cleanText(label).substr(0, kMaxSaveLabelLength);
    pumpUpload();
    return true;
}

// At most kUploadBytesPerTick a tick: the reliable backlog never fills, everything else keeps flowing.
void MatchClient::pumpUpload() {
    constexpr size_t kUploadBytesPerTick = 16 * 1024;
    size_t budget = kUploadBytesPerTick;
    while (state_ == ClientState::Connected && budget > 0 && uploadSent_ < upload_.size()) {
        SaveChunk c;
        c.total = static_cast<uint32_t>(upload_.size());
        c.offset = static_cast<uint32_t>(uploadSent_);
        c.level = uploadLevel_;
        c.label = uploadLabel_;
        const size_t n = std::min(kMaxSaveChunk, upload_.size() - uploadSent_);
        c.data.assign(upload_.begin() + static_cast<std::ptrdiff_t>(uploadSent_),
                      upload_.begin() + static_cast<std::ptrdiff_t>(uploadSent_ + n));
        if (!sendReliable(encode(c)))
            return;
        uploadSent_ += n;
        budget -= std::min(budget, n);
    }
    if (uploadSent_ >= upload_.size()) {
        upload_.clear();
        upload_.shrink_to_fit();
        uploadSent_ = 0;
    }
}

// Slices of the save the match starts from, in order (offset 0 starts over); anything else drops what came so far.
void MatchClient::onSaveChunk(const SaveChunk& c) {
    if (c.offset == 0) {
        incoming_ = ReceivedSave{};
        incoming_.level = cleanText(c.level);
        incoming_.label = cleanText(c.label);
        incomingTotal_ = c.total;
    } else if (incomingTotal_ == 0 || c.total != incomingTotal_ || c.offset != incoming_.data.size()) {
        incoming_ = ReceivedSave{};
        incomingTotal_ = 0;
        return;
    }
    incoming_.data.insert(incoming_.data.end(), c.data.begin(), c.data.end());
    if (incoming_.data.size() == incomingTotal_) {
        received_ = std::move(incoming_);
        haveReceived_ = true;
        incoming_ = ReceivedSave{};
        incomingTotal_ = 0;
    }
}

bool MatchClient::takeReceivedSave(ReceivedSave& out) {
    if (!haveReceived_)
        return false;
    out = std::move(received_);
    received_ = ReceivedSave{};
    haveReceived_ = false;
    return true;
}

void MatchClient::tick(uint64_t nowMs) {
    now_ = nowMs;
    TransportEvent ev;
    while (transport_.poll(ev))
        handleMessage(ev);
    pumpUpload();
    if ((state_ == ClientState::Connecting || state_ == ClientState::Handshaking) &&
        now_ - connectStartMs_ > options_.connectTimeoutMs) {
        disconnect();
        events_.push_back(DisconnectedEvent{false});
    }
}

bool MatchClient::sendReliable(const std::vector<uint8_t>& bytes) {
    return state_ == ClientState::Connected && transport_.send(peer_, Channel::Reliable, bytes);
}

bool MatchClient::sendState(PlayerState s) {
    if (state_ != ClientState::Connected)
        return false;
    s.player = self_;
    s.sequence = ++sendSequence_;
    if (s.tick == 0)
        s.tick = ++sendTick_; // a caller-supplied tick (the game's world tick) is kept
    sent_[s.sequence & (kSentMarks - 1)] = {s.sequence, now_};
    return transport_.send(peer_, Channel::Unreliable, encode(s));
}

bool MatchClient::sendHit(PlayerId victim, uint8_t weapon, uint16_t damage, bool dragon) {
    Hit h;
    h.victim = victim;
    h.weapon = weapon;
    h.damage = damage;
    h.dragon = dragon;
    return sendReliable(encode(h));
}

bool MatchClient::sendReady(bool ready) {
    Ready r;
    r.ready = ready;
    return sendReliable(encode(r));
}

bool MatchClient::sendCharacter(uint16_t character) {
    SetCharacter c;
    c.character = character;
    return sendReliable(encode(c));
}

bool MatchClient::sendVitals(const PlayerVitals& v) {
    if (state_ != ClientState::Connected)
        return false;
    Vitals m;
    m.entries.push_back(v);
    return transport_.send(peer_, Channel::Unreliable, encode(m));
}

bool MatchClient::sendKick(PlayerId player) {
    Kick k;
    k.player = player;
    return sendReliable(encode(k));
}

bool MatchClient::sendResultsAction(ResultsChoice choice) {
    ResultsAction a;
    a.choice = choice;
    return sendReliable(encode(a));
}

bool MatchClient::sendMapVote(uint8_t candidate) {
    if (!connected() || phase_ != MatchPhase::Results ||
        (candidate != kNoVote && candidate >= mapVote_.candidates.size()))
        return false;
    MapVote v;
    v.choice = candidate;
    myVote_ = candidate;
    return sendReliable(encode(v));
}

bool MatchClient::sendChat(const std::string& text) {
    Chat c;
    c.text = text.substr(0, kMaxChatLength);
    return sendReliable(encode(c));
}

bool MatchClient::sendLoadDone() {
    return sendReliable(encode(LoadDone{}));
}

bool MatchClient::sendCoopCreatures(const CoopCreatures& c) {
    if (state_ != ClientState::Connected)
        return false;
    return transport_.send(peer_, Channel::Unreliable, encode(c));
}

bool MatchClient::sendCoopEvent(const CoopEvent& e) {
    return sendReliable(encode(e));
}

bool MatchClient::sendLevelChange(uint32_t destHash, const float exit[3]) {
    LevelChange lc;
    lc.destHash = destHash;
    for (int i = 0; i < 3; ++i)
        lc.exit[i] = exit[i];
    return sendReliable(encode(lc));
}

bool MatchClient::sendPickupClaim(uint16_t index) {
    PickupClaim c;
    c.index = index;
    return sendReliable(encode(c));
}

bool MatchClient::pollEvent(ClientEvent& out) {
    if (events_.empty())
        return false;
    out = std::move(events_.front());
    events_.pop_front();
    return true;
}

void MatchClient::applyScore(const Score& s) {
    teamKills_[0] = s.teamKills[0];
    teamKills_[1] = s.teamKills[1];
    for (size_t t = 0; t < kMaxTeams; ++t)
        teamScore_[t] = s.teamScore[t];
    auto it = roster_.find(s.player);
    if (it != roster_.end()) {
        it->second.kills = s.kills;
        it->second.deaths = s.deaths;
        it->second.score = s.score;
        it->second.lives = s.lives;
        it->second.eliminated = s.eliminated;
    }
}

void MatchClient::handleMessage(const TransportEvent& ev) {
    if (ev.peer != peer_)
        return;
    if (ev.type == TransportEventType::Connected) {
        Hello h;
        h.profileHash = options_.profileHash;
        h.name = options_.name;
        h.password = options_.password;
        for (const std::string& m : options_.mods)
            if (!m.empty() && m.size() <= kMaxModIdLength && !isControlText(m) && h.mods.size() < kMaxHelloMods)
                h.mods.push_back(m);
        transport_.send(peer_, Channel::Reliable, encode(h));
        state_ = ClientState::Handshaking;
        return;
    }
    if (ev.type == TransportEventType::Disconnected) {
        const bool wasRejected = state_ == ClientState::Rejected;
        peer_ = kInvalidPeer;
        if (!wasRejected)
            state_ = ClientState::Disconnected;
        events_.push_back(DisconnectedEvent{wasRejected});
        return;
    }
    if (ev.type == TransportEventType::Message)
        lastRxMs_ = now_;

    MsgType type;
    if (!peekType(ev.data.data(), ev.data.size(), type))
        return;

    if (state_ == ClientState::Handshaking) {
        handleHandshake(type, ev.data);
        return;
    }
    if (state_ != ClientState::Connected)
        return;

    switch (type) {
        case MsgType::Status: {
            Status st;
            if (decode(ev.data, st))
                applyStatus(st);
            break;
        }
        case MsgType::SaveChunk: {
            SaveChunk c;
            if (decode(ev.data, c))
                onSaveChunk(c);
            break;
        }
        case MsgType::Vitals: {
            Vitals vt;
            if (!decode(ev.data, vt))
                break;
            for (const PlayerVitals& e : vt.entries) {
                auto it = roster_.find(e.player);
                if (it != roster_.end()) {
                    it->second.vitals = e;
                    it->second.hasVitals = true;
                }
            }
            break;
        }
        case MsgType::Reject: { // the host removed us
            Reject r;
            if (decode(ev.data, r)) {
                r.message = cleanText(r.message);
                reject_ = r;
                state_ = ClientState::Rejected;
                transport_.disconnect(peer_);
                peer_ = kInvalidPeer;
            }
            break;
        }
        case MsgType::MatchConfig: {
            MatchConfigMsg m;
            if (decode(ev.data, m)) {
                cleanConfig(m.config);
                config_ = m.config;
                events_.push_back(m);
            }
            break;
        }
        case MsgType::MapVoteState: {
            MapVoteState s;
            if (decode(ev.data, s) && phase_ == MatchPhase::Results) {
                for (std::string& c : s.candidates)
                    c = cleanText(c);
                if (myVote_ < mapVote_.candidates.size()) {
                    const auto choice =
                        std::find(s.candidates.begin(), s.candidates.end(), mapVote_.candidates[myVote_]);
                    myVote_ =
                        choice == s.candidates.end() ? kNoVote : static_cast<uint8_t>(choice - s.candidates.begin());
                }
                mapVote_ = std::move(s);
            }
            break;
        }
        case MsgType::PhaseChange: {
            PhaseChange p;
            if (decode(ev.data, p)) {
                if (p.phase != MatchPhase::Results) {
                    mapVote_ = MapVoteState{};
                    myVote_ = kNoVote;
                }
                phase_ = p.phase;
                endReason_ = p.phase == MatchPhase::Results ? p.endReason : 0;
                events_.push_back(p);
            }
            break;
        }
        case MsgType::PlayerJoin: {
            PlayerJoin j;
            if (decode(ev.data, j)) {
                j.name = cleanText(j.name);
                RemotePlayer& r = roster_[j.player];
                r.id = j.player;
                r.name = j.name;
                r.team = j.team;
                events_.push_back(j);
            }
            break;
        }
        case MsgType::Ready: {
            Ready r;
            if (decode(ev.data, r)) {
                auto it = roster_.find(r.player);
                if (it != roster_.end())
                    it->second.ready = r.ready;
                events_.push_back(r);
            }
            break;
        }
        case MsgType::PlayerLeave: {
            PlayerLeave l;
            if (decode(ev.data, l)) {
                roster_.erase(l.player);
                buffers_.erase(l.player);
                events_.push_back(l);
            }
            break;
        }
        case MsgType::Hit: {
            Hit h;
            if (decode(ev.data, h)) {
                auto it = roster_.find(h.victim);
                if (it != roster_.end())
                    it->second.health = h.healthAfter;
                events_.push_back(h);
            }
            break;
        }
        case MsgType::Death: {
            Death d;
            if (decode(ev.data, d)) {
                auto it = roster_.find(d.victim);
                if (it != roster_.end()) {
                    it->second.alive = false;
                    it->second.health = 0;
                }
                // The buffer stays: a dead player keeps publishing its death animation (until the Respawn).
                events_.push_back(d);
            }
            break;
        }
        case MsgType::Respawn: {
            Respawn r;
            if (decode(ev.data, r)) {
                auto it = roster_.find(r.player);
                if (it != roster_.end()) {
                    it->second.alive = true;
                    it->second.health = r.health;
                }
                buffers_.erase(r.player); // the teleport must not be interpolated
                events_.push_back(r);
            }
            break;
        }
        case MsgType::CoopAuthority: {
            CoopAuthority a;
            if (decode(ev.data, a)) {
                coopAuthority_ = a.player;
                events_.push_back(a);
            }
            break;
        }
        case MsgType::CoopCreatures: {
            CoopCreatures c;
            if (decode(ev.data, c))
                events_.push_back(std::move(c));
            break;
        }
        case MsgType::CoopEvent: {
            CoopEvent e;
            if (!decode(ev.data, e))
                break;
            if (e.kind == CoopKind::ObjMsg && e.msgType == kCoopChestSpew &&
                (coopAuthority_ == kNoPlayer || e.player != coopAuthority_))
                break;
            events_.push_back(e);
            break;
        }
        case MsgType::LevelChange: {
            LevelChange lc;
            if (decode(ev.data, lc))
                events_.push_back(lc);
            break;
        }
        case MsgType::PickupState: {
            PickupState ps;
            if (decode(ev.data, ps))
                events_.push_back(ps);
            break;
        }
        case MsgType::Chat: {
            Chat c;
            if (decode(ev.data, c)) {
                c.text = cleanText(c.text);
                events_.push_back(c);
            }
            break;
        }
        case MsgType::Score: {
            Score s;
            if (decode(ev.data, s)) {
                applyScore(s);
                events_.push_back(s);
            }
            break;
        }
        case MsgType::Snapshot: {
            Snapshot snap;
            if (decode(ev.data, snap))
                applySnapshot(snap);
            break;
        }
        default:
            break;
    }
}

void MatchClient::handleHandshake(MsgType type, const std::vector<uint8_t>& data) {
    if (type == MsgType::Welcome) {
        Welcome w;
        if (!decode(data, w))
            return;
        cleanConfig(w.config);
        self_ = w.player;
        coopAuthority_ = kNoPlayer;
        phase_ = w.phase;
        config_ = w.config;
        tickRateHz_ = w.tickRateHz;
        state_ = ClientState::Connected;
    } else if (type == MsgType::Reject) {
        Reject r;
        if (!decode(data, r))
            return;
        r.message = cleanText(r.message);
        reject_ = r;
        state_ = ClientState::Rejected;
        transport_.disconnect(peer_);
        peer_ = kInvalidPeer;
    }
}

// The server's periodic Status: countdown, host, pings / characters, echoed back so the server measures our ping.
void MatchClient::applyStatus(const Status& st) {
    countdownKind_ = st.countdown;
    countdownMs_ = st.countdownMs;
    countdownAtMs_ = now_;
    host_ = st.host;
    for (const PlayerPing& pp : st.pings) {
        auto it = roster_.find(pp.player);
        if (it != roster_.end()) {
            it->second.pingMs = pp.pingMs;
            it->second.character = pp.character;
        }
    }
    StatusEcho echo;
    echo.token = st.token;
    transport_.send(peer_, Channel::Unreliable, encode(echo));
}

namespace {
// Snapshots only arrive late, never early: a smaller offset is taken at once, a bigger one by 1/kClockEaseDivisor of
// the difference per snapshot (network jitter must not pull the clock forwards).
constexpr int64_t kClockEaseDivisor = 32;
constexpr double kRttSmoothing = 0.1; // exponential average of the round trip time
} // namespace

// A server Snapshot: the server clock offset, our round trip time (our own state echoed with its sequence) and the
// interpolation buffers of the other players.
void MatchClient::applySnapshot(const Snapshot& s) {
    const int64_t offset = static_cast<int64_t>(s.serverTimeMs) - static_cast<int64_t>(now_);
    if (!haveClock_) {
        clockOffset_ = offset;
        haveClock_ = true;
    } else {
        clockOffset_ = offset < clockOffset_ ? offset : clockOffset_ + (offset - clockOffset_) / kClockEaseDivisor;
    }
    ++snapshotCount_;
    if (s.serverTimeMs >= neutralDragonTime_ && (!s.neutralDragon || inWorld(s.neutralDragon->pos))) {
        neutralDragonTime_ = s.serverTimeMs;
        neutralDragon_ = s.neutralDragon;
    }
    for (const PlayerState& ps : s.players) {
        if (ps.player == self_) {
            const SentMark& m = sent_[ps.sequence & (kSentMarks - 1)];
            if (m.sequence == ps.sequence && now_ >= m.atMs) {
                const double rtt = static_cast<double>(now_ - m.atMs);
                rttMs_ = rttMs_ < 0 ? rtt : rttMs_ + (rtt - rttMs_) * kRttSmoothing;
            }
            continue;
        }
        if (!roster_.count(ps.player) || !inWorld(ps.pos))
            continue;
        auto& buf = buffers_[ps.player];
        if (!buf.empty() && s.serverTimeMs <= buf.back().serverTimeMs)
            continue; // out of order (unreliable channel)
        buf.push_back({s.serverTimeMs, ps});
        while (buf.size() > options_.maxBufferedStates)
            buf.pop_front();
    }
}

CountdownKind MatchClient::countdown(uint64_t nowMs, uint32_t& remainingMs) const {
    remainingMs = 0;
    if (countdownKind_ == CountdownKind::None || nowMs < countdownAtMs_ || nowMs - countdownAtMs_ > 2000)
        return CountdownKind::None;
    const uint64_t el = nowMs - countdownAtMs_;
    remainingMs = el >= countdownMs_ ? 0 : static_cast<uint32_t>(countdownMs_ - el);
    return countdownKind_;
}

uint32_t MatchClient::serverTimeAt(uint64_t localNowMs) const {
    return static_cast<uint32_t>(static_cast<int64_t>(localNowMs) + clockOffset_);
}

size_t MatchClient::bufferedStates(PlayerId id) const {
    auto it = buffers_.find(id);
    return it == buffers_.end() ? 0 : it->second.size();
}

bool MatchClient::newestSample(PlayerId id, PlayerState& out, uint32_t& serverTimeMs) const {
    auto it = buffers_.find(id);
    if (it == buffers_.end() || it->second.empty())
        return false;
    out = it->second.back().state;
    serverTimeMs = it->second.back().serverTimeMs;
    return true;
}

bool MatchClient::remoteState(PlayerId id, uint64_t localNowMs, PlayerState& out) const {
    auto it = buffers_.find(id);
    if (it == buffers_.end() || it->second.empty() || !haveClock_)
        return false;
    const auto& buf = it->second;
    const int64_t renderTime = static_cast<int64_t>(serverTimeAt(localNowMs)) - options_.interpolationDelayMs;
    const auto toTime = [](const Sample& s) { return static_cast<int64_t>(s.serverTimeMs); };

    if (renderTime <= toTime(buf.front())) {
        out = buf.front().state;
        return true;
    }
    if (renderTime >= toTime(buf.back())) {
        out = buf.back().state; // no extrapolation: hold the newest state
        return true;
    }
    for (size_t i = 1; i < buf.size(); ++i) {
        if (renderTime > toTime(buf[i]))
            continue;
        const Sample& a = buf[i - 1];
        const Sample& b = buf[i];
        const float span = static_cast<float>(toTime(b) - toTime(a));
        const float t = span > 0 ? static_cast<float>(renderTime - toTime(a)) / span : 1.0f;
        out = t < 0.5f ? a.state : b.state; // discrete fields: animation id, weapons, mounted
        for (int k = 0; k < 3; ++k) {
            out.pos[k] = lerp(a.state.pos[k], b.state.pos[k], t);
            out.vel[k] = lerp(a.state.vel[k], b.state.vel[k], t);
        }
        out.yaw = lerpAngle(a.state.yaw, b.state.yaw, t);
        out.animTime = a.state.animId == b.state.animId ? lerp(a.state.animTime, b.state.animTime, t) : out.animTime;
        out.upperAnimTime = a.state.upperAnimId == b.state.upperAnimId
                                ? lerp(a.state.upperAnimTime, b.state.upperAnimTime, t)
                                : out.upperAnimTime;
        return true;
    }
    out = buf.back().state;
    return true;
}

} // namespace drakan::net
