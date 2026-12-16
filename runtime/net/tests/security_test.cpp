// Hostile input (docs/reference/netcode.md "Security"): random, truncated and mutated datagrams against every decoder
// and against a running MatchServer, player id range checks, text cleaning, the wrong-password budget, the rate limits
// on rebroadcast messages (map votes, co-op relays) and on log lines about refused claims. Over real UDP: the v17
// cookie handshake (no peer and no reply larger than the request for a source that does not echo its cookie).
#include "TestUtil.h"

#if DRAKAN_NET_HAVE_UDP
#include "net/UdpTransport.h"

#include <chrono>
#include <thread>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#endif

#include <random>
#include <string>

using namespace drakan::net;
using namespace drakan::net::test;

namespace {

// A hand-driven peer on the loopback network: sends whatever bytes it is given, records the type of every message the
// server sends it.
struct RawPeer {
    std::unique_ptr<LoopbackTransport> t;
    PeerId peer = kInvalidPeer;
    bool connected = false;
    bool rejected = false;
    std::string rejectText;
    std::vector<MsgType> got;

    RawPeer(Rig& rig) : t(rig.net.createTransport()) {
        peer = t->connect("127.0.0.1", kPort);
        CHECK(peer != kInvalidPeer);
    }
    void pump() {
        TransportEvent ev;
        while (t->poll(ev)) {
            if (ev.type == TransportEventType::Connected)
                connected = true;
            if (ev.type != TransportEventType::Message)
                continue;
            MsgType type;
            if (!peekType(ev.data.data(), ev.data.size(), type))
                continue;
            got.push_back(type);
            Reject r;
            if (type == MsgType::Reject && decode(ev.data, r)) {
                rejected = true;
                rejectText = r.message;
            }
        }
    }
    void send(const std::vector<uint8_t>& bytes, Channel ch = Channel::Reliable) { t->send(peer, ch, bytes); }
    size_t count(MsgType type) const {
        size_t n = 0;
        for (MsgType g : got)
            n += g == type ? 1 : 0;
        return n;
    }
};

// Steps the rig and the raw peers together.
void run(Rig& rig, std::vector<RawPeer*> raws, uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 10) {
        rig.run(10);
        for (RawPeer* r : raws)
            r->pump();
    }
}

void hello(RawPeer& r, const std::string& name, const std::string& password = "") {
    Hello h;
    h.name = name;
    h.password = password;
    r.send(encode(h));
}

// One valid encoding of every message type (the fuzzers mutate these).
std::vector<std::vector<uint8_t>> samples() {
    std::vector<std::vector<uint8_t>> s;
    Hello h;
    h.name = "Rynn";
    s.push_back(encode(h));
    Welcome w;
    w.player = 1;
    s.push_back(encode(w));
    s.push_back(encode(Reject{}));
    s.push_back(encode(MatchConfigMsg{}));
    s.push_back(encode(PhaseChange{}));
    PlayerState ps;
    ps.player = 1;
    s.push_back(encode(ps));
    Snapshot snap;
    snap.players.resize(3);
    snap.neutralDragon.emplace();
    s.push_back(encode(snap));
    Hit hit;
    hit.victim = 2;
    hit.damage = 5;
    s.push_back(encode(hit));
    s.push_back(encode(Death{2, 1, 0}));
    s.push_back(encode(Respawn{}));
    Chat chat;
    chat.text = "hello";
    s.push_back(encode(chat));
    s.push_back(encode(Score{}));
    PlayerJoin pj;
    pj.player = 1;
    pj.name = "A";
    s.push_back(encode(pj));
    s.push_back(encode(PlayerLeave{1}));
    s.push_back(encode(LoadDone{}));
    s.push_back(encode(Ready{}));
    s.push_back(encode(Query{}));
    ServerInfo si;
    si.name = "x";
    s.push_back(encode(si));
    s.push_back(encode(CoopAuthority{}));
    CoopCreatures cc;
    cc.creatures.resize(5);
    s.push_back(encode(cc));
    for (uint8_t k = kCoopKindMin; k <= kCoopKindMax; ++k) {
        CoopEvent e;
        e.kind = static_cast<CoopKind>(k);
        s.push_back(encode(e));
    }
    s.push_back(encode(LevelChange{}));
    s.push_back(encode(PickupClaim{}));
    s.push_back(encode(PickupState{}));
    Status st;
    st.pings.push_back({1, 20, 0});
    s.push_back(encode(st));
    s.push_back(encode(StatusEcho{}));
    s.push_back(encode(Kick{1}));
    s.push_back(encode(SetCharacter{}));
    Vitals v;
    v.entries.resize(1);
    s.push_back(encode(v));
    s.push_back(encode(ResultsAction{ResultsChoice::Rematch}));
    s.push_back(encode(MapVote{}));
    MapVoteState mv;
    mv.candidates = {"a", "b"};
    mv.tally = {1, 0};
    s.push_back(encode(mv));
    Hello hm;
    hm.name = "Modder";
    hm.mods = {"ootf", "pack-two"};
    s.push_back(encode(hm));
    MatchConfigMsg mc;
    mc.config.allowedCharacters = {0x0e88, 0x16bf};
    mc.config.campaign = "ootf";
    s.push_back(encode(mc));
    SaveChunk sc;
    sc.total = 2000;
    sc.offset = 0;
    sc.level = "Level 1A - Surdana";
    sc.label = "Surdana";
    sc.data.assign(1024, 0x5a);
    s.push_back(encode(sc));
    sc.offset = 1024;
    sc.data.assign(976, 0x5b);
    s.push_back(encode(sc));
    return s;
}

