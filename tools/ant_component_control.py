#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Drive an Equipment Component (docs/radiant-actuator.md, kinds 1-8) from a
PC over RadiANT, through an ANT USB stick used as a plain ANT slave: pairing
(the section 28 window, the X25519 exchange and the X_AUTH root set), every
common and kind command, history (page 70 record requests inside Query),
presets and groups, and a status/monitor mode.

    # Pair inside the component's window (press its pairing button first)
    python tools/ant_component_control.py --kind aero --device 4660 pair

    # Commands with the key saved by `pair`
    python tools/ant_component_control.py --kind aero --device 4660 \\
        move_to:100 set_position:home,reason=automation.speed lock status

    # History: every event, then events from number 10, then the count
    python tools/ant_component_control.py --kind tire --device 77 \\
        history history:op=ge,from=10 history:number

    # A group (actuator 12.10): one command per configured member, the
    # outcome per member and for the group (a silent member is *unknown*,
    # and the group is never *completed* over it)
    python tools/ant_component_control.py --kind tire --device 101,102 \\
        set_pressure:2400

    # No hardware: a reference component (tools/ec_reference.py) stands in
    # for the radio; the pairing button is pressed in-process
    python tools/ant_component_control.py --dry-run --reference aero-panel \\
        pair move_to:40 history status
    python tools/ant_component_control.py --self-test

