#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate provenance vector set 1 (tools/vectors/provenance/set1/).

    python tools/gen_provenance_vectors.py            write the files
    python tools/gen_provenance_vectors.py --check    exit 1 if any is stale

Vector set 1 (package 4a-model) is what the C device core (package 5) runs
on native_sim through mbedTLS PSA and on hardware: machine-readable JSON,
every byte from the codec (tools/ant_provenance.py) and the device model
(tools/ant_provenance_model.py), fixed development keys and RFC 6979
signatures, so the files are reproducible byte for byte. `--check`
regenerates and compares with line endings normalised.

THE SET IS FROZEN. tools/vectors/provenance/set1/FROZEN lists the SHA-256 of
every file (and of examples.md), and tools/test_provenance_vectors.py fails
when a file no longer matches it. A change to any frozen byte needs the
owner (docs/radiant-provenance-spec.md section 12, "Worked examples").

Scripted scenarios (latch, transport) hold their inputs as an event list and
their expected outputs beside them; `run_script()` below replays a scenario
through the model and is what the frozen-vector test and the C harness
mirror. A provisional value (ADR 0026) that decides a vector's content is in
its `params` (ModelParams) or `inputs`, never implied.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_model as model  # noqa: E402
from dataclasses import replace  # noqa: E402
import radiant_p256 as p256  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(REPO, "tools", "vectors", "provenance", "set1")
EXAMPLES = os.path.join(REPO, "tools", "vectors", "provenance", "examples.md")
FROZEN = os.path.join(OUT_DIR, "FROZEN")
SET = "radiant-provenance-vectors/1"


# ── Keys (published: registered in ant_provenance_devkeys.GENERATORS) ──────


def vector_key(name: str) -> int:
    """A fixed development scalar for the vectors. Never the demo root and
    never trusted: every one is printed in the vectors."""
    digest = p256.sha256(b"RadiANT pv1 vector key: " + name.encode("ascii"))
    return int.from_bytes(digest, "big") % (p256.N - 1) + 1


VECTOR_KEY_NAMES = ("root", "batch", "device", "treadmill-device",
                    "verifier-ephemeral-0", "verifier-ephemeral-1",
                    "device-ephemeral-0", "device-ephemeral-1")


def published_public_keys() -> dict:
    """{compressed public key: name} for every key this generator
    publishes (12.1.3 rule 6)."""
    return {pv.compressed_of(vector_key(n)): "vector " + n
            for n in VECTOR_KEY_NAMES}


# ── The vector device ──────────────────────────────────────────────────────

SERVING = pv.ChannelId(0x2345, 0x0B, 0x05)
SIBLING = pv.ChannelId(0x2345, 0x11, 0x05)
FIRMWARE = pv.FirmwareId(1, 4, 0, 1, 0x26112901)
BOOT_COUNTER = 12
ISSUE_DAY = 9829                  # 2026-11-29


def batch_certificate() -> pv.Certificate:
    root = vector_key("root")
    return pv.Certificate(
        assurance=0, issuer_key_id=pv.key_id(pv.compressed_of(root)),
        manufacturer_id=255, model=0, hw_revision=0, profiles=0b011,
        serial=2, issue_date=ISSUE_DAY, equipment_type=0,
        public_key=pv.compressed_of(vector_key("batch")),
        batch=True).signed_by(root)


def device_certificate(name="device", equipment=pv.CLASS_TRAINER,
                       profiles=0b011) -> pv.Certificate:
    batch = batch_certificate()
    return pv.Certificate(
        assurance=0, issuer_key_id=pv.key_id(batch.public_key),
        manufacturer_id=255, model=0x0102, hw_revision=3, profiles=profiles,
        serial=0x00C0FFEF, issue_date=ISSUE_DAY, equipment_type=equipment,
        public_key=pv.compressed_of(vector_key(name))).signed_by(
            vector_key("batch"))


def identity(sibling=SIBLING) -> model.DeviceIdentity:
    return model.DeviceIdentity(vector_key("device"), device_certificate(),
                                SERVING, sibling, FIRMWARE, BOOT_COUNTER)


def trainer_state(**kw) -> model.MeasurementState:
    """A trainer, internal measured source, positive (vouch 0), auto-zero
    supported and on, calibrated by spindown 3 boots ago, dev_norm 3 with
    threshold 8: the vectors' default measurement state."""
    base = dict(cls=pv.CLASS_TRAINER, source=1, vouch=0,
                auto_zero_supported=1, auto_zero_on=1, cal_method=2,
                calibration=model.Calibration(boots_ago=3), dev_norm=3,
                dev_norm_threshold=8)
    base.update(kw)
    return model.MeasurementState(**base)


def state_to_obj(st: model.MeasurementState) -> dict:
    cal = st.calibration
    return {"cls": st.cls, "source": st.source, "upstream": st.upstream,
            "vouch": st.vouch, "reported_kind": st.reported_kind,
            "left_gain": st.left_gain, "right_gain": st.right_gain,
            "crank_length": st.crank_length,
            "field_status": list(st.field_status),
            "auto_zero_supported": st.auto_zero_supported,
            "auto_zero_on": st.auto_zero_on, "cal_method": st.cal_method,
            "cal_over_air": st.cal_over_air,
            "calibration": None if cal is None else
            {"tick": cal.tick, "boots_ago": cal.boots_ago,
             "persisted": cal.persisted},
            "dev_norm": st.dev_norm,
            "dev_norm_threshold": st.dev_norm_threshold}


def state_from_obj(obj: dict) -> model.MeasurementState:
    obj = dict(obj)
    cal = obj.pop("calibration")
    obj["field_status"] = tuple(obj["field_status"])
    obj["calibration"] = None if cal is None else model.Calibration(**cal)
    return model.MeasurementState(**obj)


# ── The scripted harness (what 4b-device replaces) ─────────────────────────


class ScriptedSessions(model.SessionHooks):
    """A stand-in session layer for transport vectors (package 4b-device
    writes the real one). What a real session layer decides is either an
    explicit input of the script or 12.1.10's admission rule run on explicit
    inputs:

      * admission: the lowest free slot; granted T = max(requested, floor),
        raised to the smallest code whose checkpoint load fits the budget
        (sum over OPENING and OPEN slots of 1 / 2^(c+1) pages per second,
        in sixteenths: 8 >> c); SLOTS_FULL when no slot is free or T code 3
        does not fit. `floor_t_code` and `budget16` are the vector's
        `admission` inputs (provisional, 12.5);
      * the device-ephemeral key of each accepted open, in order (the
        vector's `ephemeral` list);
      * whether a session is open for latch rule 2 (`sessions_open`
        events), and the session's ends (`close_accept`, `submit_close`,
        `release`, `end_open` events).

    It records every call the transport makes; those are part of a vector's
    expected output."""

    def __init__(self, admission, ephemeral):
        self.floor = admission["floor_t_code"]
        self.budget16 = admission["budget16"]
        self.ephemeral = list(ephemeral)
        self.open = False
        self.calls = []
        self.states = {0: "free", 1: "free"}
        self.t_codes = {0: None, 1: None}

    def admit(self, device, req, at):
        load = sum(8 >> self.t_codes[s] for s in (0, 1)
                   if self.states[s] in ("opening", "open"))
        free = [s for s in (0, 1) if self.states[s] == "free"
                and not device.transport.slot_busy(s)]
        granted = max(req.t_code, self.floor)
        while granted < 3 and load + (8 >> granted) > self.budget16:
            granted += 1
        if not free or load + (8 >> granted) > self.budget16:
            return None
        return free[0], granted

    def ephemeral_key(self, device, slot, at):
        return vector_key(self.ephemeral.pop(0))

    def session_opened(self, device, slot, statement, open_hash, keys, req,
                       at):
        self.states[slot] = "opening"
        self.t_codes[slot] = statement.t_code
        self.calls.append([at, "session_opened",
                           [slot, statement.t_code, open_hash.hex(),
                            keys.k_d2v.hex(), keys.k_v2d.hex()]])

    def slot_state(self, device, slot):
        return self.states[slot]

    def session_ctl(self, device, frame, ctl, at):
        self.calls.append([at, "session_ctl", frame.encode().hex()])

    def first_pass_done(self, device, slot, at):
        self.states[slot] = "open"
        self.calls.append([at, "first_pass_done", slot])

    def close_expired(self, device, slot, at):
        self.states[slot] = "free"
        self.calls.append([at, "close_expired", slot])

    def sessions_open(self, device):
        return self.open

    def on_latch(self, device, latched):
        self.calls.append([latched.at, "latch",
                           [latched.tick, latched.energy, latched.rule,
                            latched.settings.epoch,
                            latched.settings.first_affected_tick]])


