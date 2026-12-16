"""Co-op saves on a dedicated server with two real games (docs/reference/netcode.md "Co-op saves on the server").

    python scripts/harness/server_coop_save_check.py [--name coopsave1] [--port 27780]

Starts drakan_server --headless (co-op, Surdana, server saves on) and two games that join it the way the Multiplayer
menu does (DRAKAN_NET_JOIN): Alpha first (the world owner), then Bravo. `start` launches the match (both New Game into
Surdana). Alpha moves away from the start and quick saves (F5): its game packs the save slot and uploads it, the server keeps it.
The harness then lists the saves (`saves`), launches the kept one (`saves launch`) and restarts the match: both games go
back to the title, Alpha receives the save, writes it into its server card and loads it through Continue, Bravo starts
the save's level. Alpha's player dump after the load must be where it saved (not at the level start).

Each game runs from a private play folder (build/<folder>-a / -b) with an empty private card. Exit status 0 when every
check passed. Output: build/harness/<name>/ (server.log, a/ and b/ with stdout_1.log, recipe.txt, screenshots).
"""

from __future__ import annotations

import argparse
import math
import re
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from netplay_two_instances import ROOT, SURDANA, game_env, prepare_folder

NL = "\n"


def recipe_owner() -> str:
    # Match 1: away from the start, quick save (F5), wait. Match 2 (after the server's restart): the title, then the loaded save.
    return NL.join(
        [
            "clock milliseconds",
            "0 sync play 60",
            "3000 dump a_start",
            # Moves Rynn away from the level start (a spot the opening scene walks her through), then a few steps.
            "3200 place 450761.94 171700.00 340185.75",
            "4500 key down W",
            "7500 key up W",
            "9500 dump a_saved_here",
            "10000 key tap F5",
            "13000 shot a_saved",
            "0 sync screen 8 3",
            "500 shot a_title",
            "0 sync play 60",
            "3000 dump a_loaded",
            "3500 shot a_loaded",
            "12000 quit",
            "",
        ]
    )


def recipe_guest() -> str:
    return NL.join(
        [
            "clock milliseconds",
            "0 sync play 60",
            "3000 dump b_start",
            "0 sync screen 8 3",
            "0 sync play 60",
            "3000 dump b_loaded",
            "3500 shot b_loaded",
            "12000 quit",
            "",
        ]
    )


def pump(proc: subprocess.Popen, buf: list[str], path: Path) -> None:
    def run() -> None:
        with path.open("w", encoding="utf-8") as f:
            assert proc.stdout is not None
            for line in proc.stdout:
                buf.append(line)
                f.write(line)
                f.flush()

    threading.Thread(target=run, daemon=True).start()


def wait_for(read, pattern: str, timeout: float) -> re.Match | None:
    end = time.time() + timeout
    while time.time() < end:
        m = re.search(pattern, read())
        if m:
            return m
        time.sleep(0.5)
    return None


def say(p: subprocess.Popen, line: str) -> None:
    assert p.stdin is not None
    p.stdin.write(line + "\n")
    p.stdin.flush()


