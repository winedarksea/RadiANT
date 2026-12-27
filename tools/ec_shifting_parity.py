#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Randomized, seedable parity between the gear changer in C
(radiant/src/profiles/radiant_act_shifting.c on radiant_act_core.c and
radiant_ble_ecomp_core.c) and the reference model's GearChanger
(tools/ant_component.py), on both bindings. Run through
tools/ec_kind_parity.py, which dispatches on the kind name:

    python tools/ec_kind_parity.py shifting            write the corpus header
    python tools/ec_kind_parity.py shifting --check    fail if it is stale
    python tools/ec_kind_parity.py shifting --seed 3 --print

It is tools/ec_core_parity.py's run (Run and BleRun: the same transcript
format, the same recorded random draws) with GearChanger in place of
ParityKind. Each seed builds one of VARIANTS: the reference devices 3-5 of
docs/radiant-shifting.md section 11 (tools/ec_reference.py), an
unconfigured rear (every shift *blocked: not configured* until parameter 16
is written) and a two-speed primary whose front member does not take
routed shifts. A run adds to the core's traffic:

- SHIFT (n of 0, +-1 to +-4: out of range past the declared maximum),
  SET_GEAR (in and past the count), TOGGLE (two gears, and not), RECOVER,
  TRIM (with and without trim, past the steps), STOP, CANCEL, SET_MODE,
  each with and without a command reason (0x40: a primary's *forwarded
  rider input*, 3.6), Get and Set Parameter of parameters 16-26, the gear
  table (parameter 17) by index;
- INPUT of every gear changer function (harder, easier, the front ones,
  adjust, unassigned) as press, release and held, and the levers' control
  descriptions (tools/ec_reference.py LEVERS: sides, one-button levers) so
  the default map, the adjust modifier, the hold-repeat and the automatic
  chord (rule 5 of 3.5) run;
- the gear changer's own events: an impact release, automatic shifts
  (taken or refused, recorded), a protection mask (event 18), a member's
  page 1 heard (the front trim and its staleness), Gear Changer Data and
  the 0x22 leader's fill from it (section 9, alone and with a member);
- the group: device 3 and the two-speed primary forward front actions to a
  member through a deterministic member link (FakeMember): what it was sent
  (body, max age) is compared byte for byte, and its results (any state,
  late, never: *failed: timeout* after the retransmit) are transcript
  operations; device 4 runs as the member, its primary's slot set, the
  forwarded commands ranking as the rider.

