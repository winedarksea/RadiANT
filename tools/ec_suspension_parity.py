#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Randomized, seedable parity between the suspension kind in C
(radiant/src/profiles/radiant_act_suspension.c) and its class in the
reference model (tools/ant_component.py Suspension), on both bindings. Run
through tools/ec_kind_parity.py, which dispatches on the kind name.

    python tools/ec_kind_parity.py suspension            write the headers
    python tools/ec_kind_parity.py suspension --check    fail if stale
    python tools/ec_kind_parity.py suspension --seed 3 --print [--ble]

It is tools/ec_core_parity.py's run (Run, BleRun: the same transcript, the
same recorded random draws, the same C replay pattern) with the suspension
element in place of ParityKind, one of VARIANTS per seed, the kind's
commands in the command menu, and its local actions as transcript
operations after the core's:

- OP_KIND_AUTO: an automatic change, Suspension.automatic_change(setting,
  reason) (mode automatic; taken or refused, the result recorded);
- OP_KIND_TRAVEL: the travel sensor, travel in use (0xFFFF none);
- OP_KIND_DATA: the Suspension Data value (BLE 0x0120) read, compared
  whole;
- OP_KIND_SLOT: one slot of the standby grid (radiant_slot: the held page
  repeated, or the next message), 8 ms apart.

The headers are radiant/tests/act_suspension/src/susp_parity_corpus.h
(RadiANT: the core and the kind) and susp_ble_parity_corpus.h (the BLE
binding on top), replayed by test_susp_parity.c.

