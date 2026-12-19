#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Self-check of the Equipment Component Service reference vectors.

    C:\\ncs\\toolchains\\5f5ef0cea0\\opt\\bin\\python.exe tools/check_ecomp_vectors.py

Two passes over tests/vectors/ecomp/*.json:

1. **Schema**, for every file (the Phase 1b files strength.json and
   shifting.json included): the top-level keys, one of `page`, `gatt` or
   `crypto` per vector, upper-case hex with no spaces, a page vector whose
   byte 0 is its page number and whose length is a whole number of 8-byte
   packets. tests/vectors/ecomp/README.md documents the schema.
2. **Bytes**, for the Phase 1a files (common, dropper, suspension, brake,
   aero, tire, fan): every vector is re-encoded from its fields by the layouts
   below, an independent transcription of docs/radiant-actuator.md Part 3 and
   docs/radiant-future-components.md, and must equal its hex. Every tag and
   key is recomputed with tools/radiant_crypto.py (the pure-Python AES-CMAC
   and SP 800-108 KDF that mirror radiant_sec). In the Phase 1b files
   (strength, shifting) the common pages and Status records are re-encoded
   the same way; their kind pages have their own byte check in
   tools/test_ecomp_vectors.py, which also runs this script under unittest
   discover. A fan page 1 vector may carry `rounding` (target, steps,
   lowest): its requested speed must be the rounding rule's result.
3. **Section 28** (Phase 2, frozen 2026-12-18): the pairing pages 60 and
   61, page 49 subpage 3, `K_slot` from a pairing exchange, and the
   component `X_AUTH` key and window tag, in common.json.

Exit status 0 when everything agrees, 1 otherwise. Standard library only.
"""

from __future__ import annotations

import importlib.util
import json
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
VECTORS = REPO / "tests" / "vectors" / "ecomp"
PHASE_1A = ("common", "dropper", "suspension", "brake", "aero", "tire", "fan")

HEX = re.compile(r"^(?:[0-9A-F]{2})+$")
DEVICE_TYPE = re.compile(r"^0x[0-9A-F]{2}$")


def load_crypto():
    path = REPO / "tools" / "radiant_crypto.py"
    spec = importlib.util.spec_from_file_location("radiant_crypto", path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


CRYPTO = load_crypto()

# --------------------------------------------------------------------------
# Field layouts. A field is (name, byte, bit, width); a constant is
# ("=", byte, bit, width, value). Bytes no field touches are 0xFF (reserved).
# --------------------------------------------------------------------------


def f(name, byte, bit=0, width=8):
    return (name, byte, bit, width)


def k(byte, bit, width, value):
    return ("=", byte, bit, width, value)


SEQ_MODE = [f("seq", 1, 0, 4), f("mode", 1, 4, 4)]
LAST = [f("last_state", 5, 0, 4), f("last_slot", 5, 4, 4)]

COMMON_PAGES = {
    33: [f("state", 1, 0, 4), f("slot", 1, 4, 4), f("procedure", 2, 0, 16),
         f("reason", 4), f("progress", 5), f("remaining", 6),
         f("seq", 7, 0, 4), f("reason_class", 7, 4, 4)],
    48: [f("kind", 1), f("session_id", 2, 0, 32), f("config_rev", 6),
         f("state_rev", 7)],
    51: [f("parameter", 1), f("index", 2)],          # value bytes appended
    52.0: [k(1, 0, 8, 0xFF), f("activity", 2), f("used", 3), f("total", 4),
           f("authority", 5), f("window", 6)],
    52.1: [f("row", 1), f("role", 2, 0, 4), f("transport", 2, 4, 1),
           f("session_active", 2, 5, 1), f("description_held", 2, 6, 1),
           k(2, 7, 1, 0), f("key_id_lo", 3, 0, 16), f("battery", 5),
           f("battery_status", 6), f("description_rev", 7)],
    53.0: [k(1, 0, 4, 0), k(1, 4, 4, 0), f("index", 2, 0, 4),
           f("count", 2, 4, 4), f("severity", 3), f("part", 4),
           f("failure", 5), f("maker_code", 6)],
    53.1: [k(1, 0, 4, 0), k(1, 4, 4, 1), f("slot", 2), f("failed", 3, 0, 24),
           f("rate_capped", 6)],
    49.0: [k(1, 0, 8, 0), f("features", 2, 0, 32), f("profile_version", 6),
           f("table_size", 7)],
    49.1: [k(1, 0, 8, 1), f("pairing_policy", 2, 0, 2),
           f("button_window", 2, 2, 1), f("app_route", 2, 3, 1),
           f("ble_level4", 2, 4, 1), f("has_ble", 2, 5, 1),
           f("has_radiant", 2, 6, 1), f("x_auth", 2, 7, 1), f("open_role", 3),
           f("latency_radiant", 4, 0, 4), f("latency_ble", 4, 4, 4),
           f("comm_loss", 5), f("t_s", 6, 0, 16)],
    49.2: [k(1, 0, 8, 2), f("set_00", 2, 0, 16), f("set_10", 4, 0, 16),
           f("set_20", 6, 0, 16)],
    # Section 28 (Phase 2).
    49.3: [k(1, 0, 8, 3), f("generation", 2), f("key_epoch", 3, 0, 16),
           f("message_index", 5, 0, 24)],
    60.0: [k(1, 0, 8, 0x06), f("kind", 2), f("window", 3, 0, 2),
           f("has_ble", 3, 2, 1), f("x_auth", 3, 3, 1), k(3, 4, 4, 0),
           f("position", 4, 0, 16), f("room", 6), f("remaining_s", 7)],
    60.9: [k(1, 0, 8, 0x00), f("status", 2), f("slot", 3),
           f("key_id", 4, 0, 32)],
    50.0: [f("parameter", 1), k(2, 0, 8, 0), f("type", 3),
           f("writable", 4, 0, 1), f("list", 4, 1, 1),
           f("stationary", 4, 2, 1), f("persists", 4, 3, 1),
           f("set_class", 4, 4, 3), k(4, 7, 1, 0), f("unit", 5),
           f("list_length", 6), f("value_length", 7)],
    34: [f("event", 1, 0, 16), f("code", 3)],         # data bytes appended
    57.4: [k(1, 0, 8, 4), f("source", 2), f("page82", 3, 0, 1),
           k(3, 1, 7, 0)],
    70.1: [f("serial", 1, 0, 16), f("descriptor_1", 3), f("descriptor_2", 4),
           f("times", 5, 0, 7), f("acknowledged", 5, 7, 1), f("page", 6),
           k(7, 0, 8, 1)],
    70.4: [f("operand", 1, 0, 16), f("racp_opcode", 3), f("operator", 4),
           f("times", 5, 0, 7), f("acknowledged", 5, 7, 1),
           f("filter_type", 6), k(7, 0, 8, 0x40)],
}

WAKE_17 = [k(1, 0, 8, 17), f("wake_sources", 2), f("awake_10s", 3),
           f("keepalive_10ms", 4), f("max_waiting", 5), f("standby_5ms", 6)]

RECORD = [f("quantity", 1), f("value", 2, 0, 16), f("validity", 4, 0, 2),
          f("source", 4, 2, 2), f("calibration", 4, 4, 2),
          f("used", 4, 6, 1), f("triggered", 4, 7, 1), f("age_ms", 5, 0, 16),
          f("seq", 7, 0, 4), k(7, 4, 4, 0)]

KIND_PAGES = {
    "dropper": {
        1: SEQ_MODE + [f("position", 2), f("requested", 3),
                       f("release", 4, 0, 3), f("moving", 4, 3, 1),
                       f("fault", 4, 4, 1), f("override", 4, 5, 1),
                       f("request_present", 4, 6, 1), f("locked", 4, 7, 1)]
           + LAST + [f("basis", 6, 0, 2), f("at_fallback", 6, 2, 1),
                     k(6, 3, 5, 0)],
        2: [f("seq", 1, 0, 4), k(1, 4, 4, 0), f("height", 2, 0, 16),
            f("travel", 4, 0, 16), f("release_count", 6),
            f("decision_reason", 7)],
        3: RECORD,
        57.16: [k(1, 0, 8, 16), f("type", 2), f("default_release", 3),
                f("travel", 4, 0, 16), f("max_release", 6, 0, 16)],
        57.17: WAKE_17,
    },
    "suspension": {
        1: SEQ_MODE + [f("setting", 2), f("requested", 3),
                       f("basis", 4, 0, 2), f("changing", 4, 2, 1),
                       f("fault", 4, 3, 1), f("override", 4, 4, 1),
                       f("at_fallback", 4, 5, 1),
                       f("request_present", 4, 6, 1), f("locked", 4, 7, 1)]
           + LAST + [f("decision_reason", 6)],
        2: [f("seq", 1, 0, 4), k(1, 4, 4, 0), f("travel_pct", 2),
            f("travel", 3, 0, 16), f("total", 5, 0, 16)],
        57.16: [k(1, 0, 8, 16), f("type", 2), f("settings", 3),
                f("power_loss", 4, 0, 2), f("fallback_hold", 4, 2, 1),
                k(4, 3, 5, 0), f("fallback_setting", 5),
                f("total_travel", 6, 0, 16)],
        57.18: [k(1, 0, 8, 18), f("index", 2), f("count", 3),
                f("semantic", 4), f("rank", 5)],
    },
    "brake": {
        1: [f("seq", 1, 0, 4), f("demand", 1, 4, 2), f("engagement", 1, 6, 2),
            f("count", 2, 0, 16), f("change_age", 4), f("effort", 5),
            f("abs", 6, 0, 3), f("fault", 6, 3, 1), f("calibration_needed", 6, 4, 1),
            k(6, 5, 3, 0)],
        2: [f("seq", 1, 0, 4), f("category", 1, 4, 4), f("abs_mode", 2),
            f("episodes", 3, 0, 16), f("cycles", 5, 0, 16),
            f("wheel_lift", 7)],
        3: [f("application", 1, 0, 16), f("start", 3, 0, 24),
            f("duration", 6, 0, 16)],
        57.16: [k(1, 0, 8, 16), f("demand_source", 2),
                f("engagement_source", 3), f("effort_source", 4),
                f("refresh_10ms", 5)],
    },
    "aero": {
        1: SEQ_MODE + [f("requested", 2), f("position", 3),
                       f("basis", 4, 0, 2), f("moving", 4, 2, 1),
                       f("fault", 4, 3, 1), f("override", 4, 4, 1),
                       f("at_fallback", 4, 5, 1),
                       f("request_present", 4, 6, 1), k(4, 7, 1, 0),
                       f("lock", 5, 0, 3), f("last_state", 5, 3, 4),
                       k(5, 7, 1, 0), f("decision_reason", 6)],
        57.19: [k(1, 0, 8, 19), f("index", 2), f("count", 3),
                f("position", 4), f("semantic", 5)],
    },
    "tire": {
        1: [f("seq", 1, 0, 4), f("activity", 1, 4, 4),
            f("pressure", 2, 0, 16), f("target", 4, 0, 16),
            f("validity", 6, 0, 2), f("target_set", 6, 2, 1),
            f("fault", 6, 3, 1), f("locked", 6, 4, 1), f("mode", 6, 5, 3)],
        2: [f("seq", 1, 0, 4), f("source", 1, 4, 4), f("verified", 2, 0, 16),
            f("verified_age", 4)] + LAST + [f("limits_set", 6, 0, 1),
                                            k(6, 1, 7, 0),
                                            f("measurement_age", 7)],
        3: [f("seq", 1, 0, 4), k(1, 4, 4, 0), f("floor", 2, 0, 16),
            f("ceiling", 4, 0, 16), f("tolerance", 6, 0, 16)],
    },
    "fan": {
        1: SEQ_MODE + [f("requested", 2), f("speed", 3),
                       f("basis", 4, 0, 2), f("changing", 4, 2, 1),
                       f("fault", 4, 3, 1), f("override", 4, 4, 1),
                       f("at_fallback", 4, 5, 1),
                       f("request_present", 4, 6, 1),
                       f("oscillating", 4, 7, 1), f("last_state", 5, 0, 4),
                       k(5, 4, 4, 0), f("decision_reason", 6)],
        57.16: [k(1, 0, 8, 16), f("feedback", 2, 0, 2), k(2, 2, 2, 0),
                f("stepped", 2, 4, 1), k(2, 5, 3, 0), f("steps", 3),
                f("lowest", 4)],
    },
}

# A page 1 leaves byte 7 to X_AUTH: no layout may touch it.
PAGE1_FREE_BYTE = 7


def encode(layout, fields, page, length=8, errors=None, used=None):
    out = bytearray([0xFF] * length)
    out[0] = page
    touched = set()
    for item in layout:
        start, bit, width = item[1], item[2], item[3]
        touched.update(range(start, start + (bit + width + 7) // 8))
    for byte in touched:
        out[byte] = 0
    for item in layout:
        if item[0] == "=":
            _, byte, bit, width, value = item
        else:
            name, byte, bit, width = item
            if name not in fields:
                errors.append("missing field %r" % name)
                continue
            else:
                value = fields[name]
                used.add(name)
            if value < 0:
                value += 1 << width
            if not 0 <= value < (1 << width):
                errors.append("field %r = %r does not fit %d bits"
                              % (name, fields[name], width))
                continue
        word = int.from_bytes(out[byte:byte + (bit + width + 7) // 8], "little")
        word |= value << bit
        nbytes = (bit + width + 7) // 8
        out[byte:byte + nbytes] = word.to_bytes(nbytes, "little")
    return out


def le(value, width):
    if value < 0:
        value += 1 << (8 * width)
    return value.to_bytes(width, "little")


def kdf_session(k_slot, session_id, devnum):
    return CRYPTO.kdf(k_slot, "act", session_id, devnum)


def b0(direction, device_type, devnum, session_id, slot, counter, age):
    return (bytes([0x08, direction, device_type]) + le(devnum, 2)
            + le(session_id, 4) + bytes([slot]) + le(counter, 4) + le(age, 2))


def page_layout(kind, vec, fields):
    page = vec["page"]
    if kind == "common" or page in (33, 34, 48, 49, 50, 51, 52, 53, 70):
        sub = {49: "subpage", 52: "_row", 53: "record_type", 57: "id",
               70: "command_type", 50: "subpage"}.get(page)
        if page == 52:
            return COMMON_PAGES[52.0 if fields.get("row") == 0xFF else 52.1]
        if page == 70:
            return COMMON_PAGES[70.1 if fields.get("command_type") == 1 else 70.4]
        if page == 57 and fields.get("id") == 4:
            return COMMON_PAGES[57.4]
        if sub and sub in fields:
            return COMMON_PAGES.get(float("%d.%d" % (page, fields[sub])))
        return COMMON_PAGES.get(page)
    table = KIND_PAGES.get(kind, {})
    if page == 57:
        return table.get(float("57.%d" % fields.get("id", -1)))
    return table.get(page)


def fan_round(target, steps, lowest):
    """The fan's requested speed after rounding (future-components 12.3).

    A stepped fan of N speeds takes step ceil(N x % / 100) and reports it as
    floor(step x 100 / N) %; a continuous fan takes 1 % up to its lowest
    running speed as that speed. 0 stays 0 (stop).
    """
    if target == 0:
        return 0
    if steps:
        step = -(-steps * target // 100)
        return step * 100 // steps
    if lowest is not None and target < lowest:
        return lowest
    return target


def check_rounding(vec, errors):
    """A fan page 1 vector may name the target it came from: `rounding`
    {target, steps (0 continuous), lowest (null none)}. The requested speed
    must be the rounding rule's result, not an echo."""
    spec = vec.get("rounding")
    if spec is None:
        return
    want = fan_round(spec["target"], spec.get("steps", 0), spec.get("lowest"))
    if vec["fields"].get("requested") != want:
        errors.append("rounding: target %d gives requested %d, not %r"
                      % (spec["target"], want, vec["fields"].get("requested")))


def check_page(kind, vec, errors):
    fields = vec["fields"]
    page = vec["page"]
    raw = bytes.fromhex(vec["hex"])
    check_rounding(vec, errors)
    used = set()
    for meta in ("subpage", "record_type", "command_type", "id", "row"):
        if meta in fields:
            used.add(meta)
    if page in (32, 35) or (page == 33 and len(raw) == 16):
        return check_tagged(vec, raw, errors)
    if page in (60, 61):
        return check_pairing(vec, raw, errors)
    layout = page_layout(kind, vec, fields)
    if layout is None:
        errors.append("no layout for page %d in %s" % (page, kind))
        return
    out = encode(layout, fields, page, 8, errors, used)
    if page in (34, 51):
        start = 4 if page == 34 else 3
        data = bytes.fromhex(fields.get("data", ""))
        used.add("data")
        out[start:start + len(data)] = data
    if page == 1:
        touched = [item[1] for item in layout]
        if PAGE1_FREE_BYTE in touched:
            errors.append("page 1 layout touches byte 7, which is X_AUTH's")
        if raw[7] != 0xFF:
            errors.append("page 1 byte 7 is not 0xFF")
    unknown = set(fields) - used
    if unknown:
        errors.append("fields not in the layout: %s" % sorted(unknown))
    if bytes(out) != raw:
        errors.append("encodes to %s" % bytes(out).hex().upper())


def check_tagged(vec, raw, errors):
    fields = vec["fields"]
    key = bytes.fromhex(fields["k_slot"])
    k_sess = kdf_session(key, fields["session_id"], fields["devnum"])
    page = vec["page"]
    if page == 32:
        body = bytearray(16)
        body[0] = 32
        body[1] = fields["slot"] | (fields["max_age_code"] << 4)
        body[2] = fields["session_id"] & 0xFF
        body[3:7] = le(fields["counter"], 4)
        body[7] = fields["age"]
        cmd = bytes.fromhex(fields["body"])
        if len(cmd) > 8:
            errors.append("command body longer than 8 bytes")
        body[8:16] = cmd + b"\xFF" * (8 - len(cmd))
        block = b0(0, int(fields["device_type"], 16), fields["devnum"],
                   fields["session_id"], fields["slot"], fields["counter"],
                   fields["age"])
        tag = CRYPTO.cmac(k_sess, block + bytes(body))[:8]
        out = bytes(body) + tag
    elif page == 33:
        page_bytes = encode(COMMON_PAGES[33], fields, 33, 8, errors, set())
        block = b0(1, int(fields["device_type"], 16), fields["devnum"],
                   fields["session_id"], fields["slot"], fields["counter"], 0)
        if fields["counter"] & 0xFFFF != fields["procedure"]:
            errors.append("procedure is not the counter's low 16 bits")
        tag = CRYPTO.cmac(k_sess, block + bytes(page_bytes))[:8]
        out = bytes(page_bytes) + tag
    else:  # 35
        head = bytearray(4)
        head[0] = 35
        head[1] = (fields["control_id"] | (fields["action"] << 4)
                   | ((fields["press_id"] & 3) << 6))
        word = (fields["counter"] & 0xFFF) | (fields["age_code"] << 12)
        head[2:4] = le(word, 2)
        block = b0(0, int(fields["device_type"], 16), fields["devnum"],
                   fields["session_id"], fields["slot"], fields["counter"],
                   fields["age_code"])
        tag = CRYPTO.cmac(k_sess, block + bytes(head))[:4]
        out = bytes(head) + tag
    if "tag" in fields and fields["tag"] != tag.hex().upper():
        errors.append("tag field %s, computed %s" % (fields["tag"],
                                                     tag.hex().upper()))
    if out != raw:
        errors.append("encodes to %s" % out.hex().upper())


# Section 28.1: the pairing frames. A frame set is named by byte 1,
# (index << 4) | (count - 1), the convention of radiant_profile_enrol.
SLOT_LABEL = b"RADIANT-act-slot\x00"
KEY_SET_FRAMES = 6
BEACON_COUNT = 1 + KEY_SET_FRAMES          # frame 0, then the key set
ROOT_FRAMES = 5                            # 4 wrapped, then G and W


def key_set(pubkey):
    """The 36-byte set: the public key, then bytes 0-3 of CMAC(0^128, key)."""
    return pubkey + CRYPTO.cmac(bytes(16), pubkey)[:4]


def k_slot(shared, pub1, pub2):
    lo, hi = sorted((bytes(pub1), bytes(pub2)))
    prk = CRYPTO.cmac(bytes(16), bytes(shared))
    return CRYPTO.cmac(prk, SLOT_LABEL + lo + hi)


# Section 28.2.4: the broadcast root, wrapped to one confirmed slot. The
# enrolment wrap construction (CTR, then trunc64 CMAC, domain 0x06), keyed
# from K_slot and the root's full generation G, so no key and nonce repeat,
# with G and W also under the MAC: the root set's frame 4 carries them. The
# MAC also covers the session id, counter and slot of the Request Control
# the set answers (section 28.2.4); they are not on the air.
def bcast_wrap_keys(k_slot_value, generation, base_devnum):
    return (CRYPTO.kdf(k_slot_value, "bkw", generation, base_devnum),
            CRYPTO.kdf(k_slot_value, "bkm", generation, base_devnum))


def bcast_wrap(k_slot_value, generation, base_devnum, root, w, session_id,
               counter, slot):
    """The 30-byte root set: ct (16) || tag (8) || G (4 LE) || W || 0xFF."""
    k_wrap, k_mac = bcast_wrap_keys(k_slot_value, generation, base_devnum)
    n = CRYPTO.nonce_block(0, base_devnum, 0, 0x06)
    ct = CRYPTO.ctr_xor(k_wrap, n, root)
    tail = le(generation, 4) + bytes([w])
    bound = le(session_id, 4) + le(counter, 4) + bytes([slot])
    return (ct + CRYPTO.cmac(k_mac, n + ct + tail + bound)[:8] + tail
            + b"\xFF")


def bcast_wrap_fields(fields):
    return bcast_wrap(bytes.fromhex(fields["k_slot"]), fields["generation"],
                      fields["base_devnum"], bytes.fromhex(fields["k_bcast"]),
                      fields["w"], fields["session_id"], fields["counter"],
                      fields["slot"])


def k_p1(fields):
    """The page 1 key: KDF(K_bcast, "pg1", key epoch, base device number)."""
    return CRYPTO.kdf(bytes.fromhex(fields["k_bcast"]), "pg1",
                      fields["key_epoch"], fields["base_devnum"])


def check_pairing(vec, raw, errors):
    fields = vec["fields"]
    page = vec["page"]
    frame = fields.get("frame")
    out = bytearray([0xFF] * 8)
    out[0] = page
    if page == 60 and frame == "beacon":
        used = {"frame"}
        out = encode(COMMON_PAGES[60.0], fields, 60, 8, errors, used)
        unknown = set(fields) - used
        if unknown:
            errors.append("fields not in the layout: %s" % sorted(unknown))
    elif page == 60 and frame == "result":
        out = encode(COMMON_PAGES[60.9], fields, 60, 8, errors, set())
        if "k_slot" in fields:
            want = int.from_bytes(
                CRYPTO.cmac(bytes.fromhex(fields["k_slot"]), b"id")[:4],
                "little")
            if fields["key_id"] != want:
                errors.append("key_id is not the key id of k_slot (%d)"
                              % want)
    elif frame == "key":
        index = fields["index"]
        data = key_set(bytes.fromhex(fields["pubkey"]))
        if page == 60:
            if not 1 <= index <= KEY_SET_FRAMES:
                errors.append("a page 60 key frame is index 1-6")
                return
            chunk, count = index - 1, BEACON_COUNT
        else:
            if not 0 <= index < KEY_SET_FRAMES:
                errors.append("a page 61 key frame is index 0-5")
                return
            chunk, count = index, KEY_SET_FRAMES
        out[1] = (index << 4) | (count - 1)
        out[2:8] = data[6 * chunk:6 * chunk + 6]
    elif page == 60 and frame == "root":
        index = fields["index"]
        wrapped = bcast_wrap_fields(fields)
        if not 0 <= index < ROOT_FRAMES:
            errors.append("a root frame is index 0-4")
            return
        out[1] = (index << 4) | (ROOT_FRAMES - 1)
        out[2:8] = wrapped[6 * index:6 * index + 6]
    else:
        errors.append("no pairing frame %r on page %d" % (frame, page))
        return
    if bytes(out) != raw:
        errors.append("encodes to %s" % bytes(out).hex().upper())


def check_crypto(vec, errors):
    fields = vec["fields"]
    what = vec["crypto"]
    if what == "K_open":
        out = CRYPTO.cmac(bytes(16), fields["message"].encode("ascii"))
    elif what == "K_sess":
        out = kdf_session(bytes.fromhex(fields["k_slot"]),
                          fields["session_id"], fields["devnum"])
        block = CRYPTO.kdf_block("act", fields["session_id"], fields["devnum"])
        if fields.get("kdf_block") and fields["kdf_block"] != block.hex().upper():
            errors.append("kdf_block computed %s" % block.hex().upper())
    elif what == "key id":
        out = CRYPTO.cmac(bytes.fromhex(fields["k_slot"]), b"id")[:4]
    elif what == "K_slot":
        out = k_slot(bytes.fromhex(fields["shared"]),
                     bytes.fromhex(fields["pub_a"]),
                     bytes.fromhex(fields["pub_b"]))
    elif what == "K_p1":
        out = k_p1(fields)
        block = CRYPTO.kdf_block("pg1", fields["key_epoch"],
                                 fields["base_devnum"])
        if fields.get("kdf_block") and fields["kdf_block"] != block.hex().upper():
            errors.append("kdf_block computed %s" % block.hex().upper())
    elif what == "broadcast root wrap":
        out = bcast_wrap_fields(fields)
    elif what == "X_AUTH window tag, component":
        k_auth = k_p1(fields)
        start = fields["window_start"]
        packets = [bytes.fromhex(x) for x in fields["pages"]]
        if start % len(packets):
            errors.append("window_start is not a multiple of W")
        if any(pkt[0] != 1 for pkt in packets):
            errors.append("a component window holds page 1 alone")
        if not 0 <= start < (1 << 24):
            errors.append("the message index is 24 bits")
        def tag_of(first, pkts):
            msg = CRYPTO.nonce_block(first >> 16, fields["devnum"],
                                     first & 0xFFFF, CRYPTO.DOM_SPREAD_MAC)
            for pkt in pkts:
                msg += pkt[:7]
            return CRYPTO.cmac(k_auth, msg)[:len(pkts)]
        out = tag_of(start, packets)
        # Byte 7 of each page is the previous window's tag byte, or 0x00 in
        # the first window of a key epoch (section 28.2.6).
        if start == 0:
            want7 = bytes(len(packets))
        elif "previous_pages" in fields:
            prev = [bytes.fromhex(x) for x in fields["previous_pages"]]
            want7 = tag_of(start - len(prev), prev)
        else:
            want7 = None
            errors.append("a window after the first needs previous_pages")
        if want7 is not None:
            for i, pkt in enumerate(packets):
                if pkt[7] != want7[(start + i) % len(packets)]:
                    errors.append("page %d byte 7 is %02X, not the previous "
                                  "window's tag byte %02X"
                                  % (i, pkt[7], want7[(start + i) % len(packets)]))
        if len(packets) not in (2, 4, 8):
            errors.append("W must be 2, 4 or 8")
        elif start < 0x10000:
            # Below 2^16 the nonce is X_AUTH's own: the stock spread tag.
            stock = CRYPTO.spread_tag(k_auth, 0, fields["devnum"], start,
                                      packets)
            if stock != out:
                errors.append("differs from radiant_crypto.spread_tag")
    elif what == "B0":
        out = b0(fields["direction"], int(fields["device_type"], 16),
                 fields["devnum"], fields["session_id"], fields["slot"],
                 fields["counter"], fields["age"])
    else:
        errors.append("unknown crypto vector %r" % what)
        return
    if out.hex().upper() != vec["hex"]:
        errors.append("computes %s" % out.hex().upper())


# Control Point bodies: opcode -> parameter list (name, bytes, signed).
CP_COMMON = {
    0x00: [("description_revision", 1), ("battery", 1), ("battery_status", 1)],
    0x05: [("reason", 1)],
    0x07: [("mode", 1), ("reason", 1)],
    0x08: [("request_sequence", 1), ("control_id", 1), ("function", 1),
           ("action", 1), ("press_id", 1), ("press_age_10ms", 1)],
    0x02: [("record", 1), ("b1", 1), ("b2", 1), ("b3", 1), ("b4", 1),
           ("b5", 1), ("b6", 1)],
    0x28: [("target", 1), ("reason", 1)],
    0x29: [("semantic", 1), ("reason", 1)],
    0x2A: [("request_sequence", 1), ("steps", 1, True), ("reason", 1)],
    0x2C: [("reason", 1)],
}
CP_KIND = {
    "dropper": {0x10: [("release_kind", 1), ("argument", 2), ("reason", 1)]},
    "brake": {0x10: [("abs_mode", 1), ("reason", 1)]},
    "tire": {0x10: [("target", 2), ("reason", 1)]},
    "fan": {0x10: [("on", 1), ("reason", 1)]},
}


def check_control_point(kind, vec, errors):
    fields = vec["fields"]
    opcode = fields["opcode"]
    raw = bytes.fromhex(vec["hex"])
    out = bytearray([opcode])
    if opcode == 0x22:
        out += bytes([fields["parameter"]])
        if "index" in fields:
            out += bytes([fields["index"]])
        out += le(fields["value"], fields["value_length"])
    else:
        layout = (CP_KIND.get(kind, {}).get(opcode) if 0x10 <= opcode <= 0x1F
                  else CP_COMMON.get(opcode))
        if layout is None:
            errors.append("no Control Point layout for opcode 0x%02X" % opcode)
            return
        for item in layout:
            name, width = item[0], item[1]
            if name not in fields:
                break                   # optional trailing parameters
            out += le(fields[name], width)
    if bytes(out) != raw:
        errors.append("encodes to %s" % bytes(out).hex().upper())


def check_response(vec, errors):
    fields = vec["fields"]
    out = bytes([0x80, fields["request_opcode"], fields["result"]])
    out += bytes.fromhex(fields.get("response", ""))
    if out.hex().upper() != vec["hex"]:
        errors.append("encodes to %s" % out.hex().upper())


def check_status(vec, errors):
    fields = vec["fields"]
    if fields["code"] != 1:
        errors.append("only the procedure record is laid out here")
        return
    out = (bytes([1, fields["slot"]]) + le(fields["procedure"], 2)
           + bytes([fields["request_opcode"], fields["state"],
                    fields["reason"], fields["progress"],
                    fields["remaining"]]))
    if out.hex().upper() != vec["hex"]:
        errors.append("encodes to %s" % out.hex().upper())


# BLE Data: the fields always present, in order (name, bytes).
DATA_FIXED = {
    "Seatpost Data": [("mode", 1), ("position", 1), ("requested", 1),
                      ("status", 1), ("last_procedure", 1), ("basis", 1),
                      ("height", 2), ("travel", 2), ("release_count", 1),
                      ("decision_reason", 1)],
    "Suspension Data": [("mode", 1), ("setting", 1), ("requested", 1),
                        ("status", 1), ("last_procedure", 1),
                        ("decision_reason", 1)],
    "Fan Data": [("mode", 1), ("requested", 1), ("speed", 1), ("status", 1),
                 ("last_state", 1)],
    "Aero Element Data": [("mode", 1), ("requested", 1), ("position", 1),
                          ("status", 1), ("lock_and_last", 1)],
}
DATA_GROUPS = {
    "Fan Data": {0: [("decision_reason", 1)]},
    "Aero Element Data": {0: [("decision_reason", 1)]},
    "Suspension Data": {0: [("travel_pct", 1), ("travel", 2), ("total", 2)]},
}


def check_data(vec, errors):
    name = vec["gatt"]
    fields = vec["fields"]
    out = bytearray(le(fields["flags"], 2))
    for field, width in DATA_FIXED[name]:
        out += le(fields[field], width)
    for bit in range(16):
        if fields["flags"] >> bit & 1:
            group = DATA_GROUPS.get(name, {}).get(bit)
            if group is None:
                errors.append("flag bit %d has no group here" % bit)
                return
            for field, width in group:
                out += le(fields[field], width)
    if bytes(out).hex().upper() != vec["hex"]:
        errors.append("encodes to %s" % bytes(out).hex().upper())
    if len(out) > vec.get("mtu", 23) - 3:
        errors.append("longer than one notification at the MTU")


def check_schema(path, doc, errors):
    for key in ("kind", "device_type", "spec", "vectors"):
        if key not in doc:
            errors.append("%s: missing top-level key %r" % (path.name, key))
            return False
    if not isinstance(doc["kind"], int) or not 0 <= doc["kind"] <= 255:
        errors.append("%s: kind is not 0-255" % path.name)
    if not DEVICE_TYPE.match(doc["device_type"]):
        errors.append("%s: device_type %r is not 0xNN" % (path.name,
                                                          doc["device_type"]))
    if not (REPO / doc["spec"]).exists():
        errors.append("%s: spec %s does not exist" % (path.name, doc["spec"]))
    for vec in doc["vectors"]:
        where = "%s: %r" % (path.name, vec.get("name"))
        for key in ("name", "section", "fields", "hex"):
            if key not in vec:
                errors.append("%s: missing %r" % (where, key))
        forms = [key for key in ("page", "gatt", "crypto") if key in vec]
        if len(forms) != 1:
            errors.append("%s: needs exactly one of page, gatt, crypto" % where)
            continue
        if not HEX.match(vec.get("hex", "")):
            errors.append("%s: hex is not upper-case pairs without spaces"
                          % where)
            continue
        if "page" in vec:
            raw = bytes.fromhex(vec["hex"])
            if len(raw) % 8 or raw[0] != vec["page"]:
                errors.append("%s: not whole 8-byte packets starting with "
                              "page %d" % (where, vec["page"]))
        if "mtu" in vec and not 23 <= vec["mtu"] <= 517:
            errors.append("%s: mtu outside 23-517" % where)
    return True


def main() -> int:
    errors = []
    files = sorted(VECTORS.glob("*.json"))
    if not files:
        print("check_ecomp_vectors: no vector files in %s" % VECTORS)
        return 1
    count = checked = 0
    for path in files:
        try:
            doc = json.loads(path.read_text(encoding="utf-8"))
        except ValueError as error:
            errors.append("%s: not JSON: %s" % (path.name, error))
            continue
        if not check_schema(path, doc, errors):
            continue
        kind = path.stem
        for vec in doc["vectors"]:
            count += 1
            local = []
            if kind not in PHASE_1A:
                # Phase 1b files: their common pages and Status records are
                # the common model's, so they are re-encoded here too; the
                # kind's own bytes are tools/test_ecomp_vectors.py's.
                page = vec.get("page")
                if vec.get("gatt") == "Equipment Component Status":
                    check_status(vec, local)
                elif page in (33, 34, 35, 48, 49, 50, 51, 52, 53, 70) or (
                        page == 57 and vec["fields"].get("id", 99) < 16):
                    check_page("common", vec, local)
                else:
                    continue
            elif "crypto" in vec:
                check_crypto(vec, local)
            elif "page" in vec:
                check_page(kind, vec, local)
            elif vec["gatt"] == "Control Point":
                check_control_point(kind, vec, local)
            elif vec["gatt"] == "Control Point response":
                check_response(vec, local)
            elif vec["gatt"] == "Equipment Component Status":
                check_status(vec, local)
            elif vec["gatt"] in DATA_FIXED:
                check_data(vec, local)
            else:
                local.append("no encoder for %r" % vec["gatt"])
            checked += 1
            errors.extend("%s: %r: %s" % (path.name, vec["name"], e)
                          for e in local)
    if errors:
        print("check_ecomp_vectors: %d problem(s)" % len(errors))
        for line in errors:
            print("  " + line)
        return 1
    print("check_ecomp_vectors: %d file(s), %d vector(s) schema-checked, %d "
          "re-encoded and agree" % (len(files), count, checked))
    return 0


if __name__ == "__main__":
    sys.exit(main())
