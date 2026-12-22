# CPU thread costs with every upscaler setting (2026-12-22)

Goal: lower the frame time that the CPU threads allow, whatever the upscaler. Frame generation multiplies the base frame
rate, so it gains from the same work.

## Setup

Owner's `drakan.ini` (modern water, ray reflections and shadows, HD textures, `vertex_processing = cpu`, DLSS off). The
only attached screen is 1920x1080 at 60 Hz. Every number names its size:

* **1080p**: the ini unchanged, scale auto = 3, target 1536x1536, presented at 1920x1080.
* **4K world, 1080p present**: `scale = 5`, target 2560x2560, presented at 1920x1080, upscaler off. The world costs what
  it costs on a 4K screen, the present does not.
* **4K**: the game window made 3840x2160 (`build/wt/window4k.py`), target 2560x2560. The only valid 4K case with DLSS.

RTX 5080, Ryzen 7 9800X3D. View held still at the level start unless said otherwise. The switches were flipped every six
seconds inside one run and neighbouring windows paired; the ranges are over the windows. Runs marked "loaded" had three to
eleven compiler processes of other sessions beside them, which slows the CPU threads far more than the GPU.

**The machine was not quiet, and most runs do not record how busy it was.** Until 04:35 on 23 December only compilers were
counted, before and after a run. At 04:34 all 16 logical processors were 92 to 100 % busy; `node`, `tsc`, `esbuild` and
headless Chrome of other sessions were among the largest users, and that count does not see them. Wartok Canyons shows
the effect: 77 fps for the 4K world at 01:32, 59 fps at 1080p at 03:20, with every thread about a third slower. So
compare old and new inside one run only, never absolute numbers of two runs. Later runs record the cores used by other processes in every window ("foreign cores").

## Who limits each scene

Before the changes, 1080p, upscaler off, loaded machine, one run each, detailed profiler on (`GSR_PROFILE=2`, which adds
to the GS worker), CPU ms per world frame:

| scene | fps | game thread | VU1 worker | GS worker |
| --- | --- | --- | --- | --- |
| Surdana | 108 | 6.3 | 7.9 | 7.8 |
| Wartok Canyons | 41 | 18.3 | 18.1 | 20.2 |
| Ruined Village | 69 | 11.6 | 10.1 | 11.1 |
| Mines | 71 | 12.9 | 6.8 | 8.7 |

These are CPU times. The VU1 worker's contain spinning while it waits for work (about a third of its samples in Wartok
Canyons), so a high number there does not prove that it is the limit. What the profiles say:

* **Wartok Canyons**: before the changes the GS worker, game thread and VU1 worker were all close to the frame time.
  Of the game thread's samples 19.5 % sit in the display commit and 6.8 % in the wait for the VU1 worker. The level draw
  (`0x158148`) is 36 % with everything below it, spread over some twenty routines, none above 9 %. Kicking DMA chains
  is 10.7 %, the scheduler's checkpoints with the I/O processor 5.7 %, the scene model capture 3.5 %.
* **Surdana**: after the changes VU1 worker about 6.0 ms, game thread 4.9 ms, GS worker 3.8 ms of a 6.4 ms frame. The
  VU1 worker and the waits for it limit it, not the GS worker.
* **Mines**: the game thread has by far the largest CPU time.
* **Ruined Village**: game thread and GS worker were about equal before the changes.

The shares come from one profile each on a loaded machine: good for the order, not for exact numbers.

## What was changed

### 1. GS worker: stream cuts (`GSR_STREAM_CUTS`, on)

A stack profile put about half of the GS worker's own samples outside Direct3D: decoding vertices one register at a time,
walking the finished vertex list three more times, and taking two locks per GIF packet (20,600 packets a frame in Wartok
Canyons).

* **Packed strips** (`packed_strips.h`). The level and model programs send triangle strips as groups of ST, RGBAQ, FOG,
  XYZ2. A run of such groups is now converted straight into the batch in one pass with SSE2 and a scalar twin, instead
  of four register writes, a queue shift and a triangle test per vertex. Runs of another primitive, flat shading, UV
  coordinates or a full batch take the register path. The registers, the vertex queue and the counters end as that path
  leaves them.
* **Bounds** of a draw, its smallest fog and its smallest alpha come from one vector pass. The HUD classification and the
  ray surface eligibility use them instead of walking the vertices again.
* **Palettes** (`clut_load.h`): the common palette layouts are read through a prepared offset table.
* **Runs of GIF records**: up to 64 consecutive packets are executed under one lock of the bridge and one of the
  renderer. The window thread still gets its turn after the current packet.
