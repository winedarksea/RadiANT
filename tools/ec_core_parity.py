#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Randomized, seedable parity between radiant_act_core.c and the reference
model (tools/ant_component.py, tools/ant_section28.py).

    python tools/ec_core_parity.py                 write the corpus header
    python tools/ec_core_parity.py --check         fail if it is stale
    python tools/ec_core_parity.py --seed 9 --steps 400 --print

The reference model drives a component of ParityKind (below; the same kind
as radiant/tests/act/src/test_kind.c) through a random run, and records a
transcript: every frame given to it, every time step, every local action,
every random draw it made (its `getrandbits` widths and values), and every
message it sent, byte for byte. The transcripts are written as a C header,
radiant/tests/act/src/parity_corpus.h, that radiant/tests/act's
test_act_parity.c replays against the C core on native_sim: the C core is
fed the same inputs at the same times, its draws must ask for the same
widths in the same order (the recorded values are handed back), and every
message it sends must equal the model's. A transcript is a pure function of
(seed, steps), so the corpus is regenerated, not hand-edited.

What a run exercises (the C test's coverage is exactly this list):

- three RadiANT slots (route app, roles rider / head unit / service) and
  their commands as page 32 bursts: Request Control and Release Control,
  MOVE_TO (motion, supersession, completion after 100 ms), STOP, CANCEL,
  LOCK and UNLOCK, Get Parameter and Set Parameter (common parameters 1-8,
  in and out of range), Clear Fault, Describe Controller records, and
  opcodes the kind does not take (Set Mode, Hold, Calibrate, a kind
  opcode 0x15);
- the 14.1 check order: forged tags, repeats of an accepted burst (answered
  from the results, never re-run), retransmissions with an age so far, old
  counters, a wrong session check byte, maximum ages;
- `ri` frames (page 35): presses, releases and helds of three controls,
  repeats and bad tags, so the Input class and its gestures (default
  actions, long press and double windows, keep-alives) run on both;
- public page 70 requests (data pages 48-57, 80-82, parameters, events);
- local actions: lock, the activity sensor, the stationary confirmation,
  the battery, faults raised and cleared;
- sleep and wake (retained and not), power loss: new sessions, cause 0/3;
- section 28 at the component with X_AUTH on in every other seed: the key
  epoch, page 1 byte 7 window tags, page 49 subpage 3, the root set after
  each accepted Request Control (and its frames on page 60);
- time: 5 ms ticks between messages, idle gaps to 3 s, message periods of
  the kind (250 ms).

Not covered here (the ztest suites cover them directly, or Phase 3c/4
will): BLE (the C core's BLE entry points), the pairing window's X25519
exchange (test_act_core.c runs it end to end), an input map written by
Set Parameter, teach, the standby grid.
"""

from __future__ import annotations

import argparse
import importlib.util
import os
import random
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
OUT = REPO / "radiant" / "tests" / "act" / "src" / "parity_corpus.h"

SEEDS = tuple(range(1, 13))
STEPS = 260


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

# Transcript operations (the C test's enum, in this order).
OP_RX, OP_MSG, OP_STEP, OP_SLEEP, OP_WAKE, OP_POWER, OP_LOCK, OP_SENSOR, \
    OP_CONFIRM, OP_BATTERY, OP_FAULT, OP_CLEAR_FAULTS, OP_PAIR, \
    OP_FLASH = range(14)

PERIOD_MS = 250
TICK_MS = 5


class Recorder:
    """random.Random that records each getrandbits(n) it answers."""

    def __init__(self, seed):
        self.rng = random.Random(seed)
        self.draws = []

    def getrandbits(self, n):
        v = self.rng.getrandbits(n)
        self.draws.append((n, v))
        return v


class ParityKind(A._Moving):
    """Kind 0 with MOVE_TO (done 100 ms after it starts), a lock, and a
    page 1 of the core's state: 01, position, mode, locked, last state |
    last slot << 4, FF, FF, byte 7 the core's."""

    kind = A.KIND_COMMON
    has_lock = True
    motion_ops = (A.OP_MOVE_TO,)
    kind_ops = {}

    def __init__(self, **kw):
        self.position = 0
        A.Component.__init__(self, **kw)

    def op_move_to(self, proc):
        if self._gate_or_refuse(proc):
            return
        self._supersede_motion(proc)
        proc.data["target"] = proc.fields["target"]
        self._set(proc, A.EXECUTING, A.R_NONE)

    def tick_kind(self):
        m = self.motion
        if m is not None and m.state == A.EXECUTING and \
                self.now - m.arrived >= 100:
            self.position = m.data["target"]
            self._done(m)

    def kind_page(self, page):
        if page != 1:
            return None
        state, slot = self.last_byte()
        return bytes([1, self.position & 0xFF, self.mode, int(self.locked),
                      (state & 0x0F) | (slot & 0x0F) << 4, 0xFF, 0xFF, 0xFF])


def make(seed, x_auth):
    """A ParityKind whose RNG records its draws."""
    saved = A.random
    rec = Recorder(seed)

    class _R:
        @staticmethod
        def Random(_seed):
            return rec
    A.random = _R
    try:
        c = ParityKind(clock=A.FakeClock(1000.0), seed=seed,
                       section28=S28.ComponentSection28(x_auth=x_auth))
    finally:
        A.random = saved
    return c, rec


class Run:
    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(1000 + seed)
        self.x_auth = seed % 2 == 0
        self.c, self.rec = make(seed, self.x_auth)
        self.ops = []          # (op, t, a, data, expect)
        self.ctl = []          # per slot: dict(k, slot, counter, bursts)
        self.steps = steps

    # -- recording --------------------------------------------------------

    def emit(self, op, a=0, data=b"", expect=b""):
        self.ops.append((op, int(self.c.now), a, bytes(data), bytes(expect)))

    def advance(self, ms):
        end = self.c.now + ms
        while self.c.now < end:
            self.c.clock.advance(min(TICK_MS, end - self.c.now))
            self.c.tick()
        self.emit(OP_STEP, int(ms))

    def message(self):
        tx = self.c.radiant_message()
        data = b"".join(bytes(p) for p in tx.packets)
        self.emit(OP_MSG, len(tx.packets), b"", data)
        self.advance(PERIOD_MS)

    # -- the controllers --------------------------------------------------

    def pair(self, role):
        k = bytes(self.rnd.getrandbits(8) for _ in range(16))
        got = self.c.pair_radiant(k, route=A.ROUTE_APP, role=role)
        self.emit(OP_PAIR, role, k, (got & 0xFF).to_bytes(1, "little"))
        if got >= 0:
            self.ctl.append({"k": k, "slot": got, "counter": 1,
                             "bursts": []})

    def burst(self, ctl, fields, code=0, counter=None, age=0):
        c = self.c
        if counter is None:
            counter = ctl["counter"]
            ctl["counter"] += 1
        body = A.encode_control_point(c.kind, fields)
        k_sess = A.k_session(ctl["k"], c.session_id, c.devnum)
        data = A.encode_command_burst(k_sess, c.device_type, c.devnum,
                                      c.session_id, ctl["slot"], code,
                                      counter, age, body)
        ctl["bursts"].append((data, c.now, counter, code, body))
        return data

    def rx(self, data):
        self.c.radiant_receive(data)
        self.emit(OP_RX, 0, data)

    def fields(self):
        r = self.rnd
        menu = [
            (6, lambda: {"opcode": A.OP_REQUEST_CONTROL,
                         "description_revision": 0xFF,
                         "battery": r.choice((90, 5, 0xFF)),
                         "battery_status": 0}),
            (2, lambda: {"opcode": A.OP_RELEASE_CONTROL}),
            (10, lambda: {"opcode": A.OP_MOVE_TO,
                          "target": r.choice((0, 10, 40, 99, 100, 200))}),
            (2, lambda: {"opcode": A.OP_STOP}),
            (1, lambda: {"opcode": A.OP_CANCEL}),
            (2, lambda: {"opcode": A.OP_LOCK}),
            (2, lambda: {"opcode": A.OP_UNLOCK}),
            (3, lambda: {"opcode": A.OP_GET_PARAMETER,
                         "parameter": r.randrange(0, 12)}),
            (3, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 1,
                         "value": r.choice((0, 30, 600, 3600, 65535)),
                         "value_length": 2}),
            (1, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 2,
                         "value": r.randrange(0, 4), "value_length": 1}),
            (1, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 3,
                         "value": r.randrange(0, 70), "value_length": 2}),
            (1, lambda: {"opcode": A.OP_CLEAR_FAULT}),
            (1, lambda: {"opcode": A.OP_DESCRIBE,
                         "record": r.randrange(0, 9), "b1": 1, "b2": 9,
                         "b3": 0xFF, "b4": 0, "b5": 1, "b6": 0}),
            (1, lambda: {"opcode": A.OP_SET_MODE, "mode": 1}),
            (1, lambda: {"opcode": A.OP_HOLD}),
            (1, lambda: {"opcode": A.OP_CALIBRATE, "p0": 0}),
        ]
        total = sum(w for w, _ in menu)
        pick = r.randrange(total)
        for w, f in menu:
            if pick < w:
                return f()
            pick -= w
        raise AssertionError

    def command(self):
        r = self.rnd
        ctl = r.choice(self.ctl)
        try:
            fields = self.fields()
            code = r.choice((0, 0, 0, 3, 7, 15))
            data = bytearray(self.burst(ctl, fields, code))
        except (ValueError, KeyError):
            return
        roll = r.random()
        if roll < 0.06:
            data[16 + r.randrange(8)] ^= 1 << r.randrange(8)   # forged
        elif roll < 0.09:
            data[2] ^= 0x01                 # the wrong session check byte
        self.rx(bytes(data))

    def kind_opcode(self):
        ctl = self.rnd.choice(self.ctl)
        c = self.c
        body = bytes([0x15, 1])
        k_sess = A.k_session(ctl["k"], c.session_id, c.devnum)
        counter = ctl["counter"]
        ctl["counter"] += 1
        self.rx(A.encode_command_burst(k_sess, c.device_type, c.devnum,
                                       c.session_id, ctl["slot"], 0, counter,
                                       0, body))

    def repeat(self):
        ctl = self.rnd.choice(self.ctl)
        if not ctl["bursts"]:
            return
        data, t0, counter, code, body = self.rnd.choice(ctl["bursts"][-4:])
        if self.rnd.random() < 0.5:
            self.rx(data)                   # the same bytes again
            return
        c = self.c
        age = A.age_so_far_byte(c.now - t0)
        if age >= A.MAX_AGE_SO_FAR:
            return
        k_sess = A.k_session(ctl["k"], c.session_id, c.devnum)
        self.rx(A.encode_command_burst(k_sess, c.device_type, c.devnum,
                                       c.session_id, ctl["slot"], code,
                                       counter, age, body))

    def ri(self):
        """A page 35 frame: a press, a release or a held of control 0-2,
        sometimes repeated as sent (a lost answer) or with a bad tag."""
        r = self.rnd
        ctl = r.choice(self.ctl)
        c = self.c
        control = r.randrange(3)
        press = ctl.setdefault("press", {}).get(control, 0)
        action = r.choice((1, 1, 0, 0, 2))
        if action == 1:
            press = (press + 1) & 0xFF
            ctl["press"][control] = press
        counter = ctl["counter"]
        ctl["counter"] += 1
        k_sess = A.k_session(ctl["k"], c.session_id, c.devnum)
        frame = bytearray(A.encode_ri(k_sess, c.device_type, c.devnum,
                                      c.session_id, ctl["slot"], control,
                                      action, press, counter,
                                      r.choice((0, 0, 1, 4, 15))))
        if r.random() < 0.05:
            frame[4 + r.randrange(4)] ^= 1
        self.rx(bytes(frame))
        if r.random() < 0.15:
            self.rx(bytes(frame))

    def old_counter(self):
        ctl = self.rnd.choice(self.ctl)
        if ctl["counter"] < 3:
            return
        self.burst(ctl, {"opcode": A.OP_MOVE_TO, "target": 1},
                   counter=ctl["counter"] - 2)
        self.rx(ctl["bursts"][-1][0])

    def request(self):
        r = self.rnd
        if r.random() < 0.2:
            fields = {"command_type": A.REQ_RECORDS, "operand": 0,
                      "racp_opcode": 1, "operator": r.choice((1, 5, 6)),
                      "times": 1, "acknowledged": 0, "filter_type": 1}
        else:
            page = r.choice((48, 49, 50, 51, 52, 53, 57, 80, 81, 82, 1, 33))
            fields = {"command_type": A.REQ_DATA_PAGE, "serial": 0xFFFF,
                      "descriptor_1": r.randrange(0, 12),
                      "descriptor_2": r.choice((0, 1, 2, 0xFF)),
                      "times": r.randrange(1, 3), "acknowledged": 0,
                      "page": page}
        self.rx(A.encode_page(0, fields, page=A.PAGE_REQUEST))

    # -- local actions ----------------------------------------------------

    def local(self):
        r = self.rnd
        c = self.c
        pick = r.randrange(9)
        if pick == 0:
            c.lock_now()
            self.emit(OP_LOCK)
        elif pick == 1:
            v = r.choice((None, True, False))
            c.set_sensor(v)
            self.emit(OP_SENSOR, {None: 0xFF, True: 1, False: 0}[v])
        elif pick == 2:
            c.confirm_stationary()
            self.emit(OP_CONFIRM)
        elif pick == 3:
            v = r.choice((80, 9, 50))
            c.set_battery(v)
            self.emit(OP_BATTERY, v)
        elif pick == 4:
            sev, part, fail = r.randrange(3), r.randrange(4), r.randrange(4)
            c.raise_fault(severity=sev, part=part, failure=fail)
            self.emit(OP_FAULT, 0, bytes([sev, part, fail]))
        elif pick == 5:
            c.clear_faults()
            self.emit(OP_CLEAR_FAULTS)
        elif pick == 6:
            c.sleep()
            self.emit(OP_SLEEP)
            self.advance(r.choice((100, 2000)))
            ret = r.random() < 0.7
            c.wake(retained=ret)
            self.emit(OP_WAKE, int(ret))
        elif pick == 7:
            cause = r.randrange(3)
            c.power_loss(cause)
            self.emit(OP_POWER, cause)
        else:
            self.advance(r.choice((5, 40, 600, 3000)))

    # -- the run ----------------------------------------------------------

    def run(self):
        r = self.rnd
        for role in (A.ROLE_RIDER, A.ROLE_HEAD_UNIT, A.ROLE_SERVICE):
            self.pair(role)
        for _ in range(2):
            self.message()
        # every third seed is calm: the queues drain and the routine
        # rotation (discovery, cadence pages, faults, X_AUTH windows) runs
        calm = self.seed % 3 == 0
        for _ in range(self.steps):
            roll = r.random()
            if calm and r.random() < 0.6:
                self.message()
                continue
            if roll < 0.40:
                self.message()
            elif roll < 0.68:
                self.command()
            elif roll < 0.74:
                self.repeat()
            elif roll < 0.76:
                self.old_counter()
            elif roll < 0.78:
                self.kind_opcode()
            elif roll < 0.80:
                self.request()
            elif roll < 0.83:
                self.ri()
            elif roll < 0.88:
                self.local()
            else:
                self.advance(r.choice((5, 10, 60, 250)))
        for _ in range(6):
            self.message()
        return self


