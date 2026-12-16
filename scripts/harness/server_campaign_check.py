"""Co-op campaign packs and required mod packs on a dedicated server with real games (docs/reference/netcode.md
"Match control", "Campaigns" and "Required mod packs").

    python scripts/harness/server_campaign_check.py [--name campcheck1] [--port 27850] [--only a,b,c]

The server reads the play folder's mods (dist/DrakanPC/mods, the converted Order of the Flame pack `ootf-levels` with
`campaign = "ootf"`) and every game joins it the way the Multiplayer menu does (DRAKAN_NET_JOIN).

  (b) A co-op server with `--campaign ootf` (so the pack is required). Charlie runs with an empty mods folder
      (DRAKAN_MODS): the server refuses it with RejectReason::MissingMods, the game logs the reason and the title's
      Multiplayer page shows "Missing mod packs: ootf-levels" (screenshots c_*).
  (a) The same server. Alpha and Bravo (Drakan 2 card chosen, the pack installed) join, `start` launches the match:
      both switch their game card to the campaign, New Game into the campaign's start level, see each other's ghost
      and take screenshots (a_* / b_*).
  (c) A co-op server without a campaign on port+1. Delta (the pack installed, the Order of the Flame card chosen with
      DRAKAN_GAME=d1) joins and `start` launches it: it switches back to the disc's game and plays Surdana (d_*).

--solo runs (a) with Alpha alone; --env a:NAME=VALUE adds environment for one game.

Each game runs from a private play folder (build/<folder>-<a|b|c|d>) with an empty private card. Exit status 0 when every
check passed. Output: build/harness/<name>/ (server-*.log, a/ b/ c/ d/ with stdout_1.log, recipe.txt, screenshots).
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
PACK = "ootf-levels"
CAMPAIGN = "ootf"


def recipe_player(k: str, walk: str, settle_ms: int) -> str:
    """Wait for control in the match's level (plus `settle_ms`: the Ruined Village opening and the dying villager scene
    still hold the player after the first gameplay samples), walk, screenshots, quit."""
    return NL.join(
        [
            "clock milliseconds",
            "0 sync play 240",
            f"{settle_ms} dump {k}_start",
            f"{settle_ms + 500} shot {k}_start",
            f"{settle_ms + 1000} key down {walk}",
            f"{settle_ms + 5000} key up {walk}",
            f"{settle_ms + 5500} dump {k}_walked",
            f"{settle_ms + 6000} shot {k}_walk",
            f"{settle_ms + 12000} shot {k}_late",
            f"{settle_ms + 14000} quit",
            "",
        ]
    )


def recipe_rejected() -> str:
    """The title: the join was refused at once, the Multiplayer page holds the reason."""
    return NL.join(
        [
            "clock milliseconds",
            "0 sync screen 8 3",
            "2000 shot c_title",
            "6000 shot c_rejected",
            "12000 shot c_rejected_late",
            "14000 quit",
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


class Run:
    def __init__(self, a: argparse.Namespace, out: Path) -> None:
        self.a, self.out = a, out
        self.procs: list[subprocess.Popen] = []
        self.servers: list[subprocess.Popen] = []
        self.logs: dict[str, Path] = {}
        self.checks: dict[str, bool] = {}

    def text(self, k: str) -> str:
        p = self.logs.get(k)
        return p.read_bytes().decode("latin-1") if p and p.is_file() else ""

    def server(self, tag: str, port: int, extra: list[str]) -> tuple[subprocess.Popen, list[str]]:
        (self.out / f"server-{tag}").mkdir(parents=True, exist_ok=True)
        buf: list[str] = []
        srv = subprocess.Popen(
            [str(self.a.server), "--no-config", "--headless", "--port", str(port), "--name", f"Campaign check {tag}",
             "--mode", "coop", "--auto-start", "0", "--ready-start", "no", "--start-countdown", "1",
             "--server-saves", "no", "--mods-folder", str(self.a.src / "mods"), *extra],
            cwd=self.out / f"server-{tag}", stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, encoding="utf-8", errors="replace",
        )  # fmt: skip
        self.servers.append(srv)
        pump(srv, buf, self.out / f"server-{tag}.log")
        return srv, buf

    def game(self, k: str, name: str, port: int, recipe: str, extra: dict[str, str]) -> None:
        (self.out / k).mkdir(parents=True, exist_ok=True)
        exe = prepare_folder(self.a.src, self.a.exe, ROOT / "build" / f"{self.a.folder}-{k}")
        (self.out / k / "recipe.txt").write_text(recipe, encoding="utf-8", newline="\n")
        self.logs[k] = self.out / k / "stdout_1.log"
        env = game_env(
            self.out / k,
            exe.parent,
            self.out / k / "recipe.txt",
            self.a.timeout,
            {
                "DRAKAN_NET_JOIN": f"127.0.0.1:{port}",
                "DRAKAN_NET_NAME": name,
                "DRAKAN_GAME": "d2",
                "DRAKAN_AUTOPRESS": "0",
                "DRAKAN_INPUT_AUTOSTART": "0",
                "DRAKAN_PVP": "0",
                "DRAKAN_GHOST_LOG": "1",
                **extra,
                **dict(e.split(":", 1)[1].split("=", 1) for e in self.a.env if e.startswith(f"{k}:")),
            },
        )
        env.pop("DRAKAN_START_LEVEL", None)  # the server's match decides the level
        if "DRAKAN_MODS" not in extra:
            env.pop("DRAKAN_MODS", None)  # the play folder's own mods
        self.procs.append(
            subprocess.Popen(
                [str(exe)], cwd=exe.parent, env=env, stdout=self.logs[k].open("wb"), stderr=subprocess.STDOUT
            )
        )
        print(f"started {name} (pid {self.procs[-1].pid})", flush=True)

    def wait_games(self) -> None:
        end = time.time() + self.a.timeout + 30
        while any(p.poll() is None for p in self.procs) and time.time() < end:
            time.sleep(1)
        for p in self.procs:
            if p.poll() is None:
                p.kill()
        self.procs.clear()

    def stop(self) -> None:
        for p in self.procs:
            if p.poll() is None:
                p.kill()
        for s in self.servers:
            if s.poll() is None:
                try:
                    say(s, "quit")
                    s.wait(timeout=6)
                except (OSError, ValueError, subprocess.TimeoutExpired):
                    s.kill()

    def check(self, label: str, ok: object) -> None:
        self.checks[label] = bool(ok)
        print(("ok   " if ok else "FAIL ") + label, flush=True)


def campaign_level(srv_text: str) -> str | None:
    m = re.search(r"co-op campaign '[^']+' from '([^']+)'", srv_text)
    return m.group(1) if m else None


def dump_pos(text: str, label: str) -> tuple[float, float, float] | None:
    """The local position when the recipe's `dump <label>` ran: the last [nettrace-local] pose logged before it."""
    i = text.find(f"[in-dump {label}]")
    if i < 0:
        return None
    poses = re.findall(r"\[nettrace-local [\d.]+\] (-?[\d.]+) (-?[\d.]+) (-?[\d.]+)", text[:i])
    return tuple(float(v) for v in poses[-1]) if poses else None


