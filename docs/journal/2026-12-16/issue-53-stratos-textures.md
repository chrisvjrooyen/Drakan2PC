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
* Not run in the game: no game build tree or ISO was available in this session. The reporter's log line to compare is
  `[texbudget] level 'Level 8 - Stratos': ... texture loads did not fit`, which should read 0 or near it after the fix.
