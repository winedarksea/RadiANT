# SPDX-License-Identifier: Apache-2.0
"""Opening a dongle does not repeat a SET_CONFIGURATION that is already active.

On Linux the repeat resets the host's data toggles but not the device's
(Zephyr's new USB stack ignores it), and the first request is then lost.
"""
from __future__ import annotations

import os
import sys
import types
import unittest
import unittest.mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

try:
    import ant_probe
    import usb.core
except SystemExit:  # pyusb missing: ant_probe exits rather than raising
    ant_probe = None
except ImportError:
    ant_probe = None


class FakeDev:
    """A one-configuration device; `active` None means not configured."""

    def __init__(self, active):
        self.active = active
        self.reads = 0
        self.sets = 0

    def __getitem__(self, index):
        return types.SimpleNamespace(bConfigurationValue=[1][index])

    def get_active_configuration(self):
        self.reads += 1
        if self.active is None:
            raise usb.core.USBError("Configuration not set")
        return types.SimpleNamespace(bConfigurationValue=self.active)

    def set_configuration(self):
        self.sets += 1
        self.active = 1

    def is_kernel_driver_active(self, interface):
        return False


@unittest.skipIf(ant_probe is None, "pyusb is not installed")
class EnsureConfigured(unittest.TestCase):
    def on(self, platform, dev):
        with unittest.mock.patch.object(ant_probe.sys, "platform", platform):
            ant_probe.ensure_configured(dev)
        return dev

    def test_an_active_configuration_is_not_set_again(self):
        self.assertEqual(self.on("linux", FakeDev(1)).sets, 0)
        self.assertEqual(self.on("darwin", FakeDev(1)).sets, 0)

    def test_it_is_set_when_missing_or_different(self):
        self.assertEqual(self.on("linux", FakeDev(None)).sets, 1)
        self.assertEqual(self.on("linux", FakeDev(2)).sets, 1)

    def test_windows_keeps_the_call_and_asks_the_device_nothing(self):
        dev = self.on("win32", FakeDev(1))
        self.assertEqual((dev.sets, dev.reads), (1, 0))

    def test_open_device_goes_through_it(self):
        dev = FakeDev(1)
        with unittest.mock.patch.object(ant_probe, "_backends", return_value=[None]), \
                unittest.mock.patch.object(ant_probe, "PIDS", (0x1009,)), \
                unittest.mock.patch.object(ant_probe.usb.core, "find",
                                           return_value=[dev]), \
                unittest.mock.patch.object(ant_probe.sys, "platform", "linux"):
            self.assertIs(ant_probe.open_device(False), dev)
        self.assertEqual(dev.sets, 0)

    def test_no_tool_sets_the_configuration_itself(self):
        here = os.path.dirname(os.path.abspath(__file__))
        users = []
        for name in sorted(os.listdir(here)):
            if name.endswith(".py") and not name.startswith("test_"):
                with open(os.path.join(here, name), encoding="utf-8") as f:
                    if ".set_configuration()" in f.read():
                        users.append(name)
        self.assertEqual(users, ["ant_probe.py"])


if __name__ == "__main__":
    unittest.main()
