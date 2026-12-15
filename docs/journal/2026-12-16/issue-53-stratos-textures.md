# Issue 53: Stratos sky panels garbled, islands vanishing

Report: v0.1.88, PAL, Stratos, flying out from the start. The far sky showed as flat fog tiles, some panels drawn as
coloured stripes (a texture slot holding another texture's data), and islands appeared and vanished while moving.
Player settings from the log: view distance x3 (far scenery off), model draw distance x4, LOD distance x8, ground
texture distance x4, `game_texture_cache_kb = auto`.

## Cause

The log's `[texbudget]` lines: Stratos ran on the engine's own budget (5,242,880 bytes; `auto` raised only converted
levels) and missed over 13,000 texture loads within a few minutes, with the cache full the whole time. Valley of the
Fallen in the same session also missed 50 to 320 loads per visit. The disc budget was sized for the PS2 distances; at
x3 to x8 far more textures are wanted at once. A load that does not fit may only recycle a buffer of the same size, so
sky panels and island textures were either not loaded (fog colour, island not drawn) or drawn from a recycled buffer
(stripes). This is the same failure Wartok Canyons showed at the native budget
(journal 2026-11-14 `texture-limits.md`, section 2).

## Fix

`drakan_texture_budget_policy.h` `budgetFor` takes `farther`: any of view distance, model draw distance, model LOD
distance or ground texture distance above 1. With `auto`, a disc level is then raised like a converted level: 16 MiB
when the game heap extends (`heap_extend`, default on), else 8 MiB. At the original distances disc levels keep the
native budget as before; `native` and numbers are unchanged. The distances are read live, so a change in the settings
overlay applies at the next texture load.

## Verified

* `texture_budget_policy` test (new cases for `farther`) passes; the runtime file compiles.
* Game run (full rebuild, `scripts/harness/play_run.py --level stratos`, the reporter's distances through
  `DRAKAN_VIEW_DISTANCE=3 DRAKAN_FAR_SCENERY=0 DRAKAN_DRAW_DISTANCE=4 DRAKAN_LOD_DISTANCE=8 DRAKAN_TERRAIN_DISTANCE=4`,
  A/B by `DRAKAN_TEX_CACHE_KB=native` against the default). Route: `DRAKAN_PLAYTEST_POS=655555 147500 956500 0`
  (`HOLD=60`, `SOFT=1`) puts Rynn 2,600 units in front of Arokh (spawned at 655555, 147225, 953926); W walks her into him,
  which mounts (E calls him away and does not mount); three Space taps take off; 1,500 mouse counts (about 0.002 rad
  each) turn him from yaw 3.03 to 0, the way out of the start cavern (-z); W with Space held climbs to the ceiling of
  about 164,000. He then flies about 125,000 units out over the islands in a minute (`DRAKAN_DRAGON_TRACE=1` positions).
  * native: the cache fills (5.24 of 5.24 MB) and 10 Stratos texture loads did not fit. auto: the budget goes
    5,242,880 -> 16,777,216 bytes on the first load and 0 loads missed.
  * Pictures (`build/harness/issue53-ride-{native,auto}`): islands and sky drawn correctly on both sides in this
    minute; the reporter's garbled panels came after a much longer session (13,000 misses), which this short flight
    does not reach. So the overflow is reproduced, the visible failure is not.
  * Five-minute flight (same start; `DRAKAN_PLAYTEST_WAYPOINTS` with `WP_ACTIVATE=8000` takes over at the cavern exit
    and flies 18 points back and forth along x 632,000 to 672,000, z 840,000 to 925,000 at y 164,000; all reached in
    both runs): native over 1,000 Stratos texture loads did not fit (5.22 of 5.24 MB in use), auto 0. Screenshots every
    1,500 frames (`build/harness/issue53-long-{native,auto}`) differ only by combat effects (enemy dragons, spell
    flashes); no striped or missing sky panels and no missing islands. The corridor keeps the same few islands in view,
    so the native run is in the runaway miss state of the report without its pictures; a route that sweeps the sky
    panels would be needed to show them.
