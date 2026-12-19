# SPDX-License-Identifier: Apache-2.0
"""A minimal controller and `ri` lever, written from the specification.

What a controller does here: build a command body (A 15.1 and the kinds'
tables), carry it on BLE (a Control Point write, A 23.3) or on RadiANT (a
page 32 burst with its tag, A 14.1-14.2), carry an *Input* as page 35 (A
14.4), read the answers (Control Point indication, Status, page 33), and
combine a group's member outcomes (A 12.10). It does not model a component.
"""

from __future__ import annotations

import math
import struct

import codec
import crypto

# Parameters after the opcode: (name, size, signed, kind) where kind is
#   "req"  a required parameter
#   "opt"  an optional trailing parameter: absent on BLE, 0xFF on RadiANT
#   "seq"  the request sequence the controller supplies (A 6, decision 42)
R = "req"
O = "opt"
S = "seq"

COMMON_OPS = {
    0x00: [("description_revision", 1, False, R), ("battery", 1, False, R), ("battery_status", 1, False, R)],
    0x01: [],
    0x02: [("record", 1, False, R)] + [(f"b{i}", 1, False, R) for i in range(1, 7)],
    0x04: [("procedure", 2, False, R)],
    0x05: [("reason", 1, False, O)],
    0x06: [("reason", 1, False, O)],
    0x07: [("mode", 1, False, R), ("reason", 1, False, O)],
    0x08: [("request_sequence", 1, False, S), ("control_id", 1, False, R), ("function", 1, False, R),
           ("action", 1, False, R), ("press_id", 1, False, R), ("press_age_10ms", 1, False, R)],
    0x09: [("preset", 1, False, R), ("reason", 1, False, O)],
    0x0A: [("reason", 1, False, O)],
    0x0B: [("reason", 1, False, O)],
    0x0C: [],
    0x0D: [],
    0x0E: [("routine", 1, False, R)],
    0x0F: [("group", 1, False, R)],
    0x20: [("parameter", 1, False, R), ("subpage", 1, False, O), ("entry", 1, False, O)],
    0x21: [("parameter", 1, False, R), ("index", 1, False, O)],
    0x24: [("slot", 1, False, R)],
    0x25: [("slot", 1, False, R), ("role", 1, False, R)],
    0x26: [("window", 1, False, R)],
    0x27: [("step", 1, False, R), ("action", 1, False, O), ("value", 1, False, O)],
    0x28: [("target", 1, False, R), ("reason", 1, False, O)],
    0x29: [("semantic", 1, False, R), ("reason", 1, False, O)],
    0x2A: [("request_sequence", 1, False, S), ("steps", 1, True, R), ("reason", 1, False, O)],
    0x2B: [("request_sequence", 1, False, S), ("reason", 1, False, O)],
    0x2C: [("reason", 1, False, O)],
}
KIND_OPS = {
    1: {0x10: [("release_kind", 1, False, R), ("argument", 2, False, R), ("reason", 1, False, O)]},
    3: {0x10: [("abs_mode", 1, False, R), ("reason", 1, False, O)]},
    5: {0x10: [("target", 2, False, R), ("reason", 1, False, O)]},
    6: {0x10: [("target_reps", 1, False, R)], 0x11: [],
        0x12: [("category", 2, False, R), ("subtype", 2, False, R)],
        0x13: [("total", 2, False, R), ("left", 2, False, R), ("first_attempt_id", 2, False, R)],
        0x14: [("set_flags", 1, False, R)], 0x15: []},
    7: {0x10: [("request_sequence", 1, False, S), ("n", 1, True, R)],
        0x11: [("gear", 1, False, R)],
        0x12: [("request_sequence", 1, False, S)],
        0x13: [],
        0x14: [("request_sequence", 1, False, S), ("n", 1, True, R)]},
    8: {0x10: [("on", 1, False, R), ("reason", 1, False, O)]},
}


