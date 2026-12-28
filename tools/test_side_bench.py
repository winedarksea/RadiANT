#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""side_bench.py on invented boards: the steps, the judgement, and what a stick says."""

from __future__ import annotations

import contextlib
import hashlib
import io
import os
import signal
import sys
import tempfile
import threading
import time
import unittest
import unittest.mock
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ant_wire as w  # noqa: E402
import side_bench as B  # noqa: E402

HERE = Path(__file__).resolve().parent


def sit(rig, steps):
    """A sitting on invented boards, and what has to hold after each."""
    got = B.run(rig, steps)
    assert not rig.harm, rig.harm
    assert not (rig.ports or rig.shells or rig.jobs), "a port is still open"
    return got


def failing(bad, steps, verdicts=("FAIL", "NOT MEASURED"), **kw):
    return {name for name, verdict, _ in sit(B.FakeRig(bad, **kw), steps) if verdict in verdicts}


class Dry(unittest.TestCase):
    def test_good_boards_pass_every_step(self):
        for seed in (1, 3):
            rig = B.FakeRig(seed=seed)
            got = sit(rig, B.STEPS)
            self.assertEqual([v for v in got if v[1] != "PASS"], [])
            self.assertEqual({v[0] for v in got}, set(B.LIMITS))

    def test_each_fault_fails_its_own_limit(self):
        for bad, step, limit in (
                ("uart", "uart", "uart"), ("opens", "radio ble", "opens"), ("grid", "radio direct", "grid"),
                ("windows", "radio direct", "windows"), ("track", "radio direct", "track"),
                ("masters", "radio ble", "masters"), ("matter", "matter", "matter"),
                ("light", "light", "light"), ("trim", "trim", "trim"), ("gap", "trim", "trim gap"),
                ("idle", "idle", "idle"), ("strap", "strap", "strap"), ("windows", "ti", "windows"),
                ("late", "press", "press"), ("lost", "press", "press"), ("ends", "ends", "ends")):
            with self.subTest(bad=bad, step=step):
                self.assertEqual(failing([bad], [step], ("FAIL",)), {limit})

    def test_a_press_that_opens_no_radio_measures_nothing(self):
        # A closed radio is then no sign that it closes.
        rig = B.FakeRig(["shut"])
        self.assertEqual([v[1] for v in sit(rig, ["ends"])], ["NOT MEASURED"])
        row = next(r for r in rig.rows if "gone" in r)
        self.assertEqual([row[k] for k in ("gone", "rejoin", "hold")], ["?"] * 3)

    def test_a_lever_that_does_not_pair_measures_nothing(self):
        got = sit(B.FakeRig(["pair"]), ["idle", "ends", "press"])
        self.assertEqual([v[:2] for v in got], [(s, "NOT MEASURED") for s in ("idle", "ends", "press")])

    def test_a_late_shift_is_not_a_lost_one(self):
        rows = B.FakeRig(["late"])
        sit(rows, ["ble"])
        ms = [x["ms"] for r in rows.rows for x in r.get("rounds", ())]
        self.assertTrue(ms and min(ms) > B.BLE_LATE_MS, ms)
        self.assertIn("0 lost, 3 late", B.judge(rows.rows)[0][2])

    def test_a_sender_that_was_never_heard_counts_nowhere(self):
        got = sit(B.FakeRig(["deaf"]), ["radio direct"])
        text = [t for n, v, t in got if n == "track" and v == "PASS"]
        self.assertEqual(len(text), 2)
        for t in text:
            self.assertIn("left out, not heard within 20 s: #41003", t)

    def test_no_harm_seen_is_not_called_proof(self):
        for step, limit in (("uart", "uart"), ("radio ble", "opens")):
            texts = [t for n, _, t in sit(B.FakeRig(), [step]) if n == limit]
            self.assertTrue(texts and all("o harm seen" in t and "no proof" in t for t in texts), texts)

    def test_a_step_that_stops_does_not_stop_the_next(self):
        # Whatever is raised: a Stop, a wrong assumption, a flash script that never ends.
        for exc in (B.Stop("no port"), TypeError("None - None"), ValueError("bad JSON"),
                    B.subprocess.TimeoutExpired("x", 240)):
            rig = B.FakeRig()
            with unittest.mock.patch.object(rig, "boot", side_effect=exc):
                got = sit(rig, ["matter", "light"])
            self.assertEqual([v[:2] for v in got], [("matter", "NOT MEASURED"), ("light", "PASS")])
            self.assertEqual(B.show(got, lambda _: None), 2)

    def test_one_reply_in_twenty_is_lost(self):
        for seed in range(1, 7):
            rig = B.FakeRig(["reply"], seed)
            got = sit(rig, ["trim", "idle", "ends", "press", "ble"])
            self.assertNotIn("FAIL", [v[1] for v in got])
            self.assertEqual([r for r in rig.rows if "stopped" in r], [])

    def test_a_gear_count_of_another_image_stops_the_step(self):
        # Every shift is refused then, and each press would count as lost.
        lever = B.Lever(B.FakeRig())
        with unittest.mock.patch.object(B, "read_gear", return_value={"gear": 4, "count": 2, "moving": False}):
            with self.assertRaisesRegex(B.Stop, "gear 4 of 2"):
                lever.gear()

    def test_a_press_whose_answer_is_lost_is_not_read(self):
        # It may have shifted or not: neither a time nor a lost press.
        for line in ("rm press", "eq gear"):
            rig = B.FakeRig()
            lever = B.Lever(rig)
            lever.pair()
            self.assertGreater(lever.press(), 0)
            real = rig.answer

            def lost(board, asked, line=line, real=real):
                text = real(board, asked)
                return "" if asked.startswith(line) else text
            with unittest.mock.patch.object(rig, "answer", lost):
                self.assertEqual(lever.press(), "?")

    def test_a_board_refuses_its_first_flash_or_does_not_hear_the_request(self):
        for bad in ("flash", "uf2"):
            self.assertEqual(failing([bad], B.STEPS), set(), bad)

    def test_a_dead_serial_port_costs_its_step_only(self):
        for step, moment in (("trim", 40), ("press", 300), ("uart", 3)):
            with self.subTest(step=step):
                rig = B.FakeRig(["port"], dies=(step, moment))
                got = sit(rig, [step, "light"])
                self.assertEqual({v for n, v, _ in got if n == "light"}, {"PASS"})
                self.assertIn((step, "NOT MEASURED"), [v[:2] for v in got])

    def test_ctrl_c_in_every_step(self):
        """It ends the sitting, resets every stick, and the step goes on when it is run again."""
        for step in B.STEPS:
            whole = B.FakeRig()
            sit(whole, [step])
            for k in range(8):
                at = 1 + (whole.moments - 1) * k // 8
                with self.subTest(step=step, at=at):
                    rig = B.FakeRig(break_at=(step, at))
                    B.run(rig, [step, "matter"])
                    self.assertEqual(rig.harm, [])
                    self.assertFalse(rig.ports or rig.shells or rig.jobs)
                    self.assertEqual(rig.rows[-1].get("stopped"), "Ctrl+C")
                    rig.break_at = None
                    self.assertEqual({v for _, v, _ in sit(rig, [step])}, {"PASS"})

    def test_a_step_run_again_goes_on(self):
        rig = B.FakeRig(["port"], dies=("press", 900))
        sit(rig, ["press"])
        had = [r for r in rig.rows if "ms" in r]
        self.assertGreater(len(had), B.PRESSES)
        rig.bad.clear()
        self.assertEqual([v[1] for v in sit(rig, ["press"])], ["PASS", "PASS"])
        now = [r for r in rig.rows if "ms" in r]
        self.assertEqual((now[:len(had)], len(now)), (had, len(B.LEVER_ORDER) * B.PRESSES))

    def test_an_ended_step_run_again_replaces_its_result(self):
        rig = B.FakeRig(["matter"])
        sit(rig, ["matter"])
        rig.bad.clear()
        self.assertEqual([v[1] for v in sit(rig, ["matter"])], ["PASS"])

    def test_the_invented_rig_replaces_what_the_real_one_has(self):
        own = {"gone", "is_", "code", "start", "pass_time", "answer", "_slot", "_press"}
        for fake, real in ((B.FakeRig, B.Rig), (B.FakePort, B.Port), (B.FakeShell, B.Shell), (B.FakeHand, B.Hand)):
            for name in {n for n in vars(fake) if callable(getattr(fake, n)) and n[:2] != "__"} - own:
                self.assertTrue(hasattr(real, name), f"{real.__name__} has no {name}")

    def test_dry_opens_nothing(self):
        # Nothing here may touch the bench: another run may be on it.
        # None: an import of it fails, also when another test has loaded it.
        with unittest.mock.patch.dict(sys.modules, {"usb": None, "serial": None}), \
                unittest.mock.patch.object(B, "Rig", side_effect=AssertionError), \
                unittest.mock.patch.object(B, "Port", side_effect=AssertionError), \
                unittest.mock.patch.object(B.subprocess, "run", side_effect=AssertionError), \
                contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(B.main(["dry"]), 0)
            self.assertEqual(B.main(["dry", "--bad", "grid"]), 1)
        self.assertIn("with the owner", out.getvalue())

    def test_run_needs_the_lock(self):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(B.main(["run", "--images", d, "--out", d, "--lock", d + "/none", "--holder", "x"]), 2)
        self.assertIn("take the bench lock", out.getvalue())


