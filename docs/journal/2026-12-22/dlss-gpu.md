# DLSS Super Resolution: GPU time (22 and 23 December 2026)

Goal: DLSS quality must cost less GPU time than DLSS off at 3840x2160 with render scale auto (5, a 2560x2560 target),
modern water, ray reflections and ray shadows on. Machine: RTX 5080. Evidence: `build/review/dlss-gpu/`.

The attached screen was 1920x1080 until the morning of 23 December and is 3840x2160 since then. Numbers marked 4K come
from runs with a borderless window of 3840x2160 and `PS2X_GS_SCALE=5`, resized from outside while the screen was smaller.
Every one of them was checked in its log: screenshots of 3840x2160, DLSS quality from 1706x1706 to 2560x2560. Numbers marked
1080p come from the 1920x1080 screen with scale auto (a 1536x1536 target, DLSS quality from 1024x1024).

## Baseline: why DLSS did not pay

4K. One run per scene, the modes switched live (`scripts/perf/scene_ab_bench.py`, 6 s per mode), build of 22 December
08:47. Milliseconds per world frame, medians. "ray" is the ray pass on the Direct3D 12 queue (`GSR_RAY_GPU_TIMING=1`).

| Scene | Mode | ray total | ray compose | half-size shadows | evaluate | frame |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Islands start (dry view) | off | 2.23 | 0.58 | 0.96 | - | 7.16 |
| | quality | 2.55 | 1.85 | none | 1.05 | 7.17 |
| | dlaa | 2.24 | 0.58 | 0.96 | 1.09 | 8.82 |
| | balanced | 2.10 | 1.42 | none | 1.04 | 6.28 |
| | performance | 1.75 | 1.06 | none | 1.30 | 6.13 |
| Surdana start (dry view) | off | 2.73 | 0.66 | 1.11 | - | CPU-bound |
| | quality | 3.05 | 2.20 | none | 1.14 | CPU-bound |
| | performance | 1.99 | 1.22 | none | 1.42 | CPU-bound |
| Ravenshold start (a third water) | off | 5.05 | 3.68 | 0.48 | - | 8.72 |
| | quality | 2.89 | 2.15 | none | 1.03 | 6.62 |
| | performance | 2.06 | 1.31 | none | 1.33 | 6.89 |

The Surdana frame times are left out: other builds loaded the CPU and the frame was not GPU-bound. The GPU columns do
not depend on that.

Causes:

1. **The ray pass got more expensive with DLSS on.** Ray shadows are traced at half the picture's size, but only when the
   picture is at least 2048 pixels high. The 2560x2560 picture qualifies (1.64 million receivers). Every DLSS render
   size is below 2048, so quality traced one receiver per pixel (2.91 million). At the Islands that cost 0.3 ms more
   than DLSS off, where the smaller picture should have saved about 1 ms.
2. The composition looks for water with one ray per pixel as soon as a level has any water, also where none is drawn.
3. Raster shrinks as it should: 4.22 ms (off) to 2.71 ms (quality) at the Islands, 2.49 to 1.80 ms at Ravenshold. The
   old pass timer booked most of it under "overlay", because the game shows a picture while the next one is being drawn
   and the timer stayed on the overlay after the present. It now goes back to the pass it interrupted.
4. Fixed costs of DLSS beside evaluate: colour and depth entry 0.08 to 0.19, model motion 0.03 to 0.05, write-back 0.13
   to 0.19 ms. Merging or shrinking them cannot win more than about 0.1 ms each.

Wartok Canyons start was measured too, but compilers held the frame at 23 to 29 ms, so only its GPU columns count: ray
total 3.44 (off), 3.06 (quality), 3.47 (dlaa), 2.61 (balanced), 2.21 (performance); evaluate 1.03 / 1.09 / 1.02 / 1.31.

At 1080p DLSS lost in the one scene measured with this build, for another reason. Ravenshold start: off 5.80 ms, quality
6.53 ms, performance 6.56 ms, although the ray total fell from 2.53 to 1.63 and 1.33 ms. The interval from the ray inputs
to the ray result stayed at 5.0 to 5.3 ms in every mode: the GPU waited for the ray pass thread.

## Presets

4K, Islands start, 2560x2560 target, live cycle of `dlss_preset` in one run per mode, evaluate in milliseconds (median):