// Random, truncated and mutated bytes into every decoder (no crash, no read past the end; ASan/UBSan builds see it).
template <class T>
void decodeAny(const std::vector<uint8_t>& b) {
    T out;
    decode(b, out);
}
void decodeAll(const std::vector<uint8_t>& b) {
    decodeAny<Hello>(b);
    decodeAny<Welcome>(b);
    decodeAny<Reject>(b);
    decodeAny<MatchConfigMsg>(b);
    decodeAny<PhaseChange>(b);
    decodeAny<PlayerState>(b);
    decodeAny<Snapshot>(b);
    decodeAny<Hit>(b);
    decodeAny<Death>(b);
    decodeAny<Respawn>(b);
    decodeAny<Chat>(b);
    decodeAny<Score>(b);
    decodeAny<PlayerJoin>(b);
    decodeAny<PlayerLeave>(b);
    decodeAny<LoadDone>(b);
    decodeAny<Ready>(b);
    decodeAny<Query>(b);
    decodeAny<ServerInfo>(b);
    decodeAny<CoopAuthority>(b);
    decodeAny<CoopCreatures>(b);
    decodeAny<CoopEvent>(b);
    decodeAny<LevelChange>(b);
    decodeAny<PickupClaim>(b);
    decodeAny<PickupState>(b);
    decodeAny<Status>(b);
    decodeAny<StatusEcho>(b);
    decodeAny<Kick>(b);
    decodeAny<SetCharacter>(b);
    decodeAny<Vitals>(b);
    decodeAny<ResultsAction>(b);
    decodeAny<MapVote>(b);
    decodeAny<MapVoteState>(b);
    decodeAny<SaveChunk>(b);
}

std::vector<uint8_t> mutate(std::vector<uint8_t> b, std::mt19937& rng) {
    const int op = static_cast<int>(rng() % 4);
    if (op == 0 && !b.empty())
        b.resize(rng() % b.size()); // truncated
    else if (op == 1 && !b.empty())
        for (int i = 0, n = 1 + static_cast<int>(rng() % 4); i < n; ++i)
            b[rng() % b.size()] = static_cast<uint8_t>(rng()); // flipped bytes (lengths, counts, ids, enums)
    else if (op == 2)
        for (int i = 0, n = 1 + static_cast<int>(rng() % 64); i < n; ++i)
            b.push_back(static_cast<uint8_t>(rng())); // trailing junk
    else if (b.size() > 1)
        for (size_t i = 1; i < b.size(); ++i)
            b[i] = 0xff; // every length and count at its maximum
    return b;
}

