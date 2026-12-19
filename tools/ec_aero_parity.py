#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Randomized, seedable parity between a Phase 4 kind in C and its class in
the reference model (tools/ant_component.py): the active aero element. Run
through tools/ec_kind_parity.py, which dispatches on the kind name.

    python tools/ec_kind_parity.py aero              write the corpus headers
    python tools/ec_kind_parity.py aero --check      fail if one is stale
    python tools/ec_kind_parity.py aero --seed 3 --print [--ble]

It is tools/ec_core_parity.py's run (Run and BleRun: the same transcript
format, the same recorded random draws, the same C replay pattern) with
class Aero in place of ParityKind, one of the aero variants below per seed
(variant 0 is reference device 3, the helmet vent; variant 1 reference
device 4, the panel), the aero commands in the command menu and the
element's own actions in the local menu:

- OP_AERO_LOCAL: the element's own control, Aero.local_move(target);
- OP_AERO_AUTO: an automatic change, Aero.automatic_change(target, reason,
  trigger), taken or refused (the four guards), the result recorded;
- OP_AERO_DATA: the Aero Element Data value (BLE 0x0140) read, compared
  whole;
- OP_AERO_HEAR: an input heard, Aero.hear_input(quantity, value, source,
  age, used) (its own sensor, or a sensor heard directly, 2.13);
- OP_AERO_STALE: Aero.inputs(False), the automation's inputs gone stale;
- OP_AERO_JAM: Aero.jam_now(), rarely (a jam is never cleared);
- OP_AERO_MODE: the element's own mode switch (manual, automatic);
- the core's local lock (OP_LOCK) is the element's lock control,
  Aero.lock_now(), the lock motion.

The headers are radiant/tests/act_aero/src/aero_parity_corpus.h (RadiANT:
the core and the element) and aero_ble_parity_corpus.h (the BLE binding on
top), replayed by radiant/tests/act_aero's test_aero_parity.c.

What a run exercises beyond the core's runs: MOVE_TO with targets that
round to the resolution or are not a listed position (out of range), 101
and 150; SET_POSITION with listed and unlisted semantic ids; STOP and
CANCEL mid-motion (the lock motion too); LOCK and UNLOCK (stationary or
not, during the lock motion: OWNER-PENDING *cancel*); the lock across
power loss (the re-lock at restart, a mechanism that moves when unpowered);
SET_MODE; parameters 16 and 17 and the input timeout (7); the element's own
control and its automation against the guards (inputs fresh, minimum
dwell, moves per minute, the override); inputs going stale (the fallback,
*input lost*); low battery (the fallback, *battery*); communication loss
with *safe after T*; page 2 (the input records in rotation and on request);
page 57 declarations 16-19 on request with an entry index; Aero Element
Data; asymmetric motion times through completion.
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


P = _load("ec_core_parity")
A = P.A
S28 = P.S28

OP_AERO_LOCAL, OP_AERO_AUTO, OP_AERO_DATA, OP_AERO_HEAR, OP_AERO_STALE, \
    OP_AERO_JAM, OP_AERO_MODE = range(21, 28)

DIR = REPO / "radiant" / "tests" / "act_aero" / "src"
OUT = DIR / "aero_parity_corpus.h"
BLE_OUT = DIR / "aero_ble_parity_corpus.h"
TYPES = DIR / "aero_parity_types.h"

SEEDS = tuple(range(1, 13))
STEPS = 280
BLE_SEEDS = tuple(range(1, 9))
BLE_STEPS = 240
PERIOD_MS = 125          # the element's 8 Hz (4096 counts)

# The element as built, one per seed (seed % len). Motion times in ms; the
# model's rates are 100 / ms. The C replay builds the same element.
VARIANTS = (
    # future-components section 6 device 3: the two-position helmet vent,
    # open loop, fallback open, lock open
    dict(positions=((4, 0), (3, 100)), resolution=5, feedback=0,
         fallback=100, lock=100, moves_to=None, element_type=1,
         up_ms=500, home_ms=500, records=False, battery=80, low_battery=10,
         comm_loss=A.COMM_HOLD, comm_loss_t_s=30),
    # device 4: the continuous panel, measured, asymmetric motion times,
    # input records, safe after 5 s
    dict(positions=(), resolution=1, feedback=2, fallback=0, lock=0,
         moves_to=None, element_type=2, up_ms=1000, home_ms=500,
         records=True, battery=80, low_battery=10,
         comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=5),
    # estimated, 5 % steps, lock at 50 %, returns home unpowered, a battery
    # near its threshold
    dict(positions=(), resolution=5, feedback=1, fallback=0, lock=50,
         moves_to=0, element_type=3, up_ms=2000, home_ms=1500,
         records=True, battery=12, low_battery=15,
         comm_loss=A.COMM_HOLD, comm_loss_t_s=30),
    # three discrete positions, estimated, goes to 100 % unpowered, lock at
    # the intermediate stop, safe after 20 s
    dict(positions=((0, 0), (2, 40), (1, 100)), resolution=5, feedback=1,
         fallback=0, lock=40, moves_to=100, element_type=4, up_ms=800,
         home_ms=1200, records=False, battery=80, low_battery=10,
         comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=20),
)


