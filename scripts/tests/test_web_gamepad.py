"""Browser controllers: ids, guessed layouts and the choice between several pads."""

import shutil
import subprocess
import unittest
from pathlib import Path


class WebGamepadTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("node"), "Node.js is needed for controller checks")
    def test_gamepads(self):
        result = subprocess.run(
            [shutil.which("node"), str(Path(__file__).with_name("web_gamepad_cases.js"))],
            capture_output=True,
            text=True,
            timeout=15,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