def op_params(kind, opcode):
    if 0x10 <= opcode <= 0x1F or 0x30 <= opcode <= 0x3F:
        return KIND_OPS.get(kind, {}).get(opcode)
    return COMMON_OPS.get(opcode)


# Kind parameter widths where the kind's text gives them (ST 4.7 table).
PARAM_WIDTH = {6: {16: 2, 17: 1, 18: 1, 19: 2, 20: 2}}


def build_body(kind, fields, *, radiant, seq=None):
    """Return the command body: opcode and parameters (A 15.1).
    On BLE optional trailing parameters are absent; on RadiANT they are
    0xFF (A 15.1). Set Parameter's value length comes from the descriptor
    (here the field `value_length`), and only a list parameter has an index
    (A 15.1, decision 47)."""
    op = fields["opcode"]
    out = bytearray([op])
    if op == 0x22:
        out.append(fields["parameter"])
        if "index" in fields:
            out.append(fields["index"])
        n = fields.get("value_length", PARAM_WIDTH.get(kind, {}).get(fields["parameter"], 1))
        out += fields["value"].to_bytes(n, "little", signed=fields["value"] < 0)
        return bytes(out)
    params = op_params(kind, op)
    if params is None:
        raise KeyError(f"opcode 0x{op:02X} not in the kind {kind} tables")
    trailing = []
    for name, size, signed, how in params:
        if how == S:
            v = fields.get(name, seq if seq is not None else 0)
        elif name in fields:
            v = fields[name]
        elif how == O:
            trailing.append(size)
            continue
        else:
            raise KeyError(f"opcode 0x{op:02X}: missing parameter {name}")
        if trailing:  # an optional parameter given after one left out
            for sz in trailing:
                out += b"\xff" * sz
            trailing = []
        if signed and v < 0:
            v += 1 << (8 * size)
        out += v.to_bytes(size, "little")
    return bytes(out)


def parse_body(kind, body):
    """The component side of a body, for the round trip check."""
    op = body[0]
    out = {"opcode": op}
    params = op_params(kind, op) or []
    pos = 1
    for name, size, signed, how in params:
        if pos + size > len(body):
            break
        v = int.from_bytes(body[pos:pos + size], "little", signed=signed)
        if how == O and v == (1 << (8 * size)) - 1:
            pos += size
            continue
        out[name] = v
        pos += size
    return out


# --- RadiANT carriage -------------------------------------------------------

def max_age_code(ms):
    """A 14.1: 0 the default; n means 10 ms x 2^(n-1). The smallest code
    whose age is at least `ms` (a controller's choice)."""
    if ms is None:
        return 0
    for n in range(1, 16):
        if 10 * 2 ** (n - 1) >= ms:
            return n
    return 15


def age_so_far(ms):
    """A 14.1 byte 7: 10 ms, rounded up, saturating at 0xFC."""
    return min(0xFC, math.ceil(ms / 10)) if ms else 0


def page32(body, *, k_slot, session_id, devnum, device_type, slot, counter, age=0, max_age=0):
    if len(body) > 8:
        raise ValueError("body longer than 8 bytes (A 15.1)")
    p = bytearray(24)
    p[0] = 32
    p[1] = (slot & 0x0F) | (max_age & 0x0F) << 4
    p[2] = session_id & 0xFF
    p[3:7] = struct.pack("<I", counter)
    p[7] = age
    p[8:16] = body + b"\xff" * (8 - len(body))
    ks = crypto.k_sess(k_slot, session_id, devnum)
    blk = crypto.b0(0, device_type, devnum, session_id, slot, counter, age)
    p[16:24] = crypto.command_tag(ks, blk, bytes(p[:16]))
    return bytes(p)


