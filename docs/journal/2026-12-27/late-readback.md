# The per-frame read-back no longer stops the game (2026-12-27)

Laptop of [issue59-intel-laptop-test.md](issue59-intel-laptop-test.md). In views with a light to test, the game reads a
32 row probe image back from the renderer once per frame (`1dda88` / `1dbfa8`,
[perf-round2.md](../2026-11-12/perf-round2.md)) and waited about 8 ms for it in the Catacombs.

`PS2X_READBACK=late` is now the PAL default: the read gets the bytes of the same caller's previous read. `eager` is the
old default.

## Measured

Catacombs, GTX 1050 Ti, scale 2x, vsync on, 12 s windows, two runs each, same build:

| Read-back | fps | 1 % low ms | longest ms | wait per read ms |
|---|---|---|---|---|
| eager | 60.0 | 25.0 (25.0 to 25.1) | 31 (26 to 36) | 8.2 |
| late | 60.0 | 17.1 (17.1 to 17.1) | 33 (33 to 33) | about 0.05 |

The CPU time of the threads is the same: the change removes a wait, not work. Single missed refreshes (33 ms) remain.

## Are the bytes right?

`PS2X_READBACK_VERIFY=1` compares each late answer with the blocking read:

| Card | Scene | Compared | Different |
|---|---|---|---|
| GTX 1050 Ti | Catacombs | 1,734 | 0 |
| UHD 630 | Catacombs | 1,254 | 0 |

`arena-1e` was tried too and did no repeated read in the run, so it shows nothing. The November counts were 4 of 1,838
different over five scenes. A light can therefore react one frame late now and then. The screenshots of both modes show
the same lighting. Reads over 16 KiB (screen grabs) still wait.

## The frame queue stays off

`frameQueue()` was on whenever the configured read-back mode was `late`, so the new default first switched the frame
queue on as well. It is off by choice (uneven frames under a second GPU load,
[ootf-cpu-frame.md](../2026-11-14/ootf-cpu-frame.md)). It now has its own value, `configuredFrameQueue()`, set from
`[video] frame_queue`. The log line `[readback] frame queue: ...` shows when it is on.
