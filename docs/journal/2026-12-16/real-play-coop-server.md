# Real play: co-op on a dedicated server (lobby characters, saves after a level change, refused save, owner leaving)

Items from the "Not tried in real play" list of [the handoff](handoff-server-security.md), run with two real games
against a headless `drakan_server` by `scripts/harness/server_coop_play_check.py` (cases below). Evidence pictures:
`build/review/coop-server/` (local only).

| Case | Result | What was seen |
| --- | --- | --- |
| chars | 10/10 | `allowed-characters = Rynn,Monk`. Alpha joined with the Northmen Archer chosen: the server played it as Rynn and said so in chat ("That character is not allowed on this server: you play as Rynn"), the lobby showed Rynn; RIGHT on the Character row stepped Monk, Rynn, Monk and never offered another character; the player list followed ("Alpha as Monk"); in the match Bravo's party panel reads "Alpha (Monk)" and the ghost is the Monk. |
| levelchange | 18/18 | Alpha took Surdana's exit to the City of the Damned, Bravo followed ("level follow: arrived") and had control there. Alpha quick saved on the City's arrival lift: 5 files, 264 KB, with `Level 1A - Surdana.rlt` inside the kept `.dsave`; the server kept it as a City save; `saves launch` + `restart`: Alpha loaded it into the City (`fromSave=1`), Bravo started the City by New Game. |
| refused | 17/17 | The kept `.dsave` edited on the server's disk (the `.rsg` magic `SRSC` to `SRSX`, same size). Alpha refused it ("not a save container: Level 1A - Surdana.rsg"), wrote nothing to its card, started Surdana by New Game at the level start. |
| ownerleaves | 15/15 | Alpha's game killed the moment the server logged "sending the save to start from to player 1". About 10 s later the server dropped Alpha, made Bravo the world owner, Bravo kept playing from its New Game, the server kept answering console commands. |

## Bugs found and fixed (5ceecee7)

* The co-op HUD counted a 10 minute clock down and showed "First to 20": the server's default deathmatch limits, which
  the server never applies in co-op. The HUD now shows neither in co-op. (The opening scene that followed the New Game is
  the campaign's own and stays.)
* The chat line telling the world owner why a server save was refused faded unseen: it was said at the title, then the
  level load (about 9 s) and Surdana's opening scene (about 75 s) passed before the HUD was up. It is said again when the
  match HUD is first drawn (`drakan_netplay::sayHeldChat`), and the session end drops it. System chat lines now reach
  the log (`chat (system): ...`).
* A game joining at start-up (the menu's join from a boot shortcut) could send its Hello before the mod pack list was
  known, so campaign and required-mods servers refused it (found by the campaign check's agent; the list is published
  even when empty and the session waits for it).

* Two co-op players start on one spot and neither could move: each game's ghost of the other is a solid actor in the
  collision cells. Found by the campaign check (Ruined Village), fixed in 347d085a: a ghost on the local player passes
  through and is still drawn. The chars case stands Bravo on Alpha's start: 7,020 units walked in 3 s with the fix, 0
  with `DRAKAN_GHOST_SOLID=1` (pictures `chars_passable_ghost_drawn.png`).

## Harness notes

* Recipe times are offsets from the last `sync`, not delays between lines; a first draft that used delays fired every
  key of a segment in one frame.
* `DRAKAN_LEVELCHANGE_IN_CONTROL=1` (new): the probe's `@frames` count only frames the player controls. Without it the
  probe took Surdana's exit during the opening scene and the player arrived in the City without control, which a real
  player cannot do.
* `place` holds the player on the point for 240 frames (terrain streaming), so keys pressed right after it do nothing
  useful; the chars case shortens the hold with `DRAKAN_PLAYTEST_HOLD=10`. The City's arrival marker is a lift grate in a
  small tower room, so the City save is taken on the marker.

## Not covered

* The owner leaving mid-transfer does not hand the save to the new owner: the launch save is spent once every slice is
  queued, and the partner launched long before. The admin launches it again (netcode.md).
* The campaign switch, the "Missing mod packs" message, co-op breath on a creature and brightness in a cave are covered by
  their own notes of this date.
