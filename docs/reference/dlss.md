# Optional DLSS integration: actual status

DLSS Super Resolution / DLAA, AMD FSR and DLSS 5 neural rendering are optional parts of the Direct3D 11 renderer. All of it is
off by default. Neural rendering came back in December 2026 through NGX directly; the Streamline bridge of October (`gsr_nr`,
`nr_prototype`), removed on 28 October 2026, is not used. Dated sections below that describe that bridge are history.

## DLSS 5 neural rendering

`[video] dlss_neural` (F1, Video; off by default, live) lets NVIDIA's neural model repaint the light and contrast of the
finished 3D scene before the HUD is drawn. Faces, cloth, bark and rock get more depth; caves and water hardly change. It
does not add frames or resolution: **it always lowers the frame rate.**

**Needs** an NVIDIA GPU and driver that NGX accepts (driver 615.00 or later; tried on an RTX 5080 only) and NVIDIA's
signed `nvngx_dlssnr.dll` 310.9.16 or a later 310.9 build in the play folder's `nr` folder. The game neither includes nor
downloads that file; a local build copies it from `local/nvidia/dlss/` when it is there. `[video] dlss_neural_runtime`
names another folder. Without the file the rows are hidden.

| Key | Values (default first) | Meaning |
| --- | --- | --- |
| `dlss_neural` | 0, 1 | off, on. The first switch-on of a session stops the game for a second or two, because NGX starts; NGX then stays ready (4 MB of video memory) and later ones take about 0.2 s |
| `dlss_neural_resolution` | `output`, `render`, `half` | the finished 3D picture; the reduced picture before DLSS SR (the same as output with SR off); half the width and height, of which only the change is added to the full picture |
| `dlss_neural_keep_colors` | 1, 0 | 1: only its change of brightness is used and the hues stay the game's; 0: its own colours too (brown cloth turns purple, skin pink) |
| `dlss_neural_style` | `natural`, `standard`, `cinematic` | how it treats light and contrast. Standard darkens faces |
| `dlss_neural_strength` | 1, down to 0.1 | how much of its picture is shown; the cost is the same at any value |

**Cost** (RTX 5080, Surdana, DLSS SR off, fps without NR, at output size, at half size): 4K 149, 77, 110; 1080p 173, 137,
161. The model itself takes 5.7 ms at 2560x2560, 2.4 ms at 1536x1536 and 1.9 ms at 1280x1280. Use half size at 4K and
output size at 1080p. Render size with DLSS SR costs about as much as half size.

**NVIDIA does not publish the options.** The SDK names only the feature number (NGX feature 18). The parameter names
(`DLSSNR.*`: colour, depth, motion, output, style, intensity, structure, tone, skin, preset, reset and others) come from
the GPL-3.0 project VODKA, and what they do here was measured, not documented. **A new runtime may rename or change them.**
So `runtime/gs/src/dlssnr_ngx.*` accepts only the tested 310.9 line, checks the file's NVIDIA signature, NGX's own
capability answer and every return code, and on any failure shows the game's own picture and switches NR off with a
status line. Modified models and driver or capability overrides are not supported.

The model runs on Direct3D 12 (NGX refuses it on Direct3D 11) next to the renderer, over shared textures
(`nr_interop.*`). `dlssnr_compose.*` does the half size and the game's colours. Measurements and the review of the picture:
[dlss5-neural.md](../journal/2026-12-22/dlss5-neural.md).

## When DLSS pays

DLSS makes the graphics card's work smaller. It gives more frames where the card is the limit and nothing where the
processor is. DLSS quality against DLSS off, one test run per row, RTX 5080 and Ryzen 7 9800X3D, ray reflections and ray
shadows on:

| Scene | Window | off, ms | quality, ms | Result |
| --- | --- | ---: | ---: | --- |
| Ravenshold start | 4K | 7.95 | 6.42 | faster by 1.53 ms |
| Islands start (Order of the Flame) | 4K | 7.00 | 5.93 | faster by 1.07 ms |
| Islands start (Order of the Flame) | 1080p | 4.36 | 3.49 | faster by 0.87 ms |
| Surdana start | 4K | 6.71 | 6.77 | level, processor limit |
| Wartok Canyons start | 4K | 22.14 | 22.45 | level on a loaded PC (spread 7 ms), processor limit |

The rows come from builds of 22 and 23 December. In Surdana paired runs put quality 0.2 to 0.4 ms behind DLSS off: there the
card waits about 3 ms in every frame, and the small rest of DLSS work on the processor is what remains visible.

## GPU cost of DLSS Super Resolution, 22 December 2026

The render size of DLSS has to make the ray work cheaper too, or DLSS does not pay. Three rules take care of that:

- The ray pass knows the picture it stands for (`RayOptions::pictureSide`). If the picture without DLSS has half-size ray
  shadows (2048 pixels or more), the smaller DLSS pass has them too (`upscale::rayHalfShadows`).
- Water is looked for only where water is drawn: a map of 8x8 pixel groups from the projected water triangles
  (`ray_water_tiles.h`). Every other group is composed by the shader without the water code. Same bytes.
- The ray pass copies only the attributes of models that changed. Same bytes.

`rayWait` in the GPU pass timing is the time from the ray inputs to the ray result on the Direct3D 11 queue. Subtract the
ray total: what is left is a GPU that waits for the ray pass thread. DLSS cannot shorten that wait. The faster raster
only reaches it earlier, so a scene where it is long gains little or nothing.

The preset stays NVIDIA's default of each mode: K in quality (1.05 ms at 1706x1706 to 2560x2560 on an RTX 5080), M in
performance (1.30 ms).

Object motion of characters comes from the model snapshot; only what the snapshot does not describe (see-through or
rejected objects) is tracked per draw on the GS worker. DLSS, FSR and frame generation read the same guides.

Measurements: [dlss-gpu.md](../journal/2026-12-22/dlss-gpu.md), [dlss-cpu.md](../journal/2026-12-22/dlss-cpu.md).

## AMD FSR next to DLSS

- The upscaling modes have two vendors: `[video] upscaler = auto | dlss | fsr` (env `DRAKAN_UPSCALER`). `dlss` stays
  the key of the quality mode for either one. `auto` takes DLSS where NGX accepts the card, else FSR, else off with a
  reason. A vendor that was named is never replaced.
- FSR runs on every GPU with Direct3D 12 through AMD's signed DLLs (`amd_fidelityfx_loader_dx12.dll`,
  `amd_fidelityfx_upscaler_dx12.dll`), which the build fetches after the player accepts AMD's licence. AMD's loader
  picks the version: 3.1.6 on the RTX 5080 and on the graphics unit of a Ryzen processor, with the same picture. The
  machine learning version for Radeon cards has not been run.
- It gets the textures and numbers that DLSS gets. They are shared with Direct3D 12 in place, ordered by two fences.
- Known fault: snow flakes and other small blended particles are fainter than with DLSS, because they have no depth or
  motion of their own. A reactive mask for them needs a second draw of each such batch or a copy of the picture.
