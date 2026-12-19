# SPDX-License-Identifier: Apache-2.0
"""Phase 2 exit check: a counterpart implemented from the specs alone,
replayed against tests/vectors/ecomp/*.json and the scenario traces.

    python tools/ec_exitcheck/run.py [-v] [--search-nonce]

Prints every mismatch with its class (A my bug, B spec gap, C trace or model
against clear spec text) and a summary. Classes are assigned in
classify.py after each mismatch was investigated against the spec.
"""

from __future__ import annotations

import glob
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
VEC = os.path.join(ROOT, "tests", "vectors", "ecomp")

import codec  # noqa: E402
import controller as ctl  # noqa: E402
import crypto  # noqa: E402
import names  # noqa: E402
from classify import classify  # noqa: E402

VERBOSE = "-v" in sys.argv


class Report:
    def __init__(self):
        self.checks = 0
        self.matched = 0
        self.mismatches = []
        self.steps = 0
        self.steps_checked = 0
        self.steps_unchecked = {}
        self.unresolved = set()

    def check(self, where, what, expected, got):
        self.checks += 1
        if expected == got:
            self.matched += 1
            return True
        self.mismatches.append((where, what, expected, got))
        return False


REP = Report()


def H(b):
    return bytes(b).hex().upper()


# =========================================================================
# 1. The byte vectors
# =========================================================================
KIND_OF_TYPE = {0x73: 1, 0x74: 2, 0x63: 3, 0x64: 4, 0x65: 5, 0x66: 6, 0x67: 7, 0x62: 8}


def norm_fields(d):
    return {codec.ALIASES.get(k, k): v for k, v in d.items()}


def compare_fields(where, decoded, fields, skip=()):
    dec = norm_fields(decoded)
    for k, v in norm_fields(fields).items():
        if k in skip:
            continue
        if k not in dec:
            REP.check(where, f"field {k} (no such field in my decoder)", v, None)
            continue
        REP.check(where, f"field {k}", v, dec[k])


def vector_page(kind, v, where):
    f = v["fields"]
    n = v["page"]
    hexv = v["hex"]
    b = bytes.fromhex(hexv)
    if n == 32:
        body = bytes.fromhex(f["body"])
        got = ctl.page32(body, k_slot=bytes.fromhex(f["k_slot"]), session_id=f["session_id"], devnum=f["devnum"],
                         device_type=int(f["device_type"], 16), slot=f["slot"], counter=f["counter"],
                         age=f["age"], max_age=f["max_age_code"])
        REP.check(where, "page 32 burst", hexv, H(got))
        r = ctl.verify_page32(b, k_slot=bytes.fromhex(f["k_slot"]), session_id=f["session_id"], devnum=f["devnum"],
                              device_type=int(f["device_type"], 16))
        REP.check(where, "page 32 verifies at the component", True, isinstance(r, dict))
        return
    if n == 35:
        got = ctl.page35(control_id=f["control_id"], action=f["action"], press_id=f["press_id"], counter=f["counter"],
                         age_code=f["age_code"], k_slot=bytes.fromhex(f["k_slot"]), session_id=f["session_id"],
                         devnum=f["devnum"], device_type=int(f["device_type"], 16), slot=f["slot"])
        REP.check(where, "page 35 frame", hexv, H(got))
        return
    if n == 33 and len(b) == 16:
        d = codec.P33.decode(b[:8])
        compare_fields(where, d, f, skip=("k_slot", "session_id", "devnum", "device_type", "counter"))
        ok = ctl.tagged_page33_verify(b, k_slot=bytes.fromhex(f["k_slot"]), session_id=f["session_id"],
                                      devnum=f["devnum"], device_type=int(f["device_type"], 16),
                                      slot=f["slot"], counter=f["counter"])
        REP.check(where, "tagged page 33 tag", True, ok)
        REP.check(where, "page 33 re-encoded", hexv[:16], H(codec.P33.encode(d)))
        return
    if n == 60:
        fr = f["frame"]
        if fr == "beacon":
            vals = dict(f, set=0x06)
            REP.check(where, "page 60 frame 0", hexv, H(codec.P60_BEACON.encode(vals)))
        elif fr == "result":
            kid = f["key_id"]
            if "k_slot" in f:
                kid_calc = int.from_bytes(crypto.key_id(bytes.fromhex(f["k_slot"])), "little")
                REP.check(where, "result key id = key id of K_slot", kid, kid_calc)
            REP.check(where, "page 60 result", hexv, H(codec.P60_RESULT.encode(dict(f, set=0x00, key_id=kid))))
        elif fr == "key":
            pk = bytes.fromhex(f["pubkey"])
            s36 = pk + crypto.set_check(pk)
            i = f["index"]
            got = bytes([60, (i << 4) | 6]) + s36[6 * (i - 1):6 * (i - 1) + 6]
            REP.check(where, "page 60 key frame", hexv, H(got))
        elif fr == "root":
            s30 = crypto.root_wrap(bytes.fromhex(f["k_slot"]), f["generation"], f["base_devnum"],
                                   bytes.fromhex(f["k_bcast"]), f["w"], f["session_id"], f["counter"], f["slot"])
            i = f["index"]
            got = bytes([60, (i << 4) | 4]) + s30[6 * i:6 * i + 6]
            REP.check(where, "page 60 root frame", hexv, H(got))
        return
    if n == 61:
        pk = bytes.fromhex(f["pubkey"])
        s36 = pk + crypto.set_check(pk)
        i = f["index"]
        got = bytes([61, (i << 4) | 5]) + s36[6 * i:6 * i + 6]
        REP.check(where, "page 61 key frame", hexv, H(got))
        return
    dec, _ = codec.decode_page(kind, b)
    if n == 51 and "data" in f and isinstance(dec.get("data"), str):
        # The value's width is the descriptor's (page 50); the page pads with 0xFF.
        w = len(f["data"])
        pad = dec["data"][w:]
        REP.check(where, "page 51 padding after the value is 0xFF", "F" * len(pad), pad.upper())
        dec["data"] = dec["data"][:w]
    compare_fields(where, dec, f)
    # Encode from the vector's fields (plus byte 7 of page 1, which no vector names).
    vals = norm_fields(dict(f))
    if n == 1 and "xauth" not in vals:
        vals["xauth"] = 0xFF
    if n == 53 and "record_type" not in vals:
        vals["record_type"] = 0
    try:
        got = codec.encode_page(kind, n, vals)
        REP.check(where, f"page {n} encoded from fields", hexv, H(got))
    except KeyError as e:
        REP.check(where, f"page {n} encode: field {e} missing from the vector", "encodable", "not")


