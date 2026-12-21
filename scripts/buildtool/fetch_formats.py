"""Make sure the editor/packages/formats submodule is present before a game build needs it.

A Git checkout cloned without --recursive gets the submodule through git. GitHub's "Source code" archives leave
submodules out. In those archives source-archive.txt (git export-subst) names the archived commit, and GitHub reports
the formats revision pinned at that commit. The builder kit ZIP already contains the sources, so it needs neither.
"""

import argparse
import json
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
REPOSITORY = "chrisvjrooyen/Drakan2PC"
FORMATS = "editor/packages/formats"
REQUIRED = ("package.json", "src/index.ts")
ARCHIVE_STAMP = Path("scripts/buildtool/source-archive.txt")
MISSING = (
    f"{FORMATS} is missing. GitHub's 'Source code' downloads leave it out. Use DrakanPC-Builder.zip from "
    f"https://github.com/{REPOSITORY}/releases/latest, or clone with: "
    f"git clone --recursive https://github.com/{REPOSITORY}.git"
)
HEX40 = re.compile(r"[0-9a-f]{40}")


def present(root: Path) -> bool:
    return all((root / FORMATS / name).is_file() for name in REQUIRED)


def archived_commit(root: Path) -> str | None:
    """The commit a GitHub source archive was made from, or None in a checkout (the placeholder is unexpanded)."""
    stamp = root / ARCHIVE_STAMP
    text = stamp.read_text(encoding="utf-8") if stamp.is_file() else ""
    match = re.search(r"^commit:\s*([0-9a-f]{40})\s*$", text, re.MULTILINE)
    return match.group(1) if match else None


def formats_repository(root: Path) -> str:
    """owner/name of the formats repository on GitHub, from .gitmodules."""
    text = (root / ".gitmodules").read_text(encoding="utf-8")
    for section in re.split(r"^\[submodule ", text, flags=re.MULTILINE):
        if re.search(rf"^\s*path\s*=\s*{re.escape(FORMATS)}\s*$", section, re.MULTILINE):
            url = re.search(r"^\s*url\s*=\s*(\S+)\s*$", section, re.MULTILINE)
            match = url and re.fullmatch(r"https://github\.com/([\w.-]+/[\w.-]+?)(?:\.git)?/?", url.group(1))
            if match:
                return match.group(1)
    raise RuntimeError(f"No GitHub URL for {FORMATS} in .gitmodules")


def _get(url: str, accept: str):
    request = urllib.request.Request(url, headers={"Accept": accept, "User-Agent": "DrakanPC-builder"})
    return urllib.request.urlopen(request, timeout=60)


def pinned_revision(commit: str) -> str:
    """The formats commit the main repository pins at `commit`."""
    url = f"https://api.github.com/repos/{REPOSITORY}/contents/{FORMATS}?ref={commit}"
    with _get(url, "application/vnd.github+json") as response:
        data = json.load(response)
    sha = data.get("sha", "") if isinstance(data, dict) else ""
    if data.get("type") != "submodule" or not HEX40.fullmatch(sha):
        raise RuntimeError(f"GitHub did not report the {FORMATS} revision for {commit}")
    return sha


def extract(archive: Path, destination: Path) -> None:
    """Unpack a GitHub tarball's single top folder into `destination`: regular files and folders only."""
    with tarfile.open(archive) as source:
        members = source.getmembers()
        tops = {Path(member.name).parts[0] for member in members if member.name}
        if len(tops) != 1:
            raise ValueError("Unexpected formats archive layout")
        for member in members:
            parts = Path(member.name).parts[1:]
            if not parts:
                continue
            if Path(member.name).is_absolute() or ".." in parts or not (member.isfile() or member.isdir()):
                raise ValueError(f"Unsafe formats archive member: {member.name}")
            target = destination.joinpath(*parts)
            if member.isdir():
                target.mkdir(parents=True, exist_ok=True)
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            with source.extractfile(member) as data, target.open("wb") as out:
                shutil.copyfileobj(data, out)


def download(repository: str, sha: str, folder: Path) -> None:
    """Fill the empty submodule folder with `repository` at `sha`, all or nothing."""
    if folder.exists() and any(folder.iterdir()):
        raise RuntimeError(f"{FORMATS} is incomplete; remove it and run the build again. {MISSING}")
    folder.parent.mkdir(parents=True, exist_ok=True)
    print(f"Downloading {repository} {sha[:12]} into {FORMATS}", flush=True)
    with tempfile.TemporaryDirectory(dir=folder.parent, prefix=".formats-") as scratch:
        archive = Path(scratch) / "formats.tar.gz"
        with _get(f"https://codeload.github.com/{repository}/tar.gz/{sha}", "application/gzip") as response:
            archive.write_bytes(response.read())
        staged = Path(scratch) / "formats"
        staged.mkdir()
        extract(archive, staged)
        if not all((staged / name).is_file() for name in REQUIRED):
            raise RuntimeError(f"The downloaded {FORMATS} revision is incomplete")
        if folder.exists():
            folder.rmdir()
        staged.replace(folder)


def ensure(root: Path) -> str:
    """Returns how the sources were found: present, git or download."""
    if present(root):
        return "present"
    if (root / ".git").exists():
        git = shutil.which("git")
        if not git:
            raise RuntimeError(f"{FORMATS} is not checked out and Git is not installed. {MISSING}")
        subprocess.run(
            [git, "-C", str(root), "submodule", "update", "--init", "--recursive", "--", FORMATS], check=True
        )
        if not present(root):
            raise RuntimeError(f"git submodule update did not check out {FORMATS}")
        return "git"
    commit = archived_commit(root)
    if not commit:
        raise RuntimeError(MISSING)
    download(formats_repository(root), pinned_revision(commit), root / FORMATS)
    return "download"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", type=Path, default=ROOT)
    args = parser.parse_args()
    try:
        ensure(args.repo_root.resolve())
    except (OSError, RuntimeError, ValueError, subprocess.CalledProcessError) as error:
        print(f"error: {error}", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
