#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""tools/thread_dongle_bench.py: the counting and the judge on made-up runs, the link's three
programs against sticks that are simulated, and the parsing. No hardware."""

import contextlib
import copy
import io
import json
import random
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest import mock

import ant_wire as w
import thread_dongle_bench as b
from ant_probe import usb

HEALTH = {"event_overflows": 0, "tx_drops": 0, "burst_stalls": 0, "sched_denied": 3}
QUIET = {"boots": 0, "fatal": 0, "stale": 0, "stale_after_reset": 0, "pinned": 1, "detached": 0,
         "lines": 9}


def made_up(part="mixed", image="new", decision_14=True, loss=0.01, room=0.01, seed=1, **over):
    """A part as the model of the dongle gives it: with decision 14 a waiting message lets an
    opener's slot pass; without it the message goes out blind and both are lost."""
    rng = random.Random(seed)
    who, openers, bursts, send, gap = b.PARTS[part]
    p, seconds = 0.25, b.SECONDS.get(part, 60)
    slots, transfers = [], []
    heard = {"listener": [], ("dut" if who == "garmin" else "garmin"): []}
    slave = heard["dut" if who == "garmin" else "garmin"]
    due, written, waits = 1.0, None, 0
    for seq in range(1, int(seconds / p)):
        t = 100 + seq * p
        if send and written is None and due <= seq:
            written, waits = t - p * rng.uniform(0.2, 0.9), 0
        kind = b.BROADCAST
        if rng.random() < openers:
            kind = b.BURST if rng.random() < bursts else b.OPENER
        got = rng.random() >= loss
        blind = written is not None and not decision_14
        if rng.random() >= room:
            heard["listener"].append([seq, t + 0.002])
        if got and not blind:
            slave.append([seq, t + 0.004])
        outcome = "sent" if kind == b.BROADCAST else "done" if got and not blind else "failed"
        slots.append([seq, kind, outcome, t + 0.006])
        if written is None:
            continue
        end = None
        if blind:
            end = "failed" if kind != b.BROADCAST else "done"
        elif kind == b.BROADCAST or not got:
            end = "failed" if kind != b.BROADCAST or rng.random() < loss else "done"
        elif (waits := waits + 1) > 16:
            end = "failed"
        if end:
            transfers.append([written, t + 0.007, end])
            written, due = None, seq + rng.uniform(*gap)
    thread = {"before": "child", "after": "child",
              "ping": {"planned": seconds * 2, "sent": seconds * 2, "got": seconds * 2}}
    rec = {"part": part, "image": image, "period_s": p, "seconds": seconds, "slots": slots, "heard": heard,
           "frames": [t for _, t in heard["listener"]], "transfers": transfers, "startups": 0,
           "refused": {"master": 0, "slave": 0}, "from_slave": sum(x[2] == "done" for x in transfers), "console": dict(QUIET), "thread": thread,
           "health_before": dict(HEALTH), "health_after": dict(HEALTH),
           "subscription": {"ok": True, "reports": 40}}
    rec.update(over)
    return rec


def master_part(**over):
    a, c = made_up("master"), made_up("master_in")
    for x in c["slots"]:
        x[0] += 0x10000
        x[3] += 1000
    a["slots"] += c["slots"]
    a["transfers"] = [[s + 1000, e + 1000, o] for s, e, o in c["transfers"]]
    for who, rows in c["heard"].items():
        a["heard"].setdefault(who, []).extend([s + 0x10000, t + 1000] for s, t in rows)
    a["frames"] += [t + 1000 for t in c["frames"]]
    a.update(over)
    return a


def whole(**swap):
    """The records of a good run. swap: name=record or None."""
    recs = {
        "commission": {"part": "commission", "image": "new", "ok": True, "attempts": 1, "console": dict(QUIET), "seconds": 13.0, "window": True,
                       "bound": True, "worn": True},
        "track": made_up("track"), "mixed": made_up(), "every": made_up("every"), "master": master_part(),
        "attach": {"part": "attach", "image": "new", "seconds": 1.2, "read": True},
        "outage": made_up("outage"),
        "back": {"part": "back", "image": "new", "seconds": 40.0, "read": True},
        "burst": made_up("burst", image="burst"), "burst2": made_up("burst", image="burst", seed=2),
        "old": made_up("burst", image="oldburst", decision_14=False),
    }
    recs.update(swap)
    return [r for r in recs.values() if r]


