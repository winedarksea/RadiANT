#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The Thread dongle beside an attached border router: ADR 0021 decisions 14 and 15.

Runbook: docs/evidence/bench/2026-12-31-thread-dongle-runbook.md. It has the limits, the
order of the steps and what a person must do. Images: scripts/build_thread_bench.ps1.

THE LINK UNDER TEST. A stock Garmin stick is a master at 4 Hz that opens an acknowledged
exchange in about half of its slots (--part mixed). The dongle tracks it as a slave and
sends acknowledged messages of its own at random moments. A third stick only listens: it
shows what the room loses. Without decision 14 the dongle is deaf in the slot its own message
goes in, so an exchange opened there is lost together with that message. Every payload has
the number of its slot, so each slot is judged by itself, from both ends.

THE BORDER ROUTER'S MACHINE is reached with the commands in a small file (--rig) that is not
in git, because it names the machine. `--rig-example` prints one with placeholders.

    python tools/thread_dongle_bench.py --rig-example > build/tb/rig.json
    python tools/thread_dongle_bench.py check   --rig build/tb/rig.json --out build/tb/run
    python tools/thread_dongle_bench.py all     --rig ... --out ... --lock ... --holder ...
    python tools/thread_dongle_bench.py judge   --out build/tb/run

`judge` needs no hardware. Exit status: 0 PASS, 1 FAIL, 2 something was not measured,
3 the run was stopped.

