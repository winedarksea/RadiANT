# SPDX-License-Identifier: Apache-2.0

"""Print one version's section of CHANGELOG.md: the body of a release.

The release workflow publishes this text as the GitHub release's notes, so the
changelog is the one place release notes are written. It also runs on a manual
dispatch, before any tag exists, so a missing or empty section shows up in the
dry run rather than on release day.

Usage:
    python scripts/changelog_section.py 1.3.0
    python scripts/changelog_section.py v1.3.0 --file path/to/CHANGELOG.md

The heading may be `## [1.3.0]` or `## [1.3.0] - 2026-12-10`; the date is
optional so a section can be curated before the release day is known. The body
is everything up to the next `## ` heading, without the heading itself and
without leading or trailing blank lines.

Link-reference definitions (`[1.3.0]: https://...`, conventionally at the end
of the file) belong to no section. The ones whose label the body uses
(`[text][label]`, `[label][]` or `[label]`) are appended to the body, so its
reference links still resolve on the release page. A line counts as a
definition only in CommonMark's shape - `[label]:`, then a destination that is
`<...>` or one non-space run containing `/`, `:` or `#`, then an optional
quoted or parenthesised title and nothing else - so an entry that merely
starts with a bracketed word (`[Matter]: bridge restores state.`) stays text.

Fails (exit 1, reason on stderr) when:
  - there is no section for the version, or more than one;
  - the section is empty (blank lines, HTML comments and link-reference
    definitions only);
  - the section still holds the `<!-- LEAD` placeholder marker (any case):
    the lead paragraph has not been written, and the release body would ship
    without it;
  - a level-2 heading looks like a version but is not `## [<version>]` with an
    optional ` - YYYY-MM-DD` (`## 1.3.0`, `## [1.3.0] 2026-12-10`);
  - `## [Unreleased]` holds any entries: a release cut while entries sit
    there ships notes that leave them out.

Standard library only and sub-second, matching the other checks in host-tests.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
CHANGELOG = REPO / "CHANGELOG.md"

BOM = "\ufeff"
HEADING = re.compile(
    r"^##[ \t]+\[(?P<name>[^\]]+)\](?:[ \t]+-[ \t]+(?P<date>\d{4}-\d{2}-\d{2}))?[ \t]*$")
COMMENT = re.compile(r"<!--.*?-->", re.S)
# A heading that names a version (or Unreleased) without HEADING's form.
VERSIONISH = re.compile(r"^##[ \t]+(?:\[|v?\d|unreleased\b)", re.I)
# A link-reference definition, in CommonMark's shape (see the docstring).
LINK_REF = re.compile(
    r"^ {0,3}\[(?P<label>[^\]]+)\]:[ \t]*"
    r"(?:<[^>]*>|[^\s<]*[/:#][^\s]*)"
    r"(?:[ \t]+(?:\"[^\"]*\"|'[^']*'|\([^)]*\)))?[ \t]*$")
# Labels a body uses: [text][label], [label][] and the shortcut [label].
REF_USE = re.compile(r"\]\[([^\]]+)\]|\[([^\]]+)\]\[\]|\[([^\]]+)\](?![\[(:])")
LEAD_MARKER = re.compile(r"<!--\s*LEAD", re.I)


class SectionError(Exception):
    pass


def norm_label(label: str) -> str:
    """CommonMark matches labels case-insensitively, whitespace collapsed."""
    return " ".join(label.split()).casefold()


def parse(text: str) -> tuple[list[tuple[str, list[str]]], dict[str, str]]:
    """([(name, body lines)] for every `## [name]` section in file order,
    {normalised label: definition line} for every link-reference definition).

    A `## ` line inside a fenced code block is text, not a heading, and a
    definition-shaped line there is text too. A level-2 heading that is not
    `## [name]` (with an optional date) still ends the section before it, and
    is reported as malformed if it looks like a version heading at all.
    """
    out: list[tuple[str, list[str]]] = []
    defs: dict[str, str] = {}
    current: list[str] | None = None
    fence = None
    # A BOM in front of the first heading would hide it (and, if that heading
    # is [Unreleased], its entries).
    for line in text.removeprefix(BOM).splitlines():
        stripped = line.lstrip()
        if fence is None and stripped.startswith(("```", "~~~")):
            fence = stripped[:3]
        elif fence is not None and stripped.startswith(fence):
            fence = None
        elif fence is None and line.startswith("## "):
            m = HEADING.match(line)
            if m:
                current = []
                out.append((m.group("name").strip(), current))
                continue
            if VERSIONISH.match(line):
                raise SectionError(
                    f"malformed version heading {line.strip()!r}: expected "
                    f"'## [<version>]' or '## [<version>] - YYYY-MM-DD'")
            current = None
            continue
        elif fence is None and (m := LINK_REF.match(line)):
            defs.setdefault(norm_label(m.group("label")), line.strip())
            continue
        if current is not None:
            current.append(line)
    return out, defs


def sections(text: str) -> list[tuple[str, list[str]]]:
    return parse(text)[0]


def has_content(lines: list[str]) -> bool:
    return bool(COMMENT.sub("", "\n".join(lines)).strip())


def used_definitions(lines: list[str], defs: dict[str, str]) -> list[str]:
    """The definitions whose label the body uses, in first-use order."""
    used: list[str] = []
    for m in REF_USE.finditer("\n".join(lines)):
        label = norm_label(next(g for g in m.groups() if g is not None))
        line = defs.get(label)
        if line is not None and line not in used:
            used.append(line)
    return used


def section_body(text: str, version: str) -> str:
    version = version.strip()
    if version[:1] in ("v", "V"):
        version = version[1:]
    found, defs = parse(text)

    unreleased = [body for name, body in found if name.lower() == "unreleased"]
    if any(has_content(body) for body in unreleased):
        raise SectionError(
            "## [Unreleased] holds entries; move them into the release's "
            "section (or out of the changelog) before releasing")

    matches = [body for name, body in found if name == version]
    if not matches:
        raise SectionError(f"no '## [{version}]' section in the changelog")
    if len(matches) > 1:
        raise SectionError(f"'## [{version}]' appears {len(matches)} times")
    body = matches[0]
    if not has_content(body):
        raise SectionError(f"the '## [{version}]' section is empty")
    if any(LEAD_MARKER.search(line) for line in body):
        raise SectionError(
            f"the '## [{version}]' section still holds the '<!-- LEAD' "
            f"placeholder; write the lead paragraph before releasing")

    start, end = 0, len(body)
    while start < end and not body[start].strip():
        start += 1
    while end > start and not body[end - 1].strip():
        end -= 1
    lines = body[start:end]
    refs = used_definitions(lines, defs)
    if refs:
        lines = lines + [""] + refs
    return "\n".join(lines) + "\n"


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description=__doc__.splitlines()[0],
        epilog="Fails on a missing, duplicated or empty section, on entries "
               "under [Unreleased], on a malformed version heading, and on a "
               "section that still holds the '<!-- LEAD' placeholder.")
    ap.add_argument("version", help="release version, e.g. 1.3.0 (a leading v is ignored)")
    ap.add_argument("--file", type=Path, default=CHANGELOG,
                    help="changelog to read (default: the repository's CHANGELOG.md)")
    args = ap.parse_args(argv)

    try:
        # utf-8-sig: a BOM left in front of the first heading would hide it.
        text = args.file.read_text(encoding="utf-8-sig")
    except OSError as exc:
        print(f"changelog_section: cannot read {args.file}: {exc}", file=sys.stderr)
        return 1
    try:
        body = section_body(text, args.version)
    except SectionError as exc:
        print(f"changelog_section: {args.file.name}: {exc}", file=sys.stderr)
        return 1
    if hasattr(sys.stdout, "reconfigure"):  # not on a test's StringIO
        sys.stdout.reconfigure(encoding="utf-8", newline="\n")
    sys.stdout.write(body)
    return 0


if __name__ == "__main__":
    sys.exit(main())
