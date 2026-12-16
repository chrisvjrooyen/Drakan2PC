# Real play: co-op Arokh breath on a creature, brightness and contrast in a cave

Two features that had only been tested by unit tests and single-instance runs were tried in real play: protocol v16
Arokh breath replication against a creature (two game instances in a co-op match), and the PC Settings brightness and
contrast sliders in a dark cave with the user's real `drakan.ini`. All runs used private play folders
(`build/breathcheck-*`, `build/cavecheck-play`), ports 27870-27889 and the `build/final-game` build.

## 1. Arokh breath on a creature (co-op)

Harness: `scripts/harness/coop_dragon.py` (two instances, New Game in `Level 4A - Ravenshold`, both mounted on Arokh).
A is the host (world owner), B the guest. A test aid in `drakan_coop.cpp` (`DRAKAN_COOP_TEST_SUMMON*`, host only) moves a
real level creature in front of a chosen dragon and holds it there until it dies; damage is the engine's own (no god
mode, no damage scale).

Host breathes (run `bc10`):

```
python scripts/harness/coop_dragon.py --name bc10 --folder breathcheck --port 27870 --hover-a --breath-a 2 \
  --side-b=-3500 --summon 808f8,1 --summon-at-s 8 --summon-dist=-2500 --summon-lift=-300 --shot-ms 500 --timeout 100
```

- A: `creature 00997740 hit (hp 40 -> 37)` at 36.6 s, `let go (hp -1, dead)` at 38.2 s.
- B: `creature 00b47110 (key 6ff5d0dc) died on the host` (B's clock runs about 4.8 s behind A's), and B shows A's
  flame stream (`remote breath 2 at dragon ghost 2`).
- Both instances exited cleanly. Result: pass.

Guest breathes (run `bc15`):

```
python scripts/harness/coop_dragon.py --name bc15 --folder breathcheck --port 27870 --hover-a --breath-b 2 \
  --side-a=-3500 --summon 808f8,1 --summon-to ghost --summon-at-s 8 --summon-dist=-2500 --summon-lift=-300 \
  --shot-ms 500 --timeout 100
```

- A (host) holds the creature in front of B's dragon: `hit (hp 40 -> 37)` at 43.6 s, `dead` at 45.1 s, deaths sent 1.
- B: `died on the host` at 40.2 s, deaths recv 1. Both exited cleanly. Result: pass, with a caveat.
- Caveat (open): B sent 0 claims and A applied 0. The host logged `remote breath copy ... hit 00e89180: dropped` for
  the copy's own messages, yet the creature still burned to death in A's world. Breath damage on a creature does not use
  the damage message (0x10db): with `DRAKAN_COOP_PROBE` on, no `damage msg` line is logged in either run. The kill comes
  from the burn, and the burn effect that the host's copy leaves on the creature is not marked remote-made, so it
  counts. `docs/reference/netcode.md` says a copy never hurts anything and a guest hit becomes a claim. In play, the
  guest's flame (alternate attack) does its damage through the host's copy instead. The guest's fireball (button 1) was
  not tried; if its direct hit claims while the copy's burn also lands, a creature could take that damage twice.

