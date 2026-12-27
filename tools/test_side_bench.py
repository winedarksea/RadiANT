#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""side_bench.py on invented boards: the steps, the judgement, and what a stick says."""

from __future__ import annotations

import contextlib
import io
import json
import sys
import tempfile
import time
import unittest
import unittest.mock
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ant_wire as w  # noqa: E402
import side_bench as B  # noqa: E402

HERE = Path(__file__).resolve().parent


def failing(bad, steps):
    rig = B.FakeRig(bad)
    return {name for name, verdict, _ in B.run(rig, steps) if verdict != "PASS"}, rig


class Dry(unittest.TestCase):
    def test_good_boards_pass_every_step(self):
        for seed in (1, 2):
            rig = B.FakeRig(seed=seed)
            got = B.run(rig, B.STEPS)
            self.assertEqual([v for v in got if v[1] != "PASS"], [])
            self.assertEqual({v[0] for v in got}, set(B.LIMITS))

    def test_each_fault_fails_its_own_limit(self):
        for bad, step, limit in (
                ("uart", "uart", "uart"), ("opens", "radio ble", "opens"), ("grid", "radio direct", "grid"),
                ("windows", "radio direct", "windows"), ("track", "radio direct", "track"),
                ("masters", "radio ble", "masters"), ("matter", "matter", "matter"),
                ("light", "light", "light"), ("trim", "trim", "trim"), ("gap", "trim", "trim gap"),
                ("idle", "idle", "idle"), ("strap", "strap", "strap"), ("windows", "ti", "windows")):
            with self.subTest(bad=bad, step=step):
                self.assertEqual(failing([bad], [step])[0], {limit})

    def test_a_worse_lever(self):
        for bad in ("late", "lost"):
            with self.subTest(bad=bad):
                self.assertEqual(failing([bad], ["idle", "press"])[0], {"press"})
        self.assertEqual(failing(["ends"], ["idle", "ends"])[0], {"ends"})

    def test_a_step_that_stops_does_not_stop_the_next(self):
        rig = B.FakeRig()
        with unittest.mock.patch.object(rig, "boot", side_effect=B.Stop("no port")):
            got = B.run(rig, ["matter", "light"])
        self.assertEqual([v[:2] for v in got], [("matter", "NOT MEASURED"), ("light", "PASS")])
        self.assertEqual(B.show(got, lambda _: None), 2)

    def test_a_step_run_again_replaces_its_result(self):
        rig = B.FakeRig(["matter"])
        B.run(rig, ["matter"])
        rig.bad.clear()
        self.assertEqual([v[1] for v in B.run(rig, ["matter"])], ["PASS"])

    def test_dry_opens_nothing(self):
        # Nothing here may touch the bench: another run may be on it.
        with unittest.mock.patch.object(B, "Rig", side_effect=AssertionError), \
                unittest.mock.patch.object(B, "Port", side_effect=AssertionError), \
                unittest.mock.patch.object(B.subprocess, "run", side_effect=AssertionError), \
                contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(B.main(["dry"]), 0)
            self.assertEqual(B.main(["dry", "--bad", "grid"]), 1)
        self.assertIn("with the owner", out.getvalue())
        self.assertNotIn("usb", sys.modules)

    def test_run_needs_the_lock(self):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(B.main(["run", "--images", d, "--out", d, "--lock", d + "/none"]), 2)
        self.assertIn("take the bench lock", out.getvalue())


