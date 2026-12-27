# SPDX-License-Identifier: Apache-2.0
"""Tests for scripts/ship_manifest.py and release/shipping.toml.

The real manifest is loaded and written out the way a ship-* job does it, and
each kind of mistake in a row is refused. scripts/build_all.ps1 and
release.yml are read as text, to catch a second copy of a row coming back.
"""

import io
import json
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "scripts"))

import ship_manifest as sm  # noqa: E402

REAL = sm.MANIFEST.read_text(encoding="utf-8")


def github_env(text):
    """What the runner makes of a GITHUB_ENV file of NAME<<DELIMITER blocks."""
    env, lines = {}, text.split("\n")
    while lines and lines != [""]:
        name, delim = lines.pop(0).split("<<")
        end = lines.index(delim)
        env[name] = "\n".join(lines[:end])
        lines = lines[end + 1:]
    return env


class ManifestCase(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)

    def edited(self, old, new):
        self.assertIn(old, REAL)
        path = self.tmp / "shipping.toml"
        path.write_text(REAL.replace(old, new, 1), encoding="utf-8")
        return path

    def refused(self, old, new, why):
        with self.assertRaisesRegex(sm.ManifestError, why):
            sm.load(self.edited(old, new))


class RealManifest(ManifestCase):
    def test_every_dongle_row_has_the_shared_lines_and_its_own(self):
        rows = sm.load()
        dongles = {n: r for n, r in rows.items() if r["kind"] == "dongle"}
        self.assertEqual(len(dongles), 6)
        for name, row in dongles.items():
            for line in ("CONFIG_RADIANT_CRC_REPAIR=y", "CONFIG_RADIANT_PROFILE_SANITY=y",
                         "CONFIG_RADIANT_HOT_PATH_O2=y"):
                self.assertIn(line, row["assert_config"], name)
        self.assertIn("CONFIG_WS2812_STRIP_SPI=y", rows["ship-feather"]["assert_config"])

    def test_a_row_as_the_workflow_loads_it(self):
        out = self.tmp / "env"
        out.write_text("", encoding="utf-8")
        with redirect_stdout(io.StringIO()):
            self.assertEqual(sm.main(["--row", "ship-feather", "--github-env", str(out)]), 0)
        env = github_env(out.read_text(encoding="utf-8"))
        asserts = env.pop("ASSERT_CONFIG").split("\n")
        self.assertEqual(env, {
            "BOARD": "adafruit_feather_nrf52840/nrf52840/uf2", "RADIO": "core",
            "EXTRA_CONF": "rgb.conf", "EXTRA_OVERLAY": "rgb_feather.overlay",
            "TRANSPORT": "USB_LEGACY", "ARTIFACT": "radiant_dongle.uf2",
            "PACKAGE": "uf2", "OFFSET": "0x26000"})
        self.assertEqual(asserts, sm.load()["ship-feather"]["assert_config"])

    def test_json_holds_every_row(self):
        buf = io.StringIO()
        with redirect_stdout(buf):
            self.assertEqual(sm.main(["--json"]), 0)
        self.assertEqual({r.pop("name"): r for r in json.loads(buf.getvalue())}, sm.load())

    def test_no_second_copy_of_a_row(self):
        names = sm.artifacts(sm.load())
        for path in (REPO / "scripts" / "build_all.ps1",
                     REPO / ".github" / "workflows" / "release.yml"):
            code = [ln for ln in path.read_text(encoding="utf-8").splitlines()
                    if not ln.lstrip().startswith("#")]
            found = [ln.strip() for ln in code
                     if any(n in ln for n in names)]
            self.assertEqual(found, [], f"{path.name} names a shipping file; "
                             "its row is in release/shipping.toml")


class Refused(ManifestCase):
    def test_a_missing_field(self):
        self.refused("offset = 0x1000\n", "", r"ship-nrf52840dongle: missing \['offset'\]")

    def test_a_misspelled_field(self):
        self.refused('overlay = "rgb_f', 'overley = "rgb_f', r"unknown \['overley'\]")

    def test_an_unknown_kind(self):
        self.refused('kind = "file"\n', 'kind = "files"\n', "kind is 'files'")

    def test_a_line_break_that_would_set_another_variable(self):
        self.refused('conf = "rgb.conf"', 'conf = "rgb.conf\\nRADIO=stub"', "ship-feather.conf")
        self.refused('conf = "rgb.conf"', 'conf = "rgb.conf\\n"', "ship-feather.conf")
        self.refused('"CONFIG_LED_STRIP=y"', '"CONFIG_LED_STRIP=y\\nX"', "assert_config")

    def test_an_empty_value(self):
        self.refused('board = "nrf52840dongle/nrf52840"', 'board = ""', "board")

    def test_an_address_that_is_not_a_number(self):
        self.refused("offset = 0x1000", 'offset = "0x1000"', "not an address")

    def test_an_assertion_that_could_never_match(self):
        self.refused('"# CONFIG_LED_STRIP is not set"', '"CONFIG_LED_STRIP is not set"', "neither")

    def test_an_assertion_twice(self):
        self.refused('"CONFIG_LED_STRIP=y"', '"CONFIG_RADIANT_CRC_REPAIR=n"', "CRC_REPAIR appears twice")

    def test_no_shared_lines(self):
        self.refused("[dongle]", "[dongles]", "want a .dongle. table")

    def test_a_file_name_twice(self):
        self.refused("radiant_dongle_promicro_synth.uf2", "radiant_dongle_promicro.uf2", "appears twice")

    def test_a_path_as_a_file_name(self):
        self.refused('"radiant_sbom.spdx.json"', '"../sbom.json"', "artifact")

    def test_a_checksum_file_as_a_file_name(self):
        self.refused('"radiant_sbom.spdx.json"', '"a.uf2.sha256"', "checksum")

    def test_a_build_folder_twice(self):
        self.refused('dir = "promicro_synth"', 'dir = "promicro"', "folder promicro appears twice")

    def test_a_broken_file(self):
        self.refused("[dongle]", "[dongle", "shipping.toml")

    def test_a_refused_row_writes_nothing(self):
        out = self.tmp / "env"
        bad = self.edited("offset = 0x1000\n", "")
        for args in (["--row", "ship-feather", "--manifest", str(bad)],
                     ["--row", "ship-nothing"]):
            buf = io.StringIO()
            with redirect_stdout(buf), redirect_stderr(buf):
                self.assertEqual(sm.main([*args, "--github-env", str(out)]), 1)
            self.assertIn("::error::", buf.getvalue())
            self.assertFalse(out.exists())


if __name__ == "__main__":
    unittest.main()
