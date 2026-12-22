# DLSS 5 neural rendering through NGX (2026-12-22)

Goal: bring DLSS 5 neural rendering (NR) back with NVIDIA's newest signed model (`nvngx_dlssnr.dll` 310.9.16), without
the Streamline bridge that was removed in October, and say what it costs and what it does to the picture.

## How it is called

NR is NGX feature 18 (`NVSDK_NGX_Feature_Reserved18` in the public headers). `runtime/gs/src/dlssnr_ngx.*` creates and
evaluates it with named NGX parameters (`DLSSNR.*`) on a Direct3D 12 device, with four shared textures and two shared
fences between it and the Direct3D 11 renderer (`nr_interop.*`).

**NVIDIA does not publish these parameter names.** They follow the neural rendering module of VODKA (GPL-3.0, see
`THIRD_PARTY.md`) and may change with a runtime version. So the module

- checks the Authenticode signature (valid, signer NVIDIA Corporation) and the version (310.9.x, build 16 or later)
  before NGX sees the file, and keeps the file open so that it cannot be swapped;
- asks NGX whether the feature is available and shows NGX's reason when it is not;
- checks every return code. A failed evaluation leaves the game's own picture; eight in a row, or a lost device, switch
  NR off with a status line.

Not ported, on purpose: the loader for modified models ("openNR"), every driver or capability override, and VODKA's
patch of what the model sees of its calling module. The signed model did not need any of them here.

## What NGX reports (RTX 5080, driver 617.14)

| Device | Available | FeatureInitResult |
| --- | --- | --- |
| Direct3D 12 | 1 | 1; needs driver 615.00 or later |
| Direct3D 11 | 0 | 0xbad00001 (not supported) |

So the feature cannot run on the renderer's own device: the hand-over to Direct3D 12 is required.

## What the options do

Standalone probe (`build/nr-probe`, not committed), one 2560x1440 picture of the Surdana meadow, flat motion, preset B,
mean change against the input in steps of 255:

| Option | Result |
| --- | --- |
| `Intensity` 0 / 0.5 / 1 | 0.00 (bit-identical to the input) / 2.18 / 4.37: a true strength, and it costs the same at any value |
| `Style` 0 standard / 1 natural / 2 cinematic | 2.73 / 4.37 / 2.41 |
| `LocalStructureStrength` 0 / 0.5 / 1 | 0.27 / 2.23 / 4.37: nearly all of the change is this local contrast |
| `LocalToneStrength` 1 (default 0) | 6.50 |
| `SkinStructureStrength`, `UseAutoMask` | small changes here (4.36, 4.36); no face in this picture |
| `UICorrection` | no change on a picture without a UI texture |
| render-sized depth and motion | bit-identical to full-sized ones |
| history reset on every frame | 1.0 away from the settled result |
| `Hint.Render.Preset` auto | the same as B |

