# SPDX-License-Identifier: Apache-2.0

"""Tests for scripts/check_links.py's anchor validation.

check_links.py fails the build on a `#fragment` that names no heading in the
target document, so its idea of GitHub's heading slug has to be GitHub's: a
slug that is wrong in either direction is a false red check or a broken link
let through. The expected slugs below are what GitHub renders for each
heading.

Here rather than beside the script because host-tests runs
`python -m unittest discover -s tools -p "test_*.py"` (see
tools/test_check_test_counts.py for the same arrangement).
"""

import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "scripts"))

import check_links as cl  # noqa: E402


class GithubSlug(unittest.TestCase):

    def check(self, heading, slug):
        self.assertEqual(cl.github_slug(heading), slug, heading)

    def test_lowercase_and_spaces(self):
        self.check("Building From Source", "building-from-source")

    def test_spaces_are_not_collapsed(self):
        self.check("a  b", "a--b")
        self.check("A - B", "a---b")

    def test_hyphen_and_underscore_kept(self):
        self.check("FE-C carriage", "fe-c-carriage")
        self.check("radiant_ant_open", "radiant_ant_open")

    def test_section_sign_and_dots_removed(self):
        self.check("§12.4.6 Weigh-in and W/kg receipts",
                   "1246-weigh-in-and-wkg-receipts")

    def test_em_dash_removed_spaces_kept(self):
        self.check("7.4.1 First measurement 2026-08-13 — the gate fails",
                   "741-first-measurement-2026-08-13--the-gate-fails")

    def test_slash_and_parentheses_removed(self):
        self.check("Proximity search (0x71)", "proximity-search-0x71")
        self.check("TX/RX path", "txrx-path")

    def test_other_punctuation_removed(self):
        self.check("What's next? 100%: done!", "whats-next-100-done")

    def test_code_span_kept_verbatim(self):
        self.check("`apps/smart_trainer` serving FE-C carriage",
                   "appssmart_trainer-serving-fe-c-carriage")
        self.check("``a `b` c``", "a-b-c")

    def test_entity_inside_code_span_is_literal(self):
        self.check("`&amp;`", "amp")

    def test_html_entities_decoded(self):
        self.check("A &amp; B", "a--b")
        self.check("&lt;tag&gt;", "tag")
        self.check("caf&eacute;", "café")

    def test_emphasis_markers_removed(self):
        self.check("**Bold** and *it* and _u_ and ~~gone~~",
                   "bold-and-it-and-u-and-gone")

    def test_double_underscore_is_strong(self):
        self.check("__init__", "init")

    def test_intraword_underscores_kept(self):
        self.check("snake_case_name", "snake_case_name")

    def test_escapes(self):
        self.check(r"\_x\_", "_x_")
        self.check(r"a \# b", "a--b")

    def test_link_text_kept_url_dropped(self):
        self.check("See [the guide](docs/guide.md#x) now", "see-the-guide-now")
        self.check("[Ref][r] link", "ref-link")
        self.check("[`code`](a.md)", "code")

    def test_image_dropped(self):
        self.check("Logo ![alt text](logo.png) here", "logo--here")

    def test_autolink_text_kept(self):
        self.check("<https://example.com/a>", "httpsexamplecoma")

    def test_html_tags_dropped_without_trimming(self):
        self.check('Foo <a id="bar"></a>', "foo-")
        self.check("A <br/> B", "a--b")
        self.check("x <!-- note --> y", "x--y")

    def test_unicode_letters_kept(self):
        self.check("Ünïcode Größe", "ünïcode-größe")
        self.check("日本語 見出し", "日本語-見出し")

    def test_emoji_removed(self):
        self.check("Done ✅", "done-")

    def test_only_decimal_and_letter_numbers_kept(self):
        # No (other number) goes, as in github-slugger; Nd and Nl stay.
        self.check("x² ½ ① 3", "x---3")
        self.check("Ⅻ ٣", "ⅻ-٣")