| Mode | auto (SDK default) | J | K | L | M |
| --- | ---: | ---: | ---: | ---: | ---: |
| quality | 1.25 (first window, else 1.05: this is K) | 1.08 | 1.06 | 2.50 | 1.99 |
| performance | 1.30 (this is M) | 1.03 | 1.04 | 1.64 | 1.30 |

Pictures: `runs/presets-head.png` (columns auto, J, K, L, M; two samples each of performance, then of quality). With J
and K the silhouette of the moving dragon head is frayed; with L and M it is clean. That holds in both modes.

Decision: no change, `auto` stays NVIDIA's default for the mode. K in the performance mode would save 0.26 ms and bring
the frayed edges; M in the quality mode would cost 0.9 ms more. A player who prefers clean moving edges to speed in the
quality mode can choose M.

## Changes

| Switch | Default | What it does |
| --- | --- | --- |
| `GSR_RAY_WATER_TILES` | on | The triangles of the drawn water are projected into a map of 8x8 pixel groups on the ray pass thread. Groups that cannot show water run the shader without the water code. Works with DLSS off too. |
| `GSR_UPSCALE_DIRECT_COMPOSE` | on | The upscaled picture reaches a target of its own size in one pass instead of two. |
| `GSR_RAY_UPSCALED_HALF_SHADOWS` | on | Under DLSS the ray shadows are traced at half the render size when the picture without DLSS has half-size shadows too, that is from a target of 2048 pixels up (cause 1 above). At 1080p (1536x1536 target) it changes nothing. |
| `GSR_RAY_ATTRIBUTE_REUSE` | on | The ray pass copies and compares only the attributes of models that changed (see "The ray pass thread"). |
| `GSR_UPSCALE_BEYOND_TARGET` | off | DLSS writes the window's size when the window is larger than the target. |
| `GSR_DLSS_GPU_TOGGLE=<s>` | off | For measuring: every `<s>` seconds the first four switch to the old way and back. The log says `[dlss-gpu] now old` or `new`. |
| `GSR_WATER_COVERAGE_DEBUG=8` | off | Shows the water map: green and blue groups may hold water, red is water that the map misses. |

Tests: `gsr_test_ray_water` draws 48 random scenes with the water map on and off and compares the bytes (45 of them split
into both kinds of groups, 33 with shadows or reflections): no pixel differs. `gsr_test_ray_water_tiles` checks 102973
points on random water triangles, all inside the map. `gsr_test_sr_sharpness` compares one write-back pass with two, byte
for byte. `gsr_test_upscale_render_size` covers the sizes.

## Looked at and left alone

- **Object motion target (RGBA32F, 256 MiB at 4096x4096).** Its fourth channel carries the exact 32-bit depth, which the
  guide pass compares within 4 steps to decide whether the motion belongs to the visible surface. A half-float format
  loses that. The size has to equal the depth buffer's, because Direct3D 11 needs both views to match. Drawing it costs
  0.03 to 0.05 ms, so there is memory to win here but no time.
- **Window-sized output (`GSR_UPSCALE_BEYOND_TARGET`).** At 4K DLSS then goes from 2560x1440 to 3840x2160 instead of from
  1706x1706 to 2560x2560. Surdana town, GPU ms, two runs one after the other: evaluate 1.10 to 1.33, ray pass 2.10 to 2.30,
  write-back 0.14 to 0.18, display and present 0.23 to 0.29, together about 0.5 ms more. Fine edges and grass are slightly
  crisper (`runs/beyond-4k-town/crops.png`, standing still, one picture each; motion not judged). At 1080p it is the other
  way round, 1280x720 to 1920x1080 instead of 1024x1024 to 1536x1536: raster 1.12 to 1.02, ray pass 1.39 to 1.30, evaluate
  0.49 to 0.46 (Islands, two separate runs), a slightly crisper picture, and a frame time without a clear difference (3.49 and
  3.67 ms with a spread of about 1 ms). Off at both sizes: at 4K it costs time, at 1080p no gain in frame time is shown.
- **An ultra performance mode.** Not measured, an estimate from the numbers above: it would render 853x853 for a
  2560x2560 target. NVIDIA's default there is preset L, 1.6 times the cost of K in the performance mode, against about
  0.3 ms less ray work. The picture would come from a ninth of the pixels.
- **Automatic exposure.** The SDK guide gives about 0.02 ms for it. Not worth another input.

## First A/B in the game (4K, build 582276c1)

