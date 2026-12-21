import hashlib
import io
import os
import ssl
import sys
import tarfile
import tempfile
import unittest
import urllib.error
import zipfile
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "buildtool"))
import android_toolchain as tools
import build_android


class AndroidBuildProfileTests(unittest.TestCase):
    def test_x86_64_uses_its_own_cache_library_and_package(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp).resolve()
            iso = work / "game.iso"
            iso.touch()
            with (
                patch.object(
                    sys, "argv", ["build_android.py", "--work-dir", str(work), "--iso", str(iso), "--abi", "x86_64"]
                ),
                patch.object(build_android, "read_verified_boot", return_value=("usa", {}, b"")),
                patch.object(build_android, "prepared_region", return_value=("usa", {})),
                patch.object(build_android, "resolve_toolchain", return_value=(work, work)),
                patch.object(build_android, "run") as run,
                patch.object(build_android, "compile_launcher"),
                patch.object(build_android, "package") as package,
            ):
                build_android.main()
            configure = run.call_args_list[0].args
            self.assertIn("-DANDROID_ABI=x86_64", configure)
            self.assertIn(work / "runtime-build-android-x86_64", configure)
            self.assertIn(f"-DPS2X_OUTPUT_DIR={work / 'bin-android-x86_64'}", configure)
            self.assertEqual(package.call_args.args[-1], "x86_64")

    def test_cmake_and_packaging_use_the_verified_disc_profile(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp).resolve()
            iso = work / "game.iso"
            iso.touch()
            for region in ("pal", "usa"):
                with (
                    self.subTest(region=region),
                    patch.object(sys, "argv", ["build_android.py", "--work-dir", str(work), "--iso", str(iso)]),
                    patch.object(build_android, "read_verified_boot", return_value=(region, {}, b"")),
                    patch.object(build_android, "prepared_region", return_value=(region, {})) as prepared,
                    patch.object(build_android, "resolve_toolchain", return_value=(work, work)),
                    patch.object(build_android, "run") as run,
                    patch.object(build_android, "compile_launcher") as launcher,
                    patch.object(build_android, "package") as package,
                ):
                    build_android.main()
                prepared.assert_called_once_with(work, region)
                self.assertIn(f"-DDRAKAN_GAME_REGION={region}", run.call_args_list[0].args)
                self.assertEqual(launcher.call_args.args[3], region)
                self.assertEqual(package.call_args.args[4], iso)
                self.assertEqual(package.call_args.args[-1], "arm64-v8a")