class Headings(unittest.TestCase):

    def test_atx_and_closing_hashes(self):
        lines = ["# One", "## Two ##", "###   Three   ", "#### Four#",
                 "####### seven is a paragraph", "#5 not a heading",
                 "   ### indented three", "    # indented four is code"]
        self.assertEqual(cl.headings(lines),
                         ["One", "Two", "Three", "Four#", "indented three"])

    def test_empty_heading(self):
        self.assertEqual(cl.headings(["#", "## ##"]), ["", ""])

    def test_setext(self):
        lines = ["Title", "=====", "", "Sub", "line two", "---", "",
                 "---", "", "- item", "---", "| a |", "---"]
        self.assertEqual(cl.headings(lines), ["Title", "Sub\nline two"])

    def test_multiline_setext_slug_drops_the_newline(self):
        # GitHub renders the soft break as a newline; the slug deletes it.
        self.assertEqual(cl.anchors_in(["Sub", "line two", "---"]),
                         {"subline-two"})

    def test_list_line_interrupts_paragraph(self):
        # The list item ends the paragraph, so --- is a thematic break and
        # there is no heading "text - item".
        self.assertEqual(cl.headings(["text", "- item", "---"]), [])
        self.assertEqual(cl.headings(["text", "# atx", "---"]), ["atx"])
        # An ordered item other than 1 cannot interrupt: still one paragraph.
        self.assertEqual(cl.headings(["text", "2. two", "---"]),
                         ["text\n2. two"])

    def test_thematic_break_ends_paragraph(self):
        self.assertEqual(cl.headings(["text", "***", "==="]), [])

    def test_blockquote_headings(self):
        lines = ["> ### Quoted", ">> ## Nested", "> Para", "> ===",
                 "> lazy", "continued", "---"]
        self.assertEqual(cl.headings(lines), ["Quoted", "Nested", "Para"])

    def test_blockquote_heading_advances_dedupe(self):
        self.assertEqual(cl.anchors_in(["> ## Dup", "", "## Dup"]),
                         {"dup", "dup-1"})

    def test_fence_inside_blockquote(self):
        lines = ["> ```", "> # code", "> ```", "> # Real"]
        self.assertEqual(cl.headings(lines), ["Real"])

    def test_list_item_heading(self):
        self.assertEqual(cl.headings(["- ## In a list", "1. # Ordered"]),
                         ["In a list", "Ordered"])

    def test_html_comment_hides_headings(self):
        lines = ["<!--", "# Hidden", "-->", "# Shown",
                 "<!-- # inline --> text", "<!-- open", "## Also hidden",
                 "close --> tail", "## After"]
        self.assertEqual(cl.headings(lines), ["Shown", "After"])

    def test_comment_marker_in_code_span_is_not_a_comment(self):
        self.assertEqual(cl.headings(["Use `<!--` to open", "", "# Kept"]),
                         ["Kept"])

    def test_fenced_code_ignored(self):
        lines = ["# Real", "```sh", "# comment", "```", "~~~~", "# x",
                 "~~~", "# still code", "~~~~", "# After",
                 "````", "```", "# inner", "````", "## Last"]
        self.assertEqual(cl.headings(lines), ["Real", "After", "Last"])

    def test_backtick_in_info_string_is_not_a_fence(self):
        lines = ["```not a fence```", "# Heading"]
        self.assertEqual(cl.headings(lines), ["Heading"])

    def test_unclosed_fence_runs_to_end(self):
        self.assertEqual(cl.headings(["# A", "```", "# B"]), ["A"])

    def test_fence_ends_paragraph(self):
        # The --- after a fence is a thematic break, not a setext underline.
        lines = ["text", "```", "code", "```", "---"]
        self.assertEqual(cl.headings(lines), [])


class Anchors(unittest.TestCase):

    def test_duplicates_numbered_in_order(self):
        lines = ["# Result", "## Result", "### Result"]
        self.assertEqual(cl.anchors_in(lines), {"result", "result-1", "result-2"})

    def test_duplicate_skips_a_literal_suffix(self):
        slugger = cl.Slugger()
        self.assertEqual([slugger.slug(h) for h in ["x-1", "x", "x"]],
                         ["x-1", "x", "x-2"])

    def test_explicit_ids(self):
        lines = ['<a id="one"></a>', "text <a name='two'></a>",
                 '<span id="three">', "```", '<a id="fenced"></a>', "```"]
        self.assertEqual(cl.explicit_ids(lines), {"one", "two", "three"})

    def test_ids_in_code_spans_and_comments_ignored(self):
        lines = ['prose `<a id="fake"></a>` here', '<!-- <a id="gone"></a> -->',
                 "<!--", '<a name="also-gone"></a>', "-->", '<a id="real"></a>']
        self.assertEqual(cl.explicit_ids(lines), {"real"})


