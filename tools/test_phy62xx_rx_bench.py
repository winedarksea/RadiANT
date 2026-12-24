# SPDX-License-Identifier: Apache-2.0
"""The host side of radiant/port/phy62xx/rx_bench: what the scripts and the
image must agree on, and the A/B and wrong-value analysis on made-up runs."""

import contextlib
import io
import json
import math
import random
import re
import struct
import sys
import tempfile
import threading
import time
import types
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BENCH = ROOT / "radiant" / "port" / "phy62xx" / "rx_bench"
sys.path.insert(0, str(BENCH))

import pb_console as pc  # noqa: E402
import strap_ab as ab  # noqa: E402
from rx_settings import SETTINGS  # noqa: E402

# radiant/tests/phy62xx_rx_bench/src/test_core.c has the same two lists.
GOLDEN_NULL = bytes.fromhex("898C838881 8D8482 8A858B80808C8882 8B8A89848D838581".replace(" ", ""))
GOLDEN_BLE = bytes.fromhex("8B8D8A898C88 8A898D8C888B".replace(" ", ""))

STATUS = ("RXSTATUS run=0 windows={} delivered={} differs=0 lost_lines=0 regs_changed=0 "
          "engine_lost=0 late=0 unused_stack=900 collisions=0 arm_late=0 arm_busy=0 search_ms=0")
CLEAN_LINE = "W 12 3 C 0012d687 78010a04ff0000140114507fb6 -61 -12 40 -"


def line(n, setting, outcome, t_us, payload, fixed=None):
    raw = "-" if outcome in "NU" else (b"\x78\x01\x0a" + payload + b"\x7f\xb6").hex()
    return (f"W {n} {setting} {outcome} {t_us & 0xFFFFFFFF:08x} {raw} -61 -12 40 "
            + (fixed.hex() if outcome == "R" else "-"))


def status_of(lines, locks=1):
    """main.c's counters for these lines: a frame ends each search."""
    ws = [w for w in (pc.parse_window(x) for _, x in lines) if w]
    return STATUS.format(len(ws), sum(w.outcome in "CR" for w in ws) + locks)