Channels are opened with their full channel ID and never with a wildcard. The only number
this program ever sends to is its own (LINK_DEVICE).
"""
from __future__ import annotations

import argparse
import bisect
import hashlib
import json
import random
import re
import subprocess
import sys
import threading
import time
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ant_wire as w  # noqa: E402
from ant_ack_pair import burst_host_messages  # noqa: E402
from ant_probe import (  # noqa: E402
    EP_OUT,
    READ_TIMEOUT_MS,
    FrameReader,
    SerialDevice,
    close_device,
    open_device,
    reset_stack,
)

ROOT = Path(__file__).resolve().parents[1]
KEY = bytes.fromhex("b9a521fbbd72c345")
LINK_DEVICE, LINK_TYPE, LINK_TRANS = 41312, 0x51, 5     # a type no image here searches for
STRAP = 41211                                           # the simulated heart-rate strap
PERIOD_COUNTS = 8192
BROADCAST, OPENER, BURST = 0xBC, 0xAC, 0xB5             # payload byte 0 of the master's slots

# Every limit is explained in the runbook. Shares are of 1.
LIMITS = {
    "opener_done": 0.90,        # openers answered while the dongle's own message waits
    "opener_worse": 0.05,       # ... and at most this much worse than with none waiting
    "sent_done": 0.90,          # the dongle's own messages acknowledged
    "arrived": 0.98,            # of those, received by the master's stick
    "both_lost": 0.10,          # openers lost together with the dongle's message
    "terminal_slots": 17,       # slots until the host is told, plus one second
    "loss_track": 0.02,         # slots lost, more than the listener loses
    "loss_mixed": 0.03,
    "ping_lost": 0.02,
    "burst_worse": 0.15,        # the master's bursts: waiting against not waiting
    "old_opener": 0.30,         # the old burst image must do no better than this
    "refused": 0.05,            # its messages the stack did not take, of all tried
    "refused_burst": 0.35,      # bursts: it takes none while it receives one
    "attach_s": 60.0,
    "commission_s": 60.0,
    "back_s": 300.0,
}
# Below these a part is "not measured".
NEEDS = {"openers": 100, "sent": 120, "sent_every": 8, "slots": 1000, "sent_master": 90,
         "opened_master": 90, "sent_burst": 90, "bursts": 25, "pings": 500, "ping_share": 0.9}
ROOM = 0.05                     # the listener itself loses more: the part does not count
AFTER_RESET_S = 5.0             # a strap reported stale this soon after a host reset is counted apart
SECONDS = {"track": 300, "mixed": 300, "every": 60, "master": 60, "burst": 240, "outage": 120}
OUTAGE_S = 20

PASS, FAIL, NOT_MEASURED = "PASS", "FAIL", "NOT MEASURED"

FATAL = re.compile(r"\bASSERT(ION)?\b|FATAL ERROR|HARD FAULT|BUS FAULT|USAGE FAULT|Halting system|"
                   r"restarted after a fault|crashes in a row", re.I)
BOOT = re.compile(r"\*\*\* .*(tb-(\w+)\.(\w+)).*\*\*\*|\*\*\* Booting ")
ROLE = re.compile(r"Device Role: (\w+)")
BOUND = re.compile(rf"bound device {STRAP}\b|re-pinning device {STRAP}\b|pinned to device {STRAP}\b")
STALE = re.compile(r"went STALE", re.I)
RESET = re.compile(r"re-established after host reset")


class Stop(Exception):
    """The run cannot go on. Nothing after it is measured."""


# ---- counting: one part's record to numbers ------------------------------------------------

def pct(n, d):
    return f"{100 * n / d:.1f} % ({n} of {d})" if d else "none"


def share(n, d):
    return n / d if d else None


def count_link(rec):
    """Numbers from the raw lists of a part.

    slots      [seq, kind, outcome, t]: the master's; outcome done/failed for an exchange
    heard      {"dut": [[seq, t]..], "listener": [...]}: by the receivers
    transfers  [t_written, t_ended, outcome]: the slave's own; outcome done/failed/none
    frames     when the listener heard any frame of the master's

    A dongle that is the master books the slot after an exchange before its host can write,
    and sends the last payload again (Rev 5.1 p. 109). That slot's number is never on the air,
    so in `master` the listener's losses are slots without any frame.
    """
    p = rec["period_s"]
    at = {}
    for who in ("dut", "listener"):         # the listener's time wins: it has no transmitter
        for seq, t in rec["heard"].get(who, []):
            at[seq] = t
    heard = {who: {s for s, _ in rows} for who, rows in rec["heard"].items()}
    out = Counter()
    out["slots"] = len(rec["slots"])
    for who, seqs in heard.items():
        out[f"lost_{who}"] = sum(s[0] not in seqs for s in rec["slots"])
    if rec["part"] == "master":
        times = sorted(rec["frames"])
        near = [bisect.bisect_left(times, s[3] - p / 2) for s in rec["slots"]]
        out["lost_listener"] = sum(i == len(times) or times[i] > s[3] + p / 2 for i, s in zip(near, rec["slots"]))
    waited = []
    for seq, kind, outcome, ended in rec["slots"]:
        if kind == BROADCAST:
            continue
        t = at.get(seq, ended)
        name = "burst" if kind == BURST else "opener"
        state = "free"
        for a, b, result in rec["transfers"]:
            b = b if b is not None else float("inf")
            # Written less than a sixth of a period before the slot, it may not have
            # reached the radio in time: such a slot is on neither side.
            if a <= t < a + p / 6:
                state = "unclear"
            elif a + p / 6 <= t <= b + p / 5:
                state = "waiting"
                if outcome == "failed" and result == "failed" and abs(t - b) <= p / 5:
                    out[f"{name}_both_lost"] += 1
        out[f"{name}_{state}"] += 1
        out[f"{name}_{state}_done"] += outcome == "done"
    for a, b, result in rec["transfers"]:
        out["sent"] += 1
        out[f"sent_{result}"] += 1
        # A single message waits for three of the master's slots, a burst for 16. When the
        # master opened an exchange in each, it could not go, and that is the design. One that
        # failed sooner went out into the exchange, which is the fault.
        full = 15 if rec["part"] == "burst" else 2.9
        out["sent_no_chance"] += result == "failed" and b - a >= full * p and not any(
            s[1] == BROADCAST and a + p / 6 <= at.get(s[0], s[3]) <= b + p / 20 for s in rec["slots"])
        if b is not None:
            waited.append((b - a) / p)
    out["longest_wait_slots"] = round(max(waited), 1) if waited else None
    return out


# ---- judging ------------------------------------------------------------------------------

class Verdicts(list):
    def add(self, name, verdict, text):
        self.append((name, verdict, text))

    def limit(self, name, value, limit, text, *, least=False, room=True, enough=True):
        """`room`: False when the listener lost too much. A radio limit then says nothing."""
        if value is None or not enough or not room:
            why = "" if value is None or enough else ": too few"
            why = why if room else ": the room lost too much"
            return self.add(name, NOT_MEASURED, text + why)
        good = value >= limit if least else value <= limit
        self.add(name, PASS if good else FAIL, f"{text}; limit {'>=' if least else '<='} {limit}")


def judge_health(rec, v, name):
    """What no bad room excuses: a crash, a restart, a queue that ran over."""
    con = rec["console"]
    text = f"{con['boots']} restarts, {con['fatal']} fault lines, {rec['startups']} STARTUPs"
    v.add(f"{name}: no crash", PASS if not (con["boots"] or con["fatal"] or rec["startups"]) else FAIL, text)
    a, b = rec.get("health_before"), rec.get("health_after")
    if not a or not b:
        return v.add(f"{name}: queues", NOT_MEASURED, "no health counters")
    # A burst's third packet waits 1 s for a buffer and is then refused to the host. In
    # `burst` that is counted with the other refusals.
    keys = ("event_overflows", "tx_drops") + (("burst_stalls",) if rec["part"] != "burst" else ())
    grew = {k: b[k] - a[k] for k in keys if b[k] != a[k]}
    v.add(f"{name}: queues", FAIL if grew else PASS,
          f"grew: {grew or 'none'}; slots the arbiter denied: {b['sched_denied'] - a['sched_denied']}")


def judge_thread(rec, v, name):
    th = rec.get("thread") or {}
    ok = th.get("before") == "child" and th.get("after") == "child"
    detached = rec["console"]["detached"]
    if detached:
        return v.add(f"{name}: attached", FAIL, f"the dongle left the network {detached} times")
    v.add(f"{name}: attached", PASS if ok else NOT_MEASURED,
          f"border router's child before: {th.get('before')}, after: {th.get('after')}")


def judge_part(rec):
    v = Verdicts()
    part, image = rec["part"], rec["image"]
    name = f"{part} ({image})"
    if rec.get("stopped"):
        con = rec.get("console") or {}
        # A crash can be what stopped it, and is then a FAIL and not a missing figure.
        crash = not image.startswith("old") and (con.get("boots") or con.get("fatal"))
        v.add(name, FAIL if crash else NOT_MEASURED,
              f"stopped: {rec['stopped']}" + (f"; {con['boots']} restarts, {con['fatal']} fault lines" if crash else ""))
        return v
    n = Counter() if part in ("commission", "attach", "back") else count_link(rec)
    if part == "commission":
        s, con = rec["seconds"], rec["console"]
        v.add("commission: no crash", FAIL if con["boots"] or con["fatal"] else PASS,
              f"{con['boots']} restarts, {con['fatal']} fault lines")
        v.add("commissioned", PASS if rec["ok"] and s <= LIMITS["commission_s"] else FAIL,
              f"{'done' if rec['ok'] else 'refused'} in {s:.0f} s at attempt {rec['attempts']}; limit {LIMITS['commission_s']:.0f} s")
        v.add("the switch reaches the dongle", PASS if rec["window"] else FAIL,
              "Discovery on, sent over Thread, opened the pairing window"
              if rec["window"] else "no pairing window in the log")
        v.add("strap bound", PASS if rec["bound"] else FAIL, f"#{STRAP}: {'yes' if rec['bound'] else 'no'}")
        v.add("its value reaches the controller", PASS if rec["worn"] else FAIL,
              "the read shows the strap worn" if rec["worn"] else "the read does not show it")
        return v
    if part == "attach":
        s = rec["seconds"]
        v.limit(f"attached after a restart ({image})", s if s is not None else float("inf"),
                LIMITS["attach_s"], f"{s} s from the boot line")
        v.add(f"controller reads it after a restart ({image})", PASS if rec["read"] else FAIL, str(rec["read"]))
        return v
    if part == "back":
        s = rec["seconds"]
        v.limit("answers again after the border router was away", s if s is not None else float("inf"),
                LIMITS["back_s"], f"{s} s after its Thread came back")
        v.add("controller reads it after that", PASS if rec["read"] else FAIL, str(rec["read"]))
        return v

    room_lost = share(n["lost_listener"], n["slots"]) if "listener" in rec["heard"] else None
    room = room_lost is not None and room_lost <= ROOM
    more = room_lost is not None and (n["lost_dut"] - n["lost_listener"]) / max(n["slots"], 1)
    at_ends = {k: (rec.get("thread") or {}).get(k) or "not attached" for k in ("before", "after")}
    dbm = {who: sorted(x for _, x in rows)[len(rows) // 2] for who, rows in rec.get("rssi", {}).items() if rows}
    v.add(f"{name}: the room", PASS if room else NOT_MEASURED,
          f"the listener lost {pct(n['lost_listener'], n['slots'])}; median dBm: {dbm or 'not recorded'}"
          + ("" if image == "new" else f"; Thread before and after: {at_ends['before']}, {at_ends['after']}"))

    if image.startswith("old"):
        # Only one question: does this test show the fault that decision 14 repairs?
        got = share(n["opener_waiting_done"], n["opener_waiting"])
        text = f"openers answered while a message waits: {pct(n['opener_waiting_done'], n['opener_waiting'])}"
        shown = got is not None and room and n["opener_waiting"] >= NEEDS["openers"] // 2 \
            and got <= LIMITS["old_opener"]
        v.add(f"{name}: the fault shows", PASS if shown else NOT_MEASURED,
              text + ("" if shown else ": so this test cannot tell the images apart"))
        return v

    judge_health(rec, v, name)
    if image == "new" and part != "outage":
        judge_thread(rec, v, name)
    if part == "track":
        v.limit(f"{name}: slots lost", more, LIMITS["loss_track"],
                f"dongle {pct(n['lost_dut'], n['slots'])}, {100 * more:+.2f} points on the listener",
                room=room, enough=n["slots"] >= NEEDS["slots"])
        after = rec["console"]["stale_after_reset"]
        v.add(f"{name}: the strap stays heard", FAIL if rec["console"]["stale"] > after else PASS,
              f"{rec['console']['stale'] - after} times stale, and {after} within {AFTER_RESET_S:.0f} s "
              "of this tool's reset")
        v.add(f"{name}: the strap is tracked", PASS if rec["console"]["pinned"] else FAIL,
              f"pinned {rec['console']['pinned']} times after this part's reset")
        sub = rec.get("subscription") or {}
        v.add(f"{name}: subscription", PASS if sub.get("ok") and sub.get("reports") else FAIL if sub else NOT_MEASURED,
              f"ended well: {sub.get('ok')}, {sub.get('reports')} reports")
        return v
    if part == "master":
        done, all_ = n["opener_free_done"] + n["opener_waiting_done"] + n["opener_unclear_done"], \
            n["opener_free"] + n["opener_waiting"] + n["opener_unclear"]
        v.limit(f"{name}: its own messages", share(done, all_), LIMITS["opener_done"], pct(done, all_),
                least=True, room=room, enough=all_ >= NEEDS["opened_master"])
        v.limit(f"{name}: messages to it", share(n["sent_done"], n["sent"]), LIMITS["sent_done"],
                pct(n["sent_done"], n["sent"]), least=True, room=room, enough=n["sent"] >= NEEDS["sent_master"])
        return v

    # mixed, every, burst, outage: the dongle is the slave and sends
    limit = LIMITS["terminal_slots"] + 1.0 / rec["period_s"]
    # The last message of a part may be cut off by its end; the recorder waits for it.
    v.add(f"{name}: the host is always told", FAIL if n["sent_none"] or (n["longest_wait_slots"] or 0) > limit
          else PASS, f"{n['sent_none']} without an end, longest wait {n['longest_wait_slots']} slots; "
          f"limit {limit:.0f}")
    if part == "outage":
        return v
    waiting, free = n["opener_waiting"], n["opener_free"]
    a, b = share(n["opener_waiting_done"], waiting), share(n["opener_free_done"], free)
    enough = waiting >= NEEDS["openers"] // (2 if part == "burst" else 1)
    v.limit(f"{name}: openers answered while its message waits", a, LIMITS["opener_done"],
            pct(n["opener_waiting_done"], waiting), least=True, room=room, enough=enough)
    if part == "every":
        v.add(f"{name}: messages tried", PASS if n["sent"] >= NEEDS["sent_every"] else NOT_MEASURED,
              f"{n['sent']}: {n['sent_done']} got through, {n['sent_failed']} given up")
        return v
    v.limit(f"{name}: against openers with none waiting", None if a is None or b is None else b - a,
            LIMITS["opener_worse"], f"without: {pct(n['opener_free_done'], free)}", room=room, enough=enough)
    v.limit(f"{name}: both lost in one slot", share(n["opener_both_lost"], waiting), LIMITS["both_lost"],
            pct(n["opener_both_lost"], waiting), room=room, enough=enough)
    if part == "mixed":             # its "acknowledged" against what the master's stick received
        v.limit(f"{name}: received by the master", share(rec["from_slave"], n["sent_done"]), LIMITS["arrived"],
                f"{rec['from_slave']} received, {n['sent_done']} acknowledged", least=True)
    need = NEEDS["sent_burst" if part == "burst" else "sent"]
    refused = rec["refused"]["slave"]
    v.limit(f"{name}: taken by the stack", share(refused, refused + n["sent"]),
            LIMITS["refused_burst" if part == "burst" else "refused"],
            f"refused {pct(refused, refused + n['sent'])}")
    could = n["sent"] - n["sent_no_chance"]
    v.limit(f"{name}: its own {'bursts' if part == 'burst' else 'messages'}", share(n["sent_done"], could),
            LIMITS["sent_done"], f"{pct(n['sent_done'], could)}; {n['sent_no_chance']} more met only slots "
            "in which the master opened", least=True, room=room, enough=could >= need)
    if part == "burst":
        a, b = share(n["burst_waiting_done"], n["burst_waiting"]), share(n["burst_free_done"], n["burst_free"])
        v.limit(f"{name}: the master's bursts, waiting against not", None if a is None or b is None else b - a,
                LIMITS["burst_worse"],
                f"{pct(n['burst_waiting_done'], n['burst_waiting'])} against "
                f"{pct(n['burst_free_done'], n['burst_free'])}", room=room,
                enough=min(n["burst_waiting"], n["burst_free"]) >= NEEDS["bursts"])
        return v
    v.limit(f"{name}: slots lost", more, LIMITS["loss_mixed"],
            f"dongle {pct(n['lost_dut'], n['slots'])}, {100 * more:+.2f} points on the listener", room=room)
    return v


# What a whole run holds. "optional" does not decide the release.
WANTED = [("commission", "new", 1), ("track", "new", 1), ("mixed", "new", 1), ("every", "new", 1),
          ("master", "new", 1), ("outage", "new", 1), ("back", "new", 1), ("burst", "burst", 2),
          ("burst", "oldburst", 1), ("attach", "new", 1)]


def judge(records):
    """A failed part stays failed, whatever a repeat says. A part that was not measured may
    be repeated, and then only the repeat counts."""
    v = Verdicts()
    for part, image, times in WANTED:
        runs = [judge_part(r) for r in records if (r["part"], r["image"]) == (part, image)]
        failed = [r for r in runs if any(x[1] == FAIL for x in r)]
        good = [r for r in runs if all(x[1] == PASS for x in r)]
        for r in failed or good or runs[-1:]:
            v += r
        if not failed and len(good) < times:
            v.add(f"{part} ({image}): runs", NOT_MEASURED, f"{len(good)} good of {times}")
    sent = got = planned = 0
    for r in records:
        ping = (r.get("thread") or {}).get("ping") if r["image"] == "new" and r["part"] != "outage" else None
        if ping:
            sent, got, planned = sent + ping["sent"], got + ping["got"], planned + ping["planned"]
    v.limit("pings to the dongle lost", share(sent - got, sent), LIMITS["ping_lost"], pct(sent - got, sent),
            enough=sent >= max(NEEDS["pings"], NEEDS["ping_share"] * planned))
    return v


def code_of(verdicts):
    kinds = {x[1] for x in verdicts}
    return 1 if FAIL in kinds else 2 if NOT_MEASURED in kinds or not kinds else 0


def show(verdicts, say=print):
    for name, verdict, text in verdicts:
        say(f"{verdict:12s} {name}: {text}")
    say({0: "RESULT: PASS", 1: "RESULT: FAIL", 2: "RESULT: NOT MEASURED"}[code_of(verdicts)])


def load(out):
    return [json.loads(p.read_text()) for p in sorted(Path(out).glob("[0-9][0-9]_*.json"))]


# ---- the ANT side --------------------------------------------------------------------------

class Stick:
    """One ANT device. Only one thread may use it: the reader is also the writer. The Garmin
    stick hangs when writes come while its replies sit unread."""

    def __init__(self, dev, name):
        self.dev, self.name = dev, name
        self.reader = FrameReader(dev, 50 if isinstance(dev, SerialDevice) else
                                  getattr(dev, "timeout_ms", READ_TIMEOUT_MS))
        self.startups = 0
        self.opened = False

    def write(self, msg, body):
        self.dev.write(EP_OUT, w.frame(msg, body))

    def next(self, wait):
        got = self.reader.next_frame(time.monotonic() + wait)
        if got and got[0] == w.MESG_STARTUP_MESG_ID:
            self.startups += 1
        return got

    def command(self, msg, body):
        self.write(msg, body)
        end = time.monotonic() + 3
        while time.monotonic() < end:
            got = self.next(0.25)
            if got and got[0] == w.MESG_RESPONSE_EVENT_ID and len(got[1]) >= 3 and got[1][1] == msg:
                if got[1][2]:
                    raise Stop(f"{self.name}: message 0x{msg:02X} refused with code {got[1][2]}")
                return
        raise Stop(f"{self.name}: message 0x{msg:02X} not answered")

    def open(self, kind, period=PERIOD_COUNTS, power=None):
        """kind: 0x10 master, 0x00 slave, 0x40 a slave that never sends."""
        if not reset_stack(self.dev, self.reader):
            raise Stop(f"{self.name}: no startup message after a reset")
        self.command(w.MESG_NETWORK_KEY_ID, bytes([0]) + KEY)
        self.command(w.MESG_ASSIGN_CHANNEL_ID, bytes([0, kind, 0]))
        self.command(w.MESG_CHANNEL_ID_ID, bytes([0, LINK_DEVICE & 255, LINK_DEVICE >> 8, LINK_TYPE, LINK_TRANS]))
        self.command(w.MESG_CHANNEL_RADIO_FREQ_ID, bytes([0, 57]))
        self.command(w.MESG_CHANNEL_MESG_PERIOD_ID, bytes([0, period & 255, period >> 8]))
        self.command(w.MESG_CHANNEL_SEARCH_TIMEOUT_ID, bytes([0, 255]))
        if kind & 0x10 == 0 and self.name != "garmin":      # each frame with its signal strength
            self.command(w.MESG_ANTLIB_CONFIG_ID, bytes([0, w.LIB_CONFIG_MESG_OUT_INC_RSSI]))
        if power is not None:
            self.command(w.MESG_CHANNEL_RADIO_TX_POWER_ID, bytes([0, power]))
        self.opened = True                  # also if the answer is lost
        self.command(w.MESG_OPEN_CHANNEL_ID, bytes([0]))

    def quiet(self):
        """Off the air. A master whose program just ends goes on sending."""
        if self.opened:
            self.opened = not reset_stack(self.dev, self.reader)


def event(got):
    """The channel event of a message, or None."""
    return got[1][2] if got and got[0] == w.MESG_RESPONSE_EVENT_ID and len(got[1]) >= 3 \
        and got[1][1] == w.MESG_EVENT_ID else None


DATA = (w.MESG_BROADCAST_DATA_ID, w.MESG_ACKNOWLEDGED_DATA_ID, w.MESG_BURST_DATA_ID)


def rssi_of(got):
    """dBm behind a payload, or None. The Garmin stick has another format and is not asked."""
    b = got[1]
    return b[11] - 256 if len(b) >= 12 and b[9] & w.LIB_CONFIG_MESG_OUT_INC_RSSI and b[10] == 0x20 else None


def slot_of(got):
    """The slot number in a payload of our master, or None."""
    if got and got[0] in DATA and len(got[1]) >= 9 and got[1][1] in (BROADCAST, OPENER, BURST) \
            and got[1][4] == 0xA5:
        return got[1][2] | got[1][3] << 8
    return None


class Role(threading.Thread):
    """One end of the link. An error ends the part, never silently."""

    def __init__(self, stick, end):
        super().__init__(daemon=True)
        self.stick, self.end, self.error = stick, end, None

    def run(self):
        try:
            self.work()
        except (Exception, SystemExit) as exc:
            self.error = f"{self.stick.name}: {type(exc).__name__}: {exc}"


class Master(Role):
    """Gives the stick the content of one slot at a time and logs what became of it."""

    def __init__(self, stick, end, rng, openers, bursts, period_s, now):
        super().__init__(stick, end)
        self.rng, self.openers, self.bursts, self.p, self.now = rng, openers, bursts, period_s, now
        self.slots, self.refused, self.from_slave = [], 0, 0

    def give(self, seq):
        kind = BROADCAST
        if self.rng.random() < self.openers:
            kind = BURST if self.rng.random() < self.bursts else OPENER
        body = bytes([kind, seq & 255, seq >> 8, 0xA5, 1, 2, 3, 4])
        if kind == BURST:
            self.stick.write(w.MESG_BURST_DATA_ID, bytes([0]) + body)
            self.stick.write(w.MESG_BURST_DATA_ID, bytes([1 << 5 | 0x80]) + body)
        else:
            self.stick.write(w.MESG_BROADCAST_DATA_ID if kind == BROADCAST else w.MESG_ACKNOWLEDGED_DATA_ID,
                             bytes([0]) + body)
        return kind

    def work(self):
        seq, kind, late, last = 1, None, 0, self.now()
        while self.now() < self.end:
            got = self.stick.next(0.25)
            code, t = event(got), self.now()
            if got and got[0] in DATA:
                self.from_slave += 1
            if t - last > 5:
                raise Stop("the master's stick has not sent for 5 s")
            if code == w.EVENT_TX and kind is None:         # the channel's first slot
                kind, last = self.give(seq), t
                continue
            outcome = None
            if kind == BROADCAST and code == w.EVENT_TX:
                # Some sticks report a slot twice after an exchange: not a new slot.
                if t - last > 0.4 * self.p:
                    outcome = "sent"
            elif kind is not None and kind != BROADCAST:
                if code in (w.EVENT_TRANSFER_TX_COMPLETED, w.EVENT_TRANSFER_TX_FAILED):
                    outcome = "done" if code == w.EVENT_TRANSFER_TX_COMPLETED else "failed"
                elif code == w.EVENT_TX and t - last > 0.4 * self.p:
                    late += 1
                    if late >= 3:                           # refused, or never begun
                        self.refused += 1
                        kind, late, last = self.give(seq), 0, t
            if outcome:
                self.slots.append([seq, kind, outcome, t])
                seq, late, last = (seq + 1) & 0xFFFF, 0, t
                kind = self.give(seq)


class Listener(Role):
    def __init__(self, stick, end, now):
        super().__init__(stick, end)
        self.now, self.heard, self.frames, self.rssi = now, [], [], []

    def work(self):
        while self.now() < self.end:
            self.note(self.stick.next(0.25))

    def note(self, got):
        seq = slot_of(got)
        if seq is not None:
            self.frames.append(self.now())
            if (dbm := rssi_of(got)) is not None:
                self.rssi.append([self.frames[-1], dbm])
        if seq is not None and (not self.heard or self.heard[-1][0] != seq):
            self.heard.append([seq, self.now()])


class Slave(Listener):
    """Hears the master and, with `send`, has one message of its own at a time."""

    def __init__(self, stick, end, now, rng, send, gap, period_s):
        super().__init__(stick, end, now)
        self.rng, self.send, self.gap, self.p = rng, send, gap, period_s
        self.transfers, self.refused = [], 0

    def work(self):
        number, open_, due = 0, None, self.now() + 1.0
        # The last message gets its end, however the part ends.
        while (t := self.now()) < self.end or (open_ and t < self.end + 25 * self.p):
            if self.send and not open_ and self.heard and due <= t < self.end:
                number += 1
                if self.send == "burst":
                    for msg, body in burst_host_messages(number, 3, 8):
                        self.stick.write(msg, body)
                else:
                    self.stick.write(w.MESG_ACKNOWLEDGED_DATA_ID, bytes([0, 0xDD, number & 255, 0, 0, 1, 2, 3, 4]))
                open_ = [self.now(), None, "none"]
            got = self.stick.next(0.02 if self.send else 0.25)
            self.note(got)
            code = event(got)
            if open_ and code in (w.EVENT_TRANSFER_TX_COMPLETED, w.EVENT_TRANSFER_TX_FAILED):
                open_[1:] = [self.now(), "done" if code == w.EVENT_TRANSFER_TX_COMPLETED else "failed"]
            elif open_ and got and got[0] == w.MESG_RESPONSE_EVENT_ID and got[1][1] in DATA and got[1][2]:
                self.refused += 1               # the stack said no: nothing was sent
                open_, due = None, self.now() + self.p
            elif open_ and self.now() - open_[0] > 25 * self.p:
                open_[1] = None                 # the host was never told
            else:
                continue
            if open_:
                self.transfers.append(open_)
                open_ = None
                due = self.now() + self.rng.uniform(*self.gap)
        if open_:
            self.transfers.append(open_)


PARTS = {   # who is master, share of slots that open, of those bursts, what the slave sends, its pause in periods
    "track": ("garmin", 0.0, 0.0, None, (0, 0)),
    "mixed": ("garmin", 0.5, 0.0, "acked", (1.2, 4.8)),
    "every": ("garmin", 1.0, 0.0, "acked", (0.5, 1.5)),
    "burst": ("garmin", 0.5, 0.4, "burst", (1.2, 4.8)),
    "outage": ("garmin", 0.5, 0.0, "acked", (1.2, 4.8)),
    "master": ("dut", 0.6, 0.0, None, (0, 0)),
    "master_in": ("dut", 0.0, 0.0, "acked", (0.2, 1.8)),
}


def run_link(sticks, part, seconds, rng, period=PERIOD_COUNTS, now=time.perf_counter):
    """Run the link once; the raw record of it. sticks: garmin, dut, listener."""
    who, openers, bursts, send, gap = PARTS[part]
    master, slave = sticks[who], sticks["dut" if who == "garmin" else "garmin"]
    p = period / 32768
    try:
        # 0x60 level 3 is 0 dBm; on the Garmin level 4 is its weakest.
        slave.open(0x00, period, 3 if slave is sticks["garmin"] else None)
        sticks["listener"].open(0x40, period)
        master.open(0x10, period, 3 if master is sticks["garmin"] else None)
        started = {s: s.startups for s in sticks.values()}
        end = now() + seconds
        m = Master(master, end, rng, openers, bursts, p, now)
        # Its own numbers, so that the two ends do not share one sequence of a seed.
        s = Slave(slave, end, now, random.Random(rng.random()), send, (gap[0] * p, gap[1] * p), p)
        ear = Listener(sticks["listener"], end, now)
        roles = [m, s, ear]
        for r in roles:
            r.start()
        for r in roles:
            r.join(seconds + 30 * p + 10)
            if r.is_alive():
                raise Stop(f"{r.stick.name} does not answer any more")
        if errors := [r.error for r in roles if r.error]:
            raise Stop("; ".join(errors))
    finally:
        for stick in sticks.values():
            try:
                stick.quiet()
            except Exception:           # the next part's reset finds out
                pass
    heard = {"listener": ear.heard, ("dut" if slave is sticks["dut"] else "garmin"): s.heard}
    # Slots before a receiver found the master, and the last ones, are nobody's loss.
    first = max((h[0][1] for h in heard.values() if h), default=0)
    slots = [x for x in m.slots if x[3] > first + p]
    return {"part": part, "period_s": p, "seconds": seconds, "slots": slots, "heard": heard,
            "rssi": {"listener": ear.rssi, "slave": s.rssi}, "frames": ear.frames, "transfers": s.transfers, "refused": {"master": m.refused, "slave": s.refused},
            "from_slave": m.from_slave,
            "startups": sticks["dut"].startups - started[sticks["dut"]]}


# ---- the rig -------------------------------------------------------------------------------

RIG_EXAMPLE = {
    "dut_port": "COM10", "console_port": "COM11", "jlink": "1057737173",
    "garmin": "006", "sim": "EE6986854FD72803", "listener": "755972D7183A6183",
    "node": "0x5F",
    "ssh": ["ssh", "-o", "BatchMode=yes", "USER@BORDER_ROUTER_MACHINE"],
    "commands": {
        "state": "OT_CTL state",
        "children": "OT_CTL childip",
        "thread_stop": "OT_CTL thread stop",
        "thread_start": "OT_CTL thread start",
        "ble": "btmgmt info",
        "commission": "CONTROLLER commission {node}",
        "discovery_on": "CONTROLLER discovery-on {node}",
        "read": "CONTROLLER read {node}",
        "subscribe": "CONTROLLER subscribe {node} --seconds {seconds}",
        "ping": "ping -6 -n -i 0.5 -s 64 -c {count} {address}",
    },
    # What the controller's own output must show. Check them against a real answer in `check`
    # and in the commissioning, before anything is counted.
    "worn": "(?is)worn.*?occupancy\\D{0,40}1",
    "report": "(?i)report",
}


class Console(threading.Thread):
    """The dongle's log, with this PC's time on each line."""

    def __init__(self, port, path):
        super().__init__(daemon=True)
        import serial
        self.port = serial.Serial(port, 115200, timeout=0.2)
        self.port.dtr = True            # without it the J-Link's port stays silent
        self.path, self.lines, self.lost = path, [], None
        self.start()

    def run(self):
        rest = b""
        with open(self.path, "a", encoding="utf-8") as f:
            while self.lost is None:
                try:
                    rest += self.port.read(512)
                except Exception as exc:
                    self.lost = str(exc)
                    f.write(f"[port lost: {exc}]\n")
                    return
                *lines, rest = rest.split(b"\n")
                for line in lines:
                    text = re.sub(r"\x1b\[[0-9;]*m", "", line.decode("utf-8", "replace")).strip()
                    self.lines.append((time.perf_counter(), text))
                    f.write(f"{time.strftime('%H:%M:%S')} {text}\n")
                f.flush()

    def since(self, mark):
        if self.lost is not None:
            raise Stop(f"the console is gone: {self.lost}")
        return self.lines[mark:]

    def wait(self, pattern, mark, seconds):
        """The first line from `mark` on that matches, as (time, match), or None."""
        end = time.perf_counter() + seconds
        while True:
            for t, text in self.since(mark):
                if m := pattern.search(text):
                    return t, m
            if time.perf_counter() > end:
                return None
            time.sleep(0.1)


def read_console(lines, earlier=()):
    """Counts in a part's lines. `earlier`: those just before it, where its resets may be."""
    texts = [t for _, t in lines]
    roles = [m[1].upper() for t in texts if (m := ROLE.search(t))]
    resets = [t for t, x in [*earlier, *lines] if RESET.search(x)]
    return {"boots": sum(bool(BOOT.search(t)) for t in texts), "fatal": sum(bool(FATAL.search(t)) for t in texts),
            "stale": sum(bool(STALE.search(t)) for t in texts),
            "stale_after_reset": sum(any(0 <= t - r <= AFTER_RESET_S for r in resets) for t, x in lines if STALE.search(x)),
            "pinned": sum(bool(BOUND.search(t)) for t in texts), "detached": roles.count("DETACHED"),
            "lines": len(texts)}