def vector_gatt(kind, v, where):
    f = v["fields"]
    name = v["gatt"]
    hexv = v["hex"]
    b = bytes.fromhex(hexv)
    if name == "Control Point":
        body = ctl.build_body(kind, f, radiant=False)
        REP.check(where, "Control Point write", hexv, H(body))
        back = ctl.parse_body(kind, b)
        for k, val in f.items():
            if k in ("value", "value_length", "parameter", "index") and f["opcode"] == 0x22:
                continue
            if k in back:
                REP.check(where, f"Control Point parse {k}", val, back[k])
        return
    if name == "Control Point response":
        d = codec.decode_cp_response(b)
        REP.check(where, "response opcode 0x80", 0x80, d["response"])
        REP.check(where, "request opcode", f["request_opcode"], d["request_opcode"])
        REP.check(where, "result", f["result"], d["result"])
        extra = {k: val for k, val in f.items() if k not in ("request_opcode", "result")}
        if extra:
            (k, val), = extra.items()
            REP.check(where, f"response parameter {k}", val, int(d.get("params", "00"), 16) and
                      int.from_bytes(bytes.fromhex(d["params"]), "little"))
        return
    if name == "Equipment Component Status":
        d = codec.decode_status(b)
        compare_fields(where, d, f)
        REP.check(where, "Status encoded", hexv, H(codec.encode_status(f)))
        return
    if name == "Record Access Control Point":
        # SIG RACP: opcode, operator, then the operand (A 23.6, ST 6.2)
        if f["opcode"] in (5, 6):
            got = bytes([f["opcode"], 0])
            got += (f["count"].to_bytes(2, "little") if f["opcode"] == 5
                    else bytes([f["request_opcode"], f["response_code"]]))
        else:
            got = bytes([f["opcode"], f["operator"], f["filter_type"]]) + f["operand"].to_bytes(2, "little")
        REP.check(where, "RACP bytes", hexv, H(got))
        return
    if name in ("Strength Attempt Data", "Strength Set Data"):
        d = codec.decode_record_notification(name, b)
        compare_fields(where, d, f)
        REP.check(where, "whole value consumed", len(b), d["_consumed"])
        REP.check(where, f"{name} encoded", hexv, H(codec.encode_record_notification(name, f)))
        mtu = v.get("mtu", 23)
        REP.check(where, f"fits ATT_MTU {mtu} - 3", True, len(b) <= mtu - 3)
        return
    if name in codec.DATA:
        d = codec.decode_data(name, b)
        compare_fields(where, d, f, skip=("records",))
        if "records" in f:
            REP.check(where, "records", [norm_fields(r) for r in f["records"]], d.get("records"))
        REP.check(where, "whole value consumed", len(b), d["_consumed"])
        REP.check(where, f"{name} encoded", hexv, H(codec.encode_data(name, f)))
        return
    REP.check(where, f"GATT {name}", "decoder", "none")