def recording(rate, seed=1, blocks=200, stick_hears=0.93, wrong=(), settings=(6, 7), planned=2):
    """A strap at 246 ms a frame and what both ends print of it. rate: usable
    share by setting; wrong: window numbers whose accepted HR is off."""
    rng = random.Random(seed)
    block = [0, 0, 0, *settings]
    dealt = ab.deal(block, seed, blocks * len(block))
    lines, stick, t0 = [], [], 1_700_000_000.0
    for n, s in enumerate(dealt):
        t = n * 8070 / 32768
        beat = int(t * 1.2)
        payload = struct.pack("<BBHHBB", (n // 4 % 2) << 7, 0xFF, 0, beat * 853 & 0xFFFF,
                              beat & 0xFF, 72 + int(t) // 40 % 5)
        if rng.random() < stick_hears:
            stick.append([t0 + t + 0.004 + rng.random() * 0.003, payload.hex()])
        us = int((t + 4290) * 1e6)          # wraps five seconds in
        got = payload[:7] + bytes([payload[7] ^ 0x40]) if n in wrong else payload
        if n in wrong or rng.random() < rate[s]:
            o = "R" if n in wrong or rng.random() < 0.1 else "C"
            lines.append([t0 + t, line(n, s, o, us, got, got)])
        else:
            lines.append([t0 + t, line(n, s, rng.choice("XU"), us, payload)])
    return {"args": {"dev": 8265, "type": 0x78, "period": 8070, "seed": seed,
                     "planned": planned},
            "started": t0, "stopped": t0 + len(dealt) * 8070 / 32768, "cut_short": None, "block": block, "dropped": [],
            "regs": {}, "rxstatus": [status_of(lines)],
            "lines": lines, "stick": stick}


class Agreement(unittest.TestCase):
    """The scripts against the C sources they talk to."""

    def test_the_settings_fit_the_images_list(self):
        text = (BENCH / "rxb_core.h").read_text(encoding="utf-8")
        allowed = {int(a, 16): int(b, 16) for a, b in
                   re.findall(r"\{0x([0-9A-F]{8})u, 0x([0-9A-F]{8})u\}", text)}
        self.assertEqual(7, len(allowed))
        self.assertNotIn(0x400300DC, allowed)      # the LNA's supply
        self.assertLessEqual(len(SETTINGS), 10)
        self.assertEqual(list(range(1, len(SETTINGS) + 1)), [s.n for s in SETTINGS])
        for s in SETTINGS:
            self.assertEqual(0, s.mask & ~allowed[s.addr], s.name)
            self.assertEqual(0, s.value & ~s.mask, s.name)
            self.assertNotEqual(s.default, s.value, s.name)
            if s.default is not None:
                self.assertEqual(0, s.default & ~s.mask, s.name)
            self.assertTrue(s.source)

    def test_the_deal_is_the_images(self):
        half = [0x88 | i for i in range(6)]
        null = [0x80 | i for i in range(6)] + half
        self.assertEqual(GOLDEN_NULL, bytes(ab.deal(null, 20261216, 24)))
        self.assertEqual(GOLDEN_BLE, bytes(ab.deal(half, 20261216, 12)))
        c = (ROOT / "radiant/tests/phy62xx_rx_bench/src/test_core.c").read_text(encoding="utf-8")
        for name, want in (("golden_null", GOLDEN_NULL), ("golden_ble", GOLDEN_BLE)):
            body = re.search(name + r"\[\d+\] = \{([^}]*)\}", c).group(1)
            self.assertEqual(want, bytes(int(x, 16) for x in re.findall(r"0x\w\w", body)))

    def test_the_outcome_letters_are_the_images(self):
        text = (BENCH / "rxb_core.h").read_text(encoding="utf-8")
        self.assertIn('return "NUWAXTPRC"', text)

    def test_the_longest_block_fits_the_images_line(self):
        size = int(re.search(r"static char line\[(\d+)\]",
                             (BENCH / "main.c").read_text(encoding="utf-8")).group(1))
        self.assertLess(len("block " + " ".join(["0"] * 22 + [str(s.n) for s in SETTINGS])), size)


class Lines(unittest.TestCase):
    def test_a_clean_window(self):
        w = pc.parse_window(CLEAN_LINE)
        self.assertEqual((12, 3, "C", 0x12D687, -61, -12),
                         (w.n, w.setting, w.outcome, w.t_us, w.rssi, w.foff))
        self.assertEqual("04ff000014011450", w.payload.hex())
        self.assertIsNone(w.seq)

    def test_a_repaired_numbered_window(self):
        w = pc.parse_window("W 5 0 R 00000010 78010a04ff0000140114507fb6 -80 4 9 "
                            "0034128b0000ff78 4660 8b")
        self.assertEqual("0034128b0000ff78", w.payload.hex())
        self.assertEqual((0x1234, 0x8B), (w.seq, w.cond))

    def test_a_cut_or_contradicting_line_is_refused(self):
        for i in range(len(CLEAN_LINE)):
            self.assertIsNone(pc.parse_window(CLEAN_LINE[:i]), CLEAN_LINE[:i])
        self.assertIsNone(pc.parse_window(CLEAN_LINE.replace(" C ", " U ")))
        self.assertIsNone(pc.parse_window(CLEAN_LINE.replace(" C ", " R ")))
        self.assertIsNone(pc.parse_window("RXSTATUS run=1"))

    def test_the_clock_wraps_and_may_step_back(self):
        u = pc.Unwrap()
        self.assertEqual([0xFFFFFFF0, 0x100000010, 0x100000008, 0x100000100],
                         [u(t) for t in (0xFFFFFFF0, 0x10, 0x08, 0x100)])


class Analysis(unittest.TestCase):
    def run_on(self, *runs):
        with tempfile.TemporaryDirectory() as d:
            paths = []
            for i, r in enumerate(runs):
                paths.append(str(Path(d) / f"{i}.json"))
                Path(paths[-1]).write_text(json.dumps(r))
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                rc = ab.analyse(paths)
        return rc, out.getvalue()

    def counting(self, d, name, value):
        """The recording, with another value of one of its final counters."""
        return {**d, "rxstatus": [re.sub(rf"\b{name}=\d+", f"{name}={value}", d["rxstatus"][0])]}

    def usable(self, d, a, b):
        return sum(pc.parse_window(x).outcome in "CR" for _, x in d["lines"][a:b])

    def row(self, text, name):
        return next(x for x in text.splitlines() if x.strip().startswith(name))

    def test_a_better_setting_needs_two_recordings(self):
        rate = {0: 0.8, 6: 0.95, 7: 0.8}
        rc, one = self.run_on(recording(rate, 1))
        self.assertEqual(0, rc, one)
        self.assertIn("confirm in a second", self.row(one, "offset+20k"))
        rc, two = self.run_on(recording(rate, 1), recording(rate, 2))
        self.assertEqual(0, rc, two)
        self.assertIn("KEEP", self.row(two, "offset+20k"))
        self.assertIn("leave", self.row(two, "offset+40k"))

    def test_settings_that_do_nothing_are_rarely_better(self):
        hits = 0
        for seed in range(1, 41):
            d = recording({0: 0.8, 6: 0.8, 7: 0.8}, seed, blocks=60)
            use = ab.compare_settings(ab.by_block([(d, ab.windows(d)[0])], "CR"))
            hits += any(use[s].p <= 0.05 / 2 for s in (6, 7))
        self.assertLessEqual(hits, 6)      # 5 % of 40 is 2

    def false_positives(self, base, others, runs=40):
        """How often a setting equal to the default passes at 0.05 / 10, with
        eight others at `others`."""
        rng, hits = random.Random(5), 0
        for _ in range(runs):
            blocks = [[(s, int(rng.random() < (others if s > 2 else base)))
                       for s in [0, 0, 0, *range(1, 11)]] for _ in range(185)]
            hits += ab.compare_settings(blocks)[1].p <= 0.005
        return hits

    def test_the_other_settings_do_not_make_one_better(self):
        # At 0.5 % or less each, 3 of 40 or more has a chance of 0.1 %.
        self.assertLessEqual(self.false_positives(0.5, 0.98), 2)
        self.assertLessEqual(self.false_positives(0.3, 0.0), 2)

    def test_the_chance_is_exact(self):
        # One block, setting 1 usable and all three defaults not: 1 in 4.
        one = [(1, 1), (0, 0), (0, 0), (0, 0)]
        self.assertAlmostEqual(0.25, ab.compare_settings([one])[1].p)
        self.assertAlmostEqual(1 / 64, ab.compare_settings([one] * 3)[1].p)
        # Uneven blocks, against every way counted by hand: 1/4 * 1/3 * 1.
        uneven = [one, one[:3], [(1, 1), (0, 1)]]
        self.assertAlmostEqual(1 / 12, ab.compare_settings(uneven)[1].p)

    def test_the_chance_of_many_blocks(self):
        # One of four usable in each block, the setting's as often as dealing
        # gives: about even. Past 1030 blocks a float cannot hold the counts.
        hit, miss = [(1, 1), (0, 0), (0, 0), (0, 0)], [(1, 0), (0, 1), (0, 0), (0, 0)]
        for n in (100, 1040, 4000):
            p = ab.compare_settings([hit, miss, miss, miss] * (n // 4))[1].p
            self.assertTrue(0.5 < p < 0.55, (n, p))
        # Against the same sum in floats, while those still can.
        want = sum(math.comb(100, i) * 0.25 ** i * 0.75 ** (100 - i) for i in range(35, 101))
        self.assertAlmostEqual(want, ab.compare_settings([hit] * 35 + [miss] * 65)[1].p, 12)

    def test_dead_settings_do_not_hide_a_better_one(self):
        rng, hits = random.Random(6), 0
        rate = {0: 0.85, 1: 1.0, **dict.fromkeys(range(2, 7), 0.85), **dict.fromkeys(range(7, 11), 0)}
        for _ in range(20):
            blocks = [[(s, int(rng.random() < rate[s])) for s in [0, 0, 0, *range(1, 11)]]
                      for _ in range(185)]
            hits += ab.compare_settings(blocks)[1].p <= 0.005
        self.assertGreaterEqual(hits, 18)

    def test_a_gain_is_against_the_default_of_the_same_blocks(self):
        # Setting 7 is equal to the default, and only in the worse recording.
        a = recording(dict.fromkeys((0, 6, 7), 0.7), 1)
        b = recording(dict.fromkeys((0, 6), 0.95), 2, settings=(6,))
        use = ab.compare_settings(ab.by_block([(d, ab.windows(d)[0]) for d in (a, b)], "CR"))
        only = ab.compare_settings(ab.by_block([(a, ab.windows(a)[0])], "CR"))
        self.assertAlmostEqual(only[7].gain, use[7].gain)
        self.assertAlmostEqual(use[7].rate - use[7].base, use[7].gain)
        self.assertLess(abs(use[7].gain), 8)

    def test_a_worse_minute_is_not_a_setting(self):
        # Every setting falls together halfway: the blocks keep that apart.
        a = recording({0: 0.95, 6: 0.95, 7: 0.95}, 3)
        b = recording({0: 0.4, 6: 0.4, 7: 0.4}, 3)
        half = len(a["lines"]) // 2
        a["lines"][half:] = b["lines"][half:]
        _, text = self.run_on(a)
        self.assertIn("leave", self.row(text, "offset+20k"))
        self.assertIn("leave", self.row(text, "offset+40k"))

    def test_one_wrong_heart_rate_fails(self):
        d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4, stick_hears=1.0, wrong=(500,))
        rc, text = self.run_on(d)
        self.assertEqual(1, rc, text)
        self.assertIn("window 500 R", text)
        self.assertIn("1 wrong HR", text)
        self.assertIn("FAIL: 1 wrong", text)

    def test_a_wrong_heart_rate_the_stick_missed_is_not_a_pass(self):
        d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4, stick_hears=1.0, wrong=(500,))
        del d["stick"][500]
        rc, text = self.run_on(d)
        self.assertEqual(2, rc, text)
        self.assertIn("the stick missed it", text)

    def test_no_stick_is_not_a_pass(self):
        d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4)
        d["stick"] = []
        rc, text = self.run_on(d)
        self.assertEqual(2, rc, text)

    def test_a_right_value_the_stick_missed_is_vouched_for(self):
        rc, text = self.run_on(recording({0: 0.9, 6: 0.9, 7: 0.9}, 5, stick_hears=0.8))
        self.assertEqual(0, rc, text)
        self.assertRegex(text, r"[1-9]\d* vouched")

    def test_misses_before_a_lost_lock_are_left_out(self):
        # The image prints LOST before the line of the eighth miss, 17.
        d = recording({0: 1.0, 6: 1.0, 7: 1.0}, 6, blocks=5)
        gone = [[0, line(n, 0, "U", n * 246000, b"")] for n in range(10, 18)]
        d["lines"] = d["lines"][:10] + gone[:7] + [[0, "LOST 18"], gone[7]] + d["lines"][18:]
        ws, notes = ab.windows(d)
        self.assertEqual([*range(10), *range(18, 25)], [w.n for _, w in ws])
        self.assertEqual((8, 1), (notes["before a lost lock"], notes["locks lost"]))

    def test_a_miss_after_a_lost_lock_counts(self):
        d = recording({0: 1.0, 6: 1.0, 7: 1.0}, 6, blocks=4)
        d["lines"][10:20] = [[0, "LOST 10"], [0, line(10, 0, "U", 10 * 246000, b"")],
                             *d["lines"][11:20]]
        self.assertEqual(20, len(ab.windows(d)[0]))

    def test_slots_without_a_window_are_in_the_goals_share(self):
        d = recording({0: 1.0, 6: 1.0, 7: 1.0}, 6, blocks=100)
        d["stopped"] += 125 * 8070 / 32768        # 500 windows in 625 slots
        d["rxstatus"] = [d["rxstatus"][0].replace("collisions=0", "collisions=25")
                         .replace("arm_late=0", "arm_late=4").replace("search_ms=0", "search_ms=24600")]
        _, text = self.run_on(d)
        self.assertIn("with repair 100.0 % while locked", text)
        self.assertRegex(text, r"of all 625 slots: 80\.0 % usable \(goal 95\)")
        self.assertIn("125 without a window: 25 collisions, 4 late and 0 busy arms, 24.6 s", text)

    def test_misses_before_a_lost_lock_are_in_the_goals_share(self):
        d = recording({0: 1.0, 6: 1.0, 7: 1.0}, 6, blocks=100)
        dealt = ab.deal(d["block"], 6, 500)
        gone = [[0, line(n, dealt[n], "U", n * 246000, b"")] for n in range(492, 500)]
        kept, n0 = dealt[:492].count(0), dealt.count(0)
        d["lines"] = d["lines"][:492] + gone[:7] + [[0, "LOST 500"], gone[7]]
        _, text = self.run_on(d)
        self.assertIn(f"of all 500 slots: {100 * kept / n0:.1f} % usable", text)

    def test_the_ends_the_stick_did_not_hear_are_counted_apart(self):
        d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4, stick_hears=1.0)
        accepted = sum(w.outcome in "CR" for _, w in ab.windows(d)[0])
        first = next(i for i in range(1, 9) if self.usable(d, 0, i) == 2)
        d["stick"] = d["stick"][first:]
        rc, text = self.run_on(d)
        self.assertEqual(0, rc, text)
        self.assertIn(f"PASS: no wrong heart rate in {accepted - 2} accepted frames; "
                      "2 more outside the stick's recording", text)

    def test_more_than_three_the_stick_was_not_there_for_is_not_a_pass(self):
        for n, want in ((3, 0), (4, 2)):
            d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4, stick_hears=1.0)
            first = next(i for i in range(1, 9) if self.usable(d, 0, i) == n)
            d["stick"] = d["stick"][first:]
            rc, text = self.run_on(d)
            self.assertEqual(want, rc, text)
        self.assertIn("4 frames of 0.json are outside the stick's recording", text)

    def test_a_stick_that_stopped_early_is_not_a_pass(self):
        d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4, stick_hears=1.0)
        d["stick"] = d["stick"][:500]
        rc, text = self.run_on(d)
        self.assertEqual(2, rc, text)

    def test_a_delivered_payload_that_differs_makes_the_run_suspect(self):
        d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4)
        rc, text = self.run_on(self.counting(d, "differs", 1))
        self.assertEqual(2, rc, text)
        self.assertIn("SUSPECT", text)

    def test_a_lost_line_may_have_held_a_wrong_heart_rate(self):
        d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4, wrong=(500,))
        self.assertEqual(1, self.run_on(d)[0])
        whole = d["lines"][500]
        for left, why in ((None, "1 of 1000 windows without a line"),
                          ([whole[0], whole[1][:-3]], "1 cut lines"),
                          ([whole[0], whole[1][9:]], "1 of 1000 windows without a line")):
            d["lines"][500:501] = [left] if left else []
            rc, text = self.run_on(d)
            self.assertEqual(2, rc, text)
            self.assertIn("SUSPECT: " + why, text)
            d["lines"][500:501 if left else 500] = [whole]

    def test_the_last_window_without_a_line_shows(self):
        d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4)
        d["lines"].pop()
        rc, text = self.run_on(d)
        self.assertEqual(2, rc, text)
        self.assertIn("1 of 1000 windows without a line", text)

    def test_counters_that_say_the_run_is_not_whole(self):
        d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4)
        real = pc.fields(d["rxstatus"][0])["delivered"]
        for name, value, want in (("lost_lines", 1, 2), ("regs_changed", 1, 2),
                                  ("delivered", real + 1, 2), ("delivered", real - 1, 2),
                                  ("engine_lost", 2, 0)):
            rc, text = self.run_on(self.counting(d, name, value))
            self.assertEqual(want, rc, f"{name}={value}\n{text}")
            self.assertRegex(text, rf"{name}={value}|{value} frames delivered")

    def test_cut_counters_are_not_a_pass(self):
        d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4)
        d["rxstatus"] = [d["rxstatus"][0].split(" lost_lines")[0]]
        rc, text = self.run_on(d)
        self.assertEqual(2, rc, text)
        self.assertIn("the final counters are cut", text)

    def test_each_lock_delivers_one_frame_more(self):
        d = recording({0: 1.0, 6: 1.0, 7: 1.0}, 6, blocks=5)
        gone = [[0, line(n, 0, "U", n * 246000, b"")] for n in range(10, 18)]
        lines = d["lines"][:10] + gone[:7] + [[0, "LOST 18"], gone[7]]
        # Stopped before a window of the new lock: it may have come or not.
        for tail, locks, want in ((d["lines"][18:], 2, []), (d["lines"][18:], 1, ["not whole"]),
                                  ([], 1, []), ([], 2, []), ([], 3, ["not whole"])):
            st = pc.fields(status_of(lines + tail, locks))
            got = ab.not_whole({"lines": lines + tail}, st, 0)
            self.assertEqual(bool(want), bool(got), (locks, got))

    def test_a_wrong_payload_with_the_right_heart_rate_is_a_count(self):
        d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4, stick_hears=1.0)
        d["stick"][500][1] = "ff" + d["stick"][500][1][2:]
        rc, text = self.run_on(d)
        self.assertEqual(0, rc, text)
        self.assertIn("1 wrong payload", text)

    def test_recordings_past_the_plan_show(self):
        rate = {0: 0.8, 6: 0.95, 7: 0.8}
        runs = [recording(rate, i, planned=2) for i in (1, 2, 3)]
        self.assertIn("1 recording of 2 planned", self.run_on(runs[0])[1])
        self.assertNotIn("MORE THAN PLANNED", self.run_on(*runs[:2])[1])
        text = self.run_on(*runs)[1]
        self.assertIn("3 recordings of 2 planned: MORE THAN PLANNED", text)
        self.assertIn("KEEP, but more recordings than planned", self.row(text, "offset+20k"))

    def test_nothing_is_kept_before_the_planned_recordings_are_in(self):
        rate = {0: 0.8, 6: 0.95, 7: 0.8}
        runs = [recording(rate, i, planned=3) for i in (1, 2, 3)]
        two, three = (self.row(self.run_on(*runs[:n])[1], "offset+20k") for n in (2, 3))
        self.assertIn("better so far: 2 of 3 planned recordings", two)
        self.assertNotIn("KEEP", two)
        self.assertIn("KEEP", three)

    def test_nothing_is_kept_if_a_register_moved(self):
        rate = {0: 0.8, 6: 0.95, 7: 0.8}
        a, b = recording(rate, 1), self.counting(recording(rate, 2), "regs_changed", 1)
        rc, text = self.run_on(a, b)
        self.assertEqual(2, rc, text)
        self.assertNotIn("KEEP", text)
        self.assertIn("not known: regs_changed", self.row(text, "offset+20k"))

    def test_the_same_recording_twice_is_refused(self):
        rate = {0: 0.8, 6: 0.95, 7: 0.8}
        rc, text = self.run_on(recording(rate, 1), recording(rate, 1))
        self.assertEqual(2, rc, text)
        self.assertIn("is the same recording as", text)
        self.assertNotIn("KEEP", text)

    def test_a_deal_that_is_not_the_seeds_is_refused(self):
        d = recording({0: 1.0, 6: 1.0, 7: 1.0}, 7, blocks=4)
        d["args"]["seed"] = 8
        with self.assertRaises(ValueError):
            ab.check_deal(d, ab.windows(d)[0])