def kinds(rec):
    return {name: verdict for name, verdict, _ in b.judge_part(rec)}


def failed(verdicts):
    return [x[0] for x in verdicts if x[1] == b.FAIL]


class Judge(unittest.TestCase):
    def test_a_good_run_passes(self):
        for seed in range(1, 21):
            v = b.judge(whole(mixed=made_up(seed=seed), burst2=made_up("burst", image="burst", seed=seed + 100),
                              burst=made_up("burst", image="burst", seed=seed)))
            self.assertEqual(b.code_of(v), 0, [x for x in v if x[1] != b.PASS])

    def test_the_old_behaviour_fails_in_every_seed(self):
        for seed in range(1, 21):
            v = b.judge(whole(mixed=made_up(decision_14=False, seed=seed)))
            self.assertEqual(b.code_of(v), 1)
            self.assertIn("mixed (new): openers answered while its message waits", failed(v))
            self.assertIn("mixed (new): both lost in one slot", failed(v))
            self.assertIn("mixed (new): its own messages", failed(v))

    def test_the_old_behaviour_fails_for_bursts_too(self):
        v = b.judge(whole(burst=made_up("burst", image="burst", decision_14=False)))
        self.assertIn("burst (burst): the master's bursts, waiting against not", failed(v))

    def test_an_old_image_without_the_fault_proves_nothing(self):
        v = b.judge(whole(old=made_up("burst", image="oldburst")))
        self.assertEqual(b.code_of(v), 2)

    def test_a_part_left_out_is_not_a_pass(self):
        for name in ("commission", "track", "mixed", "every", "master", "old", "attach", "outage", "back", "burst"):
            self.assertEqual(b.code_of(b.judge(whole(**{name: None}))), 2, name)
        self.assertEqual(b.code_of(b.judge([])), 2)

    def test_a_failure_is_not_repaired_by_a_repeat(self):
        bad = made_up(decision_14=False)
        self.assertEqual(b.code_of(b.judge([*whole(), bad])), 1)
        self.assertEqual(b.code_of(b.judge([bad, *whole()])), 1)

    def test_what_was_not_measured_may_be_repeated(self):
        deaf = made_up(room=0.2)
        self.assertEqual(b.code_of(b.judge(whole(mixed=deaf))), 2)
        self.assertEqual(b.code_of(b.judge([deaf, *whole()])), 0)

    def test_a_stopped_part(self):
        r = {"part": "every", "image": "new", "stopped": "dut: gone"}
        self.assertEqual(b.code_of(b.judge(whole(every=r))), 2)

    def test_a_bad_room_excuses_radio_limits_only(self):
        rec = made_up(decision_14=False, room=0.2)
        self.assertNotIn(b.FAIL, kinds(rec).values())
        rec["console"]["boots"] = 1
        self.assertEqual(kinds(rec)["mixed (new): no crash"], b.FAIL)

    def test_crash_restart_queue_and_network(self):
        for change, name in ((lambda r: r["console"].update(fatal=1), "no crash"),
                             (lambda r: r.update(startups=1), "no crash"),
                             (lambda r: r["health_after"].update(event_overflows=1), "queues"),
                             (lambda r: r["console"].update(detached=1), "attached")):
            rec = made_up()
            change(rec)
            self.assertEqual(kinds(rec)[f"mixed (new): {name}"], b.FAIL)
        for change, name in ((lambda r: r.update(health_after=None), "queues"),
                             (lambda r: r["thread"].update(after=None), "attached")):
            rec = made_up()
            change(rec)
            self.assertEqual(kinds(rec)[f"mixed (new): {name}"], b.NOT_MEASURED)

    def test_no_listener_no_verdict(self):
        rec = made_up()
        del rec["heard"]["listener"]
        self.assertEqual(kinds(rec)["mixed (new): the room"], b.NOT_MEASURED)

    def test_a_message_without_an_end_fails(self):
        rec = made_up("every")
        rec["transfers"][3][1:] = [None, "none"]
        self.assertEqual(kinds(rec)["every (new): the host is always told"], b.FAIL)
        rec = made_up("every")
        rec["transfers"][3][1] = rec["transfers"][3][0] + 22 * 0.25
        self.assertEqual(kinds(rec)["every (new): the host is always told"], b.FAIL)

    def test_too_few_is_not_a_pass(self):
        rec = made_up()
        rec["slots"] = rec["slots"][:200]
        rec["transfers"] = rec["transfers"][:40]
        self.assertEqual(kinds(rec)["mixed (new): openers answered while its message waits"], b.NOT_MEASURED)

    def test_a_deaf_dongle_fails_the_track(self):
        self.assertEqual(kinds(made_up("track", loss=0.05))["track (new): slots lost"], b.FAIL)
        self.assertEqual(kinds(made_up("track", loss=0.015))["track (new): slots lost"], b.PASS)

    def test_the_strap_and_the_subscription(self):
        rec = made_up("track")
        rec["console"]["stale"] = 1
        self.assertEqual(kinds(rec)["track (new): the strap stays heard"], b.FAIL)
        rec["console"]["stale_after_reset"] = 1
        self.assertEqual(kinds(rec)["track (new): the strap stays heard"], b.PASS)
        self.assertEqual(kinds(made_up("track", subscription=None))["track (new): subscription"], b.NOT_MEASURED)

    def test_refused_messages_count(self):
        for part, image, few, many in (("mixed", "new", 1, 60), ("burst", "burst", 20, 200)):
            for slave, want in ((few, b.PASS), (many, b.FAIL)):
                rec = made_up(part, image=image, refused={"master": 0, "slave": slave})
                self.assertEqual(kinds(rec)[f"{part} ({image}): taken by the stack"], want)

    def test_acknowledged_but_never_received(self):
        self.assertEqual(kinds(made_up(from_slave=10))["mixed (new): received by the master"], b.FAIL)

    def test_a_strap_that_is_never_tracked(self):
        rec = made_up("track")
        rec["console"]["pinned"] = 0
        self.assertEqual(kinds(rec)["track (new): the strap is tracked"], b.FAIL)
        self.assertEqual(kinds(made_up("track", subscription={"ok": True, "reports": 0}))["track (new): subscription"],
                         b.FAIL)

    def test_a_crash_while_commissioning(self):
        rec = whole()[0]
        rec["console"]["boots"] = 1
        self.assertEqual(kinds(rec)["commission: no crash"], b.FAIL)

    def test_a_stall_is_a_fault_except_in_burst(self):
        for part, image, want in (("mixed", "new", b.FAIL), ("burst", "burst", b.PASS)):
            rec = made_up(part, image=image)
            rec["health_after"]["burst_stalls"] = 4
            self.assertEqual(kinds(rec)[f"{part} ({image}): queues"], want)

    def test_pings(self):
        for got, sent, code in ((600, 600, 0), (560, 600, 1), (300, 300, 2)):
            recs = whole()
            for r in recs:
                if "ping" in r.get("thread", {}):
                    r["thread"]["ping"] = {"planned": 600, "sent": sent, "got": got}
            self.assertEqual(b.code_of(b.judge(recs)), code, (got, sent))

    def test_commissioning_and_coming_back(self):
        for part in ("commission", "attach", "back"):
            rec = next(r for r in whole() if r["part"] == part)
            for key in ("ok", "window", "bound", "worn", "read"):
                if key in rec:
                    self.assertIn(b.FAIL, kinds({**rec, key: False}).values(), key)
            self.assertIn(b.FAIL, kinds({**rec, "seconds": 999.0}).values())
        self.assertIn(b.FAIL, kinds({"part": "back", "image": "new", "seconds": None, "read": True}).values())