Seeds 1-10 run RadiANT only (ec_core_parity.Run), 11-16 RadiANT and BLE
(BleRun: every value queued for BLE, Gear Changer Data notifications
among them, compared after every step). Seed 17 (OutsideRun) sets the gear
count below the current gear, which the others never reach. The transcripts are written as
radiant/tests/act_shifting/src/shifting_parity_corpus.h; test_shifting_
parity.c replays them on native_sim.
"""

from __future__ import annotations

import argparse
import importlib.util
import random
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
OUT = REPO / "radiant" / "tests" / "act_shifting" / "src" / \
    "shifting_parity_corpus.h"


def _load(name):
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(name, HERE / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


P = _load("ec_core_parity")
A = P.A
S28 = P.S28
R = _load("ec_reference")

SEEDS = tuple(range(1, 18))
BLE_FROM = 11
OUTSIDE = 17                  # OutsideRun's seed
STEPS = 300

# The kind's operations, after ec_core_parity's 0-20.
OP_IMPACT, OP_AUTO, OP_DATA, OP_PROTECT, OP_HEAR, OP_TRIM, OP_LINK, \
    OP_RESULT, OP_SENT, OP_PRIMARY, OP_LEADER = range(21, 32)

# The other gear changer's page 1 and page 2 the 0x22 leader is filled from
# (OP_LEADER with a = 1): gear 1 of 2, counters 3/4/5.
LEADER_MEMBER = (bytes([1, 0, 1, 0xFF, 2, 0, 0, 0xFF]),
                 bytes([2, 0, 0x82, 3, 4, 5, 0xFF, 0]))

F_BLE = 8

HUB_TABLE = [(1, r) for r in (527, 644, 748, 851, 975, 1092, 1218, 1360)]

VARIANTS = (
    # device 3: a rear derailleur with the primary function, a front member
    dict(kw=dict(gc_type=A.GC_REAR, gear_count=12, gear=4, primary=True,
                 max_per_command=3, stationary_shift=False),
         member=(2, A.GC_FRONT, True)),
    # device 4: a front member driven by standard commands, trim 3
    dict(kw=dict(gc_type=A.GC_FRONT, gear_count=2, gear=0, max_gears=2,
                 accepts_routed=True, trim_steps=3, stationary_shift=False,
                 devnum=0x2345),
         member=None, coordinator=True),
    # device 5: a hub gear, a ratio table, shifts while stationary
    dict(kw=dict(gc_type=A.GC_HUB, gear_count=8, gear=0, max_gears=14,
                 shift_time_ms=150, stationary_shift=True,
                 gear_table=HUB_TABLE),
         member=None),
    # an unconfigured rear: measured, no RECOVER, local controls, one wait,
    # a battery under its threshold
    dict(kw=dict(gc_type=A.GC_REAR, gear_count=None, gear=0, measured=True,
                 recover=False, local_control=True, max_waiting=1,
                 max_per_command=2, battery=12, low_battery=15),
         member=None),
    # a two-speed primary whose front member takes no routed shifts
    dict(kw=dict(gc_type=A.GC_TWO_SPEED, gear_count=2, gear=1, max_gears=2,
                 primary=True, max_waiting=3, max_per_command=1),
         member=(3, A.GC_FRONT, False)),
)


# OutsideRun's: a rear with its count set, and no member
OUTSIDE_VARIANT = dict(kw=dict(gc_type=A.GC_REAR, gear_count=12, gear=4),
                       member=None)


def variant_of(seed):
    if seed == OUTSIDE:
        return OUTSIDE_VARIANT
    return VARIANTS[seed % len(VARIANTS)]


def config_blob(v):
    """The C replay's build of a variant (test_shifting_parity.c)."""
    kw = v["kw"]
    flags = (int(kw.get("primary", False)) |
             int(kw.get("accepts_routed", False)) << 1 |
             int(kw.get("local_control", False)) << 2 |
             int(kw.get("recover", True)) << 3 |
             int(kw.get("measured", False)) << 4 |
             int(kw.get("stationary_shift", True)) << 5 |
             int(bool(kw.get("gear_table"))) << 6)
    gc = kw.get("gear_count")
    member = v.get("member") or (0, 0, False)
    shift = kw.get("shift_time_ms", 60)
    devnum = kw.get("devnum", 0x1234)
    return bytes([kw.get("gc_type", A.GC_REAR), kw.get("max_gears", 12),
                  kw.get("max_per_command", 3), shift & 0xFF, shift >> 8,
                  kw.get("max_waiting", 2), kw.get("trim_steps", 0), flags,
                  0xFF if gc is None else gc, kw.get("gear", 0),
                  devnum & 0xFF, devnum >> 8, member[0], member[1],
                  int(member[2]), kw.get("battery", 80),
                  kw.get("low_battery", 10)])


class FakeMember:
    """A primary's link to a member (3.6), deterministic: what it is sent is
    logged (body length, body, max age in ms, little-endian 16 bits; a
    refused send logs a 0 length), its results are set by the transcript,
    and a retransmit succeeds or not as the transcript set."""

    def __init__(self):
        self.reachable = True
        self.retrans = True
        self.n = 0
        self.results = {}
        self.log = bytearray()
        self.handles = []

    def send(self, fields, max_age_ms=1000.0):
        if not self.reachable:
            self.log.append(0)
            return None
        body = A.encode_control_point(A.KIND_GEAR_CHANGER, fields)
        self.n = (self.n + 1) & 0xFF or 1
        age = int(max_age_ms)
        self.log += bytes([len(body)]) + body + bytes([age & 0xFF,
                                                       age >> 8 & 0xFF])
        self.handles.append(self.n)
        return self.n

    def result(self, handle):
        return self.results.get(handle)

    def retransmit(self, handle):
        return self.retrans and self.reachable


