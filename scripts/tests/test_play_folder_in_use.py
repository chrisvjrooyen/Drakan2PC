"""A build must not stop half way through cleaning the play folder because a file there is open (Build-Recovery.ps1): open
files are set aside, and one that cannot be set aside stops the build before anything changes. Real processes and open
files, no game data."""

import json
import os
import shutil
import subprocess
import tempfile
import threading
import unittest
from pathlib import Path

from test_build_drakan import BUILDTOOL, PWSH, WINDOWS, pwsh, quote

KEEP = "'mc0','mods','previews','nr','*.ini'"
REPLACE = "'previews/*.png','nr/nvngx_dlssnr.dll'"


@unittest.skipUnless(PWSH and WINDOWS, "needs Windows and PowerShell 7")
class PlayFolderInUseTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(temp.cleanup)
        self.play = Path(temp.name) / "My [Drakan] play folder"
        for name in (
            "drakan.ini",
            "SDL2.dll",
            "mc0/slot",
            "nr/nvngx_dlssnr.dll",
            "previews/game-d2.png",
            "tools/a/b.txt",
        ):
            path = self.play / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(name, encoding="utf-8")

    def snapshot(self):
        return {
            str(p.relative_to(self.play)): (p.stat().st_size, p.stat().st_mtime_ns)
            for p in self.play.rglob("*")
            if p.is_file()
        }

    def run_steps(self, seconds=0.4):
        """What the build does with the folder: check, set aside, clean, copy a new exe. Returns its output."""
        result = pwsh(
            f". {quote(BUILDTOOL / 'powershell/Build-Progress.ps1')}; . {quote(BUILDTOOL / 'Build-Recovery.ps1')}; "
            f"$script:BuildLanguage = 'en'; $play = {quote(self.play)}; "
            f"""
            try {{ Assert-BuildPlayFolderFree $play @({KEEP}) @({REPLACE}) {seconds} }}
            catch {{ 'STOP ' + $_.Exception.Message; return }}
            Set-BuildOpenFilesAside $play @({REPLACE})
            foreach ($name in 'drakan.exe', 'SDL2.dll') {{
                $file = Join-Path $play $name
                if (-not (Test-Path -LiteralPath $file)) {{ continue }}
                try {{ Remove-Item -LiteralPath $file -Force -ErrorAction Stop }} catch {{ Move-BuildFileAside $file }}
                [IO.File]::WriteAllText($file, 'new build')
            }}
            foreach ($name in 'previews/game-d2.png', 'nr/nvngx_dlssnr.dll') {{
                [IO.File]::WriteAllText((Join-Path $play $name), 'new build')
            }}
            """
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout.strip()

    def read(self, name):
        return (self.play / name).read_text(encoding="utf-8")

    def open_file(self, name, share):
        """Another process that keeps a file open: share 'ReadWrite, Delete' lets others rename it, 'ReadWrite' does not."""
        script = (
            f"$f = [IO.File]::Open({quote(self.play / name)}, 'Open', 'Read', '{share}'); 'open'; "
            "[void][Console]::In.ReadLine(); $f.Dispose(); 'closed'; Start-Sleep 60"
        )
        holder = subprocess.Popen(
            [PWSH, "-NoProfile", "-Command", script], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True
        )

        def end():
            holder.kill()
            holder.wait()
            holder.stdin.close()
            holder.stdout.close()

        self.addCleanup(end)
        self.assertEqual(holder.stdout.readline().strip(), "open")
        return holder

    def test_a_running_game_does_not_stop_the_build(self):
        game = self.play / "drakan.exe"
        shutil.copy2(Path(os.environ["SystemRoot"]) / "System32/PING.EXE", game)
        process = subprocess.Popen([game, "-n", "60", "127.0.0.1"], stdout=subprocess.DEVNULL)
        try:
            output = self.run_steps()
            self.assertIsNone(process.poll())
        finally:
            process.kill()
            process.wait()
        self.assertEqual(output, "drakan.exe.in-use-1")
        self.assertEqual(self.read("drakan.exe"), "new build")
        self.assertTrue((self.play / "drakan.exe.in-use-1").is_file())

    def test_an_open_file_in_a_kept_folder_is_set_aside_and_replaced(self):
        for name in ("previews/game-d2.png", "nr/nvngx_dlssnr.dll"):
            with self.subTest(name=name):
                old = self.read(name)
                self.open_file(name, "ReadWrite, Delete")
                output = self.run_steps()
                self.assertNotIn("STOP", output)
                self.assertIn(f"{Path(name).name}.in-use-1", output)
                self.assertEqual(self.read(name), "new build")
                self.assertEqual(self.read(name + ".in-use-1"), old)

    def test_an_open_file_the_build_then_leaves_alone_is_not_lost(self):
        # install_private_mods.py keeps a newer installed pack: the pack must still be there under its name.
        self.open_file("previews/game-d2.png", "ReadWrite, Delete")
        result = pwsh(
            f". {quote(BUILDTOOL / 'Build-Recovery.ps1')}; Set-BuildOpenFilesAside {quote(self.play)} @({REPLACE})"
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(self.read("previews/game-d2.png"), "previews/game-d2.png")

    def test_a_leftover_goes_once_nothing_uses_it(self):
        (self.play / "previews/game-d2.png.in-use-1").write_text("old", encoding="utf-8")
        self.assertEqual(self.run_steps(), "")
        self.assertFalse((self.play / "previews/game-d2.png.in-use-1").exists())

    def test_a_file_that_can_be_neither_replaced_nor_renamed_stops_the_build(self):
        for name in ("SDL2.dll", "previews/game-d2.png", "nr/nvngx_dlssnr.dll", "tools/a/b.txt"):
            with self.subTest(name=name):
                holder = self.open_file(name, "ReadWrite")
                before = self.snapshot()
                output = self.run_steps()
                self.assertIn("STOP Close the game first.", output)
                self.assertIn(str(Path(name)), output)
                self.assertEqual(self.snapshot(), before)
                holder.kill()
                holder.wait()

    def test_open_files_that_stay_do_not_stop_the_build(self):
        for name in ("mc0/slot", "drakan.ini", "drakan.log", "SDL2.dll.in-use-1"):
            (self.play / name).touch()
            with self.subTest(name=name):
                self.open_file(name, "ReadWrite")
                self.assertEqual(self.run_steps(), "")

    def test_a_file_opened_for_a_moment_does_not_stop_the_build(self):
        scanner = self.open_file("previews/game-d2.png", "Read")
        timer = threading.Timer(2, lambda: (scanner.stdin.write("\n"), scanner.stdin.flush()))
        timer.start()
        self.addCleanup(timer.join)
        self.assertEqual(self.run_steps(seconds=30), "")

    def test_a_free_folder_a_read_only_file_and_a_missing_folder_pass(self):
        (self.play / "SDL2.dll").chmod(0o444)
        self.assertEqual(self.run_steps(), "")
        self.assertEqual(self.read("SDL2.dll"), "new build")
        result = pwsh(
            f". {quote(BUILDTOOL / 'Build-Recovery.ps1')}; Assert-BuildPlayFolderFree {quote(self.play / 'no')} @() @()"
        )
        self.assertEqual((result.returncode, result.stdout.strip()), (0, ""), result.stderr)


class PlayFolderOrderTests(unittest.TestCase):
    def test_the_build_checks_before_it_deletes(self):
        text = (BUILDTOOL / "Build-LocalGame.ps1").read_text(encoding="utf-8")
        check = text.index("Assert-BuildPlayFolderFree $DistDirectory $keep $replace")
        self.assertLess(check, text.index("Set-BuildOpenFilesAside $DistDirectory $replace"))
        self.assertLess(check, text.index("Remove-Item -LiteralPath $resolvedItem -Recurse"))
        self.assertLess(check, text.index("Copy-Item -LiteralPath $item.FullName -Destination $DistDirectory"))

    def test_the_message_says_what_to_do(self):
        messages = json.loads((BUILDTOOL / "build-messages.json").read_text(encoding="utf-8"))["play_folder_in_use"]
        self.assertTrue(messages["en"].startswith("Close the game first."))
        self.assertIn("Nothing was changed.", messages["en"])


if __name__ == "__main__":
    unittest.main()
