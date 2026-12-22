# CPU cost of the temporal upscaler (2026-12-22)

Switching DLSS on cost the GS worker 1 ms and more per world, in scenes that are limited by that thread. This entry says
where it went, what was changed, and how the result was checked.

## Where the time went

Two systems made object motion for the same characters:

* Tracked draws (T): hooks on the EE follow every object and part into the command chains, scope notes travel with the
  GIF stream, and the GS worker compares each vertex of a tracked draw with the last world (`motion::History::track`),
  uploads the previous positions and draws the geometry a second time into a 128 bit motion target.
* Model snapshots (M): the EE captures the resident models at the world's start (for the ray effects anyway, or without
  what stands still when only the upscaler reads it), the renderer pairs them with the last snapshot and draws their
  motion into the guides, on top of T and wherever the depth agrees.

M replaces T on every pixel both have. T was therefore work whose result was overwritten, except along edges.

Sizes: runs marked H used `scale = 5` in a window of 1920x1080. That is neither the attached screen (scale auto = 3,
1536x1536 target) nor 4K: off draws 2560x2560, quality reads 1280x720 and writes 1920x1080. Old against new code is
comparable there; on against off mixes in a different GPU load. The main result was repeated at both real sizes below.

Cost of DLSS quality against off, ms per world, owner's settings (rays and water on), old code, in-run ABBA windows,
size H. The PC was loaded by other builds, which makes all times longer:

| Scene | GS worker off | GS worker quality | EE off | EE quality |
| --- | --- | --- | --- | --- |
| Wartok Canyons | 22.12 (20.83 to 22.24) | 25.38 (25.07 to 26.44) | 18.56 | 18.55 |
| Ruined Village | 11.83 (11.58 to 12.04) | 12.09 (11.19 to 13.54) | 12.02 | 12.71 |
| Surdana | 8.33 (7.63 to 9.60) | 9.17 (8.84 to 9.96) | 6.83 | 7.19 |

(n = 4 windows per mode. The village and Surdana ranges overlap: the total is noisy, the scopes below are not.)

Scopes that exist only because of the upscaler, GS worker, ms per world (canyons / village / Surdana):

| Scope | Old code | Off |
| --- | --- | --- |
| `drawObjectMotion`: track, upload, box test, second draw | 1.24 / 0.78 / 0.50 | 0.07 / 0.03 / 0.00 |
| `surfaceDrain`: waits for the surface builder, which also prepared the model motion | 0.79 / 0.61 / 1.01 | 0.26 / 0.15 / 0.80 |

Functions that run only for the upscaler, from stack samples of the GS worker (1920x1080 window, 1536x1536 target,
quality reads 1024x1024), inclusive ms per world:

| Function | Canyons old | Village old | Surdana old | Canyons new |
| --- | --- | --- | --- | --- |
| `prepareObjectMotion` | 0.77 | 0.43 | 0.40 | 0.05 |
| of it `motion_coverage::bounds` (box test) | 0.37 | 0.21 | 0.25 | 0 |
| of it `History::track` | 0.21 | 0.13 | 0.10 | 0 |
| `prepareModelGuides` (vertex upload, state, draw) | 0.25 | 0.11 | 0.14 | 0.08 |
| `sr_combined` `resolve` (nearly all inside NGX) | 0.09 | 0.07 | 0.17 | 0.11 |
| `Guides::prepare` | 0.04 | 0.03 | 0.02 | 0.02 |
| `drawVelocity` | under 0.02 | 0.03 | under 0.02 | 0 |
| Sum | 1.15 | 0.67 | 0.73 | 0.26 |

On the EE, canyons, old code: `sceneSink` 0.69 ms (the capture; the ray effects need it too), tracking hooks
(`sequentialHook`, `indexedHook`, `inlineHook`, `sendHook`, `frameHook`) 0.40 ms, only for the upscaler. New code:
capture 0.58 ms, hooks 0.11 ms.

## Changes

| Change | Switch (all on by default) |
| --- | --- |
| The hooks leave out objects the snapshot describes: no scope, no notes, no history, no second draw. See-through objects and objects the capture rejects are tracked as before. | `DRAKAN_MOTION_SOURCE=draws` = track all |
| The motion target is made and cleared by the first draw that writes to it. Without one, the guides use the camera and the snapshots only. While no valid entry exists, draws skip the box test of `velocity_skip`. | `GSR_MOTION_LAZY=0` |
| The snapshot's motion is prepared on a thread of its own (`ModelMotion`), no longer in the queue of the surface builder, where the GS worker waited for it at the world's end. | `GSR_MODEL_MOTION_WORKER=0` |
| The vertices of model motion are projected in the vertex shader (`VSModelWorld`), relative to the camera, instead of in 64 bit on the GS worker. | `GSR_MODEL_MOTION_GPU=0` |
| The second snapshot of a world (native shadow ownership, rays on) carries the same `SceneModels::poses`; its motion is not prepared again. | none |
| Without ray effects a character is captured as its vertices and a reference to its triangles; the preparing thread puts them together. Resident textures are compared by a stamp instead of being sampled again. | `DRAKAN_SCENE_POSE_ONLY=0` |