**Motion.** A window that slides 12 x 6 pixels per frame over a still screenshot has a known right answer (the still
picture's own NR result). Distance to it: motion scale 1 gives 0.47, no motion 2.53, half 2.66, reversed 2.27, double
1.03, no history 0.87. Render-sized vectors with scale 1 give exactly the same picture as full-sized ones, so the
runtime scales them itself. Wrong vectors are worse than no history.

**No reduced-size mode.** `DLSSNR.ScalingRatio` 0.5 to 0.95 gives a bit-identical picture at the same cost, with and
without the ratio callback (which only knows 1.0 and 0.85). An input smaller than the output fails with 0xbad00005. As
with 310.8, the cost follows the pixels it is fed.

## Cost, standalone

GPU ms of the evaluation (time stamps, median of about 20 frames, GPU otherwise idle), and video memory with the test's
own textures:

| Size | A | B (fast, auto) | Memory A / B |
| --- | --- | --- | --- |
| 3840x2160 | 12.07 | 6.92 | 876 / 809 MB |
| 2560x2560 | 9.79 | 5.6 | 759 / 693 MB |
| 2560x1440 | 5.6 | 3.2 to 3.9 | 549 / 484 MB |
| 1920x1080 | 3.79 | 2.65 | 443 / 378 MB |
| 1706x1706 | 4.68 | 2.71 | 496 / 431 MB |
| 1280x1280 | 3.38 | 1.93 | 405 / 340 MB |

The old 310.8 model took 12.5 ms at 3840x2160, so preset A costs what the old model did and preset B a little over half.
Creating the feature takes 0.1 to 0.4 s, starting the runtime before it 1 to 4 s. The evaluate call takes 0.2 to 0.8 ms
of CPU time.

The cost has a fixed part: about 1.1 ms at 640x360, 1.8 ms at 1280x720, then about 0.7 ms per million pixels (preset B).

## Half size: the cheap mode

Because the runtime has no reduced-size mode, the renderer makes one (`dlssnr_compose.*`): the picture is averaged 2x2, the
model works on that, and only the change it made there (its output minus its input) is enlarged and added to the full
picture. The picture keeps its own fine detail, and a model that changes nothing leaves every bit as it was (tested on
the software rasterizer, `gsr_test_dlssnr_compose`).

How close is that to the model at full size? Finished 2560x1440 screenshots of the game (1920x1080 for the cave), no
real guides, preset B, natural:

| Scene | Change at full size | Half size: distance to that | Correlation of the change | Third size |
| --- | --- | --- | --- | --- |
| Ravenshold flight | 1.61 | 1.28 | 0.76 | 0.57 |
| cave | 1.34 | 0.77 | 0.87 | 0.77 |
| river, modern water | 1.54 | 1.42 | 0.74 | 0.55 |
| flight over snow | 2.52 | 1.49 | 0.89 | 0.81 |
| ice cave | 1.65 | 1.22 | 0.81 | 0.67 |

The model then gets depth and motion that are larger than its picture. That is fine: with full-sized and with half-sized
guides the result is bit-identical (motion scale 1 in both cases).

So half size gives the same kind of change, not the same picture, and a third of the size is too far off to be worth it.
Half size also works with DLSS off, where render resolution is the same as output resolution.

## Cost in the game

Surdana meadow, the owner's settings (modern water, ray reflections and ray shadows on, uncapped, DLSS off unless named),
natural, preset B, the game's colours, so the compose pass is included. NR changed state every 4.5 s inside one run, off
between the others. Median and range of the one-second fps samples; "added" is the frame time against the off spans just
before and after (2 or 3 pairs per row). No other game and no compiler was running when it began. The attached screen is 1920x1080 at
60 Hz: the 4K rows come from a 3840x2160 window that reaches past the screen, and all fps are presented frames.

**4K window, world 2560x2560:**

| DLSS | NR | Model's picture | fps | Added per frame | GPU time of the model |
| --- | --- | --- | --- | --- | --- |
| off | off | | 149 (124 to 164) | | |
| off | output | 2560x2560 | 77 (75 to 78) | 6.2 ms | 5.67 ms |
| off | half | 1280x1280 | 110 (108 to 111) | 2.5 ms | 1.94 ms |
| quality | off | | 132 (122 to 143) | | |
| quality | output | 2560x2560 | 75 (74 to 77) | 5.9 ms | 5.67 ms |
| quality | render | 1706x1706 | 100 (98 to 101) | 2.5 ms | 2.73 ms |
| quality | half | 1280x1280 | 106 (105 to 106) | 1.6 ms | 1.98 ms |
| performance | off | | 169 (148 to 174) | | |
| performance | output | 2560x2560 | 83 (82 to 83) | 6.1 ms | 5.68 ms |
| performance | render | 1280x1280 | 125 (123 to 125) | 2.2 ms | 1.94 ms |
| performance | half | 1280x1280 | 122 (121 to 123) | 2.2 ms | 1.96 ms |

**1080p window, world 1536x1536:**

| DLSS | NR | Model's picture | fps | Added per frame | GPU time of the model |
| --- | --- | --- | --- | --- | --- |
| off | off | | 173 (149 to 211) | | |
| off | output | 1536x1536 | 137 (131 to 138) | 1.5 ms | 2.40 ms |
| off | half | 768x768 | 161 (155 to 163) | 0.5 ms | 1.32 ms |
| quality | off | | 174 (162 to 177) | | |
| quality | output | 1536x1536 | 154 (153 to 155) | 0.7 ms | 2.40 ms |
| quality | render | 1024x1024 | 173 (170 to 175) | 0 | 1.58 ms |
| quality | half | 768x768 | 172 (164 to 178) | 0 | 1.32 ms |

- **Do not read DLSS against no DLSS from these tables.** Those blocks ran almost a minute apart and their ranges overlap
  (149 and 132 fps at 4K without NR). Only the rows within one DLSS mode were alternated.
- At 4K the graphics card is the limit, so the whole cost of the model reaches the frame rate. At 1080p the processor is
  the limit and part of the cost disappears in time the card had to spare, all of it with DLSS Quality.
- Switching NR in the PC settings while the game runs gives the same numbers: 151 fps off, 77 to 79 on at output size,
  112 at half size, 153 off again.
- Keeping the game's colours costs about 0.3 ms of GPU time at output size and 2560x2560 (two runs, 12.8 against 13.1 ms
  per frame). At half size it costs nothing measurable, because that size needs the pass anyway.