class FakeImage:
    """rx_bench's console as main.c has it, with a window every read."""

    def __init__(self, windows=()):
        self.out, self.asked, self.windows, self.live = b"\r\nx\r\n", [], list(windows), False

    def say(self, *lines):
        self.out += "".join(x + "\r\n" for x in lines).encode()

    def write(self, data):
        for cmd in data.decode().split("\r")[:-1]:
            if not cmd:
                continue
            self.asked.append(cmd)
            if cmd == "rx stop":
                self.live = False
                self.say("RXSTATUS run=0 windows=3 differs=0 lost_lines=2", "COUNT 0 N=0 C=3")
            elif cmd.startswith("rx "):
                self.live = True
                self.say("ok rx dev 21177 type 0x78 block 0")
            elif cmd == "regs":
                self.say(*(f"REG {s.addr:08x} {s.default or 0:08x} bits ffffffff"
                           for s in SETTINGS))
            elif cmd.startswith("act"):
                run = cmd.startswith("act run")
                null = int(run and cmd.endswith("1"))
                self.say("TX dbm=5,0,-5,-10,-15,-20 txpower=3f,1f,a,4,2,1 board=phy62xx",
                         f"STATUS run={int(run)} null={null} acked=0 seq=7 queued=0/7 armed=0/7 "
                         "txev=7 err=0 ok=0/0 fail=0/0 rx=0/0 txlate=0 txfailed=0 txrefused=0")
            else:
                self.say("ok")

    def read(self, _n):
        if self.live and self.windows:
            self.say(self.windows.pop(0))
        if not self.out:
            time.sleep(0.005)
        got, self.out = self.out, b""
        return got

    def close(self):
        self.live = False


