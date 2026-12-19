#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Randomized, seedable parity between a kind's C (radiant_act_<kind>.c on
radiant_act_core.c and radiant_ble_ecomp_core.c) and the reference model's
class for it (tools/ant_component.py). The sibling of ec_core_parity.py,
whose runs (Run, BleRun) it extends; the kinds so far: strength.

    (or: python tools/ec_kind_parity.py strength [--check])
    python tools/ec_strength_parity.py                 write the corpus header
    python tools/ec_strength_parity.py --check         fail if it is stale
    python tools/ec_strength_parity.py --seed 3 --print

Strength (docs/radiant-strength.md): each seed builds one of the seven
reference devices of tools/ec_reference.py (classes 1-7 of 1.2, by seed),
with the V_ref rule and the stored caps varied, and drives it through
ec_core_parity's random traffic plus the kind's own:

- the commands 0x10-0x15 in and out of range (target reps, exercise
  sentinels, Record External Load's first attempt and left side, set type
  flags), Get and Set Parameter of parameters 16-20;
- the device's detection: attempts (counted, partial, failed, assisted,
  holds, sides, random detail fields and loads), attempts begun then cut
  by End Set, sets started and ended at the device for every cause, the
  phase, live measurement records, rest timeouts;
- history: page 70 record requests with filter types 0x10 and 0x11
  (Report and Report Number, operators all, >=, first, last, and one it
  refuses) on RadiANT; on BLE, RACP with those filters, every operator,
  across sessions (power loss and wake without retention), so the
  Session group and the stored bit run;
- the BLE values: Strength Data, Attempt and Set Data at ATT_MTU 23.

