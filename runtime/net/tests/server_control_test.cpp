// The dedicated server's match control (MatchServer): a match started with nobody connected (late joiners drop into
// it), keep-running (no fall back to the lobby, the next match starts on its own), the settings a running match takes
// at once (limits, slots, password, server name, allowed characters) and the co-op save a match starts from.
#include "TestUtil.h"

#include <string>

using namespace drakan::net;
using namespace drakan::net::test;

namespace {

void emptyMatch() {
    ServerOptions o;
    o.config.fragLimit = 0;
    o.config.timeLimitSec = 0;
    Rig rig(o);
    CHECK(!rig.server->startMatch(rig.now)); // the player-facing start still needs somebody
    CHECK(rig.server->startMatchEvenEmpty(rig.now));
    rig.run(100);
    CHECK(rig.server->phase() == MatchPhase::Playing); // nobody to wait for while loading
    rig.run(5000);
    CHECK(rig.server->phase() == MatchPhase::Playing);
    // A late joiner drops into the running match.
    MatchClient& late = rig.addClient("Late");
    rig.run(200);
    CHECK(late.connected() && late.phase() == MatchPhase::Playing);
    CHECK(rig.server->player(late.playerId())->alive);
    // Without keep-running the last player leaving sends the match back to the lobby.
    late.disconnect();
    rig.run(200);
    CHECK(rig.server->phase() == MatchPhase::Lobby);
}

void keepRunning() {
    ServerOptions o;
    o.keepRunning = true;
    o.config.fragLimit = 0;
    o.config.timeLimitSec = 2;
    o.resultsDurationMs = 1000;
    o.startCountdownMs = 0;
    Rig rig(o);
    CHECK(rig.server->startMatchEvenEmpty(rig.now));
    rig.run(100);
    CHECK(rig.server->phase() == MatchPhase::Playing);
    MatchClient& a = rig.addClient("A");
    rig.run(200);
    CHECK(a.connected());
    a.disconnect();
    rig.run(200);
    CHECK(rig.server->phase() == MatchPhase::Playing && rig.server->players().empty());
    // The time limit runs with nobody in, the results come and the next match starts on its own.
    rig.run(2000);
    CHECK(rig.server->phase() == MatchPhase::Results);
    rig.run(1200);
    CHECK(rig.server->phase() == MatchPhase::Playing);
}

void liveSettings() {
    ServerOptions o;
    o.config.fragLimit = 10;
    o.config.timeLimitSec = 0;
    o.config.maxPlayers = 8;
    o.config.serverName = "Before";
    o.respawnProtectionMs = 0;
    o.maxHitRange = 0;
    o.maxSpeed = 0;
    Rig rig(o);
    MatchClient& a = rig.addClient("A");
    MatchClient& b = rig.addClient("B");
    rig.run(200);
    CHECK(rig.server->startMatch(rig.now));
    rig.run(100);
    a.sendLoadDone();
    b.sendLoadDone();
    rig.run(200);
    CHECK(rig.server->phase() == MatchPhase::Playing);
    for (int i = 0; i < 40 && rig.server->player(a.playerId())->kills < 2; ++i) {
        a.sendHit(b.playerId(), 0, 50);
        rig.run(400);
    }
    CHECK(rig.server->player(a.playerId())->kills >= 2);

    // Name, slots, password, limit: in at once; the clients get the new config.
    ServerOptions next = rig.server->options();
    next.config.serverName = "After";
    next.config.maxPlayers = 1; // never below the players in
    next.password = "late";
    next.config.timeLimitSec = 900;
    CHECK(rig.server->applyLive(next));
    rig.run(100);
    CHECK(rig.server->config().maxPlayers == 2 && rig.server->config().serverName == "After");
    CHECK(a.config().serverName == "After" && a.config().timeLimitSec == 900);
    CHECK(rig.server->info().passwordProtected && rig.server->phase() == MatchPhase::Playing);
    CHECK(a.connected() && b.connected()); // players already in stay
    next.config.maxPlayers = 4;
    CHECK(rig.server->applyLive(next));
    MatchClient& noPw = rig.addClient("NoPw");
    rig.run(200);
    CHECK(noPw.rejected() && noPw.rejectInfo().reason == RejectReason::BadPassword);
    MatchClient& withPw = rig.addClient("WithPw", 0, "late");
    rig.run(200);
    CHECK(withPw.connected());
    next.password.clear();
    CHECK(rig.server->applyLive(next));
    CHECK(!rig.server->info().passwordProtected);
    // A frag limit lowered below the leader's kills ends the match.
    next.config.fragLimit = 1;
    CHECK(rig.server->applyLive(next));
    CHECK(rig.server->phase() == MatchPhase::Results);
    // The mode is not a live setting.
    next.config.mode = MatchMode::Coop;
    CHECK(rig.server->applyLive(next) && rig.server->config().mode == MatchMode::Deathmatch);
}

void allowedCharacters() {
    ServerOptions o;
    o.config.mode = MatchMode::Coop;
    o.config.level = "Level 1A - Surdana";
    o.config.allowedCharacters = {0x0e88};
    Rig rig(o);
    MatchClient& a = rig.addClient("A");
    rig.run(200);
    CHECK(a.config().allowedCharacters.size() == 1 && a.config().allowedCharacters[0] == 0x0e88);
    collect(a);
    a.sendCharacter(0x16bf);
    rig.run(600);
    CHECK(rig.server->player(a.playerId())->character == 0);
    bool told = false;
    for (const ClientEvent& e : collect(a))
        if (const Chat* c = std::get_if<Chat>(&e))
            told = told || c->text.find("not allowed") != std::string::npos;
    CHECK(told);
    a.sendCharacter(0x0e88);
    rig.run(600);
    CHECK(rig.server->player(a.playerId())->character == 0x0e88);
    // Taken off the list while picked: back to Rynn.
    ServerOptions next = rig.server->options();
    next.config.allowedCharacters = {0x16bf};
    CHECK(rig.server->applyLive(next));
    CHECK(rig.server->player(a.playerId())->character == 0);
    // In a match a relayed PlayerState with a character that is not allowed goes out as Rynn.
    MatchClient& b = rig.addClient("B");
    rig.run(200);
    CHECK(rig.server->startMatch(rig.now));
    rig.run(100);
    a.sendLoadDone();
    b.sendLoadDone();
    rig.run(200);
    PlayerState s;
    s.character = 0x1797;
    for (int i = 0; i < 5; ++i) {
        a.sendState(s);
        rig.run(60);
    }
    PlayerState seen;
    uint32_t t = 0;
    CHECK(b.newestSample(a.playerId(), seen, t) && seen.character == 0);
}

void launchSave() {
    ServerOptions o;
    o.config.mode = MatchMode::Coop;
    o.config.level = "Level 1A - Surdana";
    o.startCountdownMs = 0;
    Rig rig(o);
    std::vector<uint8_t> blob(40000);
    for (size_t i = 0; i < blob.size(); ++i)
        blob[i] = static_cast<uint8_t>(i * 13 + 1);
    rig.server->setLaunchSave(blob, "Level 3B - Crystal Mine", "Crystal Mine");
    MatchClient& owner = rig.addClient("Owner");
    MatchClient& guest = rig.addClient("Guest");
    rig.run(200);
    CHECK(rig.server->startMatch(rig.now));
    // Changing the next start while the current owner is downloading must not cut off that transfer.
    rig.run(10);
    rig.server->setLaunchSave({}, "", "");
    rig.run(300);
    CHECK(owner.config().level == "Level 3B - Crystal Mine" && guest.config().level == "Level 3B - Crystal Mine");
    MatchClient::ReceivedSave got;
    CHECK(owner.takeReceivedSave(got) && got.data == blob && got.level == "Level 3B - Crystal Mine");
    CHECK(!guest.takeReceivedSave(got)); // only the world owner gets it
    CHECK(!owner.takeReceivedSave(got)); // taken once
    rig.server->endMatch(rig.now);
    CHECK(rig.server->resultsChoice(ResultsChoice::Rematch));
    rig.run(200);
    CHECK(rig.server->config().level == o.config.level);
    CHECK(owner.config().level == o.config.level && guest.config().level == o.config.level);
    CHECK(!owner.takeReceivedSave(got));
}

} // namespace

int main() {
    emptyMatch();
    keepRunning();
    liveSettings();
    allowedCharacters();
    launchSave();
    std::puts("net_server_control_test ok");
    return 0;
}
