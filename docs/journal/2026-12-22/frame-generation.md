# Frame generation: DLSS and FSR (2026-12-22)

Generated images are shown between the frames of the game. They make movement look smoother. They do not make the game
run faster, and the game does not react sooner: the newest frame is held back for a moment so that an image between it
and the previous one can be shown first.

## Settings

`[video] frame_generation = off | 2x | 3x | 4x`, `frame_generator = auto | dlss | fsr`, `reflex = off | on | boost`. All
live, all off by default. A generator chosen by name is never replaced by the other one; the status row says why it does
not run. FSR makes one image per frame, so 3x and 4x run as 2x there.

**`auto` is FSR.** DLSS runs only when it is chosen by name, only with vsync on and only as 2x (`dlssTerms` in
`framegen_policy.h`, reason below). Without vsync the status row says "NVIDIA DLSS needs VSync". Streamline is loaded
only for DLSS. The menu shows off and 2x; 3x and 4x in `drakan.ini` run as 2x. `GSR_FRAMEGEN_DLSS=1` lifts both limits
for tests. FSR stays the automatic choice because it is proven with and without vsync and has many more starts behind it.

## How it works

Both generators replace the swap chain and need Direct3D 12, the renderer draws with Direct3D 11.

- `present12.*`: the presenter. It exists only while a generator runs. Three window images, four sets of world images
  (picture without the HUD, depth, motion) are shared textures; one shared fence says "drawn", one fence says "shown".
  A thread of its own ("GSR present 12") copies, calls the generator and presents, so neither the GS worker nor the
  window thread waits for a present.
- `d3d11_framegen.*`: the Direct3D 11 side. A window can have one flip-model swap chain, so starting releases and
  flushes the Direct3D 11 one first, and stopping (also after a failure) makes it again.
- `framegen_streamline.cpp`: Streamline 2.14.16 with manual hooking (`sl.dlss_g`, `sl.reflex`, `sl.pcl`).
- `framegen_fsr.cpp`: AMD's FidelityFX API. AMD's loader picks the version: 3.1.6 on this GeForce card.
- `framegen_policy.h`: the decisions, unit-tested without a graphics device.
- `latency.*`: numbers the frames from the game's flip to the present, for Reflex and the counter.

The guides (depth, motion, camera) come from the same pass the upscalers use and are now also made with no upscaler on.
Motion is reduced to the size the generator wants by taking the sample nearest to the camera, so thin edges in front
keep their own motion.

No image is generated in menus, movies, loading screens and under the pause menu, for a repeated game frame, and across
a cut or a level change.

### A screen that is already full

A 60 Hz screen shows 60 images a second. When the game alone makes that many, generated ones are never seen and only
take time from the game; with vsync they would even push every second game frame out. `ScreenGate`
(`framegen_policy.h`) measures the game for one second without generated images, pauses the generator from 97 % of the
refresh rate on and lets it start again below 85 %. The status row says so. `GSR_FRAMEGEN_ALWAYS=1` turns this off for
measurements.

### FSR must not hold a game that gets faster

FSR's swap chain shows an image when the average time between images has passed, less a safety margin. After a slow
stretch that average falls only by the margin, 0.1 ms, so the game stays slow although it could run faster. AMD
describes it in `ffx_framegeneration_api_types.h` ("gets stuck"). Seen in the game at 1920x1080: 42 to 54 frames/s for
about 6 s where the game alone makes about 170. The presenter now knows when a finished frame (its GPU part too) waits
only for the image before it, and `PacingMargin` widens the margin to a quarter of the image time while that lasts.

The small test scene (`gsr_framegen_scene fsr 2 30,170 8`) does not show the fault: its 0.2 s gap between the two
phases starts AMD's average again. Only the game does. AMD's two options against spinning (`allowHybridSpin`,
`allowWaitForSingleObjectOnFence`) saved about a third of a core at 30 frames/s in that scene, but at 170 they saved
nothing and 5 to 13 images were dropped, so they stay off.

### A freeze when it started

