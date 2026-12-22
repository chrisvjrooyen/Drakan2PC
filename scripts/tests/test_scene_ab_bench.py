"""The load column of scripts/perf/scene_ab_bench.py: cores used by everything except the game, on made-up numbers."""

import contextlib
import ctypes
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "perf"))
import scene_ab_bench as bench


def samples(foreign: float, game: float, start: float = 0.0, count: int = 21) -> list[tuple[float, float, float]]:
    """Twice a second: the machine is busy with `foreign` + `game` cores, the game uses `game` of them."""
    return [(start + 500.0 * i, 100.0 + 0.5 * i * (foreign + game), 7.0 + 0.5 * i * game) for i in range(count)]


class ForeignCores(unittest.TestCase):
    def test_the_game_is_not_counted(self):
        self.assertAlmostEqual(bench.foreign_cores(samples(3.5, 4.0), 0, 10000), 3.5)
        self.assertAlmostEqual(bench.foreign_cores(samples(0.0, 6.0), 0, 10000), 0.0)

    def test_only_the_window_counts(self):
        busy_then_quiet = samples(12.0, 4.0, count=11)
        last = busy_then_quiet[-1]
        quiet = [(last[0] + 500 * i, last[1] + 0.5 * i * 5.0, last[2] + 0.5 * i * 4.0) for i in range(1, 11)]
        self.assertAlmostEqual(bench.foreign_cores(busy_then_quiet + quiet, 0, 5000), 12.0)
        self.assertAlmostEqual(bench.foreign_cores(busy_then_quiet + quiet, 5000, 10000), 1.0)

    def test_each_window_of_a_log_gets_its_own_load(self):
        """The flip lines and the samples share one clock: 8 ms frames, first mode beside 9 cores, second beside 2."""
        lines = []
        for mode, start in (("off", 1000), ("on", 7000)):
            lines.append(f"[in] screenshot a_{mode}_0 -> a.png")
            lines += [f"[ft] F {1000 * (start + 8 * i)}" for i in range(600)]
            lines.append(f"[in] screenshot b_{mode}_0 -> b.png")
        first = samples(9.0, 4.0, count=13)
        last = first[-1]
        cpu = first + [(last[0] + 500 * i, last[1] + 0.5 * i * 6.0, last[2] + 0.5 * i * 4.0) for i in range(1, 13)]
        with tempfile.TemporaryDirectory() as folder:
            log = Path(folder) / "drakan.log"
            log.write_text("\n".join(lines))
            windows = bench.measure(log, cpu)
            self.assertAlmostEqual(windows["off"]["foreign_cores"], 9.0)
            self.assertAlmostEqual(windows["on"]["foreign_cores"], 2.0)
            self.assertAlmostEqual(windows["on"]["world_fps"], 125.0)
            self.assertIsNone(bench.measure(log)["on"]["foreign_cores"])

    def test_too_few_samples_give_no_number(self):
        self.assertIsNone(bench.foreign_cores([], 0, 10000))
        self.assertIsNone(bench.foreign_cores(samples(1.0, 1.0), 100, 600))

    def test_a_pair_is_uneven_above_two_cores(self):
        self.assertFalse(bench.uneven(1.0, 3.0))
        self.assertTrue(bench.uneven(1.0, 3.1))
        self.assertTrue(bench.uneven(9.0, 3.0))
        self.assertFalse(bench.uneven(None, 9.0))


@unittest.skipUnless(sys.platform == "win32", "asks Windows")
class Processes(unittest.TestCase):
    def test_every_process_of_the_program_is_counted(self):
        """The crash reporter is the same program as the game, so one of two processes is not enough."""
        program = Path(os.environ["SystemRoot"]) / "System32" / "ping.exe"
        before = bench.processes_of(program)
        started = [subprocess.Popen([program, "-n", "30", "127.0.0.1"], stdout=subprocess.DEVNULL) for _ in range(2)]
        try:
            self.assertLessEqual({p.pid for p in started}, bench.processes_of(program) - before)
            self.assertIn(("ping.exe", started[0].pid), bench.tasks())
        finally:
            for p in started:
                p.kill()
                p.wait()

    def test_the_time_of_an_ended_process_stays_in_the_sum(self):
        kernel32 = ctypes.windll.kernel32
        child = subprocess.Popen([sys.executable, "-c", "sum(range(20_000_000))"])
        handle = kernel32.OpenProcess(0x1000, False, child.pid)
        try:
            child.wait()
            _now, busy, ended = bench.cpu_sample([handle])
            self.assertGreater(ended, 0.0)
            self.assertGreater(busy, ended)
            self.assertEqual(bench.cpu_sample([handle])[2], ended)
        finally:
            kernel32.CloseHandle(handle)


class Report(unittest.TestCase):
    def window(self, median: float, cores: float | None) -> dict:
        w = {"frames": 900, "world_fps": 1000 / median, "frame_ms_median": median}
        return w if cores is None else w | {"foreign_cores": cores}

    def report(self, rows: list[tuple[str, int, float, float | None]]) -> tuple[str, dict]:
        idle = {"games": 0, "replays": 0, "compilers": 0}
        runs = [
            {"variant": variant, "repeat": repeat, "exit": 0, "load_before": idle, "load_peak": idle, "waited_s": 0.0}
            | {"quiet_at_start": True, "foreground_share": None, "windows": {"base": self.window(median, cores)}}
            for variant, repeat, median, cores in rows
        ]
        with tempfile.TemporaryDirectory() as folder:
            data = {"scene": "surdana", "foreground": False, "cycle": None, "runs": runs}
            (Path(folder) / "runs.json").write_text(json.dumps(data))
            text = io.StringIO()
            with contextlib.redirect_stdout(text):
                bench.report(Path(folder))
            return text.getvalue(), json.loads((Path(folder) / "summary.json").read_text())

    def test_the_load_is_in_every_row_and_marks_the_uneven_pair(self):
        text, summary = self.report([("old", 0, 8.0, 1.0), ("new", 0, 7.0, 1.5), ("old", 1, 9.0, 8.0), ("new", 1, 7.0, 1.2)])  # fmt: skip
        self.assertIn("other cores base 8.0", text)
        self.assertIn("8.00->7.00, 9.00->7.00*", text)
        self.assertIn("* other cores differ by more than 2", text)
        self.assertEqual(summary["base"]["old"]["foreign_cores"], [1.0, 8.0])

    def test_even_pairs_and_runs_from_before_the_column(self):
        text, summary = self.report([("old", 0, 8.0, None), ("new", 0, 7.0, None)])
        self.assertIn("8.00->7.00;", text)
        self.assertNotIn("other cores differ", text)
        self.assertIn("other cores base n/a", text)
        self.assertEqual(summary["base"]["old"]["foreign_cores"], [None])


if __name__ == "__main__":
    unittest.main()