One run per scene, DLSS off and quality, two windows of 12 s each, the old and the new way alternating every 2 s
(`GSR_DLSS_GPU_TOGGLE=2`, `GSR_RAY_UPSCALED_HALF_SHADOWS=1`). No compiler and no other game was running. Frame time in
milliseconds, median (10th to 90th percentile), about 1500 frames per cell, 550 to 670 at the Canyons:

| Scene | off, old | off, new | quality, old | quality, new |
| --- | --- | --- | --- | --- |
| Islands start | 7.31 (7.23 to 7.43) | 7.00 (6.93 to 7.12) | 7.41 (7.34 to 7.57) | 5.93 (5.86 to 6.02) |
| Ravenshold start | 8.23 (7.46 to 8.63) | 7.95 (7.24 to 8.34) | 6.92 (6.65 to 7.07) | 6.42 (6.06 to 6.59) |
| Surdana start | 7.15 (6.70 to 7.65) | 6.71 (5.73 to 7.50) | 7.65 (6.79 to 8.65) | 6.77 (6.27 to 8.06) |
| Wartok Canyons start | 15.54 (13.34 to 18.80) | 15.38 (13.36 to 18.38) | 17.68 (16.66 to 21.60) | 17.65 (16.61 to 21.23) |

Ray pass on the GPU, total: Islands 2.45, 2.15, 2.81, 1.36; Ravenshold 5.51, 5.22, 3.42, 2.93; Surdana 2.83, 2.38, 3.29,
1.52; Canyons 3.99, 3.49, 3.63, 2.16.

The GPU cost of DLSS is solved in all four scenes. What was left at Surdana and the Canyons is CPU time: the GS worker
took 5.95 ms (off) and 6.65 ms (quality) per frame at Surdana, 16.20 and 17.40 ms at the Canyons, which is the frame time.
Second in line is the ray pass thread: at Surdana the GPU waited 3.26 ms for 1.52 ms of ray work.

## DLSS quality against DLSS off, per scene

The "new" columns of the table above as pairs of one run, 4K, quiet PC, build 582276c1 (before the attribute reuse and
before the CPU work of the same days reached this branch):

| Scene | off, frame | off, fps | quality, frame | quality, fps | ray pass, off to quality | Result |
| --- | ---: | ---: | ---: | ---: | --- | --- |
| Islands start | 7.00 | 143 | 5.93 | 169 | 2.15 to 1.36 | quality wins by 1.07 ms |
| Ravenshold start | 7.95 | 126 | 6.42 | 156 | 5.22 to 2.93 | quality wins by 1.53 ms |
| Surdana start | 6.71 | 149 | 6.77 | 148 | 2.38 to 1.52 | level, limited by the CPU side |
| Wartok Canyons start | 15.38 | 65 | 17.65 | 57 | 3.49 to 2.16 | quality loses 2.3 ms, limited by the GS worker |

Later runs with the other CPU work included, both on a loaded PC and therefore only an indication:

- Canyons, 4K, build cdd8768e: 22.14 (off) and 22.45 ms (quality) with a spread of about 7 ms. The loss is no longer visible.
- Surdana, 4K, build d4dd7b5d, paired by the DLSS CPU work: quality 0.42 ms slower, faster in 3 of 9 rounds.
- Surdana, 4K, build 5ecf47c1, second packing run: 8.75 ms (off) and 9.12 ms (quality) of mean frame time, quality slower
  by 0.34 ms (0.19 to 0.39) in 4 of 4 pairs. The GPU works 5.97 ms with DLSS off and 5.51 ms with quality, and has no work for
  2.78 and 3.61 ms of the frame.

**So Surdana at 4K is a scene where DLSS quality does not pay.** It takes 0.5 ms of work off the GPU, but the GPU is not the
limit there: it stands idle for a third of the frame. On the quiet PC the two modes were level.

Where the GPU time goes at Surdana 4K (build 582276c1, one run, medians in milliseconds per frame):

| Pass | off | quality | |
| --- | ---: | ---: | --- |
| raster | 3.48 | 2.14 | shrinks |
| ray: acceleration structures | 0.77 | 0.76 | fixed |
| ray: shadow map | 1.11 | 0.51 | shrinks with half-size shadows |
| ray: water and composition | 0.48 | 0.24 | shrinks |
| colour and depth entry | 0 | 0.16 | only with DLSS |
| guides and model motion | 0.09 | 0.06 | |
| evaluate | 0 | 1.07 | only with DLSS |
| write-back | 0.05 | 0.15 | |
| display and present | 0.19 | 0.24 | |
| waiting for the ray pass thread | 0.55 | 1.74 | no work |