What a run exercises beyond the core's runs: SET_POSITION to every
setting and to ids the element does not have, STEP by 1-3 both ways with
the ends (*blocked: at limit*) and STEP 0, TOGGLE (repeats by request
sequence), STOP and CANCEL mid-change, supersession, SET_MODE (automatic,
transport, service, unsupported), the toggle setting (parameter 16, in and
out of range, ids the element lacks), the lock against motion and
automation, the automation with its decision reason and event 2, the rider
override over it, low battery, faults, communication loss with *safe after
T* (the fallback setting), the travel page (page 2 one message in 8) and
the Data travel group, rank orders that are not the list order and equal
ranks, and the standby grid's held pages.
"""

from __future__ import annotations

import argparse
import importlib.util
import random
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
DIR = REPO / "radiant" / "tests" / "act_suspension" / "src"
OUT = DIR / "susp_parity_corpus.h"
BLE_OUT = DIR / "susp_ble_parity_corpus.h"
TYPES = DIR / "susp_parity_types.h"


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

OP_KIND_AUTO, OP_KIND_TRAVEL, OP_KIND_DATA, OP_KIND_SLOT = 21, 22, 23, 24

SEEDS = tuple(range(1, 13))
STEPS = 260
BLE_SEEDS = tuple(range(1, 9))
BLE_STEPS = 240
SLOT_MS = 8               # 273 counts: 8.3 ms
MAX_SETTINGS = 6

# The element as built, one per seed (seed % len). The C replay builds the
# same element from the run's row.
VARIANTS = (
    # the reference fork (tools/ec_reference.py suspension-fork)
    dict(settings=((0, 0), (1, 1), (2, 2), (3, 3)), element_type=1,
         fallback_setting=A.SEM_OPEN, change_ms=150, power_loss=0,
         total_travel=0xFFFF, travel=False, battery=80, low_battery=10,
         comm_loss=A.COMM_HOLD, comm_loss_t_s=30),
    # the reference shock, safe after 5 s (open)
    dict(settings=((0, 0), (1, 1), (2, 2)), element_type=2,
         fallback_setting=A.SEM_OPEN, change_ms=150, power_loss=0,
         total_travel=0xFFFF, travel=False, battery=80, low_battery=10,
         comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=5),
    # a fork with a travel sensor, listed out of rank order, firm on
    # communication loss, a battery near its threshold
    dict(settings=((1, 1), (0, 0), (3, 3), (2, 2)), element_type=1,
         fallback_setting=A.SEM_FIRM, change_ms=250, power_loss=1,
         total_travel=1500, travel=True, battery=12, low_battery=15,
         comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=20),
    # custom settings, two equal ranks, travel with the total unknown
    dict(settings=((0, 0), (16, 1), (1, 2), (2, 2), (17, 4)),
         element_type=3, fallback_setting=16, change_ms=400, power_loss=2,
         total_travel=0xFFFF, travel=True, battery=80, low_battery=10,
         comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=3),
)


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


def make_susp(seed, x_auth, **extra):
    v = dict(variant(seed))
    v["change_ms"] = float(v["change_ms"])
    return _recorded(seed, lambda: A.Suspension(
        clock=A.FakeClock(1000.0), seed=seed,
        section28=S28.ComponentSection28(x_auth=x_auth), **v, **extra))


class SuspMenu:
    """The kind's commands and local actions, mixed into Run and BleRun."""

    def fields(self):
        r = self.rnd
        menu = [
            (6, lambda: {"opcode": A.OP_REQUEST_CONTROL,
                         "description_revision": 0xFF,
                         "battery": r.choice((90, 5, 0xFF)),
                         "battery_status": 0}),
            (2, lambda: {"opcode": A.OP_RELEASE_CONTROL}),
            (10, lambda: {"opcode": A.OP_SET_POSITION, "semantic": r.choice(
                (0, 1, 2, 3, 0, 1, 2, 16, 17, 4, 0xF0))}),
            (7, lambda: {"opcode": A.OP_STEP,
                         "request_sequence": r.randrange(256),
                         "steps": r.choice((-3, -2, -1, -1, 0, 1, 1, 2, 3))}),
            (4, lambda: {"opcode": A.OP_TOGGLE,
                         "request_sequence": r.randrange(256)}),
            (3, lambda: {"opcode": A.OP_STOP}),
            (2, lambda: {"opcode": A.OP_CANCEL}),
            (4, lambda: {"opcode": A.OP_SET_MODE,
                         "mode": r.choice((0, 1, 1, 1, 2, 3, 4))}),
            (2, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 16,
                         "value": r.choice((0, 1, 2, 3, 16, 17, 0xFC, 0xFD)),
                         "value_length": 1}),
            (1, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 1,
                         "value": r.choice((0, 2, 600)),
                         "value_length": 2}),
            (1, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 3,
                         "value": r.randrange(0, 3), "value_length": 1}),
            (2, lambda: {"opcode": A.OP_GET_PARAMETER,
                         "parameter": r.choice((1, 2, 3, 16, 17))}),
            (1, lambda: {"opcode": A.OP_LOCK}),
            (4, lambda: {"opcode": A.OP_UNLOCK}),
            (1, lambda: {"opcode": A.OP_CLEAR_FAULT}),
            (1, lambda: {"opcode": A.OP_DESCRIBE,
                         "record": r.randrange(0, 9), "b1": 1, "b2": 9,
                         "b3": 0xFF, "b4": 0, "b5": 1, "b6": 0}),
            (1, lambda: {"opcode": A.OP_MOVE_TO, "target": 50}),
        ]
        total = sum(w for w, _ in menu)
        pick = r.randrange(total)
        for w, f in menu:
            if pick < w:
                return f()
            pick -= w
        raise AssertionError

    def request(self):
        """Half the core's page 70 requests, half the kind's pages: 1, 2
        (refused without the travel sensor) and the declarations (16-18,
        an entry of 18, or every one)."""
        r = self.rnd
        if r.random() < 0.5:
            return super().request()
        fields = {"command_type": A.REQ_DATA_PAGE, "serial": 0xFFFF,
                  "descriptor_1": r.choice((1, 16, 17, 18, 18, 0xFF)),
                  "descriptor_2": r.choice((0, 1, 3, 5, 0xFF)),
                  "times": r.randrange(1, 3), "acknowledged": 0,
                  "page": r.choice((1, 2, 57, 57))}
        self.rx(A.encode_page(0, fields, page=A.PAGE_REQUEST))

    def slots(self):
        c = self.c
        for _ in range(self.rnd.randrange(1, 40)):
            tx = c.radiant_slot()
            data = b"" if tx is None else \
                b"".join(bytes(p) for p in tx.packets)
            self.emit(OP_KIND_SLOT, 0 if tx is None else len(tx.packets),
                      b"", data)
            self.advance(SLOT_MS)

    def local(self):
        r = self.rnd
        c = self.c
        pick = r.randrange(6)
        if pick <= 1:
            sem = r.choice([s for s, _r in c.settings])
            reason = r.choice((A.DR_TERRAIN, A.DR_GRADIENT, A.DR_CADENCE))
            ok = c.automatic_change(sem, reason)
            self.emit(OP_KIND_AUTO, sem, bytes([reason]),
                      bytes([int(bool(ok))]))
        elif pick == 2:
            t = r.choice((None, 0, 420, 1500, 1600))
            c.travel_sensor(t)
            self.emit(OP_KIND_TRAVEL, 0, (0xFFFF if t is None else t)
                      .to_bytes(2, "little"))
        elif pick == 3:
            self.emit(OP_KIND_DATA, 0, b"", c.data_value())
        elif pick == 4:
            self.slots()
        else:
            super().local()


