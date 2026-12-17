# Dedicated server: first-time setup, disc profile dropdown, mod pack pickers, antivirus

Request: the first time DrakanServer opens (window or console) it must run a setup (game folder, ISO, map packs, ...)
without starting the server; DrakanServer.exe triggered antivirus and should be virus scanned like the other downloads;
Required disc profile should be a dropdown; Mod packs shown should be a proper, selectable dropdown.

## What changed

* `runtime/net/server/ServerSetup.{h,cpp}`: game folder scan, disc detection (SYSTEM.CNF only), the answers as `set`
  lines, and the console's question loop (`runConsoleSetup`, unit tested with string streams).
* `main.cpp`: `setup-done` (new key, shipped `no`) or `--setup` gates the start. Window: setup page, the server starts on
  Finish. Console: questions when stdin is a terminal; piped input, `--headless` and `--no-config` start as before.
* Window: setup page (5 steps, Browse buttons, live "Found" / "This is the PAL disc" lines), Settings > Run setup,
  `profile-hash` as a dropdown (any / PAL / USA / custom hash kept), `required-mods` and `mods` as tick-box dropdowns
  of the packs in the mods folder, a Shown column on the Mods tab, Browse for `iso`. Self test: `click=<s>@x,y`.
* `profile-hash` accepts `pal`, `usa`, `any`. New keys `game-folder`, `iso`, `setup-done` (setup only).
* Antivirus: the detection on this PC was `Behavior:Win32/DefenseEvasion.A!ml` (2026-12-17 10:39) on the downloaded
  release `DrakanServer.exe` while it ran: a machine-learning behaviour verdict, which a static scan cannot see. Release
  gate: `Scan-ReleaseDefender.ps1` now unpacks every zip and scans its contents (hosted runners disable archive
  scanning, so the exes inside `DrakanServer-win64.zip` were never looked at). `release-scan.yml` also sends the two
  server exes to VirusTotal on their own. Both server programs now carry VERSIONINFO (product, description, version).

## Checks

* `build/net-gui` (VS 2019): ctest 60/60 passed (4 RAM-dump tests skipped), including the new `firstTimeSetup` part of
  `net_server_host_test`; `dedicated_server_check.py` 9/9; `test_server_disc_profiles.py` ok; repository guard ok.
* Window, real game folder `dist/DrakanPC`: setup page found the ISO from drakan.ini, detected PAL, listed both mod packs;
  opened the disc and required-pack dropdowns (self-test clicks), ticked a pack, Finish: server.ini got `iso`,
  `required-mods`, `profile-hash = pal`, `setup-done = yes`, and the server started.
* Piped console with the shipped server.ini: logs "setup was never run" and starts (harness unchanged).
* Local Defender static scan of both new exes: no threats.

## Not verified

* The interactive console questions in a real terminal (covered by the stream test only).
* Whether the behaviour verdict still fires on a downloaded new build: a Mark-of-the-Web run was stopped because it waits
  on the Windows open-file warning. A `!ml` behaviour verdict on an unsigned, low-prevalence exe usually needs a false
  positive submission to Microsoft (https://www.microsoft.com/wdsi/filesubmission) or code signing.
