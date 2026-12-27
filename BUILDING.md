# Building tools and private game players

## Repository layout

This is a monorepo. Everything needed to build lives in the tree:

| Path | Contents |
| --- | --- |
| `CMakeLists.txt`, `CMakePresets.json`, `cmake/` | The single CMake root, its presets and shared modules (compiler flags, fast-release mode). |
| `ps2recomp/` | The PS2Recomp fork: recompiler (`ps2xRecomp`), runtime (`ps2xRuntime`), IOP (`ps2xIOP`), unit tests (`ps2xTest`). GPL-3.0. |
| `runtime/` | Drakan PC libraries linked into the runtime: `fmv`, `hle`, `ui`, `spu2`, `input`, `settings`, `gameui` (modern Tab screen core), `gs` (D3D11 renderer), plus the `vu1ref` reference simulator. |
| `third_party/imgui/` | Vendored Dear ImGui (MIT), used by `settings` and `ui`. |
| `configs/drakan.toml` | Validated recompilation configuration for PAL SCES_500.06. |
| `scripts/buildtool/` | Compiler build, packaging and the one-command local game build. |
| `scripts/prepare_local_runtime.py` | Generates the private, git-ignored VU1 image and placeholder icon from your ELF. |

`ps2recomp/` is a plain copy of the fork's `drakan` branch (no history import).
It was forked from upstream <https://github.com/ran-j/PS2Recomp> at commit
`eb8688b2fd191129f103a39543002c005b33409c`, which `scripts/buildtool/toolchain.lock.json`
still records for provenance. Nothing is cloned from upstream and no patches are
applied any more; edit `ps2recomp/` directly. What was left out of the copy:
`ps2xAnalyzer` (config generator, 12 MB symbol database), `ps2xStudio`, Vita and
Android ports, `proposals/`, `research/`, the fork's own docs and scripts.

## What is supported

| Deliverable | Inputs | Status |
| --- | --- | --- |
| Windows x64 compiler package | `ps2recomp/`, C++20 toolchain | Tool-only recipe and CI job; no ISO or NVIDIA files |
| Linux x64 compiler package | The same source, GCC, CMake and Ninja | Compiler-only CI job; not a Linux game binary |
| Private Windows game generation/build | Your supported ISO plus this checkout | `Build-LocalGame.ps1` prepares private ELF/VU inputs and builds |
| Linux runtime libraries / tests | GCC or Clang, CMake, Ninja, ALSA development headers | `linux-runtime-tests` preset and CI job; no game data needed |
| Linux game | Your supported ISO plus this checkout | ISO bootstrap builds and deploys the native player: the shared WebGPU renderer, input module and settings overlay (as on Windows) |
| Browser game | Your supported ISO plus this checkout | ISO bootstrap builds the local Wasm player; gameplay/audio/save/restart/load validated |

CI does not accept/upload ISOs, extracted ELFs, generated game C++, game
executables, asset rips, subtitle transcripts, saves or NVIDIA SDK/runtime files.
Compiler artifacts are tools, not playable game installers. If the account's
artifact storage quota is full, the workflow reports the failed upload without
failing the build; `upload_artifacts=false` skips uploading.

## Prerequisites

- Git, Python 3.11+ and CMake 3.21+ (found through PATH or vswhere).
- Node.js 22.18+ (or 23.6+) on PATH for a PAL game build: the play-folder step runs
  `analysis/scripts/character_motion_retarget.ts` with it, through Node's built-in type stripping and no
  flags (the installer bundles Node.js). The editor code therefore keeps to erasable TypeScript syntax
  (`erasableSyntaxOnly` in the tsconfigs): no parameter properties, enums or namespaces.
- Windows: Visual Studio 2022 (preferred), 2026 (including Insiders) or 2019, with the C++ x64 tools and a Windows
  SDK. `scripts/buildtool/vs_toolchain.py` picks the instance and its generator for `Build-LocalGame.ps1`,
  `Build-Drakan.ps1` and `build_tool.py` (2022, then 2026, then 2019; an existing build tree keeps the instance it was
  configured with, and a tree whose instance is gone gets a fresh CMake cache). It also finds a CMake that knows the
  generator (3.21+, 4.2+ for Visual Studio 2026) on PATH, under `build/native-tools` or in the instance. If none
  qualifies, the builder downloads the Windows x64 CMake wheel from PyPI, verifies the SHA-256 in
  `scripts/buildtool/kit/installer.lock.json` and unpacks it into `build/native-tools/cmake-4` without pip.
  For an offline build, put a compatible CMake on PATH before starting the builder.
  `DRAKAN_VS_INSTANCE=<installation path>` forces an instance. The
  CMake presets name Visual Studio 17 2022; with another version pass `-G "<generator>"` and
  `-DCMAKE_GENERATOR_INSTANCE=<path>` (prerelease channels: `<path>,version=<version>`) after `--preset`.
- Linux compiler only: GCC with C++20, CMake and Ninja.
- Linux runtime tests additionally need ALSA development headers (`libasound2-dev` on Ubuntu).
  Native game builds also use window/OpenGL and FFmpeg development packages. The Debian/Ubuntu
  ISO bootstrap below installs missing public packages and prepares the browser toolchain automatically.

## CMake layout

One root `CMakeLists.txt` configures everything; nothing else is a project root any more. What gets built is
selected by options (the presets in `CMakePresets.json` set them; build trees go to `build/<preset>`):

| Option | Builds | Default |
| --- | --- | --- |
| `DRAKAN_BUILD_RECOMPILER` | `ps2_recomp` (and `ps2_difftest_gen`) from `ps2recomp/ps2xRecomp` | ON |
| `DRAKAN_BUILD_RUNTIME_TESTS` | `runtime/*` libraries, their tests and the `scripts/tests` policy tests (no game data) | ON |
| `DRAKAN_BUILD_GAME` | `drakan.exe` (`ps2EntryRunner`); needs `-DPS2X_GENERATED_DIR=<recompiler output>` and the local files from `scripts/prepare_local_runtime.py` | OFF |
| `DRAKAN_BUILD_PS2X_TESTS` | `ps2recomp/ps2xTest` unit tests (downloads raylib and FFmpeg) | OFF |

Each runtime library is an `add_subdirectory()`-able component exposing `drakan::<lib>` (`hle`, `fmv`, `ui`,
`spu2`, `input`, `gs`, `settings`, `gameui`, `vu1ref`; `drakan::imgui` for `third_party/imgui`). `ps2xRuntime` links them by
target. `runtime/<lib>` (and `scripts/tests`) still configure standalone with
`cmake -S runtime/<lib> -B build/<lib>`. Project-wide flags (MSVC `/W4 /permissive- /utf-8 /Zc:__cplusplus`,
clang/gcc `-Wall -Wextra`) live in `cmake/CompilerOptions.cmake` as the `drakan::options` target, applied to our own
targets only (not to FetchContent dependencies or generated game code); warnings are never errors, except in a few
tests that already had `/WX`. `-DDRAKAN_COMPILER_WARNINGS=OFF` (player builds) compiles those targets without warnings. Executables land in `build/<preset>/bin/<config>`.

