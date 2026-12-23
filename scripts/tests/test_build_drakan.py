"""The Windows builders run end to end up to the point a real ISO or compiler is needed. No game data, no real build.

- Every builder .ps1 parses.
- Build-Drakan.ps1's retry policy (Invoke-BuildWithRetry, Build-Policy.ps1) against a stub Build-LocalGame.ps1.
- Build-Drakan.ps1 -CheckOnly from a temporary copy of the builder scripts with a synthetic ISO.
- Build-Drakan.ps1's DLSS Frame Generation choice, in an update and in a rebuild, with a stub download and build.
- Build-LocalGame.ps1 -PrepareOnly with a synthetic ISO: all preflight runs and the ISO reader rejects the file.
"""

import json
import os
import re
import shutil
import string
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BUILDTOOL = ROOT / "scripts/buildtool"
PWSH = shutil.which("pwsh")
WINDOWS = sys.platform == "win32"


def quote(path):
    return "'" + str(path).replace("'", "''") + "'"


def pwsh(body, cwd=None, timeout=120, env=None):
    return subprocess.run(
        [
            PWSH,
            "-NoProfile",
            "-NonInteractive",
            "-Command",
            f"$ErrorActionPreference = 'Stop'; [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false); {body}",
        ],
        capture_output=True,
        encoding="utf-8",
        timeout=timeout,
        cwd=cwd,
        env=env,
    )


