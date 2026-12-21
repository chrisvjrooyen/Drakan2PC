# Drakan: The Ancients' Gates — PC port

Static recompilation of the PS2 game (PAL, SCES-500.06) to a native Windows executable.
The player supplies their own ISO. Native Windows is the first target, but code must
stay portable to clang / WebAssembly later (see `docs/reference/portability.md`).

## Layout

See `BUILDING.md`, `scripts/README.md` and `docs/README.md` for the tree. Not obvious from it:

- `ps2recomp/` is our own fork: edit it directly.
- `third_party/` is vendored and excluded from formatters.
- `editor/` tests use synthetic fixtures only, never game data.
- `docs/reference/` and `docs/status/` are kept current; `docs/journal/` is append-only.

Never commit original game assets, executable content, verbatim disassembly or translated code (ISO, ELF, VU microcode such as
`ps2_vu1_image.inc`, generated recompiled C++, saves, captures). `scripts/repository_guard.py`
enforces this in CI and in the pre-push hook (`git config core.hooksPath .githooks`).
Generated output goes under `build/` (gitignored).

## Working rules

- One repo, one main branch. Use a short-lived branch only for risky multi-commit changes and merge it
  back promptly; don't leave parallel worktrees/branches lying around.
- Write findings into `docs/`: update the relevant `reference/` doc; put dated investigation notes in
  `docs/journal/<date>/<topic>.md`. Don't create new top-level doc files.
- Throwaway probes and outputs go in `build/` or a scratch dir, not the repo root or `scripts/`.
- Commit messages: `<type>(<scope>): <Imperative subject>`, e.g. `fix(game): Fix VIF1 readback for CHCR.DIR=0`,
  never "dev"/"wip". Scope names what the change ships in: `game`, `editor`, `save-editor` (comma-separate several)
  or `repo` (none of them). Types `feat`/`fix`/`perf`/`revert` appear in release notes (`cliff.toml`); `docs`, `test`,
  `build`, `ci`, `chore`, `refactor`, `style` do not. Enforced by `scripts/commit_policy.py` (commit-msg hook and CI).
- Commit proactively: when a task is done and verified, commit it without being asked. Stage only the
  files that task changed (other sessions may have uncommitted work in the tree); don't push unless asked.

## Build and deploy

- The one build path is `scripts/buildtool/Build-LocalGame.ps1` (see `BUILDING.md`). Use `-Incremental` on the existing
  `WorkDir` (currently `build/final-game`) after a fix; do not invent per-task build trees or `build/deploy_*.ps1` scripts.
- That script also produces the play folder `dist/DrakanPC` (cleaned and refilled each build; saves, `textures/`,
  `subtitles/`, `nr/`, `ngx_data/` and `*.ini` are kept). Launch and test from `dist/DrakanPC`, never from a bare
  `WORKDIR/bin` (default settings, no HD textures). Do not copy files into `dist/` by hand.
- The only currently permitted tracked binaries are the SHA-pinned original `drakan.ico` and the two game covers
  `scripts/buildtool/kit/art/{ootf,d2}-cover.png` and the 13 map pictures `scripts/buildtool/kit/art/maps/*.png` and the 106
  settings pictures `scripts/buildtool/kit/art/settings/` (listed in `settings.sha256`) in `scripts/repository_guard.py`; NVIDIA SDK/runtime binaries must stay under ignored `local/` or `tools/`.
  HD textures stay uncommitted and are regenerated with `analysis/scripts/hd_pack.py`.

## Conventions

- **C/C++** — `.clang-format` (LLVM base, 4 spaces, attached braces, 120 cols). Types `PascalCase`,
  functions/methods `camelCase`, constants `kName`, globals `g_name`. `#pragma once`.
  New code: keep platform APIs (Win32, D3D, WASAPI, XInput) out of public headers.
- **Python** — 3.11+, ruff (config in `pyproject.toml`).
- **Line endings** — LF everywhere except `.bat`/`.cmd` (`.gitattributes`, `.editorconfig`).
- Formatting-only commits are listed in `.git-blame-ignore-revs`
  (`git config blame.ignoreRevsFile .git-blame-ignore-revs`).

## Commands

```sh
python -m pip install -r requirements-dev.txt         # ruff
python -m ruff check && git ls-files -z '*.py' | xargs -0 python -m ruff format --check
git ls-files -z -- '*.c' '*.cpp' '*.h' ':!:third_party/**' ':!:analysis/experiments/**' ':!:docs/proposals/**' \
  | xargs -0 clang-format --dry-run --Werror
python scripts/run_tests.py                           # all Python tests
python scripts/repository_guard.py                    # tracked-file audit
python scripts/buildtool/build_tool.py --work-dir build/tool   # recompiler only (root CMake, `recompiler` preset)
pwsh scripts/buildtool/Build-LocalGame.ps1 -IsoPath "<path to iso>" -WorkDir build/local-game  # full game (~75 min)
pwsh scripts/buildtool/Build-LocalGame.ps1 -IsoPath "<path to iso>" -WorkDir build/local-game -Incremental -Jobs 8  # rebuild after a fix (seconds-minutes)
```

Runtime library + policy tests (one ctest run; data-dependent tests skip):
`cmake --preset runtime-tests && cmake --build --preset runtime-tests --parallel 8 && ctest --preset runtime-tests`
(CMake ships with VS 2022; build trees go to `build/<preset>`). A single library still configures alone:
`cmake -S runtime/<lib> -B build/<lib> -A x64`.
