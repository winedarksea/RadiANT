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
  the kind (250 ms);
- the wider command menu (extra_fields): Query, Keep Alive, Input (actions
  0-3), Apply Preset, Restore, Reset Counters, Get Descriptor, Remove
  Controller (its own slot, another's, a slot that is not there), Set Role,
  Open Window (each window), Teach, Set Parameter of the input map
  (parameter 9, entries in and past the list) and Set Parameter at a length
  its type does not fix;
- the configuration-app role, new pairings during a run (some pending), a
  raw Add-On body on page 32, and short scenarios: a move superseded, a
  move cancelled, a flash write failing under Remove Controller and then
  succeeding (the root rotation);
- the stale-session answer's clear window (page 48 and page 33 only).

Not covered here (the ztest suites cover them directly, or Phase 4
will): the pairing window's X25519 exchange (test_act_core.c runs it end
to end), teach completed by a press (test_act_fixes.c), the standby grid.

`--ble` writes a second corpus, radiant/tests/ble_ecomp/src/
ble_parity_corpus.h, for the BLE binding (BleRun below): the same kind and
RadiANT traffic, plus BLE links driven through the model's ble_connect,
ble_pair, ble_write and ble_disconnect, and the C side is the core *and*
radiant_ble_ecomp_core.c. Each step also carries every notification and
indication the model sent during it (ble_out), and the C test checks its
outbound queue gives the same values to the same links in the same order.
What a BLE run adds:

- links: bonded controllers paired in an app window (configuration app)
  and a remote window (rider remote), under open pairing on every fourth
  seed (the declared role); an unencrypted link and an encrypted link
  that is not bonded; disconnects and reconnects;
- Control Point writes: the RadiANT command menu, INPUT with request
  sequences and repeats of them (answered, never re-run), Add Controller
  (RadiANT key, BLE address), Remove Controller (a BLE slot too), Open
  Pairing Window, Query, an empty write; level 4 declared on every fourth
  seed (a level 2 link is refused), Add Controller refused below level 4
  on every seed (it carries a key, 10.2), and the maker's level 4 for
  everything on seeds 9 and 10 (a bond below level 4 refused);
- RACP: Report, Report Number, Abort and Delete, operators 0-6, the
  event filter and a kind stream filter;