Steps (positional, each `name[:args]`, the args comma separated, either in
the command's parameter order or as `field=value`):

    pair[:remote|app]       28.1: wait for the window's beacon, exchange
                            keys, confirm the slot with Request Control and,
                            with X_AUTH, unwrap the root set. The key goes to
                            the key store (--keys). Default window: remote.
    status[:S]              listen S seconds (default 3) and print the
                            component's state pages
    monitor[:S]             print every page that changes for S seconds
                            (default 30)
    wait:S                  S seconds of listening
    request:PAGE[,d1,d2]    a public page 70 (command type 1), untagged
    query:page=P[,d1=,d2=,times=]  the same inside Query: tagged, private
                            pages allowed
    history[:report|number|abort][,op=all|ge|first|last][,from=N]
            [,filter=event|attempt|set|0xNN]
                            a record request (page 70 command type 0x40)
                            inside Query; *less than or equal* and *within
                            range* are BLE only (actuator 22)
    presets                 page 55 subpage 1 (preset rows) inside Query
    group-info              page 55 subpage 0 inside Query
    forget                  drop this component's key from the store
    <command>[:args]        any Control Point command of the kind, by name:
                            request_control, release_control, query, stop,
                            cancel, set_mode:automatic, apply_preset:N,
                            restore_previous, lock, unlock, clear_fault,
                            calibrate:N, reset_counters:N, get_descriptor:P,
                            get_parameter:P[,index=], set_parameter:P,V
                            [,index=], remove_controller:S, set_role:S,ROLE,
                            open_window:remote|app, teach:STEP, move_to:%,
                            set_position:SEMANTIC, step:N, toggle, hold,
                            input:..., keep_alive:PROC, and the kind's own
                            (dropper release, brake set_abs_mode, tire
                            set_pressure, fan set_oscillation, strength
                            start_set/end_set/set_exercise/record_load/
                            set_type/tare, gear changer shift/set_gear/
                            gc_toggle/recover/trim). Add Controller is BLE
                            only (it carries a key). `reason=` takes a
                            command reason (operator, preset, automation,
                            automation.speed, ..., service, forwarded, none,
                            or a number).

Every command prints the states its tagged page 33 answers reported and the
final outcome. Exit status 0 only if every step ended as expected (a command
*completed* or *accepted*, a query answered, pairing joined).

Python interface (the tests use it):

- ``ModelLink(component)``: an in-process component stands in for the
  radio. ``StickLink(dev, reader, channel, kind, devnum)``: an ANT stick.
  Both have ``recv()`` (one message, 8 or 16 bytes, or None), ``send(data)``
  (8 bytes acknowledged or a 24-byte burst; True if delivered), ``clock``
  (``.now`` in ms), ``devnum``, ``period_ms``.
- ``ComponentSession(link, kind, key=None)``: ``pair()``, ``command(fields)``,
  ``query(...)``, ``history(...)``, ``listen(seconds)``, ``monitor(...)``.
- ``Group(sessions).command(fields)``: outcome per member and for the group
  (``group_outcome``, future-components 2.11).
- ``KeyStore(path)``; ``parse_step(kind, text)``; ``reason_byte(text)``.

All codecs and crypto are tools/ant_component.py and tools/ant_section28.py.
"""

from __future__ import annotations

import argparse
import contextlib
import dataclasses
import json
import os
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import ant_component as A  # noqa: E402

S28 = A.section28()

DEFAULT_KEYS = Path.home() / ".radiant" / "component_keys.json"
COMMAND_TIMEOUT_S = 15.0
QUERY_QUIET_MESSAGES = 6        # a data-page answer is over after this many
RETRY_MESSAGES = 3              # resend an unanswered command after this many
# CommandResult.error of a command never sent: Request Control before it
# used up the deadline. Unlike "no answer" (sent, fate unknown) it is safe
# to send again.
UNSENT_TIMEOUT = "unsent timeout"
SESSION_WAIT_S = 10.0
PAIR_TIMEOUT_S = 75.0           # the window is 60 s (28.1.6) plus the search
# A PC has no battery (actuator 15.1, Request Control: 0xFD no battery).
RC_FIELDS = {"opcode": A.OP_REQUEST_CONTROL, "description_revision": 0xFF,
             "battery": 0xFD, "battery_status": 0xFF}

# ==========================================================================
# Names
# ==========================================================================

KIND_OP_PREFIX = {"DROPPER": A.KIND_DROPPER, "BRAKE": A.KIND_BRAKE,
                  "TIRE": A.KIND_TIRE, "FAN": A.KIND_FAN,
                  "STRENGTH": A.KIND_STRENGTH, "GC": A.KIND_GEAR_CHANGER}
SPECIAL_OPS = (A.OP_SET_PARAMETER, A.OP_GET_PARAMETER)
# Add Controller carries a key and is written over BLE only (actuator 15.1,
# opcode 0x23): RadiANT pages are readable on the air (22).
BLE_ONLY_OPS = (A.OP_ADD_CONTROLLER,)

REASON_NAMES = {getattr(A, n): n[2:].lower().replace("_", " ") for n in dir(A)
                if n.startswith("R_") and isinstance(getattr(A, n), int)}
BASIS_NAMES = {A.BASIS_MEASURED: "measured", A.BASIS_ESTIMATED: "estimated",
               A.BASIS_ASSUMED: "assumed", A.BASIS_ALREADY: "already there"}

# Command reasons (actuator 12.7): class in bits 4-7, detail in bits 0-3.
CR_CLASSES = {"operator": A.CR_OPERATOR, "preset": A.CR_PRESET,
              "automation": A.CR_AUTOMATION, "service": A.CR_SERVICE,
              "forwarded": A.CR_FORWARDED, "manufacturer": A.CR_MANUFACTURER}
AUTOMATION_DETAILS = {"other": 0, "speed": 1, "terrain": 2, "route": 3,
                      "schedule": 4, "physiology": 5}

# Semantic positions by kind (SET_POSITION).
SEMANTICS = {
    A.KIND_AERO: {"home": 0, "deployed": 1, "intermediate": 2, "open": 3,
                  "closed": 4},
    A.KIND_DROPPER: {"down": 0, "lowered": 0, "up": 1, "extended": 1},
    A.KIND_SUSPENSION: {"open": A.SEM_OPEN, "support": A.SEM_SUPPORT,
                        "firm": A.SEM_FIRM, "lock": A.SEM_LOCK},
}

FILTERS = {"event": A.FILTER_EVENT, "attempt": A.FILTER_ATTEMPT,
           "set": A.FILTER_SET}
OPERATORS = {"all": A.RACP_OP_ALL, "le": A.RACP_OP_LE, "ge": A.RACP_OP_GE,
             "range": A.RACP_OP_RANGE, "first": A.RACP_OP_FIRST,
             "last": A.RACP_OP_LAST}
RACP_OPS = {"report": A.RACP_REPORT, "number": A.RACP_REPORT_NUMBER,
            "abort": A.RACP_ABORT, "delete": A.RACP_DELETE}
RADIANT_OPERATORS = (A.RACP_OP_ALL, A.RACP_OP_GE, A.RACP_OP_FIRST,
                     A.RACP_OP_LAST)        # actuator 22: LE, range BLE only


def reason_byte(text) -> int:
    """A command reason (actuator 12.7) from `automation.speed`, `operator`,
    `none` or a number."""
    if isinstance(text, int):
        return text & 0xFF
    t = str(text).strip().lower()
    if t == "none":
        return 0xFF
    if t[:1].isdigit():
        return int(t, 0) & 0xFF
    cls, _, detail = t.partition(".")
    if cls not in CR_CLASSES:
        raise ValueError(f"command reason {text!r}: one of "
                         f"{', '.join(CR_CLASSES)}, none or a number")
    d = 0
    if detail:
        if cls != "automation" or detail not in AUTOMATION_DETAILS:
            raise ValueError(f"command reason detail {detail!r}: automation."
                             f"{'|'.join(AUTOMATION_DETAILS)}")
        d = AUTOMATION_DETAILS[detail]
    return CR_CLASSES[cls] << 4 | d


def reason_text(byte) -> str:
    if byte is None or byte == 0xFF:
        return "none"
    cls = byte >> 4
    name = next((k for k, v in CR_CLASSES.items() if v == cls), str(cls))
    if cls == A.CR_AUTOMATION:
        detail = next((k for k, v in AUTOMATION_DETAILS.items()
                       if v == byte & 0x0F), str(byte & 0x0F))
        return f"{name}.{detail}"
    return name


def outcome_text(outcome) -> str:
    """(state, reason) as text: the reason of a completed procedure is its
    basis (actuator 12.8)."""
    if outcome is None:
        return "no answer"
    state, reason = outcome
    name = A.STATE_NAMES[state] if state < len(A.STATE_NAMES) else str(state)
    if state == A.COMPLETED:
        return f"{name} ({BASIS_NAMES.get(reason, reason)})"
    if reason in (None, A.R_NONE):
        return name
    return f"{name}: {REASON_NAMES.get(reason, reason)}"


def command_table(kind: int) -> dict:
    """Command name -> opcode for a kind: the common opcodes by their
    OP_ names, the kind's by its OP_<KIND>_ names without the prefix (and
    with it, so `gc_toggle` and `toggle` stay apart)."""
    table = {}
    kind_ops = A.CP_KIND.get(kind, {})
    for name in dir(A):
        if not name.startswith("OP_"):
            continue
        value = getattr(A, name)
        rest = name[3:]
        prefix = rest.split("_", 1)[0]
        if prefix in KIND_OP_PREFIX:
            if KIND_OP_PREFIX[prefix] != kind or value not in kind_ops:
                continue
            table[rest.lower()] = value
        elif (value in A.CP_COMMON or value in SPECIAL_OPS) and \
                value not in BLE_ONLY_OPS:
            table[rest.lower()] = value
    for name in [n for n in table if "_" in n]:
        prefix, short = name.split("_", 1)
        if prefix.upper() in KIND_OP_PREFIX and short not in table:
            table[short] = table[name]
    return table


def _int(text):
    t = str(text).strip()
    return int(t, 0) if not t.startswith("+") else int(t[1:], 0)


def field_value(kind, field, text):
    """One parameter from its text: a number, or a name for the fields
    that have names."""
    t = str(text).strip()
    low = t.lower()
    if field == "reason":
        return reason_byte(t)
    if field == "mode" and hasattr(A, "MODE_" + t.upper()):
        return getattr(A, "MODE_" + t.upper())
    if field == "window":
        return {"remote": A.WINDOW_REMOTE, "app": A.WINDOW_APP}.get(low) \
            if low in ("remote", "app") else _int(t)
    if field == "role" and hasattr(A, "ROLE_" + t.upper()):
        return getattr(A, "ROLE_" + t.upper())
    if field == "transport" and low in ("radiant", "ble"):
        return A.TRANSPORT_RADIANT if low == "radiant" else A.TRANSPORT_BLE
    if field == "semantic" and low in SEMANTICS.get(kind, {}):
        return SEMANTICS[kind][low]
    if field == "semantic" and low.startswith("custom") and low[6:].isdigit():
        return 15 + int(low[6:])            # custom 1-16 are ids 16-31
    if field in ("on",) and low in ("on", "off"):
        return int(low == "on")
    if field in ("k_slot", "address", "oob_confirm", "oob_random", "query"):
        return t.replace(":", "").upper()
    return _int(t)


def _split_args(args):
    pos, named = [], {}
    for a in filter(None, (x.strip() for x in args.split(","))) if args else []:
        if "=" in a:
            k, _, v = a.partition("=")
            named[k.strip()] = v.strip()
        else:
            pos.append(a)
    return pos, named


def query_hex(kind, page, d1=0xFF, d2=0xFF, times=1) -> str:
    """The Query parameters for an ordinary request: page 70 bytes 1-7."""
    raw = A.encode_page(kind, {"command_type": A.REQ_DATA_PAGE,
                               "serial": 0xFFFF, "descriptor_1": d1,
                               "descriptor_2": d2, "times": times,
                               "acknowledged": 0, "page": page},
                        page=A.PAGE_REQUEST)
    return raw[1:8].hex().upper()


def records_hex(kind, racp_opcode=A.RACP_REPORT, operator=A.RACP_OP_ALL,
                operand=0, filter_type=A.FILTER_EVENT) -> str:
    """The Query parameters for a record request: page 70 bytes 1-7 with
    command type 0x40 (actuator 22)."""
    raw = A.encode_page(kind, {"command_type": A.REQ_RECORDS,
                               "operand": operand & 0xFFFF,
                               "racp_opcode": racp_opcode,
                               "operator": operator, "times": 1,
                               "acknowledged": 0,
                               "filter_type": filter_type},
                        page=A.PAGE_REQUEST)
    return raw[1:8].hex().upper()


def command_fields(kind, name, args="") -> dict:
    """The Control Point fields of a command step."""
    table = command_table(kind)
    if name == "add_controller":
        raise ValueError("add_controller carries a key and is written over "
                         "BLE only (actuator 15.1)")
    if name not in table:
        raise ValueError(f"unknown step or command {name!r} for kind "
                         f"{A.KIND_NAMES.get(kind, kind)}")
    opcode = table[name]
    pos, named = _split_args(args)
    fields = {"opcode": opcode}
    if opcode == A.OP_SET_PARAMETER:
        order = ["parameter", "value"]
    elif opcode == A.OP_GET_PARAMETER:
        order = ["parameter", "index"]
    elif opcode == A.OP_QUERY and ("page" in named or (pos and len(
            pos[0]) != 14)):
        # query:page=P[,..] or query:P[,d1,d2]; 14 hex digits are page 70
        # bytes 1-7 as they are.
        pos += [None] * 3
        return {"opcode": opcode, "query": query_hex(
            kind, _int(named.get("page", pos[0] or 48)),
            _int(named.get("d1", pos[1] or 0xFF)),
            _int(named.get("d2", pos[2] or 0xFF)),
            _int(named.get("times", 1)))}
    else:
        order = [p[0] for p in A.cp_layout(kind, opcode) or []
                 if p[0] != "request_sequence"]
    if len(pos) > len(order):
        raise ValueError(f"{name}: at most {len(order)} positional "
                         f"argument(s): {', '.join(order) or 'none'}")
    for field, text in zip(order, pos, strict=False):
        fields[field] = field_value(kind, field, text)
    for field, text in named.items():
        fields[field] = field_value(kind, field, text)
    if opcode == A.OP_SET_PARAMETER and ("parameter" not in fields
                                         or "value" not in fields):
        raise ValueError("set_parameter needs PARAMETER,VALUE")
    layout = A.cp_layout(kind, opcode) or []
    missing = [p[0] for p in layout if not p[3] and p[0] not in fields
               and p[0] != "request_sequence"]
    if opcode not in SPECIAL_OPS and missing:
        raise ValueError(f"{name}: missing {', '.join(missing)}")
    return fields


@dataclasses.dataclass
class Step:
    name: str
    args: str = ""
    fields: dict | None = None       # a command's Control Point fields


def parse_step(kind, text) -> Step:
    name, _, args = text.partition(":")
    name = name.strip().lower().replace("-", "_")
    if name in ("pair", "status", "monitor", "wait", "request", "history",
                "presets", "group_info", "forget"):
        if name == "pair" and args not in ("", "remote", "app"):
            raise ValueError("pair, pair:remote or pair:app")
        if name in ("status", "monitor", "wait") and args:
            float(args)
        if name == "history":
            history_args(kind, args)        # checked now, not mid-run
        return Step(name, args)
    return Step(name, args, command_fields(kind, name, args))


def history_args(kind, args):
    """(racp opcode, operator, operand, filter type) of a history step."""
    pos, named = _split_args(args)
    op = RACP_OPS.get(pos[0] if pos else "report")
    if op is None:
        raise ValueError("history:report|number|abort")
    if op == A.RACP_DELETE:
        raise ValueError("records are not deleted over RadiANT (actuator 22)")
    operator = OPERATORS.get(named.get("op", "all"))
    if operator is None:
        raise ValueError(f"op={named.get('op')}: {'|'.join(OPERATORS)}")
    if operator not in RADIANT_OPERATORS:
        raise ValueError("less than or equal and within range are BLE only "
                         "(actuator 22): use tools/ble_component.py")
    ftype = named.get("filter", "event")
    ftype = FILTERS[ftype] if ftype in FILTERS else _int(ftype)
    operand = _int(named.get("from", 0))
    if operator == A.RACP_OP_GE and "from" not in named:
        raise ValueError("op=ge needs from=N")
    return op, operator, operand, ftype


# ==========================================================================
# Key store
# ==========================================================================

@dataclasses.dataclass
class Key:
    kind: int
    devnum: int
    k_slot: bytes
    slot: int
    counter: int = 1
    k_bcast: bytes | None = None
    generation: int | None = None
    w: int | None = None

    def to_json(self):
        return {"kind": self.kind, "devnum": self.devnum,
                "k_slot": self.k_slot.hex(), "slot": self.slot,
                "counter": self.counter,
                "k_bcast": self.k_bcast.hex() if self.k_bcast else None,
                "generation": self.generation, "w": self.w}

    @classmethod
    def from_json(cls, d):
        """A stored key. One with no counter is refused (ValueError): a
        counter of 1 would be below the component's last accepted, and
        every command dropped unanswered as a replay (14.1)."""
        if not isinstance(d.get("counter"), int) or d["counter"] < 1:
            raise ValueError(f"the key of kind {d.get('kind')} device "
                             f"{d.get('devnum')} has no counter: forget it "
                             "and pair again")
        return cls(d["kind"], d["devnum"], bytes.fromhex(d["k_slot"]),
                   d["slot"], d["counter"],
                   bytes.fromhex(d["k_bcast"]) if d.get("k_bcast") else None,
                   d.get("generation"), d.get("w"))


def _entry_id(d):
    return (d.get("kind"), d.get("devnum"))


class KeyStore:
    """The slots this PC holds: one entry per (kind, device number). The
    file holds K_slot, so it is written owner-only where the OS allows. A
    path of None keeps the keys in memory (a dry run).

    Several runs may share the file (one per component, or a group and a
    single run): save() takes a lock file, reads the file again and merges,
    entry by entry. An entry this run did not touch is kept as it is on
    disk; for one with the same K_slot on both sides the higher counter
    wins, so a counter never moves backwards (actuator 6: a counter at or
    below the component's last accepted is dropped as a replay). An entry
    that cannot be used (no counter) is kept untouched until forgotten or
    paired again; get() refuses it."""

    LOCK_WAIT_S = 10.0
    LOCK_STALE_S = 60.0

    def __init__(self, path=None):
        self.path = Path(path) if path else None
        self.keys = {}
        self.bad = {}                 # (kind, devnum) -> (raw entry, error)
        self.touched = set()          # put or dropped by this run
        for d in self._read():
            self._load(d)

    def _read(self):
        if not (self.path and self.path.is_file()):
            return []
        data = json.loads(self.path.read_text(encoding="utf-8"))
        return [d for d in data.get("keys", []) if isinstance(d, dict)]

    def _load(self, d):
        try:
            k = Key.from_json(d)
        except (ValueError, KeyError, TypeError) as e:
            self.bad[_entry_id(d)] = (d, str(e))
            return
        self.keys[(k.kind, k.devnum)] = k

    def get(self, kind, devnum):
        bad = self.bad.get((kind, devnum))
        if bad is not None:
            raise ValueError(bad[1])
        return self.keys.get((kind, devnum))

    def count(self, kind):
        """Keys held for components of this kind (usable or not)."""
        return sum(1 for k in self.keys if k[0] == kind) + \
            sum(1 for k in self.bad if k[0] == kind)

    def put(self, key):
        ident = (key.kind, key.devnum)
        self.keys[ident] = key
        self.bad.pop(ident, None)
        self.touched.add(ident)
        self.save()

    def drop(self, kind, devnum):
        ident = (kind, devnum)
        found = self.keys.pop(ident, None) is not None
        found |= self.bad.pop(ident, None) is not None
        if found:
            self.touched.add(ident)
            self.save()
        return found

    @contextlib.contextmanager
    def _locked(self):
        lock = self.path.with_name(self.path.name + ".lock")
        end = time.monotonic() + self.LOCK_WAIT_S
        while True:
            try:
                fd = os.open(lock, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
                break
            except FileExistsError:
                with contextlib.suppress(OSError):
                    if time.time() - lock.stat().st_mtime > self.LOCK_STALE_S:
                        os.unlink(lock)      # left by a run that died
                        continue
                if time.monotonic() >= end:
                    raise RuntimeError(f"key store locked: {lock}") from None
                time.sleep(0.05)
        try:
            os.close(fd)
            yield
        finally:
            with contextlib.suppress(OSError):
                os.unlink(lock)

    def _merge(self):
        """The file as it is now, under this run's changes."""
        disk = self._read()
        on_disk = {_entry_id(d) for d in disk}
        for ident in [i for i in list(self.keys) + list(self.bad)
                      if i not in on_disk and i not in self.touched]:
            self.keys.pop(ident, None)       # forgotten by another run
            self.bad.pop(ident, None)
        for d in disk:
            ident = _entry_id(d)
            mine = self.keys.get(ident)
            if mine is None:
                if ident not in self.touched:
                    self._load(d)            # another run's, or untouched
                continue
            counter = d.get("counter")
            if d.get("k_slot") != mine.k_slot.hex():
                if ident not in self.touched:
                    self.keys.pop(ident)
                    self._load(d)            # paired again by another run
                continue                     # ours is the newer pairing
            if isinstance(counter, int) and counter > mine.counter:
                mine.counter = counter       # never backwards

    def save(self):
        if not self.path:
            return
        self.path.parent.mkdir(parents=True, exist_ok=True)
        with self._locked():
            self._merge()
            self._write()

    def _write(self):
        entries = [k.to_json() for k in self.keys.values()] + \
            [raw for raw, _ in self.bad.values()]
        text = json.dumps({"keys": entries}, indent=1).encode("utf-8")
        # A new file, created owner-only before a byte of key goes in, under
        # a name nobody could have planted (O_EXCL). Windows ignores the
        # mode: the file inherits the user profile's ACL.
        tmp = self.path.with_name(f"{self.path.name}.{os.getpid()}."
                                  f"{os.urandom(4).hex()}.tmp")
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL |
                     getattr(os, "O_BINARY", 0), 0o600)
        try:
            with os.fdopen(fd, "wb") as f:
                f.write(text)
            os.replace(tmp, self.path)
        except BaseException:
            with contextlib.suppress(OSError):
                os.unlink(tmp)
            raise