class Judge(unittest.TestCase):
    def test_too_few_searches_is_no_result(self):
        rows = [{"step": "strap", "images": dict(zip(B.DUTS, c)), "searches": dict.fromkeys(B.DUTS, 1),
                 "heard": dict.fromkeys(B.DUTS, 0.9)} for c in (("new", "old"), ("old", "new"))]
        self.assertEqual([v[1] for v in B.judge(rows)], ["NOT MEASURED"])

    def test_a_swap_takes_the_boards_out(self):
        # One board hears 5 points less, whatever it runs: that is not the code.
        def board(share):
            due = [B.BIN_S * 32768 / p for _, p in B.EVERYONE]
            return {"got": [[n * (share + 0.001 * (k % 3)) for k in range(12)] for n in due],
                    "heard": [True] * len(due), "diag": dict.fromkeys(B.DIAG, 0)}
        halves = [dict(zip(B.DUTS, codes)) for codes in (("old", "new"), ("new", "old"))]
        rows = [{"step": "radio direct", "images": h, "track": dict(zip(B.DUTS, map(board, (0.9, 0.85))))}
                for h in halves]
        self.assertEqual({v for n, v, _ in B.judge(rows) if n == "track"}, {"PASS"})
        # and the same loss that goes with the code is one
        rows[1]["track"] = dict(zip(B.DUTS, map(board, (0.85, 0.9))))
        self.assertEqual({v for n, v, _ in B.judge(rows) if n == "track"}, {"FAIL"})

    def test_a_field_that_the_radio_does_not_count(self):
        """An nRF says so of two fields of page 3, and the tool that reads it makes them None."""
        got = {b: B.FakePort(B.FakeRig(), b).diag() for b in B.DUTS}
        self.assertIsNone(got["feather"]["status_err"])
        self.assertEqual(B.short(got["feather"]), 0)
        self.assertIsNone(B.short({**got["feather"], "term_error": None}))

    def test_a_stopped_or_odd_row_costs_its_own_result_only(self):
        rows = [{"step": "uart", "stopped": "no port"}, {"step": "strap", "images": 1, "searches": 2},
                {"step": "matter", "text": "bridge store NOT cleared, Matter server started"}]
        got = B.judge(rows)
        self.assertEqual([v[:2] for v in got],
                         [("uart", "NOT MEASURED"), ("matter", "PASS"), ("rows", "NOT MEASURED")])

    def test_a_limit_between_two_looks_at_the_radio(self):
        # One look lost makes the radio seem open 3 s longer.
        for gone, verdict in (([8.9, 9.5], "PASS"), ([8.9, 11.9], "NOT MEASURED"), ([10.1, 10.7], "FAIL")):
            row = {"step": "ends", "gone": gone, "rejoin": [2.0, 2.6], "hold": [62.0, 63.0], "shifts": [True] * 3}
            self.assertEqual(B.judge([row])[0][1], verdict)

    def test_presses_that_were_not_read_are_not_lost_ones(self):
        rows = [{"step": "press", "arm": a, "ms": 10.0 + i % 3} for a in ("a", "b", "a0", "b0") for i in range(30)]
        more = [{"step": "press", "arm": "b", "ms": "?"}] * 9
        self.assertEqual({v[1] for v in B.judge(rows + more)}, {"PASS"})
        self.assertIn("lost 0 of 30 and 0 of 30, 9 not read", B.judge(rows + more)[0][2])
        self.assertEqual(B.judge(rows[:59] + rows[60:] + more)[0][1], "NOT MEASURED")

    def test_what_works_with_neither_code_is_no_pass(self):
        def board(burst):
            return {"up": [[5, 60]] * 2, "down": [[3, 60]] * 2, "burst": [[burst, 60]] * 2, "heard": [True] * 2}
        rows = [{"step": "radio ble", "images": dict(zip(B.DUTS, c)), "masters": dict.fromkeys(B.DUTS, board(60))}
                for c in (("old", "new"), ("new", "old"))]
        self.assertEqual([v[1] for v in B.judge(rows)], ["PASS", "PASS", "NOT MEASURED"])
        rows[0]["masters"] = {"feather": board(6), "promicro": board(60)}   # only the new code fails
        rows[1]["masters"] = {"feather": board(60), "promicro": board(6)}
        self.assertEqual([v[1] for v in B.judge(rows)], ["PASS", "PASS", "FAIL"])

    def test_an_old_code_that_is_not_fast_measures_nothing(self):
        self.assertEqual(B.grid_verdict("feather", {"ppm": 5, "rms": 9}, {"ppm": 5, "rms": 9})[1], "NOT MEASURED")
        self.assertEqual(B.grid_verdict("feather", {"ppm": 125, "rms": 9}, {"ppm": 125, "rms": 9})[1], "FAIL")

    def test_idle_row(self):
        snap = lambda ms, n, seq: {"ok": True, "fields": {"uptime_ms": ms, "idle_entries": n, "seq": seq}}  # noqa: E731
        got = B.idle_row({"samples": {"valid": 200, "hfxo_running": 2},
                          "diag": {"snapshots": [snap(18013, 29, 36), snap(78017, 102, 156)]}}, 3.0)
        self.assertEqual(got, {"samples": 200, "hfxo": 0.01, "wakes": 0.22, "meter": 1.0, "ua": 3.0})

    def test_patterns_against_the_firmware(self):
        """What the script reads is what the apps print."""
        apps = HERE.parent / "apps"
        for path, text in (("bike_light/src/main.c", '"#%u tt 0x%02x: '),
                           ("equipment/src/eq_shell.c", "device type 0x%02x #%u"),
                           ("equipment/src/kind_shifting.c", '"trim %d, refused easier'),
                           ("remote/src/rm_shell.c", '"radio: %s, opens %u closes'),
                           ("remote/src/rm_shell.c", '"state %s;'),
                           ("remote/src/rm_shell.c", '"pairing %u: '),
                           ("remote/src/main_ble.c", '"state %s%s;'),
                           ("remote/src/main_ble.c", '"forgotten here only'),
                           ("remote/src/main_ble.c", '"control %u pressed for %u ms"'),
                           ("dongle_thread/src/matter/matter_app.cpp", "Matter server started")):
            self.assertIn(text, (apps / path).read_text(encoding="utf-8"), path)
        clock = (apps / "equipment/src/kind_shifting.c").read_text(encoding="utf-8")
        if "gear time" not in clock:
            self.skipTest("the step `press` needs wip/sp-offset, which is not merged here")
        self.assertIn('"began %lld now %lld ms"', clock)
        self.assertIn('"control %u pressed for %u ms, now %lld ms"',
                      (apps / "remote/src/rm_shell.c").read_text(encoding="utf-8"))