void fuzzDecoders() {
    std::mt19937 rng(1234);
    const auto base = samples();
    for (const auto& s : base) {
        decodeAll(s);
        for (int i = 0; i < 400; ++i)
            decodeAll(mutate(s, rng));
    }
    for (int i = 0; i < 20000; ++i) { // pure noise with a plausible type byte
        std::vector<uint8_t> b(rng() % 300);
        for (auto& x : b)
            x = static_cast<uint8_t>(rng());
        if (!b.empty())
            b[0] = static_cast<uint8_t>(1 + rng() % 40);
        decodeAll(b);
    }
    // A string length or element count past the end never allocates for it.
    ByteWriter w;
    w.u16(0xffff);
    ByteReader r(w.bytes().data(), w.bytes().size());
    CHECK(r.str(0xffff).empty() && !r.ok());
}

void playerIdsChecked() {
    const auto fails = [](auto msg) {
        decltype(msg) out;
        return !decode(encode(msg), out);
    };
    PlayerJoin pj;
    pj.name = "A";
    pj.player = 0;
    CHECK(fails(pj));
    pj.player = kMaxPlayers + 1;
    CHECK(fails(pj));
    CHECK(fails(PlayerLeave{0}) && fails(PlayerLeave{200}));
    CHECK(fails(Death{0, 1, 0}) && fails(Death{1, 99, 0}));
    Hit h;
    h.attacker = 200;
    h.victim = 1;
    CHECK(fails(h));
    Chat c;
    c.player = 17;
    CHECK(fails(c));
    Respawn rs;
    rs.player = 255;
    CHECK(fails(rs));
    PlayerState ps;
    ps.player = 20;
    CHECK(fails(ps));
    Vitals v;
    v.entries.push_back(PlayerVitals{});
    v.entries[0].player = 40;
    CHECK(fails(v));
    Ready rd;
    rd.player = 99;
    CHECK(fails(rd));
    Score sc;
    sc.player = 17;
    CHECK(fails(sc));
    c.player = 0; // a system line
    Chat back;
    CHECK(decode(encode(c), back));
}

void textCleaning() {
    CHECK(cleanText("plain text") == "plain text");
    CHECK(cleanText("a\x1b[2Jb\r\n\x7f") == "a[2Jb");
    CHECK(cleanText("x\xc2\x9b"
                    "31mred") == "x31mred");                                              // C1 CSI in UTF-8
    CHECK(cleanText("caf\xc3\xa9 \xc2\xa0 \xc3\x84") == "caf\xc3\xa9 \xc2\xa0 \xc3\x84"); // real letters stay
    CHECK(isControlText("\x03") && isControlText("a\xc2\x85") && !isControlText("Rynn \xc3\xa9"));
}

// Garbage from a peer at every stage of the handshake and in play: the server survives and still serves a real player.
void fuzzServer() {
    ServerOptions o;
    o.config.mode = MatchMode::Deathmatch;
    o.config.maxPlayers = 8;
    Rig rig(o);
    MatchClient& good = rig.addClient("Good");
    RawPeer pre(rig); // never says Hello
    RawPeer bad(rig);
    run(rig, {&pre, &bad}, 50);
    hello(bad, "Bad");
    run(rig, {&pre, &bad}, 100);
    CHECK(good.connected() && bad.count(MsgType::Welcome) == 1);
    CHECK(rig.server->startMatch(rig.now));
    run(rig, {&pre, &bad}, 100);
    good.sendLoadDone();
    run(rig, {&pre, &bad}, 200);

    std::mt19937 rng(99);
    const auto base = samples();
    for (int round = 0; round < 3000; ++round) {
        const auto b = mutate(base[rng() % base.size()], rng);
        bad.send(b, rng() % 2 ? Channel::Reliable : Channel::Unreliable);
        pre.send(b);
        if (round % 50 == 0)
            run(rig, {&pre, &bad}, 10);
    }
    run(rig, {&pre, &bad}, 500);
    CHECK(good.connected());
    good.sendChat("still here");
    run(rig, {&pre, &bad}, 100);
    bool heard = false;
    for (const auto& e : collect(good))
        if (const auto* c = std::get_if<Chat>(&e))
            heard = heard || c->text == "still here";
    CHECK(heard);
    CHECK(rig.server->players().size() <= 2);
}

