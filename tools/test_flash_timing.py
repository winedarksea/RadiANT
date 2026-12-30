# SPDX-License-Identifier: Apache-2.0
"""tools/flash_timing.py on made-up captures, with PWM, missing, extra and
shifted flashes. The traces are built edge by edge and grouped into bursts as
the board groups them."""

import contextlib
import io
import os
import tempfile
import unittest
from unittest import mock

import flash_timing as ft

SECOND = 1_000_000
PERIOD = 250_000
ON = 125_000
GAP = 5_000


def flashes(n, start=SECOND, period=PERIOD, on=ON):
    return [[start + k * period, start + k * period + on] for k in range(n)]


def edges_of(lit, level_on, pwm=None):
    """(t, level) for lit segments; pwm: (period_us, on_us) chops them."""
    out = []
    for s, e in lit:
        if pwm is None:
            out += [(s, level_on), (e, 1 - level_on)]
            continue
        period, on = pwm
        t = s
        while t < e:
            out += [(t, level_on), (t + on, 1 - level_on)]
            t += period
    return out


def bursts(input_, edges):
    out = []
    group = []
    for t, level in edges + [(10**12, 0)]:
        if group and t - group[-1][0] >= GAP:
            b, e = group[0], group[-1]
            out.append((b[0], f"B {{}} {input_} {b[1]} {b[0] % 2**32}"))
            out.append((e[0] + GAP, f"E {{}} {input_} {e[1]} {e[0] % 2**32} {len(group)}"))
            group = []
        group.append((t, level))
    return out


def capture(traces, mode="r", end=None, heartbeat_extra="0 0 3", pwm=None):
    """traces: {input: lit segments}; active low on d2 and d3, high on d4."""
    selftest = mode != "r"
    items = []
    for i, lit in traces.items():
        on = 1 if selftest or i == 2 else 0
        items += bursts(i, edges_of(lit, on, (pwm or {}).get(i)))
    if end is None:
        end = max(e for lit in traces.values() for _, e in lit) + 2 * SECOND
    for t in range(0, end + 1, SECOND):
        items.append((t, f"H {{}} {t % 2**32} {heartbeat_extra} 0 0 0"))
    items.sort(key=lambda x: x[0])
    lines = [f"100.000000 S 1 {mode} 5000\n"]
    seq = 0
    for i in range(3):
        level = 0 if selftest or i == 2 else 1
        lines.append(f"100.000000 I {seq} {i} {level}\n")
        seq += 1
    for t, text in items:
        lines.append(f"{100 + t / 1e6:.6f} {text.format(seq)}\n")
        seq += 1
    return lines


def run(traces, events=(), **kw):
    expect = None if events or kw.get("mode", "r") != "r" else 7
    return ft.analyse(ft.parse(capture(traces, **kw)), None, events, expect=expect)


def mode(t, m=7):
    """A main light's mode event at device second `t`."""
    return {"t": 100.0 + t, "event": "mode", "mode": m}


def session(traces, *between, resets=0, ready=1.0, end=None, lights=None):
    """A run with the main's events: its first mode command at `ready`, then
    `between`, then its end."""
    if end is None:
        end = max(e for lit in traces.values() for _, e in lit) / SECOND + 0.5
    events = [mode(ready, 6), *between, {"t": 100.0 + end, "event": "end"}]
    return ft.analyse(ft.parse(capture(traces)), None, events, resets=resets,
                      lights=LIGHTS if lights is None else lights)


# Device numbers of the made-up lights, and the input each is on.
LIGHTS = {101: "d2", 102: "d3", 103: "d4"}


