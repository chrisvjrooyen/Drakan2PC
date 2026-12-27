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