class ConsoleTest(unittest.TestCase):
    def test_programming_drops_what_the_chip_holds_already(self):
        img = FakeImage()
        con = pc.Console(img)
        con.quiet()
        _, block, dropped = ab.program(con, [2, 6], 3, 9)
        self.assertEqual(([0, 0, 0, 2, 6], []), (block, dropped))
        self.assertEqual(["set 2 0x40030050 0x1f 0x10", "set 6 0x400300b4 0xff0000 0x50000",
                          "block 0 0 0 2 6", "seed 9"], img.asked[-4:])
        real, img.say = img.say, None
        img.say = lambda *x: real(*(y.replace("400300b4 00000000", "400300b4 00050039")
                                    for y in x))
        _, block, dropped = ab.program(con, [2, 6], 3, 9)
        self.assertEqual(([0, 0, 0, 2], [6]), (block, dropped))

    def test_a_setting_the_chip_does_not_hold_is_refused(self):
        img, real = FakeImage(), FakeImage.say
        img.say = lambda *x: real(img, *("bad: 400300b4 reads back 00000000, not 00050000"
                                         if y == "ok" and img.asked[-1].startswith("set 6")
                                         else y for y in x))
        with self.assertRaisesRegex(RuntimeError, "reads back"):
            ab.program(pc.Console(img), [2, 6], 3, 9)

    def test_a_refusal_is_an_error(self):
        img = FakeImage()
        img.write = lambda _d: FakeImage.say(img, "bad setting")
        with self.assertRaises(RuntimeError):
            pc.Console(img).cmd("block 99")