Starting FSR frame generation could stop the game for 21 s, after which the ray watchdog switched modern water and ray
shadows off for the session. Seen in 2 of 7 starts in a 3840x2160 window at an uncapped rate, both with neural
rendering on. The stacks of the frozen game show the two sides: the window thread is inside `Flush` after the swap
chain's release and waits in the driver; the ray thread is inside a Direct3D 12 call and waits for a lock of the same
driver library. Direct3D 11 already waited on the GPU for a ray pass whose commands the ray thread had not submitted
yet, so neither side could go on.

`finishRayPass()` (`d3d11_framegen.cpp`) now has every queued ray pass submitted before the swap chain goes: at the
start, at the stop, and when the window changes its size, with frame generation and without it. No pass can be queued
between that and the flush, because the present, the resize and everything that queues a pass hold
`Renderer::Impl::mtx`. The wait cannot block itself: the ray thread takes neither that lock nor the Direct3D 11 context,
and the Direct3D 11 work a pass waits for was flushed when the pass was queued (`NrInterop::produce11`).

41 starts and 41 stops in the game, uncapped at 3840x2160 with modern water and ray shadows: 21 with neural rendering off
(longest start 75 ms, longest stop 83 ms), 20 with it on (96 ms, 103 ms), no watchdog line. Before the fix 1 of 16
starts froze with neural rendering off and 2 of 5 with it on.

### A lost graphics device

`D3D12CreateDevice` gives one device per card and process, so frame generation shares it with ray tracing, neural
rendering and the FSR upscaler: all of them lose it together. The vendor libraries report success for a while after
that. The presenter therefore asks the device itself around every present, and FSR stops at its first error code. The
player gets one log line and the reason in the status row, the Direct3D 11 swap chain comes back and the game goes on.
A restart of the game is needed to switch it on again: Streamline can be started once per process, and FSR gets a new
device only when nothing else (the ray tracing) still holds the lost one.
`gsr_framegen_scene <generator> 2 30 2 --driven=2 --lose=<microseconds>` removes the device from a second thread.

12 runs, FSR and DLSS with 6 moments each, each in a process of its own: no crash and no hang, a reason every time,
and Direct3D 11 took the window back. 11 of them noticed the loss within 0.32 s; one FSR run needed 1.6 s, and the
picture stands still for that long. In the game (1920x1080, 30 frames/s, the FSR upscaler's test switch
`GSR_TEST_FSR_DEVICE_LOSS`; three runs, one of them at 3840x2160) frame generation went off, the Direct3D 11 swap
chain was back 70 to 84 ms later and the game played on to its normal end, without modern water and ray shadows. An
exception on one of the threads of AMD's own swap chain could still end the game; none of these runs had one.

## Results on a GeForce RTX 5080 (driver 617.14), screen 1920x1080 at 60 Hz

A player sees at most 60 images a second on this screen, so the picture was judged with the game limited to 30.

**FSR 3.1.6, 2x, 1920x1080, limit 30**: 30 game and 30 generated images a second. The screen recording (desktop
duplication, 120 samples a second) has 59.9 different images a second, each about half a step further while the camera
turns, in the right direction. The HUD does not change between generated and real images. The generated ones are softer
(sharpness 7.3 against 8.1) and there is a small ghost at moving hands and boots.

**What it costs**: the game ran at 100 to 123 frames/s with FSR against 105 to 119 without frame generation (1920x1080,
Surdana, two runs while compilers were busy), so no loss larger than that spread was seen, and none smaller can be ruled
out. FSR's pacing threads spin: about two processor cores more than DLSS at 165 frames/s, half a core more at 30.

**After a slow stretch** (62 s at 1920x1080, 10 s of it limited to 30, two runs each): with AMD's own pacing the game
stayed at 42 to 54 frames/s for the first five seconds and was back at 90 % of its rate after 7.0 and 7.25 s, with the
wider margin after 0.25 and 0.5 s.

**Settings menu and alt-tab**: with the settings menu open the world goes on and images are generated. With another
window in front FSR goes on; DLSS pauses and comes back when the game has the focus again.

### DLSS: seen with vsync, not seen without

