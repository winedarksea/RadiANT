#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""What a lever does until a press has ended: docs/radiant-actuator.md section
14.4.1, from its text.

The waits and the rule for *already there* are written from that section alone,
not from rm_link.c. They are checked against the section's vectors, against the
rows that the suite remote.link checks the C code with, and against the table in
rm_link.c.
"""
import itertools
import os
import re
import unittest

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
# the time before beacon 1 and between two later ones: the vectors' columns
COLUMNS = [(250, 250), (60, 60), (8, 8), (250, 8)]


def read(*parts):
    with open(os.path.join(ROOT, *parts), encoding="utf-8") as f:
        return f.read()


def tables():
    """The number rows of the section's two tables: the waits, the vectors."""
    section = read("docs", "radiant-actuator.md").split("#### 14.4.1 ")[1].split("\n## ")[0]
    waits, vectors = {}, {}
    for line in section.splitlines():
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if not line.strip().startswith("|") or not cells[0].isdigit():
            continue
        numbers = [[int(n) for n in c.split()] for c in cells[1:]]
        if len(numbers) == 3:
            waits[int(cells[0])] = [n[0] for n in numbers]
        else:
            vectors[int(cells[0])] = numbers
    return waits, vectors


WAITS, VECTORS = tables()


def tries(slot, first_gap, gap, most=5):
    """Rules 1, 3, 4 and 6: the beacons an input made 1 ms before beacon 1 is
    tried on, when no try is acknowledged."""
    def w(n, beacon):
        slow = (first_gap if beacon == 1 else gap) >= 60
        return WAITS[slot % 8][n - 1] if slow and n <= 3 else slot

    on = [1]
    beacon = 1                       # the one heard last
    while len(on) < most:
        n, passed = len(on), 0
        while w(n, beacon) > passed:
            beacon += 1
            passed += 1
        if 1 + (beacon - 1) * gap >= 1000:
            break                    # handed over here: too old
        beacon += 1
        on.append(beacon)
    return on


class LeverRetryText(unittest.TestCase):
    def test_the_vectors_of_the_section(self):
        self.assertEqual(sorted(WAITS), list(range(8)))
        self.assertEqual(sorted(VECTORS), [*range(8), 9])
        for slot, row in VECTORS.items():
            self.assertEqual(row, [tries(slot, *c) for c in COLUMNS], slot)

    def test_the_rows_the_c_suite_checks(self):
        text = read("apps", "remote", "tests", "link", "src", "two_levers.c")
        text = text.split("test_the_waits_of_the_text)")[1].split("\n}\n")[0]
        rows = {int(m[1]): [[int(n) for n in c.split(",")]
                            for c in re.findall(r"\{ ([\d, ]+) \}", m[2])]
                for m in re.finditer(r"^\t\t\{ (\d+), \{ (.*) \} \},$", text, re.M)}
        self.assertEqual(rows, VECTORS)

    def test_the_table_of_the_code(self):
        text = read("apps", "remote", "src", "rm_link.c")
        text = text.split("retry_slow[8][3] = {")[1].split("};")[0]
        rows = [[int(n) for n in r.split(",")] for r in re.findall(r"\{ ([\d, ]+) \}", text)]
        self.assertEqual(rows, [WAITS[s] for s in range(8)])

    def test_every_two_slots_are_apart_at_4_hz(self):
        for a, b in itertools.combinations(range(8), 2):
            on = [set(tries(s, 250, 250)) for s in (a, b)]
            alone = min((on[0] ^ on[1]) & {2, 3, 4}, default=None)
            self.assertIsNotNone(alone, (a, b))
            other = on[1] if alone in on[0] else on[0]
            self.assertGreater(max(other), alone, (a, b))

    def test_already_there(self):
        """`known` is the newest press known to be accepted, `newest` the one
        that was, `press` the one whose *pressed* was lost."""
        for known in (0, 100, 250):
            for ahead in range(1, 12):
                mistaken = False
                for newest in range(known, known + ahead):
                    # 14.4: *released* is read as P or 1-3 ahead of it
                    read_as = newest + (known + ahead - newest) % 4
                    mistaken |= read_as == newest
                counts = (known + ahead) % 256 - known % 256
                counts = counts % 256 <= 3
                self.assertEqual(counts, not mistaken, (known, ahead))


if __name__ == "__main__":
    unittest.main()