# ==========================================================================
# Links: what carries the messages
# ==========================================================================

class WallClock:
    """The real time in ms, as FakeClock's `now`."""

    @property
    def now(self):
        return time.monotonic() * 1000.0


def channel_period(kind) -> int:
    return A.CHANNEL_PERIODS.get(kind, 8192)


def message_period_ms(kind) -> float:
    """One message of the component's rotation: a step of 30 slots on the
    standby grid (13.3), whatever period this controller listens at."""
    if kind in A.STANDBY_GRID_KINDS:
        return A.period_ms(A.PERIOD_STANDBY)
    return A.period_ms(channel_period(kind))


class ModelLink:
    """An in-process component (tools/ant_component.py) stands in for the
    radio: recv() moves the component's clock one channel period (on the
    standby grid, up to 30 slots) and returns its next message; send()
    hands a frame to it. `alive` False is a member switched off."""

    def __init__(self, component):
        self.component = component
        self.clock = component.clock
        self.kind = component.kind
        self.devnum = component.devnum
        self.period_ms = A.period_ms(channel_period(self.kind))
        self.alive = True
        self.sent = []
        self.lost = False

    def recv(self):
        c = self.component
        if not self.alive:
            self.clock.advance(self.period_ms)
            return None
        if self.kind in A.STANDBY_GRID_KINDS:
            for _ in range(A.STANDBY_EVERY):
                c.advance(self.period_ms, step=self.period_ms)
                tx = c.radiant_slot()
                if tx is not None:
                    return b"".join(tx.packets)
            return None
        c.advance(self.period_ms, step=min(self.period_ms, 25.0))
        return b"".join(c.radiant_message().packets)

    def send(self, data) -> bool:
        if not self.alive:
            return False
        self.sent.append(bytes(data))
        self.component.radiant_receive(bytes(data))
        return True

    def press_button(self, window):
        """The component's own pairing button (a dry run)."""
        self.component.open_window(window)

    def close(self):
        pass


class ComponentNotFound(RuntimeError):
    """The channel search ended without hearing the component."""


