# AMD FSR upscaling next to DLSS (2026-12-22)

Goal: the DLSS modes for players without an RTX card, and FSR as a choice on every GPU. DLSS stays the default where it
runs, and the frame with upscaling off does not change.

## What was added

| Part | Files |
| --- | --- |
| Pinned download of AMD's FSR SDK v2.4.0 | `scripts/buildtool/fetch_fsr_sdk.py`, `fsr.lock.json`; `Build-LocalGame.ps1 -AcceptAmdFsrLicense / -FsrSdkDirectory / -NoFsr`; `Build-Drakan.ps1 -EnableFsr` |
| Loader with a signature check (signer "Advanced Micro Devices") | `runtime/gs/src/fsr_runtime.*`, `signed_module.*` |
| The upscaler (`gsr::Upscaler` on Direct3D 12) | `runtime/gs/src/fsr_upscaler.*`, `fsr_stub.cpp` for builds without the SDK |
| Vendor choice | `gsr/upscaler_choice.h` (policy), `upscaler_factory.*`, `[video] upscaler = auto / dlss / fsr`, `DRAKAN_UPSCALER` |
| Settings page | section "Upscaling": row "Upscaler", the mode row under the name of the vendor in use |

`auto` tries DLSS where its module, `nvngx_dlss.dll` and an NVIDIA GPU are present, and FSR when NGX refuses the card or
when there is no NVIDIA GPU. A vendor that the player named is never replaced: the page shows the reason instead.

## Which FSR runs

AMD's upscaler DLL (4.1.2.4555) holds several versions and picks one for the GPU. On the RTX 5080 it offers 3.1.6 and
2.3.4 and creates 3.1.6. The machine learning version (FSR 4) is offered by AMD's driver on Radeon cards only. **It was
not run here: this PC has no AMD GPU.** The status line shows the version that was created.

## Inputs

The same textures and numbers that DLSS gets: RGBA16F colour (display referred, sRGB encoded), R32F depth, RG16F motion,
RGBA16F output, jitter and motion in render pixels.

| Input | Value | Why |
| --- | --- | --- |
| Depth | `DEPTH_INVERTED` and `DEPTH_INFINITE`, `cameraNear` = near plane (32 units) | The projection is reversed with an infinite far plane; FSR then uses near / depth only |
| Jitter | as applied to the geometry, +x right, +y down | checked with a synthetic picture, all other signs are worse |
| Motion | previous minus current pixel, no jitter, scale 1 | same check |
| Exposure | 1, no auto exposure | The colour is already display referred |
| Colour | `NON_LINEAR_COLORSPACE`, sRGB | Read by FSR 4 only; 3.1 ignores it |
| `viewSpaceToMetersFactor` | 1 / 500 | 500 world units are about a metre |
| Sharpening | off | `sr_combined` sharpens the picture of either vendor |
| Alpha | from the raster | as for DLSS |

## The hand-over between Direct3D 11 and 12

D3D11 signals a fence and flushes, the D3D12 queue waits for it, upscales and signals back, D3D11 waits for that on the
GPU. The CPU waits for nothing. Colour, depth, motion and output are the renderer's own textures, made shareable, so
there is no copy; a texture that is not shareable goes through a shared twin (same picture, 23.63 dB against 23.63).

Measured with `gsr_test_fsr_upscaler time` (one upscaler alone, 250 calls a second, RTX 5080, 10 compiler processes of
other sessions running, no other game; two rounds of 640 calls each, medians of both rounds):

| 2560x1440 -> 3840x2160 | GPU, own timestamps | GPU, D3D11 timeline | CPU time of the call on the renderer's thread |
| --- | --- | --- | --- |
| FSR 3.1.6, recorded in the call | 0.60 to 0.71 ms | 1.14, 1.17 ms | 375, 426 us |
| FSR 3.1.6, compute queue | 0.61 to 0.71 ms | 1.16, 1.15 ms | 383, 370 us |
| FSR 3.1.6, recorded on a worker thread (not in the game) | 0.60 to 0.71 ms | 1.23, 1.22 ms | 122, 121 us |
| DLSS quality (preset default) | | 1.27, 1.27 ms | 119, 114 us |

Parts of the 400 us: signal and flush 96 to 124 us, recording 136 to 165 us, submission 58 to 79 us, waiting for a free
slot 0 to 1 us, the D3D11 fence wait 3 us. So:

- A worker thread that records and submits takes about 0.25 ms off the renderer's thread in this test. **It was left
  out.** In the measured scenes that thread is not the limit (see "Speed in the game"), so the frame should not get
  shorter; that is reasoned from the thread times, not measured. It would also add a thread, a queue and their error
  paths.