def read_ping(text, planned):
    m = re.search(r"(\d+) packets transmitted, (\d+) (?:packets )?received", text)
    r = re.search(r"= [\d.]+/([\d.]+)/([\d.]+)", text)
    return {"planned": planned, "sent": int(m[1]) if m else 0, "got": int(m[2]) if m else 0,
            "mean_ms": float(r[1]) if r else None, "max_ms": float(r[2]) if r else None}


def read_children(text):
    """{rloc16: [addresses]} from OpenThread's `childip`."""
    out = {}
    for m in re.finditer(r"(?m)^\s*([0-9a-fA-F]{4}):\s+([0-9a-fA-F:]+)\s*$", text):
        out.setdefault(m[1].lower(), []).append(m[2])
    return out


def images_in(folder):
    out = {}
    for line in (folder / "IMAGES").read_text().splitlines():
        digest, name, says = line.split()
        if hashlib.sha256((folder / name).read_bytes()).hexdigest() != digest:
            raise Stop(f"{name} is not the file in IMAGES")
        out[Path(name).stem] = {"path": folder / name, "sha256": digest, "says": says}
    return out


def open_stick(where):
    """A USB stick by its serial number, or one on a serial port (COM..)."""
    return open_device(False, port=where) if where.upper().startswith("COM") else open_device(False, serial=where)