def variant(seed):
    return VARIANTS[seed % len(VARIANTS)]


def model_config(v):
    return dict(
        discrete=list(v["positions"]) or None, resolution=v["resolution"],
        feedback=v["feedback"], fallback_position=v["fallback"],
        lock_position=v["lock"], power_loss_moves_to=v["moves_to"],
        element_type=v["element_type"], rate_pct_ms=100 / v["up_ms"],
        rate_home_pct_ms=100 / v["home_ms"], input_records=v["records"],
        battery=v["battery"], low_battery=v["low_battery"],
        comm_loss=v["comm_loss"], comm_loss_t_s=v["comm_loss_t_s"])


def make_aero(seed, x_auth, **extra):
    saved = A.random
    rec = P.Recorder(seed)

    class _R:
        @staticmethod
        def Random(_seed):
            return rec
    A.random = _R
    try:
        c = A.Aero(clock=A.FakeClock(1000.0), seed=seed,
                   section28=S28.ComponentSection28(x_auth=x_auth),
                   **model_config(variant(seed)), **extra)
    finally:
        A.random = saved
    return c, rec


class AeroMenu:
    """The element's commands and local actions, mixed into Run and
    BleRun."""

    def message(self):
        tx = self.c.radiant_message()
        data = b"".join(bytes(p) for p in tx.packets)
        self.emit(P.OP_MSG, len(tx.packets), b"", data)
        self.advance(PERIOD_MS)

    def fields(self):
        r = self.rnd
        menu = [
            (6, lambda: {"opcode": A.OP_REQUEST_CONTROL,
                         "description_revision": 0xFF,
                         "battery": r.choice((90, 5, 0xFF)),
                         "battery_status": 0}),
            (2, lambda: {"opcode": A.OP_RELEASE_CONTROL}),
            (12, lambda: {"opcode": A.OP_MOVE_TO, "target": r.choice(
                (0, 3, 37, 40, 50, 98, 100, 101, 150))}),
            (6, lambda: {"opcode": A.OP_SET_POSITION,
                         "semantic": r.choice((0, 1, 2, 3, 4, 16, 200))}),
            (3, lambda: {"opcode": A.OP_STOP}),
            (2, lambda: {"opcode": A.OP_CANCEL}),
            (2, lambda: {"opcode": A.OP_LOCK}),
            (4, lambda: {"opcode": A.OP_UNLOCK}),
            (3, lambda: {"opcode": A.OP_SET_MODE,
                         "mode": r.choice((0, 1, 1, 3, 4))}),
            (2, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 16,
                         "value": r.choice((0, 1, 20, 600, 601)),
                         "value_length": 2}),
            (2, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 17,
                         "value": r.choice((0, 1, 5, 30, 251)),
                         "value_length": 1}),
            (2, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 7,
                         "value": r.choice((1, 50, 300, 500, 500)),
                         "value_length": 2}),
            (1, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 1,
                         "value": r.choice((0, 2, 600)),
                         "value_length": 2}),
            (1, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 2,
                         "value": r.choice((1, 2, 5)), "value_length": 2}),
            (1, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 3,
                         "value": r.randrange(0, 3), "value_length": 1}),
            (2, lambda: {"opcode": A.OP_GET_PARAMETER,
                         "parameter": r.choice((1, 3, 7, 16, 17, 18))}),
            (1, lambda: {"opcode": A.OP_CLEAR_FAULT}),
            (1, lambda: {"opcode": A.OP_DESCRIBE,
                         "record": r.randrange(0, 9), "b1": 1, "b2": 9,
                         "b3": 0xFF, "b4": 0, "b5": 1, "b6": 0}),
            (1, lambda: {"opcode": A.OP_STEP,
                         "request_sequence": r.randrange(256),
                         "steps": r.choice((-1, 1))}),
            (1, lambda: {"opcode": A.OP_TOGGLE,
                         "request_sequence": r.randrange(256)}),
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
            return P.Run.request(self)
        r = self.rnd
        fields = {"command_type": A.REQ_DATA_PAGE, "serial": 0xFFFF,
                  # page 57: an aero declaration id, with an entry index
                  # of the position list (19), or 0xFF for every one
                  "descriptor_1": r.choice((16, 17, 18, 19, 19, 20, 0xFF)),
                  "descriptor_2": r.choice((0, 1, 2, 0xFF)),
                  "times": r.randrange(1, 3), "acknowledged": 0,
                  "page": r.choice((1, 2, 2, 57, 57))}
        self.rx(A.encode_page(0, fields, page=A.PAGE_REQUEST))

    def _auto(self):
        r = self.rnd
        target = r.choice((0, 20, 40, 80, 100))
        reason = r.choice((A.DR_SPEED, A.DR_CROSSWIND, A.DR_TEMPERATURE))
        trigger = r.choice((None, 1, 4))
        ok = self.c.automatic_change(target, reason, trigger=trigger)
        self.emit(OP_AERO_AUTO, target,
                  bytes([reason, 0xFF if trigger is None else trigger]),
                  bytes([int(bool(ok))]))

    def local(self):
        r = self.rnd
        c = self.c
        pick = r.randrange(9)
        if pick == 7:
            # the element's own mode switch (manual or automatic)
            mode = r.choice((A.MODE_AUTOMATIC, A.MODE_AUTOMATIC,
                             A.MODE_MANUAL))
            c._set_mode(mode, A.LOCAL, A.CR_NONE)
            self.emit(OP_AERO_MODE, mode)
        elif pick == 0:
            target = r.choice((0, 40, 63, 100))
            c.local_move(target)
            self.emit(OP_AERO_LOCAL, target)
        elif pick == 1:
            self._auto()
        elif pick == 2:
            self.emit(OP_AERO_DATA, 0, b"", c.data_value())
        elif pick in (3, 4, 8):
            # one input, or (often) the wheel speed heard and the own yaw
            # sensor read together, fresh, then an automatic change
            fresh = r.random() < 0.5
            for q in ((1, 4) if fresh else (r.choice((1, 1, 1, 4)),)):
                value = r.randrange(0, 3000)
                source = 1 if q == 1 else 0
                if not fresh:
                    source = r.choice((0, 1))
                age = r.choice((0, 20, 40) if fresh else
                               (0, 20, 40, 300, 300, 2500))
                used = fresh or r.random() < 0.9
                c.hear_input(q, value, source=source, age_ms=age, used=used)
                self.emit(OP_AERO_HEAR, q, value.to_bytes(2, "little") +
                          bytes([source, int(used)]) +
                          age.to_bytes(2, "little"))
            if fresh:
                self._auto()
        elif pick == 5:
            if r.random() < 0.08:
                c.jam_now()
                self.emit(OP_AERO_JAM)
            else:
                c.inputs(False)
                self.emit(OP_AERO_STALE)
        else:
            super().local()


