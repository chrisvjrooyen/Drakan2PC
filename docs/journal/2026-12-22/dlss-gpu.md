# DLSS Super Resolution: GPU time (22 and 23 December 2026)

Goal: DLSS quality must cost less GPU time than DLSS off at 3840x2160 with render scale auto (5, a 2560x2560 target),
modern water, ray reflections and ray shadows on. Machine: RTX 5080. Evidence: `build/review/dlss-gpu/`.

The desktop was 1920x1080 during these runs. The borderless window of the play copy was resized to 3840x2160 from
outside and `PS2X_GS_SCALE=5` was set, which gives the sizes of a 4K screen (screenshots are 3840x2160, DLSS quality is
1706x1706 to 2560x2560).

## Baseline: why DLSS did not pay

One run per scene, the modes switched live (`scripts/perf/scene_ab_bench.py`, 6 s per mode), build of 22 December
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
3. The performance mode uses NVIDIA's preset M by default, 0.3 ms dearer than K at this size. That takes back most of
   what it saves over balanced.