| Preset | Use |
| --- | --- |
| `windows-msvc` | VS 2022 x64: recompiler + runtime libraries and tests |
| `windows-clang-cl` | the same with the `ClangCL` toolset (needs the VS "C++ Clang tools" component) |
| `runtime-tests` | libraries, tests and policies only; no network fetches, no game data (what CI runs) |
| `runtime-tests-asan` / `linux-runtime-tests-asan` | the same tests built with AddressSanitizer (Linux adds LeakSanitizer and UBSan); see "Sanitizer builds" below |
| `recompiler` / `linux-recompiler` | `ps2_recomp` only (what `build_tool.py` configures) |
| `ps2x-tests` | `windows-msvc` plus `ps2xTest` |
| `runtime-check` | compiles every `drakan.exe` runtime source (`ps2_runtime` plus the runner, `drakan_overrides.cpp` included) with the `game` settings but no recompiler output, no disc files and no link; only the VU files that include the local `ps2_vu1_image.inc` are skipped. Downloads raylib and FFmpeg. CI job `runtime-source-check` and the Release gate run it; `scripts/tests/test_runtime_compile_set.py` keeps its file set equal to the game's |
| `game` | `drakan.exe`; used by `Build-LocalGame.ps1` and `scripts/harness/build_game.ps1` |
| `linux-runtime-tests` | portable libraries (including SPU2/ALSA), settings UI and policy/host-service tests; no game data |
| `linux-game` | native runtime/generated game build with the software GS; selected by the ISO builder |

```powershell
cmake --preset runtime-tests
cmake --build --preset runtime-tests --parallel 8
ctest --preset runtime-tests          # skips: hle_test, fmv_vdb, live, ray_water (need disc/movies/captures/DXR)
```

On Linux, the library/test path is:

```sh
cmake --preset linux-runtime-tests
cmake --build --preset linux-runtime-tests --parallel 2
ctest --preset linux-runtime-tests
```

### Sanitizer builds

The `*-asan` presets turn silent C++ memory bugs (buffer overruns, use-after-free, double free, and on Linux leaks and
undefined behaviour such as signed overflow) into a test failure with a stack trace. They are slower (about 2x) and
are for developers and CI only; player builds never use them. The option behind them is `DRAKAN_SANITIZE`
(`cmake/Sanitizers.cmake`).

```powershell
cmake --preset runtime-tests-asan
cmake --build --preset runtime-tests-asan --parallel 8
ctest --preset runtime-tests-asan -E "^synthetic$"
```

```sh
cmake --preset linux-runtime-tests-asan
cmake --build --preset linux-runtime-tests-asan --parallel 2
ctest --preset linux-runtime-tests-asan
```

On Windows the build needs the Visual Studio "C++ AddressSanitizer" component; the configure step copies
`clang_rt.asan_dynamic-x86_64.dll` beside the test binaries. MSVC has no leak or UB sanitizer, so the Linux job is the
one that reports leaks.

The SPU2 output tests use synthetic samples, silent wall-clock rendering and ALSA's `null` PCM;
they need neither a disc nor speakers. Windows continues to use WASAPI. The existing
`Build-LocalGame.ps1` ISO-to-game/deployment pipeline selects Windows, Linux or browser output.
Use the ISO bootstrap below for private playable builds; CMake presets alone do not extract or
generate game data. See [portability](docs/reference/portability.md) for validation and limits.

## Build the compiler only

```powershell
python scripts/buildtool/build_tool.py --work-dir build/buildtool --jobs 2
python scripts/buildtool/package_tool.py --work-dir build/buildtool --output-directory build/tool-package
```

The builder configures the root project with the `recompiler` preset (only
`DRAKAN_BUILD_RECOMPILER`), builds target `ps2_recomp` and checks its no-argument usage/exit behaviour. The third-party
dependencies (ELFIO, toml11, fmt, libdwarf, Rabbitizer) are fetched at the full
commits pinned in `toolchain.lock.json` into `WORKDIR/deps` and supplied through
FETCHCONTENT_SOURCE_DIR overrides; no moving branch is fetched. Compressed DWARF
support is disabled and Windows uses the static CRT. Packages contain the
compiler, the GPL text, the recipe and a corresponding-source archive with
`rebuild_sources.py` (extract, then run it with CMake to rebuild offline).

## Setup .exe / builder kit for someone with their own ISO

```powershell
python scripts/buildtool/package_builder_kit.py --installer  # -> build/builder-kit/DrakanPC-Setup-<commit>.exe (+ .json)
python scripts/buildtool/package_builder_kit.py              # -> build/builder-kit/DrakanPC-Builder-<commit>.zip
```

Both select player build files from the committed tree at `HEAD`. Pass `--revision` to package another commit.
The allowlist in `package_builder_kit.py` covers the build scripts, sources, runtime assets, and licence notices.
Each selected repository file passes `repository_guard.reason`. The kit root gets `Build-Drakan.cmd`,
`README.txt`, and `KIT-VERSION.txt`.

Both kits carry `ps2_recomp.exe` built from that snapshot. `Build-LocalGame.ps1` uses the pinned raylib sources
and the required FFmpeg headers, import libraries, and DLLs under `deps/`. The Windows build can run without Git
when these files are bundled. `-DependencyDirectory` also accepts the original FFmpeg archive for existing local
builds. The zip uses the player's own PowerShell 7, Python 3.11+ and Node.js 22.18+. On its first
interactive run `Build-Drakan.ps1` asks where the game goes (`-DistDirectory`, default `dist\DrakanPC` next to the
builder, remembered in `build/build-options.json`); the build files stay in `build/` next to the builder unless
`-WorkDir` is given.

**Releases.** Pushing a `v*` tag (or running the *Release* workflow with a tag) builds both packages on a Windows
runner (`.github/workflows/release.yml`) and publishes `DrakanPC-Setup.exe`, `DrakanPC-Builder.zip` and
`SHA256SUMS.txt` as a GitHub Release with the notes in `scripts/buildtool/kit/RELEASE-NOTES.md`.

The setup (for non-technical players) additionally bundles everything that would otherwise be a prerequisite, pinned
by SHA-256/commit in `scripts/buildtool/kit/installer.lock.json`: portable PowerShell 7 (`tools/pwsh`), the Python
embeddable package (`tools/python`) and the Node.js runtime and licence (`tools/node`).
Packaging needs Git, network access and Inno Setup 6 (`winget install JRSoftware.InnoSetup`).
The installer script is `scripts/buildtool/kit/DrakanPC-Setup.iss`. Downloads are
cached in `build/builder-kit/work/cache`. The setup installs per user (default `%LOCALAPPDATA%\DrakanPC`, no admin),
asks for the ISO and a play folder (default `dist\DrakanPC` in the install folder; `/PLAYDIR=` on the command line,
remembered for reinstalls), creates Start menu/desktop shortcuts to its `drakan.exe` and a "Rebuild Drakan" entry,
and on its last page starts `Build-Drakan.cmd -IsoPath <iso> -DistDirectory <play folder>` (plus `-LaunchWhenDone`
when "Start the game when the build has finished" is ticked).

