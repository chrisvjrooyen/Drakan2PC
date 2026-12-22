#!/usr/bin/env python3
"""Download the parts of AMD's public FSR SDK (FidelityFX SDK) that the build needs, after the user accepts AMD's licence.

Neither the headers nor the signed DLLs are part of this project: each player downloads them from AMD's own repository
(github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK, pinned tag and SHA-256 in fsr.lock.json) onto their PC. Without
--accept-amd-license the script only prints the licence location and exits.

  fetch_fsr_sdk.py --accept-amd-license      # -> tools/fsr/ffx_sdk (Build-LocalGame.ps1 stages its DLLs)
"""

from __future__ import annotations

import argparse
import json
import shutil
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # the kit's Python leaves the script's folder out
from fetch_dlss_sdk import download, sha256

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
LOCK = HERE / "fsr.lock.json"
LICENCE = "docs/license.md"
RUNTIME_DLLS = tuple(f"signedbin/amd_fidelityfx_{part}_dx12.dll" for part in ("loader", "upscaler", "framegeneration"))
ACCEPTANCE = ".amd-license-accepted"


def load_lock() -> dict:
    return json.loads(LOCK.read_text(encoding="utf-8"))


def licence_url(lock: dict) -> str:
    return f"https://github.com/{lock['repository']}/blob/{lock['tag']}/{lock['root']}/{LICENCE}"


def base_url(lock: dict) -> str:
    return f"https://raw.githubusercontent.com/{lock['repository']}/{lock['tag']}/{lock['root']}/"


def fetch(lock: dict, destination: Path) -> None:
    """The files keep their places relative to each other: AMD's headers include one another by relative path."""
    destination.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="drakan-fsr-") as scratch:
        for relative, expected in sorted(lock["files"].items()):
            target = destination / relative
            if target.is_file() and sha256(target) == expected:
                continue
            print(f"  {relative}", flush=True)
            staged = Path(scratch) / Path(relative).name
            download(base_url(lock) + relative, staged)
            if sha256(staged) != expected:
                raise RuntimeError(f"{relative} from AMD does not match the SHA-256 pinned in {LOCK.name}")
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.move(str(staged), target)
    (destination / ACCEPTANCE).write_text(
        f"AMD FSR SDK licence accepted on {time.strftime('%Y-%m-%d')} for {lock['repository']} {lock['tag']}\n"
        f"{licence_url(lock)}\n",
        encoding="utf-8",
    )


def update_lock(lock: dict) -> None:
    """Maintainer helper: download the listed files at lock['tag'] and record their hashes."""
    with tempfile.TemporaryDirectory(prefix="drakan-fsr-") as scratch:
        for relative in sorted(lock["files"]):
            staged = Path(scratch) / "file"
            download(base_url(lock) + relative, staged)
            lock["files"][relative] = sha256(staged)
    LOCK.write_text(json.dumps(lock, indent=2) + "\n", encoding="utf-8", newline="\n")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--accept-amd-license", action="store_true", help="accept the AMD FSR SDK licence")
    parser.add_argument("--dest", type=Path, default=REPO / "tools" / "fsr" / "ffx_sdk")
    parser.add_argument("--update-lock", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    lock = load_lock()
    if args.update_lock:
        update_lock(lock)
        return 0
    if not args.accept_amd_license:
        print(
            "AMD FSR is optional and works on AMD, Intel and NVIDIA GPUs. The SDK is downloaded from AMD under the\n"
            f"AMD FSR SDK licence: {licence_url(lock)}\n"
            "Run again with --accept-amd-license to accept it and download the SDK."
        )
        return 2
    print(f"Downloading the AMD FSR SDK {lock['tag']} from github.com/{lock['repository']} ...", flush=True)
    try:
        fetch(lock, args.dest.resolve())
    except (OSError, RuntimeError) as error:
        print(f"FSR SDK download failed: {error}", file=sys.stderr)
        return 1
    print(f"FSR SDK ready in {args.dest}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
