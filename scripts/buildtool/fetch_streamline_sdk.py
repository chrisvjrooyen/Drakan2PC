#!/usr/bin/env python3
"""Download the parts of NVIDIA's public Streamline SDK that DLSS Frame Generation needs, after the user accepts the
licences in it.

Neither the headers nor the signed DLLs are part of this project: each player downloads them from NVIDIA's own release
(github.com/NVIDIA-RTX/Streamline, pinned tag and SHA-256 in streamline.lock.json) onto their PC. Without
--accept-nvidia-license the script only prints the licence locations and exits.

  fetch_streamline_sdk.py --accept-nvidia-license   # -> tools/dlss/streamline (Build-LocalGame.ps1 stages its DLLs)
"""

from __future__ import annotations

import argparse
import json
import shutil
import sys
import tempfile
import time
import zipfile
from pathlib import Path, PurePosixPath

sys.path.insert(0, str(Path(__file__).resolve().parent))  # the kit's Python leaves the script's folder out
from fetch_dlss_sdk import download, sha256

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
LOCK = HERE / "streamline.lock.json"
ACCEPTANCE = ".nvidia-license-accepted"
SCRATCH = ".streamline-download-"


def load_lock() -> dict:
    return json.loads(LOCK.read_text(encoding="utf-8"))


def page_url(lock: dict) -> str:
    return f"https://github.com/{lock['repository']}/tree/{lock['tag']}"


def archive_url(lock: dict) -> str:
    return f"https://github.com/{lock['repository']}/releases/download/{lock['tag']}/{lock['archive']}"


def wanted(lock: dict, name: str) -> bool:
    """A listed file, or a file inside a listed folder (an entry that ends with a slash)."""
    if name.endswith("/") or name.startswith("/") or ".." in PurePosixPath(name).parts:
        return False
    return any(name == entry or (entry.endswith("/") and name.startswith(entry)) for entry in lock["files"])


def ready(lock: dict, destination: Path) -> bool:
    """The pinned release is there and complete, so a rebuild or update has nothing to download."""
    try:
        accepted = (destination / ACCEPTANCE).read_text(encoding="utf-8").split()
    except OSError:
        return False
    return lock["tag"] in accepted and all((destination / entry).exists() for entry in lock["files"])


def fetch(lock: dict, destination: Path) -> None:
    """Everything is unpacked beside its place first and then moved there, so an interrupted download or a full disk
    never leaves half an SDK for the build to trip over."""
    destination.parent.mkdir(parents=True, exist_ok=True)
    for leftover in destination.parent.glob(f"{SCRATCH}*"):  # a build window closed during an earlier download
        shutil.rmtree(leftover, ignore_errors=True)
    with tempfile.TemporaryDirectory(prefix=SCRATCH, dir=destination.parent) as scratch:
        archive = Path(scratch) / "sdk.zip"
        download(archive_url(lock), archive)
        if sha256(archive) != lock["sha256"]:
            raise RuntimeError(f"{lock['archive']} from NVIDIA does not match the SHA-256 pinned in {LOCK.name}")
        with zipfile.ZipFile(archive) as sdk:
            names = [name for name in sdk.namelist() if wanted(lock, name)]
            missing = [e for e in lock["files"] if not any(n == e or n.startswith(e) for n in names)]
            if missing:
                raise RuntimeError(f"{lock['archive']} lacks {', '.join(missing)}")
            staged = Path(scratch) / "sdk"
            for name in names:
                target = staged / name
                target.parent.mkdir(parents=True, exist_ok=True)
                with sdk.open(name) as source, target.open("wb") as output:
                    shutil.copyfileobj(source, output)
        for name in sorted(names):  # bin/ before include/, whose sl_dlss_g.h tells the build that the SDK is there
            (destination / name).parent.mkdir(parents=True, exist_ok=True)
            (staged / name).replace(destination / name)
    (destination / ACCEPTANCE).write_text(
        f"NVIDIA Streamline SDK licences accepted on {time.strftime('%Y-%m-%d')} for {lock['repository']} "
        f"{lock['tag']}\n{page_url(lock)}\n",
        encoding="utf-8",
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--accept-nvidia-license", action="store_true", help="accept the licences of the SDK")
    parser.add_argument("--dest", type=Path, default=REPO / "tools" / "dlss" / "streamline")
    args = parser.parse_args()
    lock = load_lock()
    if not args.accept_nvidia_license:
        print(
            "DLSS Frame Generation is optional and needs a GeForce RTX 40 or newer. The Streamline SDK is\n"
            "downloaded from NVIDIA (about 280 MB) under the licences in it (license.txt, nvngx_dlss.license.txt,\n"
            f"reflex.license.txt): {page_url(lock)}\n"
            "Run again with --accept-nvidia-license to accept them and download the SDK."
        )
        return 2
    if ready(lock, args.dest):
        print(f"Streamline SDK {lock['tag']} is already in {args.dest}")
        return 0
    print(
        f"Downloading the NVIDIA Streamline SDK {lock['tag']} (about 280 MB) from github.com/{lock['repository']} ...",
        flush=True,
    )
    try:
        fetch(lock, args.dest.resolve())
    except (OSError, RuntimeError, zipfile.BadZipFile) as error:
        print(f"Streamline SDK download failed: {error}", file=sys.stderr)
        return 1
    print(f"Streamline SDK ready in {args.dest}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