class Stick:
    """What a stick answers, as `dev` and `reader` of a Port."""

    def __init__(self, refuse=(), mute=(), after=None):
        self.refuse, self.said, self.out = refuse, [], []
        self.mute = list(mute)          # one answer to each of these is lost
        self.after = after              # (message, what is raised once it is written)
        self.checksum_errors = self.discarded_bytes = 0

    def write(self, _endpoint, data, timeout=None):
        mid, body = w.unframe(bytes(data))
        self.said.append((mid, body))
        if self.after and mid == self.after[0]:
            raise self.after[1]
        if mid in self.mute:
            self.mute.remove(mid)
            return
        if mid == w.MESG_SYSTEM_RESET_ID:
            self.out.append((w.MESG_STARTUP_MESG_ID, b"\x20"))
        elif mid == w.MESG_REQUEST_ID and body[1] == w.MESG_RADIANT_DIAG_ID:
            self.out.append((w.MESG_RADIANT_DIAG_ID, bytes([3, 1, 0, 1]) + b"".join(
                n.to_bytes(4, "little") for n in (9, 0, 5, 3, 1, B.ant_diag.NOT_MEASURED, B.ant_diag.NOT_MEASURED, 0))))
        elif mid in (w.MESG_BROADCAST_DATA_ID, w.MESG_ACKNOWLEDGED_DATA_ID, w.MESG_BURST_DATA_ID):
            pass
        else:
            # A beacon comes between a command and its answer.
            self.out.append((w.MESG_BROADCAST_DATA_ID, bytes([1]) + bytes(8)))
            self.out.append((w.MESG_RESPONSE_EVENT_ID, bytes([0, mid, 0x15 if mid in self.refuse else 0])))
            if mid == w.MESG_CLOSE_CHANNEL_ID:
                self.out.append((w.MESG_RESPONSE_EVENT_ID, bytes([0, w.MESG_EVENT_ID, w.EVENT_CHANNEL_CLOSED])))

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
        whole, broken = p.flood(0.2, 100)
        self.assertGreater(whole, 10)
        self.assertEqual(broken, 0)


    def test_a_lost_answer_is_asked_for_again(self):
        # A channel that is there already refuses to be opened: it was opened the first time.
        s, p = self.port(mute=(w.MESG_OPEN_CHANNEL_ID, w.MESG_SYSTEM_RESET_ID))
        p.reset()
        s.refuse = (w.MESG_OPEN_CHANNEL_ID,)
        p.slave(0, 1, 8070, 57)
        self.assertEqual([m for m, _ in s.said].count(w.MESG_OPEN_CHANNEL_ID), 2)

    def closed(self, s, p):
        with unittest.mock.patch("ant_probe.close_device") as shut:
            p.close()
        shut.assert_called_once_with(s)
        self.assertFalse(p.thread.is_alive())

    def test_ctrl_c_in_a_scan_ends_the_scan(self):
        # Garmin's stick stays in scan mode until it is replugged when it is closed there.
        s, p = self.port(after=(w.MESG_OPEN_RX_SCAN_MODE_ID, KeyboardInterrupt()))
        with self.assertRaises(KeyboardInterrupt):
            p.scan(5, [1])
        self.assertEqual([m for m, _ in s.said[-2:]], [w.MESG_CLOSE_CHANNEL_ID, w.MESG_SYSTEM_RESET_ID])
        self.assertFalse(p.scanning)
        self.closed(s, p)

    def test_a_port_is_reset_before_it_is_closed(self):
        s, p = self.port()
        self.closed(s, p)
        self.assertEqual(s.said, [(w.MESG_SYSTEM_RESET_ID, b"\0")])

    def test_a_dead_port_is_closed_all_the_same(self):
        s, p = self.port()
        s.next_frame = unittest.mock.Mock(side_effect=OSError("unplugged"))
        p.thread.join(2)
        s.write = unittest.mock.Mock(side_effect=OSError("unplugged"))
        self.closed(s, p)

    def test_another_thread_stops_when_the_port_is_taken_from_it(self):
        s, p = self.port()
        bad = []

        def go():
            try:
                while True:
                    p.send(0, bytes(8), False)
                    p.take(0.01)
            except B.Stop as exc:
                bad.append(str(exc))
        t = threading.Thread(target=go, daemon=True)
        t.start()
        p.leave()
        t.join(2)
        self.assertEqual(bad, ["the stick is being closed"])
        self.closed(s, p)