- The compute queue changes nothing and stays a switch (`DRAKAN_FSR_QUEUE=compute`).
- One frame of pipelining is not worth its frame of delay: nothing waits on the CPU, and the GPU part is under 1.3 ms.
- The first context takes 0.26 s (up to 1.6 s with a cold driver cache), later ones 0.12 s: a short stop when it is
  switched on or the size changes.

## Tuning values

The runtime has five tuning values. None beats AMD's defaults on the synthetic picture (40 frames, slow, still and fast
motion): `velocity factor` 0 loses 1.4 to 3.2 dB in motion, `accumulation added per frame` 0.15 gains 0.8 dB on a still
picture only and 0.66 or more loses 0.3 dB there, the others change less than 0.1 dB. The defaults stay.

## Picture against DLSS

56 consecutive frames of four scenes were recorded from the game with `GSR_TEMPORAL_DUMP_DIR` (30 fps world, DLSS
quality at 1080p: 1024x1024 -> 1536x1536) and given to both upscalers with `gsr_test_fsr_upscaler replay`: same colour,
depth, motion, jitter. Medians over 50 frames; "detail" is the mean Laplacian of the brightness, "change" the mean
difference to the previous output frame along the motion (both of 255, lower change = steadier):

| Scene | Detail FSR / DLSS | Change FSR / DLSS | PSNR between them |
| --- | --- | --- | --- |
| Surdana, walking in grass | 5.45 / 5.63 | 3.08 / 2.87 | 39.2 dB |
| Surdana, camera turn (leaves, house, pond) | 4.92 / 5.94 | 1.21 / 1.25 | 41.4 dB |
| Islands, camera turn (the camera ends inside a cave wall, no water in view) | 1.32 / 1.61 | 1.03 / 1.09 | 46.7 dB |
| Ravenshold, flying and turning over water, snow | 1.94 / 2.02 | 3.54 / 3.82 | 38.1 dB |

Looked at as sheets (`build/review/fsr/pictures`): FSR is a little softer than DLSS in turns, and its grass is slightly
blockier while walking. Outlines, leaves, the pond and its ray-traced reflections look the same. Neither shows trails
behind Rynn or Arokh.

**One visible fault: snow.** FSR shows the flakes in Ravenshold clearly fainter than DLSS. They are blended over the
picture without depth or motion of their own, so FSR treats them as noise on the sky behind them. AMD's remedy is a
reactive mask that says where to trust the new frame more. What was tried:

- AMD's own mask generation (`GENERATEREACTIVEMASK`) from the colour before and after the water pass (0.02 ms of GPU
  time at 2560x1440 -> 3840x2160): no visible change on water (PSNR to DLSS +0.13 dB in one scene, 0.00 in the others)
  and none on snow, which is in both pictures. Removed again.
- The alpha channel of the raster shows the flakes, but also every ground texture that is blended by alpha. As a mask it
  would switch the history off on most of the ground.
- A mask that covers only the flakes needs either a second draw of each blended batch on the GS worker or a copy of the
  picture before the first of them. Both cost time in every frame, so this was not built.

## Speed in the game

Owner's settings (borderless, uncapped, scale auto, HD textures, modern water with ray-traced reflections and shadows).
The attached screen is 1920x1080; the 4K runs use a borderless window of 3840x2160 (`PS2X_GS_SCALE=5`, screenshots are
3840x2160). Upscaling off, DLSS quality and FSR quality follow each other in one run.

First series, exe of round 1 (582276c1), FSR recorded in the call, 3 runs per scene, 7 s per mode and run, order rotated
(`scene_ab_bench.py --cycle video.upscaler+video.dlss=dlss+off,dlss+quality,fsr+quality`). World fps, median (lowest to
highest):

| Scene | Sizes | Off | DLSS quality | FSR 3.1.6 quality |
| --- | --- | --- | --- | --- |
| Ravenshold, 4K window | 1706x1706 -> 2560x2560 | 128.5 (125.7 to 130.1) | 151.4 (151.1 to 151.8) | 157.3 (157.1 to 158.6) |
| Surdana, 4K window | 1706x1706 -> 2560x2560 | 129.1 (121.3 to 144.0) | 126.8 (113.1 to 134.6) | 139.0 (115.0 to 140.2) |
| Surdana, 1080p | 1024x1024 -> 1536x1536 | 120.9 (118.7 to 144.6) | 103.7 (95.2 to 123.1) | 115.1 (95.8 to 139.6) |

Ravenshold at 4K is limited by the GPU and both upscalers win in 3 of 3 runs. The Surdana rows are inside the spread:
no result (up to 18 compiler processes of other sessions ran beside the first 1080p run).