class MissingLink:
    """A group member that was not found: nothing is sent or received, so
    the group reports it as *member missing* and still commands the rest."""

    def __init__(self, kind, devnum):
        self.kind, self.devnum = kind, devnum
        self.clock = WallClock()
        self.lost = True

    def recv(self):
        return None

    def send(self, data) -> bool:
        return False

    def press_button(self, window):
        pass

    def close(self):
        pass


class StickLink:
    """A bidirectional slave channel on an ANT stick (the RadiANT dongle as
    a plain ANT stick, or any ANT USB stick), on the component's channel:
    ANT+ network key, RF 57, transmission type 0x05, the kind's device type
    and period (actuator 13.1). `devnum` 0 pairs with the first component of
    the kind heard. Bursts are joined with ant_component.BurstAssembler."""

    def __init__(self, dev, reader, channel, kind, devnum=0, period=None,
                 search_s=30.0):
        from ant_wire import (
            MESG_ASSIGN_CHANNEL_ID,
            MESG_CHANNEL_ID_ID,
            MESG_CHANNEL_MESG_PERIOD_ID,
            MESG_CHANNEL_RADIO_FREQ_ID,
            MESG_CHANNEL_SEARCH_TIMEOUT_ID,
            MESG_OPEN_CHANNEL_ID,
        )
        self.dev, self.reader, self.channel = dev, reader, channel
        self.kind = kind
        self.clock = WallClock()
        counts = period or channel_period(kind)
        self.period_ms = A.period_ms(counts)
        self.asm = A.BurstAssembler()
        self.queue = []
        self.tx_result = None
        self.tx_open = 0.0          # when the unfinished transfer began
        # One reader serves every channel of the stick: a frame read by one
        # link for another channel goes to that link, not to the floor.
        if not hasattr(reader, "radiant_links"):
            reader.radiant_links = {}
        reader.radiant_links[channel] = self
        self.lost = False
        dt = A.DEVICE_TYPES[kind]
        steps = [
            (MESG_ASSIGN_CHANNEL_ID, bytes([channel, 0x00, 0x00]), "assign"),
            (MESG_CHANNEL_ID_ID, bytes([channel, devnum & 0xFF, devnum >> 8,
                                        dt, A.TRANSMISSION_TYPE]),
             f"channel id #{devnum} type {dt:#04x}"),
            (MESG_CHANNEL_RADIO_FREQ_ID, bytes([channel, A.RF_CHANNEL]), "rf 57"),
            (MESG_CHANNEL_MESG_PERIOD_ID,
             bytes([channel, counts & 0xFF, counts >> 8]), "period"),
            (MESG_CHANNEL_SEARCH_TIMEOUT_ID,
             bytes([channel, min(255, int(search_s / 2.5))]), "search"),
            (MESG_OPEN_CHANNEL_ID, bytes([channel]), "open"),
        ]
        for msg_id, payload, name in steps:
            if not self._command(msg_id, payload):
                raise RuntimeError(f"{name} refused")
        deadline = time.monotonic() + search_s
        while time.monotonic() < deadline:
            got = self._read(deadline)
            if got is not None:
                self.queue.append(got)
                break
        else:
            # Closed, or its search goes on taking air from other channels.
            self.close()
            raise ComponentNotFound(
                f"no {A.KIND_NAMES[kind]} component found in "
                f"{search_s:g} s")
        self.devnum = self._channel_id()

    def _command(self, msg_id, payload, timeout=2.0) -> bool:
        """A configuration message, True when the stick answers it with
        RESPONSE_NO_ERROR (as ant_fec_control.command, without needing
        pyusb to import)."""
        from ant_probe import EP_OUT
        from ant_wire import MESG_RESPONSE_EVENT_ID, frame
        self.dev.write(EP_OUT, frame(msg_id, payload))
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            r = self.reader.next_frame(deadline)
            if r and r[0] == MESG_RESPONSE_EVENT_ID and len(r[1]) >= 3 \
                    and r[1][1] == msg_id:
                return r[1][2] == 0
            got = self._frame(r)
            if got is not None:
                self.queue.append(got)
        return False

    def _channel_id(self):
        from ant_probe import EP_OUT
        from ant_wire import MESG_CHANNEL_ID_ID, MESG_REQUEST_ID, frame
        self.dev.write(EP_OUT, frame(MESG_REQUEST_ID,
                                     bytes([self.channel, MESG_CHANNEL_ID_ID])))
        deadline = time.monotonic() + 2.0
        while time.monotonic() < deadline:
            r = self.reader.next_frame(deadline)
            if r and r[0] == MESG_CHANNEL_ID_ID and len(r[1]) >= 5 \
                    and r[1][0] == self.channel:
                return r[1][1] | r[1][2] << 8
            self._frame(r)
        raise RuntimeError("no channel ID from the stick")

    def _frame(self, r):
        """One frame from the stick: a whole message of ours, or None."""
        from ant_wire import (
            EVENT_CHANNEL_CLOSED,
            EVENT_RX_SEARCH_TIMEOUT,
            EVENT_TRANSFER_TX_COMPLETED,
            EVENT_TRANSFER_TX_FAILED,
            MESG_ACKNOWLEDGED_DATA_ID,
            MESG_BROADCAST_DATA_ID,
            MESG_BURST_DATA_ID,
            MESG_EVENT_ID,
            MESG_RESPONSE_EVENT_ID,
        )
        if not r:
            return None
        msg_id, body = r[0], bytes(r[1])
        if not body:
            return None
        if body[0] & 0x1F != self.channel:
            other = getattr(self.reader, "radiant_links", {}).get(body[0] & 0x1F)
            if other is not None and other is not self:
                got = other._frame(r)
                if got is not None:
                    other.queue.append(got)
            return None
        if msg_id in (MESG_BROADCAST_DATA_ID, MESG_ACKNOWLEDGED_DATA_ID) \
                and len(body) >= 9:
            return body[1:9]
        if msg_id == MESG_BURST_DATA_ID and len(body) >= 9:
            seq, last = body[0] >> 5 & 0x03, bool(body[0] & 0x80)
            return self.asm.feed(seq, last, body[1:9])
        if msg_id == MESG_RESPONSE_EVENT_ID and len(body) >= 3:
            if body[1] == MESG_EVENT_ID:
                if body[2] == EVENT_TRANSFER_TX_COMPLETED:
                    self.tx_result = True
                elif body[2] == EVENT_TRANSFER_TX_FAILED:
                    self.tx_result = False
                elif body[2] in (EVENT_RX_SEARCH_TIMEOUT, EVENT_CHANNEL_CLOSED):
                    self.lost = True
            elif body[2] != 0:              # refused by the stick
                self.tx_result = False
        return None

    def _read(self, deadline):
        r = self.reader.next_frame(min(deadline, time.monotonic() + 0.05))
        return self._frame(r)

    def recv(self):
        if self.queue:
            return self.queue.pop(0)
        deadline = time.monotonic() + 2.5 * self.period_ms / 1000.0
        while time.monotonic() < deadline and not self.lost:
            got = self._read(deadline)
            if got is not None:
                return got
        return None

    def send(self, data) -> bool:
        """8 bytes acknowledged, or a burst; True when the stick reports the
        transfer completed (the component acknowledged it)."""
        from ant_probe import EP_OUT
        from ant_wire import MESG_ACKNOWLEDGED_DATA_ID, MESG_BURST_DATA_ID, frame
        data = bytes(data)
        # One transfer at a time: a burst written while the stick still
        # works on the last one can stall a Garmin USB-m stick until it is
        # unplugged (bench 2026-12-22). `tx_open` is a transfer that has not
        # reported its end, on any channel of the stick; after 2 s without
        # one it is given up.
        for x in self.reader.radiant_links.values():
            while x.tx_open and x.tx_result is None and not x.lost and \
                    time.monotonic() < x.tx_open + 2.0:
                got = self._read(x.tx_open + 2.0)
                if got is not None:
                    self.queue.append(got)
        self.tx_result = None
        self.tx_open = time.monotonic()
        if len(data) == 8:
            self.dev.write(EP_OUT, frame(MESG_ACKNOWLEDGED_DATA_ID,
                                         bytes([self.channel]) + data))
        else:
            for seq, last, payload in A.burst_split(data):
                ch = self.channel | seq << 5 | (0x80 if last else 0)
                self.dev.write(EP_OUT, frame(MESG_BURST_DATA_ID,
                                             bytes([ch]) + payload))
        deadline = time.monotonic() + 4 * self.period_ms / 1000.0 + 0.1
        while self.tx_result is None and time.monotonic() < deadline:
            got = self._read(deadline)
            if got is not None:
                self.queue.append(got)
        if self.tx_result is not None:
            self.tx_open = 0.0
        return bool(self.tx_result)

    def press_button(self, window):
        print(f"  press the component's {'remote' if window == A.WINDOW_REMOTE else 'app'} "
              "pairing button now")

    def close(self):
        from ant_wire import MESG_CLOSE_CHANNEL_ID
        self._command(MESG_CLOSE_CHANNEL_ID, bytes([self.channel]))