Seeds 1-7 run RadiANT only (ec_core_parity.Run), 8-14 RadiANT and BLE
(BleRun). The transcripts are written as radiant/tests/act_strength/src/
strength_parity_corpus.h; test_strength_parity.c replays them on native_sim:
every RadiANT message, every ATT result, and (BLE runs) every value queued
for BLE after each step must equal the model's.
"""

from __future__ import annotations

import argparse
import importlib.util
import random
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
OUT = REPO / "radiant" / "tests" / "act_strength" / "src" / \
    "strength_parity_corpus.h"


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

SEEDS = tuple(range(1, 15))
STEPS = 300

# Strength's own operations, after ec_core_parity's 0-20.
OP_ATTEMPT, OP_BEGIN, OP_START_SET, OP_END_SET, OP_PHASE, OP_LIVE = \
    range(21, 27)

CLASSES = ("strength-rep-counter", "strength-bar-imu", "strength-lpt",
           "strength-flywheel", "strength-machine", "strength-pneumatic",
           "strength-force-gauge")

# The C order of the detail fields (enum radiant_strength_detail).
DETAILS = (("peak_velocity", "rom", "mpv"),
           ("concentric_ms", "eccentric_ms", "isometric_10ms"),
           ("mean_power", "peak_power", "peak_force"),
           ("load_concentric", "load_left", "load_eccentric"),
           ("time_to_peak_ms", "mean_eccentric_velocity", "balance"),
           ("mean_eccentric_power", "peak_eccentric_power", "mean_force"))
# radiant_act_strength_attempt_init()'s blanks
BLANK = {name: 0xFFFE for group in DETAILS for name in group}
BLANK.update(balance=0xFE, load_concentric=0xFFFF, load_left=0xFFFF,
             load_eccentric=0xFFFF)

F_BLE = 8   # run flag: RadiANT and BLE (ec_core_parity's flags below it)


def class_of(seed):
    return CLASSES[(seed - 1) % len(CLASSES)]


def strength_config(seed):
    """The reference device's configuration, with the V_ref rule and the
    stored caps varied by seed."""
    cfg = dict(R.REFERENCE[class_of(seed)].config)
    cfg["declarations"] = dict(cfg.get("declarations", {}))
    cfg["vl_first"] = seed % 3 == 0
    cfg["stored_sets"], cfg["stored_attempts"] = \
        (3, 12) if seed % 2 == 0 else (8, 64)
    return cfg


def config_blob(cfg):
    """The C replay's struct radiant_strength_config and features, packed:
    features (4), flags (two_sided, vl_first, never_partial), max_rate,
    stored sets (2), stored attempts (2), decls, d16[4], d17 (2+2), d18
    (2+2), d19, d22[3]."""
    d = cfg["declarations"]
    decls = 0
    for did in d:
        decls |= 1 << (did - 16)

    def g(did, *names):
        rec = d.get(did, {})
        return [rec.get(n, 0) for n in names]
    out = bytearray(cfg["features"].to_bytes(4, "little"))
    out.append(int(cfg.get("two_sided", False)) |
               int(cfg.get("vl_first", False)) << 1 |
               int(cfg.get("never_partial", False)) << 2)
    out.append(cfg.get("max_rate", 120))
    out += cfg["stored_sets"].to_bytes(2, "little")
    out += cfg["stored_attempts"].to_bytes(2, "little")
    out.append(decls)
    out += bytes(g(16, "method", "mount", "axis", "power_basis"))
    for v in g(17, "sample_rate_hz", "velocity_accuracy"):
        out += v.to_bytes(2, "little")
    for v in g(18, "max_load", "max_force"):
        out += v.to_bytes(2, "little")
    out += bytes(g(19, "display_unit"))
    out += bytes(g(22, "basis", "where", "source"))
    return bytes(out)


def make_strength(seed, flags):
    saved = A.random
    rec = P.Recorder(seed)

    class _R:
        @staticmethod
        def Random(_seed):
            return rec
    A.random = _R
    try:
        kw = strength_config(seed)
        if flags & P.F_OPEN:
            kw.update(policy=A.POLICY_OPEN, open_role=A.ROLE_HEAD_UNIT)
        c = A.Strength(clock=A.FakeClock(1000.0), seed=seed,
                       ble_level4=bool(flags & P.F_LEVEL4),
                       section28=S28.ComponentSection28(
                           x_auth=bool(flags & P.F_X_AUTH)), **kw)
    finally:
        A.random = saved
    c.kind_hold = class_of(seed) == "strength-force-gauge"
    return c, rec


class StrengthMixin:
    """The kind's commands, detection and history requests."""

    def strength_fields(self):
        r = self.rnd
        c = self.c
        roll = r.random()
        if roll < 0.18:
            return {"opcode": A.OP_STRENGTH_START_SET,
                    "target_reps": r.choice((0, 0, 3, 5, 252, 253))}
        if roll < 0.32:
            return {"opcode": A.OP_STRENGTH_END_SET}
        if roll < 0.45:
            cat, sub = r.choice(((0xFFFF, 0xFFFF), (1, 2), (1, 3), (7, 0),
                                 (0xFFFD, 1), (2, 0xFFFE)))
            return {"opcode": A.OP_STRENGTH_SET_EXERCISE, "category": cat,
                    "subtype": sub}
        if roll < 0.60:
            total = r.choice((0, 1600, 3200, 0xFFFF))
            left = r.choice((0xFFFD, 0xFFFF, total // 2 if total < 0xFFFF
                             else 5, total + 1 if total < 0xFFFE else 1))
            first = max(0, c.next_attempt + r.choice((0, 0, 1, 3, -1)))
            return {"opcode": A.OP_STRENGTH_RECORD_LOAD, "total": total,
                    "left": left, "first_attempt_id": first & 0xFFFF}
        if roll < 0.70:
            return {"opcode": A.OP_STRENGTH_SET_TYPE,
                    "set_flags": r.choice((0, 1, 2, 4, 8, 16, 0x1F, 0x20,
                                           0x40))}
        if roll < 0.76:
            return {"opcode": A.OP_STRENGTH_TARE}
        if roll < 0.86:
            return {"opcode": A.OP_GET_PARAMETER,
                    "parameter": r.randrange(16, 22)}
        pid = r.randrange(16, 21)
        width = 1 if pid in (17, 18) else 2
        value = r.choice({16: (0, 2, 30, 3600, 3601),
                          17: (0, 80, 100, 101),
                          18: (0, 10, 20, 40, 101),
                          19: (0, 100, 0xFFFC, 0xFFFD),
                          20: (0, 200, 0xFFFC)}[pid])
        return {"opcode": A.OP_SET_PARAMETER, "parameter": pid,
                "value": value, "value_length": width}

    def fields(self):
        if self.rnd.random() < 0.55:
            return self.strength_fields()
        return P.Run.fields(self)

    def request(self):
        r = self.rnd
        if r.random() < 0.6:
            fields = {"command_type": A.REQ_RECORDS,
                      "operand": r.randrange(0, 20),
                      "racp_opcode": r.choice((1, 1, 4)),
                      "operator": r.choice((1, 1, 3, 5, 6, 2)),
                      "times": 1, "acknowledged": 0,
                      "filter_type": r.choice((0x10, 0x11, 0x11, 1))}
            self.rx(A.encode_page(0, fields, page=A.PAGE_REQUEST))
            return
        P.Run.request(self)

    # -- the device's detection --------------------------------------------

    def attempt(self):
        r = self.rnd
        c = self.c
        hold = c.kind_hold and r.random() < 0.8
        mcv = r.choice((0, 150, 480, 500, 520, 700, 900))
        counted = r.random() < 0.85
        partial = r.random() < 0.1
        failed = r.random() < 0.06
        assisted = r.random() < 0.06
        side = r.choice((3, 3, 0, 1, 2))
        details = {}
        for group in DETAILS:
            for name in group:
                if r.random() < 0.5:
                    continue
                if name == "balance":
                    details[name] = r.randrange(0, 101)
                elif name == "load_eccentric":
                    details[name] = r.choice((1500, 3200))
                elif name.startswith("load"):
                    details[name] = r.choice((1600, 3200, 0xFFFF))
                else:
                    details[name] = r.randrange(0, 2000)
        c.attempt(mcv=mcv, counted=counted, partial=partial, failed=failed,
                  hold=hold, assisted=assisted, side=side, **details)
        blob = bytearray(mcv.to_bytes(2, "little"))
        blob.append(int(counted) | int(partial) << 1 | int(failed) << 2 |
                    int(assisted) << 3 | int(hold) << 4)
        blob.append(side)
        for group in DETAILS:
            for name in group:
                blob += details.get(name, BLANK[name]).to_bytes(2, "little")
        self.emit(OP_ATTEMPT, 0, bytes(blob))

    def strength_local(self):
        r = self.rnd
        c = self.c
        roll = r.random()
        if roll < 0.55:
            self.attempt()
            for _ in range(r.choice((0, 1, 2, 4, 8, 12))):
                self.message()       # the schedule drains the attempt
        elif roll < 0.63:
            c.begin_attempt()
            self.emit(OP_BEGIN)
        elif roll < 0.70:
            if c.current is None:
                target = r.choice((0, 0, 2, 4))
                c.start_set(target)
                self.emit(OP_START_SET, target)
        elif roll < 0.80:
            reason = r.choice((A.SET_END_LOCAL, A.SET_END_COMMAND, 4, 5, 6))
            c.end_set(reason)
            self.emit(OP_END_SET, reason)
        elif roll < 0.90:
            phase = r.randrange(0, 7)
            c.set_phase(phase)
            self.emit(OP_PHASE, phase)
        elif roll < 0.97:
            qid, value = r.randrange(18, 26), r.randrange(0, 0x7FFF)
            c.live_record(qid, value)
            self.emit(OP_LIVE, 0, bytes([qid]) + value.to_bytes(2, "little"))
        else:
            self.advance(31000)      # past the default rest timeout

    def strength_run(self, base_roll):
        """One step: the kind's own actions half the time."""
        r = self.rnd
        if r.random() < 0.3:
            self.strength_local()
            return
        base_roll()