RTX 5080, 60 Hz, game limited to 30, 2x, borderless, the game in front. "Counted as shown" is the swap chain's own
`GetFrameStatistics`, the recording is desktop duplication at 120 samples a second while the camera turns.

| | screen | presents/s | counted as shown/s | different images/s | step per image |
| --- | --- | --- | --- | --- | --- |
| vsync off, FSR | 1920x1080 | 60 | 50 to 60 | 59.9 | half |
| vsync off, DLSS, upscaling off | 1920x1080 | 60 | 30 | 30 | whole |
| vsync off, DLSS, DLSS upscaling on quality | 1920x1080 | 60 | 30 | 30 | whole |
| **vsync on, FSR** | 3840x2160 | 60 | 60 | 59.8 | half |
| **vsync on, DLSS** | 3840x2160 | 60 | 60 | 60.4 | half |

With vsync every image waits for a refresh of its own, and Windows sees all of them; sharper real images and softer
generated ones take turns without a gap (1.4 s of turning camera for DLSS, 3.1 s for FSR). One run each. The recorded
part of the screen (1920x1080 of 3840x2160) has no HUD in it, so the HUD in DLSS's own images is not checked yet.

Without vsync the missing images are not copies of their neighbour: Windows sees two presents within one refresh and
shows one of them. The same happens in the small test scene. What this does not say is whether a player sees them.
NVIDIA's guide (`ProgrammingGuideDLSS_G.md`) warns that other tools may not account for the "hardware-level presentation
delay used by DLSS-G", and Streamline's log says that this delay is in use (`setFlipConfig: Achieved 'good' FC feedback
state`). Both methods sit in front of that stage. A person has to judge it by eye: `GSR_FRAMEGEN_DLSS=1`,
`frame_generator = dlss`, vsync off, a frame limit of 30, then turn the camera slowly and compare with FSR. If it looks
as smooth as FSR, the images arrive.

More than 2x was not tried with vsync. On a 60 Hz screen 4x would hold the game at 15 frames/s. A driver setting that
forces vsync off beats the game's own; the game does not notice, and DLSS then runs as in the rows without vsync.

PC latency with DLSS and vsync at 30 frames/s was 29 to 70 ms (Reflex' own number, FSR has none).

## Things that cost time to find

- **DLSS generates only for the window that has the focus.** Streamline reports the status "ok" and simply presents the
  game's own images. Its verbose log (`GSR_FRAMEGEN_LOG=2`) says "DLSS-G disabled: window not focused".
  `scripts/harness/play_run.py` starts the game behind the other windows: measure with `DRAKAN_NO_ACTIVATE=0`
  (`scene_ab_bench.py --foreground`). The status row now says "paused while another window is in front".
- With the display asleep, desktop duplication gives no images at all.
- Streamline's device proxy must stay alive as long as its queue: releasing it crashed the first present.
- Streamline takes 4.5 to 6.5 s to start. It starts on a thread of its own, only when the setting asks for it.

### DLSS with VSync: seen, not offered yet (23 December)

3840x2160 borderless at 60 Hz, VSync on, game limited to 30, 2x, build c0415ed3, one run each:

| | presents/s | counted as shown/s | different images/s in the recording | step per image | turning camera recorded |
| --- | --- | --- | --- | --- | --- |
| FSR 2x | 60 | 60 | 59.8 | half | 3.1 s |
| DLSS 2x | 60 | 55 to 60 | 60.4 | half | 1.4 s |

With VSync every image gets a refresh of its own, and the images of DLSS reach the screen. With VSync and 2x the game
itself runs at no more than half the refresh rate, with either generator.

It stays hidden until one more run has shown a clean HUD in its images, a longer turn, ten starts and stops, and the
settings menu. The commits that offer it by name, with VSync and as 2x only, are ready (2df02616, cbba412f, 45613f1b,
f9859b19 on `feat/framegen`); Automatic stays with FSR there.

## Proposed text for the reference and the guides

`docs/guides/settings.md`, Video page:

> **Frame generation** (off, 2x): the graphics card adds an image between every two frames of the game, so movement looks
> smoother. The game itself does not run faster and does not react sooner. It only helps while your screen can show more
> frames per second than the game makes, and pauses by itself otherwise. With VSync the game itself then runs at no more
> than half of your screen's refresh rate.
> **Frame generator**: Automatic, NVIDIA DLSS or AMD FSR. DLSS needs a GeForce RTX 40 or 50 card, VSync and Windows'
> "Hardware-accelerated GPU scheduling". FSR runs on any recent card. Automatic takes FSR.
> **NVIDIA Reflex**: keeps the delay between your input and the picture short while DLSS makes images. DLSS cannot run
> without it, so Off acts as On.
> No extra images are made in menus, movies and loading screens, and with DLSS while another window is in front.

`docs/reference/env-flags.md`:

| Variable | Setting | Default |
| --- | --- | --- |
| `DRAKAN_FRAME_GENERATION` | `[video] frame_generation`: off, 2x, 3x, 4x | off |
| `DRAKAN_FRAME_GENERATOR` | `[video] frame_generator`: auto (FSR), fsr, dlss (needs vsync) | auto |
| `DRAKAN_REFLEX` | `[video] reflex`: off, on, boost | off |
| `DRAKAN_STREAMLINE_DIR` | folder with NVIDIA's signed Streamline files | the game's folder, then `streamline` in it |
| `GSR_FRAMEGEN_LOG` | 1: a line every 2 s with game and generated images per second and why images were left out; 2: all of Streamline's log | off |
| `GSR_FRAMEGEN_ONLY_GENERATED` | the screen shows the generated images alone | off |
| `GSR_FRAMEGEN_ALWAYS` | generate also when the game alone fills the screen (test) | off |
| `GSR_FRAMEGEN_FSR_PACING` | "margin ms,variance factor,hybrid spin,wait" for FSR; `0.1,0.1,0,0` is AMD's own (test) | automatic margin |
| `GSR_FRAME_TIMES` | a file that gets one line per game frame: milliseconds, generated images so far (test) | off |
| `GSR_FRAMEGEN_DLSS` | 1: DLSS also without vsync and above 2x (test) | off |
| `GSR_FRAMEGEN_DISPLAY` | 1: a log line with the images per second that Windows counts as shown, the presents and those never shown (test) | off |
| `GSR_FRAMEGEN_IDLE` | the Direct3D 12 presenter runs and nothing is generated (its own cost) | off |

`docs/reference/dlss.md`, a new section after "AMD FSR next to DLSS" (and "frame generation are not implemented" in the
section of 19 October is out of date):

> ## Frame generation
>
> - `[video] frame_generation = off | 2x | 3x | 4x` (3x and 4x run as 2x), Direct3D 11 renderer only, off by default, live. Images are added
>   between the frames of the game. They raise smoothness, not the speed of the game, and input is not faster.
> - AMD FSR makes one image per frame (2x) on any Direct3D 12 GPU through AMD's signed DLLs; AMD's loader picks the
>   version, 3.1.6 on the RTX 5080. NVIDIA DLSS (GeForce RTX 40 and 50, through Streamline) runs
>   only with vsync and as 2x, where a screen recording shows its images, and only when it is chosen by name. `auto` is FSR.
> - Both need a Direct3D 12 swap chain. `present12.*` makes one only while a generator runs and presents from its own
>   thread; the Direct3D 11 swap chain comes back when it stops. A window can have one of them at a time, and every
>   queued ray pass must be submitted before the change (`finishRayPass`), or the driver can block for good.
> - Depth, motion and camera are the upscaler's guides and are also made without an upscaler. No image is generated in
>   menus, movies, loading screens, under the pause menu, for a repeated frame or across a cut.
> - `ScreenGate` pauses the generator when the game alone makes 97 % of the screen's refresh rate and starts it again
>   below 85 %.
> - After an error or a lost graphics device it stops with one log line and a reason in the status row, and the game goes
>   on. After a lost device a restart of the game is needed to use it again.
> - Not run yet: Radeon and Intel cards, AMD's machine learning version, GeForce RTX 40, screens above 60 Hz, HDR.
>
> Measurements and the open questions: [frame-generation.md](../journal/2026-12-22/frame-generation.md).
