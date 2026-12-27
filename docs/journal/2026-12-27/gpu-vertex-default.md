# The GPU vertex path becomes the default on NVIDIA cards (2026-12-27)

`[video] vertex_processing` is now `auto`. `auto` hands triangle strips to the exact vertex shader where the maker of
the card is on the list of `gsr::vpath::provenDirect3D11Vendor` (NVIDIA only), and leaves everything else in the
microprogram. The batch families stay off, and so does the whole path while modern water, a ray effect or terrain
cliffs reads vertices on the CPU.

Laptop of [issue59-intel-laptop-test.md](issue59-intel-laptop-test.md): i7-8750H, GTX 1050 Ti, UHD 630.

## Pictures

`gsr_test_vertex_records` with `GSR_VERTEX_PROGRAM_WAIT=1`, scales 1, 3 and 8:

| Card | Colour frames | Depth pictures | Memory words | Checks |
|---|---|---|---|---|
| GTX 1050 Ti | 1,866, 0 differ (13.2 billion pixels) | 354, 0 differ | 421,527,552, 0 differ | 10,050, 0 failed |
| UHD 630 | 1,827, 0 differ | 350, 1 differs | 421,527,552, 0 differ | 10,093, 46 failed |

The Intel failures are one event: at scale 8, in a sequence of mode `records` (evaluated on the CPU, not by the shader),
the device was removed with `DXGI_ERROR_DEVICE_HUNG`. The game was being built and run on the same PC at that moment.
The run is not a pass, so Intel is not on the list. AMD was not tested. The RTX 5080 passed on 2026-11-13.

## Speed

Tundra C (`tundra-c`), no frame limit, screen kept on, cpu and gpu alternating inside each run, 3 runs, median (range):

| Card, scale | Vertices | fps | 1 % low ms | VU1 worker ms |
|---|---|---|---|---|
| GTX, 2x | cpu | 76.7 (75.2 to 81.4) | 18.9 (18.0 to 21.4) | 10.9 |
| GTX, 2x | gpu | 89.8 (82.9 to 90.3) | 16.3 (16.1 to 19.2) | 8.3 |
| Intel, 1x | cpu | 71.6 (71.4 to 76.5) | 20.8 (20.2 to 21.3) | 11.2 |
| Intel, 1x | gpu | 75.9 (75.9 to 76.1) | 20.1 (19.5 to 20.9) | 8.8 |

The GTX gained 10 to 17 % in each run. On Intel the time moves to `Present` (0.2 to 5.2 ms): the unit is the limit then.
An earlier set on the GTX, partly measured with the screen switched off: Surdana town 84.2 to 87.6 fps, Andrellian
Isles start 94.6 to 99.6 fps. `PS2X_FRAME_QUEUE=1` on top gave little and stays off.

## Existing settings files

The game writes every default into `drakan.ini`, so the old `vertex_processing = cpu` would have hidden the new default.
`drakan_config.cpp` changes it to `auto` once in a file without `[general] settings_revision`, and then writes that
entry. A `cpu` set later stays. A `cpu` chosen by hand before cannot be told from the old default and is changed too.

## First start

The shaders compile once in the background: 68 s on the GTX with an empty `shadercache`, 17 ms afterwards. The
microprogram runs until they are ready. How smooth play is during that time was not measured: in the only run with an
empty cache the screen was off.

## Traps of this measurement

* With vsync on and the display switched off by Windows, `Present` takes about 260 ms and the game runs at 7 fps.
  Keep the display on (`SetThreadExecutionState`) for unattended runs.
* A live setting change re-reads the settings file: `DRAKAN_VSYNC=0` in the environment is lost at the first `--cycle`
  step. Use an ini with vsync and the frame limit off.
