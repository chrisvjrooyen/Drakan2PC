# Doubled character shadows (issue #57), 23 December 2026

Rynn, Arokh and villagers in Surdana show every shadow edge two or three times, side by side. v0.1.101, Direct3D 11,
1920x1080.

## Cause

The game draws a character's silhouette into a 128 x 128 texture and projects it onto the ground. Since c695a285 (5
December, v0.1.71) the port samples that texture with its own filter, so that thin parts stay visible at grazing
angles: four taps, each at least one silhouette texel from the centre. The port renders the silhouette at the internal
resolution, so it is sharp, and four taps two texels apart print four copies of it. On the ground the distance grows
with the caster: a texel of Arokh's silhouette covers far more ground than one of Rynn's.

`projectedShadowTest` measures it: across one straight edge the old filter gives two hard steps with a level stretch of
0.95, 1.65 and 1.79 texels between them at internal scale 1, 3 and 5.

## Fix

`sampleProjectedShadow` (`gs_rt_sampling.inc`, `gs_shaders_wgsl.h`) spreads its taps evenly over the same footprint,
one per rendered silhouette pixel, from 2 x 2 up to 8 x 8. An edge is one ramp again (longest level stretch 0.07 texels
or less), as dark as before and 1.7 texels wide. Direct3D 11 and WebGPU give the same numbers. Pixels of the receiver
outside the silhouette's view return at once, since every tap there is empty.

## Not the cause: ray-traced shadows

The same views with `ray_shadows = 0` and with `DRAKAN_NATIVE_CHARACTER_SHADOWS=0`, old build:

| Place | Both on | Ray shadows off | Native projector off |
|---|---|---|---|
| Dirt path at the Surdana start, Rynn | one shadow, copied outline | the same | longer ray shadow, clean outline |
| Grass, slot 33 save, Arokh | one shadow | the same | a different (ray) shadow |
| Stone models, slot 12 and 33 saves, Rynn | ray shadow only | none | the same ray shadow |

So the ownership rule holds: in none of these views did a character cast both. The projected shadow appeared on terrain
and not on stone models. The reporter's paved courtyard blends into the grass, so it is probably terrain as well.

## Checked in the game

Build 56b07292, Direct3D 11, 3840x2160, the reporter's settings from the earlier issues:

- Dirt path at the Surdana start, same view before and after: the copied outlines are gone and the shadow is as dark.
- Town paving (`place 451816 161119 500435 3.1416`), the reporter's kind of ground: copied outlines before, with ray
  shadows on and off; none after. The two runs differ slightly in camera angle.
- `GSR_GPU_PASS_TIMING=1` on an RTX 5080: the world pass takes 0.6 to 0.8 ms per frame before and 0.3 to 0.8 ms
  after, so the cost of the extra taps is within the noise.

Not checked: Arokh on paving, the reporter's own save (its download gives a 404), the character motion mod, and the
whole game on WebGPU.
