# SPDX-License-Identifier: Apache-2.0
"""apps/remote/CMakeLists.txt refuses a battery lever that could never be paired."""

import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

CMAKE = shutil.which("cmake")
LISTS = Path(__file__).resolve().parent.parent / "apps" / "remote" / "CMakeLists.txt"


@unittest.skipUnless(CMAKE, "no cmake")
class BatteryType(unittest.TestCase):
    def refused(self, **config):
        """Runs the check alone, with these CONFIG_ values."""
        check = re.search(
            r"^if\(CONFIG_REMOTE_BATTERY.*?^endif\(\)$", LISTS.read_text("utf-8"), re.S | re.M
        )
        self.assertIsNotNone(check, "the check has gone")
        lines = [f"set(CONFIG_REMOTE_{k} {v})" for k, v in config.items()]
        with tempfile.TemporaryDirectory() as d:
            script = Path(d) / "check.cmake"
            script.write_text("\n".join([*lines, check.group(0)]), "utf-8")
            r = subprocess.run([CMAKE, "-P", str(script)], capture_output=True, text=True)
        if r.returncode:
            self.assertIn("CONFIG_REMOTE_DEVICE_TYPE", r.stderr)
        return r.returncode != 0

    def test_no_type(self):
        self.assertTrue(self.refused(BATTERY="y", DEVICE_TYPE="0x00"))
        self.assertTrue(self.refused(BATTERY="y", DEVICE_TYPE="0x0"))

    def test_can_pair(self):
        self.assertFalse(self.refused(BATTERY="y", DEVICE_TYPE="0x67"))
        self.assertFalse(self.refused(BATTERY="y", DEVICE_TYPE="0x60"))
        self.assertFalse(self.refused(DEVICE_TYPE="0x00"))
        self.assertFalse(self.refused(BATTERY="y", DEVICE_TYPE="0x00", SHELL="y"))
        self.assertFalse(self.refused(BATTERY="y", DEVICE_TYPE="0x00", BLE="y"))


if __name__ == "__main__":
    unittest.main()
