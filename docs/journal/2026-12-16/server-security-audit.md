# Server security audit: the network, the dedicated server and the game's receivers (2026-12-16)

Goal (the user's words): the server must be "very secure", with no remote code execution or anything like it; network
data may only select fixed game actions. Threat model: anyone who can send UDP to the server or to a player's game (a
stranger, a spoofed source, a modified client, a hostile server operator towards players), plus files a server reads
that may come from elsewhere (mod packs, imported saves). Protocol v18.

The code was read first and checked against [the earlier review](network-security-review.md) only afterwards; nothing
that review fixed had regressed. Summary of the current rules: `docs/reference/netcode.md` "Security", including the new
"Hardening and fuzzing" part.

## Findings and fixes

| # | Severity | Where | Problem | Fix | Test |
| --- | --- | --- | --- | --- | --- |
| 1 | Medium | `hle/src/ModPack.cpp` `JsonParser::value` | A `mod.json` of nested brackets recursed once per bracket: a 64 KiB manifest overflowed the stack (crash of the server's mods folder scan, and of the game reading a downloaded pack). Reproduced: `mod_test` SEGFAULT. | Arrays and objects nest at most 32 deep, deeper fails with "nested too deep". | `mod_test` (200,000 `[`, 20,000 `{"a":`, 16 deep still parses) |
| 2 | Medium | `drakan_ghost.cpp` `applyPose` / `writeAnim` | A peer's PlayerState clip ids (32 bits with `clipHi`) went into every other game's ghost skeleton unchanged: an id outside any animation database reaches the engine's sampler (guest crash or corrupted guest state for everyone in the match). | Rynn ghosts play only Rynn's own clips (`drakan_coop_character::isRynnClip`, the generated table, high half 0x2 or the level's SYSTEM index); dragon ghosts take only the low half below 0x1000 with the local database index; anything else leaves the channel as it was. | `coop_dragon.py --name sec2` (dragon clips 0x40663 / 0x4063c still play), `arena_two_instances.py --name sec2-arena` (Rynn ghosts posed, 25 checks pass) |
| 3 | Medium | `UdpTransport.cpp` `timers` | A connected peer that sends keep-alive Acks but never acknowledges a reliable packet had the whole reliable window (up to 128 x 1.2 KB) resent every 150 ms for ever, about 1 MB/s per peer, 32 peers per address. | The link breaks once the oldest unacknowledged packet is 10 s old. | `net_security_test` cookieHandshake: 64 reliable messages, keep-alives only, peer dropped |
| 4 | Low | `UdpTransport.cpp` discovery | A QueryReply was up to 24 times its 9 byte Query: a spoofed source could use servers as (rate limited, 32/s) amplifiers. | The browser pads its Query datagram to 256 bytes; the server answers only a padded query and never with more bytes than it received. Servers of this build no longer answer the browser of an older v18 build. | `net_security_test`: a 10 byte query gets nothing, a 256 byte one an answer of at most 256 bytes |
| 5 | Low | `SaveStore::prune` | Every upload pruned the campaign to `saves-max`, oldest first: the co-op world owner (budget 3, then one per 20 s) could delete every save the admin had renamed or imported and the launch save in about 16 minutes. | Only names the server made for uploads are pruned, never the launch save (`store(..., protect)`). | `net_server_host_test` matchControl |
| 6 | Low | `ModPack.cpp` `ZipArchive::list` | A zip naming a member twice listed both but `read()` returns the first: the mods folder scan's 64 KiB size check could pass on the second, small entry and inflate the first (up to 1 GiB). | `list()` shows only the member `read()` returns. Found by `net_fuzz_test`. | `mod_test` (dup.zip) |
| 7 | Low | `drakan_coop.cpp` chest spew | The spew's gold carry went unclamped into the guest gold generator, and the client did not check the sender (only the server did). | Carry clamped to 0..65,535; a spew counts only from the co-op world owner. | `coop_dragon.py`, code review |
| 8 | Low (local) | `ServerWindow.cpp` | `DRAKAN_SERVER_WINDOW_SELFTEST` `shot=<s>@<file>` wrote a PNG to any path. Only someone who sets the server's environment can use it, so it stays (the harness needs it). | Only a file ending in `.png` is written. | build |
| 9 | Low (local) | `ServerHost::pollCommandFile` | The command file was read whole whatever its size. | Refused above 64 KiB, with one warning. | build, `net_server_host_test` |
| 10 | Low (defence in depth) | `ps2_vfs.cpp` `resolveHostPath`, `Runtime.h` `translatePs2Path` | A guest path with a drive ("C:/...") opened any host file, and `host0:` / `cdrom0:` / `mc0:` suffixes were joined without a check for `..`. Guest code only builds paths from its own strings today, but saves now arrive from servers, so a value from a save should never be able to name a host file. | A drive path opens only inside the host, disc or card folder; a device path that climbs out of its folder is refused. | `ps2x_tests io` "guest drive paths open only inside the mounted folders" |
| 11 | Low (defence in depth) | `MemoryCard.cpp` `normalizeGuestMcPathLocked` | Names Windows rewrites reached the host: trailing dots and spaces (`SAVE.` is `SAVE`, `.. ` near `..`) and device names (`NUL`, `COM1.txt`, `CONIN$`), which open a device instead of a file. | Trailing dots and spaces are dropped as Windows would; device names are skipped. | `ps2x_tests io` "mc0 host paths never leave the card" |

The systemd unit gained `SystemCallFilter=@system-service` (blocked calls fail with EPERM rather than kill),
`MemoryMax=1G` and `TasksMax=64`. `systemd-analyze verify` accepts it; it was not run under systemd here (no root in WSL).

## Verified clean

* Decoders: every read is bounds checked and latches; counts are checked before anything is allocated (Hello mods,
  allowed characters, creatures, vote candidates, Status / Vitals); SaveChunk checks `offset + size` in 64 bits against
  `total <= 4 MiB` before the slice is copied; floats finite; trailing bytes fail. 17.9 million fuzzed inputs under
  ASan/UBSan, no finding.
* Handshake: a spoofed source never becomes a peer (stateless SipHash cookie); Connect is padded to the Challenge size;
  half-open and per-address caps hold; the receive pass is capped at 512 datagrams.
* Server: only a completed handshake reaches the handlers; the sender is stamped into every relayed message; host and
  authority checks for kick, results, co-op authority events and save uploads; per-player budgets for chat, ready,
  character, votes, co-op relays, saves and log lines; save assembly bounded at 4 MiB per player and dropped on any
  irregularity. No network value reaches a console command, a file name or a format string: the save file name comes
  from the date and an alphanumeric level code, uploaded text is control-stripped before the header is written, and
  `snprintf` / ImGui calls take network text only as `%s` or `TextUnformatted`.
* Client: server text is cleaned (`MatchConfig.campaign` cannot carry control characters: the decoder refuses it),
  positions beyond the world dropped, interpolation buffers bounded, a received save is assembled only in order and
  capped at 4 MiB; the game side checks a received save fully before writing it (netcode.md).
* Game receivers (read by a second auditor, findings 2 and 7 came from there): every guest access is masked into the
  32 MB guest RAM and an indirect jump to an unknown guest address lands in `missingFunction`, so the worst a hostile
  value can do is upset the guest, not run host code. Character ids, weapon records (`holdableRecord`), spawn and
  pickup indices, level names, mode ids, campaign ids and object keys are looked up in local tables; health from the
  server and creature HP from the world owner are game state those parties own by design.
* `DRAKAN_COOP_MSGS` (a test aid that replays chosen engine message types with the peer's four words) is empty unless
  that variable is set on the player's own PC.

## Build hardening (measured)

`scripts/buildtool/check_hardening.py`, run on the binaries:

* `drakan_server.exe`, `drakan_server_window.exe` (VS 2019 14.29, this build and `package_server.py`): DYNAMICBASE,
  HIGHENTROPYVA, NXCOMPAT, Control Flow Guard (instrumented), /GS cookie, CETCOMPAT all yes. The shipped release zip of
  the day before had no CFG and no CETCOMPAT.
* `DrakanServer` (Linux, GCC 11.4 in Ubuntu 22.04): PIE, RELRO, BIND_NOW, non-executable stack, stack protector,
  FORTIFY, CET all yes; `-fstack-protector-strong -fstack-clash-protection -fcf-protection=full -pie -z relro -z now
  -z noexecstack` are now passed explicitly (Ubuntu's defaults gave most of them already).
* `drakan.exe`: DYNAMICBASE, HIGHENTROPYVA, NXCOMPAT, /GS yes; CFG and CETCOMPAT no, on purpose (netcode.md).

## Fuzzing

`net_fuzz_test` (new): decoders, a MatchServer in deathmatch, team, co-op (hostile world owner with server saves and a
launch save) and arena with pickups, a MatchClient behind a hostile server, raw UDP at a listening transport, mod pack
zips, inflate and manifests, the mods folder scan, server.ini / map / mode texts and `.dsave` files.

* Windows Release, /sdl /guard:cf: 120 s, no finding after the zip fix (finding 6 came from the first run).
* WSL, clang 14 `-fsanitize=address,undefined` (`-fno-sanitize-recover`), `setarch -R`: 600 s, seed 20261216,
  76.2 million inputs (decoders 17.9 M, server 13.4 M, client 13.4 M, udp 26.8 M, zip 3.9 M, text 0.5 M, saves 0.3 M),
  no finding. All 60 tests of the net tree also pass under the sanitizers.
* Without `setarch -R`, clang 14's ASan crashes at random on start-up under the WSL 6.18 kernel (an empty segfault in a
  different test every run); not a finding.

## Tests and checks run

* `build/net-gui` ctest: 60 of 60 (`net_fuzz_test` is new).
* `dedicated_server_check.py --bin build/net-gui/Release --port 27790`: 9 of 9. `server_match_control_check.py --port
  27794`: 20 of 20.
* Game: incremental `Build-LocalGame.ps1`, `coop_dragon.py --name sec2`, `arena_two_instances.py --map "Surdana Meadow"
  --name sec2-arena --fight 30`: all pass.
* `package_server.py` on Windows and in WSL: both refuse a binary without the mitigations; both pass.
* Findings 10 and 11, and the `bundle` fuzz target (a co-op save bundle from a hostile server through
  `hle::saves::unpack`): `ps2x_tests io` 16 of 16 (`kernel`, `iop`, `sifrpc` also all pass; the `codegen` and
  `expansion` suites already failed before and are unrelated), `net_fuzz_test --target bundle --seconds 60` 20.4
  million inputs, no finding, incremental game build, `server_coop_save_check.py --name secpaths` 19 of 19,
  `server_match_control_check.py` 20 of 20, `dedicated_server_check.py` passes, `run_tests.py` 702 OK.

## Not done

* The dragon clip bound (0x1000) is a sanity limit, not the loaded SYSTEM.ADB's record count.
* No encryption or message authentication (netcode.md "Not protected").
* The systemd syscall filter was not run under systemd.