class AeroRun(AeroMenu, P.Run):
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(5000 + seed)
        self.x_auth = seed % 2 == 0
        self.c, self.rec = make_aero(seed, self.x_auth)
        self.ops = []
        self.ctl = []
        self.steps = steps

    def run(self):
        """Run.run's mix, with more of the element's own actions."""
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
            if roll < 0.32:
                self.message()
            elif roll < 0.54:
                self.command()
            elif roll < 0.58:
                self.repeat()
            elif roll < 0.59:
                self.kind_opcode()
            elif roll < 0.64:
                self.request()
            elif roll < 0.86:
                self.local()
            else:
                self.advance(r.choice((5, 10, 60, 125, 400, 1500)))
        for _ in range(6):
            self.message()
        return self


class AeroBleRun(AeroMenu, P.BleRun):
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(6000 + seed)
        self.flags = P.ble_flags(seed)
        self.x_auth = bool(self.flags & P.F_X_AUTH)
        kw = {"ble_level4": bool(self.flags & P.F_LEVEL4)}
        if self.flags & P.F_OPEN:
            kw.update(policy=A.POLICY_OPEN, open_role=A.ROLE_HEAD_UNIT)
        self.c, self.rec = make_aero(seed, self.x_auth, **kw)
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
        pos = list(v["positions"]) + [(0, 0)] * (4 - len(v["positions"]))
        rows.append(
            "\t{ %d, { %s }, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, "
            "%d, %d }," % (
                len(v["positions"]),
                ", ".join("{ %d, %d }" % p for p in pos),
                v["resolution"], v["feedback"], v["fallback"], v["lock"],
                0xFF if v["moves_to"] is None else v["moves_to"],
                v["element_type"], v["up_ms"], v["home_ms"],
                int(v["records"]), v["battery"], v["low_battery"],
                v["comm_loss"], v["comm_loss_t_s"]))
    return rows


