#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate the C inputs of the frozen-vector tests from vector set 1.

    python tools/gen_provenance_c_vectors.py            write the header
    python tools/gen_provenance_c_vectors.py --check    exit 1 if it is stale

Reads tools/vectors/provenance/set1/*.json (refusing a file that no longer
matches set1/FROZEN) and writes radiant/tests/prov_set1_vectors.h, which
radiant/tests/prov_set1_runner.c replays through the C device core
(provenance package 5c). Nothing in the header is typed by hand: every byte
comes from the JSON, or is computed from it with the codec
(tools/ant_provenance.py), such as a key's X || Y.

What the JSON does not hold, the C harness needs in one place: WHEN the
device signed. A scripted scenario lists events and expected outputs; the
signing instants follow from 12.1.8 rule 3 (latch, then wait at most
min(U, 1 s) for the covering update), which is the latch glue's (package
6b), not the core's. So this generator replays each scenario through the
reference harness (gen_provenance_vectors.run_script's dispatch, copied
below and checked against the frozen `expect` before anything is written)
and records each signature: its instant, the manifest signed and the
number of signatures that failed first (`fails`, the vector's
fail_next_signature). The C harness hands the core that manifest at that
instant and injects `fails` real signature failures into the backend, so
the counter values they consume and the retry that answers the request are
the core's own (ruling R83); everything the core then does - frames,
toggles, counters, statuses, holds, calls - is compared with the frozen
bytes.

Times: the vectors count 32,768 Hz hardware ticks; the core takes
milliseconds, ms = at * 1000 // 32768 (set1/README.md).
"""

from __future__ import annotations

import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_model as model  # noqa: E402
import gen_provenance_vectors as gen  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(REPO, "radiant", "tests", "prov_set1_vectors.h")
OUT_REL = "radiant/tests/prov_set1_vectors.h"

# Event ops (prov_set1_runner.c).
OPS = ["RX", "OFFER", "SIGN", "CLOSE_ACCEPT", "SUBMIT_CLOSE", "NOTICE",
       "CKPT", "DUP", "RELEASE", "END_OPEN", "ADVANCE"]
# Session-layer calls the core makes (or the harness sees refused).
CALLS = ["SESSION_OPENED", "FIRST_PASS_DONE", "SESSION_CTL",
         "CLOSE_EXPIRED", "CKPT_REFUSED", "DUP_REFUSED"]
# 12.3.8 classes of a queued notice (radiant_sec_prov_page_class), plus the
# start notice, which has its own entry point (R58).
NOTICE_CLASS = {"echo": 0, "final": 0, "state": 1, "t_change": 1,
                "terminal": 1, "start": 2}
NONE = 0xFFFFFFFF


def ms(at: int) -> int:
    return at * 1000 // 32768


def load(name: str) -> dict:
    path = os.path.join(gen.OUT_DIR, name)
    text = gen.read_text(path)
    want = gen.frozen_digests().get(name)
    if want is None or gen.digest(text) != want:
        raise SystemExit("%s does not match set1/FROZEN: refusing to generate "
                         "from it" % name)
    return json.loads(text)


# ── Output helpers ─────────────────────────────────────────────────────────


class Pool:
    """One scenario's bytes; events refer to them by offset."""

    def __init__(self):
        self.b = bytearray()

    def add(self, data: bytes) -> int:
        off = len(self.b)
        self.b += bytes(data)
        return off


def c_bytes(name: str, data: bytes, static=True) -> str:
    out = ["%sconst uint8_t %s[%d] PV1_UNUSED = {" % (
        "static " if static else "", name, max(len(data), 1))]
    data = bytes(data) or b"\x00"
    for i in range(0, len(data), 12):
        out.append("\t" + " ".join("0x%02x," % x for x in data[i:i + 12]))
    out.append("};")
    return "\n".join(out)


def ident(s: str) -> str:
    return "".join(c if c.isalnum() else "_" for c in s)


def h(x: str) -> bytes:
    return bytes.fromhex(x)


# ── Scripted scenarios: the reference dispatch, with the signing recorded ──


def replay(vec: dict):
    """Run `vec` through the model exactly as gen_provenance_vectors.
    run_script() does, recording every signature. Returns (outputs, signs)
    where signs is a list of (event index, before-the-event, at, manifest,
    failed counter values consumed)."""
    params = model.ModelParams(**vec["params"])
    hooks = gen.ScriptedSessions(vec["admission"], vec["ephemeral"])
    sib = vec.get("sibling", True)
    dev = model.Device(gen.identity(gen.SIBLING if sib else pv.NO_SIBLING),
                       gen.state_from_obj(vec["state"]),
                       update_period=vec["update_period"], params=params,
                       hooks=hooks)
    tr = dev.transport
    signs = []
    cur = {"i": -1, "adv": 0}
    adv = dev.advance

    def advance(at):
        cur["adv"] += 1
        try:
            adv(at)
        finally:
            cur["adv"] -= 1

    dev.advance = advance
    signer = dev.signer
    plain, opening = signer.sign_plain, signer.sign_open

    def record(st, fails):
        signs.append((cur["i"], cur["adv"] > 0, dev.now,
                      st.manifest.encode(), fails))

    def sign_plain(latched, nonce):
        fails = signer.fail_next
        st = plain(latched, nonce)
        record(st, fails)
        return st

    def sign_open(*a, **kw):
        fails = signer.fail_next
        out = opening(*a, **kw)
        record(out[0], fails)
        return out

    signer.sign_plain, signer.sign_open = sign_plain, sign_open
    # dev.now is the instant a deadline ran inside advance(); outside it,
    # the event's own instant (every event advances to it first).
    offers = []
    for i, ev in enumerate(vec["events"]):
        cur["i"] = i
        at, op = ev["at"], ev["op"]
        if op == "rx":
            dev.receive(bytes.fromhex(ev["frame"]), at)
            continue
        if op == "offer":
            page = dev.claim(at)
            dev.sent(ev.get("ok", True), at)
            offers.append([at, None if page is None else page.hex()])
            continue
        if op == "update":
            dev.update(at, ev["value"], ev["dt"], ev.get("end"))
            continue
        if op == "transmit":
            dev.transmit(at)
            continue
        if op == "change":
            dev.change(at, **ev["fields"])
            continue
        if op == "calibrate":
            dev.calibrate(at, ev["method"], over_air=ev["over_air"],
                          persisted=ev.get("persisted", True))
            continue
        if op == "dev_norm":
            dev.dev_norm(at, ev["value"])
            continue
        if op == "fail_next_signature":
            dev.signer.fail_next += 1
            continue
        dev.advance(at)
        if op == "sessions_open":
            hooks.open = ev["value"]
        elif op == "close_accept":
            tr.close_accepted(ev["slot"], at)
            hooks.states[ev["slot"]] = "closing"
        elif op == "submit_close":
            tr.submit_close(ev["slot"], bytes.fromhex(ev["object"]), at)
            hooks.states[ev["slot"]] = "held"
        elif op == "queue_notice":
            tr.queue_notice(ev["slot"], ev["kind"], bytes.fromhex(ev["page"]),
                            at)
        elif op == "queue_checkpoint":
            if not tr.queue_checkpoint(ev["slot"], bytes.fromhex(ev["page"]),
                                       at):
                hooks.calls.append([at, "checkpoint_refused", ev["slot"]])
        elif op == "queue_duplicate":
            if not tr.queue_duplicate_reply(
                    ev["slot"], [bytes.fromhex(p) for p in ev["pages"]], at):
                hooks.calls.append([at, "duplicate_refused", ev["slot"]])
        elif op == "release":
            tr.release_slot(ev["slot"], at)
            hooks.states[ev["slot"]] = "free"
        elif op == "end_open":
            tr.end_open(ev["slot"], at)
            hooks.states[ev["slot"]] = "free"
        elif op == "advance":
            pass
        else:
            raise ValueError("unknown script op %r" % op)
    out = {"offers": offers, "calls": hooks.calls,
           "latched": [gen.latched_obj(dev.latched[n])
                       for n in sorted(dev.latched)]}
    return out, signs


def scenario_c(vec: dict, idx: int, keys: dict) -> tuple:
    """(C text, struct initialiser) for one scripted scenario."""
    out, signs = replay(vec)
    if out != vec["expect"]:
        raise SystemExit("%s: the reference dispatch no longer reproduces the "
                         "frozen expect" % vec["name"])
    sym = "pv1_sc%d" % idx
    pool = Pool()
    evs = []
    # Signatures go before the event whose advance() made them (a deadline
    # at or before that event), or after the event that made them.
    pre, post = {}, {}
    for (i, before, at, man, fails) in signs:
        (pre if before else post).setdefault(i, []).append((at, man, fails))
    # A close's opaque object (12.1.11 layout): its manifest and tail are
    # what the session layer accepted.
    submits = {}
    for i, ev in enumerate(vec["events"]):
        if ev["op"] == "submit_close":
            submits.setdefault(ev["slot"], []).append(h(ev["object"]))
    pending_close = {s: list(v) for s, v in submits.items()}
    offers = iter(vec["expect"]["offers"])

    def sign_ev(at, man, fails):
        evs.append((ms(at), "SIGN", 0, fails, 0, pool.add(man)))

    for i, ev in enumerate(vec["events"]):
        for item in pre.get(i, []):
            sign_ev(*item)
        at, op = ev["at"], ev["op"]
        t = ms(at)
        if op == "rx":
            evs.append((t, "RX", 0, 0, 0, pool.add(h(ev["frame"]))))
        elif op == "offer":
            o_at, page = next(offers)
            assert o_at == at
            ref = NONE if page is None else pool.add(h(page))
            evs.append((t, "OFFER", 0, 1 if ev.get("ok", True) else 0, 0,
                        ref))
        elif op == "close_accept":
            obj = pending_close[ev["slot"]][0]
            evs.append((t, "CLOSE_ACCEPT", ev["slot"], 0, 0, pool.add(obj)))
        elif op == "submit_close":
            obj = pending_close[ev["slot"]].pop(0)
            evs.append((t, "SUBMIT_CLOSE", ev["slot"], 0, 0, pool.add(obj)))
        elif op == "queue_notice":
            kind = ev["kind"]
            copies = {"echo": vec["params"]["echo_repeats"],
                      "final": vec["params"]["final_repeats"]}.get(
                          kind, vec["params"]["notice_repeats"])
            evs.append((t, "NOTICE", ev["slot"], NOTICE_CLASS[kind], copies,
                        pool.add(h(ev["page"]))))
        elif op == "queue_checkpoint":
            evs.append((t, "CKPT", ev["slot"], 0, 0, pool.add(h(ev["page"]))))
        elif op == "queue_duplicate":
            pages = b"".join(h(p) for p in ev["pages"])
            evs.append((t, "DUP", ev["slot"], len(ev["pages"]), 1,
                        pool.add(pages)))
        elif op == "release":
            evs.append((t, "RELEASE", ev["slot"], 0, 0, 0))
        elif op == "end_open":
            evs.append((t, "END_OPEN", ev["slot"], 0, 0, 0))
        elif op == "advance":
            evs.append((t, "ADVANCE", 0, 0, 0, 0))
        # update, transmit, change, calibrate, dev_norm, sessions_open and
        # fail_next_signature act through the latch (package 6b): their
        # effect on the core is the manifest and counters of the SIGN
        # events recorded above.
        for item in post.get(i, []):
            sign_ev(*item)
    # Expected session-layer calls (the latch's are package 6b's).
    calls = []
    latch_calls = 0
    for c in vec["expect"]["calls"]:
        at, kind = c[0], c[1]
        if kind == "latch":
            latch_calls += 1
            continue
        if kind == "session_opened":
            slot, t_code, oh, kd, kv = c[2]
            ref = pool.add(bytes([t_code]) + h(oh) + h(kd) + h(kv))
            calls.append((ms(at), "SESSION_OPENED", slot, ref))
        elif kind == "first_pass_done":
            calls.append((ms(at), "FIRST_PASS_DONE", c[2], 0))
        elif kind == "session_ctl":
            calls.append((ms(at), "SESSION_CTL", 0, pool.add(h(c[2]))))
        elif kind == "close_expired":
            calls.append((ms(at), "CLOSE_EXPIRED", c[2], 0))
        elif kind == "checkpoint_refused":
            calls.append((ms(at), "CKPT_REFUSED", c[2], 0))
        elif kind == "duplicate_refused":
            calls.append((ms(at), "DUP_REFUSED", c[2], 0))
        else:
            raise SystemExit("%s: unknown call %r" % (vec["name"], kind))
    eph = b"".join(bytes.fromhex(keys[n]["private"]) for n in vec["ephemeral"])
    p = vec["params"]
    text = [c_bytes(sym + "_data", bytes(pool.b)),
            "static const struct pv1_ev %s_ev[%d] PV1_UNUSED = {" % (sym, len(evs))]
    for (t, op, slot, a1, a2, ref) in evs:
        text.append("\t{ %du, PV1_%s, %d, %d, %d, 0x%08xu }," %
                    (t, op, slot, a1, a2, ref))
    text.append("};")
    if calls:
        text.append("static const struct pv1_call %s_calls[%d] PV1_UNUSED = {" %
                    (sym, len(calls)))
        for (t, kind, slot, ref) in calls:
            text.append("\t{ %du, PV1_CALL_%s, %d, 0x%08xu }," %
                        (t, kind, slot, ref))
        text.append("};")
    text.append(c_bytes(sym + "_eph", eph))
    init = ("\t{ \"%s\", %s_ev, %d, %s, %d, %s_data, %s_eph, %d,\n"
            "\t  { %du, %du, %du, %du, %du, %du, %du, %du, %du, %du, %du, "
            "%du, %du },\n"
            "\t  %d, %d, %d, %d, %d, %d, %d },"
            % (vec["name"], sym, len(evs),
               (sym + "_calls") if calls else "NULL", len(calls), sym, sym,
               len(vec["ephemeral"]),
               ms(p["hold"]), ms(p["hold_cap"]), ms(p["close_hold"]),
               ms(p["partial_timeout"]), ms(p["ignore_window"]),
               p["bucket_burst"], p["bucket_refill_per_s"],
               ms(p["sign_window"]), ms(p["open_window"]),
               ms(p["status_interval"]), ms(p["dup_reply_interval"]),
               p["resend_cap"], p["keepalives_per_s"],
               vec["admission"]["floor_t_code"], vec["admission"]["budget16"],
               1 if vec.get("sibling", True) else 0, latch_calls,
               len(vec["expect"]["latched"]),
               sum(1 for e in vec["events"] if e["op"] == "update"),
               len(vec["expect"]["offers"])))
    return "\n".join(text), init


# ── objects.json ───────────────────────────────────────────────────────────

MAC_TYPES = {"CheckpointInput": 0, "StateInput": 1, "TChangeInput": 2,
             "EchoInput": 3, "FinalInput": 4, "ControlInput": 5}


def mac_args(typ: str, inp: bytes) -> list:
    """The C call's arguments, decoded from the MAC input bytes (12.1.9)."""
    u32 = lambda o: int.from_bytes(inp[o:o + 4], "little")  # noqa: E731
    u16 = lambda o: int.from_bytes(inp[o:o + 2], "little")  # noqa: E731
    if typ == "ControlInput":           # dom 06 sub_op slot T counter
        return [inp[2], inp[3], inp[4], u32(5), 0, 0, 0]
    slot = inp[3]
    if typ == "CheckpointInput":        # tick T acc epoch
        return [slot, u32(4), inp[8], u32(9), u16(13), 0, 0]
    if typ == "StateInput":             # eff_tick epoch
        return [slot, u32(4), u16(8), 0, 0, 0, 0]
    if typ == "TChangeInput":           # eff_tick granted refused end ctr
        return [slot, u32(4), inp[8], inp[9], inp[10], u32(11), 0]
    if typ == "EchoInput":              # counter device_time
        return [slot, u32(4), u32(8), 0, 0, 0, 0]
    if typ == "FinalInput":             # counter device_time acc epoch
        return [slot, u32(4), u32(8), u32(12), u16(16), 0, 0]
    raise SystemExit("unknown MAC input %s" % typ)


def objects_c(o: dict, labels: dict) -> str:
    keys = o["keys"]
    out = []
    lab = b"".join(h(labels["labels"][n]["hex"]) for n in (
        "label_cert", "label_batch", "label_stmt", "label_stmt_neg",
        "label_close", "label_close_neg", "label_revoke", "label_kdf",
        "label_rekey", "label_rollover"))
    out.append(c_bytes("pv1_labels", lab))
    names = list(keys)
    out.append("#define PV1_NKEYS %d" % len(names))
    out.append("static const struct pv1_key pv1_keys[PV1_NKEYS] PV1_UNUSED = {")
    for n in names:
        d = int(keys[n]["private"], 16)
        assert pv.compressed_of(d).hex() == keys[n]["public"]
        out.append("\t{ \"%s\", {%s}, {%s}, {%s}, {%s} }," % (
            n, ",".join("0x%02x" % x for x in h(keys[n]["private"])),
            ",".join("0x%02x" % x for x in h(keys[n]["public"])),
            ",".join("0x%02x" % x for x in pv.raw_of(d)),
            ",".join("0x%02x" % x for x in h(keys[n]["key_id"]))))
    out.append("};")
    idx = {n: i for i, n in enumerate(names)}
    for n in ("root", "batch", "device", "device-ephemeral-0",
              "verifier-ephemeral-0"):
        out.append("#define PV1_KEY_%s %d" % (ident(n).upper(), idx[n]))
    ident_ = o["identity"]
    out.append("#define PV1_BOOT_COUNTER %du" % ident_["boot_counter"])
    out.append(c_bytes("pv1_serving", h(ident_["serving"])))
    out.append(c_bytes("pv1_sibling", h(ident_["sibling"])))
    out.append(c_bytes("pv1_batch_cert", h(o["batch"]["cert"])))
    out.append(c_bytes("pv1_batch_tbs", h(o["batch"]["tbs"])))
    out.append(c_bytes("pv1_batch_hash", h(o["batch"]["batch_hash"])))
    c = o["certificate"]
    out.append(c_bytes("pv1_cert", h(c["cert"])))
    out.append(c_bytes("pv1_cert_tbs", h(c["tbs"])))
    out.append(c_bytes("pv1_cert_hash", h(c["cert_hash"])))
    out.append(c_bytes("pv1_key_fingerprint", h(c["key_fingerprint"])))
    st = o["statements"]
    for n in ("plain", "plain_negative", "open", "close", "close_negative"):
        s = st[n]
        out.append(c_bytes("pv1_%s_manifest" % n, h(s["manifest"]["hex"])))
        out.append(c_bytes("pv1_%s_tbs" % n, h(s["tbs"])))
        out.append(c_bytes("pv1_%s_object" % n, h(s["object"])))
    out.append(c_bytes("pv1_nonce", h(st["plain"]["inputs"]["nonce"])))
    out.append(c_bytes("pv1_plain_statement_hash",
                       h(st["plain"]["statement_hash"])))
    op = st["open"]
    assert op["inputs"]["device_ephemeral"] == "device-ephemeral-0"
    for n in ("open_hash", "malleated_signature", "z", "prk", "okm", "k_d2v",
              "k_v2d"):
        out.append(c_bytes("pv1_open_%s" % n, h(op[n])))
    out.append(c_bytes("pv1_open_verifier_xy",
                       h(op["inputs"]["verifier_pub_xy"])))
    out.append(c_bytes("pv1_open_context", h(op["inputs"]["context_hash"])))
    out.append("#define PV1_OPEN_SLOT %d" % op["inputs"]["slot"])
    out.append("#define PV1_OPEN_T %d" % op["inputs"]["t_code"])
    for n in ("close", "close_negative"):
        assert st[n]["inputs"]["open_hash"] == op["open_hash"]
        out.append(c_bytes("pv1_%s_tail" % n, h(st[n]["inputs"]["close_tail"])))
    macs = o["mac"]
    out.append("#define PV1_NMACS %d" % len(macs))
    out.append("static const struct pv1_mac pv1_macs[PV1_NMACS] PV1_UNUSED = {")
    for m in macs:
        inp = h(m["input"])
        assert h(m["tag"])[:4] == h(m["ant_tag"])
        args = mac_args(m["type"], inp)
        out.append("\t{ %d, %d, { %s }, {%s} }," % (
            MAC_TYPES[m["type"]], 1 if m["key"] == "k_v2d" else 0,
            ", ".join("%du" % a for a in args),
            ",".join("0x%02x" % x for x in h(m["tag"]))))
    out.append("};")
    for n, frames in o["requests"].items():
        out.append(c_bytes("pv1_req_%s" % ident(n), b"".join(h(f) for f in frames)))
        out.append("#define PV1_REQ_%s_N %d" % (ident(n).upper(), len(frames)))
    for n, frames in o["responses"].items():
        out.append(c_bytes("pv1_resp_%s" % ident(n), b"".join(h(f) for f in frames)))
        out.append("#define PV1_RESP_%s_N %d" % (ident(n).upper(), len(frames)))
    return "\n".join(out)


# ── schedules.json ─────────────────────────────────────────────────────────


def schedules_c(s: dict) -> str:
    out = []
    fec = s["fec"]
    inp = fec["inputs"]
    out.append("#define PV1_FEC_MESSAGES %du" % inp["messages"])
    out.append("#define PV1_FEC_COMMAND_EVERY %du" % inp["command_every"])
    out.append("#define PV1_FEC_COMMON_GROUP %du" % inp["common_group"])
    out.append("#define PV1_FEC_ATTACHED %d" % (1 if inp["attached"] else 0))
    assert inp["provenance_pending"] == "always"
    out.append("#define PV1_FEC_CASES %d" % len(fec["cases"]))
    out.append("static const struct pv1_fec_case pv1_fec_cases[PV1_FEC_CASES] PV1_UNUSED = {")
    for c in fec["cases"]:
        assert len(c["pages"]) == inp["messages"]
        out.append("\t{ %du, \"%s\", %du, %du }," % (
            c["step_message"], c["pages"], c["longest_gap_messages"],
            c["step_latency_messages"]))
    out.append("};")
    pw = s["power"]
    assert pw["inputs"]["provenance_pending"] == "always"
    assert not pw["inputs"]["page82"]
    out.append("#define PV1_POWER_SLOTS %du" % pw["inputs"]["slots"])
    out.append("#define PV1_POWER_LONGEST_GAP %du" % pw["longest_gap_slots"])
    out.append("static const char pv1_power_pages[] PV1_UNUSED = \"%s\";" % pw["pages"])
    return "\n".join(out)


# ── energy.json ────────────────────────────────────────────────────────────


def energy_c(d: dict) -> str:
    out = []
    for i, c in enumerate(d["cases"]):
        out.append("static const struct pv1_energy_seg pv1_en%d_seg[%d] PV1_UNUSED = {"
                   % (i, len(c["segments"])))
        for g in c["segments"]:
            out.append("\t{ %du, %du, %du, %du }," % (
                g["count"], g["dt"], g["value"], g.get("gap", 0)))
        out.append("};")
        out.append("static const struct pv1_energy_query pv1_en%d_q[%d] PV1_UNUSED = {"
                   % (i, len(c["queries"])))
        for x, e in c["queries"]:
            out.append("\t{ %du, %du }," % (x, e))
        out.append("};")
    out.append("#define PV1_ENERGY_CASES %d" % len(d["cases"]))
    out.append("static const struct pv1_energy_case pv1_energy_cases[PV1_ENERGY_CASES] "
               "PV1_UNUSED = {")
    for i, c in enumerate(d["cases"]):
        out.append("\t{ \"%s\", pv1_en%d_seg, %d, pv1_en%d_q, %d, %duLL }," % (
            c["name"], i, len(c["segments"]), i, len(c["queries"]),
            c["raw_total"]))
    out.append("};")
    return "\n".join(out)


# ── The header ─────────────────────────────────────────────────────────────

HEAD = """/* SPDX-License-Identifier: Apache-2.0 */
/*
 * prov_set1_vectors.h - provenance vector set 1 for the C harness.
 *
 * GENERATED by tools/gen_provenance_c_vectors.py from
 * tools/vectors/provenance/set1/ (FROZEN). Do not edit; regenerate. CI's
 * generated-drift job runs the generator with --check.
 *
 * Provenance: docs/radiant-provenance-spec.md section 12, through the frozen
 * vectors; included only by radiant/tests/prov_set1_runner.c.
 */

