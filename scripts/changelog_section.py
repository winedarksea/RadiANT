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
is everything up to the next `## ` heading, without the heading itself, without
link-reference definitions (`[1.3.0]: https://...`, conventionally at the end
of the file) and without leading or trailing blank lines.

Fails (exit 1, reason on stderr) when:
  - there is no section for the version, or more than one;
  - the section is empty (blank lines, HTML comments and link-reference
    definitions only);
  - the section still holds the `<!-- LEAD` placeholder marker: the lead
    paragraph has not been written, and the release body would ship without
    it;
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

HEADING = re.compile(
    r"^##[ \t]+\[(?P<name>[^\]]+)\](?:[ \t]+-[ \t]+(?P<date>\d{4}-\d{2}-\d{2}))?[ \t]*$")
COMMENT = re.compile(r"<!--.*?-->", re.S)
# A heading that names a version (or Unreleased) without HEADING's form.
VERSIONISH = re.compile(r"^##[ \t]+(?:\[|v?\d|unreleased\b)", re.I)
# A Markdown link-reference definition: `[label]: target`.
LINK_REF = re.compile(r"^ {0,3}\[[^\]]+\]:[ \t]*\S")
LEAD_MARKER = "<!-- LEAD"


class SectionError(Exception):
    pass


def sections(text: str) -> list[tuple[str, list[str]]]:
    """[(name, body lines)] for every `## [name]` section, in file order.

    A `## ` line inside a fenced code block is text, not a heading. A level-2
    heading that is not `## [name]` (with an optional date) still ends the
    section before it, and is reported as malformed if it looks like a version
    heading at all. Link-reference definitions belong to no section.
    """
    out: list[tuple[str, list[str]]] = []
    current: list[str] | None = None
    fence = None
    # A BOM in front of the first heading would hide it (and, if that heading
    # is [Unreleased], its entries).
    for line in text.removeprefix("﻿").splitlines():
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
        if current is not None and (fence is not None or not LINK_REF.match(line)):
            current.append(line)
    return out


def has_content(lines: list[str]) -> bool:
    return bool(COMMENT.sub("", "\n".join(lines)).strip())


def section_body(text: str, version: str) -> str:
    version = version.strip()
    if version[:1] in ("v", "V"):
        version = version[1:]
    found = sections(text)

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
    if any(LEAD_MARKER in line for line in body):
        raise SectionError(
            f"the '## [{version}]' section still holds the '{LEAD_MARKER}' "
            f"placeholder; write the lead paragraph before releasing")

    start, end = 0, len(body)
    while start < end and not body[start].strip():
        start += 1
    while end > start and not body[end - 1].strip():
        end -= 1
    return "\n".join(body[start:end]) + "\n"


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
