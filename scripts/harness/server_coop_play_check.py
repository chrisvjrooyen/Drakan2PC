"""Co-op on a dedicated server with real games: the cases the unit tests and bots cannot show (netcode.md "Match control").

    python scripts/harness/server_coop_play_check.py --case chars        [--name coopplay-chars]
    python scripts/harness/server_coop_play_check.py --case levelchange
    python scripts/harness/server_coop_play_check.py --case refused
    python scripts/harness/server_coop_play_check.py --case ownerleaves
    python scripts/harness/server_coop_play_check.py --case all

chars        The server allows Rynn and the Monk only. Alpha starts with the Northmen Archer chosen (not allowed): the
             lobby puts it back to Rynn, its Character row cycles Rynn and Monk only, Alpha picks the Monk, Bravo sees
             Alpha's ghost as the Monk in the match. Bravo stands on Alpha's start spot (on its ghost) and walks off it
             (COOPPLAY_B_ENV=DRAKAN_GHOST_SOLID=1 shows the old behaviour: the ghost holds Bravo in place).
levelchange  Alpha (the world owner) takes Surdana's exit to the City of the Damned, Bravo follows, Alpha quick saves
             there: the upload holds the City's save and Surdana's level state, the server keeps it as a City save,
             `saves launch` + `restart`: Alpha loads it, Bravo starts the City.
refused      A kept save whose bytes were changed on the server's disk (the save file's SRSC magic): `saves launch` +
             `restart`: Alpha refuses it with a chat line, writes nothing to its card and starts the level by New Game.
ownerleaves  `saves launch` + `restart`, and Alpha's game is killed as soon as the server starts sending it the save:
             the server makes Bravo the world owner, Bravo keeps playing, the server stays up.

Games join as the Multiplayer menu does (DRAKAN_NET_JOIN) from private play folders (build/coopplay-a / -b) with empty
private cards. Output: build/harness/<name>/ (server.log, a/ and b/ with stdout_1.log, recipe.txt, screenshots). Exit
status 0 when every check of every case passed. COOPPLAY_B_ENV="NAME=V;NAME=V" adds environment for Bravo's game.
"""

from __future__ import annotations

import argparse
import math
import os
import re
import shutil
import subprocess
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from netplay_two_instances import ROOT, SURDANA, game_env, prepare_folder
from server_coop_save_check import dump_pos, pump, say, wait_for

NL = "\n"
CITY = "Level 1D - City of the Damned"
NAMES = {"a": "Alpha", "b": "Bravo"}


