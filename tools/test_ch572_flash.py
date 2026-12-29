# SPDX-License-Identifier: Apache-2.0
"""flash.py --no-console's verdict on the new app (radiant/port/ch572/flash.py),
with a simulated port and clock: nothing is opened."""

import os
import sys
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "radiant", "port", "ch572"))
import flash  # noqa: E402


class Clock:
    now = 0.0

    def monotonic(self):
        return self.now

    def sleep(self, s):
        self.now += s


class Watch(unittest.TestCase):
    def watch(self, port_at, loader_from=1e9):
        """port_at(t): is the port there at t seconds."""
        clock = Clock()
        with mock.patch.object(flash, "time", clock), mock.patch.object(
            flash, "find_console", lambda: "COM9" if port_at(clock.now) else None
        ), mock.patch.object(flash, "says_loader", lambda port: clock.now >= loader_from):
            try:
                return flash.watch_silent(), clock.now
            finally:
                self.took = clock.now

    def test_an_app_that_stays_is_confirmed(self):
        port, took = self.watch(lambda t: t > 0.5)
        self.assertEqual(port, "COM9")
        self.assertLess(took, 10)

    def test_a_crash_cycle_ends_at_the_loader(self):
        # Three starts of 4.5 s with a gap each, then the loader stays.
        with self.assertRaisesRegex(flash.Failed, "loader is back"):
            self.watch(lambda t: t >= 15.6 or t % 5.2 > 0.7, loader_from=15.6)
        self.assertLess(self.took, 20)

    def test_a_port_that_keeps_leaving_is_not_confirmed(self):
        with self.assertRaises(flash.Unconfirmed):
            self.watch(lambda t: t % 5.2 > 0.7)
        self.assertLess(self.took, 20)

    def test_no_port_at_all_is_not_confirmed(self):
        with self.assertRaises(flash.Unconfirmed):
            self.watch(lambda t: False)


if __name__ == "__main__":
    unittest.main()