class AndroidToolchainTests(unittest.TestCase):
    @staticmethod
    def fake_packages(sdk):
        for files in tools.package_files(35, "35", "3.22", "28").values():
            for name in files:
                file = sdk / name
                file.parent.mkdir(parents=True, exist_ok=True)
                file.touch()

    def test_configured_tools_are_reused_without_writes_or_downloads(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            sdk = root / "configured"
            self.fake_packages(sdk)
            work = root / "build"
            with (
                # Clearing and restoring the process environment loses empty variables on Windows.
                patch.object(os, "environ", {"JAVA_HOME": temp, "ANDROID_SDK_ROOT": str(sdk)}),
                patch.object(tools, "jdk_ready", return_value=True),
                patch.object(tools, "download_tree") as download,
            ):
                self.assertEqual(tools.resolve_toolchain(work, 35, "35", "3.22", "28"), (sdk, root / "bin"))
            download.assert_not_called()
            self.assertFalse(work.exists())
            self.assertFalse((root / "build-toolchain").exists())

    def test_packages_are_installed_in_app_cache_using_interactive_stdin(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            work = root / "build"
            sdk = root / "build-toolchain/sdk"

            def sdkmanager(*args, **kwargs):
                self.assertNotIn("stdin", kwargs)
                self.assertNotIn("input", kwargs)
                self.fake_packages(sdk)

            with (
                patch.object(os, "environ", {"JAVA_HOME": temp}),
                patch.object(tools.platform, "system", return_value="Windows" if os.name == "nt" else "Linux"),
                patch.object(tools.platform, "machine", return_value="AMD64"),
                patch.object(tools, "cache_directory", return_value=sdk.parent),
                patch.object(tools, "jdk_ready", return_value=True),
                patch.object(tools, "download_tree"),
                patch.object(tools.subprocess, "run", side_effect=sdkmanager),
            ):
                self.assertEqual(tools.resolve_toolchain(work, 35, "35", "3.22", "28"), (sdk, root / "bin"))
            self.assertFalse(work.exists())

    def test_declined_or_unavailable_licenses_do_not_report_success(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            cache = root / "build-toolchain"
            with (
                patch.object(os, "environ", {"JAVA_HOME": temp}),
                patch.object(tools.platform, "system", return_value="Windows" if os.name == "nt" else "Linux"),
                patch.object(tools.platform, "machine", return_value="AMD64"),
                patch.object(tools, "cache_directory", return_value=cache),
                patch.object(tools, "jdk_ready", return_value=True),
                patch.object(tools, "download_tree"),
                patch.object(tools.subprocess, "run"),
            ):
                with self.assertRaisesRegex(RuntimeError, "license declined"):
                    tools.resolve_toolchain(root / "build", 35, "35", "3.22", "28")
            self.assertFalse((cache / ".setup-lock").exists())

    def test_archive_requires_checksum_and_rejects_path_traversal(self):
        for member, mode in [("kit/bin/tool", "valid"), ("kit/bin/tool", "bad checksum"), ("../outside", "bad path")]:
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                data = io.BytesIO()
                with zipfile.ZipFile(data, "w") as archive:
                    archive.writestr(member, b"tool")
                digest = hashlib.sha256(data.getvalue()).hexdigest() if mode != "bad checksum" else "0" * 64
                out = root / "cache"
                with patch.object(tools.urllib.request, "urlopen", return_value=io.BytesIO(data.getvalue())):
                    if mode == "valid":
                        tools.download_tree("https://example.invalid", digest, "zip", out, Path("bin/tool"))
                        self.assertEqual((out / "bin/tool").read_bytes(), b"tool")
                    else:
                        with self.assertRaises((ValueError, RuntimeError)):
                            tools.download_tree("https://example.invalid", digest, "zip", out, Path("bin/tool"))
                        self.assertFalse(out.exists())
                        self.assertFalse((root / "outside").exists())

    @unittest.skipIf(os.name == "nt", "Windows symlink creation needs additional privileges")
    def test_safe_internal_tar_links_are_allowed_but_external_links_are_rejected(self):
        for link in ("tool", "../../outside"):
            with self.subTest(link=link), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                archive = root / "jdk.tar.gz"
                out = root / "extracted"
                out.mkdir()
                with tarfile.open(archive, "w:gz") as bundle:
                    binary = tarfile.TarInfo("kit/tool")
                    binary.size = 4
                    bundle.addfile(binary, io.BytesIO(b"tool"))
                    alias = tarfile.TarInfo("kit/alias")
                    alias.type = tarfile.SYMTYPE
                    alias.linkname = link
                    bundle.addfile(alias)
                if link == "tool":
                    tools.unpack(archive, out, "tar.gz")
                    self.assertEqual((out / "kit/alias").read_bytes(), b"tool")
                else:
                    with self.assertRaises(tarfile.FilterError):
                        tools.unpack(archive, out, "tar.gz")
                    self.assertFalse((out / "kit/alias").exists())

    def test_windows_certificate_fallback_requires_system_curl_and_https(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            curl = root / "System32/curl.exe"
            curl.parent.mkdir()
            curl.touch()
            url = "https://example.invalid/archive"
            archive = root / "download"
            cert_error = urllib.error.URLError(ssl.SSLCertVerificationError("test"))
            with (
                patch.object(os, "environ", {**os.environ, "SystemRoot": temp}),
                patch.object(tools.platform, "system", return_value="Windows"),
                patch.object(tools.urllib.request, "urlopen", side_effect=cert_error),
                patch.object(tools.subprocess, "run") as run,
            ):
                tools.download_archive(url, archive)
            command = run.call_args.args[0]
            self.assertEqual(command[:2], [curl, "--disable"])
            for flag in ("--proto", "--proto-redir"):
                self.assertEqual(command[command.index(flag) + 1], "=https")
            self.assertNotIn("--insecure", command)
            self.assertEqual(command[-1], url)
            self.assertTrue(run.call_args.kwargs["check"])

    def test_long_windows_paths_use_short_absolute_profile_cache(self):
        # This test only resolves paths. The sandbox's real temporary directory may already exceed the SDK limit.
        root = Path(Path.cwd().anchor) / "drakan-test"
        short = root / "build"
        deep = root / ("nested" * 20) / "build"
        with patch.object(os, "environ", {**os.environ, "LOCALAPPDATA": str(root)}):
            self.assertEqual(tools.cache_directory(short, "windows"), Path(str(short) + "-toolchain"))
            self.assertEqual(tools.cache_directory(deep, "windows"), root / "DrakanPC/android-toolchain")
            self.assertEqual(tools.cache_directory(deep, "linux"), Path(str(deep) + "-toolchain"))
        with patch.object(os, "environ", {**os.environ, "LOCALAPPDATA": "relative-only"}):
            with self.assertRaisesRegex(RuntimeError, "shorter Drakan Builder installation folder"):
                tools.cache_directory(deep, "windows")

    def test_windows_staging_paths_support_local_and_unc_names(self):
        self.assertEqual(tools.extended_windows_path(r"C:\cache"), r"\\?\C:\cache")
        self.assertEqual(tools.extended_windows_path(r"\\server\share"), r"\\?\UNC\server\share")
        self.assertEqual(tools.extended_windows_path(r"\\?\C:\cache"), r"\\?\C:\cache")
