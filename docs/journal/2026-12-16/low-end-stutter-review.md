# Stutter reports on a Ryzen 5 2600 and GTX 1660 Ti

Players report frequent stutters and drops to very low frame rates. One report names a Ryzen 5 2600, a GeForce GTX
1660 Ti and an install on a hard disk. The attached video shows release v0.1.11, 829 commits before v0.1.89. This
review checks the shipped defaults and measures the default settings with cold and warm caches. No code change came
out of it.

## Defaults a player gets

- A new `drakan.ini` has DLSS off, DLSS 5 neural rendering off, modern water, ray reflections, ray shadows, ray
  global illumination and ambient occlusion off (`drakan_config.cpp`, `settings/Types.h`). The installer's
  `apply_defaults.py` sets only menus, bow, dual wield, issue reporting and update checks. Ray tracing and DLSS are
  therefore not on unless a player turns them on.
- `renderer = webgpu` is the default, but Windows builds do not compile native WebGPU (`DRAKAN_NATIVE_WEBGPU` is off
  on Windows). The log says `renderer 'webgpu' needs WebGPU: using Direct3D 11`, so Windows players run Direct3D 11.
- `vsync = 1`, `frame_limit = auto`, `tick_snap = 1`, `world_rate = uncapped`: the world runs at the display
  refresh. On a 60 Hz display that is 60 world frames a second. On a 144 Hz display it is up to 144, which costs
  about 2.4 times the CPU per second.
- `lod_distance = 4.0`: characters keep the detailed model four times further out than the original.

## Method

The Windows Release build was run from `dist/DrakanPC` with a fresh ini (`DRAKAN_INI` pointing at a new file),
`perf_walk_surdana.txt` (three legs of running and turning in Surdana, two teleports), sound on, a 1280x960 window,
and `DRAKAN_CPU_AFFINITY=0xFFF` (12 logical processors, the thread count of a Ryzen 5 2600) on a Ryzen 7 9800X3D
with an RTX 5080. `scripts/perf/hitch_survey.py` counts frames over two and four times the median. Cold runs used
`scripts/perf/evict_file_cache.py` on the ISO and/or `textures/`, and `GSR_SHADER_CACHE_DIR` pointed at an empty
folder for a cold shader cache. Run folders: `build/harness/lowend-*`, `build/harness/iso-*`.

## Results

| Run | Over 2x median | Over 4x median | p99 ms |
| --- | ---: | ---: | ---: |
| warm 1 | 2 | 0 | 24.3 |
| warm 2 | 0 | 0 | 18.4 |
| cold shader cache and files | 172 | 0 | 33.4 |
| cold ISO and textures | 232 | 0 | 35.0 |
| cold textures only | 3 | 0 | 16.9 |
| cold ISO, run A | 0 | 0 | 18.3 |
| cold ISO, run B | 259 | 0 | 33.5 |

- Every long frame was about 33 ms: one missed refresh under vsync. No run had a frame over 4x the median in free
  gameplay. Nothing here reproduces the near-one-second freezes of the report on this machine.
- The two cold-ISO runs, identical in setup, gave 0 and 259 long frames. In the bad run the world rate fell to 50 to
  57 fps for stretches while the EE, GS and VU1 threads used no more CPU than in the clean run and the guest vblank
  stayed at 60. The frames waited on something (GPU, present or another load on this shared machine), not on
  computation or disc reads. The cause was not established.
- A cold shader cache costs about 3.8 s at renderer start-up here: 19 FXC compiles, 16.5 s of CPU time across
  threads, before the guest starts. Nothing was compiled during gameplay. A six-core Zen+ CPU will take longer, once.
- Peak thread load in the walk at 60 fps was about EE 20 to 30 %, GS worker 30 to 45 %, VU1 worker 30 to 45 % of a
  core. A Ryzen 5 2600 has roughly half the single-thread speed of the test CPU, so the GS and VU1 workers would sit
  at 60 to 90 % of a core in this level and over 100 % in heavier levels (see the 1E arena figures in
  `docs/reference/perf.md`). Under vsync such a frame becomes a 33 ms frame, which reads as stutter.

## Tried and not kept

Background prefetch of each disc file the game opens (`IsoSource::prefetch`, files up to 64 MiB read once on a
second handle, `DRAKAN_ISO_PREFETCH=0` to disable). It read 53 files per session, the largest 49 MB in 25 ms on
NVMe. Cold-ISO A/B in alternating pairs: off 0 and 259 long frames, on 57 and 13. The noise is larger than any
effect, and no hard disk was available to test the case it targets. The patch is kept locally under
`build/perf-lowend/iso-prefetch.patch`.

## Open

- A measurement on a real six-core Zen+ or Zen 2 CPU and a GTX 16-series card, ideally with the game on a hard
  disk, using `--env DRAKAN_FRAME_AUDIT=2` and `show_fps = 2`. The report's freezes need such a log to be attributed.
- Whether GTX 16-series drivers report DXR tier 1.1 (driver fallback). If they do, ray effects are selectable on
  cards that cannot run them at playable rates.
- Whether `world_rate` should default to 60 so that high-refresh displays do not multiply the CPU load.