* **Record queue** (`runtime/byte_log.h`): appending a packet is a bounds test and a copy, not three vector inserts.
* **Claimed rows**: an image upload next to a small scratch target brought the whole target up to date and copied the
  uploaded blocks to the GPU, also in page rows that no draw had written. Only the rows with undelivered draws
  are claimed now; the others follow the existing rule and are refreshed when a draw or a sample wants them.
* **Surface thread wake-ups**: the thread that rebuilds the ray scene was woken for nearly every draw. It is now woken
  for eight draws at a time; the last few are run at the drain, which could already do that.

Switches: `GSR_STREAM_CUTS=0`, `GSR_STREAM_CUTS_TOGGLE=<s>`, `GSR_STREAM_CUTS_VERIFY=1` (decodes every run and palette
both ways and compares).

**Correction to the commit text of 2ece46bd:** it says that `GSR_STREAM_CUTS=0` restores the former paths. That is true
for everything above except the record queue: `ByteLog` replaced the vectors and has no switch. A toggle inside one run
cannot show what the queue costs or saves; only a comparison of two builds can.

### 2. Game thread: bus cuts (`PS2X_BUS_CUTS`, on)

* `gatherDmaChain` (about 1,750 chains a frame there) inserted every piece into a vector and translated every address
  with the general function. It now appends to a plain block and takes main RAM addresses directly.

* A VIF job asks once, not at every command, whether it carries object scopes.

Switches: `PS2X_BUS_CUTS=0`, `PS2X_BUS_CUTS_TOGGLE=<s>`, `PS2X_BUS_CUTS_VERIFY=1` (every chain is gathered both ways).
The VIF part was committed without a switch in 57468246 and follows `PS2X_BUS_CUTS` since the commit after this branch's
first merge.

Not in the build: answering the scratchpad accesses of the game code (about 340,000 a frame in Wartok Canyons) in the
first call instead of the second. It changes a header of all generated code and was only in the private build of the
first toggle run (see Results).

### 3. Display queue without the late read-back (`PS2X_FRAME_QUEUE=1`)

With the display queue the game thread does not wait for the VU1 worker at every flip. The first version stopped it only
when the VU1 worker's queue was full, wherever in the frame that happened: in Surdana (loaded machine) the median frame
fell from 9.87 to 9.11 ms, but p99 rose from 16/26 to 51/94 ms. Now it waits at the flip until at most two frames are
unfinished. The setting stays off by default (`[video] frame_queue = 0`).

### 4. Tried and reverted: joining ground passes with ray effects on (880dd0ee, reverted in b2c13b85)

`terrain_batching` refuses every batch while modern water or a ray effect is on. 880dd0ee submitted the ray surfaces per
segment, so the passes could join. Pictures were identical, but there is no gain:

* Ruined Village in play (4K world, 1080p present, 3 pairs): 1.84 million passes joined into 350,000 draws, fps
  -0.1 % (-0.1 to +0.3), GS worker +3.5 % (-4.3 to +10.0).
* Wartok Canyons in play: fps -1.9 % (-7.6 to +3.4), but only 1,718 joined draws in the whole run. **Cause:** the core
  joined 68 % of the state changes, then `drawSegments` drew them one by one, because `terrainLayersActive()` is true
  there. The level has cliff relief and snow shading since 19 November (ab2a1dfc, 9bb2ddc0), later than the measurement
  of 14 November with 4.95 of 6.34 million draws joined.
* The recorded Canyons stream, where a third of the passes join: 3.50 (3.33 to 3.57) ms a frame without and 3.69 (3.38 to
  3.71) ms with joining; thread CPU 23.5 against 22.9 ms, ranges overlapping.

A joined pass still pays for its texture resolve and its ray surface submission. Kept as a fix of its own: lava does not
join another ground, because it has a depth bias in the constants that a joined draw shares.

## Results

All with the upscaler off, view held still, old -> new. The range is over the pairs of neighbouring 5 s windows.

**Stream cuts, Surdana** (stream switch every 6 s, bus switch every 12 s, 5 pairs each):

| size | fps, median of windows | paired fps | GS worker ms |
| --- | --- | --- | --- |
| 1080p | 152.4 -> 154.1 | +1.4 % (-5.5 to +15.5) | 6.03 -> 3.78, -37 % (-43 to -32) |
| 4K | 144.0 -> 148.3 | +1.4 % (-9.7 to +6.8) | 5.84 -> 4.31, -26 % (-38 to -19) |

The GS worker does not limit Surdana, so the frame rate stays.

**Bus cuts alone.** The rule was set before the last run: they stay if the game thread's CPU time falls in most pairs of
that run and fps does not fall.