`GSR_DLSS_CPU_TOGGLE=<s>` switches all of them between old and new every s seconds in one run (`[dlss-cpu] now
old|new`).

## What is shared with the ray effects

With rays on, the EE captures and poses the models for the rays, and the upscaler reads the same snapshot: nothing is
captured twice, the EE pays only for the tracking hooks. The snapshot was *prepared* twice when a native shadow claimed
a caster (fixed by `SceneModels::poses`), and the preparation shared the surface builder's queue (fixed by its own
thread). The poses are uploaded twice, once for the acceleration structures and once for the motion draw, in different
layouts. That is left as it is: 0.07 to 0.14 ms on the GS worker.

With rays off the capture exists only for the upscaler. It then keeps to moving models and, new, to their vertices.

## Do the models cover what the tracked draws covered?

Dump of seven worlds of a fight with three Wartoks in Surdana, old code, both systems read back per pixel (1280 x 720
guides, 6.45 million pixels):

* both have motion: 309,078 pixels, median difference 0.04 px of the render size, 297 pixels differ by more than 1 px;
* only the models have it: 210,197 (Rynn, held weapons, whom the tracked draws never covered);
* only the tracked draws have it: 31,362, of which 1,621 move against the camera motion: 1,598 on silhouettes and 23
  inside. Every one of the 1,598 touches a pixel at least as near (2 % margin) that has the model's motion, which the
  upscaler's 3 x 3 dilation by depth reads. They are 0.5 % of the moving pixels T had.

Tried and removed: a conservative rasterisation pass for those silhouette pixels. It passed its unit test (a triangle
facing the camera) and changed nothing in the game: 1,908 of 319,818 moving pixels still missing (0.60 %) against 1,598
of 302,648 (0.53 %) without it. The likely reason, not measured: silhouettes are seen edge-on, so the depth extrapolated
to the pixel's centre misses the 0.2 % agreement the pixel shader asks for. Commit 143e7d2f contains the pass and says
in its message that it covers the silhouettes; that is wrong.

## Results

Old against new code in one run (`GSR_DLSS_CPU_TOGGLE=7`), DLSS quality, owner's settings, rays and water on, n = 4
windows each, ms per world, median (range), size H, loaded PC:

| Scene | GS worker old | GS worker new | Frame old | Frame new | `drawObjectMotion` | `modelGuides` |
| --- | --- | --- | --- | --- | --- | --- |
| Wartok Canyons | 21.84 (21.37 to 23.31) | 20.29 (19.25 to 21.30) | 25.67 | 24.40 | 1.20 to 0.13 | 0.35 to 0.12 |
| Ruined Village | 12.88 (11.93 to 13.28) | 11.89 (11.67 to 12.37) | 15.65 | 14.90 | 0.75 to 0.04 | 0.20 to 0.09 |
| Surdana | 9.37 (8.61 to 9.94) | 8.64 (8.09 to 8.89) | 10.75 | 10.27 | 0.55 to 0.01 | 0.20 to 0.08 |

The frame got shorter in every pair of every scene. The EE changes by less than its spread (canyons 19.35 to 18.92,
village 12.49 to 12.00, Surdana 7.14 to 6.97). The new thread `ModelMotion` takes 0.36 to 0.59 ms beside the others.

The same with rays and water off (size H): canyons GS worker 21.10 (19.02 to 22.41) to 18.21 (17.85 to 20.49), EE 18.85
to 17.79; Surdana GS worker 7.29 (6.80 to 7.30) to 6.38 (5.98 to 6.71), EE 6.40 to 5.93.

Old against new at the real sizes (n = 4 windows each; "only" is the sum of the scopes that run only for the upscaler):

| Run | GS worker old | GS worker new | "only" old | "only" new | Pair difference of "only" |
| --- | --- | --- | --- | --- | --- |
| Canyons, 1080p (1024x1024 to 1536x1536) | 17.66 (17.02 to 18.12) | 16.31 (15.65 to 17.38) | 1.63 | 0.39 | 1.23 (1.21 to 1.28), 4 of 4 |
| Surdana, 1080p | 5.73 (5.48 to 7.02) | 5.32 (4.86 to 6.37) | 1.14 | 0.25 | 0.90 (0.88 to 0.99), 4 of 4 |
| Canyons, 4K (1706x1706 to 2560x2560) | 15.55 (14.53 to 17.26) | 14.77 (12.78 to 16.44) | 1.45 | 0.36 | 1.14 (0.98 to 1.24), 4 of 4 |