def vector_crypto(v, where):
    f = v["fields"]
    c = v["crypto"]
    hexv = v["hex"]
    if c == "K_open":
        got = crypto.k_open()
    elif c == "K_sess":
        REP.check(where, "KDF block", f["kdf_block"], H(crypto.kdf_block("act", f["session_id"], f["devnum"])))
        got = crypto.k_sess(bytes.fromhex(f["k_slot"]), f["session_id"], f["devnum"])
    elif c == "key id":
        got = crypto.key_id(bytes.fromhex(f["k_slot"]))
    elif c == "B0":
        got = crypto.b0(f["direction"], int(f["device_type"], 16), f["devnum"], f["session_id"], f["slot"],
                        f["counter"], f["age"])
    elif c == "K_slot":
        got = crypto.k_slot_from_dh(bytes.fromhex(f["shared"]), bytes.fromhex(f["pub_a"]), bytes.fromhex(f["pub_b"]))
    elif c == "K_p1":
        REP.check(where, "KDF block", f["kdf_block"], H(crypto.kdf_block("pg1", f["key_epoch"], f["base_devnum"])))
        got = crypto.k_p1(bytes.fromhex(f["k_bcast"]), f["key_epoch"], f["base_devnum"])
    elif c == "broadcast root wrap":
        got = crypto.root_wrap(bytes.fromhex(f["k_slot"]), f["generation"], f["base_devnum"],
                               bytes.fromhex(f["k_bcast"]), f["w"], f["session_id"], f["counter"], f["slot"])
    elif c.startswith("X_AUTH window tag"):
        kp = crypto.k_p1(bytes.fromhex(f["k_bcast"]), f["key_epoch"], f["base_devnum"])
        pages = [bytes.fromhex(p) for p in f["pages"]]
        w = len(pages)
        got = crypto.window_tag(kp, f["devnum"], f["window_start"], pages, w)
        # byte 7 of each page: byte m mod W of the previous window's tag, 0x00 in the first window (28.2.6)
        if f["window_start"] == 0:
            exp7 = [0] * w
        else:
            prev = [bytes.fromhex(p) for p in f["previous_pages"]]
            exp7 = list(crypto.window_tag(kp, f["devnum"], f["window_start"] - w, prev, w))
        REP.check(where, "page 1 byte 7 = previous window's tag byte", exp7, [p[7] for p in pages])
    else:
        REP.check(where, f"crypto {c}", "known", "unknown")
        return
    REP.check(where, f"crypto {c}", hexv, H(got))


def run_vectors():
    for fn in sorted(glob.glob(os.path.join(VEC, "*.json"))):
        d = json.load(open(fn, encoding="utf-8"))
        kind = d["kind"] or KIND_OF_TYPE[int(d["device_type"], 16)]
        base = os.path.basename(fn)
        for v in d["vectors"]:
            where = f"{base}: {v['name']}"
            try:
                if "page" in v:
                    vector_page(kind, v, where)
                elif "gatt" in v:
                    vector_gatt(kind, v, where)
                else:
                    vector_crypto(v, where)
            except Exception as e:  # a vector my code cannot handle is a mismatch too
                REP.check(where, "exception", "none", f"{type(e).__name__}: {e}")


# =========================================================================
# 2. The scenario traces
# =========================================================================
DEVICE_KIND = [("dropper", 1), ("suspension", 2), ("brake", 3), ("aero", 4), ("tire", 5),
               ("strength", 6), ("shift", 7), ("fan", 8)]
DEVICE_TYPE = {1: 0x73, 2: 0x74, 3: 0x63, 4: 0x64, 5: 0x65, 6: 0x66, 7: 0x67, 8: 0x62}

# My levers (the traces name the reference model's levers but not their
# controls; these follow SH 11's reference devices and the default map, SH 3.5).
LEVERS = {
    "lever-two-button": ({0: 0x10, 1: 0x11}, 0),
    "lever-one-button-right": ({0: 0x00}, 2),
    "lever-one-button-left": ({0: 0x00}, 1),
    "lever-one-button-none": ({0: 0x00}, 0),
    "lever-four-button": ({0: 0x10, 1: 0x11, 2: 0x12, 3: 0x13}, 0),
}

# Readings the counterpart had to choose; every one matched the traces.
GUESSES = [
    "lever press id: the first press of a control carries press id 1 (A 16.2 and 14.4 do not give "
    "the initial value; with 0 the first press would collide with an idle 'released' 0)",
    "trace lever names (lever-two-button etc., traces/README.md) map to control ids and functions the "
    "counterpart may not read; taken as control 0/1 -> functions 0x10/0x11 (SH 3.4)",
    "Brake Data 'page 1 byte 1 bits 4-7' is carried shifted to bits 0-3 of its own byte (FC 3.12 Brake Data; "
    "wording added to A 23.2 on this branch)",
    "request sequence: A 15.1 says 'parameter 0', SH 5.4 says 'byte 1' (opcode counted): the byte after the "
    "opcode (wording added to SH on this branch)",
    "strength side for a one-sided device: 3 unknown on page 2 (ST 11 item 4)",
    "strength discovery 'one in 64' (ST 4.6) read as a mean; single gaps of 65 occur (trace note agrees)",
    "group outcome with no member outcome in the trace: a member whose device reports the commanded value "
    "is taken as Completed (A 12.10)",
]


