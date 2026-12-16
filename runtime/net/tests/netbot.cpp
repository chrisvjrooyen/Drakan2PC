// netbot: a scripted MatchClient over real UDP, for the dedicated server check
// (scripts/harness/dedicated_server_check.py).
//   netbot --port N --name NAME [--host H] [--ready] [--results CHOICE] [--seconds S] [--password P]
//          [--character ID] [--mods a,b] [--upload-save BYTES]
// It joins, optionally sends Ready, publishes a state at 20 Hz, prints its events ("event phase=playing", "event
// kicked: ...") and, once the Results phase starts, sends the results choice (1 lobby, 2 next map, 3 rematch).
// --character picks a co-op character (hex id) in the lobby and plays as it; the server's answer shows as
// "event character=<hex>" (the character the server relays for this bot). --upload-save sends a save of BYTES fake
// bytes once the bot is the co-op world owner in a running match; a save the server sends back prints "event save".
#include "net/MatchClient.h"
#include "net/UdpTransport.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <thread>

using namespace drakan::net;

int main(int argc, char** argv) {
    std::string host = "127.0.0.1", name = "Bot";
    int port = kDefaultPort, results = 0, seconds = 30;
    bool ready = false;
    std::string password, mods;
    int character = -1, uploadBytes = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto val = [&]() { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--port")
            port = std::atoi(val());
        else if (a == "--name")
            name = val();
        else if (a == "--host")
            host = val();
        else if (a == "--ready")
            ready = true;
        else if (a == "--results")
            results = std::atoi(val());
        else if (a == "--seconds")
            seconds = std::atoi(val());
        else if (a == "--password")
            password = val();
        else if (a == "--character")
            character = static_cast<int>(std::strtol(val(), nullptr, 16));
        else if (a == "--mods")
            mods = val();
        else if (a == "--upload-save")
            uploadBytes = std::atoi(val());
    }
    UdpTransport transport;
    if (!transport.available()) {
        std::fprintf(stderr, "no sockets\n");
        return 2;
    }
    ClientOptions co;
    co.name = name;
    co.password = password;
    std::stringstream list(mods);
    for (std::string m; std::getline(list, m, ',');)
        if (!m.empty())
            co.mods.push_back(m);
    MatchClient client(transport, co);
    const auto start = std::chrono::steady_clock::now();
    const auto nowMs = [&] {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
    };
    if (!client.connect(host, static_cast<uint16_t>(port), nowMs())) {
        std::fprintf(stderr, "cannot connect\n");
        return 2;
    }
    bool readySent = false, resultsSent = false, characterSent = false, uploaded = false;
    int seenCharacter = -1;
    bool joined = false;
    uint64_t lastState = 0;
    float x = 0;
    while (nowMs() < static_cast<uint64_t>(seconds) * 1000) {
        const uint64_t now = nowMs();
        client.tick(now);
        ClientEvent ev;
        while (client.pollEvent(ev)) {
            if (const auto* pc = std::get_if<PhaseChange>(&ev))
                std::printf("event phase=%d byHost=%d\n", static_cast<int>(pc->phase), pc->byHost ? 1 : 0);
            else if (std::get_if<DisconnectedEvent>(&ev))
                std::printf("event disconnected%s\n", client.rejected() ? " (rejected)" : "");
            else if (const auto* c = std::get_if<Chat>(&ev))
                std::printf("event chat %u: %s\n", c->player, c->text.c_str());
            std::fflush(stdout);
        }
        if (client.rejected()) {
            std::printf("event kicked: %s (reason %d)\n", client.rejectInfo().message.c_str(),
                        static_cast<int>(client.rejectInfo().reason));
            std::fflush(stdout);
            return 0;
        }
        if (client.connected()) {
            if (!joined) {
                joined = true;
                std::printf("event joined phase=%d\n", static_cast<int>(client.phase()));
                std::fflush(stdout);
            }
            if (character >= 0 && !characterSent && client.phase() == MatchPhase::Lobby)
                characterSent = client.sendCharacter(static_cast<uint16_t>(character));
            if (const RemotePlayer* me = client.self(); me && static_cast<int>(me->character) != seenCharacter) {
                seenCharacter = me->character;
                std::printf("event character=%04x\n", static_cast<unsigned>(me->character));
                std::fflush(stdout);
            }
            if (uploadBytes > 0 && !uploaded && client.phase() == MatchPhase::Playing && client.isCoopAuthority()) {
                std::vector<uint8_t> blob(static_cast<size_t>(uploadBytes));
                for (size_t i = 0; i < blob.size(); ++i)
                    blob[i] = static_cast<uint8_t>(i * 7);
                uploaded = client.uploadSave(client.config().level, "netbot save", blob);
                std::printf("event upload %s\n", uploaded ? "started" : "refused");
                std::fflush(stdout);
            }
            MatchClient::ReceivedSave got;
            if (client.takeReceivedSave(got)) {
                std::printf("event save level=%s bytes=%zu\n", got.level.c_str(), got.data.size());
                std::fflush(stdout);
            }
            if (ready && !readySent && client.phase() == MatchPhase::Lobby)
                readySent = client.sendReady(true);
            if (client.phase() == MatchPhase::Loading)
                client.sendLoadDone();
            if (client.phase() == MatchPhase::Playing && now - lastState >= 50) {
                lastState = now;
                PlayerState s;
                x += 1.0f;
                s.pos[0] = x;
                if (character >= 0)
                    s.character = static_cast<uint16_t>(character);
                client.sendState(s);
            }
            if (results && client.phase() == MatchPhase::Results && !resultsSent)
                resultsSent = client.sendResultsAction(static_cast<ResultsChoice>(results));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::printf("event done\n");
    return 0;
}
