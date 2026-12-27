"""A build short of memory slows down and continues (scripts/buildtool/powershell/Build-Memory.ps1). Real processes stand
in for the compilers and the free memory is made up; no game data, no compiler, and no memory is used up."""

import json
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BUILDTOOL = ROOT / "scripts/buildtool"
PWSH = shutil.which("pwsh")

SETUP = f"""
$ErrorActionPreference = 'Stop'
. '{BUILDTOOL / "powershell/Build-Job.ps1"}'
. '{BUILDTOOL / "powershell/Build-Memory.ps1"}'
"""

WATCH = """
if (-not (Enter-BuildJob)) { 'NOJOB'; exit 0 }
Add-Type -TypeDefinition 'public static class FakeMemory { public static ulong Free = 8000; public static ulong Get() { return Free; } }'
$measure = [Delegate]::CreateDelegate([Func[uint64]], [FakeMemory].GetMethod('Get'))
function Start-Worker([string]$Exe = 'ping.exe', [string]$Arguments = '-n 60 127.0.0.1') {
    $p = Start-Process $Exe -ArgumentList $Arguments -PassThru -NoNewWindow -RedirectStandardOutput ([IO.Path]::GetTempFileName())
    Start-Sleep -Milliseconds 150
    $p
}
function Test-Paused([int]$Id) {
    $threads = @((Get-Process -Id $Id).Threads)
    @($threads | Where-Object { $_.ThreadState -ne 'Wait' -or $_.WaitReason -ne 'Suspended' }).Count -eq 0
}
function Wait-For([scriptblock]$Condition, [string]$What) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while (-not (& $Condition)) {
        if ($clock.Elapsed.TotalSeconds -gt 10) { throw "Timed out: $What" }
        Start-Sleep -Milliseconds 50
    }
}
"""


def run(body: str) -> str:
    result = subprocess.run(
        [PWSH, "-NoProfile", "-NonInteractive", "-Command", SETUP + body],
        capture_output=True,
        encoding="utf-8",
        timeout=40,
    )
    if result.returncode:
        raise AssertionError(result.stdout + result.stderr)
    return result.stdout


