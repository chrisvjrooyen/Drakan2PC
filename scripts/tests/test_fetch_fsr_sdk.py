"""Opt-in AMD FSR SDK download: lock contents, licence gate and hash check (no network)."""

import contextlib
import hashlib
import io
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "buildtool"))
import fetch_fsr_sdk


class FsrSdkLockTests(unittest.TestCase):
    def test_lock_pins_everything_the_build_needs(self):
        lock = fetch_fsr_sdk.load_lock()
        self.assertEqual(lock["repository"], "GPUOpen-LibrariesAndSDKs/FidelityFX-SDK")
        self.assertRegex(lock["tag"], r"^v\d+\.\d+\.\d+$")
        for required in (
            fetch_fsr_sdk.LICENCE,
            "api/include/ffx_api.h",
            "api/include/dx12/ffx_api_dx12.h",
            "upscalers/include/ffx_upscale.h",
            "framegeneration/include/ffx_framegeneration.h",
            "framegeneration/include/dx12/ffx_api_framegeneration_dx12.h",
            *fetch_fsr_sdk.RUNTIME_DLLS,
        ):
            self.assertIn(required, lock["files"])
        for digest in lock["files"].values():
            self.assertRegex(digest, r"^[0-9a-f]{64}$")

    def test_nothing_is_downloaded_without_accepting_the_licence(self):
        with (
            mock.patch.object(sys, "argv", ["fetch_fsr_sdk.py"]),
            mock.patch.object(fetch_fsr_sdk, "download") as download,
            contextlib.redirect_stdout(io.StringIO()) as output,
        ):
            self.assertEqual(fetch_fsr_sdk.main(), 2)
        download.assert_not_called()
        self.assertIn(fetch_fsr_sdk.LICENCE, output.getvalue())

    def test_a_file_that_does_not_match_its_pin_is_not_installed(self):
        lock = {"repository": "r", "tag": "t", "root": "k", "files": {"signedbin/a.dll": "0" * 64}}
        with (
            tempfile.TemporaryDirectory() as folder,
            mock.patch.object(fetch_fsr_sdk, "download", lambda url, target: target.write_bytes(b"other")),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            with self.assertRaisesRegex(RuntimeError, "does not match"):
                fetch_fsr_sdk.fetch(lock, Path(folder))
            self.assertEqual([p for p in Path(folder).rglob("*") if p.is_file()], [])

            lock["files"]["signedbin/a.dll"] = hashlib.sha256(b"other").hexdigest()
            fetch_fsr_sdk.fetch(lock, Path(folder))
            self.assertEqual((Path(folder) / "signedbin/a.dll").read_bytes(), b"other")
            self.assertTrue((Path(folder) / fetch_fsr_sdk.ACCEPTANCE).is_file())


if __name__ == "__main__":
    unittest.main()