- **Hand-over.** The renderer's worker thread spends 0.35 to 1.4 ms per frame on it. The rest of its time in the call (up
  to 9 ms) is waiting for a graphics card that is still busy with earlier frames.
- **Video memory** (what appears on creation, with the shared textures): 770 to 850 MB at 2560x2560, 265 MB at half size,
  450 MB at 1706x1706. The compose pass adds about 105 MB at output size and 2560x2560 (two pictures of 8 bytes per pixel,
  calculated).
- **Switching on** stopped the game for 0.8 to 4.2 s every time, because switching off shut NGX down. Starting NGX is what
  takes the time: 1.0 to 2.0 s in a standalone probe (seven starts), against 0.03 s for the Direct3D 12 device and 0.09 to
  0.25 s for the feature in the game (118 times, median 0.14 s). In the probe the feature took 0.4 to 3.3 s; why is not
  known.
- **NGX now stays ready while NR is off** and only the feature is released (f7e7cdd5). Ten times on and off in one run
  (4K window, output size, build c0415ed3): the first switch-on took 2.1 s plus 0.25 s for the feature, the other nine 0.15
  to 0.17 s in all. Switching off releases the feature in about 0.05 s. A change of size takes 0.1 to 0.25 s.

  | | Video memory of the game | Its private memory |
  | --- | --- | --- |
  | before the first use | 1752 MB | 2906 MB |
  | on, first time | 2749 MB | 3965 MB |
  | off, first time | 1806 MB | 3123 MB |
  | on, tenth time | 2551 MB | 3761 MB |
  | off, tenth time | 1608 MB | 2974 MB |

  So nothing grows. The game gave back about 200 MB of its own in the middle of the run.
- **Ending.** The game quits with exit code 0 with NR on and with NR off after use, both with and without DLSS SR. When the
  Direct3D 11 device is lost (pretended, `GSR_TEST_DEVICE_LOSS`) it ends in order as before. When the Direct3D 12 device
  that FSR, the ray effects and NR share is really removed (`GSR_TEST_FSR_DEVICE_LOSS`), NR switches itself off, the game
  goes on, and switching NR on again is refused with a reason until the game is restarted.

**Other scenes and preset A**, 4K window, world 2560x2560, build d4dd7b5d, same method:

| Scene | DLSS | Preset | off | output | half | Added per frame, output and half |
| --- | --- | --- | --- | --- | --- | --- |
| Ravenshold | off | B | 128 (87 to 165) | 71 (70 to 73) | 99 (95 to 101) | 6.3 and 2.4 ms |
| Ravenshold | performance | B | 178 (172 to 193) | 87 (86 to 88) | 131 (128 to 134) | 6.0 and 2.1 ms |
| Surdana | off | A | 116 (108 to 140) | 58 (56 to 60) | 93 (91 to 96) | 8.8 and 2.0 ms |
| Wartok Canyons (converted) | off | B | 50 (46 to 62) | 50 (47 to 58) | 54 (49 to 62) | inside the spread |

- Ravenshold costs what Surdana costs.
- Preset A takes 9.8 ms at 2560x2560 and 3.4 ms at 1280x1280. B, which auto picks, takes 5.6 and 2.0 ms.
- In Wartok Canyons NR takes no measurable frames, although the model takes the same 5.6 ms: the processor holds that level
  at about 50 fps (the VU1 worker thread is busy 81 to 100 % of the time), and the graphics card does it in time it had
  to spare.

**What it leaves.** NR only ever takes frames away. To stay above a frame rate at 4K, the game without NR has to reach:

| Goal | NR at output size (6.2 ms) | NR at half size (2.5 ms) |
| --- | --- | --- |
| 60 fps | 96 fps | 71 fps |
| 120 fps | 470 fps, not reachable | 171 fps |

In Surdana that means: above 60 with every setting, above 120 at 4K only with NR at half or render size and DLSS
Performance (122 to 125 fps), and at 1080p with every setting.

**Recommended size:** half at 4K, output at 1080p. Half size gives an equally strong effect for 40 % of the cost, and its
motion is as calm (see below).

## The colour shift, and why the game keeps its own colours

With its own colours the model turns Rynn's brown clothes purple and her skin pink, and her white boots blue. Shift in
CIELAB on the same frames of the game (mean over the picture; preset B, tone 0, strength 1):

| Frame | Style | Lightness change | Colour change, its own colours | Colour change, the game's colours kept |
| --- | --- | --- | --- | --- |
| Surdana meadow, 2560x1440 | natural | 1.62 | 2.21 | 0.95 |
| | standard | 1.17 | 1.42 | 0.61 |
| | cinematic | 0.94 | 1.28 | 0.50 |
| the farmer's face, 2560x2560 | natural | 0.71 | 1.12 | 0.29 |
| | standard | 0.46 | 0.85 | 0.22 |
| | cinematic | 0.85 | 0.86 | 0.50 |
| Rynn's face, 2560x2560 | natural | 1.09 | 2.36 | 0.56 |
| | standard | 0.71 | 1.00 | 0.34 |
| | cinematic | 1.06 | 1.01 | 0.60 |

- Another style does not cure it. White boots move by -4.5 on the blue-yellow axis with natural (blue), +3.0 with
  standard and +3.5 with cinematic (yellow).
- `LocalToneStrength` 1 makes it worse: colour change 2.6 (natural), 4.3 (standard) and 5.3 (cinematic) in the meadow.
- Half size shifts a little more than full size, in the same direction (meadow 2.32, Rynn 2.98).
- **It is the model's look, not a wrong input.** The picture goes in display-encoded, as in VODKA, and none of the known
  option names is about a colour space. Fed with linear light the model shifts colours as much (2.32 in the meadow), in
  other places. Fed with red and blue swapped it shifts less (1.27), but it then makes the farmer's lips purple where
  the normal input makes them redder: it does read our red as red.

So the compose pass (`dlssnr_compose.*`) takes only the model's change of brightness, as one factor for red, green and
blue, and holds it back where a channel would pass white (`[video] dlss_neural_keep_colors`, on by default, live). In
captures from the running game the factor then differs between the channels by at most 0.0008 (99 % of the brighter
pixels), against 0.25 with the option off. What is left of the colour change comes with the brightness: a darker red is
also a less colourful one.

