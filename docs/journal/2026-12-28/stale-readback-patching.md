# Patching old targets instead of waiting for their copy: tried, dropped (2026-12-28)

## Idea

Level 8 on a UHD 630 has drawing steps of up to 43 ms. In a traced run all 16 slow steps were a readback of a small target
the game had stopped drawing into, forced by a texture upload over its memory (`beginTargetUpload`), whose early copy
(`prefetch-stale`) the GPU had not finished. The change probed the copy without blocking and, while it was not ready,
patched the upload into the target as for live targets, with a new copy at the end of the frame.

## Results

Pictures: a recording of 480 frames of play, every 7th compared, UHD 630 at 1x and 3x, GTX 1050 Ti at 2x and 4x: all equal.

Replay as fast as possible, same recording, three runs each:

| | Before | Patched |
|---|---|---|
| Waits for a copy, UHD 630 / GTX | 19 / 19 | 6 / 0 to 5 |
| Slowest 1 % of frames, UHD 630 | 30 to 31 ms | 14 ms |
| Mean frame, UHD 630 / GTX | 4.7 / 3.9 ms | 5.0 / 4.2 ms |

The game itself, level 8 on the UHD 630, foreground, default settings, six pairs of 24 s:

| | Before | Patched |
|---|---|---|
| Lost refreshes per run | 4, 4, 0, 6, 0, 1 | 0, 0, 13, 7, 7, 3 |
| Waiting for copies per run, mean | 192 ms | 158 ms |

No gain on the screen, more work per frame in the replay, and more ways for a target and memory to disagree: dropped.
Two pairs of runs had looked like a clear win; this scene varies too much for that.

The pixel test of the case (texture uploaded over a target just abandoned) stays in `gsr_test_synthetic`.

## Also seen

`wall-floor contact darkens at 3x` in `gsr_test_synthetic` fails on the UHD 630 with and without the change. It passes on
the GTX. Not looked into.
