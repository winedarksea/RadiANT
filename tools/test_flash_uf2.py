# SPDX-License-Identifier: Apache-2.0

"""Run scripts/flash_uf2.sh against a fake bootloader volume.

The helper must decide success the way flash_uf2.ps1 does: the volume
unmounting after the copy (the bootloader reboots when it takes an image), not
the copy's exit status. A volume that stays mounted means nothing was flashed.

The "volume" is a temp directory passed as UF2_VOLUME. Unmounting is modelled
by deleting INFO_UF2.TXT, which is also what the script polls. Bash is found as
in test_ci_actions.py; with none, the tests skip.
"""

import os
import subprocess
import tempfile
import threading
import time
import unittest
from pathlib import Path

from test_ci_actions import BASH

REPO = Path(__file__).resolve().parent.parent
SCRIPT = REPO / "scripts" / "flash_uf2.sh"

IMAGE = bytes(range(256)) * 40  # 10 KiB: spans several 4k dd blocks


def posix(path: Path) -> str:
    return str(path).replace("\\", "/")


@unittest.skipIf(BASH is None, "no bash found")
class FlashUf2Test(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        root = Path(self._tmp.name)
        self.volume = root / "vol"
        self.volume.mkdir()
        self.image = root / "img" / "zephyr.uf2"
        self.image.parent.mkdir()
        self.image.write_bytes(IMAGE)
        self.info = self.volume / "INFO_UF2.TXT"
        self.target = self.volume / "zephyr.uf2"

    def tearDown(self):
        self._tmp.cleanup()

    def run_script(self, eject_seconds=1):
        env = dict(os.environ)
        env["UF2_VOLUME"] = posix(self.volume)
        env["UF2_EJECT_SECONDS"] = str(eject_seconds)
        return subprocess.run(
            [BASH, posix(SCRIPT), posix(self.image)],
            env=env, capture_output=True, text=True, timeout=30,
        )

    def test_no_info_file_is_not_a_bootloader(self):
        result = self.run_script()
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("INFO_UF2.TXT", result.stderr)
        self.assertNotIn("Flashed", result.stdout)
        self.assertFalse(self.target.exists(), "copied before the pre-check")

    def test_volume_that_never_unmounts_fails(self):
        self.info.write_text("UF2 Bootloader\n")
        start = time.monotonic()
        result = self.run_script()
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertGreaterEqual(time.monotonic() - start, 0.9)
        self.assertIn("Nothing was flashed", result.stderr)
        self.assertNotIn("Flashed", result.stdout)

    def test_bootloader_takes_image_and_unmounts(self):
        self.info.write_text("UF2 Bootloader\n")
        stop = threading.Event()

        def bootloader():
            # Reboot once the whole image has landed, as a real one does.
            while not stop.is_set():
                if (self.target.exists()
                        and self.target.stat().st_size == len(IMAGE)):
                    self.info.unlink()
                    return
                time.sleep(0.02)

        thread = threading.Thread(target=bootloader)
        thread.start()
        try:
            result = self.run_script()
        finally:
            stop.set()
            thread.join()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("Flashed", result.stdout)
        self.assertEqual(self.target.read_bytes(), IMAGE)

    def test_unmount_seen_by_the_poll_loop(self):
        # A slow bootloader: the volume goes ~1.5 s after the copy, so the
        # script must find the unmount inside its wait, not at the first look.
        self.info.write_text("UF2 Bootloader\n")
        timer = threading.Timer(1.5, self.info.unlink)
        timer.start()
        try:
            result = self.run_script(eject_seconds=5)
        finally:
            timer.cancel()
            timer.join()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("Flashed", result.stdout)

    def test_dd_failure_with_volume_still_mounted_reports_dd(self):
        self.info.write_text("UF2 Bootloader\n")
        self.target.mkdir()  # dd cannot open a directory for writing
        result = self.run_script()
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("Nothing was flashed", result.stderr)
        self.assertIn("dd exited", result.stderr)
        self.assertNotIn("Flashed", result.stdout)


if __name__ == "__main__":
    unittest.main()
