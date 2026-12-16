"""Dedicated server match control check (docs/reference/netcode.md "Dedicated server"): empty matches, late joins, a
password set during a match, allowed co-op characters, required mod packs and co-op saves kept by the server.

    python scripts/harness/server_match_control_check.py [--bin build/net-gui/Release] [--port 27770]

Part 1 starts drakan_server --headless (deathmatch, no auto start) and drives it through stdin: `start` with nobody
connected must reach the playing phase and stay there, a bot joining later drops into the running match, `set password`
during the match keeps out a bot without it (and is never echoed) while a bot with it joins, and `set required-mods`
refuses a bot without the pack with a message naming it.
Part 2 runs a co-op server that allows only some characters: a bot picking another one plays as Rynn and is told why,
a bot picking an allowed one keeps it; the world owner bot uploads a save, `saves launch` makes the next match start from
it and the server sends it back to the world owner.
Exit status 0 when every check passed. Output: build/harness/server_match_control/*.log.
"""

from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def pump(proc: subprocess.Popen, out: list[str], path: Path) -> None:
    def run() -> None:
        with path.open("w", encoding="utf-8") as f:
            assert proc.stdout is not None
            for line in proc.stdout:
                out.append(line)
                f.write(line)
                f.flush()

    threading.Thread(target=run, daemon=True).start()


def wait_for(buf: list[str], pattern: str, timeout: float, n: int = 1) -> bool:
    end = time.time() + timeout
    while time.time() < end:
        if len(re.findall(pattern, "".join(buf))) >= n:
            return True
        time.sleep(0.2)
    return False