class StrengthRun(StrengthMixin, P.Run):
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(3000 + seed)
        self.flags = P.F_X_AUTH if seed % 2 == 0 else 0
        self.x_auth = bool(self.flags)
        self.c, self.rec = make_strength(seed, self.flags)
        self.ops = []
        self.ctl = []
        self.steps = steps

    def emit(self, op, a=0, data=b"", expect=b""):
        self.ops.append((op, int(self.c.now), a, bytes(data), bytes(expect),
                         b""))

    def run(self):
        r = self.rnd
        for role in (A.ROLE_RIDER, A.ROLE_HEAD_UNIT, A.ROLE_SERVICE):
            self.pair(role)
        for _ in range(2):
            self.message()

        def base():
            roll = r.random()
            if roll < 0.45:
                self.message()
            elif roll < 0.70:
                self.command()
            elif roll < 0.74:
                self.repeat()
            elif roll < 0.84:
                self.request()
            elif roll < 0.88:
                self.local()
            else:
                self.advance(r.choice((5, 10, 60, 250, 1000)))
        for _ in range(self.steps):
            self.strength_run(base)
        for _ in range(40):
            self.message()
        return self


class StrengthBleRun(StrengthMixin, P.BleRun):
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(4000 + seed)
        self.flags = P.ble_flags(seed) | F_BLE
        self.x_auth = bool(self.flags & P.F_X_AUTH)
        self.c, self.rec = make_strength(seed, self.flags)
        self.ops = []
        self.ctl = []
        self.steps = steps
        self.seen = len(self.c.ble_out)
        self.addr_of = {}
        self.links = {}
        self.seq = {}
        self.ble_ids = []
        self.fresh = 0

    def racp_write(self):
        r = self.rnd
        if not self.links:
            return
        h = r.choice(list(self.links))
        op = r.choice((1, 1, 1, 4, 4, 3))
        value = bytearray([op, r.choice((0, 1, 1, 2, 3, 4, 5, 6))])
        if r.random() < 0.85:
            value.append(r.choice((0x10, 0x11, 0x11, 1, 0x12)))
            if r.random() < 0.7:
                value += r.randrange(0, 30).to_bytes(2, "little")
                if value[1] == 4 and r.random() < 0.8:
                    value += r.randrange(0, 40).to_bytes(2, "little")
        self.write(h, A.CHAR_RACP, bytes(value))

    def run(self):
        r = self.rnd
        for role in (A.ROLE_RIDER, A.ROLE_HEAD_UNIT):
            P.Run.pair(self, role)
        for _ in range(2):
            self.new_controller()
        self.connect(self._address(), False)                 # plain
        self.connect(self._address(), False, True, 2)        # encrypted
        self.message()

        def base():
            roll = r.random()
            if roll < 0.25:
                self.message()
            elif roll < 0.50:
                self.cp_write()
            elif roll < 0.62:
                self.racp_write()
            elif roll < 0.68:
                self.command()
            elif roll < 0.72:
                self.request()
            elif roll < 0.74:
                self.emit(P.OP_BLE_FEATURE, 0, b"", self.c.feature_value())
            elif roll < 0.77:
                links = self.bonded_links()
                if links:
                    self.disconnect(r.choice(links))
            elif roll < 0.80:
                self.reconnect()
            elif roll < 0.81:
                self.new_controller()
            elif roll < 0.85:
                self.local()
            else:
                self.advance(r.choice((5, 10, 60, 250, 1000)))
        for _ in range(self.steps):
            self.strength_run(base)
        for _ in range(40):
            self.message()
        return self


