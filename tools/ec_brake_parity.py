#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Randomized, seedable parity between a Phase 4 kind in C and its class in
the reference model (tools/ant_component.py): the brake. Run through
tools/ec_kind_parity.py, which dispatches on the kind name.

    python tools/ec_kind_parity.py brake            write the corpus header
    python tools/ec_kind_parity.py brake --check    fail if it is stale
    python tools/ec_kind_parity.py brake --seed 3 --print

It is tools/ec_core_parity.py's run (the same transcript format, the same
recorded random draws, the same C replay pattern) with the kind's class in
place of ParityKind, the kind's commands added to the command menu, and
the kind's local actions (its sensors) added to the local menu. The C side
is radiant_act_core.c plus the kind's radiant_act_<kind>.c, replayed by
radiant/tests/act_<kind>/src/test_<kind>_parity.c on native_sim.

Brake (radiant/tests/act_brake/src/brake_parity_corpus.h): odd seeds run
reference device 2 (hydraulic brake with ABS: demand, engagement and
effort apart, effort from line pressure), even seeds device 1 (a lever
switch alone); seeds 3, 7 and 11 run device 2 with its maker's *ABS off by
command* (feature bit 20, 3.1), so SET_ABS_MODE 0 is taken there and
refused *not supported* on the other device 2 seeds. A run adds to the
core's:

- the sensors: lever, engage, apply (both), the engagement sensor failing
  and recovering (the 3.3 fallback, page 53), ABS cycles, the end of an
  episode, a wheel lift; efforts 0-100 or no reading;
- commands: SET_ABS_MODE (modes 0-4, riding and stationary), Calibrate
  (routines 0-3), Reset Counters (groups 1, 2, 0xFF), Get and Set
  Parameter on the brake's parameters 16-21 (in and out of range, 21 read
  only), on page 32 bursts;
- page 70 requests for pages 1, 2, 3 and 57 besides the common ones;
- every message byte for byte, so page 1 (change age, the edge repeats),
  page 2, the summaries (pages 3-5 on every fourth message, two passes),
  the declarations (16 and 17) and the events (16, 17) all agree;