| scene, size | pairs | game thread ms | fell in | paired fps |
| --- | --- | --- | --- | --- |
| Surdana, 1080p | 3 | -6.4 % (-7.3 to -3.9) | 3 of 3 | -0.1 % (-4.8 to +8.5) |
| Surdana, 4K | 3 | -1.7 % (-2.8 to +2.4) | 2 of 3 | +0.6 % (-3.0 to +0.7) |
| Wartok Canyons, 1080p, 03:23 | 3 | -8.0 % (-14.2 to -1.1) | 3 of 3 | +3.0 % (-0.3 to +14.3) |
| Wartok Canyons, 1080p, 05:15 (the deciding run) | 11 | -2.8 % (-18.1 to +7.0) | 8 of 11 | +1.8 % (-9.1 to +13.8) |

Other programs used 12.4 to 12.9 of the 16 logical processors during the deciding run, evenly in both ways. It is a
small gain: 8 of 11 alone could be chance (11 %), the 16 of 20 of all runs hardly (0.6 %). Kept. No frame rate gain is
claimed.

**Display queue with the bound of two frames, 1080p:**

| scene | pairs | paired fps | p99 | worst frame | game thread ms |
| --- | --- | --- | --- | --- | --- |
| Wartok Canyons | 4 | +1.9 % (-11.6 to +6.6) | -8.7 % (-10.4 to -0.8) | -4.6 % (-8.1 to -0.5) | +1.1 % (-4.6 to +24.3) |
| Surdana | 3 | +4.5 % (+0.2 to +5.2) | -2.9 % (-4.2 to +3.5) | +1.9 % (-12.4 to +5.3) | +14.2 % (+5.1 to +24.6) |

The long frames of the first version did not appear, but the two were measured in different runs with different load, so
this alone does not prove that the bound removed them. The gain is small, the game thread uses more CPU time per
frame in Surdana, and a frame can be up to two flips old when it is shown. Input delay is not measured. It stays a
test switch: not a default, and not a tip for players.

**Three builds, Surdana, 4K, four rounds in rotated order** (coordinator, `build/review/integration/oldnew-4k`): unmodified,
r1 (these changes up to 294e010f) and round 2 (with the later merges). r1 was faster than the unmodified build in all
four rounds (+1.4 to +16.8 %), GS worker -29 to -45 %. Compilers of other sessions ran beside most runs, most of them beside the
unmodified build, and the other load was not recorded, so the size of the gain is not known. No round shows a loss,
also not through the record queue, which has no switch.

**An earlier run must not be quoted per change:** `t1a-cuts-toggle.log` (Canyons +7.1 % and +14.3 %, Surdana +4.8 % and
+3.2 %) flipped both switches every six seconds about 1.2 s apart, so each figure is mostly both changes together. It
was also a private build whose bus switch contained the scratchpad short way that is not in the code.

**The `GPU` time of `GSR_GPU_PASS_TIMING` contains waiting.** Its `rayWait` runs from the ray pass's inputs to its result,
which includes the CPU thread that prepares the pass. Canyons showed 16.7 ms at 1080p on a slow run and 13.3 ms for the
4K world on a quicker one, so it does not say that the GPU limits a scene.

## Verification

In the game (integration build of 294e010f, walking), every shortcut computed both ways:

| scene | strip runs / vertices / palettes compared | differ | DMA chains compared | differ |
| --- | --- | --- | --- | --- |
| Surdana | 16.4 M / 178.5 M / 284,000 | 0 | 400,000 | 0 |
| Wartok Canyons | 6.5 M / 43.9 M / 801,000 | 0 | 700,000 | 0 |
| Mines | 13.2 M / 82.3 M / 460,000 | 0 | 300,000 | 0 |
| Ruined Village | 13.4 M / 104.2 M / 1.06 M | 0 | 700,000 | 0 |

Read-back check in Surdana: 34,400 skipped read-backs, 0 mismatches. Recorded streams of Surdana and Wartok Canyons:
the pictures with `GSR_STREAM_CUTS` 0 and 1 have the same hashes. Not covered by a switch or a verify mode: the record
queue (`ByteLog`).

Tests on the merged tree (1299facc): of the first 132 of 208, 125 passed, 7 were skipped, none failed. The run was
stopped there; the other 76 were left to the coordinator's run of the whole suite on d4dd7b5d, which contains the same
renderer changes. Not run: `net_udp_smoke_test`, which makes Windows ask for a firewall rule in a new build folder.

## `vertex_processing`, `flip_on_submit`

**No recommendation; the defaults stay as they are.**

* **`vertex_processing = gpu`** (1080p, water on, live switch): the runs of 05:19 are not usable. In Surdana the shaders
  of the GPU path were still compiling when the game quit (13.0 s for one, 34.5 s for the next, on a machine with every
  core busy), so the "gpu" windows drew on the CPU as well. In Wartok Canyons they became ready in the middle of the
  run, and the game ran at 12 to 23 fps with 16 cores in use. A new measurement must wait for the log line
  `vertex programs (strips): shaders ready` before its first window, or set `GSR_VERTEX_PROGRAM_WAIT=1`. Water off and
  the verify switches were not run.
