# Issue 59 on a real laptop with two graphics units, and how fast the game runs there

Follow-up to [issue59-first-frames.md](issue59-first-frames.md), which had no Intel unit to test on. Laptop: Core
i7-8750H, 16 GB, GeForce GTX 1050 Ti (driver 32.0.15.8278), Intel UHD Graphics 630 (driver 27.20.100.9664), 60 Hz.
Game renderer as of 3e19a1b9, built with Visual Studio 2019, no DLSS or FSR, no HD textures. All runs: `play_run.py`,
1280x960 window behind the others, sound off.

## The hang

| Run | Unit | Result |
|---|---|---|
| default start | GTX (Windows' order lists it first) | ok |
| auto, bilinear, point switched in play, 21 s | Intel | ok |
| started with bilinear | Intel | ok |
| the same switches from bilinear, `GSR_SIMPLE_PIXEL_SHADER=0` | Intel | ok |
| 18 benchmark runs below, filter auto | Intel | ok |

No device loss, no display driver event in the Windows log during the first three Intel runs, pictures as on the GTX.
Here DXGI adapter 0 is the GTX, so `GSR_D3D11_ADAPTER=1` selects the Intel unit; the old choice of adapter 0 would not
have failed on this laptop.

So the card choice works on a real laptop of this kind. The hang itself was **not reproduced**, not even with the older
shader, so this says nothing about which change, if any, removes it. The reporter's unit (13th generation) and driver
(31.0.101.4146) are newer. A `[gsr-trail]` log from there is still the next step. The start-up constants fix cannot be
switched off, so it was not compared.

## Speed

`scene_ab_bench.py`, 3 alternating runs each, 8 s windows, median (range).

With the default settings (VSync) every run in Surdana, Catacombs and Northern Tundra C has 60.0 fps on both units.
Without VSync and frame limit:

| Scene | Unit, internal scale | fps | 1 % low | Time in Present |
|---|---|---|---|---|
| Surdana | GTX, 2 (auto) | 109.6 (108.5 to 111.7) | 12.0 ms | 0.1 ms |
| Surdana | Intel, 1 (auto) | 103.4 (103.1 to 103.6) | 14.1 ms | 4.0 ms |
| Tundra C | GTX, 2 (auto) | 77.9 (77.2 to 84.6) | 19.3 ms | 0.1 ms |
| Tundra C | Intel, 1 (auto) | 75.6 (75.3 to 77.1) | 20.7 ms | 0.2 ms |
| Tundra C | GTX, 4 | 43.2 (43.0 to 43.3) | 24.6 ms | 17.9 ms |
| Tundra C | Intel, 2 | 28.4 (28.4 to 28.4) | 36.7 ms | 28.0 ms |

- Tundra C at the automatic scale is held by the processor: the EE thread takes 10.5 to 11.1 ms and the VU1 worker 11.1
  to 11.5 ms of a 12 ms frame, and Present does not wait. A faster card would not help there.
- One scale step up from auto on Intel, or scale 4 on the GTX, makes the graphics unit the limit and drops below 60 fps.
  The automatic choice (`autoScaleLimit` 1 on shared memory) is right for this laptop.

Not measured: scale 3 on the GTX, fullscreen, HD textures, fights, sound, long sessions, battery power.
