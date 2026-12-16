# Network security review: transport, protocol, server, game receivers (2026-12-16)

Goal: an in-depth check of what a hostile player, a stranger on the internet, a spoofed source, a hostile server or a
LAN host answering discovery can do to the multiplayer code and the dedicated server, and fixes for what is reachable.
Reference: `docs/reference/netcode.md` "Security" (threat model, what is enforced, known limits). Tests:
`net_security_test` (new), `net_protocol_test`, `net_udp_smoke_test`.

## Scope read

`runtime/net`: `Protocol.cpp` (every decoder), `UdpTransport.cpp` (handshake, reliable channel, timers, discovery, the
server browser), `MatchServer.cpp` (join, password, kick, relays, hit and pickup claims, logs), `MatchClient.cpp`,
`ServerConfig.cpp`, `CampaignLevels.cpp`, `server/main.cpp`, `server/drakan-server.service`. Game side: every receiver in
`drakan_netplay.cpp`, `drakan_coop.cpp`, `drakan_coop_character.cpp`, `drakan_pvp.cpp`, `drakan_arena.cpp`,
`drakan_ghost.cpp`, `drakan_mp_death.cpp`, `drakan_settings_mp_hud.cpp` (a separate read-only pass traced each network
field to its sink).

## Findings and fixes