class CtrlC(unittest.TestCase):
    def test_it_waits_for_the_end_of_a_flash(self):
        did = []
        with self.assertRaises(KeyboardInterrupt):
            with B.unbroken():
                with B.unbroken():
                    signal.raise_signal(signal.SIGINT)
                    did.append("inner")
                did.append("outer")
        self.assertEqual(did, ["inner", "outer"])
        self.assertIs(signal.getsignal(signal.SIGINT), signal.default_int_handler)

    def test_a_program_runs_to_its_end(self):
        with tempfile.TemporaryDirectory() as d:
            r = B.FakeRig()
            r.out = Path(d)
            t = threading.Timer(0.3, signal.raise_signal, (signal.SIGINT,))
            t.start()
            with self.assertRaises(KeyboardInterrupt):
                r._program("x", [sys.executable, "-c", "import time; time.sleep(1); print('to its end')"])
            self.assertIn("to its end", (Path(d) / "flash.log").read_text())

    @unittest.skipUnless(os.name == "nt", "taskkill")
    def test_a_program_that_hangs(self):
        with tempfile.TemporaryDirectory() as d:
            r = B.FakeRig()
            r.out = Path(d)
            rc, text = r._program("x", [sys.executable, "-c", "import time; time.sleep(60)"], limit=0.5)
            self.assertEqual((rc, text), (-1, "\nended after 0.5 s\n"))


