# SPDX-License-Identifier: Apache-2.0

"""An image's stack sizes must not depend on where the build finds RadiANT.

Kconfig takes the first default it reads. As a west project (CI, and a user's
workspace) radiant/Kconfig is read before Nordic's; through
ZEPHYR_EXTRA_MODULES (this repository's apps in a plain NCS tree) after it. A
stack symbol with a default in both then has two values: csc_sensor's dual
preset had 3 KB more stack in CI than on the bench (2026-12-31).

No SDK is needed: the test holds radiant/ to the stack symbols that are known,
and every build that shares the radio through MPSL to stating its own size.
"""

import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
GATE = "RADIANT_BACKEND_NRF_GATE_MPSL"
WORKQ = "SYSTEM_WORKQUEUE_STACK_SIZE"

# Symbols of Zephyr or the SDK that radiant/ may give a stack default.
# ISR_STACK_SIZE: Nordic's Kconfig sets it only for an OpenThread RCP.
# SYSTEM_WORKQUEUE_STACK_SIZE: Nordic's sets it too, so StatedSize applies.
KNOWN = {"ISR_STACK_SIZE", WORKQ}

# Fragments that are only used on top of another one of the same folder.
ON_TOP_OF = {"matter.conf": "thread.conf"}


def kconfig_text(path):
    """The file and what it rsources from the apps, up to Kconfig.zephyr."""
    text = re.split(r'(?m)^source "Kconfig\.zephyr"', path.read_text(encoding="utf-8"))[0]
    for name in re.findall(r'(?m)^rsource "([^"*]+)"', text):
        text += kconfig_text(path.parent / name) if "radiant/" not in name else ""
    return text


def has(symbol, text):
    return re.search(rf"(?m)^CONFIG_{symbol}=(?!n\b)", text) is not None


class ModuleDefaults(unittest.TestCase):
    def test_no_new_stack_default_in_the_module(self):
        files = [REPO / "radiant" / "Kconfig", *(REPO / "radiant" / "src").rglob("Kconfig*")]
        found = set()
        for path in files:
            for name in re.findall(r"(?m)^config (\w*STACK_SIZE\w*)", path.read_text(encoding="utf-8")):
                if not name.startswith("RADIANT_"):
                    found.add(name)
        self.assertEqual(found, KNOWN)


class StatedSize(unittest.TestCase):
    def roots(self):
        return [*(REPO / "apps").glob("*"), *(REPO / "radiant" / "samples").glob("*"),
                REPO / "scripts" / "bench_ble"]

    def test_an_app_that_selects_the_gate_states_its_size(self):
        seen = 0
        for root in self.roots():
            if not (root / "Kconfig").is_file():
                continue
            whole = (root / "Kconfig").read_text(encoding="utf-8")
            if re.search(rf"(?m)^\s+select {GATE}\b", whole):
                seen += 1
                self.assertTrue(re.search(rf"(?m)^config {WORKQ}\n\s+default ",
                                          kconfig_text(root / "Kconfig")),
                                f"{root}: state {WORKQ} before Kconfig.zephyr")
        self.assertGreaterEqual(seen, 7)

    def test_a_fragment_that_sets_the_gate_states_its_size(self):
        seen = 0
        for root in self.roots():
            for conf in root.glob("*.conf"):
                text = conf.read_text(encoding="utf-8")
                if conf.name in ON_TOP_OF:
                    text += (root / ON_TOP_OF[conf.name]).read_text(encoding="utf-8")
                if has(GATE, text) and (has("BT", text) or has("NET_L2_OPENTHREAD", text)):
                    seen += 1
                    self.assertTrue(has(WORKQ, text), f"{conf}: state CONFIG_{WORKQ}")
        self.assertGreaterEqual(seen, 5)


if __name__ == "__main__":
    unittest.main()