class Judge(unittest.TestCase):
    def test_too_few_searches_is_no_result(self):
        rows = [{"step": "strap", "images": dict(zip(B.DUTS, c)), "searches": dict.fromkeys(B.DUTS, 1),
                 "heard": dict.fromkeys(B.DUTS, 0.9)} for c in (("new", "old"), ("old", "new"))]
        self.assertEqual([v[1] for v in B.judge(rows)], ["NOT MEASURED"])

    def test_a_swap_takes_the_boards_out(self):
        # One board hears 5 points less, whatever it runs: that is not the code.
        half = lambda a, b: ([0.9 + 0.001 * (i % 3) for i in range(12)], [0.85 + 0.001 * (i % 4) for i in range(12)])[a:b]  # noqa: E731
        good, poor = half(0, 1)[0], half(1, 2)[0]
        rows = []
        for codes in (("old", "new"), ("new", "old")):
            rows.append({"step": "radio direct", "images": dict(zip(B.DUTS, codes)), "opens": {},
                         "grid": {b: {"ppm": 125 if c == "old" else 5, "rms": 12} for b, c in zip(B.DUTS, codes)},
                         "track": {b: {"fast": s, "slow": s, "diag": {"rx_posted": 5000, "term_ok": 5000, "term_empty": 0,
                                                                     "term_error": 0}} for b, s in zip(B.DUTS, (good, poor))},
                         "masters": {b: {k: [5, 100] for k in B.WHAT} for b in B.DUTS}})
        self.assertEqual({v[1] for v in B.judge(rows)}, {"PASS"})
        # and the same loss that goes with the code is one
        rows[1]["track"] = {b: {**rows[1]["track"][b], "fast": s} for b, s in zip(B.DUTS, (poor, good))}
        self.assertEqual({v[0] for v in B.judge(rows) if v[1] == "FAIL"}, {"track"})

    def test_an_old_code_that_is_not_fast_measures_nothing(self):
        self.assertEqual(B.grid_verdict("feather", {"ppm": 5, "rms": 9}, {"ppm": 5, "rms": 9})[1], "NOT MEASURED")
        self.assertEqual(B.grid_verdict("feather", {"ppm": 125, "rms": 9}, {"ppm": 125, "rms": 9})[1], "FAIL")

    def test_idle_row(self):
        snap = lambda ms, n: {"ok": True, "fields": {"uptime_ms": ms, "idle_entries": n}}  # noqa: E731
        got = B.idle_row({"samples": {"valid": 200, "hfxo_running": 2},
                          "diag": {"snapshots": [snap(1000, 10), snap(61000, 34)]}}, 3.0)
        self.assertEqual(got, {"samples": 200, "hfxo": 0.01, "wakes": 0.4, "ua": 3.0})

    def test_patterns_against_the_firmware(self):
        """What the script reads is what the apps print."""
        apps = HERE.parent / "apps"
        for path, text in (("bike_light/src/main.c", '"#%u tt 0x%02x: '),
                           ("equipment/src/eq_shell.c", "device type 0x%02x #%u"),
                           ("equipment/src/kind_shifting.c", '"trim %d, refused easier'),
                           ("remote/src/rm_shell.c", '"radio: %s, opens'),
                           ("dongle_thread/src/matter/matter_app.cpp", "Matter server started")):
            self.assertIn(text, (apps / path).read_text(encoding="utf-8"), path)


class Stick:
    """What a stick answers, as `dev` and `reader` of a Port."""

    def __init__(self, refuse=()):
        self.refuse, self.said, self.out = refuse, [], []
        self.checksum_errors = self.discarded_bytes = 0

    def write(self, _endpoint, data, timeout=None):
        mid, body = w.unframe(bytes(data))
        self.said.append((mid, body))
        if mid == w.MESG_SYSTEM_RESET_ID:
            self.out.append((w.MESG_STARTUP_MESG_ID, b"\x20"))
        elif mid == w.MESG_REQUEST_ID and body[1] == w.MESG_RADIANT_DIAG_ID:
            self.out.append((w.MESG_RADIANT_DIAG_ID, bytes([3, 1, 0, 1]) + b"".join(
                n.to_bytes(4, "little") for n in (9, 0, 5, 3, 1, 0, 0, 0))))
        elif mid in (w.MESG_BROADCAST_DATA_ID, w.MESG_ACKNOWLEDGED_DATA_ID, w.MESG_BURST_DATA_ID):
            pass
        else:
            # A beacon comes between a command and its answer.
            self.out.append((w.MESG_BROADCAST_DATA_ID, bytes([1]) + bytes(8)))
            self.out.append((w.MESG_RESPONSE_EVENT_ID, bytes([0, mid, 0x15 if mid in self.refuse else 0])))

    def next_frame(self, deadline):
        if self.out:
            return self.out.pop(0)
        time.sleep(0.002)
        return None


