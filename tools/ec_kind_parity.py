#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Randomized, seedable parity between a Phase 4 kind in C and its class in
the reference model (tools/ant_component.py), on both bindings. Today: the
fan (radiant/src/profiles/radiant_act_fan.c, class Fan) and the tire
(radiant/src/profiles/radiant_act_tire.c, class Tire; its section below).

    python tools/ec_kind_parity.py                 write the corpus headers
    python tools/ec_kind_parity.py --check         fail if one is stale
    python tools/ec_kind_parity.py --seed 3 --print [--ble] [--kind tire]

The machinery is tools/ec_core_parity.py's (Run, BleRun: the transcript of
every frame, time step, local action, random draw and message); this file
swaps its ParityKind for the kind, gives each seed one of the kind's
configurations (VARIANTS), adds the kind's commands to the menu, and adds
the kind's local actions as transcript operations:

- OP_KIND_LOCAL: the fan's own controls, Fan.local_speed(target) (rank of
  the rider remote: an override);
- OP_KIND_AUTO: an automatic change, Fan.automatic_change(target, reason)
  (taken or refused, the result recorded);
- OP_KIND_DATA: the Fan Data value (BLE 0x0180) read, compared whole.

The headers are radiant/tests/fan/src/fan_parity_corpus.h (RadiANT: the
core and the fan) and fan_ble_parity_corpus.h (the BLE binding on top),
replayed by radiant/tests/fan's test_fan_parity.c.

What a fan run exercises beyond the core's runs: SET_SPEED (MOVE_TO) with
targets that round (stepped and floored fans), out of range (101, 150),
STEP up and down by 1-3 with the ends, STOP, CANCEL mid-spin,
SET_OSCILLATION (on, off, out of range, and refused on a fan without bit
16), SET_MODE (automatic, service, unsupported modes), the step-size
parameter (in and out of range) and the override timeout, the fan's own
controls and its automation, low battery, faults, communication loss with
*stop after T* (variants 0 and 3), the spin model's float speed through
completion, and Fan Data.

