# Dedicated server for co-op and deathmatch, its own release download (2026-12-16)

Goal: players can run a dedicated server for both the co-op campaign and PvP, join it from the game, and download it as
a release asset of its own. Reference: `docs/reference/netcode.md` "Dedicated server"; player guide:
`docs/guides/multiplayer.md` "Run a dedicated server".

## What already worked

* `drakan_server` (runtime/net) ran `MatchServer` over UDP with no game: `--mode dm|tdm|coop`, `--level`, password,
  max players, custom modes, map rotation and vote, stdin console (`status`, `kick`, `start`, `end`, `quit`).
* Co-op authority on a dedicated server: the first joiner owns the creature world, migration to the longest-connected
  player when the owner leaves (`net_coop_test` `authorityLifecycle`, `migrationWithLoss`), the exit route for late
  joiners is kept by the server (`coopRoute_`).
* Joining from the game: Join Game lists LAN servers on 47800..47809 (the server answers `Query` through
  `UdpTransport::setQueryResponder`) and Add Server takes `address:port`; the client follows the server's mode and level.
  Nothing in the join path is listen-server specific.

## Gaps found

1. **No level by default.** Without `--level` the server advertised an empty level and every client refused it
   (`requestLaunch` -> "Level files mismatch: '' is not installed"). Co-op needed the exact engine name
   (`Level 1A - Surdana`) with nothing checking it.
2. **No way to start from the lobby.** Only a listen host sees **Start Match** (`gameui` `LobbyStart` when `hosting`).
   On a dedicated server the match started only through `--auto-start N` or the console `start`; the guests' **Ready**
   did nothing. A single co-op player with the default `--auto-start 2` could never start.
3. **No settings file.** Every setting was a command line option.
4. **No log file, no bind address.**
5. **Shutdown left players hanging.** `quit` / Ctrl+C just returned from `main`; clients noticed only after the 10 s
   transport timeout. Closing the console window was not handled.
6. **Not shipped.** The release had the Setup, the builder zip and the editors, no server.

Password and max players already existed (protocol v5), so the wire protocol did not change.

## Changes

* `net/ServerConfig.h` / `src/ServerConfig.cpp`: the option parsing moved out of `server/main.cpp` into
  `applyServerSetting` (shared by the command line and the file), `applyServerConfigText` (server.ini) and
  `finalizeServerConfig` (catalogs, game mode, level). Co-op resolves campaign levels by full name, code or place
  (`net/CampaignLevels.h`, the game's `kDiscLevels` list) and defaults to Level 1A; it refuses arena maps and custom
  deathmatch modes. Deathmatch with no level takes the first catalog map that fits.
* `ServerOptions::startWhenAllReady` (dedicated default on, listen server off): every connected player Ready starts
  the match countdown, a Ready taken back cancels it.
* `MatchServer::announce` (public now) and `disconnectAll()`; the server says it is shutting down, then disconnects every
  peer. Ctrl+C, Ctrl+Break, SIGTERM and the console close event all go through it.
* `UdpTransport::setBindAddress`, `--bind`, `--log`, `--mods`, `--lobby-countdown`, `--ready-start`, `--config`,
  `--no-config`; console `say`.
* `runtime/net/server/server.ini` (commented defaults, co-op) and `README.txt`.
* `scripts/buildtool/package_server.py`: builds `drakan_server` from `runtime/net` alone with the static MSVC runtime and
  writes `DrakanServer-win64.zip` (`DrakanServer.exe`, `server.ini`, `README.txt`, `LICENSE.txt`). `release.yml` builds
  and uploads it; it passes through the Defender gate and `SHA256SUMS.txt`, and `release-scan.yml` picks it up as a zip.

## Verification

* `net_server_config_test` (new), `net_lobby_test` (`readyStart`, `shutdownDisconnects`), all 13 `net_*` ctest tests
  pass (standalone `runtime/net` tree, VS 2019).
* `scripts/harness/dedicated_server_check.py` against the new build: all checks ok.
* Manual: the unzipped `DrakanServer.exe` reads its `server.ini`, starts a co-op lobby on Level 1A; a `drakan_netbot`
  with `--ready` alone started the match (world owner 1); `say` reached the bot; `quit` sent the shutdown line and the
  bot saw `disconnected` at once. The exe imports no VC++ runtime DLL.
* Not run: the release workflow itself (only the same script locally) and a real game client against the server (the
  game build tree was in use by another session). No game file changed, so no game rebuild is needed.

## Linux server (same day, later)

* `package_server.py` builds the Linux server too: libstdc++ and libgcc linked statically and stripped, so `ldd` shows
  only libc and libm and the newest symbol is GLIBC_2.35 (built in WSL Ubuntu 22.04, gcc 11.4). The zip stores
  `DrakanServer` with mode 755 (checked: `unzip` keeps it executable) and adds `drakan-server.service`.
* Windows clients on the Linux server: `dedicated_server_check.py --wsl-server /tmp/dsrv/DrakanServer/DrakanServer`
  (new option: the server runs through `wsl.exe`, the Windows `drakan_netbot`s connect to the WSL address). The first
  run failed only the console kick: the check writes `kick Bravo` with CR LF and the Linux server kept the CR in the
  name. The console now trims a trailing CR and blanks; then all 9 checks were ok, on Linux and on Windows.
* Release: job `server-linux` (ubuntu-22.04) after the release is published, uploading the zip and
  `SERVER-LINUX-SHA256SUMS.txt`; the scan job waits for it. The Linux CI job packages it on every push.
* Not run: the release workflow itself, and a real game (not a bot) joining the Linux server.