@dataclass
class Run:
    """One headless server and up to two games; `checks` collects the results."""

    a: argparse.Namespace
    name: str
    port: int
    out: Path = field(init=False)
    procs: dict[str, subprocess.Popen] = field(default_factory=dict)
    checks: dict[str, bool] = field(default_factory=dict)
    srv_buf: list[str] = field(default_factory=list)

    def __post_init__(self) -> None:
        self.out = ROOT / "build" / "harness" / self.name
        if self.out.exists():
            shutil.rmtree(self.out)
        (self.out / "server").mkdir(parents=True)

    def check(self, label: str, ok: object) -> bool:
        self.checks[label] = bool(ok)
        print(("ok   " if ok else "FAIL ") + label, flush=True)
        return bool(ok)

    def srv(self) -> str:
        return "".join(self.srv_buf)

    def game(self, k: str) -> str:
        log = self.out / k / "stdout_1.log"
        return log.read_bytes().decode("latin-1") if log.is_file() else ""

    def start_server(self, *extra: str, saves_dir: Path | None = None) -> None:
        cwd = self.out / "server"
        if saves_dir:
            shutil.copytree(saves_dir, cwd / "saves")
        args = [str(self.a.server), "--no-config", "--headless", "--port", str(self.port), "--name", self.name]
        args += ["--mode", "coop", "--level", SURDANA, "--auto-start", "0", "--ready-start", "no"]
        args += ["--start-countdown", "1", "--server-saves", "yes", "--saves-folder", "saves", *extra]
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
        self.procs["server"] = p
        pump(p, self.srv_buf, self.out / "server.log")
        self.check("server opens", wait_for(self.srv, r"players join at", 10))

    def start_game(self, k: str, recipe: str, env_extra: dict[str, str] | None = None) -> None:
        d = self.out / k
        d.mkdir(exist_ok=True)
        (d / "recipe.txt").write_text(recipe, encoding="utf-8", newline="\n")
        exe = prepare_folder(self.a.src, self.a.exe, ROOT / "build" / f"coopplay-{k}")
        env = game_env(
            d,
            exe.parent,
            d / "recipe.txt",
            self.a.timeout,
            {
                "DRAKAN_NET_JOIN": f"127.0.0.1:{self.port}",
                "DRAKAN_NET_NAME": NAMES[k],
                "DRAKAN_GAME": "d2",
                "DRAKAN_AUTOPRESS": "0",
                "DRAKAN_INPUT_AUTOSTART": "0",
                "DRAKAN_PVP": "0",
                **(env_extra or {}),
            },
        )
        env.pop("DRAKAN_START_LEVEL", None)  # the server's match decides the level
        self.procs[k] = subprocess.Popen(
            [str(exe)], cwd=exe.parent, env=env, stdout=(d / "stdout_1.log").open("wb"), stderr=subprocess.STDOUT
        )
        print(f"started {NAMES[k]} (pid {self.procs[k].pid})", flush=True)
        self.check(f"{NAMES[k]} joins", wait_for(self.srv, rf"'{NAMES[k]}' joined", 90))

    def say(self, line: str) -> None:
        say(self.procs["server"], line)

    def wait_games(self, timeout: float | None = None) -> None:
        end = time.time() + (timeout or self.a.timeout)
        games = [p for k, p in self.procs.items() if k != "server"]
        while any(p.poll() is None for p in games) and time.time() < end:
            time.sleep(1)

    def close(self) -> None:
        for k, p in self.procs.items():
            if k != "server" and p.poll() is None:
                p.kill()
        srv = self.procs.get("server")
        if srv and srv.poll() is None:
            try:
                say(srv, "quit")
                srv.wait(timeout=6)
            except (OSError, ValueError, subprocess.TimeoutExpired):
                srv.kill()

    def keep_save(self, owner_recipe: str, guest_recipe: str, owner_env: dict[str, str] | None = None) -> str:
        """Both games join, `start`, Alpha uploads a quick save the server keeps: its name ('' when it failed)."""
        self.start_game("a", owner_recipe, owner_env)
        self.check(
            "Alpha is the world owner", wait_for(lambda: self.game("a"), r"co-op authority: player \d+ \(us\)", 10)
        )
        self.start_game("b", guest_recipe)
        time.sleep(3)
        self.say("start")
        self.check("match 1 plays", wait_for(self.srv, r"phase -> playing", 120))
        up = wait_for(lambda: self.game("a"), r"co-op save of '([^']+)' \(Quicksave, \d+ bytes\): uploading", 240)
        self.check("Alpha uploads its quick save", up)
        kept = wait_for(self.srv, r"kept the co-op save '([^']+)'", 30)
        self.check("the server keeps it", kept)
        return kept.group(1) if kept else ""


def quick_save_lines(at_ms: int = 3000, place: bool = True) -> list[str]:
    """Away from the level start a little (so a load is told apart from a New Game), then F5. Recipe times are offsets
    from the start of their segment (the last sync), not delays between lines."""
    t = at_ms
    lines = [
        f"{t} dump a_start",
        f"{t + 200} place 450761.94 171700.00 340185.75",
        f"{t + 1500} key down W",
        f"{t + 4500} key up W",
        f"{t + 6500} dump a_saved_here",
        f"{t + 7000} key tap F5",
        f"{t + 10000} shot a_saved",
    ]
    return lines if place else [x for x in lines if " place " not in x]


# ---- chars ----