Not covered: mains variants. The core still declares a mains component's
power source as 0xFF where the model (and actuator section 21) says 2; the
Phase 3 fix-up corrects the core, and MAINS_VARIANTS turns them on then.
"""

from __future__ import annotations

import argparse
import importlib.util
import random
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
OUT = REPO / "radiant" / "tests" / "fan" / "src" / "fan_parity_corpus.h"
BLE_OUT = REPO / "radiant" / "tests" / "fan" / "src" / \
    "fan_ble_parity_corpus.h"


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

OP_KIND_LOCAL, OP_KIND_AUTO, OP_KIND_DATA = 21, 22, 23

SEEDS = tuple(range(1, 13))
STEPS = 260
BLE_SEEDS = tuple(range(1, 9))
BLE_STEPS = 240

# The fan as built, one per seed (seed % len). The C replay builds the same
# fan from the run's row.
VARIANTS = (
    # the reference three-speed fan, open loop, stop after T (here 20 s)
    dict(steps=3, lowest=0xFD, spin_up_ms=3000, spin_down_ms=5000,
         feedback=0, oscillation=False, battery=80, low_battery=10,
         comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=20),
    # a continuous fan with a tachometer, lowest 20 %
    dict(steps=0, lowest=20, spin_up_ms=3000, spin_down_ms=5000,
         feedback=2, oscillation=True, battery=80, low_battery=10,
         comm_loss=A.COMM_HOLD, comm_loss_t_s=30),
    # five speeds, estimated, a battery near its threshold
    dict(steps=5, lowest=0xFD, spin_up_ms=1500, spin_down_ms=4000,
         feedback=1, oscillation=True, battery=12, low_battery=15,
         comm_loss=A.COMM_HOLD, comm_loss_t_s=30),
    # a quick continuous fan, lowest 10 %, stop after 5 s
    dict(steps=0, lowest=10, spin_up_ms=800, spin_down_ms=1200,
         feedback=0, oscillation=True, battery=80, low_battery=10,
         comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=5),
)
MAINS_VARIANTS = ()        # see the module docstring


def variant(seed):
    return VARIANTS[seed % len(VARIANTS)]


def _recorded(seed, build):
    saved = A.random
    rec = P.Recorder(seed)

    class _R:
        @staticmethod
        def Random(_seed):
            return rec
    A.random = _R
    try:
        c = build()
    finally:
        A.random = saved
    return c, rec


def make_fan(seed, x_auth, **extra):
    v = variant(seed)
    return _recorded(seed, lambda: A.Fan(
        clock=A.FakeClock(1000.0), seed=seed,
        section28=S28.ComponentSection28(x_auth=x_auth), **v, **extra))


class FanMenu:
    """The fan's commands and local actions, mixed into Run and BleRun."""

    def fields(self):
        r = self.rnd
        menu = [
            (6, lambda: {"opcode": A.OP_REQUEST_CONTROL,
                         "description_revision": 0xFF,
                         "battery": r.choice((90, 5, 0xFF)),
                         "battery_status": 0}),
            (2, lambda: {"opcode": A.OP_RELEASE_CONTROL}),
            (12, lambda: {"opcode": A.OP_MOVE_TO, "target": r.choice(
                (0, 1, 9, 10, 20, 33, 34, 50, 66, 67, 99, 100, 101, 150))}),
            (6, lambda: {"opcode": A.OP_STEP,
                         "request_sequence": r.randrange(256),
                         "steps": r.choice((-3, -2, -1, -1, 1, 1, 2, 3))}),
            (3, lambda: {"opcode": A.OP_STOP}),
            (2, lambda: {"opcode": A.OP_CANCEL}),
            (2, lambda: {"opcode": A.OP_FAN_SET_OSCILLATION,
                         "on": r.choice((0, 1, 1, 2))}),
            (3, lambda: {"opcode": A.OP_SET_MODE,
                         "mode": r.choice((0, 1, 1, 3, 4))}),
            (2, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 16,
                         "value": r.choice((0, 1, 10, 25, 100, 101)),
                         "value_length": 1}),
            (1, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 1,
                         "value": r.choice((0, 2, 600)),
                         "value_length": 2}),
            (1, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 3,
                         "value": r.randrange(0, 3), "value_length": 1}),
            (2, lambda: {"opcode": A.OP_GET_PARAMETER,
                         "parameter": r.choice((1, 2, 3, 16, 17))}),
            (1, lambda: {"opcode": A.OP_CLEAR_FAULT}),
            (1, lambda: {"opcode": A.OP_DESCRIBE,
                         "record": r.randrange(0, 9), "b1": 1, "b2": 9,
                         "b3": 0xFF, "b4": 0, "b5": 1, "b6": 0}),
            (1, lambda: {"opcode": A.OP_LOCK}),
            (1, lambda: {"opcode": A.OP_TOGGLE,
                         "request_sequence": r.randrange(256)}),
            (1, lambda: {"opcode": A.OP_SET_POSITION, "semantic": 1}),
        ]
        total = sum(w for w, _ in menu)
        pick = r.randrange(total)
        for w, f in menu:
            if pick < w:
                return f()
            pick -= w
        raise AssertionError

    def local(self):
        r = self.rnd
        c = self.c
        pick = r.randrange(4)
        if pick == 0:
            target = r.choice((0, 10, 33, 50, 67, 100))
            c.local_speed(target)
            self.emit(OP_KIND_LOCAL, target)
        elif pick == 1:
            target = r.choice((0, 15, 40, 80, 100))
            reason = r.choice((A.DR_HEART_RATE, A.DR_POWER, A.DR_SPEED))
            ok = c.automatic_change(target, reason)
            self.emit(OP_KIND_AUTO, target, bytes([reason]),
                      bytes([int(bool(ok))]))
        elif pick == 2:
            self.emit(OP_KIND_DATA, 0, b"", c.data_value())
        else:
            super().local()


