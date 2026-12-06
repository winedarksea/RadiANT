# SPDX-License-Identifier: Apache-2.0

"""Assert that the paths this project's documentation points at exist.

The reorganisation into apps/ moved most of the tree and left the prose behind:
a document that says `src/main.c` now names nothing at all, and there was no way
to tell which of several hundred such mentions were stale, which were historical
on purpose, and which had simply always been wrong.

Fixing them by hand first would have left no way to know the job was finished
and no way to stop it recurring, so the checker comes first. It has three
checks at three different confidence levels, and only the first is allowed to
fail the build:

  (a) Markdown links with a relative target must resolve. This is mechanical
      and unambiguous - a broken [text](path) is a broken link, always.
      A `#fragment` on a link to a `.md` file, or a same-file `(#fragment)`
      link, must also name an anchor the target defines: a heading's GitHub
      slug (see github_slug) or an explicit `<a id="...">` / `<a name="...">`.
      A renamed heading breaks every link to it as surely as a moved file.
      Fragments on non-markdown targets are not checked (GitHub's anchors in
      source views are line numbers, which (c) handles), and neither are
      `#L<n>` fragments anywhere. Link syntax inside fenced code, code spans
      or HTML comments renders as text, so it is neither checked nor, in a
      target, counted as a heading or anchor.

  (b) Backtick-quoted things that LOOK like repository paths. Reported, never
      fatal. This one has real false positives: docs legitimately name files
      that no longer exist when describing history ("radiant_api.c, before it
      moved"), and there is no way to tell that from a stale reference by
      inspection. Promoting it to fatal needs the allowlist below to be worked
      through first; until then a warning that a human reads is worth more than
      a red check they learn to ignore.

  (c) `#L<n>` line anchors are REPORTED FOR DELETION rather than validated.
      They rot on the next edit above the line they name, and a symbol name is
      both stabler and more useful to the reader. Checking them would only
      make the rot loud; removing them fixes it.

Exit status: 1 if any markdown link is broken, or if `--strict-backticks` is
given and any suspect backtick reference exists; 0 otherwise.

Standard library only and sub-second, matching check_profile_registry.py and
check_license.py, which are its neighbours in the host-tests job.
"""

from __future__ import annotations

import argparse
import functools
import html
import re
import sys
import unicodedata
from pathlib import Path
from urllib.parse import unquote

REPO = Path(__file__).resolve().parent.parent

SKIP_DIRS = {
    ".git",
    "__pycache__",
    ".ruff_cache",
    ".pytest_cache",
    ".venv",
    ".vscode",
    "bench-logs",
    "dist",
}
SKIP_DIR_PREFIXES = ("build", "twister-out")


# A virtualenv under any name other than .venv - venv/, env/, venv312/ - holds
# thousands of third-party files, none of them ours. Every venv has a
# pyvenv.cfg at its root whatever it is called, so detect that rather than
# guessing names.
@functools.cache
def _is_venv(directory: Path) -> bool:
    return (directory / "pyvenv.cfg").is_file()


def in_virtualenv(parts: tuple[str, ...]) -> bool:
    directory = REPO
    for part in parts[:-1]:
        directory = directory / part
        if _is_venv(directory):
            return True
    return False

# [text](target) - the target group stops at whitespace or the closing paren so
# that a title (`[t](p "title")`) does not end up in the path.
MD_LINK = re.compile(r"\[[^\]]*\]\(\s*([^)\s]+)")

# Anything in backticks that looks like a path into this repository: contains a
# slash, or ends in one of the extensions this tree actually uses.
PATH_SUFFIXES = (
    ".c", ".h", ".py", ".ps1", ".cmake", ".md", ".yaml", ".yml", ".conf",
    ".overlay", ".ld", ".json", ".toml", ".txt", ".antser", ".antcap",
)
BACKTICK = re.compile(r"`([^`\n]+)`")