**Second series, paired.** Exe of round 2 (ae117189), 1920x1080, 1024x1024 -> 1536x1536. The mode changes every 5 s
through the settings, the order rotates, and each difference is taken inside its round. Compilers beside it: median 0,
highest 4 in the first run, none in the others. Milliseconds per frame, median (lowest to highest):

| Scene | Rounds | Off | DLSS quality | FSR quality | DLSS minus off | FSR minus off |
| --- | --- | --- | --- | --- | --- | --- |
| Surdana | 9 | 5.95 (5.51 to 6.32) | 6.09 (5.82 to 6.16) | 6.10 (5.56 to 6.25) | -0.01 (-0.37 to +0.55), lower in 5 | +0.07 (-0.71 to +0.43), lower in 4 |
| Surdana, no profiling | 8 | 5.53 (5.44 to 5.60) | 5.55 (5.48 to 6.14) | 5.56 (5.50 to 5.84) | +0.04 (-0.08 to +0.59), lower in 1 | +0.07 (-0.09 to +0.29), lower in 2 |
| Ravenshold | 5 | 4.13 (4.07 to 4.27) | 3.97 (3.87 to 4.18) | 3.94 (3.70 to 4.12) | -0.16 (-0.22 to -0.08), lower in 5 | -0.23 (-0.43 to -0.04), lower in 5 |

- The 14 % loss with DLSS in Surdana of the first series does not come back. What is left is about 1 % at most.
- Surdana is limited by the VU1 thread (5.20 of 5.53 ms per frame), so less GPU work buys nothing there. The GPU's own
  world time falls in 9 of 9 rounds, by 0.27 ms with DLSS and 0.33 ms with FSR.
- Profiling (`GSR_PROFILE`, pass timing) does not make the upscalers look worse than off.

**The long call in Ravenshold is waiting, not work.** There `record+submit` had a median of 1.4 ms (0.6 to 1.8) against
0.16 to 0.26 ms in Surdana. That figure includes the wait for a free frame slot (three frames may be on their way). The
frame lasts as long as the GPU needs (6.50 ms per frame, 6.37 ms of GPU time), the GS worker's CPU time per frame is the
same as with DLSS (4.83 against 4.93 ms), and the time inside `Present` drops from 1.75 to 0.15 ms: the renderer waits
for the GPU in one place instead of the other. This is concluded from those four numbers; the wait was not timed by
itself.

## A lost Direct3D 12 device

Found because a trial build with a worker thread ended with 0xc0000409. The debugger showed the reason: AMD's upscaler
DLL throws a C++ exception through its C interface when the device is lost during a call, and nobody caught it.

`gsr_test_fsr_upscaler step lost-*` removes the device (`ID3D12Device5::RemoveDevice`). Release builds, RTX 5080:

| Device lost | Before the fix | With the fix |
| --- | --- | --- |
| during the first evaluations, 16 moments (0 to 6 ms), one process each | 7 end with 0xc0000409, 9 fail the check | 16 pass |
| after one evaluation | FSR goes on reporting success | stops at the next evaluation |
| before the first evaluation | FSR fails in every frame and never says that it has ended | stops at once |

What was done:

- `fsr_runtime` turns an exception from any of AMD's five entry points into an error code. Frame generation gets its
  functions from there too. The catch also worked in a build with `/EHsc`; `/EHs` is set because `/EHsc` allows the
  compiler to drop it.
- Recording and submitting return success on a removed device, so FSR asks for its state in every evaluation.
- The first failure of any kind is final (`Upscaler::failure`). The frame of the loss is scaled without FSR; then
  `sr_combined` drops it and the renderer takes the path it has for an upscaler that could not be created: full size,
  no retry, the reason in the settings (English and Russian).
- An adapter gives out its lost device for as long as anything holds it, and FSR can not start before that ends. After a
  loss in the middle of a call AMD's runtime sometimes keeps it. So the text asks for a restart of the game, the safe
  advice in every setup.

In the running game (round 3, d4dd7b5d, Surdana, 1920x1080, `GSR_TEST_FSR_DEVICE_LOSS=500`), one run with ray-traced
reflections and shadows on and one with both off:

- FSR stops with one log line. That frame is scaled without it, and no world is drawn at 1024x1024 any more.
- The ray pass loses the same device in the same moment. Ray-traced water and shadows fall back to the native ones.
- Upscaling off and on does not bring FSR back in either run. Probably the ray pass still holds the device: modern water
  was on in both. That is concluded from the library test, where FSR starts again once nobody holds it; it was not
  checked in the game. DLSS starts, it runs on Direct3D 11. The game quits with exit code 0.