BLE_CHR = dict(P.BLE_CHR)
BLE_CHR.update({A.DATA_CHARS[A.KIND_STRENGTH]: 4, A.CHAR_STRENGTH_ATTEMPT: 5,
                A.CHAR_STRENGTH_SET: 6, A.CHAR_STRENGTH_LIVE: 7})
P.BLE_CHR.update(BLE_CHR)


def run_of(seed, steps):
    if seed <= 7:
        return StrengthRun(seed, steps).run()
    return StrengthBleRun(seed, steps).run()


def header(seeds=SEEDS, steps=STEPS):
    lines = [
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/* Generated by tools/ec_strength_parity.py - do not edit. The",
        " * reference model's strength transcripts for",
        " * test_strength_parity.c. */",
        "#ifndef STRENGTH_PARITY_CORPUS_H_",
        "#define STRENGTH_PARITY_CORPUS_H_",
        "",
        "#include <stdint.h>",
        "",
        "enum sp_op {",
        "\tS_RX, S_MSG, S_STEP, S_SLEEP, S_WAKE, S_POWER, S_LOCK, S_SENSOR,",
        "\tS_CONFIRM, S_BATTERY, S_FAULT, S_CLEAR_FAULTS, S_PAIR, S_FLASH,",
        "\tS_OPEN_WINDOW, S_CONNECT, S_BLE_PAIR, S_WRITE, S_DISCONNECT,",
        "\tS_FEATURE, S_ADV, S_ATTEMPT, S_BEGIN, S_START_SET, S_END_SET,",
        "\tS_PHASE, S_LIVE,",
        "};",
        "",
        "#define SF_X_AUTH %d" % P.F_X_AUTH,
        "#define SF_LEVEL4 %d" % P.F_LEVEL4,
        "#define SF_OPEN   %d" % P.F_OPEN,
        "#define SF_BLE    %d" % F_BLE,
        "",
        "/* `ble` (BLE runs): what the model sent on BLE during the step, each",
        " * value as link (0xFF every subscriber), enum radiant_ble_ecomp_chr,",
        " * length, the bytes. */",
        "struct sp_step {",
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
        "struct sp_draw {",
        "\tuint8_t bits;",
        "\tuint32_t value;",
        "};",
        "",
        "/* `config`: see tools/ec_strength_parity.py config_blob(). */",
        "struct sp_run {",
        "\tuint32_t seed;",
        "\tuint8_t flags;",
        "\tuint16_t nsteps;",
        "\tuint16_t ndraws;",
        "\tconst struct sp_step *steps;",
        "\tconst struct sp_draw *draws;",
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
            name = "sb%d" % len(pool)
            pool[key] = name
            lines.append("static const uint8_t %s[] = { %s };"
                         % (name, P.c_bytes(key)))
        return pool[key]

    for seed in seeds:
        run = run_of(seed, steps)
        rows = []
        for op, t, a, data, expect, ble in run.ops:
            rows.append("\t{ %d, %d, %d, %d, %d, %d, %s, %s, %s }," % (
                op, a & 0xFF, len(data), len(expect), len(ble), t,
                blob(data), blob(expect), blob(ble)))
        cfg = blob(config_blob(strength_config(seed)))
        lines.append("static const struct sp_step ss%d[] = {" % seed)
        lines.extend(rows)
        lines.append("};")
        lines.append("static const struct sp_draw sd%d[] = {" % seed)
        for bits, v in run.rec.draws:
            lines.append("\t{ %d, 0x%XU }," % (bits, v))
        if not run.rec.draws:
            lines.append("\t{ 0, 0 },")
        lines.append("};")
        table.append("\t{ %d, %d, %d, %d, ss%d, sd%d, %s }, /* %s */" % (
            seed, run.flags, len(run.ops), len(run.rec.draws), seed, seed,
            cfg, class_of(seed)))
    lines.append("")
    lines.append("static const struct sp_run sp_runs[] = {")
    lines.extend(table)
    lines.append("};")
    lines.append("")
    lines.append("#define SP_RUNS %d" % len(table))
    lines.append("")
    lines.append("#endif /* STRENGTH_PARITY_CORPUS_H_ */")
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
            print("%s is stale: run tools/ec_strength_parity.py" % OUT)
            return 1
        return 0
    OUT.parent.mkdir(parents=True, exist_ok=True)
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("%s: %d runs" % (OUT, len(SEEDS)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