# Computed once at import: the real top-level directories of this repository.
# Deriving it beats hardcoding a list that goes stale the next time the tree is
# reorganised - which is the exact event that created this checker's workload.
TOP_LEVEL_DIRS = {
    p.name for p in REPO.iterdir()
    if p.is_dir() and not p.name.startswith(".")
    and p.name not in SKIP_DIRS
    and not p.name.startswith(SKIP_DIR_PREFIXES)
}

# Skipped by (a): not repository paths.
EXTERNAL_PREFIXES = ("http://", "https://", "mailto:", "#", "ftp://")

# Lines carrying this comment exempt the NEXT line from check (b). The escape
# exists so a document can name a file it is describing the removal of.
IGNORE_NEXT = "<!-- link-check: ignore-next -->"

# Deliberately-historical mentions, exempt from (b) only. Each entry is a claim
# that the path is named on purpose and does not exist - keep the reason.
BACKTICK_ALLOWLIST: dict[str, str] = {
}

# `#L12` / `#L12-L20`: line anchors, handled by (c) and never validated.
LINE_ANCHOR = re.compile(r"L\d+(-L\d+)?")


# --- GitHub heading anchors -------------------------------------------------
#
# GitHub gives each heading an anchor computed from the heading's RENDERED text
# (what the reader sees, not the markdown source), by the github-slugger rule:
# lowercase, delete every character that is not a letter, mark, decimal or
# letter number (not `²`, `½`, `①`), connector punctuation (`_`), `-` or
# space, then turn each space into `-`.
# Nothing is collapsed or trimmed: `A - B` is `a---b`, and `Foo <a id=x></a>`
# is `foo-`. A slug already used in the document gets `-1`, `-2`, ... in
# document order. So the work is in getting the rendered text right; the slug
# step itself is a one-liner.

ATX_HEADING = re.compile(r"^ {0,3}(#{1,6})(?:[ \t]+(.*?))?[ \t]*$")
ATX_CLOSING = re.compile(r"(?:^|[ \t]+)#+[ \t]*$")
SETEXT_UNDERLINE = re.compile(r"^ {0,3}(=+|-+)[ \t]*$")
FENCE_OPEN = re.compile(r"^ {0,3}(`{3,}|~{3,})(.*)$")
BLOCK_COMMENT = re.compile(r"^ {0,3}<!--")
LIST_MARKER = re.compile(r"^( {0,3})([-+*]|\d{1,9}[.)])( +|$)")
THEMATIC_BREAK = re.compile(r"^ {0,3}([-*_])(?:[ \t]*\1){2,}[ \t]*$")
# A paragraph starting like this is some other block, so an `===` / `---`
# under it does not make it a setext heading.
NOT_PARAGRAPH = re.compile(r"^(?: {4,}|\t| {0,3}(?:[-+*>|<]|\d{1,9}[.)])(?:\s|$))")
# A line that starts a new block and so ends the paragraph above it instead of
# continuing it (CommonMark's "can interrupt a paragraph": a non-empty bullet
# item, an ordered item numbered 1, an ATX heading). Fences, quotes and
# thematic breaks are handled where they are detected.
INTERRUPTS = re.compile(r"^ {0,3}(?:[-+*][ \t]+\S|1[.)][ \t]+\S|#{1,6}(?:[ \t]|$))")
# `- ## Heading`: GitHub renders a heading inside the list item, with an anchor.
LIST_ITEM_HEADING = re.compile(
    r"^ {0,3}(?:[-+*]|\d{1,9}[.)])[ \t]+(#{1,6}(?:[ \t].*)?)$")
QUOTE_MARKER = re.compile(r" {0,3}> ?")
EXPLICIT_ID = re.compile(
    r"<[A-Za-z][\w-]*\b[^>]*?\s(?:id|name)\s*=\s*([\"'])(.*?)\1")

# Placeholders for text that must reach the slug step untouched by the inline
# markdown passes below: code span contents and backslash-escaped characters.
# Private-use code points cannot occur in the docs and are not \w.
_PH_OPEN, _PH_CLOSE = "\ue000", "\ue001"
_PLACEHOLDER = re.compile(_PH_OPEN + r"(\d+)" + _PH_CLOSE)
_ASCII_PUNCT = set("!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~")

