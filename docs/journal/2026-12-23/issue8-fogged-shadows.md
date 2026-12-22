# Dark patches on far mountains: ray shadows over distance fog (issue #8), 23 December 2026

Follow-up of [the sky and AO round](issue8-46-sky-ramp-ao-stripes.md). In the reporter's slot 33 save (Surdana, looking
over the bay) dark crescents and specks hang where the fog hides the far mountains completely. The sky fix did not
change them.

## Cause

Three runs of the same save and recipe, unchanged build: all settings on shows the patches, `ambient_occlusion = off`
shows the same patches, `ray_shadows = 0` shows none.

The GS mixes the distance fog into each pixel while it draws: `pixel = surface * F / 256 + FOGCOL * (256 - F) / 256`. The
ray passes run afterwards and multiplied the finished pixel by the shadow ratio (direct light and ray-traced occlusion).
Where only fog was left, the shadow of the hidden mountain darkened the fog. In half fog a shadow was twice as strong as
it should be.

## Fix

`RayOptions::fog` (`RayFog`, `ray_scene.h`) carries the fog to both ray passes: the start and slope from the fog
constants of the world's vertex programs (`SceneGuideCamera::fogClamp`, so `view_distance` and the underwater fog are
included), the colour from the `FOGCOL` of the world's latest fogged draw. A draw log of three frames of the save has one
`FOGCOL` (0x886a5e) for all 1,683 fogged draws.

`shadowRaster` (`ray_water.hlsl`, `ray_trace.wgsl`) splits the pixel again: the surface's share takes the shadow, the
fog's share stays. The fog's share is limited to the pixel itself, so a shadow never brightens anything. Pixels in front
of the fog keep their value exactly.

Global illumination made the same mistake the other way round: light bounced onto hidden mountains stood in the fog as
faint bright patches (up to 10 levels in this save). The bounced and reflected light on land now fades with the
surface's share too. Modern water keeps its own composite and is not changed.

## Checked

- In the game, Direct3D 11, 3840x2160, the reporter's settings and slot 33 save, same recipe before and after (pictures in
  `build/review/issue8-46/`, `fogged-mountains*.png`, before on the left). In the fully fogged area over the bay every
  pixel is now the fog colour (94, 106, 136), as with `ray_shadows = 0`. Before, shadows went down to (64, 74, 101) and
  global illumination up to (100, 115, 146).
- `gsr_test_ray_water`: a blocked sun and a red bounce in front of the fog (values unchanged), in half fog and in full fog
  (untouched picture). `gsr_test_ray_trace`: the same for the WebGPU pass on an RTX 5080, without the bounce in half fog.
- The runtime suite: 196 passed, 6 skipped (they need game data).

The WebGPU tests build on Windows with `-DDRAKAN_NATIVE_WEBGPU=ON` (tree `build/webgpu-tests`, target
`gsr_test_ray_trace`). Their display-lighting check had failed since fd3c5d29 (2 December), which changed the shadow fill
and updated only the DXR test; its expected value is corrected.

Not checked: the whole game on WebGPU, and far shadows on modern water.