def case_chars(a: argparse.Namespace) -> dict[str, bool]:
    r = Run(a, f"{a.name}-chars", a.port)
    try:
        r.start_server("--allowed-characters", "Rynn,Monk")
        # Alpha: the lobby (the title's Multiplayer lobby page once joined), the Character row is above Ready: UP, then
        # RIGHT cycles it; a shot after each step. Then waits for the match and shows Bravo.
        alpha = [
            "clock milliseconds",
            "0 sync screen 8 3",
            "2500 shot a_lobby",
            "2800 key tap UP",
            "3400 shot a_lobby_character_row",
        ]
        for i in range(1, 4):
            alpha += [f"{3400 + 1500 * i} key tap RIGHT", f"{4400 + 1500 * i} shot a_lobby_right{i}"]
        alpha += ["0 sync play 60", "4000 shot a_match", "12000 quit", ""]
        r.start_game("a", NL.join(alpha), {"DRAKAN_COOP_CHARACTER": "e88"})
        # Co-op players start on one spot: Bravo first walks off it under its own control (a ghost standing on the
        # local player used to hold it in place), then is placed beside Alpha for the pictures.
        bravo = [
            "clock milliseconds",
            "0 sync play 60",
            "2500 place 447966.16 171307.61 344206.03",  # Alpha's start spot: the two stand on one spot
            "3000 dump b_in_match",
            "3100 shot b_stacked",
            "3200 key down W",
            "6200 key up W",
            "6700 dump b_walked",
            "6800 place 447966.16 171307.61 344256.03",  # 50 units beside Alpha: still passing through, still drawn
            "7800 shot b_overlap_beside",
            "8000 place 450761.94 171700.00 340435.75",
        ]
        bravo += [
            "9500 shot b_sees_alpha",
            "10000 place 450761.94 171700.00 339785.75",
            "12500 shot b_sees_alpha2",
            "15000 quit",
            "",
        ]
        r.start_game(
            "b",
            NL.join(bravo),
            {
                "DRAKAN_GHOST_LOG": "1",
                "DRAKAN_PLAYTEST_HOLD": "10",
                **dict(e.split("=", 1) for e in os.environ.get("COOPPLAY_B_ENV", "").split(";") if e),
            },
        )
        wait_for(lambda: r.game("a"), r"screenshot a_lobby_right3", 90)  # Alpha's lobby steps
        r.say("start")
        r.check("the match plays", wait_for(r.srv, r"phase -> playing", 120))
        r.wait_games()
    finally:
        r.close()
    ta, tb, ts = r.game("a"), r.game("b"), r.srv()
    picks = [int(x) for x in re.findall(r"co-op character (\d+) chosen", ta)]
    print(f"Alpha's lobby picks: {picks}")
    # The Archer chosen before joining reaches the server once (the server plays it as Rynn and says so); the lobby then
    # shows Rynn and its Character row steps Monk, Rynn, Monk.
    r.check("the server replaces the Archer with Rynn and says so", "does not allow: Rynn instead" in ts)
    r.check("Alpha is told in its chat", "chat (system): That character is not allowed on this server" in ta)
    r.check("the lobby cycles Monk, Rynn, Monk only", picks[-3:] == [0x16BF, 0, 0x16BF])
    r.check("the Northmen Archer (0xe88) is never offered", 0xE88 not in picks)
    start, walked = dump_pos(tb, "b_in_match"), dump_pos(tb, "b_walked")
    print(f"Bravo on the shared start {start}, after 3 s of W {walked}")
    r.check("Bravo stands on Alpha's ghost", "overlaps: passes through the local player" in tb)
    r.check("Bravo walks off the shared start spot", start and walked and math.dist(start, walked) > 150)
    r.check("Bravo shows Alpha's ghost as a stand-in (not Rynn)", re.search(r"\[ghost\] id \d+ stand-in", tb))
    r.check("both games exited cleanly", all("[in] script quit" in r.game(k) for k in "ab"))
    return r.checks


# ---- the save cases share the first match: Alpha quick saves, the server keeps it ----


def owner_recipe(
    before_save: list[str] | None = None, title_quit_ms: int = 12000, after_title: tuple[int, ...] = ()
) -> str:
    """Match 1: (optional steps), a quick save away from the start. Match 2: the title again, then the level.
    `after_title`: shots that many milliseconds after the title (the first seconds of the level, before sync play)."""
    lines = ["clock milliseconds", "0 sync play 60", *(before_save or quick_save_lines())]
    lines += ["0 sync screen 8 3", "500 shot a_title", *(f"{ms} shot a_title_plus_{ms // 1000}s" for ms in after_title)]
    lines += ["0 sync play 60", "3000 dump a_loaded", "3500 shot a_loaded"]
    return NL.join([*lines, f"{title_quit_ms} quit", ""])


def guest_recipe(first_match: list[str] | None = None, quit_ms: int = 12000) -> str:
    lines = ["clock milliseconds", "0 sync play 60", "3000 dump b_start", *(first_match or [])]
    lines += ["0 sync screen 8 3", "0 sync play 60", "3000 dump b_loaded", "3500 shot b_loaded"]
    return NL.join([*lines, f"{quit_ms} quit", ""])


def launch_kept(r: Run, name: str) -> None:
    r.say(f'saves launch "{name}"')
    r.check("saves launch", wait_for(r.srv, r"starts from the save", 5))
    r.say("restart")


