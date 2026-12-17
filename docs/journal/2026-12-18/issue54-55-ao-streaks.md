# Issues #54 and #55: AO streaks around Rynn and polygon lines on water

Both reports: WebGPU, `ambient_occlusion = ssao`, Surdana. #55 shows dark bands hanging next to Rynn and her sword
and streaks on the floor below her legs. #54 shows dark polygon outlines on and under the river instead of foam.

This PC's build has no WebGPU backend (`renderer 'webgpu' needs WebGPU: using Direct3D 11`). The D3D11 HLSL and the
WebGPU WGSL in `runtime/gs/src/ambient_occlusion.h` are the same algorithm, so both symptoms were reproduced and
measured on D3D11. The reporter's save attachment would not download, so the runs used a fresh New Game in Surdana
(`play_run.py`, the reporter's settings with `renderer = d3d11`, ray shadows off), screenshot minus the AO-off frame.
The first frame showed both: vertical streaks on the ground between and below Rynn's legs, and thin dark lines along
the triangle edges of the mountain behind her.

## Measuring

A temporary hook (removed again) wrote the world depth buffer and the AO constants every 20th AO pass. A NumPy copy
of the shader run on the dump matched the in-game AO picture. Per-sample output:

- Streak pixel at (1195, 2222) of the 2560 x 2560 target, view depth 1325: the slope fit failed on both sides of
  both axes (errors 2,500 to 7,500 times the tolerance), so the slope fell back to 0. The surface was then treated as
  a plane facing the camera, and every nearer sample counted as height above it: the measured `height` equalled
  `-dz` for every tap, sines 0.6 to 0.86, AO 0.41.
- Ground between the legs at (1260, 2100), depth 1467: the fit was valid, but the taps landed on her legs 250 to 310
  units nearer the camera, with sines 0.36 to 0.67 and linear weights 0.35 to 0.53 (AO 0.13). Rynn is about 900
  units tall (about 1,400 render pixels at depth 1,200 with a focal length of 1,829), the same as the 900-unit reach.
  Each of the 8 fixed directions and 2 taps then stamps a copy of the leg onto the ground: the streaks.
- Mountain line pixel at (2239, 295), depth 6,599: the X fit failed (left error 1,000,000 times the tolerance,
  right 1,065 times). With slope 0, samples on the receding slope gave AO 0.35 along a one-pixel line. The soft bands
  next to the lines are the shallow concave creases between big terrain triangles, which the kernel radius
  (about 900 world units at that depth) turns into polygon outlines. The river bed under the water has the same
  creases, which explains #54's outlines.

## Fix

In both shaders:

- a pixel whose slope cannot be fitted on an axis gets no occlusion;
- an angle bias of 0.2: `sine = saturate((sine - 0.2) / 0.8)`, so samples less than about 12 degrees above the
  plane (shallow terrain and water creases) do not count;
- the distance weight is squared, `(1 - dist / falloff)^2`, so occluders a few hundred units away count much less.

A 400-unit reach was also tried. It cut the streaks a little more, but the synthetic depth-step and wall-floor
contact tests stopped darkening, so the reach stays at 900. With the screen cap, close-up results are almost
the same.

Replay of the same dump (SSAO):

| | Before | After |
| --- | --- | --- |
| below the feet, max / mean | 0.121 / 0.0149 | 0.075 / 0.0054 |
| between the legs, max / 99th percentile | 0.410 / 0.211 | 0.201 / 0.121 |
| mountain area pixels above 0.05 | 35,463 | 6,693 |
| frame pixels above 0.1 | 444,419 | 94,092 |

## Verification

- `gsr_test_synthetic`: all 463 checks pass, including the depth-step, grazing-floor, wall-floor contact,
  thin-silhouette and #46 halo tests (`--ambient-occlusion-only`).
- In game, D3D11, rebuilt with `-Incremental`, runs `build/harness/issue54-fix-ssao` and `issue54-fix-hbao` against
  `issue54-off` and the earlier `issue54-ssao`: the leg streaks are reduced to faint contact shading at the feet,
  the triangle lines on the mountain are gone, and the gate and wall bases keep their contact darkening.
- Not checked: the WGSL on a real WebGPU device (no WebGPU build here), and the river scene from #54. The reporter
  should confirm both with their save.