`Build-Drakan.cmd` runs `scripts/buildtool/Build-Drakan.ps1` with the bundled PowerShell (else `pwsh` on PATH). It
checks Python (bundled, else 3.11+ on PATH), Git (only when the kit lacks the bundled sources) and disk space, and when
no supported Visual Studio instance has the C++ x64 tools it installs the VCTools workload with `--passive` (one UAC
prompt): through the Visual Studio Installer already on the PC when VS 2022 Build Tools exist, else with
`winget install Microsoft.VisualStudio.2022.BuildTools --override ...`; without winget it stops and links the Build
Tools page. It never downloads and starts an installer itself, because that pattern makes antivirus heuristics flag
the kit (issue #14). That instance is then forced through `CMAKE_GENERATOR_INSTANCE`. It sizes `-CompilerProcesses` (2 GB budget each; measured 1.3 GB on the
largest generated files and 1.9 GB on a VU1 AOT slice, whose blocks compile in chunks of 8 pairs) and `-Jobs` (2 only
with room for both sets plus 6 GB) from the installed memory. `-VuBlocks Whole` (installer option "Compile the VU1
microcode as whole blocks", `/VUBLOCKS=whole`; remembered in `build/build-options.json`) passes `Build-LocalGame.ps1
-VuChunk 0` (CMake `PS2X_VU1_AOT_CHUNK=0`, and `PS2X_VU1_AOT_SERIAL=ON`: whole-block slices take up to ~17 GB each in
cl) and keeps a 17 GB reservation for a slice in the `-Jobs` choice. The builder asks for the ISO when omitted (file dialog; remembered in
`build/iso-path.txt`) and calls `Build-LocalGame.ps1` with `WorkDir` `build/game` (`-Incremental` once prepared).
The build passes the selected Python executable to CMake for disc profile generation, so the bundled interpreter
does not need to be on `PATH`. A failed compile is retried once incrementally with `-Jobs 1` and half the compiler
processes. `-DistDirectory` (play folder) is remembered in `build/build-options.json` with the CPU choices.
Before a rebuild it reads
`build/game/build-state.json` (the step `Build-LocalGame.ps1` last started and how the run ended) and checks each
step's outputs on disk (`Get-BuildReview` in `Build-Progress.ps1`: the boot ELF and `config.toml`, generated sources
plus `recompile.stamp`, the VU1 image, `CMakeCache.txt`, and the object of every source of `ps2EntryRunner` and its
project references against its source). The console shows where it can resume. Press Enter to continue or `S` to
start fresh (`-Fresh` on the command line). Incomplete ISO files trigger a fresh build. Before compilation, the
console shows the play folder, compiler workload and HD texture source. During the six build steps, the activity
indicator keeps moving while a tool runs. The builder counts completed compiler output on disk, so progress can
advance while the compiler is quiet. Each completed stage shows its duration. The live line shows elapsed time and
displays the longest-running tracked filename as soon as the compiler reports it. Set `NO_COLOR=1` to turn off colors or use `-Plain`
for motion-free updates. Redirected output gets an initial status and periodic plain-text updates. The full tool log
goes to `build/game-output.log` by default, and a short excerpt appears on failure. On an unconfigured build folder,
the builder passes `-NoWarnings` (CMake `DRAKAN_COMPILER_WARNINGS=OFF`, `/W0` instead of `/W4`; not
applied to a configured tree because the flag change would recompile everything). The console is logged to
`build-log.txt`. The result is `dist/DrakanPC` in the install folder, with the `scripts/launchers` `Play*.cmd` files.
The 106 PC Settings help pictures (`scripts/buildtool/kit/art/settings`, about 100 MB, listed in `settings.sha256` which the repository guard reads) are
copied into `previews/settings` the same way, so `setting_shots.py` is not needed for a normal build.
**Short of memory:** the compile step watches the free memory (`scripts/buildtool/powershell/Build-Memory.ps1`, Windows). When less than
about 8 % is free (768 MB to 2 GB) it pauses the newest compilers and always keeps one running; they continue when twice that is free. A
compile that still runs out of memory is continued with fewer compilers, then with the VU1 slices in smaller chunks (8, 4, 2 pairs). One
compiler that is alone, above 1.5 GB and without memory for 30 seconds is stopped for that too. Finished files are kept, except that a new
chunk size compiles the four slices again. The size that worked is kept in `WORKDIR/build-memory.json`; delete the file to go back to 8.
Any other compile error still stops the build at once.
**Ending the builder ends the compilers:** `Build-Drakan.ps1` and `Build-LocalGame.ps1` put their PowerShell in a Windows job object with kill-on-close
(`scripts/buildtool/powershell/Build-Job.ps1`), so closing the window, Ctrl+C or ending PowerShell also ends cmake, MSBuild, `cl.exe`, the picture runs and
MSBuild's reusable nodes (with PowerShell 7 from the Microsoft Store or winget too, whose child processes Windows starts outside the job); `-LaunchWhenDone` releases the job first so the started game survives.
The 13 multiplayer map pictures ship with the builder (`scripts/buildtool/kit/art/maps`, SHA-pinned in the repository guard) and are copied
into the play folder first, never over one the player has, so that step normally starts no game at all. For any map without a
picture (and for settings pictures, which the guided build does not make) the last step starts the built game once (one short run per multiplayer map and per settings picture that does
not exist yet, `scripts/harness/map_previews.py`, `setting_shots.py`); the windows close by themselves and the console says
so. Later builds skip the pictures already made.
`Build-Drakan.cmd -CheckOnly` stops after the checks and installs nothing. The built game is derived from the disc and
is not for sharing; only the setup/kit is.

The Windows build console supports English, German, French, Italian and Spanish. Setup passes its selected language
to the first build. The ZIP builder follows your Windows display language, with English as the fallback. Use
`Build-Drakan.cmd -Language de` to choose explicitly (codes `en`, `de`, `fr`, `it`, `es`) or `-Language auto` to
return to the Windows default. The builder remembers this choice for rebuilds. The game's language is set separately.
Tool diagnostics and the project's custom Setup pages may still appear in English.

### Game options page

The setup's "Game options" page asks whether to start with the modernised menus (`drakan.ini title_menu = modern`, else
`native` = the original PS2 menus), the Order of the Flame bow combat (`drakan_input.ini bow_aim = ootf`, else `native`) and
dual wielding (`drakan.ini dual_wield = 1`, experimental). It passes `-MenuStyle`, `-BowCombat` and `-DualWield` to
`Build-Drakan.ps1`, which runs `scripts/buildtool/apply_defaults.py` on the play folder after the build (only the keys given; comments
and line endings are kept). They are starting values only: the in-game PC settings (F1) and the ini files change them later, and
a plain "Rebuild Drakan" does not pass them, so it never overwrites the player's choices. `/MENUS=original`, `/BOW=ootf` and
`/DUAL=1` pre-set the boxes on the command line.

### Optional extras: Order of the Flame and HD textures

Both are made on the player's PC from files the player owns (`scripts/buildtool/extras.py`, standard library only, so it
runs under the kit's embeddable Python; nothing is uploaded or committed). The setup has an "Order of the Flame" page
(`/OOTF=<path>`), separate pages for NVIDIA DLSS (upscaling and frame generation), AMD FSR and HD texture generation (`/HD=1`), and one for the other options
(browser build, low priority, start when done, VU1 blocks). The builder asks about Order of the Flame on its first
interactive run and remembers the answer and the HD generation choice in `build/build-options.json`.

* **Reuse HD textures** (default, `-HdTextures auto`). The builder looks in `local/textures` in the builder folder,
  the selected play folder's `textures`, then `dist/DrakanPC/textures`. Pass `-TextureDirectory <folder>` to choose an
  existing pack explicitly. A fresh install uses the original textures when no pack is available. The repo and
  release packages exclude these disc-derived textures. The legacy `-HdTextures off` also skips generation.

* **Drakan: Order of the Flame** (`-OotfSource`): an install folder (`Dragon.rrc` beside a world folder, found one level
  down too), a copy of the disc (`SETUP/DATA1.CAB`), a disc image (`.mdx` / `.iso`, or a `.cue` with its `.bin` tracks; the raw 2352-byte data track is
  cooked to 2048-byte sectors on the fly) or a `.zip` holding one of those. The source is **checked before anything long
  starts**: the wizard page refuses a choice that cannot work (missing, wrong type, a folder without `Dragon.rrc` or
  `SETUP/DATA1.CAB`), and once the builder files are installed the setup runs `extras.py check-source --deep` (reads the
  disc's cabinet and looks for `Dragon.rrc`); a choice that fails is dropped with the reason shown and the game is still
  built. `Build-Drakan.ps1` does the same check and only leaves Order of the Flame out of that run. Images and cabinets are unpacked into `build/ootf/cab_disc` (`analysis/scripts/ootf_cab.py`); an install is
  read in place. The Drakan 2 level template comes from the ISO already chosen (`analysis/scripts/ootf_ps2_data.py`, into
  `build/ootf/ps2/data`). `editor/scripts/ootf-convert.ts --campaign 1` writes `build/ootf/mods/ootf-levels.zip` (23
  levels, with `--hd` also the lossless texture sources) plus a `mods.ini`; this runs **before** the game build, which
  installs the folder through `Build-LocalGame.ps1 -ModDirectory` and pictures its maps. The converter needs only Node
  and the pinned `fflate`. Setup and the ZIP kit carry its archive. `extras.py` verifies it, unpacks it into `editor/node_modules` and writes one
  re-exporting stub per editor workspace package. The campaign's cover picture (`scripts/buildtool/kit/art/ootf-cover.png`, tracked, SHA-pinned in the repository guard) is passed as
  `--cover`, so the pack ships `previews/campaign-ootf.png` and `background-ootf.png`. A rebuild converts again only when the source, the ISO, the cover, the converter
  code (`KIT-VERSION.txt` or the Git revision) or the need for HD sources changed (`build/ootf/convert-state.json`). A
  failed conversion is reported and the game build goes on without it.
* **Order of the Flame scene subtitles.** Setup and the editor include English and German captions. The converter
  selects the track that matches the Order of the Flame install. Enable **Show Subtitles** in the game.
  To transcribe your own recordings, select **Generate subtitles from my recordings** in setup, or pass
  `-OotfSubtitles generate` to the guided builder. The first run downloads about 145 MiB for whisper.cpp and its
  multilingual model. The recordings stay on your computer. Rebuilds reuse the generated file in `build/ootf/subtitles`.
  Select **Use matching bundled subtitles or my transcript** or pass `-OotfSubtitles bundled` to switch back.
  In that mode both the guided builder and the editor prefer a supplied `ootf-subtitles.json` in the chosen install folder.
  For a disc folder put it at the folder root. For an image or archive put it beside the file with
  `.subtitles.json` appended to its complete name, e.g. `Drakan.iso.subtitles.json`. Adding, editing or removing
  the file rebuilds the guided builder's pack. You can review and correct a cached transcript and supply it here.
  To transcribe the recordings yourself with faster-whisper, run
  `python analysis/scripts/ootf_subtitles.py --ootf "<install>" --out "<install>/ootf-subtitles.json" --work build/ootf-subtitles/speech --review build/ootf-subtitles/review.txt`.
  For an image, use the extracted install at `build/ootf/cab_disc` with the output path beside the image.
  The CLI also accepts `ootf-convert.ts ... --subtitles "<transcript>;<corrected file>"` (a later file's lines replace an
  earlier one's, so a corrected file from you or a pack author wins; the tool also keeps the lines of an existing `--out`
  file and only transcribes clips it does not hold). The tool needs `pip install faster-whisper numpy` (a venv is enough)
  and one speech model in the Hugging Face cache (`~/.cache/huggingface/hub`). It never downloads silently: when the model
  is missing it prints the name, source, licence and size and stops until it is run with `--allow-download`.

  | Model (`--model`) | Source | Licence | Size on disk |
  | --- | --- | --- | --- |
  | `small.en` (default, English installs) | `https://huggingface.co/Systran/faster-whisper-small.en`, a CTranslate2 conversion of OpenAI Whisper small.en | MIT | 464 MiB |
  | `base.en` (faster, less accurate) | `https://huggingface.co/Systran/faster-whisper-base.en` | MIT | 141 MiB |
  | `small` (other languages, with `--language german` ...) | `https://huggingface.co/Systran/faster-whisper-small` | MIT | about 464 MiB |

  Keep the transcript private alongside your game source. See
  `docs/reference/modding.md` ("Subtitles of a pack's voice clips").
* **HD textures** (`-HdTextures on`): after the game build `analysis/scripts/hd_pack.py` decodes every disc texture and
  every texture of the converted pack, then Real-ESRGAN (`realesrgan-ncnn-vulkan`, any Vulkan GPU) upscales them 4x into
  `<play folder>/textures`; two passes (disc, then the pack), both resumable. For the pack it upscales the lossless sources
  the conversion wrote with `--hd` (the PC pixels before the converter quantised or resized them; the 64 px ground tiles go
  through the upscaler twice to reach the disc ground's density), and redoes once the images an older build made from the
  8 bpp or resized picture. numpy, Pillow (cp312 wheels for the pinned
  Python) and Real-ESRGAN v0.2.5.0 are fetched on demand, pinned by SHA-256 in
  `scripts/buildtool/kit/installer.lock.json` (`hd`), and refused when a hash differs. A TLS failure in Python falls back
  to `curl.exe` / PowerShell; the hash is still checked. A Python that already has numpy and Pillow is used as it is.
  The upscale ends with a refit of every image to its source (colour drift, lost grain, soft alpha planes; CPU only,
  once per image, `hd_pack.py refit`), and `analysis/scripts/material_maps.py` then writes the material maps (normal,
  occlusion / roughness / metallic, height) of every upscaled texture into `<play folder>/textures/materials`, keyed by
  the same hash as the images (step `hd-materials`: about 6 to 12 min for both together, no graphics card needed,
  about 0.25 GB per pack). The game's `material_detail` setting reads them (`docs/reference/hd-textures.md` 11 and 12).
* **Time estimates.** `extras.py estimate` prints a per-step table, the total and the disk space before anything long
  starts; the setup text carries the same figures (a test keeps them equal). Reference figures, measured on an RTX
  5080: conversion 168 s, index 15 s + 18 s, upscale 616 s for 2,962 disc textures and 162 s for about 1,400 new
  Order of the Flame textures. Other cards are scaled by class (RTX 50 / 40 x1, RTX 30 / 20 and RX 7000 / 6000 x2, GTX 16 /
  10 x4, integrated graphics x10; no Vulkan card: not recommended). Steps this PC has timed before
  (`build/extras-timings.json`) use their own last duration instead. Estimates, not promises.

## Point the tool at your ISO

Both PAL **SCES_500.06** and [USA **SCUS_971.28** (English only)](docs/guides/install.md#usa-disc-support) are supported
(`scripts/buildtool/regions.json`, [disc regions](docs/reference/regions.md)): the extractor picks the region
from `SYSTEM.CNF`, the USA recompiler config is `configs/drakan-usa.toml`, CMake gets
`DRAKAN_GAME_REGION=usa`, and `Build-LocalGame.ps1` deploys a USA build to `dist/DrakanPC-usa`.
Both ELFs have entry `0x100008`. The extractor checks
SYSTEM.CNF, ISO directory bounds, the ELF headers and the exact ELF SHA-256. It
reads a normal 2048-byte-sector ISO9660 image (not BIN/CUE) and extracts only the
boot ELF.

```powershell
./scripts/buildtool/Build-LocalGame.ps1 -IsoPath 'D:/MyDiscs/Drakan.iso'
```

Output defaults to `build/local-game` (pass `-WorkDir` to change it; it must not
exist yet). The script:

1. extracts and verifies the ELF and writes `config.toml` from `configs/drakan.toml`;
2. builds `ps2_recomp` from the root project (unless `-Compiler` is given) and
   regenerates the game C++ into `WORKDIR/generated`;
3. runs `scripts/prepare_local_runtime.py`, which reconstructs the VU1 image
   (`ps2recomp/ps2xRuntime/src/lib/vu/aot/ps2_vu1_image.inc`) from your ELF. That path is in
   `.gitignore` and rejected by `scripts/repository_guard.py`; an existing file is never overwritten.
   The application icon (`ps2recomp/ps2xRuntime/src/res/drakan.ico`) is tracked; the script only
   writes a placeholder if it is missing;
4. configures the root project with the `game` preset (in-repo `runtime/*` libraries) and builds
   `ps2EntryRunner` into `WORKDIR/bin/drakan.exe`, then stages `drakan.ini`
   (absolute ISO/ELF paths) and `drakan_input.ini`. Existing configs are preserved.

Optional parameters: `-Jobs`, `-Compiler`, `-ToolWorkDir`, `-ConfigTemplate`,
`-RuntimeSource` (must be `ps2recomp/`, the default), `-GenerateOnly` (stop after game C++),
`-PrepareOnly` (stop after ELF preparation), `-SourceOnly` (stop before native
compilation). The game is never launched and nothing is uploaded.

<!-- media:diagram-build-pipeline -->

### Renderer

Windows builds use Direct3D 11 by default and can build without downloading the WebGPU SDK. To add the shared WebGPU
renderer, configure CMake with `-DDRAKAN_NATIVE_WEBGPU=ON` to fetch the latest wgpu-native release, or set
`-DDRAKAN_WGPU_ROOT=<extracted SDK>` to build offline. The `DRAKAN_WGPU_ROOT` environment variable also sets that path
when configuring a new build folder. Linux builds enable native WebGPU by default. The browser uses its own WebGPU
implementation. Native WebGPU uses Vulkan with a D3D12 fallback on Windows and a GL fallback on Linux.
`DRAKAN_GPU_BACKEND=vulkan|dx12|gl` overrides that choice.

With WebGPU enabled, the Windows build stages `wgpu_native.dll` beside `drakan.exe`. It also stages `dxcompiler.dll`
and `dxil.dll` from the newest Windows SDK (or `-DDRAKAN_DXC_RUNTIME_DIR=`):
D3D12 then compiles WGSL with DXC. Without them wgpu falls back to FXC, which hangs on the ray tracing shader, so
WebGPU ray tracing reports itself unavailable on D3D12 (Vulkan is unaffected).
The Direct3D 11 renderer supports DLSS, neural rendering and hardware (DXR) ray tracing:
choose it under PC Settings > Display > Renderer (applied after a restart), with `renderer = d3d11` under `[video]` in
`drakan.ini`, or with `PS2X_GS=d3d11`. `renderer = webgpu` uses WebGPU when built in, and `renderer = sw` selects the
software GS.
`renderer = vulkan` (PC Settings > Display > Renderer > Vulkan, `PS2X_GS=vulkan`) is the WebGPU renderer held to Vulkan,
on Windows and Linux: no Direct3D 12 or OpenGL adapter is considered, and when Vulkan cannot start the log says
`[gsr-webgpu] Vulkan is not available (...)` and the automatic choice runs instead. The `[gpu] device: <adapter> via
Vulkan, ..., driver <text>` line reports what the adapter itself answered. No Vulkan SDK is needed to build: wgpu-native
loads the system's Vulkan loader at run time. The ctest entries `synthetic_webgpu_vulkan`, `ray_trace_vulkan` and
`rhi_vulkan` run the renderer suites on Vulkan and skip (77) on a machine without it. `gpu_no_backend` checks that a named API
without a driver fails cleanly (the fallback depends on it), and `partial_upload_webgpu` runs the readback-avoidance
checks on the WebGPU backend. `device_loss_webgpu` / `device_loss_vulkan` destroy the device mid-run and expect a renderer
that reports the loss and ignores further work; `renderer_session` covers the rule for the start after such a session.
`gsr_replay_webgpu <capture.bin> [--gpu-api vulkan]` replays a GS capture on the WebGPU backend as `gsr_replay` does on
Direct3D 11 (`--hashes` for picture comparisons between the two).
Play folders keep their `drakan.ini`, so one written by an older build still says `renderer = d3d11` until it is
changed. On WebGPU the DLSS setting turns on a portable temporal AA (every mode at full internal resolution), and modern
water and ray-traced shadows are traced in WebGPU compute (slower than DXR: shadows and water reflections at the native
resolution). See [docs/proposals/webgpu-renderer.md](docs/proposals/webgpu-renderer.md).

### Fast rebuilds after a fix

A full build takes over an hour, almost all of it compiling the generated game C++. After the
first build, rebuild the same `WorkDir` with `-Incremental`:

```powershell
./scripts/buildtool/Build-LocalGame.ps1 -IsoPath 'D:/MyDiscs/Drakan.iso' -WorkDir build/local-game -Incremental -Jobs 8
```

This skips ISO extraction and reruns the recompiler only when its inputs changed
(`ps2recomp/ps2xRecomp/**`, `configs/drakan.toml`, `analysis/functions.csv`,
`analysis/jumptables.csv`, `scripts/buildtool/toolchain.lock.json`; the hash is kept in
`WORKDIR/recompile.stamp`). The recompiler rewrites only translation units whose text changed, so
a runtime fix (`runtime/*`, `ps2recomp/ps2xRuntime`) recompiles a few files and relinks
`drakan.exe`. A change that alters the generated C++ is slower again, but only the affected
batches recompile. `-Regenerate` forces the recompile step. Build directories configured before the
single CMake root (2026-10-22) are refused; do one full build into a fresh `WorkDir` first.

The Windows builder ZIP uses fixed archive timestamps. When you extract an update over an existing
builder folder, the builder refreshes timestamps for changed C++ inputs and restores the timestamps
of matching files. The first run with this fix can recompile more files because it has no previous
source fingerprints. If v0.1.51 already fails with LNK2019 for `deepLoggingEnabled` and
`pollXInputGamepad`, rename `build/game/runtime-build` and rerun the builder. Keep the rest of
`build/game` to reuse the disc extraction and generated C++.

### Optional Windows build CPU affinity

`Build-Drakan.ps1 -Cores 6 -CpuAffinity 0xFFF` restricts build processes to the
logical processors selected by the hex mask (bits 0 through 11 in this example) and
sizes the build for those processors: `-Cores` (and the automatic choice, half the
usable processors, at most 4 compiler processes) never exceeds the mask's count. The installer has the same optional mask
field and accepts `/AFFINITY=0xFFF`. The guided builder remembers the mask in
`build/build-options.json`; `-CpuAffinity default` clears it. An empty installer
field clears a previous choice.

The direct builder accepts `Build-LocalGame.ps1 -IsoPath <iso> -Incremental
-WorkDir build/final-game -Jobs 2 -CompilerProcesses 3 -CpuAffinity 0xFFF`.
Its mask is optional on every invocation; without an explicit `-CompilerProcesses`
the default is half the mask's processors (at most 4). It
must be nonzero, at most 64 bits, and a subset of the caller's permitted affinity.
The mask addresses logical processors in the current Windows processor group;
it does not select physical cores or processors across groups. MSBuild node reuse
is disabled while the mask is active, and the caller's affinity and node-reuse
setting are restored on success or failure. New build descendants inherit the mask.
Linux and WSL/browser builds retain their defaults and reject this Windows option.

From an x64 MSVC developer shell with Ninja on `PATH`, pass `-WindowsNinja` to
`Build-LocalGame.ps1` to use Ninja for the Windows player build. It uses the
Windows SDK and compiler from the shell and keeps its CMake files in
`WORKDIR/runtime-build-ninja`. `-Compiler` and `-DependencyDirectory` can point to
the translator and runtime dependencies from an installed builder kit for an
offline build.

### The `dist/DrakanPC` play folder

`Build-LocalGame.ps1` is the only supported way to produce `dist/DrakanPC`. Never launch or test a bare
`WORKDIR/bin` as "the game": it has default settings and none of the HD textures. Every successful
build cleans `dist/DrakanPC` (or `-DistDirectory <path>`) and refills it from `WORKDIR/bin`, so stale
executables, DLLs, logs and notes do not pile up. When DLSS is built, `nvngx_dlss.dll` from your downloaded DLSS SDK (or `local/nvidia/dlss/`) is copied into the play folder; it is never part of the source tree. The script also stages the `scripts/launchers/Play*.cmd` launchers that are not there yet and prints the deployed `drakan.exe` SHA-256. Kept across the clean (never overwritten from `bin/`):
`mc0`/`mc1` and the campaign cards `mc0_*`/`mc1_*` (saves), `save-backups`, `save-migrations`, `textures`, `subtitles`, `nr`, `ngx_data`, `shadercache` (compiled shaders, looked up by their source), `menu-pictures.bin` (the pictures your menus used), `*.ini`, `Play*.cmd` and `PLAY.txt`.

Pass `-OotfSaveMigrations <local catalog folder>` when provisioning verified legacy Order of the Flame saves.
The builder checks the catalog against the installed **Order of the Flame** pack build and verifies each payload's
SHA-256 before publishing it to `save-migrations/ootf`. Keep these catalogs and their save files outside source
control. Subsequent builds keep the installed catalog automatically.

The game keeps its memory cards in the play folder, next to `drakan.exe`, whatever the working directory or the
place of the boot ELF (`drakan_card_root.h`). Windows builds up to v0.1.11 kept them next to the ELF named in
`drakan.ini`, which the builder puts in WorkDir, so they saved into `WORKDIR/mc0` (`build/game/mc0` for an
installer build; a developer tree whose `drakan.ini` names `iso/SCES_500.06` saved into `iso/mc0`). Every Windows
deployment therefore runs `scripts/buildtool/migrate_saves.py --play <play folder> --work <WorkDir>`: saves found
next to that ELF are copied (never moved) into the play folder, a save both places have keeps its other version
under `save-backups/<time>/`, and the old folder gets the note `saves-copied-to-play-folder.txt` with one line per
play folder it was settled for (several play folders may name one ELF; each gets the saves). `Build-Drakan.ps1` runs
the same step with `--before-delete` before it deletes a build folder (start over, another disc region) and stops
if it fails; the uninstaller does the same before it removes `build/` and asks (a silent uninstall answers No) when
it fails while card folders are there. On its first start the game itself copies the save folders the play folder
lacks, until the builder's note names that play folder. See `docs/journal/2026-11-10/issue6-save-location.md` and
`docs/journal/2026-11-12/issue6-save-location-check.md`.
Pass `-NoDist` to leave `dist/` untouched.

`textures/` is not committed; regenerate it from your ISO with `analysis/scripts/hd_pack.py extract`
then `upscale` (see `docs/reference/hd-textures.md`, "Regenerate"). The file names (texture hashes)
and the decode are deterministic; the Real-ESRGAN pixels depend on the GPU and driver, so a regenerated
pack matches the old one by name but not necessarily bit for bit.

Windows, Linux and browser deployment reuse an optional local HD pack. The builder checks `local/textures`, followed
by the selected play folder's `textures` and then `dist/DrakanPC/textures`. An explicit
`-TextureDirectory <folder>` overrides that source (`--texture-dir` for
`Build-Drakan.sh`). Only hash-named PNG/DDS images and alias/exclusion metadata
are staged for native play; existing player files are preserved. The browser
launcher can stream the existing shared folder directly without copying the pack. It sends
an index and streams requested images on a texture worker instead of preloading
the pack. No external browser save or graphics toolbar is required.

The software replacement path is under real-disc validation; it is not yet
feature/performance parity with the Windows GPU renderer. Ray tracing and
vendor-specific enhancements still need compatible Linux/browser backends.

### Optional local NVIDIA build

The ordinary build needs no NVIDIA SDK. Two things are optional and independent:

* **Hardware ray tracing** (DXR water reflections, ray-traced shadows) is built whenever `dxc` (the DirectX Shader
  Compiler from the Windows 10/11 SDK) is found; CMake prints `gsr: DXR ray tracing ON/OFF`. `-DGSR_DXR=OFF` disables it.
  Without `dxc` the settings menu shows these toggles as "not available in this build".
* **DLSS Super Resolution.** `Build-LocalGame.ps1` turns it on by itself when the SDK is at `tools/dlss/dlss_sdk`
  (gitignored; `include/nvsdk_ngx.h`, `lib/Windows_x86_64/x64/nvsdk_ngx_d.lib`). Use `-DlssSdkDirectory 'D:/SDKs/DLSS'`
  for another location or `-NoNvidia` to build without it. The script prints the choice (`NVIDIA options: DLSS=...`)
  so an `-Incremental` run cannot silently drop it.
  The SDK is never vendored. `-AcceptNvidiaDlssLicense` accepts the NVIDIA RTX SDKs License and downloads the
  pinned SDK files from NVIDIA (`scripts/buildtool/fetch_dlss_sdk.py`, see `third_party/nvidia/dlss/README.md`); the
  guided `Build-Drakan.ps1` asks on PCs with an NVIDIA GPU, and the installer has an opt-in box. DLSS starts
  disabled in a fresh clone without the SDK.

* **DLSS Frame Generation** (GeForce RTX 40 and newer). Works the same way with NVIDIA's Streamline SDK in
  `tools/dlss/streamline`: `-AcceptNvidiaStreamlineLicense` accepts the
  [NVIDIA RTX SDKs License](https://github.com/NVIDIA/DLSS/blob/v310.9.16/LICENSE.txt) and the
  [Reflex SDK licence](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/external/reflex-sdk-vk/reflex.license.txt)
  and downloads the pinned release (`scripts/buildtool/fetch_streamline_sdk.py`, about 280 MB, once per version).
  `-StreamlineSdkDirectory` names another location, `-NoNvidia` leaves it out. The signed DLLs and their licences are
  copied into the play folder. The guided `Build-Drakan.ps1` asks once on PCs with such a card
  (`-EnableDlssFrameGeneration` / `-EnableDlssFrameGeneration:$false` answers it), the installer has a box for it, and
  asks before an update from the title screen. There a failed download does not stop the build.

* **AMD FSR upscaling** (any Direct3D 12 GPU). Works the same way: `-AcceptAmdFsrLicense` accepts
  [AMD's licence](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/license.md)
  and downloads the pinned SDK files from AMD (`scripts/buildtool/fetch_fsr_sdk.py`) into `tools/fsr/ffx_sdk`, which later
  builds pick up by themselves. `-FsrSdkDirectory` names another location, `-NoFsr` builds without it. The three signed
  AMD DLLs are copied into the play folder next to AMD's notice. The guided `Build-Drakan.ps1` asks on PCs without an NVIDIA
  GPU (`-EnableFsr` / `-EnableFsr:$false` answers it).

### Tests

```powershell
python scripts/repository_guard.py
python scripts/test_repository_guard.py
python -m unittest discover -s scripts/tests -p "test_*.py"
cmake --preset runtime-tests && cmake --build --preset runtime-tests && ctest --preset runtime-tests
```

The runtime library tests and the C++ policy tests of `scripts/tests` are one `ctest` run. The upstream-style
suite in `ps2recomp/ps2xTest` is built with `DRAKAN_BUILD_PS2X_TESTS` (preset `ps2x-tests`).

## Limits

- Runtime dependencies are not fully locked: raylib/ImGui use upstream tags and
  FFmpeg uses a prebuilt release zip (SHA-256 pinned in `ps2xRuntime/CMakeLists.txt`).
- CI validates compiler builds and unit/policy tests, not the private generated
  game build or live behaviour.
- Linux uses the shared WebGPU renderer and the Windows settings overlay / modern menus; the browser uses the
  software renderer. DLSS is Windows D3D11 only; ray tracing runs on D3D11 (DXR) or WebGPU compute. Advanced Windows graphics
  and settings overlays are platform-specific; live validation and remaining limits are recorded in
  `docs/reference/portability.md`.

## Editor desktop app (Tauri)

The level/save editor (`editor/`) also builds as a desktop app: `cd editor && npm ci && npm run desktop:dev`
(window with hot reload) or `npm run desktop:build` (release exe and NSIS installer under
`editor/packages/desktop/src-tauri/target/release/bundle/`, ignored by git). Needs a Rust toolchain (`rustup`, user
install) plus the MSVC build tools; WebView2 ships with Windows 11. The browser editor is unaffected. Details:
`editor/README.md`, "Desktop app (Tauri)".

## C/C++ formatting

Install the pinned clang-format with `python -m pip install -r requirements-dev.txt`. Run `python scripts/format_cpp.py --check`
to check the tracked sources or use `--fix` to format them. Enable the repository's Git hooks with
`git config core.hooksPath .githooks`. The pre-push hook checks the committed revisions with the same formatter as CI.
Commit any formatting fixes before retrying a rejected push.

The checked-in Claude Code and Codex hooks format C/C++ files changed during editing and shell tool calls. In
Claude Code, open the repository as a trusted project. In Codex, review and trust the hook definitions through `/hooks`
in the CLI or **Settings → Hooks** in the desktop app.

## Releases

There is one release stream: "Drakan PC vX.Y.Z" (tag `v*`). Each release holds `DrakanPC-Setup.exe`,
`DrakanPC-Builder.zip` and `SHA256SUMS.txt` (game builder, built by `.github/workflows/release.yml`) plus the editor
assets `DrakanEditor-Setup.exe`, `DrakanEditor-Portable.zip`, `DrakanSaveEditor-Setup.exe`,
`DrakanSaveEditor-Portable.zip` and `EDITOR-SHA256SUMS.txt` (built by `.github/workflows/editor-release.yml`).

- **New game release**: push a `v*` tag (or run Release with a tag). `release.yml` publishes the game files, marks the
  release Latest, then calls `editor-release.yml` for the same tag, so the release gets editor builds of the same commit.
  If the editor job fails, re-run just that job; the game files are already published.
- **In-game updates**: the release job publishes `SHA256SUMS.txt` with the Windows Setup and builder ZIP. The desktop
  updater uses the tagged GitHub release over HTTPS and checks the selected package against its SHA-256. Windows
  upgrades reuse Setup and Linux upgrades reuse the builder ZIP. Both compile the game locally from the player's ISO.
- **Release gate**: before publishing, `release.yml` unpacks the `DrakanPC-Builder` zip it just built (a `git archive` of the
  tagged commit, so no uncommitted edit can be in it) and compiles the runtime sources with the `runtime-check` preset.
  A tree that does not compile therefore never becomes a Setup. `pre-push` (`repository_guard.py`) also refuses a push
  while tracked files under `ps2recomp/`, `runtime/`, `cmake/` or the CMake roots differ from `HEAD`
  (`DRAKAN_ALLOW_DIRTY_PUSH=1` overrides), because local builds would then pass on code the commit lacks.
- **Malware scans**: `scripts/buildtool/Scan-ReleaseDefender.ps1` scans the game files (in `release.yml`) and the editor
  builds (in `editor-release.yml`) with freshly updated Windows Defender signatures before they are uploaded, and fails
  the job on any threat. After publishing, `release-scan.yml` sends every `.exe` and `.zip` of the release to VirusTotal
  (`scripts/buildtool/virustotal_scan.py`; a file VirusTotal already knows by SHA-256 is not re-uploaded) and replaces
  the "VirusTotal scan" section at the end of the release notes with each file's verdict and report link. It needs the
  `VT_API_KEY` repository secret (a free virustotal.com key) and skips with a warning without it. A detection is a
  warning annotation on the run, never a failure: machine-learning engines flag the unsigned NSIS installers at 1-2 of
  ~70 (the same apps zipped are clean), which only code signing would stop. Check the report and send the vendor a
  false-positive report. An editor-only refresh warns only about the editor files (`gate` input). Run "Release scan"
  manually to rescan a release.
- **Antivirus heuristics**: the builder kit leaves out every `.ps1` outside `scripts/buildtool/` (developer harnesses,
  profilers, test runners; `package_builder_kit.excluded`), and `scripts/tests/test_kit_antivirus_patterns.py` fails
  when a shipped script contains a downloader pattern (`Invoke-WebRequest`, `.DownloadFile(`, `-EncodedCommand`, a
  hidden-window launch and similar). The standing antivirus note for players is in `kit/RELEASE-NOTES.md`.
- **Editor changes between game releases**: a push to `main` touching `editor/**` rebuilds the apps and replaces the
  four editor assets on the newest `v*` release (`gh release upload --clobber`, fixed file names, so nothing stale
  remains). "Newest" means the most recently created published `v*` release; `site-media-*` and legacy `editor-b*` are
  ignored. Run "Editor assets" manually (optionally with a tag) to refresh by hand.
- The workflows check out submodules (`editor/packages/formats` is the `drakan-formats` repository); the editor build
  needs them, the game builder kit does not.
- **Release notes**: `release.yml` runs git-cliff (`cliff.toml`, pinned in `requirements-dev.txt`) over the commits
  since the previous `v*` tag and puts a Game, Editor and Save Editor section ("No changes in this release" when empty)
  above the standing text of `scripts/buildtool/kit/RELEASE-NOTES.md`. The sections come from the commit scope
  (`fix(game): ...`, `feat(editor,save-editor): ...`); `feat`, `fix`, `perf` and `revert` are listed, other types and
  the `repo` scope are not. `scripts/commit_policy.py` enforces the format from the commit-msg hook
  (`git config core.hooksPath .githooks`) and the "Commit policy and release notes" workflow, which also previews the
  next release's notes in its job summary. Preview locally with `git cliff --unreleased --tag vX.Y.Z`. Commits up to
  `POLICY_BASE` (before the policy) are filed by subject keywords, so review those sections by hand for v0.1.3.
- `editor-b*` pre-releases (b1 to b4) are legacy and no longer created; `site-media-*` pre-releases only host
  documentation captures (`--prerelease --latest=false`, see `docs/reference/github-pages.md`).

## Linux and browser ISO builds

The native Linux, AppImage and browser builds accept verified PAL (SCES-500.06) and USA (SCUS-971.28) ISOs.
Android also accepts both ISOs. The Linux bootstrap installs missing public
Debian/Ubuntu build dependencies, downloads checksum-pinned Python, PowerShell and Node.js when needed, and calls
`Build-LocalGame.ps1`. No ELF, VU image, BIOS or separately extracted game assets are required.
The current native target is **x86-64 Linux**; Ubuntu 22.04 or newer is the local validation environment.
An initial build requires network access, several GB of disk space and substantial compilation time.
The bootstrap reuses `build/final-game` for PAL and `build/final-game-usa` for USA on subsequent runs.
Omit the ISO argument to use interactive setup, or pass the ISO and `--non-interactive` for unattended builds.

```sh
bash scripts/buildtool/Build-Drakan.sh "/path/to/Drakan.iso"
./dist/DrakanPC-linux/Play-Drakan.sh

bash scripts/buildtool/Build-Drakan.sh "/path/to/Drakan.iso" --appimage
./build/final-game/DrakanPC-x86_64.AppImage "/path/to/Drakan.iso"

bash scripts/buildtool/Build-Drakan.sh "/path/to/Drakan.iso" --web
./dist/DrakanPC-web/Play-Browser.sh
```

The commands above show the PAL paths. USA deploys to `dist/DrakanPC-usa-linux` and packages
`build/final-game-usa/DrakanPC-usa-x86_64.AppImage`. AppImage saves, settings and mods live under
`$XDG_DATA_HOME/drakanpc/appimage` for PAL and `$XDG_DATA_HOME/drakanpc/appimage-usa` for USA.
The default for `$XDG_DATA_HOME` is `~/.local/share`. The AppImage uses your matching external ISO and the native Linux
build's host libraries. The command produces the image directly from the build output.
If FUSE is unavailable, place `--appimage-extract-and-run` before the ISO argument when
launching the image.

Use `-TargetPlatform android` with
`Build-LocalGame.ps1` to produce a private ARM64 (default) or x86-64 (`-AndroidAbi x86_64`) APK with your PAL or USA ISO bundled inside.
See the [Android guide](docs/guides/android.md) for the SDK and installation steps.

Windows can build the browser player through an installed WSL Ubuntu distribution:

```powershell
pwsh scripts/buildtool/Build-LocalGame.ps1 -IsoPath "D:/MyDiscs/Drakan.iso" -TargetPlatform web -WorkDir build/final-game
./dist/DrakanPC-web/Play-Browser.cmd
```

`runtime-build-linux` / `bin-linux` and `runtime-build-web` / `bin-web` are siblings of the existing
Windows output inside WorkDir. Build one target at a time because extraction/generation inputs are shared. Deployment goes through the canonical builder and keeps the Windows
play folder separate. Native Windows and Linux cards are stored in the deployed player's `mc0` / `mc1` folders.
`DRAKAN_MEMCARD_DIR` can redirect cards for tests.

The browser launcher runs a Python standard-library server on `http://127.0.0.1:8715/`. It supplies
COOP/COEP isolation headers and bounded reads from the selected ISO; the browser never uploads the
ISO or loads the full disc into memory. Keep the server running during play. Use this launcher instead
of opening `index.html` directly. WSL builds also stage a Windows launcher and the corresponding
Windows ISO path. `serve_web.py --iso <path>` selects a moved ISO; `--port` is optional, but changing
the port changes the browser origin and therefore its saved-game storage.

**Browser player page.** The project site's `browser.html` page (published by `.github/workflows/pages.yml`,
alongside the [user guides](docs/guides/browser.md)) is an alternative to the launcher: choose your `dist/DrakanPC-web` folder, your ISO and
optionally an HD texture folder, then Play. The page holds no game code; its service worker (`sw.js`) serves `play/`
straight from the chosen files with the isolation headers and bounded disc reads, so nothing is uploaded. It needs a
desktop Chromium browser (File System Access API). Saves made there belong to the site's origin, separate from the
launcher's `127.0.0.1:8715`.

Browser cards and `drakan.ini` use IndexedDB. In-game saves persist automatically when their files
close; periodic recovery and shutdown flushes share the same serialized queue. Keep the same browser
profile and origin when returning to your saves. Clearing site
data removes them. Browser execution requires WebGPU (desktop Chrome or Edge), native Wasm exceptions, Wasm SIMD, shared memory, workers, AudioWorklet
and a desktop keyboard/controller. A minimal **Play** gesture starts browser audio, then disappears.
During play the browser shows only the game, with its own title, pause, load and save menus.

Linux uses the shared WebGPU GS renderer (Vulkan, GL fallback) and the same input module, F1 overlay and modern menus
as Windows; play folders built before this keep `renderer = sw` in their `drakan.ini` until it is removed. The browser
runs the same renderer (the browser's WebGPU), input module, F1 overlay and modern menus. Its basic controls
are WASD movement, Shift walk, mouse look (F10; the browser also captures a click in gameplay), left click/Z attack,
right click/C magic, Space jump, F confirm/crouch, E use, Q quick inventory, R next target, middle click target lock,
Enter/Escape pause or back, Tab inventory and arrow keys for menus. Controllers retain the original DualShock layout.
Windows also offers the Direct3D 11 renderer with the optional NVIDIA features.

For implementation status and validation limits, see `docs/reference/portability.md`.

## Licenses and publishing gates

PS2Recomp is GPL-3.0 (`ps2recomp/LICENSE`, `licenses/PS2Recomp-GPL-3.0.md`);
the in-repo fork and distributed compiler need the applicable notices and
corresponding source. NVIDIA SDKs/runtime DLLs are optional proprietary
components and excluded. FFmpeg, SDL/raylib and ImGui need their own notices
before any runtime package is shared. See [THIRD_PARTY.md](THIRD_PARTY.md).
No right to redistribute game-derived outputs is implied by building them.
`python scripts/repository_guard.py` (also the pre-push hook) rejects tracked game
data, binaries over 2 MiB and the private VU/icon files.