def case_refused(a: argparse.Namespace) -> dict[str, bool]:
    r = Run(a, f"{a.name}-refused", a.port + 1)
    try:
        r.start_server()
        kept = r.keep_save(owner_recipe(), guest_recipe())
        if kept:
            dsave = next((r.out / "server" / "saves").rglob("*.dsave"))
            data = dsave.read_bytes()
            at = data.find(b"SRSC", data.find(b"\n\n"))
            r.check("the kept save holds an SRSC container", at > 0)
            dsave.write_bytes(data[:at] + b"SRSX" + data[at + 4 :])  # the same size: the server still serves it
            launch_kept(r, kept)
            r.check(
                "the server sends the changed save to Alpha", wait_for(r.srv, r"the save to start from reached", 60)
            )
            r.check(
                "Alpha refuses it",
                wait_for(lambda: r.game("a"), r"the server's save was refused: [^\n]*New Game instead", 60),
            )
        r.wait_games()
    finally:
        r.close()
    ta = r.game("a")
    second = ta[ta.find("the server's save was refused") :]
    r.check("Alpha starts the level by New Game", "launch: New Game with level 'Level 1A - Surdana'" in second)
    # The reason is said at the title and again once the match HUD is up (the first line fades during the load and
    # Surdana's opening scene).
    said = second.count("chat (system): The server's save could not be used")
    in_level = second[second.find("afterLevelLoad level='Level 1A - Surdana'") :]
    r.check(
        "Alpha is told why, again in the level",
        said == 2 and "chat (system): The server's save could not be used" in in_level,
    )
    r.check("Alpha never loads a save", "fromSave=1" not in ta)
    slot = r.out / "a" / "card" / "mc0_coop.server" / "BESCES-50006Slot1"
    r.check("nothing was written to Alpha's server card slot", not slot.exists() or not any(slot.iterdir()))
    start, loaded = dump_pos(ta, "a_start"), dump_pos(ta, "a_loaded")
    print(f"Alpha start {start}, after the refused save {loaded}")
    r.check("Alpha is at the level start again", start and loaded and math.dist(start, loaded) < 60)
    r.check("both games exited cleanly", all("[in] script quit" in r.game(k) for k in "ab"))
    return r.checks


def case_ownerleaves(a: argparse.Namespace) -> dict[str, bool]:
    r = Run(a, f"{a.name}-ownerleaves", a.port + 2)
    try:
        r.start_server()
        kept = r.keep_save(owner_recipe(), guest_recipe(quit_ms=40000))
        if kept:
            launch_kept(r, kept)
            # Kill Alpha the moment the server starts sending (the whole save takes about half a second).
            end = time.time() + 60
            while time.time() < end and not re.search(r"sending the save to start from to player 1", r.srv()):
                time.sleep(0.002)
            r.procs["a"].kill()
            killed_at = len(r.srv())
            r.check("Alpha was killed while the save was on its way", "reached player 1" not in r.srv()[:killed_at])
            r.check("the server makes Bravo the world owner", wait_for(r.srv, r"co-op authority: player 2", 60))
            r.check("Bravo knows it", wait_for(lambda: r.game("b"), r"co-op authority: player \d+ \(us\)", 30))
            time.sleep(5)
            r.say("saves")
            r.check("the server still answers", wait_for(lambda: r.srv()[killed_at:], r"co-op saves of", 10))
        r.wait_games()
    finally:
        r.close()
    tb, ts = r.game("b"), r.srv()
    for line in ts.splitlines():
        if re.search(r"save|authority|left|timed out", line):
            print("S " + line.strip())
    for line in tb.splitlines():
        if re.search(r"server's save|save from the server|authority|launch:", line):
            print("B " + line.strip())
    r.check("Bravo plays the match after the owner left", "[in-dump b_loaded]" in tb)
    r.check("Bravo exits cleanly", "[in] script quit" in tb)
    r.check("the server did not loop resending", ts.count("sending the save to start from") <= 2)
    return r.checks