class TestAnalyse(unittest.TestCase):
    def setUp(self):
        # These traces are 4 Hz: the judge's mode 7 pattern is made to match.
        patch = mock.patch.dict(ft.PATTERNS, {6: (PERIOD, ON), 7: (PERIOD, ON)})
        patch.start()
        self.addCleanup(patch.stop)

    def three(self, n=200, shift=(0, 0, 0)):
        return {i: flashes(n, SECOND + shift[i]) for i in range(3)}

    def assert_fails(self, r, text):
        self.assertTrue(any(text in f for f in r["fail"]), r["fail"])

    def test_clean(self):
        r = run(self.three(shift=(0, 3000, -2000)))
        self.assertEqual(r["fail"], [])
        p = r["pairs"]["d2-d3"]
        self.assertEqual((p["pairs"], p["only_a"], p["only_b"]), (200, 0, 0))
        self.assertEqual((p["p50"], p["p99"], p["max"], p["fixed"]), (3000, 3000, 3000, 3000))
        self.assertEqual(r["pairs"]["d3-d4"]["fixed"], -5000)

    def test_a_skipped_marker_event_is_ignored(self):
        t = self.three()
        plain = session(t)
        r = session(t, {"t": 120.0, "event": "marker_skipped", "old": 9, "new": 10,
                        "reloaded": True})
        self.assertEqual(r["fail"], [])
        self.assertEqual(r, plain)

    def test_pwm_is_one_flash(self):
        # The CH572's 1.96 kHz and the PB-03F's 500 Hz, dimmed.
        r = run(self.three(40), pwm={1: (510, 170), 2: (2000, 600)})
        self.assertEqual(r["inputs"]["d2"]["chopped"], 0)
        self.assertEqual(r["inputs"]["d3"]["chopped"], 40)
        self.assertEqual([len(s["lit"]) for s in r["inputs"].values()], [40, 40, 40])
        self.assertLess(r["pairs"]["d2-d4"]["max"], 2000)
        self.assertEqual(r["fail"], [])

    def test_missing(self):
        t = self.three(60)
        del t[1][30]
        r = run(t)
        self.assertEqual(r["pairs"]["d2-d3"]["only_a"], 1)
        self.assertEqual(r["pairs"]["d3-d4"]["only_b"], 1)
        self.assert_fails(r, "without a partner")

    def test_extra(self):
        t = self.three(60)
        t[2].insert(31, [SECOND + 30 * PERIOD + ON + 40_000, SECOND + 30 * PERIOD + ON + 60_000])
        r = run(t)
        self.assertEqual(r["pairs"]["d2-d4"]["only_b"], 1)
        self.assert_fails(r, "without a partner")

    def test_shifted_flash_is_counted_in_max(self):
        t = self.three(200)
        t[1][100] = [t[1][100][0] + 30_000, t[1][100][1] + 30_000]
        r = run(t)
        self.assertEqual(r["pairs"]["d2-d3"]["max"], 30_000)
        self.assertEqual(r["pairs"]["d2-d3"]["p99"], 0)
        self.assert_fails(r, "max 30000")

    def test_p99(self):
        t = self.three(200)
        for k in range(100, 110):
            t[1][k] = [x + 12_000 for x in t[1][k]]
        r = run(t)
        self.assert_fails(r, "P99 12000")

    def test_before_lock_is_not_judged(self):
        t = self.three(100)
        t[1][:10] = [[s + 60_000, e + 60_000] for s, e in t[1][:10]]
        r = run(t)
        self.assertEqual(r["pairs"]["d2-d3"]["before_lock"], 10)
        self.assertEqual(r["fail"], [])

    def test_never_locked(self):
        r = run(self.three(50, shift=(0, 50_000, 0)))
        self.assert_fails(r, "d2-d3: never locked")

    def test_glitch(self):
        t = self.three(40)
        t[0].insert(21, [SECOND + 20 * PERIOD + ON + 50_000, SECOND + 20 * PERIOD + ON + 50_003])
        r = run(t)
        self.assert_fails(r, "d2: 1 glitches")

    def test_timer_wrap(self):
        t = {i: flashes(100, 2**32 - 10 * SECOND) for i in range(3)}
        lines = capture(t)
        # Heartbeats from the start would be an hour of lines: keep the last.
        lines = [x for x in lines if " H " not in x or float(x.split()[0]) > 4384]
        for k, x in enumerate(lines[1:]):
            f = x.split()
            f[2] = str(k)
            lines[k + 1] = " ".join(f) + "\n"
        r = ft.analyse(ft.parse(lines), expect=7)
        self.assertEqual(r["fail"], [])
        self.assertEqual(r["pairs"]["d2-d3"]["pairs"], 100)
        self.assertLess(r["seconds"], 60)

    def test_drift(self):
        # The second light runs 20 ppm slow: 1.2 ms in a minute, 72 ms/h.
        t = self.three(1200)
        t[1] = [[int(s + (s - SECOND) * 20e-6), int(e + (e - SECOND) * 20e-6)]
                for s, e in t[1]]
        r = run(t)
        p = r["pairs"]["d2-d3"]
        out = []
        ft.report({**ft.parse(capture(t))}, r, out.append)
        self.assertEqual(len(p["drift"]), 5)
        slope = [x for x in out if "slope" in x][0]
        self.assertIn("slope 72.", slope)

    def test_lost_and_dropped_and_gap(self):
        r = run(self.three(20), heartbeat_extra="2 1 3")
        self.assert_fails(r, "dropped 2")
        self.assert_fails(r, "missed edges 1")
        lines = capture(self.three(20))
        del lines[10]
        r = ft.analyse(ft.parse(lines), expect=7)
        self.assert_fails(r, "gaps in the line numbers")
        r = run(self.three(20), heartbeat_extra="0 0 900")
        self.assert_fails(r, "took 900 us")

    def test_garbage_is_reported_and_a_cut_last_line_is_not(self):
        lines = capture(self.three(20))
        cut = ft.parse(lines + ["101.0 B 9"])
        self.assertEqual(ft.analyse(cut, expect=7)["fail"], [])
        r = ft.analyse(ft.parse(lines[:8] + ["101.0 B x\n"] + lines[8:]), expect=7)
        self.assert_fails(r, "unreadable")

    def off_after_change(self, first, count, extra=()):
        """A mode change at 20 s; the second light is 40 ms off for `count`
        flashes, `first` flashes after it."""
        t = self.three(200)
        k = (20 * SECOND - SECOND) // PERIOD + first
        for j in range(k, k + count):
            t[1][j] = [x + 40_000 for x in t[1][j]]
        return session(t, mode(20.0), *extra)

    def test_relock_within_limit(self):
        r = self.off_after_change(0, 8)          # 2 s
        self.assertEqual(r["fail"], [])
        p = r["pairs"]["d2-d3"]
        label, took = p["relocks"][0]
        self.assertEqual(label, "mode 7")
        self.assertAlmostEqual(took / 1e6, 2.0, delta=0.05)
        self.assertEqual(p["left_out_bad"], 8)
        # 2 s lead and 2 s to the lock, and the second before the first mode.
        self.assertAlmostEqual(p["left_out_us"] / 1e6, 4.0, delta=0.05)

    def test_relock_too_slow(self):
        r = self.off_after_change(0, 32)         # 8 s
        self.assert_fails(r, "after mode 7, not locked within 5 s")

    def test_bad_flash_after_relock_is_judged(self):
        # Locked again 2 s after the change, then one flash off at 4 s: inside
        # the old fixed window of 7 s, and judged now.
        t = self.three(200)
        k = (20 * SECOND - SECOND) // PERIOD
        for j in [*range(k, k + 8), k + 17]:
            t[1][j] = [x + 40_000 for x in t[1][j]]
        r = session(t, mode(20.0))
        self.assert_fails(r, "max 40000")

    def test_first_lock_has_a_limit(self):
        t = self.three(200)
        t[1][:32] = [[s + 60_000, e + 60_000] for s, e in t[1][:32]]
        self.assert_fails(run(t), "first lock after 9.00 s")
        self.assert_fails(session(t), "first lock after 8.00 s")
        t = self.three(200)
        t[1][:8] = [[s + 60_000, e + 60_000] for s, e in t[1][:8]]
        self.assertEqual(session(t)["fail"], [])

    def test_every_expected_input_must_flash(self):
        t = {i: flashes(100) for i in range(2)}
        self.assert_fails(run(t), "d4: never flashed")
        r = ft.analyse(ft.parse(capture(t)), None, (), ("d2", "d3"), expect=7)
        self.assertEqual(r["fail"], [])
        self.assertEqual(list(r["pairs"]), ["d2-d3"])

    def test_all_lights_stopping_together_fails(self):
        t = self.three(200)
        for i in t:
            del t[i][80:120]             # 10 s dark, on all three
        self.assert_fails(run(t), "did not flash for 10")
        self.assert_fails(session(t), "did not flash for 10")

    def test_the_run_must_be_complete(self):
        t = self.three(100)
        self.assert_fails(ft.analyse(ft.parse(capture(t)), None, [mode(1.0)]), "did not finish")
        self.assert_fails(session(t, end=60.0), "capture ended before")
        self.assert_fails(session(t, {"t": 110.0, "event": "failed", "reason": "x"}), "gave up")
        self.assert_fails(ft.analyse(ft.parse(capture(t)), None,
                                     [{"t": 110.0, "event": "end"}]), "no mode command")

    def test_after_the_main_ends_is_not_judged(self):
        t = self.three(200)
        t[1][150:] = [[s + 60_000, e + 60_000] for s, e in t[1][150:]]
        self.assertEqual(session(t, end=30.0)["fail"], [])

    def reset_case(self, **kw):
        t = self.three(200)
        k = (20 * SECOND - SECOND) // PERIOD
        del t[1][k:k + 20]              # dark for 5 s
        events = [{"t": 124.0, "event": "left", "index": 3, "device": 102, "silent_s": 4.0},
                  {"t": 125.0, "event": "connected", "index": 3}]
        return t, session(t, *events, **kw)

    def test_a_reset_light_reconnecting_is_left_out(self):
        t, r = self.reset_case(resets=1)
        self.assertEqual(r["fail"], [])
        self.assertEqual(r["pairs"]["d2-d3"]["left_out_bad"], 20)
        self.assert_fails(run(t), "without a partner")

    def test_a_light_leaving_unasked_fails(self):
        self.assert_fails(self.reset_case()[1], "a light left 1 times, 0 resets expected")
        t = self.three(100)
        r = session(t, {"t": 110.0, "event": "left", "index": 3}, resets=1)
        self.assert_fails(r, "did not reconnect")

    def test_a_leave_just_after_a_silence_is_not_excused(self):
        t = self.three(300)
        events = [{"t": 110.0, "event": "silence"}, {"t": 130.0, "event": "silence_end"},
                  {"t": 135.0, "event": "left", "index": 3, "silent_s": 0.0},
                  {"t": 137.0, "event": "connected", "index": 3}]
        self.assert_fails(session(t, *events), "a light left 1 times, 0 resets expected")

    def test_a_long_absence_is_left_out_and_printed(self):
        # Until 2026-12-29 over 20 s failed. The stick that plays the main can
        # need longer to find a light that sends.
        t = self.three(400)
        k = (20 * SECOND - SECOND) // PERIOD
        del t[1][k:k + 240]
        events = [{"t": 180.0, "event": "left", "index": 3, "device": 102, "silent_s": 60.0},
                  {"t": 182.0, "event": "connected", "index": 3}]
        r = session(t, *events, resets=1)
        self.assertEqual(r["fail"], [])
        self.assertEqual(r["leaves"][0]["away_s"], 62.0)
        # Nothing before its last answer is excused, and it must be back in step.
        early = [dict(events[0], silent_s=20.0), events[1]]
        self.assert_fails(session(t, *early, resets=1), "without a partner")

    def test_a_reset_is_counted_and_printed(self):
        _, r = self.reset_case(resets=1)
        (leave,) = r["leaves"]
        self.assertEqual((leave["index"], leave["silent_s"], leave["away_s"]), (3, 4.0, 5.0))
        out = []
        ft.report({"mode": "r", "bad": [], "before_start": 0, "seq_gaps": 0, "drops": 0,
                   "lost": 0, "max_latency": 0}, r, out.append)
        self.assertIn("light 3 (d3) left 1 time: silent 4.0 s, away 5.0 s", "\n".join(out))

    def test_a_light_stuck_in_the_old_mode_fails(self):
        t = self.three(200)
        r = session(t, {"t": 120.0, "event": "stuck", "mode": 6, "behind": [3]})
        self.assert_fails(r, "lights [3] still not in mode 6 at the step's end")

    def cli(self, t, *args):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "c.log")
            with open(path, "w", encoding="ascii", newline="") as f:
                f.writelines(capture(t))
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                status = ft.main(["analyse", path, *args])
        return status, out.getvalue()

    def test_without_events_the_length_is_stated(self):
        t = self.three(200)                          # 50 s
        status, out = self.cli(t, "--mode", "7")
        self.assertEqual(status, 1)
        self.assertIn("without --events, state the capture's length with --seconds", out)
        status, out = self.cli(t, "--mode", "7", "--seconds", "360")
        self.assertEqual(status, 1)
        self.assertIn("s, under the 360 s stated", out)
        status, out = self.cli(t, "--mode", "7", "--seconds", "50")
        self.assertEqual(status, 0, out)

    def test_selftest(self):
        t = {i: flashes(40) for i in range(3)}
        self.assertEqual(run(t, mode="t")["fail"], [])
        t[2] = [[s + 3, e + 3] for s, e in t[2]]
        self.assert_fails(run(t, mode="t"), "max 3 us over 2")
        t = {i: flashes(40, period=250_010) for i in range(3)}
        self.assert_fails(run(t, mode="t"), "self-test period wrong")

    def test_selftest_needs_all_three(self):
        r = run({0: flashes(20), 1: flashes(20)}, mode="t")
        self.assert_fails(r, "d4: never flashed")

    # A reset excuses only the pairs that hold that light.
    def reset_of_d2(self, off=(), dark=(20, 30), lights=None, resets=1):
        """d2 resets at 20 s; d4 is 40 ms off in `off` (seconds)."""
        t = self.three(300)
        t[0] = [f for f in t[0] if not dark[0] <= f[0] / SECOND < dark[1]]
        if off:
            t[2] = [[x + 40_000 for x in f] if off[0] <= f[0] / SECOND < off[1] else f
                    for f in t[2]]
        events = [{"t": 100.0 + dark[0] + 5, "event": "left", "index": 2, "device": 101,
                   "silent_s": 5.0},
                  {"t": 100.0 + dark[1], "event": "connected", "index": 2, "device": 101}]
        return session(t, *events, resets=resets, lights=lights)

    def test_a_reset_excuses_only_the_pairs_with_that_light(self):
        self.assertEqual(self.reset_of_d2()["fail"], [])
        r = self.reset_of_d2(off=(24, 28))
        self.assert_fails(r, "d3-d4: max 40000")
        self.assertEqual(r["pairs"]["d3-d4"]["relocks"], [])

    def test_a_reset_needs_the_light_map(self):
        r = self.reset_of_d2(lights={})
        self.assert_fails(r, "say which input each light is on")
        self.assert_fails(r, "without a partner")
        self.assert_fails(self.reset_of_d2(lights={102: "d3"}),
                          "light 101 left and --light does not say")

    def test_a_reset_lights_dark_time_is_bounded_and_printed(self):
        r = self.reset_of_d2()
        self.assertEqual(r["dark"]["d2"]["resets"], [10_250_000])
        self.assertEqual(r["dark"]["d3"]["resets"], [])
        out = []
        ft.report({"mode": "r", "bad": [], "before_start": 0, "seq_gaps": 0, "drops": 0,
                   "lost": 0, "max_latency": 0}, r, out.append)
        self.assertIn("around a reset of it 10.25 s", "\n".join(out))
        # Back on the network, it must flash again within the 3 s.
        t = self.three(300)
        t[0] = [f for f in t[0] if not 20 <= f[0] / SECOND < 34]
        events = [{"t": 125.0, "event": "left", "index": 2, "device": 101, "silent_s": 5.0},
                  {"t": 130.0, "event": "connected", "index": 2, "device": 101}]
        self.assert_fails(session(t, *events, resets=1), "d2: did not flash for 4")

    def silence(self):
        return [{"t": 120.0, "event": "silence"}, {"t": 140.0, "event": "silence_end"}]

    def test_a_light_dark_in_a_silence_fails(self):
        t = self.three(300)
        t[2] = [f for f in t[2] if not 22 <= f[0] / SECOND < 38]
        self.assert_fails(session(t, *self.silence()), "d4: did not flash for 16")
        self.assertEqual(session(self.three(300), *self.silence())["fail"], [])

    def test_the_silence_itself_is_judged(self):
        t = self.three(300)
        t[2] = [[x + 40_000 for x in f] if 22 <= f[0] / SECOND < 34 else f for f in t[2]]
        self.assert_fails(session(t, *self.silence()), "d2-d4: max 40000")

    def test_a_drop_count_needs_a_heartbeat_after_the_end(self):
        t = self.three(200)                          # to 50.9 s
        lines = [x for x in capture(t) if not (" H " in x and float(x.split()[0]) > 148)]
        events = [mode(1.0), {"t": 150.5, "event": "end"}]
        r = ft.analyse(ft.parse(lines), None, events)
        self.assert_fails(r, "no heartbeat at or after its end")
        r = ft.analyse(ft.parse(lines), expect=7)
        self.assertEqual(r["seconds"], 48.0)

    def test_leaving_twice_and_not_connected_at_the_end(self):
        t = self.three(100)
        left = {"t": 110.0, "event": "left", "index": 2, "device": 101, "silent_s": 1.0}
        back = {"t": 112.0, "event": "connected", "index": 2, "device": 101}
        self.assert_fails(session(t, left, {**left, "t": 111.0}, back, resets=2),
                          "left again without reconnecting")
        self.assert_fails(ft.analyse(ft.parse(capture(t)), None,
                                     [mode(1.0), {"t": 120.0, "event": "end",
                                                  "not_connected": [3]}]),
                          "lights [3] not connected")

    def test_two_runs_in_one_events_file_fail(self):
        t = self.three(100)
        end = {"t": 120.0, "event": "end"}
        r = ft.analyse(ft.parse(capture(t)), None, [mode(1.0), end, mode(2.0), end])
        self.assert_fails(r, "2 'end' lines")

    def test_a_selftest_capture_is_not_a_run_of_lights(self):
        t = {i: flashes(100) for i in range(3)}
        lines = capture(t, mode="t")
        r = ft.analyse(ft.parse(lines), expect=7)
        self.assert_fails(r, "this is a self-test capture")

    def test_missing_start_levels(self):
        lines = [x for x in capture(self.three(20)) if " I " not in x]
        lines = [lines[0]] + lines[1:]
        self.assert_fails(ft.analyse(ft.parse(lines), expect=7), "levels at the start")

    def test_an_empty_events_file_is_refused(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "e.jsonl")
            open(path, "w").close()
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                self.cli(self.three(20), "--events", path, "--seconds", "5")