## What it does to the picture

Matched frames from before and after the model in the running game, world 2560x2560, natural, preset B, the game's
colours:

| Scene | Lightness change | Edge contrast, before to after | Mean brightness | Pixels below 8 of 255 |
| --- | --- | --- | --- | --- |
| catacombs, torch light | 0.47 | 1.89 to 2.23 | 36.4 to 36.4 | 0.02 to 0.05 % |
| swimming, modern water | 0.34 | 1.69 to 2.00 | 44.9 to 44.9 | 0 |
| the farmer in close-up | 0.72 | 5.59 to 6.19 | 54.0 to 54.0 | 0.08 to 0.03 % |
| Rynn in the conversation | 1.11 | 8.53 to 9.84 | 77.5 to 77.4 | 0.03 % |
| Surdana meadow | 1.33 | 9.01 to 11.56 | 50.5 to 50.0 | 0 |

**Where it helps.** Faces in close-up gain the most: eye sockets, cheeks and the folds beside the mouth get depth that
the flat PS2 lighting does not give them. Leather and cloth show their folds, and bark, rock, dry grass and dirt look
crisper. Features do not change: nobody gets another face, and no detail is invented.

**Where it does little.** Caves and water: beside each other the pictures can hardly be told apart.

**Where it harms.**

- With its own colours: purple cloth, pink skin, pale blue flecks in the grass. This is why they are off by default.
- The standard style darkens Rynn's cheek by 11 units of lightness (cinematic 7, natural 4). She looks tanned.
- Grass and leaves get harder contrast, almost 30 % more in the meadow. On textures that are already sharp this reads as
  over-sharpened, most of all at half size and with preset A.
- It softens the edge of a tree's shadow on the path in the meadow (natural and preset A).

Shadows are not crushed: mean brightness moves by at most 0.5 of 255, and near-black pixels stay below 0.1 %.

The HUD is untouched: the opaque inside of the health gauge differs by at most 1 of 255 between screenshots with the
model on and off.

## Motion

| Sequence | The game's own change per frame | With the model | Pixels the game leaves alone move by |
| --- | --- | --- | --- |
| standing, output size, every frame | 0.06 | 0.20 | 0.17 |
| standing, output size, every third frame | 0.27 | 0.53 | 0.28 |
| standing, half size, every third frame | 0.20 | 0.44 | 0.26 |
| running with a fast camera turn, output size, every third frame | 9.44 | 11.77 | 1.33 (only 12 % of the pixels) |
| the same, half size | 9.08 | 11.07 | 1.62 (only 13 % of the pixels) |

(Mean change of brightness, steps of 255.) Standing still, 99 % of the pixels that the game does not change stay within
1.3 steps, so nothing flickers. While running, the picture changes 25 % more from frame to frame because its textures have
more contrast. Close-ups of consecutive frames of the turn show no trail or halo around hair, arms and legs, at output
and at half size. The half-size change, made four times as strong, does show a hairline along some edges.

## Together with frame generation

FSR frame generation 2x and NR run at the same time, at output, render and half size and with DLSS SR off, quality and
performance (`GSR_FRAMEGEN_ALWAYS`, 4K window, build d4dd7b5d). There was no crash and no lost device, and with the game
held at 30 fps the log counts 30 generated frames a second beside it.

But **switching frame generation on could freeze the game for 21 s** and then leave modern water and ray shadows off for
the session. A good start takes about 55 ms. On the build without the fix (d4dd7b5d):

| NR | Starts | Frozen |
| --- | --- | --- |
| on (4K window) | 5 | 2 |
| off (4K window, a run made for this) | 16 | 1 |
| off (1080p window, 30 fps) | 2 | 0 |

