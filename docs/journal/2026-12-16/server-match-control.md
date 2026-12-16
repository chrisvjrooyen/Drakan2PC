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

## Game side of server saves (later the same day)

The "not done yet" item above is done: the co-op world owner's game uploads its slot saves and loads a launched one.
Reference: docs/reference/netcode.md "Co-op saves on the server" and "Security".

* `runtime/hle` `SaveBundle.{h,cpp}`: the bundle of a slot's files (`DRKSAVE1`, count, name / size / bytes) and every
  check of a received one (names a slot holds, known level titles, SRSC shape, inflate caps). `save_bundle_test`: round
  trip and the refusals; with `DRAKAN_SAVE_BUNDLE_SAMPLES=dist/DrakanPC` it also passed all 259 saves on this machine's
  cards (disc game and Order of the Flame), so the ranges match what the game writes. Genuine saves have 12 entry types,
  at most about 900 entries, entries up to 22 KiB that inflate to at most about 50 KiB, and 8 of 78 files carry bytes
  after the index (an older, longer save overwritten in place), which stays allowed.
* `drakan_coop_saves.{h,cpp}`: the `AfterSaveWrite` hook notes a numbered slot folder; the network thread reads and
  packs it 1.5 s later and uploads it; a received save is checked on the network thread and written on the title
  thread into `<card>_coop.server/BESCES-50006Slot1` (`drakan_game::useServerCard`), then the title runs Continue on
  slot 1. Continue now refreshes the title's Load Game row from the card when it is disabled (the card changed under
  the title).
* `drakan_netplay`: the world owner waits up to 1.5 s at a co-op launch for the first slice of a save (60 s for the
  rest); a save outside its own match's launch is dropped. `takeLaunchRequest(level, loadSlot)`; outside a session the
  title goes back to the player's own card. `MatchClient::receivingSave()` is the one addition to runtime/net.
  Test aid `DRAKAN_NET_JOIN=<host:port>`: the menu's join (one try, the title launches the matches), for harnesses
  against a dedicated server.
* Memory card layer: a guest path part with a colon is dropped (it could have named a host drive through the card
  root); `..` was already held at the root.

Decisions: the load happens only at a match start from the title, never in the middle of a level (the native load
from a running level goes through the pause menu and its question box; a match start already returns everyone to the
title). The other players start the save's level from its start with a new character: their own state is not in the
world owner's save. Uploads go out whenever the world owner is joined to a server it does not host, also to a server
without `server-saves` (it drops them quietly; the game cannot tell).

Checks (2026-12-16):

* `scripts/harness/server_coop_save_check.py --name coopsave3`: 19 of 19. Server log: `kept the co-op save
  '2026-12-16 17-53-03 1A' (Level 1A - Surdana)`, `the save to start from reached player 1`. Alpha: `slot 33: 3 files,
  173545 bytes ... packed`, `the server's save ... passed every check`, `the server's save is in
  ...\mc0_coop.server\BESCES-50006Slot1`, `beforeSaveRestore ... path='BESCES-50006Slot1/Level 1A - Surdana.rsg'`,
  `afterSaveRestore ... ok=1`. Alpha's pose: start (447902, 171290, 344205), saved at (447127, 171936, 339999), after
  the load (447127, 171939, 339999). Bravo: `launch: New Game with level 'Level 1A - Surdana'`, plays after the relaunch.
* ctest in build/net-gui: 60 of 60 (data-dependent tests skip). `run_tests.py`: 702 OK. Game incremental build,
  `coop_dragon.py --name sv1 --timeout 90` and `arena_two_instances.py --map "Surdana Meadow" --name sv1-arena --fight 30`:
  all PASS.

Not verified in a game: a save with `.rlt` files (a slot after a level change; the harness save is in the first level,
so its bundle held the `.rsg`, its pack record and `icon.sys`); a campaign pack's server card (`mc0_ootf_coop.server`);
a refused save in a real game (only the unit test); a launch where the world owner leaves and the next player becomes
the world owner while the save is on its way.
