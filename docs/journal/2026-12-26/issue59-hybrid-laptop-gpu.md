# Issue 59: "the graphics card stopped working" on a laptop with two graphics units

Report: v0.1.111 and v0.1.109, Windows 11, Core i9-13900HX with an RTX 4080 Laptop GPU, NVIDIA driver 621.47. The
game ends with the lost-device notice, sometimes before the title, sometimes in play or after a settings change.

## Cause

The attached log shows that the game did not run on the RTX 4080:

    [gsr] D3D11 renderer on 'Intel(R) UHD Graphics', window 1280x960, internal scale 1 (512x512) ...
    [gsr] Direct3D 11 device removed at Present: ... removed reason 0x887a0006 DXGI_ERROR_DEVICE_HUNG

DxDiag: the Intel unit drives the panel with driver 31.0.101.4146 of February 2023. Windows recorded a row of
`LiveKernelEvent 141` (a graphics engine that did not answer in time) that evening.

`D3D11CreateDevice` without an adapter opens DXGI adapter 0, which drives the desktop. On such a laptop that is the
processor's own unit unless Windows or the NVIDIA driver is told otherwise. The WebGPU renderer already asked for the
high performance adapter; the Direct3D 11 renderer did not. The notice said "update your graphics driver" without
naming a card, so the player looked at the NVIDIA driver.

## Change

- `d3d11_adapter.h`: the hardware adapters in Windows' high performance order (`EnumAdapterByGpuPreference`). The
  renderer opens the first that works, then falls back to what it did before. `GSR_D3D11_ADAPTER` still wins.
- With more than one card the log lists them in that order, before the "renderer on" line.
- The lost-device notice names the card the game was using.

## Measured on an RTX 5080 + AMD Radeon (processor) desktop

`EnumAdapterByGpuPreference(HIGH_PERFORMANCE)` lists the RTX first. With "Power saving" chosen for the program in
Windows (Settings > Display > Graphics) it lists the Radeon first, so the player's own choice still counts.

The game with the player settings (HD textures, scale auto) starts on the RTX and plays as before. A forced loss
(`GSR_TEST_DEVICE_LOSS=200`, site `present`) shows the notice with the card's name and closes in order. New test:
`d3d11_adapter` (fails when a unit with shared memory comes before a card with its own).

## Not known

- Why the Intel unit hangs. The log ends 2.5 s after the start with 35 draws in all, so it is not load. There is no
  such unit here to test with. One lead: that log has `filter 2` (texture filter forced to bilinear), and the player's
  v0.1.109 ran until the filter was changed from auto to bilinear. The filter code has no unbounded loop, so this is a
  suspect and not a finding.
- The log did not say which driver was in use or what the card was drawing. Since this change it has the driver
  version, card ids and memory kind at the start (`[gsr] Direct3D 11 on ...`) and, after a loss, the last three frames'
  work (`[gsr-trail]`, `work_trail.h`). A report from an Intel unit then names a handful of draws.
- A laptop with only that unit, or with "Power saving" chosen, can still hang; the
  notice now names the card whose driver to update.
- This desktop has the RTX as adapter 0 anyway, so the reporter's exact order was not reproduced here.
