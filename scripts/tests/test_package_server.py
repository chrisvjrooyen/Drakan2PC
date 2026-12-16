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
    def test_zip_holds_the_server_its_settings_readme_and_license(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "drakan_server.exe"
            exe.write_bytes(b"MZ stand-in")
            target = package_server.package(exe, Path(tmp) / "out", "v9.9.9")
            self.assertEqual(target.name, package_server.ZIP_NAME)
            with zipfile.ZipFile(target) as z:
                names = sorted(z.namelist())
                self.assertEqual(
                    names,
                    sorted(
                        [
                            f"DrakanServer/{package_server.EXE_NAME}",
                            "DrakanServer/server.ini",
                            "DrakanServer/README.txt",
                            "DrakanServer/LICENSE.txt",
                        ]
                    ),
                )
                self.assertEqual(z.read(f"DrakanServer/{package_server.EXE_NAME}"), b"MZ stand-in")
                readme = z.read("DrakanServer/README.txt").decode("utf-8")
                self.assertIn("Release v9.9.9.", readme)
                ini = z.read("DrakanServer/server.ini").decode("utf-8")
                for key in ("port", "mode", "level", "password", "ready-start", "log"):
                    self.assertRegex(ini, rf"(?m)^{key} =")

    def test_shipped_text_has_no_em_dashes(self):
        for name in ("server.ini", "README.txt"):
            text = (package_server.SERVER_DIR / name).read_text(encoding="utf-8")
            self.assertNotIn("—", text, name)


if __name__ == "__main__":
    unittest.main()
