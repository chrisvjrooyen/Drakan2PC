# FSR on a GTX 1050 Ti and an Intel UHD 630, and the hang on Intel

Laptop: GTX 1050 Ti (driver 32.0.15.8278), UHD 630 (8086:3e9b, driver 27.20.100.9664), 60 Hz. HD textures on, level 8,
running and turning for 24 s, window 1280x960. FSR 3.1.6.

## The hang

With an upscaling mode on, every one of nine runs on Intel lost the device (`DXGI_ERROR_DEVICE_HUNG`) within a few
frames of FSR's start, in levels 8 and 1A. FSR was not the cause:

- `gsr_test_fsr_upscaler` runs on the same chip (3.7 ms for 340x340 to 512x512).
- CPU waits between the two devices, copies instead of shared textures, a compute queue, model motion on the CPU and
  `GSR_UPSCALE_WINDOW_OUTPUT=0` all still hung.
- `[gsr-trail]` lists what was sent, not where the GPU stands. The new `GSR_GPU_PASS_WAIT=1` waits after every pass. It
  named `worldEntry` in both runs, then the depth draw in it (`stretchDepth`).
- `dlaa` renders at full size, so nothing is resized: no hang.

`stretchDepth` writes depth only and set no blend state, so it ran with the one of the last world draw, which can be a
two-source blend. Its shader has no second colour output. With the blend reset before the draw: no hang in five runs
(two at 1x before the final build, one at 1x and two at 2x with it); with the old state in the same build: hang. The
other full-screen draws of the renderer set their own blend state or run in an isolated context state. That the
two-source blend is what the chip trips over fits the evidence but was not isolated further.

The step only runs with an upscaling mode on. Issue 59 was reported without one, so this is not known to explain it.

## Speed, frame limit off (fps, each run)

| Chip, scale | Off | FSR quality |
| --- | --- | --- |
| GTX, 2x (automatic) | 122.3, 114.7 | 106.4, 100.7 |
| GTX, 4x | 52.7, 53.3 | 72.1, 69.5 |
| Intel, 1x (automatic) | 85.2, 101.1 | 55.2, 55.1, 55.2 |
| Intel, 2x | 32.8, 34.2 | 22.7, 22.6 |

GTX 2x performance mode: 104.2, 102.5. FSR pays on the GTX only at 4x, and there still with frames over 25 ms. On Intel
it costs more than the smaller picture saves: `evaluate` 4.1 to 4.3 ms and `modelMotion` 5.1 to 5.5 ms a world. The
default stays off. DLSS is refused by both chips; `auto` falls back to FSR.

Pictures: still images only. Slightly softer at 2x on the GTX, about equal at 4x. A yellow-green glow in some Intel
pictures is an enemy's spell; it is in runs without FSR too. Motion was not judged.

## Scale 8 on Intel

The device loss at scale 8 (2026-12-27, `gpu-vertex-default.md`) was not reproduced with `GSR_GPU_PASS_WAIT=1`: single
passes took up to 490 ms and one 2059 ms, and all finished. That looks like too much work for Windows' limit of about
two seconds, not a draw that never ends. One run.

## Tests

`gsr_test_synthetic`: GTX 508 of 508, Intel 507 (`wall-floor contact darkens at 3x`, fails without this change too).
`gsr_test_fsr_upscaler` passes on both chips.