_IMAGE = re.compile(r"!\[[^\]]*\](?:\((?:[^()]|\([^)]*\))*\)|\[[^\]]*\])?")
_INLINE_LINK = re.compile(r"\[([^\]]*)\]\((?:[^()]|\([^)]*\))*\)")
_REF_LINK = re.compile(r"\[([^\]]*)\]\[[^\]]*\]")
_AUTOLINK = re.compile(r"<([A-Za-z][A-Za-z0-9+.-]{1,31}:[^<>\s]*)>")
_HTML_COMMENT = re.compile(r"<!--.*?-->", re.S)
_HTML_TAG = re.compile(r"</?[A-Za-z][\w-]*(?:\s[^<>]*)?/?>")
# `_emphasis_` / `__strong__`: only where the underscores are not intraword,
# which GFM leaves literal (snake_case stays snake_case).
_UNDERSCORE_EMPH = re.compile(
    r"(?<![^\W_])(_{1,3})(?=\S)(.+?)(?<=\S)\1(?![^\W_])", re.S)
_ENTITY = re.compile(r"&(?:#\d{1,7}|#[xX][0-9a-fA-F]{1,6}|[A-Za-z][A-Za-z0-9]*);")


def _scan(text: str) -> list[tuple[str, int, int, str]]:
    """The backslash escapes and code spans in one line of inline markdown.

    Returns (kind, start, end, value) with kind "esc" (value: the escaped
    character) or "code" (value: the span's contents as rendered). One
    left-to-right pass, because the two interact: a backslash does not escape
    inside a code span, and an escaped backtick does not open one.
    """
    found: list[tuple[str, int, int, str]] = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "\\" and i + 1 < n and text[i + 1] in _ASCII_PUNCT:
            found.append(("esc", i, i + 2, text[i + 1]))
            i += 2
            continue
        if c == "`":
            j = i
            while j < n and text[j] == "`":
                j += 1
            close = re.compile(r"(?<!`)" + "`" * (j - i) + r"(?!`)")
            m = close.search(text, j)
            if m is None:
                i = j                       # unmatched: literal backticks
                continue
            body = text[j:m.start()].replace("\n", " ")
            if len(body) >= 2 and body[0] == " " and body[-1] == " " \
                    and body.strip(" "):
                body = body[1:-1]
            found.append(("code", i, m.end(), body))
            i = m.end()
            continue
        i += 1
    return found


def _protect(text: str) -> tuple[str, list[str]]:
    """Replace code spans and backslash escapes with placeholders."""
    saved: list[str] = []
    out: list[str] = []
    pos = 0
    for _, start, end, value in _scan(text):
        out.append(text[pos:start])
        out.append(f"{_PH_OPEN}{len(saved)}{_PH_CLOSE}")
        saved.append(value)
        pos = end
    out.append(text[pos:])
    return "".join(out), saved


def mask_code(text: str) -> str:
    """`text` with each code span blanked to spaces of the same length.

    What is in backticks is shown, not rendered: a `[x](#y)` or `<a id=z>`
    there is neither a link nor an anchor.
    """
    out = list(text)
    for kind, start, end, _ in _scan(text):
        if kind == "code":
            out[start:end] = " " * (end - start)
    return "".join(out)


def heading_text(raw: str) -> str:
    """The text GitHub renders for a heading's inline markdown `raw`.

    Code spans keep their contents verbatim; link text is kept and the URL
    dropped; images, HTML tags and comments render no text; emphasis markers
    go; HTML entities and backslash escapes become the character they stand
    for.
    """
    text, saved = _protect(raw)
    text = _HTML_COMMENT.sub("", text)
    text = _IMAGE.sub("", text)
    while True:
        new = _REF_LINK.sub(r"\1", _INLINE_LINK.sub(r"\1", text))
        if new == text:
            break
        text = new
    text = _AUTOLINK.sub(r"\1", text)
    text = _HTML_TAG.sub("", text)
    while True:
        new = _UNDERSCORE_EMPH.sub(r"\2", text)
        if new == text:
            break
        text = new
    # `*` and `~` emphasis need no pass: the slug step deletes them anyway.
    text = _ENTITY.sub(lambda m: html.unescape(m.group(0)), text)
    return _PLACEHOLDER.sub(lambda m: saved[int(m.group(1))], text)