class FanRun(FanMenu, P.Run):
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(3000 + seed)
        self.x_auth = seed % 2 == 0
        self.c, self.rec = make_fan(seed, self.x_auth)
        self.ops = []
        self.ctl = []
        self.steps = steps


class FanBleRun(FanMenu, P.BleRun):
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(4000 + seed)
        self.flags = P.ble_flags(seed)
        self.x_auth = bool(self.flags & P.F_X_AUTH)
        kw = {"ble_level4": bool(self.flags & P.F_LEVEL4)}
        if self.flags & P.F_OPEN:
            kw.update(policy=A.POLICY_OPEN, open_role=A.ROLE_HEAD_UNIT)
        self.c, self.rec = make_fan(seed, self.x_auth, **kw)
        self.ops = []
        self.ctl = []
        self.steps = steps
        self.seen = len(self.c.ble_out)
        self.addr_of = {}
        self.links = {}
        self.seq = {}
        self.ble_ids = []
        self.fresh = 0


# --------------------------------------------------------------------------
# The headers
# --------------------------------------------------------------------------

def _variant_rows():
    rows = []
    for v in VARIANTS:
        rows.append("\t{ %d, %d, %d, %d, %d, %d, %d, %d, %d, %d }," % (
            v["steps"], v["lowest"], v["spin_up_ms"], v["spin_down_ms"],
            v["feedback"], int(v["oscillation"]),
            v["battery"] if v["battery"] is not None else 0xFF,
            v["low_battery"], v["comm_loss"], v["comm_loss_t_s"]))
    return rows


COMMON = [
    "struct fan_variant {",
    "\tuint8_t steps;",
    "\tuint8_t lowest;",
    "\tuint16_t spin_up_ms;",
    "\tuint16_t spin_down_ms;",
    "\tuint8_t feedback;",
    "\tuint8_t oscillation;",
    "\tuint8_t battery;      /* 0xFF mains */",
    "\tuint8_t low_battery;",
    "\tuint8_t comm_loss;",
    "\tuint16_t comm_loss_t_s;",
    "};",
    "",
]


def header(seeds=SEEDS, steps=STEPS, ble=False):
    guard = "FAN_BLE_PARITY_CORPUS_H_" if ble else "FAN_PARITY_CORPUS_H_"
    pre = "fb" if ble else "fp"
    lines = [
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/* Generated by tools/ec_kind_parity.py%s - do not edit. The" % (
            " --ble" if ble else ""),
        " * reference model's fan transcripts for test_fan_parity.c. */",
        "#ifndef %s" % guard,
        "#define %s" % guard,
        "",
        "#include <stdint.h>",
        "",
        "#include \"fan_parity_types.h\"",
        "",
    ]
    if not ble:
        lines.append("static const struct fan_variant fan_variants[] = {")
        lines.extend(_variant_rows())
        lines.append("};")
        lines.append("#define FAN_VARIANTS %d" % len(VARIANTS))
        lines.append("")
    table = []
    pool = {}

    def blob(data):
        if not data:
            return "NULL"
        key = bytes(data)
        if key not in pool:
            name = "%sb%d" % (pre, len(pool))
            pool[key] = name
            lines.append("static const uint8_t %s[] = { %s };"
                         % (name, P.c_bytes(key)))
        return pool[key]

    cls = FanBleRun if ble else FanRun
    for seed in seeds:
        run = cls(seed, steps).run()
        rows = []
        for op in run.ops:
            if ble:
                o, t, a, data, expect, bl = op
            else:
                (o, t, a, data, expect), bl = op, b""
            rows.append("\t{ %d, %d, %d, %d, %d, %d, %s, %s, %s }," % (
                o, a & 0xFF, len(data), len(expect), len(bl), t,
                blob(data), blob(expect), blob(bl)))
        lines.append("static const struct fan_step %ss%d[] = {" % (pre, seed))
        lines.extend(rows)
        lines.append("};")
        lines.append("static const struct fan_draw %sd%d[] = {" % (pre, seed))
        for bits, v in run.rec.draws:
            lines.append("\t{ %d, 0x%XU }," % (bits, v))
        if not run.rec.draws:
            lines.append("\t{ 0, 0 },")
        lines.append("};")
        flags = run.flags if ble else (P.F_X_AUTH if run.x_auth else 0)
        table.append("\t{ %d, %d, %d, %d, %d, %ss%d, %sd%d }," % (
            seed, flags, seed % len(VARIANTS), len(run.ops),
            len(run.rec.draws), pre, seed, pre, seed))
    lines.append("")
    name = "fan_ble_runs" if ble else "fan_runs"
    lines.append("static const struct fan_run %s[] = {" % name)
    lines.extend(table)
    lines.append("};")
    lines.append("")
    lines.append("#define %s %d" % ("FAN_BLE_RUNS" if ble else "FAN_RUNS",
                                    len(table)))
    lines.append("")
    lines.append("#endif /* %s */" % guard)
    return "\n".join(lines) + "\n"