class Run:
    def __init__(self, bin_dir: Path, port: int, out_dir: Path) -> None:
        self.bin, self.port, self.out = bin_dir, port, out_dir
        self.procs: list[subprocess.Popen] = []

    def start(self, args: list[str], log: str, cwd: Path) -> tuple[subprocess.Popen, list[str]]:
        buf: list[str] = []
        p = subprocess.Popen(
            args,
            cwd=cwd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        self.procs.append(p)
        pump(p, buf, self.out / log)
        return p, buf

    def server(self, args: list[str], log: str, cwd: Path) -> tuple[subprocess.Popen, list[str]]:
        exe = self.bin / "drakan_server.exe"
        return self.start(
            [str(exe), "--no-config", "--headless", "--port", str(self.port), "--name", "Control check", *args],
            log,
            cwd,
        )

    def bot(self, name: str, log: str, *extra: str, seconds: int = 40) -> list[str]:
        exe = self.bin / "drakan_netbot.exe"
        cmd = [str(exe), "--host", "127.0.0.1", "--port", str(self.port), "--name", name, "--seconds", str(seconds)]
        return self.start([*cmd, *extra], log, self.out)[1]

    def stop(self) -> None:
        for p in self.procs:
            if p.poll() is None:
                try:
                    assert p.stdin is not None
                    p.stdin.write("quit\n")
                    p.stdin.flush()
                except (OSError, ValueError):
                    pass
        for p in self.procs:
            try:
                p.wait(timeout=6)
            except subprocess.TimeoutExpired:
                p.terminate()
                try:
                    p.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    p.kill()
        self.procs.clear()


def say(p: subprocess.Popen, line: str) -> None:
    assert p.stdin is not None
    p.stdin.write(line + "\n")
    p.stdin.flush()


def part1(r: Run, checks: dict[str, bool]) -> None:
    srv, out = r.server(
        [
            "--mode",
            "dm",
            "--level",
            "Surdana Meadow",
            "--auto-start",
            "0",
            "--ready-start",
            "no",
            "--start-countdown",
            "1",
            "--time-limit",
            "0",
            "--frag-limit",
            "0",
        ],
        "server1.log",
        r.out,
    )
    checks["headless server opens"] = wait_for(out, r"players join at", 8)
    say(srv, "start")
    checks["start with nobody connected reaches playing"] = wait_for(out, r"starting the match with nobody", 5) and (
        wait_for(out, r"phase -> playing", 10)
    )
    time.sleep(2.0)
    say(srv, "status")
    checks["the empty match stays playing"] = wait_for(out, r"phase playing, 0/\d+ players", 5) and not re.search(
        r"phase -> (lobby|results)", "".join(out)
    )
    late = r.bot("Late", "late.log")
    checks["a late bot drops into the running match"] = wait_for(late, r"event joined phase=2", 10) and wait_for(
        out, r"'Late' joined", 5
    )
    say(srv, "set password hunter2")
    checks["password set during the match, value not echoed"] = wait_for(out, r"password set", 5) and (
        "hunter2" not in "".join(out)
    )
    nopw = r.bot("NoPass", "nopass.log")
    checks["a bot without the password is refused"] = wait_for(nopw, r"event kicked: .* \(reason 4\)", 10)
    withpw = r.bot("WithPass", "withpass.log", "--password", "hunter2")
    checks["a bot with the password joins the match"] = wait_for(withpw, r"event joined phase=2", 10)
    checks["players already in stay"] = "event kicked" not in "".join(late)
    say(srv, 'set password ""')
    checks["password cleared"] = wait_for(out, r"password cleared", 5)
    say(srv, "set required-mods test-pack")
    nomods = r.bot("NoMods", "nomods.log")
    checks["a bot without a required mod pack is refused, the pack named"] = wait_for(
        nomods, r"event kicked: Missing mod packs: test-pack \(reason 7\)", 10
    )
    withmods = r.bot("WithMods", "withmods.log", "--mods", "test-pack,other")
    checks["a bot with the pack joins"] = wait_for(withmods, r"event joined phase=2", 10)
    say(srv, "set frag-limit 12")
    checks["frag limit changes during the match"] = wait_for(out, r"frag-limit.*in effect now", 5)
    r.stop()


def part2(r: Run, checks: dict[str, bool]) -> None:
    work = r.out / "coop"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    srv, out = r.server(
        [
            "--mode",
            "coop",
            "--auto-start",
            "0",
            "--ready-start",
            "no",
            "--start-countdown",
            "1",
            "--allowed-characters",
            "Rynn, Monk",
            "--server-saves",
            "yes",
            "--saves-folder",
            "saves",
        ],
        "server2.log",
        work,
    )
    checks["co-op server opens"] = wait_for(out, r"players join at", 8)
    owner = r.bot("Owner", "owner.log", "--character", "16c0", "--upload-save", "60000", seconds=60)
    time.sleep(0.6)
    monk = r.bot("Monk", "monk.log", "--character", "16bf", seconds=60)
    checks["a disallowed character plays as Rynn and is told why"] = wait_for(
        owner, r"event chat \d+: .*not allowed", 8
    ) and wait_for(owner, r"event character=0000", 8)
    checks["an allowed character is kept"] = wait_for(monk, r"event character=16bf", 8)
    say(srv, "start")
    checks["co-op match reaches playing"] = wait_for(out, r"phase -> playing", 15)
    checks["the world owner uploads a save and the server keeps it"] = wait_for(
        owner, r"event upload started", 10
    ) and (wait_for(out, r"kept the co-op save '([^']+)'", 15))
    m = re.search(r"kept the co-op save '([^']+)'", "".join(out))
    files = list((work / "saves").rglob("*.dsave"))
    checks["the save file is inside the saves folder"] = len(files) == 1 and files[0].stat().st_size > 60000
    if m:
        say(srv, f'saves launch "{m.group(1)}"')
        checks["saves launch"] = wait_for(out, r"starts from the save", 5)
        say(srv, "restart")
        checks["the next match sends the save to the world owner"] = wait_for(
            owner, r"event save level=.* bytes=60000", 20
        )
    else:
        checks["saves launch"] = False
    r.stop()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bin", type=Path, default=ROOT / "build" / "net-gui" / "Release")
    ap.add_argument("--port", type=int, default=27770)
    a = ap.parse_args()
    out = ROOT / "build" / "harness" / "server_match_control"
    out.mkdir(parents=True, exist_ok=True)
    for exe in ("drakan_server.exe", "drakan_netbot.exe"):
        if not (a.bin / exe).is_file():
            print(f"missing {a.bin / exe} (build drakan_server and drakan_netbot)")
            return 2
    checks: dict[str, bool] = {}
    r = Run(a.bin, a.port, out)
    try:
        part1(r, checks)
        part2(r, checks)
    finally:
        r.stop()
    for k, v in checks.items():
        print(("ok   " if v else "FAIL ") + k)
    print(f"{sum(checks.values())}/{len(checks)} checks passed")
    return 0 if all(checks.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