So NR is not needed for it. Whether NR makes it likelier cannot be said from so few. The stacks of the stalled threads
point to the swap chain change and the ray pass:

- the window thread is in `startFrameGen`, in a Direct3D 11 call that waits for the graphics card;
- the card waits for a ray pass that Direct3D 11 was already told to wait for;
- the ray pass thread cannot submit it: it waits in Direct3D 12 for a lock of the driver.

The watchdog of the ray pass ends it after 21 s. The fix lets the ray pass thread finish before the swap chain is released
(`finishRayPass`).

With the fix (c0415ed3) **80 of 80 starts were clean**, 40 with NR off, 20 at half and 20 at output size, the slowest 104 ms
(Surdana, 4K window, FSR). At the old rate of 3 in 23 that would happen by luck once in about 70,000 tries.

**What is left of the frame rate** (Surdana, 4K window, world 2560x2560, FSR 2x, build c0415ed3, ray effects on to the
end; game frames and generated frames per second, counted at the present and not on the screen, which shows 60):

| DLSS | NR | Game + generated | Added per game frame |
| --- | --- | --- | --- |
| off | off | 86 + 86 | |
| off | output | 59 + 59 | 4.7 ms (3 pairs) |
| off | half | 79 + 79 | 1.2 ms (3 pairs) |
| performance | off | 88 + 88 | |
| performance | output | 69 + 69 | 2.4 ms (2 pairs) |
| performance | half | 77 + 77 | 1.7 ms (2 pairs) |

So with frame generation 2x at 4K, NR at half size leaves about 158 images a second, of which 79 are the game's own, and at
output size about 118. The model itself takes slightly longer than alone (6.0 and 2.1 ms).

**The picture of the generated images** was recorded from the game's window with `GSR_FRAMEGEN_ONLY_GENERATED`, so that no
drawn frame is among them: Rynn running with the camera turning, 30 game frames a second, 76 pictures each with NR off and
at output size (world 2560x2560). NR adds no trails, no double outlines and no flicker: the second difference is 0.85 of
the change from picture to picture in both. Small frays at the fast foot and hand are there with and without NR, so they
come from the generation. Not judged: how evenly the images reach the screen, half size, 3x and 4x, and DLSS frame
generation.

## Proposed text for the reference docs and the guide

### `docs/reference/dlss.md`, in place of "Enable neural rendering", "Live integration" and "Neural rendering resolution"

> ## DLSS 5 neural rendering
>
> `[video] dlss_neural` (F1, Video; off by default, live) lets NVIDIA's neural model repaint the light and contrast of the
> finished 3D scene before the HUD is drawn. Faces, cloth, bark and rock get more depth; caves and water hardly change. It
> does not add frames or resolution: **it always lowers the frame rate.**
>
> **Needs** an NVIDIA GPU and driver that NGX accepts (driver 615.00 or later; tried on an RTX 5080 only) and NVIDIA's
> signed `nvngx_dlssnr.dll` 310.9.16 or a later 310.9 build in the play folder's `nr` folder. The game neither includes nor
> downloads that file; a local build copies it from `local/nvidia/dlss/` when it is there. Without it the rows are hidden.
>
> | Key | Values (default first) | Meaning |
> | --- | --- | --- |
> | `dlss_neural` | 0, 1 | off, on. The first time in a session the game stops for a second or two |
> | `dlss_neural_resolution` | `output`, `render`, `half` | the finished 3D picture; the reduced picture before DLSS SR (the same as output with SR off); half the width and height, of which only the change is added to the full picture |
> | `dlss_neural_keep_colors` | 1, 0 | 1: only its change of brightness is used and the hues stay the game's; 0: its own colours too (brown cloth turns purple, skin pink) |
> | `dlss_neural_style` | `natural`, `standard`, `cinematic` | how it treats light and contrast. Standard darkens faces |
> | `dlss_neural_strength` | 1, down to 0.1 | how much of its picture is shown; the cost is the same at any value |
>
> **Cost** (RTX 5080, Surdana, DLSS SR off, fps without NR, at output size, at half size): 4K 149, 77, 110; 1080p 173, 137,
> 161. The model itself takes 5.7 ms at 2560x2560, 2.4 ms at 1536x1536 and 1.9 ms at 1280x1280. Use half size at 4K and
> output size at 1080p. Render size with DLSS SR costs about as much as half size.
>
> **NVIDIA does not publish the options.** The SDK names only the feature number (NGX feature 18). The parameter names
> (`DLSSNR.*`: colour, depth, motion, output, style, intensity, structure, tone, skin, preset, reset and others) come from
> the GPL-3.0 project VODKA, and what they do here was measured, not documented. **A new runtime may rename or change them.**
> So `runtime/gs/src/dlssnr_ngx.*` accepts only the tested 310.9 line, checks the file's NVIDIA signature, NGX's own
> capability answer and every return code, and on any failure shows the game's own picture and switches NR off with a
> status line. Modified models and driver or capability overrides are not supported.
>
> The model runs on Direct3D 12 (NGX refuses it on Direct3D 11) next to the renderer, over shared textures
> (`nr_interop.*`). `dlssnr_compose.*` does the half size and the game's colours. Measurements and the review of the picture:
> [dlss5-neural.md](../journal/2026-12-22/dlss5-neural.md).