def verify_page32(frame, *, k_slot, session_id, devnum, device_type):
    """The component's checks 1, 3 and 5 of A 14.1, for the round trip."""
    if len(frame) != 24 or frame[0] != 32:
        return None
    if frame[2] != session_id & 0xFF:
        return "stale"
    slot = frame[1] & 0x0F
    counter = struct.unpack("<I", frame[3:7])[0]
    ks = crypto.k_sess(k_slot, session_id, devnum)
    blk = crypto.b0(0, device_type, devnum, session_id, slot, counter, frame[7])
    if crypto.command_tag(ks, blk, frame[:16]) != frame[16:24]:
        return "badtag"
    body = frame[8:16]
    return {"slot": slot, "counter": counter, "age": frame[7], "max_age": frame[1] >> 4, "body": body}


def ri_age_code(ms):
    """A 14.4: 100 ms steps, rounded up, 15 = 1.5 s or more."""
    return min(15, math.ceil(ms / 100)) if ms else 0


def page35(*, control_id, action, press_id, counter, age_code, k_slot, session_id, devnum, device_type, slot):
    if not 0 <= control_id <= 15 or action not in (0, 1, 2):
        raise ValueError("control id 0-15, action 0-2 (A 14.4)")
    p = bytearray(8)
    p[0] = 35
    p[1] = control_id | action << 4 | (press_id & 3) << 6
    p[2:4] = struct.pack("<H", (counter & 0xFFF) | (age_code & 0xF) << 12)
    ks = crypto.k_sess(k_slot, session_id, devnum)
    blk = crypto.b0(0, device_type, devnum, session_id, slot, counter, age_code)
    p[4:8] = crypto.ri_tag(ks, blk, bytes(p[:4]))
    return bytes(p)


def tagged_page33_verify(frame16, *, k_slot, session_id, devnum, device_type, slot, counter):
    ks = crypto.k_sess(k_slot, session_id, devnum)
    blk = crypto.b0(1, device_type, devnum, session_id, slot, counter, 0)
    return crypto.response_tag(ks, blk, frame16[:8]) == frame16[8:16]


# --- what a BLE controller sees (A 7, 15.3) -----------------------------------

def cp_result(state, reason, opcode_known=True):
    """The Control Point result code a component answers for a first state
    and reason (A 7 table and 15.3). Returns (code, defined-by-spec)."""
    if state in (0, 1, 2, 3):  # accepted, pending, executing, completed at once
        return 0x01, True
    if state == 8:
        if reason == 11 and not opcode_known:
            return 0x02, True
        if reason in (3, 11, 12, 29):
            return 0x03, True
        if reason in (1, 13, 28):
            return 0x04, True
        if reason in (2, 30):
            return 0x05, True
        return None, False
    if state in (6, 7):
        return 0x04, True
    return None, False


# --- groups (A 12.10, FC 2.11) -------------------------------------------------
ADVANCE = {0: 0, 1: 1, 2: 2}  # accepted < pending < executing


def group_state(member_states):
    """member_states: list of (state, reason). Returns the group's (state, reason)."""
    live = [s for s, _ in member_states if s not in (3, 4, 5, 6, 7, 8, 9, 10)]
    if live:
        return (min(live, key=lambda s: ADVANCE.get(s, 99)), 0)
    states = [s for s, _ in member_states]
    if all(s == 3 for s in states):
        return (3, None)
    if any(s == 3 for s in states):
        return (10, None)
    if len(set(states)) == 1:
        return (states[0], None)
    return (9, None)


# --- the lever --------------------------------------------------------------

class Lever:
    """An `ri` lever (A 14.4, 16.2; SH 3.4): a press id per control, raised at
    every press; *held* and *released* carry the press id of their press."""

    def __init__(self, controls):
        self.controls = controls  # control id -> function id
        self.press = {}
        self.counter = 0

    def message(self, control, action, press_id=None):
        if press_id is None:
            if action == 1:
                self.press[control] = (self.press.get(control, 0) + 1) & 0xFF
            press_id = self.press.get(control, 0)
        self.counter += 1
        return {"control_id": control, "function": self.controls.get(control, 0),
                "action": action, "press_id": press_id, "counter": self.counter}