At 1080p (1536x1536 target, quality 1024x1024) with the newer CPU work (build 6e80c2da), Islands start: off 4.36 ms (4.29
to 4.49), quality 3.49 ms (3.00 to 3.97), performance 2.95 ms (2.64 to 3.67). The other scenes were not measured again at
1080p with the new build.

## The ray pass thread

`GSR_WATER_LOG=1` prints its phases. In the Surdana town square (43176 frame triangles, 1318 model instances) a pass took
6.7 ms on the thread and the GPU waited 6.3 ms for 2.05 ms of ray work. Two phases repeated work:

- "models", 1.0 to 2.0 ms: the attributes of every model were copied into one array again in every pass, and "upload"
  then compared the whole array with a mirror of the GPU's copy to find the few that had changed. Each mesh now has a
  version. Only meshes that changed or moved are copied and compared (`GSR_RAY_ATTRIBUTE_REUSE`, on by default).
- "upload", 0.6 to 0.9 ms of it: the new water map itself. It now marks whole words, takes small triangles by their box and
  counts with a population count.

Byte check (`GSR_RAY_CPU_CACHE_CHECK=1`, `gsr_test_ray_water`): the reused array and the mirror equal a fresh copy in more
than 360 passes.

At the Wartok Canyons the reuse brings nothing: 5.3 of the 7.4 MB of attributes really change in every pass (deforming
creatures, frame triangles with new lighting), against 1.2 of 12.2 MB at Surdana.

### Packing on two threads (`GSR_RAY_PARALLEL_PACK`, off)

The two remaining packing steps follow each other: the frame's triangles (1.2 ms at Surdana, 2.3 ms at the Canyons) and
the models (1.5 and 2.5 ms; quality, loaded PC). They write different buffers. The switch packs the triangles on a second
thread, `RayPack`, that sleeps between passes; if it has not started by the time the result is needed, the ray pass thread
does the work itself.

`gsr_test_ray_water` gives two renderers the same 64 frames, one packing on one thread and one on two: buffers from 0 to
20000 triangles, new poses, one to nine models, moving texture slots, another static world and a level change. All
pictures are equal. With `--cache-check` every packed byte is also compared with a fresh serial pack: 360 passes, no
difference.

Measured at Surdana 4K (build 5ecf47c1, `GSR_RAY_PARALLEL_PACK=1 GSR_DLSS_GPU_TOGGLE=2 GSR_DLSS_GPU_TOGGLE_PACK=1`: only the
packing alternates every 2 s), two runs, neighbouring steps as pairs. **Under full load only**: other programs used 11 to 15
of the 16 cores all the time. Pairs whose two steps differ by more than 1.5 cores are left out. Medians, milliseconds:

| Run | DLSS | pairs | ray pass thread | frame | lower in | CPU time of the game per frame |
| --- | --- | ---: | --- | --- | --- | --- |
| 1 | off | 7 | -1.15 | -3.55 (-5.06 to +0.02) | 6 of 7 | -0.48 (-3.02 to +3.56) |
| 1 | quality | 7 | -1.21 | -1.13 (-10.15 to +0.53) | 4 of 7 | +0.65 (-6.39 to +3.49) |
| 2 | off | 5 | -1.13 | -0.03 (-0.32 to +0.86) | 3 of 5 | +0.53 (2 pairs) |
| 2 | quality | 8 | -1.21 | -0.00 (-0.26 to +0.41) | 4 of 8 | -0.49 (-1.01 to +1.92) |

The ray pass thread gets 1.2 ms shorter in 26 of 27 pairs. The frame does not: in the second run, whose frame times were
steady, nothing changes. So the thread is not the limit of this scene under that load, and the switch stays off. On a quiet
PC this is not measured.

### Written down, not built: the rest of the surface drain on the ray thread

At Surdana 4K the GS worker spends 2.0 to 2.2 ms per world in the surface drain, with and without DLSS (measured by the
DLSS CPU work of the same days; about 0.1 ms at the Canyons). It finishes the reconstruction of the last draws before it
hands the world to the ray thread. The ray thread could do that instead. That would free the GS worker, but the ray pass
would not start earlier. Not started, from reading the code:

- `finalizeNeuralWorld` decides from the finished triangles whether there is water, so whether a ray pass runs at all and
  whether Direct3D 11 must wait for it. That decision would have to be made before the triangles exist.
