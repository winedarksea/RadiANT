#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Randomized, seedable parity between radiant_act_tire.c (on
radiant_act_core.c, and on radiant_ble_ecomp_core.c for the BLE runs) and
the reference model's Tire (tools/ant_component.py), plus the tire's byte
vectors and the scenario traces as C headers for radiant/tests/act_tire.

    python tools/ec_tire_parity.py             write the headers
    python tools/ec_tire_parity.py --check     fail if one is stale
    python tools/ec_tire_parity.py --seed 4 --print [--ble]

A sibling of tools/ec_core_parity.py, whose Run and BleRun drive the
transcripts; this file swaps the kind for the tire's reference devices
(future-components section 6, devices 5-7, from tools/ec_reference.py,
one per seed in turn) and adds the tire's commands and the board's inputs.
What the runs exercise, on top of what ec_core_parity.py lists:

- SET_PRESSURE (in and out of the effective limits, finer than the
  resolution, within tolerance, both directions, with a command reason),
  HOLD, CANCEL and STOP, STEP (+-1, +-2; on RadiANT and BLE with request
  sequences), APPLY_PRESET (set and unset presets), SET_MODE (Manual,
  Maintain, Service, an untaken mode), Set and Get Parameter over every
  tire parameter (16-29, the preset list included, values in and out of
  range and of the installation/operating rules);
