"""The dedicated server's known discs (runtime/net/src/ServerConfig.cpp, knownDiscProfiles) match the disc registry
(scripts/buildtool/regions.json): the required disc profile dropdown and `profile-hash = pal` must name every disc the
builders accept, with the serial and save id the game hashes for the netplay handshake."""

import json
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class ServerDiscProfileTests(unittest.TestCase):
    def test_every_registry_disc_is_known_to_the_server(self):
        regions = json.loads((ROOT / "scripts/buildtool/regions.json").read_text(encoding="utf-8"))["regions"]
        source = (ROOT / "runtime/net/src/ServerConfig.cpp").read_text(encoding="utf-8")
        rows = re.findall(r'\{"(\w+)", "([^"]+)", "([^"]+)", "([^"]+)", "([^"]+)"\}', source)
        known = {row[0]: row for row in rows}
        self.assertEqual(sorted(known), sorted(regions))
        for region, disc in regions.items():
            _, label, boot, serial, save_id = known[region]
            self.assertEqual(
                (label, boot, serial, save_id), (disc["label"], disc["boot"], disc["serial"], disc["save_id"])
            )


if __name__ == "__main__":
    unittest.main()