class FakeStick:
    """Hears the strap from its start until it is stopped."""

    def __init__(self, a, stop, asked, hears=True):
        self.stop, self.asked, self.hears = stop, asked, hears
        self.frames, self.error, self.ready, self.ident = [], None, threading.Event(), None

    def start(self):
        self.ident = 1
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def run(self):
        self.ready.set()
        time.sleep(0.05)
        while not self.stop.is_set():
            if self.hears:
                if not self.frames:
                    self.asked.append("the stick hears")
                self.frames.append([time.time(), "04ff000014011450"])
            time.sleep(0.02)
        self.asked.append("the stick stops")

    def is_alive(self):
        return self.thread.is_alive()

    def join(self, secs):
        self.thread.join(secs)


class Recording(unittest.TestCase):
    def record(self, hears=True, windows=30):
        img = FakeImage([f"W {n} 0 C {n * 246000:08x} 78010a04ff0000140114507fb6 -61 -12 40 -"
                         for n in range(windows)])
        for name, fake in (("Console", lambda _port, real=ab.Console: real(img)),
                           ("Stick", lambda a, stop: FakeStick(a, stop, img.asked, hears)),
                           ("FIRST_S", 0.3)):
            self.addCleanup(setattr, ab, name, getattr(ab, name))
            setattr(ab, name, fake)
        out = io.StringIO()
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(out):
            path = Path(d) / "a.json"
            a = types.SimpleNamespace(out=str(path), pb="COM0", stick="1", dev=8265, type=0x78,
                                      tt=0, period=8070, seconds=0.3, settings=[], weight=3,
                                      seed=1, planned=1)
            ab.record(a)
            got = json.loads(path.read_text()) if path.exists() else None
        return img.asked, got, out.getvalue()

    def test_the_stick_hears_first_and_stops_last(self):
        asked, got, text = self.record()
        at = [asked.index(x) for x in ("the stick hears", "rx 8265 0x78 0 8070 0")]
        at += [len(asked) - 1 - asked[::-1].index("rx stop"), asked.index("the stick stops")]
        self.assertEqual(sorted(at), at, asked)
        self.assertLess(got["stick"][0][0], got["started"])
        self.assertGreater(got["stick"][-1][0], got["stopped"])
        self.assertAlmostEqual(0.3, got["stopped"] - got["started"], delta=0.25)
        self.assertEqual(1, got["args"]["planned"], text)

    def test_a_strap_the_stick_does_not_hear_is_not_recorded(self):
        asked, got, text = self.record(hears=False)
        self.assertNotIn("rx 8265 0x78 0 8070 0", asked)
        self.assertIsNone(got)             # nor an empty file in the way of the next try
        self.assertIn("the stick heard no strap", text)


if __name__ == "__main__":
    unittest.main()