class Images(unittest.TestCase):
    NAMES = ("front_ant_feather.uf2", "front_dual_feather.uf2", "front_ant_promicro.uf2", "promicro_ble_new.uf2",
             "feather_ble_new.uf2")

    def write(self, d, commit="12345678", names=NAMES):
        lines = []
        for name in names:
            (Path(d) / name).write_bytes(name.encode())
            lines.append(f"{hashlib.sha256(name.encode()).hexdigest()}  {name}  {name[:-4]}.{commit}")
        (Path(d) / "lock").write_text("HELD coordinator")
        return lines

    def rig(self, d):
        (Path(d) / "IMAGES").write_text("\n".join(self.write(d)) + "\n")
        r = B.Rig(d, Path(d) / "out", Path(d) / "lock", "coordinator")
        self.addCleanup(r.log.close)
        r.sleep = r.say = lambda *_: None
        return r

    @contextlib.contextmanager
    def boards(self, r, scripts=(), says=None):
        """The real Rig above boards that go when asked and say what they were flashed with.
        `scripts`: exit codes of the first flashes. `says`: what a board says instead."""
        codes, drives, runs = list(scripts), set(), {}

        def script(name, _p, path, _l, label, *_):
            board = next(b for b in B.DUTS if B.VOLUME[b] == label)
            assert board in drives, "copied to a drive that is not there"
            if codes and codes.pop(0):
                return 1, ""
            drives.discard(board)
            runs[board] = Path(path).stem
            return 0, ""
        self.asked = []
        with unittest.mock.patch.object(r, "_script", side_effect=script), \
                unittest.mock.patch.object(r, "drive", side_effect=lambda b: b in drives), \
                unittest.mock.patch.object(r, "_ask_uf2", side_effect=lambda b: (self.asked.append(b), drives.add(b))), \
                unittest.mock.patch.object(r, "ask", side_effect=lambda b, _: f"\r\n{says or r.label[runs[b]]}:~$ "), \
                unittest.mock.patch.object(r, "_maker", side_effect=lambda b: says or r.label[runs[b]]):
            yield drives

    def test_the_pro_micro_waits_for_the_feather(self):
        with tempfile.TemporaryDirectory() as d:
            r = self.rig(d)
            with self.boards(r):
                r.flash("feather", "front_dual_feather")
                r.flash("feather", "feather_ble_new")
                # That a dual image was left says nothing of an ANT-only one.
                with self.assertRaisesRegex(B.Stop, "has not run front_ant_feather and left it"):
                    r.flash("promicro", "front_ant_promicro")
                r.prove("front_ant_feather", "front_dual_feather")
                r.flash("promicro", "front_ant_promicro")
            self.assertEqual(r.running(), {"feather": "front_dual_feather", "promicro": "front_ant_promicro"})
            r.log.close()

    def test_an_image_that_did_not_say_who_it_is_proves_nothing(self):
        with tempfile.TemporaryDirectory() as d:
            r = self.rig(d)
            with self.boards(r, says="front_ant_feather.00000000"):
                with self.assertRaisesRegex(B.Stop, "the feather says front_ant_feather.00000000"):
                    r.flash("feather", "front_ant_feather")
            self.assertEqual((r.running(), r.state["proven"]), ({"feather": None}, []))
            with self.boards(r):
                r.flash("feather", "front_dual_feather")
            self.assertEqual(r.state["proven"], [])
            r.log.close()

    def test_a_name_whose_start_was_lost_is_asked_for_again(self):
        with tempfile.TemporaryDirectory() as d:
            r = self.rig(d)
            answers = ["", "t_feather.12345678:~$ ", "\r\nfront_ant_feather.12345678:~$ "]
            with self.boards(r), unittest.mock.patch.object(r, "ask", side_effect=answers):
                r.flash("feather", "front_ant_feather")
            self.assertEqual(r.running(), {"feather": "front_ant_feather"})
            r.log.close()

    def test_a_stick_waits_for_the_watchdog_of_the_image_before(self):
        with tempfile.TemporaryDirectory() as d:
            r, slept = self.rig(d), []
            r.sleep = slept.append
            with self.boards(r):
                for image, waits in (("front_ant_feather", False), ("feather_ble_new", True),
                                     ("feather_ble_new", False), ("front_ant_feather", False)):
                    slept.clear()
                    r.flash("feather", image)
                    self.assertEqual(B.WATCHDOG_S in slept, waits, image)
            r.log.close()

    def test_a_copy_that_failed_is_tried_once_more(self):
        with tempfile.TemporaryDirectory() as d:
            r = self.rig(d)
            with self.boards(r, scripts=(1, 0)):
                r.flash("feather", "front_ant_feather")
            self.assertEqual(r.running(), {"feather": "front_ant_feather"})
            with self.boards(r, scripts=(1, 1)) as drives:
                with self.assertRaisesRegex(B.Stop, "was not flashed"):
                    r.flash("feather", "front_dual_feather")
                self.assertEqual((r.running(), drives), ({"feather": None}, {"feather"}))
                # It is still in its bootloader, so the next flash finds the drive and asks nothing.
                r.flash("feather", "front_dual_feather")
                self.assertEqual(self.asked, ["feather"])
            r.log.close()

    def test_a_board_is_off_only_when_its_drive_is_there(self):
        with tempfile.TemporaryDirectory() as d:
            r, t = self.rig(d), [0.0]
            r.now, r.sleep = lambda: t[0], lambda s: t.__setitem__(0, t[0] + s)
            with unittest.mock.patch.object(r, "drive", return_value=False), \
                    unittest.mock.patch.object(r, "_ask_uf2") as asked:
                with self.assertRaisesRegex(B.Stop, "double-tap"):
                    r.off("feather")
            self.assertEqual(asked.call_count, 3)
            r.log.close()

    def test_a_file_that_changed_and_a_mix_of_commits_are_refused(self):
        with tempfile.TemporaryDirectory() as d:
            self.rig(d).log.close()
            lines = self.write(d)[1:] + self.write(d, "87654321", self.NAMES[:1])
            (Path(d) / "IMAGES").write_text("\n".join(lines))
            with self.assertRaisesRegex(B.Stop, "more than two commits"):
                B.Rig(d, Path(d) / "out", Path(d) / "lock", "coordinator")
            # rows of one pair of commits and images of another
            (Path(d) / "IMAGES").write_text("\n".join(self.write(d, "87654321")))
            with self.assertRaisesRegex(B.Stop, "give another --out"):
                B.Rig(d, Path(d) / "out", Path(d) / "lock", "coordinator")
            (Path(d) / "front_ant_feather.uf2").write_bytes(b"other")
            with self.assertRaisesRegex(B.Stop, "not the file in IMAGES"):
                B.Rig(d, Path(d) / "out", Path(d) / "lock", "coordinator")

    def test_the_lock_of_another(self):
        with tempfile.TemporaryDirectory() as d:
            mine, other = (Path(d) / "claude/s" / n / "scratchpad/bench.lock" for n in "12")
            mine.parent.mkdir(parents=True)
            mine.write_text("HELD someone else")
            with self.assertRaisesRegex(B.Stop, "not of 'coordinator'"):
                B.check_lock(mine, "coordinator")
            mine.write_text("HELD coordinator")
            B.check_lock(mine, "coordinator")
            other.mkdir(parents=True)           # some take it as a folder
            (other / "owner").write_text("a long run")
            with self.assertRaisesRegex(B.Stop, "another session holds the bench: .*a long run"):
                B.check_lock(mine, "coordinator")

    def test_an_image_that_is_missing_stops_it_before_the_first_flash(self):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()) as out, \
                unittest.mock.patch.object(B.Rig, "prepare", side_effect=AssertionError):
            self.rig(d).log.close()
            self.assertEqual(B.main(["run", "--images", d, "--out", d + "/out", "--lock", d + "/lock",
                                     "--holder", "coordinator", "radio", "ble"]), 2)
            self.assertIn("no images feather_ble_old, promicro_ble_old", out.getvalue())

    def test_a_step_does_not_go_on_with_images_built_anew(self):
        with tempfile.TemporaryDirectory() as d:
            for built, left in (("a", 0), ("a", 1), ("b", 0)):
                r = self.rig(d)
                r.digest["feather_ble_new"] = built
                r.begin("radio ble")
                self.assertEqual(len(r.of("radio ble")), left)
                if not left:
                    r.put({"images": {}, "opens": {}})
                r.log.close()

    def test_rows_and_state_are_read_back(self):
        with tempfile.TemporaryDirectory() as d:
            r = self.rig(d)
            r.begin("matter")
            r.put({"text": "Matter server started; bridge store NOT cleared"})
            r.keep(paired="rear_feather")
            r.log.close()
            again = self.rig(d)
            self.assertEqual((again.rows, again.state), (r.rows, r.state))
            again.log.close()
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(B.main(["judge", d + "/out/rows.jsonl"]), 0)


if __name__ == "__main__":
    unittest.main()