A graphics reset is rare, so the ray pass was not changed for it. Not tried: the game without modern water, and the same
fault in AMD's frame generation DLL.

## What a player does

Games of round 2 and round 3 (before and after the fix above), FSR quality, one run each, exit code 0, normal shutdown,
no error lines: quit; the window's close button; 21 upscalers in one run by switching FSR, off, DLSS and balanced every
0.9 s; borderless to a window and through 1280x720, 1600x900, 1280x960, 800x600, 1600x900 and back. The upscaler follows
every size.

## Open

- FSR 4 (machine learning) and any AMD or Intel GPU: not run, this PC has an RTX 5080 only.
- Faint snow, see above.
- After a lost Direct3D 12 device, FSR and ray-traced water need a restart of the game.
- The setup page for the FSR download was not compiled: there is no Inno Setup compiler on this PC.

## Proposed text for docs/reference/dlss.md

> ### AMD FSR next to DLSS
>
> - The upscaling modes have two vendors: `[video] upscaler = auto | dlss | fsr` (env `DRAKAN_UPSCALER`). `dlss` stays
>   the key of the quality mode for either one. `auto` takes DLSS where NGX accepts the card, else FSR, else off with a
>   reason. A vendor that was named is never replaced.
> - FSR runs on every GPU with Direct3D 12 through AMD's signed DLLs (`amd_fidelityfx_loader_dx12.dll`,
>   `amd_fidelityfx_upscaler_dx12.dll`), which the build fetches after the player accepts AMD's licence. AMD's loader
>   picks the version: 3.1.6 on the RTX 5080. The machine learning version for Radeon cards has not been run.
> - It gets the textures and numbers that DLSS gets. They are shared with Direct3D 12 in place, ordered by two fences.
> - Known fault: snow flakes and other small blended particles are fainter than with DLSS, because they have no depth or
>   motion of their own. A reactive mask for them needs a second draw of each such batch or a copy of the picture.
> - After an error FSR stops: one log line, no retry, and the game draws at full size. The settings page says why. Turning
>   upscaling off and on starts it again, except after a lost graphics device. After a lost graphics device (driver reset)
>   ray-traced water and shadows stop as well, since they use the same Direct3D 12 device. **Only a restart of the game
>   brings both back for certain.** DLSS can still be chosen.
> - AMD's DLLs throw C++ exceptions through their C interface when the device is lost. Call them through `fsr::load`
>   only, which returns an error code instead, and do not use a context again after an error.

## Proposed rows for docs/reference/env-flags.md

| Variable | Values | Default | Meaning |
| --- | --- | --- | --- |
| `DRAKAN_UPSCALER` | `auto`, `dlss`, `fsr` | ini | Vendor of the upscaling modes. |
| `DRAKAN_FSR_DIR` | folder | the executable's | Where AMD's DLLs are. |
| `DRAKAN_FSR_QUEUE` | `compute` | direct queue | Queue of the FSR work; no gain measured on the RTX 5080. |
| `GSR_UPSCALER_TOGGLE` | `<s>:<list>` | off | Every s seconds the next of `dlss`, `fsr`, `off` upscales. Renderer only: the EE keeps capturing for the configured mode, so use the settings (`scene_ab_bench.py --cycle`) to compare whole frames. |
| `GSR_TEST_FSR_DEVICE_LOSS` | number n | off | Test aid: FSR removes its own Direct3D 12 device at its n-th evaluation, once. |
| `GSR_UPSCALE_TIMING` | any | off | With FSR: `[fsr]` lines, medians of 300 calls: GPU time and the CPU time of each part. |

## On AMD hardware (23 December 2026)

The processor of the test PC has an AMD graphics unit after all (Ryzen 7 9800X3D, "AMD Radeon(TM) Graphics", driver
32.0.13036.4). `gsr_test_fsr_upscaler` now follows `GSR_D3D11_ADAPTER`, so it can run there:

| | AMD graphics unit | RTX 5080 |
| --- | ---: | ---: |
| Version that FSR creates | 3.1.6 | 3.1.6 |
| Picture test, 40 frames against the truth | 23.45 dB | 23.48 dB |
| Difference between the two pictures | 48.45 dB, mean 0.17 of 255 | |
| Life cycle and device loss steps | pass | pass |
| 1024x1024 to 1536x1536, one frame | 12.5 ms | 0.61 ms |

So FSR works on an AMD driver. The unit has two compute units and says nothing about the speed of a Radeon card. The game
itself was not run on it, and FSR 4 is still not tested.
