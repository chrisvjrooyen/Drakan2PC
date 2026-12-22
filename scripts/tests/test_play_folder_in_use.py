"""A build must not start cleaning the play folder while a file it deletes or replaces there is open (Build-Recovery.ps1).
Real processes and open files, no game data."""

import json
import os
import shutil
import subprocess
import tempfile
import time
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

    def check(self, seconds=0.4):
        """The check's error message, '' when the folder is free. The folder itself must never change."""
        before = self.snapshot()
        result = pwsh(
            f". {quote(BUILDTOOL / 'powershell/Build-Progress.ps1')}; . {quote(BUILDTOOL / 'Build-Recovery.ps1')}; "
            f"$script:BuildLanguage = 'en'; "
            f"try {{ Assert-BuildPlayFolderFree {quote(self.play)} @({KEEP}) @({REPLACE}) {seconds} }} "
            "catch { 'STOP ' + $_.Exception.Message }"
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(self.snapshot(), before)
        return result.stdout.strip()

    def test_a_free_folder_and_a_missing_one_pass(self):
        self.assertEqual(self.check(), "")
        self.play = self.play / "not made yet"
        self.assertEqual(self.check(), "")

    def test_a_running_game_stops_the_build(self):
        game = self.play / "drakan.exe"
        shutil.copy2(Path(os.environ["SystemRoot"]) / "System32/PING.EXE", game)
        process = subprocess.Popen([game, "-n", "60", "127.0.0.1"], stdout=subprocess.DEVNULL)
        try:
            message = self.check()
        finally:
            process.kill()
            process.wait()
        self.assertIn("STOP Close the game first.", message)
        self.assertIn("drakan.exe", message)
        self.assertNotIn("SDL2.dll", message)
        for _ in range(20):  # Windows lets go of the exe a moment after the process ends
            if not self.check():
                return
            time.sleep(0.2)
        self.fail("the folder is still reported as in use after the game ended")

    def test_open_files_that_would_be_deleted_or_replaced_are_named(self):
        # Python opens files with shared reading and writing: they can be written to, but not deleted.
        for name in ("SDL2.dll", "tools/a/b.txt", "previews/game-d2.png", "nr/nvngx_dlssnr.dll"):
            with self.subTest(name=name), (self.play / name).open("rb"):
                self.assertIn(str(Path(name)), self.check())

    def test_open_files_that_stay_do_not_stop_the_build(self):
        for name in ("mc0/slot", "drakan.ini", "drakan.log", "drakan.exe.in-use-1"):
            (self.play / name).touch()
            with self.subTest(name=name), (self.play / name).open("rb"):
                self.assertEqual(self.check(), "")

    def test_a_file_opened_for_a_moment_does_not_stop_the_build(self):
        script = f"$f = [IO.File]::Open({quote(self.play / 'SDL2.dll')}, 'Open', 'Read', 'Read'); 'open'; Start-Sleep 2; $f.Dispose()"
        with subprocess.Popen([PWSH, "-NoProfile", "-Command", script], stdout=subprocess.PIPE, text=True) as scanner:
            self.assertEqual(scanner.stdout.readline().strip(), "open")
            self.assertEqual(self.check(seconds=20), "")

    def test_a_read_only_file_is_free(self):
        (self.play / "SDL2.dll").chmod(0o444)
        self.addCleanup((self.play / "SDL2.dll").chmod, 0o666)
        self.assertEqual(self.check(), "")


class PlayFolderOrderTests(unittest.TestCase):
    def test_the_build_checks_before_it_deletes(self):
        text = (BUILDTOOL / "Build-LocalGame.ps1").read_text(encoding="utf-8")
        check = text.index("Assert-BuildPlayFolderFree $DistDirectory $keep $replace")
        self.assertLess(check, text.index("Remove-Item -LiteralPath $resolvedItem -Recurse"))
        self.assertLess(check, text.index("Copy-Item -LiteralPath $item.FullName -Destination $DistDirectory"))

    def test_the_message_says_what_to_do(self):
        messages = json.loads((BUILDTOOL / "build-messages.json").read_text(encoding="utf-8"))["play_folder_in_use"]
        self.assertTrue(messages["en"].startswith("Close the game first."))
        self.assertIn("Nothing was changed.", messages["en"])


if __name__ == "__main__":
    unittest.main()