void hostileNamesAndChat() {
    Rig rig;
    RawPeer esc(rig);
    run(rig, {&esc}, 50);
    hello(esc, "Evil\xc2\x9b"
               "2J"); // a C1 escape that a UTF-8 terminal may obey
    run(rig, {&esc}, 100);
    CHECK(esc.rejected && rig.server->players().empty());

    MatchClient& a = rig.addClient("A");
    MatchClient& b = rig.addClient("B");
    rig.run(200);
    a.sendChat("hi\x1b]0;owned\x07 there\xc2\x9b");
    rig.run(100);
    bool clean = false;
    for (const auto& e : collect(b))
        if (const auto* c = std::get_if<Chat>(&e))
            clean = c->text == "hi]0;owned there";
    CHECK(clean);
}

void passwordBudget() {
    ServerOptions o;
    o.password = "s3cret";
    o.passwordAttempts = 3;
    o.passwordRetryMs = 5000;
    Rig rig(o);
    const auto attempt = [&](const std::string& pw) {
        RawPeer p(rig);
        run(rig, {&p}, 30);
        hello(p, "Guesser", pw);
        run(rig, {&p}, 50);
        return p.rejected ? p.rejectText : std::string("joined");
    };
    CHECK(attempt("s3cre") == "wrong password"); // a prefix is not the password
    CHECK(attempt("s3cret!") == "wrong password");
    CHECK(attempt("") == "wrong password");
    // The budget is spent: even the right password is not looked at now.
    CHECK(attempt("s3cret").find("too many") != std::string::npos);
    rig.run(5200); // one attempt earned back
    CHECK(attempt("s3cret") == "joined");
    CHECK(rig.server->players().size() == 1);
}

// Every map vote is rebroadcast to everybody: a client voting in a loop is budgeted like chat.
void voteFlood() {
    ServerOptions o;
    o.config.level = "alpha";
    o.config.fragLimit = 0;
    o.config.timeLimitSec = 0;
    o.resultsDurationMs = 60000;
    for (const char* n : {"alpha", "beta", "gamma"}) {
        ArenaDef a;
        a.id = a.name = n;
        a.deathmatch = a.teamDeathmatch = true;
        a.maxPlayers = 8;
        a.startHealth = 100;
        a.spawns.resize(2);
        o.rotation.push_back(a);
    }
    o.hasArena = true;
    o.arena = o.rotation[0];
    Rig rig(o);
    MatchClient& a = rig.addClient("A");
    RawPeer watcher(rig);
    run(rig, {&watcher}, 50);
    hello(watcher, "Watcher");
    run(rig, {&watcher}, 100);
    CHECK(rig.server->startMatch(rig.now));
    run(rig, {&watcher}, 100);
    a.sendLoadDone();
    watcher.send(encode(LoadDone{}));
    run(rig, {&watcher}, 200);
    rig.server->endMatch(rig.now);
    run(rig, {&watcher}, 100);
    CHECK(a.phase() == MatchPhase::Results);
    const size_t before = watcher.count(MsgType::MapVoteState);
    for (int i = 0; i < 500; ++i)
        CHECK(a.sendMapVote(static_cast<uint8_t>(i % 2)));
    run(rig, {&watcher}, 100);
    const size_t relayed = watcher.count(MsgType::MapVoteState) - before;
    CHECK(relayed >= 1 && relayed <= o.lobbyMsgBurst + 1);
}

// A co-op guest flooding object events: what reaches the others is bounded by the relay budget.
void coopRelayFlood() {
    ServerOptions o;
    o.config.mode = MatchMode::Coop;
    o.config.level = "Level 1A - Surdana";
    o.coopRelayBurst = 100;
    o.coopRelayPerSec = 50.0f;
    Rig rig(o);
    MatchClient& host = rig.addClient("Host");
    rig.run(100);
    MatchClient& guest = rig.addClient("Guest");
    rig.run(100);
    CHECK(rig.server->startMatch(rig.now));
    rig.run(100);
    host.sendLoadDone();
    guest.sendLoadDone();
    rig.run(200);
    CHECK(rig.server->phase() == MatchPhase::Playing);
    collect(host);
    CoopEvent e;
    e.kind = CoopKind::ObjMsg;
    e.key = 7;
    for (int i = 0; i < 2000; ++i)
        guest.sendCoopEvent(e);
    rig.run(1000);
    size_t got = 0;
    for (const auto& ev : collect(host))
        got += std::holds_alternative<CoopEvent>(ev) ? 1 : 0;
    CHECK(got >= 100 && got <= 100 + 60); // the burst plus about a second of refill
}