| Severity | Where | Problem | Fix |
| --- | --- | --- | --- |
| High | `UdpTransport.cpp` handshake | No return-routability check: a spoofed source could Connect, Ack and send a Hello blindly (sequence numbers start at 1), join as a player and have the server stream snapshots (about 24 KB/s) to the victim address for as long as one tiny keep-alive every 10 s arrived: a reflection amplifier. It also let one host take player slots and guess passwords from any number of fake addresses. | v17 cookie handshake: Connect, stateless Challenge (SipHash-2-4 of address, port and a 10 s window under a per-run random key), ConnectResponse; only then a peer. Connect is padded so the Challenge is no larger. At most 32 peers per IP address. |
| Medium | `UdpTransport.cpp` discovery | Query replies were limited per source address only: spoofed queries from many addresses reflected about 24 times their size without a total bound. | A global reply budget too (burst 64, 32 per second). |
| Medium | `MatchServer.cpp` `onHello` | Password compared with `!=` (early exit) and no limit on attempts: guessing was bounded only by the round trip. | Constant-time compare; 5 wrong attempts per remote address, then one per 5 s (`Transport::peerHost`); over the budget the password is not looked at. |
| Medium | `MatchServer.cpp` `onMapVote` | Every vote is rebroadcast reliably to everybody with no budget: a client voting in a loop filled every peer's reliable backlog, which disconnects them. | The chat budget (burst 8, 2 per second). |
| Medium | `MatchServer.cpp` `onCoopEvent` / `onCoopCreatures` | Any co-op guest's object events are relayed reliably to every other player with no budget (same backlog overflow). | A co-op relay budget per player (burst 1,024, 256 per second; a level's catch-up fits). |
| Medium | `MatchServer.cpp` `onHit`, `onPickupClaim`, `onPlayerState` | "out of range" hit rejections, pickup refusals and position resyncs were logged on every claim: a looping client filled the console and the `log` file. | A per-player budget for those lines (burst 20, 1 per second); the counters still count every refusal. |
| Medium | `drakan_ghost.cpp` `startWeaponChange` | A remote `PlayerState.weaponRight` / `weaponLeft` is looked up in the level's whole resource table: a peer could make every client spawn creatures, dragons or chests into its ghost's hand, as often as it liked. | `holdableRecord`: only melee (0x1000e) and bow (0x1004f) class records. |
| Medium | `drakan_coop.cpp` chest spew | The co-op authority's chest gold budget went into the engine's gold generator unclamped. | Clamped to 0..5,000 (the sentinel "no budget" kept). |
| Low | `drakan_ghost.cpp` `applyPose` | Remote clip times (any finite float) went into the guest skeleton channels. | Clamped to 0..10,000. |
| Low | `drakan_coop.cpp` `kMsgDied` | A creature death was applied from any sender (only the server's relay rule stood in the way). | Only from the co-op authority. |
| Low | `Protocol.cpp` decoders | Player id fields (PlayerJoin, PlayerLeave, Death, Hit, Respawn, Chat, Score, Ready, Vitals, PlayerState) accepted 0..255: a hostile server could add roster entries 17..255. The game keeps players in maps, so nothing overflowed. | 1..16 (0 where it means none). |
| Low | `MatchClient.cpp`, `ServerBrowser` | Text from a server or a discovery answer (chat, names, level, server name, map vote, mods) reached the UI with control characters (`GlyphText` turns some into button icons). | `cleanText` on receipt. |
| Low | `MatchServer.cpp` names and chat | C0 and DEL were refused, but UTF-8 encoded C1 controls (U+0080..U+009F, the 8-bit CSI among them) reached the server console. | Refused in names, dropped from chat. |
| Low | `MatchClient.cpp` snapshots | Positions were range checked by the server only. | Snapshot and neutral dragon positions beyond 4e6 units are dropped. |
| Low | `drakan_settings_previews.cpp`, `drakan_arena.cpp` | The preview cache (map vote names from the server) and the effect spawn queue had no bound. | 256 cache entries; 64 queued effects. |
| Low | `ServerConfig.cpp` | A too long password was echoed in the settings error (console and log); `max-hit-range = nan` switched the range check off. | The value is left out for `password`; the range must be finite. |
| Low | `drakan-server.service` | Hardened already (unprivileged user, read-only system, no new privileges), but devices, capabilities, kernel tunables, namespaces and address families stay open, and the service user owns its own binary. | Not changed here (the unit is being reworked with the server window). Recommended: `PrivateDevices=true`, empty `CapabilityBoundingSet=` / `AmbientCapabilities=`, `ProtectKernelTunables`, `ProtectKernelModules`, `ProtectKernelLogs`, `ProtectControlGroups`, `ProtectClock`, `ProtectHostname`, `RestrictAddressFamilies=AF_INET AF_INET6 AF_UNIX`, `RestrictNamespaces`, `RestrictRealtime`, `RestrictSUIDSGID`, `LockPersonality`, `MemoryDenyWriteExecute`, `SystemCallArchitectures=native`, `UMask=0077`, and the binary owned by root with only a data folder writable. |

Checked and fine: every `ByteReader` read is bounds checked and a length or count past the end allocates nothing (the
fuzzer feeds `0xffff` lengths); floats must be finite; the reliable receiver keeps no out-of-order buffer; acks outside
the window are ignored; the send backlog is bounded; events per poll are bounded; every player-id container on the game
side is a map; pickup, spawn, vote and character indices are range checked or looked up; co-op keys become handles only
through the key maps and `isLiveHandle`; level names from the server must be disc, mod or local map levels; preview file
names keep only `[A-Za-z0-9_-]`; every log helper passes network text as a `%s` argument; the server console prints the
password only as the word "password".

## Not fixed (documented in netcode.md "Security")

* No encryption or message authentication. Off-path injection of a player's datagrams (address and port known) and
  anything on path stay possible; the guide recommends a VPN for strangers on the internet.
* Remote clip ids go to the engine as sent; whether an unknown id is harmless was not verified.
* `LevelChange` in deathmatch comes from the lowest player id; duplicate player names are allowed.
* `server/main.cpp`, the new server window and the service unit are another change in progress and were not edited here.

## Protocol

v17: the transport handshake changed (old and new builds cannot connect to each other either way), and the decoders
refuse player ids above 16. No message layout changed.

## Verification

* `build/net-security` (runtime/net standalone, VS 2019): `ctest -C Release`, 46 tests (3 RAM tests skip without data):
  all pass, `net_security_test` among them (decoder fuzzing, a fuzzed live server, id checks, text cleaning, the
  password budget, vote and co-op relay floods, the log budget, the raw UDP cookie handshake). The same in a clean
  checkout of the commit before (so without the server window work in progress), plus
  `scripts/harness/dedicated_server_check.py` against that tree's `drakan_server`.
* Incremental game build and `scripts/harness/coop_dragon.py --name sec1`: PASS lines for both dragons and clean exits.
* Not covered by a run: a weapon change on a ghost after the class check (the co-op harness holds no weapon), and the
  service unit on a real systemd host.