class RenderedLines(unittest.TestCase):
    """What check (a) scans for links: link syntax shown as text is skipped."""

    def links(self, lines):
        return [cl.MD_LINK.findall(line) for line in cl.rendered_lines(lines)]

    def test_fenced_link_not_scanned(self):
        lines = ["```md", "see [x](#nope)", "```", "[ok](#real)"]
        self.assertEqual(self.links(lines), [[], [], [], ["#real"]])

    def test_code_span_link_not_scanned(self):
        self.assertEqual(self.links(["`[y](#nada)` but [z](a.md#b)"]),
                         [["a.md#b"]])

    def test_comment_link_not_scanned(self):
        self.assertEqual(self.links(["x <!-- [c](#gone) --> [d](#kept)"]),
                         [["#kept"]])

    def test_block_comment_line_is_all_html(self):
        # A line-start comment opens an HTML block: what follows --> on that
        # line is HTML too, not markdown.
        self.assertEqual(self.links(["<!-- c --> [d](#gone)"]), [[]])
        self.assertEqual(cl.headings(["<!-- c --> # Heading"]), [])
        self.assertEqual(cl.headings(["<!--", "x --> # Heading"]), [])

    def test_unclosed_inline_comment_is_literal(self):
        # An inline <!-- with no --> in its paragraph is text; it must not
        # hide the rest of the document.
        self.assertEqual(self.links(["Use <!-- here", "", "[real](missing.md)"]),
                         [[], [], ["missing.md"]])
        self.assertEqual(self.links(["Use <!-- here [a](#a)", "more [b](#b)"]),
                         [["#a"], ["#b"]])
        self.assertEqual(cl.headings(["x <!--", "# Real"]), ["Real"])

    def test_inline_comment_lookahead_stops_at_block_start(self):
        # The heading ends the paragraph, so the <!-- is literal and the
        # later --> closes nothing.
        self.assertEqual(cl.headings(["text <!-- x", "# Real heading",
                                      "more -->"]), ["Real heading"])
        for starter in ["```", "***", "---", "- item", "1. one", "<!-- c -->"]:
            lines = ["text <!-- [a](#a)", starter, "[b](#b) -->"]
            self.assertEqual(self.links(lines)[0], ["#a"], starter)
        lines = ["text <!-- [a](#a)", "> quoted -->"]
        self.assertEqual(self.links(lines)[0], ["#a"])
        # A line that only continues the paragraph does not stop it.
        lines = ["text <!-- [a](#a)", "2. not a list", "end --> [k](#k)"]
        self.assertEqual(self.links(lines), [[], [], ["#k"]])

    def test_tab_in_heading_text_kept(self):
        self.assertEqual(cl.anchors_in(["# Foo\tBar"]), {"foobar"})
        self.assertEqual(cl.anchors_in(["> ##\tTabbed\tquote"]),
                         {"tabbedquote"})

    def test_inline_comment_closed_later_in_paragraph(self):
        lines = ["a <!-- [x](#x)", "[y](#y)", "z --> [k](#k)", "", "[n](#n)"]
        self.assertEqual(self.links(lines), [[], [], ["#k"], [], ["#n"]])

    def test_block_comment_interrupts_paragraph(self):
        self.assertEqual(cl.headings(["text", "<!--", "# Hidden", "-->",
                                      "# Shown"]), ["Shown"])

    def test_indented_code_starts_no_comment_or_fence(self):
        for opener in ["    <!--", "\t<!--", "    ```md", "\t~~~"]:
            lines = ["para", "", opener, "", "[real](missing.md)", "# Head"]
            self.assertEqual(self.links(lines)[4], ["missing.md"], opener)
            self.assertEqual(cl.headings(lines), ["Head"], opener)

    def test_indented_code_hides_links(self):
        self.assertEqual(self.links(["para", "", "    [c](#code)"])[2], [])

    def test_indented_line_continuing_paragraph_is_text(self):
        self.assertEqual(self.links(["para", "    [t](#t)"])[1], ["#t"])

    def test_fence_in_list_item(self):
        lines = ["1. step", "", "    ```md", "    [x](#nope)", "    # c",
                 "    ```", "", "    [after](#after)", "", "# Top"]
        links = self.links(lines)
        self.assertEqual(links[3], [])
        self.assertEqual(links[7], ["#after"])
        self.assertEqual(cl.headings(lines), ["Top"])

    def test_list_item_continuation_paragraph(self):
        lines = ["- item", "", "  more [m](#m)", "", "      [code](#c)"]
        links = self.links(lines)
        self.assertEqual(links[2], ["#m"])
        self.assertEqual(links[4], [])

    def test_quoted_link_scanned(self):
        self.assertEqual(self.links(["> [q](other.md#x)"]), [["other.md#x"]])

    def test_one_entry_per_line(self):
        lines = ["a", "```", "b", "```", "<!--", "c", "-->", "d"]
        self.assertEqual(len(cl.rendered_lines(lines)), len(lines))