- After an error FSR stops: one log line, no retry, and the game draws at full size. The settings page says why. Turning
  upscaling off and on starts it again, except after a lost graphics device. After a lost graphics device (driver reset)
  ray-traced water and shadows stop as well, since they use the same Direct3D 12 device. **Only a restart of the game
  brings both back for certain.** DLSS can still be chosen.
- AMD's DLLs throw C++ exceptions through their C interface when the device is lost. Call them through `fsr::load`
  only, which returns an error code instead, and do not use a context again after an error.

Measurements and pictures: [fsr-upscaling.md](../journal/2026-12-22/fsr-upscaling.md).

## Frame generation

- `[video] frame_generation = off | 2x | 3x | 4x`, Direct3D 11 renderer only, off by default, live. Images are added
  between the frames of the game. They raise smoothness, not the speed of the game, and input is not faster.
- AMD FSR makes one image per frame (2x) on any Direct3D 12 GPU through AMD's signed DLLs; AMD's loader picks the
  version, 3.1.6 on the RTX 5080. NVIDIA DLSS (GeForce RTX 40 and 50, through Streamline) runs
  as 2x, with and without VSync (`kDlssMultiplier`, `framegen_policy.h`); 3x and 4x in the ini run as 2x. `auto` is FSR,
  and DLSS only in a build without AMD's files (`wantsDlss`).
- Without VSync neither a screen recording nor `GetFrameStatistics` sees the images of DLSS, only those of the game (60 Hz
  screen). NVIDIA spaces them behind the point where both look, so this does not show what a player sees. Nobody has
  judged it by eye yet.
- Players get NVIDIA's files from Setup's DLSS page, from its question before an update, or from the builder's question
  (`Build-Drakan.ps1 -EnableDlssFrameGeneration`, remembered as `enableDlssFrameGeneration`):
  [setup-frame-generation.md](../journal/2026-12-23/setup-frame-generation.md).
- DLSS must be told what the HUD covers, or the health display's red leaks into the ground beside it in generated
  images. The coverage is computed from the finished image and the one without the HUD (`framegen_interface.h`), and
  DLSS generates the HUD on its own. FSR does not need it.
- Both need a Direct3D 12 swap chain. `present12.*` makes one only while a generator runs and presents from its own
  thread; the Direct3D 11 swap chain comes back when it stops. A window can have one of them at a time, and every
  queued ray pass must be submitted before the change (`finishRayPass`), or the driver can block for good.
- Depth, motion and camera are the upscaler's guides and are also made without an upscaler. No image is generated in
  menus, movies, loading screens, under the pause menu, for a repeated frame or across a cut.
- `ScreenGate` pauses the generator when the game alone makes 97 % of the screen's refresh rate and starts it again
  below 85 %.
- After an error or a lost graphics device it stops with one log line and a reason in the status row, and the game goes
  on. After a lost device a restart of the game is needed to use it again.
- Intel UHD 630 and GTX 1050 Ti: FSR runs since the depth resize resets its blend state (it hung the Intel chip before);
  it is slower than no upscaling on Intel, and faster on the GTX only at scale 4
  ([fsr-intel-hang.md](../journal/2026-12-28/fsr-intel-hang.md)).
- Not run yet: Radeon and other Intel cards, AMD's machine learning version, GeForce RTX 40, screens above 60 Hz, HDR.

Measurements and the open questions: [frame-generation.md](../journal/2026-12-22/frame-generation.md) and
[dlss-frame-generation-check.md](../journal/2026-12-23/dlss-frame-generation-check.md).

## Motion tracking and the posed capture in one pass, 17 November 2026

- `motion::History::track` reads a tracked segment's draw vertices itself (`motion::Source`) and converts, checks,
  writes the entries and keeps the copy for the next world in one SSE2 pass (`GSR_MOTION_TRACK_FUSED`, default on;
  draws without object or mesh also skip the per-world ordinal map). The EE gathers a posed character's corners
  without branches and hashes each triangle while it is in cache (`DRAKAN_SCENE_POSED_FUSED`, default on; same
  identity value).
- Same inputs: `GSR_MOTION_PREPARE_VERIFY=1` also compares the fused form with converting first and the first
  `track()` (2.6 M streams, 309 k tracked batches: 0 differ); `DRAKAN_SCENE_POSED_VERIFY=1` builds every pose the
  first way too (28,140 poses: 0 differ). In-run switch: `GSR_DLSS_CANYON_TOGGLE=<s>`.
- Wartok Canyons, DLSS quality: GS worker `drawObjectMotion` 0.69 to 0.77 -> 0.51 to 0.57 ms per world, posed
  characters 18 to 21 -> 11 to 13 us each on the EE; frame time -3.8, -0.9 and +0.3 % (within the spread, both threads
  stay near full). DLSS quality still costs about 1 ms per frame over off there. See
  [the journal](../journal/2026-11-17/perf-dlss-canyon.md).

## Object-motion work on the GS worker and the EE, 16 November 2026

- With DLSS on, the GS worker tracks every world draw's vertices for object motion (`prepareObjectMotion`,
  `motion::History::track`) and the EE captures the moving models every world. The stream of previous positions is
  now written in place and built only when a segment matched (`GSR_MOTION_PREPARE_FAST`, default on), `track` runs
  without per-vertex early exits, and the end-of-world model snapshot is sent again only when a ray pass needs the
  native shadow's ownership (`DRAKAN_SCENE_SHADOW_RESEND`); that resend made the renderer prepare the model motion a
  second time and wait for it.
- Same inputs: `GSR_MOTION_PREPARE_VERIFY=1` (old stream and a shadow history beside the new ones) found 0 differences
  in 3.5 M streams and 411 k tracked batches; the two model-motion preparations of a resent world hash equal in 3,946
  worlds.
- Wartok Canyons, DLSS quality, same-run toggle (`GSR_DLSS_PATH_TOGGLE`): frame time -3 to -6 % in 3 of 3 runs, GS
  worker `draw` 5.28 to 4.49 ms per world. Surdana is bound by the VU1 worker and does not change. DLSS quality still
  costs about 1.3 ms per frame over off in the canyon (GS worker and EE both near full). See
  [the journal](../journal/2026-11-16/perf-dlss-path.md).

## Velocity passes that change nothing are left out, 15 November 2026

- With DLSS on every world draw used to be followed by a velocity pass into the object-motion target. A draw with no
  previous position anywhere (ground, scenery, rejected objects) can only write invalid entries, and the guide pass
  reads object motion only where an entry is valid (camera motion elsewhere). `[video] velocity_skip` (default 1, env
  `GSR_VELOCITY_SKIP`; `runtime/gs/src/motion_coverage.h`, `d3d11_world.cpp` `prepareObjectMotion`) keeps a 64 x 64
  tile map per world of where valid entries may lie and leaves out the upload and velocity pass of such a draw when its
  vertex box touches no marked tile: 58 to 88 % of all velocity passes.