def slugify(text: str) -> str:
    """github-slugger's slug of already-rendered heading text."""
    kept = (c for c in text.lower()
            if c in " -" or unicodedata.category(c)[0] in "LM"
            or unicodedata.category(c) in ("Nd", "Nl", "Pc"))
    return "".join(kept).replace(" ", "-")


def github_slug(raw: str) -> str:
    """The slug GitHub gives a heading whose inline markdown is `raw`."""
    return slugify(heading_text(raw))


class Slugger:
    """github-slugger's de-duplication: `x`, `x-1`, `x-2`, in document order.

    The loop is the library's, not a simplification of it: a heading literally
    titled `x-1` earlier in the document pushes the second `x` on to `x-2`.
    """

    def __init__(self) -> None:
        self.occurrences: dict[str, int] = {}

    def slug(self, raw: str) -> str:
        original = result = github_slug(raw)
        while result in self.occurrences:
            self.occurrences[original] += 1
            result = f"{original}-{self.occurrences[original]}"
        self.occurrences[result] = 0
        return result


def _quote_split(line: str) -> tuple[int, str]:
    """(block-quote depth, the line with its `>` markers removed)."""
    depth = 0
    while (m := QUOTE_MARKER.match(line)):
        depth += 1
        line = line[m.end():]
    return depth, line


def _ends_paragraph(depth: int, line: str, para_depth: int) -> bool:
    """Does `line` (quote depth `depth`) end a paragraph at `para_depth`?

    A blank line does, and so does a line that starts a new block: an ATX
    heading, a fence, a thematic break or setext underline, a list item that
    can interrupt, a deeper block quote, or a block-level comment.
    """
    return (not line.strip() or depth > para_depth
            or bool(INTERRUPTS.match(line) or FENCE_OPEN.match(line)
                    or THEMATIC_BREAK.match(line)
                    or SETEXT_UNDERLINE.match(line)
                    or BLOCK_COMMENT.match(line)))


def _inline_comments(content: str, lines: list[str], i: int,
                     depth: int) -> tuple[str, int]:
    """Remove the inline HTML comments from `content`, line `i` (at `depth`).

    An inline `<!--` is a comment only if a `-->` closes it within the same
    paragraph; otherwise it is literal text. Returns the content and, for a
    comment that a later line of the paragraph closes, that line's index
    (else -1); the rest of this line is the comment's.
    """
    masked = mask_code(content)
    pos = 0
    while (start := masked.find("<!--", pos)) >= 0:
        end = masked.find("-->", start + 4)
        if end >= 0:
            content = content[:start] + content[end + 3:]
            masked = masked[:start] + masked[end + 3:]
            pos = start
            continue
        for k in range(i + 1, len(lines)):
            if _ends_paragraph(*_quote_split(lines[k]), depth):
                break                       # the paragraph ended unclosed
            if "-->" in lines[k]:
                return content[:start], k
        pos = start + 4                     # literal text
    return content, -1