@unittest.skipUnless(PWSH, "PowerShell 7 (pwsh) not on PATH")
class BuilderParseTests(unittest.TestCase):
    def test_builder_scripts_parse(self):
        scripts = sorted(BUILDTOOL.glob("*.ps1"))
        self.assertIn("Build-Drakan.ps1", {path.name for path in scripts})
        listing = ", ".join(quote(path) for path in scripts)
        result = pwsh(
            f"""
            $bad = foreach ($file in @({listing})) {{
                $tokens = $null; $errors = $null
                [Management.Automation.Language.Parser]::ParseFile($file, [ref]$tokens, [ref]$errors) | Out-Null
                foreach ($e in $errors) {{ "$file`:$($e.Extent.StartLineNumber): $($e.Message)" }}
            }}
            if ($bad) {{ $bad; exit 1 }}
            """
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_retry_matches_the_compile_step_title(self):
        # Invoke-BuildWithRetry only retries 'Compiling the game*'; the step must keep that title.
        text = (BUILDTOOL / "Build-LocalGame.ps1").read_text(encoding="utf-8")
        self.assertIn('Write-BuildStep "Compiling the game', text)
        self.assertIn("Write-BuildStep 'Setting up the play folder'", text)
        drakan = (BUILDTOOL / "Build-Drakan.ps1").read_text(encoding="utf-8")
        self.assertIn("Invoke-BuildWithRetry (Join-Path $PSScriptRoot 'Build-LocalGame.ps1')", drakan)


class BuilderLanguageTests(unittest.TestCase):
    def test_each_message_has_all_five_locales_and_the_same_format_arguments(self):
        catalog = json.loads((BUILDTOOL / "build-messages.json").read_text(encoding="utf-8"))

        def fields(text):
            return sorted(field for _, field, _, _ in string.Formatter().parse(text) if field is not None)

        for key, messages in catalog.items():
            with self.subTest(key=key):
                self.assertEqual(set(messages), {"en", "de", "fr", "it", "es"})
                self.assertTrue(all(messages.values()))
                for translation in messages.values():
                    self.assertEqual(fields(translation), fields(messages["en"]))


@unittest.skipUnless(PWSH and WINDOWS, "Windows PowerShell 7 is required for play folder recovery")
class BuildRecoveryTests(unittest.TestCase):
    def run_rebuild(self, action, before_start=""):
        with tempfile.TemporaryDirectory() as temp:
            play = Path(temp) / "My Drakan play folder"
            play.mkdir()
            (play / "drakan.exe").write_text("previous game", encoding="utf-8")
            (play / "drakan.ini").write_text("settings", encoding="utf-8")
            (play / "mc0").mkdir()
            (play / "mc0" / "slot").write_text("saved game", encoding="utf-8")
            result = pwsh(
                f"""
                . {quote(BUILDTOOL / "Build-Recovery.ps1")}
                $update = Get-BuildPlayUpdate {quote(play)}
                $lock = Enter-BuildPlayLock $update.Play
                try {{
                    {before_start}
                    $guard = Start-BuildPlayUpdate $update @('*.ini', 'mc0')
                    try {{
                        [IO.File]::WriteAllText((Join-Path $update.Stage 'drakan.exe'), 'rebuilt game')
                        [IO.File]::WriteAllText((Join-Path $update.Stage 'DrakanPC-release.txt'), 'v0.2.1')
                        {action}
                    }} finally {{ $guard.Dispose() }}
                }} finally {{
                    $lock.ReleaseMutex()
                    $lock.Dispose()
                }}
                """
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual((play / "drakan.ini").read_text(encoding="utf-8"), "settings")
            self.assertEqual((play / "mc0" / "slot").read_text(encoding="utf-8"), "saved game")
            self.assertFalse((play.parent / f"{play.name}.drakan-rebuild").exists())
            return (play / "drakan.exe").read_text(encoding="utf-8")

    def test_success_publishes_the_new_game_and_keeps_player_files(self):
        self.assertEqual(self.run_rebuild("Publish-BuildPlayUpdate $update $guard"), "rebuilt game")

    def test_discarding_an_incomplete_stage_leaves_the_previous_play_folder(self):
        game = self.run_rebuild(
            """
            $guard.Dispose()
            Restore-BuildPlayUpdate $update
            """
        )
        self.assertEqual(game, "previous game")

    def test_failed_second_rename_restores_the_previous_play_folder(self):
        game = self.run_rebuild(
            """
            $newExe = Join-Path $update.Stage 'drakan.exe'
            $busy = [IO.File]::Open($newExe, 'Open', 'ReadWrite', 'None')
            try { Publish-BuildPlayUpdate $update $guard; throw 'Promotion should fail' }
            catch {
                if (-not (Test-Path -LiteralPath $update.Previous -PathType Container)) { throw }
            } finally { $busy.Dispose() }
            Restore-BuildPlayUpdate $update
            """
        )
        self.assertEqual(game, "previous game")

    def test_resume_restores_the_previous_play_folder_after_an_interrupted_rename(self):
        game = self.run_rebuild(
            """
            $guard.Dispose()
            [IO.Directory]::Move($update.Play, $update.Previous)
            Restore-BuildPlayUpdate $update
            Restore-BuildPlayUpdate $update
            """
        )
        self.assertEqual(game, "previous game")

    def test_an_empty_journal_does_not_block_the_next_update(self):
        game = self.run_rebuild(
            "Publish-BuildPlayUpdate $update $guard",
            "[void][IO.Directory]::CreateDirectory($update.Journal); Restore-BuildPlayUpdate $update",
        )
        self.assertEqual(game, "rebuilt game")


STUB = r"""
param([string]$IsoPath, [string]$WorkDir, [int]$Jobs, [int]$CompilerProcesses, [switch]$Incremental)
$calls = Join-Path $PSScriptRoot 'calls.jsonl'
@{ jobs = $Jobs; processes = $CompilerProcesses; incremental = [bool]$Incremental } | ConvertTo-Json -Compress |
    Add-Content -LiteralPath $calls
$plan = @(Get-Content -LiteralPath (Join-Path $PSScriptRoot 'plan.txt'))
$n = @(Get-Content -LiteralPath $calls).Count
$step = $plan[[Math]::Min($n, $plan.Count) - 1]
if ($step -eq 'ok') { return }
if ($step -ne 'none') { $global:DrakanBuildStep = $step }
throw "stub failure in $step"
"""


@unittest.skipUnless(PWSH, "PowerShell 7 (pwsh) not on PATH")
class BuildHardwareTests(unittest.TestCase):
    def run_policy(self, body):
        result = pwsh(f". {quote(BUILDTOOL / 'powershell/Build-Policy.ps1')}; {body}")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_windows_cim_values_are_kept_when_available(self):
        self.run_policy(
            """
            function Get-CimInstance($ClassName, $ErrorAction) {
                if ($ErrorAction -ne 'Stop') { throw 'Expected a terminating error policy' }
                if ($ClassName -eq 'Win32_ComputerSystem') {
                    [pscustomobject]@{ TotalPhysicalMemory = 16GB + 200MB }
                } elseif ($ClassName -eq 'Win32_VideoController') {
                    [pscustomobject]@{ Name = 'Sample GPU'; PNPDeviceID = 'PCI/VEN_10DE' }
                } else { throw "Unexpected CIM class: $ClassName" }
            }
            if ((Get-BuildMemoryGb) -ne 16) { throw 'CIM memory was not respected' }
            if ((Get-BuildVideoControllers).Name -ne 'Sample GPU') { throw 'Missing CIM video controller' }
            """
        )

    def test_frame_generation_is_offered_on_geforce_rtx_40_and_newer(self):
        self.run_policy(
            """
            function Get-CimInstance($ClassName, $ErrorAction) {
                foreach ($name in $script:cards) { [pscustomobject]@{ Name = $name } }
            }
            $cases = [ordered]@{
                'NVIDIA GeForce RTX 5080' = $true; 'NVIDIA GeForce RTX 4050 Laptop GPU' = $true
                'NVIDIA GeForce RTX 4070 Ti SUPER' = $true; 'NVIDIA GeForce RTX 3090' = $false
                'NVIDIA GeForce RTX 2060' = $false; 'NVIDIA GeForce GTX 1660 Ti' = $false
                'NVIDIA Quadro RTX 4000' = $false; 'AMD Radeon RX 9070 XT' = $false
            }
            foreach ($case in $cases.GetEnumerator()) {
                $script:cards = @('AMD Radeon(TM) Graphics', $case.Key)
                if ((Test-BuildFrameGenerationCard) -ne $case.Value) { throw "Wrong answer for $($case.Key)" }
            }
            $script:cards = @()
            if (Test-BuildFrameGenerationCard) { throw 'Offered without a card' }
            """
        )

    def test_cim_initialization_failure_does_not_stop_build_planning(self):
        self.run_policy(
            """
            function Get-CimInstance($ClassName, $ErrorAction) {
                throw [TypeInitializationException]::new(
                    'Microsoft.Management.Infrastructure.Native.ApplicationMethods',
                    [Exception]::new('Synthetic CIM initialization failure'))
            }
            $memoryGb = Get-BuildMemoryGb
            if ($memoryGb -lt 0) { throw 'Negative fallback memory' }
            if (@(Get-BuildVideoControllers).Count) { throw 'Unexpected auto-detected video controller' }
            $plan = Get-BuildParallelism -Cores 0 -LogicalCores 8 -MemoryGb $memoryGb
            if ($plan.Jobs -lt 1 -or $plan.CompilerProcesses -lt 1) { throw 'No usable compiler plan' }
            """
        )


@unittest.skipUnless(PWSH, "PowerShell 7 (pwsh) not on PATH")
class RetryPolicyTests(unittest.TestCase):
    def run_policy(self, plan, prepared=True):
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            (temp / "Build-LocalGame.ps1").write_text(STUB, encoding="utf-8")
            (temp / "plan.txt").write_text("\n".join(plan) + "\n", encoding="utf-8")
            marker = temp / "local-input.json"
            if prepared:
                marker.write_text("{}", encoding="utf-8")
            result = pwsh(
                f"""
                . {quote(BUILDTOOL / "powershell/Build-Policy.ps1")}
                $buildArgs = @{{ IsoPath = 'x.iso'; WorkDir = 'w'; Jobs = 2; CompilerProcesses = 4 }}
                try {{ Invoke-BuildWithRetry {quote(temp / "Build-LocalGame.ps1")} $buildArgs {quote(marker)}; 'RESULT ok' }}
                catch {{ "RESULT failed: $_" }}
                """
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            calls = [json.loads(line) for line in (temp / "calls.jsonl").read_text(encoding="utf-8").splitlines()]
            outcome = next(line for line in result.stdout.splitlines() if line.startswith("RESULT"))
            return calls, outcome

    def test_play_folder_failure_is_not_retried(self):
        calls, outcome = self.run_policy(["Setting up the play folder"])
        self.assertEqual(len(calls), 1)
        self.assertIn("Setting up the play folder", outcome)

    def test_compile_failure_is_retried_once_with_less_parallelism(self):
        calls, outcome = self.run_policy(["Compiling the game (366 files)", "ok"])
        self.assertEqual(outcome, "RESULT ok")
        self.assertEqual(calls[0], {"jobs": 2, "processes": 4, "incremental": False})
        self.assertEqual(calls[1], {"jobs": 1, "processes": 2, "incremental": True})

    def test_second_compile_failure_stops(self):
        calls, outcome = self.run_policy(["Compiling the game", "Compiling the game"])
        self.assertEqual(len(calls), 2)
        self.assertTrue(outcome.startswith("RESULT failed"))

    def test_failure_before_the_iso_was_read_is_not_retried(self):
        calls, outcome = self.run_policy(["Compiling the game", "ok"], prepared=False)
        self.assertEqual(len(calls), 1)
        self.assertTrue(outcome.startswith("RESULT failed"))

    def test_other_steps_are_not_retried(self):
        for step in ("Translating the PS2 game code to C++", "Preparing the runtime files from the game"):
            with self.subTest(step=step):
                calls, _ = self.run_policy([step, "ok"])
                self.assertEqual(len(calls), 1)


def synthetic_iso(folder):
    iso = Path(folder) / "Not Drakan's disc.iso"
    iso.write_bytes(b"\0" * 64 * 2048)
    return iso


@unittest.skipUnless(PWSH, "PowerShell 7 is required for the build entry point")
class AndroidProvisioningEntryTests(unittest.TestCase):
    def test_cli_routes_cold_build_to_provisioner_before_compilation(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve() / "Android build fixture"
            tool = root / "scripts/buildtool"
            shutil.copytree(BUILDTOOL, tool, ignore=shutil.ignore_patterns("__pycache__"))
            (root / "configs").mkdir()
            (root / "configs/drakan.toml").touch()
            (root / "scripts/prepare_local_runtime.py").touch()
            (root / "ps2recomp").mkdir()
            (tool / "prepare_iso.py").write_text(
                "import pathlib, sys\n"
                "work = pathlib.Path(sys.argv[sys.argv.index('--output-directory') + 1])\n"
                "work.mkdir(parents=True, exist_ok=True)\n"
                "work.joinpath('local-input.json').write_text('{\"region\": \"pal\"}')\n"
            )
            (tool / "build_android.py").write_text(
                "import os, pathlib, sys\n"
                "assert sys.argv[1] == '--provision', sys.argv\n"
                "assert not any(os.environ.get(k) for k in ('JAVA_HOME', 'ANDROID_HOME', 'ANDROID_SDK_ROOT'))\n"
                "pathlib.Path(sys.argv[sys.argv.index('--work-dir') + 1], 'provision-called').touch()\n"
                "print('Synthetic Android SDK setup declined', flush=True)\n"
                "sys.exit(17)\n"
            )
            env = os.environ.copy()
            for name in ("JAVA_HOME", "ANDROID_HOME", "ANDROID_SDK_ROOT"):
                env.pop(name, None)
            iso = synthetic_iso(temp)
            script = tool / "Build-LocalGame.ps1"
            work = root / "android work"
            command = (
                f"& {quote(script)} -IsoPath {quote(iso)} -RepoRoot {quote(root)} -TargetPlatform android "
                f"-Python {quote(sys.executable)} -WorkDir {quote(work)} -Plain"
            )
            result = pwsh(command, cwd=root, env=env)
            output = result.stdout + result.stderr
            self.assertNotEqual(result.returncode, 0, output)
            self.assertIn("Synthetic Android SDK setup declined", output)
            self.assertIn("Android build tools are not ready", output)
            self.assertTrue((work / "provision-called").is_file())
            self.assertFalse((work / "generated").exists())

            prepare_work = root / "prepare only"
            result = pwsh(command.replace(quote(work), quote(prepare_work)) + " -PrepareOnly", cwd=root, env=env)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertFalse((prepare_work / "provision-called").exists())


@unittest.skipUnless(PWSH and WINDOWS, "Windows builders need Windows and PowerShell 7")
class CheckOnlyTests(unittest.TestCase):
    def test_build_drakan_check_only(self):
        node = shutil.which("node")
        version = subprocess.run([node, "-p", "process.versions.node"], capture_output=True, text=True).stdout
        if not node or tuple(int(part) for part in version.strip().split(".")[:2]) < (22, 18):
            self.skipTest("Build-Drakan.ps1 -CheckOnly needs Node.js 22.18+ on PATH")
        if not shutil.which("git"):
            self.skipTest("Build-Drakan.ps1 -CheckOnly needs Git on PATH outside the kit")
        with tempfile.TemporaryDirectory() as temp:
            # A copy, so the remembered ISO, build options and build-log.txt land in the temporary folder.
            copy = Path(temp) / "builder kit with an intentionally long installation path for the warning check"
            shutil.copytree(BUILDTOOL, copy / "scripts/buildtool", ignore=shutil.ignore_patterns("__pycache__"))
            iso = synthetic_iso(temp)
            python_dir = str(Path(sys.executable).parent)
            env = dict(os.environ, PATH=python_dir + os.pathsep + os.environ["PATH"])
            result = pwsh(
                "if ($PSStyle) { $PSStyle.OutputRendering = 'Ansi' }; "
                f"& {quote(copy / 'scripts/buildtool/Build-Drakan.ps1')} -IsoPath {quote(iso)} -CheckOnly "
                "-CpuAffinity 0x1 -Cores 0 -VuBlocks Whole; "
                "if ($PSStyle -and $PSStyle.OutputRendering -ne 'Ansi') { throw 'Rendering preference changed' }",
                env=env,
                timeout=300,
            )
            output = result.stdout + result.stderr
            self.assertEqual(result.returncode, 0, output)
            self.assertIn("Ready to build.", output)
            self.assertRegex(output, r"Compiler +Up to 1 worker, \d+ GB RAM, normal priority, CPU mask 0x1")
            self.assertLess(output.index("System check"), output.index("Game files"))
            self.assertLess(output.index("Game files"), output.index("Build plan"))
            self.assertIn("Use original textures", output)
            self.assertIn("The installation path has", output)
            self.assertNotIn("\x1b", output)
            self.assertTrue((copy / "build/iso-path.txt").is_file())
            options = json.loads((copy / "build/build-options.json").read_text())
            self.assertEqual(options["cpuAffinity"], "0x1")
            self.assertEqual(options["vuBlocks"], "Whole")
            self.assertRegex(output, r"VU1 mode +Whole blocks")

    def kit_copy(self, temp, bundled=False):
        """A copy of the builder scripts, so the remembered ISO, build options and build-log.txt stay in temp."""
        node = shutil.which("node")
        version = (
            subprocess.run([node, "-p", "process.versions.node"], capture_output=True, text=True).stdout if node else ""
        )
        if not node or tuple(int(part) for part in version.strip().split(".")[:2]) < (22, 18):
            self.skipTest("Build-Drakan.ps1 needs Node.js 22.18+ on PATH")
        copy = Path(temp) / "kit"
        shutil.copytree(BUILDTOOL, copy / "scripts/buildtool", ignore=shutil.ignore_patterns("__pycache__"))
        if bundled:
            # What the zip kit and the installer carry instead of fetching with Git.
            (copy / "scripts/buildtool/ps2_recomp.exe").write_bytes(b"MZ")
            (copy / "deps/raylib").mkdir(parents=True)
        return copy

    def test_zip_kit_with_bundled_sources_needs_no_git(self):
        with tempfile.TemporaryDirectory() as temp:
            copy = self.kit_copy(temp, bundled=True)
            iso = synthetic_iso(temp)
            no_git = [d for d in os.environ["PATH"].split(os.pathsep) if d and not (Path(d) / "git.exe").is_file()]
            env = dict(os.environ, PATH=os.pathsep.join([str(Path(sys.executable).parent), *no_git]))
            result = pwsh(
                f"& {quote(copy / 'scripts/buildtool/Build-Drakan.ps1')} -IsoPath {quote(iso)} -CheckOnly",
                env=env,
                timeout=300,
            )
            output = result.stdout + result.stderr
            self.assertEqual(result.returncode, 0, output)
            self.assertIn("Bundled with the builder", output)
            self.assertNotIn("Git on PATH", output)
            self.assertIn("Ready to build.", output)

    def test_zip_kit_preflight_when_cim_initialization_fails(self):
        with tempfile.TemporaryDirectory() as temp:
            copy = self.kit_copy(temp, bundled=True)
            iso = synthetic_iso(temp)
            result = pwsh(
                f"""
                function Get-CimInstance($ClassName, $ErrorAction) {{
                    throw [TypeInitializationException]::new(
                        'Microsoft.Management.Infrastructure.Native.ApplicationMethods',
                        [Exception]::new('Synthetic CIM initialization failure'))
                }}
                & {quote(copy / "scripts/buildtool/Build-Drakan.ps1")} -IsoPath {quote(iso)} -CheckOnly
                """
            )
            output = result.stdout + result.stderr
            self.assertEqual(result.returncode, 0, output)
            self.assertIn("Build plan", output)
            self.assertIn("Ready to build.", output)

    def test_setup_choices_are_saved_before_the_first_build_and_reused(self):
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp).resolve()
            copy = self.kit_copy(temp, bundled=True)
            script = copy / "scripts/buildtool/Build-Drakan.ps1"
            play = temp / "Gämes & saves (%USERPROFILE%!)"
            iso = synthetic_iso(temp)
            replacement = temp / "Replacement disc.iso"
            shutil.copyfile(iso, replacement)
            env = dict(os.environ, PATH=str(Path(sys.executable).parent) + os.pathsep + os.environ["PATH"])
            setup = subprocess.run(
                [
                    PWSH,
                    "-NoProfile",
                    "-NonInteractive",
                    "-File",
                    str(script),
                    "-SaveSetupChoices",
                    "-IsoPath",
                    str(iso),
                    "-DistDirectory",
                    str(play),
                    "-OotfSource",
                    "none",
                    "-EnableDlss:$false",
                    "-EnableDlssFrameGeneration:$false",
                    "-EnableFsr:$false",
                    "-Cores",
                    "2",
                    "-Language",
                    "en",
                ],
                capture_output=True,
                encoding="utf-8",
                timeout=30,
                env=env,
            )
            self.assertEqual(setup.returncode, 0, setup.stdout + setup.stderr)
            self.assertFalse((copy / "build-log.txt").exists())
            self.assertEqual((copy / "build/iso-path.txt").read_text(encoding="utf-8"), str(iso))
            options = json.loads((copy / "build/build-options.json").read_text(encoding="utf-8"))
            self.assertEqual(options["playFolder"], str(play))
            self.assertEqual(options["ootfSource"], "")
            self.assertIs(options["enableDlss"], False)
            self.assertIs(options["enableDlssFrameGeneration"], False)
            self.assertIs(options["enableFsr"], False)
            self.assertEqual(options["cores"], 2)

            result = pwsh(f"& {quote(script)} -CheckOnly", env=env)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertRegex(result.stdout, r"Play folder +" + re.escape(str(play)))
            self.assertRegex(result.stdout, r"Disc image +" + re.escape(str(iso)))

            result = pwsh(f"& {quote(script)} -CheckOnly -IsoPath {quote(replacement)} -DistDirectory default", env=env)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertRegex(result.stdout, r"Play folder +" + re.escape(str(copy / "dist/DrakanPC")))
            self.assertRegex(result.stdout, r"Disc image +" + re.escape(str(replacement)))

    def test_hd_plan_reuses_a_local_pack_by_default_and_accepts_an_explicit_pack(self):
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp).resolve()
            copy = self.kit_copy(temp)
            iso = synthetic_iso(temp)
            script = copy / "scripts/buildtool/Build-Drakan.ps1"
            play = temp / "Play folder"
            local_pack = copy / "local/textures"
            play_pack = play / "textures"
            local_pack.mkdir(parents=True)
            play_pack.mkdir(parents=True)
            (local_pack / "alias.txt").write_text("metadata only", encoding="utf-8")
            (play_pack / "0123456789abcdef.png").write_bytes(b"replacement")
            command = f"& {quote(script)} -IsoPath {quote(iso)} -DistDirectory {quote(play)} -CheckOnly"
            result = pwsh(command)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertRegex(result.stdout, r"HD textures +Reuse " + re.escape(str(play_pack)))
            (local_pack / "abcdef0123456789.dds").write_bytes(b"replacement")
            result = pwsh(command)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertRegex(result.stdout, r"HD textures +Reuse " + re.escape(str(local_pack)))
            result = pwsh(command + f" -TextureDirectory {quote(play_pack)}")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertRegex(result.stdout, r"HD textures +Reuse " + re.escape(str(play_pack)))
            result = pwsh(command + " -HdTextures on")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("Generate locally after the build", result.stdout)
            result = pwsh(command)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("Generate locally after the build", result.stdout)
            result = pwsh(command + " -HdTextures auto")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertRegex(result.stdout, r"HD textures +Reuse " + re.escape(str(local_pack)))
            result = pwsh(command + f" -TextureDirectory {quote(play / 'missing')}")
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertIn("HD texture folder not found", result.stderr)
            self.assertIn("Session log", result.stdout)

    def test_console_language_is_remembered_and_auto_falls_back_to_english(self):
        with tempfile.TemporaryDirectory() as temp:
            copy = self.kit_copy(temp)
            script = copy / "scripts/buildtool/Build-Drakan.ps1"
            command = f"& {quote(script)} -IsoPath {quote(synthetic_iso(temp))} -CheckOnly -Plain"
            for language, heading in (
                ("de", "Systemprüfung"),
                ("it", "Verifica del sistema"),
                ("es", "Comprobación del sistema"),
                ("fr", "Vérification du système"),
            ):
                with self.subTest(language=language):
                    result = pwsh(command + f" -Language {language}")
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertIn(heading, result.stdout)
                    self.assertNotIn("\x1b", result.stdout)
            remembered = pwsh(command)
            self.assertEqual(remembered.returncode, 0, remembered.stderr)
            self.assertIn("Prêt à compiler.", remembered.stdout)
            unsupported = pwsh(
                "[CultureInfo]::CurrentUICulture = [CultureInfo]::GetCultureInfo('ja-JP'); "
                + command
                + " -Language auto"
            )
            self.assertEqual(unsupported.returncode, 0, unsupported.stderr)
            self.assertIn("Ready to build.", unsupported.stdout)

    def test_first_run_asks_where_the_game_goes_and_remembers_it(self):
        with tempfile.TemporaryDirectory() as temp:
            copy = self.kit_copy(temp)
            script = copy / "scripts/buildtool/Build-Drakan.ps1"
            options_file = copy / "build/build-options.json"
            env = dict(os.environ, PATH=str(Path(sys.executable).parent) + os.pathsep + os.environ["PATH"])
            # -CheckOnly never asks, and leaves the question open for the real run.
            result = pwsh(f"& {quote(script)} -IsoPath {quote(synthetic_iso(temp))} -CheckOnly", env=env, timeout=300)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertNotIn("playFolder", json.loads(options_file.read_text()))
            long_temp = Path(temp).resolve()  # the script expands 8.3 short names such as CHRIST~1
            drive = long_temp.anchor
            for answer, expected in ((str(long_temp / "Games/Drakan"), str(long_temp / "Games/Drakan")),
                                     (drive, str(Path(drive) / "DrakanPC"))):  # fmt: skip
                with self.subTest(answer=answer):
                    options_file.unlink()
                    # A missing ISO stops the run right after the options are saved, before anything is built.
                    result = subprocess.run(
                        [PWSH, "-NoProfile", "-File", str(script), "-IsoPath", str(Path(temp) / "missing.iso")],
                        input=answer + "\n",
                        capture_output=True,
                        text=True,
                        timeout=300,
                        env=env,
                    )
                    output = result.stdout + result.stderr
                    self.assertIn("Where should the game go?", output)
                    self.assertRegex(output, r"Play folder +" + re.escape(expected))
                    self.assertIn("ISO not found", output)
                    self.assertEqual(json.loads(options_file.read_text())["playFolder"], expected)
            # Remembered: a later run does not ask again.
            result = subprocess.run(
                [PWSH, "-NoProfile", "-File", str(script), "-IsoPath", str(Path(temp) / "missing.iso")],
                input="",
                capture_output=True,
                text=True,
                timeout=300,
                env=env,
            )
            self.assertNotIn("Where should the game go?", result.stdout + result.stderr)

    def frame_generation_kit(self, temp, download_works=True):
        """A kit with a finished build, where the toolchain, the disc reader, the download and the build are stand-ins."""
        kit = self.kit_copy(temp, bundled=True)
        tools = kit / "scripts/buildtool"
        (tools / "vs_toolchain.py").write_text('print(\'{"path": "C:/VS"}\')\n')
        (tools / "prepare_iso.py").write_text("print('pal')\n")
        (tools / "fetch_streamline_sdk.py").write_text(
            "import pathlib, sys\n"
            "assert sys.argv[1:] == ['--accept-nvidia-license']\n"
            "with open(pathlib.Path(__file__).with_name('downloads.txt'), 'a') as log: log.write('x')\n"
            + ("print('SDK ready')\n" if download_works else "sys.exit('no connection')\n")
        )
        (tools / "Build-LocalGame.ps1").write_text(
            "Set-Content -LiteralPath (Join-Path $PSScriptRoot 'built.txt') -Value 'built'\n"
        )
        work = kit / "build/game"
        work.mkdir(parents=True)
        (work / "local-input.json").write_text('{"boot": "SCES_500.06", "region": "pal"}')
        (work / "SCES_500.06").touch()
        (work / "config.toml").touch()
        (kit / "build/iso-path.txt").write_text(str(synthetic_iso(temp)), encoding="utf-8")
        return kit

    def run_frame_generation(self, kit, arguments, card="NVIDIA GeForce RTX 4070", answer="y"):
        """Returns the output, the saved choices, how often the SDK was downloaded and what was asked."""
        env = dict(os.environ, PATH=str(Path(sys.executable).parent) + os.pathsep + os.environ["PATH"])
        for name in ("built.txt", "downloads.txt"):
            (kit / "scripts/buildtool" / name).unlink(missing_ok=True)
        result = pwsh(
            f"""
            function Get-CimInstance($ClassName, $ErrorAction) {{
                [pscustomobject]@{{ Name = '{card}'; PNPDeviceID = 'PCI/VEN_10DE'; TotalPhysicalMemory = 32GB }}
            }}
            function Read-Host($Prompt) {{ Write-Host "ASKED: $Prompt"; '{answer}' }}
            & {quote(kit / "scripts/buildtool/Build-Drakan.ps1")} -Language en {arguments}
            """,
            env=env,
        )
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        self.assertTrue((kit / "scripts/buildtool/built.txt").is_file(), output)
        downloads = kit / "scripts/buildtool/downloads.txt"
        return (
            output,
            json.loads((kit / "build/build-options.json").read_text(encoding="utf-8")),
            len(downloads.read_text()) if downloads.is_file() else 0,
            re.findall(r"ASKED: (.*)", output),
        )

    def test_an_update_adds_the_frame_generation_answer_and_keeps_the_other_choices(self):
        with tempfile.TemporaryDirectory() as temp:
            kit = self.frame_generation_kit(temp)
            options = kit / "build/build-options.json"
            before = {"cores": 3, "enableDlss": True, "ootfSource": "", "playFolder": "", "vuBlocks": "Chunked"}
            options.write_text(json.dumps(before))
            update = f"-TransactionalUpdate -DistDirectory {quote(Path(temp) / 'play')}"
            # An older Setup, or a card that cannot run it: nothing is asked, downloaded or remembered.
            _, saved, downloads, asked = self.run_frame_generation(kit, update)
            self.assertEqual((saved, downloads, asked), (before, 0, []))
            _, saved, downloads, asked = self.run_frame_generation(kit, update + " -EnableDlssFrameGeneration")
            self.assertEqual((saved, downloads, asked), ({**before, "enableDlssFrameGeneration": True}, 1, []))
            # The next update has no answer to pass and still gets the files its version needs.
            _, saved, downloads, _ = self.run_frame_generation(kit, update)
            self.assertEqual((saved["enableDlssFrameGeneration"], downloads), (True, 1))
            _, saved, downloads, _ = self.run_frame_generation(kit, update + " -EnableDlssFrameGeneration:$false")
            self.assertEqual((saved, downloads), ({**before, "enableDlssFrameGeneration": False}, 0))

    def test_an_update_goes_on_when_the_frame_generation_download_fails(self):
        with tempfile.TemporaryDirectory() as temp:
            kit = self.frame_generation_kit(temp, download_works=False)
            (kit / "build/build-options.json").write_text("{}")
            output, saved, downloads, _ = self.run_frame_generation(
                kit, f"-TransactionalUpdate -DistDirectory {quote(Path(temp) / 'play')} -EnableDlssFrameGeneration"
            )
            self.assertEqual((saved["enableDlssFrameGeneration"], downloads), (True, 1))
            self.assertIn("no connection", output)
            self.assertIn("could not be downloaded", output)

    def test_a_rebuild_asks_about_frame_generation_once(self):
        with tempfile.TemporaryDirectory() as temp:
            kit = self.frame_generation_kit(temp)
            options = kit / "build/build-options.json"
            known = {"enableDlss": True, "enableFsr": False, "ootfSource": "", "playFolder": ""}
            for card, answer, asked_once, expected in (
                ("NVIDIA GeForce RTX 3080", "y", False, None),
                ("NVIDIA GeForce RTX 5080", "", True, False),
                ("NVIDIA GeForce RTX 5080", "y", True, True),
            ):
                with self.subTest(card=card, answer=answer):
                    options.write_text(json.dumps(known))
                    output, saved, downloads, asked = self.run_frame_generation(kit, "", card, answer)
                    asked = [question for question in asked if "Frame Generation" in question]
                    self.assertEqual(len(asked), int(asked_once), output)
                    self.assertIs(saved.get("enableDlssFrameGeneration"), expected)
                    self.assertEqual(downloads, int(expected is True))
                    if asked_once:
                        self.assertIn("external/reflex-sdk-vk/reflex.license.txt", output)
                        _, saved, _, asked = self.run_frame_generation(kit, "", card, "y")
                        self.assertFalse([question for question in asked if "Frame Generation" in question])
                        self.assertIs(saved["enableDlssFrameGeneration"], expected)

    def test_build_local_game_prepare_only_rejects_a_synthetic_iso(self):
        with tempfile.TemporaryDirectory() as temp:
            iso = synthetic_iso(temp)
            work = Path(temp) / "work"
            result = pwsh(
                f"try {{ & {quote(BUILDTOOL / 'Build-LocalGame.ps1')} -IsoPath {quote(iso)} -WorkDir {quote(work)} "
                f"-Python {quote(sys.executable)} -PrepareOnly -Progress -CpuAffinity 0x1 }} "
                'catch { "FAILED [$global:DrakanBuildStep] $_" }',
                timeout=300,
            )
            output = result.stdout + result.stderr
            self.assertEqual(result.returncode, 0, output)
            # Everything before the ISO reader ran; prepare_iso.py refused the file, nothing was written.
            self.assertIn("FAILED [Reading the game from the ISO]", output)
            self.assertNotIn("ParserError", output)
            self.assertFalse((work / "local-input.json").exists())


if __name__ == "__main__":
    unittest.main()
