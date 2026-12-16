#include "net/UdpTransport.h"

#include "net/ServerBrowser.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <random>
#include <span>
#include <unordered_map>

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
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace drakan::net {

namespace {

#ifdef _WIN32
using SocketHandle = SOCKET;
const SocketHandle kBadSocket = INVALID_SOCKET;
void closeSocket(SocketHandle s) {
    closesocket(s);
}
bool setNonBlocking(SocketHandle s) {
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0;
}
bool wouldBlock() {
    return WSAGetLastError() == WSAEWOULDBLOCK;
}
bool socketsStartup() {
    WSADATA d;
    return WSAStartup(MAKEWORD(2, 2), &d) == 0;
}
void socketsShutdown() {
    WSACleanup();
}
#else
using SocketHandle = int;
const SocketHandle kBadSocket = -1;
void closeSocket(SocketHandle s) {
    ::close(s);
}
bool setNonBlocking(SocketHandle s) {
    const int flags = fcntl(s, F_GETFL, 0);
    return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}
bool wouldBlock() {
    return errno == EWOULDBLOCK || errno == EAGAIN;
}
bool socketsStartup() {
    return true;
}
void socketsShutdown() {}
#endif

constexpr uint8_t kMagic0 = 'D';
constexpr uint8_t kMagic1 = 'K';
enum PacketType : uint8_t {
    kConnect = 1,
    kConnectAck = 2,
    kDisconnect = 3,
    kUnreliable = 4,
    kReliable = 5,
    kAck = 6,
    kQuery = 7,
    kQueryReply = 8,
    kChallenge = 9,       // v17, listen side: the cookie for this source address (answers a Connect)
    kConnectResponse = 10 // v17, connecting side: the cookie echoed; the listen side creates the peer only now
};

constexpr int64_t kConnectRetryMs = 250;
constexpr int64_t kConnectTimeoutMs = 5000;
constexpr int64_t kResendMs = 150;
constexpr int64_t kKeepAliveMs = 1000;
constexpr int64_t kTimeoutMs = 10000;
constexpr size_t kWindow = 128;
constexpr size_t kMaxBacklog = 2048;
constexpr size_t kMaxBacklogBytes = 512 * 1024; // Per peer, excluding the fixed reliable send window.
constexpr size_t kHeaderSize = 3;               // kMagic0, kMagic1, PacketType
// v17 handshake: Connect carries kCookieSize bytes of padding so the stateless Challenge that answers it is never
// larger (no amplification); the Challenge holds a keyed hash of the source address and a time window, which the client
// echoes in ConnectResponse. Only an address that can receive our packets learns its cookie, so a spoofed source never
// becomes a peer (no Connected event, no player slot, no snapshots sent to a victim). An empty Connect (a v16 client)
// is ignored.
constexpr size_t kCookieSize = 8;
constexpr int64_t kCookieWindowMs = 10000; // a cookie is good for this window and the next one
// recvfrom buffer: a larger datagram is dropped (Windows: WSAEMSGSIZE) or truncated (POSIX), so every protocol
// message must stay below it (a full 16-player Snapshot is about 1.2 KB).
constexpr size_t kSequenceSize = sizeof(uint32_t);
constexpr size_t kMaxDatagramBytes = kHeaderSize + kSequenceSize + kMaxPacketPayload;
// Datagram budget for a complete poll loop, including packets that produce no transport event.
constexpr size_t kMaxDatagramsPerPoll = 512;
// Listen side limits against address floods. A server peer is half open from its Connect until the first other packet
// from it (an Ack keep-alive or the Hello): a spoofed source never gets that far, so half-open peers are capped (in
// total and per source IP) and dropped after kHalfOpenTimeoutMs. kMaxPeers bounds everything else.
constexpr size_t kMaxPeers = 256;
constexpr size_t kMaxPeersPerIp = 32; // a LAN party behind one NAT address still fits
constexpr size_t kMaxHalfOpen = 64;
constexpr size_t kMaxHalfOpenPerIp = 4;
constexpr int64_t kHalfOpenTimeoutMs = kConnectTimeoutMs + kKeepAliveMs;
// A QueryReply is ~24x the Query, so a spoofed source could use a server as an amplifier: replies are rate limited per
// source IP (a token bucket; a LAN browse costs one or two queries per server).
constexpr double kQueryBurst = 8.0;
constexpr double kQueryPerSec = 2.0;
constexpr size_t kMaxQuerySources = 4096;
// And no reply is larger than its query: a Query datagram is the encoded net::Query followed by zero padding up to
// kQueryDatagramBytes (a ServerInfo answer is at most ~220 bytes), and an answer that would not fit in the query's size
// is not sent. A spoofed query therefore reflects at most as many bytes as it costs.
constexpr size_t kQueryDatagramBytes = 256;
// And all sources together (spoofed queries from many addresses): bounds what the server reflects in total.
constexpr double kQueryGlobalBurst = 64.0;
constexpr double kQueryGlobalPerSec = 32.0;
// ServerBrowser: answers are accepted only for a token still outstanding; unicast tokens are spent on the first answer,
// broadcast ones stay open for this long (every LAN server answers the same token).
constexpr int64_t kQueryTokenLifetimeMs = 5000;
constexpr size_t kMaxOutstandingQueries = 1024;
constexpr size_t kMaxServers = 256;

int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void putU32(std::vector<uint8_t>& b, uint32_t v) {
    for (int i = 0; i < 4; ++i)
        b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
uint32_t getU32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

// SipHash-2-4 of two 64-bit words under a 128-bit key: the connection cookie. Keyed, so a client that sees its own
// cookies cannot work out the key or another address's cookie.
uint64_t sipHash(const uint64_t key[2], uint64_t m0, uint64_t m1) {
    const auto rotl = [](uint64_t x, int b) { return (x << b) | (x >> (64 - b)); };
    uint64_t v0 = 0x736f6d6570736575ull ^ key[0], v1 = 0x646f72616e646f6dull ^ key[1];
    uint64_t v2 = 0x6c7967656e657261ull ^ key[0], v3 = 0x7465646279746573ull ^ key[1];
    const auto round = [&] {
        v0 += v1;
        v1 = rotl(v1, 13);
        v1 ^= v0;
        v0 = rotl(v0, 32);
        v2 += v3;
        v3 = rotl(v3, 16);
        v3 ^= v2;
        v0 += v3;
        v3 = rotl(v3, 21);
        v3 ^= v0;
        v2 += v1;
        v1 = rotl(v1, 17);
        v1 ^= v2;
        v2 = rotl(v2, 32);
    };
    for (uint64_t m : {m0, m1, uint64_t(16) << 56}) { // the last block carries the message length (16 bytes)
        v3 ^= m;
        round();
        round();
        v0 ^= m;
    }
    v2 ^= 0xff;
    for (int i = 0; i < 4; ++i)
        round();
    return v0 ^ v1 ^ v2 ^ v3;
}

} // namespace

struct UdpTransport::Impl {
    struct InFlight {
        uint32_t seq = 0;
        std::vector<uint8_t> packet;
        int64_t firstSent = 0;
        int64_t lastSent = 0;
    };
    struct Peer {
        PeerId id = kInvalidPeer;
        sockaddr_in addr{};
        bool connected = false;
        bool confirmed = true; // listen side: false until a packet other than the handshake arrives (see kMaxHalfOpen)
        uint64_t cookie = 0;   // connecting side: the server's Challenge (0 = none yet, keep sending Connect)
        bool haveCookie = false;
        int64_t connectStart = 0;
        int64_t lastRecv = 0;
        int64_t lastSend = 0;
        uint32_t nextSeq = 1;
        uint32_t expectedSeq = 1;
        bool ackPending = false;
        size_t backlogBytes = 0;
        std::deque<InFlight> inflight;
        std::deque<std::vector<uint8_t>> backlog; // payloads waiting for window space
    };

    bool started = false;
    SocketHandle sock = kBadSocket;
    uint16_t port = 0;
    uint32_t bindAddr = 0; // network order; 0 = INADDR_ANY (setBindAddress)
    bool listening = false;
    PeerId nextPeer = 1;
    std::unordered_map<PeerId, Peer> peers;
    std::unordered_map<uint64_t, PeerId> byAddr;
    std::deque<TransportEvent> events;
    bool pumped = false;
    QueryResponder queryResponder;
    struct QueryBucket {
        double tokens = kQueryBurst;
        int64_t at = 0;
    };
    std::unordered_map<uint32_t, QueryBucket> queryBuckets; // source IPv4 -> reply budget
    QueryBucket queryGlobal{kQueryGlobalBurst, 0};
    int64_t nextQueryPrune = 0;
    uint64_t cookieKey[2] = {0, 0};

    Impl() {
        started = socketsStartup();
        std::random_device rd;
        for (uint64_t& k : cookieKey)
            k = (uint64_t(rd()) << 32) ^ rd();
    }

    uint64_t cookieFor(const sockaddr_in& a, int64_t window) const {
        return sipHash(cookieKey, key(a), static_cast<uint64_t>(window));
    }
    bool cookieValid(const sockaddr_in& a, const uint8_t* body) const {
        uint64_t got = 0;
        for (size_t i = 0; i < kCookieSize; ++i)
            got |= uint64_t(body[i]) << (8 * i);
        const int64_t window = nowMs() / kCookieWindowMs;
        return got == cookieFor(a, window) || got == cookieFor(a, window - 1);
    }
    void sendCookiePacket(const sockaddr_in& to, uint8_t type, uint64_t cookie) {
        std::array<uint8_t, kHeaderSize + kCookieSize> pkt{kMagic0, kMagic1, type};
        for (size_t i = 0; i < kCookieSize; ++i)
            pkt[kHeaderSize + i] = static_cast<uint8_t>(cookie >> (8 * i));
        rawSend(to, pkt);
    }
    ~Impl() {
        // Tell the remote side we are gone.
        for (auto& kv : peers)
            sendControl(kv.second, kDisconnect);
        closeSock();
        if (started)
            socketsShutdown();
    }

    void closeSock() {
        if (sock != kBadSocket) {
            closeSocket(sock);
            sock = kBadSocket;
        }
    }

    static uint64_t key(const sockaddr_in& a) { return (uint64_t(a.sin_addr.s_addr) << 16) | a.sin_port; }

    bool ensureSocket(uint16_t bindPort) {
        if (sock != kBadSocket)
            return bindPort == 0 || bindPort == port;
        if (!started)
            return false;
        SocketHandle s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == kBadSocket)
            return false;
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = bindAddr ? bindAddr : htonl(INADDR_ANY);
        a.sin_port = htons(bindPort);
        if (::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || !setNonBlocking(s)) {
            closeSocket(s);
            return false;
        }
        sockaddr_in bound{};
        socklen_t len = sizeof(bound);
        if (::getsockname(s, reinterpret_cast<sockaddr*>(&bound), &len) != 0) {
            closeSocket(s);
            return false;
        }
        sock = s;
        port = ntohs(bound.sin_port);
        return true;
    }

    void rawSend(const sockaddr_in& to, std::span<const uint8_t> pkt) {
        if (sock == kBadSocket)
            return;
        ::sendto(sock, reinterpret_cast<const char*>(pkt.data()), static_cast<int>(pkt.size()), 0,
                 reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    }

    static std::vector<uint8_t> header(uint8_t type) { return {kMagic0, kMagic1, type}; }

    void sendControl(Peer& p, uint8_t type) {
        if (type == kConnect) {
            std::array<uint8_t, kHeaderSize + kCookieSize> pkt{kMagic0, kMagic1, kConnect}; // padded, see kCookieSize
            rawSend(p.addr, pkt);
        } else if (type == kConnectResponse) {
            sendCookiePacket(p.addr, kConnectResponse, p.cookie);
        } else {
            const std::array<uint8_t, kHeaderSize> pkt{kMagic0, kMagic1, type};
            rawSend(p.addr, pkt);
        }
        p.lastSend = nowMs();
    }

    void sendAck(Peer& p) {
        std::array<uint8_t, kHeaderSize + kSequenceSize> pkt{kMagic0, kMagic1, kAck};
        for (size_t i = 0; i < kSequenceSize; ++i)
            pkt[kHeaderSize + i] = static_cast<uint8_t>(p.expectedSeq >> (8 * i));
        rawSend(p.addr, pkt);
        p.lastSend = nowMs();
        p.ackPending = false;
    }

    void queueReliable(Peer& p, std::span<const uint8_t> payload) {
        InFlight f;
        f.seq = p.nextSeq++;
        f.packet.reserve(kHeaderSize + kSequenceSize + payload.size());
        f.packet.insert(f.packet.end(), {kMagic0, kMagic1, kReliable});
        putU32(f.packet, f.seq);
        if (!payload.empty())
            f.packet.insert(f.packet.end(), payload.begin(), payload.end());
        f.firstSent = f.lastSent = nowMs();
        rawSend(p.addr, f.packet);
        p.lastSend = f.lastSent;
        p.inflight.push_back(std::move(f));
    }

    Peer* newPeer(const sockaddr_in& addr, bool connected) {
        Peer p;
        p.id = nextPeer++;
        p.addr = addr;
        p.connected = connected;
        p.connectStart = p.lastRecv = p.lastSend = nowMs();
        byAddr[key(addr)] = p.id;
        auto it = peers.emplace(p.id, std::move(p)).first;
        return &it->second;
    }

    void removePeer(PeerId id, bool emit) {
        auto it = peers.find(id);
        if (it == peers.end())
            return;
        byAddr.erase(key(it->second.addr));
        peers.erase(it);
        if (emit) {
            TransportEvent ev;
            ev.type = TransportEventType::Disconnected;
            ev.peer = id;
            events.push_back(std::move(ev));
        }
    }

    void emitConnected(PeerId id) {
        TransportEvent ev;
        ev.type = TransportEventType::Connected;
        ev.peer = id;
        events.push_back(std::move(ev));
    }

    // True when a query from `ip` may be answered now (spends one token).
    bool allowQuery(uint32_t ip) {
        const int64_t now = nowMs();
        auto it = queryBuckets.find(ip);
        if (it == queryBuckets.end()) {
            if (queryBuckets.size() >= kMaxQuerySources && now >= nextQueryPrune) {
                // Forget sources whose bucket has refilled (they are as good as new); if every one is still in use,
                // refuse rather than grow without bound.
                const auto refillMs = static_cast<int64_t>(kQueryBurst / kQueryPerSec * 1000.0);
                nextQueryPrune = now + 1000;
                for (auto b = queryBuckets.begin(); b != queryBuckets.end();)
                    b = now - b->second.at >= refillMs ? queryBuckets.erase(b) : std::next(b);
            }
            if (queryBuckets.size() >= kMaxQuerySources)
                return false;
            it = queryBuckets.emplace(ip, QueryBucket{kQueryBurst, now}).first;
        }
        QueryBucket& b = it->second;
        b.tokens = std::min(kQueryBurst, b.tokens + static_cast<double>(now - b.at) * kQueryPerSec / 1000.0);
        b.at = now;
        QueryBucket& g = queryGlobal;
        g.tokens =
            std::min(kQueryGlobalBurst, g.tokens + static_cast<double>(now - g.at) * kQueryGlobalPerSec / 1000.0);
        g.at = now;
        if (b.tokens < 1.0 || g.tokens < 1.0)
            return false;
        b.tokens -= 1.0;
        g.tokens -= 1.0;
        return true;
    }

    // Room for one more listen-side peer from `from` (see kMaxPeers / kMaxHalfOpen).
    bool roomForPeer(const sockaddr_in& from) const {
        if (peers.size() >= kMaxPeers)
            return false;
        size_t halfOpen = 0, halfOpenFromIp = 0, fromIp = 0;
        for (const auto& kv : peers) {
            const bool sameIp = kv.second.addr.sin_addr.s_addr == from.sin_addr.s_addr;
            fromIp += sameIp ? 1 : 0;
            if (kv.second.confirmed)
                continue;
            ++halfOpen;
            halfOpenFromIp += sameIp ? 1 : 0;
        }
        return halfOpen < kMaxHalfOpen && halfOpenFromIp < kMaxHalfOpenPerIp && fromIp < kMaxPeersPerIp;
    }

    void handleDatagram(const sockaddr_in& from, const uint8_t* d, size_t n) {
        if (n < kHeaderSize || n > kMaxDatagramBytes || d[0] != kMagic0 || d[1] != kMagic1)
            return;
        const uint8_t type = d[2];
        const uint8_t* body = d + kHeaderSize;
        const size_t bodyLen = n - kHeaderSize;
        if (type == kQuery) {
            static const size_t kQueryBytes = encode(Query{}).size();
            if (n >= kQueryDatagramBytes && listening && queryResponder && allowQuery(from.sin_addr.s_addr)) {
                const std::vector<uint8_t> answer = queryResponder(std::vector<uint8_t>(body, body + kQueryBytes));
                if (!answer.empty() && kHeaderSize + answer.size() <= n) {
                    auto pkt = header(kQueryReply);
                    pkt.insert(pkt.end(), answer.begin(), answer.end());
                    rawSend(from, pkt);
                }
            }
            return;
        }
        auto known = byAddr.find(key(from));
        Peer* p = known == byAddr.end() ? nullptr : &peers.at(known->second);

        if (type == kConnect) {
            if (!listening || bodyLen != kCookieSize)
                return; // an empty Connect is a v16 client: it cannot answer the challenge
            if (p) {    // our ConnectAck was lost
                p->lastRecv = nowMs();
                sendControl(*p, kConnectAck);
                return;
            }
            // Stateless: nothing is kept for an address until it echoes its cookie.
            sendCookiePacket(from, kChallenge, cookieFor(from, nowMs() / kCookieWindowMs));
            return;
        }
        if (type == kConnectResponse) {
            if (!listening || bodyLen != kCookieSize)
                return;
            if (!p) {
                if (!cookieValid(from, body) || !roomForPeer(from))
                    return;
                p = newPeer(from, true);
                p->confirmed = false;
                emitConnected(p->id);
            }
            p->lastRecv = nowMs();
            sendControl(*p, kConnectAck);
            return;
        }
        if (!p)
            return;
        switch (type) {
            case kChallenge:
                if (p->connected || bodyLen != kCookieSize)
                    return;
                p->cookie = 0;
                for (size_t i = 0; i < kCookieSize; ++i)
                    p->cookie |= uint64_t(body[i]) << (8 * i);
                p->haveCookie = true;
                sendControl(*p, kConnectResponse);
                break;
            case kConnectAck:
                if (p->connected || bodyLen != 0)
                    return;
                p->connected = true;
                emitConnected(p->id);
                break;
            case kDisconnect:
                if (bodyLen != 0)
                    return;
                removePeer(p->id, true);
                return;
            case kUnreliable: {
                if (!p->connected || bodyLen > kMaxPacketPayload)
                    return;
                TransportEvent ev;
                ev.type = TransportEventType::Message;
                ev.peer = p->id;
                ev.channel = Channel::Unreliable;
                ev.data.assign(body, body + bodyLen);
                events.push_back(std::move(ev));
                break;
            }
            case kReliable: {
                if (!p->connected || bodyLen < kSequenceSize)
                    return;
                const uint32_t seq = getU32(body);
                if (seq == p->expectedSeq) {
                    ++p->expectedSeq;
                    TransportEvent ev;
                    ev.type = TransportEventType::Message;
                    ev.peer = p->id;
                    ev.channel = Channel::Reliable;
                    ev.data.assign(body + kSequenceSize, body + bodyLen);
                    events.push_back(std::move(ev));
                }
                p->ackPending = true; // duplicates and gaps also re-announce what we expect
                break;
            }
            case kAck: {
                if (!p->connected || bodyLen != kSequenceSize)
                    return;
                const uint32_t first = p->inflight.empty() ? p->nextSeq : p->inflight.front().seq;
                const uint32_t acknowledged = getU32(body) - first; // unsigned sequence arithmetic also wraps
                if (acknowledged > p->inflight.size())
                    return;
                for (uint32_t i = 0; i < acknowledged; ++i)
                    p->inflight.pop_front();
                while (!p->backlog.empty() && p->inflight.size() < kWindow) {
                    queueReliable(*p, p->backlog.front());
                    p->backlogBytes -= p->backlog.front().size();
                    p->backlog.pop_front();
                }
                break;
            }
            default:
                return;
        }
        p->lastRecv = nowMs();
        p->confirmed = true;
    }

    void receiveAll() {
        if (sock == kBadSocket)
            return;
        // One extra byte lets POSIX distinguish a truncated datagram from a valid maximum-sized packet.
        uint8_t buf[kMaxDatagramBytes + 1];
        for (size_t i = 0; i < kMaxDatagramsPerPoll; ++i) {
            sockaddr_in from{};
            socklen_t len = sizeof(from);
            const int n = static_cast<int>(::recvfrom(sock, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                                      reinterpret_cast<sockaddr*>(&from), &len));
            if (n < 0) {
                if (wouldBlock())
                    break;
                continue; // e.g. ICMP port unreachable surfaced as a reset on Windows
            }
            handleDatagram(from, buf, static_cast<size_t>(n));
        }
    }

    void timers() {
        const int64_t now = nowMs();
        std::vector<PeerId> dead;
        for (auto& kv : peers) {
            Peer& p = kv.second;
            if (!p.connected) {
                if (now - p.connectStart > kConnectTimeoutMs) {
                    dead.push_back(p.id);
                } else if (now - p.lastSend >= kConnectRetryMs) {
                    // With a cookie, also ask again: a forged Challenge must not wedge the handshake.
                    if (p.haveCookie)
                        sendControl(p, kConnectResponse);
                    sendControl(p, kConnect);
                }
                continue;
            }
            // A peer that keeps its keep-alives coming but never acknowledges a reliable packet would be sent the whole
            // window again every kResendMs for ever: once the oldest packet is kTimeoutMs old the link is broken.
            const bool stalled = !p.inflight.empty() && now - p.inflight.front().firstSent > kTimeoutMs;
            if (now - p.lastRecv > kTimeoutMs || stalled ||
                (!p.confirmed && now - p.connectStart > kHalfOpenTimeoutMs)) {
                dead.push_back(p.id);
                continue;
            }
            for (auto& f : p.inflight) {
                if (now - f.lastSent >= kResendMs) {
                    rawSend(p.addr, f.packet);
                    f.lastSent = now;
                    p.lastSend = now;
                }
            }
            if (p.ackPending || now - p.lastSend >= kKeepAliveMs)
                sendAck(p);
        }
        for (PeerId id : dead)
            removePeer(id, true);
    }
};

UdpTransport::UdpTransport() : impl_(new Impl) {}
UdpTransport::~UdpTransport() = default;

bool UdpTransport::available() const {
    return impl_->started;
}

bool UdpTransport::listen(uint16_t port) {
    if (impl_->listening || !impl_->ensureSocket(port))
        return false;
    impl_->listening = true;
    return true;
}

PeerId UdpTransport::connect(const std::string& host, uint16_t port) {
    if (!impl_->ensureSocket(0))
        return kInvalidPeer;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res)
        return kInvalidPeer;
    sockaddr_in addr{};
    std::memcpy(&addr, res->ai_addr, sizeof(addr));
    freeaddrinfo(res);
    addr.sin_port = htons(port);
    if (impl_->byAddr.count(Impl::key(addr)))
        return kInvalidPeer;
    Impl::Peer* p = impl_->newPeer(addr, false);
    impl_->sendControl(*p, kConnect);
    return p->id;
}

void UdpTransport::disconnect(PeerId peer) {
    auto it = impl_->peers.find(peer);
    if (it == impl_->peers.end())
        return;
    impl_->sendControl(it->second, kDisconnect);
    impl_->removePeer(peer, false);
}

bool UdpTransport::send(PeerId peer, Channel channel, const uint8_t* data, size_t size) {
    if (size > kMaxPacketPayload || (size != 0 && !data))
        return false;
    auto it = impl_->peers.find(peer);
    if (it == impl_->peers.end() || !it->second.connected)
        return false;
    Impl::Peer& p = it->second;
    if (channel == Channel::Unreliable) {
        std::array<uint8_t, kHeaderSize + kMaxPacketPayload> pkt;
        pkt[0] = kMagic0;
        pkt[1] = kMagic1;
        pkt[2] = kUnreliable;
        if (size != 0)
            std::memcpy(pkt.data() + kHeaderSize, data, size);
        impl_->rawSend(p.addr, std::span(pkt).first(kHeaderSize + size));
        p.lastSend = nowMs();
        return true;
    }
    const std::span<const uint8_t> payload(data, size);
    if (p.inflight.size() < kWindow && p.backlog.empty()) {
        impl_->queueReliable(p, payload);
    } else if (p.backlog.size() < kMaxBacklog && size <= kMaxBacklogBytes - p.backlogBytes) {
        auto& queued = p.backlog.emplace_back();
        if (!payload.empty())
            queued.assign(payload.begin(), payload.end());
        p.backlogBytes += size;
    } else {
        // The peer has stopped acking or is being flooded. Dropping this one message would silently break the in-order
        // exactly-once promise (a lost Death or Score), so the connection is treated as broken: the remote side is
        // told and the local owner gets a Disconnected event.
        impl_->sendControl(p, kDisconnect);
        impl_->removePeer(peer, true);
        return false;
    }
    return true;
}

bool UdpTransport::poll(TransportEvent& out) {
    if (!impl_->pumped) {
        impl_->pumped = true;
        impl_->receiveAll();
        impl_->timers();
    }
    if (impl_->events.empty()) {
        impl_->pumped = false;
        return false;
    }
    out = std::move(impl_->events.front());
    impl_->events.pop_front();
    return true;
}

bool UdpTransport::setBindAddress(const std::string& ipv4) {
    if (impl_->sock != kBadSocket)
        return false; // the socket is already bound
    if (ipv4.empty() || ipv4 == "0.0.0.0" || ipv4 == "*") {
        impl_->bindAddr = 0;
        return true;
    }
    in_addr a{};
    if (inet_pton(AF_INET, ipv4.c_str(), &a) != 1)
        return false;
    impl_->bindAddr = a.s_addr;
    return true;
}

void UdpTransport::setQueryResponder(QueryResponder responder) {
    impl_->queryResponder = std::move(responder);
}

uint16_t UdpTransport::localPort() const {
    return impl_->port;
}

std::string UdpTransport::peerHost(PeerId peer) const {
    const auto it = impl_->peers.find(peer);
    if (it == impl_->peers.end())
        return {};
    char ip[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &it->second.addr.sin_addr, ip, sizeof(ip));
    return ip;
}

// ------------------------------------------------------------------------------------------------ ServerBrowser

struct ServerBrowser::Impl {
    bool started = false;
    SocketHandle sock = kBadSocket;
    std::vector<ServerEntry> servers;
    struct Outstanding {
        int64_t sentAt = 0;
        bool broadcast = false; // every LAN server answers it: not spent on the first answer
    };
    std::unordered_map<uint32_t, Outstanding> sentAt; // token -> query still waiting for answers
    uint32_t nextToken = 1;

    Impl() {
        // A random start makes the tokens of our queries hard to guess for an off-path source faking answers.
        nextToken = std::random_device{}() | 1u;
        started = socketsStartup();
        if (!started)
            return;
        sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock == kBadSocket)
            return;
        int on = 1;
        ::setsockopt(sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        a.sin_port = 0;
        if (::bind(sock, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || !setNonBlocking(sock)) {
            closeSocket(sock);
            sock = kBadSocket;
        }
    }
    ~Impl() {
        if (sock != kBadSocket)
            closeSocket(sock);
        if (started)
            socketsShutdown();
    }

    void pruneTokens(int64_t now) {
        for (auto it = sentAt.begin(); it != sentAt.end();)
            it = now - it->second.sentAt > kQueryTokenLifetimeMs ? sentAt.erase(it) : std::next(it);
    }

    void sendQuery(uint32_t ip, uint16_t port, bool broadcast) {
        if (sock == kBadSocket)
            return;
        const int64_t now = nowMs();
        pruneTokens(now);
        if (sentAt.size() >= kMaxOutstandingQueries)
            return;
        Query q;
        q.token = nextToken++;
        if (q.token == 0)
            q.token = nextToken++;
        sentAt[q.token] = Outstanding{now, broadcast};
        auto pkt = std::vector<uint8_t>{kMagic0, kMagic1, kQuery};
        const auto body = encode(q);
        pkt.insert(pkt.end(), body.begin(), body.end());
        pkt.resize(std::max(pkt.size(), kQueryDatagramBytes)); // see kQueryDatagramBytes
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = ip;
        to.sin_port = htons(port);
        ::sendto(sock, reinterpret_cast<const char*>(pkt.data()), static_cast<int>(pkt.size()), 0,
                 reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    }
};

ServerBrowser::ServerBrowser() : impl_(new Impl) {}
ServerBrowser::~ServerBrowser() = default;

bool ServerBrowser::available() const {
    return impl_->sock != kBadSocket;
}

void ServerBrowser::queryLan() {
    for (uint16_t i = 0; i < kDiscoveryPortCount; ++i) {
        const uint16_t port = static_cast<uint16_t>(basePort() + i);
        impl_->sendQuery(htonl(INADDR_BROADCAST), port, true);
        impl_->sendQuery(htonl(INADDR_LOOPBACK), port, false); // a server on this PC does not see its own broadcast
    }
}

bool ServerBrowser::queryHost(const std::string& host, uint16_t port) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res)
        return false;
    sockaddr_in addr{};
    std::memcpy(&addr, res->ai_addr, sizeof(addr));
    freeaddrinfo(res);
    impl_->sendQuery(addr.sin_addr.s_addr, port, false);
    return true;
}

void ServerBrowser::clear() {
    impl_->servers.clear();
    impl_->sentAt.clear();
}

const std::vector<ServerEntry>& ServerBrowser::poll() {
    if (impl_->sock == kBadSocket)
        return impl_->servers;
    uint8_t buf[2048];
    for (int i = 0; i < 256; ++i) {
        sockaddr_in from{};
        socklen_t len = sizeof(from);
        const int n = static_cast<int>(::recvfrom(impl_->sock, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                                  reinterpret_cast<sockaddr*>(&from), &len));
        if (n < 0) {
            if (wouldBlock())
                break;
            continue;
        }
        if (n < static_cast<int>(kHeaderSize) || buf[0] != kMagic0 || buf[1] != kMagic1 || buf[2] != kQueryReply)
            continue;
        ServerInfo info;
        if (!decode(buf + kHeaderSize, static_cast<size_t>(n) - kHeaderSize, info))
            continue;
        // Only answers to a query we sent that is still open (stale, repeated or unsolicited ones are dropped).
        auto st = impl_->sentAt.find(info.token);
        if (st == impl_->sentAt.end() || nowMs() - st->second.sentAt > kQueryTokenLifetimeMs)
            continue;
        const int64_t queriedAt = st->second.sentAt;
        if (!st->second.broadcast)
            impl_->sentAt.erase(st);
        char ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        ServerEntry e;
        e.host = ip;
        e.port = ntohs(from.sin_port);
        e.info = info;
        e.info.name = cleanText(e.info.name); // any LAN host can answer a broadcast: its text is drawn in the list
        e.info.level = cleanText(e.info.level);
        e.info.mods = cleanText(e.info.mods);
        e.lastSeenMs = nowMs();
        e.pingMs = static_cast<uint32_t>(std::max<int64_t>(0, static_cast<int64_t>(e.lastSeenMs) - queriedAt));
        // One entry per server: the same host:port, or the same serverId (answers over several local addresses; the
        // fastest address wins).
        bool found = false;
        for (ServerEntry& old : impl_->servers) {
            const bool same = old.host == e.host && old.port == e.port;
            const bool twin = !same && e.info.serverId != 0 && old.info.serverId == e.info.serverId;
            if (same || (twin && e.pingMs < old.pingMs)) {
                old = e;
                found = true;
            } else if (twin) {
                old.lastSeenMs = e.lastSeenMs; // keep it alive through the slower address
                found = true;
            }
        }
        if (!found && impl_->servers.size() < kMaxServers)
            impl_->servers.push_back(e);
    }
    impl_->pruneTokens(nowMs());
    for (ServerEntry& e : impl_->servers)
        e.ageMs = static_cast<uint32_t>(std::max<int64_t>(0, nowMs() - static_cast<int64_t>(e.lastSeenMs)));
    return impl_->servers;
}

} // namespace drakan::net
