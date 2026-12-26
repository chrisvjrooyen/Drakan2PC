# Issue 59, follow-up: the first frames on a weak graphics unit

Follow-up to [issue59-hybrid-laptop-gpu.md](../2026-12-26/issue59-hybrid-laptop-gpu.md). The reporter chose "High
performance" for the game in Windows: it then runs on the RTX 4080 and the crash is gone. Left over: why the Intel unit
hangs, "very jagged" text there, and black pictures from the Snipping Tool and ShareX.

## Test hardware

There is no Intel unit here, and a virtual machine cannot show one: it has a software or a passed-through card. Used
instead: the AMD unit inside the processor (`GSR_D3D11_ADAPTER=1`, shared memory as well) for the game, and WARP,
Windows' software renderer, for draws that could hang a real card.

## Found: the warm draws read constants nobody wrote

`warmMainPipelines` draws with every main shader at start-up. `cbPS`, `cbDisp` and `cbPresent` were created without
contents and first written by the first real draw, after the warm draws. Direct3D 11 leaves such contents undefined.
Zeros are harmless, which is why this went unseen. `sampleTexture` takes its anisotropy taps from there (`cb_f.z`).
One warm triangle (8x8) on WARP with that constant forced:

| `cb_f.z` | 1e3 | 1e4 | 1e5 | 1e6 |
|---|---|---|---|---|
| ms | 0.4 | 22 | 43 | 320 |

A leftover float can ask for about 2e9 taps. Windows restarts a driver after about 2 s without an answer.

Fix: `writeWarmConstants` writes all three before the warm draws (no texture, test or blend). Test `warm_draws`; it
fails with the warm draws switched off, when nothing writes the buffers.

This fits the reports of a crash before the title. It does not explain the attached log: its start-up took 248 ms, so
the warm draws had finished, and the hang came some 35 draws later.

## Found: loading text used the largest shader

With the reporter's settings (bilinear, scale auto) the frames before the title hold only 3 draws of loading text
(1038 vertices) in the general shader, plus display and window image. The reporter's photo shows that text. The general
shader has a loop over three terrain projections with indexed arrays around the anisotropy loop; only terrain with the
side projection needs it. `drawPixelShader` now gives every other draw the single-projection shader.
`GSR_SIMPLE_PIXEL_SHADER=0` restores the general one.

The suspect draws no longer run that code. Whether that was the Intel driver's problem is not known without such a unit.

## Checked

- Level capture (30 frames, 5222 draws, terrain, HUD), old and new renderer: equal frame hashes on the RTX 5080 and on
  the AMD unit. A capture of the start holds no draws, so it proves nothing for the text.
- Loading text in the game on the AMD unit, new and general shader, frames 40, 60 and 90: equal outside the fps counter.
- Direct3D debug layer over 6 level frames with bilinear: no errors. Warnings only for the noise sampler (s2) that
  plain draws leave unbound, which is allowed.
- The rebuilt game reaches Surdana on the AMD unit (bilinear) and on the RTX with the player settings.

## The jagged text

By design: Auto keeps the original 512x512 on a unit that shares the PC's memory (`autoScaleLimit`). The AMD unit shows
the same text as the reporter's photo; the RTX here gets scale 5.

## Not known

- Why the Intel unit hung in the attached log. The next step is a `[gsr-trail]` log from it with this build.
- The black pictures. The report does not say if they were taken after the driver restart or on which card. Not
  reproduced or looked into here.