class _LinkShim:
    """What RadiantController calls `component`: its sends (a command, a
    retransmission, a resend after a stale session) go to the link; it
    has nothing queued to pump."""
    tagged_q = status_q = wake48 = ()

    def __init__(self, link, session_id):
        self.link = link
        self.session_id = session_id

    def radiant_receive(self, data):
        self.link.send(data)


# ==========================================================================
# One component
# ==========================================================================

def page_key(page: bytes):
    """A page's identity for "changed": the page, and its subpage or record
    selector where it has one."""
    if page[0] in (A.PAGE_DISCOVERY_2, A.PAGE_SESSIONS, A.PAGE_FAULTS,
                   A.PAGE_USAGE, A.PAGE_COORDINATION, A.PAGE_DECLARATION,
                   A.PAGE_DESCRIPTOR, A.PAGE_VALUE, A.PAGE_STATISTICS):
        return (page[0], page[1])
    return (page[0],)


def decode(kind, page: bytes):
    try:
        return A.decode_page(kind, page)
    except Exception:                      # noqa: BLE001 - any odd page
        return {"page": page[0], "raw": page.hex().upper()}


@dataclasses.dataclass
class CommandResult:
    fields: dict
    counter: int | None
    states: list                    # every (state, reason) believed, in order
    answers: list                   # tagged answer pages (a query)
    error: str | None = None

    @property
    def outcome(self):
        """The last state believed. A query has no page 33 when it is
        answered (its tagged pages are the answer): answered is
        *completed*, as the component holds it."""
        if self.states:
            return self.states[-1]
        if self.answers:
            return (A.COMPLETED, A.BASIS_MEASURED)
        return None

    @property
    def ok(self):
        if self.error:
            return False
        o = self.outcome
        if o is None:
            return bool(self.answers)
        return o[0] in (A.COMPLETED, A.ACCEPTED, A.EXECUTING, A.PENDING)


