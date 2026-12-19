#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Unit tests of the Equipment Component Service reference vectors.

The first test runs tools/check_ecomp_vectors.py (schema of every file,
bytes of the Phase 1a files), so unittest discover covers it too. The rest
are the Phase 1b byte check (strength 0x66, gear changer 0x67): every vector in tests/vectors/ecomp/strength.json and shifting.json is
re-encoded here from its fields, by the byte layouts of
docs/radiant-strength.md (sections 4.2-4.7, 6.2) and docs/radiant-shifting.md
(sections 5.2-5.4, 10), and must equal its hex. On the way the check asserts:

- a page is exactly 8 bytes, byte 0 is its page number, and page 1 leaves
  byte 7 free (0xFF, the X_AUTH tag byte);
- every field value is in its range or is one of its sentinels;
- reserved bits are 0 and reserved bytes 0xFF;
- a BLE record notification fits ATT_MTU - 3, carries whole groups in
  flag-bit order, and has the Head/Close group in notification 0 only;
- the type's page map in docs/device-profiles.md (3.28, 3.29) covers
  0x00-0xFF exactly once,
  and every page a vector uses is named in it.

The layouts here are an independent transcription of the documents, so a
vector that disagrees with them fails. Run with the NCS toolchain Python:

    C:\\ncs\\toolchains\\5f5ef0cea0\\opt\\bin\\python.exe tools/test_ecomp_vectors.py
