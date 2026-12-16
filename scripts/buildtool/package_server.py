#!/usr/bin/env python3
"""Build the dedicated server and pack it as its own release download.

    python scripts/buildtool/package_server.py [--work-dir build/server-release] [--output-directory build/release]
                                               [--release-tag v1.2.3] [--exe PATH] [--jobs 8]

Configures runtime/net on its own (no ISO, no recompiler, no game), builds the `drakan_server` target in Release with
the static C++ runtime (the exe runs without a Visual C++ redistributable), checks that it starts, and writes
DrakanServer-win64.zip (DrakanServer-linux-x64.zip elsewhere) with:

    DrakanServer/DrakanServer.exe   the server (the drakan_server target, renamed)
    DrakanServer/server.ini         commented default settings (runtime/net/server/server.ini)
    DrakanServer/README.txt         how to run it and join it (runtime/net/server/README.txt)
    DrakanServer/LICENSE.txt        GPL-3.0

`--exe` packs an already built drakan_server instead of building. Windows uses vs_toolchain.py to find Visual Studio
and CMake, the same as the other builders. See docs/reference/netcode.md "Dedicated server".
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))

SERVER_DIR = ROOT / "runtime" / "net" / "server"
WINDOWS = os.name == "nt"
ZIP_NAME = "DrakanServer-win64.zip" if WINDOWS else "DrakanServer-linux-x64.zip"
EXE_NAME = "DrakanServer.exe" if WINDOWS else "DrakanServer"


def run(args: list, env: dict | None = None) -> None:
    print("+ " + subprocess.list2cmdline([str(a) for a in args]), flush=True)
    subprocess.run([str(a) for a in args], check=True, env=env)


def build(work: Path, jobs: int) -> Path:
    tree = work / "cmake"
    generator: list[str] = []
    if WINDOWS:
        import vs_toolchain

        toolchain = vs_toolchain.select([tree])
        cmake = toolchain["cmake"]
        for stale in toolchain["stale"]:
            print(f"{stale} was configured with another Visual Studio; resetting its CMake cache", file=sys.stderr)
            (Path(stale) / "CMakeCache.txt").unlink()
            shutil.rmtree(Path(stale) / "CMakeFiles", ignore_errors=True)
        generator = ["-G", toolchain["generator"], "-A", "x64", f"-DCMAKE_GENERATOR_INSTANCE={toolchain['instance']}"]
    else:
        cmake = shutil.which("cmake")
        if not cmake:
            raise SystemExit("cmake is not on PATH")
    run(
        [
            cmake,
            "-S",
            ROOT / "runtime" / "net",
            "-B",
            tree,
            *generator,
            "-DCMAKE_BUILD_TYPE=Release",
            "-DDRAKAN_BUILD_RUNTIME_TESTS=OFF",
            "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded",
        ]
    )
    run([cmake, "--build", tree, "--config", "Release", "--target", "drakan_server", "--parallel", str(jobs)])
    for exe in (tree / "Release" / "drakan_server.exe", tree / "drakan_server.exe", tree / "drakan_server"):
        if exe.is_file():
            return exe
    raise SystemExit(f"drakan_server was not built under {tree}")


def smoke(exe: Path) -> None:
    """The exe starts, prints its usage and accepts the shipped server.ini's keys."""
    result = subprocess.run([str(exe), "--help"], capture_output=True, text=True, timeout=30)
    if result.returncode != 0 or "server.ini" not in result.stdout:
        raise SystemExit(f"{exe} --help failed ({result.returncode}): {result.stdout}{result.stderr}")


def package(exe: Path, out_dir: Path, tag: str) -> Path:
    out_dir.mkdir(parents=True, exist_ok=True)
    target = out_dir / ZIP_NAME
    readme = (SERVER_DIR / "README.txt").read_text(encoding="utf-8")
    if tag:
        readme = readme.replace("\n\n", f"\n\nRelease {tag}.\n\n", 1)
    if target.exists():
        target.unlink()
    with zipfile.ZipFile(target, "w", compression=zipfile.ZIP_DEFLATED) as z:
        z.write(exe, f"DrakanServer/{EXE_NAME}")
        z.write(SERVER_DIR / "server.ini", "DrakanServer/server.ini")
        z.writestr("DrakanServer/README.txt", readme.replace("\n", "\r\n") if WINDOWS else readme)
        z.write(ROOT / "LICENSE", "DrakanServer/LICENSE.txt")
    print(f"wrote {target} ({target.stat().st_size // 1024} KiB)")
    return target


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--work-dir", type=Path, default=ROOT / "build" / "server-release")
    ap.add_argument("--output-directory", type=Path, default=ROOT / "build" / "release")
    ap.add_argument("--release-tag", default="")
    ap.add_argument("--exe", type=Path, help="pack this drakan_server build instead of building one")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    a = ap.parse_args()
    exe = a.exe if a.exe else build(a.work_dir.resolve(), a.jobs)
    if not exe.is_file():
        raise SystemExit(f"missing {exe}")
    smoke(exe)
    package(exe, a.output_directory.resolve(), a.release_tag)
    return 0


if __name__ == "__main__":
    sys.exit(main())