class SuspRun(SuspMenu, P.Run):
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(5000 + seed)
        self.x_auth = seed % 2 == 0
        self.c, self.rec = make_susp(seed, self.x_auth)
        self.ops = []
        self.ctl = []
        self.steps = steps

    def run(self):
        """ec_core_parity's run with more of the kind: local actions (the
        automation, the travel sensor, Data, the grid) and requests."""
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
            if roll < 0.34:
                self.message()
            elif roll < 0.58:
                self.command()
            elif roll < 0.62:
                self.repeat()
            elif roll < 0.63:
                self.old_counter()
            elif roll < 0.64:
                self.kind_opcode()
            elif roll < 0.69:
                self.request()
            elif roll < 0.74:
                self.ri()
            elif roll < 0.88:
                self.local()
            else:
                self.advance(r.choice((5, 10, 60, 250, 400)))
        for _ in range(6):
            self.message()
        return self


class SuspBleRun(SuspMenu, P.BleRun):
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(6000 + seed)
        self.flags = P.ble_flags(seed)
        self.x_auth = bool(self.flags & P.F_X_AUTH)
        kw = {"ble_level4": bool(self.flags & P.F_LEVEL4)}
        if self.flags & P.F_OPEN:
            kw.update(policy=A.POLICY_OPEN, open_role=A.ROLE_HEAD_UNIT)
        self.c, self.rec = make_susp(seed, self.x_auth, **kw)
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
        s = list(v["settings"]) + [(0, 0)] * (MAX_SETTINGS - len(v["settings"]))
        rows.append("\t{ %d, %d, { %s }, %d, %d, %d, %d, %d, %d, %d, %d, %d },"
                    % (v["element_type"], len(v["settings"]),
                       ", ".join("{ %d, %d }" % x for x in s),
                       v["fallback_setting"], v["change_ms"], v["power_loss"],
                       v["total_travel"], int(v["travel"]),
                       v["battery"] if v["battery"] is not None else 0xFF,
                       v["low_battery"], v["comm_loss"], v["comm_loss_t_s"]))
    return rows