@unittest.skipUnless(PWSH and os.name == "nt", "needs Windows and PowerShell 7")
class WatchTests(unittest.TestCase):
    def watch(self, body: str) -> str:
        out = run(WATCH + body)
        if "NOJOB" in out:
            self.skipTest("this environment does not allow a job object for the test process")
        self.assertIn("PASSED", out)
        return out

    def test_the_watcher_starts_with_the_memory_of_this_pc(self):
        self.watch("""
            $m = Start-BuildMemoryWatch ''
            if ($m -isnot [DrakanBuildMemory]) { throw "no watcher: $m" }
            $m.Dispose()
            'PASSED'
        """)

    def test_low_memory_pauses_the_newest_and_continues_them_later(self):
        self.watch("""
            $w = @(Start-Worker; Start-Worker; Start-Worker)
            $m = [DrakanBuildMemory]::new('ping.exe', 1000, 2000, 0, 200, 50, $null, $false, $measure)
            [FakeMemory]::Free = 900
            Wait-For { (Test-Paused $w[2].Id) -and (Test-Paused $w[1].Id) } 'the two newest pause'
            Start-Sleep -Milliseconds 500
            if (Test-Paused $w[0].Id) { throw 'the oldest must keep running' }
            [FakeMemory]::Free = 1500
            Start-Sleep -Milliseconds 400
            if (-not (Test-Paused $w[1].Id)) { throw 'continued before enough memory was free' }
            [FakeMemory]::Free = 5000
            Wait-For { -not (Test-Paused $w[1].Id) -and -not (Test-Paused $w[2].Id) } 'both continue'
            if (-not $m.RanLow -or $m.Pauses -lt 2 -or $m.LowestFree -ne 900) { throw 'wrong record' }
            $m.Dispose()
            'PASSED'
        """)

    def test_a_paused_compiler_continues_when_the_running_one_ends(self):
        self.watch("""
            $w = @(Start-Worker; Start-Worker)
            $m = [DrakanBuildMemory]::new('ping.exe', 1000, 2000, 0, 200, 50, $null, $false, $measure)
            [FakeMemory]::Free = 900
            Wait-For { Test-Paused $w[1].Id } 'the newer one pauses'
            $w[0].Kill()
            Wait-For { -not (Test-Paused $w[1].Id) } 'it continues although memory is still low'
            $m.Dispose()
            'PASSED'
        """)

    def test_ending_the_watch_continues_everything(self):
        self.watch("""
            $w = @(Start-Worker; Start-Worker)
            $m = [DrakanBuildMemory]::new('ping.exe', 1000, 2000, 0, 200, 50, $null, $false, $measure)
            [FakeMemory]::Free = 900
            Wait-For { Test-Paused $w[1].Id } 'pause'
            $m.Dispose()
            if (Test-Paused $w[1].Id) { throw 'left paused' }
            'PASSED'
        """)

    def test_the_waiting_parent_does_not_count_as_the_running_compiler(self):
        # cl /MP: one cl waits for a cl per file. cmd stands in for it.
        self.watch("""
            $parent = Start-Worker 'cmd.exe' '/c "start /b cmd /c ping -n 60 127.0.0.1 & start /b cmd /c ping -n 60 127.0.0.1 & ping -n 60 127.0.0.1"'
            function Get-Workers { @(Get-CimInstance Win32_Process -Filter "Name='cmd.exe' AND ParentProcessId=$($parent.Id)" | Sort-Object CreationDate) }
            Wait-For { (Get-Workers).Count -eq 2 } 'two workers'
            $ids = @((Get-Workers).ProcessId)
            $m = [DrakanBuildMemory]::new('cmd.exe', 1000, 2000, 0, 200, 50, $null, $false, $measure)
            [FakeMemory]::Free = 100
            Wait-For { Test-Paused $ids[1] } 'the newer worker pauses'
            Start-Sleep -Milliseconds 500
            if (Test-Paused $ids[0]) { throw 'no worker is left running' }
            if (Test-Paused $parent.Id) { throw 'the parent was paused' }
            $m.Dispose()
            'PASSED'
        """)

    def test_a_large_last_compiler_is_ended_only_when_chunks_are_possible(self):
        self.watch("""
            $w = Start-Worker
            $m = [DrakanBuildMemory]::new('ping.exe', 1000, 2000, 0, 200, 50, $null, $false, $measure)
            [FakeMemory]::Free = 100
            Start-Sleep -Milliseconds 800
            if ($w.HasExited -or (Test-Paused $w.Id) -or $m.Stopped) { throw 'the last compiler must go on' }
            $m.Dispose()
            $m = [DrakanBuildMemory]::new('ping.exe', 1000, 2000, 1TB, 200, 50, $null, $false, $measure)
            Start-Sleep -Milliseconds 800
            if ($w.HasExited) { throw 'a small compiler is not the cause' }
            $m.Dispose()
            $m = [DrakanBuildMemory]::new('ping.exe', 1000, 2000, 1, 200, 50, $null, $false, $measure)
            Wait-For { $w.HasExited -and $m.Stopped } 'ended'
            $m.Dispose()
            'PASSED'
        """)

    def test_processes_outside_the_build_are_left_alone(self):
        other = subprocess.Popen(["ping", "-n", "60", "127.0.0.1"], stdout=subprocess.DEVNULL)
        self.addCleanup(other.wait)
        self.addCleanup(other.kill)
        self.watch(f"""
            $w = Start-Worker
            $m = [DrakanBuildMemory]::new('ping.exe', 1000, 2000, 1, 200, 50, $null, $false, $measure)
            [FakeMemory]::Free = 100
            Wait-For {{ $w.HasExited }} 'own process ended'
            Start-Sleep -Milliseconds 500
            if ((Get-Process -Id {other.pid} -ErrorAction SilentlyContinue).HasExited -ne $false) {{ throw 'touched a foreign process' }}
            if (Test-Paused {other.pid}) {{ throw 'paused a foreign process' }}
            $m.Dispose()
            'PASSED'
        """)