The first lines of that file (the bridge "was removed on 28 October 2026") need a sentence that the feature is back through
NGX, without the Streamline bridge.

### `docs/guides/settings.md`, table "Optional visual enhancements", after the DLSS row

> | DLSS 5 neural rendering | NVIDIA's model gives faces, clothes, bark and rock more depth. It always costs frames: about a quarter at 4K with half resolution, about half at 4K with output resolution, about a fifth at 1080p. It never makes the game faster | An NVIDIA GPU and driver that support it, and NVIDIA's own `nvngx_dlssnr.dll` in the `nr` folder of the game. Off by default; the rows appear in Video once the file is there. "Keep the game's colours" is on; without it skin and clothes change colour |

### `docs/reference/env-flags.md`

| Variable | Values | Meaning |
| --- | --- | --- |
| `DRAKAN_DLSS_NEURAL`, `DRAKAN_DLSS_NEURAL_RESOLUTION`, `DRAKAN_DLSS_NEURAL_STYLE`, `DRAKAN_DLSS_NEURAL_STRENGTH`, `DRAKAN_DLSS_NEURAL_KEEP_COLORS` | as the ini keys | override `[video] dlss_neural*` |
| `DRAKAN_DLSS_NEURAL_DIR` | folder | where `nvngx_dlssnr.dll` is (default: `nr` in the play folder, then the play folder) |
| `GSR_NR_GPU_TIMING` | presence | `[nr-gpu]` line every 240 evaluations: GPU ms of the model; hand-over time on the calling thread, split into its own work and waiting |
| `GSR_NR_CYCLE` | `<seconds>:<state>,...` | walks through `off`, `output`, `render`, `half` inside one run; `[nr-cycle]` lines |
| `GSR_NR_CAPTURE` | `<folder>;<seconds>;<frames>[;<every>[;x;y;w;h]]` | the same frames before and after NR, copied on the GPU and written after the last one |
| `GSR_NR_PRESET` | 0, 1, 2 | auto (the same as fast in 310.9.16), main (A), fast (B) |
| `GSR_NR_STYLE`, `GSR_NR_STRENGTH`, `GSR_NR_DETAIL`, `GSR_NR_TONE`, `GSR_NR_SKIN`, `GSR_NR_MASK`, `GSR_NR_RATIO` | numbers | single options of the model; `GSR_NR_RATIO` does nothing in 310.9.16 |
| `GSR_NR_ANY_VERSION` | presence | accept another signed version of the runtime (the parameter names may not fit) |