The frame time gained less than the thread: canyons 18.67 to 18.19 ms at 1080p (shorter in 3 of 4 pairs), Surdana 7.94
to 7.91 (3 of 4), canyons 4K 16.98 to 16.86 (3 of 4), all within the spread.

DLSS quality against off with the new code, paired in one run, n = 6, profiling on, quality minus off:

| Run | fps quality / off | Frame ms | EE ms | VU1 worker ms | GS worker ms | "only" ms | GPU ms |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Surdana 1080p | 160.8 / 172.5 | +0.19 (-0.08 to +0.71) | +0.28 (-0.35 to +0.84) | +0.31 (-0.05 to +0.62) | +0.46 (-0.12 to +0.86) | +0.15 (+0.11 to +0.17) | +0.15 (-0.13 to +0.79) |
| Surdana 4K | 144.2 / 148.3 | +0.22 (+0.12 to +0.31) | +0.11 (-0.71 to +0.46) | +0.05 (-0.60 to +0.50) | +0.75 (-0.15 to +1.17) | +0.13 (+0.12 to +0.14) | +0.21 (+0.17 to +0.39) |
| Canyons 1080p | 68.2 / 67.8 | +0.48 (-1.05 to +1.25) | +0.18 (-1.46 to +0.54) | -0.16 (-0.89 to +0.72) | +0.51 (-0.24 to +1.21) | +0.24 (+0.16 to +0.32) | +0.31 (-1.03 to +1.20) |
| Canyons 4K | 81.9 / 81.2 | -0.02 (-0.12 to +2.13) | +0.06 (-0.32 to +2.57) | +0.02 (-0.07 to +1.20) | +0.46 (+0.03 to +1.32) | +0.19 (+0.17 to +0.24) | +0.32 (-0.33 to +3.01) |
| Village 1080p | 112.5 / 119.9 | +0.17 (-4.24 to +3.45) | +0.19 (-3.31 to +3.17) | -0.04 (-2.45 to +2.19) | +0.32 (-1.89 to +2.41) | +0.14 (+0.12 to +0.24) | +0.18 (-3.94 to +3.74) |

What this says about the target of 0.3 ms on the busiest thread: the work done only for the upscaler is below it in
every run (0.13 to 0.24 ms; about 0.1 ms of it is inside NGX). The total time of the GS worker is not: it differs by
0.32 to 0.75 ms, with ranges that reach zero in all runs but one. Timed on the wall clock, all drawing with the world's
end included (scope `draw`) grows by 0.12 to 0.59 ms (Surdana 1080p +0.12, 6 of 6 pairs; canyons 1080p +0.59, 4 of 6).
At 1080p threads without any upscaler work differ too (VU1 worker +0.31 ms in Surdana). The rest is not explained.

A canyons run at 1080p was dropped and repeated because another build ran beside it.

### Surdana at 4K: does quality lose?

Exe from integration d4dd7b5d (half-size ray shadows under DLSS on by default), window 3840x2160, quality 1706x1706 and
performance 1280x1280 to 2560x2560, off, quality and performance in steps of 5 s, order rotated each round.

First turn, PC fully loaded (all 16 cores busy with programs of other projects, the game used about 3.4). Paired
differences, quality minus off, median (range):

| Run | Rounds | Frame ms | fps | Quality faster |
| --- | --- | --- | --- | --- |
| New default, no profiling | 9 | +0.42 (-14.23 to +2.45) | -6.3 (-22.9 to +42.7) | 3 of 9 |
| `GSR_RAY_UPSCALED_HALF_SHADOWS=0`, no profiling | 9 | +0.63 (-0.23 to +1.41) | -7.6 (-14.5 to +2.6) | 1 of 9 |
| New default, profiled | 6 | +0.67 (+0.29 to +1.30) | -5.4 (-12.3 to -2.9) | 0 of 6 |
| `GSR_RAY_UPSCALED_HALF_SHADOWS=0`, profiled | 6 | +0.91 (-0.26 to +1.43) | - | 1 of 6 |

GPU ms in the profiled runs, new default / switch 0: ray work -0.85 / +0.42, world -0.84 / -1.04, evaluate +1.06 /
+1.06, write-back +0.10 / +0.10, resize at world entry +0.10 / +0.10. Summed over its parts the GPU does about 0.5 ms
less with quality than without, against about 0.6 ms more with the old shadows. The profiled runs had `GSR_WATER_LOG=1`
on, which writes log lines on the GS worker before the hand-over of the ray pass and on the ray thread. The GPU's idle
time while it waits for the ray thread (3.80 ms off, 5.10 ms quality) is therefore too high as an absolute value.

