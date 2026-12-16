"""The dedicated server's release zip (scripts/buildtool/package_server.py); a stand-in exe, no build."""

import importlib.util
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("package_server", ROOT / "scripts/buildtool/package_server.py")
package_server = importlib.util.module_from_spec(spec)
sys.modules["package_server"] = package_server
spec.loader.exec_module(package_server)


class PackageServerTests(unittest.TestCase):
    def check(self, linux: bool, exe_name: str, zip_name: str, extra: list[str]):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "drakan_server.exe"
            exe.write_bytes(b"MZ stand-in")
            window = Path(tmp) / "drakan_server_window.exe"
            window.write_bytes(b"MZ window")
            target = package_server.package(exe, Path(tmp) / "out", "v9.9.9", linux=linux, window=window)
            self.assertEqual(target.name, zip_name)
            with zipfile.ZipFile(target) as z:
                names = sorted(z.namelist())
                expected = [f"DrakanServer/{exe_name}", "DrakanServer/server.ini", "DrakanServer/README.txt"]
                expected += ["DrakanServer/LICENSE.txt"] + [f"DrakanServer/{n}" for n in extra]
                self.assertEqual(names, sorted(expected))
                if linux:
                    self.assertEqual(z.read(f"DrakanServer/{exe_name}"), b"MZ stand-in")
                else:  # the double-click program is the window build, the console build sits beside it
                    self.assertEqual(z.read("DrakanServer/DrakanServer.exe"), b"MZ window")
                    self.assertEqual(z.read("DrakanServer/DrakanServerConsole.exe"), b"MZ stand-in")
                readme = z.read("DrakanServer/README.txt").decode("utf-8")
                self.assertIn("Release v9.9.9.", readme)
                self.assertEqual("\r\n" in readme, not linux)
                ini = z.read("DrakanServer/server.ini").decode("utf-8")
                for key in ("port", "mode", "level", "password", "ready-start", "log"):
                    self.assertRegex(ini, rf"(?m)^{key} =")
                if linux:  # the server keeps its execute bit through unzip
                    info = z.getinfo(f"DrakanServer/{exe_name}")
                    self.assertEqual(info.create_system, 3)
                    self.assertEqual((info.external_attr >> 16) & 0o777, 0o755)

    def test_windows_zip_holds_the_server_its_settings_readme_and_license(self):
        self.check(False, "DrakanServer.exe", "DrakanServer-win64.zip", ["DrakanServerConsole.exe"])

    def test_linux_zip_holds_an_executable_server_and_its_service_unit(self):
        self.check(True, "DrakanServer", "DrakanServer-linux-x64.zip", ["drakan-server.service"])

    def test_shipped_text_has_no_em_dashes(self):
        for name in ("server.ini", "README.txt", "drakan-server.service"):
            text = (package_server.SERVER_DIR / name).read_text(encoding="utf-8")
            self.assertNotIn("—", text, name)


if __name__ == "__main__":
    unittest.main()