def types_header():
    return "\n".join([
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/* Generated by tools/ec_kind_parity.py suspension - do not edit.",
        " * The types of the suspension transcripts (susp_parity_corpus.h,",
        " * susp_ble_parity_corpus.h). */",
        "#ifndef SUSP_PARITY_TYPES_H_",
        "#define SUSP_PARITY_TYPES_H_",
        "",
        "#include <stdint.h>",
        "",
        "/* tools/ec_core_parity.py's operations, then the kind's. */",
        "enum susp_parity_op {",
        "\tS_RX, S_MSG, S_STEP, S_SLEEP, S_WAKE, S_POWER, S_LOCK, S_SENSOR,",
        "\tS_CONFIRM, S_BATTERY, S_FAULT, S_CLEAR_FAULTS, S_PAIR, S_FLASH,",
        "\tS_OPEN_WINDOW, S_CONNECT, S_BLE_PAIR, S_WRITE, S_DISCONNECT,",
        "\tS_FEATURE, S_ADV, S_KIND_AUTO, S_KIND_TRAVEL, S_KIND_DATA,",
        "\tS_KIND_SLOT,",
        "};",
        "",
        "#define SF_X_AUTH %d" % P.F_X_AUTH,
        "#define SF_LEVEL4 %d" % P.F_LEVEL4,
        "#define SF_OPEN   %d" % P.F_OPEN,
        "#define SUSP_MAX_SETTINGS %d" % MAX_SETTINGS,
        "",
        "struct susp_variant {",
        "\tuint8_t element_type;",
        "\tuint8_t nsettings;",
        "\tuint8_t settings[SUSP_MAX_SETTINGS][2];  /* semantic, rank */",
        "\tuint8_t fallback_setting;",
        "\tuint16_t change_ms;",
        "\tuint8_t power_loss;",
        "\tuint16_t total_travel;",
        "\tuint8_t travel;",
        "\tuint8_t battery;      /* 0xFF mains */",
        "\tuint8_t low_battery;",
        "\tuint8_t comm_loss;",
        "\tuint16_t comm_loss_t_s;",
        "};",
        "",
        "/* `ble`: what the model sent on BLE during the step, each value as",
        " * link (0xFF every subscriber), enum radiant_ble_ecomp_chr, length,",
        " * the bytes (BLE runs only). */",
        "struct susp_step {",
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
        "struct susp_draw {",
        "\tuint8_t bits;",
        "\tuint32_t value;",
        "};",
        "",
        "struct susp_run {",
        "\tuint32_t seed;",
        "\tuint8_t flags;",
        "\tuint8_t variant;",
        "\tuint16_t nsteps;",
        "\tuint16_t ndraws;",
        "\tconst struct susp_step *steps;",
        "\tconst struct susp_draw *draws;",
        "};",
        "",
        "#endif /* SUSP_PARITY_TYPES_H_ */",
    ]) + "\n"


def header(seeds=SEEDS, steps=STEPS, ble=False):
    guard = "SUSP_BLE_PARITY_CORPUS_H_" if ble else "SUSP_PARITY_CORPUS_H_"
    pre = "sb" if ble else "sp"
    lines = [
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/* Generated by tools/ec_kind_parity.py suspension - do not edit.",
        " * The reference model's suspension transcripts%s for" % (
            " on BLE" if ble else ""),
        " * test_susp_parity.c. */",
        "#ifndef %s" % guard,
        "#define %s" % guard,
        "",
        "#include <stdint.h>",
        "",
        "#include \"susp_parity_types.h\"",
        "",
    ]
    if not ble:
        lines.append("static const struct susp_variant susp_variants[] = {")
        lines.extend(_variant_rows())
        lines.append("};")
        lines.append("#define SUSP_VARIANTS %d" % len(VARIANTS))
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

    cls = SuspBleRun if ble else SuspRun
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
        lines.append("static const struct susp_step %ss%d[] = {" % (pre, seed))
        lines.extend(rows)
        lines.append("};")
        lines.append("static const struct susp_draw %sd%d[] = {" % (pre, seed))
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
    name = "susp_ble_runs" if ble else "susp_runs"
    lines.append("static const struct susp_run %s[] = {" % name)
    lines.extend(table)
    lines.append("};")
    lines.append("")
    lines.append("#define %s %d" % ("SUSP_BLE_RUNS" if ble else "SUSP_RUNS",
                                    len(table)))
    lines.append("")
    lines.append("#endif /* %s */" % guard)
    return "\n".join(lines) + "\n"


def _write_or_check(path, text, check):
    if check:
        have = path.read_text(encoding="utf-8").replace("\r\n", "\n") \
            if path.exists() else None
        if have != text:
            print("%s is stale: run tools/ec_kind_parity.py suspension" % path)
            return 1
        return 0
    path.parent.mkdir(parents=True, exist_ok=True)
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
    args = ap.parse_args(argv)
    if args.print:
        cls = SuspBleRun if args.ble else SuspRun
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
