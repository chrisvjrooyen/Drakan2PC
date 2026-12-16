# Real play: co-op campaign packs and "Missing mod packs" on a dedicated server

Until now, the campaign switch (`MatchConfigData::campaign`) and the required mod packs check (`RejectReason::MissingMods`)
were covered only by unit tests and `drakan_netbot` runs (`server_match_control_check.py`). This note covers runs with
real `drakan.exe` games against a real headless `drakan_server.exe`.

Harness: `scripts/harness/server_campaign_check.py` (same style as `server_coop_save_check.py`). The server reads the play
folder's mods (`dist/DrakanPC/mods`, which holds the converted Order of the Flame pack `ootf-levels` with
`campaign = "ootf"`). Every game joins with `DRAKAN_NET_JOIN`, as the menu does, from a private folder
`build/campcheck-<a|b|c|d>`. Ports are 27850 (campaign server) and 27851 (disc server).

* (b) Server `--mode coop --campaign ootf`. Charlie runs with an empty `DRAKAN_MODS` folder.
* (a) Same server. Alpha and Bravo (Drakan 2 card chosen, pack installed) join, then `start`.
* (c) Server without a campaign. Delta (pack installed, Order of the Flame card chosen with `DRAKAN_GAME=d1`) joins,
  then `start`.

`--solo` runs (a) with Alpha alone, and `--env k:NAME=V` adds environment for one game.

## Results

| Item | Result | Evidence (build/review/campaign-mods/) |
| --- | --- | --- |
| (b) game without the pack is refused | pass: the game log shows `REJECTED by the server: reason 7, 'Missing mod packs: ootf-levels'`, the server logs `rejected join: Missing mod packs: ootf-levels`, and the title reopens on the Join Game page with the message in red at the top right | `b1-missing-mod-packs-join-page.png`, `b2-missing-mod-packs-still-shown.png` (6 s later) |
| (a) both games switch to the campaign | pass: `co-op campaign of the server: switching to game 0`, `switched to ootf`, card folder `mc0_ootf`, New Game opens `OotF 00 - Intro`, which hands over to `OotF 01 - Ruined Village` after about 40 s; each game logs the other's ghost in both levels | `a1-...-bravo-ghost-stacked.png`, `a2-...-after-walk-stuck.png` |
| (a) players walk in the campaign level | **fail**, see bug 3 | `a4-alpha-after-walk-key-stuck-on-ghost.png` (stuck), `a3-alpha-solo-walks-1576-units.png` (alone: walks) |
| (c) a game with the pack plays the disc campaign on a server without one | pass: `switching to game 1`, New Game `Level 1A - Surdana` (after `Level 0 - Intro`), walks 10,241 units | `c1-delta-disc-campaign-surdana.png` |

Last full run `campcheck5`: 38/40 checks passed. The two failures are "Alpha / Bravo walks under its own control (0
units)" (bug 3). Solo run `campcheck-solo`: 11/11, Alpha walks 1,576 units with S.

## Bugs

1. **Fixed (5ceecee7): a shortcut join sent no mod packs.** Seen in the first run: Alpha and Bravo had the pack loaded
   but were refused with "Missing mod packs: ootf-levels". The `DRAKAN_NET_*` shortcuts start the session at boot, and
   its Hello was built (`loadedModIds()`) before `configureMultiplayerContent` published the pack ids. Without packs, the
   ids were never published at all. Now the ids (an empty list when there is no pack) are always published, and
   `runSession` waits up to 30 s for them before the Hello and before a hosted server starts. A menu join was not
   affected, because the title comes long after the packs load.
2. **Fixed (5ceecee7): co-op HUD showed a deathmatch clock.** A co-op match on a server with the default limits showed
   "5:49 left   First to 20" at the top of the HUD. The server ignores both limits in co-op. The scoreboard now
   reports no frag or time limit in co-op (screenshots from the current build show no banner).
3. **Fixed in 347d085a (was open): co-op players start stacked and cannot move.** Rerun `campcheck-pass` after the
   fix: 23/23, Alpha walks 1,650 units and Bravo 6,677 with the partner's ghost logged as overlapping. Original finding: In the Ruined Village, both players are placed at the same
   point (Alpha 218998.48 / 170293.84, Bravo 218998.30 / 170294.33). Each game files the other's ghost in the collision
   cells (`drakan_ghost.cpp` `refileHandle`, which PvP blade sweeps need). After the opening scene, neither player moves:
   0 units with S, A or W in 4 of 4 tries (`campcheck3`, `campcheck5`). Only the idle animation changes. Alone, the same
   recipe walks 1,576 units (`campcheck-solo`). With Bravo absent after a crash (`campcheck4`), W moved 183 units
   into the hut wall. Not fixed here: possible fixes are spreading the co-op start positions or leaving the local player
   out of collisions with a ghost it overlaps. Both are in the co-op / ghost code that other work is changing now.

## Other observations (not fixed)

* The "Missing mod packs" message is correct but small: one red line in the top right corner of the Join Game page.
  The rest of the page (an empty server list, "No server selected") does not point at it.
* The title backdrop's legal lines ("(c)2002 Sony Computer Entertainment America...") show through below the Join Game
  page and run under the frame-rate overlay (b1, b2).
* `a3`: after the solo walk, the camera sits against a dark slab of geometry that covers the right half of the picture.
* `campcheck4`: Bravo's process exited at boot, while reading the packs, with `[main] fatal exception: bad allocation`
  (NPCS.ADB is rebuilt to 74 MB). At least seven other `drakan.exe` instances from other harnesses were running.
  This happened once in 6 runs and did not happen again.
* Control in the Ruined Village comes about 250 s after the level loads (the opening and the dying villager scenes, as
  in `docs/journal/2026-11-06/issue-5-village-scene-and-title-notes.md`). The recipe waits 45 s after `sync play 240`
  before it walks, so a two-player run takes about 6 minutes.