class TestEdgeWhileTheLevelsPrint(unittest.TestCase):
    """The board prints the levels at the start with its interrupt on: an edge in
    those 3 ms is already in the level printed (bench 2026-12-29)."""

    def setUp(self):
        patch = mock.patch.dict(ft.PATTERNS, {7: (PERIOD, ON)})
        patch.start()
        self.addCleanup(patch.stop)

    @staticmethod
    def printed_after(lines, input_):
        """The capture with that input's printed level read after its first edge."""
        k = next(k for k, l in enumerate(lines) if l.split()[1] == "I" and l.split()[3] == str(input_))
        w = lines[k].split()
        w[4] = str(1 - int(w[4]))
        return lines[:k] + [" ".join(w) + "\n"] + lines[k + 1:]

    def test_a_first_edge_to_lit(self):
        traces = {i: flashes(200) for i in range(3)}
        for input_ in range(3):
            lines = self.printed_after(capture(traces), input_)
            self.assertEqual(ft.analyse(ft.parse(lines), None, (), expect=7)["fail"], [])
            got = ft.segments(ft.parse(lines), input_, 1 if input_ == 2 else 0)
            self.assertEqual((got["order"], len(got["lit"]), got["lit"][0][0]), (0, 200, SECOND))

    def test_a_first_edge_to_dark(self):
        # Lit before the capture: the first record is the end of that flash.
        lines = capture({2: flashes(3)})
        hit = [k for k, l in enumerate(lines) if l.split()[1] in "BE"][:2]
        lines = [l for k, l in enumerate(lines) if k not in hit]
        self.assertEqual(lines[3].split()[1:], ["I", "2", "2", "0"])
        got = ft.segments(ft.parse(lines), 2, 1)
        self.assertEqual((got["order"], [s for s, _ in got["lit"]]),
                         (0, [SECOND + PERIOD, SECOND + 2 * PERIOD]))

    def test_the_same_level_twice_later_is_a_fault(self):
        lines = capture({2: flashes(3)})
        k = [k for k, l in enumerate(lines) if l.split()[1] == "B"][2]
        w = lines[k].split()
        w[4] = "0"
        lines[k] = " ".join(w) + "\n"
        self.assertGreater(ft.segments(ft.parse(lines), 2, 1)["order"], 0)