class Bench:
    def __init__(self, rig, out, images, say=print):
        self.rig, self.out, self.images, self._say = rig, Path(out), images, say
        self.out.mkdir(parents=True, exist_ok=True)
        self.state_file = self.out / "state.json"
        self.state = json.loads(self.state_file.read_text()) if self.state_file.exists() else {}
        self.console = self.sim = None
        self.rng = random.Random()

    def say(self, text):
        self._say(time.strftime("%H:%M:%S ") + text)

    def keep(self, **what):
        self.state.update(what)
        self.state_file.write_text(json.dumps(self.state, indent=1))

    def put(self, rec):
        rec = {"image": self.state.get("image"), "sha256": self.state.get("sha256"),
               "at": time.strftime("%Y-%m-%d %H:%M:%S"), **rec}
        n = len(list(self.out.glob("[0-9][0-9]_*.json"))) + 1
        path = self.out / f"{n:02d}_{rec['part']}_{rec['image']}.json"
        with open(path, "x") as f:                  # a result is never written over
            json.dump(rec, f)
        self.say(f"-- {path.name}")
        verdicts = judge_part(rec)
        for name, verdict, text in verdicts:
            self.say(f"   {verdict:12s} {name}: {text}")
        return code_of(verdicts)

    # the border router's machine

    def remote(self, what, timeout=60, **words):
        args = [*self.rig["ssh"], self.rig["commands"][what].format(node=self.rig["node"], **words)]
        try:
            got = subprocess.run(args, capture_output=True, text=True, timeout=timeout, encoding="utf-8",
                                 errors="replace", stdin=subprocess.DEVNULL)
            code, text = got.returncode, got.stdout + got.stderr
        except subprocess.TimeoutExpired as exc:
            code, text = -1, f"no end in {timeout} s: {exc.stdout!r}"
        with open(self.out / "remote.log", "a", encoding="utf-8") as f:
            f.write(f"=== {time.strftime('%H:%M:%S')} {what} -> {code}\n{text}\n")
        return code, text

    def begin_remote(self, what, **words):
        args = [*self.rig["ssh"], self.rig["commands"][what].format(node=self.rig["node"], **words)]
        path = self.out / f"{what}_{time.strftime('%H%M%S')}.log"
        f = open(path, "w+", encoding="utf-8", errors="replace")
        return subprocess.Popen(args, stdout=f, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL), f

    def end_remote(self, job):
        proc, f = job
        try:
            code = proc.wait(60)
        except subprocess.TimeoutExpired:
            proc.kill()
            code = -1
        f.seek(0)
        text = f.read()
        f.close()
        return code, text

    def address(self):
        """An address of the dongle that answers. A child that was erased stays on the border
        router's list for four minutes and answers nothing: it is passed over. Of several that
        answer the rig file names ours ("child": its rloc16)."""
        children = read_children(self.remote("children")[1])
        if want := self.rig.get("child"):
            children = {k: x for k, x in children.items() if k == want.lower()}
        found = []
        for addresses in children.values():
            for a in addresses:
                code, text = self.remote("ping", count=2, address=a)
                if code == 0 and read_ping(text, 2)["got"]:
                    found.append(a)
                    break
        if len(found) > 1:
            raise Stop(f"{len(found)} children answer on the network: name ours in the rig file (child)")
        if found:
            return found[0]
        return None

    # boards

    def sticks(self):
        out = {}
        try:
            out["dut"] = Stick(open_device(False, port=self.rig["dut_port"]), "dut")
            for name in ("garmin", "listener"):
                out[name] = Stick(open_stick(self.rig[name]), name)
        except (SystemExit, OSError) as exc:
            self.free(out)
            raise Stop(f"a stick is missing: {exc}") from None
        return out

    @staticmethod
    def free(sticks):
        for s in sticks.values():
            close_device(s.dev)

    def health(self):
        import ant_health
        stick = Stick(open_device(False, port=self.rig["dut_port"]), "dut")
        try:
            body = ant_health.request(stick.dev, stick.reader)
            return ant_health.decode(body) if body else None
        finally:
            self.free({"dut": stick})

    def watch(self):
        if self.console is None:
            self.console = Console(self.rig["console_port"], self.out / "console.log")
        return self.console

    def start_sim(self):
        """The strap, on the Pro Micro, until this program ends. Its log says how it paced."""
        if self.sim is None or self.sim.poll() is not None:
            f = open(self.out / "sim.log", "a")
            self.sim = subprocess.Popen(
                [sys.executable, str(ROOT / "tools" / "ant_sim.py"), "--serial", self.rig["sim"], "--profile",
                 "heart-rate", "--device-number", str(STRAP), "--bpm", "130", "--seconds", "7200"],
                stdout=f, stderr=subprocess.STDOUT)
            time.sleep(5)
            if self.sim.poll() is not None:
                raise Stop("the strap's simulator ended at once: read sim.log")

    def end_sim(self):
        """Ended by hand the stick would go on sending: reset it."""
        if self.sim is not None:
            self.sim.terminate()
            self.sim.wait(10)
            self.sim = None
            stick = Stick(open_device(False, serial=self.rig["sim"]), "sim")
            reset_stack(stick.dev, stick.reader)
            self.free({"sim": stick})

    # steps

    def check(self):
        """Every board answers, the border router leads, nothing is changed."""
        for name in ("garmin", "sim", "listener"):
            try:
                stick = Stick(open_stick(self.rig[name]), name)
            except (SystemExit, OSError) as exc:
                raise Stop(f"{name}: {exc}") from None
            ok = reset_stack(stick.dev, stick.reader)
            self.free({name: stick})
            if not ok:
                raise Stop(f"{name} does not answer")
            self.say(f"{name}: answers")
        self.watch()
        self.say(f"console {self.rig['console_port']}: open")
        code, text = self.remote("state")
        if code or "leader" not in text:
            raise Stop(f"the border router is not the leader: {text.strip()!r}")
        code, text = self.remote("ble")
        if code or "hci" not in text:
            raise Stop("the Bluetooth adapter of the border router's machine is not there")
        children = read_children(self.remote("children")[1])
        self.say(f"border router: leader, {len(children)} children, Bluetooth adapter there")
        return 0

    def flash(self, image, erase=False):
        """Flash the dongle; the boot line must name the image. `attach`: from that line on."""
        made = self.images[image]
        self.watch()
        mark = len(self.console.lines)
        self.keep(image=None, sha256=None)
        args = ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                str(ROOT / "scripts" / "flash_sim_jlink.ps1"), "-HexPath", str(made["path"]),
                "-Serial", self.rig["jlink"]] + (["-Erase"] if erase else [])
        got = subprocess.run(args, capture_output=True, text=True, timeout=300, errors="replace")
        (self.out / f"flash_{time.strftime('%H%M%S')}_{image}.log").write_text(got.stdout + got.stderr)
        if got.returncode:
            raise Stop(f"flashing {image} failed: read its log")
        named = re.compile(re.escape(f"tb-{made['says']}"))
        found = self.console.wait(named, mark, 30)
        if not found:
            raise Stop(f"no boot line of tb-{made['says']}")
        self.keep(image=image, sha256=made["sha256"])
        self.say(f"{image} runs ({made['says']})")
        return found[0], mark

    def commission(self):
        self.watch()
        self.start_sim()
        mark = len(self.console.lines)
        attempts = 0
        for _ in range(3):              # the first connects of a Linux host often break off
            attempts, t = attempts + 1, time.perf_counter()
            code, text = self.remote("commission", timeout=180)
            if code == 0:
                break
        seconds = time.perf_counter() - t
        rec = {"part": "commission", "ok": code == 0, "attempts": attempts, "seconds": seconds, "window": False, "bound": False,
               "worn": False}
        if code == 0:
            self.remote("discovery_on", timeout=120)
            rec["window"] = bool(self.console.wait(re.compile("pairing window open"), mark, 15))
            rec["bound"] = bool(self.console.wait(BOUND, mark, 75))
            time.sleep(15)
            rec["worn"] = bool(re.search(self.rig["worn"], self.remote("read", timeout=120)[1]))
        rec["console"] = read_console(self.console.since(mark))
        return self.put(rec)

    def link(self, part, seconds=None, during=None, subscribe=False, name=None):
        """One part: the link, with pings through the border router all along."""
        seconds = seconds or SECONDS[part if part in SECONDS else "master"]
        self.watch()
        rec, jobs, thread, sticks = {}, {}, {}, {}
        mark = first = len(self.console.lines)
        try:
            before = self.health()
            address = self.address()
            thread["before"] = "child" if address else None
            if address and during is None:
                count = int(seconds / 0.5)
                jobs["ping"] = (self.begin_remote("ping", count=count, address=address), count)
            if subscribe:
                jobs["subscribe"] = (self.begin_remote("subscribe", seconds=seconds), 0)
            mark = len(self.console.lines)
            sticks = self.sticks()
            helper = threading.Thread(target=during, daemon=True) if during else None
            if helper:
                helper.start()
            rec = run_link(sticks, part, seconds, self.rng)
        except (Stop, OSError) as exc:
            rec = {"stopped": str(exc)}
        finally:
            self.free(sticks)
        for what, (job, count) in jobs.items():
            code, text = self.end_remote(job)
            if what == "ping":
                thread["ping"] = read_ping(text, count)
            else:
                rec["subscription"] = {"ok": code == 0, "reports": len(re.findall(self.rig["report"], text))}
        rec.update(part=name or part, console=read_console(self.console.since(mark), self.console.lines[first:mark]), thread=thread)
        if "stopped" not in rec:
            rec["health_before"], rec["health_after"] = before, self.health()
            if during is None and address:
                thread["after"] = "child" if self.address() else None
        return rec

    def track(self):
        if self.sim is None:            # a repeat by itself: let the dongle find the strap again
            self.start_sim()
            time.sleep(60)
        return self.put(self.link("track", subscribe=True))

    def mixed(self):
        return self.put(self.link("mixed"))

    def every(self):
        return self.put(self.link("every"))

    def burst(self):
        return self.put(self.link("burst"))

    def master(self):
        """Both directions, one after the other, as one part."""
        a = self.link("master")
        b = self.link("master_in", name="master")
        if "stopped" in a or "stopped" in b:
            return self.put(a if "stopped" in a else b)
        shift = 0x10000                     # the second half's slot numbers begin again
        for x in b["slots"]:
            x[0] += shift
        a["slots"] += b["slots"]
        a["transfers"] = b["transfers"]
        a["frames"] += b["frames"]
        for who, rows in b["heard"].items():
            a["heard"].setdefault(who, []).extend([s + shift, t] for s, t in rows)
        for key in ("boots", "fatal", "stale", "stale_after_reset", "detached", "lines"):
            a["console"][key] += b["console"][key]
        a["startups"] += b["startups"]
        a["health_after"], a["thread"]["after"] = b["health_after"], b["thread"].get("after")
        for key in ("planned", "sent", "got"):
            if "ping" in a["thread"] and "ping" in b["thread"]:
                a["thread"]["ping"][key] += b["thread"]["ping"][key]
        return self.put(a)

    def attached(self, since):
        """Seconds from the boot line to the network, and whether the controller reads it."""
        boot, mark = since
        got = self.console.wait(re.compile(r"Device Role: (CHILD)"), mark, LIMITS["attach_s"] + 30)
        time.sleep(5)
        code, _ = self.remote("read", timeout=120)
        return self.put({"part": "attach", "seconds": round(got[0] - boot, 1) if got else None, "read": code == 0})

    def reattach(self):
        """The border router's Thread stops for 20 s while the link runs."""
        saw = {}

        def away():
            saw["begun"] = True
            time.sleep(15)
            self.remote("thread_stop")
            time.sleep(OUTAGE_S)
            saw["code"] = self.remote("thread_start")[0]
            saw["back"] = time.perf_counter()

        rec = self.link("outage", during=away)
        # Leaving the network is the point here, so it is no fault.
        rec["console"]["detached"] = 0
        worst = self.put(rec)
        if "begun" not in saw:          # the part stopped before the border router was touched
            return worst
        while "back" not in saw:
            time.sleep(1)
        if saw["code"]:
            raise Stop("the border router's Thread was not started again: do it by hand (thread_start)")
        seconds = None
        while seconds is None and time.perf_counter() - saw["back"] < LIMITS["back_s"] + 30:
            if "leader" in self.remote("state")[1] and self.address():
                seconds = round(time.perf_counter() - saw["back"], 1)
            else:
                time.sleep(3)
        code, _ = self.remote("read", timeout=120)
        return max(worst, self.put({"part": "back", "seconds": seconds, "read": code == 0}))

    def all(self):
        """The order of the runbook. A crash or a failed commissioning ends it; a missed
        radio limit does not, because the parts after it help to explain it."""
        self.check()
        self.flash("new", erase=True)
        if self.commission() == 1:
            raise Stop("not commissioned, or no sensor: nothing after this would count")
        for step in (self.track, self.mixed, self.every, self.master):
            step()
            self.crashed()
        self.reattach()
        self.crashed()
        # With a tracked sensor beside the link nearly every burst to the dongle fails, before
        # decision 14 as after it (runbook): that would hide what is measured here.
        self.end_sim()
        for image in ("burst", "oldburst", "burst"):
            _, mark = self.flash(image)
            self.console.wait(ROLE, mark, 30)
            self.burst()
            self.crashed()
        self.attached(self.flash("new"))

    def crashed(self):
        for last in load(self.out)[-2:]:
            con = last.get("console") or {}
            if last["image"] in ("old", "oldburst") or not (con.get("boots") or con.get("fatal")):
                continue
            raise Stop("the dongle crashed or restarted: keep the board as it is and read console.log")