- Same motion for DLSS: `GSR_VELOCITY_SKIP_VERIFY=<n>` compares the guide region with a shadow target that receives
  every pass; 0 differing pixels in every compared world of start poses and played runs, and the wrong-on-purpose
  `GSR_VELOCITY_SKIP_DEBUG=1` does show differences. `GSR_VELOCITY_SKIP_TOGGLE=<s>` switches it inside one run.
- DLSS quality at 3840x2160 (same-run toggle, quiet machine, start poses): Wartok Canyons 17.73 to 13.91 ms, Islands
  10.23 to 7.23, Ruined Village 10.67 to 7.34, Grimstone Mines 8.98 to 7.14, Surdana 6.58 to 6.45, Ravenshold 4.92 to
  4.49. DLSS quality is then faster than DLSS off in the converted levels; in Drakan 2 the remaining 0.5 to 1.1 ms is
  the upscaler's fixed GPU cost (evaluate about 1.3 ms, guides and write-back 0.6 ms). See
  [the journal](../journal/2026-11-14/gpu-dlss-finish.md).

## What the upscaler reads and writes, 12 November 2026

The sizes in this section use the November Auto scale policy. Since 2 December, Auto follows the fitted picture
height. A 3840x2160 picture uses 5x, giving a 2560x2560 target for the 512x512 GS frame. DLSS Super Resolution
uses target-sized output when a window is wider than the target. A fixed 8x scale at 4K still gives the
window-sized output described below.

Sizes are decided by `upscale::plan` (`runtime/gs/src/upscale_render_size.h`, backend neutral, unit tested):

- **Target.** The world target is the frame times the internal scale, as always: 4096x4096 for the 512x512 frame at
  3840x2160 (`scale = auto` gives 8), 2560x2560 at 2560x1440 (scale 5). The window shows 3840x2160 (2560x1440) of it.
- **Quality, balanced, performance** write the window pixels the frame covers (3840x2160) and render the mode's ratio
  of that (quality 2560x1440, balanced 2226x1252, performance 1920x1080). Before, they wrote the whole target
  (16.8 megapixels for an 8.3 megapixel window) from 2730x2730. The rule needs a whole number of window pixels per
  frame on both axes, a window not larger than the target on either axis, weave output and one display circuit that
  starts at the target's corner; otherwise the upscaler writes the target as before.
- **DLAA** keeps the whole target (4096x4096 in and out) on purpose: it is the mode that anti-aliases the full
  internal resolution, and the downscale to the window is supersampling the player chose. It is the slowest mode.
- **Texture LOD bias** of world draws is `log2(render / output)` of the plan (`upscale::lodBias`, -0.585 for quality),
  added to a LOD measured in render pixels. The value is the one the renderer used before; it now follows the plan.
- **Write-back.** `sr_combined::Pipeline::composeTarget` makes the finished picture at output size (RGBA8, optional
  sharpening) and writes it into the target unfiltered, all four channels, alpha from the raster: each target pixel
  shows the output pixel `upscale::resolveIndex` names. The HUD is then drawn into the target as before.
- **Presentation.** At the display latch `renderViewImage` (`d3d11_present.cpp`, shader `PSPresentView`) builds the
  display image at window size: a window pixel whose whole footprint in the target still equals what the write-back
  put there shows the upscaler's own pixel, one to one; any other pixel (HUD, fades, a display the rule does not
  cover) is the usual area average of the target. `presentLatched` shows that image unscaled. A mismatch can only
  cost sharpness under an overlay, never show a wrong picture. `GSR_UPSCALE_VIEW_DEBUG=1` tints the pixels that came
  straight from the upscaler green.
- **Guides.** The output-sized colour, depth and motion guides and the neural output target were only read by the
  removed neural path. They are no longer rebuilt or allocated (0.4 GiB at 4096x4096) unless a caller asks
  (`sr_combined::Inputs::guides`).
- **Switches.** `GSR_UPSCALE_WINDOW_OUTPUT=0` restores the old pipeline (target-sized output, guide rebuild, two
  write-back passes) for comparisons. `GSR_UPSCALE_VIEW_RENDER` is gone. `GSR_GPU_PASS_TIMING=1` prints
  `[gpu-pass]` lines: GPU milliseconds per pass and world over runs of 120 presented frames (`gpu_pass_stats.h`,
  `d3d11_gpu_passes.h`; 2 also prints the raw marks of a few frames). `GSR_UPSCALE_TIMING` measures the unused legacy
  resolve and prints nothing useful.
