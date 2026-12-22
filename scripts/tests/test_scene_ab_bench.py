"""The load column of scripts/perf/scene_ab_bench.py: cores used by everything except the game, on made-up numbers."""

import contextlib
import io
import json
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

    def test_too_few_samples_give_no_number(self):
        self.assertIsNone(bench.foreign_cores([], 0, 10000))
        self.assertIsNone(bench.foreign_cores(samples(1.0, 1.0), 100, 600))

    def test_a_pair_is_uneven_above_two_cores(self):
        self.assertFalse(bench.uneven(1.0, 3.0))
        self.assertTrue(bench.uneven(1.0, 3.1))
        self.assertTrue(bench.uneven(9.0, 3.0))
        self.assertFalse(bench.uneven(None, 9.0))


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