class PortTest(unittest.TestCase):
    def port(self, **kw):
        s = Stick(**kw)
        p = B.Port(s, s)
        self.addCleanup(lambda: (setattr(p, "going", False), p.thread.join(2)))
        return s, p

    def test_opens_a_master_and_keeps_what_came_meanwhile(self):
        s, p = self.port()
        p.reset()
        p.master(0, 0x1234, 273, 57)
        self.assertIn((w.MESG_CHANNEL_ID_ID, bytes([0, 0x34, 0x12, B.TYPE, B.TT])), s.said)
        self.assertIn((w.MESG_CHANNEL_MESG_PERIOD_ID, bytes([0, 273 & 255, 1])), s.said)
        got = p.take(0.1)
        self.assertGreaterEqual(len(got), 5)
        self.assertEqual({x[1:3] for x in got}, {("data", 1)})

    def test_events_and_bursts(self):
        s, p = self.port()
        p.burst(1, bytes(64))
        self.assertEqual([b[0] for m, b in s.said if m == w.MESG_BURST_DATA_ID],
                         [0x01, 0x21, 0x41, 0x61, 0x21, 0x41, 0x61, 0xA1])
        s.out.append((w.MESG_RESPONSE_EVENT_ID, bytes([1, 1, w.EVENT_TRANSFER_TX_FAILED])))
        self.assertEqual([x[1:] for x in p.take(0.5)], [("event", 1, B.TX_FAILED)])
        self.assertEqual((B.TX_DONE, B.GO_TO_SEARCH),
                         (w.EVENT_TRANSFER_TX_COMPLETED, w.EVENT_RX_FAIL_GO_TO_SEARCH))

    def test_a_refusal_and_a_stick_that_is_gone(self):
        _, p = self.port(refuse=(w.MESG_OPEN_CHANNEL_ID,))
        with self.assertRaisesRegex(B.Stop, "open refused: 0x15"):
            p.slave(0, 1, 8070, 57)
        s, p = self.port()
        s.next_frame = unittest.mock.Mock(side_effect=OSError("unplugged"))
        with self.assertRaisesRegex(B.Stop, "unplugged"):
            p.take(1)

    def test_page_3_and_the_flood(self):
        s, p = self.port()
        self.assertEqual(B.short(p.diag()), 0)
        s.discarded_bytes = 5       # from before
        with unittest.mock.patch.object(B.time, "sleep"):
            whole, broken = p.flood(0.2, 100)
        self.assertGreater(whole, 10)
        self.assertEqual(broken, 0)


class Images(unittest.TestCase):
    def rig(self, d):
        import hashlib

        lines = []
        for name in ("front_feather.uf2", "front_promicro.uf2", "promicro_ble_new.uf2"):
            (Path(d) / name).write_bytes(name.encode())
            lines.append(f"{hashlib.sha256(name.encode()).hexdigest()}  {name}  new.12345678")
        (Path(d) / "IMAGES").write_text("\n".join(lines) + "\n")
        (Path(d) / "lock").write_text("")
        r = B.Rig(d, d, Path(d) / "lock")
        self.addCleanup(r.log.close)
        r.sleep = r.say = lambda *_: None
        return r

    def test_the_pro_micro_waits_for_the_feather(self):
        with tempfile.TemporaryDirectory() as d:
            r = self.rig(d)
            with unittest.mock.patch.object(r, "_script", return_value=(0, "")), \
                    unittest.mock.patch.object(r, "_is"), \
                    unittest.mock.patch.object(r, "off", side_effect=lambda b: r.running().get(b, "")):
                with self.assertRaisesRegex(B.Stop, "has not left an image of the kind front"):
                    r.flash("promicro", "front_promicro")
                r.prove("front_feather", "front_feather")
                r.flash("promicro", "front_promicro")
                with self.assertRaisesRegex(B.Stop, "kind ble"):
                    r.flash("promicro", "promicro_ble_new")
            self.assertEqual(r.running(), {"feather": "front_feather", "promicro": "front_promicro"})
            r.log.close()

    def test_a_file_that_changed_is_refused(self):
        with tempfile.TemporaryDirectory() as d:
            self.rig(d).log.close()
            (Path(d) / "front_feather.uf2").write_bytes(b"other")
            with self.assertRaisesRegex(B.Stop, "not the file in IMAGES"):
                B.Rig(d, d, Path(d) / "lock")

    def test_rows_are_kept_as_json(self):
        with tempfile.TemporaryDirectory() as d:
            r = self.rig(d)
            r.step = "matter"
            r.put({"text": "Matter server started; bridge store NOT cleared"})
            r.log.close()
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(B.main(["judge", d + "/rows.jsonl"]), 0)
            self.assertEqual(json.loads((Path(d) / "rows.jsonl").read_text())["step"], "matter")


if __name__ == "__main__":
    unittest.main()
