# SPDX-License-Identifier: Apache-2.0
"""Compare the security code's size with the figures last recorded in
scripts/security_size.toml.

    python scripts/check_security_size.py security-text=8070 pairing-text=4016

Prints every figure and its growth on every run, so that slow growth shows,
and adds the same table to $GITHUB_STEP_SUMMARY when that is set. Growth of up
to 512 B is a warning. More than that is an error, and so is anything that
could not be compared: a figure not recorded, not measured or not a number.

Not a fixed ceiling (owner ruling 2026-12-26): the chip has most of its flash
free, and a ceiling a few bytes away stopped security fixes, not waste.
"""

import argparse
import datetime
import os
import re
import sys
import tomllib
from pathlib import Path

RECORDED = Path(__file__).resolve().parent / "security_size.toml"
MAX_GROWTH = 512


class SizeError(Exception):
    pass


def load(path):
    """{name: {bytes, date, commit}}, every field checked."""
    try:
        data = tomllib.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, tomllib.TOMLDecodeError) as e:
        raise SizeError(f"cannot read the recorded figures: {e}") from e
    for name, fig in data.items():
        if (not isinstance(fig, dict) or set(fig) != {"bytes", "date", "commit"}
                or type(fig["bytes"]) is not int or fig["bytes"] <= 0
                or type(fig["date"]) is not datetime.date
                or not re.fullmatch(r"[0-9a-f]{7,40}", str(fig["commit"]))):
            raise SizeError(f"{name}: want bytes, date and commit, got {fig}")
    return data


def compare(recorded, measured):
    """(table rows, warnings, errors) for {name: text of the measured size}."""
    rows, warnings, errors = [], [], []
    for name in sorted(set(recorded) - set(measured)):
        errors.append(f"{name} is recorded but was not measured")
    for name, text in measured.items():
        if name not in recorded:
            errors.append(f"{name} has no recorded figure in scripts/security_size.toml")
            continue
        if not re.fullmatch(r"[1-9][0-9]*", text):
            errors.append(f"{name} was not measured: got {text!r}")
            continue
        fig, now = recorded[name], int(text)
        growth = now - fig["bytes"]
        rows.append(f"| {name} | {now} B | {fig['bytes']} B | {growth:+d} B "
                    f"| {fig['date']}, {fig['commit']} |")
        if growth <= 0:
            continue
        told = (f"{name} is {now} B, {growth} B more than the {fig['bytes']} B recorded "
                f"on {fig['date']} at {fig['commit']}. ")
        update = (f"set bytes = {now} for [{name}] in scripts/security_size.toml, with "
                  "today's date and this commit, and say in the commit message what grew")
        if growth > MAX_GROWTH:
            errors.append(f"{told}More than {MAX_GROWTH} B at once stops the release. "
                          f"Find out what grew. If it is meant, {update}.")
        else:
            warnings.append(f"{told}To record it, {update}.")
    return rows, warnings, errors


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--recorded", default=RECORDED, type=Path)
    ap.add_argument("sizes", nargs="+", metavar="name=bytes")
    args = ap.parse_args(argv)
    measured = dict(s.partition("=")[::2] for s in args.sizes)
    try:
        rows, warnings, errors = compare(load(args.recorded), measured)
    except SizeError as e:
        rows, warnings, errors = [], [], [str(e)]
    report = ["### Security code size", "",
              "| Part | Now | Recorded | Growth | Recorded on, at |",
              "|---|---:|---:|---:|---|", *rows, ""]
    report += [f"**Error:** {e}\n" for e in errors]
    report += [f"**Warning:** {w}\n" for w in warnings]
    print("\n".join(report))
    for w in warnings:
        print(f"::warning title=Security code grew::{w}")
    for e in errors:
        print(f"::error title=Security code size::{e}")
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(report) + "\n")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