#ifndef PROV_SET1_VECTORS_H_
#define PROV_SET1_VECTORS_H_

#include <stdint.h>
#include <stddef.h>

/* Every table is static; a file that includes this header uses some. */
#define PV1_UNUSED __attribute__((unused))

"""


def build() -> str:
    labels = load("labels.json")
    objects = load("objects.json")
    transport = load("transport.json")
    latch = load("latch.json")
    schedules = load("schedules.json")
    energy = load("energy.json")
    parts = [HEAD]
    parts.append("enum pv1_op {\n%s\n};\n" % "\n".join(
        "\tPV1_%s = %d," % (n, i) for i, n in enumerate(OPS)))
    parts.append("enum pv1_call_kind {\n%s\n};\n" % "\n".join(
        "\tPV1_CALL_%s = %d," % (n, i) for i, n in enumerate(CALLS)))
    parts.append("""#define PV1_NONE 0xFFFFFFFFu

/* One event. RX: ref = the frame. OFFER: a1 = the radio took it; ref = the
 * expected page, PV1_NONE for none. SIGN: a1 = signatures that fail first,
 * injected into the backend (the core retries once, ruling R83); ref = the
 * manifest signed. CLOSE_ACCEPT and
 * SUBMIT_CLOSE: ref = the opaque signed close (manifest || tail || sig).
 * NOTICE: a1 = class (0 echo/final, 1 notice, 2 start notice), a2 = copies.
 * CKPT: ref = the page. DUP: a1 = pages, a2 = copies, ref = the pages. */
