# SPDX-License-Identifier: Apache-2.0

"""Tests for scripts/changelog_section.py, the release-notes extractor.

The release workflow publishes what this prints as the GitHub release body, so
a wrong boundary is a release with someone else's notes or half of its own,
and a check that passes an empty section is a release with no notes at all.

Here rather than beside the script because host-tests runs
`python -m unittest discover -s tools -p "test_*.py"` (see
tools/test_check_test_counts.py for the same arrangement).
"""

import io
import subprocess
import sys
import tempfile
import textwrap
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
SCRIPT = REPO / "scripts" / "changelog_section.py"
sys.path.insert(0, str(REPO / "scripts"))

import changelog_section as cs  # noqa: E402

LOG = textwrap.dedent("""\
    # Changelog

    Preamble text.

    ## [Unreleased]

    ## [1.3.0]

    <!-- a note to the editor -->
    ### Added
    - One thing.

    ```text
    ## not a heading
    ```

    ### Fixed
    - Another thing.


    ## [1.2.0] - 2026-11-06
    Collapsed summary.

    ## [1.1.0] - 2026-08-01
    - Old.
    """)


class SectionBody(unittest.TestCase):

    def test_prints_the_body_without_heading_or_outer_blank_lines(self):
        body = cs.section_body(LOG, "1.3.0")
        self.assertTrue(body.startswith("<!-- a note to the editor -->\n"))
        self.assertTrue(body.endswith("- Another thing.\n"))
        self.assertNotIn("## [1.3.0]", body)
        self.assertNotIn("1.2.0", body)

    def test_a_heading_inside_a_code_fence_does_not_end_the_section(self):
        self.assertIn("## not a heading", cs.section_body(LOG, "1.3.0"))

    def test_the_date_suffix_is_optional(self):
        self.assertEqual(cs.section_body(LOG, "1.2.0"), "Collapsed summary.\n")

    def test_the_last_section_runs_to_end_of_file(self):
        self.assertEqual(cs.section_body(LOG, "1.1.0"), "- Old.\n")

    def test_a_leading_v_is_accepted(self):
        self.assertEqual(cs.section_body(LOG, "v1.2.0"),
                         cs.section_body(LOG, "1.2.0"))

    def test_crlf_input(self):
        self.assertEqual(cs.section_body(LOG.replace("\n", "\r\n"), "1.2.0"),
                         "Collapsed summary.\n")

    def test_a_version_is_matched_whole_not_as_a_prefix(self):
        log = "## [1.3.0-rc1]\n- rc.\n"
        with self.assertRaisesRegex(cs.SectionError, r"no '## \[1\.3\.0\]'"):
            cs.section_body(log, "1.3.0")

    def test_a_missing_section_fails(self):
        with self.assertRaisesRegex(cs.SectionError, r"no '## \[9\.9\.9\]'"):
            cs.section_body(LOG, "9.9.9")

    def test_an_empty_section_fails(self):
        log = "## [Unreleased]\n\n## [1.3.0]\n\n\n## [1.2.0]\n- x\n"
        with self.assertRaisesRegex(cs.SectionError, "empty"):
            cs.section_body(log, "1.3.0")

    def test_a_section_of_only_comments_is_empty(self):
        log = "## [1.3.0]\n<!-- TODO\nwrite this -->\n\n## [1.2.0]\n- x\n"
        with self.assertRaisesRegex(cs.SectionError, "empty"):
            cs.section_body(log, "1.3.0")

    def test_entries_under_unreleased_fail_even_for_another_version(self):
        log = "## [Unreleased]\n- pending.\n\n## [1.3.0]\n- x\n"
        with self.assertRaisesRegex(cs.SectionError, "Unreleased"):
            cs.section_body(log, "1.3.0")

    def test_an_unreleased_heading_with_only_a_comment_passes(self):
        log = "## [Unreleased]\n<!-- nothing yet -->\n\n## [1.3.0]\n- x\n"
        self.assertEqual(cs.section_body(log, "1.3.0"), "- x\n")

    def test_a_duplicate_section_fails(self):
        log = "## [1.3.0]\n- a\n\n## [1.3.0] - 2026-12-01\n- b\n"
        with self.assertRaisesRegex(cs.SectionError, "2 times"):
            cs.section_body(log, "1.3.0")

    def test_a_malformed_date_is_named_not_skipped(self):
        log = "## [1.3.0] - 2026/12/01\n- a\n"
        with self.assertRaisesRegex(cs.SectionError, "malformed"):
            cs.section_body(log, "1.3.0")

    def test_another_level_two_heading_ends_the_section(self):
        log = "## [1.3.0]\n- a\n\n## Links\n- not notes\n"
        self.assertEqual(cs.section_body(log, "1.3.0"), "- a\n")

    def test_a_level_three_heading_does_not_end_the_section(self):
        log = "## [1.3.0]\n### Added\n- a\n"
        self.assertEqual(cs.section_body(log, "1.3.0"), "### Added\n- a\n")

    def test_a_bom_does_not_hide_entries_under_unreleased(self):
        log = "\ufeff## [Unreleased]\n- pending.\n\n## [1.3.0]\n- x\n"
        with self.assertRaisesRegex(cs.SectionError, "Unreleased"):
            cs.section_body(log, "1.3.0")

    def test_trailing_link_references_are_not_part_of_the_last_body(self):
        log = ("## [Unreleased]\n\n## [1.3.0]\n- x\n\n"
               "[Unreleased]: https://example.com/compare/v1.3.0...HEAD\n"
               "[1.3.0]: https://example.com/compare/v1.2.0...v1.3.0\n")
        self.assertEqual(cs.section_body(log, "1.3.0"), "- x\n")

    def test_link_references_are_not_unreleased_entries(self):
        log = ("## [Unreleased]\n"
               "[Unreleased]: https://example.com/compare/v1.3.0...HEAD\n\n"
               "## [1.3.0]\n- x\n")
        self.assertEqual(cs.section_body(log, "1.3.0"), "- x\n")

    def test_a_section_of_only_link_references_is_empty(self):
        log = "## [1.3.0]\n[1.3.0]: https://example.com/x\n"
        with self.assertRaisesRegex(cs.SectionError, "empty"):
            cs.section_body(log, "1.3.0")

    def test_a_link_reference_inside_a_code_fence_is_kept(self):
        log = "## [1.3.0]\n```\n[a]: b\n```\n"
        self.assertEqual(cs.section_body(log, "1.3.0"), "```\n[a]: b\n```\n")

    def test_an_inline_link_line_is_not_a_link_reference(self):
        log = "## [1.3.0]\n[docs](https://example.com): read them.\n"
        self.assertIn("[docs]", cs.section_body(log, "1.3.0"))

    def test_an_unbracketed_version_heading_is_malformed(self):
        for heading in ("## 1.3.0", "## v1.3.0 - 2026-12-01",
                        "## Unreleased"):
            with self.subTest(heading=heading):
                with self.assertRaisesRegex(cs.SectionError, "malformed"):
                    cs.section_body(heading + "\n- a\n", "1.3.0")

    def test_the_lead_placeholder_cannot_ship(self):
        log = ("## [1.3.0]\n<!-- LEAD: written separately -->\n"
               "### Added\n- x\n")
        with self.assertRaisesRegex(cs.SectionError, "LEAD"):
            cs.section_body(log, "1.3.0")

    def test_the_lead_placeholder_in_another_section_is_not_this_ones(self):
        log = ("## [Unreleased]\n\n## [1.4.0]\n<!-- LEAD: todo -->\n- y\n\n"
               "## [1.3.0]\n- x\n")
        self.assertEqual(cs.section_body(log, "1.3.0"), "- x\n")

    def test_the_lead_placeholder_is_matched_in_any_case_and_spacing(self):
        for marker in ("<!--LEAD-->", "<!--   lead: later -->",
                       "<!-- Lead -->"):
            with self.subTest(marker=marker):
                with self.assertRaisesRegex(cs.SectionError, "LEAD"):
                    cs.section_body(f"## [1.3.0]\n{marker}\n- x\n", "1.3.0")

    def test_an_entry_that_starts_with_a_bracketed_word_is_text(self):
        for entry in ("[Matter]: bridge restores state.", "[Matter]: bridge"):
            with self.subTest(entry=entry):
                log = f"## [1.3.0]\n{entry}\n"
                self.assertEqual(cs.section_body(log, "1.3.0"), entry + "\n")

    def test_such_an_entry_under_unreleased_is_an_entry(self):
        log = "## [Unreleased]\n[Matter]: bridge restores state.\n\n## [1.3.0]\n- x\n"
        with self.assertRaisesRegex(cs.SectionError, "Unreleased"):
            cs.section_body(log, "1.3.0")

    def test_definition_forms_that_are_recognised(self):
        for line in ("[a]: https://example.com",
                     "[a]: <some place>",
                     "[a]: docs/x.md#anchor",
                     "[a]: #anchor",
                     '[a]: https://example.com "Title"',
                     "[a]: https://example.com 'Title'",
                     "[a]: https://example.com (Title)",
                     "   [a]: https://example.com"):
            with self.subTest(line=line):
                self.assertIsNotNone(cs.LINK_REF.match(line))

    def test_definition_shaped_lines_with_trailing_text_are_not(self):
        for line in ("[a]: https://example.com and more words",
                     "    [a]: https://example.com",
                     "[a]: plainword"):
            with self.subTest(line=line):
                self.assertIsNone(cs.LINK_REF.match(line))

    def test_definitions_the_body_uses_are_appended_to_it(self):
        log = ("## [Unreleased]\n\n## [1.3.0]\n"
               "- See [the guide][guide], [Notes][] and [1.2.0].\n\n"
               "## [1.2.0]\n- old\n\n"
               "[unused]: https://example.com/u\n"
               "[1.2.0]: https://example.com/v1.2.0\n"
               "[Guide]: https://example.com/g\n"
               "[notes]: https://example.com/n\n")
        self.assertEqual(
            cs.section_body(log, "1.3.0"),
            "- See [the guide][guide], [Notes][] and [1.2.0].\n\n"
            "[Guide]: https://example.com/g\n"
            "[notes]: https://example.com/n\n"
            "[1.2.0]: https://example.com/v1.2.0\n")

    def test_an_inline_link_does_not_pull_in_a_definition(self):
        log = ("## [1.3.0]\n- [guide](https://example.com/inline)\n\n"
               "[guide]: https://example.com/g\n")
        self.assertEqual(cs.section_body(log, "1.3.0"),
                         "- [guide](https://example.com/inline)\n")