def blocks(lines: list[str]):
    """One (quote depth, content) pair per line of `lines`, in order.

    Content is the line with its container prefixes removed - block-quote
    markers (`>`, nested) and a list item's continuation indent - and is ""
    where nothing renders as markdown: fenced code (fences included),
    indented code, and HTML comments. None of them holds a heading, an anchor
    or a link. A blanked line still ends the paragraph before it. Tabs are
    expanded (4-column stops) in the leading indent only.

    CommonMark's rules, as far as they matter here: a fence (at most 3 spaces
    in) runs to its closer, the end of the enclosing quote, or the end of the
    document; a block-level `<!--` (at most 3 spaces in) makes its lines HTML
    up to the line holding `-->`, or to the end of the document; an inline
    `<!--` ends with its paragraph (see _ends_paragraph), and is literal text
    if the paragraph does not close it; a line indented 4 or more past its
    container that does not continue a paragraph is indented code, where no
    fence or comment starts.

    Known approximations: `<!-->` (an empty comment) is read as an opener; a
    code span is recognised within one line only; a fence opened on the list
    marker's own line (`- ```md`) is not recognised; a line indented 4 or
    more just after a setext underline or thematic break is read as text, not
    indented code; the list continuation indent is that of the last list
    item and is dropped only by a blank line followed by an outdented line,
    so it can outlive its list; nested containers inside list items are not
    modelled beyond that indent.
    """
    fence: tuple[str, int, int] | None = None   # char, length, quote depth
    in_block_comment = False
    inline_until = -1           # line that closes an open inline comment
    list_indent = 0             # continuation indent of the open list item
    prev_blank = True
    prev_text = False           # the previous line can be continued
    for i, line in enumerate(lines):
        depth, content = _quote_split(line)
        # Tabs count as 4 columns in the indent only; heading text keeps its
        # tabs (the slug deletes them).
        lead = len(content) - len(content.lstrip(" \t"))
        content = content[:lead].expandtabs(4) + content[lead:]
        if fence is not None:
            char, length, fence_depth = fence
            if depth >= fence_depth:
                stripped = content.strip()
                if len(stripped) >= length and set(stripped) == {char}:
                    fence = None
                prev_blank, prev_text = False, False
                yield depth, ""
                continue
            fence = None                    # the enclosing quote ended
        if in_block_comment:
            if "-->" in content:
                in_block_comment = False
            prev_blank, prev_text = False, False
            yield depth, ""
            continue
        if i < inline_until:
            yield depth, ""
            continue
        if i == inline_until:
            content = content[content.find("-->") + 3:]
            content, inline_until = _inline_comments(content, lines, i, depth)
            prev_blank, prev_text = False, True
            yield depth, content
            continue
        if not content.strip():
            prev_blank, prev_text = True, False
            yield depth, ""
            continue

        # List items: lines indented to the item's content are inside it.
        indent = len(content) - len(content.lstrip(" "))
        base = 0
        if list_indent and indent >= list_indent:
            base = list_indent
            content = content[base:]
            indent -= base
        elif list_indent and prev_blank:
            list_indent = 0                 # a blank line, then outdented
        if indent >= 4 and not prev_text:
            prev_blank, prev_text = False, False
            yield depth, ""                 # indented code
            continue
        lm = LIST_MARKER.match(content)
        if lm:
            gap = len(lm.group(3))
            if gap == 0 or gap > 4:
                gap = 1
            list_indent = base + len(lm.group(1)) + len(lm.group(2)) + gap

        m = FENCE_OPEN.match(content)
        # A backtick fence's info string may not contain a backtick: that
        # line is an inline code span, not a fence.
        if m and not (m.group(1)[0] == "`" and "`" in m.group(2)):
            fence = (m.group(1)[0], len(m.group(1)), depth)
            prev_blank, prev_text = False, False
            yield depth, ""
            continue
        if BLOCK_COMMENT.match(content):
            # An HTML block: the whole line is HTML, whatever follows `-->`.
            in_block_comment = "-->" not in content[content.find("<!--") + 4:]
            prev_blank, prev_text = False, False
            yield depth, ""
            continue
        content, inline_until = _inline_comments(content, lines, i, depth)
        prev_blank, prev_text = False, not ATX_HEADING.match(content)
        yield depth, content


