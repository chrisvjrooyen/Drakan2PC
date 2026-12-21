# Security and performance review after the server audit (2026-12-22)

Scope: what the [2026-12-16 audit](../2026-12-16/server-security-audit.md) did not cover (updaters, process launching,
editor, browser player, CI) and everything that changed in the network, server and controller code since.

## Fixed

| Severity | Where | Problem | Fix | Test |
| --- | --- | --- | --- | --- |
| High (updates never arrive) | `drakan_update_win.cpp`, `drakan_update_installer_win.cpp`, `drakan_update_linux.{cpp,py}`, `Build-Drakan.ps1` | The repository moved to `chrisvjrooyen/Drakan2PC`. GitHub answers the old name with a 301 to `github.com`; the updaters accept only the 302 of `releases/latest` and only asset hosts, so every check and download failed silently, security fixes included. Checked against the live site. | All current links use the new name. The strict redirect rules stay. | `test_drakan_update_linux.py`: every updater names the README's repository |
| Low to medium | `ArenaMaps.cpp`, `GameModes.cpp` | A selected hostile map pack of tiny sections made the server store arenas x modes strings (gigabytes) and copy the catalogue every tick. | At most 256 arenas, 256 modes, 1,024 byte descriptions, 100 errors. | `net_arena_test`, `net_modes_test` |
| Low | `ServerHost::log` | Arena names and unknown keys of a pack reached the terminal and the log file with escape sequences. | Every line goes through `cleanText`. | `net_server_host_test` |
| Low (Linux, local) | `ServerHost::cmdSave` | `save` replaced a 0600 `server.ini` (it holds the password) with a file of the umask's mode. | A new file is 0600, an existing one keeps its mode: the systemd setup needs a root owned file the service can read. | `net_server_host_test` on Linux |
| Low (defence in depth) | `drakan_crash.cpp`, `ThreadBoost.cpp`, `AudioOutputWasapi.cpp` | `dbghelp.dll` and `avrt.dll` were looked for in the play folder first. | Loaded from System32 only. XInput keeps the normal search, players use wrappers there. | build |
| Low (developers) | editor `vite` | GHSA-p4f5-76q4-ffq7, only with `vite --host`. | 8.3.8 and 7.3.8. | editor tests and build |

An installed build with the old name cannot find the new release by itself: those players need one manual download.

## Performance

Found by reading the code, not measured in play; expect a small saving per busy thread, not a visible frame rate change.

* VU1 worker: a GIF record is appended instead of zero filled and then overwritten (`GsrBridge::submitGif`).
* GS worker: `Renderer::submitGifPacket` returns SIGLBLID, which saves a second lock per packet (10,000 to 20,000 packets
  per frame in Surdana and Wartok Canyons). `native_display_commit_test` covers the record bytes and the round trip.
* EE: the empty DMA completion poll after a store outside main RAM no longer builds a vector.
* Dedicated server without a window: the window's snapshot (whole map, mode, campaign and save lists) is not built.
* Editor: the level, texture and material views stop drawing while hidden (`isShown`, `viewsize.ts`).

## Left open

* A crafted save can inflate without a limit in the save editor (it freezes, nothing more). The fix belongs in the
  `drakan-formats` repository.
* vitest 3 pulls in `tinypool` and `@vitest/mocker` with advisories that need a compromised test process or an exposed
  dev server; clearing them needs a major vitest upgrade. The Rust crates were not audited (`cargo-audit` missing).
* `PS2Memory::m_ioRegisters` is a hash map read 15 to 20 times per DMA kick; a flat array would touch about 50 places.

## Checks

* `build/net-gui` ctest 60 of 60; the server host, arena, modes and security tests also on Linux (GCC, WSL).
* `runtime-tests` 202 of 202 (`precise_sleep` and `ray_water_foam_band` failed under parallel load, passed alone).
* `run_tests.py` 705 OK, editor 1,603 passed, incremental game build, Surdana and Ravenshold at the player's settings.
* `ps2x_tests`: codegen, interrupt, memory, vu1, gs, recompiler and expansion fail, case for case as on 7d794f48. The
  `memory` suite crashes after 8 cases on both, so its later DMA tests did not run. `sceGsSyncV` and
  `sceGsSyncVCallback` fail now and then on both.

## Follow-up, same day

The items above that are now closed:

* **Crafted saves**: `drakan-formats` db565f6 stops at 16 MiB per entry and 64 MiB per save. It reads and rebuilds 75
  real saves byte for byte (largest entry 46 KB, largest total 423 KB). Five copies of one `OotF 01 - Ruined Village`
  save are refused by the index check, which this change did not touch; why is not known.
* **vitest** 4.1.12 in both repositories; `npm audit` reports nothing. npm 11.3.0 cannot make this update (it stops with
  `reading 'edgesOut'`): the lock files were made with npm 12.2.3, and `npm ci` of 11.3.0 installs them.
* **Rust crates**: checked against the OSV database, not with `cargo-audit`. `serde_json`, `url` and `cookie` are
  updated. Left: `glib` 0.18.5 (unsound iterator, Linux only, held back by Tauri's GTK 3) and the unmaintained `chrono`
  and `proc-macro-error`.
* **`ps2x_tests`**: 446 of 446 pass. The failing suites tested older behaviour (direct call macros, queued draws, empty
  sprites, results applied at issue) or did not wait for the VU1 worker, which also caused the crash in `memory`.
* **Runtime bug found by them**: a VU1 worker started again after `vu1async::shutdown()` quit once its queue was empty,
  and the next `sync()` hung. The game makes one runtime, so players could not reach it.

Still open: `PS2Memory::m_ioRegisters`, as above.

## Second follow-up, same day

* **Rust**: Tauri 2.13.1 (npm `cli` 2.13.1, `api` 2.13.0) brings `glib` 0.22.11 and drops `chrono` and
  `proc-macro-error`. The Windows shell builds and its 36 tests pass; the Linux shell was not built here.
* **Ruined Village save**: not damaged. The header puts the end of the index 3,292 bytes before the end of the file, and
  all 421 entries are valid. The rest is the end of a longer save written over: `sceMcOpen` with the create flag did not
  empty the file, as a real card does. Fixed in `MemoryCard.cpp`; the save editor (`drakan-formats`) and `savetool.py`
  ignore such bytes and drop them when they write. All 80 local saves read now.
* **I/O registers**: `m_ioRegisters` is an `IoRegisterFile` (two flat tables, `ps2_io_registers.h`). 18 lookups, about
  one DMA kick, take 21 ns instead of 86 ns in a stand-alone benchmark (MSVC 19.29, `/O2`). Not visible in fps.
