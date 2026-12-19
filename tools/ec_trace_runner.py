#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Replay the Equipment Component Service scenario traces against the
reference model, step by step, on each radio binding.

    python tools/ec_trace_runner.py                     # every trace file
    python tools/ec_trace_runner.py tests/vectors/ecomp/traces/tire.json
    python tools/ec_trace_runner.py --binding ble -v
    python tools/ec_trace_runner.py --fill              # capture "?" bytes

The traces are tests/vectors/ecomp/traces/*.json (schema in that folder's
README.md). Each scenario builds reference devices (tools/ec_reference.py),
then runs its steps: local actions at a component, commands from a
controller, RadiANT frames in, BLE writes, time. Each step's ``expect``
names the outcomes and bytes the step must produce. A scenario runs once
per binding it lists (RadiANT and BLE by default), and the runner then
checks the acceptance criterion of future-components section 6: both
bindings end every command with the same outcome and decode the same
state page after every step.

Python interface (the plan's exit check reuses it):

- ``run_file(path, bindings=None, fill=False) -> FileResult``
- ``run_scenario(scenario, binding, fill=None) -> ScenarioResult``
- ``ScenarioResult.ok``, ``.steps`` (``StepResult(index, do, ok,
  problems)``), ``.outcomes``, ``.snapshots``
- ``FileResult.ok``, ``.results``, ``.cross`` (binding mismatches)
- ``main(argv) -> exit code`` (0 when every step of every trace passes)

``--fill`` writes the observed bytes into every ``"hex": "?"`` of the files
it runs (the logical expectations must already pass), so the byte fixtures
come from a run whose outcomes were checked against the specification.

Standard library only.
"""

from __future__ import annotations

import argparse
import collections
import dataclasses
import importlib.util
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
TRACES = ROOT / "tests" / "vectors" / "ecomp" / "traces"


def _load(name):
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(name, HERE / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


A = _load("ant_component")
R = _load("ec_reference")
S28 = A.section28()

BINDINGS = ("radiant", "ble")
FILL = "?"
DEFAULT_KEYS = [bytes(range(16 * i, 16 * i + 16)) for i in range(1, 9)]


# --------------------------------------------------------------------------
# Values: constant names, hex, comparisons
# --------------------------------------------------------------------------

def resolve(value):
    """A trace value: an ant_component constant name becomes its number;
    lists and dicts are resolved inside."""
    if isinstance(value, str):
        if value.isidentifier() and value.isupper() and hasattr(A, value):
            return getattr(A, value)
        if value.isidentifier() and value.isupper() and hasattr(S28, value):
            return getattr(S28, value)
        return value
    if isinstance(value, list):
        return [resolve(v) for v in value]
    if isinstance(value, dict):
        return {k: resolve(v) for k, v in value.items()}
    return value


def matches(expected, got):
    """expected: a value, or {"min", "max"}, {"approx", "tol"},
    {"in": [...]}, {"not": v}."""
    expected = resolve(expected)
    if isinstance(expected, dict) and set(expected) & {"min", "max", "approx",
                                                        "in", "not"}:
        if got is None:
            return False
        if "min" in expected and got < expected["min"]:
            return False
        if "max" in expected and got > expected["max"]:
            return False
        if "approx" in expected and abs(got - expected["approx"]) > \
                expected.get("tol", 0.5):
            return False
        if "in" in expected and got not in expected["in"]:
            return False
        if "not" in expected and got == expected["not"]:
            return False
        return True
    if isinstance(expected, list) and isinstance(got, (list, tuple)):
        return len(expected) == len(got) and all(
            matches(e, g) for e, g in zip(expected, got))
    if isinstance(got, bool) or isinstance(expected, bool):
        return bool(got) == bool(expected) if expected is not None else \
            got is None
    return expected == got


def param_key(pid):
    """A parameter id of a trace: "16", or "29.2" for entry 2 of list
    parameter 29."""
    if "." in str(pid):
        return tuple(int(x) for x in str(pid).split("."))
    return int(pid)


def get_path(obj, path):
    """`a.b.0.c` on attributes, dict keys and list indexes."""
    for part in str(path).split("."):
        if isinstance(obj, dict):
            key = int(part) if part.lstrip("-").isdigit() and \
                int(part) in obj else part
            obj = obj.get(key)
        elif isinstance(obj, (list, tuple, bytes, collections.deque)):
            obj = list(obj)[int(part)]
        else:
            obj = getattr(obj, part)
        if callable(obj) and not isinstance(obj, type):
            obj = obj()
        if obj is None:
            return None
    return obj


def _name(table_prefix, value):
    for k in dir(A):
        if k.startswith(table_prefix) and getattr(A, k) == value:
            return k
    return str(value)


def outcome_text(outcome):
    if outcome is None:
        return "no answer"
    if outcome[0] == "cp":
        return "Control Point result 0x%02X" % outcome[1]
    state = A.STATE_NAMES[outcome[0]] if outcome[0] < len(A.STATE_NAMES) \
        else str(outcome[0])
    return "%s/%d" % (state, outcome[1])


# --------------------------------------------------------------------------
# Controllers
# --------------------------------------------------------------------------

class TracedRadiant(A.RadiantController):
    """A RadiANT controller that keeps every answer it believed."""

    def __init__(self, *args, runner=None, device=None, **kw):
        super().__init__(*args, **kw)
        self.log = {}
        self.deaf = False
        self.runner = runner
        self.device = device

    def pump(self, messages=8):
        """Its own sends (a resend after a stale session) are heard by
        every controller of the trace, not by this one alone."""
        if self.runner is not None:
            self.runner.pump(self.device)
        else:
            super().pump(messages)

    def hear(self, tx):
        if self.deaf:
            return None
        got = super().hear(tx)
        if got is not None:
            self.log.setdefault(got, []).append(self.results[got])
        return got


class Controller:
    """One controller of the trace: RadiANT (`ctl` a TracedRadiant) or BLE
    (a connection handle on the component)."""

    def __init__(self, name, binding, device, runner):
        self.name = name
        self.binding = binding
        self.device = device            # the device name
        self.runner = runner
        self.ctl = None                 # RadiANT
        self.conn = None                # BLE
        self.address = None
        self.key = None
        self.slot = None
        self.handles = {}               # trace id -> counter / BLE number
        self.ble_log = {}               # BLE number -> [(state, reason)]
        self.cp = {}                    # trace id -> CP result
        self.values = {}                # trace id -> the bytes sent (BLE)
        self.seq = 0
        self.press = {}
        self.functions = {}
        self.frozen = {}
        self.att = None
        self._waiting = None            # BLE: the id the next Status answers
        self._waiting_op = None
        self._cp_for = None             # BLE: the id the next CP answers

    @property
    def c(self):
        return self.runner.devices[self.device]

    def outcome(self, handle_id):
        if handle_id not in self.handles:
            return self.frozen.get(handle_id)
        h = self.handles[handle_id]
        if self.binding == "radiant":
            log = self.ctl.log.get(h)
            return log[-1] if log else None
        if h is None:
            cp = self.cp.get(handle_id)
            return ("cp", cp) if cp is not None else None
        log = self.ble_log.get(h)
        return log[-1] if log else None

    def states_seen(self, handle_id):
        h = self.handles.get(handle_id)
        if self.binding == "radiant":
            return list(self.ctl.log.get(h, [])) if h is not None else []
        return list(self.ble_log.get(h, [])) if h is not None else []


# --------------------------------------------------------------------------
# Results
# --------------------------------------------------------------------------

@dataclasses.dataclass
class StepResult:
    index: int
    do: str
    ok: bool
    problems: list
    skipped: bool = False


@dataclasses.dataclass
class ScenarioResult:
    file: str
    name: str
    binding: str
    steps: list
    outcomes: dict
    snapshots: list
    error: str = None

    @property
    def ok(self):
        return self.error is None and all(s.ok for s in self.steps)


@dataclasses.dataclass
class FileResult:
    path: str
    results: list
    cross: list            # (scenario, problem)

    @property
    def ok(self):
        return all(r.ok for r in self.results) and not self.cross

    @property
    def steps(self):
        return sum(len([s for s in r.steps if not s.skipped])
                   for r in self.results)


class TraceError(Exception):
    pass


# --------------------------------------------------------------------------
# The runner of one scenario on one binding
# --------------------------------------------------------------------------

class Runner:
    def __init__(self, scenario, binding, fill=None, file=""):
        self.scn = scenario
        self.binding = binding
        self.fill = fill                # None, or a list to append captures to
        self.file = file
        self.clock = A.FakeClock(scenario.get("start_ms", 1000.0))
        self.devices = {}
        self.order = []
        self.off = set()
        self.ctls = {}
        self.pairers = {}
        self.receivers = {}
        self.forged = {}
        self.groups = {}
        self.metrics = {}
        self.ble_seen = {}
        self.step_heard = []
        self.step_ble = []
        self.step_events = []
        self.returns = None
        self.last_handle = None
        self.last_ctl = None
        self.key_n = 0
        self.addr_n = 0
        devices = scenario.get("devices")
        if devices is None:
            devices = {"dut": {"ref": scenario["device"]}}
        for name, spec in devices.items():
            if isinstance(spec, str):
                spec = {"ref": spec}
            config = resolve(spec.get("config", {}))
            if "section28" in spec:
                s28 = resolve(spec["section28"])
                config["section28"] = S28.ComponentSection28(**s28)
            if "ref" in spec:
                c = R.build(spec["ref"], clock=self.clock, **config)
            else:
                c = A.make_component(spec["kind"], clock=self.clock, **config)
            for pid, value in resolve(spec.get("params", {})).items():
                c.params[param_key(pid)] = value
            for attr, value in resolve(spec.get("attrs", {})).items():
                setattr(c, attr, value)
            if spec.get("stationary"):
                c.confirm_stationary()
            self.devices[name] = c
            self.order.append(name)
            self.ble_seen[name] = 0

    # --- helpers ------------------------------------------------------

    def dev(self, step):
        name = step.get("on", self.order[0])
        if name not in self.devices:
            raise TraceError("no device %r" % name)
        return name, self.devices[name]

    def ctl(self, name):
        if name not in self.ctls:
            raise TraceError("no controller %r" % name)
        return self.ctls[name]

    def via(self, step):
        v = step.get("via", "trace")
        return self.binding if v == "trace" else v

    def tick_all(self):
        for name in self.order:
            if name not in self.off:
                self.devices[name].tick()

    def advance(self, ms, step_ms=5.0):
        end = self.clock.now + ms
        while self.clock.now < end - 1e-9:
            self.clock.advance(min(step_ms, end - self.clock.now))
            self.tick_all()
            self.collect_ble()
        self.pump_all()

    def radiant_ctls(self, device):
        return [c for c in self.ctls.values()
                if c.binding == "radiant" and c.device == device and c.ctl]

    def hear(self, device, tx):
        self.step_heard.append((device, tx))
        for c in self.radiant_ctls(device):
            c.ctl.hear(tx)

    def pump(self, name):
        """Every message the component has queued for its controllers, at
        this instant (answers, Status, events, a new page 48)."""
        if name in self.off:
            return
        c = self.devices[name]
        for _ in range(256):
            if not (c.tagged_q or c.status_q or c.wake48 or c.public_q):
                break
            self.hear(name, c.radiant_message())
        self.collect_ble()

    def pump_all(self):
        for name in self.order:
            self.pump(name)

    def collect_ble(self):
        """Route the BLE notifications and indications to their
        controllers' logs."""
        for name in self.order:
            c = self.devices[name]
            new = c.ble_out[self.ble_seen[name]:]
            self.ble_seen[name] = len(c.ble_out)
            for tx in new:
                self.step_ble.append((name, tx))
                if tx.char == A.CHAR_STATUS and tx.value[0] == A.ST_PROCEDURE:
                    st = A.decode_status(tx.value)
                    for ctl in self.ctls.values():
                        if ctl.binding == "ble" and ctl.device == name and \
                                ctl.conn == tx.conn:
                            ctl.ble_log.setdefault(st["procedure"], []).append(
                                (st["state"], st["reason"]))
                            if ctl._waiting is not None and \
                                    st["request_opcode"] == ctl._waiting_op:
                                ctl.handles[ctl._waiting] = st["procedure"]
                                ctl._waiting = None
                elif tx.char == A.CHAR_CONTROL_POINT:
                    for ctl in self.ctls.values():
                        if ctl.binding == "ble" and ctl.device == name and \
                                ctl.conn == tx.conn and ctl._cp_for:
                            ctl.cp[ctl._cp_for] = tx.value[2]
                            ctl._cp_for = None

    def new_key(self):
        key = DEFAULT_KEYS[self.key_n % len(DEFAULT_KEYS)]
        self.key_n += 1
        return key

    def new_address(self):
        self.addr_n += 1
        return "%06XC0FFEE" % self.addr_n

    # --- actions ------------------------------------------------------

    def do_pair(self, step):
        name, c = self.dev(step)
        binding = self.via(step)
        cname = step["as"]
        window = resolve(step.get("window", "WINDOW_APP"))
        ctl = Controller(cname, binding, name, self)
        ctl._waiting = None
        ctl._cp_for = None
        route = resolve(step.get("route", "ROUTE_WINDOW"))
        if route == A.ROUTE_WINDOW and step.get("open", True):
            c.open_window(window)
        if binding == "radiant":
            key = bytes.fromhex(step["key"]) if "key" in step else self.new_key()
            ctl.key = key
            identity = bytes.fromhex(step["identity"]) if "identity" in step \
                else None
            index = c.pair_radiant(key, identity=identity, route=route,
                                   role=resolve(step.get("role")))
            self.returns = index
            if index < 0:
                self.ctls[cname] = ctl
                return
            ctl.slot = index
            ctl.ctl = TracedRadiant(key, index, c.device_type, c.devnum,
                                    self.clock, component=c, runner=self,
                                    device=name)
        else:
            ctl.address = step.get("address") or self.new_address()
            ctl.conn = c.ble_connect(ctl.address, bonded=False)
            index = c.ble_pair(ctl.conn, level=step.get("level", 2),
                               role=resolve(step.get("role")))
            self.returns = index
            if index >= 0:
                ctl.slot = index
        self.ctls[cname] = ctl
        if index >= 0 and step.get("request", True):
            fields = {"opcode": A.OP_REQUEST_CONTROL,
                      "description_revision": step.get("description_revision",
                                                       0xFF),
                      "battery": 90, "battery_status": 0}
            self.send(ctl, fields, step.get("request_id", cname + ".rc"))

    def do_describe(self, step):
        ctl = self.ctl(step["as"])
        lever = R.LEVERS.get(step.get("lever", ""), {})
        side = step.get("side", lever.get("side", 0))
        controls = resolve(step.get("controls", lever.get("controls", [])))
        controls = [tuple(x) for x in controls]
        ident = bytes.fromhex(step["identity"]) if "identity" in step else \
            (ctl.key or bytes.fromhex(ctl.address.ljust(8, "0")[:8]))
        for i, rec in enumerate(R.describe_records(ident, side, controls)):
            self.send(ctl, rec, "%s.d%d" % (ctl.name, i))
        ctl.functions = dict(controls)
        self.send(ctl, {"opcode": A.OP_REQUEST_CONTROL,
                        "description_revision": step.get("revision", 1),
                        "battery": 90, "battery_status": 0},
                  step.get("id", ctl.name + ".rc"))

    def send(self, ctl, fields, handle_id, lost=False, max_age_ms=None,
             age_ms=0.0, deaf=False, counter=None):
        """One command from a controller; returns nothing (the outcome is
        in the controller's logs)."""
        c = ctl.c
        fields = dict(fields)
        if fields["opcode"] in c.relative_ops and \
                "request_sequence" not in fields:
            ctl.seq = (ctl.seq + 1) & 0xFF
            fields["request_sequence"] = ctl.seq
        self.last_handle = handle_id
        self.last_ctl = ctl
        if ctl.binding == "radiant":
            if ctl.ctl is None:
                raise TraceError("controller %s has no slot" % ctl.name)
            code = 0 if max_age_ms is None else A.max_age_code(max_age_ms)
            if counter is None:
                counter = ctl.ctl.counter
                ctl.ctl.counter += 1
            body = A.encode_control_point(c.kind, fields)
            ctl.ctl.outstanding[counter] = {"t0": self.clock.now - age_ms,
                                            "body": body,
                                            "max_age_code": code,
                                            "fields": dict(fields),
                                            "sid": ctl.ctl.session_id}
            burst = A.encode_command_burst(
                ctl.ctl.k_sess(), c.device_type, c.devnum, ctl.ctl.session_id,
                ctl.ctl.slot, code, counter, A.age_so_far_byte(age_ms), body)
            ctl.handles[handle_id] = counter
            if lost or ctl.device in self.off:
                return
            ctl.ctl.deaf = deaf
            c.radiant_receive(burst)
            self.pump(ctl.device)
            ctl.ctl.deaf = False
            return
        value = A.encode_control_point(c.kind, fields)
        ctl.values[handle_id] = value
        ctl.handles[handle_id] = None
        if lost or ctl.device in self.off:
            return
        self.ble_write(ctl, handle_id, value)

    def ble_write(self, ctl, handle_id, value):
        """One Control Point write. A new procedure takes the next number;
        a repeat of a relative command is answered under its old one (the
        next Status of that opcode on this link)."""
        c = ctl.c
        self.collect_ble()
        before = c.ble_proc_id
        ctl._waiting = handle_id if ctl.handles.get(handle_id) is None \
            else None
        ctl._waiting_op = value[0]
        ctl._cp_for = handle_id
        ctl.att = None
        if ctl.conn is not None:
            ctl.att = c.ble_write(ctl.conn, A.CHAR_CONTROL_POINT, value)
            if c.ble_proc_id != before:
                ctl.handles[handle_id] = c.ble_proc_id
                ctl._waiting = None
        self.collect_ble()
        ctl._waiting = None
        ctl._cp_for = None
        self.pump(ctl.device)

    def fields(self, raw):
        """Command fields: constant names, and "$slot:name" for the slot
        of a controller of the trace."""
        out = {}
        for k, v in resolve(raw).items():
            if isinstance(v, str) and v.startswith("$slot:"):
                v = self.ctl(v[6:]).slot
            out[k] = v
        return out

    def do_command(self, step):
        ctl = self.ctl(step["as"])
        fields = self.fields(step["fields"])
        self.send(ctl, fields, step.get("id", "_%d" % self.step_index),
                  lost=step.get("lost", False),
                  max_age_ms=step.get("max_age_ms"),
                  age_ms=step.get("age_ms", 0.0),
                  deaf=step.get("deaf", False))

    def do_retransmit(self, step):
        ctl = self.ctl(step["as"])
        hid = step["id"]
        self.last_handle, self.last_ctl = hid, ctl
        if ctl.binding == "radiant":
            counter = ctl.handles[hid]
            o = ctl.ctl.outstanding.get(counter)
            if o is None:
                raise TraceError("nothing outstanding under %r" % hid)
            age = self.clock.now - o["t0"] + step.get("extra_age_ms", 0.0)
            burst = A.encode_command_burst(
                ctl.ctl.k_sess(), ctl.c.device_type, ctl.c.devnum,
                ctl.ctl.session_id, ctl.ctl.slot, o["max_age_code"], counter,
                A.age_so_far_byte(age), o["body"])
            ctl.ctl.deaf = step.get("deaf", False)
            if ctl.device not in self.off:
                ctl.c.radiant_receive(burst)
                self.pump(ctl.device)
            ctl.ctl.deaf = False
            return
        self.ble_write(ctl, hid, ctl.values[hid])

    def do_press(self, step):
        """An Input from a lever: page 32 or page 35 (frame "ri") on
        RadiANT, the Control Point on BLE."""
        ctl = self.ctl(step["as"])
        control = step["control"]
        action = resolve(step["action"])
        pid = step.get("press_id")
        if pid is None:
            if action == A.ACT_PRESSED:
                ctl.press[control] = ctl.press.get(control, 0) + 1
            pid = ctl.press.get(control, 1)
        ctl.press[control] = pid
        function = resolve(step.get("function",
                                    getattr(ctl, "functions", {}).get(control,
                                                                       0)))
        hid = step.get("id", "_%d" % self.step_index)
        if ctl.binding == "radiant" and step.get("frame") == "ri":
            counter = ctl.ctl.counter
            frame = ctl.ctl.ri(control, action, pid, step.get("age_ms", 0.0))
            ctl.handles[hid] = counter
            self.last_handle, self.last_ctl = hid, ctl
            ctl.ri_frames = getattr(ctl, "ri_frames", {})
            ctl.ri_frames[hid] = frame
            if not step.get("lost") and ctl.device not in self.off:
                ctl.ctl.deaf = step.get("deaf", False)
                ctl.c.radiant_receive(frame)
                self.pump(ctl.device)
                ctl.ctl.deaf = False
            return
        fields = {"opcode": A.OP_INPUT, "control_id": control,
                  "function": function, "action": action, "press_id": pid,
                  "press_age_10ms": step.get("age_10ms", 0)}
        if "request_sequence" in step:
            fields["request_sequence"] = step["request_sequence"]
        self.send(ctl, fields, hid, lost=step.get("lost", False),
                  deaf=step.get("deaf", False),
                  age_ms=step.get("age_ms", 0.0))

    def do_tap(self, step):
        """A short press: pressed, then released after `hold_ms`."""
        base = dict(step)
        hid = step.get("id", "_%d" % self.step_index)
        self.do_press(dict(base, action="ACT_PRESSED", id=hid + ".p"))
        if step.get("hold_ms"):
            self.advance(step["hold_ms"])
        self.do_press(dict(base, action="ACT_RELEASED",
                           press_id=self.ctl(step["as"]).press[step["control"]],
                           id=hid + ".r"))

    def do_resend_ri(self, step):
        ctl = self.ctl(step["as"])
        frame = ctl.ri_frames[step["id"]]
        if ctl.device not in self.off:
            ctl.c.radiant_receive(frame)
            self.pump(ctl.device)

    def do_advance(self, step):
        self.advance(step["ms"], step.get("step", 5.0))

    def do_local(self, step):
        _name, c = self.dev(step)
        target = c
        if "target" in step:
            target = get_path(c, step["target"])
        fn = getattr(target, step["call"])
        args = resolve(step.get("args", []))
        kwargs = resolve(step.get("kwargs", {}))
        self.returns = fn(*args, **kwargs)
        self.collect_ble()
        self.pump_all()

    def do_set(self, step):
        _name, c = self.dev(step)
        for attr, value in resolve(step.get("attrs", {})).items():
            setattr(c, attr, value)
        for pid, value in resolve(step.get("params", {})).items():
            c.params[param_key(pid)] = value

    def do_messages(self, step):
        """N messages of the broadcast, one channel period apart."""
        name, c = self.dev(step)
        period = step.get("period_ms") or A.period_ms(
            A.CHANNEL_PERIODS.get(c.kind, 8192))
        for _ in range(step["count"]):
            if name not in self.off:
                tx = c.radiant_slot() if step.get("grid") else \
                    c.radiant_message()
                if tx is not None:
                    self.hear(name, tx)
            self.advance(period)

    def do_request(self, step):
        """A public page 70 request (command type 1) to a component."""
        name, c = self.dev(step)
        page = A.encode_page(c.kind, {
            "command_type": A.REQ_DATA_PAGE, "serial": 0xFFFF,
            "descriptor_1": step.get("d1", 0xFF),
            "descriptor_2": step.get("d2", 0xFF),
            "times": step.get("times", 1), "acknowledged": 0,
            "page": step["page"]}, page=A.PAGE_REQUEST)
        if name not in self.off:
            c.radiant_receive(page)
            self.pump(name)

    def do_decode(self, step):
        """A receiver's decode of given bytes: a GATT value (`gatt`, the
        characteristic's name) or a RadiANT page (`page_kind`, a kind)."""
        raw = bytes.fromhex(step["hex"])
        if "gatt" in step:
            self.decoded = A.decode_data(step["gatt"], raw)
        else:
            self.decoded = A.decode_page(resolve(step.get("page_kind", 0)), raw)

    def do_radiant_in(self, step):
        name, c = self.dev(step)
        c.radiant_receive(bytes.fromhex(step["hex"]))
        self.pump(name)

    def do_power_loss(self, step):
        name, c = self.dev(step)
        c.power_loss(step.get("cause", 0))
        self.pump(name)

    def do_switch(self, step):
        """A configured device switched off (its frames and writes are
        lost) or on again."""
        name, c = self.dev(step)
        if step.get("off", True):
            self.off.add(name)
        else:
            self.off.discard(name)

    def do_ble_disconnect(self, step):
        ctl = self.ctl(step["as"])
        ctl.c.ble_disconnect(ctl.conn)
        self.collect_ble()

    def do_ble_reconnect(self, step):
        ctl = self.ctl(step["as"])
        ctl.conn = ctl.c.ble_connect(ctl.address, bonded=True, encrypted=True,
                                     level=2)

    def do_hear_member(self, step):
        """Direct listening: device `on` hears device `from`'s page 1."""
        _n, c = self.dev(step)
        src = self.devices[step["from"]]
        c.hear_member(src.page1(), step.get("age_ms", 0.0))

    def do_attach_member(self, step):
        """A primary gear changer `on` gets a coordinator slot on member
        device `member` (a RadiANT controller the runner owns)."""
        _n, c = self.dev(step)
        member = self.devices[step["member"]]
        key = self.new_key()
        member.open_window(A.WINDOW_APP)
        index = member.pair_radiant(key, role=A.ROLE_COORDINATOR)
        if index < 0:
            raise TraceError("member pairing refused")
        # The member knows its primary's slot: a forwarded rider input from
        # it keeps the rider's rank (SH 3.6).
        member.primary_slot = index
        mctl = TracedRadiant(key, index, member.device_type, member.devnum,
                             self.clock, component=member)
        mctl.send({"opcode": A.OP_REQUEST_CONTROL, "description_revision": 0xFF,
                   "battery": 90, "battery_status": 0})
        runner = self

        class Link:
            """The primary's link to its member: lost while the member is
            switched off; answers lost when `deaf`."""
            member_type = None
            accepts_routed = True
            deaf = False

            def send(self, fields, max_age_ms=None):
                code = 0 if max_age_ms is None else A.max_age_code(max_age_ms)
                burst = mctl.command(fields, code)
                counter = mctl.counter - 1
                if step["member"] not in runner.off:
                    member.radiant_receive(burst)
                    if not self.deaf:
                        mctl.pump()
                return counter

            def retransmit(self, counter):
                if step["member"] in runner.off:
                    return mctl.retransmit(counter) and None
                got = mctl.retransmit(counter)
                if got is not None and not self.deaf:
                    mctl.pump()
                return got

            def result(self, counter):
                if not self.deaf and step["member"] not in runner.off:
                    mctl.pump()
                return mctl.results.get(counter)

        link = Link()
        self.links = getattr(self, "links", {})
        self.links[step.get("name", step["member"])] = link
        c.attach_member(step.get("index", 1), link,
                        member_type=resolve(step.get("member_type", "GC_FRONT")),
                        accepts_routed=step.get("accepts_routed", True))

    def do_ctl_set(self, step):
        """Change a controller of the trace: `counter` (its next RadiANT
        counter, as after a battery swap that kept or lost it)."""
        ctl = self.ctl(step["as"])
        if "counter" in step and ctl.ctl is not None:
            ctl.ctl.counter = step["counter"]
            # Counters of the old session mean nothing now; what was heard
            # under them is kept by trace id.
            for hid in list(ctl.handles):
                ctl.frozen[hid] = ctl.outcome(hid)
            ctl.ctl.log.clear()
            ctl.ctl.results.clear()
            ctl.ctl.outstanding.clear()
            ctl.handles.clear()

    def do_link(self, step):
        link = self.links[step["name"]]
        for k, v in step.get("attrs", {}).items():
            setattr(link, k, v)

    def do_group(self, step):
        """A group procedure (future-components 2.11): one command per
        configured member, outcome per member and for the group."""
        gid = step["id"]
        members = []
        for m in step["members"]:
            ctl = self.ctl(m["as"])
            hid = m.get("id", "%s.%s" % (gid, m["as"]))
            self.send(ctl, self.fields(m["fields"]), hid)
            members.append((m["as"], hid))
        self.groups[gid] = members

    def group_outcome(self, gid):
        """2.11: the least advanced member state while any is not terminal;
        then completed / partially completed / the shared state / failed.
        A configured member that never answered is failed: member
        missing."""
        states = []
        for cname, hid in self.groups[gid]:
            o = self.ctl(cname).outcome(hid)
            if o is None or o[0] == "cp":
                o = (A.FAILED, A.R_MEMBER_MISSING) if self.clock.now - \
                    self.group_t.get(gid, self.clock.now) >= 0 else o
            states.append(o)
        if any(s[0] not in A.TERMINAL for s in states):
            least = min(s[0] for s in states if s[0] not in A.TERMINAL)
            return (least, A.R_NONE)
        kinds = {s[0] for s in states}
        if kinds == {A.COMPLETED}:
            return (A.COMPLETED, A.R_NONE)
        if A.COMPLETED in kinds:
            return (A.PARTIAL, A.R_NONE)
        if len(kinds) == 1:
            return (states[0][0], states[0][1] if len({s[1] for s in states})
                    == 1 else A.R_NONE)
        return (A.FAILED, A.R_NONE)

    # --- section 28 ---------------------------------------------------

    def do_pair_window(self, step):
        """Pairing on RadiANT (28.1): pairers hear the component and answer
        page 61 in the reply slots; the first one's controller sends
        Request Control at its result."""
        name, c = self.dev(step)
        window = resolve(step.get("window", "WINDOW_REMOTE"))
        if step.get("open", True):
            c.open_window(window)
        pairers = []
        for p in step["pairers"]:
            pr = S28.RadiantPairer(self.clock, resolve(p.get("window", window)),
                                   kind=c.kind, seed=p.get("seed", 7))
            self.pairers[p["name"]] = pr
            pairers.append(pr)
            pr.candidate(c.devnum)
        main = pairers[0]
        cname = step.get("as", step["pairers"][0]["name"])
        confirm = step.get("confirm", True)
        made = None
        period = c.observer_period_ms()
        for _ in range(step.get("limit", 600)):
            tx = c.radiant_message()
            self.hear(name, tx)
            self.clock.advance(period)
            self.tick_all()
            for p in pairers:
                p.hear(c.devnum, tx.packets[0])
                frame = p.next_reply()
                if frame is not None:
                    c.radiant_receive(frame)
                    p.acked(True)
                p.tick()
            if main.state == "confirming" and confirm and made is None:
                made = Controller(cname, "radiant", name, self)
                made._waiting = made._cp_for = None
                made.key = main.k_slot
                made.slot = main.slot
                made.ctl = TracedRadiant(main.k_slot, main.slot, c.device_type,
                                         c.devnum, self.clock, component=c,
                                         runner=self, device=name)
                self.ctls[cname] = made
                main.request_sent(c.session_id, made.ctl.counter)
                self.send(made, {"opcode": A.OP_REQUEST_CONTROL,
                                 "description_revision": 0xFF, "battery": 90,
                                 "battery_status": 0}, cname + ".rc")
                o = made.outcome(cname + ".rc")
                main.answered(o is not None and o[0] == A.COMPLETED)
            if main.state in ("failed", "table full"):
                break
            if main.state == "confirming" and not confirm:
                break
            if main.state == "joined" and (not main.x_auth or main.k_bcast):
                break
        if made is None and main.k_slot is not None and not confirm:
            made = Controller(cname, "radiant", name, self)
            made._waiting = made._cp_for = None
            made.key, made.slot = main.k_slot, main.slot
            made.ctl = TracedRadiant(main.k_slot, main.slot, c.device_type,
                                     c.devnum, self.clock, component=c,
                                     runner=self, device=name)
            self.ctls[cname] = made
        self.collect_ble()

    def do_xauth_listen(self, step):
        """A keyed receiver of page 1 (28.2.7) hears `messages` messages."""
        name, c = self.dev(step)
        rname = step["name"]
        r = self.receivers.get(rname)
        if r is None:
            root = step.get("root", "component")
            if root == "component":
                k, g, w = c.s28.k_bcast, c.s28.generation, c.s28.w
            elif root.startswith("pairer:"):
                p = self.pairers[root.split(":", 1)[1]]
                k, g, w = p.k_bcast, p.generation, p.w
            else:
                k, g, w = bytes.fromhex(root), c.s28.generation, c.s28.w
            r = S28.XAuthReceiver(k, g, w, c.devnum, c.observer_period_ms(),
                                  slot_holder=step.get("slot_holder", False))
            self.receivers[rname] = r
        period = c.observer_period_ms()
        for _ in range(step.get("messages", 0)):
            t = self.clock.now
            tx = c.radiant_message()
            self.hear(name, tx)
            r.hear(tx.packets[0], t)
            for f in self.forged.get(rname, []):
                pass
            self.clock.advance(period)
            self.tick_all()

    def do_xauth_forge(self, step):
        """An injector sends forged page 1 frames on the same channel ID:
        the receiver hears them between the component's messages."""
        name, c = self.dev(step)
        r = self.receivers[step["name"]]
        period = c.observer_period_ms()
        before = len([v for v in r.verdicts if v[2]])
        rng = __import__("random").Random(step.get("seed", 3))
        forged_ok = 0
        for _ in range(step.get("messages", 64)):
            t = self.clock.now
            tx = c.radiant_message()
            page = bytearray(tx.packets[0])
            if page[0] == 1:
                page[2] ^= 0x40              # a forged state, tag guessed
                page[7] = rng.getrandbits(8)
            r.hear(bytes(page), t)
            self.clock.advance(period)
            self.tick_all()
        self.metrics["xauth_forged_verified"] = \
            len([v for v in r.verdicts if v[2]]) - before + forged_ok

    def do_strength_schedule(self, step):
        """The schedule of strength 4.6 measured over a run: an attempt
        every `attempt_every` messages, sets of `set_size` with
        `rest_messages` between them."""
        name, c = self.dev(step)
        every = step.get("attempt_every", 4)
        size = step.get("set_size", 10)
        rest = step.get("rest_messages", 40)
        period = A.period_ms(A.CHANNEL_PERIODS[A.KIND_STRENGTH])
        gap = max_gap = 0
        made = {}             # attempt id -> message index
        heads = {}            # attempt id -> first head index
        closed = {}           # set id -> message index
        set_first = {}        # set id -> first 9/10/11 indexes
        disc = []
        n_in_set, resting = 0, 0
        for i in range(step.get("messages", 480)):
            if resting:
                resting -= 1
            elif i % every == 0:
                aid = c.attempt(mcv=500 + (i % 7) * 10, **resolve(
                    step.get("details", {})))
                made[aid] = i
                n_in_set += 1
                if n_in_set >= size:
                    sid = c.end_set(A.SET_END_LOCAL)
                    closed[sid] = i
                    n_in_set, resting = 0, rest
            tx = c.radiant_message()
            self.hear(name, tx)
            p = tx.packets[0]
            gap = 0 if p[0] == 1 else gap + 1
            max_gap = max(max_gap, gap)
            if p[0] == 2:
                aid = A.from_le(p[1:3])
                heads.setdefault(aid, i)
            if p[0] in (9, 10, 11):
                sid = A.from_le(p[1:3]) if p[0] == 9 else None
                if sid is None:
                    lo = p[1]
                    sid = next((s for s in closed if s & 0xFF == lo), lo)
                set_first.setdefault(sid, {}).setdefault(p[0], i)
            if p[0] in (48, 49, 57):
                disc.append(i)
            self.advance(period)
        head_delays = [heads[a] - made[a] for a in made if a in heads]
        set_delays = [max(v.values()) - closed[s] for s, v in set_first.items()
                      if s in closed and len(v) == 3]
        disc_gaps = [b - a for a, b in zip(disc, disc[1:])]
        self.metrics.update({
            "attempts": len(made), "sets_closed": len(closed),
            "max_page1_gap": max_gap,
            "max_head_delay": max(head_delays) if head_delays else None,
            "heads_missing": len([a for a in made if a not in heads]),
            "max_set_delay": max(set_delays) if set_delays else None,
            "sets_missing": len([s for s in closed if s not in set_first or
                                 len(set_first[s]) < 3]),
            "max_discovery_gap": max(disc_gaps) if disc_gaps else None,
            # the rate inside a set (the rests are not attempts)
            "attempts_per_minute": 60000.0 / (every * period)})

    # --- expectations -------------------------------------------------

    def page_now(self, c, item):
        page = item["page"]
        sub = resolve(item.get("sub"))
        if page == 1:
            return c.page1()
        if page == A.PAGE_DISCOVERY:
            return c.page48()
        if page == A.PAGE_DISCOVERY_2:
            return c.page49(sub or 0)
        if page == A.PAGE_SESSIONS:
            return c.page52(0xFF if sub is None else sub)
        if page == A.PAGE_FAULTS:
            pages = c.page53_faults() or [c.page53_faults(empty=True)]
            return pages[sub or 0] if (sub or 0) < len(pages) else None
        if page == A.PAGE_DECLARATION:
            recs = [r for r in c.declarations() if r[1] == sub]
            entry = item.get("entry")
            if entry is not None:
                recs = [r for r in recs if r[2] == entry]
            return recs[0] if recs else None
        if c.kind == A.KIND_AERO and page == 2 and sub is not None:
            return c.input_record_page(sub) if sub in c.input_records else None
        return c.kind_page(page)

    def gatt_now(self, c, item, ctl):
        char = item["char"]
        if char == "data":
            return [c.ble_read(A.DATA_CHARS[c.kind])]
        if char == "feature":
            return [c.ble_read(A.CHAR_FEATURE)]
        if char == "adv":
            return [c.advertising()]
        code = {"status": A.CHAR_STATUS, "event": A.CHAR_EVENT,
                "cp": A.CHAR_CONTROL_POINT, "racp": A.CHAR_RACP,
                "notify": A.DATA_CHARS.get(c.kind)}[char]
        out = []
        for _name, tx in self.step_ble:
            if tx.char != code:
                continue
            if ctl is not None and tx.conn not in (None, ctl.conn):
                continue
            out.append(tx.value)
        return out

    def decode_gatt(self, c, char, value):
        if char in ("data", "notify"):
            return A.decode_data(A.DATA_NAMES[c.kind], value)
        if char == "feature":
            return A.decode_feature(value)
        if char == "status":
            return A.decode_status(value)
        if char == "cp":
            return A.decode_cp_response(c.kind, value)
        if char == "adv":
            return A.decode_adv_service_data(value)
        if char == "event":
            return A.decode_page(0, value[:8]) if len(value) >= 8 else {}
        return {}

    def check_bytes(self, item, got, problems, what):
        want = item.get("hex")
        if want is None or got is None:
            return
        if item.get("binding") not in (None, self.binding):
            return
        got_hex = bytes(got).hex().upper()
        if want == FILL:
            if self.fill is not None:
                self.fill.append((item, got_hex))
            else:
                problems.append("%s: bytes not captured yet (run --fill)"
                                % what)
            return
        if got_hex != want.upper():
            problems.append("%s: bytes %s, expected %s" % (what, got_hex,
                                                           want.upper()))

    def check(self, step, expect, problems):
        name, c = self.dev(step)
        expect = dict(expect)
        for b in BINDINGS:
            sub = expect.pop(b, None)
            if b == self.binding and sub:
                expect.update(sub)
        ctl = self.ctls.get(step.get("as")) if "as" in step else None
        if "result" in expect:
            hid = step.get("id", self.last_handle)
            who = ctl or self.last_ctl
            got = who.outcome(hid) if who else None
            if not matches(expect["result"], list(got) if got else got):
                problems.append("result %s, expected %s" % (
                    outcome_text(got), expect["result"]))
        for hid, want in expect.get("outcome", {}).items():
            cname, _, hid2 = hid.partition(":")
            who = self.ctl(cname) if hid2 else (ctl or self.last_ctl)
            hid2 = hid2 or hid
            got = who.outcome(hid2)
            if not matches(want, list(got) if got else got):
                problems.append("outcome of %s: %s, expected %s" % (
                    hid, outcome_text(got), want))
        for hid, want in expect.get("seen", {}).items():
            cname, _, hid2 = hid.partition(":")
            who = self.ctl(cname) if hid2 else (ctl or self.last_ctl)
            got = [list(x) for x in who.states_seen(hid2 or hid)]
            want = resolve(want)
            if [s[0] for s in got] != [w[0] if isinstance(w, list) else w
                                       for w in want]:
                problems.append("states of %s: %s, expected %s" % (
                    hid, [A.STATE_NAMES[s[0]] for s in got], want))
        if expect.get("no_answer"):
            who = ctl or self.last_ctl
            got = who.outcome(step.get("id", self.last_handle))
            if got is not None and got[0] != "cp":
                problems.append("an answer %s, expected none" %
                                outcome_text(got))
        for k, want in expect.get("decoded", {}).items():
            got = getattr(self, "decoded", {}).get(k)
            if not matches(want, got):
                problems.append("decoded %s = %r, expected %r" % (k, got, want))
        for k in expect.get("decoded_absent", []):
            if k in getattr(self, "decoded", {}):
                problems.append("decoded %s present, expected absent" % k)
        if "returns" in expect and not matches(expect["returns"], self.returns):
            problems.append("returned %r, expected %r" % (self.returns,
                                                          expect["returns"]))
        for path, want in expect.get("state", {}).items():
            dname, _, p = path.partition(":") if ":" in path else (name, "",
                                                                   path)
            try:
                got = get_path(self.devices[dname], p)
            except (AttributeError, KeyError, IndexError, TypeError) as e:
                problems.append("state %s: %s" % (path, e))
                continue
            if isinstance(got, float) and isinstance(resolve(want), int) and \
                    not isinstance(resolve(want), bool):
                got = round(got)
            if not matches(want, got):
                problems.append("state %s = %r, expected %r" % (path, got,
                                                                want))
        for item in expect.get("pages", []):
            dc = self.devices[item.get("on", name)]
            raw = self.page_now(dc, item)
            what = "page %d%s" % (item["page"], "" if item.get("sub") is None
                                  else "/%s" % item.get("sub"))
            if raw is None:
                if item.get("absent"):
                    continue
                problems.append("%s: not built" % what)
                continue
            if item.get("absent"):
                problems.append("%s: built, expected absent" % what)
                continue
            fields = A.decode_page(dc.kind, raw)
            for k, v in item.get("fields", {}).items():
                if not matches(v, fields.get(k)):
                    problems.append("%s %s = %r, expected %r" % (
                        what, k, fields.get(k), v))
            self.check_bytes(item, raw, problems, what)
        for item in expect.get("heard", []):
            got = [tx for dn, tx in self.step_heard
                   if dn == item.get("on", name) and tx.page == item["page"]]
            hits = []
            for tx in got:
                raw = b"".join(tx.packets)
                if "sub" in item and raw[1] != resolve(item["sub"]):
                    continue
                f = A.decode_page(self.devices[item.get("on", name)].kind,
                                  raw[:8]) if item["page"] not in (60, 61) \
                    else A.decode_pairing_frame(raw[:8])
                if all(matches(v, f.get(k)) for k, v in
                       item.get("fields", {}).items()):
                    hits.append(raw)
            lo = item.get("min", 1)
            hi = item.get("max")
            if len(hits) < lo or (hi is not None and len(hits) > hi):
                problems.append("heard page %d %s %d time(s), expected %s" % (
                    item["page"], item.get("fields", ""), len(hits),
                    "%d-%s" % (lo, hi if hi is not None else "")))
            elif hits:
                self.check_bytes(item, hits[0], problems,
                                 "heard page %d" % item["page"])
        for item in expect.get("gatt", []):
            if self.binding != "ble" and item.get("char") in (
                    "status", "cp", "racp") and not item.get("any_binding"):
                continue
            dc = self.devices[item.get("on", name)]
            who = self.ctls.get(item["as"]) if "as" in item else ctl
            values = self.gatt_now(dc, item, who)
            hits = [v for v in values
                    if all(matches(w, self.decode_gatt(dc, item["char"], v)
                                   .get(k)) for k, w in
                           item.get("fields", {}).items())]
            if item.get("none"):
                if hits:
                    problems.append("GATT %s: %d matching value(s), expected "
                                    "none" % (item["char"], len(hits)))
                continue
            if not hits:
                problems.append("GATT %s: no value with %s (saw %s)" % (
                    item["char"], item.get("fields", {}),
                    [v.hex().upper() for v in values][-3:]))
                continue
            self.check_bytes(item, hits[-1], problems, "GATT %s" % item["char"])
        for code in expect.get("events", []):
            code = resolve(code)
            if code not in [p[3] for p in self.step_events]:
                problems.append("event %s not logged" % code)
        for code in expect.get("no_events", []):
            code = resolve(code)
            if code in [p[3] for p in self.step_events]:
                problems.append("event %s logged, expected none" % code)
        if "faults" in expect:
            want = [tuple(resolve(f)) for f in expect["faults"]]
            if list(c.faults) != want:
                problems.append("faults %s, expected %s" % (c.faults, want))
        for k, v in expect.get("counts", {}).items():
            if not matches(v, c.pair_counts.get(k, 0)):
                problems.append("pair count %s = %s, expected %s" % (
                    k, c.pair_counts.get(k, 0), v))
        for pname, want in expect.get("pairer", {}).items():
            p = self.pairers[pname]
            for k, v in (want if isinstance(want, dict) else
                         {"state": want}).items():
                got = getattr(p, k)
                if k in ("k_bcast",) and isinstance(v, str):
                    got = got.hex().upper() if got else None
                if not matches(v, got):
                    problems.append("pairer %s %s = %r, expected %r" % (
                        pname, k, got, v))
        for rname, want in expect.get("xauth", {}).items():
            r = self.receivers[rname]
            ok = len([v for v in r.verdicts if v[2]])
            bad = len([v for v in r.verdicts if not v[2]])
            got = {"verified": ok, "failed": bad,
                   "suspended": bool(r.suspended),
                   "floor": r.floor is not None,
                   "anchored": r.anchor is not None}
            for k, v in want.items():
                if not matches(v, got[k]):
                    problems.append("receiver %s %s = %r, expected %r" % (
                        rname, k, got[k], v))
        for gid, want in expect.get("group", {}).items():
            got = self.group_outcome(gid)
            if not matches(want, list(got)):
                problems.append("group %s: %s, expected %s" % (
                    gid, outcome_text(got), want))
        for k, want in expect.get("metrics", {}).items():
            if not matches(want, self.metrics.get(k)):
                problems.append("metric %s = %r, expected %r" % (
                    k, self.metrics.get(k), want))

    # --- the run ------------------------------------------------------

    ACTIONS = ("pair", "describe", "command", "retransmit", "press", "tap",
               "resend_ri", "advance", "local", "set", "messages", "request",
               "radiant_in", "power_loss", "switch", "ble_disconnect",
               "ble_reconnect", "hear_member", "attach_member", "link",
               "group", "pair_window", "xauth_listen", "xauth_forge",
               "strength_schedule", "decode", "ctl_set", "check")

    def snapshot(self):
        """What the acceptance criterion compares across bindings: each
        device's state page, decoded, without its sequence number."""
        snap = {}
        for name in self.order:
            c = self.devices[name]
            page = c.kind_page(1) if c.kind != A.KIND_STRENGTH else \
                c.kind_page(1)
            if page is None:
                continue
            f = A.decode_page(c.kind, page)
            f.pop("seq", None)
            snap[name] = f
        return snap

    def run(self):
        steps = []
        snapshots = []
        self.group_t = {}
        for i, step in enumerate(self.scn["steps"]):
            self.step_index = i
            do = step.get("do", "check")
            only = step.get("bindings")
            if only and self.binding not in only:
                steps.append(StepResult(i, do, True, [], skipped=True))
                snapshots.append(None)
                continue
            self.step_heard = []
            self.step_ble = []
            ev_before = {n: (self.devices[n].events_total,
                             list(self.devices[n].event_ring))
                         for n in self.order}
            problems = []
            if do not in self.ACTIONS:
                raise TraceError("step %d: unknown action %r" % (i, do))
            if do != "check":
                getattr(self, "do_" + do)(step)
            if do == "group":
                self.group_t[step["id"]] = self.clock.now
            self.step_events = []
            for n in self.order:
                total, ring = ev_before[n]
                c = self.devices[n]
                fresh = c.events_total - total
                if fresh > 0:
                    self.step_events += list(c.event_ring)[-min(
                        fresh, len(c.event_ring)):]
            if "expect" in step:
                self.check(step, step["expect"], problems)
            steps.append(StepResult(i, do, not problems, problems))
            snapshots.append(self.snapshot())
        outcomes = {}
        for cname, ctl in self.ctls.items():
            for hid in list(ctl.frozen) + list(ctl.handles):
                o = ctl.outcome(hid)
                outcomes["%s:%s" % (cname, hid)] = list(o) if o else None
        return steps, outcomes, snapshots


def run_scenario(scenario, binding, fill=None, file=""):
    """One scenario on one binding."""
    runner = Runner(scenario, binding, fill=fill, file=file)
    try:
        steps, outcomes, snapshots = runner.run()
        return ScenarioResult(file, scenario["name"], binding, steps,
                              outcomes, snapshots)
    except TraceError as e:
        return ScenarioResult(file, scenario["name"], binding, [], {}, [],
                              error=str(e))


def cross_check(name, results):
    """The acceptance criterion (future-components 6): every binding ends
    every command the same way and decodes the same state pages."""
    problems = []
    if len(results) < 2:
        return problems
    first = results[0]
    for other in results[1:]:
        keys = set(first.outcomes) | set(other.outcomes)
        for k in sorted(keys):
            a, b = first.outcomes.get(k), other.outcomes.get(k)
            if a != b and not (a and a[0] == "cp") and not (b and b[0] == "cp"):
                problems.append((name, "%s: %s on %s, %s on %s" % (
                    k, outcome_text(a), first.binding, outcome_text(b),
                    other.binding)))
        for i, (sa, sb) in enumerate(zip(first.snapshots, other.snapshots)):
            if sa is None or sb is None:
                continue
            if sa != sb:
                diff = {d: (sa.get(d), sb.get(d)) for d in set(sa) | set(sb)
                        if sa.get(d) != sb.get(d)}
                problems.append((name, "after step %d the state pages differ "
                                 "(%s / %s): %s" % (i, first.binding,
                                                    other.binding, diff)))
                break
    return problems


def load(path):
    with open(path, encoding="utf-8") as fh:
        return json.load(fh)


def run_file(path, bindings=None, fill=False):
    data = load(path)
    captures = [] if fill else None
    results, cross = [], []
    for scn in data["scenarios"]:
        rs = []
        for b in scn.get("bindings", list(BINDINGS)):
            if bindings and b not in bindings:
                continue
            rs.append(run_scenario(scn, b, fill=captures, file=str(path)))
        results += rs
        if not scn.get("binding_specific"):
            cross += cross_check(scn["name"], rs)
    if fill and captures:
        for item, got in captures:
            if item.get("hex") == FILL:
                item["hex"] = got
        write_json(path, data)
    return FileResult(str(path), results, cross)


def _dump(value, indent, width=110):
    one = json.dumps(value, ensure_ascii=False)
    pad = " " * indent
    if len(one) + indent <= width or not isinstance(value, (dict, list)):
        return one
    inner = " " * (indent + 2)
    if isinstance(value, dict):
        items = ["%s%s: %s" % (inner, json.dumps(k), _dump(v, indent + 2,
                                                            width))
                 for k, v in value.items()]
        return "{\n" + ",\n".join(items) + "\n" + pad + "}"
    items = [inner + _dump(v, indent + 2, width) for v in value]
    return "[\n" + ",\n".join(items) + "\n" + pad + "]"


def write_json(path, data):
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(_dump(data, 0) + "\n")


def trace_files():
    return sorted(TRACES.glob("*.json"))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("files", nargs="*", type=Path,
                    help="trace files (default: every file in %s)" %
                    TRACES.relative_to(ROOT))
    ap.add_argument("--binding", choices=BINDINGS, action="append",
                    help="run on this binding only (repeatable)")
    ap.add_argument("--fill", action="store_true",
                    help='write the observed bytes into every "hex": "?"')
    ap.add_argument("-v", "--verbose", action="store_true",
                    help="list every scenario, not only failures")
    args = ap.parse_args(argv)
    files = args.files or trace_files()
    total_steps = total_scn = 0
    failed = 0
    for path in files:
        fr = run_file(path, args.binding, fill=args.fill)
        total_steps += fr.steps
        total_scn += len(fr.results)
        rel = Path(path).name
        for r in fr.results:
            if r.error:
                failed += 1
                print("FAIL %s: %s [%s]: %s" % (rel, r.name, r.binding,
                                                r.error))
                continue
            bad = [s for s in r.steps if not s.ok]
            if bad:
                failed += 1
            if bad or args.verbose:
                print("%s %s: %s [%s] (%d steps)" % (
                    "FAIL" if bad else "PASS", rel, r.name, r.binding,
                    len([s for s in r.steps if not s.skipped])))
            for s in bad:
                for p in s.problems:
                    print("    step %d (%s): %s" % (s.index, s.do, p))
        for name, p in fr.cross:
            failed += 1
            print("FAIL %s: %s [radiant vs ble]: %s" % (rel, name, p))
    print("ec_trace_runner: %d file(s), %d scenario run(s), %d step(s): %s" % (
        len(files), total_scn, total_steps,
        "all pass" if not failed else "%d failure(s)" % failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