def player_checks(r: Run, k: str, name: str, level: str, switch: bool) -> None:
    t = r.text(k)
    sw = re.search(r"co-op campaign of the server: switching to game (\d+)", t)
    r.check(f"{name} switches its game card" if switch else f"{name} switches back to the disc's game", sw)
    launch = re.search(r"launch: New Game with level '([^']+)'", t)
    r.check(f"{name} launches New Game with '{level}'", launch and launch.group(1) == level)
    loads = re.findall(r"afterLevelLoad level='([^']+)'[^\n]*\bok=1\b", t)
    r.check(f"{name} loads '{level}' (loaded: {', '.join(loads[-3:]) or 'nothing'})", level in loads)
    r.check(f"{name} reaches control and takes its screenshots", f"[in-dump {k}_start]" in t)
    p0, p1 = dump_pos(t, f"{k}_start"), dump_pos(t, f"{k}_walked")
    moved = math.dist(p0, p1) if p0 and p1 else 0.0
    r.check(f"{name} walks under its own control ({moved:.0f} units)", moved > 200)
    r.check(f"{name} has no launch error", "launch refused" not in t)
    r.check(f"{name} exits cleanly", "[in] script quit" in t)


def scenario_ab(r: Run, port: int, only: set[str]) -> None:
    srv, buf = r.server("campaign", port, ["--campaign", CAMPAIGN])

    def st() -> str:
        return "".join(buf)

    r.check("campaign server opens", wait_for(st, r"players join at", 15))
    if not r.checks["campaign server opens"]:
        return  # the port is taken (another server): the games would talk to that one
    level = campaign_level(st())
    r.check(f"server plays the campaign from '{level}'", level and re.search(rf"mod pack {PACK}", st()))
    if "b" in only:
        (r.out / "c" / "no-mods").mkdir(parents=True)  # an empty mods folder: no pack at all
        r.game("c", "Charlie", port, recipe_rejected(), {"DRAKAN_MODS": str(r.out / "c" / "no-mods")})
        rej = wait_for(lambda: r.text("c"), r"REJECTED by the server: reason (\d+), '([^']*)'", 120)
        r.check("Charlie (no pack) is rejected", rej)
        r.check(
            f"reason MissingMods (7) 'Missing mod packs: {PACK}'",
            rej and rej.group(1) == "7" and rej.group(2) == f"Missing mod packs: {PACK}",
        )
        r.check("Charlie never joins", not re.search(r"'Charlie' joined", st()))
        r.wait_games()
        t = r.text("c")
        r.check("Charlie's title resumes the Multiplayer page", "title: resumed the multiplayer lobby" in t)
        r.check("Charlie took its screenshots", any((r.out / "c").glob("c_rejected*.png")))
        r.check("Charlie exits cleanly", "[in] script quit" in t)
    if "a" in only and level:
        names = {"a": ("Alpha", "S"), "b": ("Bravo", "A")}  # W faces the hut wall at the Ruined Village start
        if r.a.solo:  # Alpha alone: no ghost (tells a ghost problem from a level one)
            names.pop("b")
        for k, (name, walk) in names.items():
            r.game(k, name, port, recipe_player(k, walk, 45000), {})
            r.check(f"{name} joins", wait_for(st, rf"'{name}' joined", 120))
        time.sleep(3)
        say(srv, "start")
        r.check("match plays", wait_for(st, r"phase -> playing", 240))
        r.wait_games()
        for k, (name, _) in names.items():
            player_checks(r, k, name, level, True)
            if r.a.solo:
                continue
            other = names["b" if k == "a" else "a"][0]
            r.check(f"{name} sees {other}'s ghost", re.search(rf"ghost of player \d+ '{other}' spawned", r.text(k)))
            r.check(f"{name} was not rejected", "REJECTED" not in r.text(k))