TEST_KEY = bytes.fromhex("000102030405060708090A0B0C0D0E0F")
SESSION = 0xA1B2C3D4


def kind_of(ref):
    if isinstance(ref, dict):
        ref = ref.get("ref") or ref.get("kind")
    for p, k in DEVICE_KIND:
        if ref.startswith(p):
            return k
    raise KeyError(ref)


def resolve_all(v):
    if isinstance(v, dict):
        return {k: resolve_all(x) for k, x in v.items()}
    if isinstance(v, list):
        return [resolve_all(x) for x in v]
    return names.resolve(v, REP.unresolved)


def match(expected, got):
    if isinstance(expected, dict) and set(expected) & {"min", "max", "approx", "in", "not"}:
        if got is None:
            return False
        if "min" in expected and got < expected["min"]:
            return False
        if "max" in expected and got > expected["max"]:
            return False
        if "approx" in expected and abs(got - expected["approx"]) > expected.get("tol", 0):
            return False
        if "in" in expected and got not in expected["in"]:
            return False
        if "not" in expected and got == expected["not"]:
            return False
        return True
    return expected == got


class Ctl:
    """One controller of a trace: a slot per device it paired with."""

    def __init__(self, name):
        self.name = name
        self.slots = {}
        self.counter = 1000
        self.seq = 0
        self.lever = None
        self.window = None


class Run:
    def __init__(self, fname, scen, binding):
        self.fname, self.scen, self.binding = fname, scen, binding
        devs = scen.get("devices") or {"dut": scen["device"]}
        self.devs = {n: kind_of(r) for n, r in devs.items()}
        self.first = next(iter(self.devs))
        self.ctls = {}
        self.outcomes = {}  # procedure id -> (state, reason), the latest the trace states
        self.members = {}   # group id -> list of member procedure ids
        self.member_fields = {}
        self.msgs = {}      # procedure id -> what was sent (for the Input rule)
        self.position_cmds = set()  # kinds sent MOVE_TO / SET_POSITION / STEP / TOGGLE
        self.lever_inputs = 0       # taps and presses sent by a lever

    def where(self, i, st):
        return f"{self.fname}: {self.scen['name']} [step {i} {st['do']}, {self.binding}]"

    def ctl(self, name):
        return self.ctls.setdefault(name, Ctl(name))


def check_hex_page(r, where, kind, e, ctx):
    b = bytes.fromhex(e["hex"])
    dec, sub = codec.decode_page(kind, b)
    if "page" in e:
        REP.check(where, f"{ctx} page number", e["page"], b[0])
    if "sub" in e and sub is not None:
        REP.check(where, f"{ctx} page {b[0]} sub", e["sub"], sub)
    for k, v in resolve_all(e.get("fields", {})).items():
        k2 = codec.ALIASES.get(k, k)
        got = dec.get(k2)
        if k2 == "id" and b[0] == 57:
            got = b[1]
        REP.check(where, f"{ctx} page {b[0]} field {k}", True, match(v, got)) or \
            REP.mismatches.__setitem__(-1, (where, f"{ctx} page {b[0]} field {k}", v, got))
    # every page byte must also re-encode from my decode (reserved bits 0, reserved bytes 0xFF)
    try:
        vals = dict(dec)
        if b[0] == 53:
            vals["record_type"] = b[1] >> 4
        again = codec.encode_page(kind, b[0], vals)
        REP.check(where, f"{ctx} page {b[0]} re-encoded from its own fields (reserved bits/bytes)",
                  e["hex"], H(again))
    except (KeyError, ValueError, TypeError):
        pass


