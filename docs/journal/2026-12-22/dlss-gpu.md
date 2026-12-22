# DLSS Super Resolution: GPU time (22 and 23 December 2026)

Goal: DLSS quality must cost less GPU time than DLSS off at 3840x2160 with render scale auto (5, a 2560x2560 target),
modern water, ray reflections and ray shadows on. Machine: RTX 5080. Evidence: `build/review/dlss-gpu/`.

The attached screen is 1920x1080. Numbers marked 4K come from runs whose borderless window was resized to 3840x2160 from
outside with `PS2X_GS_SCALE=5`. Every one of them was checked in its log: screenshots of 3840x2160, DLSS quality from
1706x1706 to 2560x2560. Numbers marked 1080p use the attached screen and scale auto (a 1536x1536 target, DLSS quality
from 1024x1024).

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
| `GSR_RAY_UPSCALED_HALF_SHADOWS` | off | Shadow receivers at half the render size under DLSS (cause 1 above). |
| `GSR_UPSCALE_BEYOND_TARGET` | off | DLSS writes the window's size when the window is larger than the target. |
| `GSR_DLSS_GPU_TOGGLE=<s>` | off | For measuring: every `<s>` seconds the first three switch to the old way and back. The log says `[dlss-gpu] now old` or `new`. |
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

## The ray pass thread

`GSR_WATER_LOG=1` prints its phases. In the Surdana town square (43176 frame triangles, 1318 model instances) a pass took
6.7 ms on the thread and the GPU waited 6.3 ms for 2.05 ms of ray work. Two phases repeated work:

- "models", 1.0 to 2.0 ms: the attributes of every model were copied into one array again in every pass, and "upload"
  then compared the whole array with a mirror of the GPU's copy to find the few that had changed. Each mesh now has a
  version. Only meshes that changed or moved are copied and compared (`GSR_RAY_ATTRIBUTE_REUSE`, on by default).
- "upload", 0.6 to 0.9 ms of it: the new water map itself. It now marks whole words, takes small triangles by their box and
  counts with a population count.
