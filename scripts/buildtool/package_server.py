#!/usr/bin/env python3
"""Build the dedicated server and pack it as its own release download.

    python scripts/buildtool/package_server.py [--work-dir build/server-release] [--output-directory build/release]
                                               [--release-tag v1.2.3] [--exe PATH [--window-exe PATH]] [--jobs 8]

Configures runtime/net on its own (no ISO, no recompiler, no game), builds the `drakan_server` target (and on Windows
`drakan_server_window`) in Release with
the static C++ runtime (the exe runs without a Visual C++ redistributable; on Linux libstdc++ and libgcc are linked in,
so only glibc 2.35 or newer is needed), checks that it starts, and writes DrakanServer-win64.zip on Windows or
DrakanServer-linux-x64.zip on Linux with:

    DrakanServer/DrakanServer.exe   Windows: the server window (drakan_server_window, a GUI program, so Explorer
                                    opens it without a console window)
    DrakanServer/DrakanServerConsole.exe   Windows: the same server for terminals, scripts and services (drakan_server)
    DrakanServer/DrakanServer       Linux: the server (drakan_server), console and --headless, mode 755
    DrakanServer/server.ini         commented default settings (runtime/net/server/server.ini)
    DrakanServer/README.txt         how to run it and join it (runtime/net/server/README.txt)
    DrakanServer/LICENSE.txt        GPL-3.0
    DrakanServer/drakan-server.service   Linux only: a systemd unit to run it as a service

Both servers speak the same protocol: Windows and Linux players join either one.

`--exe` (and on Windows `--window-exe`) packs already built servers instead of building. Windows uses vs_toolchain.py to find Visual Studio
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
            *([] if WINDOWS else ["-DCMAKE_EXE_LINKER_FLAGS=-static-libstdc++ -static-libgcc -s"]),
        ]
    )
    targets = ["drakan_server", "drakan_server_window"] if WINDOWS else ["drakan_server"]
    run([cmake, "--build", tree, "--config", "Release", "--target", *targets, "--parallel", str(jobs)])
    for exe in (tree / "Release" / "drakan_server.exe", tree / "drakan_server.exe", tree / "drakan_server"):
        if exe.is_file():
            return exe
    raise SystemExit(f"drakan_server was not built under {tree}")


def hardened(exes: list[Path]) -> None:
    """Every shipped program has the exploit mitigations of cmake/CompilerOptions.cmake (check_hardening.py)."""
    from check_hardening import SERVER_ELF, SERVER_PE, mitigations

    for exe in exes:
        kind, found = mitigations(exe)
        missing = [k for k in (SERVER_PE if kind == "pe" else SERVER_ELF) if not found[k]]
        print(f"{exe.name}: " + "  ".join(f"{k}={'yes' if v else 'NO'}" for k, v in found.items()), flush=True)
        if missing:
            raise SystemExit(f"{exe} lacks the mitigations {', '.join(missing)}")


def window_exe(console_exe: Path) -> Path:
    """The window build next to the console build (Windows)."""
    exe = console_exe.with_name("drakan_server_window.exe")
    if not exe.is_file():
        raise SystemExit(f"drakan_server_window was not built next to {console_exe}")
    return exe


def smoke(exe: Path) -> None:
    """The exe starts, prints its usage and accepts the shipped server.ini's keys."""
    result = subprocess.run([str(exe), "--help"], capture_output=True, text=True, timeout=30)
    if result.returncode != 0 or "server.ini" not in result.stdout:
        raise SystemExit(f"{exe} --help failed ({result.returncode}): {result.stdout}{result.stderr}")


def package(exe: Path, out_dir: Path, tag: str, linux: bool = not WINDOWS, window: Path | None = None) -> Path:
    """`exe` is the console server; on Windows `window` is the window build shipped as DrakanServer.exe."""
    if not linux and window is None:
        raise ValueError("the Windows zip needs the window build")
    out_dir.mkdir(parents=True, exist_ok=True)
    target = out_dir / ("DrakanServer-linux-x64.zip" if linux else "DrakanServer-win64.zip")
    readme = (SERVER_DIR / "README.txt").read_text(encoding="utf-8")
    if tag:
        readme = readme.replace("\n\n", f"\n\nRelease {tag}.\n\n", 1)
    if target.exists():
        target.unlink()

    def add(name: str, data: bytes, mode: int = 0o644) -> None:
        info = zipfile.ZipInfo(f"DrakanServer/{name}", date_time=(2026, 1, 1, 0, 0, 0))
        info.compress_type = zipfile.ZIP_DEFLATED
        if linux:  # unzip and the file managers keep Unix permissions only from a Unix-made entry
            info.create_system = 3
            info.external_attr = (0o100000 | mode) << 16
        z.writestr(info, data)

    with zipfile.ZipFile(target, "w") as z:
        if linux:
            add("DrakanServer", exe.read_bytes(), 0o755)
        else:
            add("DrakanServer.exe", window.read_bytes())
            add("DrakanServerConsole.exe", exe.read_bytes())
        add("server.ini", (SERVER_DIR / "server.ini").read_bytes())
        add("README.txt", (readme if linux else readme.replace("\n", "\r\n")).encode("utf-8"))
        add("LICENSE.txt", (ROOT / "LICENSE").read_bytes())
        if linux:
            add("drakan-server.service", (SERVER_DIR / "drakan-server.service").read_bytes())
    print(f"wrote {target} ({target.stat().st_size // 1024} KiB)")
    return target


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--work-dir", type=Path, default=ROOT / "build" / "server-release")
    ap.add_argument("--output-directory", type=Path, default=ROOT / "build" / "release")
    ap.add_argument("--release-tag", default="")
    ap.add_argument("--exe", type=Path, help="pack this drakan_server build instead of building one")
    ap.add_argument("--window-exe", type=Path, help="Windows: the drakan_server_window build to pack with --exe")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    a = ap.parse_args()
    exe = a.exe if a.exe else build(a.work_dir.resolve(), a.jobs)
    if not exe.is_file():
        raise SystemExit(f"missing {exe}")
    window = None
    if WINDOWS:
        window = a.window_exe if a.window_exe else window_exe(exe)
        smoke(window)
    smoke(exe)
    hardened([exe] + ([window] if window else []))
    package(exe, a.output_directory.resolve(), a.release_tag, window=window)
    return 0


if __name__ == "__main__":
    sys.exit(main())