@unittest.skipUnless(PWSH, "PowerShell 7 (pwsh) not on PATH")
class PolicyTests(unittest.TestCase):
    def test_the_low_memory_limit_for_small_and_large_pcs(self):
        out = run("foreach ($gb in 0, 8, 16, 25, 32, 64, 128, 2048) { Get-BuildMemoryLimit ($gb * 1GB) }")
        low, high = 768 << 20, 2 << 30
        self.assertEqual([int(v) for v in out.split()], [low, low, round((16 << 30) * 0.08)] + [high] * 5)

    def test_fewer_compilers_first_then_smaller_chunks_then_stop(self):
        out = run("""
            $s = [pscustomobject]@{ Jobs = 2; CompilerProcesses = 4; VuChunk = 8 }
            while ($s) { "$($s.Jobs) $($s.CompilerProcesses) $($s.VuChunk)"; $s = Get-BuildMemoryStep $s.Jobs $s.CompilerProcesses $s.VuChunk }
        """)
        self.assertEqual(out.split("\n")[:-1], ["2 4 8", "1 4 8", "1 2 8", "1 1 8", "1 1 4", "1 1 2"])

    def test_a_compiler_too_large_on_its_own_goes_straight_to_chunks(self):
        out = run("""
            $s = Get-BuildMemoryStep 2 4 8 -Stopped; "$($s.Jobs) $($s.CompilerProcesses) $($s.VuChunk)"
            $s = Get-BuildMemoryStep 1 1 0 -Stopped; "$($s.Jobs) $($s.CompilerProcesses) $($s.VuChunk)"
        """)
        self.assertEqual(out.split("\n")[:-1], ["1 1 4", "1 1 8"])

    def test_finished_slices_are_not_compiled_again(self):
        out = run("""
            "none: $($null -eq (Get-BuildMemoryStep 1 1 8 -SlicesDone))"
            $s = Get-BuildMemoryStep 1 1 8 -Stopped -SlicesDone; "$($s.Jobs) $($s.CompilerProcesses) $($s.VuChunk)"
        """)
        self.assertEqual(out.split("\n")[:-1], ["none: True", "1 1 8"])

    def compile_loop(self, failures, pending=True):
        """Build-LocalGame.ps1's own compile loop with a stub compiler that fails once per entry of `failures`."""
        local = (BUILDTOOL / "Build-LocalGame.ps1").read_text(encoding="utf-8")
        start = local.index("    $savedCompilerOptions = [Environment]")
        end = local.index("'Process') }\n", local.index("compileTotal = @(Get-PendingCompiles")) + len("'Process') }\n")
        listing = ", ".join("'" + text.replace("'", "''") + "'" for text in failures)
        with tempfile.TemporaryDirectory() as temp:
            return run(f"""
                $WorkDir = '{temp}'; $runtimeBuild = 'rb'; $cmake = 'cmake'; $Progress = $false; $outputLog = 'x-output.log'
                $Jobs = 2; $CompilerProcesses = 2; $VuChunk = 8; $compileTotal = 1
                $argsList = @('-S', 'root', '-DPS2X_VU1_AOT_CHUNK=8')
                $script:compilePlan = @([pscustomobject]@{{ Name = 'ps2_vu1_aot_1.cpp' }})
                $script:failures = [Collections.Generic.Queue[string]]::new([string[]]@({listing}))
                function Get-PendingCompiles($Plan) {{ if (${str(pending).lower()}) {{ $Plan }} }}
                function Start-BuildMemoryWatch {{ }}
                function Get-BuildText($Key) {{ $Key }}
                function Write-Detail($Text) {{ }}
                function Invoke-Checked($Program, $Arguments, $Total) {{
                    if ($Arguments[0] -ne '--build') {{ Write-Host "CONFIGURE $($Arguments -join ' ')"; return }}
                    Write-Host "BUILD m=$Jobs mp=$env:_CL_"
                    if ($script:failures.Count) {{ Set-Content $errorLog $script:failures.Dequeue(); throw 'cmake failed' }}
                }}
                try {{ {local[start:end]}; Write-Host 'BUILT' }} catch {{ Write-Host "FAILED $_" }}
                if (Test-Path "$WorkDir/build-memory.json") {{ Write-Host "SAVED $(Get-BuildVuChunk $WorkDir 8)" }}
            """)

    def test_the_build_script_continues_until_it_fits(self):
        out = self.compile_loop(["fatal error C1060: compiler is out of heap space"] * 3)
        lines = [
            line
            for line in out.splitlines()
            if line.split(" ")[0] in ("BUILD", "CONFIGURE", "BUILT", "FAILED", "SAVED")
        ]
        self.assertEqual(
            lines,
            [
                "BUILD m=2 mp=/MP2",
                "BUILD m=1 mp=/MP2",
                "BUILD m=1 mp=/MP1",
                "CONFIGURE -S root -DPS2X_VU1_AOT_CHUNK=4",
                "BUILD m=1 mp=/MP1",
                "BUILT",
                "SAVED 4",
            ],
        )

    def test_the_build_script_stops_at_once_for_other_errors_and_when_nothing_is_left(self):
        out = self.compile_loop(["a.cpp(1): error C2065: 'x': undeclared identifier"])
        self.assertEqual(out.count("BUILD m="), 1)
        self.assertIn("FAILED cmake failed", out)
        out = self.compile_loop(["fatal error C1060: compiler is out of heap space"] * 9)
        self.assertEqual(out.count("BUILD m="), 5)
        self.assertIn("FAILED cmake failed", out)

    def test_only_memory_errors_are_continued(self):
        cases = [
            ("a.cpp(1): fatal error C1060: compiler is out of heap space", False, True),
            ("LINK : fatal error LNK1102: out of memory", False, True),
            ("a.cpp(1): fatal error C1001: Internal compiler error", False, False),
            ("a.cpp(1): fatal error C1001: Internal compiler error", True, True),
            ("a.cpp(1): error C2065: 'x': undeclared identifier", True, False),
            ("a.cpp(1): fatal error C1083: Cannot open include file: 'x.h'", True, False),
            ("", True, False),
        ]
        body = "".join(
            f"Test-BuildOutOfMemory '{text.replace(chr(39), chr(39) * 2)}' ${str(low).lower()} $false\n"
            for text, low, _ in cases
        )
        self.assertEqual(run(body).split(), [str(want) for *_, want in cases])

    def test_the_chunk_size_is_remembered_but_never_enlarged(self):
        with tempfile.TemporaryDirectory() as temp:
            out = run(f"""
                Get-BuildVuChunk '{temp}' 8
                Save-BuildVuChunk '{temp}' 4
                Get-BuildVuChunk '{temp}' 8; Get-BuildVuChunk '{temp}' 2; Get-BuildVuChunk '{temp}' 0
                Set-Content '{temp}/build-memory.json' 'broken'
                Get-BuildVuChunk '{temp}' 8
            """)
        self.assertEqual(out.split(), ["8", "4", "2", "0", "8"])

    def test_wiring(self):
        local = (BUILDTOOL / "Build-LocalGame.ps1").read_text(encoding="utf-8")
        self.assertLess(local.index("Build-Memory.ps1"), local.index("Start-BuildMemoryWatch"))
        kit = (BUILDTOOL / "package_builder_kit.py").read_text(encoding="utf-8")
        self.assertIn('"powershell/Build-Memory.ps1"', kit)
        catalog = json.loads((BUILDTOOL / "build-messages.json").read_text(encoding="utf-8"))
        for key in ("memory_retry", "memory_chunks"):
            self.assertEqual(sorted(catalog[key]), ["de", "en", "es", "fr", "it"])


if __name__ == "__main__":
    unittest.main()