class Counting(unittest.TestCase):
    def rec(self, slots, transfers):
        return {"part": "mixed", "period_s": 0.25, "slots": slots, "transfers": transfers,
                "heard": {"listener": [[s[0], s[3]] for s in slots], "dut": []}}

    def test_waiting_free_and_unclear(self):
        slots = [[1, b.OPENER, "done", 10.0], [2, b.OPENER, "failed", 10.25], [3, b.OPENER, "done", 10.5]]
        n = b.count_link(self.rec(slots, [[10.05, 10.255, "failed"]]))
        self.assertEqual((n["opener_free_done"], n["opener_waiting"], n["opener_both_lost"]), (2, 1, 1))
        n = b.count_link(self.rec(slots, [[10.24, 10.5, "done"]]))
        self.assertEqual((n["opener_unclear"], n["opener_waiting"], n["opener_waiting_done"]), (1, 1, 1))

    def test_a_message_that_met_only_openers_had_no_chance(self):
        slots = [[i, b.OPENER, "done", 10 + i / 4] for i in range(1, 4)]
        n = b.count_link(self.rec(slots, [[10.1, 10.85, "failed"]]))
        self.assertEqual((n["sent_failed"], n["sent_no_chance"]), (1, 1))
        self.assertEqual(b.count_link(self.rec(slots, [[10.1, 10.51, "failed"]]))["sent_no_chance"], 0)
        slots[1][1] = b.BROADCAST
        self.assertEqual(b.count_link(self.rec(slots, [[10.1, 10.85, "failed"]]))["sent_no_chance"], 0)

    def test_a_repeated_payload_is_not_a_lost_slot(self):
        rec = master_part()
        gone = {s[0] for s in rec["slots"][::3]}
        rec["heard"]["listener"] = [x for x in rec["heard"]["listener"] if x[0] not in gone]
        self.assertEqual(kinds(rec)["master (new): the room"], b.PASS)
        rec["frames"] = rec["frames"][::2]
        self.assertEqual(kinds(rec)["master (new): the room"], b.NOT_MEASURED)

    def test_a_message_lost_two_slots_later_is_not_both_lost(self):
        slots = [[1, b.OPENER, "failed", 10.0], [2, b.BROADCAST, "sent", 10.25], [3, b.BROADCAST, "sent", 10.5]]
        self.assertEqual(b.count_link(self.rec(slots, [[9.9, 10.505, "failed"]]))["opener_both_lost"], 0)