Evidence (`build/review/breath-creature/`, 0.5 s per frame, labelled with each instance's log time):

- `host-breath_A-world-owner-view.png`: A's own view. The pink creature is in front of A's dragon (left of centre,
  a_s09/a_s10), the flame hits it (a_s11 to a_s14), and it burns and falls (a_s15, a small flame by the body at a_s16).
- `host-breath_B-partner-view.png`: B's view of the same run: A's flame stream from A's dragon (right) in every
  breath window.
- `guest-breath_B-breather-view.png`: B breathes. The creature is in front of B's dragon (b_s10, pink, left), burns
  and falls through the frame (b_s15).
- `guest-breath_A-world-owner-view.png`: A's view: the copy of B's flame from B's dragon (right) at a_s20 to a_s24.
  The creature is small and mostly hidden behind B's dragon in A's view.
- `camera-bug_cam2_A-holds-W.png`: the camera bug below (A holds W; A's own dragon flies off and the camera stays).

In both games the dragon the camera sits behind is the partner's, not the player's own (see bug 3); in the strips the
breathing player's own dragon is the one to the side.

## 2. Brightness and contrast in a cave

Harness: `scripts/harness/cave_brightness.py` (Level 3B - Crystal Mine, the user's `dist/DrakanPC/drakan.ini` copied
into `build/cavecheck-play` with only `brightness`, `contrast` and `game = d2` changed; private memory card). `ini`
mode restarts per variant; `live` mode changes the setting with the `setting` script command between pictures of
the same view. It also takes the pause menu and the PC Settings page, and writes `build/cavecheck-play/report.txt`.

First run (old shader, kept in `build/review/cave-brightness/before-fix/`): brightness behaved, contrast did not.
Game-area mean luma 35.5 at default; contrast 1.5 gave 4.3 with 67% of the game area pure black (crushed); contrast
0.5 gave 79.0 with black lifted to gray fog. The old present shader was a straight line about mid-gray
(`rgb*b*c + 0.5*(1-c)`).

Fix: contrast is now an S-curve that keeps 0 and 1 fixed (`runtime/gs/src/gs_shaders.h`, `gs_shaders_wgsl.h`;
described in `docs/reference/graphics.md`).

After the fix (live mode; mean luma, % pure black, % pure white in the game area):

| brightness / contrast | game | black | HUD right mean, % white |
| --- | --- | --- | --- |
| 1.0 / 1.0 | 35.5 | 0 | 76.7, 0 |
| 0.5 / 1.0 | 17.7 | 0 | 38.3, 0 |
| 1.5 / 1.0 | 53.3 | 0 | 112.3, about 4 |
| 1.0 / 0.5 | 66.5 | 0 | 96.2, 0 |
| 1.0 / 1.5 | 19.5 | 0 | 64.3, 0 |
| 1.5 / 1.5 | 35.8 | 0 | 105.5, 3.9 |
| 0.5 / 0.5 | 47.0 | 0 | 67.4, 0 |

The pause menu and the PC Settings page do not change with either slider (difference 0.1 luma): menus are drawn after
the adjustment. The HUD orbs are part of the game picture and follow the sliders; at brightness 1.5 about 2 to 4% of
the orb pixels clip to white (their own highlights). Result: pass after the fix.

Evidence (`build/review/cave-brightness/`): `live_brightness.png`, `live_contrast.png`, `live_extremes.png`,
`live_pause_extremes.png`, the `ini_*` composites (one restart per variant: `_world`, `_pause`, `_settings`), and
`before-fix/` with the old-shader set and its report.

The brightness check in an earlier journal entry (`br_b10`, `br_b15`) measured the "Choose your game" overlay, not the
level: with `[general] game = ask` in the ini the chooser stays over a `DRAKAN_START_LEVEL` level. Both harnesses now
set `DRAKAN_GAME=d2` (or `game = d2`).

## Bugs found

1. Fixed (harness): `coop_dragon.py` recipes were not sorted by time, so screenshots fired in a burst after the breath
   events; the chooser overlay covered every picture. Recipes are now time-sorted lists, `DRAKAN_GAME=d2` is set.
2. Fixed: a mounted co-op guest hurt by a host creature ran Rynn's damage method (dispatcher 0x100500, method
   0x314ab0) on Arokh's data. The guest then hit a null vtable call at 0x10aa6c (skipped by the recovery) and a second
   missing target ended it (`[fatal] main thread unwound to pc 0`, run `bc5`). On the dragon the guest now just sets
   the player HP (`client: took %d damage from a host enemy on the dragon`). Not seen again in play: four later runs
   (`bc16` to `bc20`) placed 808f8 and 80e77 creatures by B's dragon with `DRAKAN_COOP_TEST_FORCE_GHOST`, but none hurt
   the ghost. A likely cause is the new rule that leaves a remote ghost within 64 units of the local player out of
   collision (both dragons start on one spot); with B moved aside the creatures still did not attack.
3. Fixed 2026-12-17 (was open; see the end of this note): with both players mounted, each player's camera followed the partner's dragon ghost (runs `cam2` to `cam4`:
   A holds W and its own dragon flies out of view while the camera stays on B's ghost; B's camera follows A over the
   town). The follow camera reads its target id at camera data +0x25a (`FUN_0041f848`). Writing the local id back
   when it pointed at a ghost (logged as working on A) did not change the picture, so that attempt was removed. Needs
   its own investigation.
4. Fixed: after the first missing-target report the runtime printed nothing for later ones, hiding the call that
   actually ended a run. `reportMissingFunction` now prints up to 16 one-line `(again)` reports.
5. Fixed: the null-call recovery for `0x10a340` (the release of +0x44/+0x48/+0x4c) skipped only the first release. In a
   co-op Ravenshold load (`bc12`, host) a skipped 0x10a45c was followed by the same null call at 0x10a480 and the host
   stopped. 0x10a480 and 0x10a4a4 are skipped the same way now (policy test updated).
6. Fixed: contrast crushed a dark cave (1.5) and lifted black to gray (0.5); see section 2.
7. Test aid only: a creature released by the summon aid snaps back to its home spot.
8. Open (design versus play): guest flame damage comes from the host's copy, not a claim (section 1 caveat).

## Left unverified

- The mounted-guest damage fix in play (bug 2): no creature hurt a mounted guest after the fix.
- The older 0x10aa6c stops at join in `breath3/b` and `eng8/a` had no damage dispatcher in their trace; whether
  bug 5's fix covers them is not known.
- PvP `hurtLocal` (`drakan_pvp.cpp`) posts the same player damage method and may have the same mounted problem.
- Guest fireball (button 1) on a creature, and whether it double-counts with the host copy's burn.
- `netcode.md` still says no breath hit a creature in two-instance runs; that file had another session's uncommitted
  edits, so it was not touched here.

## Follow-up 2026-12-17: the mounted camera bug (3)

Cause: an Arokh body's init in camera mode 7 (the spawn recipe for a dragon ghost) does not just return. It calls the
dragon controller's `+0xf4` (`0x456de0`), which makes that dragon the controlled actor (`ctx+0x4b0`; the spawn already
put that back) and attaches the camera to it with `0x44d6c8`, which rewrites the camera actor's attach list (`+0x90`
array of registry refs, `+0x98` count). The list held the partner's dragon ghost (ref 4340), so the flight camera
followed the ghost: A's camera stayed behind B's hovering dragon while A flew 37,000 units away, and B's camera followed
A's ghost. The rider body ghost's spawn rewrote the list the same way. The follow target at camera data `+0x25a` also
named the ghost but is not what the flight camera follows: putting the controlled actor back there changed nothing.