def c_bytes(data):
    return ", ".join("0x%02X" % b for b in data)


def header(seeds=SEEDS, steps=STEPS):
    lines = [
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/* Generated by tools/ec_core_parity.py - do not edit. The",
        " * reference model's transcripts for test_act_parity.c. */",
        "#ifndef PARITY_CORPUS_H_",
        "#define PARITY_CORPUS_H_",
        "",
        "#include <stdint.h>",
        "",
        "enum parity_op {",
        "\tP_RX, P_MSG, P_STEP, P_SLEEP, P_WAKE, P_POWER, P_LOCK, P_SENSOR,",
        "\tP_CONFIRM, P_BATTERY, P_FAULT, P_CLEAR_FAULTS, P_PAIR, P_FLASH,",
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
                         % (name, c_bytes(key)))
        return pool[key]

    for seed in seeds:
        run = Run(seed, steps).run()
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
        table.append("\t{ %d, %d, %d, %d, ps%d, pd%d }," % (
            seed, int(run.x_auth), len(run.ops), len(run.rec.draws), seed,
            seed))
    lines.append("")
    lines.append("static const struct parity_run parity_runs[] = {")
    lines.extend(table)
    lines.append("};")
    lines.append("")
    lines.append("#define PARITY_RUNS %d" % len(table))
    lines.append("")
    lines.append("#endif /* PARITY_CORPUS_H_ */")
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
        run = Run(args.seed, args.steps).run()
        for op, t, a, data, expect in run.ops:
            print(t, op, a, data.hex().upper(), expect.hex().upper())
        print("draws", run.rec.draws)
        return 0
    text = header()
    if args.check:
        have = OUT.read_text(encoding="utf-8").replace("\r\n", "\n") \
            if OUT.exists() else None
        if have != text:
            print("%s is stale: run tools/ec_core_parity.py" % OUT)
            return 1
        return 0
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("%s: %d runs" % (OUT, len(SEEDS)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