def headings(lines: list[str]) -> list[str]:
    """The raw inline text of every heading, ATX and setext, in order.

    Headings in block quotes count (GitHub gives them anchors, and they
    advance the duplicate counter), as do `- ## x` list-item headings; ones
    in fenced code and HTML comments do not. A setext heading's lines are
    joined with a newline, as GitHub renders them; the slug deletes it.
    """
    out: list[str] = []
    para: list[str] = []
    para_depth = 0
    lazy = False                # para took a lazy continuation line
    for depth, content in blocks(lines):
        if not content.strip():
            para = []
            continue
        if para and depth != para_depth:
            if depth < para_depth and not INTERRUPTS.match(content) \
                    and not SETEXT_UNDERLINE.match(content) \
                    and not THEMATIC_BREAK.match(content):
                para.append(content)        # lazy continuation
                lazy = True
                continue
            para = []
        if SETEXT_UNDERLINE.match(content) and para and not lazy \
                and not NOT_PARAGRAPH.match(para[0]):
            out.append("\n".join(p.strip() for p in para))
            para = []
            continue
        if THEMATIC_BREAK.match(content):
            para = []
            continue
        m = ATX_HEADING.match(content)
        if m is None and (lm := LIST_ITEM_HEADING.match(content)):
            m = ATX_HEADING.match(lm.group(1))
        if m:
            out.append(ATX_CLOSING.sub("", m.group(2) or ""))
            para = []
            continue
        if para and INTERRUPTS.match(content):
            para = []
        if not para:
            para_depth, lazy = depth, False
        para.append(content)
    return out


def explicit_ids(lines: list[str]) -> set[str]:
    """`id` / `name` attributes that render, e.g. `<a id="x"></a>`.

    Not in fenced code, HTML comments or code spans.
    """
    out: set[str] = set()
    for _, content in blocks(lines):
        out.update(m.group(2) for m in EXPLICIT_ID.finditer(mask_code(content)))
    return out


def rendered_lines(lines: list[str]) -> list[str]:
    """`lines` as check (a) scans them for links: only where links render.

    Fenced code, code spans and HTML comments show link syntax as text, so a
    `[x](#y)` in an example is not a link and must not fail the build.
    """
    return [mask_code(content) for _, content in blocks(lines)]


def anchors_in(lines: list[str]) -> set[str]:
    """Every fragment a link into this document may name."""
    slugger = Slugger()
    return {slugger.slug(h) for h in headings(lines)} | explicit_ids(lines)


@functools.cache
def anchors_of(path: Path) -> frozenset[str]:
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    return frozenset(anchors_in(lines))


def check_fragment(fragment: str, target: Path) -> bool:
    """Does `target` (a markdown file) define the anchor `fragment`?"""
    return unquote(fragment) in anchors_of(target)


def link_problem(source: Path, target: str) -> str | None:
    """Why the relative link `target` in markdown file `source` is broken.

    None when it is fine, or is not this check's business (external URLs).
    """
    if target.startswith(EXTERNAL_PREFIXES) and not target.startswith("#"):
        return None
    bare, _, fragment = target.partition("#")
    resolved = (source.parent / bare).resolve() if bare else source
    if not resolved.exists():
        return "no such file"
    if not fragment or LINE_ANCHOR.fullmatch(fragment):
        return None
    if resolved.suffix.lower() != ".md" or not resolved.is_file():
        return None
    if not check_fragment(fragment, resolved):
        return f"no anchor #{fragment} in {resolved.name}"
    return None


def iter_markdown() -> list[Path]:
    out = []
    for path in sorted(REPO.rglob("*.md")):
        parts = path.relative_to(REPO).parts
        if any(p in SKIP_DIRS for p in parts):
            continue
        if any(p.startswith(SKIP_DIR_PREFIXES) for p in parts[:-1]):
            continue
        if in_virtualenv(parts):
            continue
        out.append(path)
    return out


def looks_like_repo_path(text: str) -> bool:
    """Is this backticked text a path INTO THIS REPOSITORY?

    Deliberately strict, because the first version of this function was not and
    the result was 766 reports that no one would ever read. Three quarters of
    them were not repository paths at all: bare extensions (`.conf`, `.antcap`)
    used as nouns, glob patterns (`tools/test_*.py`), filename placeholders
    (`<date>-<backend>.json`), and paths into the NCS tree
    (`nrf/samples/openthread/cli`). A check that cannot be read is not a check,
    so the rule is now: it must start with a real top-level directory of this
    repository. Bare filenames like `ant_verify.py` are dropped on purpose -
    they are ambiguous, extremely common, and almost never the stale ones.
    """
    if text.startswith(EXTERNAL_PREFIXES) or " " in text:
        return False
    if "/" not in text:
        return False
    # Globs, placeholders and command fragments are prose, not paths.
    if any(c in text for c in "*?<>;|$"):
        return False
    first = text.split("/", 1)[0]
    return first in TOP_LEVEL_DIRS