DEFAULT_ADMISSION = {"floor_t_code": 0, "budget16": 9}   # 0x0B: 2 s, 0.5625


def latched_obj(lt: model.Latched) -> list:
    return [lt.tick, lt.energy, lt.at, lt.rule, lt.vouch,
            lt.settings.encode().hex()]


def run_script(vec: dict) -> dict:
    """Replay one scripted scenario through the model. Returns its outputs:
    `offers` (the page each provenance slot carried, hex or null), `calls`
    (the session-layer calls and refusals, in order) and `latched` (every
    latched boundary). The frozen-vector test compares them with the
    vector."""
    params = model.ModelParams(**vec["params"])
    hooks = ScriptedSessions(vec["admission"], vec["ephemeral"])
    sib = vec.get("sibling", True)
    dev = model.Device(identity(SIBLING if sib else pv.NO_SIBLING),
                       state_from_obj(vec["state"]),
                       update_period=vec["update_period"], params=params,
                       hooks=hooks)
    tr = dev.transport
    offers = []
    for ev in vec["events"]:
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
    return {"offers": offers, "calls": hooks.calls,
            "latched": [latched_obj(dev.latched[n])
                        for n in sorted(dev.latched)]}


# ── Scenario building ──────────────────────────────────────────────────────

S = model.SECOND
TICK = model.TICK
FEC = model.FEC_PERIOD
NONCE = bytes(range(0x30, 0x40))
CONTEXT = bytes(range(0xA0, 0xAF))
# Every provisional device value a set 1 vector depends on is a literal here
# (and in the vector), never a ModelParams default that phase C may move (as
# set 2 pins its policy; phase B audit LOW).
DEFAULT_PARAMS = model.ModelParams(
    hold=30 * S, hold_cap=300 * S, close_hold=300 * S,
    partial_timeout=10 * S, ignore_window=10 * S, bucket_burst=16,
    bucket_refill_per_s=8, sign_window=10 * S, open_window=30 * S,
    resend_cap=4, keepalives_per_s=4, dup_reply_interval=4 * S,
    status_interval=2 * S, notice_repeats=4, echo_repeats=3,
    final_repeats=3)


def seconds_(x):
    return model.seconds(x)


class Script:
    """Builds the event list of one scripted scenario."""

    def __init__(self, name, covers, *, state=None, update_period=FEC,
                 params=DEFAULT_PARAMS, sibling=True):
        self.vec = {"name": name, "covers": covers,
                    "params": params.to_obj(),
                    "state": state_to_obj(state or trainer_state()),
                    "update_period": update_period, "sibling": sibling,
                    "admission": dict(DEFAULT_ADMISSION), "ephemeral": [],
                    "events": []}

    def ev(self, at, op, **kw):
        e = {"at": at, "op": op}
        e.update(kw)
        self.vec["events"].append(e)
        return self

    def rx(self, at, frames):
        for f in frames:
            self.ev(at, "rx", frame=f.hex())
        return self

    def offers(self, start, count, period=FEC, ok=True):
        for i in range(count):
            if ok:
                self.ev(start + i * period, "offer")
            else:
                self.ev(start + i * period, "offer", ok=False)
        return start + count * period

    def updates(self, start_end, count, value, dt=FEC):
        end = start_end
        for _ in range(count):
            self.ev(end, "update", value=value, dt=dt)
            end += dt
        return end - dt

    def build(self) -> dict:
        self.vec["expect"] = run_script(self.vec)
        return self.vec


def f_cert(tid):
    return pv.split_request(pv.OP_GET_CERT, tid, bytes(5))


def f_stmt(tid, nonce=NONCE):
    return pv.split_request(pv.OP_GET_STATEMENT, tid,
                            pv.get_statement_payload(nonce))


def f_resend(tid, kind, toggle, mask, slot=0, h=0):
    return pv.split_request(pv.OP_RESEND, tid,
                            pv.Resend(kind, toggle, slot, mask, h).payload())


def f_open(tid, which=0, t_code=3):
    xy = pv.raw_of(vector_key("verifier-ephemeral-%d" % which))
    return pv.split_request(pv.OP_OPEN_SESSION, tid,
                            pv.OpenSession(xy, t_code, CONTEXT).payload())


def f_ctl(tid, slot, sub_op, counter, tag=b"\x00\x01\x02\x03", t_code=0):
    return pv.split_request(pv.OP_SESSION_CTL, tid, pv.SessionCtl(
        slot, sub_op, t_code, counter & 7, tag).payload())


def raw_frame(*b):
    return bytes(b)


def opaque_close(slot, counter=40, tick=30):
    """A signed close as a session layer would hand it to the transport;
    the transport treats it as opaque bytes."""
    st = trainer_state()
    lt = model.Latched(tick, 1234, tick * TICK, "close", st.cls, st.vouch,
                       st.source, st.upstream, st.record(tick))
    signer = model.Signer(identity())
    signer.counter = counter - 1
    tail = pv.CloseTail(slot, tick * 128 + 5, 3, 4, 0, 0)
    return signer.sign_close(lt, 1234, bytes(range(32)), tail).encode()


def open_slot(s, at, tid, which, slot):
    """An OPEN_SESSION (verifier key `which`) admitted to `slot`, its
    26-frame first pass offered, then its start notice queued and sent;
    returns the count after it."""
    s.vec["ephemeral"].append("device-ephemeral-%d" % slot)
    s.rx(at, f_open(tid, which, 3))
    t = s.offers(at + 50, 26)
    start = bytes([0xF5, 0x90 | (slot << 6), 0x00, 0x00, 1, 2, 3, slot])
    s.ev(t, "queue_notice", slot=slot, kind="start", page=start.hex())
    return s.offers(t, 4)


