"""Co-op dragons: two instances in Ravenshold (both start mounted on Arokh), each sees the other's dragon with the
partner's stand-in riding it (docs/journal/2026-10-31/coop-dragons.md).

    python scripts/harness/coop_dragon.py --name drag1 --exe build/coopdrag-exe/drakan.exe --port 47912
    python scripts/harness/coop_dragon.py --name drag2 --char-b 1798 --fly-b

A hosts (DRAKAN_NET_HOST, co-op match), B joins. A climbs (Space) and flies forward (W) with the mouse turning it;
B hovers (or flies too with --fly-b). The runs start from a New Game in `Level 4A - Ravenshold` (DRAKAN_START_LEVEL) on
an empty private card, so nothing of the player's is touched. `--char-a` / `--char-b` choose the stand-in each
announces (roster class id, hex; 0 = Rynn). Exit status 0 when both exited cleanly, each log shows the partner's
dragon spawned and posed, and the local dragon link check reports "intact". Output: build/harness/<name>/{a,b}/
(stdout_1.log, recipe.txt, *.png); private play folders build/<folder>-a / -b.
"""

from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from netplay_two_instances import ROOT, game_env, prepare_folder

NL = "\n"
RAVENSHOLD = "Level 4A - Ravenshold"
DRAGON_START = (1298635.0, 151325.0, 670020.0)  # both mounted players start here, Arokh facing +z