def backtick_resolves(text: str, path: Path, repo: Path = REPO) -> bool:
    """Does the backtick-quoted path `text`, in markdown file `path`, resolve?

    A bare path resolves if it exists relative to the repository root or to
    the document. A path with a `#fragment` resolves only when the file is an
    existing markdown file and the fragment is a non-empty heading or `<a id>`
    anchor that check_fragment() confirms - never a line anchor, never an
    empty fragment, never a non-markdown file.
    """
    if "#" not in text:
        return (repo / text).exists() or (path.parent / text).exists()
    bare, _, fragment = text.partition("#")
    if not fragment or LINE_ANCHOR.fullmatch(fragment):
        return False
    for candidate in (repo / bare, path.parent / bare):
        if candidate.is_file() and candidate.suffix == ".md":
            return check_fragment(fragment, candidate)
    return False


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--strict-backticks", action="store_true",
                        help="promote check (b) from warning to failure")
    args = parser.parse_args()

    broken: list[str] = []       # (a) - fatal
    suspect: list[str] = []      # (b) - warning by default
    anchors: list[str] = []      # (c) - reported

    files = iter_markdown()
    n_links = 0
    n_fragments = 0

    for path in files:
        rel = path.relative_to(REPO).as_posix()
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()

        rendered = rendered_lines(lines)
        for lineno, (line, prose) in enumerate(zip(lines, rendered), start=1):
            ignored = lineno >= 2 and IGNORE_NEXT in lines[lineno - 2]

            # (a) markdown links
            for target in MD_LINK.findall(prose):
                if target.startswith("#"):
                    n_fragments += 1
                elif target.startswith(EXTERNAL_PREFIXES):
                    continue
                else:
                    n_links += 1
                    bare, _, anchor = target.partition("#")
                    if anchor and LINE_ANCHOR.fullmatch(anchor):
                        anchors.append(f"{rel}:{lineno}: {target}")
                problem = link_problem(path, target)
                if problem:
                    broken.append(f"{rel}:{lineno}: {target} ({problem})")

            # (b) backtick-quoted paths
            if ignored:
                continue
            for text in BACKTICK.findall(line):
                if not looks_like_repo_path(text):
                    continue
                if text in BACKTICK_ALLOWLIST:
                    continue
                if backtick_resolves(text, path):
                    continue
                suspect.append(f"{rel}:{lineno}: `{text}`")

    print(f"check_links: {len(files)} markdown files, {n_links} relative links, "
          f"{n_fragments} same-file anchor links")

    if anchors:
        print(f"\n{len(anchors)} line anchor(s) - prefer a symbol name; these "
              f"rot on the next edit above the line:", file=sys.stderr)
        for a in anchors[:40]:
            print(f"  {a}", file=sys.stderr)

    if suspect:
        label = "ERROR" if args.strict_backticks else "warning"
        print(f"\n{len(suspect)} backtick-quoted path(s) that do not resolve "
              f"({label} - some are deliberately historical):", file=sys.stderr)
        for s in suspect[:60]:
            print(f"  {s}", file=sys.stderr)
        if len(suspect) > 60:
            print(f"  ... and {len(suspect) - 60} more", file=sys.stderr)

    if broken:
        print(f"\n{len(broken)} BROKEN markdown link(s):", file=sys.stderr)
        for b in broken:
            print(f"  {b}", file=sys.stderr)
        return 1

    if suspect and args.strict_backticks:
        return 1

    print("check_links: OK - every relative markdown link and anchor resolves")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