def make_gc(seed, flags, **extra):
    v = variant_of(seed)
    saved = A.random
    rec = P.Recorder(seed)

    class _R:
        @staticmethod
        def Random(_seed):
            return rec
    A.random = _R
    try:
        c = A.GearChanger(clock=A.FakeClock(1000.0), seed=seed,
                          section28=S28.ComponentSection28(
                              x_auth=bool(flags & P.F_X_AUTH)),
                          **v["kw"], **extra)
    finally:
        A.random = saved
    member = FakeMember()
    if v.get("member"):
        index, mtype, routed = v["member"]
        c.attach_member(index, member, member_type=mtype,
                        accepts_routed=routed)
    mask = {"m": 0}
    c.protection = lambda g: 0 <= g < 32 and bool(mask["m"] >> g & 1)
    return c, rec, member, mask


SIGNED = {18}


class ShiftMenu:
    """The gear changer's commands and local actions, mixed into Run and
    BleRun."""

    def gc_fields(self):
        r = self.rnd
        reason = r.choice((None, None, None, 0x40, 0x00, 0x20))

        def rs(f):
            if reason is not None:
                f["reason"] = reason
            return f
        pid = r.randrange(15, 28)
        pd = A.param_def(A.KIND_GEAR_CHANGER, pid)
        width = pd.value_length if pd is not None and not pd.is_list else 1
        menu = [
            (8, lambda: {"opcode": A.OP_REQUEST_CONTROL,
                         "description_revision": 0xFF,
                         "battery": r.choice((90, 5, 0xFF)),
                         "battery_status": 0}),
            (14, lambda: rs({"opcode": A.OP_GC_SHIFT,
                             "request_sequence": r.randrange(256),
                             "n": r.choice((-4, -3, -2, -1, -1, 1, 1, 1, 2,
                                            3, 4, 0))})),
            (6, lambda: rs({"opcode": A.OP_GC_SET_GEAR,
                            "gear": r.choice((0, 1, 2, 4, 7, 11, 12, 13))})),
            (3, lambda: rs({"opcode": A.OP_GC_TOGGLE,
                            "request_sequence": r.randrange(256)})),
            (2, lambda: rs({"opcode": A.OP_GC_RECOVER})),
            (3, lambda: rs({"opcode": A.OP_GC_TRIM,
                            "request_sequence": r.randrange(256),
                            "n": r.choice((-4, -1, -1, 1, 1, 2, 0))})),
            (3, lambda: {"opcode": A.OP_STOP}),
            (2, lambda: {"opcode": A.OP_CANCEL}),
            (3, lambda: {"opcode": A.OP_SET_MODE,
                         "mode": r.choice((0, 0, 1, 1, 3, 4))}),
            (3, lambda: {"opcode": A.OP_GET_PARAMETER, "parameter": pid}),
            (1, lambda: {"opcode": A.OP_GET_PARAMETER, "parameter": 17,
                         "index": r.randrange(0, 10)}),
            (5, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": pid,
                         "value": r.choice((0, 1, 2, 3, 4, 8, 12, 13, 20, 50,
                                            100, 252, -1, -3, -4)) &
                         ((1 << (8 * width)) - 1),
                         "value_length": width}),
            (6, lambda: {"opcode": A.OP_INPUT,
                         "request_sequence": r.randrange(256),
                         "control_id": r.randrange(3),
                         "function": r.choice((0x10, 0x11, 0x10, 0x11, 0x12,
                                               0x13, 0x14, 0x15, 0, 9)),
                         "action": r.choice((1, 1, 0, 0, 2)),
                         "press_id": r.randrange(1, 6),
                         "press_age_10ms": r.choice((0, 0, 30))}),
        ]
        total = sum(w for w, _ in menu)
        pick = r.randrange(total)
        for w, f in menu:
            if pick < w:
                return f()
            pick -= w
        raise AssertionError

    def fields(self):
        if self.rnd.random() < 0.3:
            return P.Run.fields(self)
        return self.gc_fields()

    def describe(self):
        """A lever's control description (16.4), then Request Control: the
        default map's sides and the automatic chord."""
        r = self.rnd
        if not self.ctl:
            return
        ctl = r.choice(self.ctl)
        name = r.choice(sorted(R.LEVERS))
        lev = R.LEVERS[name]
        for fields in R.describe_records(ctl["k"], lev["side"],
                                         lev["controls"]):
            self.rx(self.burst(ctl, fields))
        self.rx(self.burst(ctl, {"opcode": A.OP_REQUEST_CONTROL,
                                 "description_revision": r.randrange(1, 4),
                                 "battery": 90, "battery_status": 0}))

    def request_control(self):
        for ctl in self.ctl:
            self.rx(self.burst(ctl, {"opcode": A.OP_REQUEST_CONTROL,
                                     "description_revision": 0xFF,
                                     "battery": 90, "battery_status": 0}))

    def scenario(self):
        """What random traffic rarely reaches: a rider's quick taps that
        wait behind the move in progress (3.9), a reverse tap, SET_GEAR
        or STOP mid-move, and front presses a primary forwards."""
        r = self.rnd
        if not self.ctl:
            return
        ctl = self.ctl[0]
        for f in ({"opcode": A.OP_REQUEST_CONTROL,
                   "description_revision": 0xFF, "battery": 90,
                   "battery_status": 0},
                  {"opcode": A.OP_UNLOCK}, {"opcode": A.OP_CLEAR_FAULT},
                  {"opcode": A.OP_SET_MODE, "mode": 0}):
            if f["opcode"] in self.c.command_set() or \
                    f["opcode"] == A.OP_REQUEST_CONTROL:
                self.rx(self.burst(ctl, f))
        if r.random() < 0.3 and self.c.recover:
            self.rx(self.burst(ctl, {"opcode": A.OP_GC_RECOVER}))
        if r.random() < 0.35:
            press = ctl.setdefault("gp", 0)
            fn = r.choice((0x12, 0x13, 0x14, 0x14, 0x10, 0x11))
            for action in (1, 2, 2, 0) if r.random() < 0.3 else (1, 0):
                if action == 1:
                    press = (press + 1) & 0xFF or 1
                    ctl["gp"] = press
                self.rx(self.burst(ctl, {
                    "opcode": A.OP_INPUT,
                    "request_sequence": r.randrange(256),
                    "control_id": 2, "function": fn, "action": action,
                    "press_id": press, "press_age_10ms": 0}))
                self.advance(r.choice((10, 60, 250, 600)))
            return
        for _ in range(r.randrange(2, 8)):
            pick = r.random()
            if pick < 0.75:
                f = {"opcode": A.OP_GC_SHIFT,
                     "request_sequence": r.randrange(256),
                     "n": r.choice((1, 1, 2, -1, -1, -2))}
            elif pick < 0.87:
                f = {"opcode": A.OP_GC_SET_GEAR, "gear": r.randrange(0, 9)}
            else:
                f = {"opcode": r.choice((A.OP_STOP, A.OP_CANCEL))}
            self.rx(self.burst(ctl, f))
            self.advance(r.choice((5, 5, 10, 20, 40)))
        self.advance(r.choice((100, 400, 1200)))

    def sent(self):
        self.emit(OP_SENT, 0, b"", bytes(self.member.log))
        self.member.log = bytearray()

    def gc_local(self):
        r = self.rnd
        c = self.c
        m = self.member
        pick = r.randrange(11)
        if pick == 0:
            c.impact()
            self.emit(OP_IMPACT)
        elif pick == 1:
            gear = r.choice((0, 1, 3, 5, 11, 12))
            reason = r.choice((A.DR_CADENCE, A.DR_GRADIENT, A.DR_SPEED))
            ok = c.automatic_change(gear, reason)
            self.emit(OP_AUTO, gear, bytes([reason]), bytes([int(bool(ok))]))
        elif pick == 2:
            self.emit(OP_DATA, 0, b"", c.data_value())
            # the 0x22 leader's fill (section 9), alone and with a member
            self.emit(OP_LEADER, 0, b"", A.leader_pack(c.leader()))
            self.emit(OP_LEADER, 1, b"", A.leader_pack(
                c.leader(*LEADER_MEMBER)))
        elif pick == 3:
            self.mask["m"] = r.choice((0, 0, 1 << 5, 1 << 3 | 1 << 1,
                                       1 << 0, 0xFFF))
            self.emit(OP_PROTECT, 0, self.mask["m"].to_bytes(4, "little"))
        elif pick == 4:
            gear = r.randrange(12)
            age = r.choice((0, 0, 50, 300))
            page = bytes([1, c.seq & 0x0F, gear, 0xFF, 12, 2, 0, 0xFF])
            c.hear_member(page, age_ms=10.0 * age)
            self.emit(OP_HEAR, age, page)
        elif pick == 5:
            t = c.front_trim()
            self.emit(OP_TRIM, 0, b"", bytes([0xFF if t is None else t]))
        elif pick == 6:
            m.reachable = r.random() < 0.75
            m.retrans = r.random() < 0.6
            self.emit(OP_LINK, int(m.reachable) | int(m.retrans) << 1)
        elif pick in (7, 8):
            if not m.handles:
                return
            h = r.choice(m.handles[-3:])
            st = r.choice((A.COMPLETED, A.COMPLETED, A.REJECTED, A.BLOCKED,
                           A.FAILED, A.EXECUTING))
            rs = r.choice((A.R_NONE, A.R_OUT_OF_RANGE, A.R_AT_LIMIT,
                           A.R_RESTART))
            m.results[h] = (st, rs)
            self.emit(OP_RESULT, h, bytes([st, rs]))
        elif pick == 9:
            self.describe()
        else:
            P.Run.local(self)

    def gc_step(self, base):
        r = self.rnd
        roll = r.random()
        if roll < 0.12:
            self.gc_local()
        elif roll < 0.22:
            self.scenario()
        else:
            base()
        if self.member.log:
            self.sent()