* **One crash on exit** in that Surdana run: access violation in `ntdll.dll` (thread 59928, no usable stack, the
  minidump failed) while the shutdown was waiting for the shader compile. The compile thread is joined, so the cause is
  not known, and neither is whether the setting has anything to do with it. Seen once; every other run that reached its
  quit line shut down normally. Report:
  `build/review/perf-general/j5-crash-on-exit-report`. The harness gave exit 0 for it and the "Drakan crashed" question
  stayed on the screen, so test runs should set `DRAKAN_CRASH_PROMPT=0` and look for a `reports` folder.
* **`flip_on_submit`**: not measured.

## Spikes while walking

Not measured. A survey needs a machine that is not full, or it shows the spikes of the other programs. The script is
ready (`scripts/perf/hitch_survey.py` with the recipe `perf_walk_surdana.txt`). With the view held still, 1080p, upscaler
off, per window: Surdana p99 8 to 11 ms and worst frame 9 to 16 ms, Wartok Canyons (03:20) p99 20 to 25 ms and worst
frame 22 to 26 ms.

## What is left, largest first

From one profile per thread in Wartok Canyons on a loaded machine, before the changes. Use it for the order only.

1. **The game's own level draw** (`0x158148` and what it calls), 36 % of the game thread, no routine above 9 %. Only a
   native version of the whole loop would change that.
2. **Waits of the game thread**, 26 % of its samples: the display commit (19.5 %) and the VU1 worker (6.8 %). The display
   queue removes the second one, but brought only +1.9 % there, inside the spread.
3. **VU programs**, 47 % of the VU1 worker's samples; another third is waiting. The GPU vertex path is the way to move
   them, and it needs the measurement above first.
4. **Draws one by one**: about 2,400 a world frame at 4.6 us each on the GS worker. A third could join, but the level's
   cliff relief and snow shading are not made for joined draws.
5. **DMA kicks**, 10.7 % of the game thread including the bus cuts' part.
6. **Scheduler checkpoints with the I/O processor**, 5.7 %.
7. **Scene model capture**, 3.5 %, belongs to the DLSS work.
8. **Scratchpad accesses**, about 340,000 a frame, take two calls each. The short way exists as a patch, needs a rebuild
   of all generated code (about two hours) and was never measured on its own.

## Tools

* `scripts/perf/scene_ab_bench.py` records the cores used by everything except the game in every window (`foreign_cores`)
  and marks pairs whose windows differ by more than 2.
* `PS2X_HOSTPROF_BUSY=2`: with `PS2X_HOSTPROF_STACKS=1` only the thread whose call chains are recorded is sampled, and
  the sampler runs at the highest priority. On the loaded machine the old sampler got 277 samples of the game thread in
  14 seconds.
* `DRAKAN_RUNTIME_PROFILE=1` has four more buckets: `vu1Idle`, `vu1Full`, `vu1Sync`, `framesAhead` (who waits for whom).

## Proposed text for `docs/reference/env-flags.md`

| Variable | Values | Default | Effect |
| --- | --- | --- | --- |
| `GSR_STREAM_CUTS` | `0` = off | on | GS worker shortcuts for the GIF stream: packed strips in one pass, vector bounds, palette tables, runs of up to 64 GIF records under one lock, upload rows, surface thread wake-ups. The record queue is not covered. |
| `GSR_STREAM_CUTS_TOGGLE`, `GSR_STREAM_CUTS_VERIFY` | `<s>` seconds / `1` | off | Every second period the former way (`[stream-cuts] now old\|new`) / decode every run and palette both ways, `[stream-cuts-verify]` every 600 vertical blanks. |
| `PS2X_BUS_CUTS` | `0` = off | on | Short way for gathering DMA chains, and one object scope question per VIF job. |
| `PS2X_BUS_CUTS_TOGGLE`, `PS2X_BUS_CUTS_VERIFY` | `<s>` seconds / `1` | off | As above for the bus cuts (`[bus-cuts] now old\|new`). Give two toggles different periods, or their effects cannot be told apart. |
| `PS2X_FRAME_QUEUE_AHEAD` | number | 2 | With `PS2X_FRAME_QUEUE=1`: how many display commits may be unfinished when the game thread passes a flip. 0 = no bound by frames; only a full VU1 queue (8,192 jobs or 64 MB) stops it. |
| `PS2X_FRAME_QUEUE_TOGGLE` | `<s>` seconds | off | Switches the display queue on and off inside one run (`[readback] frame queue now on\|off`). |
| `PS2X_HOSTPROF_BUSY` | `2` | off | With `PS2X_HOSTPROF_STACKS=1`: sample only the thread whose call chains are recorded, at the highest priority. |