struct pv1_ev {
\tuint32_t ms;
\tuint8_t  op;
\tuint8_t  slot;
\tuint8_t  a1;
\tuint8_t  a2;
\tuint32_t ref;
};

/* An expected session-layer call. SESSION_OPENED: ref = T || open_hash ||
 * K_d2v || K_v2d. SESSION_CTL: ref = the frame. */
struct pv1_call {
\tuint32_t ms;
\tuint8_t  kind;
\tuint8_t  slot;
\tuint32_t ref;
};

/* A scenario's `params` (times in ms). */
struct pv1_params {
\tuint32_t hold_ms, hold_cap_ms, close_hold_ms, partial_ms, ignore_ms;
\tuint32_t bucket_burst, bucket_refill;
\tuint32_t sign_window_ms, open_window_ms, status_ms, dup_reply_ms;
\tuint32_t resend_cap, keepalives_per_s;
};

struct pv1_scenario {
\tconst char *name;
\tconst struct pv1_ev *ev;
\tuint16_t nev;
\tconst struct pv1_call *calls;
\tuint16_t ncalls;
\tconst uint8_t *data;
\tconst uint8_t *eph;     /* each accepted open's device-ephemeral key */
\tuint8_t neph;
\tstruct pv1_params p;
\tuint8_t floor_t, budget16, sibling;
\t/* What only the latch glue (package 6b) can check: */
\tuint16_t latch_calls, latched, updates;
\tuint16_t noffers;
};

