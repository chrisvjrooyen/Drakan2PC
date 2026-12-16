# Handoff: dedicated server, saves and security audit (2026-12-16)

Stopped for a PC restart. Resume from here.

## Done and pushed (up to 31d62560)
- Brightness/contrast sliders, Arokh breath replication (protocol v16, then v17 security, now v18).
- Dedicated server: Windows window (DrakanServer.exe, no console flash) + DrakanServerConsole.exe, Linux build, headless.
- Match control: empty matches, live settings, password mid-match, map pictures, rotation, allowed characters,
  required mods, campaigns, server-held co-op saves (upload + launch, server_coop_save_check.py 19/19).
- Security audit commits so far: 33928eca, d1d515d1, 03a351fd, 2e1de7fd, 62f7d997, cd14f7e2, 50640e06, 17521d6a,
  538ca492 (see docs/journal/2026-12-16/server-security-audit.md).

## Unfinished
- The security audit agent was still running when we stopped. Check `git status` / `git log origin/main..HEAD` for
  uncommitted or unpushed work, then rerun: ctest in build/net-gui, dedicated_server_check.py, server_match_control_check.py,
  server_coop_save_check.py, run_tests.py, repository_guard.py.
- Still to audit (sent to the agent, maybe not done): SaveBundle.cpp checks, installLaunchSave slot deletion
  (junctions/races), takeUpload, test-only env vars DRAKAN_NET_JOIN / DRAKAN_SAVE_BUNDLE_SAMPLES in release builds,
  memory card path sanitiser (.., UNC, ADS, device names), whether guest data can reach a host address outside RDRAM or
  an unchecked indirect jump.
- Not tried in real play: lobby character filter, custom campaign switch, "Missing mod packs" message, saves after a
  level change, refused save, world owner leaving mid-transfer, co-op breath hitting a creature, brightness in a cave.
- Games upload saves to servers with server saves off (dropped silently).

## Resumed the same evening
- The audit agent's leftover work was reviewed, tested and committed: guest drive paths and `..` confined to the disc,
  host and card folders, memory card names Windows rewrites or opens as devices (findings 10 and 11 in
  server-security-audit.md), a `bundle` fuzz target, and `ps2x_tests <suite>` so a stale suite no longer hides the rest.
- Reviewed, nothing to change: `installLaunchSave` (a junction or link as the slot is refused, only plain files inside it
  are deleted, each name checked against the slot folder before writing), `takeUpload` (plain files with slot names
  only), `DRAKAN_SAVE_BUNDLE_SAMPLES` (read only by `save_bundle_test`), `DRAKAN_NET_JOIN` (the player's own environment).
- Uploads to servers without server saves are gone: protocol v19 adds `MatchConfigData::serverSaves`, stamped by the
  server; the game uploads only when it is set.
- Still not tried in real play: the list under "Unfinished" above.