STEPS = ("check", "commission", "track", "mixed", "every", "master", "reattach", "burst", "all")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("step", nargs="?", choices=(*STEPS, "flash", "judge"))
    ap.add_argument("image", nargs="?", choices=("new", "old", "burst", "oldburst"), help="for flash")
    ap.add_argument("--erase", action="store_true", help="flash: wipe the dongle's pairings and networks first")
    ap.add_argument("--seconds", type=int, help="length of one link part, when it is repeated by its name")
    ap.add_argument("--rig", type=Path)
    ap.add_argument("--rig-example", action="store_true")
    ap.add_argument("--images", type=Path, default=ROOT / "build" / "tb")
    ap.add_argument("--out", type=Path)
    ap.add_argument("--lock", help="this session's bench.lock")
    ap.add_argument("--holder", default="", help="words of ours in it")
    args = ap.parse_args(argv)
    if args.rig_example:
        print(json.dumps(RIG_EXAMPLE, indent=2))
        return 0
    if not args.step or not args.out:
        ap.error("a step and --out are needed")
    if args.step == "judge":
        verdicts = judge(load(args.out))
        show(verdicts)
        return code_of(verdicts)
    if not (args.rig and args.lock):
        ap.error("--rig, --lock and --holder are needed to use the boards")
    if args.seconds:
        # Longer only: a shorter part could be picked until chance gives a good one.
        if args.seconds < SECONDS.get(args.step, float("inf")):
            ap.error(f"--seconds lengthens one of {', '.join(SECONDS)}")
        SECONDS[args.step] = args.seconds
    if args.step == "flash" and not args.image:
        ap.error("flash which image?")
    import side_bench
    try:
        side_bench.check_lock(args.lock, args.holder)
        rig = json.loads(args.rig.read_text())
        if "BORDER_ROUTER_MACHINE" in json.dumps(rig):
            raise Stop("the rig file still has its placeholders")
        bench = Bench(rig, args.out, images_in(args.images))
        try:
            if args.step == "flash":
                since = bench.flash(args.image, args.erase)
                return bench.attached(since) if args.image == "new" and not args.erase else 0
            code = getattr(bench, args.step)()
        finally:
            bench.end_sim()             # also after an error: nothing of ours stays on the air
    except (Stop, side_bench.Stop) as exc:
        print(f"STOPPED: {exc}")
        return 3
    if args.step == "all":
        verdicts = judge(load(args.out))
        show(verdicts)
        return code_of(verdicts)
    return code


if __name__ == "__main__":
    sys.exit(main())