TYPES = REPO / "radiant" / "tests" / "fan" / "src" / "fan_parity_types.h"


def types_header():
    return "\n".join([
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/* Generated by tools/ec_kind_parity.py - do not edit. The types",
        " * of the fan transcripts (fan_parity_corpus.h, fan_ble_parity_",
        " * corpus.h). */",
        "#ifndef FAN_PARITY_TYPES_H_",
        "#define FAN_PARITY_TYPES_H_",
        "",
        "#include <stdint.h>",
        "",
        "/* tools/ec_core_parity.py's operations, then the kind's. */",
        "enum fan_parity_op {",
        "\tF_RX, F_MSG, F_STEP, F_SLEEP, F_WAKE, F_POWER, F_LOCK, F_SENSOR,",
        "\tF_CONFIRM, F_BATTERY, F_FAULT, F_CLEAR_FAULTS, F_PAIR, F_FLASH,",
        "\tF_OPEN_WINDOW, F_CONNECT, F_BLE_PAIR, F_WRITE, F_DISCONNECT,",
        "\tF_FEATURE, F_ADV, F_KIND_LOCAL, F_KIND_AUTO, F_KIND_DATA,",
        "};",
        "",
        "#define FF_X_AUTH %d" % P.F_X_AUTH,
        "#define FF_LEVEL4 %d" % P.F_LEVEL4,
        "#define FF_OPEN   %d" % P.F_OPEN,
        "",
    ] + COMMON + [
        "/* `ble`: what the model sent on BLE during the step, each value as",
        " * link (0xFF every subscriber), enum radiant_ble_ecomp_chr, length,",
        " * the bytes (BLE runs only). */",
        "struct fan_step {",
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
        "struct fan_draw {",
        "\tuint8_t bits;",
        "\tuint32_t value;",
        "};",
        "",
        "struct fan_run {",
        "\tuint32_t seed;",
        "\tuint8_t flags;",
        "\tuint8_t variant;",
        "\tuint16_t nsteps;",
        "\tuint16_t ndraws;",
        "\tconst struct fan_step *steps;",
        "\tconst struct fan_draw *draws;",
        "};",
        "",
        "#endif /* FAN_PARITY_TYPES_H_ */",
    ]) + "\n"


# --------------------------------------------------------------------------
# The tire (future-components section 5, radiant_act_tire.c, class Tire)
# --------------------------------------------------------------------------
#
# Reference devices 5-7 (section 6, tools/ec_reference.py), one per seed;
# the tire's commands and the board's inputs (readings, wheel speed, heat,
# an empty reservoir, leaks) as transcript operations; page and Tire Data
# reads compared whole. One header, radiant/tests/act_tire/src/
# tire_parity_corpus.h, holds the RadiANT runs, the clean runs, the
# Maintain drills and the BLE runs (flag TF_BLE), replayed by
# test_tire_parity.c. What they exercise beyond the core's runs:
#
# - SET_PRESSURE in and out of the effective limits, finer than the
#   resolution, within tolerance, both directions, with a command reason;
#   HOLD, CANCEL, STOP, STEP (+-1, +-2), APPLY_PRESET (set and unset),
#   SET_MODE (Manual, Maintain, Service, Transport), Set/Get Parameter over
#   parameters 16-29 (the preset list included);
# - waiting for wheel speed and its expiry, too hot (pending and executing,
#   past the execution limit), an empty reservoir, a failing sensor, leaks
#   below and above the threshold (event 17, the fault, a leak outrunning
#   the pump), low battery, the static-only settle;
# - Maintain top-ups (the drills): the setpoint, drift below the band, the
#   guards, a failed top-up, CANCEL/HOLD/STEP in Maintain.