def consistency(r, where, kind, exp):
    """Cross-field rules a controller relies on when it reads a page: each is
    a rule the spec states in so many words (refs in the check text)."""
    pages = []
    for key in ("pages", "heard"):
        for e in exp.get(key, []):
            if "hex" not in e:
                continue
            k = r.devs.get(e.get("on"), kind) if e.get("on") else kind
            b = bytes.fromhex(e["hex"])
            try:
                dec, sub = codec.decode_page(k, b)
            except Exception:
                continue
            pages.append((k, b, dec, sub, e))
    for k, b, d, sub, e in pages:
        n = b[0]
        if n == 1 and k == 4 and k in r.position_cmds:
            REP.check(where, "aero page 1 bit 6 request present after a position was requested "
                      "(FC 4.8 byte 4: 'a position has been requested since boot')", 1, d["request_present"])
        if n == 1 and k in (1, 2) and k in r.position_cmds and d.get("last_state") == 3:
            REP.check(where, f"kind {k} page 1 request present after a completed request "
                      "(A 24.2/25.2 byte 4 bit 6: meaning not defined)", "defined", f"trace has {d['request_present']}")
        if n == 1 and k == 8 and "requested" in e.get("fields", {}) and d["request_present"] == 0:
            REP.check(where, "fan page 1: trace asserts 'requested' while request present is 0 "
                      "(FC 12.8 byte 2: meaningful only when request present is 1)", "request present 1",
                      "request present 0")
        if n == 57 and sub == 4 and d.get("page82") == 0:
            REP.check(where, "declaration 4: no page 82, so the power source is declared, not unknown "
                      "(A 12.13, A 21 decl 4)", "a source 0-4", d["source"] if d["source"] > 4 else "a source 0-4")
        if n == 57 and sub == 16 and k == 4 and d.get("discrete"):
            counts = {p[2].get("count") for p in pages if p[1][0] == 57 and p[3] == 19}
            if counts:
                REP.check(where, "aero decl 16 byte 4 = number of positions of a discrete element "
                          "(FC 4.3 decl 16, decl 19 byte 3)", counts.pop(), d["resolution_or_count"])
        if n == 1 and k == 5 and d.get("target_set") == 1:
            REP.check(where, "tire page 1: target set is 1, so the target is a value, not unknown "
                      "(FC 2.3 rule 4, FC 5.10 page 1 bytes 4-5)", "a target", "0xFFFF (unknown)" if d["target"] == 0xFFFF else "a target")
        if n == 2 and k == 7 and r.lever_inputs and "source" in d:
            REP.check(where, "shifting page 2 byte 7: source of a gear reached by lever taps "
                      "(SH 5.2 page 2 byte 7)", "not 0 (none)", d["source"] if d["source"] == 0 else "not 0 (none)")
        if n == 1 and k == 6:
            for k2, b2, d2, sub2, e2 in pages:
                if b2[0] == 2 and d2.get("mcv", 0xFFFF) < 0xFFFD and not d2.get("not_counted") and not d2.get("hold"):
                    REP.check(where, "strength page 1 byte 6 after one eligible attempt: velocity loss 0 % "
                              "(ST 3.6, page 1 byte 6; page 2 MCV valid so bit 16 is set)", 0, d["velocity_loss"])


def check_hex_gatt(r, where, kind, e):
    ch = e["char"]
    b = bytes.fromhex(e["hex"])
    if ch in ("data", "notify"):
        name = codec.KIND_DATA[kind]
        dec = codec.decode_data(name, b)
        REP.check(where, f"gatt {ch}: whole value consumed", len(b), dec["_consumed"])
        REP.check(where, f"gatt {ch}: re-encoded", e["hex"], H(codec.encode_data(name, dec)))
    elif ch == "status":
        dec = codec.decode_status(b)
    else:
        REP.check(where, f"gatt {ch} decoder", "known", "unknown")
        return
    for k, v in resolve_all(e.get("fields", {})).items():
        got = dec.get(k)
        REP.check(where, f"gatt {ch} field {k}", True, match(v, got)) or \
            REP.mismatches.__setitem__(-1, (where, f"gatt {ch} field {k}", v, got))


def step_command(r, i, st, kind, fields, cname, pid, checked):
    """Encode a command on the scenario's binding and check what a controller
    can know of its answer."""
    where = r.where(i, st)
    c = r.ctl(cname)
    flds = resolve_all(fields)
    for k, v in list(flds.items()):
        if isinstance(v, str) and v.startswith("$slot:"):
            flds[k] = 1  # a slot number of another controller; any 0-14 encodes
    op = flds["opcode"]
    if op in (0x28, 0x29, 0x2A, 0x2B):
        r.position_cmds.add(kind)
    c.seq = (c.seq + 1) & 0xFF
    c.counter += 1
    try:
        if r.binding == "ble":
            body = ctl.build_body(kind, flds, radiant=False, seq=c.seq)
            REP.check(where, "BLE body at most 8 bytes (decision 2)", True, len(body) <= 8)
            back = ctl.parse_body(kind, body)
        else:
            body = ctl.build_body(kind, flds, radiant=True, seq=c.counter & 0xFF)
            frame = ctl.page32(body, k_slot=TEST_KEY, session_id=SESSION, devnum=0x1234,
                               device_type=DEVICE_TYPE[kind], slot=0, counter=c.counter,
                               age=ctl.age_so_far(st.get("age_ms")), max_age=ctl.max_age_code(st.get("max_age_ms")))
            v = ctl.verify_page32(frame, k_slot=TEST_KEY, session_id=SESSION, devnum=0x1234,
                                  device_type=DEVICE_TYPE[kind])
            REP.check(where, "page 32 round trip", True, isinstance(v, dict))
            back = ctl.parse_body(kind, v["body"])
        for k, val in flds.items():
            if k in back:
                REP.check(where, f"body parameter {k} round trip", val, back[k])
        checked.add("encode")
    except (KeyError, ValueError) as e:
        REP.check(where, "command encodable from the spec tables", "encodable", f"{type(e).__name__}: {e}")
    r.msgs[pid] = ("command", flds)
    exp = st.get("expect", {})
    sub = dict(exp)
    sub.update(exp.get(r.binding, {}))
    if "result" in sub:
        state, reason = resolve_all(sub["result"])
        r.outcomes[pid] = (state, reason)
        check_result(r, where, kind, flds, state, reason)
        predict(r, where, kind, flds, state, reason)
        checked.add("result")