- `traceRayScene` publishes the resident scene (`projectedShared`, `changedSince`) after the drain, and `submit` checks the
  triangle budget and falls back to plain raster. All of it would move behind the hand-over.
- The next world's draws change the same camera, list and resident scene. The surface builder would have to hold them back
  until the ray thread is done: a new lock on the path of every draw.

That is well over 150 lines in the most delicate hand-over of the renderer, for a gain only where the GS worker is the limit.

## The same picture in motion

Surdana town, a slow turn, 24 world pictures in a row as DLSS wrote them (`GSR_TEMPORAL_DUMP_EPOCHS`, world rate 30), one
run with every change off and one with all of them on. The two runs do not stand on exactly the same spot, so the pictures
are not subtracted from each other. Instead each 128x128 tile is aligned with the next picture of the same run and the
rest is compared: flicker and crawling edges would raise it.

| Size | tiles | rest, old (median, mean) | rest, new | rise per tile, median (5 % to 95 %) |
| --- | ---: | --- | --- | --- |
| 4K | 400 | 0.45, 0.74 | 0.47, 0.78 | +0.018 (-0.04 to +0.23) |
| 1080p | 144 | 0.47, 0.77 | 0.49, 0.73 | +0.006 (-0.16 to +0.06) |

Values are of 255. At 4K two tiles rise by more than 1, both on the running character, whose pose differs between the
runs. Strips of four pictures in a row (character shadow, water edge, house wall with grass shadows) show no difference:
`motion/town4k-shadow.png`, `town4k-water.png`, `town4k-house.png`. At 1080p no tile rises by more than 1
(`motion/town1080-strips.png`). In the same town at 1080p, turning, 360 ray passes were compared byte for byte with a fresh
pack: no difference.

## Proposed reference text

For `docs/reference/dlss.md`, a new section at the top:

> ## GPU cost of DLSS Super Resolution, 22 December 2026
>
> The render size of DLSS has to make the ray work cheaper too, or DLSS does not pay. Three rules take care of that:
>
> - The ray pass knows the picture it stands for (`RayOptions::pictureSide`). If the picture without DLSS has half-size ray
>   shadows (2048 pixels or more), the smaller DLSS pass has them too (`upscale::rayHalfShadows`).
> - Water is looked for only where water is drawn: a map of 8x8 pixel groups from the projected water triangles
>   (`ray_water_tiles.h`). Every other group is composed by the shader without the water code. Same bytes.
> - The ray pass copies only the attributes of models that changed. Same bytes.
>
> `rayWait` in the GPU pass timing is the time from the ray inputs to the ray result on the Direct3D 11 queue. Subtract the
> ray total: what is left is a GPU that waits for the ray pass thread. DLSS cannot shorten that wait. The faster raster
> only reaches it earlier, so a scene where it is long gains little or nothing.
>
> The preset stays NVIDIA's default of each mode: K in quality (1.05 ms at 1706x1706 to 2560x2560 on an RTX 5080), M in
> performance (1.30 ms).

For `docs/reference/env-flags.md`:

> | Variable | Values | Default | Effect |
> | --- | --- | --- | --- |
> | `GSR_RAY_WATER_TILES` | `0` | on | `0`: the ray composition looks for water in every pixel group. |
> | `GSR_RAY_UPSCALED_HALF_SHADOWS` | `0` | on | `0`: full-size ray shadow receivers under an upscaler, whatever the picture without it has. |
> | `GSR_RAY_ATTRIBUTE_REUSE` | `0` | on | `0`: copy and compare the attributes of every model in every ray pass. |
> | `GSR_UPSCALE_DIRECT_COMPOSE` | `0` | on | `0`: two passes from the upscaler's output to a target of the same size. |
> | `GSR_UPSCALE_BEYOND_TARGET` | not `0` | off | DLSS writes the window's size when the window is larger than the target. |
> | `GSR_RAY_PARALLEL_PACK` | not `0` | off | The ray pass packs the frame's triangles on a second thread, beside the models. Same bytes; shortens the ray pass thread, no gain in frame time measured (full load only). |
> | `GSR_DLSS_GPU_TOGGLE` | seconds | off | Test: alternates the old and the new way of the changes above; logs `[dlss-gpu] now old` or `new`. |
> | `GSR_DLSS_GPU_TOGGLE_PACK` | not `0` | off | Test: with the toggle above, only the packing on two threads alternates. |
> | `GSR_WATER_COVERAGE_DEBUG` | `8` | off | Shows the water map: green and blue groups may hold water, red is water that the map misses. |