"""

import json
import re
import sys
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
VECTORS = REPO / "tests" / "vectors" / "ecomp"

U8 = (0xFF, 0xFE, 0xFD)          # unknown, not available, not supported
U16 = (0xFFFF, 0xFFFE, 0xFFFD)
U24 = (0xFFFFFF, 0xFFFFFE, 0xFFFFFD)


class F:
    """A field: `width` bits at bit `bit` of byte `byte`, little-endian."""

    def __init__(self, name, byte, bit, width, lo=None, hi=None, extra=(),
                 signed=False):
        self.name, self.byte, self.bit, self.width = name, byte, bit, width
        self.signed = signed
        if lo is None:
            lo = -(1 << (width - 1)) if signed else 0
        if hi is None:
            hi = (1 << (width - 1)) - 1 if signed else (1 << width) - 1
        self.lo, self.hi, self.extra = lo, hi, tuple(extra)

    def ok(self, value):
        return self.lo <= value <= self.hi or value in self.extra


class C:
    """A constant: reserved bits (0) or a reserved byte (0xFF)."""

    def __init__(self, byte, bit, width, value):
        self.byte, self.bit, self.width, self.value = byte, bit, width, value


def u8(name, byte, lo=0, hi=255, extra=()):
    return F(name, byte, 0, 8, lo, hi, extra)


def u16(name, byte, lo=0, hi=0xFFFF, extra=()):
    return F(name, byte, 0, 16, lo, hi, extra)


def u24(name, byte, lo=0, hi=0xFFFFFF, extra=()):
    return F(name, byte, 0, 24, lo, hi, extra)


def s8(name, byte, lo=-128, hi=127, extra=()):
    return F(name, byte, 0, 8, lo, hi, extra, signed=True)


def bit(name, byte, b):
    return F(name, byte, b, 1)


def mag16(name, byte, extra=(0xFFFE, 0xFFFD)):
    """A saturating uint16 magnitude: 0-0xFFFC or a listed sentinel."""
    return u16(name, byte, 0, 0xFFFC, extra)


def pct(name, byte):
    return u8(name, byte, 0, 100, (0xFE, 0xFD))


def ff(byte):
    return C(byte, 0, 8, 0xFF)


def zero(byte, b, width):
    return C(byte, b, width, 0)


def page_no(n):
    return C(0, 0, 8, n)


# --- measurement record (future-components 2.5), shared by both kinds ------

QUANTITIES = {
    # id: (signed, lo, hi, sentinels)
    18: (True, -32765, 32767, (-32768, -32767, -32766)),   # sint16 1 mm
    19: (True, -32765, 32767, (-32768, -32767, -32766)),   # sint16 1 mm/s
    20: (False, 0, 0xFFFC, U16),
    21: (False, 0, 0xFFFC, U16),
    22: (False, 0, 0xFFFC, U16),
    23: (False, 0, 0xFFFC, U16),
    24: (False, 0, 0xFFFC, U16),
    25: (True, -32765, 32767, (-32768, -32767, -32766)),
    26: (False, 0, 0xFFFF, ()),          # low byte gear, high byte count
    27: (False, 0, 0xFFFC, U16),
}


def record_layout(page, ids):
    """The record page without its value field, which depends on the id."""
    return [page_no(page),
            u8("quantity", 1),
            F("validity", 4, 0, 2), F("source", 4, 2, 2, 0, 3),
            F("calibration", 4, 4, 2), bit("used_now", 4, 6),
            bit("triggered_last", 4, 7),
            mag16("age", 5, ()),
            F("seq", 7, 0, 4), zero(7, 4, 4)], ids


# --- strength (0x66) pages ---------------------------------------------------

DETAIL = (0xFFFE, 0xFFFD)
LOAD = (0xFFFF, 0xFFFE, 0xFFFD)

STRENGTH_PAGES = {
    1: [page_no(1), F("seq", 1, 0, 4), F("phase", 1, 4, 4, 0, 6, (14, 15)),
        u8("last_attempt_lo", 2), u8("set_lo", 3), u8("reps", 4, 0, 252),
        bit("set_in_progress", 5, 0), bit("load_engaged", 5, 1),
        bit("fault", 5, 2), bit("calibrating", 5, 3),
        bit("last_not_counted", 5, 4), bit("attempt_finalized", 5, 5),
        bit("set_started", 5, 6), zero(5, 7, 1),
        pct("velocity_loss", 6), ff(7)],
    2: [page_no(2), u16("attempt_id", 1), u16("set_id", 3),
        bit("partial", 5, 0), bit("assisted", 5, 1), bit("failed", 5, 2),
        bit("not_counted", 5, 3), F("side", 5, 4, 2), bit("stored", 5, 6),
        bit("hold", 5, 7), mag16("mcv", 6)],
    3: [page_no(3), u8("attempt_lo", 1), mag16("peak_velocity", 2),
        mag16("rom", 4), mag16("mpv", 6)],
    4: [page_no(4), u8("attempt_lo", 1), mag16("concentric_ms", 2),
        mag16("eccentric_ms", 4), mag16("isometric_10ms", 6)],
    5: [page_no(5), u8("attempt_lo", 1), mag16("mean_power", 2),
        mag16("peak_power", 4), mag16("peak_force", 6)],
    6: [page_no(6), u8("attempt_lo", 1), mag16("load_concentric", 2, LOAD),
        mag16("load_left", 4, LOAD), mag16("load_eccentric", 6, LOAD)],
    7: [page_no(7), u8("attempt_lo", 1), mag16("time_to_peak_ms", 2),
        mag16("mean_eccentric_velocity", 4), pct("balance", 6), ff(7)],
    9: [page_no(9), u16("set_id", 1), u16("first_attempt_id", 3),
        u8("attempts", 5, 0, 252), u8("reps", 6, 0, 252),
        u8("end_reason", 7, 0, 9, tuple(range(0xF0, 0xFD)) + (0xFF,))],
    10: [page_no(10), u8("set_lo", 1),
         u24("start_age_100ms", 2, 0, 0xFFFFFC, (0xFFFFFF,)),
         u24("duration_ms", 5, 0, 0xFFFFFC)],
    11: [page_no(11), u8("set_lo", 1),
         u16("rest_s", 2, 0, 0xFFFC, (0xFFFF,)),
         F("set_flags", 4, 0, 7), zero(4, 7, 1),
         pct("velocity_loss", 5), u8("set_index", 6, 0, 0xFC), ff(7)],
    12: [page_no(12), u8("set_lo", 1),
         u16("category", 2, 0, 0xFFFC, (0xFFFF,)),
         u16("subtype", 4, 0, 0xFFFC, (0xFFFF,)),
         mag16("load", 6, (0xFFFF, 0xFFFD))],
    13: [page_no(13), u8("set_lo", 1), mag16("fastest_mcv", 2, (0xFFFE,)),
         mag16("mean_mcv", 4, (0xFFFE,)), u8("fastest_attempt_lo", 6), ff(7)],
    15: [page_no(15), u8("attempt_lo", 1), mag16("mean_eccentric_power", 2),
         mag16("peak_eccentric_power", 4), mag16("mean_force", 6)],
}
STRENGTH_RECORD_PAGE = 8
STRENGTH_QUANTITIES = range(18, 26)


def enum(name, byte, hi):
    return u8(name, byte, 0, hi, tuple(range(0xF0, 0xFD)) + (0xFF,))


STRENGTH_DECLARATIONS = {
    16: [enum("method", 2, 9), enum("mount", 3, 6), enum("axis", 4, 4),
         enum("power_basis", 5, 4), ff(6), ff(7)],
    17: [u16("sample_rate_hz", 2, 1, 0xFFFC, (0xFFFF,)),
         u16("velocity_accuracy", 4, 0, 0xFFFC, (0xFFFF,)), ff(6), ff(7)],
    18: [u16("max_load", 2, 0, 0xFFFC, (0xFFFD,)),
         u16("max_force", 4, 0, 0xFFFC, (0xFFFD,)), ff(6), ff(7)],
    19: [enum("display_unit", 2, 2)] + [ff(b) for b in range(3, 8)],
    20: [u8("reference", 2, 0, 1)] + [ff(b) for b in range(3, 8)],
    21: [u16("start_threshold", 2, 0, 0xFFFC), u16("pause_ms", 4, 0, 0xFFFC),
         u8("partial_rom_pct", 6, 0, 100, (0xFD,)), ff(7)],
    22: [enum("basis", 2, 4), enum("where", 3, 3), enum("source", 4, 8),
         ff(5), ff(6), ff(7)],
    23: [u8("max_rate", 2, 120, 252), ff(3), u16("stored_sets", 4),
         u16("stored_attempts", 6)],
}

# Control Point bodies (opcode first). Same on both radios.
STRENGTH_COMMANDS = {
    0x10: ("Start Set", [u8("target_reps", 1, 0, 252)], 2),
    0x11: ("End Set", [], 1),
    0x12: ("Set Exercise", [u16("category", 1, 0, 0xFFFC, (0xFFFF,)),
                            u16("subtype", 3, 0, 0xFFFC, (0xFFFF,))], 5),
    0x13: ("Record External Load",
           [u16("total", 1, 0, 0xFFFC, (0xFFFF,)),
            u16("left", 3, 0, 0xFFFC, (0xFFFF, 0xFFFD)),
            u16("first_attempt_id", 5)], 7),
    0x14: ("Set Set Type", [F("set_flags", 1, 0, 5), zero(1, 5, 3)], 2),
    0x15: ("Tare or Zero Position", [], 1),
    0x20: ("Get Parameter Descriptor", [u8("parameter", 1, 16, 20)], 2),
    0x21: ("Get Parameter", [u8("parameter", 1, 16, 20)], 2),
}
STRENGTH_PARAMETERS = {   # id: value field (offset 2 in a Set Parameter body)
    16: (2, u16("value", 2, 0, 3600)),
    17: (1, u8("value", 2, 0, 100)),
    18: (1, u8("value", 2, 0, 100)),
    19: (2, u16("value", 2, 0, 0xFFFC)),
    20: (2, u16("value", 2, 0, 0xFFFC)),
}
STRENGTH_RESPONSES = {   # request opcode: response parameter layout after byte 2
    0x10: [u16("set_id", 3)],
    0x13: [u16("first_attempt_id", 3)],
}

STRENGTH_DATA = [
    bit("more_data", 0, 0), zero(0, 1, 15), F("phase", 2, 0, 4, 0, 6, (14, 15)),
    zero(2, 4, 4), u16("last_attempt_id", 3), u16("set_id", 5),
    u8("reps", 7, 0, 252), F("state", 8, 0, 7), zero(8, 7, 1),
    pct("velocity_loss", 9)]

# BLE record groups: (flag bit, name, length, fields at offsets within group)
ATTEMPT_GROUPS = [
    (6, "head", 3, [F("flags", 0, 0, 8), mag16("mcv", 1)]),
    (7, "motion", 6, [mag16("peak_velocity", 0), mag16("rom", 2),
                      mag16("mpv", 4)]),
    (8, "timing", 6, [mag16("concentric_ms", 0), mag16("eccentric_ms", 2),
                      mag16("isometric_10ms", 4)]),
    (9, "power", 6, [mag16("mean_power", 0), mag16("peak_power", 2),
                     mag16("peak_force", 4)]),
    (10, "eccentric", 6, [mag16("mean_eccentric_power", 0),
                          mag16("peak_eccentric_power", 2),
                          mag16("mean_force", 4)]),
    (11, "load", 6, [mag16("load_concentric", 0, LOAD),
                     mag16("load_left", 2, LOAD),
                     mag16("load_eccentric", 4, LOAD)]),
    (12, "extra", 5, [mag16("time_to_peak_ms", 0),
                      mag16("mean_eccentric_velocity", 2), pct("balance", 4)]),
    (13, "session", 4, [F("session_id", 0, 0, 32)]),
]
SET_GROUPS = [
    (6, "close", 5, [u16("first_attempt_id", 0), u8("attempts", 2, 0, 252),
                     u8("reps", 3, 0, 252),
                     u8("end_reason", 4, 0, 9,
                        tuple(range(0xF0, 0xFD)) + (0xFF,))]),
    (7, "time", 6, [u24("start_age_100ms", 0, 0, 0xFFFFFC, (0xFFFFFF,)),
                    u24("duration_ms", 3, 0, 0xFFFFFC)]),
    (8, "result", 5, [u16("rest_s", 0, 0, 0xFFFC, (0xFFFF,)),
                      F("set_flags", 2, 0, 7), zero(2, 7, 1),
                      pct("velocity_loss", 3), u8("set_index", 4, 0, 0xFC)]),
    (9, "exercise", 6, [u16("category", 0, 0, 0xFFFC, (0xFFFF,)),
                        u16("subtype", 2, 0, 0xFFFC, (0xFFFF,)),
                        mag16("load", 4, (0xFFFF, 0xFFFD))]),
    (10, "velocity", 6, [mag16("fastest_mcv", 0, (0xFFFE,)),
                         mag16("mean_mcv", 2, (0xFFFE,)),
                         u16("fastest_attempt_id", 4)]),
    (13, "session", 4, [F("session_id", 0, 0, 32)]),
]

RACP = [u8("opcode", 0, 1, 4), u8("operator", 1, 0, 6),
        u8("filter_type", 2, 0x10, 0x11), u16("operand", 3)]   # the kind's streams
# The device's RACP indications: 6 response code, 5 number of stored records.
RACP_RESPONSE = [u8("opcode", 0, 6, 6), C(1, 0, 8, 0),
                 u8("request_opcode", 2, 1, 4), u8("response_code", 3, 1, 8)]
RACP_COUNT = [u8("opcode", 0, 5, 5), C(1, 0, 8, 0), u16("count", 2)]

# --- gear changer (0x67) pages ----------------------------------------------

SHIFTING_PAGES = {
    1: [page_no(1), F("seq", 1, 0, 4), F("mode", 1, 4, 4, 0, 5, (14, 15)),
        u8("gear", 2, 0, 251, (0xFF, 0xFE)), u8("requested_gear", 3),
        u8("gear_count", 4, 1, 252, (0xFF,)), F("basis", 5, 0, 2),
        bit("moving", 5, 2), bit("fault", 5, 3), bit("rider_override", 5, 4),
        bit("request_present", 5, 5), bit("hold_active", 5, 6),
        zero(5, 7, 1), F("shift_count", 6, 0, 4),
        F("last_procedure", 6, 4, 4, 0, 10, (15,)), ff(7)],
    2: [page_no(2), F("seq", 1, 0, 4), bit("automatic_seen", 1, 4),
        zero(1, 5, 3), s8("trim", 2, -127, 127, (-126,)),
        u8("refused_easier", 3), u8("refused_harder", 4), u8("failed", 5),
        u8("decision_reason", 6, 0, 6, tuple(range(0xF0, 0xFD)) + (0xFF,)),
        F("source", 7, 0, 4, 0, 6, (14, 15)), zero(7, 4, 4)],
}
SHIFTING_RECORD_PAGE = 3
SHIFTING_QUANTITIES = (26, 27)

SHIFTING_DECLARATIONS = {
    16: [enum("type", 2, 6), F("capabilities", 3, 0, 6), zero(3, 6, 2),
         u8("max_gears", 4, 1, 252), u8("max_per_command", 5, 1, 252),
         u16("shift_time_ms", 6, 0, 0xFFFC, (0xFFFF,))],
    17: [F("wake_sources", 2, 0, 5), zero(2, 5, 3),
         u8("awake_10s", 3, 1, 252), u8("keepalive_10ms", 4, 1, 100),
         u8("max_waiting", 5, 1, 252), u8("standby_5ms", 6, 0, 100), ff(7)],
    18: [u8("gear", 2, 0, 251), u8("entries", 3, 1, 252), u8("value_kind", 4, 0, 1),
         u16("value", 5, 0, 0xFFFC, (0xFFFF,)), ff(7)],
    19: [u8("steps", 2, 1, 127), u16("step_size", 3, 0, 0xFFFC, (0xFFFD,)),
         ff(5), ff(6), ff(7)],
}

INPUT_OPCODE_ASSUMED = 0x08   # the common model's; reconciled at the merge
SHIFTING_COMMANDS = {
    INPUT_OPCODE_ASSUMED: ("INPUT", [u8("request_sequence", 1),
                                     u8("control_id", 2, 0, 15), u8("function", 3),
                                     u8("action", 4, 0, 2), u8("press_id", 5),
                                     u8("press_age_10ms", 6, 0, 0xFC)], 7),
    0x10: ("SHIFT", [u8("request_sequence", 1),
                     s8("n", 2, -127, 127)], 3),
    0x11: ("SET_GEAR", [u8("gear", 1, 0, 251)], 2),
    0x12: ("TOGGLE", [u8("request_sequence", 1)], 2),
    0x13: ("RECOVER", [], 1),
    0x14: ("TRIM", [u8("request_sequence", 1), s8("n", 2, -127, 127)], 3),
}
SHIFTING_PARAMETERS = {
    16: (1, u8("value", 2, 1, 252)),
    18: (1, s8("value", 2, -127, 127)),
    19: (1, u8("value", 2, 20, 200)),
    20: (1, u8("value", 2, 1, 100)),
    21: (1, u8("value", 2, 1, 252)),
    22: (1, u8("value", 2, 2, 20)),
    23: (1, u8("value", 2, 0, 1)),
    24: (1, u8("value", 2, 20, 200)),
    25: (1, u8("value", 2, 10, 100)),
    26: (1, u8("value", 2, 1, 50)),
}

GEAR_CHANGER_DATA = [
    bit("more_data", 0, 0), bit("counters_present", 0, 1),
    bit("records_present", 0, 2), zero(0, 3, 13),
    F("mode", 2, 0, 4, 0, 5, (14, 15)), zero(2, 4, 4),
    u8("gear", 3, 0, 251, (0xFF, 0xFE)), u8("requested_gear", 4),
    u8("gear_count", 5, 1, 252, (0xFF,)), F("state", 6, 0, 7), zero(6, 7, 1),
    F("shift_count", 7, 0, 4), F("last_procedure", 7, 4, 4, 0, 10, (15,))]
GEAR_CHANGER_COUNTERS = [
    bit("automatic_seen", 0, 0), zero(0, 1, 7), s8("trim", 1, -127, 127, (-126,)),
    u8("refused_easier", 2), u8("refused_harder", 3), u8("failed", 4),
    u8("decision_reason", 5, 0, 6, tuple(range(0xF0, 0xFD)) + (0xFF,)),
    F("source", 6, 0, 4, 0, 6, (14, 15)), zero(6, 4, 4)]


# --- the encoder -------------------------------------------------------------

def encode(layout, length, fields, prefix=""):
    """Pack `fields` by `layout` into `length` bytes; return (bytes, errors)."""
    value = 0
    claimed = 0
    errors = []
    used = set()
    for item in layout:
        shift = item.byte * 8 + item.bit
        mask = ((1 << item.width) - 1) << shift
        if claimed & mask:
            errors.append("%sbit overlap at byte %d" % (prefix, item.byte))
        claimed |= mask
        if isinstance(item, C):
            raw = item.value
        else:
            key = prefix + item.name
            if key not in fields:
                errors.append("missing field %r" % key)
                continue
            used.add(key)
            got = fields[key]
            if not isinstance(got, int) or not item.ok(got):
                errors.append("field %r = %r out of range" % (key, got))
                continue
            raw = got & ((1 << item.width) - 1)
        value |= raw << shift
    if claimed != (1 << (length * 8)) - 1:
        errors.append("%slayout leaves bits unassigned" % prefix)
    return value.to_bytes(length, "little"), errors, used


def strip_hex(text):
    return bytes.fromhex(text.replace(" ", ""))


def encode_record(vec, layouts, extra_ids):
    """Encode a page-8/page-3 measurement record."""
    fields = vec["fields"]
    quantity = fields.get("quantity")
    errors = []
    if quantity not in extra_ids:
        errors.append("quantity %r is not this kind's" % quantity)
        return b"", errors, set()
    signed, lo, hi, sentinels = QUANTITIES[quantity]
    layout = list(layouts)
    layout.append(F("value", 2, 0, 16, lo, hi, sentinels, signed=signed))
    data, more, used = encode(layout, 8, fields)
    return data, errors + more, used


class VectorFile:
    def __init__(self, name, kind, device_type, pages, record_page,
                 quantities, declarations, commands, parameters):
        self.path = VECTORS / name
        self.kind, self.device_type = kind, device_type
        self.pages, self.record_page = pages, record_page
        self.quantities = quantities
        self.declarations, self.commands = declarations, commands
        self.parameters = parameters


STRENGTH = VectorFile("strength.json", 6, "0x66", STRENGTH_PAGES,
                      STRENGTH_RECORD_PAGE, STRENGTH_QUANTITIES,
                      STRENGTH_DECLARATIONS, STRENGTH_COMMANDS,
                      STRENGTH_PARAMETERS)
SHIFTING = VectorFile("shifting.json", 7, "0x67", SHIFTING_PAGES,
                      SHIFTING_RECORD_PAGE, SHIFTING_QUANTITIES,
                      SHIFTING_DECLARATIONS, SHIFTING_COMMANDS,
                      SHIFTING_PARAMETERS)


def encode_page(spec, vec):
    page = vec["page"]
    fields = vec["fields"]
    if page == spec.record_page:
        layout, _ = record_layout(page, spec.quantities)
        return encode_record(vec, layout, spec.quantities)
    if page == 57:
        decl = fields.get("id")
        if decl not in spec.declarations:
            return b"", ["declaration id %r is not this kind's" % decl], set()
        layout = [page_no(57), u8("id", 1)] + spec.declarations[decl]
        return encode(layout, 8, fields)
    if page not in spec.pages:
        return b"", ["page %r has no layout" % page], set()
    return encode(spec.pages[page], 8, fields)


def encode_control_point(spec, fields):
    opcode = fields.get("opcode")
    if opcode == 0x22:
        pid = fields.get("parameter")
        if pid not in spec.parameters:
            return b"", ["parameter %r is not this kind's" % pid], set()
        width, value_field = spec.parameters[pid]
        layout = [u8("opcode", 0), u8("parameter", 1), value_field]
        return encode(layout, 2 + width, fields)
    if opcode not in spec.commands:
        return b"", ["opcode %r has no layout" % opcode], set()
    _, params, length = spec.commands[opcode]
    return encode([u8("opcode", 0)] + params, length, fields)


def encode_response(spec, fields):
    request = fields.get("request_opcode")
    params = []
    if spec is STRENGTH and fields.get("result") == 0x01:
        params = STRENGTH_RESPONSES.get(request, [])
    length = 3 + sum(item.width // 8 for item in params)
    layout = [C(0, 0, 8, 0x80), u8("request_opcode", 1),
              u8("result", 2, 1, 5)] + params
    return encode(layout, length, fields)


def encode_ble_record(vec):
    """Strength Attempt/Set Data: one notification."""
    fields = vec["fields"]
    attempt = vec["gatt"] == "Strength Attempt Data"
    groups = ATTEMPT_GROUPS if attempt else SET_GROUPS
    header_len = 6 if attempt else 4
    present = fields.get("groups", [])
    by_name = {g[1]: g for g in groups}
    errors = []
    bits = 0
    order = []
    for name in present:
        if name not in by_name:
            errors.append("unknown group %r" % name)
            continue
        order.append(by_name[name][0])
        bits |= 1 << by_name[name][0]
    if order != sorted(order):
        errors.append("groups not in flag-bit order")
    first = "head" if attempt else "close"
    index = fields.get("index", 0)
    if (first in present) != (index == 0):
        errors.append("%s group must be in notification 0 only" % first)
    if "session" in present and index != 0:
        errors.append("session group must be in notification 0")
    flags = (fields.get("more_data", 0) | fields.get("stored", 0) << 1
             | (index & 0xF) << 2 | bits)
    if fields.get("more_data") not in (0, 1) or fields.get("stored") not in (0, 1):
        errors.append("more_data/stored must be 0 or 1")
    if not 0 <= index <= 15:
        errors.append("index out of range")
    header = flags.to_bytes(2, "little")
    header += fields["record_id"].to_bytes(2, "little")
    if attempt:
        header += fields["set_id"].to_bytes(2, "little")
    used = {"groups", "index", "more_data", "stored", "record_id", "set_id"}
    body = b""
    for name in present:
        if name not in by_name:
            continue
        _, _, length, layout = by_name[name]
        data, more, got = encode(layout, length, fields, name + ".")
        errors += more
        used |= got
        body += data
    out = header + body
    mtu = vec.get("mtu", 23)
    if len(out) > mtu - 3:
        errors.append("notification of %d bytes exceeds MTU %d" % (len(out), mtu))
    return out, errors, used


def encode_gear_changer_data(fields):
    data, errors, used = encode(GEAR_CHANGER_DATA, 8, fields)
    if fields.get("counters_present"):
        more, err, got = encode(GEAR_CHANGER_COUNTERS, 7, fields, "counters.")
        data += more
        errors += err
        used |= got
    if fields.get("records_present"):
        records = fields.get("records", [])
        data += bytes([len(records)])
        used.add("records")
        for rec in records:
            vec = {"page": 3, "fields": dict(rec, seq=0)}
            layout, _ = record_layout(3, SHIFTING_QUANTITIES)
            page, err, _ = encode_record(vec, layout, SHIFTING_QUANTITIES)
            errors += err
            data += page[1:7]
    return data, errors, used


def encode_vector(spec, vec):
    if "page" in vec:
        return encode_page(spec, vec)
    gatt = vec.get("gatt")
    if gatt == "Control Point":
        return encode_control_point(spec, vec["fields"])
    if gatt == "Control Point response":
        return encode_response(spec, vec["fields"])
    if gatt in ("Strength Attempt Data", "Strength Set Data"):
        return encode_ble_record(vec)
    if gatt == "Strength Data":
        return encode(STRENGTH_DATA, 10, vec["fields"])
    if gatt == "Record Access Control Point":
        opcode = vec["fields"].get("opcode")
        if opcode == 6:
            return encode(RACP_RESPONSE, 4, vec["fields"])
        if opcode == 5:
            return encode(RACP_COUNT, 4, vec["fields"])
        return encode(RACP, 5, vec["fields"])
    if gatt == "Gear Changer Data":
        return encode_gear_changer_data(vec["fields"])
    return b"", ["no encoder for %r" % gatt], set()


# --- the page map in each document's appendix ---------------------------------

PAGEMAP_ROW = re.compile(r"^\|\s*`0x([0-9A-F]{2})(?:-0x([0-9A-F]{2}))?`\s*\|\s*([^|]+)\|")


def read_pagemap(doc, marker):
    lines = (REPO / doc).read_text(encoding="utf-8").splitlines()
    start = lines.index("<!-- radiant-registry: %s -->" % marker)
    pages = {}
    for line in lines[start + 1:]:
        if not line.strip():
            if pages:
                break
            continue
        match = PAGEMAP_ROW.match(line)
        if not match:
            continue
        low = int(match.group(1), 16)
        high = int(match.group(2), 16) if match.group(2) else low
        for page in range(low, high + 1):
            pages.setdefault(page, []).append(match.group(3).strip())
    return pages


# --- the tests -----------------------------------------------------------------

def load_checker():
    import importlib.util
    path = REPO / "tools" / "check_ecomp_vectors.py"
    spec = importlib.util.spec_from_file_location("check_ecomp_vectors", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


CHECKER = load_checker()


class CheckerTests(unittest.TestCase):
    def test_check_ecomp_vectors(self):
        """Schema of every file, bytes of the Phase 1a files."""
        self.assertEqual(load_checker().main(), 0)


# Pages and records whose layout is the common model's: tools/check_ecomp_vectors.py
# re-encodes them with its own transcription of docs/radiant-actuator.md.
COMMON_PAGES = {33, 34, 35, 48, 49, 50, 51, 52, 53, 70}
# The common pages every kind must have a vector of.
REQUIRED_COMMON = {33, 34, 48, 49, 52, 70}


def is_common(vec):
    if vec.get("gatt") == "Equipment Component Status":
        return True
    page = vec.get("page")
    return page in COMMON_PAGES or (page == 57 and vec["fields"].get("id", 99) < 16)


def kind_pages(pagemap):
    """The kind's own pages 0x01-0x1F as the device-profiles map names them."""
    return {page for page in range(1, 0x20)
            if not pagemap[page][0].startswith("Reserved")}


