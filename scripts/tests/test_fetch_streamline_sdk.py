"""Opt-in NVIDIA Streamline SDK download: lock contents, licence gate, hash check and what is unpacked (no network)."""

import contextlib
import hashlib
import io
import json
import re
import ssl
import sys
import tempfile
import unittest
import urllib.error
import zipfile
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "buildtool"))
import fetch_dlss_sdk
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
            self.assertTrue(fetch_streamline_sdk.ready(lock, destination))
            self.assertFalse(fetch_streamline_sdk.ready(dict(lock, tag="newer"), destination))
            lock["files"].append("bin/x64/c.dll")
            self.assertFalse(fetch_streamline_sdk.ready(lock, destination))
            leftover = destination.parent / f"{fetch_streamline_sdk.SCRATCH}closed-window"
            leftover.mkdir()
            with self.assertRaisesRegex(RuntimeError, "lacks bin/x64/c.dll"):
                fetch_streamline_sdk.fetch(lock, destination)
            self.assertEqual([p.name for p in destination.parent.iterdir()], ["sdk"])

    def test_files_that_are_there_are_not_downloaded_again(self):
        lock = fetch_streamline_sdk.load_lock()
        with tempfile.TemporaryDirectory() as folder:
            for entry in lock["files"]:
                path = Path(folder) / entry
                path.parent.mkdir(parents=True, exist_ok=True)
                path.mkdir(exist_ok=True) if entry.endswith("/") else path.touch()
            arguments = ["fetch_streamline_sdk.py", "--accept-nvidia-license", "--dest", folder]
            with (
                mock.patch.object(sys, "argv", arguments),
                mock.patch.object(fetch_streamline_sdk, "fetch") as fetch,
                contextlib.redirect_stdout(io.StringIO()),
            ):
                self.assertEqual(fetch_streamline_sdk.main(), 0)
                fetch.assert_called_once()  # nobody accepted the licences for these files yet
                (Path(folder) / fetch_streamline_sdk.ACCEPTANCE).write_text(f"accepted for r {lock['tag']}\nurl\n")
                self.assertEqual(fetch_streamline_sdk.main(), 0)
                fetch.assert_called_once()

    def test_a_certificate_failure_goes_to_the_system_downloader(self):
        refused = urllib.error.URLError(ssl.SSLCertVerificationError("unable to get issuer certificate"))
        with (
            mock.patch.object(fetch_dlss_sdk.urllib.request, "urlopen", side_effect=refused) as urlopen,
            mock.patch.object(fetch_dlss_sdk, "fetch_with_system_tools", return_value=True) as system,
        ):
            fetch_dlss_sdk.download("https://example.invalid/sdk.zip", Path("sdk.zip"))
        system.assert_called_once_with("https://example.invalid/sdk.zip", Path("sdk.zip"))
        self.assertEqual(urlopen.call_count, 1)
        with (
            mock.patch.object(fetch_dlss_sdk.urllib.request, "urlopen", side_effect=urllib.error.URLError("offline")),
            mock.patch.object(fetch_dlss_sdk, "fetch_with_system_tools") as system,
            mock.patch.object(fetch_dlss_sdk.time, "sleep"),
            self.assertRaises(urllib.error.URLError),
        ):
            fetch_dlss_sdk.download("https://example.invalid/sdk.zip", Path("sdk.zip"))
        system.assert_not_called()

    def test_setup_links_the_licences_of_the_pinned_releases(self):
        locks = {}
        for name in ("dlss", "streamline"):
            lock = json.loads((BUILD_SCRIPT.parent / f"{name}.lock.json").read_text(encoding="utf-8"))
            locks[lock["repository"]] = lock["tag"]
        for texts in sorted((BUILD_SCRIPT.parent / "kit/locales").glob("*/setup.isl")):
            messages = dict(
                line.split("=", 1) for line in texts.read_text(encoding="utf-8").splitlines() if "=" in line
            )
            for key in ("DlssDescription", "UpdateFrameGen"):
                with self.subTest(locale=texts.parent.name, key=key):
                    self.assertEqual(
                        dict(re.findall(r"github\.com/([\w-]+/[\w-]+)/blob/([^/]+)/", messages[key])), locks
                    )


if __name__ == "__main__":
    unittest.main()
