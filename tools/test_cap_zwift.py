# SPDX-License-Identifier: Apache-2.0

"""scripts/cap_zwift.ps1 -Interface captures one device, or stops.

It used to fall back to the whole hub when nothing matched, which records
other devices' traffic. The script runs for real under a driver whose
Start-Process stands in for USBPcapCMD: it answers the device listing and
notes the capture command, so no USBPcap and no USB is touched.

LOCAL ONLY: needs Windows and powershell.exe, and skips elsewhere.
"""

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parent.parent / "scripts" / "cap_zwift.ps1"
POWERSHELL = shutil.which("powershell.exe") if os.name == "nt" else None

DRIVER = r"""
param($Script, $Root, [switch]$All, $Match)
$env:ProgramFiles = $Root
function Start-Process {
    param($FilePath, $ArgumentList, [switch]$NoNewWindow, [switch]$Wait,
          [switch]$PassThru, $RedirectStandardOutput, $RedirectStandardError)
    if ($ArgumentList -contains '--extcap-config') {
        Copy-Item "$Root\tree.txt" $RedirectStandardOutput
        return
    }
    Set-Content "$Root\capture.txt" ($ArgumentList -join ' ')
    throw 'capture started'
}
$opt = @{ Interface = '\\.\USBPcap2'; Out = "$Root\out.pcap"; All = $All }
if ($Match) { $opt.DeviceMatch = $Match }
& $Script @opt
"""


def device(address, name, parent=None):
    """One line of USBPcapCMD --extcap-config, as recorded in
    docs/ti-dongle-usb-identity.md."""
    return (f"value {{arg=99}}{{value={address}}}{{display=[{address}] {name}}}"
            "{enabled=true}" + (f"{{parent={parent}}}" if parent else ""))


MOUSE = device(3, "USB Input Device")
HUB = device(2, "Generic USB Hub")
STICK = device(6, "Silicon Labs CP210x USB to UART Bridge", parent=2)
STICK_2 = device(7, "ANT USB-m")
# An interface of a composite device: its value is not an address.
INTERFACE = device("4_2", "ANT USB-m", parent=4)


@unittest.skipIf(POWERSHELL is None, "needs Windows and powershell.exe")
class InterfaceMatch(unittest.TestCase):
    def capture(self, *tree, extra=()):
        """The arguments the capture would start with, or None, and what the
        script printed."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "USBPcap").mkdir()
            (root / "USBPcap" / "USBPcapCMD.exe").touch()
            (root / "tree.txt").write_text("\n".join(tree), encoding="ascii")
            driver = root / "driver.ps1"
            driver.write_text(DRIVER, encoding="ascii")
            run = subprocess.run(
                [POWERSHELL, "-NoProfile", "-NonInteractive",
                 "-ExecutionPolicy", "Bypass", "-File", str(driver),
                 str(SCRIPT), str(root), *extra],
                capture_output=True, text=True, timeout=60)
            started = root / "capture.txt"
            args = started.read_text().split() if started.exists() else None
            # PowerShell wraps an error to the console width.
            return args, "".join((run.stdout + run.stderr).split())

    def assert_only(self, args, address):
        self.assertIsNotNone(args)
        self.assertEqual(args[-2:], ["--devices", address])
        self.assertNotIn("-A", args)

    def test_a_device_behind_a_hub_is_found(self):
        args, _ = self.capture(HUB, MOUSE, STICK, INTERFACE)
        self.assert_only(args, "6")

    def test_no_match_stops(self):
        args, said = self.capture(HUB, MOUSE, INTERFACE)
        self.assertIsNone(args)
        self.assertIn("0deviceson", said)
        self.assertIn("[3]USBInputDevice", said)

    def test_two_matches_stop(self):
        args, said = self.capture(HUB, STICK, STICK_2)
        self.assertIsNone(args)
        self.assertIn("2deviceson", said)

    def test_an_address_picks_one_of_two(self):
        args, _ = self.capture(HUB, STICK, STICK_2, extra=("-Match", r"\[7\]"))
        self.assert_only(args, "7")

    def test_all_captures_the_hub_without_a_match(self):
        args, _ = self.capture(extra=("-All",))
        self.assertIsNotNone(args)
        self.assertEqual(args[-1], "-A")


if __name__ == "__main__":
    unittest.main()