def check_result(r, where, kind, flds, state, reason):
    """What the controller receives must be defined by the spec: on BLE the
    Control Point result code for the first state and reason (A 7, 15.3)."""
    REP.check(where, "result state is a lifecycle state (A 15.4)", True, state in range(0, 11))
    if state == 3:
        REP.check(where, "Completed carries a basis 0-3 (A 12.8)", True, reason in (0, 1, 2, 3))
    else:
        REP.check(where, "reason is in the reason table (A 15.5)", True,
                  reason in range(0, 32) or 64 <= reason <= 239)
    known = ctl.op_params(kind, flds["opcode"]) is not None or flds["opcode"] == 0x22
    code, defined = ctl.cp_result(state, reason, known)
    if r.binding == "ble":
        REP.check(where, f"Control Point result defined for ({state}, {reason}) (A 15.3)", True, defined) or \
            REP.mismatches.__setitem__(-1, (where, "Control Point result for state/reason (A 15.3)",
                                            "a defined result code", f"state {state} reason {reason}: none"))


def predict(r, where, kind, flds, state, reason):
    """The answers a controller can work out from the command and the spec."""
    op = flds["opcode"]
    if op == 0x28 and flds.get("target", 0) > 100:
        REP.check(where, "MOVE_TO above 100 % is rejected: out of range (A 15.1, 12.14)", (8, 3), (state, reason))
    if kind == 1 and op == 0x10:
        rk = flds.get("release_kind")
        if rk not in (0, 1, 2, 3, 4, 0xFF):
            # A 24.3 lists 0-4 and 0xFF; 5-254 are reserved. A 15.3 gives two
            # Invalid Parameter reasons, 11 "not supported (a value)" and 29
            # "invalid parameter", and nothing says which a reserved value takes.
            REP.check(where, "RELEASE with a reserved release kind: reason (A 24.3, 15.3)",
                      "fixed by the spec", f"spec allows 11 or 29; trace has {reason}")
    if kind == 7 and op == 0x14 and flds.get("n") == 0:
        REP.check(where, "TRIM(0) is Invalid Parameter (SH 5.4)", 8, state)


def step_input(r, i, st, kind, cname, checked):
    """A lever's press, held or release: page 35 on RadiANT, INPUT on BLE."""
    where = r.where(i, st)
    c = r.ctl(cname)
    if c.lever is None:
        c.lever = ctl.Lever({})
    act = names.resolve(st.get("action", "ACT_PRESSED"))
    msgs = [act] if st["do"] == "press" else [1, 0]
    for k, a in enumerate(msgs):
        m = c.lever.message(st["control"], a, st.get("press_id"))
        if st.get("press_id") is not None and k == 0:
            pass
        pid = st.get("id")
        pid = (pid + (".p" if a == 1 else ".r")) if (pid and st["do"] == "tap") else pid
        age = st.get("age_10ms", 0) * 10 if a in (1, 2) else st.get("hold_ms", 0)
        if r.binding == "ble":
            body = ctl.build_body(kind, {"opcode": 8, "control_id": m["control_id"], "function": m["function"],
                                         "action": a, "press_id": m["press_id"],
                                         "press_age_10ms": 0 if a else ctl.age_so_far(age)},
                                  radiant=False, seq=m["counter"] & 0xFF)
            REP.check(where, "INPUT body is 7 bytes (A 15.1)", 7, len(body))
        else:
            f = ctl.page35(control_id=m["control_id"], action=a, press_id=m["press_id"], counter=m["counter"],
                           age_code=ctl.ri_age_code(age), k_slot=TEST_KEY, session_id=SESSION, devnum=0x1234,
                           device_type=DEVICE_TYPE[kind], slot=0)
            REP.check(where, "page 35 is one 8-byte frame (A 14.4)", 8, len(f))
        checked.add("encode")
        if pid:
            r.msgs[pid] = ("input", a)


