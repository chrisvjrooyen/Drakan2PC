// Long-running hostile-input harness (docs/reference/netcode.md "Security", "Fuzzing"). Every surface that reads bytes
// from the network or from files a server reads is fed random, mutated and spliced input until time is up:
//   decoders   every protocol message decoder
//   server     a MatchServer (deathmatch, team, co-op with server saves and a launch save, arena with pickups) with a
//              hostile player (the co-op world owner) and a peer that never said Hello, next to an honest client
//   client     a MatchClient whose server is hostile (a valid Welcome, then anything)
//   udp        raw datagrams at a listening UdpTransport (the handshake, reliability and discovery layer)
//   zip        mod pack archives (the zip directory reader, inflate, the manifest parsers, the mods folder scan)
//   text       server.ini, mp_maps.ini and game mode texts
//   saves      .dsave files through SaveStore::import and list
//   bundle     a co-op save bundle from a hostile server (hle::saves::unpack and its SRSC container checks)
// The server, client and udp targets also check that an honest party still works afterwards.
//
//   net_fuzz_test                       ~2 s, the ctest run
//   net_fuzz_test --seconds 600 --seed 7 [--target zip]
// Build it with -fsanitize=address,undefined (or /fsanitize=address) for the runs that count.
#include "ModFolder.h"
#include "SaveStore.h"
#include "TestUtil.h"
#include "hle/ModPack.h"
#include "hle/SaveBundle.h"
#include "net/ArenaMaps.h"
#include "net/GameModes.h"
#include "net/ServerConfig.h"

#if DRAKAN_NET_HAVE_UDP
#include "net/UdpTransport.h"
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

#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <string>

using namespace drakan::net;
using namespace drakan::net::test;
namespace fs = std::filesystem;

