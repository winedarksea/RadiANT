#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Host tests of tools/ant_strength_accept.py: the verdict and its exit
status, and the run loop against a scripted console."""

import io
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ant_strength_accept as T  # noqa: E402

FIRST = 37


def console(missed=(), lose_line=None, span=T.SPAN_MS, attempts=T.ATTEMPTS,
            gap=520, late=0):
    """A sender's log: one transmission per attempt, none for `missed`."""
    lines = [f"[00:00:01] <inf> equipment: accept: start total=600 "
             f"first={FIRST} period_ms=500 set=10"]
    n = 0
    for k in range(attempts):
        if k in missed:
            continue
        n += 1
        if n != lose_line:
            lines.append(f"<inf> equipment: accept: page2 sent "
                         f"id={FIRST + k} set={k // 10} n={n}")
    lines.append(f"<inf> equipment: accept: done attempts={attempts} "
                 f"first={FIRST} last={FIRST + attempts - 1} span_ms={span} "
                 f"sends={n} unique={n} missing={attempts - n} dropped=0 "
                 f"max_gap_ms={gap} late={late} log_us=31")
    return lines


def verdict(lines, received=None):
    out = []
    return T.judge(lines, received, out.append), "\n".join(out)


class Judge(unittest.TestCase):
    def test_pass(self):
        code, text = verdict(console())
        self.assertEqual(code, T.PASS, text)

    def test_one_page_never_sent_fails(self):
        code, text = verdict(console(missed={123}))
        self.assertEqual(code, T.FAIL, text)
        self.assertIn(str(FIRST + 123), text)

    def test_radio_loss_is_reported_and_does_not_fail(self):
        heard = set(range(FIRST, FIRST + 600)) - set(range(FIRST, FIRST + 30))
        code, text = verdict(console(), heard)
        self.assertEqual(code, T.PASS, text)
        self.assertIn("30 of 600", text)
        self.assertIn("5.0 %", text)

    def test_a_lost_console_line_is_no_verdict(self):
        self.assertEqual(verdict(console(lose_line=300))[0], T.NO_VERDICT)

    def test_heard_but_not_logged_is_no_verdict(self):
        lines = console(missed={5})
        self.assertEqual(verdict(lines, {FIRST + 5})[0], T.NO_VERDICT)

    def test_not_the_stated_run(self):
        self.assertEqual(verdict(console(span=T.SPAN_MS + 5000))[0],
                         T.NO_VERDICT)
        self.assertEqual(verdict(console(attempts=500))[0], T.NO_VERDICT)

    def test_a_rate_not_held_is_no_verdict(self):
        code, text = verdict(console(gap=1500, late=1))
        self.assertEqual(code, T.NO_VERDICT, text)
        self.assertIn("rate was not held", text)
        self.assertEqual(verdict(console(late=T.MAX_LATE + 1))[0],
                         T.NO_VERDICT)
        self.assertEqual(verdict(console(gap=T.MAX_GAP_MS,
                                         late=T.MAX_LATE))[0], T.PASS)

    def test_unfinished_and_aborted(self):
        self.assertEqual(verdict(console()[:-1])[0], T.NO_VERDICT)
        self.assertEqual(verdict(console() + [
            "accept: aborted: stopped, after 3 attempts"])[0], T.NO_VERDICT)
        self.assertEqual(verdict([])[0], T.NO_VERDICT)

    def test_only_live_head_pages_are_heard(self):
        page = bytes([2, 0x34, 0x12, 0, 0, 0x30, 0xF4, 1])
        self.assertEqual(T.head_id(page), 0x1234)
        self.assertIsNone(T.head_id(page[:5] + bytes([0x70]) + page[6:]))
        self.assertIsNone(T.head_id(bytes([3]) + page[1:]))


class Run(unittest.TestCase):
    class Console:
        def __init__(self, lines):
            self.lines = [(x + "\r\n").encode() for x in lines] + [b""]
            self.written = b""

        def write(self, data):
            self.written += data

        def readline(self):
            return self.lines.pop(0) if self.lines else b""

    def test_runs_to_the_totals_and_saves_the_log(self):
        con, log = self.Console(console() + ["after"]), io.StringIO()
        lines, heard = T.run(con, log=log)
        self.assertIn(b"eq strength accept\r\n", con.written)
        self.assertIsNone(heard)
        self.assertNotIn("after", lines)
        self.assertEqual(verdict(lines)[0], T.PASS)
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "c.log"
            path.write_text(log.getvalue())
            self.assertEqual(T.main(["--judge", str(path)]), T.PASS)

    class Dying:
        def recv(self):
            raise OSError("stick unplugged")

    class Lost:
        lost = True

        def recv(self):
            return None

    def test_a_failed_listener_is_not_measured(self):
        for listener in (self.Dying(), self.Lost()):
            out = []
            lines, heard = T.run(self.Console(console()), listener,
                                 out=out.append)
            self.assertIsNone(heard)
            self.assertIn("not measured", "\n".join(out))
            self.assertEqual(verdict(lines, heard)[0], T.PASS)

    def test_the_loss_names_the_component(self):
        out = []
        T.judge(console(), set(), out.append, device=4321)
        self.assertIn("strength #4321", "\n".join(out))

    def test_a_crash_is_no_verdict_never_fail(self):
        with tempfile.TemporaryDirectory() as d:
            missing = str(Path(d) / "none.log")
            self.assertEqual(T.main(["--judge", missing]), T.NO_VERDICT)
        with mock.patch.dict(sys.modules, {"serial": None}):
            self.assertEqual(T.main(["--port", "COM0"]), T.NO_VERDICT)

    def test_a_silent_console_times_out(self):
        ticks = iter(range(0, 1000))
        lines, _ = T.run(self.Console([]), timeout_s=5,
                         clock=lambda: next(ticks))
        self.assertEqual(verdict(lines)[0], T.NO_VERDICT)


if __name__ == "__main__":
    unittest.main()
