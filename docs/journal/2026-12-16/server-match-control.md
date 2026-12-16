# Dedicated server: match control, protocol v18

Request: a headless server that starts matches with nobody in them, match settings and the password changed during a
match, map pictures in the window, and control over which maps, characters and mod packs are allowed; later also co-op
campaign packs and co-op saves kept by the server, Browse buttons for file settings, and a strict security bar (nothing
from the network, a save or a pack is ever run or interpreted).

Reference: docs/reference/netcode.md "Dedicated server", "Match control (protocol v18)" and "Security";
runtime/net/server/README.txt for the admin view.

## What changed

* Protocol v18 (v17 and v18 cannot connect to each other, as with every bump): `MatchConfigData` gains
  `allowedCharacters` (at most 32 ids) and `campaign`; `Hello` gains `mods` (at most 32 pack ids); `RejectReason`
  `MissingMods` (7); `MsgType::SaveChunk` (33) carries a save in 1 KiB slices (total at most 4 MiB).
* `MatchServer`: `startMatchEvenEmpty()`, `keepRunning`, `applyLive()` (settings a running match takes),
  allowed characters enforced on `Character` and `PlayerState`, required mod packs checked at the Hello, save uploads
  from the co-op world owner (token bucket, strict order) and `setLaunchSave()` (the next co-op match loads the save's
  level and sends the save to the world owner).
* `ServerHost`: settings are split into now / next match / restart; new commands `rotation`, `characters`, `mods`,
  `campaigns`, `saves`; `ModFolder` (manifest-only scan of the mods folder) and `SaveStore` (the .dsave files).
* The window: map pictures (13 tracked PNGs as resources of DrakanServer.exe, decoded with WIC), drawn cards for
  campaign levels, tabs Maps / Co-op / Mods, Browse buttons (Windows file and folder pickers on their own thread), Save as
  / Load from. `DRAKAN_SERVER_WINDOW_SELFTEST` gained `shot=<sec>@<file>`: the window writes its own back buffer, because
  `PrintWindow` captured only white while the screen was off (the old release exe too, so not a regression).
* Game: the co-op lobby lists only allowed characters, the Hello carries the loaded pack ids, a server's campaign
  switches the game card before the New Game. The character roster reads its ids from `net/CoopCharacters.h`, the one
  list the server uses too (`scripts/tests/test_coop_characters.py` keeps the roster generator in step).

## Decisions

* Live settings rebuild the whole config but copy only the live fields into the running match, so a mode change typed
  during a match cannot leak its default limits into it (`applyLiveSettings` keeps the next-match keys at their applied
  values). `max-players` never drops below the players connected; a frag limit lowered below the leader ends the match.
* The password is never printed: `set password` answers "password set" / "password cleared"; `commandForLog()` hides
  the value in the window echo and command-file log lines.
* A disallowed character is replaced by Rynn for everybody (the relayed `PlayerState` too), and the player is told once
  in a private system line, so a modified client cannot show another character to the others.
* Mod packs are named by id (manifest `id`, else the file name), compared without case. A campaign pack's id is added to
  the required list while that campaign is chosen.
* Saves are opaque. The server keeps a short text header beside the bytes (campaign, level, label, date, players, size)
  and never parses the bytes. Names come from the server (date and level code) or are typed by the admin and limited to
  `[A-Za-z0-9 _-]`.
* Pictures only in DrakanServer.exe (about 16 MB of PNGs); DrakanServerConsole.exe stays small and its `--window` draws
  the cards without pictures.

## Checks (2026-12-16)

* `ctest` in build/net-gui: 58 of 58 (data-dependent tests skip). New: `net_server_control_test` (empty match,
  keep-running, live settings incl. password, allowed characters, launch save), more in `net_protocol_test`,
  `net_security_test` (fuzzed v18 decoders, upload limits, required mods) and `net_server_host_test` (the new commands
  against a mods folder and a saves folder, path escapes refused).
* `scripts/harness/dedicated_server_check.py --port 27760`: 9 of 9.
* `scripts/harness/server_match_control_check.py --port 27770`: 20 of 20 (headless empty start, late join, password
  during a match, required pack, frag limit live, characters, save upload and launch).
* Game incremental build, `coop_dragon.py --name mc1` and `arena_two_instances.py --map "Surdana Meadow"`: all PASS.
* Screenshots: build/server-gui/mc-match.png, mc-match-coop.png, mc-rotation.png, mc-coop.png, mc-mods.png,
  mc-browse.png.

## Not done yet

* The game does not upload its co-op saves to a server, and does not load a save the server sends: a launched save
  starts the match at the save's level only. What remains: on the world owner, after the native memory card write of a
  co-op save, read the slot's files (bounded) and `MatchClient::uploadSave()` them; on a co-op start with a received
  save, write it into a scratch memory card slot and start through the native Load Game path instead of New Game, then
  let the other players follow as late joiners. Both need care with the save guard (`drakan_save_guard.cpp`) and the
  memory card folder of the chosen campaign.
* The lobby's character filter and the campaign switch were built and the smoke tests pass, but neither was watched in
  a game joined to a dedicated server with those settings.