# ---- sticks that are simulated: the link's programs, in real time ---------------------------

class Air:
    """One master and two slaves on one channel. decision_14 False: the slave's message goes
    out in the next slot whatever the master sends there, and is deaf in it."""

    def __init__(self, period, decision_14=True, mute_at=None):
        self.p, self.new, self.mute_at = period, decision_14, mute_at
        self.sticks, self.stop, self.n = [], threading.Event(), 0
        self.thread = threading.Thread(target=self.run, daemon=True)

    def add(self, name):
        s = SimStick(self, name)
        self.sticks.append(s)
        return s

    def run(self):
        due = time.perf_counter()
        while not self.stop.is_set():
            due += self.p
            time.sleep(max(0, due - time.perf_counter()))
            self.slot()

    def slot(self):
        master = next((s for s in self.sticks if s.kind == 0x10), None)
        if not master:
            return
        self.n += 1
        if self.mute_at and self.n > self.mute_at:
            return
        with master.lock:
            exchange, master.exchange = master.exchange, None
        for s in self.sticks:
            if s.kind is None or s is master:
                continue
            blind = s.exchange and not self.new
            if not blind:
                for msg, body in exchange or [(w.MESG_BROADCAST_DATA_ID, bytes([0]) + master.page)]:
                    s.say(msg, body)
            if s.kind == 0x40:
                continue
            answered = exchange and not blind
            sent = None
            if s.exchange:
                s.waits += 1
                if not exchange:
                    sent = w.EVENT_TRANSFER_TX_COMPLETED
                elif blind or s.waits > 16:
                    sent = w.EVENT_TRANSFER_TX_FAILED
            if sent:
                if sent == w.EVENT_TRANSFER_TX_COMPLETED:
                    for msg, body in s.exchange:
                        master.say(msg, body)
                s.exchange, s.waits = None, 0
                s.event(sent)
            if exchange:
                master.event(w.EVENT_TRANSFER_TX_COMPLETED if answered else w.EVENT_TRANSFER_TX_FAILED)
        if not exchange:
            master.event(w.EVENT_TX)


