#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The timing offset of docs/radiant-actuator.md section 13.1.1, from its text.

The pattern and the slave's rule are written from that section alone, not from
radiant_fast_offset.c or gen_fast_offset_vectors.py. They are checked against
the section's table and against fast_offset_vectors.h, which the suite
radiant.api.fast_offset checks against the C code.
"""
import os
import re
import unittest

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
PERIOD = 273 * 1000000 / 32768


def read(*parts):
    with open(os.path.join(ROOT, *parts), encoding="utf-8") as f:
        return f.read()


def d(dev, tt, k):
    if k == 0:
        return 0
    x = dev + 65536 * (tt >> 4) + 16777216 * k
    x = (x ^ (x >> 16)) * 0x85EBCA6B % 2**32
    x = (x ^ (x >> 13)) * 0xC2B2AE35 % 2**32
    return (x ^ (x >> 16)) % 1001


def table():
    text = read("docs", "radiant-actuator.md")
    section = text.split("#### 13.1.1 ")[1].split("\n### ")[0]
    for m in re.finditer(r"^\| (\d+), `0x(\w\w)` \|(.*)\|$", section, re.M):
        yield int(m[1]), int(m[2], 16), [int(v) for v in m[3].split("|")]


def header():
    text = read("radiant", "tests", "api", "src", "fast_offset_vectors.h")
    for m in re.finditer(r"\{(\d+), 0x(\w\w), \{([^}]*)\}\}", text):
        yield int(m[1]), int(m[2], 16), [int(v) for v in m[3].split(",") if v.strip()]


def find_place(dev, tt, frames):
    """Steps 1 to 4: frames as (place on the grid, time). The slot number of
    the last frame once it is proved, or None."""
    left, proof = set(range(30)), False
    for (p0, t0), (p1, t1) in zip(frames, frames[1:]):
        n = p1 - p0
        rest, tol = t1 - t0 - n * PERIOD, 50 + 2 * n
        left = {(k + n) % 30 for k in left}
        left = {k for k in left
                if abs(rest - (d(dev, tt, k) - d(dev, tt, (k - n) % 30))) <= tol}
        proof = proof or abs(rest) > tol
        if not left:
            left, proof = set(range(30)), False
        if len(left) == 1 and proof:
            return p1, left.pop()
    return None


class FastOffsetText(unittest.TestCase):
    def test_the_table_of_the_section(self):
        rows = list(table())
        self.assertGreaterEqual(len(rows), 2)
        for dev, tt, row in rows:
            self.assertEqual(row, [d(dev, tt, k) for k in range(10)], dev)

    def test_the_vectors_the_c_suite_checks(self):
        rows = {(dev, tt): row for dev, tt, row in header()}
        for (dev, tt), row in rows.items():
            self.assertEqual(row, [d(dev, tt, k) for k in range(30)], dev)
        for dev, tt, row in table():
            self.assertEqual(row, rows[dev, tt][:10], "not in the header")

    def test_the_example_gap(self):
        self.assertEqual(-682, d(30001, 5, 2) - d(30001, 5, 1))

    def test_a_slave_finds_its_place_from_any_slot(self):
        for dev, tt, _ in header():
            for start in range(30):
                for step in (1, 2, 7):     # every frame, and with some missed
                    frames = [(p, p * PERIOD + d(dev, tt, p % 30))
                              for p in range(start, start + 30 * step, step)]
                    got = find_place(dev, tt, frames)
                    self.assertIsNotNone(got, (dev, start, step))
                    self.assertEqual(got[0] % 30, got[1], (dev, start, step))

    def test_a_master_that_delays_nothing_gives_no_proof(self):
        for dev in range(1, 65536, 218):
            self.assertIsNone(find_place(dev, 5, [(p, p * PERIOD) for p in range(100)]))


if __name__ == "__main__":
    unittest.main()