TIRE_OUT = REPO / "radiant" / "tests" / "act_tire" / "src" / \
    "tire_parity_corpus.h"
REF = _load("ec_reference")

TIRE_DEVICES = {5: "tire-reservoir", 6: "tire-wheel-pump", 7: "tire-deflate-vent"}

TIRE_SEEDS = tuple(range(1, 13))
# Clean runs: no faults, low battery, locks or overrides from the board,
# so changes, Maintain top-ups and their guards get the turns.
TIRE_CLEAN_SEEDS = (13, 14, 16, 17)
TIRE_STEPS = 400
TIRE_BLE_SEEDS = tuple(range(1, 10))
TIRE_BLE_CLEAN_SEEDS = (10, 11)
# Maintain drills (TireDrillRun): devices 5 and 6.
TIRE_DRILL_SEEDS = (19, 20, 22, 23)
TIRE_DRILL_STEPS = 300
TIRE_BLE_STEPS = 360

# The board's inputs and the reads (after the base enum, which ends at
# ec_core_parity's OP_BLE_ADV = 20).
OP_TIRE_MEASURE, OP_TIRE_WHEEL, OP_TIRE_HOT, OP_TIRE_EMPTY, OP_TIRE_LEAK, OP_TIRE_DATA, OP_TIRE_PAGE = \
    range(21, 28)

TIRE_ENUM = ["T_RX", "T_MSG", "T_STEP", "T_SLEEP", "T_WAKE", "T_POWER", "T_LOCK",
        "T_SENSOR", "T_CONFIRM", "T_BATTERY", "T_FAULT", "T_CLEAR_FAULTS",
        "T_PAIR", "T_FLASH", "T_OPEN_WINDOW", "T_CONNECT", "T_BLE_PAIR",
        "T_WRITE", "T_DISCONNECT", "T_FEATURE", "T_ADV", "T_MEASURE",
        "T_WHEEL", "T_HOT", "T_EMPTY", "T_LEAK", "T_DATA", "T_PAGE"]

# The periodic reading while the generator has it on (ms).
TIRE_READ_MS = 2000

# Run flags (the C replay's configuration).
TF_X_AUTH, TF_LEVEL4, TF_OPEN, TF_BLE = 1, 2, 4, 8


def tire_device_of(seed):
    """Every third seed of ec_core_parity's Run is calm (mostly messages):
    give those device 7, which has no Maintain to exercise."""
    return (7, 5, 6)[seed % 3]