- BLE: after each sensor call, the number of Brake Data notifications the
  model made and the last value, byte for byte (the C kind's notify hook),
  and the Data value a read would return.

Not covered here: the BLE Control Point path for the kind opcode (the
ztests run SET_ABS_MODE through radiant_act_ble_command directly), and
links (tools/ec_core_parity.py --ble covers the binding itself).
"""

from __future__ import annotations

import argparse
import importlib.util
import random
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent


def _load(name):
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(name, HERE / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


A = _load("ant_component")
S28 = _load("ant_section28")
CP = _load("ec_core_parity")

# The kind's transcript operations, after the core's (0-13).
OP_LEVER, OP_ENGAGE, OP_APPLY, OP_SENSOR_OK, OP_ABS_CYCLE, OP_ABS_END, \
    OP_WHEEL_LIFT, OP_DATA = range(32, 40)

BRAKE_OUT = REPO / "radiant" / "tests" / "act_brake" / "src" / \
    "brake_parity_corpus.h"
# Seed 31 (device 3) asks for declaration 17 on the air: with page 1 held
# every other message while applied (review 10) seeds 1-12 no longer do,
# and test_ec_kind_parity.BrakeParity.test_runs_reach_the_kind wants it.
SEEDS = tuple(range(1, 13)) + (31,)
STEPS = 300
PERIOD_MS = 125          # the brake's 8 Hz (4096 counts)

DEVICES = {
    # future-components section 6, devices 1 and 2 (tools/ec_reference.py)
    1: dict(abs_fitted=False, demand_source=1, engagement_source=0xFD,
            effort_source=0xFD, position=0x0201),
    2: dict(abs_fitted=True, demand_source=1, engagement_source=1,
            effort_source=2, effort_full_scale=8000, position=0x0101),
    # device 2 whose maker lets a command turn ABS off (3.1, bit 20)
    3: dict(abs_fitted=True, demand_source=1, engagement_source=1,
            effort_source=2, effort_full_scale=8000, position=0x0101,
            abs_off_by_command=True),
}


def device_of(seed):
    if seed % 4 == 3:
        return 3
    return 2 if seed % 2 else 1


def make_brake(seed, x_auth):
    saved = A.random
    rec = CP.Recorder(seed)

    class _R:
        @staticmethod
        def Random(_seed):
            return rec
    A.random = _R
    try:
        c = A.Brake(clock=A.FakeClock(1000.0), seed=seed,
                    section28=S28.ComponentSection28(x_auth=x_auth),
                    **DEVICES[device_of(seed)])
    finally:
        A.random = saved
    notes = {"n": 0, "last": b""}
    original = c.notify_data

    def counted():
        notes["n"] += 1
        notes["last"] = c.data_value()
        original()
    c.notify_data = counted
    return c, rec, notes


class BrakeRun(CP.Run):
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(2000 + seed)
        self.x_auth = (seed // 2) % 2 == 0
        self.c, self.rec, self.notes = make_brake(seed, self.x_auth)
        self.ops = []
        self.ctl = []
        self.steps = steps

    def message(self):
        tx = self.c.radiant_message()
        data = b"".join(bytes(p) for p in tx.packets)
        self.emit(CP.OP_MSG, len(tx.packets), b"", data)
        self.advance(PERIOD_MS)

    def fields(self):
        r = self.rnd
        if r.random() < 0.5:
            return CP.Run.fields(self)
        pid = r.randrange(15, 23)
        pd = A.param_def(A.KIND_BRAKE, pid)
        width = pd.value_length if pd is not None else 1
        menu = [
            (6, lambda: {"opcode": A.OP_BRAKE_SET_ABS_MODE,
                         "abs_mode": r.randrange(0, 5)}),
            (2, lambda: {"opcode": A.OP_CALIBRATE,
                         "routine": r.randrange(0, 4)}),
            (2, lambda: {"opcode": A.OP_RESET_COUNTERS,
                         "group": r.choice((1, 2, 0xFF))}),
            (3, lambda: {"opcode": A.OP_GET_PARAMETER, "parameter": pid}),
            (4, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": pid,
                         "value": r.choice((0, 1, 10, 50, 100, 101, 500,
                                            2100, 3000, 3600)) &
                         ((1 << (8 * width)) - 1),
                         "value_length": width}),
        ]
        total = sum(w for w, _ in menu)
        pick = r.randrange(total)
        for w, f in menu:
            if pick < w:
                return f()
            pick -= w
        raise AssertionError

    def request(self):
        if self.rnd.random() < 0.5:
            return CP.Run.request(self)
        r = self.rnd
        fields = {"command_type": A.REQ_DATA_PAGE, "serial": 0xFFFF,
                  # page 57: a declaration id (16 and 17 the brake's) or
                  # 0xFF for every one
                  "descriptor_1": r.choice((0, 1, 2, 16, 17, 0xFF)),
                  "descriptor_2": r.choice((0, 1, 0xFF)),
                  "times": r.randrange(1, 3), "acknowledged": 0,
                  "page": r.choice((1, 2, 3, 57))}
        self.rx(A.encode_page(0, fields, page=A.PAGE_REQUEST))

    def _data(self, before):
        """The notifications of the last call, and the value a read gets."""
        c = self.c
        n = self.notes["n"] - before
        self.emit(OP_DATA, n, c.data_value(),
                  self.notes["last"] if n else b"")

    def sensor(self):
        r = self.rnd
        c = self.c
        before = self.notes["n"]
        effort = r.choice((None, 0, 20, 45, 62, 100))
        e = b"\xFF" if effort is None else bytes([effort])
        pick = r.randrange(10)
        if pick < 3:
            v = r.random() < 0.55
            c.lever(v, effort=effort)
            self.emit(OP_LEVER, int(v), e)
        elif pick < 5:
            v = r.random() < 0.55
            c.engage(v, effort=effort)
            self.emit(OP_ENGAGE, int(v), e)
        elif pick < 7:
            v = r.random() < 0.55
            c.apply(v, effort=effort)
            self.emit(OP_APPLY, int(v), e)
        elif pick == 7:
            ok = r.random() < 0.6
            too = r.random() < 0.8
            c.engagement_sensor(ok, effort_too=too)
            self.emit(OP_SENSOR_OK, int(ok), bytes([int(too)]))
        elif pick == 8:
            c.abs_cycle()
            self.emit(OP_ABS_CYCLE)
        else:
            if r.random() < 0.5:
                c.abs_end()
                self.emit(OP_ABS_END)
            else:
                c.wheel_lift_seen()
                self.emit(OP_WHEEL_LIFT)
        self._data(before)

    def run(self):
        r = self.rnd
        for role in (A.ROLE_RIDER, A.ROLE_HEAD_UNIT, A.ROLE_SERVICE):
            self.pair(role)
        for _ in range(2):
            self.message()
        calm = self.seed % 3 == 0
        for _ in range(self.steps):
            roll = r.random()
            if calm and r.random() < 0.5:
                self.message()
                continue
            if roll < 0.36:
                self.message()
            elif roll < 0.52:
                self.command()
            elif roll < 0.55:
                self.repeat()
            elif roll < 0.56:
                self.kind_opcode()
            elif roll < 0.62:
                self.request()
            elif roll < 0.85:
                self.sensor()
            elif roll < 0.89:
                self.local()
            else:
                self.advance(r.choice((5, 10, 60, 125, 400)))
        for _ in range(8):
            self.message()
        return self


def header(seeds=SEEDS, steps=STEPS):
    lines = [
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/* Generated by tools/ec_kind_parity.py brake - do not edit. The",
        " * reference model's transcripts for test_brake_parity.c. */",
        "#ifndef BRAKE_PARITY_CORPUS_H_",
        "#define BRAKE_PARITY_CORPUS_H_",
        "",
        "#include <stdint.h>",
        "",
        "enum parity_op {",
        "\tP_RX, P_MSG, P_STEP, P_SLEEP, P_WAKE, P_POWER, P_LOCK, P_SENSOR,",
        "\tP_CONFIRM, P_BATTERY, P_FAULT, P_CLEAR_FAULTS, P_PAIR, P_FLASH,",
        "\tP_LEVER = 32, P_ENGAGE, P_APPLY, P_SENSOR_OK, P_ABS_CYCLE,",
        "\tP_ABS_END, P_WHEEL_LIFT, P_DATA,",
        "};",
        "",
        "struct parity_step {",
        "\tuint8_t op;",
        "\tuint8_t a;",
        "\tuint8_t n;          /* data bytes */",
        "\tuint8_t m;          /* expected bytes */",
        "\tint32_t t;          /* the model's clock, ms */",
        "\tconst uint8_t *data;",
        "\tconst uint8_t *expect;",
        "};",
        "",
        "struct parity_draw {",
        "\tuint8_t bits;",
        "\tuint32_t value;",
        "};",
        "",
        "struct parity_run {",
        "\tuint32_t seed;",
        "\tuint8_t x_auth;",
        "\tuint8_t device;     /* future-components section 6: 1 or 2;",
        "\t                     * 3 is 2 with ABS off by command */",
        "\tuint16_t nsteps;",
        "\tuint16_t ndraws;",
        "\tconst struct parity_step *steps;",
        "\tconst struct parity_draw *draws;",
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
            name = "pb%d" % len(pool)
            pool[key] = name
            lines.append("static const uint8_t %s[] = { %s };"
                         % (name, CP.c_bytes(key)))
        return pool[key]

    for seed in seeds:
        run = BrakeRun(seed, steps).run()
        rows = []
        for op, t, a, data, expect in run.ops:
            rows.append("\t{ %d, %d, %d, %d, %d, %s, %s }," % (
                op, a & 0xFF, len(data), len(expect), t, blob(data),
                blob(expect)))
        lines.append("static const struct parity_step ps%d[] = {" % seed)
        lines.extend(rows)
        lines.append("};")
        lines.append("static const struct parity_draw pd%d[] = {" % seed)
        for bits, v in run.rec.draws:
            lines.append("\t{ %d, 0x%XU }," % (bits, v))
        if not run.rec.draws:
            lines.append("\t{ 0, 0 },")
        lines.append("};")
        table.append("\t{ %d, %d, %d, %d, %d, ps%d, pd%d }," % (
            seed, int(run.x_auth), device_of(seed), len(run.ops),
            len(run.rec.draws), seed, seed))
    lines.append("")
    lines.append("static const struct parity_run parity_runs[] = {")
    lines.extend(table)
    lines.append("};")
    lines.append("")
    lines.append("#define PARITY_RUNS %d" % len(table))
    lines.append("")
    lines.append("#endif /* BRAKE_PARITY_CORPUS_H_ */")
    return "\n".join(lines) + "\n"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--print", action="store_true",
                    help="print one run's transcript")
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
        run = BrakeRun(args.seed, args.steps).run()
        for op, t, a, data, expect in run.ops:
            print(t, op, a, data.hex().upper(), expect.hex().upper())
        print("draws", run.rec.draws)
        return 0
    text = header()
    if args.check:
        have = BRAKE_OUT.read_text(encoding="utf-8").replace("\r\n", "\n") \
            if BRAKE_OUT.exists() else None
        if have != text:
            print("%s is stale: run tools/ec_kind_parity.py brake" % BRAKE_OUT)
            return 1
        return 0
    BRAKE_OUT.parent.mkdir(parents=True, exist_ok=True)
    with open(BRAKE_OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("%s: %d runs" % (BRAKE_OUT, len(SEEDS)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