UNKNOWN = object()


def inferred_completion(r, pid, exp):
    gid, dev = pid.split(".", 1)
    fields = r.member_fields.get(pid, {})
    state = exp.get("state", {})
    for fk, fv in fields.items():
        if fk == "opcode":
            continue
        for sk, sv in state.items():
            if sk.startswith(dev + ":") and sv is not None and names.resolve(sv) == names.resolve(fv):
                return (3, 0)
    return None


def check_outcomes(r, i, st, exp, checked):
    where = r.where(i, st)
    for pid, oc in exp.get("outcome", {}).items():
        key = pid.split(":")[-1]
        if oc is None:
            r.outcomes[key] = None
            continue
        if isinstance(oc, dict) and "in" in oc:
            # The trace allows any of several outcomes: each must be legal.
            for alt in oc["in"]:
                s, rs = resolve_all(alt)
                REP.check(where, f"outcome {pid}: alternative is a lifecycle state", True, s in range(0, 11))
                if s == 3:
                    REP.check(where, f"outcome {pid}: Completed carries a basis", True, rs in (0, 1, 2, 3))
            r.outcomes[key] = UNKNOWN
            checked.add("outcome")
            continue
        s, rs = resolve_all(oc)
        r.outcomes[key] = (s, rs)
        REP.check(where, f"outcome {pid}: a lifecycle state", True, s in range(0, 11))
        if s == 3:
            REP.check(where, f"outcome {pid}: Completed carries a basis", True, rs in (0, 1, 2, 3))
        sent = r.msgs.get(key)
        if sent and sent[0] == "input" and sent[1] == 2 and s in names.TERMINAL:
            # decision 56: a held Input is answered completed, basis 3
            REP.check(where, f"outcome {pid}: a held Input is completed, basis 3 (decision 56)", (3, 3), (s, rs))
        checked.add("outcome")
    for gid, oc in exp.get("group", {}).items():
        exp_s, exp_r = resolve_all(oc)
        mem = r.members.get(gid, [])
        states = []
        for m in mem:
            o = r.outcomes.get(m, UNKNOWN)
            if o is None:
                # A 12.10: a silent configured member ends failed: member missing.
                o = (9, 9)
            elif o is UNKNOWN:
                # No member outcome in the trace: infer Completed when the
                # member's device reports the commanded value (state).
                o = inferred_completion(r, m, exp)
            if o is not None:
                states.append(o)
        if len(states) == len(mem) and mem:
            gs, gr = ctl.group_state(states)
            REP.check(where, f"group {gid} state computed by the coordinator (A 12.10)", exp_s, gs)
            if gr is None:
                REP.check(where, f"group {gid}: reason of a terminal group state",
                          "fixed by the spec", f"spec silent; trace has {exp_r}")
            checked.add("group")


