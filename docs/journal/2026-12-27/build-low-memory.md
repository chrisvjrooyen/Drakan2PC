# A build that is short of memory slows down instead of ending

A first full build on a 16 GB laptop (Core i7-8750H, Visual Studio 2019, about 5 GB free at the start) was ended from
outside for low memory while it compiled `ps2_vu1_aot_1.cpp`. The builder had no answer of its own to low memory: it
sized itself from the installed memory once, and only `Build-Drakan.ps1` tried a failed compile again.

## Measured

`ps2_vu1_aot_1.cpp`, chunks of 8 pairs, cl 14.29: 2.4 GB peak (private bytes). The 1.9 GB in
[vu1-compile-cost.md](../2026-11-06/vu1-compile-cost.md) are working set with cl 14.44.

## Change

`Build-Memory.ps1`, used by the compile step of `Build-LocalGame.ps1` (see BUILDING.md, "Short of memory"): pause
compilers, then fewer compilers, then smaller VU1 chunks. With `cl /MP` one cl only waits for the others; it does not
count as the compiler that keeps running, else every worker could be paused at once.

## Found: no job object with the packaged PowerShell

`test_build_job` failed here: compilers kept running after the builder ended. PowerShell 7 from the Microsoft Store is a
packaged app (winget installs this one too), and Windows starts its children outside the job that `Enter-BuildJob`
makes. `Build-Job.ps1` now puts them into the job itself, at most 0.2 s after they start. Their own children follow by
inheritance.

## Not known

- Another program can still end the build from outside when the whole PC is out of memory. The watcher makes that less
  likely; it cannot prevent it.
- The watcher has been tested with stand-in processes and made-up memory figures, not yet in a real shortage.
- The rest of the same build then ran with it (3 compilers, slices one by one): largest cl 2.8 GB, all compilers together
  3.8 GB, never less than 4.6 GB free. The watcher had nothing to do, so this shows only that it leaves a normal build alone.

## Correction: the build stopped at once on PCs with 25 GB of memory or more (issue 60)

v0.1.115 failed at step 5 with "Value was either too large or too small for an Int32". The limit was worked out with
`[Math]::Max(768MB, <double>)`: `768MB` is an Int32, so PowerShell chose the Int32 overload, and 8 % of 25 GB no longer
fits. The laptop above has 16 GB, and the tests made their own watcher with made-up limits, so neither showed it. The
limit is now 64-bit throughout (`Get-BuildMemoryLimit`), tested from 0 to 2048 GB, and one test starts the real watcher.