def case_levelchange(a: argparse.Namespace) -> dict[str, bool]:
    r = Run(a, f"{a.name}-levelchange", a.port + 3)
    # Alpha: the probe takes Surdana's exit to the City (DRAKAN_LEVELCHANGE) about two seconds after Alpha has control
    # (DRAKAN_LEVELCHANGE_IN_CONTROL: not during Surdana's opening scene); after the City loads (a second sync), a quick
    # save there.
    # The City's arrival marker is a lift grate in a small tower room: Alpha saves there (no room to move away).
    before = ["500 dump a_surdana", "1000 shot a_surdana", "0 sync play 120", *quick_save_lines(4000, place=False)]
    # Bravo follows the exit; its shots are timed from its start (no sync), so they show whether it has control in the
    # City whatever happens to its own syncs. Then the title of the relaunch and the City again.
    bravo_text = NL.join(
        [
            "clock milliseconds",
            *(f"{ms} shot b_t{ms // 1000}" for ms in range(90000, 118000, 4000)),
            "0 sync screen 8 3",
            "0 sync play 60",
            "3000 dump b_loaded",
            "3500 shot b_loaded",
            "12000 quit",
            "",
        ]
    )
    try:
        r.start_server()
        kept = r.keep_save(
            owner_recipe(before),
            bravo_text,
            {"DRAKAN_LEVELCHANGE": "city@120", "DRAKAN_LEVELCHANGE_IN_CONTROL": "1"},
        )
        files = re.search(r"\[coop-saves\] slot 33: (\d+) files, \d+ bytes of '([^']+)'", r.game("a"))
        print("upload:", files.group(0) if files else None)
        r.check("the upload is a City save", files and files.group(2) == CITY)
        r.check(
            "it carries Surdana's level state too (4 files: save, City state, Surdana state, icon)",
            files and int(files.group(1)) >= 4,
        )
        dsaves = list((r.out / "server" / "saves").rglob("*.dsave"))
        r.check(
            "the kept save holds Surdana's level state (Level 1A - Surdana.rlt)",
            dsaves and b"Level 1A - Surdana.rlt" in dsaves[0].read_bytes(),
        )
        r.check(
            "the server keeps it as a City save",
            re.search(r"kept the co-op save '[^']+' \(" + re.escape(CITY), r.srv()),
        )
        if kept:
            launch_kept(r, kept)
            r.check(
                "Alpha loads it",
                wait_for(
                    lambda: r.game("a"), r"afterLevelLoad level='" + re.escape(CITY) + r"'[^\n]*fromSave=1 ok=1", 150
                ),
            )
            r.check(
                "Bravo starts the City",
                wait_for(lambda: r.game("b"), r"launch: New Game with level '" + re.escape(CITY), 90),
            )
        r.wait_games()
    finally:
        r.close()
    ta, tb = r.game("a"), r.game("b")
    for line in ta.splitlines():
        if re.search(r"afterLevelLoad|coop-saves|co-op save|levelchange\]|level follow", line):
            print("A " + line.strip())
    for line in tb.splitlines():
        if re.search(r"afterLevelLoad|level follow|launch:", line):
            print("B " + line.strip())
    r.check(
        "Alpha reached the City in match 1",
        re.search(r"afterLevelLoad level='" + re.escape(CITY) + r"'[^\n]*fromSave=0 ok=1", ta),
    )
    r.check(
        "Bravo followed to the City",
        "level follow: arrived" in tb or re.search(r"afterLevelLoad level='" + re.escape(CITY), tb),
    )
    saved, loaded = dump_pos(ta, "a_saved_here"), dump_pos(ta, "a_loaded")
    print(f"Alpha saved at {saved}, after the load {loaded}")
    # On the ground plane: a loaded save puts the player a little above the floor (here 100 units) and lets it settle.
    r.check(
        "Alpha is back where it saved in the City",
        saved and loaded and math.dist((saved[0], saved[2]), (loaded[0], loaded[2])) < 60,
    )
    r.check("both games exited cleanly", all("[in] script quit" in r.game(k) for k in "ab"))
    return r.checks


CASES = {"chars": case_chars, "refused": case_refused, "ownerleaves": case_ownerleaves, "levelchange": case_levelchange}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--case", default="all", choices=[*CASES, "all"])
    ap.add_argument("--name", default="coopplay")
    ap.add_argument("--port", type=int, default=27790)
    ap.add_argument("--server", type=Path, default=ROOT / "build" / "net-gui" / "Release" / "drakan_server.exe")
    ap.add_argument("--exe", type=Path, default=ROOT / "build" / "final-game" / "bin" / "drakan.exe")
    ap.add_argument("--src", type=Path, default=ROOT / "dist" / "DrakanPC")
    ap.add_argument("--timeout", type=int, default=300)
    a = ap.parse_args()
    results: dict[str, bool] = {}
    for name, fn in CASES.items():
        if a.case in (name, "all"):
            print(f"== {name}", flush=True)
            results.update({f"{name}: {k}": v for k, v in fn(a).items()})
    failed = [k for k, v in results.items() if not v]
    print(f"{len(results) - len(failed)}/{len(results)} checks passed" + ("" if not failed else "; failed:"))
    for k in failed:
        print("  " + k)
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