class TestPattern(unittest.TestCase):
    """The real patterns: mode 6 is 1 s with 500 ms lit, 7 is 500/250 ms, 63 is
    1 s with 100 ms lit."""

    def three(self, period, on, seconds=60):
        return {i: flashes(seconds * SECOND // period, SECOND, period, on) for i in range(3)}

    def analyse(self, t, expect=None, events=()):
        return ft.analyse(ft.parse(capture(t)), None, events, expect=expect)

    def assert_fails(self, r, text):
        self.assertTrue(any(text in f for f in r["fail"]), r["fail"])

    def test_each_mode_passes_with_its_pattern(self):
        for m, (period, on) in ((6, (1_000_000, 500_000)), (7, (500_000, 250_000)),
                                (63, (1_000_000, 100_000))):
            self.assertEqual(self.analyse(self.three(period, on), m)["fail"], [])

    def test_three_lights_in_the_wrong_pattern_fail(self):
        t = self.three(2_000_000, 1_000_000)     # mode 6 before 2026-12-29
        for m in (6, 7, 63):
            self.assert_fails(self.analyse(t, m), f"d2: not the pattern of mode {m}")
        t = self.three(1_000_000, 500_000)       # mode 6
        for m in (7, 63):
            self.assert_fails(self.analyse(t, m), f"d2: not the pattern of mode {m}")

    def test_the_mode_is_required_without_events(self):
        r = self.analyse(self.three(1_000_000, 100_000))
        self.assert_fails(r, "state the lights' mode with --mode")

    def test_the_events_mode_is_checked(self):
        t = self.three(1_000_000, 100_000)
        events = [mode(1.0, 63), {"t": 160.0, "event": "end"}]
        self.assertEqual(self.analyse(t, events=events)["fail"], [])
        events = [mode(1.0, 63), mode(30.0, 7), {"t": 160.0, "event": "end"}]
        self.assert_fails(self.analyse(t, events=events), "d3: not the pattern of mode 7")
        events = [mode(1.0, 1), {"t": 160.0, "event": "end"}]
        self.assert_fails(self.analyse(t, events=events), "no pattern known for mode 1")

    def test_a_wrong_stretch_of_a_long_step_fails(self):
        t = self.three(1_000_000, 100_000, 200)
        for i in t:
            t[i] = [[s, s + 500_000] if 100 <= s / SECOND < 130 else [s, e] for s, e in t[i]]
        self.assert_fails(self.analyse(t, 63), "not the pattern of mode 63")


class TestSteady(unittest.TestCase):
    """A main light flashing (d2), a steady-only follower on d3 (lit low)."""

    def analyse(self, d3, init=0, pwm=None):
        t = {0: flashes(60, SECOND, 1_000_000, 100_000), 1: d3, 2: []}
        lines = capture(t, pwm={1: pwm} if pwm else None, end=61 * SECOND)
        lines = [x.replace("I 1 1 1", f"I 1 1 {init}") for x in lines]
        return ft.analyse(ft.parse(lines), None, (), ("d2",), expect=63, steady=("d3",))

    def test_lit_all_along_passes(self):
        self.assertEqual(self.analyse([])["fail"], [])
        r = self.analyse([[0, 100 * SECOND]], init=1, pwm=(2000, 600))
        self.assertEqual(r["fail"], [])

    def test_dark_or_flashing_fails(self):
        self.assertIn("d3: not steadily lit: not lit at the start",
                      self.analyse([], init=1)["fail"])
        r = self.analyse(flashes(10, 5 * SECOND, 1_000_000, 100_000), init=1)
        self.assertTrue(any("d3: not steadily lit" in f for f in r["fail"]), r["fail"])
        # Lit at the start, off at 30 s.
        r = self.analyse([[0, 30 * SECOND]])
        self.assertTrue(any("went dark at 30.00 s" in f for f in r["fail"]), r["fail"])

    def test_a_dark_time_under_5_ms_is_pwm(self):
        for dark_us, ok in ((4_000, True), (5_000, False), (20_000, False)):
            r = self.analyse([[0, 30 * SECOND], [30 * SECOND + dark_us, 100 * SECOND]])
            self.assertEqual(r["fail"] == [], ok, (dark_us, r["fail"]))


if __name__ == "__main__":
    unittest.main()
