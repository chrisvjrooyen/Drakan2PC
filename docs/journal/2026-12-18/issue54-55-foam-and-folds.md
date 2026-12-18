# Issues #54 and #55, second round: foam stripes in the river and lines on the snow

The reporter still saw both on v0.1.96 (`9e72bf2`, Direct3D 11) after `706dca7f`. The new screenshots show two
different defects, and only one of them is ambient occlusion. The save attachments return 404 without a browser
login, so both were reproduced from New Game with `place` (`play_run.py`, the reporter's settings).

## #54: white foam away from the bank (modern water, not AO)

Reproduced at the Surdana water wheel (`place 454500 161000 525000`). The dark bands of the first report are gone.
What is left is a white foam line in open water with a strip of plain water between it and the bank.

The native grid gives the water surface, the reconstructed GS layers prove where water was drawn. These layers use a
different depth scale, so the GS draws water a little up the bank, past the line where the native surface dips under
the ground. Modern water stopped at that line and put its foam there, while the raster water went on to the visible
edge. The issue #47 notes had recorded the strip as a separate, older flaw.

Fix, in `ray_water.hlsl` and `ray_trace.wgsl`:

- `waterSurface`: where layers cover the pixel and the bank is at most 0.5 m above the native surface, the surface
  follows the bank (fading out over the second half), so the strip is shaded like the rest of the water.
- `shoreBand`: with raster coverage, foam depends on the distance to the edge of the drawn water. It searches up the bed
  slope (0.25 m, 7 halvings). Water drawn all the way means no foam. Points off the screen count as water.

A first version used 4 halvings and counted points off the screen as dry. That gave comb-like foam edges and a pale
sheet along the screen border.

## #55: lines along distant terrain folds (AO)

Reproduced above the Shiverbane bridge (`--level 5`, `place 692224 116000 512000`, looking down). With AO off there
is no line. A temporary hook (removed again) dumped the world depth and the AO constants, and a NumPy copy of the
shader run on the dump draws the same lines as the game.

Profile across one line: the two triangles meet at a real angle of 34.9 degrees, 19,000 units from the camera. The
plane fit is exact on both sides and fits at every pixel. At that distance the 900-unit reach covers only 54 render
pixels (the cap is 360), so the occlusion of the fold (0.063 at its peak) is confined to about 13 pixels on each side.
That band reads as a line drawn along the polygon edge.

Fix, in both copies in `ambient_occlusion.h`: occlusion fades out between 0.5 and 0.2 of the capped screen radius,
about 5,700 to 14,300 units away at this field of view. Pixels with occlusion above 0.02 in one dumped frame:

| View distance | Before | After |
| --- | --- | --- |
| below 5,700 | 35,094 | 35,094 |
| 5,700 to 9,000 | 45,127 | 27,543 |
| 9,000 to 14,300 | 206,578 | 17,255 |
| beyond 14,300 | 163,413 | 0 |

The cost is that distant objects lose their contact shading too.

Tried and dropped:

- A higher angle bias. 0.35 already failed the wall and floor contact test, and 0.5 still left a hairline in the game.
- A fade for samples at shallow angles. It failed the same contact test and only thinned the line.
- A wider slope fit at a distance, on the theory that float depth precision was too low. The dump showed a far offset
  of 0, so the precision is ample, and the change did nothing in the game.

## Verification

- In game, D3D11, the reporter's settings at 3840x2160, rebuilt with `-Incremental`. Pictures in
  `build/review/issue54-55/`, runs in `build/harness/issue54-wheel-fix3` and `issue55-down-fix3`.
  - River: the foam lies on the visible bank, without the strip of plain water behind it.
  - Snow: at the bridge the line is gone and the picture matches the run with AO off.
- New tests: `ray_water_foam_band` (drawn water running up a bank gets no foam at the old line, water ending there keeps
  it) and the terrain fold case of `gsr_test_synthetic --ambient-occlusion-only`.
- Full runtime suite on the final code: no failures in 202 tests, 6 data-dependent skips. An earlier run, while the
  game was being built and run, also failed `native_display_commit` once. It passed in the final suite.
- Both WGSL shaders pass validation with `wgpu` 0.33. They were not run: this PC has no WebGPU build.
- Not checked: the reporter's own save, which would not download, and the GPU cost of the foam search (up to 8 extra
  coverage rays, only for pixels in the foam band).

