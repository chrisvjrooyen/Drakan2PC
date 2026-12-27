# A faster texture enlarger (2026-12-28)

Laptop with a GTX 1050 Ti and a UHD 630, default settings, game in front.

## Problem

Opening the settings page in play froze the picture for 0.9 s on the GTX: about 130 GUI pictures were enlarged one after
another on the render thread (`textureUpscale` 904 ms). The UHD 630 runs at 1x and enlarges nothing.

## Change

* The smooth upscaler works a row at a time on four floats (SSE2, with a plain C++ fallback) instead of a pixel at a time.
* An image built on the render thread (GUI pages) shares its rows with the pool threads (`Pool::shareRows`). The render
  thread works too, so a busy pool only makes it slower, never stuck.

| 256x256 picture | Before | One core | Shared |
|---|---|---|---|
| Smooth x4 | 188.4 ms | 28.3 ms | 8.2 ms |
| xBRZ x4 | 24.5 ms | | 8.2 ms |
| xBRZ x8 | 189 ms | | 56.5 ms |

In the game (menu recipe, GTX): inventory page 138 -> 17 ms, everything enlarged in the run 6749 -> 1821 ms.

## Same pictures

`gsr_test_texup` keeps the former upscaler (`texup_reference.h`) and compares 420 images: 0 differ, shared or not, mips
included.

## Left

* The map page still has one 80 ms step (a single 256x256 xBRZ x8 picture).
* The settings page froze the picture for 336 ms in the final play test, against 916 ms before: better, not gone.

## Play test of the final build

12 levels on both chips, game in front, default settings, 24 s of running, jumping and swinging each. 21 of 24 runs averaged
60.0 fps. The others: level 8 on the UHD 630 59.1 (20 lost refreshes; 59.6 and 10 in the test before the changes, and
between 59.8 and 60.0 in six runs in between), level 3A on the GTX 59.8 (4 lost, as before), level 1D on the GTX 59.2 (the
settings page above). The level 1D runs are play only for the first 20 s. Not covered: HD textures, fullscreen, modern
water, long sessions, battery.