- **Memory.** With DLSS on, the game needs more GPU memory than with it off (a float motion target of 256 MiB per
  world buffer, guides, the upscaler's own history). When other programs have filled the GPU's dedicated memory,
  Windows moves part of the game's resources to shared memory and `Present` takes 150 to 560 ms: 1 to 8 fps. That is
  the "DLSS collapse" seen on 12 November; it is load, not a fault of the upscaler path.
- Other backends: the WebGPU renderer has no DLSS. It can use `upscale::plan` and `upscale::resolveIndex` unchanged
  if it gets a temporal upscaler with a reduced render rectangle.

Measurements, pictures and what is not established: [journal](../journal/2026-11-12/dlss-speed.md).

## Batching, motion-only snapshots, render size and history resets, 12 November 2026

- **Object-motion scopes do not end a draw batch** (`motion_segments.h`, `GSR_MOTION_BATCH=0` restores): the notes
  that arrive while a batch is open travel with it and the backend tracks one history entry per segment between
  them, exactly as for the separate draws. Surdana start: 224 to 226 draw calls per world before, 188 to 211 after.
- **Model snapshots for motion only** (`scene_models.h`, `DRAKAN_SCENE_CAPTURE_MOTION_ONLY=0` restores): with no ray
  effect on, the capture on the game's main thread leaves out every instance that stands still and does not deform;
  one that starts to move brings its previous transform. Surdana: 1215 instances before, 9 to 11 after.
- **Internal scale and render size.** `scale = auto` is `ceil(longer view side / 512)` whatever the upscaler: 8 at
  3840x2160, an upscaler output of 4096x4096 and a quality-mode render rectangle of 2730x2730. The width needs that
  scale (quality mode of a 3840 wide picture reads 2560 columns); the height is rendered at 1.9 times the screen's
  lines because the GS frame is square and one scale serves both axes. Superseded the same day by the section
  above: the upscaler now writes the window's pixels and renders the mode's ratio of them.
- **History resets.** The temporal and object-motion history is dropped when two world cameras are more than 30
  vertical blanks apart (`kResetTickGap`, `DRAKAN_CAMERA_RESET_TICKS`). It was 6, which reset the history on every
  world slower than a tenth of a second.

Numbers and what is not verified: [journal](../journal/2026-11-12/perf-gpu.md), "DLSS follow-up".

## Level-transition lifetime, 5 November 2026

A changed resident geometry identity explicitly resets previous-level temporal camera/image and object/model motion
state in both renderers. The new current camera is preserved because it is published before the geometry packet.
Native ray mesh, material and corner-weld caches also use the published model level as their namespace; reused numeric
mesh IDs do not establish unchanged DXR BLAS content. Model capture validates pose-independent source metadata before
reusing indexed templates. World-entry layout changes and camera resets trigger an immediate full scene identity check,
in addition to the periodic check. These fixes address verified lifetime gaps; the user's exact Rynn transition artifact
has not yet been reproduced. See [the investigation](../journal/2026-11-05/rynn-level-transition-artifacts.md).

## Diffuse bounce and opaque reflections, 4 November 2026

F1 â†’ Video â†’ Ray tracing now offers **Ray-traced global illumination** (`ray_gi`, environment `GSR_RAY_GI`)
and **Ray-traced reflections** (`ray_reflections`, `GSR_RAY_REFLECTIONS`). Both work independently of direct shadows.
The reflection setting covers glossy opaque materials and adds scene reflections to Modern Water. Water reflections
use a stronger blend at shallow viewing angles so surrounding geometry shows through the original ripple colour.
Fresh settings default both ray effects off and retain explicit saved choices.

DXR and WebGPU trace one diffuse bounce from textured resident geometry, including offscreen surfaces, and sample
GGX reflections using per-material roughness and reflectance. Opaque materials default to a rough dielectric;
cutout/blended foliage does not receive a glossy coating. Secondary hit lighting respects native lights and occluders.
Diffuse misses add no invented ambient light. The new transport is composed before DLSS/temporal resolve and the HUD.

Opaque transport traces at half resolution and reconstructs with depth, normal, material and color rejection.
The intermediate stores incoming RGB and scalar reflected energy separately; attenuation uses each final pixel's
own native color. Filtering a signed RGB correction could transfer a neighbor's colored subtraction onto another
texture, so that representation was replaced. Transport preparation no longer repeats shadow/ambient occlusion;
the existing shadow path owns that work. DXR/WebGPU regressions and a moving-camera gameplay check pass; residual opaque-reflection color bands remain. GPU timing and upload-cache evidence is in
[the quality/performance review](../journal/2026-11-04/ray-gpu-upload-review.md).

This supplements original lighting rather than replacing it with a full path tracer. The native assets lack calibrated
PBR maps, some material colors already contain authored lighting, and geometry/material export remains partial.
It is not DLSS Ray Reconstruction. Implementation, sampling/coverage limits and validation are recorded in
[the transport investigation](../journal/2026-11-04/ray-transport.md).

## Ray tracing artefacts from issue 1, 7 November 2026

Three corrections, on both backends (DXR `ray_water.hlsl`, WebGPU `ray_trace.wgsl`):

- **Reflections are glossy-only.** `packRayMaterial` marks a material glossy (`kRayMaterialGlossy`, bit 16 of
  attribute 6.w) when its roughness is at most `kRayGlossyRoughness` (0.5). Opaque reflections trace only glossy,
  nonblended, non-cutout materials. Native textures default to a rough dielectric (0.75 / 0.04) and already hold
  their lit appearance; adding the rough sky lobe on top lifted all ground towards the sky colour (milky, low
  contrast). Until assets carry authored roughness, the reflection setting changes water only.
- **Diffuse bounce passes foliage.** Bounce rays ignore cutout or blended native model materials (grass, flower
  and leaf cards). Their ray-scene cards carry the bare texture colour without the GS vertex tint or distance fade
  and lit the ground around them in saturated pink, blue and green bands. Shadows, AO and reflections still see them.
- **Terrain materials are per cell.** A terrain layer stores one texture reference per cell, but the resident scene
  kept a single projection per layer, so every cell of a layer took one texture in the ray scene. `ResidentScene` now keeps the observed
  projection of each drawn cell; the layer projection only fills cells that were never drawn.
- **Sun occluders fade with distance.** Directional (sun) shadow rays fade occluders out between 8 m and 16 m
  (`kSunShadowFade` / `kSunShadowReach`, 4000 / 8000 units). Native lighting ignores occlusion and the levels were lit
  with that in mind: the cliffs around Surdana's valley block a 28 degree sun from all of its floor, which the full
  trace turned into one large shadow. Characters, props, trees and nearby walls still cast; point lights are
  unchanged.

DXR debug views: `GSR_WATER_COVERAGE_DEBUG=4` the ray scene's receiver colour, `5` the radiance a surface returns
to a bounce ray, `6` the incoming bounce light alone. Evidence: [the investigation](../journal/2026-11-07/issue-1-ray-artifacts.md).

## Shadow contrast and ambient-only coverage, 4 November 2026

Native lighting modulates the GS image in display space. DXR and WebGPU now convert the shadow/ambient-occlusion
ratio to linear space before multiplying linear scene radiance. Previously a 20% native brightness ratio retained
about 48% of displayed brightness, weakening shadows and contact shading. Open surfaces retain their original
brightness; the change restores the native lighting ratio rather than introducing a global contrast adjustment.

Both backends also run contact occlusion with positive ambient lighting and no direct lights. The old backend,
dispatch and shader gates incorrectly required a direct light. WebGPU converts its stored linear shadow ratio
back to display lighting units when reconstructing water lighting, avoiding a second attenuation conversion.
See [the coverage investigation](../journal/2026-11-04/ambient-only-ray-coverage.md).

The initial review found only native-light shadows, contact occlusion and water reflections. The subsequent
transport extension above adds diffuse bounce and opaque reflections; DLSS SR/DLAA resolves their rendered output.

## Native and ray shadow ownership, 4 November 2026

The shared resident exporter excludes models whose native resource class is sky (`0x1001a`), including the
camera-following planet billboards that are not enclosing sky shells. They remain in the game's sky rendering,
but cannot cast physical shadows or become nearby reflection/geometry-guide surfaces.

For a controlled Surdana comparison, run `python scripts/harness/shadow_review.py --scene surdana-cliff --case both --case legacy-sky --backend both --dump-epoch 1800`.
Both cases use the same placement, camera turns and lighting settings. Only the latter admits sky-class models
to the ray scene. Check the face/left/right screenshots and the run receipts together.

For characters, the native projector owns direct shadow casting for each model it draws into the silhouette during
the current world submission. The silhouette's strip lookup records the visible body and each drawn attachment
with its lifetime generation. An immutable model snapshot publishes that ownership before EndWorld triggers the
modern pass. DXR and WebGPU use a separate direct-caster mask. Native-owned models remain shadow receivers,
reflectors, and contact-AO contributors. Models absent from the native silhouette can still cast ray shadows.
Native projection continues if the modern pass fails.

The projected silhouette is a 128 x 128 target rendered at the internal resolution. `sampleProjectedShadow` averages it
over one texel to each side (more at grazing angles) with one tap per rendered pixel, at most 8 x 8. Fewer taps leave gaps
and print each edge once per tap, which looks like a second shadow
([issue57-doubled-shadows.md](../journal/2026-12-23/issue57-doubled-shadows.md)).

In Rift Crystal's pillar chamber, the layer's directional light contributes fill and local point lights cast ray
shadows. The ray lighting fades across the chamber entrances. See the
[Rift Crystal comparison](../journal/2026-12-02/ootf-rift-crystal-shadows.md).

`DRAKAN_NATIVE_CHARACTER_SHADOWS=0` remains an isolation switch: with no native projector requests, the same models
regain direct ray casting. Settings changes and each new world submission recompute ownership. Evidence and the
limits of the reporter-scene reproduction are in [the issue investigation](../journal/2026-11-04/issue-1-shadow-fix.md).

## Still world under the pause menu, 24 October 2026

Behind the pause menu (0x17) and the pages it opens (Load 4, Save 5, Options 9, Controller 10, Audio 13) the
game holds the world still but submits it every frame, so SR evaluated a static image with a new Halton jitter
each frame and thin alpha-tested edges (grass, leaves) crawled. Without DLSS those frames are bit-identical.
Both world entries (`enterWorld`, `enterTemporalWorld`) now use zero jitter while `hud::frozenWorld` names
such a screen; history is kept. Surdana pause frames 30 samples apart: mean difference in the world region
0.25 -> 0.0007 (max 15 -> 10 levels, the remainder is the HUD text fade).

The level-exit "save to continue" confirmation (screen 2, before save browser 5) also uses zero jitter as of
5 November 2026. Its camera packets and ray pass remain active; it was previously missing from the frozen-screen
list. Guest screen reads after EndWorld now finish pending modern lighting before copying the target to VRAM,
matching the display/HUD resolve boundary. Reads during active world or late-water drawing remain unfinalized.
See [the closed-world readback regression](../journal/2026-11-05/closed-world-readback.md).

The Quick Inventory's 3D icons clear their rectangle in the shared depth buffer before drawing the model.
The renderer resolves the world before that clear, so the lighting pass uses the cave or level depth under the icon.

DXR traces land shadows at half the guide resolution when both guide dimensions are at least 2048 pixels.
The full-resolution composite weights nearby samples by the receiver depth and traces the pixel directly wherever
the samples disagree with its depth. Water shading keeps its full-resolution path.

The three point-light slots hold distinct emitters. Point-light shadow rays on both backends exclude close hits
from fixtures that contain the light, such as wall sconces. Those fixtures can still shadow other lights.

## Water and shadow shading upgrade, 23 October 2026

The DXR pass now shades water with an eight-wave world-space spectrum (sub-pixel waves become GGX
roughness), glossy reflections, slope-driven refraction, hue-aware Beerâ€“Lambert absorption, bed
caustics, crest scattering and shoreline foam. `ray_shadows` gives soft directional and point-light
shadows from per-pixel rotated samples (resolved temporally by DLSS), a terminator bias against
low-poly self-shadow stripes, and ray-traced ambient occlusion of the native ambient term (1 m
reach, at most 60% of it, open ground unchanged). Native models neither shadow nor occlude themselves, and
occluders across a shallow crease within 2 m are ignored, so faces and terrain show no facets. Direct light uses
welded per-vertex normals (7 float4 attributes per ray triangle), and receivers drawn at a coarser terrain LOD are
matched to the resident grid vertically
([ray-shadow-facets.md](../journal/2026-10-24/ray-shadow-facets.md)). The raster colour already contains the
distance fog, so shadows and bounced light change only the surface's share of a land pixel (`RayFog`: the camera's fog constants and
the world's `FOGCOL`; [issue8-fogged-shadows.md](../journal/2026-12-23/issue8-fogged-shadows.md)). World scale is about 500 units per metre. Details, test changes and
matched gameplay frames: [water-shadow-upgrade.md](../journal/2026-10-23/water-shadow-upgrade.md).

Reconstructed (CPU-clipped) water layers prove coverage only where their own GS depth passes the raster depth, so
a layer the GS hid under a low bank no longer marks the bank as water. Shoreline foam is limited to about 0.5 m
of horizontal reach from the waterline, estimated from the bed slope of neighbouring raster depths, so a flat
bank just under a wave-lifted native water tile gets no sheet of foam
([issue47-water-square.md](../journal/2026-12-10/issue47-water-square.md)).
The GS also draws water a little up a bank, past the line where the native surface dips under it. Where the raster
layers prove coverage, the surface follows the bank there (up to 0.5 m above the native surface), and foam is placed
by its distance (0.25 m) to the edge of the drawn water, found by a short search up the bed. Foam at the old line
drew a white stripe in open water
([issue54-55-foam-and-folds.md](../journal/2026-12-18/issue54-55-foam-and-folds.md)).

On opaque surfaces, ray-traced shadows retain some of the native picture as indirect fill when the frame
lights are heavily blocked. The fill eases in as more direct light is blocked, up to 35% of the native
display color under complete direct occlusion. Ambient occlusion still uses the native ambient term.
When ray-traced diffuse global illumination is on, its traced bounce supplies the indirect light.
[Rift Crystal lighting check](../journal/2026-12-02/ootf-rift-archway-render-review.md#native-lighting-in-deep-ray-shadows)

## Reflection and model-guide follow-up, 19 October 2026

The current source review found a runtime shader compilation failure in the
new model-motion path: `texture` is reserved by the D3D11 HLSL compiler. Renaming
the shader member to `textureIndex` restores guide compilation, including the
shared preparation shader used by SR/NR. Nonfinite current or previous instance
opacity now rejects model motion instead of bypassing the opacity check.

Ray-traced water now fades screen-radiance confidence over relative reverse-Z
error rather than abruptly switching to exported material color. The absolute
depth epsilon was removed so faraway unrelated surfaces cannot pass on that
epsilon alone. A GPU regression crosses the old cutoff: maximum display-channel
jump is 0.000244141, while a valid screen sample still contributes 0.251709.
This addresses a shading discontinuity; it does not prove that the previously
observed snowy-river coverage transition is resolved.

Point-light visibility now traces one ray instead of four identical rays.
Directional lights retain four samples. This reduces that operation's ray count,
not a measured whole-game frame-time result.

Validation: six focused Release renderer tests pass (scene geometry, scene
models, model motion, temporal presentation, DXR water/shadows, and neural
guides). The separate hardware guide run passes with no D3D11 debug warnings,
including posed-model motion, alpha cutouts, jitter, depth rejection and cuts.
The model raster test uses the existing moving-axis 0.003-pixel tolerance on
both axes because WARP leaves a 0.000195-pixel interpolation residual; reset and
camera-only zero-motion assertions remain exact. Evidence is saved under
`build/graphics-followup-20261019/`.

The subsequent requested deployment waited for the competing build to end,
removed its two empty AOT object outputs, and successfully rebuilt the complete
Release game. The broader synthetic renderer suite passed all 187 checks.
(The ShowCursor/FORCE linker warnings of that build are fixed since: strict linking, no `/FORCE`.) The deployed executable is
SHA-256 `cc55bc7f8fb350e579d1c55c3aac9d4c854bcd274c2ffbc7085bba5a524d9b94`.
Prior executable, settings and build metadata are preserved in
`build/graphics-followup-20261019/deployment-backup/`.

Three private-save gameplay runs completed normally: snowy river water,
Surdana pond shadows, and walking/strafe/turn movement with SR Quality and NR.
Same-frame effect comparisons exclude HUD/host overlays using the world ROI
`(300,100)..(1620,800)`. Water changed 175,160 pixels; shadows changed 388,093;
neural rendering changed 923,467. These are operation checks, not quality scores.
The motion capture at world epoch 200 shows 30,966 pixels changed by the native
model-motion pass, with Rynn's moving silhouette visible in the difference
image. Both SR and NR color readbacks are finite. The actual 1920x1080 D3D12
swapchain matches the finished D3D11 presentation with zero differing bytes.
All original, source-fixture and private save hashes were unchanged.

Visual inspection still shows the snowy river's foreground water coverage
boundary. This is not fixed by smoothing reflection shading confidence. Model
motion is now demonstrated during this movement sequence, but comprehensive
animation/material coverage, long-session stability and performance remain
unverified. Deployment enables Quality, neural rendering, modern water,
reflections and shadows; it preserves other settings. Evidence and reproduction
scripts are under `build/graphics-followup-20261019/`, with the final installed
executable smoke run under `dist/t/graphics-followup-deployed/`. That fourth
run also exited normally with unchanged saves, finite neural output, four
native shadow lights, matched moving-model geometry and a zero-byte swapchain
comparison. `deployed-gameplay.png` is the installed executable's actual
swapchain capture. Instrumented captures are not a performance benchmark.

## 19 October 2026 review

The current renderer builds with native-light DXR shadows, resident and proven
posed model geometry, water reflections, SR Quality and neural rendering in the
same pipeline. These are separate rendering stages; neural output processes
the rendered models and does not replace their meshes.

This review fixes two reproduced defects. Model-motion guides now match GS
depth within four float ULPs, preventing the old absolute tolerance from mixing
distant reverse-Z surfaces. Near-plane saturation also rejects object motion.
Fully faded model instances are omitted from the ray scene, so they cannot
consume transparent reflection layers or become primary shadow receivers.
Both added GPU regressions fail on the previous implementation and pass after
the fixes, including one-ULP valid motion, cuts and multiple invisible props.

Evidence is under `build/dlss-review-20261019`: Release game build; nine selected
renderer tests; 187 synthetic checks with zero failures; hardware guide tests
with no D3D11 debug warnings; real RAM/ISO model export and pose-change checks.
The synthetic suite initially exceeded a 60-second timeout and passed in 103
seconds with a 180-second limit. The combined coast gameplay run quit normally,
preserved all original/source/private saves and produced finite neural RGB.
The actual 1920x1080 swapchain matched the finished presentation image with
zero differing bytes at evaluation 200. Logs confirm native-light shadows and
DXR water in that run. These checks do not establish whole-game performance.

The snowy river still has a sharp reflection transition in the foreground.
Animated coverage requires proven pose ownership; the stationary coast run
did not establish moving-character motion-vector coverage. Full material,
environment and whole-game visual quality remain incomplete. Ray Reconstruction
is not implemented, and frame generation was not at the time (it is since December 2026).

The [resident model reflection follow-up](../journal/2026-10-18/reflection-scene-review.md)
adds offscreen visible props, native UV/material export, read-only texture
loading, alpha cutouts and instancing. It removes hidden helper-box reflections
and fixes CLUT sampling. Final DLAA/Quality + neural swapchain audits pass;
animated-model, material and later-map limits remain documented.

The [native water and resident geometry follow-up](../journal/2026-10-18/water-global-review.md)
removes the Surdana tint restriction, adds offscreen terrain/ceiling geometry and
textured ray hits, and fixes late water overwriting the processed shoreline.
It includes final-build matched gameplay captures and another swapchain audit.
Unseen props and full material coverage remain incomplete.

The [18 October presentation/water review](../journal/2026-10-18/dlss-water-review.md)
adds presentation-backed runtime status, a same-world neural off/on comparison,
actual swapchain readback verification, and an optional experimental DXR water
pass. Its material and reflection coverage limits apply; DLSS alone does not
create new water or ray-traced reflections.

Updated 2026-10-18. **DLSS 5 Neural Rendering is integrated and has evaluated live Drakan gameplay at 2048x2048 on the RTX 5080.** Super Resolution / DLAA can now run before NR in the merged renderer. The matching NVIDIA-signed Streamline 2.13.0 / NGX 310.8.0 runtime bundle is used for coexistence. Both features remain optional and off by default.

## Limits of the motion and depth guides

Moving-object coverage is partial. Verified indexed/sequential paths can include
bone-deformed sources; CPU-clipped direct-GIF paths, unmatched inline groups,
particles and mixed transparency retain conservative camera/invalid fallback.
Fast motion and disocclusion can still produce artifacts. Live readback measures
motion distinct from camera fallback; it is not a ground-truth optical-flow or
image-quality comparison. SR reconstructs guides and alpha from its input, not
new full-resolution geometry. Ray Reconstruction is not added. Combat evidence and its remaining gaps are recorded in
[combat-encounters.md](../journal/2026-10-17/combat-encounters.md). Long runs and device-loss recovery
remain unverified. The older prototype limitations below describe the earlier
path, which is no longer used for combined world rendering.

Browser portability: the camera packet is standard C++; all NVIDIA, Win32 and D3D types remain in the optional native renderer/bridge. A browser renderer can leave NR unavailable. No browser build is claimed.

## NVIDIA version and SDK evidence

NVIDIA describes DLSS 5 as a final neural rendering stage using engine color and motion information to enhance lighting/material appearance, with developer controls. This is a separate integration from Super Resolution, DLAA, Ray Reconstruction and Frame Generation. See the [September 22 NVIDIA developer article](https://developer.nvidia.com/blog/whats-new-for-game-developers-dlss-5-with-3d-guided-neural-rendering-nvidia-ace-updates-and-new-rtx-kit-capabilities/).

NVIDIA's [October 13 update](https://www.nvidia.com/en-us/geforce/news/dlss-5-faster-ai-model-hogwarts-legacy-rtx-spark-laptops/) says DLSS 5 launched in September in NBA 2K27 and announces a faster neural rendering model for October 16. Its RTX Remix update is announced for October 23, still in the future at this audit date. DLSS 5 exists; describing it as a rumor or relabeling this SR prototype as V5 would be incorrect.

The [NVIDIA developer download page](https://developer.nvidia.com/rtx/dlss) separately lists SR/DLAA, RR and frame generation. Its October 2026 Unreal package note identifies DLSS 4.5 with SL 2.14.16 / NGX 310.9.16. An NGX/DLL version does not establish a DLSS product generation.

Earlier public SDK audit: `tools/dlss/dlss_sdk`, commit `9981c6350dc58c0ce21f024fd65e31e851c31689`; release `nvngx_dlss.dll` file/product version `310.9.16.0`. Streamline checkout: `087f076eaa34e89010269b90d472234953670d3a`. Those inspected packages contained SR, RR and FG components, without the later supplied NR bundle. The SR code calls `NGX_D3D11_CREATE_DLSS_EXT` / `NGX_D3D11_EVALUATE_DLSS_EXT`; the new NR bridge uses the separate Streamline feature 1004.

**Earlier V5 investigation:** the local-bundle probe and subsequent continuous/game tests supersede its missing-runtime and integration gates. The public-package findings below are historical artifact audits. Replacing the SR DLL or selecting an SR preset does not implement V5.

## DLSS 5 SDK/API follow-up (2026-10-17)

Earlier bounded research inspected public packages and community source. The later user-supplied package and passing support probe above supersede its local-runtime blocker; the package inspections below remain accurate for the particular public archives examined.

| API/package | Finding |
| --- | --- |
| Vulkan NR | NVIDIA's [pinned sample CMake](https://github.com/nvpro-samples/vk_gltf_renderer/blob/4e02cfe5a759adb5d274e1ed88486aab5829e8df/CMakeLists.txt#L342-L350) requires the external beta header `nvsdk_ngx_helpers_dlssnr_vk.h`. Its [NR source](https://github.com/nvpro-samples/vk_gltf_renderer/blob/4e02cfe5a759adb5d274e1ed88486aab5829e8df/src/dlss.cpp#L459-L619) uses NR-specific Vulkan create/evaluate helpers. This is concrete API evidence, but the inspected public packages do not supply that beta dependency. |
| D3D11/D3D12 NR | At the public-package audit stage the NR contract was not established. The later supplied plugin explicitly declares D3D12/Vulkan, and the isolated D3D12 NR evaluation now passes. Native D3D11 NR is unsupported in that runtime. [Community source](https://github.com/MotionflowOffical/UniversalDLSS5/blob/d483b6f0416fcad7ecd5ef703eb1eafc3fb3c96b/src/neural/ngx_nr.cpp) suggests shared textures/fences for interoperability; its caller/forwarder workarounds were not used in our passing probe. |
| Public packages | Downloaded Streamline 2.14.16 x64: 511 entries, NR identifier/changelog but no NR-specific files. Current UE 5.8 v8.9.0 ZIP directory: 1,104 entries, no NR-specific filenames. Public NVIDIA/DLSS source tree likewise had no NR-specific paths. These bounded artifact findings do not assert that no private SDK exists. |

Earlier SDK follow-up recommendations (not prerequisites for the implemented local path):

1. Request the custom-engine NR evaluation package through [NVIDIA Developer Contact](https://developer.nvidia.com/contact), category **NVIDIA GameWorks Support**, or ask in the [DLSS developer forum](https://forums.developer.nvidia.com/c/gaming-and-visualization-technologies/dlss/493). These are verified general channels; no NR-specific application/eligibility process was found.
2. Request the matching NR headers, guide and distribution terms for the supplied runtime; confirm supported interoperability, registration and color/depth/motion/mask/reset requirements. The local runtime and synthetic evaluation prerequisites are already satisfied; the remaining published-contract and game-integration questions are separate.
3. Recheck the [official DLSS downloads](https://developer.nvidia.com/rtx/dlss) and [Streamline releases](https://github.com/NVIDIA-RTX/Streamline/releases) for a published NR contract. NR remains opt-in in the combined build.

The research reports and the unsent access-request draft were kept in the former owned runtime checkout (`tools/PS2Recomp-dlss`, not part of this repository). They described the earlier public-package audit. The subsequent authorized local probe results are recorded above. No community binary was executed and no request was sent.

## Earlier renderer SR/DLAA prototype (historical)

- Configuration: `[video] dlss = off|dlaa|quality|balanced|performance`, `dlss_preset = auto|j|k|l|m`, `dlss_sharpness = 0..1`. Presets are SR hints subject to runtime support; none enables V5. Unknown modes become off; nonfinite sharpening is sanitized.
- NGX sits behind `Upscaler` in `runtime/gs/src/temporal.h`. Default `GSR_DLSS=OFF` links `dlss_stub.cpp`. Missing SDK also selects the stub and prints OFF during configuration. The off build needs no NVIDIA SDK/DLL.
- The preliminary probe checks adapter vendor and an actual DLL file in `DRAKAN_DLSS_DIR` (UTF-8), the executable directory, or `<exe>/dlss`. This is not proof of RTX/driver/feature support. NGX capability query, feature creation, camera validation and target allocation happen before reduced-resolution drawing or jitter.
- VIF1 forwards copied VU rows 0..6 in the GIF bridge queue. Destination tracking accounts for skip/fill/wrap. The core callback uses standard C++ types and atomics. Off installs no callback and queues no camera records. Live enable installs it; disable/detach removes it. Detach waits for in-flight callbacks without holding a mutex across queue/renderer calls.
- World classification uses GS draw/depth/scissor heuristics. Jitter is Halton; camera motion vectors are reconstructed from depth and captured matrices. Resolve precedes detected HUD drawing, display/readback and end-of-frame cleanup. Each target stores its camera/jitter snapshot; pending worlds finish before sharing temporal targets.
- Pending draws flush before live changes. Mode/preset/sharpness changes release the old pipeline/NGX session; scale changes and guest reset discard history. First/new features, geometry changes, explicit `Renderer::upscaleCut()`, long gaps and failed resolves reset history. Cut flushes pending geometry; guest reset clears captured cameras.
- Missing prerequisites retain full-resolution drawing. Evaluation failure stretches the already reduced current world spatially and disables SR at the next frame boundary. Failure text remains in renderer status; explicit toggle permits retry. Feature/parameter release precedes NGX shutdown/device teardown. Another active D3D11 device is rejected rather than shutting down its NGX session.

## Earlier SR/DLAA prototype limits (separate from NR)

The earlier SR tests did not validate image quality, correctness or speedup. HLSL compiles when the optional pipeline initializes; a C++ build alone does not execute or compile those shaders. The NR path above uses the separately validated guide implementation and RGB-only composition.

VU row layout, matrix interpretation and depth reconstruction are inferred from existing analysis. Camera motion does not track animated characters, moving objects, particles or transparency. There are no object motion vectors, reactive masks, exposure integration or robust automatic camera-cut detection. World/HUD/menu/movie separation is heuristic; unusual effects, render-to-texture and GS depth/alpha conventions can produce artifacts. Resolve writes conventional GS alpha 0.5, which can affect destination-alpha effects. The cut API exists, but no new level-load/cutscene hook was added.

Output is the detected native frame region times internal scale, not the swapchain viewport. Scale is not automatically tuned to display size. Configurations share one feature; geometry changes reset history. Device-loss/memory-pressure behavior needs live validation. No device recreation system was added. The process-global NGX session supports one D3D11 device at a time.

Browser portability: NGX and `temporal.*` stay inside the existing Windows GPU backend; VIF core gains no Windows/NGX types. A future WebGPU backend can leave this feature unavailable. No browser build was attempted; existing abstraction gaps remain in `docs/reference/portability.md`.

## Earlier SR build and integration handoff

The runtime now lives in this repository (`ps2recomp/`, `runtime/gs/`); the old `tools/PS2Recomp-dlss` checkout is obsolete. Historical build tree: `build/recomp_dlss/rt`; executable: `build/recomp_dlss/bin/drakan.exe`. Current equivalent, from the decomp root with CMake on PATH (single root, see `BUILDING.md`):

```powershell
cmake --build build/recomp_dlss/rt --config Release --target ps2EntryRunner -- /m:2 /v:m
cmake --preset runtime-tests -B build/recomp_dlss/gs_off -DGSR_DLSS=OFF
cmake --build build/recomp_dlss/gs_off --config Release --target gsr -- /m:1 /v:m
```

The native configuration has `GSR_DLSS=ON` and tests disabled. The prototype bin's SR DLL predates this continuation. For a separately authorized runtime, use the documented search locations. The project GUID is a development identifier; confirm NVIDIA registration/distribution requirements before shipping.

For later explicitly authorized gameplay validation: compare off/DLAA/Quality; exercise toggles, scale changes, reset/load/cuts, HUD, menus, movies, resize and shutdown. Debug controls: `DRAKAN_DLSS_LOG=1`, `GSR_UPSCALE_TIMING=1`, `DRAKAN_DLSS_DEBUG=mv`. Renderer startup overrides: `GSR_UPSCALE`, `GSR_UPSCALE_PRESET`, `GSR_UPSCALE_SHARP`; INI environment overrides: `DRAKAN_DLSS`, `DRAKAN_DLSS_PRESET`, `DRAKAN_DLSS_SHARPNESS`. Remove overrides when checking INI persistence. Timing measures resolve only; no screenshot/performance results are claimed.

Historical SR handoff: owned runtime commit `026da3d` was subsequently cherry-picked by the integrator; the combined build was tested and deployed by the integrator. The agent's NR continuation changes only this shared document and its owned isolated prototype. It does not modify shared renderer/settings sources or dist. The parent repository ignores tools, so its diff omits nested checkout changes. Preserve concurrent worker edits. Starting owned-file snapshots are under `build/recomp_dlss/resume_baseline`.

## Continuation file inventory and build evidence

Files edited during this continuation (relative to the decomp root):

- `runtime/gs/CMakeLists.txt`: configuration-specific NGX CRT library selection.
- `runtime/gs/include/gsr/gsr.h`, `runtime/gs/src/gs_internal.h`, `runtime/gs/src/gs_core.cpp`: capability API, synchronized diagnostics, flush before toggle/cut.
- `runtime/gs/src/d3d11_backend.cpp`: lifecycle/reset, target snapshots, frame safety, allocation/feature preflight and failure disable.
- `runtime/gs/src/temporal.h`, `runtime/gs/src/temporal.cpp`: prepare/reset API, checked allocations/maps/states, explicit matrix packing, new-feature history reset and fallback.
- `runtime/gs/src/dlss_ngx.cpp`: UTF-8 path buffer fix, parameter cleanup, session retry/shutdown and precise probe wording.
- `runtime/settings/src/Menu.cpp`, `runtime/settings/src/Store.cpp`: experimental SR naming, accurate preset help and accessible Off option.
- `ps2recomp/ps2xRuntime/CMakeLists.txt`: native DLSS glue compiled only in the Windows GSR branch.
- `ps2recomp/ps2xRuntime/src/lib/drakan_dlss.cpp`, `drakan_dlss.h`, `drakan_vu1_hook.h`: toggleable atomic hook, detach lifetime, capability forwarding.
- `ps2recomp/ps2xRuntime/src/lib/ps2_vif1_interpreter.cpp`: atomic callback load and actual destination row tracking.
- `ps2recomp/ps2xRuntime/src/lib/gs/gs_gsr_bridge.cpp`: attach before settings capability snapshot.
- `docs/reference/dlss.md`: this status/evidence/handoff.

Inherited DLSS changes in `gs_shaders.h`, `dlss_stub.cpp`, settings `Host.h` / `Types.h`, bridge header and settings-host adapter were preserved. Stability/combat scripts, other worker checkouts and their documentation were not edited.

Compile/link evidence: Release `ps2EntryRunner` and a separate Release `gsr` with `GSR_DLSS=OFF`, `GSR_BUILD_TESTS=OFF`. Build logs are in `build/recomp_dlss`; final logs are `resume-portable-build.log` and `off-final-build.log`. Earlier logs are retained, including an intermediate VIF tracking scope error that was corrected before the final build. The executable is `build/recomp_dlss/bin/drakan.exe`; the off library is `build/recomp_dlss/gs_off/Release/gsr.lib`.

At the time, native linking reported `LNK4006` (`ShowCursor` from raylib/user32) and `LNK4088` (`/FORCE`, image may not run); both are fixed since (strict link, raylib's `ShowCursor` renamed by a compile definition). Existing conversion warnings also appeared. A successful build is compile/link evidence only, not executable, shader or gameplay validation. Both parent and nested `git diff --check` were clean after the source changes (line-ending conversion notices only).


The 2026-10-19 movement follow-up retains proven sky-background exclusion across camera movement, interpolates native terrain lighting correctly, and fades mismatched terrain shadow receivers. See [water edges and movement validation](../journal/2026-10-19/water-edges.md) for the deployed build, three-area neural/motion checks, clean performance samples and contended timing limitations.
## Further reflection filtering and motion texture validation

See [water-polish.md](../journal/2026-10-19/water-polish.md) for the next filtering,
shoreline and moving-model texture-array pass, with scope and remaining limits.

## Shallow shoreline and directional sky follow-up

See [water-sky.md](../journal/2026-10-20/water-sky.md) for projected-pixel shoreline
coverage, retained world-direction sky colours, and the remaining native geometry
limitations.

See [render-limits.md](../journal/2026-10-20/render-limits.md) for full-viewport sky
observation, the shared sky reduction, fixed-scene timing methodology and the
remaining terrain, moving-model and whole-game coverage limits.

See [shore-shadow.md](../journal/2026-10-21/shore-shadow.md) for the correction to
shadow continuity at partially covered water edges and expanded fixture checks.

See [dlss-overhead.md](../journal/2026-10-21/dlss-overhead.md) for motion-guide
alpha-array capacity reuse, cutout correctness tests and performance limits.

World-triangle preparation caching and stage profiling: [21 October validation](../journal/2026-10-21/dlss-world-cache.md).

A [deferred ray CPU-wait experiment](../journal/2026-10-21/dlss-ray-wait.md) passed image checks but regressed full-game performance and was rejected.

A [GPU-local ray material experiment](../journal/2026-10-21/dlss-material-residency.md) also
passed image and movement checks, but measured 2.78% slower and was not deployed.

[Packed ray textures](../journal/2026-10-21/dlss-packed-textures.md) reduce texture storage
by 75% in a private candidate. Hardware tests and three-area movement validation
pass; uncontended performance measurements are required before deployment.
