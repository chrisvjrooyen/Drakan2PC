# Dedicated server: window, full admin console, headless mode

Request: launching the server should open a window with configuration, start / stop, the player list with kick,
information and mode changes, plus a console and a headless mode; and the console must be able to do everything the
window can, with adequate documentation.

## What changed

* `runtime/net/server/ServerHost`: one admin command layer for every front end. The window's buttons post the same
  command lines the console reads, so parity is structural. 22 commands (`help`, `status`, `players`, `kick <id|name>
  [reason]`, `say`, `start`, `end`, `nextmap`, `rematch`, `lobby`, `restart`, `mode`, `level`, `levels`, `maps`, `modes`,
  `set`, `get`, `save`, `load`, `server <start|stop|restart>`, `quit`). Commands run on the server thread only; the window
  reads a snapshot and the log ring under mutexes.
* `ServerSettings`: every server.ini key with label, help, default and when a change applies (now / next match /
  restart). `save` merges into server.ini keeping its comments.
* `MatchServer::applyOptions()` (lobby only) and `MatchServer::resultsChoice()`: the two additive hooks the admin needs.
  Next match settings wait for the lobby when a match is running.
* `ServerWindow.cpp` (Windows only): Win32 + D3D11 (WARP fallback) + Dear ImGui, Gelasio fonts, the game's icon. Header
  with state, join addresses and Start / Stop; Players, Match and Settings tabs; server log with a command line.
* Front end selection: Windows double-click opens the window (the console Windows made is freed); `--console` the text
  console; `--headless` nothing, still reading piped stdin and `command-file`. Piped stdin defaults to the console, so the
  harness is unchanged. Linux has no window: console by default, the systemd unit runs `--headless`.
* `command-file`: the admin channel of a service; refused when it is a symbolic link, and on Linux when the file or its
  folder is writable by others or the file belongs to another user. No network admin port.
* `kick <id>` takes ids 1..16 only (a cast had wrapped 256 to 0).
* `drakan-server.service`: root-owned `/opt/drakan-server`, the service writes only `StateDirectory`
  `/var/lib/drakan-server`, no capabilities, `ProtectKernel*`, `RestrictAddressFamilies`, `MemoryDenyWriteExecute`,
  `UMask=0077` and the rest of the security review's list.
* README.txt: the window, the three ways to run it, every command with an example, every setting with default and when
  it applies, the service, firewall and safety notes. `net_server_host_test` fails when README.txt misses a command or a
  setting, or server.ini misses a key.

## Checks (2026-12-16)

* `build/net-gui` (VS 2019, static runtime): ctest 47 tests, 44 passed, 3 skipped (RAM dumps), 0 failed, including
  `net_server_host_test`.
* `dedicated_server_check.py --bin build/net-gui/Release --port 27720`: 9 of 9 ok (piped stdin = console mode).
* Linux (WSL Ubuntu): `package_server.py` built `DrakanServer-linux-x64.zip`; `net_server_host_test` ok on Linux;
  `--window` exits 2 with a message; a world-writable command file is refused, a private one runs and is consumed;
  `dedicated_server_check.py --wsl-server` with the Windows bots: 9 of 9 ok.
* Window: launched with `--window`, two `drakan_netbot` clients; screenshots in `build/server-gui/` (`players.png`,
  `match.png`, `settings.png`, `kick.png`). `DRAKAN_SERVER_WINDOW_SELFTEST="kick=Bravo;close=14"` opened the window's kick
  dialog, pressed Kick: Bravo got "Bravo was removed from the server: window test" and the Kicked reject; the close path
  told Alpha "The server is shutting down" and disconnected it.
* `package_server.py` on Windows: `DrakanServer-win64.zip` (725 KiB), imports only Windows system DLLs (d3d11,
  d3dcompiler_47, user32, ...).

## Not verified

* A real double-click from Explorer (the console flash and FreeConsole) and Windows Terminal as the default console host;
  the logic was exercised from a terminal and through `--window`.
* The systemd unit was not started under systemd (WSL here has no systemd session); its keys are standard.
* The window under a non-100 % DPI change while running (fonts are built for the starting monitor).

## No console flash from Explorer (same day, later)

The single console-subsystem exe closed its own console with `FreeConsole()` after start, so a double-click showed a
console window for a moment. Windows now gets two programs from `main.cpp`: `drakan_server_window` (`WIN32`, GUI
subsystem, `/ENTRY:mainCRTStartup`) shipped as `DrakanServer.exe`, and `drakan_server` (console) shipped as
`DrakanServerConsole.exe`. Checked: the PE subsystem fields read GUI and console; `DrakanServer.exe` started like a
double-click has no `conhost.exe` child; with arguments it attaches to the parent console or keeps a piped handle
(`--help` printed through a pipe, `--headless` with piped `status` / `quit` ran and stopped cleanly); the console
program passes `dedicated_server_check.py` 9/9; ctest 47/47; the Linux zip still builds. The zip holds both programs.