class SimStick:
    timeout_ms = 20

    def __init__(self, air, name):
        self.air, self.name, self.kind, self.page = air, name, None, bytes(8)
        self.exchange, self.waits, self.half = None, 0, []
        self.lock, self.out, self.ready = threading.RLock(), bytearray(), threading.Event()
        self.ids = set()

    def say(self, msg, body):
        with self.lock:
            self.out += w.frame(msg, body)
            self.ready.set()

    def event(self, code):
        self.say(w.MESG_RESPONSE_EVENT_ID, bytes([0, w.MESG_EVENT_ID, code]))

    def read(self, ep, size, timeout=None):
        if not self.ready.wait((timeout or 0) / 1000):
            raise usb.core.USBTimeoutError("timeout", None, None)
        with self.lock:
            data, self.out = bytes(self.out[:size]), self.out[size:]
            if not self.out:
                self.ready.clear()
        return data

    def write(self, ep, data, timeout=None):
        msg, body = data[2], bytes(data[3:-1])
        with self.lock:
            if msg == w.MESG_SYSTEM_RESET_ID:
                self.kind, self.exchange, self.half = None, None, []
                return self.say(w.MESG_STARTUP_MESG_ID, b"\x00")
            if msg == w.MESG_ASSIGN_CHANNEL_ID:
                self.type = body[1]
            if msg == w.MESG_CHANNEL_ID_ID:
                self.ids.add(bytes(body))
            if msg == w.MESG_BROADCAST_DATA_ID:
                self.page = body[1:9]
                return None
            if msg in b.DATA:
                self.half.append((msg, body))
                if msg == w.MESG_BURST_DATA_ID and not body[0] & 0x80:
                    return None
                if self.exchange:
                    self.half = []
                    return self.say(w.MESG_RESPONSE_EVENT_ID, bytes([0, msg, 0x1F]))
                self.exchange, self.half = self.half, []
                return None
            self.say(w.MESG_RESPONSE_EVENT_ID, bytes([0, msg, 0]))
            if msg == w.MESG_OPEN_CHANNEL_ID:
                self.kind = self.type
        return None


class Link(unittest.TestCase):
    PERIOD = 1638          # 50 ms

    def go(self, part, seconds=4.0, **kw):
        air = Air(self.PERIOD / 32768, **kw)
        devs = {n: air.add(n) for n in ("garmin", "dut", "listener")}
        air.thread.start()
        try:
            rec = b.run_link({n: b.Stick(d, n) for n, d in devs.items()}, part, seconds,
                             random.Random(3), self.PERIOD)
        finally:
            air.stop.set()
        self.devs = devs
        return rec, b.count_link(rec)

    def test_mixed_new_against_old(self):
        rec, n = self.go("mixed")
        self.assertGreater(n["opener_waiting"], 4)
        self.assertGreater(n["sent_done"], 5)
        self.assertGreaterEqual(n["opener_waiting_done"], 0.8 * n["opener_waiting"])
        self.assertEqual(n["sent_none"], 0)
        self.assertEqual(rec["startups"], 0)
        json.dumps(rec)
        _, n = self.go("mixed", decision_14=False)
        self.assertGreater(n["opener_waiting"], 2)
        self.assertLessEqual(n["opener_waiting_done"], 0.4 * n["opener_waiting"])
        self.assertGreater(n["opener_both_lost"], 0)

    def test_a_master_that_opens_every_slot(self):
        _, n = self.go("every", 3.5)
        self.assertGreater(n["sent_failed"], 1)
        # The last one may get through once the master's program has ended.
        self.assertLessEqual(n["sent_done"], 1)
        self.assertEqual(n["sent_none"], 0)
        self.assertLess(n["longest_wait_slots"], 21)

    def test_bursts_both_ways(self):
        _, n = self.go("burst")
        self.assertGreater(n["burst_waiting"] + n["burst_free"], 5)
        self.assertGreater(n["sent_done"], 5)

    def test_the_dongle_as_master(self):
        rec, n = self.go("master", 2.0)
        self.assertIn("garmin", rec["heard"])
        self.assertGreater(n["opener_free_done"], 8)
        _, n = self.go("master_in", 2.0)
        self.assertGreater(n["sent_done"], 8)

    def test_it_only_opens_its_own_number_and_goes_off_the_air(self):
        self.go("track", 0.5)
        own = bytes([0, b.LINK_DEVICE & 255, b.LINK_DEVICE >> 8, b.LINK_TYPE, b.LINK_TRANS])
        for d in self.devs.values():
            self.assertEqual(d.ids, {own})
            self.assertIsNone(d.kind)

    def test_a_dead_stick_stops_the_part(self):
        with self.assertRaisesRegex(b.Stop, "has not sent"):
            self.go("track", 7.0, mute_at=10)


