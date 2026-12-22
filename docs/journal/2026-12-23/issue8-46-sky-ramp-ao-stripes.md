# Issues #8, #46, #53 and #55: sky polygon gradients and AO stripes, the shared causes

The reporter retested v0.1.101 (`691b8540`) on Direct3D 11 and reopened two complaints that earlier rounds had closed:

- #8 (with what was left of #53 and #55): dark planes in the distance and gradients across the polygons of the sky.
- #46 (with what was left of #55): AO stripes in the air around Rynn and shelves, streaks in room corners.

Both had survived several fixes because each round treated a symptom. The save attachments of the last round return 404
without a browser session; the older slots 12 and 33 from #46 do download.

## Sky: forced bilinear reads unwritten rows of the colour ramp

The sky dome's colour ramp is a 64 x 64 raw 24-bit texture (PSMCT24). The game writes two bands of a few rows (0 to 6
and 32 to 38 in the Shiverbane capture of 21 November) and point samples inside them. The other rows are leftover video
memory. Each sky polygon runs across a whole band, so its last pixels sit right at the last written row.

`filter = bilinear` overrode the game's point sampling for every draw, so those pixels blended with the next, unwritten
row: a gradient towards black, or coloured stripes, along the same side of every polygon. That is the "wall of cells",
the "vertical bands" and the fan of rays at the zenith.

Why it was missed: the logs of both reporters (#46 and #53) say `filter 2`, and #8 lists `filter = bilinear` in the
settings of 5 December. Every earlier reproduction ran with `filter = game`, where the picture is clean. The fix of
November (`cf20bc18`) removed the same bleeding from the texture upscaler, not from the sampler.

Fix (`gs_draw.inl`, shared by both backends): a raw 24-bit texture that the game point samples without mip levels keeps
the game's filter. No disc or pack texture is raw 24-bit colour, so nothing else loses its forced filtering.

Test: `skyRampFilterTest` (`gsr_test_synthetic --sky-ramp-only`). With bilinear forced the polygon was up to 80 levels
off the written colour before the fix and is exact after it. A 32-bit texture still gets forced bilinear.

## AO: every pixel sampled the same few offsets

The shader took 8 fixed directions with 2 (SSAO) or 4 (HBAO) fixed distances and blended the raw result into the world.
A silhouette edge is therefore stamped onto the surface behind it once per sample, as parallel steps at fixed screen
distances. The earlier rounds changed weights, reach and bias, which made the steps fainter but could not remove them.

`ambientOcclusionStripeTest` measures it: a panel 60 units in front of a wall, the wall's colour (240) going away from
the panel's edge.

| | Old | New |
| --- | --- | --- |
| SSAO, row | 210 for 17 px, 226 for 29 px, then 240 | smooth from 202 to 240 |
| SSAO, largest step (row / column) | 15 / 13 | 3 / 3 |
| HBAO, row | 152, 173, 195, 215, 219, 237, 240 in plateaus | smooth from 165 to 240 |
| HBAO, largest step (row / column) | 22 / 20 | 5 / 4 |

Fix (`ambient_occlusion.h`, both shaders, and the two backends): two passes.

1. `main` writes the raw occlusion to its own target. The 8 directions are turned and the distances shifted by a 4 x 4
   pixel pattern: 16 turns with 16 different shifts, so 128 directions in every 4 x 4 pixels.
2. `resolve` averages exactly one 4 x 4 pattern over the pixels that lie on the same plane (tolerance 2 % of the view
   distance) and darkens the world. The pattern cancels, the silhouette stays sharp. A pixel whose slope could not be
   fitted takes the average of its neighbours on the same surface.

The strength factors stayed as they were (0.30 and 0.23). A lower SSAO factor (0.16) failed the wall and floor contact
test.

## Checked in the game

Direct3D 11, 3840x2160, internal scale 5, the reporter's settings (`filter = bilinear`, `material_detail = all`, view
distance 1.23, terrain distance 1.38, LOD 3, FOV 80), unfixed and fixed build with the same recipes. Pictures in
`build/review/issue8-46/`, unfixed build on the left.

- Surdana start, looking up: with the unfixed build `filter = game` is clean and `filter = bilinear` shows the fan of
  rays, with nothing else changed. The fixed build is clean with bilinear.
- The reporter's slot 33 from #46: the striped panel at the horizon is gone.
- The reporter's slot 12 from #46: with HBAO the vertical stripes on the wall beside the door edge are gone, SSAO is
  clean too, and corners and contacts keep their shade.

Also checked:

- The WGSL of both AO passes was run on this PC's GPU with `wgpu` 0.33 (Vulkan) on the scene of the stripe test. The
  values equal the Direct3D 11 ones (edges 202, 212, 165, 179 and the same largest steps). The full game was not run on
  WebGPU: this PC has no WebGPU build of it.
- `gsr_test_synthetic` in full, and the runtime suite.

Not checked: the newest save of the reporter (404), the palace shelves of his screenshots, and Stratos (#53).