def scenario_c(r: Run, port: int) -> None:
    srv, buf = r.server("disc", port, [])

    def st() -> str:
        return "".join(buf)

    r.check("disc campaign server opens", wait_for(st, r"players join at", 15))
    if not r.checks["disc campaign server opens"]:
        return
    r.check("disc server has no campaign", "co-op campaign '" not in st())
    r.game("d", "Delta", port, recipe_player("d", "W", 3000), {"DRAKAN_GAME": "d1"})
    r.check("Delta (pack, Order of the Flame card) joins", wait_for(st, r"'Delta' joined", 120))
    time.sleep(3)
    say(srv, "start")
    r.check("disc match plays", wait_for(st, r"phase -> playing", 240))
    r.wait_games()
    player_checks(r, "d", "Delta", SURDANA, False)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--name", default="campcheck1")
    ap.add_argument("--folder", default="campcheck")
    ap.add_argument("--port", type=int, default=27850, help="the campaign server; the disc server uses port + 1")
    ap.add_argument("--only", default="a,b,c", help="scenarios to run (a, b, c)")
    ap.add_argument("--server", type=Path, default=ROOT / "build" / "net-gui" / "Release" / "drakan_server.exe")
    ap.add_argument("--exe", type=Path, default=ROOT / "build" / "final-game" / "bin" / "drakan.exe")
    ap.add_argument("--src", type=Path, default=ROOT / "dist" / "DrakanPC")
    ap.add_argument("--timeout", type=int, default=480)
    ap.add_argument("--solo", action="store_true", help="scenario a with Alpha only")
    ap.add_argument(
        "--env", action="append", default=[], metavar="K:NAME=V", help="extra environment for game k (a..d)"
    )
    a = ap.parse_args()
    if 47800 <= a.port <= 47810:
        ap.error("ports 47800..47809 are the LAN discovery range")
    if not (a.src / "mods" / f"{PACK}.zip").is_file():
        ap.error(f"{a.src / 'mods'} has no {PACK}.zip (the Order of the Flame pack, scripts/buildtool/extras.py ootf)")
    only = set(a.only.split(","))
    out = ROOT / "build" / "harness" / a.name
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    r = Run(a, out)
    try:
        if only & {"a", "b"}:
            scenario_ab(r, a.port, only)
        if "c" in only:
            scenario_c(r, a.port + 1)
    finally:
        r.stop()
    for k in sorted(r.logs):
        for line in r.text(k).splitlines():
            if re.search(r"REJECTED|launch|switching to game|afterLevelLoad|ghost of player|in-dump", line):
                print(f"{k.upper()} {line.strip()[:200]}")
    passed = sum(r.checks.values())
    print(f"{passed}/{len(r.checks)} checks passed; output {out}")
    return 0 if passed == len(r.checks) else 1


if __name__ == "__main__":
    sys.exit(main())