def recipe(
    shot: str,
    fly: bool,
    mouse: bool,
    breath: str = "",
    hold_ms: int = 0,
    climb_ms: int = 0,
    shot_ms: int = 1500,
    breath_at: int = 6000,
    strafe_ms: int = 0,
) -> str:
    # The script runs its events in file order (an event waits for the ones above it), so they are sorted by time.
    ev: list[tuple[int, str]] = [(500, f"shot {shot}pre")]
    t = 2000
    if climb_ms:  # rise above the partner (out of the way of his breath), then hover
        ev += [(t, "key down SPACE"), (t + climb_ms, "key up SPACE")]
    if strafe_ms:  # slide left (A strafes a mounted Arokh), to watch the partner from the side
        ev += [(t, "key down A"), (t + strafe_ms, "key up A")]
    if breath and hold_ms:  # one long hold (runs the breath energy dry)
        ev += [(breath_at, f"button down {breath}"), (breath_at + hold_ms, f"button up {breath}")]
    elif breath:  # hold the breath button for 2 s, release for 1 s, 8 times (the dragon hovers)
        for i in range(8):
            ev += [
                (breath_at + i * 3000, f"button down {breath}"),
                (breath_at + 2000 + i * 3000, f"button up {breath}"),
            ]
    if fly:
        ev += [(t, "key down SPACE"), (t + 1500, "key up SPACE")]
        if mouse:  # then forward and a slow turn, so the partner's dragon is seen from the side as well
            ev.append((t + 5000, "key down W"))
            ev += [(t + 6000 + i * 1500, "mouse 6 -2 12") for i in range(8)]
            ev.append((t + 19000, "key up W"))
    n = 36000 // shot_ms
    ev += [(1500 + i * shot_ms, f"shot {shot}{i:02d}") for i in range(n)]
    ev.append((1500 + n * shot_ms + 2000, "quit"))
    lines = ["clock milliseconds", "0 sync play 60"] + [f"{ms} {cmd}" for ms, cmd in sorted(ev, key=lambda e: e[0])]
    return NL.join(lines) + NL


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--name", default="drag1")
    ap.add_argument("--folder", default="coopdrag")
    ap.add_argument("--port", type=int, default=47912)
    ap.add_argument("--char-a", default="0", help="roster class id A plays as (hex; 0 = Rynn)")
    ap.add_argument("--char-b", default="0", help="roster class id B plays as (hex; 0 = Rynn)")
    ap.add_argument("--hover-a", action="store_true", help="A hovers too (use with DRAKAN_DRAGON_TEST_OFFSET)")
    ap.add_argument("--fly-b", action="store_true", help="B flies too (default: B hovers at the start)")
    ap.add_argument("--breath-a", default="", help="mouse button A breathes with while hovering (1 left, 2 right)")
    ap.add_argument("--breath-b", default="", help="mouse button B breathes with (B hovers unless --fly-b)")
    ap.add_argument("--hold-ms", type=int, default=0, help="breathe in one hold of this length instead of 2 s pulses")
    ap.add_argument("--breath-at-ms", type=int, default=6000, help="script time of the first breath press")
    ap.add_argument("--recipe-a", type=Path, help="use this input script for A instead of the generated one")
    ap.add_argument("--strafe-a", type=int, default=0, help="A slides left this many ms at 2 s")
    ap.add_argument("--strafe-b", type=int, default=0, help="B slides left this many ms at 2 s")
    ap.add_argument("--climb-a", type=int, default=0, help="A climbs this many ms at 2 s, then hovers")
    ap.add_argument("--climb-b", type=int, default=0, help="B climbs this many ms at 2 s, then hovers")
    ap.add_argument("--shot-ms", type=int, default=1500, help="screenshot interval (both instances)")
    ap.add_argument(
        "--summon",
        default="",
        metavar="RES,N",
        help="host test aid: move N live creatures of resource RES (hex, 0 = any) in front of a dragon "
        "(DRAKAN_COOP_TEST_SUMMON) once the host has played --summon-at-s seconds",
    )
    ap.add_argument(
        "--side-a",
        type=float,
        default=0.0,
        help="A's dragon moves this far along x from the start (DRAKAN_COOP_TEST_GOTO)",
    )
    ap.add_argument("--side-b", type=float, default=0.0, help="B's dragon moves this far along x from the start")
    ap.add_argument("--summon-at-s", type=float, default=14.0, help="seconds after A starts to trigger --summon")
    ap.add_argument("--summon-dist", type=float, default=2500.0, help="units in front of the anchor dragon")
    ap.add_argument("--summon-lift", type=float, default=0.0, help="units above the anchor dragon")
    ap.add_argument("--summon-to", choices=["local", "ghost"], default="local", help="anchor: A's dragon or B's")
    ap.add_argument("--summon-pin-ms", type=int, default=30000, help="hold the creature there until hit (ms)")
    ap.add_argument("--exe", type=Path, default=ROOT / "build" / "final-game" / "bin" / "drakan.exe")
    ap.add_argument("--src", type=Path, default=ROOT / "dist" / "DrakanPC")
    ap.add_argument("--timeout", type=int, default=75)
    ap.add_argument("--env", action="append", default=[], metavar="K=V", help="extra environment, both instances")
    ap.add_argument("--env-a", action="append", default=[], metavar="K=V")
    ap.add_argument("--env-b", action="append", default=[], metavar="K=V")
    a = ap.parse_args()

    out = ROOT / "build" / "harness" / a.name
    if out.exists():
        shutil.rmtree(out)
    keys = "ab"
    for k in keys:
        (out / k).mkdir(parents=True)
    exes = {k: prepare_folder(a.src, a.exe, ROOT / "build" / f"{a.folder}-{k}") for k in keys}
    recipes = {
        "a": recipe(
            "a_s", not a.hover_a, True, a.breath_a, a.hold_ms, a.climb_a, a.shot_ms, a.breath_at_ms, a.strafe_a
        ),
        "b": recipe("b_s", a.fly_b, False, a.breath_b, a.hold_ms, a.climb_b, a.shot_ms, a.breath_at_ms, a.strafe_b),
    }
    if a.recipe_a:
        recipes["a"] = a.recipe_a.read_text(encoding="utf-8")
    for k in keys:
        (out / k / "recipe.txt").write_text(recipes[k], encoding="utf-8", newline="\n")
    common = {
        "DRAKAN_PVP": "0",
        "DRAKAN_GHOST_LOG": "1",
        "DRAKAN_NET_TRACE": "1",
        "DRAKAN_DRAGON_PROBE": "1",
        "DRAKAN_START_LEVEL": RAVENSHOLD,
        "DRAKAN_GAME": "d2",  # no "Choose your game" overlay (it covers the level in every screenshot otherwise)
    }
    env = {
        "a": {
            **common,
            "DRAKAN_NET_HOST": str(a.port),
            "DRAKAN_NET_NAME": "Alpha",
            "DRAKAN_NET_MODE": "coop",
            "DRAKAN_COOP_CHARACTER": a.char_a,
        },
        "b": {
            **common,
            "DRAKAN_NET_CONNECT": f"127.0.0.1:{a.port}",
            "DRAKAN_NET_NAME": "Bravo",
            "DRAKAN_COOP_CHARACTER": a.char_b,
        },
    }
    for kv in a.env + a.env_a:
        env["a"][kv.split("=", 1)[0]] = kv.split("=", 1)[1]
    for kv in a.env + a.env_b:
        env["b"][kv.split("=", 1)[0]] = kv.split("=", 1)[1]
    trigger = out / "summon.go"
    if a.summon:
        env["a"].update(
            {
                "DRAKAN_COOP_TEST_SUMMON": f"{a.summon}@{trigger}",
                "DRAKAN_COOP_TEST_SUMMON_DIST": str(a.summon_dist),
                "DRAKAN_COOP_TEST_SUMMON_LIFT": str(a.summon_lift),
                "DRAKAN_COOP_TEST_SUMMON_AT": a.summon_to,
                "DRAKAN_COOP_TEST_SUMMON_PIN": str(a.summon_pin_ms),
                "DRAKAN_COOP_PROBE": "1",
            }
        )
    goto = out / "goto.go"  # created a few seconds into Ravenshold, before the summon
    for k, side in (("a", a.side_a), ("b", a.side_b)):
        if side:
            x, y, z = DRAGON_START
            env[k]["DRAKAN_COOP_TEST_GOTO"] = f"{x + side:.0f},{y:.0f},{z:.0f}@{goto}"
    logs = {k: out / k / "stdout_1.log" for k in keys}
    procs = {}
    level_t = None  # when A's log first shows Ravenshold loaded
    t0 = time.monotonic()
    try:
        for k in keys:
            e = game_env(out / k, exes[k].parent, out / k / "recipe.txt", a.timeout, env[k], None)
            procs[k] = subprocess.Popen(
                [str(exes[k])], cwd=exes[k].parent, env=e, stdout=logs[k].open("wb"), stderr=subprocess.STDOUT
            )
            print(f"started {k.upper()} (pid {procs[k].pid})", flush=True)
            time.sleep(4)
        while any(p.poll() is None for p in procs.values()):
            if level_t is not None and not goto.exists() and time.monotonic() - level_t > 3:
                goto.write_text("go", encoding="utf-8")
            if level_t is None and "level 'Level 4A" in logs["a"].read_bytes().decode("latin-1"):
                level_t = time.monotonic()
            if a.summon and not trigger.exists():
                if level_t is None and "level 'Level 4A" in logs["a"].read_bytes().decode("latin-1"):
                    level_t = time.monotonic()
                if level_t is not None and time.monotonic() - level_t > a.summon_at_s:
                    trigger.write_text("go", encoding="utf-8")
                    print(f"summon triggered at {time.monotonic() - t0:.0f} s", flush=True)
            if time.monotonic() - t0 > a.timeout + 50:
                print("timeout: killing the processes this script started", flush=True)
                for p in procs.values():
                    p.kill()
                break
            time.sleep(1)
    finally:
        for p in procs.values():
            if p.poll() is None:
                p.kill()
    text = {k: logs[k].read_bytes().decode("latin-1") if logs[k].is_file() else "" for k in keys}
    for k in keys:
        for line in text[k].splitlines():
            if re.search(
                r"link check|dragon of player|ghost of player|spawn refused|is now character|breath|damage msg"
                r"|test: |claim|creature .* (died|dead|killed)",
                line,
            ):
                print(f"{k.upper()} {line.strip()}")
    checks = {
        "both exited cleanly": all(procs[k].returncode == 0 and "[in] script quit" in text[k] for k in keys),
        "a: dragon of b spawned": "dragon of player" in text["a"] and "spawned" in text["a"],
        "b: dragon of a spawned": "dragon of player" in text["b"] and "spawned" in text["b"],
        "no local dragon link changed": all("CHANGED" not in text[k] for k in keys),
        "link check ran": any("link check (dragon ghost)" in text[k] for k in keys),
        # The dragon ghost's init attaches the camera to itself; the spawn puts the camera's attach list back.
        "camera kept on the local player": all("the spawn attached the camera to itself" in text[k] for k in keys),
    }
    for name, ok in checks.items():
        print(("PASS " if ok else "FAIL ") + name)
    print(f"screenshots: {out}")
    return 0 if all(checks.values()) else 1


if __name__ == "__main__":
    raise SystemExit(main())