// Refused hit claims in a loop: the server logs a bounded number of lines about them.
void logFlood() {
    ServerOptions o;
    o.config.fragLimit = 0;
    o.config.timeLimitSec = 0;
    o.maxHitRange = 1.0f;
    o.respawnProtectionMs = 0;
    Rig rig(o);
    size_t lines = 0;
    rig.server->onLog = [&](const std::string& s) { lines += s.find("hit rejected") != std::string::npos ? 1 : 0; };
    MatchClient& a = rig.addClient("A");
    MatchClient& b = rig.addClient("B");
    rig.run(100);
    CHECK(rig.server->startMatch(rig.now));
    rig.run(100);
    a.sendLoadDone();
    b.sendLoadDone();
    rig.run(200);
    for (int i = 0; i < 3000; ++i)
        a.sendHit(b.playerId(), 0, 5);
    rig.run(1000);
    CHECK(rig.server->stats().hitsRejected >= 3000);
    CHECK(lines <= 25);
}

// v18 save uploads: only the co-op world owner, within the size and count budget; slices out of order drop the sender.
void saveUploads() {
    ServerOptions o;
    o.config.mode = MatchMode::Coop;
    o.config.level = "Level 1A - Surdana";
    o.serverSaves = true;
    o.saveBurst = 2;
    o.saveRetryMs = 10000;
    Rig rig(o);
    std::vector<UploadedSave> got;
    rig.server->onSaveUploaded = [&](const UploadedSave& u) { got.push_back(u); };
    MatchClient& owner = rig.addClient("Owner");
    rig.run(100);
    MatchClient& guest = rig.addClient("Guest");
    rig.run(100);
    CHECK(rig.server->coopAuthority() == owner.playerId());
    CHECK(owner.config().serverSaves && guest.config().serverSaves); // v19: the game uploads only then
    CHECK(rig.server->startMatch(rig.now));
    rig.run(100);
    owner.sendLoadDone();
    guest.sendLoadDone();
    rig.run(200);
    CHECK(rig.server->phase() == MatchPhase::Playing);
    std::vector<uint8_t> blob(5000);
    for (size_t i = 0; i < blob.size(); ++i)
        blob[i] = static_cast<uint8_t>(i * 7);
    // A guest is not the world owner: refused, but not dropped (a migration race looks the same).
    CHECK(guest.uploadSave("Level 1A - Surdana", "x", blob));
    rig.run(200);
    CHECK(got.empty() && rig.server->stats().savesRefused >= 5 && guest.connected());
    CHECK(owner.uploadSave("Level 1A - Surdana", "Surdana 12:00", blob));
    rig.run(200);
    CHECK(got.size() == 1 && got[0].data == blob && got[0].level == "Level 1A - Surdana" &&
          got[0].player == owner.playerId());
    // The budget: two saves, then one more every saveRetryMs.
    for (int i = 0; i < 3; ++i) {
        CHECK(owner.uploadSave("Level 1A - Surdana", "again", blob));
        rig.run(100);
    }
    CHECK(got.size() == 2 && owner.connected());
    rig.run(10000);
    CHECK(owner.uploadSave("Level 1A - Surdana", "later", blob));
    rig.run(200);
    CHECK(got.size() == 3);
    // Too large is refused by the client and could not even be described on the wire.
    CHECK(!owner.uploadSave("L", "big", std::vector<uint8_t>(kMaxSaveBytes + 1, 1)));

    // Server saves off: dropped quietly.
    {
        ServerOptions off = o;
        off.serverSaves = false;
        Rig r2(off);
        size_t n = 0;
        r2.server->onSaveUploaded = [&](const UploadedSave&) { ++n; };
        MatchClient& a = r2.addClient("A");
        r2.run(100);
        CHECK(!a.config().serverSaves);
        // A host's config cannot claim server saves: the server stamps its own setting.
        MatchConfigData claim = off.config;
        claim.serverSaves = true;
        CHECK(r2.server->setConfig(claim));
        r2.run(100);
        CHECK(!a.config().serverSaves && !r2.server->options().config.serverSaves);
        CHECK(r2.server->startMatch(r2.now));
        r2.run(100);
        a.sendLoadDone();
        r2.run(200);
        CHECK(a.uploadSave("L", "x", blob));
        r2.run(200);
        CHECK(n == 0 && a.connected() && r2.server->stats().savesRefused > 0);
    }

    // A raw world owner sending slices out of order is removed.
    {
        Rig r3(o);
        RawPeer raw(r3);
        run(r3, {&raw}, 50);
        hello(raw, "Raw");
        run(r3, {&raw}, 100);
        CHECK(r3.server->players().size() == 1);
        CHECK(r3.server->startMatch(r3.now));
        run(r3, {&raw}, 100);
        raw.send(encode(LoadDone{}));
        run(r3, {&raw}, 200);
        CHECK(r3.server->phase() == MatchPhase::Playing);
        SaveChunk c;
        c.total = 3000;
        c.offset = 0;
        c.data.assign(1000, 1);
        raw.send(encode(c));
        c.offset = 2000; // skips 1000..1999
        raw.send(encode(c));
        run(r3, {&raw}, 100);
        CHECK(raw.rejected && r3.server->players().empty());
    }
    // A malformed slice (a claimed length past the data) is abuse too.
    {
        Rig r4(o);
        RawPeer raw(r4);
        run(r4, {&raw}, 50);
        hello(raw, "Raw");
        run(r4, {&raw}, 100);
        CHECK(r4.server->startMatch(r4.now));
        run(r4, {&raw}, 100);
        raw.send(encode(LoadDone{}));
        run(r4, {&raw}, 200);
        SaveChunk c;
        c.total = 100;
        c.data.assign(100, 1);
        std::vector<uint8_t> b = encode(c);
        b.resize(b.size() - 10);
        raw.send(b);
        run(r4, {&raw}, 100);
        CHECK(raw.rejected && r4.server->players().empty());
    }
}

