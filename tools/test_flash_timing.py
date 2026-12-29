# SPDX-License-Identifier: Apache-2.0
"""tools/flash_timing.py on made-up captures, with PWM, missing, extra and
shifted flashes. The traces are built edge by edge and grouped into bursts as
the board groups them."""

import unittest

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
        end = max(e for lit in traces.values() for _, e in lit) + SECOND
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
    return ft.analyse(ft.parse(capture(traces, **kw)), None, events)


class TestAnalyse(unittest.TestCase):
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
        r = ft.analyse(ft.parse(lines))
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
        r = ft.analyse(ft.parse(lines))
        self.assert_fails(r, "gaps in the line numbers")
        r = run(self.three(20), heartbeat_extra="0 0 900")
        self.assert_fails(r, "took 900 us")

    def test_garbage_is_reported_and_a_cut_last_line_is_not(self):
        lines = capture(self.three(20))
        self.assertEqual(ft.analyse(ft.parse(lines + ["101.0 B 9"]))["fail"], [])
        r = ft.analyse(ft.parse(lines[:8] + ["101.0 B x\n"] + lines[8:]))
        self.assert_fails(r, "unreadable")

    def event_case(self, settle):
        """A mode change at 20 s; the second light is 40 ms off for `settle`
        flashes after it."""
        t = self.three(200)
        k = (20 * SECOND - SECOND) // PERIOD
        for j in range(k, k + settle):
            t[1][j] = [x + 40_000 for x in t[1][j]]
        events = [{"t": 120.0, "event": "mode", "mode": 7}]
        return run(t, events=events)

    def test_relock_within_limit(self):
        r = self.event_case(8)          # 2 s
        self.assertEqual(r["fail"], [])
        label, took = r["pairs"]["d2-d3"]["relocks"][0]
        self.assertEqual(label, "mode 7")
        self.assertAlmostEqual(took / 1e6, 2.0, delta=0.05)
        self.assertEqual(r["pairs"]["d2-d3"]["window_bad"], 8)

    def test_relock_too_slow(self):
        r = self.event_case(32)         # 8 s
        self.assert_fails(r, "after mode 7, not locked within 5 s")

    def test_a_reset_light_reconnecting_is_left_out(self):
        t = self.three(200)
        k = (20 * SECOND - SECOND) // PERIOD
        del t[1][k:k + 20]              # dark for 5 s
        events = [{"t": 121.0, "event": "left", "index": 3},
                  {"t": 125.0, "event": "connected", "index": 3}]
        r = run(t, events=events)
        self.assertEqual(r["fail"], [])
        self.assertEqual(r["pairs"]["d2-d3"]["window_bad"], 20)
        self.assert_fails(run(t), "without a partner")

    def test_selftest(self):
        t = {i: flashes(40) for i in range(3)}
        self.assertEqual(run(t, mode="t")["fail"], [])
        t[2] = [[s + 3, e + 3] for s, e in t[2]]
        self.assert_fails(run(t, mode="t"), "max 3 us over 2")
        t = {i: flashes(40, period=250_010) for i in range(3)}
        self.assert_fails(run(t, mode="t"), "self-test period wrong")

    def test_selftest_needs_all_three(self):
        r = run({0: flashes(20), 1: flashes(20)}, mode="t")
        self.assert_fails(r, "an input saw nothing")


if __name__ == "__main__":
    unittest.main()