class ShiftRun(ShiftMenu, P.Run):
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(5000 + seed)
        self.flags = P.F_X_AUTH if seed % 2 == 0 else 0
        self.x_auth = bool(self.flags)
        self.c, self.rec, self.member, self.mask = make_gc(seed, self.flags)
        self.ops = []
        self.ctl = []
        self.steps = steps

    def emit(self, op, a=0, data=b"", expect=b""):
        self.ops.append((op, int(self.c.now), a, bytes(data), bytes(expect),
                         b""))

    def setup(self):
        for role in (A.ROLE_RIDER, A.ROLE_HEAD_UNIT, A.ROLE_SERVICE):
            self.pair(role)
        if variant_of(self.seed).get("coordinator"):
            self.pair(A.ROLE_COORDINATOR)
            slot = self.ctl[-1]["slot"]
            self.c.primary_slot = slot
            self.emit(OP_PRIMARY, slot)
        self.request_control()

    def run(self):
        r = self.rnd
        self.setup()
        for _ in range(2):
            self.message()

        def base():
            roll = r.random()
            if roll < 0.36:
                self.message()
            elif roll < 0.66:
                self.command()
            elif roll < 0.70:
                self.repeat()
            elif roll < 0.74:
                self.request()
            elif roll < 0.80:
                self.ri()
            elif roll < 0.84:
                self.local()
            else:
                self.advance(r.choice((5, 10, 60, 150, 250, 1000)))
        for _ in range(self.steps):
            self.gc_step(base)
        for _ in range(12):
            self.message()
        self.advance(2500)
        if self.member.log:
            self.sent()
        return self


