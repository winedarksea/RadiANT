#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Randomized, seedable parity between a Phase 4 kind in C and its class in
the reference model (tools/ant_component.py), on both bindings. Today: the
fan (radiant/src/profiles/radiant_act_fan.c, class Fan), here, the
brake (radiant_act_brake.c, class Brake), in tools/ec_brake_parity.py,
the tire (radiant_act_tire.c, class Tire), in tools/ec_tire_parity.py,
strength (radiant_act_strength.c, class Strength), in
tools/ec_strength_parity.py, the dropper (radiant_act_dropper.c, class
Dropper), in tools/ec_dropper_parity.py, the aero element
(radiant_act_aero.c, class Aero), in tools/ec_aero_parity.py, and the gear
changer (radiant_act_shifting.c, class GearChanger), in
tools/ec_shifting_parity.py.

    python tools/ec_kind_parity.py                 write both corpus headers
    python tools/ec_kind_parity.py --check         fail if either is stale
    python tools/ec_kind_parity.py --seed 3 --print [--ble]
    python tools/ec_kind_parity.py brake [--check | --seed 3 --print]
    python tools/ec_kind_parity.py tire [--check | --seed 3 --print [--ble]]
    python tools/ec_kind_parity.py strength [--check | --seed 3 --print]
    python tools/ec_kind_parity.py aero [--check | --seed 3 --print [--ble]]
    python tools/ec_kind_parity.py dropper [--check | --seed 3 --print [--ble]]
    python tools/ec_kind_parity.py shifting [--check | --seed 3 --print]
    python tools/ec_kind_parity.py suspension [--check | --seed 3 --print]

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

MAINS_VARIANTS adds a mains fan (no battery): declaration 4's power source
2 and no page 82, on both sides.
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
# Mains fans (no battery: declaration 4 power source 2, no page 82).
MAINS_VARIANTS = (
    # the reference three-speed fan on mains, oscillating, hold on loss
    dict(steps=3, lowest=0xFD, spin_up_ms=3000, spin_down_ms=5000,
         feedback=0, oscillation=True, battery=None, low_battery=10,
         comm_loss=A.COMM_HOLD, comm_loss_t_s=30),
)
ALL_VARIANTS = VARIANTS + MAINS_VARIANTS


def variant(seed):
    return ALL_VARIANTS[seed % len(ALL_VARIANTS)]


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
    for v in ALL_VARIANTS:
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
            seed, flags, seed % len(ALL_VARIANTS), len(run.ops),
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
    argv = sys.argv[1:] if argv is None else list(argv)
    if argv[:1] == ["brake"]:
        return _load("ec_brake_parity").main(argv[1:])
    if argv[:1] == ["tire"]:
        return _load("ec_tire_parity").main(argv[1:])
    if argv[:1] == ["strength"]:
        return _load("ec_strength_parity").main(argv[1:])
    if argv[:1] == ["aero"]:
        return _load("ec_aero_parity").main(argv[1:])
    if argv[:1] == ["shifting"]:
        return _load("ec_shifting_parity").main(argv[1:])
    if argv[:1] == ["dropper"]:
        return _load("ec_dropper_parity").main(argv[1:])
    if argv[:1] == ["suspension"]:
        return _load("ec_suspension_parity").main(argv[1:])
    if argv[:1] == ["fan"]:
        argv = argv[1:]
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--print", action="store_true",
                    help="print one run's transcript")
    ap.add_argument("--ble", action="store_true", help="with --print")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--steps", type=int, default=0)
    args = ap.parse_args(argv)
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
    return rc


if __name__ == "__main__":
    sys.exit(main())
