"""The co-op character list lives in one place: runtime/net/src/CoopCharacters.cpp (the game's lobby roster and the
dedicated server's `allowed-characters` both read it). The roster generator (analysis/scripts/coop_character_roster.py)
writes the clip and voice tables for the same ids, so its CHARACTER_IDS must match, in the same order."""

import ast
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def shared_ids() -> list[int]:
    text = (ROOT / "runtime/net/src/CoopCharacters.cpp").read_text(encoding="utf-8")
    return [int(x, 16) for x in re.findall(r"\{0x([0-9a-fA-F]+), \"[^\"]+\"\}", text)]


def generator_ids() -> list[int]:
    tree = ast.parse((ROOT / "analysis/scripts/coop_character_roster.py").read_text(encoding="utf-8"))
    for node in tree.body:
        if isinstance(node, ast.Assign) and any(getattr(t, "id", "") == "CHARACTER_IDS" for t in node.targets):
            return list(ast.literal_eval(node.value))
    raise AssertionError("CHARACTER_IDS not found")


class CoopCharacterListTests(unittest.TestCase):
    def test_generator_matches_the_shared_list(self):
        ids = shared_ids()
        self.assertEqual(ids[0], 0, "Rynn (id 0) comes first")
        self.assertEqual(len(ids), len(set(ids)))
        self.assertEqual(ids, generator_ids())

    def test_game_roster_reads_the_shared_list(self):
        text = (ROOT / "ps2recomp/ps2xRuntime/src/lib/drakan_coop_character.cpp").read_text(encoding="utf-8")
        self.assertIn("drakan::net::coopCharacters()", text)
        table = (ROOT / "ps2recomp/ps2xRuntime/src/lib/drakan_coop_character_table.inc").read_text(encoding="utf-8")
        self.assertNotIn("kSelectableCharacters", table)


if __name__ == "__main__":
    unittest.main()
