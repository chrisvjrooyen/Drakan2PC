# Bursts of dropped frames at 60 fps: the display takes finished pictures late (2026-12-27)

Laptop of [issue59-intel-laptop-test.md](issue59-intel-laptop-test.md), GTX 1050 Ti, vsync on, 1280x960 window, Level 4A
start, standing still. The game needs far less than a refresh per frame there, and still dropped 20 to 50 frames within
a few seconds, about every 20 s.

## Cause

Trace lines around the wait for a free swap chain image (`[ft] Q <asked us> <waited us>`, `DRAKAN_FRAME_AUDIT=2`):

| Frame | Picture ready after the last present | Wait for a free image |
|---|---|---|
| shown in time | 3.4 ms | 12.9 ms |
| missed | 3.5 ms | 29.5 ms |

So the picture was ready equally early and the previous one was taken from the queue a refresh late. With a frame latency
of 1 the swap chain has no slack for that. Why the display side is late in a 20 s rhythm is not known. It happens in a
window and in borderless fullscreen.

## Change

`PresentQueue` (`gs/gs_present_queue.h`): after three pictures within two seconds that were ready in time and taken a
refresh late, two finished pictures may wait (`Renderer::setFrameLatency(2)`), for the rest of the session. Late game
frames, pauses over three refreshes and displays without a known rate do not count. `GSR_PRESENT_QUEUE=1` never allows
the second picture, `2` allows it from the start.

| Run (27 s of play unless noted) | Missed frames |
|---|---|
| one picture | 20, 20, 39 |
| two pictures from the start | 3, 3, 3 |
| automatic, 45 s | 6, 5 (switched during the intro cut scene) |
| one picture, 45 s, earlier build | 77 |
| Intel UHD 630, one picture | 15 |
| Intel UHD 630, automatic | 6 |

Catacombs, 20 s windows, two runs each: 58.1 and 58.0 fps with one picture, 60.0 and 60.0 with two; 1 % low 33.6 and
33.7 against 25.3 and 25.3 ms. The wait for its read-back stayed the same (8.8 against 8.2 ms).

**Cost:** the controls can answer up to one refresh later once it has switched. That was not measured. The setting removed
on 2026-11-14 (103de920) did the same by hand; it was judged by frame time alone, which does not show these bursts.

## Tried and dropped: following the display with the guest's vertical blank

The guest clock (16.667 ms) and this display (60.055 Hz) drift apart by 0.9 ms a second and cross about every 19 s, which
looked like the cause. A lock that moved the vertical blank by at most 1 % a tick held the phase at 6.6 ms, and the bursts
stayed (102 missed frames in 45 s against 77 without it). Removed.

## Checked again with the game in front (later the same day)

All runs above had the game window behind the others (the default of `play_run.py`), where Windows treats it differently.
They were no proof for real play. `scene_ab_bench.py --foreground` and the new `GSR_PRESENT_STATS=1` (what DXGI reports as
shown, and in which refresh) repeat the comparison, 24 s per run, normal settings, two runs each:

| View | Pictures that may wait | fps | Repeated minus never shown | Pictures ahead of the screen (mean) |
|---|---|---|---|---|
| Level 4A start, GTX 1050 Ti | 1 | 59.0, 59.0 | 25, 23 | 3.2, 3.3 |
| Level 4A start, GTX 1050 Ti | 2 | 60.0, 60.0 | 0, 0 | 4.2, 4.2 |
| Tundra C, GTX 1050 Ti | 1 | 53.1, 55.0 | 158, 119 | 3.0, 3.1 |
| Tundra C, GTX 1050 Ti | 2 | 60.0, 60.0 | 0, 0 | 4.2, 4.2 |
| Level 8 start, UHD 630 | 1 | 59.6, 51.8 | 11, 204 | 3.2, 3.3 |
| Level 8 start, UHD 630 | 2 | 60.0, 60.0 | 0, 0 | 4.2, 4.3 |

* The late display is real in front too, and the second picture removes the lost refreshes.
* It costs about one more picture between the game and the screen, 17 ms at 60 Hz. The figure counts from the statistics
  DXGI has at the time of the present, so only the difference means something. Input delay itself was not measured.
* With two pictures 7 to 12 times per run one picture stays for two refreshes and the next one is left out. Whether that
  is seen, or only how the statistics are updated, is not known.
* A covered window gets no new statistics at all: `[screen]` lines that never change are no evidence.
* The automatic mode was not among these runs; it uses one picture until it has seen three late ones in two seconds.

## 2026-12-28: switch sooner

In a foreground run of level 8 on the UHD 630 the automatic mode lost 10 refreshes: late pictures came further apart than
the rule allowed (three in two seconds). The rule is now two in ten seconds. Replayed over 29 logged runs, it switches
1.7 s sooner in that run and in no run that did not switch before.