class ComponentSession:
    """The host side of one component on one link. With a `store`, a block
    of counters is written to it before any of the block is used
    (RadiantController's persist hook), so a run that dies mid-block never
    leaves a stored counter at or below one the component accepted."""

    def __init__(self, link, kind, key=None, out=print, store=None):
        self.link = link
        self.store = store
        self._rc_sid = None           # control taken (answered) under this id
        self._rc_ask = None           # (id, counter) of one asked in a loop
        self.kind = kind
        self.clock = link.clock
        self.device_type = A.DEVICE_TYPES[kind]
        self.out = out
        self.session_id = None
        self.pages = {}               # page_key -> latest bytes
        self.heard = 0
        self.answers = {}             # query counter -> [page bytes]
        self.listeners = []
        self.pairer = None
        self.key = None
        self.ctl = None
        if key is not None:
            self.attach(key)

    @property
    def devnum(self):
        return self.link.devnum

    def attach(self, key):
        self.key = key
        self.ctl = A.RadiantController(key.k_slot, key.slot, self.device_type,
                                       self.devnum, self.clock,
                                       component=_LinkShim(self.link,
                                                           self.session_id),
                                       counter=key.counter,
                                       persist=self._persist)

    def _persist(self, end):
        """The first counter not reserved, stored before the block is used.
        A key not yet in the store (pairing) is stored when pairing ends."""
        key = self.key
        key.counter = max(key.counter, end)
        if self.store is None:
            return
        try:
            held = self.store.get(key.kind, key.devnum)
        except ValueError:
            held = None
        if held is not None and held.k_slot == key.k_slot:
            try:
                self.store.put(key)
            except OSError as e:
                raise RuntimeError(f"cannot store the counter: {e}") from e

    def _rc_settle(self):
        """A Request Control asked in a command's loop, once answered."""
        if self._rc_ask is None:
            return
        sid, n = self._rc_ask
        r = self.ctl.results.get(n)
        if r is not None and r[0] == A.COMPLETED:
            self._rc_sid = sid
            self._rc_ask = None
        # otherwise kept: not asked again in this loop (the next command
        # asks, since _rc_sid is still another id)

    def _sync_counter(self):
        """The key's counter: never below the controller's next."""
        if self.key is not None and self.ctl is not None:
            self.key.counter = max(self.key.counter, self.ctl.counter)

    # --- receive -------------------------------------------------------

    def pump(self):
        """One message from the component; None if nothing came."""
        data = self.link.recv()
        if data is None:
            return None
        data = bytes(data)
        self.heard += 1
        first = data[:8]
        if first[0] == A.PAGE_DISCOVERY:
            self.session_id = A.from_le(first[2:6])
        if self.pairer is not None:
            if self.pairer.state == "searching" and \
                    self._window_offered(self.pairer, first):
                self.pairer.candidate(self.devnum)
            self.pairer.hear(self.devnum, first)
        if self.ctl is not None:
            if self.ctl.session_id is None and self.session_id is not None \
                    and first[0] != A.PAGE_DISCOVERY:
                self.ctl.session_id = self.session_id
            self.ctl.hear(data)
            if len(data) == 16 and first[0] != A.PAGE_STATUS:
                self._tagged_answer(data)
        if len(data) == 8 or first[0] != A.PAGE_STATUS:
            self.pages[page_key(first)] = first
        for cb in self.listeners:
            cb(data)
        return data

    def _tagged_answer(self, data):
        k_sess = self.ctl.k_sess()
        for counter in self.answers:
            if A.verify_tagged_page(k_sess, self.device_type, self.devnum,
                                    self.ctl.session_id, self.ctl.slot,
                                    counter, data):
                self.answers[counter].append(data[:8])
                return counter
        return None

    def listen(self, seconds):
        end = self.clock.now + seconds * 1000.0
        while self.clock.now < end and not self.link.lost:
            self.pump()

    def ensure_session(self, timeout_s=SESSION_WAIT_S):
        """The session id (page 48); asked for with a public page 70 if the
        rotation has not shown it. Asked again every second until the wait
        ends: with several components on one stick a request is often lost
        where two channels overlap. Not asked while old messages are still
        queued (received while another link was served), or the requests
        would all be spent before anything new is read."""
        end = self.clock.now + timeout_s * 1000.0
        ask_at = self.clock.now
        while self.session_id is None and self.clock.now < end and \
                not self.link.lost:
            if self.pump() is not None and self.session_id is None and \
                    self.heard % 8 == 0 and self.clock.now >= ask_at and \
                    not getattr(self.link, "queue", None):
                self.request_page(A.PAGE_DISCOVERY)
                ask_at = self.clock.now + 1000.0
        if self.session_id is not None and self.ctl is not None and \
                self.ctl.session_id is None:
            self.ctl.session_id = self.session_id
        return self.session_id

    def request_page(self, page, d1=0xFF, d2=0xFF, times=1):
        """A public page 70 (actuator 22), untagged."""
        return self.link.send(A.encode_page(self.kind, {
            "command_type": A.REQ_DATA_PAGE, "serial": 0xFFFF,
            "descriptor_1": d1, "descriptor_2": d2, "times": times,
            "acknowledged": 0, "page": page}, page=A.PAGE_REQUEST))

    # --- pairing (28.1, 28.2.4) ---------------------------------------

    @staticmethod
    def _window_offered(pr, page):
        """Page 60 frame 0 of the window `pr` wants names the candidate, as
        the dongle's act_link.c does. The channel follows one component, so
        one that shows no window yet must not be excluded: the user may
        press its button any time in the pairer's 30 s."""
        if page[0] != A.PAGE_PAIRING:
            return False
        frame = A.decode_pairing_frame(page)
        return frame["frame"] == "beacon" and \
            frame["window"] == pr.window and \
            (not pr.kind or frame["kind"] == pr.kind)

    def pair(self, window=A.WINDOW_REMOTE, timeout_s=PAIR_TIMEOUT_S,
             scalar=None, press=True):
        """Pair in the component's window. Returns the Key, or raises
        RuntimeError with the pairer's state."""
        if press:
            self.link.press_button(window)
        pr = S28.RadiantPairer(self.clock, window, kind=self.kind,
                               scalar=scalar or os.urandom(32))
        self.pairer = pr
        rc_counter = None
        since = 0
        end = self.clock.now + timeout_s * 1000.0
        period = self.link.period_ms
        message = message_period_ms(self.link.kind)
        try:
            while self.clock.now < end and not self.link.lost:
                data = self.pump()
                if data is not None:
                    frame = pr.next_reply()
                    if frame is not None:
                        pr.acked(self.link.send(frame))
                pr.tick()
                if pr.state == "confirming" and rc_counter is None:
                    if self.ensure_session() is None:
                        raise RuntimeError("no session id (page 48)")
                    key = Key(self.kind, self.devnum, pr.k_slot, pr.slot)
                    self.attach(key)
                    self.ctl.session_id = self.session_id
                    rc_counter = self.ctl.counter
                    pr.request_sent(self.session_id, rc_counter)
                    self._rc_sid = self.session_id   # answered: pairing
                    self.ctl.send(dict(RC_FIELDS))
                if rc_counter is not None and pr.state == "confirming":
                    r = self.ctl.results.get(rc_counter)
                    since += 1
                    if r is not None:
                        pr.answered(r[0] == A.COMPLETED)
                    elif since % RETRY_MESSAGES == 0:
                        # Past 2.52 s nothing is sent; the pairer times out.
                        self.ctl.retransmit(rc_counter)
                if pr.state in ("failed", "table full"):
                    if pr.devnum is None:
                        raise RuntimeError(
                            f"pairing failed: component #{self.devnum} "
                            "showed no such window in "
                            f"{A.PAIR_READY_MS / 1000:.0f} s (another one "
                            "nearby? name yours by its device number)")
                    raise RuntimeError(f"pairing {pr.state}")
                if pr.state == "joined":
                    if not pr.x_auth or pr.k_bcast is not None:
                        break
                    if pr.asks >= S28.ROOT_ASKS and self.clock.now - \
                            pr.asked[2] >= S28.ROOT_MISS_MESSAGES * message:
                        # 28.2.4: asked three times; page 1 is used
                        # unverified. The slot is ours all the same.
                        self.out("  no X_AUTH root set after three asks: "
                                 "page 1 unverified")
                        break
                    if pr.needs_root(message):
                        pr.request_sent(self.session_id, self.ctl.counter)
                        self.ctl.send(dict(RC_FIELDS))
            else:
                raise RuntimeError(f"pairing timed out ({pr.state})")
        finally:
            self.pairer = None
        self._sync_counter()
        self.key.k_bcast = pr.k_bcast
        self.key.generation = pr.generation
        self.key.w = pr.w
        return self.key

    # --- commands -------------------------------------------------------

    def command(self, fields, timeout_s=COMMAND_TIMEOUT_S, max_age_ms=None):
        """Send one command and follow its tagged page 33 answers (and the
        tagged answer pages of a query) until a terminal state."""
        steps = self.command_steps(fields, timeout_s, max_age_ms)
        while True:
            try:
                next(steps)
            except StopIteration as done:
                return done.value

    def command_steps(self, fields, timeout_s=COMMAND_TIMEOUT_S,
                      max_age_ms=None):
        """command() one message at a time: a generator that yields after
        each message heard and returns the CommandResult, so a coordinator
        can follow several members at once."""
        fields = dict(fields)
        if self.ctl is None:
            return CommandResult(fields, None, [], [], "no key: pair first")
        if self.ensure_session() is None:
            return CommandResult(fields, None, [], [], "no session id (page 48)")
        # one deadline for the command, Request Control ahead of it included
        end = self.clock.now + timeout_s * 1000.0
        if self._rc_sid != self.ctl.session_id and \
                fields["opcode"] != A.OP_REQUEST_CONTROL:
            # Control is not known to be held under this id: the component
            # restarted since control was taken (a new id on page 48), or
            # the key was restored and this session has not taken control
            # yet - the component may have lost power since the key was
            # last used. A new session refuses everything before Request
            # Control (*rejected: stale session*), so it is asked once
            # here, before the command, within the command's own deadline.
            # A component that still holds control answers it completed
            # all the same (it runs twice harmlessly).
            why = "after a restart" if self._rc_sid is not None \
                else "for a restored key"
            sid = self.ctl.session_id
            rc = yield from self.command_steps(
                dict(RC_FIELDS), max(0.0, (end - self.clock.now) / 1000.0))
            if not rc.ok:
                # not taken: the next command asks again
                return CommandResult(fields, None, rc.states, [],
                                     f"Request Control {why}: "
                                     + (rc.error or outcome_text(rc.outcome)))
            self._rc_sid = sid
            if self.clock.now >= end:
                # Control arrived after the command's deadline: the
                # command is not sent at all (review d55671e7 finding 03).
                # No counter, no states: never sent, so a caller may
                # safely send it again (MQTT "lost", not "unknown").
                return CommandResult(fields, None, [], [], UNSENT_TIMEOUT)
        if fields["opcode"] in RELATIVE_OPS and \
                "request_sequence" not in fields:
            fields["request_sequence"] = self.ctl.counter & 0xFF
        is_query = fields["opcode"] in (A.OP_QUERY, A.OP_GET_PARAMETER,
                                        A.OP_GET_DESCRIPTOR)
        records = fields["opcode"] == A.OP_QUERY and A.decode_page(
            self.kind, bytes([A.PAGE_REQUEST]) + bytes.fromhex(
                fields.get("query", "FF" * 7)).ljust(7, b"\xFF"))\
            .get("command_type") == A.REQ_RECORDS
        counter = self.ctl.counter
        sent_sid = self.ctl.session_id
        self.answers[counter] = []
        self.ctl.send(fields, max_age_ms)
        states, quiet, since = [], 0, 0
        try:
            while self.clock.now < end and not self.link.lost:
                got = self.pump()
                since += 1
                counter = self._follow(counter, fields)
                r = self.ctl.results.get(counter)
                if r is not None and (not states or states[-1] != r):
                    states.append(r)
                ans = self.answers.get(counter, [])
                if r is not None and r[0] in A.TERMINAL:
                    break
                if records and ans and _record_end(ans[-1]):
                    break
                if is_query and not records and ans:
                    quiet = quiet + 1 if got is None or len(got) == 8 else 0
                    if quiet >= QUERY_QUIET_MESSAGES:
                        break
                self._rc_settle()
                if self.ctl.held and not self.ctl.confirmed and \
                        self._rc_sid != self.ctl.session_id and \
                        (self._rc_ask is None or
                         self._rc_ask[0] != self.ctl.session_id):
                    # A new session id (page 48): the command refused stale
                    # waits for a tagged answer under it (owner ruling
                    # 2026-12-19), and the new session takes Request
                    # Control first anyway. Once per id here; one not
                    # answered *completed* is asked again by the next
                    # command.
                    self._rc_ask = (self.ctl.session_id, self.ctl.counter)
                    self.ctl.send(dict(RC_FIELDS))
                if r is None and not ans and since >= RETRY_MESSAGES:
                    since = 0
                    self.ctl.retransmit(counter)
                yield
            answers = list(self.answers.get(counter, []))
        finally:
            self.answers.pop(counter, None)
            self.ctl.outstanding.pop(counter, None)
            self._sync_counter()
        error = None
        if not states and not answers:
            error = "no answer"
        if fields["opcode"] == A.OP_REQUEST_CONTROL and states and \
                states[-1][0] == A.COMPLETED and \
                self.ctl.session_id == sent_sid:
            self._rc_sid = sent_sid     # control taken: not asked again
        return CommandResult(fields, counter, states, answers, error)

    def _follow(self, counter, fields):
        """The counter now carrying this command: a resend after a stale
        session (section 6) takes a new one."""
        if counter in self.ctl.outstanding or counter in self.ctl.results:
            return counter
        body = A.encode_control_point(self.kind, fields)
        for c, o in sorted(self.ctl.outstanding.items(), reverse=True):
            if o.get("body") == body:
                self.answers.setdefault(c, self.answers.pop(counter, []))
                return c
        return counter

    def query(self, page, d1=0xFF, d2=0xFF, times=1, **kw):
        return self.command({"opcode": A.OP_QUERY,
                             "query": query_hex(self.kind, page, d1, d2,
                                                times)}, **kw)

    def history(self, racp_opcode=A.RACP_REPORT, operator=A.RACP_OP_ALL,
                operand=0, filter_type=A.FILTER_EVENT, **kw):
        """A record request inside Query; the answer is the records, then
        event 0 *end of a record transfer* (actuator 22)."""
        if operator not in RADIANT_OPERATORS:
            raise ValueError("less than or equal and within range are BLE "
                             "only (actuator 22)")
        return self.command({"opcode": A.OP_QUERY,
                             "query": records_hex(self.kind, racp_opcode,
                                                  operator, operand,
                                                  filter_type)}, **kw)