def header(seeds=SEEDS, steps=STEPS, ble=False):
    guard = "AERO_BLE_PARITY_CORPUS_H_" if ble else "AERO_PARITY_CORPUS_H_"
    pre = "ab" if ble else "ap"
    lines = [
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/* Generated by tools/ec_kind_parity.py aero - do not edit. The",
        " * reference model's aero transcripts (%s) for" % (
            "BLE" if ble else "RadiANT"),
        " * test_aero_parity.c. */",
        "#ifndef %s" % guard,
        "#define %s" % guard,
        "",
        "#include <stdint.h>",
        "",
        "#include \"aero_parity_types.h\"",
        "",
    ]
    if not ble:
        lines.append("static const struct aero_variant aero_variants[] = {")
        lines.extend(_variant_rows())
        lines.append("};")
        lines.append("#define AERO_VARIANTS %d" % len(VARIANTS))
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

    cls = AeroBleRun if ble else AeroRun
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
        lines.append("static const struct aero_step %ss%d[] = {" % (pre, seed))
        lines.extend(rows)
        lines.append("};")
        lines.append("static const struct aero_draw %sd%d[] = {" % (pre, seed))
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
    name = "aero_ble_runs" if ble else "aero_runs"
    lines.append("static const struct aero_run %s[] = {" % name)
    lines.extend(table)
    lines.append("};")
    lines.append("")
    lines.append("#define %s %d" % ("AERO_BLE_RUNS" if ble else "AERO_RUNS",
                                    len(table)))
    lines.append("")
    lines.append("#endif /* %s */" % guard)
    return "\n".join(lines) + "\n"


def types_header():
    return "\n".join([
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/* Generated by tools/ec_kind_parity.py aero - do not edit. The",
        " * types of the aero transcripts (aero_parity_corpus.h,",
        " * aero_ble_parity_corpus.h). */",
        "#ifndef AERO_PARITY_TYPES_H_",
        "#define AERO_PARITY_TYPES_H_",
        "",
        "#include <stdint.h>",
        "",
        "/* tools/ec_core_parity.py's operations, then the kind's. */",
        "enum aero_parity_op {",
        "\tA_RX, A_MSG, A_STEP, A_SLEEP, A_WAKE, A_POWER, A_LOCK, A_SENSOR,",
        "\tA_CONFIRM, A_BATTERY, A_FAULT, A_CLEAR_FAULTS, A_PAIR, A_FLASH,",
        "\tA_OPEN_WINDOW, A_CONNECT, A_BLE_PAIR, A_WRITE, A_DISCONNECT,",
        "\tA_FEATURE, A_ADV, A_AERO_LOCAL, A_AERO_AUTO, A_AERO_DATA,",
        "\tA_AERO_HEAR, A_AERO_STALE, A_AERO_JAM, A_AERO_MODE,",
        "};",
        "",
        "#define AF_X_AUTH %d" % P.F_X_AUTH,
        "#define AF_LEVEL4 %d" % P.F_LEVEL4,
        "#define AF_OPEN   %d" % P.F_OPEN,
        "",
        "struct aero_variant {",
        "\tuint8_t npositions;",
        "\tuint8_t positions[4][2];   /* semantic, position */",
        "\tuint8_t resolution;",
        "\tuint8_t feedback;",
        "\tuint8_t fallback;",
        "\tuint8_t lock;",
        "\tuint8_t moves_to;          /* 0xFF stays */",
        "\tuint8_t element_type;",
        "\tuint16_t up_ms;",
        "\tuint16_t home_ms;",
        "\tuint8_t records;",
        "\tuint8_t battery;",
        "\tuint8_t low_battery;",
        "\tuint8_t comm_loss;",
        "\tuint16_t comm_loss_t_s;",
        "};",
        "",
        "/* `ble`: what the model sent on BLE during the step, each value as",
        " * link (0xFF every subscriber), enum radiant_ble_ecomp_chr, length,",
        " * the bytes (BLE runs only). */",
        "struct aero_step {",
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
        "struct aero_draw {",
        "\tuint8_t bits;",
        "\tuint32_t value;",
        "};",
        "",
        "struct aero_run {",
        "\tuint32_t seed;",
        "\tuint8_t flags;",
        "\tuint8_t variant;",
        "\tuint16_t nsteps;",
        "\tuint16_t ndraws;",
        "\tconst struct aero_step *steps;",
        "\tconst struct aero_draw *draws;",
        "};",
        "",
        "#endif /* AERO_PARITY_TYPES_H_ */",
    ]) + "\n"


def _write_or_check(path, text, check):
    if check:
        have = path.read_text(encoding="utf-8").replace("\r\n", "\n") \
            if path.exists() else None
        if have != text:
            print("%s is stale: run tools/ec_kind_parity.py aero" % path)
            return 1
        return 0
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("%s written" % path)
    return 0


def main(argv=None):
    argv = sys.argv[1:] if argv is None else list(argv)
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--print", action="store_true",
                    help="print one run's transcript")
    ap.add_argument("--ble", action="store_true", help="with --print")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--steps", type=int, default=0)
    args = ap.parse_args(argv)
    if args.print:
        cls = AeroBleRun if args.ble else AeroRun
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