class OutsideRun(ShiftRun):
    """The gear count set below the current gear (3.2), again and again, at
    rest and during a shift: steps both ways, toggles and absolute shifts
    until the gear changer is back in the range."""

    def run(self):
        r = self.rnd
        self.setup()
        rider, app = self.ctl[0], self.ctl[-1]            # app: service
        for _ in range(self.steps // 10):
            self.c.confirm_stationary()
            self.emit(P.OP_CONFIRM)
            self.rx(self.burst(app, {"opcode": A.OP_SET_PARAMETER,
                                     "parameter": 16, "value": 12,
                                     "value_length": 1}))
            self.rx(self.burst(rider, {"opcode": A.OP_GC_SET_GEAR,
                                       "gear": r.randrange(2, 12)}))
            self.advance(r.choice((60, 300, 1000, 1000)))
            self.rx(self.burst(app, {"opcode": A.OP_SET_PARAMETER,
                                     "parameter": 16,
                                     "value": r.choice((1, 2, 2, 2, 5)),
                                     "value_length": 1}))
            for _ in range(r.randrange(3, 9)):
                roll = r.random()
                if roll < 0.55:
                    f = {"opcode": A.OP_GC_SHIFT,
                         "request_sequence": r.randrange(256),
                         "n": r.choice((-3, -2, -1, -1, -1, 1, 2))}
                elif roll < 0.7:
                    f = {"opcode": A.OP_GC_TOGGLE,
                         "request_sequence": r.randrange(256)}
                elif roll < 0.8:
                    f = {"opcode": A.OP_GC_SET_GEAR, "gear": r.randrange(6)}
                else:
                    press = rider["gp"] = rider.get("gp", 0) % 255 + 1
                    f = {"opcode": A.OP_INPUT,
                         "request_sequence": r.randrange(256),
                         "control_id": 0, "function": r.choice((0x10, 0x11)),
                         "action": 1, "press_id": press, "press_age_10ms": 0}
                self.rx(self.burst(rider, f))
                self.advance(r.choice((5, 20, 60, 250)))
                self.emit(OP_DATA, 0, b"", self.c.data_value())
            self.emit(OP_LEADER, 0, b"", A.leader_pack(self.c.leader()))
            self.message()
        self.advance(2500)
        return self


class ShiftBleRun(ShiftMenu, P.BleRun):
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(6000 + seed)
        self.flags = P.ble_flags(seed) | F_BLE
        self.x_auth = bool(self.flags & P.F_X_AUTH)
        kw = {"ble_level4": bool(self.flags & P.F_LEVEL4)}
        if self.flags & P.F_OPEN:
            kw.update(policy=A.POLICY_OPEN, open_role=A.ROLE_HEAD_UNIT)
        self.c, self.rec, self.member, self.mask = make_gc(seed, self.flags,
                                                           **kw)
        self.ops = []
        self.ctl = []
        self.steps = steps
        self.seen = len(self.c.ble_out)
        self.addr_of = {}
        self.links = {}
        self.seq = {}
        self.ble_ids = []
        self.fresh = 0

    def cp_fields(self):
        if self.rnd.random() < 0.5:
            return self.gc_fields()
        return P.BleRun.cp_fields(self)

    def run(self):
        r = self.rnd
        for role in (A.ROLE_RIDER, A.ROLE_HEAD_UNIT):
            P.Run.pair(self, role)
        if variant_of(self.seed).get("coordinator"):
            P.Run.pair(self, A.ROLE_COORDINATOR)
            slot = self.ctl[-1]["slot"]
            self.c.primary_slot = slot
            self.emit(OP_PRIMARY, slot)
        self.request_control()
        for _ in range(2):
            self.new_controller()
        self.connect(self._address(), False)                 # plain
        self.connect(self._address(), False, True, 2)        # encrypted
        self.message()

        def base():
            roll = r.random()
            if roll < 0.25:
                self.message()
            elif roll < 0.52:
                self.cp_write()
            elif roll < 0.56:
                self.racp_write()
            elif roll < 0.66:
                self.command()
            elif roll < 0.69:
                self.ri()
            elif roll < 0.71:
                self.emit(P.OP_BLE_FEATURE, 0, b"", self.c.feature_value())
            elif roll < 0.74:
                links = self.bonded_links()
                if links:
                    self.disconnect(r.choice(links))
            elif roll < 0.77:
                self.reconnect()
            elif roll < 0.78:
                self.new_controller()
            elif roll < 0.82:
                self.local()
            else:
                self.advance(r.choice((5, 10, 60, 150, 250, 1000)))
        for _ in range(self.steps):
            self.gc_step(base)
        for _ in range(6):
            self.message()
        self.advance(2500)
        if self.member.log:
            self.sent()
        return self


P.BLE_CHR.update({A.DATA_CHARS[A.KIND_GEAR_CHANGER]: 4})


def run_of(seed, steps):
    if seed == OUTSIDE:
        return OutsideRun(seed, steps).run()
    if seed < BLE_FROM:
        return ShiftRun(seed, steps).run()
    return ShiftBleRun(seed, steps).run()


def header(seeds=SEEDS, steps=STEPS):
    lines = [
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/* Generated by tools/ec_kind_parity.py shifting - do not edit. The",
        " * reference model's gear changer transcripts for",
        " * test_shifting_parity.c. */",
        "#ifndef SHIFTING_PARITY_CORPUS_H_",
        "#define SHIFTING_PARITY_CORPUS_H_",
        "",
        "#include <stdint.h>",
        "",
        "enum gp_op {",
        "\tG_RX, G_MSG, G_STEP, G_SLEEP, G_WAKE, G_POWER, G_LOCK, G_SENSOR,",
        "\tG_CONFIRM, G_BATTERY, G_FAULT, G_CLEAR_FAULTS, G_PAIR, G_FLASH,",
        "\tG_OPEN_WINDOW, G_CONNECT, G_BLE_PAIR, G_WRITE, G_DISCONNECT,",
        "\tG_FEATURE, G_ADV, G_IMPACT, G_AUTO, G_DATA, G_PROTECT, G_HEAR,",
        "\tG_TRIM, G_LINK, G_RESULT, G_SENT, G_PRIMARY, G_LEADER,",
        "};",
        "",
        "#define GF_X_AUTH %d" % P.F_X_AUTH,
        "#define GF_LEVEL4 %d" % P.F_LEVEL4,
        "#define GF_OPEN   %d" % P.F_OPEN,
        "#define GF_BLE    %d" % F_BLE,
        "",
        "/* The hub's ratio table (variant flag 0x40). */",
        "static const uint16_t gp_hub_table[] = { %s };" % ", ".join(
            str(v) for _, v in HUB_TABLE),
        "",
        "/* `ble` (BLE runs): what the model sent on BLE during the step, each",
        " * value as link (0xFF every subscriber), enum radiant_ble_ecomp_chr,",
        " * length, the bytes. */",
        "struct gp_step {",
        "\tuint8_t op;",
        "\tuint16_t a;     /* an age in 10 ms reaches 300 */",
        "\tuint16_t n;",
        "\tuint16_t m;",
        "\tuint16_t nb;",
        "\tint32_t t;",
        "\tconst uint8_t *data;",
        "\tconst uint8_t *expect;",
        "\tconst uint8_t *ble;",
        "};",
        "",
        "struct gp_draw {",
        "\tuint8_t bits;",
        "\tuint32_t value;",
        "};",
        "",
        "/* `config`: tools/ec_shifting_parity.py config_blob(): type, max",
        " * gears, max per command, shift time (2), max waiting, trim steps,",
        " * flags (primary 1, routed 2, local 4, recover 8, measured 0x10,",
        " * stationary 0x20, table 0x40), gear count (0xFF none), gear, devnum",
        " * (2), member index (0 none), member type, member takes routed,",
        " * battery, low battery. */",
        "struct gp_run {",
        "\tuint32_t seed;",
        "\tuint8_t flags;",
        "\tuint16_t nsteps;",
        "\tuint16_t ndraws;",
        "\tconst struct gp_step *steps;",
        "\tconst struct gp_draw *draws;",
        "\tconst uint8_t *config;",
        "};",
        "",
    ]
    table = []
    pool = {}

    def blob(data):
        if not data:
            return "NULL"
        key = bytes(data)
        if key not in pool:
            name = "gb%d" % len(pool)
            pool[key] = name
            lines.append("static const uint8_t %s[] = { %s };"
                         % (name, P.c_bytes(key)))
        return pool[key]

    for seed in seeds:
        run = run_of(seed, steps)
        rows = []
        for op, t, a, data, expect, ble in run.ops:
            rows.append("\t{ %d, %d, %d, %d, %d, %d, %s, %s, %s }," % (
                op, a & 0xFFFF, len(data), len(expect), len(ble), t,
                blob(data), blob(expect), blob(ble)))
        cfg = blob(config_blob(variant_of(seed)))
        lines.append("static const struct gp_step gs%d[] = {" % seed)
        lines.extend(rows)
        lines.append("};")
        lines.append("static const struct gp_draw gd%d[] = {" % seed)
        for bits, v in run.rec.draws:
            lines.append("\t{ %d, 0x%XU }," % (bits, v))
        if not run.rec.draws:
            lines.append("\t{ 0, 0 },")
        lines.append("};")
        table.append("\t{ %d, %d, %d, %d, gs%d, gd%d, %s }, /* variant %s */"
                     % (seed, run.flags, len(run.ops), len(run.rec.draws),
                        seed, seed, cfg, "outside" if seed == OUTSIDE
                        else seed % len(VARIANTS)))
    lines.append("")
    lines.append("static const struct gp_run gp_runs[] = {")
    lines.extend(table)
    lines.append("};")
    lines.append("")
    lines.append("#define GP_RUNS %d" % len(table))
    lines.append("")
    lines.append("#endif /* SHIFTING_PARITY_CORPUS_H_ */")
    return "\n".join(lines) + "\n"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--print", action="store_true")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--steps", type=int, default=STEPS)
    ap.add_argument("--seeds", type=int, default=0,
                    help="with --out: seeds 1..N instead of the corpus's")
    ap.add_argument("--out", help="write a header elsewhere (a soak run)")
    args = ap.parse_args(argv)
    if args.out:
        seeds = tuple(range(1, args.seeds + 1)) if args.seeds else SEEDS
        with open(args.out, "w", encoding="utf-8", newline="\n") as f:
            f.write(header(seeds, args.steps))
        return 0
    if args.print:
        run = run_of(args.seed, args.steps)
        for op, t, a, data, expect, ble in run.ops:
            print(t, op, a, data.hex().upper(), expect.hex().upper(),
                  ble.hex().upper())
        return 0
    text = header()
    if args.check:
        have = OUT.read_text(encoding="utf-8").replace("\r\n", "\n") \
            if OUT.exists() else None
        if have != text:
            print("%s is stale: run tools/ec_kind_parity.py shifting" % OUT)
            return 1
        return 0
    OUT.parent.mkdir(parents=True, exist_ok=True)
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("%s: %d runs" % (OUT, len(SEEDS)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