namespace {

using Bytes = std::vector<uint8_t>;
using Rng = std::mt19937_64;

size_t below(Rng& rng, size_t n) {
    return n ? static_cast<size_t>(rng() % n) : 0;
}

// ---- mutation ------------------------------------------------------------------------------------------------------
const uint8_t kInteresting[] = {0, 1, 2, 0x7f, 0x80, 0xfe, 0xff, 16, 17, 32, 33, 64, 65};

Bytes mutate(Bytes b, Rng& rng, const std::vector<Bytes>* splice = nullptr) {
    for (size_t round = 0, rounds = 1 + below(rng, 4); round < rounds; ++round) {
        switch (below(rng, 10)) {
            case 0:
                if (!b.empty())
                    b.resize(below(rng, b.size()));
                break;
            case 1:
                for (size_t i = 0, n = 1 + below(rng, 4); i < n && !b.empty(); ++i)
                    b[below(rng, b.size())] = static_cast<uint8_t>(rng());
                break;
            case 2:
                for (size_t i = 0, n = 1 + below(rng, 4); i < n && !b.empty(); ++i)
                    b[below(rng, b.size())] = kInteresting[below(rng, sizeof kInteresting)];
                break;
            case 3: // a 16 or 32 bit field at an extreme
                if (b.size() >= 4) {
                    const size_t at = below(rng, b.size() - 3);
                    const uint32_t v = below(rng, 2) ? 0xffffffffu : (below(rng, 2) ? 0x80000000u : 0x0000ffffu);
                    std::memcpy(b.data() + at, &v, below(rng, 2) ? 2 : 4);
                }
                break;
            case 4:
                for (size_t i = 0, n = 1 + below(rng, 64); i < n; ++i)
                    b.insert(b.begin() + static_cast<std::ptrdiff_t>(below(rng, b.size() + 1)),
                             static_cast<uint8_t>(rng()));
                break;
            case 5: // a range repeated
                if (!b.empty()) {
                    const size_t at = below(rng, b.size()), len = 1 + below(rng, std::min<size_t>(b.size() - at, 64));
                    const Bytes part(b.begin() + static_cast<std::ptrdiff_t>(at),
                                     b.begin() + static_cast<std::ptrdiff_t>(at + len));
                    b.insert(b.begin() + static_cast<std::ptrdiff_t>(below(rng, b.size() + 1)), part.begin(),
                             part.end());
                }
                break;
            case 6:
                if (b.size() > 1)
                    b.erase(b.begin() + static_cast<std::ptrdiff_t>(below(rng, b.size())));
                break;
            case 7: // spliced with another sample
                if (splice && !splice->empty()) {
                    const Bytes& o = (*splice)[below(rng, splice->size())];
                    const size_t cut = below(rng, b.size() + 1), from = below(rng, o.size() + 1);
                    b.resize(cut);
                    b.insert(b.end(), o.begin() + static_cast<std::ptrdiff_t>(from), o.end());
                }
                break;
            case 8:
                for (size_t i = 1; i < b.size(); ++i)
                    if (below(rng, 4) == 0)
                        b[i] = 0xff;
                break;
            default:
                if (!b.empty())
                    b[below(rng, b.size())] ^= static_cast<uint8_t>(1u << below(rng, 8));
                break;
        }
    }
    return b;
}

// ---- protocol samples ----------------------------------------------------------------------------------------------
std::vector<Bytes> clientSamples() { // what a client sends a server
    std::vector<Bytes> s;
    PlayerState ps;
    ps.player = 1;
    ps.pos[0] = 100;
    ps.mounted = true;
    s.push_back(encode(ps));
    Hit hit;
    hit.victim = 2;
    hit.damage = 5;
    s.push_back(encode(hit));
    s.push_back(encode(Chat{0, "hello"}));
    s.push_back(encode(Ready{0, true}));
    s.push_back(encode(LoadDone{}));
    CoopCreatures cc;
    cc.creatures.resize(3);
    s.push_back(encode(cc));
    for (uint8_t k = kCoopKindMin; k <= kCoopKindMax; ++k) {
        CoopEvent e;
        e.kind = static_cast<CoopKind>(k);
        e.player = 2;
        e.value = 5;
        s.push_back(encode(e));
    }
    CoopEvent spew;
    spew.kind = CoopKind::ObjMsg;
    spew.msgType = kCoopChestSpew;
    s.push_back(encode(spew));
    s.push_back(encode(LevelChange{}));
    s.push_back(encode(PickupClaim{0}));
    s.push_back(encode(PickupClaim{kReleaseDragon}));
    s.push_back(encode(StatusEcho{5}));
    s.push_back(encode(Kick{2}));
    s.push_back(encode(SetCharacter{0x0e88}));
    Vitals v;
    v.entries.resize(1);
    s.push_back(encode(v));
    s.push_back(encode(ResultsAction{ResultsChoice::Rematch}));
    s.push_back(encode(ResultsAction{ResultsChoice::NextMap}));
    s.push_back(encode(MapVote{0}));
    s.push_back(encode(MapVote{kNoVote}));
    SaveChunk sc;
    sc.total = 3000;
    sc.level = "Level 1A - Surdana";
    sc.label = "x";
    sc.data.assign(1024, 0x5a);
    s.push_back(encode(sc));
    sc.offset = 1024;
    s.push_back(encode(sc));
    sc.offset = 2048;
    sc.data.assign(952, 1);
    s.push_back(encode(sc));
    Hello h;
    h.name = "Again";
    h.mods = {"a", "b"};
    s.push_back(encode(h));
    return s;
}

std::vector<Bytes> serverSamples() { // what a server sends a client
    std::vector<Bytes> s;
    MatchConfigMsg mc;
    mc.config.mode = MatchMode::Coop;
    mc.config.allowedCharacters = {1, 2};
    mc.config.campaign = "ootf";
    s.push_back(encode(mc));
    s.push_back(encode(PhaseChange{MatchPhase::Playing, 5, true, 1}));
    s.push_back(encode(PhaseChange{MatchPhase::Results, 6, false, 2}));
    Snapshot snap;
    snap.serverTimeMs = 100;
    snap.players.resize(3);
    for (size_t i = 0; i < snap.players.size(); ++i)
        snap.players[i].player = static_cast<PlayerId>(i + 1);
    snap.neutralDragon.emplace();
    s.push_back(encode(snap));
    Hit hit;
    hit.attacker = 2;
    hit.victim = 1;
    hit.damage = 5;
    s.push_back(encode(hit));
    s.push_back(encode(Death{1, 2, 0}));
    s.push_back(encode(Respawn{1, 3, 100}));
    s.push_back(encode(Chat{2, "hi"}));
    Score sc;
    sc.player = 2;
    s.push_back(encode(sc));
    s.push_back(encode(PlayerJoin{2, 1, "B"}));
    s.push_back(encode(PlayerJoin{3, kNoTeam, "C"}));
    s.push_back(encode(PlayerLeave{2}));
    s.push_back(encode(Ready{2, true}));
    s.push_back(encode(CoopAuthority{1}));
    CoopCreatures cc;
    cc.creatures.resize(4);
    s.push_back(encode(cc));
    for (uint8_t k = kCoopKindMin; k <= kCoopKindMax; ++k) {
        CoopEvent e;
        e.kind = static_cast<CoopKind>(k);
        e.player = 2;
        s.push_back(encode(e));
    }
    s.push_back(encode(LevelChange{2, 7, {1, 2, 3}}));
    PickupState pk;
    pk.index = 1;
    pk.taken = true;
    pk.player = 2;
    s.push_back(encode(pk));
    Status st;
    st.pings.push_back({1, 20, 0});
    st.pings.push_back({2, 30, 5});
    st.host = 1;
    s.push_back(encode(st));
    Vitals v;
    v.entries.push_back({2, 10, 20, 0, 0});
    s.push_back(encode(v));
    MapVoteState mv;
    mv.candidates = {"a", "b"};
    mv.tally = {1, 0};
    mv.winner = 1;
    s.push_back(encode(mv));
    SaveChunk save;
    save.total = 2000;
    save.level = "L";
    save.data.assign(1024, 3);
    s.push_back(encode(save));
    save.offset = 1024;
    save.data.assign(976, 4);
    s.push_back(encode(save));
    Reject r;
    r.reason = RejectReason::Kicked;
    r.message = "bye";
    s.push_back(encode(r));
    return s;
}

template <class T>
void decodeAny(const Bytes& b) {
    T out;
    if (decode(b, out)) {
        Bytes again = encode(out);
        T back;
        CHECK(decode(again, back)); // whatever decodes re-encodes into something that decodes
    }
}
void decodeAll(const Bytes& b) {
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

// ---- targets -------------------------------------------------------------------------------------------------------
struct Stats {
    uint64_t iterations = 0;
};

void fuzzDecoders(Rng& rng, Stats& st) {
    static std::vector<Bytes> all = [] {
        auto a = clientSamples();
        auto b = serverSamples();
        a.insert(a.end(), b.begin(), b.end());
        ServerInfo si;
        si.name = "x";
        a.push_back(encode(si));
        a.push_back(encode(Query{}));
        Welcome w;
        w.player = 1;
        a.push_back(encode(w));
        return a;
    }();
    for (int i = 0; i < 2000; ++i, ++st.iterations) {
        if (below(rng, 8) == 0) {
            Bytes b(below(rng, 400));
            for (auto& x : b)
                x = static_cast<uint8_t>(rng());
            if (!b.empty())
                b[0] = static_cast<uint8_t>(1 + below(rng, 48));
            decodeAll(b);
        } else {
            decodeAll(mutate(all[below(rng, all.size())], rng, &all));
        }
    }
}

// A loopback peer that sends whatever bytes it is given.
struct RawPeer {
    std::unique_ptr<LoopbackTransport> t;
    PeerId peer = kInvalidPeer;
    explicit RawPeer(Rig& rig) : t(rig.net.createTransport()) { peer = t->connect("127.0.0.1", kPort); }
    void pump() {
        TransportEvent ev;
        while (t->poll(ev)) {
        }
    }
    void send(const Bytes& b, Channel ch) { t->send(peer, ch, b); }
};

ServerOptions serverFlavour(int flavour) {
    ServerOptions o;
    o.config.maxPlayers = 8;
    o.loadTimeoutMs = 300;
    o.resultsDurationMs = 300;
    o.respawnProtectionMs = 0;
    switch (flavour) {
        case 0:
            o.config.mode = MatchMode::Deathmatch;
            o.config.timeLimitSec = 1;
            break;
        case 1:
            o.config.mode = MatchMode::TeamDeathmatch;
            o.config.teams = 4;
            o.hostKick = true;
            break;
        case 2:
            o.config.mode = MatchMode::Coop;
            o.config.level = "Level 1A - Surdana";
            o.config.allowedCharacters = {0x0e88};
            o.serverSaves = true;
            o.saveBurst = 1000;
            o.saveRetryMs = 1;
            o.requiredMods = {};
            break;
        default: {
            ArenaCatalog cat;
            cat.add(builtinArenaText(), "builtin");
            CHECK(!cat.arenas().empty());
            const ArenaDef* withPickups = &cat.arenas().front();
            for (const ArenaDef& a : cat.arenas())
                if (a.pickups.size() > withPickups->pickups.size())
                    withPickups = &a;
            o.config.mode = MatchMode::Deathmatch;
            o.config.level = withPickups->name;
            o.config.maxPlayers = static_cast<uint8_t>(std::min<size_t>(withPickups->maxPlayers, 8));
            o.hasArena = true;
            o.arena = *withPickups;
            o.maxSpeed = 0;
            break;
        }
    }
    return o;
}

void fuzzServer(Rng& rng, Stats& st) {
    static int flavour = 0;
    ServerOptions o = serverFlavour(flavour++ % 4);
    Rig rig(o);
    if (o.config.mode == MatchMode::Coop)
        rig.server->setLaunchSave(Bytes(5000, 7), "Level 1A - Surdana", "launch");
    size_t uploads = 0;
    rig.server->onSaveUploaded = [&](const UploadedSave& u) {
        CHECK(!u.data.empty() && u.data.size() <= kMaxSaveBytes);
        ++uploads;
    };
    RawPeer bad(rig); // joins first: the co-op world owner and the host
    RawPeer pre(rig); // never says Hello
    rig.run(30);
    Hello h;
    h.name = "Bad";
    bad.send(encode(h), Channel::Reliable);
    rig.run(30);
    MatchClient& good = rig.addClient("Good");
    rig.run(100);
    CHECK(good.connected());
    rig.server->startMatch(rig.now);
    rig.run(100);
    good.sendLoadDone();
    bad.send(encode(LoadDone{}), Channel::Reliable);
    rig.run(100);

    static const auto base = clientSamples();
    for (int round = 0; round < 1500; ++round, ++st.iterations) {
        const Bytes b = below(rng, 4) ? mutate(base[below(rng, base.size())], rng, &base)
                                      : base[below(rng, base.size())]; // valid messages reach the deeper rules
        bad.send(b, below(rng, 2) ? Channel::Reliable : Channel::Unreliable);
        if (below(rng, 8) == 0)
            pre.send(mutate(b, rng), Channel::Reliable);
        if (round % 25 == 0) {
            rig.run(10);
            bad.pump();
            pre.pump();
            collect(good);
        }
        if (round % 300 == 299) { // phase changes and admin settings under fire
            switch (below(rng, 4)) {
                case 0:
                    rig.server->endMatch(rig.now);
                    break;
                case 1:
                    rig.server->startMatch(rig.now);
                    break;
                case 2:
                    rig.server->applyLive(o);
                    break;
                default:
                    rig.server->resultsChoice(ResultsChoice::NextMap);
                    break;
            }
        }
    }
    rig.run(400);
    bad.pump();
    collect(good);
    CHECK(rig.server->players().size() <= o.config.maxPlayers);
    // The honest player is still served (unless the hostile host kicked it in the team match, where host kick is on).
    if (!o.hostKick) {
        CHECK(good.connected());
        good.sendChat("still here");
        rig.run(1500); // the chat budget the honest player spent on nothing refills
        good.sendChat("still here");
        rig.run(100);
        bool heard = false;
        for (const auto& e : collect(good))
            if (const auto* c = std::get_if<Chat>(&e))
                heard = heard || c->text == "still here";
        CHECK(heard);
    }
    (void)uploads;
}

void fuzzClient(Rng& rng, Stats& st) {
    LoopbackNetwork net;
    auto serverT = net.createTransport();
    CHECK(serverT->listen(kPort));
    auto clientT = net.createTransport();
    ClientOptions co;
    co.name = "Victim";
    MatchClient client(*clientT, co);
    uint64_t now = 1000;
    CHECK(client.connect("127.0.0.1", kPort, now));
    PeerId peer = kInvalidPeer;
    static const auto base = serverSamples();
    const auto step = [&] {
        now += 10;
        net.advance(10);
        TransportEvent ev;
        while (serverT->poll(ev)) {
            if (ev.type == TransportEventType::Connected)
                peer = ev.peer;
            if (ev.type == TransportEventType::Message && peer != kInvalidPeer) {
                MsgType t;
                if (peekType(ev.data.data(), ev.data.size(), t) && t == MsgType::Hello) {
                    Welcome w;
                    w.player = 1;
                    w.config.mode = static_cast<MatchMode>(below(rng, 3));
                    w.phase = MatchPhase::Playing;
                    serverT->send(peer, Channel::Reliable, encode(w));
                    serverT->send(peer, Channel::Reliable, encode(PlayerJoin{1, kNoTeam, "Victim"}));
                    serverT->send(peer, Channel::Reliable, encode(PlayerJoin{2, kNoTeam, "B"}));
                }
            }
        }
        client.tick(now);
        ClientEvent e;
        while (client.pollEvent(e)) {
        }
        for (PlayerId id = 0; id <= kMaxPlayers + 1; ++id) {
            PlayerState s;
            uint32_t at = 0;
            if (client.remoteState(id, now, s))
                for (float v : s.pos)
                    CHECK(std::isfinite(v));
            client.newestSample(id, s, at);
        }
        MatchClient::ReceivedSave save;
        if (client.takeReceivedSave(save))
            CHECK(save.data.size() <= kMaxSaveBytes);
        client.scoreboard();
        client.outcome();
    };
    for (int i = 0; i < 10; ++i)
        step();
    for (int round = 0; round < 1500 && peer != kInvalidPeer; ++round, ++st.iterations) {
        const Bytes b =
            below(rng, 4) ? mutate(base[below(rng, base.size())], rng, &base) : base[below(rng, base.size())];
        serverT->send(peer, below(rng, 2) ? Channel::Reliable : Channel::Unreliable, b);
        if (round % 20 == 0)
            step();
    }
    step();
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

// Datagrams at a listening UdpTransport with a MatchServer on top: the handshake, the reliability layer, discovery.
void fuzzUdp(Rng& rng, Stats& st) {
    UdpTransport server;
    if (!server.available() || !server.listen(0))
        return;
    ServerOptions o;
    MatchServer ms(server, o);
    server.setQueryResponder([&](const Bytes& req) { return ms.answerQuery(req); });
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
    const auto sendRaw = [&](const Bytes& b) {
        ::sendto(s, reinterpret_cast<const char*>(b.data()), static_cast<int>(b.size()), 0,
                 reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    };
    Bytes cookie;
    const auto drain = [&](uint64_t t) {
        ms.tick(t);
        uint8_t buf[2048];
        for (;;) {
            const int n = static_cast<int>(::recv(s, reinterpret_cast<char*>(buf), sizeof buf, 0));
            if (n <= 0)
                break;
            if (n == 11 && buf[2] == 9)
                cookie.assign(buf, buf + n);
        }
    };
    // Templates: a Connect, the ConnectResponse once known, reliable / unreliable protocol messages, acks, queries.
    static const auto base = clientSamples();
    Bytes query = {'D', 'K', 7};
    const Bytes q = encode(Query{kProtocolVersion, 5});
    query.insert(query.end(), q.begin(), q.end());
    query.resize(256);
    uint32_t seq = 1;
    const auto start = std::chrono::steady_clock::now();
    for (int round = 0; round < 3000; ++round, ++st.iterations) {
        Bytes b;
        switch (below(rng, 8)) {
            case 0:
                b = {'D', 'K', 1, 0, 0, 0, 0, 0, 0, 0, 0};
                break;
            case 1:
                b = cookie;
                if (!b.empty())
                    b[2] = 10;
                break;
            case 2: {
                Hello h;
                h.name = "U";
                const Bytes m = below(rng, 2) ? encode(h) : base[below(rng, base.size())];
                b = {'D', 'K', 5};
                for (int i = 0; i < 4; ++i)
                    b.push_back(static_cast<uint8_t>(seq >> (8 * i)));
                b.insert(b.end(), m.begin(), m.end());
                if (below(rng, 2))
                    ++seq;
                break;
            }
            case 3: {
                const Bytes& m = base[below(rng, base.size())];
                b = {'D', 'K', 4};
                b.insert(b.end(), m.begin(), m.end());
                break;
            }
            case 4:
                b = {'D', 'K', 6, static_cast<uint8_t>(rng()), static_cast<uint8_t>(rng()), 0, 0};
                break;
            case 5:
                b = query;
                break;
            default:
                b = {'D', 'K', static_cast<uint8_t>(below(rng, 12))};
                b.resize(below(rng, 64), 0);
                break;
        }
        sendRaw(below(rng, 2) ? mutate(b, rng) : b);
        if (round % 16 == 0)
            drain(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
                    .count()));
    }
    closeSock(s);
}
#endif

// ---- zip and text ---------------------------------------------------------------------------------------------------
void put16(Bytes& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x));
    v.push_back(static_cast<uint8_t>(x >> 8));
}
void put32(Bytes& v, uint32_t x) {
    put16(v, x & 0xffff);
    put16(v, x >> 16);
}
uint32_t crcOf(const Bytes& d) {
    uint32_t c = 0xffffffffu;
    for (uint8_t b : d) {
        c ^= b;
        for (int k = 0; k < 8; ++k)
            c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
}
struct Member {
    std::string name;
    Bytes plain;
    bool deflate; // as one stored deflate block (mutations turn it into Huffman blocks)
};
Bytes makeZip(const std::vector<Member>& members) {
    Bytes out, cd;
    for (const Member& m : members) {
        Bytes packed = m.plain;
        if (m.deflate) {
            packed = {0x01};
            put16(packed, static_cast<uint32_t>(m.plain.size()));
            put16(packed, ~static_cast<uint32_t>(m.plain.size()) & 0xffff);
            packed.insert(packed.end(), m.plain.begin(), m.plain.end());
        }
        const uint32_t lho = static_cast<uint32_t>(out.size()), crc = crcOf(m.plain);
        const uint32_t method = m.deflate ? 8 : 0;
        put32(out, 0x04034b50);
        put16(out, 20);
        put16(out, 0);
        put16(out, method);
        put32(out, 0);
        put32(out, crc);
        put32(out, static_cast<uint32_t>(packed.size()));
        put32(out, static_cast<uint32_t>(m.plain.size()));
        put16(out, static_cast<uint32_t>(m.name.size()));
        put16(out, 0);
        out.insert(out.end(), m.name.begin(), m.name.end());
        out.insert(out.end(), packed.begin(), packed.end());
        put32(cd, 0x02014b50);
        put16(cd, 20);
        put16(cd, 20);
        put16(cd, 0);
        put16(cd, method);
        put32(cd, 0);
        put32(cd, crc);
        put32(cd, static_cast<uint32_t>(packed.size()));
        put32(cd, static_cast<uint32_t>(m.plain.size()));
        put16(cd, static_cast<uint32_t>(m.name.size()));
        put16(cd, 0);
        put16(cd, 0);
        put16(cd, 0);
        put16(cd, 0);
        put32(cd, 0);
        put32(cd, lho);
        cd.insert(cd.end(), m.name.begin(), m.name.end());
    }
    const uint32_t cdOff = static_cast<uint32_t>(out.size());
    out.insert(out.end(), cd.begin(), cd.end());
    put32(out, 0x06054b50);
    put16(out, 0);
    put16(out, 0);
    put16(out, static_cast<uint32_t>(members.size()));
    put16(out, static_cast<uint32_t>(members.size()));
    put32(out, static_cast<uint32_t>(cd.size()));
    put32(out, cdOff);
    put16(out, 0);
    return out;
}
Bytes bytesOf(const std::string& s) {
    return Bytes(s.begin(), s.end());
}
void writeFile(const fs::path& p, const Bytes& b) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

const char* kToml = "format = 1\nid = \"fuzz-pack\"\nname = \"Fuzz\"\nversion = \"1.2\"\ndescription = \"d\"\n"
                    "levels = [\"Level 1A - Surdana\", \"B\"]\ncampaign = \"fuzzc\"\ncampaign_start = \"B\"\n"
                    "[target]\nprofile = \"pal\"\n";
const char* kJson = "{\"format\": 1, \"id\": \"fuzz-json\", \"name\": \"J\", \"levels\": [\"A\", {\"x\": [1, 2]}],"
                    " \"target\": {\"profile\": \"pal\"}}";

void fuzzZip(Rng& rng, Stats& st, const fs::path& scratch) {
    static const std::vector<Bytes> seeds = {
        makeZip({{"mod.toml", bytesOf(kToml), false}, {"overrides/A/x.bin", Bytes(300, 9), true}}),
        makeZip({{"MOD.JSON", bytesOf(kJson), true}, {"../evil.toml", bytesOf(kToml), false}}),
        makeZip({{"mod.toml", bytesOf(kToml), true}, {"mod.toml", bytesOf("id = \"dup\"\n"), false}}),
    };
    const fs::path dir = scratch / "mods";
    fs::create_directories(dir);
    const fs::path zip = dir / "pack.zip";
    for (int i = 0; i < 40; ++i, ++st.iterations) {
        const Bytes b = mutate(seeds[below(rng, seeds.size())], rng, &seeds);
        writeFile(zip, b);
        std::string err;
        if (auto a = hle::mods::openArchive(zip.string(), err)) {
            for (const auto& item : a->list()) {
                std::vector<hle::u8> out;
                if (a->read(item.path, out))
                    CHECK(out.size() == item.size);
            }
        }
        for (const auto& pack : drakan::server::scanModFolder(dir.string()))
            CHECK(pack.id.size() <= kMaxModIdLength && !isControlText(pack.name) && !isControlText(pack.error));
    }
    // inflate on its own: random bytes are mostly Huffman blocks
    for (int i = 0; i < 200; ++i, ++st.iterations) {
        Bytes in(below(rng, 600));
        for (auto& x : in)
            x = static_cast<uint8_t>(rng());
        std::vector<hle::u8> out;
        const size_t cap = below(rng, 2) ? 1u << 16 : below(rng, 4096);
        if (hle::mods::inflateRaw(in.data(), in.size(), out, cap))
            CHECK(out.size() <= cap);
        CHECK(out.size() <= cap);
    }
    // manifests
    for (int i = 0; i < 200; ++i, ++st.iterations) {
        const bool json = below(rng, 2);
        const Bytes t = mutate(bytesOf(json ? kJson : kToml), rng);
        hle::mods::Manifest m;
        std::string err;
        hle::mods::parseManifest(std::string(t.begin(), t.end()), json, m, err);
    }
}

// A save of the game's shape (save_bundle_test.cpp builds the same): SRSC 0x101, tables 0x21 / 0x22 / 0x24, records.
Bytes srscSeed(bool save, size_t records) {
    std::vector<uint16_t> types = {0x21, 0x22, 0x24, 0x51};
    if (save)
        types.push_back(0x23);
    types.insert(types.end(), records, 0x102);
    Bytes d = {'S', 'R', 'S', 'C', 0x01, 0x01, 0, 0, 0, 0};
    put32(d, static_cast<uint32_t>(types.size()));
    put16(d, 0);
    std::vector<std::pair<uint32_t, uint32_t>> at;
    for (size_t i = 0; i < types.size(); ++i) {
        const Bytes z = hle::mods::zlibStored(Bytes(40 + i, static_cast<uint8_t>(i)));
        at.emplace_back(static_cast<uint32_t>(d.size()), static_cast<uint32_t>(z.size()));
        d.insert(d.end(), z.begin(), z.end());
    }
    const uint32_t idx = static_cast<uint32_t>(d.size());
    std::memcpy(&d[6], &idx, 4);
    for (size_t i = 0; i < types.size(); ++i) {
        put16(d, types[i]);
        put16(d, static_cast<uint32_t>(i));
        put16(d, 0);
        put32(d, at[i].first);
        put32(d, at[i].second);
    }
    return d;
}

// A co-op save bundle from a hostile server: unpack() (the bundle, its names and every SRSC container) must refuse or
// return only files that pass checkFile again, with plain names.
void fuzzBundle(Rng& rng, Stats& st) {
    static const std::vector<std::string> levels = {"Level 1A - Surdana", "Level 1B - Kragmor"};
    static const std::vector<Bytes> seeds = [] {
        Bytes icon(hle::saves::kIconSysBytes, 0);
        std::memcpy(icon.data(), "PS2D", 4);
        std::vector<hle::saves::File> files = {{"Level 1B - Kragmor.rsg", srscSeed(true, 3)},
                                               {"Level 1B - Kragmor.rsg.mods", bytesOf("format = 1\n")},
                                               {"Level 1A - Surdana.rlt", srscSeed(false, 5)},
                                               {"icon.sys", icon}};
        std::vector<Bytes> out;
        Bytes blob;
        std::string err, stem;
        std::vector<hle::saves::File> back;
        CHECK(hle::saves::pack(files, blob, err) && hle::saves::unpack(blob, levels, back, stem, err));
        out.push_back(blob);
        files.resize(1);
        CHECK(hle::saves::pack(files, blob, err) && hle::saves::unpack(blob, levels, back, stem, err));
        out.push_back(blob);
        return out;
    }();
    for (int i = 0; i < 100; ++i, ++st.iterations) {
        const Bytes b = mutate(seeds[below(rng, seeds.size())], rng, &seeds);
        std::vector<hle::saves::File> files;
        std::string stem, err;
        if (!hle::saves::unpack(b, levels, files, stem, err))
            continue;
        CHECK(!files.empty() && files.size() <= hle::saves::kMaxFiles);
        for (const auto& f : files) {
            std::string why;
            CHECK(hle::saves::checkFile(f, levels, why));
            CHECK(f.name.find_first_of("/\\:") == std::string::npos && f.name.find("..") == std::string::npos);
        }
    }
}

void fuzzText(Rng& rng, Stats& st) {
    static const Bytes maps = bytesOf(builtinArenaText());
    static const Bytes ini = bytesOf("port = 27960\nmax-players = 8\nmode = coop\nlevel = 3B\npassword = \"a b\"\n"
                                     "characters = 0x0e88, 0x16bf\nrequired-mods = a, b\nmap-rotation = A, B\n"
                                     "[section]\ntick-rate = 30\n");
    static const Bytes modes = bytesOf("[mode ctf]\nname = Capture\nbase = tdm\nteams = 2\nlives = 3\n"
                                       "objective = capture 1 2 3 radius=300\nweapons = 0x20abc\n");
    for (int i = 0; i < 60; ++i, ++st.iterations) {
        Bytes t = mutate(maps.size() > 4000 ? Bytes(maps.begin() + static_cast<std::ptrdiff_t>(below(rng, 2000)),
                                                    maps.begin() + static_cast<std::ptrdiff_t>(2000 + below(rng, 2000)))
                                            : maps,
                         rng);
        ArenaCatalog cat;
        std::vector<std::string> errors;
        cat.add(std::string(t.begin(), t.end()), "fuzz", &errors);
        for (const ArenaDef& a : cat.arenas())
            CHECK(!a.spawns.empty() && a.maxPlayers >= 1 && a.maxPlayers <= kMaxPlayers);
        t = mutate(ini, rng);
        DedicatedServerConfig cfg;
        errors.clear();
        applyServerConfigText(cfg, std::string(t.begin(), t.end()), "fuzz", errors);
        CHECK(cfg.options.config.maxPlayers >= 1 && cfg.options.config.maxPlayers <= kMaxPlayers);
        t = mutate(modes, rng);
        ModeCatalog mc;
        mc.add(std::string(t.begin(), t.end()), "fuzz", &errors);
    }
}

void fuzzSaves(Rng& rng, Stats& st, const fs::path& scratch) {
    static const Bytes seed = bytesOf("DRAKAN-SERVER-SAVE 1\ncampaign: drakan\nlevel: Level 1A\nlabel: x\n"
                                      "date: 2026-12-16 10:00:00\nplayers: A\nbytes: 4\n\nabcd");
    std::error_code ec;
    fs::remove_all(scratch / "saves", ec); // imports are never pruned (they are the admin's): start empty each time
    drakan::server::SaveStore store((scratch / "saves").string());
    const fs::path file = scratch / "in.dsave";
    for (int i = 0; i < 30; ++i, ++st.iterations) {
        writeFile(file, mutate(seed, rng));
        std::string name, error;
        if (store.import("drakan", file.string(), 5, name, error))
            CHECK(drakan::server::validSaveName(name));
        for (const auto& s : store.list("drakan", error)) {
            Bytes data;
            drakan::server::SaveInfo info;
            if (store.read("drakan", s.name, data, info, error))
                CHECK(data.size() == info.bytes && !isControlText(info.level) && !isControlText(info.label));
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    double seconds = 2.0;
    uint64_t seed = 1;
    std::string only;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        if (a == "--seconds")
            seconds = std::atof(argv[i + 1]);
        else if (a == "--seed")
            seed = std::strtoull(argv[i + 1], nullptr, 10);
        else if (a == "--target")
            only = argv[i + 1];
    }
    const fs::path scratch = fs::temp_directory_path() / ("drakan_net_fuzz_" + std::to_string(seed));
    std::error_code ec;
    fs::remove_all(scratch, ec);
    fs::create_directories(scratch);
    Rng rng(seed);
    std::map<std::string, Stats> stats;
    std::vector<std::pair<std::string, std::function<void(Stats&)>>> targets = {
        {"decoders", [&](Stats& s) { fuzzDecoders(rng, s); }},
        {"server", [&](Stats& s) { fuzzServer(rng, s); }},
        {"client", [&](Stats& s) { fuzzClient(rng, s); }},
#if DRAKAN_NET_HAVE_UDP
        {"udp", [&](Stats& s) { fuzzUdp(rng, s); }},
#endif
        {"zip", [&](Stats& s) { fuzzZip(rng, s, scratch); }},
        {"text", [&](Stats& s) { fuzzText(rng, s); }},
        {"saves", [&](Stats& s) { fuzzSaves(rng, s, scratch); }},
        {"bundle", [&](Stats& s) { fuzzBundle(rng, s); }},
    };
    const auto start = std::chrono::steady_clock::now();
    const auto elapsed = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    };
    do {
        for (auto& [name, run] : targets)
            if (only.empty() || only == name)
                run(stats[name]);
    } while (elapsed() < seconds);
    fs::remove_all(scratch, ec);
    uint64_t total = 0;
    for (const auto& [name, s] : stats) {
        std::printf("  %-9s %llu inputs\n", name.c_str(), static_cast<unsigned long long>(s.iterations));
        total += s.iterations;
    }
    std::printf("net_fuzz_test ok: %llu inputs in %.1f s (seed %llu)\n", static_cast<unsigned long long>(total),
                elapsed(), static_cast<unsigned long long>(seed));
    return 0;
}