def dump_pos(text: str, label: str) -> tuple[float, float, float] | None:
    """Alpha's position when the recipe's `dump <label>` ran: the last [nettrace-local] pose logged before it."""
    i = text.find(f"[in-dump {label}]")
    if i < 0:
        return None
    poses = re.findall(r"\[nettrace-local [\d.]+\] (-?[\d.]+) (-?[\d.]+) (-?[\d.]+)", text[:i])
    return tuple(float(v) for v in poses[-1]) if poses else None


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--name", default="coopsave1")
    ap.add_argument("--folder", default="coopsave")
    ap.add_argument("--port", type=int, default=27780)
    ap.add_argument("--server", type=Path, default=ROOT / "build" / "net-gui" / "Release" / "drakan_server.exe")
    ap.add_argument("--exe", type=Path, default=ROOT / "build" / "final-game" / "bin" / "drakan.exe")
    ap.add_argument("--src", type=Path, default=ROOT / "dist" / "DrakanPC")
    ap.add_argument("--timeout", type=int, default=300)
    a = ap.parse_args()
    if a.port == 47800:
        ap.error("port 47800 is reserved")
    out = ROOT / "build" / "harness" / a.name
    if out.exists():
        shutil.rmtree(out)
    keys = "ab"
    for k in keys:
        (out / k).mkdir(parents=True)
    (out / "server").mkdir()
    exes = {k: prepare_folder(a.src, a.exe, ROOT / "build" / f"{a.folder}-{k}") for k in keys}
    (out / "a" / "recipe.txt").write_text(recipe_owner(), encoding="utf-8", newline="\n")
    (out / "b" / "recipe.txt").write_text(recipe_guest(), encoding="utf-8", newline="\n")

    procs: list[subprocess.Popen] = []
    checks: dict[str, bool] = {}
    srv_buf: list[str] = []
    logs = {k: out / k / "stdout_1.log" for k in keys}

    def game_text(k: str) -> str:
        return logs[k].read_bytes().decode("latin-1") if logs[k].is_file() else ""

    def srv_text() -> str:
        return "".join(srv_buf)

    try:
        srv = subprocess.Popen(
            [
                str(a.server),
                "--no-config",
                "--headless",
                "--port",
                str(a.port),
                "--name",
                "Co-op save check",
                "--mode",
                "coop",
                "--level",
                SURDANA,
                "--auto-start",
                "0",
                "--ready-start",
                "no",
                "--start-countdown",
                "1",
                "--server-saves",
                "yes",
                "--saves-folder",
                "saves",
            ],
            cwd=out / "server",
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        procs.append(srv)
        pump(srv, srv_buf, out / "server.log")
        checks["server opens"] = bool(wait_for(srv_text, r"players join at", 10))
        names = {"a": "Alpha", "b": "Bravo"}
        for k in keys:
            env = game_env(
                out / k,
                exes[k].parent,
                out / k / "recipe.txt",
                a.timeout,
                {
                    "DRAKAN_NET_JOIN": f"127.0.0.1:{a.port}",
                    "DRAKAN_NET_NAME": names[k],
                    "DRAKAN_GAME": "d2",
                    "DRAKAN_AUTOPRESS": "0",
                    "DRAKAN_INPUT_AUTOSTART": "0",
                    "DRAKAN_PVP": "0",
                },
            )
            env.pop("DRAKAN_START_LEVEL", None)  # the server's match decides the level
            procs.append(
                subprocess.Popen(
                    [str(exes[k])],
                    cwd=exes[k].parent,
                    env=env,
                    stdout=logs[k].open("wb"),
                    stderr=subprocess.STDOUT,
                )
            )
            print(f"started {names[k]} (pid {procs[-1].pid})", flush=True)
            checks[f"{names[k]} joins"] = bool(wait_for(srv_text, rf"'{names[k]}' joined", 90))
        checks["Alpha is the world owner"] = bool(
            wait_for(lambda: game_text("a"), r"co-op authority: player \d+ \(us\)", 10)
        )
        time.sleep(3)
        say(srv, "start")
        checks["match 1 plays"] = bool(wait_for(srv_text, r"phase -> playing", 120))
        checks["Alpha uploads its quick save"] = bool(
            wait_for(lambda: game_text("a"), r"co-op save of '[^']+' \(Quicksave, \d+ bytes\): uploading", 150)
        )
        kept = wait_for(srv_text, r"kept the co-op save '([^']+)'", 30)
        checks["the server keeps it"] = bool(kept)
        files = list((out / "server" / "saves").rglob("*.dsave"))
        checks["one .dsave in the saves folder"] = len(files) == 1
        if kept:
            say(srv, "saves")
            checks["`saves` lists it"] = bool(wait_for(srv_text, re.escape(kept.group(1)) + r".*\n(?:.*\n)*?", 5))
            say(srv, f'saves launch "{kept.group(1)}"')
            checks["saves launch"] = bool(wait_for(srv_text, r"starts from the save", 5))
            say(srv, "restart")
            checks["the server sends the save to Alpha"] = bool(
                wait_for(srv_text, r"the save to start from reached", 60)
            )
            checks["Alpha accepts the save"] = bool(
                wait_for(lambda: game_text("a"), r"the match starts from the server's save", 60)
            )
            checks["Alpha writes it into the server card"] = bool(
                wait_for(lambda: game_text("a"), r"\[coop-saves\] the server's save is in .*_coop\.server", 60)
            )
            checks["Alpha loads it through Continue"] = bool(
                wait_for(lambda: game_text("a"), r"afterSaveRestore[^\n]*ok=1|afterLevelLoad[^\n]*fromSave=1 ok=1", 120)
            )
            checks["Bravo starts the save's level"] = bool(
                wait_for(lambda: game_text("b"), r"launch: New Game with level '" + re.escape(SURDANA), 60)
            )
        end = time.time() + a.timeout
        while any(p.poll() is None for p in procs[1:]) and time.time() < end:
            time.sleep(1)
    finally:
        for p in procs[1:]:
            if p.poll() is None:
                p.kill()
        if procs and procs[0].poll() is None:
            try:
                say(procs[0], "quit")
                procs[0].wait(timeout=6)
            except (OSError, ValueError, subprocess.TimeoutExpired):
                procs[0].kill()
    ta, tb = game_text("a"), game_text("b")
    for line in ta.splitlines():
        if re.search(r"coop-saves|co-op save|server's save|launch|in-dump|afterSaveRestore|loaded \(", line):
            print("A " + line.strip())
    for line in tb.splitlines():
        if re.search(r"launch|in-dump|loaded \(", line):
            print("B " + line.strip())
    saved, start, loaded = dump_pos(ta, "a_saved_here"), dump_pos(ta, "a_start"), dump_pos(ta, "a_loaded")
    print(f"Alpha start {start}, saved at {saved}, after the load {loaded}")
    if saved and start and loaded:
        moved = math.dist(saved, start)
        back = math.dist(loaded, saved)
        checks["Alpha moved before saving"] = moved > 100
        checks["Alpha is back where it saved"] = back < max(60.0, moved / 4)
    else:
        checks["position dumps found"] = False
    checks["Bravo plays after the relaunch"] = "[in-dump b_loaded]" in tb
    checks["both games exited cleanly"] = all("[in] script quit" in game_text(k) for k in keys)
    for k, v in checks.items():
        print(("ok   " if v else "FAIL ") + k)
    print(f"{sum(checks.values())}/{len(checks)} checks passed; output {out}")
    return 0 if all(checks.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
