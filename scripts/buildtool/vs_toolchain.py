#!/usr/bin/env python3
"""Pick the Visual Studio instance, CMake generator and CMake executable for a Windows build.

Visual Studio 2019 (16), 2022 (17) and 2026 (18, including Insiders/Preview channels) are accepted when they have the
C++ x64 tools. A build tree that was configured before keeps its generator and instance while that instance is still
installed, so an incremental build never switches compilers under the existing objects; a tree whose instance is gone
is reported as stale (the caller removes its CMake cache and the tree is configured again).

CMake must be 3.21+ (presets) and know the chosen generator (Visual Studio 18 2026 needs 4.2+). Candidates: cmake on
PATH, the repo-local copies under build/native-tools, the instance's own bundled CMake. When none fits, unpack the
SHA-256-pinned Windows wheel into build/native-tools/cmake-4. Setup's embedded Python has no pip.

    python vs_toolchain.py [--build-dir DIR ...] [--no-install] [--instance-only]

prints one JSON object: cmake, generator, instance (the CMAKE_GENERATOR_INSTANCE value), version, stale (build dirs
whose cache names another generator or instance). DRAKAN_VS_INSTANCE=<installation path> forces an instance.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from contextlib import redirect_stdout
from dataclasses import dataclass
from pathlib import Path

# The kit's embedded Python omits the script directory needed for the download helper.
sys.path.insert(0, str(Path(__file__).resolve().parent))

ROOT = Path(__file__).resolve().parents[2]
GENERATORS = {16: "Visual Studio 16 2019", 17: "Visual Studio 17 2022", 18: "Visual Studio 18 2026"}
# 2022 is the configuration CI and the release kit use; 2026 next, 2019 last.
PREFERENCE = (17, 18, 16)
MIN_CMAKE = {16: (3, 21), 17: (3, 21), 18: (4, 2)}
LOCAL_CMAKE = Path("build/native-tools/cmake-4")
CMAKE_EXE = Path("cmake/data/bin/cmake.exe")
VC_TOOLS = "Microsoft.VisualStudio.Component.VC.Tools.x86.x64"


@dataclass(frozen=True)
class Instance:
    path: str
    version: str
    prerelease: bool

    @property
    def major(self) -> int:
        return int(self.version.split(".")[0])

    @property
    def generator(self) -> str | None:
        return GENERATORS.get(self.major)

    @property
    def generator_instance(self) -> str:
        # CMake looks instances up through the Visual Studio setup API; it finds prerelease channels only with the
        # version named next to the path.
        path = self.path.replace("\\", "/")
        return f"{path},version={self.version}" if self.prerelease else path


def norm(path: str) -> str:
    # Windows paths compared the same on any host (the tests also run on Linux): one separator, no case, no trailing
    # separator.
    return path.split(",", maxsplit=1)[0].strip().replace("\\", "/").rstrip("/").lower()


def vswhere() -> Path:
    base = Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)"))
    return base / "Microsoft Visual Studio/Installer/vswhere.exe"


def installed() -> list[Instance]:
    exe = vswhere()
    if not exe.is_file():
        return []
    raw = subprocess.run(
        [str(exe), "-all", "-prerelease", "-products", "*", "-requires", VC_TOOLS, "-format", "json", "-utf8"],
        capture_output=True,
        text=True,
        encoding="utf-8",
        check=False,
    ).stdout
    found = []
    for item in json.loads(raw or "[]"):
        if item.get("isComplete", True) is False:
            continue
        found.append(Instance(item["installationPath"], item["installationVersion"], bool(item.get("isPrerelease"))))
    return [i for i in found if i.generator]


def cached(build_dir: Path) -> tuple[str, str] | None:
    """(generator, instance) recorded in an existing tree's CMakeCache.txt."""
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        return None
    text = cache.read_text(encoding="utf-8", errors="replace")
    gen = re.search(r"^CMAKE_GENERATOR:INTERNAL=(.*)$", text, re.M)
    # Passing -DCMAKE_GENERATOR_INSTANCE without a type can leave it UNINITIALIZED.
    inst = re.search(r"^CMAKE_GENERATOR_INSTANCE:[^=\r\n]+=(.*)$", text, re.M)
    return (gen.group(1).strip() if gen else "", inst.group(1).strip() if inst else "")