Fix (`drakan_ghost` `spawnStage1` / `spawnStage2`): the camera's attach list is saved before every spawn and restored
after it, with a log line "the spawn attached the camera to itself (first ref N): restored". Run `cam20`: A's camera
follows A's own dragon to the town, B's stays behind B's hovering dragon while A's ghost flies off. Pictures:
`build/review/dragon-camera/` (before and after). `coop_dragon.py` checks for the restore line in both games.

## Follow-up 2026-12-17: the rest of "Left unverified"

- Guest fireball on a creature (run `bc22`, `--breath-b 1 --summon-lift=600`: the creature at the mouth's height; at
  -300 the fireball passed over it, run `bc21`): one fireball, the host's copy hit it for 20 (40 -> 20), no claim
  sent, and the burn took it to 9 in 25 s. The host's own fireball (run `bc23`): 40 -> 20, then dead from the burn in
  0.7 s. So the guest's fireball is not counted twice: its direct hit lands once through the copy, and its burn is
  weaker, because the copy's burn messages (0x10d7) are dropped.
- Mounted guest damage (test aid `DRAKAN_COOP_TEST_HURT=30,3000` on B, mounted in Ravenshold, run `hurt1`): the fixed
  path logs "took 30 damage ... on the dragon" at hp 100, 70, 40, and the lethal hit at hp 10 starts the co-op death
  while mounted; both games exit cleanly (`build/review/mounted-damage/`, the health orb empties). The old path
  (`...,old`, run `hurt2`, Rynn's damage method on Arokh's data) did not crash in this run either, so the 0x10aa6c
  stop seen in runs bc16 to bc20 is not shown to come from that call; the fix stays (that method has no business on
  Arokh's data) and the cause of those stops is still open.
- PvP `hurtLocal`: already guarded. The hit event calls it only when the controlled actor is not the dragon
  (`!controlledIsDragon`) and sets the HP block separately, so a mounted PvP player never runs Rynn's damage method.