def transport_scenarios() -> list:
    out = []

    s = Script("probe-resend-stale", [
        "12.3.3 GET_CERT probe answered with the 21-frame certificate",
        "12.3.5 toggle 0 for the first object after boot, frames in order",
        "12.3.6 HOLDING after the last frame",
        "12.3.3 RESEND re-sends exactly the masked frames in index order; "
        "mask bits beyond the frame count are ignored",
        "12.3.5 stale RESEND (other toggle, other kind) answered "
        "NOT_SUPPORTED detail 2",
        "12.3.5 a new GET_CERT is a new object: the toggle flips (P7)"])
    s.rx(0, f_cert(1)).offers(100, 22)
    s.rx(8 * S, f_resend(2, pv.KIND_CERT, 0, (1 << 3) | (1 << 7) | (1 << 29)))
    s.offers(8 * S + 50, 3)
    s.rx(10 * S, f_resend(3, pv.KIND_CERT, 1, 1))
    s.offers(10 * S + 50, 2)
    s.rx(12 * S, f_resend(4, pv.KIND_STATEMENT, 0, 1))
    s.offers(12 * S + 50, 2)
    s.rx(14 * S, f_cert(5)).offers(14 * S + 50, 22)
    out.append(s.build())

    s = Script("resend-cap", [
        "12.3.10 at most 4 RESENDs per object, then RATE_LIMITED (detail "
        "255, P5)",
        "12.3.3 an exact repeat of a RESEND (same transfer id and payload, "
        "after a lost ACK) is ignored and counts once",
        "12.3.3 malformed RESENDs (kind 2, H with kind 0, slot bit with "
        "kind 0, kind 1 H 0 with the slot bit, empty mask, a mask naming no "
        "frame of the object) are NOT_SUPPORTED detail 1 and not counted",
        "12.3.3 R47: a RESEND during the object's first pass is not BUSY; "
        "R45: its named unsent frames are ignored and the sent ones queue "
        "behind the pass"])
    s.rx(0, f_cert(1)).offers(100, 5)
    s.rx(2 * S, f_resend(15, pv.KIND_CERT, 0, (1 << 1) | (1 << 9)))
    s.offers(2 * S + 50, 17)
    t = 8 * S
    for i, payload in enumerate((b"\x80\x01\x00\x00\x00",
                                 b"\x08\x01\x00\x00\x00",
                                 b"\x10\x01\x00\x00\x00",
                                 b"\x50\x01\x00\x00\x00",
                                 b"\x00\x00\x00\x00\x00",
                                 b"\x00\x00\x00\x00\x80")):
        s.rx(t, pv.split_request(pv.OP_RESEND, 8 + i, payload))
        s.offers(t + 50, 1)
        t += 3 * S
    s.rx(t, f_resend(2, pv.KIND_CERT, 0, 1 << 2)).offers(t + 50, 2)
    t += 3 * S
    s.rx(t, f_resend(2, pv.KIND_CERT, 0, 1 << 2)).offers(t + 50, 2)
    t += 3 * S
    for tid in (3, 4):
        s.rx(t, f_resend(tid, pv.KIND_CERT, 0, 1 << tid)).offers(t + 50, 2)
        t += 3 * S
    s.rx(t, f_resend(5, pv.KIND_CERT, 0, 1 << 5)).offers(t + 50, 2)
    out.append(s.build())

    s = Script("reassembly", [
        "12.3.2 the op and transfer id repeat in every frame: interleaved "
        "requesters are not merged; a frame of another (op, transfer id) "
        "while the buffer is open gets BUSY at that frame (R40)",
        "12.3.4 duplicate frames are accepted (idempotent reassembly)",
        "12.3.4 only a frame with index 0 opens the buffer",
        "12.3.4 a partial request is dropped 10 s after its first frame; a "
        "duplicate does not restart the timer",
        "12.3.4 after completion the same (op, transfer id) is ignored for "
        "10 s; a late repeat of the final frame creates nothing",
        "12.3.4 one-frame requests never use the buffer (a RESEND is served "
        "while it is open)"])
    st, op = f_stmt(2), f_open(3)
    s.rx(0, [st[1]])
    s.rx(10, [st[0]]).rx(20, [op[0]]).rx(30, [st[0]])
    s.rx(50, st[1:])
    s.offers(S, 22)
    s.rx(8 * S, st)
    s.offers(8 * S + 50, 2)
    a2 = f_stmt(10, bytes(range(3, 19)))
    s.rx(12 * S, [a2[0]])
    s.rx(12 * S + 10, f_resend(11, pv.KIND_STATEMENT, 0, 1 << 19))
    s.offers(12 * S + 50, 2)
    a, b = f_stmt(4, bytes(16)), f_stmt(5, bytes(range(16)))
    s.rx(23 * S, [a[0]]).rx(32 * S, [a[0], a[1]])
    s.rx(33 * S - 100, [b[0]])
    s.rx(33 * S, b)
    s.offers(33 * S + 50, 24)
    s.rx(45 * S, [st[3]])
    s.offers(45 * S + 50, 2)
    out.append(s.build())

    s = Script("statement-windows-preempt", [
        "12.3.3 GET_STATEMENT: 20-frame plain statement under label_stmt, "
        "manifest as of the last latched tick (12.1.8 rule 3)",
        "12.3.6 a new request pre-empts HOLDING at once; a RESEND for the "
        "dropped object gets NOT_SUPPORTED detail 2",
        "12.3.6 BUSY while SENDING; a refused request leaves the object",
        "12.3.10 one signature per 10 s: RATE_LIMITED with the seconds left",
        "12.1.5 statement counters 1 and 2 in this boot"])
    s.updates(FEC, 40, 220)
    s.rx(10 * S + 100, f_cert(1)).offers(10 * S + 200, 21)
    s.rx(16 * S + 100, f_stmt(2))
    s.offers(16 * S + 200, 4)
    s.rx(17 * S + 100, f_cert(3))
    s.offers(17 * S + 200, 18)
    s.rx(22 * S + 100, f_resend(4, pv.KIND_CERT, 0, 1))
    s.offers(22 * S + 200, 2)
    s.rx(24 * S + 100, f_stmt(5, bytes(range(1, 17))))
    s.offers(24 * S + 200, 2)
    s.rx(27 * S, f_stmt(6, bytes(range(2, 18))))
    s.offers(27 * S + 100, 22)
    out.append(s.build())

    s = Script("refusals-status-bucket", [
        "12.3.3 op 0 and ops 6..15 answered NOT_SUPPORTED detail 0, no "
        "other effect",
        "12.3.3 a non-zero reserved byte answered NOT_SUPPORTED detail 1",
        "12.3.2 a count that is not the op's, or an index not below the "
        "count, is malformed (detail 1, R5)",
        "12.3.10 at most one status frame per 2 s: the request is then "
        "ignored, unanswered; one status buffer, a newer status replaces "
        "an unsent one",
        "12.3.10 request-frame bucket: burst 16, refill 8 per second; an "
        "excess frame is ignored"])
    s.rx(0, [raw_frame(0xF6, 0x00, 0x01, 0, 0, 0, 0, 0)])
    s.offers(50, 1)
    s.rx(S, [raw_frame(0xF6, 0x00, 0x71, 0, 0, 0, 0, 0)])
    s.rx(2 * S, [raw_frame(0xF6, 0x00, 0xF2, 0, 0, 0, 0, 0)])
    s.offers(2 * S + 50, 1)
    s.rx(4 * S, [raw_frame(0xF6, 0x00, 0x13, 0, 0, 0, 0, 1)])
    s.offers(4 * S + 50, 1)
    s.rx(6 * S, [raw_frame(0xF6, 0x01, 0x14, 0, 0, 0, 0, 0)])
    s.rx(8 * S, [raw_frame(0xF6, 0x43, 0x25, 0, 0, 0, 0, 0)])
    s.offers(8 * S + 50, 3)
    for _ in range(16):
        s.rx(12 * S, [raw_frame(0xF6, 0x13, 0x26, 0, 0, 0, 0, 0)])
    s.rx(12 * S, f_cert(7))
    s.rx(12 * S + S // 8 + 100, f_cert(8))
    s.offers(12 * S + S // 4, 23)
    out.append(s.build())

    s = Script("open-held-per-slot", [
        "12.3.3 OPEN_SESSION: the verifier key validated before any work; "
        "admission by 12.1.10 on the vector's inputs (floor T code 0, "
        "budget 9/16 pages per second): lowest free slot, T code 3",
        "12.1.6 the 26-frame session-opening statement, signed after rule 3",
        "12.3.6 the device is BUSY during the opening statement's first "
        "pass; first_pass_done reaches the session layer at its end",
        "12.3.6 no checkpoint during the first pass (refused), and none "
        "before the start notice's first copy (P15)",
        "12.3.6 the opening statement is held per slot; another request "
        "does not evict it; RESEND kind 1 with H = 1 and that slot serves "
        "it; H = 1 for the other slot and H = 0 do not (R43)",
        "12.3.5 an all-zero verifier key (off the curve) is NOT_SUPPORTED "
        "detail 1 and spends no window",
        "12.3.10 one open per 30 s: RATE_LIMITED with the seconds left",
        "12.1.10 SLOTS_FULL when no slot is free (P4: before the windows)"])
    s.updates(FEC, 20, 180)
    s.vec["ephemeral"].append("device-ephemeral-0")
    s.rx(6 * S, f_open(1, 0))
    s.rx(6 * S + S // 8, f_cert(2))
    ck = bytes([0xF5, 0x03, 0x10, 0x00, 0xAA, 0xBB, 0xCC, 0xDD])
    s.ev(7 * S, "queue_checkpoint", slot=0, page=ck.hex())
    s.offers(7 * S, 28)
    start = bytes([0xF5, 0x90, 0x06, 0x00, 1, 2, 3, 4])
    s.ev(15 * S, "queue_checkpoint", slot=0, page=ck.hex())
    s.ev(15 * S, "queue_notice", slot=0, kind="start", page=start.hex())
    s.offers(15 * S + 50, 6)
    s.rx(17 * S, f_cert(3)).offers(17 * S + 50, 21)
    s.rx(23 * S, f_resend(4, pv.KIND_STATEMENT, 0, (1 << 25) | 1, slot=0,
                          h=1))
    s.offers(23 * S + 50, 3)
    s.rx(25 * S, f_resend(5, pv.KIND_STATEMENT, 0, 1, slot=1, h=1))
    s.offers(25 * S + 50, 1)
    s.rx(28 * S, f_resend(6, pv.KIND_STATEMENT, 0, 1))
    s.offers(28 * S + 50, 1)
    bad = bytes(64) + bytes([3]) + CONTEXT
    s.rx(31 * S, pv.split_request(pv.OP_OPEN_SESSION, 7, bad))
    s.offers(31 * S + 50, 1)
    s.rx(34 * S, f_open(8, 1))
    s.offers(34 * S + 50, 1)
    t = open_slot(s, 37 * S, 9, 1, 1)
    s.rx(t + S, f_open(10, 0))
    s.offers(t + S + 50, 1)
    out.append(s.build())

    c0, c1 = opaque_close(0, 40), opaque_close(1, 41)
    s = Script("close-held-and-suspension", [
        "Two sessions (slots 0 and 1) opened and started",
        "12.3.6 a close pre-empts an object being sent; the suspended "
        "object resumes from its next unsent frame; the device stays BUSY "
        "while it is suspended",
        "12.3.6 another slot's close queues behind the first",
        "12.3.5 each close carries the shared toggle at its creation",
        "12.3.10 a RESEND of a held close is outside the RESEND cap",
        "12.3.6 a GET_CERT probe while a close is held: RESEND still "
        "returns the close (each slot its own)",
        "12.1.10 rule 7: a release drops the held close at once",
        "12.3.6 a close is held 5 min from submission once its first pass "
        "is over (R18), then expires and the session layer is told",
        "The close object is opaque to the transport"])
    t = open_slot(s, 0, 1, 0, 0)
    t = open_slot(s, 31 * S, 2, 1, 1)
    t0 = 45 * S
    s.rx(t0, f_cert(3)).offers(t0 + 50, 5)
    s.ev(t0 + 2 * S, "close_accept", slot=0)
    s.ev(t0 + 2 * S + 10, "submit_close", slot=0, object=c0.hex())
    s.rx(t0 + 2 * S + 20, f_stmt(4))
    s.offers(t0 + 2 * S + 50, 6)
    s.ev(t0 + 4 * S, "close_accept", slot=1)
    s.ev(t0 + 4 * S + 10, "submit_close", slot=1, object=c1.hex())
    s.offers(t0 + 4 * S + 20, 62)
    t = t0 + 25 * S
    for tid in range(5, 12):
        s.rx(t, f_resend(tid, pv.KIND_CLOSE, 1, 1 << 21, slot=0))
        s.offers(t + 50, 1)
        t += 3 * S
    s.rx(t, f_cert(12)).offers(t + 50, 21)
    t += 8 * S
    s.rx(t, f_resend(13, pv.KIND_CLOSE, 0, 0x3FFFFF, slot=1))
    s.offers(t + 50, 22)
    t += 8 * S
    s.rx(t, f_resend(14, pv.KIND_CLOSE, 0, 1, slot=0))
    s.offers(t + 50, 1)
    t += 3 * S
    s.ev(t, "release", slot=1)
    s.rx(t + 2 * S, f_resend(15, pv.KIND_CLOSE, 0, 1, slot=1))
    s.offers(t + 2 * S + 50, 1)
    s.ev(t0 + 2 * S + 10 + 300 * S + 1000, "advance")
    s.rx(t0 + 302 * S + 2000, f_resend(0, pv.KIND_CLOSE, 1, 1, slot=0))
    s.offers(t0 + 302 * S + 3000, 1)
    out.append(s.build())

    s = Script("ranking-and-share", [
        "Two sessions; slot 0 closes while slot 1's opening statement is "
        "re-sent and a certificate is being sent",
        "12.3.8 inside the share: first-time echoes and finals, other "
        "first-time notices, a close's object frames, the status frame, "
        "held opening statements' frames, the shared object's frames, "
        "re-sent replies to duplicate control frames last",
        "12.3.7 repeats: notice 4, echo 3, final 3 (device choice inside "
        "the ranges, P6), round robin inside a rank",
        "12.3.10 a duplicate-control re-send at most once per 4 s per slot",
        "12.3.8 checkpoints first, but a pending notice or transfer gets at "
        "least one provenance slot in three",
        "12.3.7 an unsent checkpoint is replaced by the slot's next one"])
    open_slot(s, 0, 1, 0, 0)
    open_slot(s, 31 * S, 2, 1, 1)
    t0 = 42 * S
    s.rx(t0, f_cert(3))
    s.rx(t0, f_resend(4, pv.KIND_STATEMENT, 1, 0x3FFFFFF, slot=1, h=1))
    s.ev(t0, "close_accept", slot=0)
    s.ev(t0 + 10, "submit_close", slot=0, object=c0.hex())
    s.rx(t0 + 20, [raw_frame(0xF6, 0x00, 0x01, 0, 0, 0, 0, 0)])
    dup = bytes([0xF5, 0xE0, 0x01, 0x00, 9, 9, 9, 9])
    s.ev(t0 + 30, "queue_duplicate", slot=1, pages=[dup.hex()])
    s.ev(t0 + 40, "queue_duplicate", slot=1, pages=[dup.hex()])
    for kind, b1 in (("echo", 0xA0), ("final", 0xB0)):
        s.ev(t0 + 50, "queue_notice", slot=0, kind=kind,
             page=bytes([0xF5, b1, 0, 0, 0, 0, 0, b1]).hex())
    s.ev(t0 + 60, "queue_notice", slot=1, kind="state",
         page=bytes([0xF5, 0xC0, 0, 0, 0, 0, 0, 0xC0]).hex())
    s.offers(t0 + 100, 3 + 3 + 4 + 22 + 1 + 26 + 21 + 2)
    t1 = 70 * S
    s.rx(t1, f_cert(5))
    for i in range(12):
        ck = bytes([0xF5, 0x40 | i, i, 0, 0, 0, 0, 0x11])
        s.ev(t1 + i * FEC + 5, "queue_checkpoint", slot=1, page=ck.hex())
        s.offers(t1 + i * FEC + 10, 1)
    t2 = 80 * S
    s.ev(t2, "queue_checkpoint", slot=1,
         page=bytes([0xF5, 0x54, 0, 0, 0, 0, 0, 0x20]).hex())
    s.ev(t2, "queue_checkpoint", slot=1,
         page=bytes([0xF5, 0x55, 0, 0, 0, 0, 0, 0x21]).hex())
    s.offers(t2 + 10, 14)
    out.append(s.build())

    s = Script("close-resend-floods", [
        "Two sessions (slots 0 and 1) opened and started",
        "12.3.5 R45: one unauthenticated RESEND naming frame 0 before every "
        "provenance slot does not delay a close's first pass; frame 0 is "
        "re-sent once, after the pass (security review HIGH-1)",
        "12.3.6 R46: a flood of RESENDs for slot 0's held close (outside "
        "the RESEND cap) cannot delay slot 1's new close: its first pass "
        "ranks first (security review MEDIUM-1)",
        "12.3.6 R46: when both held closes have RESEND frames waiting, one "
        "frame from each in turn"])
    open_slot(s, 0, 1, 0, 0)
    open_slot(s, 31 * S, 2, 1, 1)
    t0 = 42 * S
    s.ev(t0, "close_accept", slot=0)
    s.ev(t0 + 10, "submit_close", slot=0, object=c0.hex())
    for i in range(24):
        at = t0 + 100 + i * FEC
        s.rx(at, f_resend(i % 16, pv.KIND_CLOSE, 0, 1, slot=0))
        s.offers(at + 50, 1)
    t1 = 52 * S
    s.ev(t1, "close_accept", slot=1)
    s.ev(t1 + 10, "submit_close", slot=1, object=c1.hex())
    for i in range(24):
        at = t1 + 100 + i * FEC
        s.rx(at, f_resend((i + 3) % 16, pv.KIND_CLOSE, 0,
                          (1 << 22) - 1 - (i & 1), slot=0))
        s.offers(at + 50, 1)
    t2 = 62 * S
    s.rx(t2, f_resend(5, pv.KIND_CLOSE, 1, 0b111, slot=1))
    s.offers(t2 + 50, 30)
    out.append(s.build())

    s = Script("holds-and-refused-writes", [
        "12.3.11 F3 / 12.3.12 C5 a refused write leaves the frame pending",
        "12.3.6 the hold ends 30 s after the object's last EMITTED frame; "
        "each RESEND emission restarts it; a RESEND accepted but not "
        "emitted before the hold ends restarts nothing",
        "12.3.6 hard cap 5 min from the first frame, whatever the RESENDs "
        "(resend cap raised to 100 in this vector's params to reach it)"],
        params=replace(DEFAULT_PARAMS, resend_cap=100))
    s.rx(0, f_cert(1))
    s.offers(100, 3, ok=False)
    first = 100 + 3 * FEC
    end = s.offers(first, 21)
    t, tid = end - FEC + 25 * S, 2
    while t < first + 300 * S - 30 * S:
        s.rx(t, f_resend(tid % 16, 0, 0, 1 << (tid % 21)))
        s.offers(t + 10, 1)
        t += 25 * S
        tid += 1
    s.rx(first + 300 * S + 1000, f_resend(tid % 16, 0, 0, 1))
    s.offers(first + 300 * S + 2000, 1)
    t = first + 310 * S
    s.rx(t, f_cert(3))
    last = s.offers(t + 10, 21) - FEC
    s.rx(last + 30 * S - 1000, f_resend(4, 0, 1, 1))
    s.offers(last + 30 * S + 1000, 1)
    s.rx(last + 32 * S, f_resend(5, 0, 1, 1))
    s.offers(last + 32 * S + 50, 1)
    out.append(s.build())

    s = Script("session-ctl-carriage", [
        "12.3.3 SESSION_CTL reaches the session layer for an open slot "
        "whatever the request-frame bucket (12.3.10 exempt) and with a "
        "recycled transfer id (no ignore list, P3)",
        "12.1.10 rule 6: a frame naming a slot with no open session is "
        "dropped before any MAC; sub-op 3 (spare) is dropped before its MAC",
        "R22: valid keepalives at most 4 per second per slot, the excess "
        "dropped before any CMAC",
        "12.3.2 a SESSION_CTL frame with count 2 is malformed"])
    t = open_slot(s, 0, 1, 0, 0)
    for _ in range(16):
        s.rx(t, [raw_frame(0xF6, 0x13, 0x21, 0, 0, 0, 0, 0)])
    s.rx(t + 1, f_ctl(4, 0, 0, 1)).rx(t + 2, f_ctl(4, 0, 0, 1))
    s.rx(t + 3, f_ctl(5, 1, 0, 1))
    s.rx(t + 4, f_ctl(6, 0, 3, 2))
    for i in range(4):
        s.rx(t + 10 + i, f_ctl(7 + i, 0, 0, 2 + i))
    s.rx(t + S + 100, f_ctl(12, 0, 0, 6))
    s.rx(t + S + 200, [raw_frame(0xF6, 0x01, 0x56, 0, 0, 0, 0, 0)])
    s.offers(t + 2 * S, 2)
    out.append(s.build())
    return out


def latch_scenarios() -> list:
    out = []
    s = Script("rule1-exact-energy", [
        "12.1.8 energy rule: P x dt in W x 1/32768 s, dt measured "
        "(8182/32768 s periods)",
        "12.1.8 rule 1: each boundary latched at the first update ending at "
        "or after it, the straddling update apportioned: exact E(B(n))",
        "12.1.8 one update crossing several boundaries latches each in "
        "order",
        "12.1.8 a delayed work queue (processing after the interval ends) "
        "changes nothing"], update_period=8182)
    end = 3000
    s.ev(end, "update", value=250, dt=end)
    for i in range(40):
        end += 8182
        s.ev(end + (2000 if i % 7 == 3 else 0), "update", value=250 + i,
             dt=8182, end=end)
    end += 5 * TICK
    s.ev(end, "update", value=100, dt=5 * TICK)
    out.append(s.build())

    s = Script("rule2-coast-session-open", [
        "12.1.8 rule 2: while a session is open, with no update by "
        "B(n) + U, the first transmit at or after B(n) + U latches B(n) "
        "with the energy so far",
        "12.1.8 with no session open, transmits latch nothing",
        "12.1.8 a coasting meter credits nothing (crank events)"],
        update_period=S)
    t = 0
    for _ in range(3):
        t += S
        s.ev(t, "update", value=200, dt=S)
    for k in range(1, 12):
        s.ev(3 * S + k * 8182, "transmit")
    s.ev(4 * TICK, "sessions_open", value=True)
    for k in range(1, 40):
        s.ev(4 * TICK + k * 8182, "transmit")
    s.ev(4 * TICK + 40 * 8182, "update", value=300, dt=S)
    out.append(s.build())

    s = Script("rule3-statement-latch", [
        "12.1.8 rule 3: signing latches every crossed boundary; for the "
        "last, uncovered, it waits for the covering update",
        "12.1.8 rule 3: with no covering update it latches at B(n) + "
        "min(U, 1 s) with the energy so far",
        "12.1.6 the plain statement's manifest names that tick and its "
        "energy"], update_period=FEC)
    s.updates(FEC, 7, 150)
    s.rx(TICK + 3000, f_stmt(1))
    s.ev(TICK + 6000, "update", value=150, dt=TICK + 6000 - 7 * FEC)
    s.offers(TICK + 8000, 21)
    s.rx(7 * TICK + 4000, f_stmt(2, bytes(range(16, 32))))
    s.offers(7 * TICK + FEC + 1, 21)
    out.append(s.build())

    s = Script("rule4-settings-and-epoch", [
        "12.1.8 rule 4: a settings change latches every crossed boundary "
        "first, then applies at once",
        "12.1.8 at most one epoch bump per tick boundary; first affected "
        "tick = the first boundary after the change",
        "12.1.8 a statement signed after a change and before the next tick "
        "reports the earlier tick's manifest",
        "12.1.4 a triggered calibration over the air: method, bit 5, epoch "
        "rule 2; calibration age in ticks since it",
        "12.1.8 epoch rule 3: auto-zero switched off bumps"],
        update_period=S)
    t = 0
    for _ in range(3):
        t += S
        s.ev(t, "update", value=200, dt=S)
    s.ev(TICK + S + 100, "change", fields={"left_gain": 11000,
                                           "field_status": [1, 2, 2, 0]})
    s.ev(TICK + S + 200, "change", fields={"reported_kind": 1})
    s.rx(TICK + S + 300, f_stmt(1))
    s.offers(TICK + S + 400, 20)
    s.ev(4 * TICK + 7, "update", value=200, dt=4 * TICK + 7 - 3 * S)
    s.ev(4 * TICK + 50, "calibrate", method=3, over_air=True)
    s.ev(6 * TICK + 9, "update", value=200, dt=2 * TICK + 2)
    s.ev(6 * TICK + 50, "change", fields={"auto_zero_on": 0})
    s.ev(9 * TICK + 1, "update", value=200, dt=3 * TICK - 8)
    s.rx(9 * TICK + 100, f_stmt(2, bytes(range(5, 21))))
    s.offers(9 * TICK + 200, 21)
    out.append(s.build())

    s = Script("dev-norm-epoch", [
        "12.1.8 epoch rule 5: dev_norm movement measured from the epoch "
        "reference, so sub-threshold steps accumulate",
        "12.1.8 -64 to +64 is a 16-bit step of 128",
        "12.1.8 epoch rule 4: unavailable and available again each bump; "
        "a sentinel never enters the arithmetic",
        "12.1.4 dev_norm beyond +/-64 sets vouch bit 2 (rule 1), and "
        "clearing it bumps again",
        "A dev_norm sample that does not bump latches nothing (P8)"],
        update_period=S, state=trainer_state(dev_norm=0,
                                             dev_norm_threshold=8))
    vals = [3, 6, 8, 9, 2, -64, 64, -128, -128, 5, 65, 63]
    prev_end = 0
    for i, v in enumerate(vals):
        at = (i + 1) * TICK + 1000
        s.ev(at - 500, "update", value=120, dt=at - 500 - prev_end)
        prev_end = at - 500
        s.ev(at, "dev_norm", value=v)
    s.ev(14 * TICK + 10, "update", value=120, dt=14 * TICK + 10 - prev_end)
    # R54's no-latch half: B(15) is crossed and not yet latched when a
    # sample within the threshold arrives; it latches nothing, and the
    # covering update then latches tick 15 carrying the later sample.
    s.ev(15 * TICK + 3000, "dev_norm", value=60)
    s.ev(15 * TICK + 5000, "update", value=120, dt=TICK + 4990)
    out.append(s.build())

    s = Script("calibration-age-and-counter", [
        "12.1.5 calibration age: bit 15 set, boots since a calibration "
        "before this boot; after a calibration in this boot, ticks since it",
        "12.1.5 a statement counter value consumed by a failed signature "
        "leaves a gap (R9)",
        "12.1.5 a RAM-only calibration after a reboot reports unavailable"],
        update_period=S,
        state=trainer_state(calibration=model.Calibration(boots_ago=2,
                                                          persisted=False)))
    s.ev(S, "update", value=90, dt=S)
    s.rx(TICK + 10, f_stmt(1))
    s.offers(TICK + S, 21)
    s.ev(8 * TICK, "calibrate", method=4, over_air=False)
    s.ev(13 * TICK + 5, "update", value=90, dt=13 * TICK + 5 - S)
    s.ev(13 * TICK + 10, "fail_next_signature")
    s.rx(13 * TICK + 20, f_stmt(2, bytes(16)))
    s.offers(13 * TICK + S, 21)
    out.append(s.build())
    return out


def energy_cases() -> list:
    """Each case: `segments` of consecutive updates (`count` updates of
    `dt` counts at `value`, after a `gap` of uncredited counts), then
    `queries` [x, E(x)] and the exact `raw_total` in value x 1/32768 s."""
    def expand(segments):
        ups, end = [], 0
        for seg in segments:
            end += seg.get("gap", 0)
            for _ in range(seg["count"]):
                end += seg["dt"]
                ups.append((end, seg["dt"], seg["value"]))
        return ups

    def case(name, covers, segments, xs):
        e = model.EnergyModel()
        for end, dt, value in expand(segments):
            e.credit(model.Update(end, end, dt, value))
        return {"name": name, "covers": covers, "segments": segments,
                "queries": [[x, e.at(x)] for x in xs],
                "raw_total": e.raw_total}

    hour = 3600 * S // 8182
    return [
        case("three-watts-for-an-hour",
             ["12.1.8 3 W for an hour of 8182/32768 s updates: 10 800 J "
              "to within one joule (dt measured, never 0.25 s)"],
             [{"count": hour, "dt": 8182, "value": 3}],
             [hour * 8182, 1800 * S, 3600 * S]),
        case("coast-and-stroke",
             ["12.1.8 an event-driven meter credits each revolution over "
              "its own duration; a 10 s coast credits nothing; one stroke "
              "after it: no spike"],
             [{"count": 10, "dt": S, "value": 200},
              {"gap": 10 * S, "count": 1, "dt": S, "value": 250}],
             [5 * S, 10 * S, 15 * S, 20 * S, 20 * S + S // 2, 21 * S]),
        case("cadence-ramp",
             ["Race case 5: a crank-event meter through a cadence ramp; "
              "energy is the time integral, not the event average"],
             [{"count": 4, "dt": seconds_(1.5), "value": 150},
              {"count": 6, "dt": S, "value": 220},
              {"count": 8, "dt": seconds_(0.6), "value": 380}],
             [TICK * k for k in range(1, 9)]),
        case("apportioned-boundaries",
             ["12.1.8 E(X) counts only the part of an update's covered "
              "interval at or before X"],
             [{"count": 1, "dt": 3 * S, "value": 1000},
              {"count": 1, "dt": 3 * S, "value": 10}],
             [1, S, TICK, 3 * S, TICK * 2, 6 * S]),
        case("distance-class",
             ["12.1.8 a time and distance device credits speed x dt in "
              "cm x 1/32768 s"],
             [{"count": 20, "dt": 8192, "value": 350}],
             [TICK, 2 * TICK, 5 * S])]


# ── Objects, labels, MAC inputs (no scripting) ─────────────────────────────


def hx(b) -> str:
    return bytes(b).hex()


def manifest_obj(m: pv.Manifest) -> dict:
    return {"hex": hx(m.encode()), "tick": m.tick,
            "accumulator": m.accumulator,
            "statement_counter": m.statement_counter, "vouch": m.vouch,
            "settings": hx(m.settings.encode())}


def labels_vector() -> dict:
    return {"set": SET, "name": "labels",
            "covers": ["12.1.2 the label table: ASCII text padded with 0x00 "
                       "to 32 bytes; one table for every signature and the "
                       "KDF"],
            "labels": {n: {"text": pv.LABEL_TEXTS[n], "hex": hx(v)}
                       for n, v in pv.LABELS.items()}}


def objects_vector() -> dict:
    ident = identity()
    batch = batch_certificate()
    cert = ident.certificate
    chash = ident.cert_hash
    keys = {n: {"private": "%064x" % vector_key(n),
                "public": hx(pv.compressed_of(vector_key(n))),
                "key_id": hx(pv.key_id(pv.compressed_of(vector_key(n))))}
            for n in VECTOR_KEY_NAMES}
    dev = model.Device(ident, trainer_state(), update_period=FEC)
    t = 0
    for _ in range(9):
        t += FEC
        dev.update(t, 240, FEC)
    lt = dev.latched[1]
    out = {"set": SET, "name": "objects", "keys": keys,
           "covers": [
               "12.1.1 key_id, key_fingerprint, cert_hash and batch_hash "
               "over the signed bytes only",
               "12.1.3 the 120-byte certificate and batch certificate "
               "(RFC 6979 signatures)",
               "12.1.6 plain, session-opening and close statements: TBS, "
               "object, signature, statement hash; negative labels",
               "12.1.7 session keys: Z, PRK, OKM, K_d2v, K_v2d; a "
               "malleated opening signature (s -> n - s) yields the same "
               "open_hash and keys",
               "12.1.9 every MAC input with its full CMAC and the ANT "
               "carriage's 4-byte tag; 12.3.7 the session pages",
               "12.3.2, 12.3.3 request frames for every op; 12.3.5 object "
               "frames and status frames"],
           "identity": {"serving": hx(SERVING.encode()),
                        "sibling": hx(SIBLING.encode()),
                        "firmware": hx(FIRMWARE.encode()),
                        "boot_counter": BOOT_COUNTER},
           "batch": {"tbs": hx(batch.tbs()), "cert": hx(batch.encode()),
                     "batch_hash": hx(pv.batch_hash(batch.encode()))},
           "certificate": {"tbs": hx(cert.tbs()), "cert": hx(cert.encode()),
                           "cert_hash": hx(chash),
                           "key_fingerprint": hx(pv.key_fingerprint(
                               cert.public_key))}}
    stmts = {}
    signer = model.Signer(ident)
    plain = signer.sign_plain(lt, NONCE)
    tbs = plain.tbs(chash, SERVING, NONCE)
    stmts["plain"] = {"inputs": {"nonce": hx(NONCE)},
                      "manifest": manifest_obj(plain.manifest),
                      "tbs": hx(tbs), "object": hx(plain.encode()),
                      "statement_hash": hx(pv.statement_hash(tbs))}
    neg_state = trainer_state(vouch=0x01, source=2)
    neg_dev = model.Device(ident, neg_state, update_period=FEC)
    neg = model.Signer(ident).sign_plain(neg_dev.latched[0], NONCE)
    ntbs = neg.tbs(chash, SERVING, NONCE)
    stmts["plain_negative"] = {"inputs": {"nonce": hx(NONCE)},
                               "manifest": manifest_obj(neg.manifest),
                               "tbs": hx(ntbs), "object": hx(neg.encode())}
    vd = vector_key("verifier-ephemeral-0")
    xy = pv.raw_of(vd)
    ed = vector_key("device-ephemeral-0")
    op, open_hash, sk = signer.sign_open(lt, xy, CONTEXT, ed, 0, 3)
    otbs = op.tbs(chash, SERVING, xy, CONTEXT)
    r, s_ = op.signature[:32], int.from_bytes(op.signature[32:], "big")
    flipped = r + (p256.N - s_).to_bytes(32, "big")
    assert pv.verify(cert.public_key, otbs, flipped)
    z_v = pv.ecdh_verifier(vd, op.device_eph_pub)
    assert z_v == sk.z and pv.derive_session_keys(z_v, open_hash) == sk
    stmts["open"] = {"inputs": {"verifier_pub_xy": hx(xy),
                                "context_hash": hx(CONTEXT), "slot": 0,
                                "t_code": 3, "device_ephemeral":
                                "device-ephemeral-0"},
                     "manifest": manifest_obj(op.manifest), "tbs": hx(otbs),
                     "object": hx(op.encode()), "open_hash": hx(open_hash),
                     "malleated_signature": hx(flipped),
                     "z": hx(sk.z), "prk": hx(sk.prk), "okm": hx(sk.okm),
                     "k_d2v": hx(sk.k_d2v), "k_v2d": hx(sk.k_v2d)}
    dev.latch_crossed(5 * TICK + 77, "close")
    cm = dev.state_manifest(5 * TICK + 77)
    tail = pv.CloseTail(0, model.device_time(5 * TICK + 77), 2, 5, 0, 0)
    close = signer.sign_close(cm, cm.energy, open_hash, tail)
    ctbs = close.tbs(chash, SERVING, open_hash)
    stmts["close"] = {"inputs": {"open_hash": hx(open_hash),
                                 "close_tail": hx(tail.encode())},
                      "manifest": manifest_obj(close.manifest),
                      "tbs": hx(ctbs), "object": hx(close.encode())}
    ntail = pv.CloseTail(0, model.device_time(5 * TICK + 77), 2, 5, 0, 0x08)
    nclose = signer.sign_close(cm, cm.energy, open_hash, ntail)
    stmts["close_negative"] = {
        "inputs": {"open_hash": hx(open_hash),
                   "close_tail": hx(ntail.encode())},
        "manifest": manifest_obj(nclose.manifest),
        "tbs": hx(nclose.tbs(chash, SERVING, open_hash)),
        "object": hx(nclose.encode())}
    out["statements"] = stmts
    kd, kv = sk.k_d2v, sk.k_v2d
    macs = []
    for m in (pv.CheckpointInput(0, 40, 3, 0x0001F2A3, 2),
              pv.CheckpointInput(1, 0x12345678, 1, 0xFFFFFFFE, 0xFFFF),
              pv.StateInput(0, 41, 3),
              pv.TChangeInput(0, 48, 2, 0, 0, 7),
              pv.TChangeInput(0, 40, 3, 0, 0, 0),
              pv.TChangeInput(1, 0x3FFF, 3, 0, pv.END_IDLE,
                              pv.COUNTER_TERMINAL),
              pv.EchoInput(0, 9, 0x00012345),
              pv.FinalInput(0, 10, 0x00ABCDEF, 0x0001F2A3, 3)):
        macs.append({"type": type(m).__name__, "input": hx(m.encode()),
                     "key": "k_d2v", "tag": hx(pv.full_tag(kd, m)),
                     "ant_tag": hx(pv.ant_tag(kd, m)),
                     "page": hx(pv.session_page(kd, m))})
    for ctl in (pv.ControlInput(0, 0, 0, 1), pv.ControlInput(1, 0, 0, 2),
                pv.ControlInput(2, 0, 1, 3), pv.ControlInput(0, 1, 0, 9)):
        payload = pv.SessionCtl.build(kv, ctl).payload()
        macs.append({"type": "ControlInput", "input": hx(ctl.encode()),
                     "key": "k_v2d", "tag": hx(pv.full_tag(kv, ctl)),
                     "ant_tag": hx(pv.ant_tag(kv, ctl)),
                     "session_ctl_payload": hx(payload)})
    out["mac"] = macs
    out["requests"] = {
        "get_cert_tid1": [hx(f) for f in f_cert(1)],
        "get_statement_tid2": [hx(f) for f in f_stmt(2)],
        "resend_cert_frames_3_7": [hx(f) for f in f_resend(3, 0, 1, 0x88)],
        "resend_held_open_slot1": [hx(f) for f in f_resend(
            4, pv.KIND_STATEMENT, 0, 1 << 25, slot=1, h=1)],
        "resend_close_slot1": [hx(f) for f in f_resend(
            5, pv.KIND_CLOSE, 1, 0x3FFFFF, slot=1)],
        "open_session_tid9": [hx(f) for f in f_open(9, 0, 3)],
        "session_ctl_close": [hx(f) for f in f_ctl(
            6, 0, pv.SUBOP_CLOSE, 9, pv.ant_tag(kv, pv.ControlInput(
                1, 0, 0, 9)))]}
    out["responses"] = {
        "certificate": [hx(f) for f in pv.split_object(
            pv.KIND_CERT, 0, 0, cert.encode())],
        "plain": [hx(f) for f in pv.split_object(
            pv.KIND_STATEMENT, 1, 0, plain.encode())],
        "open": [hx(f) for f in pv.split_object(
            pv.KIND_STATEMENT, 0, 1, op.encode())],
        "close": [hx(f) for f in pv.split_object(
            pv.KIND_CLOSE, 1, 2, close.encode())],
        "status": [hx(pv.StatusFrame(st, b, d).encode()) for st, b, d in
                   ((1, 0x21, 0), (2, 0x01, 0), (2, 0x33, 1), (2, 0x34, 2),
                    (3, 0x49, 0), (4, 0x22, 7))]}
    return out


# The FE-C group's inputs for case 23. The common-page cadence (every 13th
# group, 65 messages, inside the profile's 66) is the trainer's choice, not
# a section 12 constant, so it is an explicit input (L5).
FEC_INPUTS = {"messages": 520, "command_every": 4,
              "provenance_pending": "always", "attached": True,
              "common_group": 13, "period_counts": model.FEC_PERIOD}


def schedules_vector() -> dict:
    """Race acceptance case 23 on the FE-C group (12.3.11) and its 0x0B
    repeat (12.3.12)."""
    fec = []
    for pos in range(5):
        r = model.fec_case23(100 + pos, messages=FEC_INPUTS["messages"],
                             command_every=FEC_INPUTS["command_every"],
                             common_group=FEC_INPUTS["common_group"])
        fec.append({"step_message": 100 + pos, "position": pos,
                    "pages": "".join(_fec_code(x["on_air"])
                                     for x in r["rows"]),
                    "page25": [m for m, w in r["page25"]],
                    "longest_gap_messages": r["longest_gap_messages"],
                    "longest_gap_s": r["longest_gap_s"],
                    "step_latency_messages": r["step_latency_messages"]})
    ps = model.PowerSchedule()
    rows = [ps.next(True) for _ in range(2 * model.POWER_CYCLE)]
    return {"set": SET, "name": "schedules",
            "covers": [
                "12.3.11 F1-F5: slots 0, 1, 2, 4 unchanged, provenance only "
                "in an available slot 3, three-way round robin from page 71",
                "Race case 23: an 800 to 250 W step at each of the five "
                "positions, a command every 4 messages (1 Hz), provenance "
                "pending throughout, no loss: longest page-25 gap 5 "
                "messages (1.25 s), the receipt's event term",
                "12.3.12 C1, C2: saturated provenance on 0x0B, 29 per "
                "121-message cycle, longest page 0x10 gap 3 slots (0.749 "
                "s)"],
            "page_codes": {"G": "16", "E": "25 (equipment)",
                           "S": "17 (settings)", "M": "18", "A": "80",
                           "B": "81", "C": "71", "P": "provenance",
                           "T": "0x10", "1": "calibration page 1",
                           "D": "82"},
            "fec": {"inputs": dict(FEC_INPUTS),
                    "cases": fec},
            "power": {"inputs": {"slots": len(rows), "page82": [],
                                 "provenance_pending": "always",
                                 "period_counts": model.POWER_PERIOD},
                      "pages": "".join(_power_code(r["page"])
                                       for r in rows),
                      "longest_gap_slots": max(model.power_page_gaps(rows))}}


def _fec_code(page) -> str:
    return {16: "G", 25: "E", 19: "E", 17: "S", 18: "M", 80: "A", 81: "B",
            71: "C", model.PROV_PAGE: "P"}[page]


def _power_code(page) -> str:
    return {0x10: "T", 1: "1", 80: "A", 81: "B", 82: "D",
            model.PROV_PAGE: "P"}[page]


# ── Files ──────────────────────────────────────────────────────────────────


def build_all() -> dict:
    """{file name: JSON text} for the whole set."""
    files = {
        "labels.json": labels_vector(),
        "objects.json": objects_vector(),
        "energy.json": {"set": SET, "name": "energy",
                        "cases": energy_cases()},
        "latch.json": {"set": SET, "name": "latch",
                       "scenarios": latch_scenarios()},
        "transport.json": {"set": SET, "name": "transport",
                           "scenarios": transport_scenarios()},
        "schedules.json": schedules_vector(),
    }
    return {name: json.dumps(obj, indent=1, sort_keys=True) + "\n"
            for name, obj in files.items()}


def _norm(text: str) -> str:
    return text.replace("\r\n", "\n")


def digest(text: str) -> str:
    return hashlib.sha256(_norm(text).encode("utf-8")).hexdigest()


def read_text(path: str) -> str:
    with open(path, "rb") as f:
        return _norm(f.read().decode("utf-8"))


def frozen_digests() -> dict:
    """{file: sha256} from FROZEN (lines `<sha256>  <file>`)."""
    out = {}
    for line in read_text(FROZEN).splitlines():
        if line and not line.startswith("#"):
            h, name = line.split(None, 1)
            out[name.strip()] = h
    return out


FROZEN_FILES = ("labels.json", "objects.json", "energy.json", "latch.json",
                "transport.json", "schedules.json")


def write_frozen() -> None:
    lines = ["# Vector set 1, frozen by provenance package 4a-model. SHA-256 "
             "of each file",
             "# with line endings normalised to LF. A change to any frozen "
             "byte needs the owner.",
             "# Regenerate only with: python tools/gen_provenance_vectors.py "
             "--freeze"]
    for name in FROZEN_FILES:
        lines.append("%s  %s" % (digest(read_text(os.path.join(OUT_DIR,
                                                                name))),
                                 name))
    lines.append("%s  ../examples.md" % digest(read_text(EXAMPLES)))
    with open(FROZEN, "wb") as f:
        f.write(("\n".join(lines) + "\n").encode("utf-8"))


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--freeze", action="store_true",
                    help="rewrite set1/FROZEN from the files on disk (an "
                    "owner decision once the set is frozen)")
    args = ap.parse_args(argv)
    if args.freeze:
        write_frozen()
        return 0
    files = build_all()
    if args.check:
        stale = []
        for name, text in files.items():
            path = os.path.join(OUT_DIR, name)
            if not os.path.exists(path) or read_text(path) != text:
                stale.append(name)
        if stale:
            print("stale: tools/vectors/provenance/set1/%s (run python "
                  "tools/gen_provenance_vectors.py)" % ", ".join(stale))
            return 1
        return 0
    os.makedirs(OUT_DIR, exist_ok=True)
    for name, text in files.items():
        with open(os.path.join(OUT_DIR, name), "wb") as f:
            f.write(text.encode("utf-8"))
    print("wrote %d files to tools/vectors/provenance/set1/" % len(files))
    return 0


if __name__ == "__main__":
    sys.exit(main())