class Reading(unittest.TestCase):
    def test_ping(self):
        text = ("600 packets transmitted, 597 received, 0.5% packet loss, time 299500ms\n"
                "rtt min/avg/max/mdev = 9.1/18.3/44.0/5.0 ms\n")
        self.assertEqual(b.read_ping(text, 600), {"planned": 600, "sent": 600, "got": 597, "mean_ms": 18.3,
                                                  "max_ms": 44.0})
        self.assertEqual(b.read_ping("connect: no route", 5)["sent"], 0)

    def test_signal_strength(self):
        body = bytes([0, b.BROADCAST, 1, 0, 0xA5, 1, 2, 3, 4])
        self.assertEqual(b.rssi_of((w.MESG_BROADCAST_DATA_ID, body + bytes([0x40, 0x20, 0xC4, 0x80]))), -60)
        self.assertEqual(b.slot_of((w.MESG_BROADCAST_DATA_ID, body + bytes([0x40, 0x20, 0xC4, 0x80]))), 1)
        self.assertIsNone(b.rssi_of((w.MESG_BROADCAST_DATA_ID, body)))

    def test_children(self):
        text = "3401: fd00:db8:0:0:1:2:3:4\r\n3401: fd00:db8:1:0:1:2:3:4\r\n5c02: fd00:db8::9\r\nDone\r\n"
        got = b.read_children(text)
        self.assertEqual({k: len(x) for k, x in got.items()}, {"3401": 2, "5c02": 1})

    def test_console(self):
        lines = [(0, x) for x in ("*** Booting tb-new.63e985f2 v1.4.0 ***", "*** Using Zephyr OS v4 ***",
                                  "I: Device Role: DETACHED", "I: Device Role: CHILD",
                                  "liveness: 3 field(s) went STALE", "app: restarted after a fault; x")]
        self.assertEqual(b.read_console(lines), {"boots": 1, "fatal": 1, "stale": 1, "stale_after_reset": 0, "pinned": 0, "detached": 1,
                                                 "lines": 6})
        lines += [(1, "self channel 6 re-established after host reset"), (3, "went STALE"), (9, "went STALE")]
        got = b.read_console(lines)
        self.assertEqual((got["stale"], got["stale_after_reset"]), (3, 1))
        got = b.read_console([(4, "went STALE")], [(1, "self channel 6 re-established after host reset")])
        self.assertEqual((got["stale"], got["stale_after_reset"]), (1, 1))

    def test_images_are_checked(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            (d / "new.hex").write_bytes(b"x")
            (d / "IMAGES").write_text("2d711642b726b04401627ca9fbac32f5c8530fb1903cc4db02258717921a4881  new.hex  new.1\n")
            self.assertEqual(b.images_in(d)["new"]["says"], "new.1")
            (d / "new.hex").write_bytes(b"y")
            with self.assertRaises(b.Stop):
                b.images_in(d)


class FakeConsole:
    lost = None

    def __init__(self, *_):
        self.lines = []

    since = b.Console.since

    def wait(self, pattern, mark, seconds):
        for t, x in self.lines[mark:]:
            if m := pattern.search(x):
                return t, m
        return None


class Sitting(unittest.TestCase):
    """`all`, with everything outside this program made up: the order, the files, the end."""

    def go(self, crash_in=None, remote=None):
        out = Path(tempfile.mkdtemp())
        images = {n: {"path": out / f"{n}.hex", "sha256": n, "says": f"{n}.1"} for n in ("new", "burst", "oldburst")}
        rig = {**copy.deepcopy(b.RIG_EXAMPLE), "worn": "worn 1"}
        bench = b.Bench(rig, out / "run", images, say=lambda *_: None)
        bench.console = con = FakeConsole()
        order = []

        def powershell(args, **_):
            image = Path(args[args.index("-HexPath") + 1]).stem
            order.append(("flash", image, "-Erase" in args))
            con.lines += [(1.0, f"*** Booting tb-{image}.1 ***"), (2.0, "Device Role: CHILD")]
            return mock.Mock(returncode=0, stdout="", stderr="")

        def far(what, timeout=60, **words):
            order.append(("remote", what))
            if what == "discovery_on":
                con.lines += [(3.0, "pairing window open for 60 s"), (4.0, f"bound device {b.STRAP} (type")]
            return (remote or {}).get(what, {
                "state": (0, "leader"), "ble": (0, "hci0"), "children": (0, "3401: fd00:db8::1\n"),
                "read": (0, "worn 1"), "ping": (0, "2 packets transmitted, 2 received, 0% packet loss")}.get(
                what, (0, "")))

        def link(sticks, part, seconds, rng, *_):
            old = bench.state["image"].startswith("old")
            rec = made_up(part, decision_14=not old, seed=len(order))
            for key in ("console", "thread", "image", "health_before", "health_after"):
                del rec[key]
            con.lines.append((5.0, f"self channel 6 pinned to device {b.STRAP} (type"))
            if crash_in == part:
                con.lines.append((5.0, "ASSERTION FAIL"))
            order.append(("link", part, bench.state["image"]))
            return rec

        def job(what, **words):
            return what, words

        with mock.patch.object(b.subprocess, "run", powershell), mock.patch.object(b, "run_link", link), \
                mock.patch.object(bench, "remote", far), mock.patch.object(bench, "begin_remote", job), \
                mock.patch.object(bench, "end_remote", lambda j: (0, "report " * 40 if j[0] == "subscribe" else
                                  f"{j[1]['count']} packets transmitted, {j[1]['count']} received")), \
                mock.patch.object(bench, "sticks", dict), mock.patch.object(bench, "health", lambda: dict(HEALTH)), \
                mock.patch.object(bench, "start_sim"), mock.patch.object(b.time, "sleep"), \
                mock.patch.object(b, "Stick"), mock.patch.object(b, "open_device"), \
                mock.patch.object(b, "close_device"), mock.patch.object(b, "reset_stack", return_value=True):
            try:
                bench.all()
            finally:
                self.order, self.out = order, out / "run"
        return b.judge(b.load(self.out))

    def test_the_whole_order(self):
        v = self.go()
        self.assertEqual(b.code_of(v), 0, [x for x in v if x[1] != b.PASS])
        self.assertEqual([x[1:] for x in self.order if x[0] == "flash"],
                         [("new", True), ("burst", False), ("oldburst", False), ("burst", False), ("new", False)])
        self.assertEqual([x[1:] for x in self.order if x[0] == "link"],
                         [("track", "new"), ("mixed", "new"), ("every", "new"), ("master", "new"),
                          ("master_in", "new"), ("outage", "new"), ("burst", "burst"), ("burst", "oldburst"),
                          ("burst", "burst")])
        self.assertIn(("remote", "thread_start"), self.order)

    def test_judge_from_the_command_line(self):
        self.go()
        text = io.StringIO()
        with contextlib.redirect_stdout(text):
            code = b.main(["judge", "--out", str(self.out)])
        self.assertEqual(code, 0)
        self.assertIn("RESULT: PASS", text.getvalue())

    def test_a_crash_ends_it(self):
        with self.assertRaisesRegex(b.Stop, "crashed"):
            self.go(crash_in="mixed")
        self.assertEqual([x[1] for x in self.order if x[0] == "link"], ["track", "mixed"])
        self.assertEqual(b.code_of(b.judge(b.load(self.out))), 1)

    def test_a_crash_that_stops_a_part_is_a_failure(self):
        rec = {"part": "master", "image": "new", "stopped": "the master's stick has not sent for 5 s",
               "console": {"boots": 1, "fatal": 0, "stale": 0, "detached": 0, "lines": 9}}
        self.assertEqual(b.code_of(b.judge_part(rec)), 1)
        rec["console"]["boots"] = 0
        self.assertEqual(b.code_of(b.judge_part(rec)), 2)

    def test_a_border_router_left_stopped_is_said(self):
        with self.assertRaisesRegex(b.Stop, "by hand"):
            self.go(remote={"thread_start": (255, "")})

    def test_the_strap_is_off_the_air_after_an_error(self):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()):
            rig = Path(d) / "rig.json"
            rig.write_text(json.dumps(b.RIG_EXAMPLE).replace("BORDER_ROUTER_MACHINE", "x"))
            (Path(d) / "bench.lock").write_text("me")
            with mock.patch.object(b.Bench, "mixed", side_effect=b.Stop("x")), \
                    mock.patch.object(b.Bench, "end_sim") as end, mock.patch.object(b, "images_in"):
                self.assertEqual(b.main(["mixed", "--rig", str(rig), "--out", str(Path(d) / "out"), "--holder", "me",
                                         "--lock", str(Path(d) / "bench.lock")]), 3)
            end.assert_called_once()

    def bench(self, folder, answers):
        """A rig whose children are 3401 and 5c02; only `answers` answer a ping."""
        bench = b.Bench(copy.deepcopy(b.RIG_EXAMPLE), Path(folder), {}, say=lambda *_: None)
        bench.console = FakeConsole()
        bench.keep(image="new", sha256="x")
        bench.remote = lambda what, timeout=60, **words: (0, {
            "children": "3401: fd00::1\n3401: fd00::2\n5c02: fd00::3\n",
            "ping": f"2 packets transmitted, {2 * (words.get('address') in answers)} received"}.get(what, ""))
        return bench

    def test_an_erased_child_is_passed_over(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(self.bench(d, ["fd00::3"]).address(), "fd00::3")
            self.assertIsNone(self.bench(d, []).address())
            with self.assertRaisesRegex(b.Stop, "2 children answer"):
                self.bench(d, ["fd00::2", "fd00::3"]).address()

    def test_an_outage_that_never_began_ends(self):
        with tempfile.TemporaryDirectory() as d:
            bench = self.bench(d, ["fd00::2", "fd00::3"])
            with mock.patch.object(bench, "health", lambda: dict(HEALTH)):
                self.assertEqual(bench.reattach(), 2)

    def test_no_commissioning_no_run(self):
        with self.assertRaisesRegex(b.Stop, "not commissioned"):
            self.go(remote={"commission": (1, "")})
        self.assertFalse([x for x in self.order if x[0] == "link"])

    def test_the_border_router_must_lead(self):
        with self.assertRaisesRegex(b.Stop, "not the leader"):
            self.go(remote={"state": (0, "detached")})
        self.assertFalse([x for x in self.order if x[0] == "flash"])

    def test_the_boards_need_the_lock_and_a_real_rig_file(self):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()) as text:
            rig = Path(d) / "rig.json"
            rig.write_text(json.dumps(b.RIG_EXAMPLE))
            args = ["track", "--rig", str(rig), "--out", str(Path(d) / "out"), "--holder", "me"]
            self.assertEqual(b.main([*args, "--lock", str(Path(d) / "none")]), 3)
            (Path(d) / "bench.lock").write_text("me")
            self.assertEqual(b.main([*args, "--lock", str(Path(d) / "bench.lock")]), 3)
            self.assertIn("placeholders", text.getvalue())


if __name__ == "__main__":
    unittest.main()