class VectorTests(unittest.TestCase):

    def check_file(self, spec, doc, marker):
        data = json.loads(spec.path.read_text(encoding="utf-8"))
        self.assertEqual(data["kind"], spec.kind)
        self.assertEqual(data["device_type"], spec.device_type)
        self.assertTrue((REPO / data["spec"]).exists(), data["spec"])
        names = [vec["name"] for vec in data["vectors"]]
        self.assertEqual(len(names), len(set(names)), "vector names repeat")

        pagemap = read_pagemap(doc, marker)
        self.assertEqual(sorted(pagemap), list(range(256)),
                         "page map must cover 0x00-0xFF")
        for page, names_here in pagemap.items():
            self.assertEqual(len(names_here), 1,
                             "page 0x%02X listed %d times" % (page, len(names_here)))

        seen_pages, seen_opcodes, seen_decl = set(), set(), set()
        for vec in data["vectors"]:
            with self.subTest(vector=vec["name"]):
                self.assertTrue(vec.get("section", "").startswith("§"))
                self.assertEqual(("page" in vec) + ("gatt" in vec), 1)
                hexbytes = strip_hex(vec["hex"])
                if is_common(vec):
                    errors = []
                    if "page" in vec:
                        CHECKER.check_page("common", vec, errors)
                    else:
                        CHECKER.check_status(vec, errors)
                    self.assertEqual(errors, [])
                    if "page" in vec:
                        self.assertEqual(hexbytes[0], vec["page"])
                        seen_pages.add(vec["page"])
                        if vec["page"] == 57:
                            seen_decl.add(vec["fields"]["id"])
                    continue
                encoded, errors, used = encode_vector(spec, vec)
                self.assertEqual(errors, [])
                unused = set(vec["fields"]) - used
                self.assertEqual(unused, set(), "fields not in the layout")
                self.assertEqual(encoded.hex(" "), hexbytes.hex(" "))
                if "page" in vec:
                    page = vec["page"]
                    self.assertEqual(len(hexbytes), 8, "a page is 8 bytes")
                    self.assertEqual(hexbytes[0], page)
                    if page == 1:
                        self.assertEqual(hexbytes[7], 0xFF,
                                         "page 1 leaves byte 7 free")
                    name = pagemap[page][0]
                    self.assertNotIn(name, ("Reserved", "Vendor-private"),
                                     "page %d is not assigned" % page)
                    seen_pages.add(page)
                    if page == 57:
                        seen_decl.add(vec["fields"]["id"])
                elif vec["gatt"] == "Control Point":
                    seen_opcodes.add(vec["fields"]["opcode"])
        # Every page the map gives the kind has a layout here and a vector,
        # and so has every required common page: the expected set comes from
        # the map, not from the vectors.
        own = kind_pages(pagemap)
        self.assertEqual(own, set(spec.pages) | {spec.record_page},
                         "the map's kind pages and the test's layouts differ")
        missing = (own | REQUIRED_COMMON) - seen_pages
        self.assertEqual(missing, set(), "pages with no vector")
        return data, seen_pages, seen_opcodes, seen_decl

    def test_strength(self):
        data, pages, opcodes, decl = self.check_file(
            STRENGTH, "docs/device-profiles.md", "pagemap-0x66")
        self.assertLessEqual(set(STRENGTH_DECLARATIONS), decl)
        self.assertIn(4, decl, "common declaration 4, power source (M)")
        self.assertEqual(opcodes, set(STRENGTH_COMMANDS) | {0x22})
        quantities = {v["fields"]["quantity"] for v in data["vectors"]
                      if v.get("page") == 8}
        self.assertEqual(quantities, set(STRENGTH_QUANTITIES))
        # Strength semantic rules that a vector must also respect.
        for vec in data["vectors"]:
            f = vec["fields"]
            if vec.get("page") == 2 and f["failed"]:
                self.assertEqual(f["not_counted"], 1, vec["name"])
            if vec.get("page") == 9:
                self.assertLessEqual(f["reps"], f["attempts"], vec["name"])
        split = [v for v in data["vectors"]
                 if v.get("gatt") == "Strength Attempt Data" and v.get("mtu") == 23]
        self.assertGreaterEqual(len(split), 2, "a record split across MTU 23")

    def test_shifting(self):
        data, pages, opcodes, decl = self.check_file(
            SHIFTING, "docs/device-profiles.md", "pagemap-0x67")
        self.assertIn(35, pages, "an ri Input frame")
        self.assertLessEqual(set(SHIFTING_DECLARATIONS), decl)
        self.assertIn(4, decl, "common declaration 4, power source (M)")
        self.assertEqual(opcodes, set(SHIFTING_COMMANDS) | {0x22})
        quantities = {v["fields"]["quantity"] for v in data["vectors"]
                      if v.get("page") == 3}
        self.assertEqual(quantities, set(SHIFTING_QUANTITIES))
        decls = {v["fields"]["id"]: v["fields"] for v in data["vectors"]
                 if v.get("page") == 57}
        for vec in data["vectors"]:
            f = vec["fields"]
            if vec.get("page") == 1 and f["gear"] < 0xFE and f["gear_count"] != 0xFF:
                self.assertLess(f["gear"], f["gear_count"], vec["name"])
            # Parameter bounds that depend on a declaration (section 5.5).
            if vec.get("gatt") == "Control Point" and f["opcode"] == 0x22:
                pid, value = f["parameter"], f["value"]
                if pid == 18:
                    self.assertLessEqual(abs(value), decls[19]["steps"], vec["name"])
                if pid == 20:
                    self.assertGreaterEqual(value, decls[17]["keepalive_10ms"], vec["name"])
                if pid == 21:
                    self.assertLessEqual(value, decls[16]["max_gears"], vec["name"])


if __name__ == "__main__":
    sys.exit(0 if unittest.main(exit=False).result.wasSuccessful() else 1)