struct pv1_key {
\tconst char *name;
\tuint8_t priv[32];
\tuint8_t pub_c[33];
\tuint8_t xy[64];
\tuint8_t key_id[8];
};

/* 12.1.9 MAC vector. type: 0 checkpoint, 1 state, 2 t_change, 3 echo,
 * 4 final, 5 control; v2d: keyed with K_v2d. a: the C call's arguments
 * after the key, in order. */
struct pv1_mac {
\tuint8_t  type;
\tuint8_t  v2d;
\tuint32_t a[7];
\tuint8_t  tag[16];
};

/* energy.json: `count` updates of `dt` ticks at `value`, after `gap`
 * uncredited ticks; E(x) in whole joules (or centimetres). */
struct pv1_energy_seg {
\tuint32_t count, dt, value, gap;
};

struct pv1_energy_query {
\tuint64_t x;
\tuint32_t e;
};

struct pv1_energy_case {
\tconst char *name;
\tconst struct pv1_energy_seg *seg;
\tuint8_t nseg;
\tconst struct pv1_energy_query *q;
\tuint8_t nq;
\tuint64_t raw_total;
};

struct pv1_fec_case {
\tuint32_t step_message;
\tconst char *pages;
\tuint32_t longest_gap;
\tuint32_t step_latency;
};
""")
    parts.append("/* ── objects.json, labels.json ── */\n")
    parts.append("#if defined(PV1_WANT_OBJECTS)")
    parts.append(objects_c(objects, labels))
    parts.append("#endif /* PV1_WANT_OBJECTS */")
    parts.append("\n/* ── transport.json, latch.json (scripted scenarios) ── */\n")
    parts.append("#if defined(PV1_WANT_SCRIPTED)")
    inits = []
    i = 0
    for f, doc in (("transport", transport), ("latch", latch)):
        for vec in doc["scenarios"]:
            text, init = scenario_c(vec, i, objects["keys"])
            parts.append("/* %s.json: %s */" % (f, vec["name"]))
            parts.append(text)
            inits.append(init)
            i += 1
    parts.append("#define PV1_NSCENARIOS %d" % len(inits))
    parts.append("#define PV1_NTRANSPORT %d" % len(transport["scenarios"]))
    parts.append("static const struct pv1_scenario pv1_scenarios[PV1_NSCENARIOS] PV1_UNUSED = {")
    parts.extend(inits)
    parts.append("};")
    parts.append("#endif /* PV1_WANT_SCRIPTED */")
    parts.append("\n/* ── schedules.json ── */\n")
    parts.append("#if defined(PV1_WANT_SCHEDULES)")
    parts.append(schedules_c(schedules))
    parts.append("#endif /* PV1_WANT_SCHEDULES */")
    parts.append("\n/* ── energy.json ── */\n")
    parts.append("#if defined(PV1_WANT_ENERGY)")
    parts.append(energy_c(energy))
    parts.append("#endif /* PV1_WANT_ENERGY */")
    parts.append("\n#endif /* PROV_SET1_VECTORS_H_ */\n")
    return "\n".join(parts)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args(argv)
    text = build()
    if args.check:
        if not os.path.exists(OUT) or gen.read_text(OUT) != text:
            print("stale: %s (run python tools/gen_provenance_c_vectors.py)"
                  % OUT_REL)
            return 1
        return 0
    with open(OUT, "wb") as f:
        f.write(text.encode("utf-8"))
    print("wrote %s" % OUT_REL)
    return 0


if __name__ == "__main__":
    sys.exit(main())
