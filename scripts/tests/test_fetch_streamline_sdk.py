"""Opt-in NVIDIA Streamline SDK download: lock contents, licence gate, hash check and what is unpacked (no network)."""

import contextlib
import hashlib
import io
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "buildtool"))
import fetch_streamline_sdk

BUILD_SCRIPT = Path(__file__).resolve().parents[1] / "buildtool" / "Build-LocalGame.ps1"


class StreamlineSdkTests(unittest.TestCase):
    def test_lock_names_everything_the_build_copies(self):
        lock = fetch_streamline_sdk.load_lock()
        self.assertEqual(lock["repository"], "NVIDIA-RTX/Streamline")
        self.assertRegex(lock["sha256"], r"^[0-9a-f]{64}$")
        script = BUILD_SCRIPT.read_text(encoding="utf-8")
        for entry in lock["files"]:
            if entry.startswith("bin/x64/"):
                self.assertIn(f"'{entry.removeprefix('bin/x64/')}'", script)

    def test_nothing_is_downloaded_without_accepting_the_licences(self):
        with (
            mock.patch.object(sys, "argv", ["fetch_streamline_sdk.py"]),
            mock.patch.object(fetch_streamline_sdk, "download") as download,
            contextlib.redirect_stdout(io.StringIO()) as output,
        ):
            self.assertEqual(fetch_streamline_sdk.main(), 2)
        download.assert_not_called()
        self.assertIn("NVIDIA-RTX/Streamline", output.getvalue())

    def test_only_the_listed_files_of_the_pinned_archive_are_unpacked(self):
        packed = io.BytesIO()
        with zipfile.ZipFile(packed, "w") as archive:
            for name in ("license.txt", "include/sl.h", "bin/x64/a.dll", "bin/x64/b.dll", "include/../../evil.txt"):
                archive.writestr(name, name)
        lock = {
            "repository": "r",
            "tag": "t",
            "archive": "sdk.zip",
            "sha256": "0" * 64,
            "files": ["license.txt", "include/", "bin/x64/a.dll"],
        }
        with (
            tempfile.TemporaryDirectory() as folder,
            mock.patch.object(
                fetch_streamline_sdk, "download", lambda url, target: target.write_bytes(packed.getvalue())
            ),
        ):
            destination = Path(folder) / "deep" / "sdk"
            with self.assertRaisesRegex(RuntimeError, "does not match"):
                fetch_streamline_sdk.fetch(lock, destination)
            self.assertFalse(destination.exists())
            lock["sha256"] = hashlib.sha256(packed.getvalue()).hexdigest()
            fetch_streamline_sdk.fetch(lock, destination)
            files = sorted(p.relative_to(folder).as_posix() for p in Path(folder).rglob("*") if p.is_file())
            self.assertEqual(
                files,
                [
                    f"deep/sdk/{fetch_streamline_sdk.ACCEPTANCE}",
                    "deep/sdk/bin/x64/a.dll",
                    "deep/sdk/include/sl.h",
                    "deep/sdk/license.txt",
                ],
            )
            lock["files"].append("bin/x64/c.dll")
            with self.assertRaisesRegex(RuntimeError, "lacks bin/x64/c.dll"):
                fetch_streamline_sdk.fetch(lock, destination)


if __name__ == "__main__":
    unittest.main()
