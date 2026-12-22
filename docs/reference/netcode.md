# Netcode: protocol v19, authority model, `runtime/net`

Status 2026-10-31 (later): protocol v6 adds the **co-op game mode** and a real `LevelChange` message (see "Co-op mode
(protocol v6)"); co-op rides the same session as deathmatch and the hidden `@@LC` chat line is gone. Earlier the same day: the protocol, match state machine, transports and the headless `drakan_server` exist and are tested;
the game side has ghosts, a Multiplayer title menu with host / join / lobby (see "Multiplayer menu") and LAN discovery (see
"Playing over the network (spike)"; plan in
`docs/proposals/level-editor-and-multiplayer.md`) PvP combat (see "PvP") and the whole menu -> deathmatch -> results -> next match flow with an in-game HUD (see
"Match flow and HUD"). Rationale for the model: `docs/journal/2026-10-31/multiplayer.md`.

## Layout

| Path | What |
| --- | --- |
| `runtime/net/include/net/Transport.h` | Abstract transport: `listen`, `connect`, `send` on `Channel::Reliable` (ordered, exactly once) or `Channel::Unreliable`, `poll` events (`Connected`, `Disconnected`, `Message`), opaque `PeerId`s. Messages <= `kMaxPacketPayload` (1280 bytes since v8). |
| `net/Protocol.h` | Messages, `ByteWriter` / bounds-checked `ByteReader`, `encode<T>` / `decode<T>`. Explicit little-endian; `f32` is IEEE bits; non-finite floats fail the reader. |
| `net/MatchServer.h` | Authoritative match: roster, phases, damage, score, respawn. `tick(nowMs)` with an explicit clock (deterministic in tests). |
| `net/MatchClient.h` | Handshake, roster, per-player snapshot buffer with interpolation, event queue (`std::variant`). |
| `net/LoopbackTransport.h` | In-process; `LoopbackNetwork` has a virtual clock, optional one-way latency and unreliable loss. |
| `net/ServerBrowser.h` | LAN / direct discovery client: `queryLan()` (broadcast + loopback, ports 47800..47809), `queryHost()`, `poll()` returns merged `ServerEntry`s (v5). |
| `net/UdpTransport.h` | IPv4 UDP, non-blocking; answers `Query` datagrams through `setQueryResponder` (v5). Winsock on Windows, BSD sockets elsewhere (kept out of headers). Not built for Emscripten. |
| `runtime/net/server/` | `drakan_server`, released as `DrakanServer.exe` in `DrakanServer-win64.zip` and `DrakanServer` in `DrakanServer-linux-x64.zip` (see "Dedicated server"): settings from `server.ini` and the command line (`net/ServerConfig.h`), co-op campaign or deathmatch, stdin console. No game, no ISO. |
| `runtime/net/tests/` | `net_protocol_test`, `net_match_test`, `net_coop_test` (v6: relay rules, co-op session, level change, version mismatch), `net_loopback_e2e_test`, `net_udp_smoke_test` (exit 77 = skipped when sockets are unavailable)., `net_server_config_test` (server.ini, campaign level names, co-op / deathmatch level choice, the shipped `server.ini`). |

A browser build needs a WebSocket / WebRTC `Transport` in `src/`; nothing above `Transport` may rely on more than the
two channel guarantees. Unwritten.

## UDP wire layer

Datagram = `'D' 'K'` + type byte. Types: Connect (8 zero bytes since v17), Challenge (9, v17: 8 byte cookie),
ConnectResponse (10, v17: the cookie echoed), ConnectAck, Disconnect (empty), Unreliable (payload), Reliable
(`seq u32` + payload), Ack (`next expected seq u32`, cumulative, doubles as keep-alive every 1 s), Query (7) and
QueryReply (8) (v5, no connection: an encoded `Query` / `ServerInfo` message, see "LAN discovery"). Reliable channel:
per-peer sequence, receiver accepts only the next sequence, sender resends unacked packets every 150 ms (window 128,
excess queued). Each peer can queue at most 2,048 reliable messages or 512 KiB of waiting payload,
whichever comes first. A full queue disconnects that peer so ordered messages cannot silently disappear.
The send window holds up to 128 × 1,280 bytes of payload separately. Connect retried every 250 ms for 5 s; a peer silent for 10 s is dropped.

Handshake (v17): the client sends Connect; the listen side answers with a Challenge holding a cookie, a SipHash-2-4 of
the source address and port and a 10 s window under a random key of that server run, and keeps nothing; the client echoes
it in ConnectResponse (and keeps sending Connect, so a forged Challenge cannot wedge it); only a valid cookie of the
current or the previous window creates the peer, raises `Connected` and gets the ConnectAck. A v16 client's empty Connect
gets no answer (it times out; its server list does not show v17 servers either, since `Query` is answered only for the
same protocol version). See "Security".

A UDP drain loop reads up to 512 datagrams per tick, then returns to the caller. The transport validates packet lengths
before updating peer liveness, accepts cumulative acknowledgements within the sent window, and builds unreliable packet
headers and payloads without a heap allocation. A full discovery source table is swept at most once a second.

The transport uses source addresses and ports for peer association. The wire protocol sends gameplay traffic and lobby
passwords in plaintext and supplies no cryptographic peer authentication. Public hosting needs an authenticated,
encrypted transport. The dedicated server enforces match roles, while co-op peers still simulate their own worlds and
share some object interactions. See the [multiplayer guide](../guides/multiplayer.md#hosting-over-the-internet).

## Results screen, custom modes, dedicated server (2026-11-01, no version bump)

Addenda on v8, every new field is trailing and optional (older peers read the old body, see `net_protocol_test`).

| Message | New |
| --- | --- |
| `ResultsAction = 30` (C>S, reliable) | `u8 choice`: 1 back to the lobby, 2 next map, 3 rematch. Honoured only in the Results phase and only from the host (`hostPlayer()`, the longest connected player) |
| `PhaseChange` | trailing `u8 byHost`: the change follows a host's results choice, not the results timer |
| `PhaseChange` (2026-11-02) | second trailing `u8 endReason` (Results only: 1 frag limit, 2 time limit, 3 ended, 4 last one standing; 0 / absent = the client infers it as before). A client whose last opponent left (gone from its roster, nobody eliminated) logged "time limit"; it now shows the server's reason |
| `Status` | trailing `u8 host`: the host's player id (`MatchClient::hostPlayer()`; the lobby's host mark and the results buttons use it) |
| `Score` | trailing `i32 score`, `i32 teamScore[4]`: points per player and team (a standard match: score = kills, teamScore = team kills) |
| `Score` (2026-11-02) | further trailing `u8 lives` (255 = no limit), `u8 eliminated`: a mode with `lives` (older servers omit them) |
| `MatchConfig` / `Welcome` config | trailing `str modeId` (<= 32): the custom game mode of the match |
| `PlayerJoin` | `team` may be 0..3 (was 0..1) |

`DRAKAN_MP_PORT` (read by `net::basePort()`): the first UDP port a server listens on and the LAN sweep probes (ten ports from
it), default 47800. Test rigs that must not meet other instances on the PC set it (the menu harness has `--port`).

### Results screen

The results phase draws the standings and four buttons (`gameui::mp::ResultsMenu`, laid out by `resultsButtonRects`): **Back to
lobby**, **Next map**, **Rematch** (co-op: Back to lobby, Play / Try again, Leave) and **Leave**. The overlay owns the input
while the results are up (`InputModule::setHostScreen`, so Rynn stands still): Left / Right (D-pad) move the focus over the
enabled buttons, Confirm presses, the mouse hovers and clicks. Only the host's buttons are live; a guest sees them greyed and
"Waiting for the host to choose", and can still Leave.

* Back to lobby: `ResultsAction(1)`; the server runs the same code as the results timer (`returnToLobby`: everybody to the
  lobby, ready flags cleared) but marks the PhaseChange `byHost`.
* Rematch: `ResultsAction(3)`: lobby (byHost), then `startMatch()` (the 3 s start countdown of the listen server, Status
  shows it), so the same map and rules load again.
* Next map: `ResultsAction(2)`: `ServerOptions::rotation` (the game fills it with every installed multiplayer map, the
  dedicated server with the whole catalog) is walked from the current map to the next one the mode fits (`modeFitsArena`;
  wraps around), the match config and the arena change (MatchConfig broadcast), then the same start. Co-op has no rotation: it is
  the same level again.
* Leave: `leave()` (the server removes the player when the connection drops) and the game goes to the title.
* A `byHost` PhaseChange to the lobby or a local Leave requests a return to the title. Loading a subsequent match also
  requests the title if the previous match is still open, including after automatic rotation. `autoTitleTick` taps START
  until the pause menu binds, then queues `QuitToTitle` through the modern pause menu. The title launches the pending map
  through the New Game path. The return request times out after 45 seconds.

### Map vote (2026-11-01, no version bump)

At the start of a non-co-op results phase the server (`MatchServer::updateVote`) offers up to three maps: the maps of
`ServerOptions::rotation` that follow the current one and fit the mode; fewer than three are filled up with the current map
(two choices at least; a rotation with no other map, co-op or no rotation: no vote). `MapVote` (type 31, C>S, reliable,
Results only; candidate index or `kNoVote` to withdraw; a vote can be changed) and `MapVoteState` (type 32, S>C, reliable:
candidate names, tally per candidate, `winner`) on every change. When the results end (timer, **Back to lobby** or **Next map**)
the leading candidate (ties: lowest index; no votes: nothing changes) becomes the map (`leaveResults` -> `applyArena`, lobby
only) before the lobby or the next countdown; **Next map** without a vote walks the rotation as before, **Rematch** ignores the
vote. A voter that leaves takes the vote with it. Client: `MatchClient::sendMapVote / mapVote() / myMapVote()`; the game:
`drakan_netplay::voteMap`, `Scoreboard::voteNames / voteTally / voteMine / voteWinner`; the screen: `HudState::vote`
(`VoteCandidate` with the map picture id), `mapVoteRects / mapVoteFrame` (click a card, or Q / E = LB / RB cycle the pick).
The cards show the cached map pictures (`ImageKind::LevelPreview`), the drawn sketch for maps without one. Tests:
`net_map_vote_test`, `gameui_mapvote_test`.

When an admin changes the rotation during voting, votes follow their map names. Removing a map removes its votes.
With fewer than two choices the cards disappear. Each new arena caps the configured player limit for that map alone.
Moving from a six-player arena to an eight-player arena restores all eight slots when the host requested eight.

### Dedicated server

`drakan_server` (CMake target in `runtime/net`; the release ships it as `DrakanServer.exe` in `DrakanServer-win64.zip`) runs
a `MatchServer` over `UdpTransport` with no game and no disc. It serves both co-op and PvP; the client side is the same
**Multiplayer > Join Game** (LAN list on ports 47800..47809, or **Add Server** with `address:port`) as for a listen
server: the client follows the server's `MatchConfig` (mode, level, map) and has no host role, so a guest's lobby shows
**Ready** but no **Start Match**.

**Settings.** Every option is a `key = value` line of a settings file and a `--key value` command line option
(`net/ServerConfig.h`: `applyServerSetting`, `applyServerConfigText`, `finalizeServerConfig`). The server reads
`--config FILE`, else `server.ini` in the current folder, else `server.ini` next to the exe (`--no-config` skips it), then
the command line on top. In the file, `#` / `;` start a comment line, `[sections]` are ignored, an empty value keeps the
default, double quotes keep spaces at the ends of a value, and a bad line is reported as `file:line:` and stops the
server. The shipped `runtime/net/server/server.ini` lists every key with a comment; `net_server_config_test` loads it.

**First-time setup** (2026-12-17, `server/ServerSetup.{h,cpp}`). While `setup-done` is not yes (the shipped
`server.ini` says no) or with `--setup`, the window opens on a setup page and an interactive console (stdin is a
terminal) asks the same five steps; the server is not started until it is done. Steps: the game folder
(`scanGameFolder`: drakan.exe or drakan.ini there; the disc image from drakan.ini `iso` or a `Drakan*.iso` beside it or
in a parent; `<folder>/mods`; `<folder>/mp_maps.ini`; the packs on in `mods/mods.ini`), the disc image (`detectDisc`
opens it with `hle::IsoFs` and reads only SYSTEM.CNF BOOT2), the required disc profile (dropdown: any, or a
`net::knownDiscProfiles()` entry, kept in step with `scripts/buildtool/regions.json` by
`scripts/tests/test_server_disc_profiles.py`), the mods folder with tick-box dropdowns for `required-mods` (ids) and
`mods` (names), map pack files, then name, port, game type and password. `setupSettings()` turns the answers into
`set` lines (the window posts them, then `save` and `server start`); the console applies them and saves before the
start. `--no-config`, `--headless` and piped stdin never run it (a service or the harness starts as configured; the log
says setup was never run). `profile-hash` takes `pal` / `usa` / `any` as well as a hex hash; `game-folder`, `iso` and
`setup-done` are setup-only keys the match never reads.

| Key | Default | Meaning |
| --- | --- | --- |
| `port` | 47800 (`DRAKAN_MP_PORT`) | UDP port. The LAN list probes 47800..47809 |
| `bind` | every interface | listen on one IPv4 address (`UdpTransport::setBindAddress`). Some systems then miss LAN broadcasts; Add Server still works |
| `theme` | `retro` | Windows server window style. Choose `retro` (Order of the Flame) or `pages` (the Drakan PC site). Both are valid on headless hosts. |
| `name`, `password`, `max-players` | | server list name, join password (plaintext, v5), 1..16 |
| `mode` | `dm` (the shipped ini: `coop`) | `coop`, `dm`, `tdm` |
| `teams` | 2 | Standard team deathmatch supports 2, 3 or 4 teams. Each needs a player slot on the server and the map. Custom modes supply their own team count. |
| `level` | see below | co-op start level or deathmatch map |
| `maps` (repeatable) | | Extra INI files or explicitly selected ZIP or folder packs with `maps/*.ini`. Later definitions of the same id win. |
| `arena-group` | `all` | Use all compatible maps or limit the rotation and vote to `air` (Dragon's Duel), `ground` or `master` (Dragon Master). |
| `game-mode` | | A custom versus ruleset (`[mode <id>]`). Quick Frags uses `instagib-lite`. |
| `frag-limit`, `time-limit`, `damage-scale`, `respawn-ms`, `max-hit-range` | 20, 600, 3, 3000, 900 | deathmatch rules |
| `ready-start` | yes | start when every connected player is Ready (`ServerOptions::startWhenAllReady`) |
| `auto-start`, `lobby-countdown` | 2, 5 s | also start once N players are connected (0 = never) |
| `start-countdown`, `results-sec`, `host-kick` | 5 s, 15 s, no | match start countdown, results time, host kick and results buttons |
| `log`, `status-sec`, `tick-rate`, `profile-hash`, `mods` | | log file, periodic player table, ticks per second, required disc profile, mods text in ServerInfo |
| `command-file` | off | console commands for a server without a console (see "Admin command layer") |
| `campaign` | the disc's | co-op: the `campaign` id of a campaign pack in `mods-folder` (see "Match control") |
| `map-rotation` | every map | deathmatch: the maps Next map, the vote and `nextmap` may use, in order |
| `friendly-fire` | no | team deathmatch: team mates can hurt each other |
| `allowed-characters` | all | co-op characters players may pick (`net/CoopCharacters.h`), Rynn always |
| `required-mods`, `mods-folder` | none, `mods` | mod pack ids every player must have; where the server finds packs |
| `keep-running`, `start-empty` | no, no | the match never falls back to the lobby; the first match starts at server start |
| `server-saves`, `saves-folder`, `saves-max` | yes, `saves`, 50 | co-op saves the server keeps (see "Match control") |

**Co-op vs PvP.** `finalizeServerConfig` resolves the level once all settings are in:

* `mode = coop`: the level must be a campaign level, named in full, by code (`1A`, `level 4b`, `8`) or by place
  (`Surdana`, `northern tundra`). Both the server and game use the 13 playable disc levels in
  `common/DiscLevels.h`. Code `6` selects Valley of the Fallen. The unused Transition to Desert exit has no level file.
  Empty = `Level 1A -
  Surdana`. A multiplayer map name and a `game-mode` are refused; an unknown name is kept with a note (a mod pack level
  every player must install). No arena, no rotation. The first player to join owns the creature world; when it leaves the
  longest-connected player takes over (see "Co-op mode"), so a dedicated co-op session survives any player leaving. The
  server keeps the exit route (`coopRoute_`) for late joiners.
* `mode = dm | tdm`: a multiplayer map name or id gives the arena; empty = the first catalog map that fits the mode (or
  the `game-mode`). A campaign level name (any spelling above) is played with its campaign stripped when no group
  or explicit rotation is selected. A group uses the imported `ootf_order` for automatic rotation. An explicit
  `map-rotation` narrows and orders the group. The server checks team capacity, allowed modes and required objectives
  before offering a map. Dragon Master requires the dragon pad and Soul Crystal. A smaller map limits the lobby
  for that map. Later maps can use the configured player limit again.

Before 2026-12-16 a server started without `--level` advertised an empty level, which every client refused ("Level files
mismatch"), and a lobby could only start through `--auto-start` or the console (nobody had a Start button).

**Starting.** With `ready-start` the lobby starts the match countdown once every connected player is Ready (one player is
enough for co-op alone); a player taking Ready back during that countdown cancels it. `auto-start N` starts once N players
are connected. The console `start` always works.

**Admin command layer** (`runtime/net/server/ServerHost.{h,cpp}`, `ServerSettings.{h,cpp}`, library
`drakan_server_host`). Every admin action is a console command line, whatever the front end: the window's buttons post
the same lines the text console reads, so the window and the console can do the same things by construction.
`serverCommands()` is the command table (name, aliases, usage, summary, details, example: `help`, `status`, `players`,
`kick <id|name> [reason]`, `say`, `start`, `end`, `nextmap`, `rematch`, `lobby`, `restart`, `mode <coop|dm|tdm|id>
[level]`, `level`, `levels`, `maps`, `modes`, `rotation`, `characters`, `mods`, `campaigns`, `saves`, `set <key>
<value>`, `get [key]`, `save [file]`, `load [file]`, `server <start|stop|restart>`, `quit`); `serverSettings()` lists
every server.ini key with its label, group, help, default and when a change applies on a running server:

* **now** (since 2026-12-16, also during a match): `name`, `password`, `max-players`, the match rules (`frag-limit`,
  `time-limit`, `damage-scale`, `respawn-ms`, `friendly-fire`, `max-hit-range`, `allowed-characters`,
  `required-mods`), the start rules, `results-sec`, `host-kick`, `keep-running`, `map-rotation`, the co-op save
  settings, `log` (reopened), `status-sec`, `command-file`, `profile-hash`, `mods-folder`, `mods`.
  `ServerHost::applyLiveSettings` builds the config from the settings, keeping the next-match keys at what the running
  match uses, and calls `MatchServer::applyLive()`, which copies only those fields, never lowers `maxPlayers` below the
  players connected, re-checks every player's character, broadcasts the `MatchConfig` when a field the clients show
  changed (limits, name, slots, allowed characters) and checks the match end at once (a frag limit lowered below the
  leader ends the match). A password set during a match applies to the next Hello; players already in stay;
* **next match**: `mode`, `teams`, `arena-group`, `campaign`, `level`, `maps`, `game-mode`. `ServerHost` rebuilds the whole
  `DedicatedServerConfig` from the settings (`finalizeServerConfig`, so a level that does not fit the mode is refused
  before anything changes) and calls `MatchServer::applyOptions()` when the phase is Lobby: at once in the lobby, else
  when the results give way to it. The server also checks for pending settings before loading, since a zero-countdown
  restart or an always-on server can pass through the lobby within one tick.
  `applyOptions` (lobby only) swaps the options, keeps `serverId`, raises `maxPlayers` to the connected count, broadcasts
  the `MatchConfig` and drops the old map vote. A change in team count immediately redistributes the lobby roster
  (`fixTeams`). `MatchServer::resultsChoice()` is the host's results screen buttons for the admin (`nextmap`, `rematch`,
  `lobby`, `restart`);
* **restart**: `port`, `bind`, `tick-rate`, `start-empty` (`server restart` closes and reopens the listener).

The console and window can restart a match with no players and end it while a level loads. With `host-kick = no` the
server sends a zero host ID and keeps results controls with the administrator. With it enabled, the longest connected
player gets the lobby kick control and results buttons. Either way, players can vote and the co-op world owner can migrate.

The replies of `set` and `get` say which of the three applies; the password's value is never shown or logged (`set
password` answers "password set" / "password cleared", `commandForLog()` hides it in the command-file and window echo).

`save` merges the values into the settings file it was read from: comments, order and unknown lines stay, a key missing
from the file is appended under a heading, a value with spaces at its ends is quoted; with no file it writes a commented
file of every setting. It writes `<file>.saving` and renames it over the file. `kick` takes an id only in 1..16 (larger
numbers are names), so an id cannot wrap around to another player.

**Threads.** `MatchServer` is not thread safe; only the server thread (`ServerHost::run()`: `pump()` at the tick rate, the
listener stopped when it ends) touches it. Other threads call `post(line)` (a mutex-guarded queue), `snapshot()` (a
`HostSnapshot` rebuilt after every tick under a mutex: phase, mode, level, countdown, players with team, ready, score, k/d,
ping, host and co-op world owner, the join addresses, the settings and the level / map / mode catalogs) and `logSince(seq)`
(the last 4000 log lines with sequence numbers). `log()` writes stdout (errors to stderr), the `log` file and that ring.

**Window, console, headless** (`main.cpp`). Windows builds two programs from `main.cpp`: `drakan_server_window`
(`WIN32`, GUI subsystem, `/ENTRY:mainCRTStartup`, `DRAKAN_SERVER_GUI_SUBSYSTEM`), shipped as `DrakanServer.exe`, which
Explorer starts without creating a console (no flash), and `drakan_server` (console subsystem), shipped as
`DrakanServerConsole.exe` for terminals, scripts and the harness. Both have the window and pick:

| How it starts | Front end |
| --- | --- |
| `--window` (or `--gui`) | the window |
| `--console` | the text console (stdin commands, banner) |
| `--headless` | no window, no banner; stdin commands still work when there is input, plus `command-file` |
| no flag, `DrakanServer.exe` | the window |
| no flag, `DrakanServerConsole.exe` or Linux | the text console |

Given any argument, the window program attaches to its parent's console (`AttachConsole(ATTACH_PARENT_PROCESS)`, or
`AllocConsole` for `--console`) and points the C streams at `CONOUT$` / `CONIN$`, except a standard handle that already
is a pipe or file, so `--help`, errors and piped scripts work; a terminal does not wait for a GUI program, so the
interactive console is `DrakanServerConsole.exe`. When the console program starts the window or headless mode with a
console of its own (`GetConsoleProcessList` returns 1), `FreeConsole()` closes it. Linux has no window (`--window`
exits 2 with a message); the systemd unit runs `--headless`.

`command-file` is the admin channel of a server without a console: once a second, if the file exists and is not empty,
it is renamed to `<file>.running`, read, deleted, and each line (not `#`) runs as a command, the replies going to the
log. Whoever can write it administers the server, so it is refused (with one log line) when it is a symbolic link, and
on Linux also when the file or its folder is writable by others or the file belongs to another user. It is local only;
there is no network admin port.

**Window** (`ServerWindow.cpp`, Windows only, `DRAKAN_SERVER_WINDOW`: Win32, Direct3D 11 with a WARP fallback, Dear
ImGui `drakan::imgui_dx11`, the Gelasio faces from `third_party/fonts`, Consolas for the log, the game's icon through
`DrakanServer.rc`). The host runs on its own thread; the window only posts commands and reads snapshots. Header: state,
phase, mode, level, players, uptime, Start / Stop, and the join addresses (`localAddresses()`: this PC's IPv4 addresses,
private ranges first, or `bind`) in one selector with Copy. Tabs: **Players** (table, Kick with a confirmation and reason, message to
everyone), **Match** (the picture of the running map, start (also with nobody), end, restart, next map, rematch, back to
lobby, next match game type, campaign or arena group, and compatible level or map). **Apply** submits those choices
together through `ServerHost::postSettings` so the operator can change several interdependent settings at once.
**Maps** (the rotation: tick, order, picture and details of the selected map; posts
`rotation add|remove|move|clear`, `level`), **Co-op** (campaign picker, allowed characters as `characters
allow|deny|all`, the server's co-op saves with `saves launch|fresh|rename|delete|import`), **Mods** (the packs of
`mods-folder` with `mods require|optional`, `mods rescan`, Browse for the folder), **Settings** (every
`serverSettings()` entry with help and a now / next match / restart badge; Apply posts `set`, Save posts `save`; file
and folder settings have a Browse button, File offers Reload file / Save as / Load from).

**Appearance.** In **Settings**, select **Retro (Order of the Flame)** or **GitHub Pages** for an immediate
preview. **Undo changes** cancels the preview. **Apply changes** uses the theme for this session and **Save to file**
keeps it for the next launch. The console equivalents are `set theme pages` or `set theme retro`, then `save`.
The setting stays with the server configuration. It does not enter a match packet or change the players' menus.
`ServerTheme.cpp` loads both font sets into one atlas, including the retro metal texture. The site theme uses
Segoe UI and Palatino when available. Both Windows executables embed the site SVGs in `DrakanServer.rc` and
rasterize them once with Direct2D. Older systems without SVG support keep text and controls.

The Settings filter matches a label, section or ini key and keeps edits across searches. The Match tab shows a
second preview when the selected map changes. Otherwise it links directly to the rules, rotation or co-op saves.
**Collapse** reduces the log to its latest line without stopping collection. **Expand** restores command entry.

Map pictures: CMake writes `MapPictures.rc` (one `RCDATA` resource per `scripts/buildtool/kit/art/maps/*.png`, named after
the file in capitals, every other character `_`) into `drakan_server_window` only; the window looks a map's name up the
same way ("Hill of Fire (ground)" -> `HILL_OF_FIRE__GROUND_`), decodes it with WIC (`IWICImagingFactory`, scaled to 640
wide) into a Direct3D texture on first use. Campaign levels (their pictures come from the disc, which the server does not
have) and maps without a picture get a card with the level code and name over the site's skyline. The console
program's window uses these cards for all maps. Browse runs `IFileOpenDialog` / `IFileSaveDialog` (`FOS_PICKFOLDERS` for folders) on a thread of its own with
COM, so the window keeps drawing; the chosen path (relative when inside the server's folder) goes out as the normal
`set` / `save` / `load` / `saves import` line. The **Server log** panel shows `logSince()` and takes
commands (Tab completes, Up / Down history). Closing with players connected asks first; then the host stops the listener
(players told) and the process exits. The exe needs only Windows system DLLs (`d3d11`, `d3dcompiler_47`, ...); it stays
one static file. `DRAKAN_SERVER_WINDOW_SELFTEST="kick=<name>;tab=<match|maps|coop|mods|settings>;focus=<setting>;
map=<name>;shot=<sec>@<file.png>;close=<sec>"` drives the window's own kick dialog and close path and writes its back
buffer to a PNG (works with the screen off) for screenshots (`build/server-gui/`).

**Tests.** `net_server_host_test` walks the command table (every command has usage, help and an example that parses to
it, aliases are unique, `help <cmd>` shows the usage, an unknown command points to `help`, commands that need a running
server say how to start it), sets and gets every setting, checks `save` keeps every comment line of the shipped
server.ini and loads back, and runs the commands against a live match over the loopback transport (players, status,
say, set / mode / nextmap in the lobby and waiting during a match, end, lobby, restart, kick with reason, server stop /
start, restart settings). It also fails when `README.txt` lacks a command's usage line or a setting, or the shipped
`server.ini` lacks a key, so the user docs cannot drift from the code.

The console prints one line a second while a countdown runs (`match starts in N s`, `next match (lobby) in N s`) and the
player table every `status-sec`. `log FILE` appends everything the log shows, between `---- DrakanServer started` /
`stopped` lines with the local time.

**Shutdown.** `quit`, Ctrl+C, Ctrl+Break, SIGTERM, closing the console window (`SetConsoleCtrlHandler`, Windows only, in
`main.cpp`) or closing the server window stop the loop (`server stop` does the same without exiting); the server sends the chat line "The server is shutting down", ticks 300 ms so it goes out, then
`MatchServer::disconnectAll()` sends each peer the transport's Disconnect, so clients leave at once instead of timing out
after 10 s.

**Release asset.** `scripts/buildtool/package_server.py` configures `runtime/net` alone (`DRAKAN_BUILD_RUNTIME_TESTS=OFF`,
static MSVC runtime `CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded`, Visual Studio from `vs_toolchain.py`) under
`build/server-release`, builds `drakan_server`, checks `--help`, and writes `build/release/DrakanServer-win64.zip`
(`DrakanServer/DrakanServer.exe`, `server.ini`, `README.txt`, `LICENSE.txt`; `--exe PATH` packs an existing build).
`release.yml` runs it after the builder kit, stages the zip with the Setup (Defender gate, `SHA256SUMS.txt`) and uploads
it; `release-scan.yml` scans it with the other zips. No ISO, no game data, no generated code goes into it.

**Linux release asset.** On Linux the same script links libstdc++ and libgcc statically and strips the binary (`-static-libstdc++
-static-libgcc -s`), so it needs only glibc (2.35, the `ubuntu-22.04` runner it is built on), and writes
`DrakanServer-linux-x64.zip`: `DrakanServer` (stored with Unix mode 755, so `unzip` keeps it executable), `server.ini`,
`README.txt`, `LICENSE.txt` and `drakan-server.service` (a hardened systemd unit: `--headless`, the program and
`server.ini` in a root-owned `/opt/drakan-server`, the service user writing only its `StateDirectory`
`/var/lib/drakan-server` for the log and the command file, no capabilities, `ProtectKernel*`, `RestrictAddressFamilies`,
`MemoryDenyWriteExecute`, `UMask=0077`). `release.yml`
job `server-linux` attaches it after the release is published, with its own `SERVER-LINUX-SHA256SUMS.txt`;
`build-tools.yml` packages it in the Linux CI job on every push. Console lines are trimmed of a trailing CR, spaces and
tabs (a console fed from Windows sends CR LF). The wire format is byte-explicit, so a Windows client and a Linux
server interoperate: `dedicated_server_check.py --wsl-server /path/to/DrakanServer` runs the Linux server in WSL with the
Windows bots connecting to the WSL address (2026-12-16: all 9 checks ok).

Check: `scripts/harness/dedicated_server_check.py --bin <dir with drakan_server.exe and drakan_netbot.exe>` (server
plus two `drakan_netbot` clients over UDP: countdowns, ping, kick, the host's rematch) and
`scripts/harness/server_match_control_check.py --bin <dir>` (see "Match control").

### Match control (protocol v18, 2026-12-16)

**Empty matches.** `MatchServer::startMatchEvenEmpty()` (the console `start`, `start-empty`) starts from the lobby with
nobody connected; Loading with no players goes straight to Playing; `checkLastStanding` and the other end checks skip an
empty match, the time limit runs, and a player joining later drops in as a late joiner does. Without
`keep-running` the lobby comes back when the last player leaves. `keep-running` keeps Playing when the last player leaves,
and after the results starts the next match itself (next map of the rotation in deathmatch).

**Map rotation.** `map-rotation` (`ServerOptions::rotation`) replaces the whole catalog as the list Next map, the map vote
candidates and `nextmap` go through; an explicit `level` must be in it.

**Allowed characters.** `net/CoopCharacters.h` is the one list of selectable co-op characters (wire id = NPC class id, 0 =
Rynn, and the lobby name); the game's roster (`drakan_coop_character::roster()`) takes its ids from it,
`analysis/scripts/coop_character_roster.py` writes the clip tables for the same ids (`test_coop_characters.py` keeps
them in step). `allowed-characters` goes out in `MatchConfigData::allowedCharacters` (v18, at most 32 ids, empty = all);
the game's lobby offers only those. The server replaces a `Character` pick or a `PlayerState.character` outside the
list with 0 for everybody and tells the player once in a private system line.

**Required mod packs.** The game sends the ids of its loaded mod packs in `Hello::mods` (v18, at most 32 ids of 1..64
bytes, no control characters). A server with `required-mods` (or a campaign pack) refuses a Hello that lacks one with
`RejectReason::MissingMods` and the message "Missing mod packs: a, b"; the game shows it as the join error. The server
list's mods text falls back to the required ids.

**Map packs.** A path explicitly selected with `maps` or `--maps` can point to an INI file or to a ZIP or unpacked
mod pack. `readMapPack` reads the manifest and direct `maps/*.ini` entries in place. The limits per pack are 256
map files, 1 MiB each and 8 MiB total. Every selected pack id is required for versus joins, including on
the built-in maps, so players have the rest of the rotation. Plain INI files have no pack id. The server's normal
mods folder scan never opts a pack into the arena catalog.

**Campaigns.** `ModFolder.cpp` scans `mods-folder` (at most 256 zips or folders, links skipped) and reads only each
pack's `mod.toml` / `mod.json` through `hle::mods::openArchive` when it is at most 64 KiB.
A pack with `campaign = "<id>"` is a co-op campaign. `campaign` picks it, `level` then
names one of its levels (default its `campaign_start`), and its pack id joins the required packs. The id goes out in
`MatchConfigData::campaign` (v18, at most 32 bytes); a co-op client switches its game card to that campaign before the
New Game (`drakan_netplay` `takeLaunchRequest`, `drakan_game::select`), and refuses with a launch error when it is not
installed. A player-hosted co-op game advertises the selected campaign and requires its pack too. The converted
Order of the Flame pack also contains arenas. The co-op lists omit the converter's `(air)`, `(ground)` and
`(mod)` entries.

**Co-op saves on the server** (`server-saves`, `SaveStore.{h,cpp}`). `MsgType::SaveChunk` (33) carries a save in slices
of at most 1,024 bytes: total (1..4 MiB), offset, level, label and the slice; offsets must follow each other and stay
inside the total. Only the co-op world owner during a co-op Playing phase may send one; a new save (offset 0) spends a
token (burst 3, one per 20 s); out-of-order or malformed slices drop the peer. A finished save is stored as
`<saves-folder>/<campaign>/<YYYY-MM-DD HH-MM-SS code>.dsave` (a text header and the bytes), at most `saves-max` per
campaign. `saves launch <name>` (`MatchServer::setLaunchSave`) makes the next co-op match load the save's level and send
the save back to the world owner in SaveChunks (16 KiB per tick, again to a new world owner); the client assembles it in
`MatchClient::takeReceivedSave()`. A transfer keeps its original bytes even when the operator selects a different
save or chooses **Start fresh**. The configured starting level returns in the lobby. Switching campaigns or save
directories clears the queued selection.

The game side (`drakan_coop_saves.{h,cpp}`, the bundle format and its checks in `runtime/hle` `SaveBundle.{h,cpp}`):

* Upload. Only the co-op world owner joined to a server it does not host (a menu join; not the `DRAKAN_NET_*`
  shortcuts) uploads, only in the Playing phase, and only when the server's `MatchConfigData::serverSaves` (v19, a
  trailing flag byte the server stamps from its own `server-saves`, whatever a host's config says) is set. The `AfterSaveWrite` lifecycle event of a save into a numbered slot
  folder (`<card>/BESCES-50006Slot<n>`: a manual save, F5 into Slot33, the save offered at a level exit) notes the
  folder on the EE thread; the level-start save at the card root is not uploaded. The network thread waits 1.5 s after
  the last such write and for no save write, save restore or level load to be running, then reads the folder: only the
  names a slot holds (`<level>.rsg`, `<level>.rlt`, their `.mods` pack records, `icon.sys`; never the preview PNGs or
  `FolderIcon.ico`), each checked as on receipt, exactly one `.rsg`. It packs them into one bundle (below), and
  `MatchClient::uploadSave` sends it with the save's full level title and a label ("Quicksave", "Save slot 3"). A server
  without `server-saves` says so in the config and gets nothing (one that received a save anyway would drop it
  quietly); the server's token bucket (3, then one per 20 s) applies.
* Bundle (`hle::saves::pack` / `unpack`): `DRKSAVE1`, u32 file count, then per file u16 name length, name, u32 size,
  bytes; nothing may follow the last file; at most 4 MiB, 64 files, 1 MiB per save file, 4 KiB per record.
* Launch. At a co-op Loading (or a Playing phase it joins first), the world owner waits up to 1.5 s for the first slice
  of a save (the server sends it a tick after the phase change), then up to 60 s for the rest, before it starts the
  match; with nothing on the way it starts the New Game as before. The received save is used only when this game is
  the world owner, the match's launch has not started yet, and the server sent it during that match's Loading or
  Playing phase; any other save from the server is dropped unread. It is checked completely (`hle::saves::unpack`: see
  Security) and its save's level must be the match's level. On the title thread `takeLaunchRequest` then switches to the
  server card (`drakan_game::useServerCard`: `<card of the campaign>_coop.server`, for example `mc0_coop.server` or
  `mc0_ootf_coop.server`; a campaign's save folder suffix cannot contain a dot, so no campaign card can be that folder;
  the options folder is copied from the player's card), deletes the files of its slot 1 (refusing if the folder holds
  a link or a folder), writes the bundle's files there, clears the level redirect and the intro taps, and the title
  runs Continue on slot 1: the native Load Game path (`0x16adb8` through the Load screen), with the pack record check of
  `drakan_save_guard` like any other load. Continue refreshes the title's Load Game row from the card first, since the
  card changed under the title. The other players start the save's level through their New Game redirect (the server
  made the save's level the match level) and play from the level start. A save that fails a check is refused with a
  chat line, and the world owner starts the save's level by New Game like the others.
* The server card stays in use for the rest of the session, so later saves of the match land there and are uploaded
  again; the next launch without a save, and the first title frame after the session ends, go back to the player's
  own card. The player's own slots are never written by a server save.

What a launched save restores: everything the native save holds for the world owner: Rynn (position, health, mana,
inventory, equipment, spells and gold), Arokh, the level's objects and creatures, and the states of the levels left
earlier (the `.rlt` files). The other players' characters are not in it: they start at the level start with a new
character, as in any co-op New Game. The world owner's creature stream then drives the creatures in their worlds as
usual.

`scripts/harness/server_match_control_check.py` (20 checks): a headless server started empty reaches and keeps Playing, a
late bot drops in, `set password` during the match refuses a bot without it (and never echoes it) and admits one with
it, `required-mods` refuses a bot without the pack, a frag limit changes live, a disallowed character plays as Rynn and
is told, an allowed one is kept, the world owner uploads a save, `saves launch` sends it back at the next match.

`scripts/harness/server_campaign_check.py` checks campaigns and required packs with real games: a headless co-op
server with `campaign = ootf` (the play folder's `ootf-levels` pack) refuses a game with an empty mods folder with
"Missing mod packs: ootf-levels", shown on the Join Game page; two games with the pack switch their game card to the
campaign, New Game into `OotF 00 - Intro` (then the Ruined Village), see each other's ghost and must walk (2026-12-16 they cannot: both start on the same point and block each other); a game with the
Order of the Flame card chosen joins a server without a campaign and plays Surdana. Results:
`docs/journal/2026-12-16/real-play-campaign-mods.md`.

`scripts/harness/server_coop_save_check.py` runs the same path with two real games: a headless co-op server with
server saves, Alpha (the world owner) and Bravo join as the menu does (test aid `DRAKAN_NET_JOIN=<host:port>`), `start`,
Alpha moves away from the start and quick saves, the game uploads the slot and the server keeps it, `saves` lists it,
`saves launch` and `restart` start the next match from it: Alpha writes it into its server card and loads it through
Continue, Bravo starts the save's level, and Alpha's position after the load is where it saved.

`scripts/harness/server_coop_play_check.py --case chars|levelchange|refused|ownerleaves|all` covers what the bots cannot
show, with two real games against a headless server (journal 2026-12-16/real-play-coop-server.md):

* chars: with `allowed-characters = Rynn,Monk`, a character chosen before joining that the server does not allow is
  played as Rynn and the player is told in chat; the lobby's Character row cycles Monk, Rynn, Monk only; the partner sees
  the Monk ghost in the match.
* levelchange: the world owner takes Surdana's exit to the City (the partner follows), quick saves there: the upload
  (5 files) holds the City's save and `Level 1A - Surdana.rlt`, the server keeps it as a City save, the launched match
  loads it into the City for the owner while the partner starts the City.
* refused: a kept save whose `.rsg` no longer starts with `SRSC` is refused by the owner ("not a save container"),
  nothing is written to its card, it starts the level by New Game, and the chat line saying why is repeated when the
  match HUD is first up (the first one fades during the load and the opening scene).
* ownerleaves: the owner's game is killed as the server starts sending it the save: about 10 s later the transport
  drops it, the partner becomes the world owner and plays on from its New Game. The save is not sent again: "the save
  to start from reached player N" means every slice was queued, after which the launch save is spent, and the partner
  had launched long before. The admin launches it again for the next match.

Co-op shows no match clock or frag limit (the server applies neither in co-op; the HUD used to count the default 10
minutes down and show "First to 20"). The opening scene of a co-op New Game is the campaign's own, as in single player.

## Vitals (2026-11-01, no version bump)

`MsgType::Vitals = 29`, like Status an addendum on v8 (older peers drop unknown types). Body: `u8 n` then n x
`{u8 player, u16 hp, u16 maxHp, u16 dragonHp, u16 dragonMaxHp}` (dragon 0 / 0 = on foot or unknown). C>S carries exactly one
entry (the sender's health, about 5 per second and at once on a change; unreliable); the server overwrites `player` with the
sender, stores it and relays every stored entry to everybody after each Status tick (2 Hz, at once after a change). The
client keeps it in `RemotePlayer.vitals` / `hasVitals`. `drakan_coop` reads Rynn's health and maximum (the XOR-keyed stats
block) every EE tick and hands them to `drakan_netplay::setLocalVitals`; the party HUD gets the partners' through
`partnerVitals()` and `setCoopParty` (`hp`, `hpMax`, `hpFrac`, down = hp 0, plus the host's respawn countdown). The dragon's
own health has no known address yet, so the dragon fields are sent as 0 and the HUD's second bar stays hidden (the field and
bar are in place: `HudPartner::dragonKnown`).

Each client draws the co-op HUD only while its own player camera is active and the engine accepts player input.
Scripted scenes, the live or pre-rendered Order of the Flame intro, and loading screens hide the party panel,
scoreboard, chat and match banners. An open chat line closes as the scene starts, returning input to the game.
The co-op connection and the native subtitles continue during the scene.

## Protocol v9

v9 (2026-11-07): no wire change; `PlayerState.tick` is the sender's pose time in milliseconds (strictly increasing,
read at the PadMgr boundary) instead of its PadMgr frame count. Uncapped frames are not evenly spaced, so a replay on
frame counts at a constant rate moved the remote body faster and slower than it really moved (issue #1). The version
bump keeps a v8 peer, whose ticks mean frames, out of the session.

v8 (2026-10-31, after v7): `PlayerState.pitch`, `roll` (two `i16`, radians x 10000) and `clipHi` (`u16`), trailing; PlayerState is
78 bytes. A mounted sender's pose is Arokh's: rotation is `Ry(yaw) * Rx(pitch) * Rz(roll)` (yaw then is the Euler angle),
and `clipHi` is the high half of the clip ids when it is not 0x2 (SYSTEM's database index differs per level: Ravenshold's
clips are 0x4xxxx; 0 = 0x2). `kMaxPacketPayload` grew from 1100 to 1280 (16 PlayerStates in one Snapshot), and the server's
coordinate sanity limit from 1e6 to 4e6 (Ravenshold lies at x = 1.3e6). See `docs/journal/2026-10-31/coop-dragons.md`.

## Protocol v7

v7 (2026-10-31, after v6): `PlayerState.character`, a trailing `u16` (the co-op stand-in character: the NPC class id from 
`drakan_coop_character::roster()`, 0 = Rynn). PlayerState is 68 bytes on the wire. The server relays it unchanged (it is 
part of the state the client sends and the snapshot echoes); a receiver spawns the ghost of that player as the character 
and respawns it when the value changes. A v6 peer is rejected with `VersionMismatch` (`serverVersion` 7). 
See [coop-characters](../journal/2026-10-31/coop-characters.md).

## Protocol v6

v6 (2026-10-31, after v5): `MatchMode::Coop = 2` (MatchConfig / ServerInfo `mode` accept 0..2) and four messages,
`CoopAuthority`, `CoopCreatures`, `CoopEvent` and `LevelChange`, documented in "Co-op mode (protocol v6)" below. A v5
peer's Hello is rejected with `VersionMismatch` (`serverVersion` 6), its discovery `Query` is not answered. Everything else
is the v5 wire format.

## Protocol v5

v5 (2026-10-31, after the weapon ids of v4): `Hello.password`, `RejectReason::BadPassword`, `MatchConfig.serverName`, the
lobby `Ready` message and the discovery `Query` / `ServerInfo` messages. A v4 peer's Hello does not parse as v5 (the server
rejects it as malformed). `drakan_server` gains `--name`, `--password` and defaults to port 47800.

Application message = 1 type byte (`MsgType`) + body; every decode requires the exact length. Integers little-endian.
`str` = `u16` length + bytes (per-field maximum enforced). Reliable unless marked.

| Type | Dir | Body |
| --- | --- | --- |
| 1 Hello | C>S | `u16 protocolVersion`, `u64 profileHash`, `str name` (<=24), `str password` (<=24, empty = none; v5) |
| 2 Welcome | S>C | `u8 player`, `u8 tickRateHz`, `u8 phase`, `u32 serverTimeMs`, MatchConfig body |
| 3 Reject | S>C | `u8 reason` (0 version, 1 profile, 2 full, 3 name, 4 password), `u16 serverVersion`, `str message` |
| 4 MatchConfig | S>C | `u8 mode` (0 DM, 1 TDM), `str level` (<=64), `u16 fragLimit`, `u16 timeLimitSec`, `u8 maxPlayers` (1..16), `u16 respawnDelayMs`, `u16 startHealth`, `str serverName` (<=32; v5); optional trailing fields: `str modeId`, `u8 teams` + `u8 friendlyFire`, (v18) `u8 count` + `u16` allowed characters + `str campaign`, (v19) `u8 serverSaves` (0 or 1) |
| 5 PhaseChange | S>C | `u8 phase` (0 lobby, 1 loading, 2 playing, 3 results), `u32 serverTimeMs` |
| 6 PlayerState | C>S, unreliable | `u8 player`, `u32 sequence`, `u32 tick`, `f32 pos[3]`, `f32 yaw`, `f32 vel[3]`, `u16 animId`, `f32 animTime` (lower body), `u16 upperAnimId`, `f32 upperAnimTime`, `u32 lowerMask` (bit i: skeleton channel i plays the lower clip; see `world-model.md` section 6), `u32 weaponRight`, `u32 weaponLeft` (resource record ids of the held items, 0 = empty hand; v4), `u8 flags` (bit 0 mounted; bit 1 placing, v10: not yet at the assigned arena spawn, receivers show no body; bits 2..4 the server's arena effects; bits 5..6 `breath`, v16: a mounted sender holds the attack (bit 5, `kBreathPrimary`, left mouse) or the alternate attack (bit 6, `kBreathAlternate`, right mouse); the server clears it on foot and in a dead player's snapshot entry; bit 7 is refused), `u32 levelHash` (FNV-1a of the sender's level name, 0 = loading; v3), `u16 character` (stand-in character id, 0 = Rynn; v7), `i16 pitch`, `i16 roll`, `u16 clipHi` (mounted sender's orientation and clip prefix; v8); 78 bytes |
| 7 Snapshot | S>C, unreliable | `u32 serverTimeMs`, `u8 count` (<=16), count x PlayerState body (live players with a known state) |
| 8 Hit | C>S claim, S>C accepted | `u8 attacker`, `u8 victim`, `u8 weapon` (which item: 0 right-hand melee, 1 left-hand melee, 2 projectile; the server checks it against the attacker's held `weaponRight` / `weaponLeft`), `u16 damage` (claim: as the engine computed it; broadcast: after `damageScale`), `u16 healthAfter` (client sends attacker 0) |
| 9 Death | S>C | `u8 victim`, `u8 killer`, `u8 weapon` |
| 10 Respawn | S>C | `u8 player`, `u8 spawnIndex` (server rolling counter; client maps to a level spawn point), `u16 health` |
| 11 Chat | both | `u8 player` (server fills), `str text` (<=128, control chars stripped) |
| 12 Score | S>C | `u8 player`, `u16 kills`, `u16 deaths`, `u16 teamKills[2]` |
| 13 PlayerJoin | S>C | `u8 player`, `u8 team` (0/1 or 255 none), `str name` |
| 14 PlayerLeave | S>C | `u8 player` |
| 15 LoadDone | C>S | empty |
| 16 Ready | both | `u8 player` (server fills), `u8 ready` (0/1); lobby only (v5) |
| 17 Query | C>S datagram | `u16 protocolVersion`, `u32 token`; UDP datagram type 7, no connection (v5) |
| 18 ServerInfo | S>C datagram | `u16 protocolVersion`, `u32 token`, `u32 serverId`, `str name`, `str level`, `u8 mode`, `u8 phase`, `u8 players`, `u8 maxPlayers`, `u8 passwordFlag`; UDP datagram type 8 (v5) |
| 19 CoopAuthority | S>C | `u8 player` (0 = none; v6) |
| 20 CoopCreatures | both, unreliable | `u32 levelHash`, `u32 sequence`, `u16 count` (<= 45), count x {`u32 key`, `f32 pos[3]`, `f32 yaw`, `i32 hp`} (v6) |
| 21 CoopEvent | both | `u8 kind` (2..10), `u32 levelHash`, `u8 player`, then per kind: CreatureDied / ObjGone `u32 key`; Claim / ObjState `u32 key`, `i32 value`; Hurt `i32 value`; ObjMsg `u32 key`, `u16 msgType`, `i32 w[4]`; PlayerDied / Respawn / SyncReq nothing (v6) |
| 22 LevelChange | both | `u8 player` (server fills), `u32 destHash` (FNV-1a of the destination level name, 0 = unknown), `f32 exit[3]` (the exit trigger's world position) (v6) |

Handshake: transport connect, Hello, then Welcome (or Reject, after which the server closes). Welcome is followed by
PlayerJoin for each existing player and the newcomer (the newcomer learns its own team from its own PlayerJoin). The
`profileHash` is the disc profile hash; the server compares it when it was started with `--profile-hash`.

## Co-op mode (protocol v6)

`MatchMode::Coop`: the match is played together instead of against each other. The server relays, it never sees creatures
(the same rule as the rest of the layer: clients run their own world). Server behaviour in Coop (`MatchServer`):

* **No PvP, no limits.** A `Hit` claim is rejected (`co-op: players cannot hurt each other`), frag and time limit never end
  the match, there are no teams (`kNoTeam`), no scores.
* **Authority.** The first player to join a Coop match owns the creature world (`MatchServer::coopAuthority()`,
  `MatchClient::coopAuthority()` / `isCoopAuthority()`); the server tells everyone with `CoopAuthority` (to a newcomer on its
  join, to all when it is assigned or changes; switching a lobby to Coop appoints the longest-connected player, switching away
  clears it). On a dedicated server the first client to join is the host of the world; on a listen server it is the host's own
  client.
* **Authority migration** (no protocol change). When the authority leaves, times out or is kicked, `removePlayer` appoints the
  remaining player that has been connected longest (`ServerPlayer::joinSeq`; ids are recycled, so "lowest id" would hand the world
  to a recent joiner) and broadcasts `CoopAuthority` right after `PlayerLeave` on the same reliable channel, so every client
  sees the old owner go before the new one is named; `ServerStats::coopMigrations` counts them. The server is the single
  serialisation point, so there is no window with two owners: the authority-only checks switch in the same call, a `CoopCreatures` /
  CreatureDied / Hurt from the old owner that arrives later is refused (its peer is gone), and a late joiner is simply told the
  current owner. Reliable events already relayed are delivered exactly once as before (the channel is per peer and the relay is
  per message); what is lost is what only the old owner held: claims (`Claim`, `PlayerDied`, `SyncReq`) that were relayed to it but
  not yet processed, and its newest creature slice. The new owner continues from the HP of the last slice it received. Nobody
  takes over when the match is empty; the next joiner is the owner. The game side (`drakan_coop.cpp handoverToAuthority`)
  turns the proxies of the new owner into the real creatures and starts the stream; the other guests keep their proxies (keyed by
  resource + ordinal, identical on every instance) and follow the new stream.
* **Listen-server host leaving.** The host's `MatchServer` runs inside its process, so when that player quits the session ends
  for everyone (the clients' connections time out); the authority migrates only when the owner is a guest of a dedicated server
  or the host is not the owner. Moving the server itself needs the clients to reconnect to a new address and the whole match state
  (phase, roster, scores, pickups, the co-op owner's world) to be rebuilt, and in a co-op match the dying host owned the creature
  world; it is out of scope. Use `drakan_server` for sessions that must survive a leaving player.
* **Relay rules.** The server accepts these messages in the Playing phase and requires the unreliable channel for
  `CoopCreatures` and the reliable channel for `CoopEvent` and `LevelChange`. Other deliveries count toward
  `ServerStats::coopRejected`. The server stamps `CoopEvent.player` and `LevelChange.player` with the sender.

| Message | Allowed sender | Goes to |
| --- | --- | --- |
| `CoopCreatures` | authority only | every other player, unreliable, forwarded byte for byte |
| `CoopEvent` CreatureDied | authority only | every other player |
| `CoopEvent` Hurt, Respawn | authority only | the player named in `player`, or every other player when 0; an unknown target or the sender itself drops it |
| `CoopEvent` Claim, PlayerDied, SyncReq | guests | the authority only. Claim `value` must be 0..10000. Each guest can request catch-up once a second, with the cooldown reset on match start and accepted level changes. |
| `CoopEvent` ObjGone, ObjMsg, ObjState | anyone for ordinary objects. Chest loot generation (`ObjMsg`, `kCoopChestSpew`) is authority-only. | every other player |
| `LevelChange` | the authority (Coop) / the lowest player id (other modes: the host of a listen server) | every other player; exit coordinates beyond 4e6 are refused |

* **Event kinds** are the ones the first prototype used on its private socket (the numbers match, see
  `docs/journal/2026-10-31/coop-design.md` sections 7 and 8): Claim = a hit of a guest on a creature proxy (the authority
  validates it and applies the damage to the real creature), CreatureDied = the authority reports a death, Hurt = a creature hit the
  guest's ghost, PlayerDied / Respawn = the guest's player is down / may get up at the authority, ObjGone = a pickup was taken
  (either side), ObjMsg = a door / lever message to replay, ObjState = a door or chest changed state (late-join catch-up),
  SyncReq = the guest keyed the level, send the catch-up. Every event and creature slice carries the sender's `levelHash`; a
  receiver on another level ignores them.
* **Pickup catch-up.** A shared pickup removal applies only to a pickup the local world recognizes. Up to 1,024
  unknown keys in a level can wait for late-spawned loot. The catch-up history records a deferred removal when it is
  matched to a pickup. The client checks the sender of a chest loot update against the current authority and accepts
  the update for known chest keys only.
* **Creature hits.** The authority queues up to 256 pending guest hit claims while the engine applies them.
* **Creature snapshots.** Clients keep up to 1,024 creature keys while the local level is being keyed. After keying,
  clients accept snapshots only for creatures in their current level registry. Level and session changes clear the
  buffered poses. Hosts replace any unsent unreliable creature batch with the newest one.
* **Game side.** `drakan_coop` keeps its game logic and internal datagram form; its transport (`netThread`, the conversion
  functions `eventFromLegacy` / `eventToLegacy` / `creaturesFromLegacy`) now exchanges `net::CoopCreatures` / `net::CoopEvent`
  with `drakan_netplay` (`coopLink()`, `coopSend()`, `coopPoll()`), whose network thread sends them through the session's
  `MatchClient`. The private UDP socket and the `DRAKAN_COOP_HOST` / `DRAKAN_COOP_CONNECT` variables are gone. The module
  installs its hooks with the multiplayer module (`DRAKAN_COOP=0` leaves them out) and switches on when the session is a Coop
  match in the Playing phase (`CoopLink.active`), as the host when `CoopLink.host`. `drakan_pvp` stands down while
  `drakan_netplay::coopMatch()` is true (no blade claims, no server deaths / respawns / phases applied). The co-op logic is
  N-player since 2026-10-31 (coop-design.md section 10): one ghost per remote player (`drakan_netplay`'s ghosts, player id <->
  ghost via `playerOfGhost` / `ghostOfPlayer`), a per-player slot on the host (alive / down, respawn timer), creature and door
  targeting among the host's body and every live ghost, `Hurt` and `Respawn` addressed to the player concerned, claims
  validated against the claimant's own ghost. The co-op logic's internal datagram carries the player id after the level hash
  (the sender for events the server stamps, the target for Hurt / Respawn).
* **Starting a co-op game.** Co-op is played on the campaign, so it is not in the Multiplayer menu: Title > New Game > Co-op (New Game
  asks Solo / Co-op first; `TitleConfig::showCoop`) opens the same Player Setup / Host Game / Join Game pages in the Co-op scope
  (`MpScope::Coop`: Game Type fixed to Co-op, kills limit, time limit and teams greyed, campaign levels only), Begin Game; others Join
  Game (the server list shows the mode). The Multiplayer row opens the Versus scope (`MpScope::Versus`: arena maps, Deathmatch / Team
  Deathmatch, no Co-op). The same flow serves both games: the Solo / Co-op choice sits under whichever game the title selected. Dev shortcut: `DRAKAN_NET_HOST=<port>
  DRAKAN_NET_MODE=coop` and `DRAKAN_NET_CONNECT=<host:port>` (the match starts at once, a late joiner enters Playing directly).
  `drakan_server --mode coop`.

### LevelChange

The host's level change used to travel as a hidden chat line `@@LC x y z`. It is now `LevelChange{player, destHash, exit[3]}`:
`drakan_netplay` installs the `drakan_levelchange::setExitListener` callback (EE thread, fired at the level-change save with the
exit's world position), looks up the destination name in `drakan_levelchange::exits()` for `destHash` (0 when the exit list does
not know it) and queues it; the network thread sends it when this player leads (co-op authority, otherwise the lowest id). The
server relays it to everyone else; a receiver calls `drakan_levelchange::followExit(exit)` exactly as for the old chat line (the
same exit is fired in its own copy of the level after 120 frames in a level). On PAL, native campaign triggers and local
exit requests wait for the co-op authority on guests. Each player completes the opening cutscene locally. **Follow check**
(`drakan_netplay::serviceFollow`, EE thread): on receipt the follower records `destHash`, its own level
hash and the number of level loads so far. After the next playable level load it compares the loaded level's hash with `destHash`:
equal (or `destHash` 0) ends the check ("level follow: arrived"); different is reported (net log `level follow: MISMATCH`, a local
chat line "Level mismatch: ...") and the follower searches `drakan_levelchange::exits()` of the level it landed in for an exit whose
destination name hashes to `destHash` and takes it (up to 3 attempts); with no such exit it gives up (log + chat line). A follower
whose exit never fires (no level load 45 s after the message) fires it again, 3 times at most. There is **no direct load of an
arbitrary level** as a last resort: the engine's level-change entry hangs when called from outside its own transition, so a
destination that is not reachable through the exit lists is reported, not forced. The ghosts stay hidden until the levels match by
themselves (a remote player is shown only while its published level hash equals ours). Test aid `DRAKAN_NET_TEST_LC_DEST=<level
name>` makes a follower expect that level instead (exercises the mismatch path).

### Mounts and local saves

A mounted player's network pose describes Arokh. Peers draw the dragon and place the rider at the saddle. The receive
buffer switches between mounted and foot poses at the first sample from the new actor. A dismount parks the dragon at
its last mounted pose and a remount reuses it. When a remote character's record is unavailable in the current level,
the receiver uses Rynn's body. A missing rider body leaves the mounted dragon in its current state.

Arokh's breath exists only in the rider's own world: the engine creates the fireballs and the flame stream there,
and the partner's dragon body has no breath of its own. Since protocol v16 the rider's `PlayerState.breath` carries the
held attack (left mouse) and alternate attack (right mouse), only while flame comes out: `heldBreath` drops the bits
when the breath energy (`data+0x6b4`, the gold orb) is empty or refilling. Each receiver launches the same projectile from the
partner's dragon body through the engine's own launch (`0x49e638`, the call the mounted dragon makes at `0x26d680`;
`drakan_arena` `remoteBreathTick` and its `launchStage1`/`launchStage2` trampoline): a FireBall (`RESOURES` `0x340a`,
class `0x10008`) about every 40 updates for the attack, the Flame Breath stream (`0x29e4`, class `0x10015`) every 20 for
the alternate attack, from the mouth (-9, 700, -886 in the dragon's frame). These copies, the actors they spawn
through the factory, and the partner's dragon body itself are remote-made for 10 s (`drakan_dragon_breath`
`noteRemoteMade` / `isRemoteMade`). The message send hook (`drakan_coop` `hookSend`, in every mode) drops their damage
(`0x10db`) and burn (`0x10d7`) messages, so a copy never hurts anything: the damage is the rider's, from his own world.
While the local player rides a dragon, co-op counts damage sent by the breath's own actors (fireball `0x10008`, flame
stream `0x10015`, flame chunk `0x1006a` FX `0x29e5`, Flame Breath Burn Effect `0x10005` FX `0x2874`) as his attack
(`drakan_coop` `isLocalBreath`). A guest's breath hit on a host creature becomes a claim, and the host's breath on a
partner's body is not friendly fire. In real play (journal 2026-12-16/real-play-breath-brightness.md) the host's breath and
the guest's breath both killed a host creature, but no claim was sent: the kill came from the burn effect that the
host's copy of the guest's breath left on the creature, which is not marked remote-made. So the guest's breath does hurt
host creatures through the copy, not through a claim. The guest's fireball does the same: one direct hit through the
copy (20, as the host's own), no claim, and a weaker burn (the copy's burn messages are dropped), so nothing counts twice.

**Ghosts on the local player.** A remote player's ghost is filed in the collision cells (blade sweeps and projectiles
find it there), so it is solid. Co-op players start on one spot and held each other in place. Within 64 units of the
local player (and 200 vertically) the ghost is kept out of the cells during simulation and filed only while a world
renders, so it stays drawn; past 96 units it is solid again (`drakan_ghost` `overlapsLocalPlayer`, log line "overlaps:
passes through the local player" with `DRAKAN_GHOST_LOG=1`; `DRAKAN_GHOST_SOLID=1` turns it off).

The host and guests can write local saves and quicksaves. The pause menu and F8 block user-initiated loads while playing
co-op, leaving the native level-transition and death mechanisms available to the campaign. The saved file restores a
local game. Session roster and authority are held by the network match. On a dedicated server with server saves the
world owner's slot saves also go to the server, and a co-op match can start from one of them (see "Co-op saves on the
server" under the dedicated server).

### Late co-op joins

Protocol v14 records up to 64 accepted authority exits for each co-op match. The server sends them in order to a
late joiner, followed by any new exits on the same reliable channel. The guest loads the match's starting level,
waits for its own playable world, and runs each exit through the normal follow path. A successful destination check
releases the next exit. A terminal follow failure clears the pending route. Converted intro scenes are identified by
their original disc path so they cannot consume the first exit. A route longer than 64 exits rejects new joiners with
a message to start a new match. A fresh match clears the route.

## Authority model

The recompiled game is not deterministic, so each client runs its own world. The server owns **match state**: who is
in, teams, health, kills, deaths, phase, respawns. Clients own **their own movement** (PlayerState); the server never
simulates the game and needs no level data.

- Phases: Lobby, then `startMatch()` (or `--auto-start N` countdown), Loading (clients load the level and send
  LoadDone; ends when all report or after `loadTimeoutMs`), Playing, Results (`resultsDurationMs`), back to Lobby.
  Ends on frag limit (deathmatch: a player's kills; team deathmatch: team kills), time limit, or `endMatch()`. The
  last player leaving resets to Lobby. Joining mid-match is allowed and spawns at once.
- Damage: clients send Hit as a claim; the server accepts it only if the phase is Playing, both players alive,
  victim is another player, `weapon <= 2`, `1 <= damage <= min(maxDamagePerHit, weapon table entry)` (`weaponMaxDamage`:
  record id of the item the attacker holds in the claimed hand -> maximum; `unarmedMaxDamage` for an empty hand; the
  left-hand entry for projectiles), victim not under respawn protection, no friendly fire in team deathmatch, attacker
  under the per-attacker rate limit (`minHitIntervalMs`), and attacker and victim last accepted positions are within
  `maxHitRange` (melee) or `maxHitRangeRanged` (projectile). Accepted hits are scaled by `damageScale`, broadcast with the
  resulting health; at 0 health the server broadcasts Death and two Scores, then Respawn after `respawnDelayMs`. Every
  rejection is logged with its reason ("hit rejected: out of range (1447 > 900)", "victim dead", ...).
- Movement checks: stale sequence numbers are dropped, non-finite or huge coordinates and speeds above `maxSpeed`
  (units/s between accepted states, default 30000; Rynn runs ~2500) are discarded. The first state after (re)spawn is exempt. In an arena a state that arrives within 3000 units of the
  player's spawn point is accepted as the game moving her there (the level takes far longer than any window to load, so this holds
  until she has arrived once), and 12 speed-rejected states in a row that agree with each other are taken as a teleport the
  server was not told about (`player N resynced ... (stale last position)`). A pickup claim is checked against the last
  position, or the spawn point while she has not arrived yet (before this a claim after a respawn was refused "too far").
- Remote players: the client buffers snapshot states per player and renders `interpolationDelayMs` (100) behind the
  estimated server clock, interpolating position, velocity, yaw (shortest arc) and animation time; discrete fields come
  from the nearer sample; no extrapolation. A Respawn clears that player's buffer. A **dead player keeps publishing**
  (the server accepts its states and snapshots keep carrying them): the others see its death animation through the
  replicated clips; the server forgets the corpse's last state at the respawn (`hasState = false`) so the new life does not
  start at the old pose.
- Known limits: the hit range check trusts both clients' positions; there is no lag compensation, no encryption or
  authentication (see "Security"), no NAT traversal. The PvP limits are tuned in game units (see "PvP"); the movement limit is not.

## Playing over the network (spike)

Status 2026-10-31: two game instances on one PC see each other's Rynn as a ghost. Code:
`ps2recomp/ps2xRuntime/src/lib/drakan_netplay.{h,cpp}` (GS-renderer builds, PAL disc profile; it needs `drakan_ghost` and
`drakan_lifecycle`). Results and limits: `docs/journal/2026-10-31/netplay-spike.md`.

Environment (all opt-in; also set `DRAKAN_GHOST=1`, the ghosts are `drakan_ghost` actors):

| Variable | Meaning |
| --- | --- |
| `DRAKAN_NET_HOST=<port>` | Listen server: a `MatchServer` runs in the game process (UDP `<port>`, auto-start with one player, no frag / time limit) and the game joins it over `127.0.0.1`. |
| `DRAKAN_NET_CONNECT=<host:port>` | Client of a listen server or of `drakan_server --port <p> --auto-start 1 --time-limit 0 --frag-limit 0`. |
| `DRAKAN_NET_NAME=<name>` | Player name (default `Rynn`, 24 characters). |

How it works: sockets, the embedded server and the `MatchClient` live on one network thread that never touches guest
memory. At each `PadMgr_Update` the EE thread reads the controlled actor with `world::readPlayerPose`, converts it with
`toPlayerState` and drops it into a mutex-protected slot; the network thread sends it at 20 Hz. Raw received snapshot samples
go the other way into a `world::PoseBuffer` per player, indexed by the sender's pose time in milliseconds
(`PlayerState.tick`, protocol v9). `world::PosePlaybackClock` is the jitter buffer: the shown time advances on elapsed
time at the sender's cadence, measured over a ~2 s window of (tick, snapshot server time) pairs (a pairwise estimate
swung with every snapshot that carried two or zero new states). The speed is trimmed by at most 12 % so that the
buffered time left just before each new sample (a low envelope: fast attack, slow release) settles on 40 ms. It never
passes the newest received sample and never goes backwards; more than 1 s behind (an outage) it jumps, otherwise it
catches up smoothly. Clip times that wrap between two samples advance in sender seconds. Network pose extrapolation is
disabled. The previous clock chased `newest - 100 ms` with a gain of 5/s, which re-accelerated and decelerated the body
on every snapshot (the per-frame speed changed by more than 5 % on 75..88 % of moving frames in the paired harness
runs; 33 % after the change). Unit model: `world_pose_test` `testPlaybackAliasedStream` (two unsynchronised 20 Hz
clocks, uneven sender frames, jitter, an outage). See `docs/journal/2026-11-07/issue-1-remote-rubberband.md`.
The ghost is spawned (`drakan_ghost::spawn`) when the remote player is Playing, mounted-off, and in the same level, and driven with
`drakan_ghost::setPose` (position, yaw and clips) every frame. It is removed when the player leaves, changes level (their `levelHash` goes to 0 while
loading, then to the new level's hash) or when this instance loads a level or writes a save (`drakan_lifecycle`).

Native paired checks on 2026-11-05 used the same final executable for a UDP-relay baseline and seeded
40 +/- 15 ms one-way delay with 5% requested datagram loss. After both near captures, neither run had a
receiver step above 500 units; moving-host presentation-delay fits were approximately 190 / 230 ms, with
receipt-clock and sampling uncertainty. Inventory interior sender/receiver transforms stayed constant.
One baseline startup gap crossed an explicit level/body removal and recreation; it was not an instantaneous
movement step. These are bounded Surdana/default-Rynn observations, not a general WAN quality guarantee.
See [motion evidence](../journal/2026-11-05/issue-1-remote-motion.md).

The same near RAM captures identify remote Rynn model `0x20f25` at native LOD 0 with 1628 vertices, from a
1628 / 208 vertex descriptor pair. Far captures switch to LOD 1 at roughly 6600 units. The nearby screenshot
and actual selector distances do not reproduce an always-coarse remote mesh; they do not certify other
characters or the reporter's exact appearance. See [LOD evidence](../journal/2026-11-05/issue-1-remote-lod.md).

**Concurrent co-op pickup removal (2026-11-05):** a peer's `ObjGone` can arrive after the local
copy has entered the player's inventory. Before putting an actor on the native kill list, co-op now
clears matching inventory cells and hand handles and marks the list dirty, using the same helper as
arena pickup removal. Arena performs this cleanup at its common kill boundary, including campaign
sweeps: archived City/Inquisitor runs show native item-property calls targeting zero after a sweep
and kill-list flush, while UDP statistics continue. This prevents subsequent equip/use code from
following references to a freed copy. Harness acceptance now requires native scripted quit and no
missing guest branch target, independently of network statistics. Synthetic coverage checks duplicate cells, hand slots, unrelated items and repeated removal;
this is a race safeguard, not live acceptance of issue #1's City of the Damned freeze.
Factory arena items created before their destination terrain is resident can also retain native
cell `-1` and remain absent from interaction queries. Present unclaimed world items now retry the
existing native cell lookup/refile path with a bounded per-scan budget. Native inventory ownership
precedes the initial settling-position update, so an early receipt cannot be mistaken for movement
of the pickup's home. Native host and client collection, server acceptance, peer removal,
inventory/usability, movement and clean native quit passed on a private near-spawn City fixture.
The default City's Blade and Mana now name their resource fallbacks (`0x3373c` / `0x31b33`),
preserving original positions and indices; approach at those original positions is not certified.
See [pickup investigation](../journal/2026-11-05/issue-1-mp-pickup.md).

**Inventory preview isolation (2026-11-04):** the native inventory rotates the live player actor by pi radians for
its camera, including when the modern inventory is selected. Outgoing poses pass through `world::InventoryPoseFilter`:
while the native inventory-open stats flag is set (also under help/confirmation dialogs), retain the last gameplay
position and rotation and publish zero velocity. Current clips, equipment and tick data continue to update. Actor /
mount changes and lifecycle resets invalidate the cache; mounted dragons bypass the on-foot preview filter.
This leaves the local preview intact while partners retain the player's world heading. Evidence and regression
coverage: [co-op position and inventory](../journal/2026-11-04/coop-position-inventory.md).

Mismatch rules: the disc profile (hash of the serial and save id) is sent in `Hello`; a server started with that hash (the
listen server always is) rejects other discs with `ProfileMismatch`, and a different protocol version with
`VersionMismatch` (logged as `REJECTED by the server`). The level is deliberately **not** a join check: players change
level during a match, so every `PlayerState` carries `levelHash` (v3, FNV-1a of the level name from `afterLevelLoad`) and
ghosts only show between players in the same level. `MatchConfig.level` records the host's level at start
(informational).

**The host's level changes pull the clients along** (2026-10-31, [level-change](../journal/2026-10-31/level-change.md)).
`levelHash` alone only hides ghosts; it cannot name the level. When the host's game takes an exit (walked into or fired,
`drakan_levelchange::setExitListener`, read at the level-change save), `drakan_netplay` sends a `LevelChange` message (v6, see
"LevelChange"; before v6 it was a hidden chat line `@@LC x y z`) with the exit trigger's world position. A client that receives it
calls `drakan_levelchange::followExit`, which fires the exit at that position in its own copy of the
level (both load the same level data, so positions match to the float) once the level has run 120 frames; the game then does its
own transition and the ghosts reappear through the `levelHash` gate. Clients' own exits are not sent (co-op "exit = ready-up" is
another design). Limit: a client that is not in the host's previous
level finds no exit at that position and stays (logged `no such exit here`).

Run both instances with `python scripts/harness/netplay_two_instances.py` (`--mode server` for a `drakan_server`, see its
`--help`). By hand: two play folders, two `DRAKAN_MEMCARD_DIR`s, instance A `DRAKAN_NET_HOST=47800`, instance B
`DRAKAN_NET_CONNECT=127.0.0.1:47800`, both `DRAKAN_GHOST=1`. The game logs `[netplay ...]` lines to stderr: connect and
reject, ghost spawn / removal, and every 5 s `stats: rtt .. ms, snapshots ../s, states sent ../s`. The RTT is measured
from our own PlayerState's send time to the snapshot that echoes its sequence (`MatchClient::rttMs()`), so it includes up
to one 50 ms snapshot interval.

Safety rules in `drakan_netplay`: the opening cut scene (`Level 0 - Intro`) counts as "no level" (a ghost spawned there
made the guest jump to a null target and hang the intro); ghosts are only spawned 1.5 s after a level load; a ghost
that `drakan_ghost` drops by itself is retried with a back-off (2 s, 4 s .. 10 s) instead of every frame; a remote
level / mounted / not-playing change hides the ghost after 0.5 s (a menu opening makes the pose read fail for a
frame), our own load or save hides at once. `python scripts/harness/netplay_two_instances.py --reject` checks the
profile rejection against a `drakan_server --profile-hash 1`.

Not done here: mounted (dragon) players are hidden (no PvP on Arokh). Hits, damage, deaths and respawns: see "PvP".

## PvP (deathmatch, 2026-10-31)

Status: verified in two game instances (`python scripts/harness/netplay_two_instances.py --pvp --card <mc0 with the dagger>`:
A swings Rynn's dagger at B's ghost, B loses health, dies, respawns three seconds later, scores 1/0, 2/0, 3/0, the match
ends at the frag limit with results). Code: `drakan_pvp.{h,cpp}` (combat glue), `drakan_ghost` (hittable ghosts),
`drakan_netplay` (claims, events, scoreboard API), `runtime/net` (`MatchServer`, `Scoreboard.h`). Findings, evidence and
limits: `docs/journal/2026-10-31/pvp.md`. On by default with the multiplayer module; `DRAKAN_PVP=0` turns it off.

**Hits on ghosts.** A blade sweep (`0x4979a8`, then `0x498020` per contact) finds actors through the 2048-unit collision
cells of the level object. A host write of a ghost's position bypassed the engine's mover, so the ghost stayed in its spawn
cell and nothing could hit it. `drakan_ghost` now does what the mover does every tick the ghost moved: clears the stale
bounding sphere flag (`0x104` bit 11), removes the actor from its cell list (vtable `+0x84`, only while listed: `0x104` bit
28) and files it again (`+0x8c`, `0x1496a0`). Then the engine's own hit application runs on the ghost: blood spray, sound,
the contact record. The ghost's swallowing handler drops the damage message (the local HP block is untouched; the hook
checks it and restores it if it ever changed). `drakan_pvp` wraps `0x498020`: when the victim is a ghost and the blade's own
hit list grew (one per victim per swing: `blade+0x1a0`) it sends a claim: weapon = the hand of the blade (right / left
holder), damage = `*(contact+0)`, which is `item property 0x1a x blade+0x194` (the dagger: 4).

**Server resolution.** `MatchServer` validates as in "Authority model". Tuning (`applyDrakanPvpTuning`, used by the listen
server and `drakan_server`): melee reach 900 (the dagger hit ghosts 90..260 units away; the rest is two snapshot intervals
of running at ~2500 u/s), projectiles 20000, one hit per attacker per 100 ms, 2 s respawn protection, dagger limit 16
(damage 4 x blade multiplier; every melee weapon of `net/WeaponTable.h` gets 4 x its own damage, see "Weapons and damage"), empty hand 8, projectiles at most `kMaxProjectileDamage` (40), `damageScale` 3 (the dagger does 4 against a 100 point bar; env
`DRAKAN_PVP_DAMAGE_SCALE`, `drakan_server --damage-scale`), respawn after 3 s (`DRAKAN_PVP_RESPAWN_MS`, `--respawn-ms`;
it must stay below the death clip, ~4.7 s, see below). Scoreboard and results: `MatchServer::scoreboard()` /
`MatchClient::scoreboard()` (sorted by kills, then fewest deaths), `MatchOutcome` (`decideOutcome`: deathmatch winner by
kills then deaths, team winner by team kills, ties; reason frag limit / time limit / ended).

**Victim side** (`drakan_pvp::beforePadMgr`, EE thread). Hit on the local player: the engine's own damage method
`0x314ab0(data, &damage, 0, 0, 0, 1)` (flinch, sound, HUD message) with a damage that cannot kill, **posted** to a dispatcher
thread (a nested call hung the guest once: the method plays sounds and effects behind the heap semaphore), then the HP block
(`dec(S+0xc)`, key `0x4fe86c`) is set to the server's value scaled to Rynn's own maximum. Death: the engine's own death is
not usable for a match (lethal damage hides the body and raises the single-player game over prompt "Press Enter to load the
last saved game", and the level reload behind it hangs the guest when started from outside the game's own flow, runs
pvp13..pvp15). Instead HP stays at 1, the player's behaviour handler (`*(*(actor+0xfc)+0x14)`) is swapped for one that
swallows every event but the destroy (the ghost technique) and the death clip `0x20577` is written into every skeleton
channel each tick; every other player sees it through the replicated pose. Respawn: handler restored, the player is moved
to a spawn point (sector refiled), HP set. Spawn points: positions the local player walked (one per 500 units of travel on
level ground, the level start first; cleared on a new level), choosing the one farthest from the enemies last seen; the
server's `spawnIndex` breaks ties. Level object list start actors are not read (not needed so far). A match ending while
dead gets the player up where she is.

**API for the scoreboard UI** (`drakan_netplay.h`, thread safe): `scoreboard()` returns phase, rows (id, name, team, kills,
deaths, health, alive, self), limits, `timeLeftSec`, own health, `respawnInSec` while dead, `over` / `tie` / `winnerId` /
`winnerTeam` / `reason` in the Results phase, and the last 8 kills (`killFeed`). `sendHitClaim`, `playerOfGhost`,
`ghostOfPlayer` serve `drakan_pvp`. The log has one line per claim, hit, death, respawn and score, and "match over (...)".

Test aids: `DRAKAN_PVP_SELFTEST=hit:<n>,kill:<n>,respawn:<n>` feeds the victim side the events a server would send
(boundaries after the player is ready); `DRAKAN_PVP_TEST_PLACE=<dist>` holds the ghosts in front of / behind the player and
`DRAKAN_PVP_TEST_ANCHOR=1` holds the player (solid ghosts pushed her away, out of the server's melee range);
`DRAKAN_NET_FRAG_LIMIT` / `DRAKAN_NET_TIME_LIMIT` for the `DRAKAN_NET_HOST` shortcut; `DRAKAN_PVP_PROBE=1` logs every hit.

NPC player avatars retain their real native class. The native player blade query excludes class `0x1009d`, so the
runtime treats only a registered remote PvP avatar as the player class for its bit 0 mask lookup (`0x124498` /
`0x1244fc` return sites), and only when the blade belongs to the local controller. Ordinary NPCs, local cosmetic
bodies, foreign owners and co-op retain their original eligibility. Native geometry, hit lists, contacts and damage
callbacks still decide the hit. Genuine Monk-versus-Nichols Wood Club contacts, deaths and respawns pass the matched
180-unit fixture; see the 2026-11-04 multiplayer animation journal.

### Weapons and damage

`runtime/net/include/net/WeaponTable.h` lists every weapon the player can hold, by resource record id (what
`PlayerState.weaponRight / weaponLeft` carry). It comes from the live weapon records of 2875 local RAM dumps
(`python analysis/scripts/weapon_table.py build`: registry handles of type 10 / 11, record `rec+0xc` property block, see
`docs/reference/world-model.md`), so it holds the game's own numbers, not guesses:

| Class | Record fields used | Table |
| --- | --- | --- |
| Melee `0x1000e` (swords, axes, clubs, hammers, the dagger) | property `0x1a` = the "Damage" line of the inventory (dagger 4, Wood Club 8, Iron Axe 9, Mithril Short Sword 11 ... 28 for the strongest hammer), `0x1e` = stance (0 one handed, 1 two handed, 2 hammer / axe), `0` = name string id | 40 records, damage 1..30. The server accepts 4 x the item damage for a claim in that hand (the blade multiplier is 1.0 .. 2.0 observed). Names resident in the dumps (Rusty / Iron / Steel Short Sword, Rusty / Iron Axe, Wood Club, Iron Club, Rusty / Iron / Steel Scimitar, Rynn's Dagger) show in the kill feed; the rest read "sword" / "two-handed sword" / "hammer". |
| Bows `0x1004f` | properties `0x1a` .. `0x1f` are floats (`0x1a` 0.4 .. 2.0, `0x1e` 40.0), `0x16 / 0x17` arrow count 200; **the damage is the arrow's** ("Wooden Arrows" show Damage 5 in the inventory of every bow, not a bow property) | 20 bow records, ids and names only. A projectile claim is 5 (the starting arrows) and capped at 40. |
| Spells (scroll items `0x100b2`, projectile class `0x10008`) | the dumps carry no damage field for them | A spell projectile claims 10 (`kSpellDamage`, a design value: the real numbers were not decoded), capped at 40 like arrows. Casting was never verified in game here (earlier journals could not cast reliably). |

**2026-11-04.** `scanProjectiles` asks the projectile actor for its own Damage property `0` through the
property accessor (nested guest call, a table lookup) and claims that value when it is 1..40, falling back to the starting arrow's 5 /
the flat 10; every projectile logs `[pvp] projectile X class C damage property P -> claim damage D`, which is what a bow / spell
run records for each projectile. Property `0x1a` is Armor Piercing and must not be used as damage. Native arrow statistics
remain unchanged. A blade whose holder the lookup misses
(two-handed weapons) claims as the right hand instead of being dropped. The server cap needs no change: `weaponMaxDamage` already
holds every table weapon at 4 x its damage (two-handed `0x31f30` 19 -> 76, `0x33e0f` 25 -> 100, hammers `0x32256` 28 -> 112) and
bows / projectiles at 40.

Ranged hits (`drakan_pvp.cpp` `scanProjectiles`): the engine's projectile code was not traced; instead, each PadMgr
boundary the actor registry is scanned for projectile actors (arrow: type 9, class `0x1005f`, found in the `bow5` /
`audio77` RAM dumps; spell: class `0x10008`) that first appear within 900 units of the local player (the shot; other
arrows are never claimed), and the path each one flew since the last boundary is tested against the vertical capsule of
every ghost (radius 150, from 60 below to 460 above the ghost's origin). A crossing is one claim with `weapon = 2` per
projectile. Run: `python scripts/harness/netplay_two_instances.py --pvp --weapon bow --card build/harness/gw-net/a/card/mc0`
(see the results in `docs/journal/2026-10-31/pvp.md`).

**Ranged PvP in the arena (2026-11-01, `scripts/harness/arena_ranged.py`, details `docs/journal/2026-11-01/arena-ranged-pvp.md`).**
A bow cannot come from the arena loadout (the factory's bow is never registered, like the potions); the archer picks Surdana's own
bow up from the ground (test map `scripts/harness/maps/arena_ranged_test.ini`) and the arena equips it (`DRAKAN_ARENA_EQUIP=bow`:
waits for a bow, raises the bow skill, quick slot). `DRAKAN_ARENA_SPELL=<n>` grants the spells and equips one through
the game's own selector. Arrows claim 5 (their property `0x1a` reads 0), spells 10 (the projectile's
`0x1a` reads 1, which is no damage: only values of 2 or more are trusted); the server caps both. Test aids: `DRAKAN_ARENA_LOADOUT`
(per-instance loadout), `DRAKAN_PVP_TEST_FRONT=1` (the ghost test placement stays in front).

Regional arena and PvP hooks run on USA. The [parity tracker](regions.md) records the open match and ranged-combat
checks. Other open work includes mounted PvP, in-game team deathmatch, lag compensation, per-item arrow and spell
damage, live spell casting and reporting other players' ping.

## Match flow and HUD (2026-10-31)

Status: verified in two game instances, menu -> deathmatch -> results -> next match
(`python scripts/harness/netplay_menu_two_instances.py --pvp`, private play folders `build/mp-full-{a,b}`, output
`build/harness/mp_full/{a,b}`). Journal with the evidence and what failed on the way: `docs/journal/2026-10-31/pvp.md`
section 6.

**Data.** The HUD (`mpHudDraw` in `drakan_settings_host.cpp`, drawn by `gameui::mp::drawHud`) reads
`drakan_netplay::scoreboard()`: rows (id, name, team, kills, deaths, health, alive, **ping**, **time**) most kills first,
limits, `timeLeftSec`, own health / `selfAlive` / `respawnInSec`, the results (`over`, `tie`, `winnerId`, `winnerName`,
`winnerTeam`, `reason`) and the kill feed (killer, victim, `weaponName`). `pingMs` is measured for the own player only,
others show "-" (no ping field on the wire); `timeSec` counts from when this client saw the player join.

| Element | Behaviour |
| --- | --- |
| Limits chip (top centre) | "8:40 left   First to 3": the time limit counts down on the client from the server time of the Playing phase, the kill limit is shown while playing. |
| Kill feed (top right) | "A killed B with Rynn's Dagger" / "... with Short Wood Bow" / "B died", the last 5 kills for 7 s, fading; lines with the local player are outlined. The weapon is the killer's held item in the struck hand (`net::weaponDisplayName`). |
| Death overlay | While the local player is dead: dimmed red screen, "You were killed", "Killed by A (Rynn's Dagger)", "Respawning in N" (the server's `respawnDelayMs`, 3 s). Gone at the Respawn event. |
| Scoreboard | **F4** held (Tab is the inventory): server name, mode, level, limits, time left, the table, team totals in team games. |
| Results | When the server enters the Results phase (frag limit, time limit or `endMatch`): banner "Match over - HostRynn wins (frag limit)" ("Draw", "Team Fire wins"), the final standings stay up without F4 held; the server shows them 15 s, then returns to the Lobby phase. |
| Back to the lobby | In the level the banner then reads "Match finished - Esc > Quit to Title returns to the lobby for the next match". Quit to Title (pause menu, Quit, Quit to Title) opens the title menu, which now **resumes on the Multiplayer lobby page** while the session is up (`TitleScreen::resumeMultiplayer`); the host presses Start Match again, every client launches a New Game with the match level as before (scores restart at 0; the level hash of the old match is cleared at Loading so the server waits for the real load). |
| Chat (F6) | F6 opens the line ("Say: "), typed characters go to it (the screen layer takes the window messages while it is open, `g_mpChatOpen`; the game's own input is suspended), Enter sends, Esc cancels; messages show bottom left for 8 s ("name: text", system lines without a name). The F4 / F6 key state of the OS only counts while the window has the focus (`drakan_win::focused()`), so a second instance on the same PC does not react to the other's keys. |

**Time limit in game.** The server enforces it (`MatchServer::tick`: `now - phaseStart >= timeLimitSec` ends the match with
reason `TimeLimit`); the menu offers 5 .. 60 minutes. For tests `DRAKAN_MP_TIME_LIMIT_SEC` / `DRAKAN_MP_FRAG_LIMIT` override
the host's limits (`--time-limit-sec N --frag-limit 0` in the harness).

**Typing verification.** The game's input script has DirectInput-style key names only: no F4 / F6 and no characters. The
harness therefore sends real keyboard input with `SendInput` (`scripts/harness/winkeys.py`: the window is focused with
the AttachThreadInput trick, F-keys as virtual keys with scan codes, text as `KEYEVENTF_UNICODE` events = one `WM_CHAR`
each) from a thread that waits for the games' log lines. Messages typed on B arrive in A's log (`chat: <JoinRynn> ...`)
and the other way round. The keyboard is shared with whoever uses the PC: the harness checks that each message arrived
and retries. `DRAKAN_NET_CHAT_DEBUG=1` logs `[chat] input= chars= enter=` per typed character.
Text fields of the title pages use the same char queue (`UiInput::text`).

**Launch taps.** The New Game intro movie (screen `0x1d`) needs START / Cross taps, then the cut scene level behind it
needs a START tap once it has been playing for 6 s (about 10 s from the press to the playable level). Taps during the
loading screens around the movie opened the pause menu instead, a second tap closed it again and the intro never ended
(a 120 s load timeout in several two-instance runs); without any tap the cut scene never ends either. See
`drakan_input_glue.cpp` `hookPadRead`.

## Multiplayer menu (2026-10-31)

The Modern title opens **Multiplayer** or **New Game > Co-op**. On the Original title (`title_menu = native`),
click **Multiplayer** (M / R1) or **Co-op** (C / L1) below the main menu, or choose either in **PC Menu** (P / Triangle).
`DRAKAN_MULTIPLAYER=0` removes the multiplayer entries and the module. Both styles share the same actions, lobby
and match state. Original draws the profile, setup, browser, lobby, scoreboard and results with the PC Settings
skin. Its co-op form omits competitive rules, and neither Original form offers the defunct master service.
The selected title style also applies when the lobby reopens after a match. Flow and layout
follow what is documented of Drakan: Order of the Flame (`docs/journal/2026-10-31/ootf-multiplayer-ui-spec.md`: LAN /
Internet connection choice, host game setup, join with a server list, player setup, up to 8 players).
`runtime/gameui/src/Multiplayer.cpp` defines the layouts. Paint and `GameUiRenderer` use the game's fonts and skin.

| Page | Contents |
| --- | --- |
| Multiplayer (OotF's player setup screen) | Player Name, Player Color (swatch), Character (15-character initial roster), Dragon Appearance (original Arokh), Host Game, Join Game, Back (saves the profile) |
| Host Game | Server Name, Password (blank = open), Level Group (disc, custom or an installed Order of the Flame group), Starting Level, Game Type, Maximum Number of Players 2..12, Kills Limit (No Limit, 5 .. 200), Time Limit (No Limit, 5 .. 45 minutes, 60), Number of Teams (No Teams, 2, 3 or 4), Friendly Fire? (team games), Register With Master Servers? (disabled), Begin Game, Back. Versus chooses Deathmatch or Team Deathmatch from the team count. The imported Order of the Flame arenas also apply their own map rules. Co-op hosts a `MatchMode::Coop` match and disables the combat limits and team choices. |
| Join Game | the server table Server Name / Current Level / Players / Ping sorted by ping (blue = LAN, white "+" = Add Server entry, green = selected, "[password]" marker), Refresh, Add Server (address entry; OK keeps it for this session), Server Info (IP, level, players, mode, password card), Password, Connect; a list row also joins. No Stop / Remove / master server / version-colour rows yet. |
| Lobby | server / mode / map / limits, the roster (ready flags, team names Fire / Water / Earth / Air, `[host]`, character names), Character (every mode, hosts and joiners), Ready, Start Match (host), Leave; a Loading card while the match starts. Team select (four teams) is not shown: the server assigns teams. |
| In game | see "Match flow and HUD": **F4** held = scoreboard (Player / Kills / Deaths / Ping / Time), kill feed, death overlay with the respawn countdown, limits chip with the time left, **F6** = chat, results banner with the final standings, then the lobby page again after Quit to Title. OotF binds the scoreboard to Tab; here Tab is the inventory, hence F4. |

Navigation: keyboard (arrows / WASD, Enter, Esc), mouse (hover, click, wheel, right click = back) and pad (D-pad, Cross,
Circle). Text fields (server name, password, address, player name) take typed characters; with a pad, Up / Down change the
last character, Right appends, Left deletes. Code: model and drawing `runtime/gameui/{include/gameui/Multiplayer.h,src/Multiplayer.cpp}`
(std only, `gameui_multiplayer_test`), title integration `TitleRow::Multiplayer` / `TitlePage::Multiplayer` in `TitleScreen`,
glue `drakan_settings_host.cpp` (`mpState`, `mpApply`, `mpHudDraw`), network control `drakan_netplay.h`.

### Character selection and original-asset previews (2026-11-03)

The main menu's former `Human Skin` row and every lobby now use `drakan_coop_character::roster()` and emit
`SetCharacter` with a class id, not an index into a one-element skin list. Hosts and joiners have the same choices;
Rynn is not reserved for the host. The initial PAL roster is restricted to **15 human-sized characters**: Rynn,
Northmen Archer, Male Villager, Monk, Blacksmith, Denman, Zola Dane (Passive), Monk Boss, Ranwulf, Guard 1, Captain,
Sevoth, Nichols the Bold, Atlus and Capn Serris. The full metadata table remains available for investigation, but
`kSelectableCharacters` (generated from `CHARACTER_IDS`) alone controls `roster()` / `known()`; other ids fall back to
Rynn, including old saved choices. Every NPC choice must also be a humanoid with idle, walk, run, attack and death clips;
both the generator and runtime enforce this. Non-combat Mage / Empress variants are excluded. Items, inventory and
combat use the normal player mechanics and the known NPC hand-joint layout. Creatures / Arokh are not main-player
choices; dragon appearance belongs to Dragon Skin and dragon-required modes / scripts (e.g. Dragon's Duel), not this
NPC selector. This is not a mod importer.
`multiplayer.ini` persists `character = <decimal class id>` separately from the old `model` index;
`DRAKAN_COOP_CHARACTER` still takes precedence. The choice is relayed through lobby Status and PlayerState in all modes.

`analysis/scripts/character_previews.py` exports original MOD geometry, UVs and TXD materials as private `.dcpm` model
bundles, not pre-rendered frames. The PAL `Build-LocalGame.ps1` path runs it automatically, caching by script / ISO
signature under the existing WorkDir's `bin/previews/chars/` and deploying with the normal play-folder refresh. No save
fixture, game launch, capture run, AI art or third-party Python package is needed. The decoder handles PS2 LOD polygon
separators / unused trailing polygons and `.DB` texture dependencies. All extracted output remains private and ignored.

The menu loads `previews/chars/<hex4 class id>.dcpm` asynchronously. `settings/CharacterPreview` projects the actual
bind-pose mesh continuously, depth-orders its triangles and submits textured geometry to the overlay GPU at the panel's
output resolution (both D3D11 and WebGPU). Both panels request `ImageKind::CharacterModel`. There is no 160 x 240 image
being enlarged and no twelve-frame / 6-fps rotation. Original PS2 texture detail is retained, using the overlay's linear
texture filtering. Missing / invalid models are explicitly labelled **Character preview unavailable**, never replaced
with fake art or cached PNGs. Player colour does not recolour the character. Legacy strip generation remains available
only with the exporter's investigation option `--turntables`.

The former `Dragon Skin` row was an unimplemented list of seven colour names. It is now **Dragon Appearance: Arokh
(original)**, disabled until real alternatives exist; it does not select Arokh as the main humanoid player.

**Local character appearance:** the selected character is also drawn on its owner's screen during a multiplayer match.
`drakan_ghost` drives a render-only body from the local pose using the character's own skeleton / mapped clips. The
per-object draw hook (`0x189b38`, chained after the foliage hook) hides the controller model, while the selected body
uses its own native render preparation. Merely substituting the model pointer at the final draw is too late: it reuses
the wrong skinning / material state. Collision and visibility share cell membership, so `RenderWorld` (`0x139010`)
temporarily files the cosmetic body for rendering and unfiles it on return; PadMgr also unfiles it before simulation.
The real controller remains the gameplay collision / damage actor. The original body is not hidden until the new body
has actually reached the native draw pipeline. Cosmetic held items replace the original held-item draws when ready. Scene capture
also excludes the old model / held items, retaining the selected body for reflections. No player visibility flags,
controller pointers, inventory, HP, camera or skeleton are swapped. Movement / combat use the existing player mechanics;
All selectable NPCs have native combat clips. The PAL build also generates a private compatible motion pack from the
user's disc: all 219 Rynn controller clips are retargeted through source/target bind frames to each selected NPC rig.
The held-item joints `Rweapon` / `Lweapon` are the exception: their bind frames sit 55 to 150 degrees off Rynn's on every
NPC rig, and the items are Rynn's own models. They therefore take Rynn's exact model-space orientation
(`RetargetAnimOptions.worldJoints`) instead of a bind-relative delta, so a weapon points the way it does in her hand.
When this pack is loaded, exact source clip/time mapping preserves directional jumps, rolls/cartwheels, landing phases,
weapon grips and attacks. NPCs receive a native torso playback channel, and live channels are routed by their actual owning nodes, retaining
independent lower and upper body motion. Without the pack, missing airborne/evasive animations fall back to a held own-rig ready pose.

The PlaySound hook (`0x1b7f30`) replaces every Rynn vocalization for a non-Rynn character, local or remote. The
generated table `kRynnVoiceSounds` lists her voice fields (HitRxn, Death, Drown, Attack Grunts, Hard Landing, Push
Object, the spoken remarks) plus the SDB samples her clips trigger through animation events ("Rynn Jump 1..3",
"Hoist Rynn 1..3", "Rynn Falling 01", "Rynn low laugh"). Damage and death cries use the character's own damage voice;
characters without one use the original Nichols nonverbal male set. All other lines are silenced, because the disc has
no male equivalents. The emitter decides whose voice it is. On the animation-event path (`0x10d100`, return
`0x10d1c0`) the actor is `s0+8`. Every other caller passes a copy of the emitter's position, which is matched to the
nearest player body within 256 units. NPC bodies play clips retargeted from Rynn's, so a remote stand-in needs this too.
Weapon impacts, footsteps and unrelated audio remain unchanged, and so do Rynn players.

**Hidden until placed (2026-11-08).** In a versus arena the player first stands at the level's own start. The server's
spawn assignment and its retried teleport (terrain streams in) come seconds later. `drakan_arena::awaitingSpawn()` is true
from the level coming up until the placement takes (at most 600 ticks after level up). Meanwhile `View::hideAll` hides
the whole local avatar: the original model, the selected body, every held item, the projected shadow and the scene
export. `PlayerState.placing` tells receivers to show no ghost. A selected body that is still loading is hidden for at
most 300 ticks instead of flashing Rynn first; a body that never arrives falls back to the original model.

Avatar preparation is asynchronous and never covers gameplay or mutes input. It starts during a session's level
loading rather than waiting for Playing. At RenderWorld entry, the cosmetic body takes the completed gameplay
transform, avoiding the previous PadMgr-to-render position lag. The original model is suppressed at draw submission;
its gameplay visibility flags are not mutated (native animation / equipment preparation relies on them). The collision/controller actor remains an
implementation detail; there must only be one visible avatar at its actual movement position.
Leaving the match, selecting Rynn, and level / save /
restore transitions clear the render substitution; local bodies and held items are destroyed through the existing
lifecycle cleanup. They respawn after the world is ready. While mounted, the linked local rider supplies the passenger
transform / clip instead of the dragon's pose; Arokh's controller is left alone.

Arena campaign cleanup protects all ghost-owned local / remote bodies before inspecting NPC class or HP. A player
avatar being an NPC is not permission to delete it as campaign population. Regression evidence and the removed
cosmetic loading gate are documented in `docs/journal/2026-11-04/arena-avatar-respawn-loop.md`.

**Campaign-free arena loading:** stock campaign terrain reused by a versus arena is filtered at the HLE file-open
boundary, before any placed actor initialization. The private LVL view retains the player, camera, level properties,
scenery, lights, sky and ambient visual/audio effects; it removes NPC-bank placements and all non-environment classes
(cutscenes, detectors, timers, sequences, shops, quests, exits and campaign pickups). Retained object links to removed
placements are pruned. Other SRSC entries, including terrain, stay byte-identical. The original disc / mod overlay is
not modified; campaign and co-op opens get original bytes. The ordinary periodic arena sweep remains a safety net,
not the mechanism relied upon to stop a mission from starting. Built-in arenas declare their own starting dagger;
inventory-private factory items are stowed through the native inventory path without requiring a world registry ref.

**Character shadows:** the active character projector is `0x1ab890` (a0 = projector manager, a1 = model), a separate
path from `0x189b38` mesh drawing. The local view redirects the full projector to the selected NPC before silhouette /
pose preparation and suppresses a duplicate projection of the cosmetic body. The manager and light remain unchanged.
The unused generic-model shadow paths are not hooked. See the dated arena/shadow investigation for live proof.

### Session control API (`drakan_netplay.h`)

`hostMatch(HostConfig, name)`, `joinMatch("host:port", password, name)`, `leave()`, `state()` (conn, phase, roster, config,
message), `startMatch()` (host, lobby), `setReady()`, `sendChat()` / `chatLog()`, `refreshLan()` / `lanServers()`,
`takeLaunchRequest()` / `launchTaps()` (below), `setLevelRedirectFn()` / `setExtraLevels()` (registered by
`drakan_overrides`). All thread safe: calls queue commands for the network thread, `state()` returns a mutex-protected
snapshot. The module installs without any environment variable now (`drakan_ghost` installs its hooks too; its F9 / F10 /
F1 debug controls still need `DRAKAN_GHOST=1`). The `DRAKAN_NET_HOST` / `DRAKAN_NET_CONNECT` shortcuts issue the same
calls at start (host with `autoStart`, no limits; client with the old retrying connect and no menu launch).

### Starting a match: the safe level path

Posting the level-load function into a running level hangs (lifecycle study), so a match is entered through the title
screen's **New Game** with a level override, the `DRAKAN_START_LEVEL` mechanism made runtime-controllable:

1. Host presses Start Match: the server goes Loading (`MatchConfig.level` = the map, `loadTimeoutMs` 120 s).
2. Every client (host included) sees Loading, calls `requestLaunch(level)`; the title overlay (UI thread) picks it up with
   `takeLaunchRequest()`, which sets `hle::FileService::setLevelRedirect("Level 1A - Surdana", <map>)` (no redirect when
   the map is Surdana) and the glue pushes a `NewGame` title action; the existing title executor presses New Game.
3. The intro cut scene is skipped by START + Cross taps injected in the pad read (`drakan_input_glue.cpp`, while
   `launchTaps()`), which stop when a playable level has loaded.
4. The engine opens `Level 1A - Surdana` paths, the file service rewrites them to the map (the lifecycle hooks still report
   "Level 1A - Surdana"; `drakan_netplay` substitutes the match level when computing `levelHash`, so peers agree).
5. After the load the client sends `LoadDone`; the server enters Playing when all reported; ghosts appear.
6. `leave()` or the match ending clears the redirect. Back in the lobby phase a new Start launches again.

Custom maps: `ModManager::extraLevels()` names (levels registered by mod packs) join the Host level list; they are loaded by
the same redirect (the pack's files are served by the file layer). OotF needs identical level files on client and server: a
client that does not have the match level (not a disc level and not in its `extraLevels()`) refuses the launch with "Level
files mismatch" in the lobby instead of loading something else. File contents are not compared (no per-level hash in the
protocol yet; the disc profile hash in `Hello` covers the disc only). Verified on this disc: Surdana (no redirect) and
Kragmor (redirect), both clients loaded the same level and agreed on the hash. A level where Rynn starts mounted (Kragmor
in this test) hides the other player's ghost by design (mounted players are not shown yet).

### LAN discovery (v5)

`UdpTransport` answers a `Query` datagram (type 7) that reaches a listening socket with a `QueryReply` (type 8) whose
payload is `net::ServerInfo` (`MatchServer::answerQuery`): protocol version, token (echoed for the ping), `serverId`,
name, map, mode, phase, players, max players, password flag, in the spirit of the GameSpy `\status\` query noted in
`docs/journal/2026-10-31/ootf-reuse-study.md`. `net::ServerBrowser` sends the query to UDP broadcast and loopback on ports
`kDefaultPort` .. `+9` (47800..47809) or to one `host:port`, and merges answers by host:port or `serverId` (a server answers
on every local address; the fastest wins). A host takes the first free port of the ten. A server that does not answer is
dropped from the list after 8 s; the list sweeps every 2 s while the Join page is open.

### Checks

`ctest --preset runtime-tests -R "gameui_multiplayer|net_"` (screen model, title row, HUD, protocol v5, password, Ready, status
answer, UDP discovery on loopback). In game: `python scripts/harness/netplay_menu_two_instances.py --screens` (a screenshot
of every page) and `python scripts/harness/netplay_menu_two_instances.py [--level-index N]` (A hosts through the menu, B finds
A in the LAN list and joins, both launch the level and spawn each other's ghost; private play folders `build/mp-ui-{a,b}`).
Details and limits: `docs/journal/2026-10-31/multiplayer-menu.md`.
The whole flow (host with a 3 kill limit, join from the LAN list, fight with chat / F4 / kill feed, results, back to the
lobby, next match): `python scripts/harness/netplay_menu_two_instances.py --pvp` (about 6 minutes; `--time-limit-sec 50
--frag-limit 0` ends the match by time instead). Ranged: `python scripts/harness/netplay_two_instances.py --pvp --weapon
bow --card build/harness/gw-net/a/card/mc0 --port 47920`.

## Multiplayer maps (arena world mode, 2026-10-31)

Drakan: Order of the Flame had dedicated multiplayer maps: no story, no AI creatures, player spawn points, weapon and item
pickups that come back, no saving. Until now a PvP match here was a New Game on a campaign level with everything still in
it. Deathmatch and team deathmatch now run in the **arena world mode**; co-op keeps the campaign world (`MatchMode::Coop`
never activates it). Code: `ps2xRuntime/src/lib/drakan_arena.{h,cpp}` (game side), `runtime/net/include/net/ArenaMaps.h`
(map format, std only), `MatchServer` arena options, protocol messages `PickupClaim` / `PickupState`. Evidence and what
failed on the way: `docs/journal/2026-10-31/mp-arenas.md`.

The stock City of the Damned arena extends to Z 424000 so its authored Full Mana pickup at
Z 425685 is inside the playable rectangle. The built-in arena regression checks every pickup and spawn
against its map bounds. A map override supplies its own rectangle.

Run `python scripts/harness/arena_pickup.py --city-sites blade-mana --name city-blade-check --run` for
the first two pickups, or use `--city-sites street-mana` with a fresh name for the other two. These
two-peer checks place the players near the authors' coordinates, retain the pickup entries and respawn
times, and exercise native collection, network claims, inventory and movement.

### Straight into the map

A menu launched deathmatch no longer goes through the intro: `drakan_netplay` redirects **`Level 0 - Intro`** (the level
New Game opens: movie player, cut scene, the transition to Surdana) to the map's base level in the file layer
(`hle::FileService::setLevelRedirect`, the `DRAKAN_START_LEVEL` mechanism with `DRAKAN_START_LEVEL_FROM=Level 0 - Intro`), so
the New Game from the title loads the arena level itself: no movie, no cut scene, **no Start / Cross taps** (`launchTaps()`
stays false for these launches; the load took about 5 s on the dev PC instead of ~10 s plus the intro). The lifecycle hooks
still report `Level 0 - Intro`; `drakan_netplay` substitutes the real level name for the hash exactly as it did for
Surdana. Co-op keeps the old route (redirect of `Level 1A - Surdana`, intro, taps). The redirect is cleared when the match
goes back to the Lobby phase, so a New Game from the title in between is an ordinary one.

### What counts as singleplayer only (removed)

`drakan_arena::beforePadMgr`, once per load (12 boundaries after the player is ready, `drakan_ghost::ready()`), then every
20 boundaries for 7 s and every 120 boundaries after that (stragglers: a spawner that runs later), destroys through the
engine's own entry `0x1413c0` (queued kill, flushed in the frame tail, what co-op and the ghosts already use):

| What | How it is recognised | Why |
| --- | --- | --- |
| Creatures and NPCs | every handle with creature hit points (`world::HpKind::Creature`: types 6 / 7, `*(q+0x23c) == handle`): Surdana 137 of them (guards, orcs, scavengers, spiders, skeleton dragons, wartock shamans, villagers, ballistae, catapults) | no AI in an arena; they would also chase only the local Rynn |
| Cut scene player | class `0x10033` ("Stomp Player", 18 in Surdana) | a cut scene takes the controlled actor and the camera |
| Conversation handlers | class `0x100b4` (52 in Surdana) | dialogue |
| Movie player | class `0x10016` (the intro level) | |
| Level exits | class `0x10037` ("Level Transition", "Portal", 5..11 per level) | no level change, no level change save |
| Quest items | class `0x10021` (runes, amulets, journals, keys, black powder) | story objects |
| Treasure | class `0x1006d` (gold sacks, goblets, chalices) | no economy |
| Chests | class `0x100c5` | loot that is not replicated |
| Loose weapons and items | types 10 / 11 (swords, bows, potions, power ups, scrolls) not parked near the world origin, **during the first 420 boundaries only**, except the ones within 2500 units of where the player stood when the level came up (her own gear: the dagger lies at her start) and the ones at a map pickup | the arena's pickups are the map's list |

Kept on purpose: Arokh (class `0x1001c`, type 3: Rynn's init links to him; a level where Rynn starts mounted, Kragmor, still
hides the other player's ghost), timers and trigger detectors (`0x1003e`, `0x1003d`: message logic and doors; with the story
objects gone they only message nothing; a creature a trigger would spawn is caught by the creature sweep), doors, scenery,
sounds, lights, Air Currents, Dragon Barriers.

Also in arena mode: **saving is vetoed** (`drakan_lifecycle::setSaveWriteVeto`: the save writer `0x169c28` returns 1 at once, so
no menu save, quick save or level change save can write; quick save / load keys log "ignored", the pause menu's Save / Load rows
show disabled), the **journal and the map markers stay empty** (the tab and pause screens clear `snapshot.quests`), and an exit
cannot be taken because there is none. The player's own `mc0` is never touched by a match.

### Spawn points and respawn

The server owns the choice (`ServerOptions::arena`, `MatchServer::chooseSpawn`): a (re)spawn takes the spawn point **farthest
from every other living player** (their last published position, or the spawn point they were just given), never the one of
the previous life while another exists. `Respawn.spawnIndex` is that index into the map's `spawn` list (v6 wire format
unchanged; without a map it is the old counter). The client (`drakan_pvp` -> `drakan_arena::placeAtSpawn`) moves the player
there (y + 20, refiled in the collision cells like a ghost) at the match start and after every death; with no map the
walked-track crumbs of PvP are still used. A far teleport can fail the first time (the engine puts the player back where she was while the floor at the target is not resident yet): the placement is watched and repeated every 40 boundaries up to 6 times (`[arena] placement of spawn N took after K tries`; measured 1..5 tries across 46k units). A player outside the map's `bounds` for 4 s, or fallen 6000 units below the lowest spawn point (maps on a cliff top), is put back at a spawn point. Placement also sets the heading: the spawn's `yaw` (degrees, 0 = +Z, 90 = +X)
or, when it is 0, toward the middle of the arena (bounds centre): the player's rotation rows (`+0x20`) are written with the position (`[nettrace-local]` shows the yaw change and the player runs along it).

### Pickups (host authoritative)

The map's pickup list is the same on every machine, a pickup is its index. Two kinds, both turned into `drakan_arena::Pick`s once
the level is up: **adopted** (no `res=`: the level's own loose item nearest to the position, within 600 units, becomes the
pickup; its position is its home) and **spawned** (`res=0x...`: the resource is created through the engine's factory `0x181ad8`
posted to a guest dispatcher thread, like the ghost's weapons, and found again in the registry at the spot). Before the level
initializes, the selected arena's filter keeps placed weapons and usable items near its adopted pickup positions. Per pickup the
client watches its actor: gone from its home (the engine moved it into an inventory) without the server having said so is a
**claim** (`PickupClaim{index}`, reliable); the server (`MatchServer::onPickupClaim`) refuses a claim when not Playing, the
player is dead or farther than `pickupClaimRange` (4000) from it, or it is already taken; otherwise it marks the pickup taken
for its `respawnSec` and broadcasts `PickupState{index, taken, player}`. Every other client **destroys its own copy**; when
the time is up the server broadcasts `taken = 0` and every client spawns a fresh copy at the home position. A new Playing
phase broadcasts `index = kAllPickups` (everything available), and a late joiner is sent the taken ones. The two messages
(23 and 24) are a separate block at the end of the v6 enum; peers that do not know them drop them.

**Which `res=` resources spawn (2026-10-31).** The factory returns the new actor's handle in `$v0`; the arena binds the pickup to
that handle (`is back (actor X, by handle)`). For some resources the factory returns an object the registry never takes (its
own registry ref word `+0x12` stays 0), so the item never appears; that was the "sometimes never appears on B" of the first runs
(on both instances alike). Measured: weapons (`0x3372b` club, `0x31f30` great sword, `0x3372a` iron club, `0x33734`, adopted
weapons on respawn), the power-up class `0x100ab` (`0x31b33`, `0x31b34`) spawn; potions `0x33752`..`0x33754` (class `0x1000a` /
`0x10059`), bows (`0x31bc9`) and the dagger `0x33cbc` and club `0x3217b` do not, in any level tried. The arena now notices (45 boundaries,
`cannot be spawned in this level (never registered), disabled`) instead of retrying 8 times, and `configs/mp_maps.ini` uses
only spawnable resources. An **adopted** pickup of a non-spawnable class (a level's own potion) works until it is taken once and
then never comes back; use `res=` of a spawnable one next to it instead (items near a `res=` pickup are removed by the world filter).

**A bow as the loadout (2026-11-01).** Since the factory cannot make a bow, `DRAKAN_ARENA_LOADOUT_ADOPT="x,y,z;..."` (test
aid, arena.cpp `bindAdoptLoadout`) takes the level's own loose item nearest to each spot (within 600 units) out of the world
filter's reach and files it into the inventory as the loadout (the engine's stow, like a spawned loadout item): every
instance owns a copy of the level's items, so every player can get "the" bow without walking onto it. Measured on Surdana
(`scripts/harness/arena_ranged.py --adopt`): `loadout adopt: the level's item ... (class 1004f)`, `1 items given`, the bow
is equipped and its arrows kill. A map-file key for it is not written yet (the ini only knows factory resources).

**Placement vs the level start (2026-11-01).** The game applies its own start position when the level comes up, which can
land after the server's spawn placement made during the load (`level up: player at <level start>` is logged after
`player placed at spawn N`). The arena remembers the assigned spawn across level loads and places again when the level is
up (`level up: placing at the assigned spawn N again`), and a placement that took is watched for 120 more boundaries
(`pulled N units away from spawn S right after the placement: placing again`). No more "back to spawn N" a second later.

**Ghost collision cells (2026-11-01).** The engine's refile (`0x1496a0`) returns at once for an actor whose cell index
(`+0x7c`) is -1, so an actor created where no cell was resident yet (a ghost spawned while the level streams in, or
right after a reload) stayed out of every cell list for good and a blade sweep never found it (inquisitor-depths,
city-skeleton-square). `drakan_ghost::refileHandle` now files such an actor by hand (the lookup the refile uses, vtable
`+0x6c` of `*(world+0x24b4)`, then the refile itself). Real blade hits on the ghost now land on all three maps.

### Map definitions

`configs/mp_maps.ini` (committed, compiled into the game by `runtime/net/CMakeLists.txt` as the default list, no game data
beyond numbers and names), the player's own **`mp_maps.ini` next to the exe** (or the file named by `DRAKAN_MP_MAPS`) and the
**`maps/*.ini`** of mod packs (`ModManager::mapFiles()`; a pack can also ship a custom level with `levels = [...]` and
`files/...` and a map on top of it) use one format, an arena id defined again replaces the earlier one:

```ini
[arena surdana-meadow]                  ; "arena " + a short unique id
name = Surdana Meadow                   ; display name, also MatchConfig.level on the wire (<= 64 chars)
level = Level 1A - Surdana               ; base level (LEVELLST title: disc level or mod pack level)
description = ...
modes = dm, tdm                          ; supported modes
players = 8                              ; 2..16
health = 100                             ; start health bar in server points
bounds = 398000 543000 432000 576000     ; playable rectangle x0 z0 x1 z1
loadout = 0x3372b                        ; resource ids every player gets at the start (optional)
game = Drakan 2                          ; menu tag: Drakan 1 (Order of the Flame) or Drakan 2; default Drakan 2 (built-in), Drakan 1 (pack with campaign = "ootf"), none (other packs)
preview = 412221 173800 556494 90 6      ; menu picture camera x y z [yaw [pitch]] (degrees, pitch > 0 looks up); default: first spawn
spawn = 412221 173800 556494 [yawDeg]    ; at least 2, at most 32
pickup = 412921 173800 556494 30 res=0x3372b name=Steel Club   ; x y z respawnSec [res=] [name=], at most 64
```

`net::ArenaCatalog::add(text, source, &errors)` parses it (errors name `source:line`, an invalid arena is dropped as a whole);
`find(idOrName)`. The menu reads the list through **`drakan_arena::maps()`**: `MapEntry{id, name, level, description, source,
hasPreview, preview[5], deathmatch, teamDeathmatch, maxPlayers, spawns, pickups, hasBounds, bounds[4], installed}` (`installed` = the base level exists on
this disc or in a loaded pack). Hosting a map: put `MapEntry::name` (or the id) into `HostConfig.level`; `drakan_netplay` resolves
it (`drakan_arena::findMap`), gives the server the arena (`ServerOptions::hasArena` / `arena`, start health, player cap),
and the clients resolve `MatchConfig.level` themselves; a client that does not have the map or its base level refuses the launch
with "Level files mismatch". `drakan_server --level "<map name or id>" [--maps file.ini]` does the same headless.

Authoring: `analysis/scripts/arena_candidates.py` proposes spawn / pickup lines from the decoded level (`lvl_objects.py`:
ground decor and loose items inside a circle); `python scripts/harness/arena_tour.py --map <id>` loads the map in one instance
(`DRAKAN_ARENA_FORCE`), visits every spawn point (`DRAKAN_ARENA_TOUR=<boundaries per stop>`, logs where the player stands
afterwards, screenshots) and dumps the world.

Test aids: `DRAKAN_ARENA_FORCE=<map>` (arena mode without a session), `DRAKAN_ARENA_TOUR=<n>`, `DRAKAN_ARENA_LOG=0`,
`DRAKAN_MP_MAP=<map>` (the host uses this map whatever the menu chose), `DRAKAN_MP_MAPS=<file>` (extra map file).

### Authoring keys (spawn team, marker, keep/remove)

Added to the arena format for the level editor's multiplayer map mode (`ArenaMaps.h`, tests `net_modes_test`). All are
parsed and exposed on `ArenaDef`; the status column says what the game does with them.

| Key | Meaning | Game today |
| --- | --- | --- |
| `spawn = x y z [yaw] [team=1..4]` | team spawn (0 / omitted = any team) | position used; yaw and team stored only |
| `marker = base\|flag\|zone x y z [radius=R] [team=N] [name=Label]` | objective positions (radius default 600 base / zone, 150 flag; at most 32) | authored only |
| `keep = x y z`, `remove = x y z` | override the arena world filter for the object at that world position | authored only (`drakan_arena` does not read them) |
| `modes = dm, tdm, <id>` | an id other than dm / tdm names a `[mode <id>]` (`ArenaDef::customModes`) | stored only |

### Custom game modes ([mode] descriptor)

`[mode <id>]` sections live in the same INI text as the arenas (built-in `configs/mp_maps.ini`, the player's `mp_maps.ini`,
mod packs' `maps/*.ini`); `ArenaCatalog` skips them, `ModeCatalog` (`net/GameModes.h`, `GameModes.cpp`) parses them
(later sources replace an id, an invalid mode is dropped with a `source:line` error). The game fills
`drakan_modes::customModes()` (`drakan_modes.h`) from the same three sources, so a menu can list them.

| Key | Default | Range / values |
| --- | --- | --- |
| `name`, `description` | required name | name <= 40 characters |
| `base` | `dm` | `dm` or `tdm`: the engine rule set it builds on |
| `teams` | 0 (2 with tdm) | 0, or 2..4 (needs `base = tdm`) |
| `score_kill` / `score_death` / `score_objective` | 1 / 0 / 0 | -1000..1000 |
| `frag_limit` | 20 | 0 none .. 1000 |
| `time_limit` | 600 | seconds, 0 none .. 7200 |
| `respawn_delay` | 3 | seconds 0..60 |
| `friendly_fire` | off | on / off |
| `start_health` | 0 (the map's) | 0..1000 |
| `loadout` / `weapons` | empty | resource ids (<= 16); loadout is added to the map's, weapons empty = all |
| `objective` (repeatable, <= 8) | | `capture` or `hold`, `[points=N] [seconds=N] [radius=N]`; hold needs `seconds` |
| `lives` | 0 (unlimited) | 0..99: lives per player; out of lives = out of the match, the last player (team) left wins |
| `score_team_kill` | 0 | -1000..1000: points for killing a team mate (friendly fire on) |
| `spawn_protection` | the server's (2 s) | 0..10 seconds a fresh spawn cannot be hurt |
| `pickup_respawn` | `map` | `map` (each pickup's own seconds), `never` (a taken pickup is gone for the match), or 1..3600 seconds for every pickup |
| `team_names` | Fire, Water, Earth, Air | up to 4 names (<= 16 characters), comma separated: the HUD, scoreboard, lobby and results use them |
| `team_colors` | the built-in ones | up to 4 colours `rrggbb` (no `#`: it starts a comment), HUD only (the ghosts are not tinted) |

`capture` = carry a `flag` marker to the team's `base` marker; `hold` = stay inside a `zone` marker for `seconds`.
Example: `instagib-lite` in `configs/mp_maps.ini`; a last one standing mode (2026-11-02, journal
`2026-11-02/custom-game-modes.md`):

```ini
[mode last-rynn-standing]
name = Last Rynn Standing
description = Three lives each. The last one standing wins.
base = dm
frag_limit = 0
time_limit = 300
lives = 3
pickup_respawn = never
```

Not expressible because the runtime cannot enforce it: a score for suicides / falls (an environment death never reaches
the server: the PvP glue keeps the engine's HP above 0 and only server Hits kill) and "dragons allowed" (the air arenas
need Arokh, who is the level's own object and is kept by the arena filter).

What the server does with a mode (`MatchServer`, selected by `MatchConfig.modeId` in `ServerOptions::modes`):

* **Score**: a kill gives the killer `score_kill` (a team kill with friendly fire on gives nothing), a death gives the victim
  `score_death`; the points and the team points travel in `Score`. `frag_limit` is the limit on the **points** (first player or
  team to reach it ends the match; in a standard match points = kills, so nothing changes). The scoreboard sorts by points,
  then kills, then fewest deaths; ties and the winner (also for 3 or 4 teams) use the points.
* **Teams**: `base = tdm` with `teams = 2..4`: players are placed on the emptiest team when they join and re-placed when the
  match starts (`fixTeams`; the host may have changed the mode in the lobby), `PlayerJoin.team` goes up to 3. The HUD names the teams
  Fire / Water / Earth / Air.
* **Friendly fire**: `friendly_fire = on` lets team hits land (no points for the shooter).
* **Capture**: a player touching a `flag` marker (radius `radius=` of the objective, else the marker's) that is not its team's
  own (marker `team=N` is team N's flag, 0 = anyone's) picks it up; carrying it into a `base` marker of its own team (base `team=0` =
  any) scores `points + score_objective` for the player and the team, announced in the chat as a system line. Death or leaving
  returns the flag. Free for all: any base.
* **Hold**: the only team (free for all: the only player) inside a `zone` marker for `seconds` scores `points + score_objective`;
  a contested or empty zone starts over.
* **Lives** (`lives = N`, 2026-11-02): every player starts the match with N lives; a death takes one (`player P has N lives
  left` in the server log). The last one puts the player out (`eliminated`, a system chat line "<name> is out of lives"): no
  Respawn, hits from or on that player are refused (it is dead), its game stays frozen on the death clip and the HUD shows
  "You are out" instead of the respawn countdown. When at most one player (team, in a team mode) is left with lives the match
  ends with `EndReason::LastStanding` (`last one standing`), the survivor wins even with fewer points (`sortScoreboard` puts
  the players still in before the eliminated ones; `decideOutcome` picks the team that still has a player). The check is
  armed once two sides have played (a listen server starts with the host alone, the opponent joins a moment later and still
  plays); a player who joins after that watches until the next match (joins eliminated, a chat line says so). A leaver can end
  it too. `Score` carries `lives` and `eliminated` (trailing, see the table at the top of this file's addenda: older servers
  omit them = unlimited); `MatchClient::outcome()` reports `LastStanding` when somebody is out and one side is left. The time
  and score limits still apply next to the lives.
* **Team kill score** (`score_team_kill`): with friendly fire on, a team kill gives the killer this (default 0, as before).
* **Spawn protection** (`spawn_protection`): replaces `ServerOptions::respawnProtectionMs` for the match.
* **Pickup respawn** (`pickup_respawn`): `never` keeps a taken pickup gone until the next match (`does not come back (game mode)`
  in the server log; a late joiner is told it is taken), a number replaces every pickup's `respawnSec`.
* **Allowed weapons** (`weapons`): a hit claim whose hand holds a weapon record not in the list is refused (`weapon not
  allowed in this mode`); bare hands always count. The ids are the record ids of `PlayerState.weaponRight / weaponLeft` (the
  same numbers as `res=` / `loadout`).
* **Mode loadout** (`loadout`): `drakan_netplay` adds the mode's items to the map's `loadout` before it hands the arena to
  `drakan_arena::setSession`, so they are given like the map's (factory resources only, see Pickups).
* **Team names / colours**: the HUD (scoreboard, results, the lobby's team columns, the results banner) uses them; they are
  read from the local mode catalogue by `modeId`, nothing travels on the wire.
* **Goal text**: `net::modeGoal(mode)` ("Last one standing, 3 lives each", "First to 20 points", "Capture the flag, or first
  to 5 points") is the HUD's top chip (a lives mode: "Last one standing   Lives 2" and the time) and the scoreboard header;
  `net::modeSummary(mode)` (the rules in a sentence or two) is shown under the Host form when the mode is picked. The editor
  shows the same words (`modeGoal` / `modeSummary` in `editor-core/src/gamemodes.ts`).
* Test aid `DRAKAN_NET_GAME_MODE=<id>`: the `DRAKAN_NET_HOST` shortcut hosts with that custom mode (what the Host page's Game
  Mode row does). In game: `scripts/harness/arena_game_mode.py --mods <dir> --map <id> --mode <id>` (two instances, a pack from
  a mods folder). Three players and the other rules: `scripts/harness/arena_game_mode3.py --scenario lrs | teams | weapons |
  lobby` with two more test aids: `DRAKAN_NET_AUTO_START_PLAYERS=<n>` (the shortcut host waits in the lobby for n players; a
  third player joining a last-standing match already under way only watches) and `DRAKAN_PVP_TEST_ONE=<ticks>` (with
  `DRAKAN_PVP_TEST_PLACE`: only one opponent still in the match is held in front, the target moves on every <ticks>
  boundaries, the other ghosts float 4000 units up).
* **Menu**: the Host page's **Game Mode** row (after Game Type) cycles Standard and every custom mode the chosen map can play
  (`modeFitsArena`: the map lists the mode id in `modes =` or supports its base, a capture objective needs a flag and a base
  marker, a hold objective a zone marker, 3..4 teams need that many players). A mode fixes the game type, the teams and the limits
  (Kills Limit becomes Score Limit and is greyed). The lobby shows the mode's name, the results show a SCORE column.
* Not run: spawn team / yaw, `keep` / `remove`.

| Field | Honoured by the runtime today? |
| --- | --- |
| `base`, `frag_limit`, `time_limit`, `respawn_delay`, `start_health` | yes, through `applyModeToConfig(mode, MatchConfigData)` (also sets `modeId`) |
| `score_*`, `teams` (2..4), `friendly_fire`, `objective` with `flag` / `base` / `zone` markers | yes, the server (see above) |
| `lives`, `score_team_kill`, `spawn_protection`, `pickup_respawn`, `weapons` | yes, the server (2026-11-02) |
| mode `loadout`, `team_names`, `team_colors` | yes, the game (arena loadout, HUD) |
| arena `players`, `health`, `spawn` positions, `pickup`, `loadout` | yes (the arena mode) |
| spawn `team` / yaw, `keep` / `remove` | authored only: parsed, listed, not executed |
| the menu | the Host page's Game Mode row lists `drakan_modes::customModes()` entries that fit the map |

Built-in map pictures (journal 2026-11-08/mp-map-pictures.md): `Build-LocalGame.ps1` runs `scripts/harness/map_previews.py`
after deploying the play folder (Windows, PAL; `-NoMapPictures` skips it). For every `[arena]` of `configs/mp_maps.ini`
without a picture it starts the game once in the arena world mode (`DRAKAN_ARENA_FORCE`, `DRAKAN_ARENA_PREVIEW_SHOT`, a
1600 x 900 16:9 window, no stats overlay, HUD scale 0.5), takes the shot from the map's `preview` point, rejects black or
flat frames (one retry), cuts the bottom 16 % (HUD orbs) and centre-crops to 16:9 into `previews/maps/<safe map name>.png`.
`previews/` survives the play folder clean, so later builds skip maps that have one (`--force` remakes them). The game
generates missing pictures from the player's disc.

Campaign pictures use each level's full engine name for the PNG. The same build step starts the base campaign and enabled
campaign packs on disposable save cards, takes a still from the native camera and trims the HUD and opening objective
messages. The capture is accepted only if the requested level was active when the screenshot was taken. Host, Join and
Lobby all use that picture when they show the level in co-op.
Mod-pack maps (journal 2026-11-08/ootf-mp-map-pictures.md): the same script also pictures the `[arena]` sections of the
enabled packs in `<play folder>/mods` (`maps/*.ini` of each zip, `mods.ini` honoured; `--no-mods` skips them), e.g. the ten
Order of the Flame maps; `DRAKAN_ARENA_FORCE` waits for the packs' maps if the id is not known at init. Then
`scripts/harness/pack_map_previews.py` adds `previews/<safe map name>.png` to each pack zip (idempotent, `mod.toml` and so
the pinned `build` id are untouched); `Build-LocalGame.ps1` runs both. The editor side: `buildOotfPack` takes a per-level
`preview` PNG (`OotfLevelInput.preview`, shipped as `previews/<previewFileName(arena name)>`), `ConvertRequest.previews`
and the CLI's `--previews <dir>` feed it.
Tests: `scripts/tests/test_map_previews.py`, `scripts/tests/test_pack_map_previews.py`,
`editor/packages/editor-core/test/ootf-previews.test.ts`.

Map pictures the game takes itself (journal 2026-11-01/map-previews.md, 2026-11-07/mp-map-preview-stale-frame.md): opt in
only, `DRAKAN_MP_CAPTURE=1`. Then the first time a match runs on a map and no picture exists, `mpPreviewCapture` waits about
12 s in an arena or 9 s in a campaign match, hides the MP HUD and captures the current view. It is off by default because the
current view is whatever the player happens to look at, and the menu then kept showing that frame as the map's picture
(issue #1). The explicit preview authoring tool can still move the player to the configured preview camera. A capture goes to
the user's data folder, `%LOCALAPPDATA%/Drakan2PC/previews/<safe map name>.png` (`DRAKAN_PREVIEW_DIR` overrides; never the
repository or the play folder), and the Host / Join / lobby map card picks it up (centre band only: the native HUD along the
bottom and the stats overlay are cropped). Lookup order (`drakan_map_preview_policy.h`, `map_preview_policy` test):
`previews/<name>.png` next to the exe, `previews/mods/`, `previews/maps/` (the generated pictures above), then
`DRAKAN_PREVIEW_DIR` when set, then, with the capture on only,
the data folder and `previews/captured/`. A map without a picture shows the drawn sketch. Test aid
`DRAKAN_ARENA_PREVIEW_SHOT=<file>` takes the shot by itself with `DRAKAN_ARENA_FORCE`
(`scripts/harness/arena_tour.py --map <id> --tour 0 --env DRAKAN_ARENA_PREVIEW_SHOT=<file>`; `--maps-file` reads an extra
mp_maps.ini).

Map pictures from mod packs: `previews/<safe map name>.png` in a pack (<= 8 MiB) is copied to `previews/mods/` next to the
exe at startup; the menu looks at `previews/<name>.png` first, then `previews/mods/<name>.png`.

### Authoring in the level editor (Multiplayer Map)

The level editor's **Multiplayer Map** dock tab (`editor/packages/app/src/editor/arena/`, pure logic in
`editor-core/src/{arena,gamemodes,arenapack}.ts`) writes exactly this format, so a map no longer has to be typed or taken
from `arena_candidates.py`.

* **Start**: pick any campaign level (its terrain loads) or import an `mp_maps.ini` / pack `maps/*.ini` and edit one of its
  arenas; the draft is kept in the browser. Map tab: name, id, description, supported modes (dm, tdm and your custom modes),
  max players, start health, loadout (item picker with the Resources thumbnails), bounds (typed, drawn on the terrain, or
  moved with the two corner handles; the rectangle is drawn draped over the terrain).
* **Place tab**: spawn point, pickup, flag, base and zone tools (click the terrain; positions snap to the editor grid and sit on
  the ground), a move / rotate gizmo (yaw uses the angle snap), per item fields (position, team, facing, item, respawn
  seconds, radius), "Suggest spawns" (spread out points on flat ground inside the bounds, up to the player count) and
  "Alternate teams". Every edit is one History row (Ctrl+Z).
* **World tab**: the preview of the class filter above. Red dots in the viewport are what `drakan_arena` removes (creatures,
  cut scene players, conversation handlers, movie players, exits, quest items, treasure, chests, loose items away from the
  player start and from adopted pickups), counted per class; each object can be kept (`keep = x y z`) or marked for
  removal (`remove = x y z`). The editor guesses creatures and loose items from class names, the game decides by hit points
  and entity type, so the counts can differ slightly. `keep` / `remove` are authored only (see the table above).
* **Modes tab** ("Game modes", 2026-11-02): the list (built-in deathmatch / team deathmatch, then your modes with their goal
  line; New mode starts blank or from a template: Last one standing, Frag race, Team battle, Capture the flag, King of the
  hill), a form in plain groups (About; Players and teams: free for all or 2..4 teams with names and colours, friendly fire and
  the team kill score; How a match is won: lives, score limit, time limit in minutes, capture / hold objectives; Scoring;
  Respawn: delay, spawn protection, start health; Weapons and pickups: pickups come back as the map says / never / after N
  seconds, extra starting items, weapons that can hurt) and a right column with what players see (the mode's name, goal and
  rules in the words the Host page and HUD use, the team chips), an "Offer it on <map>" checkbox with the reason when the map
  cannot play it (`modeMapProblem`, the runtime's `modeFitsArena` rules), the problems that block an export and the mode file.
  Modes are stored in this browser and written, together with the arena, into every pack that uses them (`maps/<id>.ini`).
* **Export tab**: pack id / name / version / author, a top-down preview capture (orthographic render of the terrain over the
  bounds with spawns and pickups drawn on it, saved as `previews/<safe map name>.png`), then download a zip, write
  into the game's `mods/` folder (browser folder picker, or straight to the remembered game folder in the desktop app) or
  download the map INI alone. The pack holds `mod.toml`, `maps/<id>.ini` and the preview; no level file is needed
  because the filter runs in the game.
* **Validation** (the Validation tab and a strip in the panel, errors block the export): id / name / level / player count,
  at least 2 spawns, spawns fewer than players (warning), spawns and pickups outside the bounds, over no terrain or floating
  above the ground, spawns closer than 400 units, a team without a spawn point, adopted pickups with no level item
  within 600 units, pickups that cannot be reached on foot from the spawns (coarse flood fill over the terrain, steps over 450
  units block; jumping is not modelled), objectives without the markers they need, unknown mode ids.

### Starting power: maximum level, every spell (2026-11-08)

After the settle sweep on each arena load, `powerTick` raises an on-foot player's level to 12 and experience to
219,623. It writes those encoded stats through the region profile and raises each skill to its record maximum.
The native spell setter (`0x38e330` PAL, `0x38e1d0` USA) upgrades each spell to level 3 and selects the matching
spell resource. Each upgrade runs on a scheduler-owned guest thread so the resource load can wait. The arena
reads back the spell ranks before reporting completion. The arena vetoes campaign saves, and Continue restores the
campaign's saved stats. Campaign co-op uses the campaign's own progression.

### Starting loadout, health, limits found

* **Starting loadout and auto-equip (2026-10-31, verified on City, Inquisitor, Surdana).** Decoded from the Ghidra decompile: the inventory controller is the player *data object* (`handle +0xfc -> +0x10`) `+0x584` with 24 cells of 16 bytes at `+0x30` {equipped, hot, item handle, icon}; `0x320f70(playerData, itemHandle)` hides the item model and files it in a free cell (what putting a weapon away does; on a level item that is still in the world it hangs the guest, on an item the arena just created it works); `0x341058(ctl, cell, slot, flags)` posts the equip message `0x1045` `{type, flags, cell, slot}` whose handler calls `0x31e460(player, cell, slot, flags)`, and that **refuses silently** when the usability check `0x341858` fails (a weapon's property `0x13` against the melee / bow skill record `0x3d5a30(stats, 1|2)+4`; a new game starts at skill 1). Nested or posted direct calls of those two did nothing visible; the route that works is the game's own Quick Inventory: the arena marks the chosen cell as the only hot slot, sets the list dirty (`ctl+0x238`) and `takeQuickSlot()` makes the input glue act as QUICK1 (`armTick`). Rules: the loadout items (the factory's returned handle is the new actor, stowed once it is registered) then the first usable melee weapon (a bow when there is none) is equipped; when no weapon passes the usability check every player gets the melee skill the first weapon asks for (`[arena] weapon N needs skill 4, has 1: raised`: a City new game carries a skill-4 axe in cell 0, so City needs no `loadout` at all). The loadout resource must be instantiable in the level (see Pickups); Inquisitor uses `0x3372b`, City and Surdana rely on the new game's weapon. The Use-tap route (`takeUseTap`) remains only for the walk test aid.
* Ghosts of players 46k units away show and move normally (3 ranges tested, 10k / 21k / 36k / 46k); the limit is the floor residency of a *teleport*, handled by the retry above.
* A pickup is taken with Use, walking over it does nothing.

### Order of the Flame arenas (2026-11-01)

`ootfArenaFromPc` (editor-core `ootf.ts`, also run by `editor/scripts/ootf-convert.ts` for every `Multiplayer/*` level) writes the
pack's `maps/<level>.ini`:

* **Weapons.** A Drakan 1 New Game has an empty inventory (the Drakan 2 one starts with a dagger the arena only equips), so the map
  carries `loadout = 0x3372b 0x33734` (club, axe: both are granted by the factory in the converted levels and the arena equips the
  first usable one, raising the melee skill when needed) and one `pickup = x y z 30 res=...` per PC **Weapon Pad** (terrain + 120,
  resources `0x31f30` great sword, `0x3372a` iron club, `0x3372b` club in turn; the axe `0x33734` is **not** spawnable as a pickup:
  `never registered`, disabled). Verified with two instances on Relic: both `armed: right hand holds actor ... (class 1000e)`, the
  server accepted a claim, B removed its copy, both copies came back, the match ran to the frag limit.
* **Mounted starts on air arenas without a Dragon object.** The converter (formats `ensureSingletons`, paths `Multiplayer/Air/*`)
  adds a **Dragon object with `Initial Mode` 0** (the value of Ravenshold's Dragon) at Rynn's start when the converted level has no
  Dragon object. Rynn then starts on Arokh (Arena of Death: screenshot `build/harness/mp4-aod/a/extra_8000.png`,
  a mounted Rynn over the canyon floor). While mounted the controlled actor is Arokh, whose data object has no inventory: the
  arena skips the loadout and the auto-equip then (`controlledIsDragon`; before, the stow called through a null listener and
  both instances crashed with `missing-target`). **Dragon-vs-dragon play** (`drakan_pvp.cpp` `scanBreath`): the engine's
  breath did not produce anything in these arenas (no actor, no flame), so the attack bit of the dragon (`data+0x90` bit 1, set by the
  normal attack command) fires a host breath: a ranged claim (weapon 2, damage 4, every ~0.4 s while held) on every ghost inside a
  cone in front of the dragon (range 5000). While mounted the victim's dragon health float (`data+0x6b4`) follows the server, a death
  freezes the dragon and the Respawn puts him on the next dragon pad spawn; kills, frag limit and match end are the existing flow.
  Verified with two instances on Arena of Death (`scripts/harness/arena_dragons.py`, journal `2026-11-01/ootf-dragon-pvp.md`): two kills,
  `match over: player 1 wins`. **The breath is drawn**: while the attack bit is held the host spawns FX-database particle effects at
  the dragon's mouth through the engine factory (`drakan_arena::spawnEffect`, one every 6 pad updates, puffs 700..2050 units ahead, each
  killed after 40 updates): `Part: BaseFireBlend [2]` (resource `0x418a5`, orange flame) and `Part: FireWisp [2]` (`0x418a4`, sparks).
  Test aids: `DRAKAN_BREATH_RES=<id,id,..>` (other emitters), `DRAKAN_BREATH_SWEEP=<ids>` (side by side), `DRAKAN_ARENA_RESDUMP=1`
  (logs the level's resource table; FX class id N is resource `0x40000 | N`; journal `2026-11-02/ootf-dragon-breath-visual.md`).
  The dragon pads and the Soul Crystal stay as `marker` lines (authored, not read by the game).
* **The breath reaches the other players (v16, 2026-12-16).** Until then the flame was drawn only on the attacker's own
  screen, and `scanBreath` read only bit 1, so the right mouse button (the alternate attack, bit 5 of `data+0x90`) did
  nothing in the arenas. Both bits now fire the host breath, and the sender publishes them as `PlayerState.breath`
  (`drakan_netplay` `heldBreath`). Receivers launch the same fireball or flame stream from the
  sender's dragon body (see "Mounts and local saves"); those copies deal no damage, and the damage stays the attacker's
  claims, which the server validates (run `pvpbreath5`: the victim's own HP stayed 100, server hits of 12 killed him). See
  [arokh-breath-replication.md](../journal/2026-12-16/arokh-breath-replication.md).

Not done: team spawn sets, the USA disc (see `docs/reference/regions.md` "Multiplayer arenas on USA").

### Order of the Flame multiplayer audit (2026-11-21, before the importer changes)

All ten retail arenas ship in the converted pack. The port registers all ten for Deathmatch and Team Deathmatch. The original
groups them as four Air Only, three Ground Only and three Master of the Dragon maps. The host menu groups the port's maps by
origin (built-in or custom). The three Master of the Dragon maps ship the Soul Crystal and red dragon pad as markers, with no
arena rules for claiming, transferring or releasing the dragon. Standard Team Deathmatch supports two teams and keeps friendly
fire disabled. The retail host offers two to four teams and a friendly-fire option.

The importer exports generic 30-second weapon pickups at the Weapon Pads. The converted level can still contain original item
placements, including classes retargeted to PS2 potion objects. These placements do not enter the arena's authoritative pickup
table. On the installed build, Relic spawned the club-and-axe loadout and the generic weapon rotation. The loose-item sweep removed
one of the replacement swords before pickup binding, and the arena disabled that slot.

The importer prefers Rynn pads over dragon pads, uses the highest floor at each pad's horizontal position, sets every heading to
zero and collapses records that share a horizontal position. Grotto of Death and Nemesis therefore export Rynn's pads. A controlled
arena run confirmed that Grotto of Death starts Rynn on foot. The [retail-to-port audit](../journal/2026-11-21/ootf-multiplayer-parity.md)
lists all ten maps and the observed terrain, item and rule differences.

### Imported Order of the Flame multiplayer rules

Newly converted packs write `ootf_rules` (`air`, `ground` or `qod`), the order from the input installation's level lists,
and original launch-pad coordinates and headings. Air matches use dragon pads and the early level filter retains the player
dragon. Ground Only uses the Rynn pads. Master of the Dragon retains one dragon and uses the Soul Crystal as a server-owned
pickup. The server assigns ownership to its collector, transfers ownership to the killer at the dragon's last reported
mounted position, and makes the crystal available when the owner leaves or reports an environmental death. The host's
Level Group selects the imported rotation.

The `rewards=` field carries the original weighted list. The server chooses the reward and tracks respawn from the original
instance or class defaults. For converted arenas, `visual=` identifies a separate scenery resource made from the installed
retail model. Both clients hide it on a claim and show it again at respawn. This keeps the display available even for items
whose native inventory instance cannot register in the world. Compatible maps that lack `visual=` still use native pickup
actors or the proximity fallback.

QuickSpeed increases the collecting player's ground movement. Invisibility and invulnerability activate through the native
potion handler on the collector. The server holds the timers, prevents PvP damage during invulnerability, and sends
invisibility with the player's pose. Hill of Fire's Fire Summon
uses the converted expanding ring, with its original life, expansion speed, damage and respawn. Each client spawns the ring
at the cast position while the server applies damage to other players the ring reaches.

Before the Soul Crystal is collected, the server drives the dragon from the red launch pad and selects a nearby visible
player to pursue and attack. The converter reads the authored launch heading, flight and climb speeds, health, poison
breath damage, reload and energy values, including the arena recharge multiplier. Clients display the same dragon position
and spawn its converted poison projectile. The server implements pursuit and targeting for the port.

The bound dragon and rider take damage separately. Killing either transfers the dragon at its last position and restores
its health. The bound dragon's health cannot be restored by pickups. All peers need the same converted pack and matching protocol version. Standard Team Deathmatch advertises the configured team count and friendly-fire setting. A friendly-fire
kill records a death and earns zero frags.

The [parity verification](../journal/2026-11-22/ootf-parity-verification.md) records the map audit and the two-client
checks for pickups, QuickSpeed, hostile breath and the dragon handoff.

In **Multiplayer > Host Game**, **Dragon's Duel** selects **Air Only** and **Dragon Master** selects **Master of the
Dragon**. You can also select either group in **Level Group**. The cards need compatible installed maps. The selected
group limits map votes and automatic rotation, while the team count determines Deathmatch or Team Deathmatch scoring.
The map name in the existing match protocol identifies the arena rules to clients. See the
[dragon mode review](../journal/2026-12-02/dragon-mode-review.md) for the implementation and verification.

## Inquisitor movement follow-up

Co-op AI retargeting restores the host's borrowed transform and damage routing when a guest handler returns
or unwinds. Only a peer's network body can serve as a partner target or respawn fallback. Remote playback
also retains its last rendered sender tick when the receiver resumes after a stall on an unchanged snapshot.
During shorter outages it catches up at a bounded rate. A large step between received samples can be ordinary
travel if their wall-clock interval and preceding velocity account for it. Use `remote_motion_check.py --burst-ms 850`
to test a bidirectional packet outage during the walk; its summary includes both sender and receiver step candidates.

To check the sender, run from the repository root:

```sh
python scripts/harness/remote_motion_check.py --name sender-check --sender-probe --char-a 0x0e88 --delay-ms 65 --jitter-ms 35 --loss .08
```

Nearby AI targets the peer while the Archer host walks and opens and closes inventory twice. Compare the times and
distances in `a_on_b.sender_steps_over_500` (published by the host) and `a_on_b.candidate_steps_over_500` (played on the
client). The summary counts interrupted target restores logged by the host, up to the runtime's limit of eight. Add
`--target-yield` to block the host EE thread for one vblank while a distant peer's transform is borrowed.
The original guest handler resumes at its entry. The report checks the two genuine sender samples immediately
around that transfer and requires a logged restore. The network sampler retains its previous sample and timestamp
if PadMgr re-enters during AI targeting.

For the singleplayer-to-multiplayer transition, start a host and a fresh-campaign client:

```sh
python scripts/harness/arena_movement.py --joined --join-from-new-game --arena 2 --renderer d3d11 --name fresh-join --run
```

To start from a saved game, use `--host-from-save <slot>`, `--join-from-save <slot>`, or both with a PAL
`BESCES-50006Slot1` directory. Each process gets its own copy. `--return-delay-ms 0` starts the pause sequence
as soon as the loaded save reaches stable gameplay. Each role's `transition_progress` in `summary.json` distinguishes
a missed menu action, an unexpected map, missing native load entry or return, and an incomplete post-load script.
Inquisitor spawn 2 keeps its stock X/Z. Its Y marker accounts for the port's 250-unit placement lift and
places Rynn three units above the measured floor. The native landing calculation still handles subsequent falls.
Arena starting equipment can be granted as soon as the first pass registers the loadout. The loose-item sweep
defers during stow, then excludes inventory and hand references. The report includes movement results and program
execution errors even when the process exits zero. On timeout
the harness attempts a process dump for each unfinished role. For a paired run on a memory-constrained machine,
`--native-graphics` selects original movies/textures and 1x rendering in each private INI.

Nearby replicated PAL player bodies request native high detail within 4,000 camera units; at 4,500 units
the port releases its request. This uses the actor's native detail flag so the selector controls the mesh,
posed vertices and far transitions together. The same versus camera distance (2,730 units) showed
208 active vertices for remote Rynn before the change and 1,628 afterward. This applies to network player
bodies; the ordinary world and the local player's renderer continue to use their own detail policy.

The arena movement harness accepts `--joined --join-from-save <path-to-BESCES-50006Slot1>`. It copies the save
into the client's private card, chooses Continue, returns to title and joins the listening host. In this mode the
default host start is 95 seconds and the client's join delay after returning to title is 10 seconds.
The check requires a successful native save load before JoinMatch and then the usual controls and movement receipts.

Deployed PAL joined default-Rynn validation now passes on both host and client through the actual native
Multiplayer menu. W/S move in opposite directions with zero heading change, stable controlled actors, correct
axis-2 input/release, settled assigned spawns and armed hands. In the final paired run the host moves
3755.73 / 1870.46 units and the client 2307.46 / 2096.73; both retain health 100 through the early spawn samples
and movement windows and exit normally. Evidence: `issue1-movement-joined-rynn-r3` under `build/harness`.

A partial private native-options fixture reproduced the reported turning symptom because the startup loader
rejected its missing fields and left the stick mapping uninitialized. The maintained `arena_movement.py` now
supplies all twelve native options and requires the startup preparation receipt; no map-specific axis override
was added. Separately, client spawn 2 exposed fatal native landing damage after arena relocation. Explicit arena
teleports now rebase owned skeleton motion history and clear only audited PAL Rynn speed caches, with actual
resource-class and ownership guards. Health, gravity, airborne state and native fall-damage rules remain untouched.
The corrected joined run validates spawn survival and actual W/S movement; a separate damaging natural fall was
not playtested. USA player cache offsets remain unaudited and are excluded.

The earlier Sevoth host-only pass remains historical evidence, not the basis for joined acceptance. See
[the investigation, fixture correction and paired native results](../journal/2026-11-05/issue-1-mp-movement.md).

## Security (protocol v18, 2026-12-16)

Review: [the 2026-12-16 journal](../journal/2026-12-16/network-security-review.md), audit:
[server-security-audit.md](../journal/2026-12-16/server-security-audit.md). Regression tests: `net_security_test`; hostile
input at length: `net_fuzz_test` (see "Hardening and fuzzing" below).

**Threat model.** Anyone who can send UDP to the server (a player, a stranger on the internet, a spoofed source), a
player running a modified client, and for the client side a hostile server or a LAN host answering discovery. Out of
scope: an attacker on the path between a player and the server (see "Not protected").

**Enforced.**

* Transport (`UdpTransport.cpp`). The cookie handshake above: a spoofed source address never becomes a peer, so it cannot
  take a player slot, cannot guess passwords from addresses it does not own, and cannot make the server stream snapshots
  to a victim. Connect is padded to the size of the Challenge (no amplification). At most 256 peers, 32 per IP address,
  64 half open (4 per address, dropped after 6 s). Discovery: the browser pads its Query datagram to 256 bytes and the
  server answers only a padded query, never with more bytes than it received (no amplification); replies are also rate
  limited per source address (burst 8, 2 per second) and in total (burst 64, 32 per second). Datagrams above 1,287 bytes, unknown
  types, wrong lengths, acks outside the window and packets from unknown addresses are dropped; a receive pass reads at
  most 512 datagrams; a peer whose reliable backlog passes 2,048 messages or 512 KiB is disconnected, and so is one that
  keeps sending keep-alives without acknowledging its oldest reliable packet for 10 s (it would otherwise be sent the
  whole window every 150 ms for ever).
* Decoders (`Protocol.cpp`). Every read is bounds checked and latches a failure; strings and counts have fixed maxima
  (names 24, chat 128, level 64, map vote 96 bytes; 16 players, 45 creatures, 3 vote candidates); floats must be finite;
  enums are range checked; trailing bytes fail the message. Since v17 every player id field is 1..16 (0 where it means
  "none": the server's chat line, the environment as the attacker or killer).
* Server (`MatchServer.cpp`). Everything but Hello needs a completed handshake; peers that send no Hello go after 5 s.
  The server stamps the sender into every relayed message (a client cannot speak for another player). Names must be
  1..24 bytes without control characters (C0, DEL and the UTF-8 encoded C1 controls, which some terminals obey); chat
  loses them. Passwords are compared in constant time; each remote address gets 5 wrong attempts, then one per 5 s
  (`ServerOptions::passwordAttempts` / `passwordRetryMs`); an address over its budget is refused without the password
  being looked at. Chat, Ready, Character and map votes share a per-player budget (burst 8, 2 per second), co-op relays
  another (burst 1,024, 256 per second, enough for a level's catch-up). Host-only actions (kick, results buttons) need
  the longest connected player, co-op authority messages the authority. Hit claims are checked for range, weapon damage,
  rate, phase, team and protection; positions beyond 4e6 units are refused. Log lines about refused claims (hits,
  pickups, position resyncs) have a per-player budget (burst 20, 1 per second): a looping client cannot fill the log.
* Client (`MatchClient.cpp`, `ServerBrowser`). Text from the server or a discovery answer loses control characters
  before the game draws it (`GlyphText` would turn some into button icons). Snapshot and neutral dragon positions beyond
  4e6 units are dropped. A discovery answer counts only for a query token still open.
* Game (`drakan_*.cpp`). Player ids, pickup and spawn indices, characters and co-op keys are only looked up in maps or
  checked against table sizes (none indexes a fixed array or becomes a guest address). A ghost's hand record must be a
  melee or bow class record (`holdableRecord`): a hostile peer cannot make every client spawn creatures, dragons or chests
  in its hand. Remote clip ids are allow-listed: a Rynn ghost plays only Rynn's own clips (the generated clip table,
  `isRynnClip`, in the disc's 0x2 or the level's SYSTEM database), a dragon ghost only a record below 0x1000 of Arokh's
  database (the high half is always the local one); any other id leaves the channel as it was. Remote clip times are
  clamped to 0..10,000. Co-op: creature deaths and the chest spew count only from the authority, and the chest gold
  budget is clamped to 0..5,000 and its carry to 0..65,535. Level names from the server must be disc levels, mod levels
  or local maps; preview file names keep only `[A-Za-z0-9_-]`. The preview cache and the effect spawn queue are bounded.
* Match control (v18). `MatchConfigData` allowed characters (at most 32) and campaign (at most 32 bytes, no control
  characters); `Hello::mods` (at most 32 ids, 1..64 bytes each, no control characters; the count is checked before
  anything is read); `SaveChunk` (total 1..4 MiB, slice 1..1,024 bytes, offset + slice checked in 64 bits against the
  total before the slice is allocated, level and label capped and without control characters). Only an accepted peer
  that is the co-op world owner in a co-op Playing phase may upload; a new upload costs a token (burst 3, one per 20 s);
  a slice out of order, past the total or malformed drops the peer; the reliable backlog limits above still apply. The
  server stores the bytes and sends them back; it never parses a save. `SaveStore` makes every file name itself (date
  and level code) or takes an admin's name of `[A-Za-z0-9 _-]` (1..48), canonicalises the path and refuses anything
  outside the saves folder, symbolic links and Windows reparse points, writes `<name>.part` then renames, creates folders
  0700 and files 0600 (`O_EXCL | O_NOFOLLOW`) on Linux, keeps at most `saves-max` uploads per campaign (only names it made
  itself are pruned: a world owner uploading as often as its budget allows never deletes a save the admin renamed or
  imported, or the one the next match starts from) and reads at most 4 MiB
  plus a 4 KiB header. `saves import` reads only a file the admin named and checks its header and campaign. The mods
  folder scan reads only a pack's manifest (at most 64 KiB) through the zip central directory, never extracts, never
  follows a path from inside a zip, skips links and caps the count at 256 and every manifest field's length; a zip that
  names a member twice lists only the one that is read, and a `mod.json` nests at most 32 deep (a file of brackets
  overflowed the stack before). A selected map pack can define at most
  256 arenas and 256 modes, with descriptions of at most 1,024 bytes and 100 reported problems (a server lists every
  mode that fits every arena, so a small file of tiny sections used up its memory before). Log lines lose control
  characters, so a pack's names cannot send terminal sequences. On Linux `save` creates `server.ini` readable by its
  owner only and keeps the mode of an existing file. The command file is refused above 64 KiB. Nothing
  received from the network runs a console command; console commands come only from the console, the window and the
  local command file.
* A co-op save from the server (game side, `hle/SaveBundle.h`, `drakan_coop_saves.cpp`). It is untrusted data and
  nothing in it is ever run: it is written into one slot folder of the server card and read by the original game's
  load code. Before a byte reaches the disk: the bundle (magic, 1..64 files, every length inside the blob, nothing after
  the last file, at most 4 MiB); every name is one a save slot holds, `<level>.rsg` (exactly one), `<level>.rlt`,
  their `.mods` records or `icon.sys`, where `<level>` is a level title this game knows (disc levels and the mod layer's
  levels; the game's cut of a long title is accepted), with no path separators, drive colons, `..`, wildcards, quotes,
  control or non-ASCII characters, no leading dot or space, no Windows device name, each name once (case ignored), a
  record only beside its save or level state; contents: `icon.sys` exactly 964 bytes starting `PS2D`, a record at most
  4 KiB of printable text, a save or level state an SRSC container of the shape the game writes (`SRSC`, version
  0x101, header pad 0, the index inside the file, 1..4,096 entries, each of the 12 entry types genuine saves hold, its
  data after the header and before the index, entries not overlapping, one 0x21, 0x22 and 0x24 table each, a 0x23
  screenshot only in a save, every entry a zlib stream that inflates to at most 256 KiB and all of a file's to at most
  8 MiB), at most 1 MiB each. These ranges were checked against 259 saves the game wrote (`save_bundle_test` with
  `DRAKAN_SAVE_BUNDLE_SAMPLES`). The write itself only goes to `<server card>/<saveId>Slot1/<name>`, after checking
  that the joined path stays in that folder; the folder's old files are deleted only when it holds nothing but files.
  Residual risk: the records inside the entries (object states, inventories, counts) are read by the original PS2 code,
  which trusts them; a crafted record can still crash or confuse that code. In this port guest code can only read and
  write the emulated 32 MB of PS2 memory (every guest address is masked into it or handled as a device) and only run
  recompiled game functions, so such a record can corrupt the game session but not run code of its own. The memory
  card layer drops path parts with a colon, so a corrupted game cannot name a host drive (`C:`) through a card path;
  `..` was already held at the card root.
* Dedicated server process. Untrusted text reaches the console only as `%s` arguments; the password is never printed
  (the settings error for a bad password leaves the value out). `max-hit-range` must be a finite number. The systemd unit
  runs as an unprivileged user with a read-only system, no new privileges and a private /tmp; the journal note lists
  further sandboxing directives worth adding.

**Not protected (known limits).**

* No encryption and no message authentication: passwords, chat and positions cross the network in plain text, and an
  attacker who sees the traffic (same Wi-Fi, a router on the path) can read it, inject packets or disconnect players.
  An off-path attacker who knows a player's address and port can also inject datagrams that look like that player's
  (sequence numbers start at 1). Use the server password only against strangers, never a password used elsewhere; for
  play over the internet with people you do not trust, use a VPN (WireGuard, Tailscale, ZeroTier) between the players.
* A player's client is trusted with its own world: positions are checked for speed only, hit claims within the limits
  above are believed, and a co-op peer can send any object event the relay rules allow. Co-op is for friends.
* A dragon ghost's clip record is bounded (below 0x1000, the highest in use is about 0x900) rather than checked against
  the count of the SYSTEM.ADB the level loaded (where the engine keeps that count was not found).
* `LevelChange` in deathmatch is accepted from the lowest player id (a listen server's host); on a dedicated server
  that is any player.
* Duplicate player names are allowed (the console's `kick <name>` takes the last match).

### Hardening and fuzzing

**Build mitigations** (`cmake/CompilerOptions.cmake`, `drakan_harden()`; the standalone server build applies them to
everything it links). `python scripts/buildtool/check_hardening.py [--require server] <exe>` reads them back from a PE
or ELF file; `package_server.py` refuses to pack a server without them. Measured 2026-12-16:

| Binary | Mitigations |
| --- | --- |
| `DrakanServer.exe`, `DrakanServerConsole.exe` (MSVC 14.29) | /GS cookie, /sdl, Control Flow Guard (instrumented), ASLR with high entropy, DEP, CET shadow stack compatible |
| `DrakanServer` (Linux, GCC 11, Ubuntu 22.04) | PIE, full RELRO (BIND_NOW), stack not executable, stack protector, fortified libc calls, stack clash protection, CET (IBT + SHSTK) |
| `drakan.exe` (the game) | /GS cookie, ASLR with high entropy, DEP (the linker's defaults); no Control Flow Guard and no CET flag |

The game gets no Control Flow Guard: it checks every indirect call, and the recompiled code dispatches guest functions
through function pointers on its hottest path; CET shadow stacks were left off as well until the guest thread switching
has been checked under them. The network code inside the game (`drakan_net`) is compiled with /sdl and /guard:cf all the
same.

**Fuzzing.** `net_fuzz_test` (ctest runs it for 2 s) feeds random, mutated and spliced input to every protocol decoder,
a MatchServer in four game types (a hostile co-op world owner and host included), a MatchClient behind a hostile server,
raw datagrams at a listening UdpTransport, mod pack zips (central directory, inflate, `mod.toml` / `mod.json`, the mods
folder scan), server.ini, map and mode texts and `.dsave` files, and checks that the honest party still works.
`net_fuzz_test --seconds 600 --seed 7 [--target decoders|server|client|udp|zip|text|saves]` runs longer. The runs that
count use sanitizers; in WSL:

```sh
cmake -S runtime/net -B ~/drakan-fuzz-asan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined" -DDRAKAN_COMPILER_WARNINGS=OFF
cmake --build ~/drakan-fuzz-asan -j 16
cd ~/drakan-fuzz-asan && setarch -R ctest -j 8 && setarch -R ./net_fuzz_test --seconds 600 --seed 20261216
```

`setarch -R` turns address randomisation off for the run: Ubuntu 22.04's clang 14 AddressSanitizer crashes at random
on start-up under the WSL 6.x kernel's larger mmap randomisation (an empty segfault, not a finding).

## Tests

`ctest --preset runtime-tests -R net_`. `net_custom_rules_test` (2026-11-02): the new mode keys and their errors, the goal / summary texts, `Score` with lives on the wire, lives and last one standing (three players, an eliminated player can neither hurt nor be hurt, the survivor wins with fewer points, the rematch gives the lives back), a late joiner (plays when the host was alone, watches after that), a leaver ending it, the team version with a team kill score, spawn protection, pickups never back / on the mode's clock, allowed weapons. `net_results_modes_test`: the results buttons (host only, other phases ignored, back to
the lobby, rematch, next map with wrap-around and mode filter, co-op, `byHost` only for the host's choices, the timer
unchanged), custom scoring and the points limit, three-team and friendly-fire matches, capture (own flag, wrong base, score,
drop on death), hold (contested, repeat), `modeFitsArena`, and the wire forms (`ResultsAction`, `Score`, `modeId`, team 3). `net_coop_test` covers the v6 relay rules (authority, routing classes, targets, range
checks, no PvP / limits in Coop), the authority's lifecycle (late joiner, leaving, empty match, mode switch in the lobby), host migration (the oldest remaining player
takes over, also over 40 ms / 15 percent loss with the old owner leaving, its disconnect possibly lost so the timeout covers it: the announcement arrives once, events and claims
continue exactly once and in order, a late joiner after the migration, a chain of three migrations with a recycled player id),
LevelChange (Coop and deathmatch leaders, guests refused, bad coordinates), a v5 peer rejected with `VersionMismatch`, and a
co-op session over 40 ms latency with 15 percent unreliable loss (reliable events exactly once and in order, creature slices
arriving in part); the encode / decode round trips of the new messages are in `net_protocol_test`. In game:
`scripts/harness/coop_two_instances.py` (all scenarios) and `netplay_two_instances.py` (level follow), see the 2026-10-31
journal `coop-net.md`. Everything is deterministic except the UDP smoke test, which uses localhost
sockets with wall-clock time.

### Session departure and title return

A confirmed manual Quit to Title ends the network session, including a listen server. Native confirmation cancellation
keeps it alive. Automated returns from match results preserve the lobby for the next match. Loss of an established
connection requests the native title return and retains the error until the multiplayer menu acknowledges it with Leave;
the title resumes that failed lobby to complete Leave, retaining the reason in offline state until the next Host/Join.
Initial connection rejection/timeout stays in the joining menu. Legacy connections do not reconnect after an established
session is lost. Dedicated-server lobby leadership transfers on player departure without disconnecting other clients.
Graceful listen-server teardown sends the UDP disconnect; abrupt loss falls back to the existing 10-second timeout.
See [the host-departure investigation](../journal/2026-11-05/issue-1-host-disconnect.md) and the `netplay_policy`,
`net_match`, and `net_udp_smoke` regressions.

Title notice: when an established session ends on a joined client, `State::endNotice` carries "The host ended the match"
(the server was heard less than 4 s before the Disconnected event, so it left on purpose) or "Connection to the server
lost" (silent for 4 s or more, i.e. the 10 s timeout; `policy::disconnectNotice`, `MatchClient::lastRxMs`). It survives the
teardown like the failure reason, and the title screen shows it as a line on the main page's note plate
(`TitleState::connectionNote`) for 12 s, or until the Multiplayer page opens (the Join Game screen keeps its own
message). Covered by `netplay_policy`, `net_udp_smoke` and `gameui_saveload_test`.

The end of a session (`runSession` teardown in `drakan_netplay.cpp`) puts everything the match latched back to
singleplayer: the arena world mode goes off (`drakan_arena::setSession(false)`: no more save veto, campaign stripping or
arena `.LVL` filter), the arena / PvP local player ids go to 0, queued hit claims and level changes are dropped, and the
New Game level redirect, the direct-launch flag and the pending launch are cleared. Inside the session the arena mode only
follows the match phase (`policy::arenaWorldWanted`), so without this a Quit to Title left it on and a later Continue
crashed and New Game loaded the arena version of Surdana. See
[the MP to SP reset note](../journal/2026-11-07/mp-to-sp-reset.md).

### Issue 1 re-verification (2026-11-06)

All seven multiplayer items of issue 1 were re-run on the deployed build with two real instances and none reproduced,
including City of the Damned pickups at the authored Blade and Mana sites. `scripts/harness/mp_host_leave.py` is the
repeatable host-departure check (host Quit to Title, guest loss message and title return, guest re-hosts). See
[the re-verification note](../journal/2026-11-06/issue-1-mp-reverification.md).