def _relative_ops():
    """Opcodes with a request sequence (repeat detection on BLE; on
    RadiANT the counter does it, the field is still sent)."""
    ops = {A.OP_INPUT, A.OP_STEP, A.OP_TOGGLE}
    for kind_ops in A.CP_KIND.values():
        for op, layout in kind_ops.items():
            if layout and layout[0][0] == "request_sequence":
                ops.add(op)
    return frozenset(ops)


RELATIVE_OPS = _relative_ops()


def _record_end(page: bytes) -> bool:
    return page[0] == A.PAGE_EVENT and \
        A.decode_page(0, page)["code"] == A.EV_RECORD_END


def record_end_fields(page: bytes) -> dict:
    """Event 0's data: the RACP opcode, its response code and the count."""
    data = bytes.fromhex(A.decode_page(0, page)["data"])
    return {"racp_opcode": data[0], "response_code": data[1],
            "count": A.from_le(data[2:4])}


# ==========================================================================
# Groups (future-components 2.11, actuator 12.10)
# ==========================================================================

def group_outcome(outcomes):
    """The group's state from its members' (state, reason), None for a
    member that never answered. For the group such a member counts as
    *failed: member missing*, so a group never reads *Completed* over a
    silent member; the member itself is reported *unknown* (Group.command),
    since its command may have run unheard (future-components 2.11)."""
    states = [o if o is not None else (A.FAILED, A.R_MEMBER_MISSING)
              for o in outcomes]
    if not states:
        return None
    open_ = [s for s in states if s[0] not in A.TERMINAL]
    if open_:
        return (min(s[0] for s in open_), A.R_NONE)
    kinds = {s[0] for s in states}
    if kinds == {A.COMPLETED}:
        return (A.COMPLETED, A.R_NONE)
    if A.COMPLETED in kinds:
        return (A.PARTIAL, A.R_NONE)
    if len(kinds) == 1:
        reasons = {s[1] for s in states}
        return (states[0][0], reasons.pop() if len(reasons) == 1 else A.R_NONE)
    return (A.FAILED, A.R_NONE)


class Group:
    """The host tool as a coordinator: one procedure per configured member,
    each on its own link, followed in turn."""

    def __init__(self, sessions):
        self.sessions = list(sessions)

    def command(self, fields, timeout_s=COMMAND_TIMEOUT_S):
        """(group outcome, [(devnum, outcome, CommandResult)]). Each member's
        command goes out in the first round, then each is followed in turn, a
        message at a time, until all have ended. A member's outcome is None
        (*unknown*) when its command went out and nothing answered: it may
        have run. One never sent (no key, no session id) is *failed: member
        missing*."""
        running = [s.command_steps(fields, timeout_s) for s in self.sessions]
        results = [None] * len(running)
        while any(r is None for r in results):
            for i, steps in enumerate(running):
                if results[i] is not None:
                    continue
                try:
                    next(steps)
                except StopIteration as done:
                    results[i] = done.value
        members = []
        for s, r in zip(self.sessions, results, strict=True):
            o = r.outcome
            if o is None and r.counter is None:
                o = (A.FAILED, A.R_MEMBER_MISSING)     # never sent
            members.append((s.devnum, o, r))
        return group_outcome([m[1] for m in members]), members


# ==========================================================================
# Running steps
# ==========================================================================

def describe_page(kind, page: bytes) -> str:
    f = decode(kind, page)
    f = {k: v for k, v in f.items() if k != "page"}
    return f"page {page[0]}: " + ", ".join(f"{k}={v}" for k, v in f.items())


def _hex(value):
    return "unknown" if value is None else f"{value:08X}"


def print_status(session):
    keys = sorted(session.pages)
    if not keys:
        session.out("    nothing heard")
    for k in keys:
        session.out("    " + describe_page(session.kind, session.pages[k]))


class Runner:
    """Runs parsed steps against one session or a group; prints as it goes
    and returns False if any step did not end as expected."""

    def __init__(self, sessions, store, window=A.WINDOW_REMOTE, out=print,
                 timeout_s=COMMAND_TIMEOUT_S, pair_scalar=None):
        self.sessions = sessions
        self.store = store
        self.out = out
        self.timeout_s = timeout_s
        self.pair_scalar = pair_scalar
        self.window = window

    @property
    def kind(self):
        return self.sessions[0].kind

    def run(self, steps):
        ok = True
        try:
            for step in steps:
                try:
                    good = self.run_step(step)
                except (RuntimeError, ValueError) as e:
                    self.out(f"  {step.name}: {e}")
                    good = False
                ok &= bool(good)
                # a group goes on without a member that is missing
                if all(s.link.lost for s in self.sessions):
                    self.out("  the component was lost")
                    return False
        finally:
            # The counter moved on whatever happened: a later run below the
            # component's last accepted counter is dropped unanswered
            # (14.1).
            for s in self.sessions:
                try:
                    held = self.store.get(s.kind, s.devnum)
                except ValueError:
                    held = None
                if s.key is not None and held is not None:
                    s._sync_counter()
                    self.store.put(s.key)
        return ok

    def run_step(self, step):
        name = step.name
        label = name + (f":{step.args}" if step.args else "")
        if name == "pair":
            window = A.WINDOW_APP if step.args == "app" else A.WINDOW_REMOTE
            good = True
            for s in self.sessions:
                key = s.pair(window, scalar=self.pair_scalar)
                self.store.put(key)
                xa = (f", X_AUTH root generation {key.generation} W {key.w}"
                      if key.k_bcast else "")
                self.out(f"  {label} #{s.devnum}: joined, slot {key.slot}, "
                         f"key id {A.key_id(key.k_slot):08X}{xa}")
            return good
        if name == "forget":
            for s in self.sessions:
                dropped = self.store.drop(s.kind, s.devnum)
                self.out(f"  forget #{s.devnum}: "
                         f"{'dropped' if dropped else 'no key held'}")
            return True
        if name in ("status", "wait", "monitor"):
            seconds = float(step.args) if step.args else \
                {"status": 3.0, "wait": 1.0, "monitor": 30.0}[name]
            for s in self.sessions:
                if name == "monitor":
                    monitor(s, seconds)
                else:
                    s.listen(seconds)
                if name == "status":
                    self.out(f"  status #{s.devnum} ({s.heard} messages, "
                             f"session id {_hex(s.session_id)}):")
                    print_status(s)
            return True
        if name == "request":
            pos, _ = _split_args(step.args)
            page = _int(pos[0]) if pos else A.PAGE_DISCOVERY
            d1 = _int(pos[1]) if len(pos) > 1 else 0xFF
            d2 = _int(pos[2]) if len(pos) > 2 else 0xFF
            for s in self.sessions:
                s.request_page(page, d1, d2)
                s.listen(4 * s.link.period_ms / 1000.0 + 0.5)
                got = [p for k, p in s.pages.items() if k[0] == page]
                self.out(f"  {label} #{s.devnum}: "
                         + ("; ".join(describe_page(s.kind, p) for p in got)
                            or "no answer"))
            return True
        if name == "history":
            op, operator, operand, ftype = history_args(self.kind, step.args)
            good = True
            for s in self.sessions:
                r = s.history(op, operator, operand, ftype,
                              timeout_s=self.timeout_s)
                good &= self._print_history(s, label, r)
            return good
        if name in ("presets", "group_info"):
            d1 = 1 if name == "presets" else 0
            good = True
            for s in self.sessions:
                r = s.query(A.PAGE_COORDINATION, d1, 0xFF,
                            timeout_s=self.timeout_s)
                good &= self._print_command(s, label, r)
            return good
        # A Control Point command.
        if len(self.sessions) > 1:
            return self._group(label, step.fields)
        s = self.sessions[0]
        return self._print_command(s, label, s.command(
            step.fields, timeout_s=self.timeout_s))

    def _group(self, label, fields):
        outcome, members = Group(self.sessions).command(fields, self.timeout_s)
        self.out(f"  {label} (group of {len(members)}): "
                 f"{outcome_text(outcome)}")
        for devnum, o, r in members:
            text = "unknown: sent, no answer (it may have run)" \
                if o is None else outcome_text(o)
            self.out(f"    #{devnum}: {text}"
                     + (f" [{r.error}]" if r.error and r.outcome is None
                        and o is not None else ""))
        return outcome is not None and outcome[0] == A.COMPLETED

    def _print_command(self, s, label, r):
        trail = " -> ".join(outcome_text(x) for x in r.states)
        self.out(f"  {label} #{s.devnum}: "
                 + (r.error if r.error else trail or "answered"))
        for page in r.answers:
            self.out("    " + describe_page(s.kind, page))
        return r.ok

    def _print_history(self, s, label, r):
        if r.error:
            self.out(f"  {label} #{s.devnum}: {r.error}")
            return False
        if r.states:                         # refused: page 33 says why
            self.out(f"  {label} #{s.devnum}: {outcome_text(r.outcome)}")
            return False
        records = [p for p in r.answers if not _record_end(p)]
        end = [p for p in r.answers if _record_end(p)]
        if not end:
            self.out(f"  {label} #{s.devnum}: {len(records)} record page(s), "
                     "no end of transfer")
            good = False
        else:
            e = record_end_fields(end[-1])
            code = {A.RACP_SUCCESS: "success",
                    A.RACP_NO_RECORDS: "no records"}.get(e["response_code"],
                                                         e["response_code"])
            self.out(f"  {label} #{s.devnum}: {len(records)} page(s); end of "
                     f"transfer: {code}, count {e['count']}")
            good = e["response_code"] in (A.RACP_SUCCESS, A.RACP_NO_RECORDS)
        for p in records:
            self.out("    " + describe_page(s.kind, p))
        return good