So the first turn shows that the half-size shadows remove the extra GPU work, and it leaves open whether quality loses
on a PC that is not loaded. The older on/off table above (exe 76aeb7ea, quiet PC, 4K) has quality 0.22 ms slower in 6 of
6 pairs, with the old shadows. A repeat with the ray pass's parallel packing (`dlss-gpu.md`) follows under "Repeat".

### Repeat

Not measured. It is prepared for integration 5ecf47c1, where the parallel packing is off by default
(`GSR_RAY_PARALLEL_PACK=1` turns it on): off, quality and performance in 5 s steps, 12 rounds with the defaults, 10 with
the packing, 6 profiled, then stacks of the GS worker. The turn gives the machine back when more than 4 cores are busy
before it starts, and only rounds with less than 4 cores of other load count. That limit was set after the first turn. At
three checks of 20 s on the morning of 23 December the median was 15.8 to 16.0 busy cores, test runs of this project
included, so the repeat did not start.

### What runs before the hand-over of the ray pass

GS worker between the first HUD draw after the world, which ends the world in both modes, and the hand-over. Surdana,
quiet PC, exe 76aeb7ea, ms per world off / quality, n = 6:

| Scope | 4K | 1080p | Only with an upscaler |
| --- | --- | --- | --- |
| `surfaceDrain` with its wait | 2.03 / 2.16 | 1.07 / 1.17 | no |
| `guidePrepare` | 0.019 / 0.018 | 0.017 / 0.018 | no |
| `rayScene` (the hand-over) | 0.150 / 0.153 | 0.140 / 0.174 | no |

`modelGuides`, `superResolution` and the write-back run after the hand-over already. What an upscaler adds before it is
`drawObjectMotion` (0.003 ms in Surdana, 0.02 to 0.04 in the canyons) and the resize at world entry. Moving the
hand-over ahead of upscaler work therefore gains nothing. The drain is the large item, and it is there without DLSS too:
the surface builder is behind at the end of the world and the GS worker rebuilds the rest itself. In Wartok Canyons it
is 0.1 to 0.15 ms. Not tried: the rest of the drain on the ray thread, or model attributes prepared while the drain
runs.

## Same motion

* `GSR_VELOCITY_SKIP_VERIFY=1` with `DRAKAN_MOTION_SOURCE=draws`: 988 worlds, 986 with valid entries, 0 differ. With the
  default source this switch compares nothing in these scenes (no tracked draw is left, `valid 0`), so a "0 differ"
  there says nothing; use it with `draws`.
* `GSR_MOTION_PREPARE_VERIFY=1`: 2,135,340 streams and 111,569 tracked batches, 0 differ. The two preparations of a
  resent world are equal in 1,154 of 1,154 worlds (1,154 different hashes), which is why the second is left out.
* `DRAKAN_SCENE_POSED_VERIFY=1`, rays off: 24,158 poses, 0 differ.
* `gsr_test_nr_guides`: the vertex shader's projection against 64 bit, worst 0.00024 px of 2560 x 1440 and 2e-7 of the
  depth; the guide tests pass with either projection.
* 24 pictures each of a fight in Surdana with old and new source, looked at in full size: no trails behind weapons, arms
  or Rynn's hair. The two fights run differently, so there is no pixel comparison of them.

## Proposed text

For `docs/reference/env-flags.md`:

| Flag | Values | Default | Meaning |
| --- | --- | --- | --- |
| `DRAKAN_MOTION_SOURCE` | `models`, `draws` | `models` | Object motion of what the model snapshot describes: from the snapshot only, or also from tracked draws as before December 2026. |
| `GSR_MOTION_LAZY` | first char `0` = off | on | The motion target is made and cleared by the first draw that writes to it. |
| `GSR_MODEL_MOTION_WORKER` | first char `0` = off | on | Model motion is prepared on its own thread instead of the surface builder's. |
| `GSR_MODEL_MOTION_GPU` | first char `0` = off | on | Model motion vertices are projected in the vertex shader. |
| `DRAKAN_SCENE_POSE_ONLY` | first char `0` = off | on | Without ray effects a character is captured as its vertices only. |
| `GSR_DLSS_CPU_TOGGLE` | `<s>` seconds | off | Test: all of the above switch between old and new every s seconds (`[dlss-cpu] now old or new at <us> us`). |

For `docs/reference/dlss.md`:

> Object motion of characters comes from the model snapshot; only what the snapshot does not describe (see-through or
> rejected objects) is tracked per draw on the GS worker. DLSS, FSR and frame generation read the same guides.
