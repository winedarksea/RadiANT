# SPDX-License-Identifier: Apache-2.0
"""Tests for scripts/check_security_size.py, with made-up sizes: at or under
the recorded figure, a little over, exactly at and past the 512 B limit, and
every way a figure can be missing, which must fail and not pass."""

import io
import os
import re
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "scripts"))

import check_security_size as css  # noqa: E402

RECORDED = """\
[security-text]
bytes = 8000
date = 2026-01-02
commit = "abcdef12"

[pairing-text]
bytes = 4000
date = 2026-01-02
commit = "abcdef12"
"""


class CheckSecuritySize(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.recorded = Path(tmp.name) / "size.toml"
        self.summary = Path(tmp.name) / "summary.md"

    def check(self, security="8000", pairing="4000", recorded=RECORDED, sizes=None):
        """(exit code, stdout, step summary)"""
        self.recorded.write_text(recorded, encoding="utf-8")
        self.summary.write_text("", encoding="utf-8")
        if sizes is None:
            sizes = [f"security-text={security}", f"pairing-text={pairing}"]
        out = io.StringIO()
        with mock.patch.dict(os.environ, {"GITHUB_STEP_SUMMARY": str(self.summary)}), \
                redirect_stdout(out):
            rc = css.main(["--recorded", str(self.recorded), *sizes])
        return rc, out.getvalue(), self.summary.read_text(encoding="utf-8")

    def test_at_or_under_the_figure_passes_and_still_reports(self):
        for size, growth in (("8000", "+0 B"), ("7900", "-100 B")):
            rc, out, summary = self.check(security=size)
            self.assertEqual(rc, 0)
            self.assertNotIn("::", out)
            for text in (out, summary):
                self.assertIn(f"| security-text | {size} B | 8000 B | {growth} |", text)
                self.assertIn("| pairing-text | 4000 B | 4000 B | +0 B |", text)

    def test_a_little_over_warns_and_says_how_to_record_it(self):
        for size, growth in (("8001", 1), ("8512", 512)):
            rc, out, summary = self.check(security=size)
            self.assertEqual(rc, 0, size)
            self.assertIn("::warning ", out)
            self.assertNotIn("::error", out)
            self.assertIn(f"+{growth} B", summary)
            self.assertIn("**Warning:**", summary)
            self.assertIn(f"set bytes = {size} for [security-text] in "
                          "scripts/security_size.toml", summary)

    def test_more_than_512_over_fails(self):
        for kw in ({"security": "8513"}, {"pairing": "4513"}):
            rc, out, summary = self.check(**kw)
            self.assertEqual(rc, 1, kw)
            self.assertIn("::error ", out)
            self.assertIn("**Error:**", summary)

    def test_a_figure_that_is_not_recorded_fails(self):
        rc, out, _ = self.check(recorded=RECORDED.split("[pairing-text]")[0])
        self.assertEqual(rc, 1)
        self.assertIn("pairing-text has no recorded figure", out)
        for broken in (RECORDED.replace("bytes = 8000\n", ""),
                       RECORDED.replace("bytes = 8000", "bytes = 0"),
                       RECORDED.replace("bytes = 8000", 'bytes = "8000"'),
                       RECORDED.replace('commit = "abcdef12"\n', "", 1),
                       RECORDED.replace("date = 2026-01-02\n", "", 1),
                       "", "not toml"):
            self.assertEqual(self.check(recorded=broken)[0], 1, broken)

    def test_no_file_of_figures_fails(self):
        with redirect_stdout(io.StringIO()), mock.patch.dict(os.environ):
            os.environ.pop("GITHUB_STEP_SUMMARY", None)
            self.assertEqual(css.main(["--recorded", str(self.recorded), "security-text=1"]), 1)

    def test_a_size_that_was_not_measured_fails(self):
        # Empty, zero or below: an image or a section was not found.
        for size in ("", "0", "-101388", "8000 B"):
            self.assertEqual(self.check(security=size)[0], 1, size)
        self.assertEqual(self.check(sizes=["security-text=8000"])[0], 1)

    def test_release_yml_measures_what_is_recorded(self):
        recorded = css.load(css.RECORDED)
        text = (REPO / ".github" / "workflows" / "release.yml").read_text(encoding="utf-8")
        call = re.search(r"python app/scripts/check_security_size\.py((?:.*\\\n)*.*)", text)[1]
        self.assertEqual(set(re.findall(r'"([\w-]+)=\$\(\(', call)), set(recorded))
        self.assertIn("|| fail=1", call)


if __name__ == "__main__":
    unittest.main()