def monitor(session, seconds, out=None):
    """Print every page that changes (and every tagged answer) for
    `seconds`."""
    out = out or session.out
    last = {}

    def show(data):
        page = data[:8]
        k = page_key(page)
        if len(data) == 16:
            out(f"  [tagged] {describe_page(session.kind, page)}")
        elif last.get(k) != page:
            last[k] = page
            out(f"  {describe_page(session.kind, page)}")

    session.listeners.append(show)
    try:
        session.listen(seconds)
    finally:
        session.listeners.remove(show)


# ==========================================================================
# Self-test: every reference kind, in-process
# ==========================================================================

# One reference device per kind (tools/ec_reference.py).
SELF_TEST_DEVICES = ("dropper-powered", "suspension-fork",
                     "brake-hydraulic-abs", "aero-panel", "tire-reservoir",
                     "strength-machine", "shift-rear-primary",
                     "fan-three-speed")


def build_model(reference=None, kind=None, devnum=None, x_auth=False):
    """A model component for a dry run: a reference device by name, or a
    kind with the model's defaults."""
    import ec_reference as R
    config = {}
    if devnum:
        config["devnum"] = devnum
    if x_auth:
        config["section28"] = S28.ComponentSection28(x_auth=True)
    if reference:
        c = R.build(reference, clock=A.FakeClock(1000.0), **config)
    else:
        c = A.make_component(kind, clock=A.FakeClock(1000.0), **config)
    c.confirm_stationary()
    return c


def self_test(out=print) -> bool:
    """Pair, query, command, history and a group with a silent member on a
    reference device of every kind; True if all pass."""
    all_ok = True
    for name in SELF_TEST_DEVICES:
        lines = []
        c = build_model(name, x_auth=True)
        link = ModelLink(c)
        s = ComponentSession(link, c.kind, out=lines.append)
        store = KeyStore(None)
        steps = [parse_step(c.kind, t) for t in
                 ("pair", "query:page=48", "get_parameter:6", "history",
                  "history:number", "status:1")]
        ok = Runner([s], store, out=lines.append,
                    pair_scalar=bytes(range(1, 33))).run(steps)
        ok &= s.key is not None and s.key.k_bcast is not None
        # A group of two of the same kind, the second switched off: the
        # silent member is *unknown* (sent, no answer), the group *partially
        # completed*.
        c2 = build_model(name, devnum=c.devnum + 1)
        link2 = ModelLink(c2)
        s2 = ComponentSession(link2, c2.kind, out=lines.append)
        s2.pair(scalar=bytes(range(2, 34)))
        link2.alive = False
        g, members = Group([s, s2]).command(command_fields(c.kind,
                                                           "get_parameter",
                                                           "6"),
                                            timeout_s=2.0)
        ok &= members[1][1] is None
        ok &= members[0][1][0] == A.COMPLETED
        ok &= g == (A.PARTIAL, A.R_NONE)          # 2.11
        out(f"self-test {name}: {'PASS' if ok else 'FAIL'}")
        if not ok:
            for line in lines:
                out("  " + line)
        all_ok &= ok
    return all_ok


# ==========================================================================
# Main
# ==========================================================================

def open_stick(serial, port):
    sys.path.insert(0, str(HERE))
    from ant_light_control import open_stick as _open
    return _open(serial, port)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("steps", nargs="*", help="steps, see the module doc")
    ap.add_argument("--kind", help="dropper, suspension, brake, aero, tire, "
                    "strength, gear_changer (shifting), fan")
    ap.add_argument("--device", default="0",
                    help="device number(s); several, comma separated, form "
                         "a group (one channel each). 0: the first heard")
    ap.add_argument("--keys", default=None,
                    help=f"key store (default {DEFAULT_KEYS}; a dry run "
                         "keeps keys in memory unless this is given)")
    ap.add_argument("--timeout", type=float, default=COMMAND_TIMEOUT_S,
                    help="seconds a command may take")
    ap.add_argument("--period", type=int, default=None,
                    help="channel period in 1/32768 s (default the kind's "
                         "fast period, actuator 13.1)")
    ap.add_argument("--serial", help="USB serial of the stick")
    ap.add_argument("--port", help="UART port of the stick")
    ap.add_argument("--dry-run", action="store_true",
                    help="no radio: reference components in-process")
    ap.add_argument("--reference", help="dry run: a tools/ec_reference.py "
                    "device (sets --kind)")
    ap.add_argument("--x-auth", action="store_true",
                    help="dry run: the component secures page 1 (28.2)")
    ap.add_argument("--self-test", action="store_true",
                    help="run every kind in-process and exit")
    args = ap.parse_args(argv)

    if args.self_test:
        return 0 if self_test() else 1
    if args.reference:
        import ec_reference as R
        if args.reference not in R.REFERENCE:
            ap.error(f"--reference: one of {', '.join(sorted(R.REFERENCE))}")
        args.kind = R.REFERENCE[args.reference].kind
        if not args.dry_run:
            ap.error("--reference is for --dry-run")
    if not args.kind or args.kind not in A.KIND_BY_NAME or \
            A.KIND_BY_NAME[args.kind] == A.KIND_COMMON:
        ap.error("--kind: dropper, suspension, brake, aero, tire, strength, "
                 "gear_changer, fan")
    kind = A.KIND_BY_NAME[args.kind]
    try:
        devices = [_int(d) for d in args.device.split(",")]
        if any(not 0 <= d <= 0xFFFF for d in devices) or \
                len(set(devices)) != len(devices) or len(devices) > 8:
            raise ValueError("--device: 1-8 distinct device numbers 0-65535")
        if len(devices) > 1 and 0 in devices:
            raise ValueError("--device: a group names every member")
        steps = [parse_step(kind, t) for t in args.steps]
    except ValueError as e:
        ap.error(str(e))
    if not steps:
        steps = [parse_step(kind, "status")]

    keys_path = args.keys or (None if args.dry_run else DEFAULT_KEYS)
    try:
        store = KeyStore(keys_path)
    except (OSError, ValueError) as e:
        ap.error(f"key store {keys_path}: {e}")
    if devices == [0] and steps[0].name != "pair" and \
            store.count(kind) > 1:
        # Device 0 takes the first component of the kind heard: with keys
        # for several, a command could go to the one not meant.
        ap.error(f"--device: keys are held for {store.count(kind)} "
                 f"{A.KIND_NAMES[kind]} components; name the device")
    links = []
    dev = None
    try:
        if args.dry_run:
            for i, d in enumerate(devices):
                c = build_model(args.reference, kind,
                                devnum=d or (0x1234 + i), x_auth=args.x_auth)
                links.append(ModelLink(c))
            print(f"dry run: {len(links)} in-process "
                  f"{A.KIND_NAMES[kind]} component(s)"
                  + (f" ({args.reference})" if args.reference else ""))
        else:
            dev, reader = open_stick(args.serial, args.port)
            for ch, d in enumerate(devices):
                try:
                    links.append(StickLink(dev, reader, ch, kind, d,
                                           args.period))
                except ComponentNotFound as e:
                    if len(devices) == 1:
                        print(e)
                        return 1
                    links.append(MissingLink(kind, d))
                    print(f"channel {ch}: {A.KIND_NAMES[kind]} #{d} missing "
                          f"({e})")
                    continue
                print(f"channel {ch}: {A.KIND_NAMES[kind]} "
                      f"#{links[-1].devnum}")
        try:
            sessions = [ComponentSession(link, kind,
                                         key=store.get(kind, link.devnum),
                                         store=store)
                        for link in links]
        except ValueError as e:
            print(f"key store {keys_path}: {e}")
            return 2
        ok = Runner(sessions, store, timeout_s=args.timeout).run(steps)
        return 0 if ok else 1
    finally:
        for link in links:
            with contextlib.suppress(Exception):    # closing anyway
                link.close()
        if dev is not None:
            from ant_probe import close_device
            close_device(dev)


if __name__ == "__main__":
    sys.exit(main())