// v18 required mod packs: a Hello without one is refused naming it; the ids compare without case.
void requiredMods() {
    ServerOptions o;
    o.requiredMods = {"ootf", "big-pack"};
    Rig rig(o);
    MatchClient& none = rig.addClient("None");
    rig.run(200);
    CHECK(none.rejected() && none.rejectInfo().reason == RejectReason::MissingMods);
    CHECK(none.rejectInfo().message.find("ootf") != std::string::npos &&
          none.rejectInfo().message.find("big-pack") != std::string::npos);
    ClientOptions co;
    co.name = "Has";
    co.mods = {"OOTF", "Big-Pack", "extra"};
    rig.clientTransports.push_back(rig.net.createTransport());
    rig.clients.push_back(std::make_unique<MatchClient>(*rig.clientTransports.back(), co));
    CHECK(rig.clients.back()->connect("127.0.0.1", kPort, rig.now));
    rig.run(200);
    CHECK(rig.clients.back()->connected());
}

#if DRAKAN_NET_HAVE_UDP
#ifdef _WIN32
using Sock = SOCKET;
void closeSock(Sock s) {
    closesocket(s);
}
#else
using Sock = int;
void closeSock(Sock s) {
    close(s);
}
#endif

// Raw datagrams at a listening UdpTransport: the v17 handshake keeps a source that does not echo its cookie out.
void cookieHandshake() {
    UdpTransport server;
    if (!server.available() || !server.listen(0))
        return;
    Sock s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    CHECK(s != static_cast<Sock>(-1));
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(server.localPort());
    inet_pton(AF_INET, "127.0.0.1", &to.sin_addr);
    const auto sendRaw = [&](std::vector<uint8_t> b) {
        ::sendto(s, reinterpret_cast<const char*>(b.data()), static_cast<int>(b.size()), 0,
                 reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    };
    const auto pumpFor = [&](int ms, int& connected, std::vector<std::vector<uint8_t>>& replies) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < end) {
            TransportEvent ev;
            while (server.poll(ev))
                connected += ev.type == TransportEventType::Connected ? 1 : 0;
            uint8_t buf[2048];
            for (;;) {
                const int n = static_cast<int>(::recv(s, reinterpret_cast<char*>(buf), sizeof buf, 0));
                if (n <= 0)
                    break;
                replies.emplace_back(buf, buf + n);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };
    int connected = 0;
    std::vector<std::vector<uint8_t>> replies;
    sendRaw({'D', 'K', 1}); // a v16 Connect: ignored
    pumpFor(100, connected, replies);
    CHECK(connected == 0 && replies.empty());

    sendRaw({'D', 'K', 1, 0, 0, 0, 0, 0, 0, 0, 0}); // v17 Connect: a Challenge no larger than the request
    pumpFor(100, connected, replies);
    CHECK(connected == 0 && replies.size() == 1 && replies[0].size() == 11 && replies[0][2] == 9);
    const std::vector<uint8_t> challenge = replies[0];

    std::vector<uint8_t> wrong = challenge;
    wrong[2] = 10;
    wrong[5] ^= 0x40; // a guessed cookie
    sendRaw(wrong);
    sendRaw({'D', 'K', 6, 1, 0, 0, 0}); // an Ack or a reliable packet from an address that is no peer
    sendRaw({'D', 'K', 5, 1, 0, 0, 0, 1});
    replies.clear();
    pumpFor(100, connected, replies);
    CHECK(connected == 0 && replies.empty());

    std::vector<uint8_t> right = challenge;
    right[2] = 10; // ConnectResponse with the cookie
    sendRaw(right);
    pumpFor(100, connected, replies);
    CHECK(connected == 1 && replies.size() == 1 && replies[0].size() == 3 && replies[0][2] == 2); // ConnectAck

    // A peer that sends keep-alives but never acknowledges a reliable packet is dropped once the oldest unacknowledged
    // packet is the link timeout old (it would otherwise be sent the whole window every 150 ms for ever).
    PeerId peer = kInvalidPeer;
    {
        TransportEvent ev;
        while (server.poll(ev)) {
        }
    }
    int disconnected = 0;
    {
        const std::vector<uint8_t> msg(1000, 0x42);
        const auto start = std::chrono::steady_clock::now();
        size_t resent = 0;
        bool queued = false;
        while (std::chrono::steady_clock::now() - start < std::chrono::seconds(13) && !disconnected) {
            TransportEvent ev;
            while (server.poll(ev)) {
                if (ev.type == TransportEventType::Disconnected)
                    ++disconnected;
            }
            if (!queued) {
                // UdpTransport numbers its peers from 1: the only peer is ours.
                peer = 1;
                for (int i = 0; i < 64; ++i)
                    CHECK(server.send(peer, Channel::Reliable, msg));
                queued = true;
            }
            sendRaw({'D', 'K', 6, 1, 0, 0, 0}); // "I expect sequence 1": a keep-alive that acknowledges nothing
            uint8_t buf[2048];
            while (::recv(s, reinterpret_cast<char*>(buf), sizeof buf, 0) > 0)
                ++resent;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        CHECK(disconnected == 1 && resent > 64);
        CHECK(!server.send(peer, Channel::Reliable, msg));
    }

    // Discovery: an unpadded Query (as small as 9 bytes) gets no answer; a padded one gets an answer no larger.
    server.setQueryResponder([](const std::vector<uint8_t>& req) {
        Query q;
        if (!decode(req, q))
            return std::vector<uint8_t>{};
        ServerInfo i;
        i.token = q.token;
        i.name = std::string(kMaxServerNameLength, 'n');
        i.level = std::string(kMaxLevelLength, 'l');
        i.mods = std::string(kMaxModsLength, 'm');
        return encode(i);
    });
    std::vector<uint8_t> query = {'D', 'K', 7};
    const auto body = encode(Query{kProtocolVersion, 77});
    query.insert(query.end(), body.begin(), body.end());
    replies.clear();
    sendRaw(query);
    pumpFor(100, connected, replies);
    CHECK(replies.empty());
    query.resize(256);
    sendRaw(query);
    pumpFor(100, connected, replies);
    CHECK(replies.size() == 1 && replies[0][2] == 8 && replies[0].size() <= query.size());
    closeSock(s);
}
#endif

} // namespace

int main() {
    fuzzDecoders();
    playerIdsChecked();
    textCleaning();
    fuzzServer();
    hostileNamesAndChat();
    passwordBudget();
    voteFlood();
    coopRelayFlood();
    logFlood();
    saveUploads();
    requiredMods();
#if DRAKAN_NET_HAVE_UDP
    cookieHandshake();
#endif
    std::puts("net_security_test ok");
    return 0;
}
