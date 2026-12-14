"""Visual Studio instance and generator choice for the Windows build (scripts/buildtool/vs_toolchain.py)."""

import hashlib
import importlib.util
import io
import sys
import tempfile
import unittest
import zipfile
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("vs_toolchain", REPO / "scripts/buildtool/vs_toolchain.py")
vs = importlib.util.module_from_spec(spec)
sys.modules["vs_toolchain"] = vs  # dataclasses look their module up
spec.loader.exec_module(vs)

VS2019 = vs.Instance(r"C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools", "16.11.37903.5", False)
VS2022 = vs.Instance(r"C:\Program Files\Microsoft Visual Studio\2022\Community", "17.14.36301.6", False)
VS2022_PREVIEW = vs.Instance(r"C:\Program Files\Microsoft Visual Studio\2022\Preview", "17.15.1.0", True)
INSIDERS = vs.Instance(r"C:\Program Files\Microsoft Visual Studio\18\Insiders", "18.13.12412.241", True)


def cache(folder, generator, instance, instance_type="INTERNAL"):
    Path(folder, "CMakeCache.txt").write_text(
        f"CMAKE_GENERATOR:INTERNAL={generator}\nCMAKE_GENERATOR_INSTANCE:{instance_type}={instance}\n",
        encoding="utf-8",
    )


class ChooseTests(unittest.TestCase):
    def test_generators(self):
        self.assertEqual(VS2019.generator, "Visual Studio 16 2019")
        self.assertEqual(VS2022.generator, "Visual Studio 17 2022")
        self.assertEqual(INSIDERS.generator, "Visual Studio 18 2026")
        self.assertIsNone(vs.Instance("C:/VS/2017", "15.9.1.0", False).generator)

    def test_prefers_2022_then_2026_then_2019(self):
        self.assertEqual(vs.choose([VS2019, INSIDERS, VS2022], []), VS2022)
        self.assertEqual(vs.choose([VS2019, INSIDERS], []), INSIDERS)
        self.assertEqual(vs.choose([VS2019], []), VS2019)

    def test_stable_channel_before_preview(self):
        self.assertEqual(vs.choose([VS2022_PREVIEW, VS2022], []), VS2022)

    def test_existing_tree_keeps_its_instance(self):
        caches = [("Visual Studio 16 2019", "C:/Program Files (x86)/Microsoft Visual Studio/2019/BuildTools")]
        self.assertEqual(vs.choose([VS2022, VS2019], caches), VS2019)

    def test_tree_keeps_instance_passed_as_an_untyped_cmake_option(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            cache(folder, VS2019.generator, VS2019.generator_instance, "UNINITIALIZED")
            self.assertEqual(vs.choose([VS2022, VS2019], [vs.cached(folder)]), VS2019)
            self.assertEqual(vs.stale([folder], VS2019), [])

    def test_tree_of_a_removed_instance_is_stale(self):
        with tempfile.TemporaryDirectory() as temp:
            cache(temp, "Visual Studio 17 2022", "C:/Program Files/Microsoft Visual Studio/2022/BuildTools")
            chosen = vs.choose([VS2019, INSIDERS], [vs.cached(Path(temp))])
            self.assertEqual(chosen, INSIDERS)
            self.assertEqual(vs.stale([Path(temp)], chosen), [temp])
            self.assertEqual(vs.stale([Path(temp) / "missing"], chosen), [])

    def test_prerelease_instance_names_its_version(self):
        self.assertEqual(
            INSIDERS.generator_instance, "C:/Program Files/Microsoft Visual Studio/18/Insiders,version=18.13.12412.241"
        )
        self.assertEqual(VS2019.generator_instance, "C:/Program Files (x86)/Microsoft Visual Studio/2019/BuildTools")
        with tempfile.TemporaryDirectory() as temp:
            cache(temp, INSIDERS.generator, INSIDERS.generator_instance)
            self.assertEqual(vs.stale([Path(temp)], INSIDERS), [])

    def test_override_and_missing_toolchain(self):
        self.assertEqual(vs.choose([VS2022, VS2019], [], VS2019.path.lower() + "\\"), VS2019)
        with self.assertRaises(RuntimeError):
            vs.choose([VS2022], [], "C:/elsewhere")
        with self.assertRaises(RuntimeError):
            vs.choose([], [])

    def test_vs2026_needs_cmake_4_2(self):
        self.assertEqual(vs.MIN_CMAKE[18], (4, 2))
        self.assertEqual(vs.MIN_CMAKE[16], (3, 21))


class CMakeTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.instance = vs.Instance(str(self.root / "Visual Studio"), INSIDERS.version, False)
        self.exe = self.root / vs.LOCAL_CMAKE / "cmake/data/bin/cmake.exe"
        self.enterContext(mock.patch.object(vs.shutil, "which", return_value=None))
        self.stderr = self.enterContext(redirect_stderr(io.StringIO()))
        self.stdout = self.enterContext(redirect_stdout(io.StringIO()))
        wheel = io.BytesIO()
        with zipfile.ZipFile(wheel, "w") as archive:
            archive.writestr("cmake/data/bin/cmake.exe", b"new")
            archive.writestr("cmake/data/share/module.cmake", b"module")
        spec = {"url": "https://example.invalid/cmake.whl", "sha256": hashlib.sha256(wheel.getvalue()).hexdigest()}
        self.enterContext(mock.patch("extras.load_lock", return_value={"cmake": spec}))
        wheel.seek(0)
        self.urlopen = self.enterContext(mock.patch("urllib.request.urlopen", return_value=wheel))

    def test_missing_cmake_unpacks_wheel_without_pip_and_reuses_install(self):
        def version(command, **kwargs):
            exe, flag = command
            self.assertEqual(flag, "--version")
            self.assertEqual(Path(exe).read_bytes(), b"new")
            return mock.Mock(stdout="cmake version 4.2.3")

        with mock.patch.object(vs.subprocess, "run", side_effect=version):
            self.assertEqual(vs.find_cmake(self.instance, self.root), str(self.exe))
            self.assertEqual(vs.find_cmake(self.instance, self.root, install=False), str(self.exe))
        self.assertEqual((self.exe.parents[1] / "share/module.cmake").read_bytes(), b"module")
        self.urlopen.assert_called_once()
        self.assertIn("Downloading", self.stderr.getvalue())
        self.assertEqual(self.stdout.getvalue(), "")

    def test_no_install_does_not_download(self):
        with self.assertRaisesRegex(RuntimeError, r"CMake 4\.2\+ is required"):
            vs.find_cmake(self.instance, self.root, install=False)
        self.urlopen.assert_not_called()

    def test_bad_digest_is_rejected_before_running_cmake(self):
        self.urlopen.return_value = io.BytesIO(b"wrong archive")
        with mock.patch.object(vs.subprocess, "run") as run, self.assertRaisesRegex(RuntimeError, "SHA-256"):
            vs.find_cmake(self.instance, self.root)
        run.assert_not_called()
        self.assertFalse(self.exe.exists())

    def test_unusable_wheel_preserves_existing_install(self):
        self.exe.parent.mkdir(parents=True)
        self.exe.write_bytes(b"old")
        with mock.patch.object(vs, "cmake_version", return_value=(4, 1)), self.assertRaisesRegex(RuntimeError, "PATH"):
            vs.find_cmake(self.instance, self.root)
        self.assertEqual(self.exe.read_bytes(), b"old")


if __name__ == "__main__":
    unittest.main()