- Feature (Read Long's whole value) and the advertising service data.

One rule is the binding's, not the model's: a procedure's later Control
Point and Status values go to the link its controller holds now (the
model keeps the link that wrote it, which may have closed); BleRun maps a
closed link's values onto the same controller's open link, or drops them.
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

# 13 and 14: a configuration app's CANCEL and STOP while riding (section 8)
SEEDS = tuple(range(1, 15))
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
        # the RadiANT corpus's wider menu (BleRun keeps its own stream)
        self.extended = True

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

    def pair(self, role, pending=False):
        k = bytes(self.rnd.getrandbits(8) for _ in range(16))
        got = self.c.pair_radiant(k, route=A.ROUTE_APP, role=role,
                                  pending=pending)
        data = k + (b"\x01" if pending else b"")
        self.emit(OP_PAIR, role, data, (got & 0xFF).to_bytes(1, "little"))
        if got >= 0:
            self.ctl = [x for x in self.ctl if x["slot"] != got]
            self.ctl.append({"k": k, "slot": got, "counter": 1,
                             "bursts": []})

    def prune(self):
        """Forget controllers whose slot was removed (or reused)."""
        self.ctl = [x for x in self.ctl
                    if self.c.slot_of(x["slot"]) is not None and
                    self.c.slot_of(x["slot"]).k_slot == x["k"]]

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
            # each at the length its type fixes (15.1): pid 2 two bytes,
            # pid 3 one byte
            (1, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 2,
                         "value": r.choice((0, 1, 2, 3, 600)),
                         "value_length": 2}),
            (1, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 3,
                         "value": r.randrange(0, 70), "value_length": 1}),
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

    def extra_fields(self, ctl):
        """The rest of the common opcodes (R-D 12, R-D 4): Query, Keep
        Alive, Input, presets, Reset Counters, Get Parameter Descriptor,
        Remove Controller (its own slot and another), Set Controller Role,
        Open Pairing Window, Teach, the input map (parameter 9), and Set
        Parameter at a length its type does not fix."""
        r = self.rnd
        other = r.choice(self.ctl)["slot"]
        req = A.encode_page(0, {
            "command_type": A.REQ_DATA_PAGE, "serial": 0xFFFF,
            "descriptor_1": r.choice((0, 1, 9, 0xFF)),
            "descriptor_2": r.choice((0, 1, 0xFF)), "times": 1,
            "acknowledged": 0,
            "page": r.choice((48, 49, 50, 51, 52, 53, 57))},
            page=A.PAGE_REQUEST)
        entry = bytes([r.choice((0x00, 0x10, 0x20, 0x30)) | ctl["slot"],
                       r.randrange(3), r.choice((1, 2, 9)),
                       r.choice((0x01, 0x02, 0x03, 0x0A, 0xF1)),
                       r.randrange(0, 5)])
        menu = [
            (2, lambda: {"opcode": A.OP_QUERY, "query": req[1:8].hex()}),
            (1, lambda: {"opcode": A.OP_KEEP_ALIVE,
                         "procedure": r.choice((0, ctl["counter"] - 1)) &
                         0xFFFF}),
            (3, lambda: {"opcode": A.OP_INPUT,
                         "request_sequence": r.randrange(256),
                         "control_id": r.randrange(3),
                         "function": r.choice((1, 2, 9)),
                         "action": r.choice((1, 1, 0, 2, 3)),
                         "press_id": r.randrange(1, 6),
                         "press_age_10ms": r.choice((0, 0, 30))}),
            (1, lambda: {"opcode": A.OP_APPLY_PRESET, "preset": 1}),
            (1, lambda: {"opcode": A.OP_RESTORE_PREVIOUS}),
            (1, lambda: {"opcode": A.OP_RESET_COUNTERS, "group": 0xFF}),
            (1, lambda: {"opcode": A.OP_GET_DESCRIPTOR,
                         "parameter": r.randrange(0, 12),
                         "subpage": r.choice((0, 1, 0x10))}),
            (1, lambda: {"opcode": A.OP_REMOVE_CONTROLLER,
                         "slot": r.choice((ctl["slot"], other, 14))}),
            (1, lambda: {"opcode": A.OP_SET_ROLE, "slot": other,
                         "role": r.choice((0, 1, 2, 4, 9))}),
            (1, lambda: {"opcode": A.OP_OPEN_WINDOW,
                         "window": r.choice((1, 2, 3))}),
            (2, lambda: {"opcode": A.OP_TEACH, "step": r.randrange(5),
                         "action": r.choice((0x01, 0x02)),
                         "value": r.choice((1, 0xFF))}),
            (2, lambda: {"opcode": A.OP_SET_PARAMETER,
                         "parameter": A.P_INPUT_MAP,
                         "index": r.randrange(0, 17),
                         "value": int.from_bytes(entry if r.random() < 0.8
                                                 else b"\xFF" * 5, "little"),
                         "value_length": 5}),
            (1, lambda: {"opcode": A.OP_SET_PARAMETER, "parameter": 3,
                         "value": r.randrange(0, 70), "value_length": 2}),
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
            if getattr(self, "extended", False) and r.random() < 0.3:
                fields = self.extra_fields(ctl)
            else:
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
        if getattr(self, "extended", False):
            self.prune()

    def scenario(self):
        """Outcomes a random command rarely reaches: a motion cancelled or
        superseded before it completes, and a removal that cannot be
        written (X_AUTH fails closed: Remove Controller ends failed)."""
        r = self.rnd
        ctl = r.choice(self.ctl)
        pick = r.randrange(3)
        self.rx(self.burst(ctl, {"opcode": A.OP_MOVE_TO,
                                 "target": r.choice((20, 80))}))
        if pick == 0:
            self.rx(self.burst(ctl, {"opcode": A.OP_CANCEL}))
        elif pick == 1:
            self.rx(self.burst(ctl, {"opcode": A.OP_MOVE_TO, "target": 50}))
        else:
            self.c.s28.flash_ok = False
            self.emit(OP_FLASH, 0)
            # its own slot: every role may remove that one (28.1.6)
            self.rx(self.burst(ctl, {"opcode": A.OP_REMOVE_CONTROLLER,
                                     "slot": ctl["slot"]}))
            self.c.s28.flash_ok = True
            self.emit(OP_FLASH, 1)
            self.prune()

    def add_on_radiant(self):
        """Add Controller on page 32: written over BLE only (15.1)."""
        ctl = self.rnd.choice(self.ctl)
        c = self.c
        body = bytes([A.OP_ADD_CONTROLLER, 0, 0, 1, 2, 3, 4, 5])
        k_sess = A.k_session(ctl["k"], c.session_id, c.devnum)
        counter = ctl["counter"]
        ctl["counter"] += 1
        self.rx(A.encode_command_burst(k_sess, c.device_type, c.devnum,
                                       c.session_id, ctl["slot"], 0, counter,
                                       0, body))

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
        pick = r.randrange(10 if getattr(self, "extended", False) else 9)
        if pick == 9:
            # a failed flash write and its recovery: X_AUTH fails closed
            ok = r.random() < 0.6
            c.s28.flash_ok = ok
            self.emit(OP_FLASH, int(ok))
            return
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
            v = r.choice((80, 9, 50, 3))  # 3: critical (owner ruling 44)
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
        # `extended` (this corpus, not the kind corpora built on Run, whose
        # C replays take the original menu): the configuration-app role,
        # pairings during the run, Add-On bodies and the scenarios
        ext = getattr(self, "extended", False)
        roles = (A.ROLE_RIDER, A.ROLE_HEAD_UNIT, A.ROLE_SERVICE,
                 A.ROLE_CONFIG_APP)
        for _ in range(self.steps):
            if ext and not self.ctl:
                self.pair(r.choice(roles))
            roll = r.random()
            if calm and r.random() < 0.6:
                self.message()
                continue
            if ext:
                if r.random() < 0.03:
                    # a new controller: the table fills (and refuses), and
                    # a pending slot takes Request Control and nothing else
                    self.pair(r.choice(roles), pending=r.random() < 0.3)
                    continue
                if r.random() < 0.01:
                    self.add_on_radiant()
                    continue
                if r.random() < 0.04:
                    self.scenario()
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
    ap.add_argument("--ble", action="store_true",
                    help="the BLE binding's corpus (ble_parity_corpus.h)")
    args = ap.parse_args(argv)
    if args.ble:
        return ble_main(args)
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


# --------------------------------------------------------------------------
# The BLE binding (radiant_ble_ecomp_core.c): --ble
# --------------------------------------------------------------------------

BLE_OUT = REPO / "radiant" / "tests" / "ble_ecomp" / "src" / \
    "ble_parity_corpus.h"
BLE_SEEDS = tuple(range(1, 11))
BLE_STEPS = 240

OP_OPEN_WINDOW, OP_BLE_CONNECT, OP_BLE_PAIR, OP_BLE_WRITE, \
    OP_BLE_DISCONNECT, OP_BLE_FEATURE, OP_BLE_ADV = range(14, 21)

# enum radiant_ble_ecomp_chr
BLE_CHR = {A.CHAR_CONTROL_POINT: 0, A.CHAR_STATUS: 1, A.CHAR_EVENT: 2,
           A.CHAR_RACP: 3}
BLE_ALL = 0xFF

# run flags (the C replay's configuration)
F_X_AUTH, F_LEVEL4, F_OPEN, F_L4_ALL = 1, 2, 4, 8
# The core's own BLE runs only (the kinds' BLE runs take ble_flags alone):
# the maker's level 4 for everything (10.2, CONFIG_RADIANT_BLE_ECOMP_L4_ALL),
# which declares level 4 as well.
L4_ALL_SEEDS = (9, 10)


def ble_flags(seed):
    f = F_X_AUTH if seed % 2 == 0 else 0
    if seed % 4 == 3:
        f |= F_LEVEL4
    if seed % 4 == 1:
        f |= F_OPEN
    return f


def make_ble(seed, flags):
    saved = A.random
    rec = Recorder(seed)

    class _R:
        @staticmethod
        def Random(_seed):
            return rec
    A.random = _R
    try:
        kw = {}
        if flags & F_OPEN:
            kw.update(policy=A.POLICY_OPEN, open_role=A.ROLE_HEAD_UNIT)
        c = ParityKind(clock=A.FakeClock(1000.0), seed=seed,
                       ble_level4=bool(flags & F_LEVEL4),
                       section28=S28.ComponentSection28(
                           x_auth=bool(flags & F_X_AUTH)), **kw)
    finally:
        A.random = saved
    c.ble_l4_all = bool(flags & F_L4_ALL)
    return c, rec


class BleRun(Run):
    """Run's RadiANT traffic and local actions, plus BLE links."""

    def __init__(self, seed, steps):
        self.seed = seed
        self.rnd = random.Random(2000 + seed)
        self.flags = ble_flags(seed)
        if seed in L4_ALL_SEEDS:
            self.flags |= F_L4_ALL | F_LEVEL4
        self.x_auth = bool(self.flags & F_X_AUTH)
        self.c, self.rec = make_ble(seed, self.flags)
        self.ops = []       # (op, t, a, data, expect, ble)
        self.ctl = []
        self.steps = steps
        self.seen = len(self.c.ble_out)
        self.addr_of = {}   # handle -> address (hex), every link ever
        self.links = {}     # open handle -> "bonded" | "plain" | "open"
        self.seq = {}       # address -> (last request sequence, fields)
        self.ble_ids = []   # addresses that were given a slot
        self.fresh = 0

    def _address(self):
        self.fresh += 1
        return "C0FFEE%06X" % (self.seed << 12 | self.fresh)

    def _remap(self, tx):
        if tx.conn is None:
            return BLE_ALL
        if tx.conn in self.c.conns:
            return tx.conn
        addr = self.addr_of.get(tx.conn)
        for h, c in self.c.conns.items():
            if c.address == addr and c.bonded:
                return h
        return None

    def emit(self, op, a=0, data=b"", expect=b""):
        blob = bytearray()
        for tx in self.c.ble_out[self.seen:]:
            link = self._remap(tx)
            if link is None:
                continue
            blob += bytes([link, BLE_CHR[tx.char], len(tx.value)]) + tx.value
        self.seen = len(self.c.ble_out)
        self.ops.append((op, int(self.c.now), a, bytes(data), bytes(expect),
                         bytes(blob)))

    # -- links ------------------------------------------------------------

    def connect(self, address, bonded, encrypted=False, level=1):
        h = self.c.ble_connect(address, bonded=bonded, encrypted=encrypted,
                               level=level)
        conn = self.c.conns[h]
        self.addr_of[h] = address
        self.links[h] = "bonded" if conn.bonded else \
            ("plain" if not conn.encrypted else "open")
        self.emit(OP_BLE_CONNECT, h, bytes.fromhex(address) + bytes(
            [int(conn.bonded), int(conn.encrypted), conn.level]))
        return h

    def pair(self, h, level):
        got = self.c.ble_pair(h, level=level)
        if got >= 0:
            self.links[h] = "bonded"
            if self.addr_of[h] not in self.ble_ids:
                self.ble_ids.append(self.addr_of[h])
        self.emit(OP_BLE_PAIR, h, bytes([level]), bytes([got & 0xFF]))

    def disconnect(self, h):
        self.c.ble_disconnect(h)
        del self.links[h]
        self.emit(OP_BLE_DISCONNECT, h)

    def write(self, h, char, value):
        att = self.c.ble_write(h, char, value)
        self.emit(OP_BLE_WRITE, h, bytes([BLE_CHR[char]]) + bytes(value),
                  bytes([att]))

    def window(self, w):
        self.c.open_window(w)
        self.emit(OP_OPEN_WINDOW, w)

    def bonded_links(self):
        return [h for h, k in self.links.items() if k == "bonded"]

    def new_controller(self):
        r = self.rnd
        level = 4 if (self.flags & F_LEVEL4) and r.random() < 0.6 else 2
        if not (self.flags & F_OPEN) or r.random() < 0.4:
            self.window(r.choice((A.WINDOW_APP, A.WINDOW_REMOTE)))
        h = self.connect(self._address(), False)
        self.pair(h, level)

    def reconnect(self):
        open_addrs = {self.addr_of[h] for h in self.links}
        idle = [a for a in self.ble_ids if a not in open_addrs]
        if not idle:
            return
        # a bond comes back at its level: level 4 is the only one under
        # F_L4_ALL; elsewhere 2 (a level 4 bond's writes then refused)
        self.connect(self.rnd.choice(idle), True, True,
                     4 if self.flags & F_L4_ALL else 2)

    # -- writes -----------------------------------------------------------

    def cp_fields(self):
        r = self.rnd
        roll = r.random()
        if roll < 0.25:
            return {"opcode": A.OP_INPUT, "control_id": r.randrange(3),
                    "function": r.choice((1, 2, 9)),
                    "action": r.choice((1, 1, 0, 2)),
                    "press_id": r.randrange(1, 8), "press_age_10ms": 0}
        if roll < 0.29:
            return {"opcode": A.OP_REMOVE_CONTROLLER,
                    "slot": r.randrange(0, 9)}
        if roll < 0.32:
            if r.random() < 0.5:
                return {"opcode": A.OP_ADD_CONTROLLER,
                        "role": r.choice((0, 2, 4)), "transport": 0,
                        "k_slot": bytes(r.getrandbits(8)
                                        for _ in range(16)).hex()}
            return {"opcode": A.OP_ADD_CONTROLLER, "role": 0, "transport": 1,
                    "address_type": 0, "address": self._address()}
        if roll < 0.34:
            return {"opcode": A.OP_OPEN_WINDOW,
                    "window": r.choice((1, 2))}
        if roll < 0.37:
            return {"opcode": A.OP_QUERY,
                    "query": bytes([0xFF, 0xFF, r.randrange(0, 12), 0xFF,
                                    r.choice((48, 49, 52, 57)), 1,
                                    1]).hex()}
        return self.fields()

    def cp_write(self):
        r = self.rnd
        if not self.links:
            return
        h = r.choice(list(self.links))
        addr = self.addr_of[h]
        if r.random() < 0.1 and self.seq.get(addr):
            # a repeat of the last INPUT: answered, never run again
            fields = dict(self.seq[addr][1])
        else:
            try:
                fields = self.cp_fields()
            except (ValueError, KeyError):
                return
            if fields["opcode"] in self.c.relative_ops:
                n = (self.seq.get(addr, (0, None))[0] + 1) & 0xFF
                fields["request_sequence"] = n
                self.seq[addr] = (n, fields)
        try:
            value = A.encode_control_point(self.c.kind, fields)
        except (ValueError, KeyError):
            return
        if r.random() < 0.02:
            value = b""
        self.write(h, A.CHAR_CONTROL_POINT, value)

    def racp_write(self):
        r = self.rnd
        if not self.links:
            return
        h = r.choice(list(self.links))
        op = r.choice((1, 1, 1, 4, 4, 3, 2))
        value = bytearray([op, r.randrange(0, 7)])
        if r.random() < 0.6:
            value.append(r.choice((1, 1, 1, 0x10)))
            if r.random() < 0.7:
                value += r.randrange(0, 40).to_bytes(2, "little")
        self.write(h, A.CHAR_RACP, bytes(value))

    def run(self):
        r = self.rnd
        for role in (A.ROLE_RIDER, A.ROLE_HEAD_UNIT):
            Run.pair(self, role)
        for _ in range(2):
            self.new_controller()
        self.connect(self._address(), False)                 # plain
        self.connect(self._address(), False, True, 2)        # encrypted
        self.message()
        for _ in range(self.steps):
            roll = r.random()
            if roll < 0.25:
                self.message()
            elif roll < 0.50:
                self.cp_write()
            elif roll < 0.58:
                self.racp_write()
            elif roll < 0.64:
                self.command()
            elif roll < 0.66:
                self.ri()
            elif roll < 0.69:
                self.emit(OP_BLE_FEATURE, 0, b"", self.c.feature_value())
            elif roll < 0.71:
                self.emit(OP_BLE_ADV, 0, b"", self.c.advertising())
            elif roll < 0.74:
                links = self.bonded_links()
                if links:
                    self.disconnect(r.choice(links))
            elif roll < 0.77:
                self.reconnect()
            elif roll < 0.79:
                self.new_controller()
            elif roll < 0.83:
                self.local()
            else:
                self.advance(r.choice((5, 10, 60, 250, 1000)))
        self.self_remove()
        for _ in range(4):
            self.message()
        return self

    def self_remove(self):
        """28.1.6: a link removes its own slot. The Control Point response
        and the Status still go to it (the model answers proc.conn; the
        binding the requester's link, radiant_ble_ecomp_core.c req_link),
        and a write after it is refused: no slot."""
        for h in sorted(self.bonded_links()):
            conn = self.c.conns[h]
            slot = self.c._ble_slot(conn.address)
            if slot is None or (self.flags & F_LEVEL4 and conn.level < 4):
                continue
            self.write(h, A.CHAR_CONTROL_POINT, A.encode_control_point(
                self.c.kind, {"opcode": A.OP_REQUEST_CONTROL,
                              "description_revision": 0xFF,
                              "battery": 0xFF, "battery_status": 0}))
            self.write(h, A.CHAR_CONTROL_POINT, A.encode_control_point(
                self.c.kind, {"opcode": A.OP_REMOVE_CONTROLLER,
                              "slot": slot.index}))
            assert self.c._ble_slot(conn.address) is None, "not removed"
            self.write(h, A.CHAR_CONTROL_POINT, A.encode_control_point(
                self.c.kind, {"opcode": A.OP_REMOVE_CONTROLLER,
                              "slot": slot.index}))
            return


def ble_header(seeds=BLE_SEEDS, steps=BLE_STEPS):
    lines = [
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/* Generated by tools/ec_core_parity.py --ble - do not edit. The",
        " * reference model's BLE transcripts for test_ecomp_parity.c. */",
        "#ifndef BLE_PARITY_CORPUS_H_",
        "#define BLE_PARITY_CORPUS_H_",
        "",
        "#include <stdint.h>",
        "",
        "enum ble_parity_op {",
        "\tB_RX, B_MSG, B_STEP, B_SLEEP, B_WAKE, B_POWER, B_LOCK, B_SENSOR,",
        "\tB_CONFIRM, B_BATTERY, B_FAULT, B_CLEAR_FAULTS, B_PAIR, B_FLASH,",
        "\tB_OPEN_WINDOW, B_CONNECT, B_BLE_PAIR, B_WRITE, B_DISCONNECT,",
        "\tB_FEATURE, B_ADV,",
        "};",
        "",
        "#define BF_X_AUTH %d" % F_X_AUTH,
        "#define BF_LEVEL4 %d" % F_LEVEL4,
        "#define BF_OPEN   %d" % F_OPEN,
        "#define BF_L4_ALL %d" % F_L4_ALL,
        "",
        "/* `ble`: what the model sent on BLE during the step, each value as",
        " * link (0xFF every subscriber), enum radiant_ble_ecomp_chr, length,",
        " * the bytes. */",
        "struct ble_step {",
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
        "struct ble_draw {",
        "\tuint8_t bits;",
        "\tuint32_t value;",
        "};",
        "",
        "struct ble_run {",
        "\tuint32_t seed;",
        "\tuint8_t flags;",
        "\tuint16_t nsteps;",
        "\tuint16_t ndraws;",
        "\tconst struct ble_step *steps;",
        "\tconst struct ble_draw *draws;",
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
            name = "bb%d" % len(pool)
            pool[key] = name
            lines.append("static const uint8_t %s[] = { %s };"
                         % (name, c_bytes(key)))
        return pool[key]

    for seed in seeds:
        run = BleRun(seed, steps).run()
        rows = []
        for op, t, a, data, expect, ble in run.ops:
            rows.append("\t{ %d, %d, %d, %d, %d, %d, %s, %s, %s }," % (
                op, a & 0xFF, len(data), len(expect), len(ble), t,
                blob(data), blob(expect), blob(ble)))
        lines.append("static const struct ble_step bs%d[] = {" % seed)
        lines.extend(rows)
        lines.append("};")
        lines.append("static const struct ble_draw bd%d[] = {" % seed)
        for bits, v in run.rec.draws:
            lines.append("\t{ %d, 0x%XU }," % (bits, v))
        if not run.rec.draws:
            lines.append("\t{ 0, 0 },")
        lines.append("};")
        table.append("\t{ %d, %d, %d, %d, bs%d, bd%d }," % (
            seed, run.flags, len(run.ops), len(run.rec.draws), seed, seed))
    lines.append("")
    lines.append("static const struct ble_run ble_runs[] = {")
    lines.extend(table)
    lines.append("};")
    lines.append("")
    lines.append("#define BLE_RUNS %d" % len(table))
    lines.append("")
    lines.append("#endif /* BLE_PARITY_CORPUS_H_ */")
    return "\n".join(lines) + "\n"


def ble_main(args):
    if args.print:
        run = BleRun(args.seed, args.steps).run()
        for op, t, a, data, expect, ble in run.ops:
            print(t, op, a, data.hex().upper(), expect.hex().upper(),
                  ble.hex().upper())
        return 0
    text = ble_header()
    if args.check:
        have = BLE_OUT.read_text(encoding="utf-8").replace("\r\n", "\n") \
            if BLE_OUT.exists() else None
        if have != text:
            print("%s is stale: run tools/ec_core_parity.py --ble" % BLE_OUT)
            return 1
        return 0
    with open(BLE_OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("%s: %d runs" % (BLE_OUT, len(BLE_SEEDS)))
    return 0

if __name__ == "__main__":
    sys.exit(main())