class CommandLine(unittest.TestCase):

    def run_main(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            code = cs.main(list(argv))
        return code, out.getvalue(), err.getvalue()

    def write(self, tmp, text):
        path = Path(tmp) / "CHANGELOG.md"
        path.write_text(text, encoding="utf-8", newline="\n")
        return path

    def test_a_failure_exits_one_with_the_reason_on_stderr(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = self.write(tmp, LOG)
            code, out, err = self.run_main("9.9.9", "--file", str(path))
        self.assertEqual(code, 1)
        self.assertEqual(out, "")
        self.assertIn("no '## [9.9.9]'", err)

    def test_a_file_with_a_bom_still_checks_unreleased(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "CHANGELOG.md"
            path.write_bytes(b"\xef\xbb\xbf## [Unreleased]\n- pending.\n\n"
                             b"## [1.3.0]\n- x\n")
            code, out, err = self.run_main("1.3.0", "--file", str(path))
        self.assertEqual(code, 1)
        self.assertEqual(out, "")
        self.assertIn("Unreleased", err)

    def test_an_unreadable_file_exits_one(self):
        with tempfile.TemporaryDirectory() as tmp:
            code, _, err = self.run_main("1.3.0", "--file",
                                         str(Path(tmp) / "missing.md"))
        self.assertEqual(code, 1)
        self.assertIn("cannot read", err)

    def test_the_script_prints_the_body_and_exits_zero(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = self.write(tmp, LOG + "\n- Non-ASCII: — µs\n")
            proc = subprocess.run(
                [sys.executable, str(SCRIPT), "1.1.0", "--file", str(path)],
                capture_output=True, timeout=60)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(proc.stdout.decode("utf-8"),
                         "- Old.\n\n- Non-ASCII: — µs\n")

    def test_the_script_fails_on_a_non_empty_unreleased(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = self.write(tmp, "## [Unreleased]\n- x\n\n## [1.3.0]\n- y\n")
            proc = subprocess.run(
                [sys.executable, str(SCRIPT), "1.3.0", "--file", str(path)],
                capture_output=True, timeout=60)
        self.assertEqual(proc.returncode, 1)
        self.assertEqual(proc.stdout, b"")
        self.assertIn(b"Unreleased", proc.stderr)


if __name__ == "__main__":
    unittest.main()