- ri inputs: the default map's Increase and Decrease steps;
- the board's inputs: readings (valid, invalid, kept), the wheel speed
  (below and above device 6's minimum), the pump too hot, the reservoir
  empty, leaks below and above the threshold (the leak event and fault,
  a top-up the leak outruns), a low battery (5.8 rule 5);
- Maintain top-ups and their failures, expiry of a change waiting for
  wheel speed, the execution limit, a static-only device's settle time;
- page reads of pages 1-4 and Tire Data at random moments (BLE runs).

The scenario traces (tests/vectors/ecomp/traces/tire.json) run on the
model only (tools/ec_trace_runner.py); radiant/tests/act_tire's case tests
re-state their outcomes against the C by hand.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import random
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
DIR = REPO / "radiant" / "tests" / "act_tire" / "src"
OUT = DIR / "tire_parity_corpus.h"
OUT_VEC = DIR / "tire_vectors.h"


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
REF = _load("ec_reference")

DEVICES = {5: "tire-reservoir", 6: "tire-wheel-pump", 7: "tire-deflate-vent"}

SEEDS = tuple(range(1, 13))
# Clean runs: no faults, low battery, locks or overrides from the board,
# so changes, Maintain top-ups and their guards get the turns.
CLEAN_SEEDS = (13, 14, 16, 17)
STEPS = 400
BLE_SEEDS = tuple(range(1, 10))
BLE_CLEAN_SEEDS = (10, 11)
# Maintain drills (TireDrillRun): devices 5 and 6.
DRILL_SEEDS = (19, 20)
DRILL_STEPS = 160
BLE_STEPS = 360

# The board's inputs and the reads (after the base enum, which ends at
# ec_core_parity's OP_BLE_ADV = 20).
OP_MEASURE, OP_WHEEL, OP_HOT, OP_EMPTY, OP_LEAK, OP_DATA, OP_PAGE = \
    range(21, 28)

ENUM = ["T_RX", "T_MSG", "T_STEP", "T_SLEEP", "T_WAKE", "T_POWER", "T_LOCK",
        "T_SENSOR", "T_CONFIRM", "T_BATTERY", "T_FAULT", "T_CLEAR_FAULTS",
        "T_PAIR", "T_FLASH", "T_OPEN_WINDOW", "T_CONNECT", "T_BLE_PAIR",
        "T_WRITE", "T_DISCONNECT", "T_FEATURE", "T_ADV", "T_MEASURE",
        "T_WHEEL", "T_HOT", "T_EMPTY", "T_LEAK", "T_DATA", "T_PAGE"]

# The periodic reading while the generator has it on (ms).
READ_MS = 2000

# Run flags (the C replay's configuration).
F_X_AUTH, F_LEVEL4, F_OPEN, F_BLE = 1, 2, 4, 8


def device_of(seed):
    """Every third seed of ec_core_parity's Run is calm (mostly messages):
    give those device 7, which has no Maintain to exercise."""
    return (7, 5, 6)[seed % 3]


def build(device, seed, **kw):
    """A reference tire whose RNG records its draws."""
    saved = A.random
    rec = P.Recorder(seed)

    class _R:
        @staticmethod
        def Random(_seed):
            return rec
    A.random = _R
    try:
        c = REF.build(DEVICES[device], clock=A.FakeClock(1000.0), seed=seed,
                      **kw)
    finally:
        A.random = saved
    return c, rec


class _Tire:
    """What a tire run adds to ec_core_parity's Run and BleRun."""

    def fields(self):
        r = self.rnd
        c = self.c
        p = int(c.pressure)

        def target():
            return r.choice((p + r.randrange(-60, 61), r.randrange(800, 7200),
                             r.randrange(1000, 7000, 7), 1500, 6000, 2000,
                             3000, 4000, 9000, p + 300, p - 300,
                             p + r.randrange(80, 700), p - r.randrange(80, 700),
                             p + r.randrange(80, 700), p - r.randrange(80, 700)))

        def param():
            pid = r.choice((16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27,
                            29, 29))
            values = {16: (400, 1000, 1500, 2000), 17: (5000, 6000, 7000,
                                                        9000),
                      18: (500, 1800, 2500), 19: (4500, 5500, 7000),
                      20: (0, 50, 100, 300), 21: (50, 100, 300),
                      22: (0, 10, 50, 200, 2000), 23: (0, 1, 2, 10),
                      24: (500, 2000, 0xFFFC), 25: (0, 5, 30),
                      26: (20, 50, 100), 27: (100, 1000, 40000),
                      29: (2500, 3500, 4100, 9000, 0xFFFF)}[pid]
            f = {"opcode": A.OP_SET_PARAMETER, "parameter": pid,
                 "value": r.choice(values),
                 "value_length": 1 if pid == 23 else 2}
            if pid == 29:
                f["index"] = r.randrange(0, 4)
            return f

        if c.mode == A.TIRE_MAINTAIN and c.target is None and \
                r.random() < 0.5:
            # a setpoint for Maintain to keep (within tolerance: set at once)
            return {"opcode": A.OP_TIRE_SET_PRESSURE,
                    "target": p + r.randrange(-40, 41)}
        clean = self.clean
        menu = [
            (5, lambda: {"opcode": A.OP_REQUEST_CONTROL,
                         "description_revision": 0xFF,
                         "battery": 90 if clean else r.choice((90, 5, 0xFF)),
                         "battery_status": 0}),
            (1, lambda: {"opcode": A.OP_RELEASE_CONTROL}),
            (26, lambda: {"opcode": A.OP_TIRE_SET_PRESSURE,
                          "target": target()}),
            (3, lambda: {"opcode": A.OP_TIRE_SET_PRESSURE,
                         "target": target(), "reason": r.choice((0x22, 0x10,
                                                                0x41))}),
            (3, lambda: {"opcode": A.OP_HOLD}),
            (2, lambda: {"opcode": A.OP_CANCEL}),
            (1, lambda: {"opcode": A.OP_STOP}),
            (5, lambda: {"opcode": A.OP_STEP,
                         "request_sequence": r.randrange(256),
                         "steps": r.choice((1, -1, 1, -1, 2, -2))}),
            (3, lambda: {"opcode": A.OP_APPLY_PRESET,
                         "preset": r.choice((0, 1, 2, 3, 9))}),
            (6, lambda: {"opcode": A.OP_SET_MODE,
                         "mode": r.choice((0, 1, 1, 1) if clean else
                                          (0, 1, 1, 1, 1, 3, 2))}),
            (7, param),
            (2, lambda: {"opcode": A.OP_GET_PARAMETER,
                         "parameter": r.randrange(14, 31)}),
            (1, lambda: {"opcode": A.OP_GET_PARAMETER, "parameter": 29,
                         "index": r.randrange(0, 4)}),
            (1, lambda: {"opcode": A.OP_GET_DESCRIPTOR,
                         "parameter": r.choice((16, 22, 27, 29))}),
            (0 if clean else 1, lambda: {"opcode": A.OP_LOCK}),
            (0 if clean else 1, lambda: {"opcode": A.OP_UNLOCK}),
            (5, lambda: {"opcode": A.OP_CLEAR_FAULT}),
            (0 if clean else 1, lambda: {"opcode": A.OP_SET_PARAMETER,
                                         "parameter": 1,
                         "value": r.choice((0, 30, 600)),
                         "value_length": 2}),
        ]
        total = sum(w for w, _ in menu)
        pick = r.randrange(total)
        for w, f in menu:
            if pick < w:
                return f()
            pick -= w
        raise AssertionError

    def request(self):
        r = self.rnd
        if r.random() < 0.15:
            fields = {"command_type": A.REQ_RECORDS, "operand": 0,
                      "racp_opcode": 1, "operator": r.choice((1, 5, 6)),
                      "times": 1, "acknowledged": 0, "filter_type": 1}
        else:
            page = r.choice((48, 49, 50, 51, 52, 53, 57, 1, 2, 3, 4, 5, 33))
            fields = {"command_type": A.REQ_DATA_PAGE, "serial": 0xFFFF,
                      "descriptor_1": r.choice((r.randrange(0, 12),
                                                r.randrange(16, 30))),
                      "descriptor_2": r.choice((0, 1, 2, 0xFF)),
                      "times": r.randrange(1, 3), "acknowledged": 0,
                      "page": page}
        self.rx(A.encode_page(0, fields, page=A.PAGE_REQUEST))

    def board(self):
        """One of the board's inputs, or a read."""
        r = self.rnd
        c = self.c
        pick = r.randrange(12)
        if self.clean and r.random() < 0.5:
            pick = 11
        if pick <= 2:
            p = int(round(c.pressure)) + r.choice((0, 0, -30, 45, -200))
            p = max(0, p)
            c.measure(p)
            self.emit(OP_MEASURE, 1, p.to_bytes(4, "little", signed=True))
        elif pick == 3:
            if r.random() < (0.03 if self.clean else 0.25):
                c.measure(valid=False)
                self.emit(OP_MEASURE, 0, (-1).to_bytes(4, "little",
                                                      signed=True))
            else:
                c.measure()
                self.emit(OP_MEASURE, 1, (-1).to_bytes(4, "little",
                                                      signed=True))
        elif pick == 4:
            v = r.choice((0, 20, 30, 45))
            c.set_wheel_speed(v)
            self.emit(OP_WHEEL, v)
        elif pick == 5:
            v = r.random() < (0.03 if self.clean else 0.4)
            c.too_hot = v
            self.emit(OP_HOT, int(v))
        elif pick == 6:
            v = r.random() < (0.03 if self.clean else 0.3)
            c.reservoir_empty = v
            self.emit(OP_EMPTY, int(v))
        elif pick == 7:
            # 1.67 hPa/s is parameter 27's default threshold (1000 in
            # 0.1 hPa/min): a clean run stays under it
            x10 = r.choice((0, 0, 0, 5, 10, 15) if self.clean else
                           (0, 0, 0, 0, 0, 0, 5, 20, 100, 100, 1500, 2500)) \
                if r.random() < 0.6 else 0
            c.leak_rate = x10 / 10.0
            self.emit(OP_LEAK, 0, x10.to_bytes(4, "little", signed=True))
        elif pick == 8:
            self.emit(OP_DATA, 0, b"", c.data_value())
        elif pick >= 10 and c.mode == A.TIRE_MAINTAIN and \
                c.target is not None:
            # drift below a Maintain setpoint: a top-up's chance
            p = max(0, int(c.target) - r.choice((60, 120, 300)))
            c.measure(p)
            self.emit(OP_MEASURE, 1, p.to_bytes(4, "little", signed=True))
        else:
            page = r.choice((1, 2, 3, 4))
            got = c.kind_page(page)
            self.emit(OP_PAGE, page, b"", got if got is not None else b"")

    def local(self):
        """The board's inputs, or ec_core_parity's local events without
        lock_now (a reference tire has no lock to undo it, so one lock
        would block every change for the rest of the run), with faults
        rarer than their clearing and the periodic reading switched on and
        off."""
        r = self.rnd
        c = self.c
        if self.clean:
            if r.random() < 0.8:
                return self.board()
            return self.advance(r.choice((5, 40, 600, 3000)))
        if r.random() < 0.55:
            return self.board()
        pick = r.randrange(10)
        if pick == 0:
            self.reading = not self.reading     # the generator's own switch
        elif pick == 1:
            v = r.choice((None, True, False))
            c.set_sensor(v)
            self.emit(P.OP_SENSOR, {None: 0xFF, True: 1, False: 0}[v])
        elif pick == 2:
            c.confirm_stationary()
            self.emit(P.OP_CONFIRM)
        elif pick == 3:
            v = r.choice((80, 80, 80, 80, 9, 50))
            c.set_battery(v)
            self.emit(P.OP_BATTERY, v)
        elif pick == 4:
            if r.random() < 0.15:
                sev, part, fail = (r.randrange(3), r.randrange(4),
                                   r.randrange(4))
                c.raise_fault(severity=sev, part=part, failure=fail)
                self.emit(P.OP_FAULT, 0, bytes([sev, part, fail]))
        elif pick == 5:
            c.clear_faults()
            self.emit(P.OP_CLEAR_FAULTS)
        elif pick == 6:
            c.sleep()
            self.emit(P.OP_SLEEP)
            self.advance(r.choice((100, 2000)))
            ret = r.random() < 0.7
            c.wake(retained=ret)
            self.emit(P.OP_WAKE, int(ret))
        elif pick == 7 and r.random() < 0.3:
            cause = r.randrange(3)
            c.power_loss(cause)
            self.emit(P.OP_POWER, cause)
        else:
            self.advance(r.choice((5, 40, 600, 3000)))

    def message(self):
        """ec_core_parity's message, and now and then one of the board's
        inputs (the base run gives local events too few turns for a
        tire's pressure to move)."""
        P.Run.message(self)
        if self.rnd.random() < 0.15:
            self.board()

    def advance(self, ms):
        """ec_core_parity's advance, with the reference script's reading
        (tools/ec_reference.py _tire) every READ_MS while it is on."""
        c = self.c
        end = c.now + ms
        while c.now < end:
            c.clock.advance(min(P.TICK_MS, end - c.now))
            c.tick()
            if self.reading and c.now >= self.next_read:
                self.next_read = c.now + READ_MS
                c.measure()
                self.emit(OP_MEASURE, 1, (-1).to_bytes(4, "little",
                                                      signed=True))
        self.emit(P.OP_STEP, int(ms))


class TireRun(_Tire, P.Run):
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(3000 + seed)
        self.clean = seed in CLEAN_SEEDS
        self.x_auth = seed % 2 == 0
        self.device = device_of(seed)
        self.flags = F_X_AUTH if self.x_auth else 0
        self.c, self.rec = build(self.device, seed,
                                 section28=S28.ComponentSection28(
                                     x_auth=self.x_auth))
        self.ops = []
        self.ctl = []
        self.steps = steps
        self.reading = True
        self.next_read = 0.0

    def emit(self, op, a=0, data=b"", expect=b""):
        self.ops.append((op, int(self.c.now), a, bytes(data), bytes(expect),
                         b""))


class TireDrillRun(TireRun):
    """A directed RadiANT run for Maintain (5.7) and its guards: one
    controller in control sets a setpoint, takes Maintain, and the tire
    drifts below it again and again, with the board's guards (heat, an
    empty reservoir, wheel speed, a failing sensor), HOLD, CANCEL and
    STEP between, and page 33 and the tire pages read as it goes. The
    random runs reach a Maintain top-up too seldom to compare one."""

    def __init__(self, seed, steps):
        super().__init__(seed, steps)
        self.clean = True

    def send(self, fields):
        self.rx(self.burst(self.ctl[0], fields))

    def run(self):
        r = self.rnd
        c = self.c
        self.pair(A.ROLE_RIDER)
        self.pair(A.ROLE_HEAD_UNIT)
        self.message()
        self.send({"opcode": A.OP_REQUEST_CONTROL, "description_revision":
                   0xFF, "battery": 90, "battery_status": 0})
        self.message()
        c.set_wheel_speed(45)
        self.emit(OP_WHEEL, 45)
        for _ in range(self.steps):
            if c.mode != A.TIRE_MAINTAIN or c.target is None:
                if c.faults:
                    c.clear_faults()
                    self.emit(P.OP_CLEAR_FAULTS)
                p = int(round(c.pressure))
                self.send({"opcode": A.OP_TIRE_SET_PRESSURE,
                           "target": p + r.randrange(-40, 41)})
                self.send({"opcode": A.OP_SET_MODE,
                           "mode": A.TIRE_MAINTAIN})
            roll = r.random()
            if roll < 0.25 and c.target is not None:
                p = max(0, int(c.target) - r.choice((30, 60, 120, 300)))
                c.measure(p)
                self.emit(OP_MEASURE, 1, p.to_bytes(4, "little",
                                                    signed=True))
            elif roll < 0.55:
                for _ in range(r.randrange(1, 12)):
                    self.message()
            elif roll < 0.65:
                self.board()
            elif roll < 0.72:
                self.request()
            elif roll < 0.80:
                self.send(r.choice((
                    {"opcode": A.OP_HOLD}, {"opcode": A.OP_CANCEL},
                    {"opcode": A.OP_STEP, "request_sequence":
                     r.randrange(256), "steps": r.choice((1, -1))},
                    {"opcode": A.OP_SET_MODE, "mode": A.MODE_MANUAL},
                    {"opcode": A.OP_CLEAR_FAULT})))
            elif roll < 0.86:
                v = r.random() < 0.5
                if r.random() < 0.5:
                    c.too_hot = v
                    self.emit(OP_HOT, int(v))
                else:
                    c.reservoir_empty = v
                    self.emit(OP_EMPTY, int(v))
            elif roll < 0.90:
                v = r.choice((0, 20, 45))
                c.set_wheel_speed(v)
                self.emit(OP_WHEEL, v)
            elif roll < 0.93:
                c.measure(valid=False)
                self.emit(OP_MEASURE, 0, (-1).to_bytes(4, "little",
                                                      signed=True))
            elif roll < 0.96:
                v = r.choice((80, 80, 9))
                c.set_battery(v)
                self.emit(P.OP_BATTERY, v)
            else:
                self.advance(r.choice((40, 600, 3000)))
        return self


class TireBleRun(_Tire, P.BleRun):
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(4000 + seed)
        self.clean = seed in BLE_CLEAN_SEEDS
        self.flags = P.ble_flags(seed) | F_BLE
        self.x_auth = bool(self.flags & F_X_AUTH)
        self.device = device_of(seed)
        kw = {}
        if self.flags & F_OPEN:
            kw.update(policy=A.POLICY_OPEN, open_role=A.ROLE_HEAD_UNIT)
        self.c, self.rec = build(self.device, seed,
                                 ble_level4=bool(self.flags & F_LEVEL4),
                                 section28=S28.ComponentSection28(
                                     x_auth=self.x_auth), **kw)
        self.ops = []
        self.ctl = []
        self.steps = steps
        self.reading = True
        self.next_read = 0.0
        self.seen = len(self.c.ble_out)
        self.addr_of = {}
        self.links = {}
        self.seq = {}
        self.ble_ids = []
        self.fresh = 0


def c_bytes(data):
    return ", ".join("0x%02X" % b for b in data)


HEAD = [
    "/* SPDX-License-Identifier: Apache-2.0 */",
]

STRUCTS = [
    "#include <stdint.h>",
    "",
    "#ifndef TIRE_STEP_DEFINED",
    "#define TIRE_STEP_DEFINED",
    "enum tire_op {",
    "\t" + ", ".join(ENUM[:8]) + ",",
    "\t" + ", ".join(ENUM[8:15]) + ",",
    "\t" + ", ".join(ENUM[15:22]) + ",",
    "\t" + ", ".join(ENUM[22:]) + ",",
    "};",
    "",
    "#define TF_X_AUTH %d" % F_X_AUTH,
    "#define TF_LEVEL4 %d" % F_LEVEL4,
    "#define TF_OPEN   %d" % F_OPEN,
    "#define TF_BLE    %d" % F_BLE,
    "",
    "/* `ble`: what the model sent on BLE during the step, each value as",
    " * link (0xFF every subscriber), enum radiant_ble_ecomp_chr, length,",
    " * the bytes (BLE runs only). */",
    "struct tire_step {",
    "\tuint8_t op;",
    "\tuint8_t a;",
    "\tuint8_t n;",
    "\tuint8_t m;",
    "\tuint16_t nb;",
    "\tint32_t t;",
    "\tconst uint8_t *data;",
    "\tconst uint8_t *expect;",
    "\tconst uint8_t *ble;",
    "};",
    "",
    "struct tire_draw {",
    "\tuint8_t bits;",
    "\tuint32_t value;",
    "};",
    "",
    "struct tire_run {",
    "\tconst char *name;",
    "\tuint32_t seed;",
    "\tuint8_t device;",
    "\tuint8_t flags;",
    "\tuint16_t devnum;",
    "\tuint16_t nsteps;",
    "\tuint16_t ndraws;",
    "\tconst struct tire_step *steps;",
    "\tconst struct tire_draw *draws;",
    "};",
    "#endif",
    "",
]


class Header:
    def __init__(self, guard, gen, prefix):
        self.lines = HEAD + [
            "/* Generated by tools/ec_tire_parity.py%s - do not edit. */" % gen,
            "#ifndef %s" % guard, "#define %s" % guard, ""] + STRUCTS
        self.guard = guard
        self.pool = {}
        self.prefix = prefix
        self.table = []

    def blob(self, data):
        if not data:
            return "NULL"
        key = bytes(data)
        if key not in self.pool:
            name = "%sb%d" % (self.prefix, len(self.pool))
            self.pool[key] = name
            self.lines.append("static const uint8_t %s[] = { %s };"
                              % (name, c_bytes(key)))
        return self.pool[key]

    def run(self, name, seed, device, flags, devnum, ops, draws):
        k = len(self.table)
        rows = []
        for op, t, a, data, expect, ble in ops:
            rows.append("\t{ %d, %d, %d, %d, %d, %d, %s, %s, %s }," % (
                op, a & 0xFF, len(data), len(expect), len(ble), t,
                self.blob(data), self.blob(expect), self.blob(ble)))
        self.lines.append("static const struct tire_step %ss%d[] = {"
                          % (self.prefix, k))
        self.lines.extend(rows)
        self.lines.append("};")
        self.lines.append("static const struct tire_draw %sd%d[] = {"
                          % (self.prefix, k))
        for bits, v in draws:
            self.lines.append("\t{ %d, 0x%XU }," % (bits, v))
        if not draws:
            self.lines.append("\t{ 0, 0 },")
        self.lines.append("};")
        self.table.append('\t{ "%s", %d, %d, %d, 0x%04X, %d, %d, %ss%d, '
                          '%sd%d },' % (name.replace('"', "'"), seed, device,
                                        flags, devnum, len(ops), len(draws),
                                        self.prefix, k, self.prefix, k))

    def text(self, table_name, count_name):
        self.lines += ["", "static const struct tire_run %s[] = {"
                       % table_name] + self.table + [
            "};", "", "#define %s %d" % (count_name, len(self.table)), "",
            "#endif /* %s */" % self.guard]
        return "\n".join(self.lines) + "\n"


def corpus_header():
    h = Header("TIRE_PARITY_CORPUS_H_", "", "tp")
    for seed in SEEDS + CLEAN_SEEDS:
        run = TireRun(seed, STEPS).run()
        h.run("radiant seed %d" % seed, seed, run.device, run.flags,
              run.c.devnum, run.ops, run.rec.draws)
    for seed in DRILL_SEEDS:
        run = TireDrillRun(seed, DRILL_STEPS).run()
        h.run("drill seed %d" % seed, seed, run.device, run.flags,
              run.c.devnum, run.ops, run.rec.draws)
    for seed in BLE_SEEDS + BLE_CLEAN_SEEDS:
        run = TireBleRun(seed, BLE_STEPS).run()
        h.run("ble seed %d" % seed, seed, run.device, run.flags,
              run.c.devnum, run.ops, run.rec.draws)
    return h.text("tire_runs", "TIRE_RUNS")


def vectors_header():
    doc = json.loads((REPO / "tests" / "vectors" / "ecomp" /
                      "tire.json").read_text(encoding="utf-8"))
    L = HEAD + [
        "/* Generated by tools/ec_tire_parity.py from",
        " * tests/vectors/ecomp/tire.json and the reference model - do not",
        " * edit. */",
        "#ifndef TIRE_VECTORS_H_",
        "#define TIRE_VECTORS_H_",
        "",
        "#include <stdint.h>",
        "",
        "/* A page vector: the page, its bytes, and its fields in the order",
        " * of struct radiant_act_tire_p<page> (radiant_act_tire.h). */",
        "struct tv_page {",
        "\tconst char *name;",
        "\tuint8_t page;",
        "\tuint8_t hex[8];",
        "\tint32_t f[9];",
        "};",
        "",
        "/* A Control Point vector: the body and its fields. */",
        "struct tv_cp {",
        "\tconst char *name;",
        "\tuint8_t n;",
        "\tuint8_t hex[8];",
        "\tuint8_t opcode;",
        "\tint32_t target;",
        "\tint16_t reason;      /* -1 absent */",
        "};",
        "",
        "/* A reference device's declaration records (model). */",
        "struct tv_decl {",
        "\tuint8_t device;",
        "\tuint8_t n;",
        "\tuint8_t hex[8][8];",
        "\tuint32_t features;",
        "};",
        "",
        "/* Tire Data from its fields (model's encode_data). */",
        "struct tv_data {",
        "\tconst char *name;",
        "\tint32_t f[14];",
        "\tuint8_t n;",
        "\tuint8_t hex[24];",
        "};",
        "",
    ]
    order = {1: ["seq", "activity", "pressure", "target", "validity",
                 "target_set", "fault", "locked", "mode"],
             2: ["seq", "source", "verified", "verified_age", "last_state",
                 "last_slot", "limits_set", "measurement_age"],
             3: ["seq", "floor", "ceiling", "tolerance"],
             4: ["seq", "level", "reservoir_pressure", "cartridges",
                 "capacity"]}
    pages, cps = [], []
    for v in doc["vectors"]:
        b = bytes.fromhex(v["hex"])
        if "page" in v:
            f = [v["fields"][k] for k in order[v["page"]]]
            pages.append('\t{ "%s", %d, { %s }, { %s } },' % (
                v["name"], v["page"], c_bytes(b), ", ".join(map(str, f))))
        elif v.get("gatt") == "Control Point":
            fl = v["fields"]
            cps.append('\t{ "%s", %d, { %s }, %d, %d, %d },' % (
                v["name"], len(b), c_bytes(b), fl["opcode"], fl["target"],
                fl.get("reason", -1)))
    # page 4 and the model's own page vectors for the reference devices
    extra = []
    c, _ = build(5, 1)
    c.reservoir.update(level=37, reservoir_pressure=1234, cartridges=2,
                       capacity=480)
    raw = c.kind_page(4)
    f = A.decode_page(A.KIND_TIRE, raw)
    extra.append('\t{ "page 4: reservoir 37 %%, 12.34 bar, 2 cartridges", 4, '
                 '{ %s }, { %s } },' % (c_bytes(raw), ", ".join(
                     str(f[k]) for k in order[4])))
    L.append("static const struct tv_page tv_pages[] = {")
    L += pages + extra
    L.append("};")
    L.append("")
    L.append("static const struct tv_cp tv_cps[] = {")
    L += cps
    L.append("};")
    L.append("")
    L.append("static const struct tv_decl tv_decls[] = {")
    for dev in (5, 6, 7):
        c, _ = build(dev, 1)
        recs = [r for r in c.declarations() if r[1] >= 16]
        L.append("\t{ %d, %d, { %s }, 0x%08XU }," % (
            dev, len(recs), ", ".join("{ %s }" % c_bytes(r) for r in recs),
            c.features))
    L.append("};")
    L.append("")
    names = ["flags", "activity", "pressure", "target", "status", "source",
             "verified", "verified_age", "last_procedure", "limits",
             "measurement_age", "floor", "ceiling", "tolerance"]
    rnd = random.Random(55)
    L.append("static const struct tv_data tv_datas[] = {")
    for dev in (5, 6, 7):
        c, _ = build(dev, 1)
        value = c.data_value()
        fields = A.decode_data("Tire Data", value)
        L.append('\t{ "device %d at rest", { %s }, %d, { %s } },' % (
            dev, ", ".join(str(fields[k]) for k in names), len(value),
            c_bytes(value)))
    for i in range(4):
        fields = {"flags": 0, "activity": rnd.randrange(16),
                  "pressure": rnd.randrange(0x10000),
                  "target": rnd.randrange(0x10000), "status": rnd.randrange(256),
                  "source": rnd.randrange(16),
                  "verified": rnd.randrange(0x10000),
                  "verified_age": rnd.randrange(256),
                  "last_procedure": rnd.randrange(256),
                  "limits": rnd.randrange(2),
                  "measurement_age": rnd.randrange(256),
                  "floor": rnd.randrange(0x10000),
                  "ceiling": rnd.randrange(0x10000),
                  "tolerance": rnd.randrange(0x10000)}
        value = A.encode_data("Tire Data", fields)
        L.append('\t{ "random %d", { %s }, %d, { %s } },' % (
            i, ", ".join(str(fields[k]) for k in names), len(value),
            c_bytes(value)))
    L.append("};")
    L.append("")
    L.append("#endif /* TIRE_VECTORS_H_ */")
    return "\n".join(L) + "\n"


OUTPUTS = ((OUT, corpus_header), (OUT_VEC, vectors_header))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--print", action="store_true",
                    help="print one run's transcript")
    ap.add_argument("--ble", action="store_true", help="with --print")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--steps", type=int, default=STEPS)
    args = ap.parse_args(argv)
    if args.print:
        run = (TireBleRun if args.ble else TireRun)(args.seed,
                                                     args.steps).run()
        for op, t, a, data, expect, ble in run.ops:
            print(t, ENUM[op], a, data.hex().upper(), expect.hex().upper(),
                  ble.hex().upper())
        return 0
    bad = 0
    for path, fn in OUTPUTS:
        text = fn()
        if args.check:
            have = path.read_text(encoding="utf-8").replace("\r\n", "\n") \
                if path.exists() else None
            if have != text:
                print("%s is stale: run tools/ec_tire_parity.py" % path)
                bad = 1
            continue
        path.parent.mkdir(parents=True, exist_ok=True)
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        print("%s written" % path)
    return bad


if __name__ == "__main__":
    sys.exit(main())