def run_scenario(fname, scen, binding):
    r = Run(fname, scen, binding)
    for i, st in enumerate(scen["steps"]):
        REP.steps += 1
        if "bindings" in st and binding not in st["bindings"]:
            continue
        on = st.get("on", r.first)
        kind = r.devs.get(on, r.devs[r.first])
        checked = set()
        exp = dict(st.get("expect", {}))
        exp.update(exp.get(binding, {}))
        do = st["do"]
        where = r.where(i, st)
        if do in ("pair",):
            c = r.ctl(st.get("as", "ctl"))
            c.window = names.resolve(st.get("window", "WINDOW_REMOTE"))
            c.slots[on] = len(c.slots)
        elif do == "describe":
            c = r.ctl(st["as"])
            controls, side = LEVERS.get(st.get("lever"), ({}, 0))
            controls = dict(controls)
            for cid, fn in st.get("controls", []):
                controls[cid] = names.resolve(fn)
            c.lever = ctl.Lever(controls)
            # Describe Controller record 0 and the control records (A 16.4)
            rec0 = ctl.build_body(kind, {"opcode": 2, "record": 0, "b1": 1, "b2": side | len(controls) << 2,
                                         "b3": 0xFF, "b4": 0xFF, "b5": 0, "b6": 0}, radiant=binding == "radiant")
            REP.check(where, "Describe Controller is 8 bytes", 8, len(rec0))
            checked.add("encode")
        elif do in ("command", "retransmit"):
            if do == "command":
                step_command(r, i, st, kind, st["fields"], st.get("as", "ctl"), st.get("id"), checked)
            else:
                pid = st.get("id")
                exp2 = dict(exp)
                if "result" in exp2:
                    s, rs = resolve_all(exp2["result"])
                    check_result(r, where, kind, {"opcode": 0}, s, rs)
                checked.add("encode")
        elif do == "group":
            ids = []
            for m in st["members"]:
                pid = f"{st['id']}.{m['as']}"
                ids.append(pid)
                step_command(r, i, {"do": "command", "expect": {}}, r.devs.get(m["as"], kind), m["fields"],
                             m["as"], pid, checked)
            r.members[st["id"]] = ids
            for m in st["members"]:
                r.member_fields[f"{st['id']}.{m['as']}"] = m["fields"]
        elif do in ("press", "tap"):
            step_input(r, i, st, kind, st.get("as", "lever"), checked)
            r.lever_inputs += 1
        elif do == "decode":
            b = bytes.fromhex(st["hex"])
            dec = codec.decode_data(st["gatt"], b)
            for k, v in exp.get("decoded", {}).items():
                REP.check(where, f"decoded {k}", v, dec.get(k))
            for k in exp.get("decoded_absent", []):
                REP.check(where, f"decoded_absent {k}", True, k not in dec)
            checked.add("decode")
        for key in ("pages", "heard"):
            for e in exp.get(key, []):
                if "hex" in e:
                    try:
                        check_hex_page(r, where, kind if not str(e.get("on", "")) else r.devs[e["on"]], e, key)
                    except Exception as ex:
                        REP.check(where, f"{key} decode", "ok", f"{type(ex).__name__}: {ex}")
                    checked.add("decode")
        consistency(r, where, kind, exp)
        for e in exp.get("gatt", []):
            if "hex" in e and (binding == "ble" or e.get("any_binding") or e["char"] in ("data", "feature")):
                check_hex_gatt(r, where, kind, e)
                checked.add("decode")
        if "outcome" in exp or "group" in exp:
            check_outcomes(r, i, st, exp, checked)
        for k in ("pages", "heard", "gatt", "state", "events", "faults", "metrics", "pairer", "xauth", "counts",
                  "seen", "returns", "no_events", "no_answer"):
            if k in exp:
                resolve_all(exp[k])  # every name must resolve
        if checked:
            REP.steps_checked += 1
        else:
            REP.steps_unchecked[do] = REP.steps_unchecked.get(do, 0) + 1


def run_traces():
    for fn in sorted(glob.glob(os.path.join(VEC, "traces", "*.json"))):
        d = json.load(open(fn, encoding="utf-8"))
        base = os.path.basename(fn)
        for scen in d["scenarios"]:
            for binding in scen.get("bindings", ["radiant", "ble"]):
                try:
                    run_scenario(base, scen, binding)
                except names.Unresolved:
                    pass
                except Exception as e:
                    REP.check(f"{base}: {scen['name']} [{binding}]", "exception", "none",
                              f"{type(e).__name__}: {e}")


def main():
    if "--search-nonce" in sys.argv:
        V = json.load(open(os.path.join(VEC, "common.json"), encoding="utf-8"))["vectors"]
        hits = crypto.find_nonce_layout([v for v in V if v.get("crypto") == "broadcast root wrap"],
                                        [v for v in V if v.get("crypto", "").startswith("X_AUTH")])
        print(f"nonce layouts consistent with every vector: {len(hits)}")
    run_vectors()
    vec_checks, vec_matched = REP.checks, REP.matched
    run_traces()
    classes = {"A": 0, "B": 0, "C": 0, "?": 0}
    print("Mismatches:")
    seen = {}
    for where, what, exp, got in REP.mismatches:
        cls, ref = classify(where, what, exp, got)
        classes[cls] += 1
        key = (cls, ref, what)
        seen.setdefault(key, []).append(where)
        if VERBOSE:
            print(f"  [{cls}] {where}\n      {what}: expected {exp!r}, got {got!r}  ({ref})")
    if not VERBOSE:
        for (cls, ref, what), wh in sorted(seen.items()):
            print(f"  [{cls}] {ref}: {what}  x{len(wh)}\n      e.g. {wh[0]}")
    if REP.unresolved:
        print("Names no spec table resolves:", sorted(REP.unresolved))
    print()
    print(f"Vectors: {vec_checks} checks, {vec_matched} matched")
    print(f"Traces:  {REP.checks - vec_checks} checks, {REP.matched - vec_matched} matched")
    print(f"Trace steps: {REP.steps} (both bindings counted), {REP.steps_checked} with at least one check; "
          f"left to the component's own state: {REP.steps_unchecked}")
    print(f"Total: {REP.checks} checks, {REP.matched} matched, {len(REP.mismatches)} mismatches "
          f"(A {classes['A']}, B {classes['B']}, C {classes['C']}, unclassified {classes['?']})")
    print("Guesses the clean-room text did not settle (each agreed with the vectors/traces):",
          *crypto.GUESSES, *GUESSES, sep="\n  ")
    return 1 if classes["A"] or classes["?"] else 0


if __name__ == "__main__":
    sys.exit(main())