def choose(instances: list[Instance], caches: list[tuple[str, str]], override: str | None = None) -> Instance:
    if override:
        for i in instances:
            if norm(i.path) == norm(override):
                return i
        raise RuntimeError(f"DRAKAN_VS_INSTANCE={override} is not a Visual Studio instance with the C++ x64 tools")
    # Keep the compiler an existing tree was configured with.
    for gen, path in caches:
        for i in instances:
            if i.generator == gen and path and norm(i.path) == norm(path):
                return i
    for major in PREFERENCE:
        group = [i for i in instances if i.major == major]
        if group:
            # Stable channels before Insiders/Preview, then the newest.
            group.sort(key=lambda i: (i.prerelease, [-int(x) for x in re.findall(r"\d+", i.version)]))
            return group[0]
    raise RuntimeError(
        "No Visual Studio 2019, 2022 or 2026 instance has the C++ x64 tools "
        "(workload 'Desktop development with C++' or the Build Tools 'VCTools' workload)."
    )


def stale(build_dirs: list[Path], chosen: Instance) -> list[str]:
    out = []
    for d in build_dirs:
        c = cached(d)
        if c and (c[0] != chosen.generator or norm(c[1] or "") != norm(chosen.path)):
            out.append(str(d))
    return out


def cmake_version(exe: str | Path) -> tuple[int, ...] | None:
    try:
        text = subprocess.run([str(exe), "--version"], capture_output=True, text=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return None
    m = re.search(r"cmake version (\d+)\.(\d+)", text)
    return (int(m.group(1)), int(m.group(2))) if m else None


def candidates(instance: Instance, root: Path) -> list[Path]:
    out = []
    on_path = shutil.which("cmake")
    if on_path:
        out.append(Path(on_path))
    # Use the wheel's native executable, not a Python launcher. Prefer an existing 3.x copy when sufficient.
    out.append(root / "build/native-tools" / CMAKE_EXE)
    out.append(root / LOCAL_CMAKE / CMAKE_EXE)
    out.append(Path(instance.path) / "Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe")
    return out


def install_cmake(target: Path, need: tuple[int, int]) -> Path:
    import extras

    # Keep stdout exclusively for the toolchain JSON consumed by PowerShell.
    with redirect_stdout(sys.stderr):
        wheel = extras.download(extras.load_lock()["cmake"], target.parent)
    # An interrupted extraction must not leave a discoverable cmake.exe without its modules.
    target.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target) as temp:
        stage = Path(temp)
        extras.safe_extract_zip(wheel, stage)
        version = cmake_version(stage / CMAKE_EXE)
        if not version or version < need:
            raise RuntimeError(f"{wheel.name} did not provide a usable CMake")
        current = target / "cmake"
        previous = stage / "previous"
        if current.exists():
            current.rename(previous)
        try:
            (stage / "cmake").rename(current)
        except OSError:
            if previous.exists():
                previous.rename(current)
            raise
    return target / CMAKE_EXE


def find_cmake(instance: Instance, root: Path = ROOT, install: bool = True) -> str:
    need = MIN_CMAKE[instance.major]
    for exe in candidates(instance, root):
        if exe.is_file():
            version = cmake_version(exe)
            if version and version >= need:
                return str(exe)
    required = f"CMake {need[0]}.{need[1]}+"
    if not install:
        raise RuntimeError(f"{required} is required for {instance.generator}")
    try:
        return str(install_cmake(root / LOCAL_CMAKE, need))
    except (OSError, RuntimeError, zipfile.BadZipFile) as error:
        raise RuntimeError(
            f"Could not install CMake for {instance.generator}: {error}\n"
            f"Retry the build or install {required} on PATH and restart the builder."
        ) from error


def select(build_dirs: list[Path], root: Path = ROOT, install: bool = True, with_cmake: bool = True) -> dict:
    instances = installed()
    caches = [c for c in (cached(d) for d in build_dirs) if c]
    chosen = choose(instances, caches, os.environ.get("DRAKAN_VS_INSTANCE"))
    return {
        "cmake": find_cmake(chosen, root, install) if with_cmake else None,
        "generator": chosen.generator,
        "instance": chosen.generator_instance,
        "path": chosen.path,
        "version": chosen.version,
        "stale": stale(build_dirs, chosen),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build-dir", type=Path, action="append", default=[], help="an existing or future build tree")
    ap.add_argument("--no-install", action="store_true", help="fail instead of installing CMake from PyPI")
    ap.add_argument("--instance-only", action="store_true", help="choose the instance only (cmake is null)")
    args = ap.parse_args()
    try:
        print(json.dumps(select(args.build_dir, install=not args.no_install, with_cmake=not args.instance_only)))
    except RuntimeError as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