class LinkProblem(unittest.TestCase):

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        (self.root / "sub").mkdir()
        (self.root / "target.md").write_text(
            "# Overview\n\n## §3.2 Wire format — v1\n\n## Overview\n\n"
            '<a id="pinned"></a>\n\n## Größe\n', encoding="utf-8")
        (self.root / "code.c").write_text("int x;\n", encoding="utf-8")
        self.source = self.root / "sub" / "source.md"
        self.source.write_text("# Local heading\n", encoding="utf-8")

    def tearDown(self):
        self._tmp.cleanup()

    def problem(self, target):
        return cl.link_problem(self.source, target)

    def test_good_links(self):
        for target in ["../target.md", "../target.md#overview",
                       "../target.md#overview-1",
                       "../target.md#32-wire-format--v1",
                       "../target.md#pinned", "#local-heading",
                       "../target.md#gr%C3%B6%C3%9Fe", "../target.md#größe"]:
            self.assertIsNone(self.problem(target), target)

    def test_missing_file(self):
        self.assertEqual(self.problem("../nope.md#overview"), "no such file")

    def test_missing_anchor(self):
        self.assertIn("no anchor #overview-2", self.problem("../target.md#overview-2"))
        self.assertIn("no anchor", self.problem("#nowhere"))

    def test_fragment_is_case_sensitive(self):
        self.assertIn("no anchor", self.problem("../target.md#Overview"))

    def test_line_anchors_not_validated(self):
        self.assertIsNone(self.problem("../target.md#L12"))
        self.assertIsNone(self.problem("../code.c#L3-L9"))
        self.assertIsNone(self.problem("#L4"))

    def test_fragment_on_non_markdown_not_checked(self):
        self.assertIsNone(self.problem("../code.c#radiant_ant_open"))

    def test_directory_target_fragment_not_checked(self):
        self.assertIsNone(self.problem("../sub/#whatever"))

    def test_external_ignored(self):
        self.assertIsNone(self.problem("https://example.com/a.md#nope"))


class BacktickResolves(unittest.TestCase):
    """Check (b): a backtick-quoted path, with or without a #fragment."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        (self.root / "target.md").write_text(
            "# Overview\n\n<a id=\"adr-0016\"></a>\n## ADR 0016\n",
            encoding="utf-8")
        (self.root / "code.h").write_text("int x;\n", encoding="utf-8")
        self.doc = self.root / "doc.md"
        self.doc.write_text("# Doc\n", encoding="utf-8")

    def tearDown(self):
        self._tmp.cleanup()

    def resolves(self, text):
        return cl.backtick_resolves(text, self.doc, repo=self.root)

    def test_existing_bare_path(self):
        self.assertTrue(self.resolves("target.md"))
        self.assertTrue(self.resolves("code.h"))

    def test_missing_bare_path(self):
        self.assertFalse(self.resolves("nope.md"))
        self.assertFalse(self.resolves("zz#x"))

    def test_markdown_with_a_real_anchor(self):
        self.assertTrue(self.resolves("target.md#adr-0016"))
        self.assertTrue(self.resolves("target.md#overview"))

    def test_markdown_without_that_anchor(self):
        self.assertFalse(self.resolves("target.md#adr-0099"))

    def test_fragment_on_a_non_markdown_file(self):
        self.assertFalse(self.resolves("code.h#x"))

    def test_line_anchor(self):
        self.assertFalse(self.resolves("target.md#L12"))
        self.assertFalse(self.resolves("target.md#L12-L20"))

    def test_empty_fragment(self):
        self.assertFalse(self.resolves("target.md#"))


if __name__ == "__main__":
    unittest.main()