def make_tire(device, seed, **kw):
    """A reference tire whose RNG records its draws."""
    saved = A.random
    rec = P.Recorder(seed)

    class _R:
        @staticmethod
        def Random(_seed):
            return rec
    A.random = _R
    try:
        c = REF.build(TIRE_DEVICES[device], clock=A.FakeClock(1000.0), seed=seed,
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
            self.emit(OP_TIRE_MEASURE, 1, p.to_bytes(4, "little", signed=True))
        elif pick == 3:
            if r.random() < (0.03 if self.clean else 0.25):
                c.measure(valid=False)
                self.emit(OP_TIRE_MEASURE, 0, (-1).to_bytes(4, "little",
                                                      signed=True))
            else:
                c.measure()
                self.emit(OP_TIRE_MEASURE, 1, (-1).to_bytes(4, "little",
                                                      signed=True))
        elif pick == 4:
            v = r.choice((0, 20, 30, 45))
            c.set_wheel_speed(v)
            self.emit(OP_TIRE_WHEEL, v)
        elif pick == 5:
            v = r.random() < (0.03 if self.clean else 0.4)
            c.too_hot = v
            self.emit(OP_TIRE_HOT, int(v))
        elif pick == 6:
            v = r.random() < (0.03 if self.clean else 0.3)
            c.reservoir_empty = v
            self.emit(OP_TIRE_EMPTY, int(v))
        elif pick == 7:
            # 1.67 hPa/s is parameter 27's default threshold (1000 in
            # 0.1 hPa/min): a clean run stays under it
            x10 = r.choice((0, 0, 0, 5, 10, 15) if self.clean else
                           (0, 0, 0, 0, 0, 0, 5, 20, 100, 100, 1500, 2500)) \
                if r.random() < 0.6 else 0
            c.leak_rate = x10 / 10.0
            self.emit(OP_TIRE_LEAK, 0, x10.to_bytes(4, "little", signed=True))
        elif pick == 8:
            self.emit(OP_TIRE_DATA, 0, b"", c.data_value())
        elif pick >= 10 and c.mode == A.TIRE_MAINTAIN and \
                c.target is not None:
            # drift below a Maintain setpoint: a top-up's chance
            p = max(0, int(c.target) - r.choice((60, 120, 300)))
            c.measure(p)
            self.emit(OP_TIRE_MEASURE, 1, p.to_bytes(4, "little", signed=True))
        else:
            page = r.choice((1, 2, 3, 4))
            got = c.kind_page(page)
            self.emit(OP_TIRE_PAGE, page, b"", got if got is not None else b"")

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
        (tools/ec_reference.py _tire) every TIRE_READ_MS while it is on."""
        c = self.c
        end = c.now + ms
        while c.now < end:
            c.clock.advance(min(P.TICK_MS, end - c.now))
            c.tick()
            if self.reading and c.now >= self.next_read:
                self.next_read = c.now + TIRE_READ_MS
                c.measure()
                self.emit(OP_TIRE_MEASURE, 1, (-1).to_bytes(4, "little",
                                                      signed=True))
        self.emit(P.OP_STEP, int(ms))


class TireRun(_Tire, P.Run):
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(3000 + seed)
        self.clean = seed in TIRE_CLEAN_SEEDS
        self.x_auth = seed % 2 == 0
        self.device = tire_device_of(seed)
        self.flags = TF_X_AUTH if self.x_auth else 0
        self.c, self.rec = make_tire(self.device, seed,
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
        self.emit(OP_TIRE_WHEEL, 45)
        for _ in range(self.steps):
            if c.pressure < 2200 and r.random() < 0.5:
                # pumped up by hand: back inside the limits
                p = r.randrange(2800, 4200)
                c.measure(p)
                self.emit(OP_TIRE_MEASURE, 1, p.to_bytes(4, "little",
                                                    signed=True))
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
                self.emit(OP_TIRE_MEASURE, 1, p.to_bytes(4, "little",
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
                    self.emit(OP_TIRE_HOT, int(v))
                else:
                    c.reservoir_empty = v
                    self.emit(OP_TIRE_EMPTY, int(v))
            elif roll < 0.90:
                v = r.choice((0, 20, 45))
                c.set_wheel_speed(v)
                self.emit(OP_TIRE_WHEEL, v)
            elif roll < 0.93:
                c.measure(valid=False)
                self.emit(OP_TIRE_MEASURE, 0, (-1).to_bytes(4, "little",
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
        self.clean = seed in TIRE_BLE_CLEAN_SEEDS
        self.flags = P.ble_flags(seed) | TF_BLE
        self.x_auth = bool(self.flags & TF_X_AUTH)
        self.device = tire_device_of(seed)
        kw = {}
        if self.flags & TF_OPEN:
            kw.update(policy=A.POLICY_OPEN, open_role=A.ROLE_HEAD_UNIT)
        self.c, self.rec = make_tire(self.device, seed,
                                 ble_level4=bool(self.flags & TF_LEVEL4),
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


TIRE_HEAD = [
    "/* SPDX-License-Identifier: Apache-2.0 */",
]

TIRE_STRUCTS = [
    "#include <stdint.h>",
    "",
    "#ifndef TIRE_STEP_DEFINED",
    "#define TIRE_STEP_DEFINED",
    "enum tire_op {",
    "\t" + ", ".join(TIRE_ENUM[:8]) + ",",
    "\t" + ", ".join(TIRE_ENUM[8:15]) + ",",
    "\t" + ", ".join(TIRE_ENUM[15:22]) + ",",
    "\t" + ", ".join(TIRE_ENUM[22:]) + ",",
    "};",
    "",
    "#define TF_X_AUTH %d" % TF_X_AUTH,
    "#define TF_LEVEL4 %d" % TF_LEVEL4,
    "#define TF_OPEN   %d" % TF_OPEN,
    "#define TF_BLE    %d" % TF_BLE,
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


class TireHeader:
    def __init__(self, guard, gen, prefix):
        self.lines = TIRE_HEAD + [
            "/* Generated by tools/ec_kind_parity.py%s - do not edit. */" % gen,
            "#ifndef %s" % guard, "#define %s" % guard, ""] + TIRE_STRUCTS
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
                              % (name, P.c_bytes(key)))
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


def tire_header():
    h = TireHeader("TIRE_PARITY_CORPUS_H_", "", "tp")
    for seed in TIRE_SEEDS + TIRE_CLEAN_SEEDS:
        run = TireRun(seed, TIRE_STEPS).run()
        h.run("radiant seed %d" % seed, seed, run.device, run.flags,
              run.c.devnum, run.ops, run.rec.draws)
    for seed in TIRE_DRILL_SEEDS:
        run = TireDrillRun(seed, TIRE_DRILL_STEPS).run()
        h.run("drill seed %d" % seed, seed, run.device, run.flags,
              run.c.devnum, run.ops, run.rec.draws)
    for seed in TIRE_BLE_SEEDS + TIRE_BLE_CLEAN_SEEDS:
        run = TireBleRun(seed, TIRE_BLE_STEPS).run()
        h.run("ble seed %d" % seed, seed, run.device, run.flags,
              run.c.devnum, run.ops, run.rec.draws)
    return h.text("tire_runs", "TIRE_RUNS")


def _write_or_check(path, text, check):
    if check:
        have = path.read_text(encoding="utf-8").replace("\r\n", "\n") \
            if path.exists() else None
        if have != text:
            print("%s is stale: run tools/ec_kind_parity.py" % path)
            return 1
        return 0
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("%s written" % path)
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--print", action="store_true",
                    help="print one run's transcript")
    ap.add_argument("--ble", action="store_true", help="with --print")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--steps", type=int, default=0)
    ap.add_argument("--kind", choices=("fan", "tire"), default="fan",
                    help="with --print")
    args = ap.parse_args(argv)
    if args.print and args.kind == "tire":
        steps = args.steps or (TIRE_BLE_STEPS if args.ble else TIRE_STEPS)
        run = (TireBleRun if args.ble else TireRun)(args.seed, steps).run()
        for op, t, a, data, expect, ble in run.ops:
            print(t, TIRE_ENUM[op], a, data.hex().upper(),
                  expect.hex().upper(), ble.hex().upper())
        return 0
    if args.print:
        cls = FanBleRun if args.ble else FanRun
        steps = args.steps or (BLE_STEPS if args.ble else STEPS)
        run = cls(args.seed, steps).run()
        for op in run.ops:
            print(op[1], op[0], op[2], *(x.hex().upper() for x in op[3:]))
        print("draws", run.rec.draws)
        return 0
    rc = _write_or_check(TYPES, types_header(), args.check)
    rc |= _write_or_check(OUT, header(), args.check)
    rc |= _write_or_check(BLE_OUT, header(BLE_SEEDS, BLE_STEPS, ble=True),
                          args.check)
    rc |= _write_or_check(TIRE_OUT, tire_header(), args.check)
    return rc


if __name__ == "__main__":
    sys.exit(main())
